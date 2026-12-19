#!/usr/bin/env python3
"""Sony ILCE-7RM5 (4.80+) Fiducial-Chart Per-Lens WB Calibration Engine.

Core capabilities:
  - Pure-Python + NumPy Sony uncompressed ARW (12/14/16-bit) & EXIF reader (optional rawpy fallback)
  - 4-corner concentric square fiducial marker detector (QR-style bright-dark-bright rings)
  - 3x3 Homography (DLT) + 4-patch color auto-orientation (0/90/180/270 deg)
  - Perspective-accurate linear RAW patch sampling (trimmed mean + median, BlackLevel subtracted)
  - Verified Sony CP multiply physics solver (k_out = round(k_preset * lens_X / 256))
  - LENSWB.BIN (LWBC v1, 68-byte entries, CRC32, max 10 lenses) encoder & decoder
"""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import argparse
import base64
import io
import json
import math
import struct
import zlib
import numpy as np
from PIL import Image

# ---------------------------------------------------------------------------
# LENSWB.BIN protocol constants (Sony ILCE-7RM5 4.80)
# ---------------------------------------------------------------------------
LWB_MAGIC = b"LWBC"
LWB_VERSION = 1
LWB_ENTRY_SIZE = 68
LWB_HEADER_SIZE = 16
LWB_MAX_ENTRIES = 10
LWB_NAME_LEN = 64
LWB_GAIN_MIN = 180
LWB_GAIN_MAX = 350
LWB_CP_LEGAL_MIN = 209  # Sony CP BK4 0x02a40000 +0xd12=208 -> strictly > 208
LWB_CP_LEGAL_MAX = 303  # Sony CP BK4 0x02a40000 +0xd10=304 -> strictly < 304
LWB_GAIN_UNITY = 256

# ---------------------------------------------------------------------------
# Exact geometry of lenswb_chart_4patch_a4.svg (297.0 x 210.0 mm)
# Fiducial centers:
#   TL = (16.34, 13.65), TR = (280.66, 13.65), BR = (280.66, 196.35), BL = (16.34, 196.35)
# Fiducial span: W = 264.32 mm, H = 182.70 mm (aspect ratio 1.44674)
# Canonical coordinate system: TL=(0,0), TR=(1,0), BR=(1,1), BL=(0,1)
# ---------------------------------------------------------------------------
CHART_FID_W_MM = 264.32
CHART_FID_H_MM = 182.70
CHART_ASPECT = CHART_FID_W_MM / CHART_FID_H_MM

# Each patch inner safe sampling box (inner 55% of each 103.95 x 73.50 mm patch)
# expressed as (u0, v0, u1, v1) in fiducial-normalized coordinates
PATCH_BOXES_UV = {
    "gray18": (0.1610, 0.1538, 0.3783, 0.3749),
    "red":    (0.6217, 0.1538, 0.8390, 0.3749),
    "green":  (0.1610, 0.6251, 0.3783, 0.8462),
    "blue":   (0.6217, 0.6251, 0.8390, 0.8462),
}

PATCH_LABELS = {
    "gray18": "18% 灰卡 (TL)",
    "red":    "红色校验块 (TR)",
    "green":  "绿色校验块 (BL)",
    "blue":   "蓝色校验块 (BR)",
}


# ---------------------------------------------------------------------------
# LENSWB.BIN Binary Codec
# ---------------------------------------------------------------------------

@dataclass
class LensWBEntry:
    lens_model: str
    lens_r_q8: int
    lens_b_q8: int

    def to_dict(self) -> dict:
        return {
            "lens_model": self.lens_model,
            "lens_r_q8": int(self.lens_r_q8),
            "lens_b_q8": int(self.lens_b_q8),
            "wb_mul_r": round(self.lens_r_q8 / 256.0, 4),
            "wb_mul_b": round(self.lens_b_q8 / 256.0, 4),
            "in_cp_legal_range": (
                LWB_CP_LEGAL_MIN <= self.lens_r_q8 <= LWB_CP_LEGAL_MAX
                and LWB_CP_LEGAL_MIN <= self.lens_b_q8 <= LWB_CP_LEGAL_MAX
            ),
        }


def normalize_lens_name(name: str) -> str:
    s = name.split("\x00", 1)[0].rstrip(" ")
    if not s:
        raise ValueError("LensModel 不能为空")
    raw = s.encode("ascii")
    if len(raw) > LWB_NAME_LEN:
        raise ValueError(f"LensModel 超过 {LWB_NAME_LEN} 字节：{s!r}")
    if any(b < 0x20 or b >= 0x7F for b in raw):
        raise ValueError(f"LensModel 包含非法非打印 ASCII 字符：{s!r}")
    return s


def validate_gain(val: int, label: str) -> int:
    iv = int(val)
    if not (LWB_GAIN_MIN <= iv <= LWB_GAIN_MAX):
        raise ValueError(f"{label}={iv} 超出固件允许区间 [{LWB_GAIN_MIN}, {LWB_GAIN_MAX}]")
    return iv


def encode_lenswb_bin(entries: list[LensWBEntry]) -> bytes:
    if len(entries) > LWB_MAX_ENTRIES:
        raise ValueError(f"镜头数量 {len(entries)} 超过上限 {LWB_MAX_ENTRIES}")
    seen = set()
    body = bytearray()
    for e in entries:
        name = normalize_lens_name(e.lens_model)
        if name in seen:
            raise ValueError(f"重复的镜头型号：{name!r}")
        seen.add(name)
        r_q8 = validate_gain(e.lens_r_q8, "lens_r_q8")
        b_q8 = validate_gain(e.lens_b_q8, "lens_b_q8")
        body += name.encode("ascii").ljust(LWB_NAME_LEN, b"\x00")
        body += struct.pack("<HH", r_q8, b_q8)
    crc = zlib.crc32(body) & 0xFFFFFFFF
    header = struct.pack(
        "<4sHHHHI", LWB_MAGIC, LWB_VERSION, LWB_ENTRY_SIZE, len(entries), 0, crc
    )
    return header + bytes(body)


def decode_lenswb_bin(data: bytes) -> list[LensWBEntry]:
    if len(data) == 0:
        return []
    max_sz = LWB_HEADER_SIZE + LWB_MAX_ENTRIES * LWB_ENTRY_SIZE
    if len(data) < LWB_HEADER_SIZE or len(data) > max_sz:
        raise ValueError(f"文件长度异常：{len(data)} B")
    magic, ver, entry_sz, count, reserved, crc = struct.unpack_from("<4sHHHHI", data, 0)
    if magic != LWB_MAGIC or ver != LWB_VERSION or entry_sz != LWB_ENTRY_SIZE or reserved != 0:
        raise ValueError(f"文件头校验失败：magic={magic!r} ver={ver} entry_sz={entry_sz}")
    if count > LWB_MAX_ENTRIES:
        raise ValueError(f"条目数 {count} 超过上限 {LWB_MAX_ENTRIES}")
    expected = LWB_HEADER_SIZE + count * LWB_ENTRY_SIZE
    if len(data) != expected:
        raise ValueError(f"文件长度不匹配：实际 {len(data)} B，期望 {expected} B")
    calc_crc = zlib.crc32(data[LWB_HEADER_SIZE:]) & 0xFFFFFFFF
    if calc_crc != crc:
        raise ValueError(f"CRC32 校验失败：文件 0x{crc:08x} != 计算 0x{calc_crc:08x}")
    entries: list[LensWBEntry] = []
    for i in range(count):
        off = LWB_HEADER_SIZE + i * LWB_ENTRY_SIZE
        raw_name = data[off : off + LWB_NAME_LEN]
        r_q8, b_q8 = struct.unpack_from("<HH", data, off + LWB_NAME_LEN)
        name = normalize_lens_name(raw_name.decode("ascii"))
        validate_gain(r_q8, "lens_r_q8")
        validate_gain(b_q8, "lens_b_q8")
        entries.append(LensWBEntry(name, r_q8, b_q8))
    return entries


# ---------------------------------------------------------------------------
# Pure-Python + NumPy Sony ARW / TIFF / EXIF Reader
# ---------------------------------------------------------------------------

@dataclass
class RawFrame:
    bayer: np.ndarray      # (H, W) uint16 linear Bayer mosaic
    pattern: str           # 'RGGB', 'GRBG', 'GBRG', 'BGGR'
    black_level: float
    white_level: float
    lens_model: str
    camera_model: str = ""
    software: str = ""
    iso: int | None = None
    exposure_s: float | None = None
    fnumber: float | None = None
    wb_rggb: list[int] | None = None

    def meta_dict(self) -> dict:
        shutter_str = ""
        if self.exposure_s:
            if self.exposure_s < 1.0:
                shutter_str = f"1/{round(1.0 / self.exposure_s)}s"
            else:
                shutter_str = f"{self.exposure_s:.2f}s"
        return {
            "lens_model": self.lens_model,
            "camera_model": self.camera_model,
            "software": self.software,
            "iso": self.iso,
            "shutter": shutter_str,
            "fnumber": round(self.fnumber, 1) if self.fnumber else None,
            "pattern": self.pattern,
            "width": int(self.bayer.shape[1]),
            "height": int(self.bayer.shape[0]),
            "black_level": round(self.black_level, 1),
            "white_level": round(self.white_level, 1),
            "wb_rggb": self.wb_rggb,
        }


def _read_ifd(buf: bytes, offset: int, endian: str) -> tuple[dict[int, tuple[int, int, bytes]], int]:
    if offset <= 0 or offset + 2 > len(buf):
        return {}, 0
    count = struct.unpack_from(endian + "H", buf, offset)[0]
    entries = {}
    pos = offset + 2
    type_sizes = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 6: 1, 7: 1, 8: 2, 9: 4, 10: 8, 11: 4, 12: 8}
    for _ in range(count):
        if pos + 12 > len(buf):
            break
        tag, typ, cnt = struct.unpack_from(endian + "HHI", buf, pos)
        val_field = buf[pos + 8 : pos + 12]
        sz = type_sizes.get(typ, 1) * cnt
        if sz <= 4:
            raw_val = val_field[:sz]
        else:
            val_off = struct.unpack_from(endian + "I", val_field, 0)[0]
            raw_val = buf[val_off : val_off + sz] if val_off + sz <= len(buf) else b""
        entries[tag] = (typ, cnt, raw_val)
        pos += 12
    next_ifd = struct.unpack_from(endian + "I", buf, pos)[0] if pos + 4 <= len(buf) else 0
    return entries, next_ifd


def _unpack_ints(typ: int, cnt: int, raw: bytes, endian: str) -> list[int]:
    fmt_map = {1: "B", 3: "H", 4: "I", 6: "b", 8: "h", 9: "i"}
    if typ not in fmt_map or not raw:
        return []
    f = fmt_map[typ]
    step = struct.calcsize(f)
    n = min(cnt, len(raw) // step)
    return list(struct.unpack_from(endian + f"{n}{f}", raw, 0))


def _unpack_rationals(typ: int, cnt: int, raw: bytes, endian: str) -> list[float]:
    if typ not in (5, 10) or len(raw) < 8:
        return []
    f = "II" if typ == 5 else "ii"
    out = []
    for i in range(min(cnt, len(raw) // 8)):
        num, den = struct.unpack_from(endian + f, raw, i * 8)
        out.append(num / den if den else 0.0)
    return out


def parse_exif_metadata(buf: bytes, path_label: str = "") -> dict:
    if len(buf) < 8 or buf[:2] not in (b"II", b"MM"):
        raise ValueError(f"不是有效的 TIFF/ARW 文件：{path_label}")
    endian = "<" if buf[:2] == b"II" else ">"
    ifd0_off = struct.unpack_from(endian + "I", buf, 4)[0]
    ifd0, _ = _read_ifd(buf, ifd0_off, endian)
    meta = {
        "endian": endian,
        "ifd0": ifd0,
        "subifds": [],
        "exif": {},
        "lens_model": "",
        "camera_model": "",
        "software": "",
        "black_level": 512.0,
        "white_level": 16383.0,
        "iso": None,
        "exposure_s": None,
        "fnumber": None,
        "wb_rggb": None,
    }
    if 0x0110 in ifd0:
        meta["camera_model"] = ifd0[0x0110][2].split(b"\x00", 1)[0].decode("ascii", errors="ignore").strip()
    if 0x0131 in ifd0:
        meta["software"] = ifd0[0x0131][2].split(b"\x00", 1)[0].decode("ascii", errors="ignore").strip()
    if 0x8769 in ifd0:
        exif_off = _unpack_ints(*ifd0[0x8769], endian)[0]
        exif, _ = _read_ifd(buf, exif_off, endian)
        meta["exif"] = exif
        if 0xA434 in exif:
            meta["lens_model"] = exif[0xA434][2].split(b"\x00", 1)[0].decode("ascii", errors="ignore").rstrip(" ")
        if 0x8827 in exif:
            vals = _unpack_ints(*exif[0x8827], endian)
            if vals:
                meta["iso"] = vals[0]
        if 0x829A in exif:
            vals = _unpack_rationals(*exif[0x829A], endian)
            if vals:
                meta["exposure_s"] = vals[0]
        if 0x829D in exif:
            vals = _unpack_rationals(*exif[0x829D], endian)
            if vals:
                meta["fnumber"] = vals[0]
    if 0x014A in ifd0:
        for sub_off in _unpack_ints(*ifd0[0x014A], endian):
            sub, _ = _read_ifd(buf, sub_off, endian)
            meta["subifds"].append(sub)
            if 0x7310 in sub:
                bl = _unpack_ints(*sub[0x7310], endian)
                if bl:
                    meta["black_level"] = float(np.mean(bl))
            elif 0xC61A in sub:
                bl = _unpack_ints(*sub[0xC61A], endian)
                if bl:
                    meta["black_level"] = float(np.mean(bl))
            if 0x7316 in sub:
                wl = _unpack_ints(*sub[0x7316], endian)
                if wl:
                    meta["white_level"] = float(wl[0])
            elif 0xC61D in sub:
                wl = _unpack_ints(*sub[0xC61D], endian)
                if wl:
                    meta["white_level"] = float(wl[0])
            if 0x7313 in sub:
                wb = _unpack_ints(*sub[0x7313], endian)
                if len(wb) >= 4:
                    meta["wb_rggb"] = wb[:4]
    return meta


def load_raw_frame(path: Path) -> RawFrame:
    buf = path.read_bytes()
    meta = parse_exif_metadata(buf, str(path))

    # 1. Try rawpy if installed (supports compressed ARW as well)
    try:
        import rawpy  # type: ignore

        with rawpy.imread(str(path)) as raw:
            bayer = raw.raw_image_visible.astype(np.uint16, copy=True)
            bl = float(np.mean(raw.black_level_per_channel))
            wl = float(raw.white_level)
            if bl < float(np.percentile(bayer, 95)):
                pat_chars = raw.color_desc.decode("ascii", errors="ignore")
                pat = "".join(pat_chars[raw.raw_pattern[r, c]] for r in range(2) for c in range(2))
                if pat not in ("RGGB", "GRBG", "GBRG", "BGGR"):
                    pat = "RGGB"
                return RawFrame(
                    bayer=bayer,
                    pattern=pat,
                    black_level=bl,
                    white_level=wl,
                    lens_model=meta["lens_model"],
                    camera_model=meta["camera_model"],
                    software=meta["software"],
                    iso=meta["iso"],
                    exposure_s=meta["exposure_s"],
                    fnumber=meta["fnumber"],
                    wb_rggb=meta["wb_rggb"],
                )
    except ImportError:
        pass

    # 2. Pure-Python + NumPy Uncompressed 12/14/16-bit Sony ARW / TIFF reader
    endian = meta["endian"]
    candidates = [meta["ifd0"]] + meta["subifds"]
    best_ifd = None
    best_pixels = 0
    for ifd in candidates:
        if 0x0100 in ifd and 0x0101 in ifd and 0x0111 in ifd:
            w = _unpack_ints(*ifd[0x0100], endian)[0]
            h = _unpack_ints(*ifd[0x0101], endian)[0]
            comp = _unpack_ints(*ifd[0x0103], endian)[0] if 0x0103 in ifd else 1
            bps = _unpack_ints(*ifd[0x0102], endian)[0] if 0x0102 in ifd else 16
            if comp == 1 and bps in (12, 14, 16) and w * h > best_pixels:
                best_pixels = w * h
                best_ifd = ifd
    if best_ifd is None:
        raise RuntimeError(
            f"无法在无 rawpy 环境下解码压缩 RAW：{path.name}。\n"
            f"请使用相机「未压缩 RAW」拍摄标定照片，或在当前 Python 环境中安装 rawpy。"
        )
    w = _unpack_ints(*best_ifd[0x0100], endian)[0]
    h = _unpack_ints(*best_ifd[0x0101], endian)[0]
    strip_offs = _unpack_ints(*best_ifd[0x0111], endian)
    strip_cnts = _unpack_ints(*best_ifd[0x0117], endian) if 0x0117 in best_ifd else [w * h * 2]
    raw_bytes = b"".join(buf[o : o + c] for o, c in zip(strip_offs, strip_cnts))
    if len(raw_bytes) < w * h * 2:
        raise ValueError(f"RAW 像素数据不足：{len(raw_bytes)} < {w * h * 2}")
    dtype = "<u2" if endian == "<" else ">u2"
    bayer = np.frombuffer(raw_bytes[: w * h * 2], dtype=dtype).reshape((h, w))
    pat = "RGGB"
    if 0x828E in best_ifd and len(best_ifd[0x828E][2]) >= 4:
        cmap = {0: "R", 1: "G", 2: "B"}
        p = "".join(cmap.get(b, "G") for b in best_ifd[0x828E][2][:4])
        if p in ("RGGB", "GRBG", "GBRG", "BGGR"):
            pat = p
    bl = meta["black_level"]
    if 0x7310 in best_ifd:
        bl_vals = _unpack_ints(*best_ifd[0x7310], endian)
        if bl_vals:
            bl = float(np.mean(bl_vals))
    elif 0xC61A in best_ifd:
        bl_vals = _unpack_ints(*best_ifd[0xC61A], endian)
        if bl_vals:
            bl = float(np.mean(bl_vals))
    return RawFrame(
        bayer=bayer,
        pattern=pat,
        black_level=bl,
        white_level=meta["white_level"],
        lens_model=meta["lens_model"],
        camera_model=meta["camera_model"],
        software=meta["software"],
        iso=meta["iso"],
        exposure_s=meta["exposure_s"],
        fnumber=meta["fnumber"],
        wb_rggb=meta["wb_rggb"],
    )


def bayer_to_half_rgb(frame: RawFrame) -> np.ndarray:
    """Convert (H, W) Bayer mosaic to linear (H//2, W//2, 3) float64 RGB with BlackLevel subtracted."""
    h = (frame.bayer.shape[0] // 2) * 2
    w = (frame.bayer.shape[1] // 2) * 2
    m = frame.bayer[:h, :w].astype(np.float64) - frame.black_level
    m = np.maximum(m, 0.0)
    c00 = m[0::2, 0::2]
    c01 = m[0::2, 1::2]
    c10 = m[1::2, 0::2]
    c11 = m[1::2, 1::2]
    if frame.pattern == "RGGB":
        r, g, b = c00, 0.5 * (c01 + c10), c11
    elif frame.pattern == "GRBG":
        r, g, b = c01, 0.5 * (c00 + c11), c10
    elif frame.pattern == "GBRG":
        r, g, b = c10, 0.5 * (c00 + c11), c01
    else:
        r, g, b = c11, 0.5 * (c01 + c10), c00
    return np.stack([r, g, b], axis=-1)


def render_preview_jpeg_b64(rgb: np.ndarray, max_dim: int = 960) -> tuple[str, int, int]:
    """Render a fast auto-exposed sRGB JPEG preview (base64 data URI) from half-res linear RGB."""
    h, w, _ = rgb.shape
    scale = min(1.0, max_dim / float(max(h, w)))
    step = max(1, int(round(1.0 / scale)))
    small = rgb[::step, ::step, :].copy()
    # Simple gray-world-ish neutral preview gain (Sony R5 daylight ~ [2.4, 1.0, 1.7])
    small[:, :, 0] *= 2.35
    small[:, :, 2] *= 1.70
    p99 = float(np.percentile(small[:, :, 1], 99.0))
    if p99 > 1e-6:
        small /= p99 * 1.15
    small = np.clip(small, 0.0, 1.0)
    srgb = np.where(small <= 0.0031308, small * 12.92, 1.055 * (small ** (1.0 / 2.4)) - 0.055)
    u8 = np.clip(np.round(srgb * 255.0), 0, 255).astype(np.uint8)
    img = Image.fromarray(u8, mode="RGB")
    buf = io.BytesIO()
    img.save(buf, format="JPEG", quality=84)
    b64 = base64.b64encode(buf.getvalue()).decode("ascii")
    return f"data:image/jpeg;base64,{b64}", w, h


# ---------------------------------------------------------------------------
# Homography & Perspective Geometry (Pure NumPy)
# ---------------------------------------------------------------------------

def solve_homography(src_pts: np.ndarray, dst_pts: np.ndarray) -> np.ndarray:
    """Solve 3x3 homography H mapping src_pts (4,2) -> dst_pts (4,2) via DLT."""
    A = []
    for (x, y), (u, v) in zip(src_pts, dst_pts):
        A.append([-x, -y, -1.0, 0.0, 0.0, 0.0, u * x, u * y, u])
        A.append([0.0, 0.0, 0.0, -x, -y, -1.0, v * x, v * y, v])
    A = np.asarray(A, dtype=np.float64)
    _, _, Vt = np.linalg.svd(A)
    H = Vt[-1].reshape(3, 3)
    if abs(H[2, 2]) > 1e-12:
        H /= H[2, 2]
    return H


def apply_homography(H: np.ndarray, pts: np.ndarray) -> np.ndarray:
    """Map (N, 2) points through 3x3 homography H."""
    p = np.asarray(pts, dtype=np.float64)
    ones = np.ones((p.shape[0], 1), dtype=np.float64)
    hom = np.hstack([p, ones]) @ H.T
    return hom[:, :2] / np.maximum(np.abs(hom[:, 2:3]), 1e-12) * np.sign(hom[:, 2:3] + 1e-18)


def quad_area(pts: np.ndarray) -> float:
    x = pts[:, 0]
    y = pts[:, 1]
    return 0.5 * abs(float(np.dot(x, np.roll(y, -1)) - np.dot(y, np.roll(x, -1))))


def order_quad_cw(pts: np.ndarray) -> np.ndarray:
    """Order 4 points consistently as [TL, TR, BR, BL] by angle around centroid."""
    pts = np.asarray(pts, dtype=np.float64)
    c = pts.mean(axis=0)
    angles = np.arctan2(pts[:, 1] - c[1], pts[:, 0] - c[0])
    order = np.argsort(angles)
    ordered = pts[order]
    # Rotate so index 0 has smallest x + y (top-left)
    tl_idx = int(np.argmin(ordered[:, 0] + ordered[:, 1]))
    return np.roll(ordered, -tl_idx, axis=0)


# ---------------------------------------------------------------------------
# 4-Corner Concentric Square Fiducial Detector (Pure NumPy)
# ---------------------------------------------------------------------------

def _scan_1d_finder_runs(line_bool: np.ndarray) -> list[tuple[float, float]]:
    """Find QR-style B-W-B-W-B (dark-bright-dark-bright-dark -> wait: in our chart
    the marker is bright-dark-bright-dark-bright surrounded by dark!).
    So pattern is: (0) 1 0 1 0 1 (0), i.e., 5 alternating runs starting with 1 (bright):
      r0=bright_border (2.4mm), r1=dark_ring (2.3mm), r2=bright_center (3.6mm),
      r3=dark_ring (2.3mm), r4=bright_border (2.4mm).
    Returns list of (center_pos, total_width).
    """
    if line_bool.size < 10:
        return []
    # Run-length encode boolean array
    changes = np.flatnonzero(line_bool[1:] != line_bool[:-1]) + 1
    starts = np.concatenate(([0], changes))
    ends = np.concatenate((changes, [line_bool.size]))
    lengths = ends - starts
    vals = line_bool[starts]
    n = len(vals)
    hits: list[tuple[float, float]] = []
    # We need 5 consecutive runs: vals[i..i+4] == [1, 0, 1, 0, 1]
    for i in range(n - 4):
        if vals[i] and (not vals[i + 1]) and vals[i + 2] and (not vals[i + 3]) and vals[i + 4]:
            r0, r1, r2, r3, r4 = (
                float(lengths[i]),
                float(lengths[i + 1]),
                float(lengths[i + 2]),
                float(lengths[i + 3]),
                float(lengths[i + 4]),
            )
            total = r0 + r1 + r2 + r3 + r4
            if total < 7.0 or total > line_bool.size * 0.25:
                continue
            # Expected proportions of total (13.0 mm):
            # r0≈0.185, r1≈0.177, r2≈0.277, r3≈0.177, r4≈0.185
            # Allow generous perspective & quantization tolerance
            unit = total / 13.0
            if (
                0.7 * unit <= r0 <= 4.5 * unit
                and 0.7 * unit <= r4 <= 4.5 * unit
                and 0.7 * unit <= r1 <= 4.2 * unit
                and 0.7 * unit <= r3 <= 4.2 * unit
                and 1.2 * unit <= r2 <= 6.2 * unit
                and max(r0, r4) <= 2.3 * min(r0, r4)
                and max(r1, r3) <= 2.3 * min(r1, r3)
            ):
                center = starts[i + 2] + 0.5 * r2
                hits.append((center, total))
    return hits


def _verify_marker_2d(gray: np.ndarray, cx: float, cy: float, size: float) -> float:
    """Score a candidate concentric square marker at (cx, cy) with outer width `size`.
    Returns contrast score (>0 if valid concentric bright-dark-bright-dark ring)."""
    h, w = gray.shape
    half = size * 0.5
    if cx - half * 1.2 < 0 or cx + half * 1.2 >= w or cy - half * 1.2 < 0 or cy + half * 1.2 >= h:
        return 0.0
    # Sample 4 concentric Chebyshev (square) shells:
    #   inner bright:  r in [0.00, 0.22] * half  (center 3.6/13 = 0.277)
    #   dark ring:     r in [0.38, 0.55] * half  (3.6..8.2 / 13 = 0.277..0.631)
    #   outer bright:  r in [0.72, 0.90] * half  (8.2..13.0 / 13 = 0.631..1.0)
    #   outer dark:    r in [1.12, 1.32] * half  (surround)
    x0 = max(0, int(math.floor(cx - half * 1.35)))
    x1 = min(w, int(math.ceil(cx + half * 1.35)) + 1)
    y0 = max(0, int(math.floor(cy - half * 1.35)))
    y1 = min(h, int(math.ceil(cy + half * 1.35)) + 1)
    patch = gray[y0:y1, x0:x1]
    yy, xx = np.mgrid[y0:y1, x0:x1]
    r_inf = np.maximum(np.abs(xx - cx), np.abs(yy - cy)) / max(half, 1.0)

    m_in = r_inf <= 0.24
    m_dk = (r_inf >= 0.36) & (r_inf <= 0.56)
    m_ob = (r_inf >= 0.70) & (r_inf <= 0.92)
    m_su = (r_inf >= 1.12) & (r_inf <= 1.32)
    if m_in.sum() < 2 or m_dk.sum() < 4 or m_ob.sum() < 8 or m_su.sum() < 8:
        return 0.0

    v_in = float(np.median(patch[m_in]))
    v_dk = float(np.median(patch[m_dk]))
    v_ob = float(np.median(patch[m_ob]))
    v_su = float(np.median(patch[m_su]))

    # Must satisfy: bright center & bright outer ring significantly brighter than dark ring & surround
    bright_min = min(v_in, v_ob)
    dark_max = max(v_dk, v_su)
    if bright_min <= dark_max * 1.35:
        return 0.0
    # Center and outer ring should have similar reflectance
    if max(v_in, v_ob) > min(v_in, v_ob) * 2.2:
        return 0.0
    return (bright_min - dark_max) / max(bright_min, 1e-6)


def _refine_marker_center(gray: np.ndarray, cx: float, cy: float, size: float) -> tuple[float, float]:
    """Refine center of the bright inner square to sub-pixel precision."""
    h, w = gray.shape
    rad = max(2, int(round(size * 0.22)))
    x0 = max(0, int(round(cx)) - rad)
    x1 = min(w, int(round(cx)) + rad + 1)
    y0 = max(0, int(round(cy)) - rad)
    y1 = min(h, int(round(cy)) + rad + 1)
    sub = gray[y0:y1, x0:x1]
    if sub.size == 0:
        return cx, cy
    thr = float(np.min(sub)) + 0.5 * (float(np.max(sub)) - float(np.min(sub)))
    wt = np.maximum(sub - thr, 0.0)
    s = float(wt.sum())
    if s <= 1e-9:
        return cx, cy
    yy, xx = np.mgrid[y0:y1, x0:x1]
    return float((xx * wt).sum() / s), float((yy * wt).sum() / s)


def _auto_orient_quad(rgb: np.ndarray, quad_cw: np.ndarray) -> tuple[np.ndarray, float]:
    """Test all 4 cyclic rotations of a CW quad and pick the one matching:
    TL=Gray18, TR=Red, BL=Green, BR=Blue.
    Returns (oriented_quad [TL, TR, BR, BL], orientation_confidence).
    """
    canon = np.array([[0.0, 0.0], [1.0, 0.0], [1.0, 1.0], [0.0, 1.0]], dtype=np.float64)
    best_score = -1e9
    best_quad = quad_cw
    h, w, _ = rgb.shape

    for rot in range(4):
        q = np.roll(quad_cw, -rot, axis=0)
        H = solve_homography(canon, q)
        # Sample small 5x5 grid in each patch center
        p_rgb = {}
        ok = True
        for name, (u0, v0, u1, v1) in PATCH_BOXES_UV.items():
            us = np.linspace(u0, u1, 5)
            vs = np.linspace(v0, v1, 5)
            uu, vv = np.meshgrid(us, vs)
            pts = apply_homography(H, np.stack([uu.ravel(), vv.ravel()], axis=-1))
            xs = np.clip(np.round(pts[:, 0]).astype(int), 0, w - 1)
            ys = np.clip(np.round(pts[:, 1]).astype(int), 0, h - 1)
            med = np.median(rgb[ys, xs, :], axis=0)
            if med[1] <= 1e-6:
                ok = False
                break
            p_rgb[name] = med
        if not ok:
            continue
        # Normalized chromaticity relative to Gray18 (eliminates lens/illuminant WB!)
        g_ref = np.maximum(p_rgb["gray18"], 1e-6)
        r_n = p_rgb["red"] / g_ref
        g_n = p_rgb["green"] / g_ref
        b_n = p_rgb["blue"] / g_ref

        # Red patch should have R >> G, B; Green patch G >> R, B; Blue patch B >> R, G
        score = (
            (r_n[0] / max(r_n[1], 1e-4) - 1.0)
            + (g_n[1] / max(0.5 * (g_n[0] + g_n[2]), 1e-4) - 1.0)
            + (b_n[2] / max(b_n[1], 1e-4) - 1.0)
        )
        if score > best_score:
            best_score = score
            best_quad = q
    return best_quad, float(best_score)


def detect_chart_quad(rgb: np.ndarray) -> dict:
    """Detect the 4 fiducial marker centers [TL, TR, BR, BL] in half-res linear RGB coordinates.

    Returns dict:
      corners: [[x,y], [x,y], [x,y], [x,y]] in half-res RGB coords (TL, TR, BR, BL)
      method: 'fiducial_4corner' | 'bbox_fallback'
      confidence: float
      candidates_found: int
    """
    h, w, _ = rgb.shape
    lum = rgb[:, :, 1]  # Linear G channel
    target_w = 900.0
    step = max(1, int(round(max(h, w) / target_w)))
    small = lum[::step, ::step]
    sh, sw = small.shape

    # Mild gamma compression for stable adaptive thresholding across dark/bright lighting
    p99 = float(np.percentile(small, 99.5))
    gray = np.sqrt(np.clip(small / max(p99, 1e-6), 0.0, 1.0))

    # Try multiple global/percentile thresholds so markers are found even under bright or dark backgrounds
    raw_hits: list[tuple[float, float, float]] = []  # (x, y, size)
    for q_low, q_hi, alpha in ((10, 95, 0.35), (10, 95, 0.50), (5, 98, 0.25), (20, 95, 0.60)):
        lo = float(np.percentile(gray, q_low))
        hi = float(np.percentile(gray, q_hi))
        if hi <= lo + 0.05:
            continue
        thr = lo + alpha * (hi - lo)
        bw = gray > thr
        # Scan every 2nd row
        for y in range(2, sh - 2, 2):
            for cx, sz in _scan_1d_finder_runs(bw[y, :]):
                ix = int(round(cx))
                if 2 <= ix < sw - 2:
                    # Confirm vertical run at same x
                    vhits = _scan_1d_finder_runs(bw[:, ix])
                    for cy, vsz in vhits:
                        if abs(cy - y) <= sz * 0.35 and 0.6 <= (sz / max(vsz, 1e-6)) <= 1.65:
                            raw_hits.append((cx, cy, 0.5 * (sz + vsz)))

    # Cluster nearby hits
    clusters: list[dict] = []
    for cx, cy, sz in raw_hits:
        merged = False
        for cl in clusters:
            dist = math.hypot(cx - cl["x"], cy - cl["y"])
            if dist <= max(6.0, 0.45 * cl["s"]):
                n = cl["n"]
                cl["x"] = (cl["x"] * n + cx) / (n + 1)
                cl["y"] = (cl["y"] * n + cy) / (n + 1)
                cl["s"] = (cl["s"] * n + sz) / (n + 1)
                cl["n"] = n + 1
                merged = True
                break
        if not merged:
            clusters.append({"x": cx, "y": cy, "s": sz, "n": 1})

    # Score each cluster with 2D concentric square ring check + subpixel center refinement
    valid: list[dict] = []
    for cl in clusters:
        if cl["n"] < 2:
            continue
        score = _verify_marker_2d(gray, cl["x"], cl["y"], cl["s"])
        if score > 0.18:
            rx, ry = _refine_marker_center(gray, cl["x"], cl["y"], cl["s"])
            valid.append({
                "x": rx * step,
                "y": ry * step,
                "s": cl["s"] * step,
                "score": score * math.log1p(cl["n"]),
            })

    valid.sort(key=lambda d: d["score"], reverse=True)
    top = valid[:12]

    # Pick the best 4-marker convex quad matching the chart geometry
    best_quad = None
    best_quad_score = -1.0
    if len(top) >= 4:
        from itertools import combinations

        for combo in combinations(range(len(top)), 4):
            pts = np.array([[top[i]["x"], top[i]["y"]] for i in combo], dtype=np.float64)
            sizes = np.array([top[i]["s"] for i in combo], dtype=np.float64)
            # Similar marker sizes (allow perspective up to 2.2x)
            if sizes.max() > sizes.min() * 2.2:
                continue
            q = order_quad_cw(pts)
            # Check convexity via cross products
            edges = np.roll(q, -1, axis=0) - q
            cross = edges[:, 0] * np.roll(edges[:, 1], -1) - edges[:, 1] * np.roll(edges[:, 0], -1)
            if not (np.all(cross > 0) or np.all(cross < 0)):
                continue
            area = quad_area(q)
            if area < (w * h) * 0.02:
                continue
            # Side lengths
            lens = np.linalg.norm(edges, axis=1)
            w_avg = 0.5 * (lens[0] + lens[2])
            h_avg = 0.5 * (lens[1] + lens[3])
            if min(w_avg, h_avg) < 10.0:
                continue
            ar = max(w_avg, h_avg) / min(w_avg, h_avg)
            if not (0.85 <= ar <= 2.4):
                continue
            # Marker size relative to chart span (~13 / 264.32 = 0.049 of long side)
            long_side = max(w_avg, h_avg)
            rel_sz = float(sizes.mean()) / long_side
            if not (0.022 <= rel_sz <= 0.11):
                continue
            ar_pen = abs(ar - CHART_ASPECT) / CHART_ASPECT
            q_score = sum(top[i]["score"] for i in combo) * (1.0 / (1.0 + 2.0 * ar_pen))
            if q_score > best_quad_score:
                best_quad_score = q_score
                best_quad = q

    if best_quad is not None:
        oriented, orient_conf = _auto_orient_quad(rgb, best_quad)
        return {
            "corners": [[round(float(x), 2), round(float(y), 2)] for x, y in oriented],
            "method": "fiducial_4corner",
            "confidence": round(min(1.0, max(0.0, orient_conf / 3.0)), 3),
            "candidates_found": len(valid),
        }

    # Fallback: bright-region bounding box (with inset to fiducial frame)
    p95 = float(np.percentile(small, 95))
    p10 = float(np.percentile(small, 10))
    if p95 > p10 * 1.5 and p95 > 10.0:
        mask = small > (p10 + 0.25 * (p95 - p10))
        my, mx = max(1, sh // 50), max(1, sw // 50)
        mask[:my, :] = mask[-my:, :] = mask[:, :mx] = mask[:, -mx:] = False
        ys, xs = np.nonzero(mask)
        if len(xs) >= 64:
            x0, x1 = float(np.percentile(xs, 2) * step), float(np.percentile(xs, 98) * step)
            y0, y1 = float(np.percentile(ys, 2) * step), float(np.percentile(ys, 98) * step)
            if (x1 - x0) >= w * 0.2 and (y1 - y0) >= h * 0.2:
                q = np.array([[x0, y0], [x1, y0], [x1, y1], [x0, y1]], dtype=np.float64)
                oriented, orient_conf = _auto_orient_quad(rgb, q)
                return {
                    "corners": [[round(float(x), 2), round(float(y), 2)] for x, y in oriented],
                    "method": "bbox_fallback",
                    "confidence": round(min(0.6, max(0.0, orient_conf / 4.0)), 3),
                    "candidates_found": len(valid),
                }

    # Ultimate fallback: centered 70% frame
    q = np.array([
        [w * 0.15, h * 0.15],
        [w * 0.85, h * 0.15],
        [w * 0.85, h * 0.85],
        [w * 0.15, h * 0.85],
    ], dtype=np.float64)
    return {
        "corners": [[round(float(x), 2), round(float(y), 2)] for x, y in q],
        "method": "center_fallback",
        "confidence": 0.1,
        "candidates_found": len(valid),
    }


# ---------------------------------------------------------------------------
# Perspective-Accurate Patch Sampling & Calibration Solver
# ---------------------------------------------------------------------------

def sample_patches_from_quad(
    rgb: np.ndarray,
    corners: list[list[float]],
    white_level: float,
    black_level: float,
    grid_n: int = 40,
) -> dict[str, dict]:
    """Sample all 4 patches using exact homography from [TL, TR, BR, BL] fiducial corners."""
    h, w, _ = rgb.shape
    canon = np.array([[0.0, 0.0], [1.0, 0.0], [1.0, 1.0], [0.0, 1.0]], dtype=np.float64)
    dst = np.asarray(corners, dtype=np.float64)
    H = solve_homography(canon, dst)

    sat_thr = (white_level - black_level) * 0.92
    out: dict[str, dict] = {}
    for name, (u0, v0, u1, v1) in PATCH_BOXES_UV.items():
        us = np.linspace(u0, u1, grid_n)
        vs = np.linspace(v0, v1, grid_n)
        uu, vv = np.meshgrid(us, vs)
        pts = apply_homography(H, np.stack([uu.ravel(), vv.ravel()], axis=-1))
        xs = np.clip(np.round(pts[:, 0]).astype(int), 0, w - 1)
        ys = np.clip(np.round(pts[:, 1]).astype(int), 0, h - 1)
        samples = rgb[ys, xs, :]  # (N, 3)

        # Trimmed mean (middle 80% per channel to reject dust / hot pixels / glare specks)
        lo_idx = int(len(samples) * 0.10)
        hi_idx = max(lo_idx + 1, int(len(samples) * 0.90))
        sorted_s = np.sort(samples, axis=0)
        tmean = sorted_s[lo_idx:hi_idx, :].mean(axis=0)
        med = np.median(samples, axis=0)
        p99 = np.percentile(samples, 99, axis=0)
        clipped = bool(np.any(p99 >= sat_thr))

        # Project the 4 polygon vertices of the sampling ROI for UI overlay
        roi_uv = np.array([[u0, v0], [u1, v0], [u1, v1], [u0, v1]], dtype=np.float64)
        roi_xy = apply_homography(H, roi_uv)

        r, g, b = float(tmean[0]), float(tmean[1]), float(tmean[2])
        out[name] = {
            "label": PATCH_LABELS[name],
            "R": round(r, 2),
            "G": round(g, 2),
            "B": round(b, 2),
            "R_median": round(float(med[0]), 2),
            "G_median": round(float(med[1]), 2),
            "B_median": round(float(med[2]), 2),
            "R_over_G": round(r / g, 5) if g > 1e-6 else 0.0,
            "B_over_G": round(b / g, 5) if g > 1e-6 else 0.0,
            "clipped": clipped,
            "level_pct": round((g / max(1.0, white_level - black_level)) * 100.0, 2),
            "roi_poly": [[round(float(x), 1), round(float(y), 1)] for x, y in roi_xy],
        }
    return out


def solve_calibration(
    ref_frame: RawFrame,
    tgt_frame: RawFrame,
    ref_corners: list[list[float]] | None = None,
    tgt_corners: list[list[float]] | None = None,
    ref_r_q8: int = LWB_GAIN_UNITY,
    ref_b_q8: int = LWB_GAIN_UNITY,
) -> dict:
    """Compute per-lens WB calibration from Reference RAW + Target RAW."""
    ref_rgb = bayer_to_half_rgb(ref_frame)
    tgt_rgb = bayer_to_half_rgb(tgt_frame)

    if ref_corners is None:
        ref_det = detect_chart_quad(ref_rgb)
        ref_corners = ref_det["corners"]
    else:
        ref_det = {"corners": ref_corners, "method": "manual", "confidence": 1.0, "candidates_found": 4}

    if tgt_corners is None:
        tgt_det = detect_chart_quad(tgt_rgb)
        tgt_corners = tgt_det["corners"]
    else:
        tgt_det = {"corners": tgt_corners, "method": "manual", "confidence": 1.0, "candidates_found": 4}

    ref_p = sample_patches_from_quad(ref_rgb, ref_corners, ref_frame.white_level, ref_frame.black_level)
    tgt_p = sample_patches_from_quad(tgt_rgb, tgt_corners, tgt_frame.white_level, tgt_frame.black_level)

    g_ref = ref_p["gray18"]
    g_tgt = tgt_p["gray18"]
    if g_ref["G"] <= 1.0 or g_tgt["G"] <= 1.0 or g_ref["R_over_G"] <= 0 or g_ref["B_over_G"] <= 0:
        raise ValueError("18% 灰块信号过低或无效，请检查色卡定位或曝光。")

    # Verified Sony ILCE-7RM5 v4.80 CP physics: k_out = round(k_preset * lens_X / 256)
    ratio_r = g_ref["R_over_G"] / g_tgt["R_over_G"]
    ratio_b = g_ref["B_over_G"] / g_tgt["B_over_G"]
    lens_r_exact = ref_r_q8 * ratio_r
    lens_b_exact = ref_b_q8 * ratio_b
    lens_r_q8 = int(round(lens_r_exact))
    lens_b_q8 = int(round(lens_b_exact))

    warnings: list[str] = []
    if not (LWB_CP_LEGAL_MIN <= lens_r_q8 <= LWB_CP_LEGAL_MAX):
        warnings.append(
            f"R_Q8={lens_r_q8} 超出 Sony CP 合法区间 [{LWB_CP_LEGAL_MIN}, {LWB_CP_LEGAL_MAX}]，机内将被重置为 256。"
        )
    if not (LWB_CP_LEGAL_MIN <= lens_b_q8 <= LWB_CP_LEGAL_MAX):
        warnings.append(
            f"B_Q8={lens_b_q8} 超出 Sony CP 合法区间 [{LWB_CP_LEGAL_MIN}, {LWB_CP_LEGAL_MAX}]，机内将被重置为 256。"
        )
    for tag, pmap in (("目标(基准) RAW", ref_p), ("待矫正 RAW", tgt_p)):
        for pname, p in pmap.items():
            if p["clipped"]:
                warnings.append(f"{tag} 的 {p['label']} 存在高光溢出（>92% 满阱），建议降曝 0.5-1 EV 重拍。")
        if pmap["gray18"]["level_pct"] < 3.0:
            warnings.append(f"{tag} 的 18% 灰块偏暗（{pmap['gray18']['level_pct']:.1f}% 满阱），信噪比偏低。")
    if ref_det["method"] != "fiducial_4corner" and ref_det["method"] != "manual":
        warnings.append("目标(基准) RAW 未检测到全部 4 个角定位标，已退回外框估测，建议拖动角点微调。")
    if tgt_det["method"] != "fiducial_4corner" and tgt_det["method"] != "manual":
        warnings.append("待矫正 RAW 未检测到全部 4 个角定位标，已退回外框估测，建议拖动角点微调。")

    # Verify all 4 patches before vs after applying (lens_r_q8, lens_b_q8)
    eff_r = lens_r_q8 / float(ref_r_q8)
    eff_b = lens_b_q8 / float(ref_b_q8)
    patches_check = {}
    for pname in ("gray18", "red", "green", "blue"):
        r_ref = ref_p[pname]["R_over_G"]
        b_ref = ref_p[pname]["B_over_G"]
        r_before = tgt_p[pname]["R_over_G"]
        b_before = tgt_p[pname]["B_over_G"]
        r_after = r_before * eff_r
        b_after = b_before * eff_b
        patches_check[pname] = {
            "label": PATCH_LABELS[pname],
            "ref_rg": round(r_ref, 4),
            "tgt_rg_before": round(r_before, 4),
            "tgt_rg_after": round(r_after, 4),
            "err_r_before_pct": round((r_before - r_ref) / max(1e-6, r_ref) * 100.0, 2),
            "err_r_after_pct": round((r_after - r_ref) / max(1e-6, r_ref) * 100.0, 2),
            "ref_bg": round(b_ref, 4),
            "tgt_bg_before": round(b_before, 4),
            "tgt_bg_after": round(b_after, 4),
            "err_b_before_pct": round((b_before - b_ref) / max(1e-6, b_ref) * 100.0, 2),
            "err_b_after_pct": round((b_after - b_ref) / max(1e-6, b_ref) * 100.0, 2),
        }

    return {
        "ref_meta": ref_frame.meta_dict(),
        "tgt_meta": tgt_frame.meta_dict(),
        "ref_detect": ref_det,
        "tgt_detect": tgt_det,
        "ref_patches": ref_p,
        "tgt_patches": tgt_p,
        "lens_model": tgt_frame.lens_model,
        "lens_r_q8": lens_r_q8,
        "lens_b_q8": lens_b_q8,
        "lens_r_exact": round(lens_r_exact, 3),
        "lens_b_exact": round(lens_b_exact, 3),
        "wb_mul_r": round(lens_r_q8 / 256.0, 4),
        "wb_mul_b": round(lens_b_q8 / 256.0, 4),
        "in_cp_legal_range": (
            LWB_CP_LEGAL_MIN <= lens_r_q8 <= LWB_CP_LEGAL_MAX
            and LWB_CP_LEGAL_MIN <= lens_b_q8 <= LWB_CP_LEGAL_MAX
        ),
        "patches_check": patches_check,
        "warnings": warnings,
    }


def main() -> None:
    parser = argparse.ArgumentParser(description="Sony R5 4.80+ 带定位标四色卡白平衡校准 CLI")
    parser.add_argument("--ref", type=Path, required=True, help="目标(基准)镜头 RAW (.ARW)")
    parser.add_argument("--target", type=Path, required=True, help="待矫正镜头 RAW (.ARW)")
    parser.add_argument("--lens-name", type=str, default=None, help="覆盖 EXIF LensModel")
    parser.add_argument("--out", type=Path, default=None, help="输出 LENSWB.BIN 路径")
    parser.add_argument("--append", action="store_true", help="追加/更新已有 LENSWB.BIN")
    args = parser.parse_args()

    ref_f = load_raw_frame(args.ref)
    tgt_f = load_raw_frame(args.target)
    res = solve_calibration(ref_f, tgt_f)
    lens_name = normalize_lens_name(args.lens_name or res["lens_model"])

    if args.out:
        entries: list[LensWBEntry] = []
        if args.append and args.out.exists() and args.out.stat().st_size > 0:
            entries = [e for e in decode_lenswb_bin(args.out.read_bytes()) if e.lens_model != lens_name]
        entries.append(LensWBEntry(lens_name, res["lens_r_q8"], res["lens_b_q8"]))
        blob = encode_lenswb_bin(entries)
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_bytes(blob)
        res["output_bin"] = str(args.out)
        res["output_bytes"] = len(blob)
        res["output_entries"] = len(entries)

    print(json.dumps(res, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
