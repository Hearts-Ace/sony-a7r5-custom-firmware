#!/usr/bin/env python3
"""Sony ILCE-7RM5 (4.79) Per-Lens WB Calibration Solver & LENSWB.BIN Packager.

Subcommands:
  calibrate  Solve (lens_r_q8, lens_b_q8) from Reference + Target RAW pair and write/update LENSWB.BIN
  pack       Build LENSWB.BIN directly from CLI entries or CSV (max 10 lenses)
  clear      Create a 0-byte LENSWB.BIN (cold-boot SD clears eMMC table)
  inspect    Verify and dump an existing LENSWB.BIN

Physics (verified on-camera with ILCE-7RM5 v4.80 DSC02413..DSC02416):
  CP MULTIPLIES preset WB multipliers by (lens_X / 256):
      k_out = round(k_preset * lens_X / 256)
  Therefore, for a target lens vs. reference lens under the same illuminant:
      lens_R_q8 = round(ref_R_q8 * (R_ref / G_ref) / (R_tgt / G_tgt))
      lens_B_q8 = round(ref_B_q8 * (B_ref / G_ref) / (B_tgt / G_tgt))
  Higher lens_R_q8 boosts R (warmer); higher lens_B_q8 boosts B (cooler/whiter).
"""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import argparse
import csv
import json
import struct
import sys
import zlib
import numpy as np

LWB_MAGIC = b'LWBC'
LWB_VERSION = 1
LWB_ENTRY_SIZE = 68
LWB_HEADER_SIZE = 16
LWB_MAX_ENTRIES = 10
LWB_NAME_LEN = 64
LWB_GAIN_MIN = 180
LWB_GAIN_MAX = 350
LWB_GAIN_UNITY = 256

# Patch normalized centers within the chart frame (matching generate_chart.py)
PATCH_CENTERS = {
    'gray18': (0.295, 0.295),
    'red':    (0.705, 0.295),
    'green':  (0.295, 0.705),
    'blue':   (0.705, 0.705),
}


# ---------------------------------------------------------------------------
# LENSWB.BIN binary format (matches common/r5_lenswb_proto.h & ap/r5_lenswb.c)
# ---------------------------------------------------------------------------

@dataclass
class LensWBEntry:
    lens_model: str
    lens_r_q8: int
    lens_b_q8: int


def normalize_lens_name(name: str) -> str:
    s = name.split('\x00', 1)[0].rstrip(' ')
    if not s:
        raise ValueError('LensModel 不能为空')
    raw = s.encode('ascii')
    if len(raw) > LWB_NAME_LEN:
        raise ValueError(f'LensModel 超过 {LWB_NAME_LEN} 字节：{s!r}')
    if any(b < 0x20 or b >= 0x7f for b in raw):
        raise ValueError(f'LensModel 包含非法非打印 ASCII 字符：{s!r}')
    return s


def validate_gain(val: int, label: str) -> int:
    iv = int(val)
    if not (LWB_GAIN_MIN <= iv <= LWB_GAIN_MAX):
        raise ValueError(f'{label}={iv} 超出固件安全区间 [{LWB_GAIN_MIN}, {LWB_GAIN_MAX}]')
    return iv


def encode_lenswb_bin(entries: list[LensWBEntry]) -> bytes:
    if len(entries) > LWB_MAX_ENTRIES:
        raise ValueError(f'镜头数量 {len(entries)} 超过上限 {LWB_MAX_ENTRIES}')
    seen = set()
    body = bytearray()
    for e in entries:
        name = normalize_lens_name(e.lens_model)
        if name in seen:
            raise ValueError(f'重复的镜头型号：{name!r}')
        seen.add(name)
        r_q8 = validate_gain(e.lens_r_q8, 'lens_r_q8')
        b_q8 = validate_gain(e.lens_b_q8, 'lens_b_q8')
        name_bytes = name.encode('ascii').ljust(LWB_NAME_LEN, b'\x00')
        body += name_bytes + struct.pack('<HH', r_q8, b_q8)
    crc = zlib.crc32(body) & 0xffffffff
    header = struct.pack('<4sHHHHI', LWB_MAGIC, LWB_VERSION, LWB_ENTRY_SIZE, len(entries), 0, crc)
    return header + bytes(body)


def decode_lenswb_bin(data: bytes) -> list[LensWBEntry]:
    if len(data) == 0:
        return []
    if len(data) < LWB_HEADER_SIZE or len(data) > LWB_HEADER_SIZE + LWB_MAX_ENTRIES * LWB_ENTRY_SIZE:
        raise ValueError(f'文件长度异常：{len(data)} B')
    magic, ver, entry_sz, count, reserved, crc = struct.unpack_from('<4sHHHHI', data, 0)
    if magic != LWB_MAGIC or ver != LWB_VERSION or entry_sz != LWB_ENTRY_SIZE or reserved != 0:
        raise ValueError(f'文件头校验失败：magic={magic!r} ver={ver} entry_sz={entry_sz} reserved={reserved}')
    if count > LWB_MAX_ENTRIES:
        raise ValueError(f'条目数 {count} 超过上限 {LWB_MAX_ENTRIES}')
    expected = LWB_HEADER_SIZE + count * LWB_ENTRY_SIZE
    if len(data) != expected:
        raise ValueError(f'文件长度不匹配：实际 {len(data)} B，期望 {expected} B')
    calc_crc = zlib.crc32(data[LWB_HEADER_SIZE:]) & 0xffffffff
    if calc_crc != crc:
        raise ValueError(f'CRC32 不匹配：文件 0x{crc:08x} != 计算 0x{calc_crc:08x}')
    entries: list[LensWBEntry] = []
    for i in range(count):
        off = LWB_HEADER_SIZE + i * LWB_ENTRY_SIZE
        raw_name = data[off:off + LWB_NAME_LEN]
        r_q8, b_q8 = struct.unpack_from('<HH', data, off + LWB_NAME_LEN)
        name = normalize_lens_name(raw_name.decode('ascii'))
        validate_gain(r_q8, 'lens_r_q8')
        validate_gain(b_q8, 'lens_b_q8')
        entries.append(LensWBEntry(name, r_q8, b_q8))
    return entries


# ---------------------------------------------------------------------------
# Pure-Python + NumPy TIFF/EXIF/ARW Reader (with optional rawpy fallback)
# ---------------------------------------------------------------------------

@dataclass
class RawFrame:
    bayer: np.ndarray      # (H, W) uint16 linear Bayer mosaic
    pattern: str           # 'RGGB', 'GRBG', 'GBRG', 'BGGR'
    black_level: float
    white_level: float
    lens_model: str
    iso: int | None = None
    exposure_s: float | None = None
    fnumber: float | None = None


def _read_ifd(buf: bytes, offset: int, endian: str) -> tuple[dict[int, tuple[int, int, bytes]], int]:
    if offset <= 0 or offset + 2 > len(buf):
        return {}, 0
    count = struct.unpack_from(endian + 'H', buf, offset)[0]
    entries = {}
    pos = offset + 2
    type_sizes = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 6: 1, 7: 1, 8: 2, 9: 4, 10: 8, 11: 4, 12: 8}
    for _ in range(count):
        if pos + 12 > len(buf):
            break
        tag, typ, cnt = struct.unpack_from(endian + 'HHI', buf, pos)
        val_field = buf[pos + 8:pos + 12]
        sz = type_sizes.get(typ, 1) * cnt
        if sz <= 4:
            raw_val = val_field[:sz]
        else:
            val_off = struct.unpack_from(endian + 'I', val_field, 0)[0]
            raw_val = buf[val_off:val_off + sz] if val_off + sz <= len(buf) else b''
        entries[tag] = (typ, cnt, raw_val)
        pos += 12
    next_ifd = struct.unpack_from(endian + 'I', buf, pos)[0] if pos + 4 <= len(buf) else 0
    return entries, next_ifd


def _unpack_ints(typ: int, cnt: int, raw: bytes, endian: str) -> list[int]:
    fmt_map = {1: 'B', 3: 'H', 4: 'I', 6: 'b', 8: 'h', 9: 'i'}
    if typ not in fmt_map or not raw:
        return []
    f = fmt_map[typ]
    step = struct.calcsize(f)
    n = min(cnt, len(raw) // step)
    return list(struct.unpack_from(endian + f'{n}{f}', raw, 0))


def _unpack_rationals(typ: int, cnt: int, raw: bytes, endian: str) -> list[float]:
    if typ not in (5, 10) or len(raw) < 8:
        return []
    f = 'II' if typ == 5 else 'ii'
    out = []
    for i in range(min(cnt, len(raw) // 8)):
        num, den = struct.unpack_from(endian + f, raw, i * 8)
        out.append(num / den if den else 0.0)
    return out


def parse_exif_metadata(path: Path) -> dict:
    buf = path.read_bytes()
    if len(buf) < 8 or buf[:2] not in (b'II', b'MM'):
        raise ValueError(f'不是有效的 TIFF/ARW 文件：{path}')
    endian = '<' if buf[:2] == b'II' else '>'
    ifd0_off = struct.unpack_from(endian + 'I', buf, 4)[0]
    ifd0, _ = _read_ifd(buf, ifd0_off, endian)
    meta = {
        'endian': endian,
        'ifd0': ifd0,
        'subifds': [],
        'exif': {},
        'lens_model': '',
        'black_level': 512.0,
        'white_level': 16383.0,
        'iso': None,
        'exposure_s': None,
        'fnumber': None,
    }
    if 0x8769 in ifd0:  # ExifIFD
        exif_off = _unpack_ints(*ifd0[0x8769], endian)[0]
        exif, _ = _read_ifd(buf, exif_off, endian)
        meta['exif'] = exif
        if 0xA434 in exif:  # LensModel
            meta['lens_model'] = exif[0xA434][2].split(b'\x00', 1)[0].decode('ascii', errors='ignore').rstrip(' ')
        if 0x8827 in exif:
            vals = _unpack_ints(*exif[0x8827], endian)
            if vals:
                meta['iso'] = vals[0]
        if 0x829A in exif:
            vals = _unpack_rationals(*exif[0x829A], endian)
            if vals:
                meta['exposure_s'] = vals[0]
        if 0x829D in exif:
            vals = _unpack_rationals(*exif[0x829D], endian)
            if vals:
                meta['fnumber'] = vals[0]
    if 0x014A in ifd0:  # SubIFDs
        for sub_off in _unpack_ints(*ifd0[0x014A], endian):
            sub, _ = _read_ifd(buf, sub_off, endian)
            meta['subifds'].append(sub)
            if 0x7310 in sub:  # Sony BlackLevel2
                bl = _unpack_ints(*sub[0x7310], endian)
                if bl:
                    meta['black_level'] = float(np.mean(bl))
            elif 0xC61A in sub:  # DNG BlackLevel
                bl = _unpack_ints(*sub[0xC61A], endian)
                if bl:
                    meta['black_level'] = float(np.mean(bl))
            if 0x7316 in sub:  # WhiteLevel
                wl = _unpack_ints(*sub[0x7316], endian)
                if wl:
                    meta['white_level'] = float(wl[0])
            elif 0xC61D in sub:
                wl = _unpack_ints(*sub[0xC61D], endian)
                if wl:
                    meta['white_level'] = float(wl[0])
    return meta


def load_raw_frame(path: Path) -> RawFrame:
    meta = parse_exif_metadata(path)
    # 1. Prefer rawpy if installed (supports all Sony ARW modes: Uncompressed, Lossless Compressed, ARW2)
    try:
        import rawpy  # type: ignore
        with rawpy.imread(str(path)) as raw:
            bayer = raw.raw_image_visible.astype(np.uint16, copy=True)
            bl = float(np.mean(raw.black_level_per_channel))
            wl = float(raw.white_level)
            if bl < float(np.percentile(bayer, 95)):
                pat_chars = raw.color_desc.decode('ascii', errors='ignore')
                pat = ''.join(pat_chars[raw.raw_pattern[r, c]] for r in range(2) for c in range(2))
                if pat not in ('RGGB', 'GRBG', 'GBRG', 'BGGR'):
                    pat = 'RGGB'
                return RawFrame(
                    bayer=bayer,
                    pattern=pat,
                    black_level=bl,
                    white_level=wl,
                    lens_model=meta['lens_model'],
                    iso=meta['iso'],
                    exposure_s=meta['exposure_s'],
                    fnumber=meta['fnumber'],
                )
    except ImportError:
        pass

    # 2. Pure-Python + NumPy Uncompressed 16-bit Sony ARW / TIFF reader
    buf = path.read_bytes()
    endian = meta['endian']
    candidates = [meta['ifd0']] + meta['subifds']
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
            f'无法在无 rawpy 环境下解码压缩 RAW：{path.name}。\n'
            f'请使用相机「未压缩 RAW」拍摄标定照片，或在 Python 环境中安装 rawpy（pip install rawpy）。'
        )
    w = _unpack_ints(*best_ifd[0x0100], endian)[0]
    h = _unpack_ints(*best_ifd[0x0101], endian)[0]
    strip_offs = _unpack_ints(*best_ifd[0x0111], endian)
    strip_cnts = _unpack_ints(*best_ifd[0x0117], endian) if 0x0117 in best_ifd else [w * h * 2]
    chunks = [buf[o:o + c] for o, c in zip(strip_offs, strip_cnts)]
    raw_bytes = b''.join(chunks)
    if len(raw_bytes) < w * h * 2:
        raise ValueError(f'RAW 像素数据不足：{len(raw_bytes)} < {w * h * 2}')
    dtype = '<u2' if endian == '<' else '>u2'
    bayer = np.frombuffer(raw_bytes[:w * h * 2], dtype=dtype).reshape((h, w))
    # Detect CFA pattern if present (tag 0x828E)
    pat = 'RGGB'
    if 0x828E in best_ifd and len(best_ifd[0x828E][2]) >= 4:
        cmap = {0: 'R', 1: 'G', 2: 'B'}
        p = ''.join(cmap.get(b, 'G') for b in best_ifd[0x828E][2][:4])
        if p in ('RGGB', 'GRBG', 'GBRG', 'BGGR'):
            pat = p
    # Check BlackLevel in best_ifd
    bl = meta['black_level']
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
        white_level=meta['white_level'],
        lens_model=meta['lens_model'],
        iso=meta['iso'],
        exposure_s=meta['exposure_s'],
        fnumber=meta['fnumber'],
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
    if frame.pattern == 'RGGB':
        r, g, b = c00, 0.5 * (c01 + c10), c11
    elif frame.pattern == 'GRBG':
        r, g, b = c01, 0.5 * (c00 + c11), c10
    elif frame.pattern == 'GBRG':
        r, g, b = c10, 0.5 * (c00 + c11), c01
    else:  # BGGR
        r, g, b = c11, 0.5 * (c01 + c10), c00
    return np.stack([r, g, b], axis=-1)


def detect_chart_bbox(rgb: np.ndarray) -> tuple[int, int, int, int]:
    """Auto-locate the 4-patch chart bounding box (x0, y0, x1, y1) inside half-res RGB.

    Finds the bright region formed by the 4 patches + fiducials inside the matte-black surround,
    falling back to centered 70% frame if the chart fills the whole frame.
    """
    h, w, _ = rgb.shape
    lum = rgb[:, :, 1]  # Linear G channel
    # Downsample 8x for fast robust threshold
    step = max(1, min(h, w) // 256)
    small = lum[::step, ::step]
    p95 = float(np.percentile(small, 95))
    p10 = float(np.percentile(small, 10))
    if p95 <= p10 * 1.5 or p95 <= 10.0:
        return (int(w * 0.15), int(h * 0.15), int(w * 0.85), int(h * 0.85))
    # Bright pixels (patches & fiducials) vs matte-black surround
    thr = p10 + 0.25 * (p95 - p10)
    mask = small > thr
    # Trim noisy outer 2% border
    my = max(1, mask.shape[0] // 50)
    mx = max(1, mask.shape[1] // 50)
    mask[:my, :] = False
    mask[-my:, :] = False
    mask[:, :mx] = False
    mask[:, -mx:] = False
    ys, xs = np.nonzero(mask)
    if len(xs) < 64:
        return (int(w * 0.15), int(h * 0.15), int(w * 0.85), int(h * 0.85))
    # Use 2nd..98th percentile to ignore stray specular specks
    x0 = int(np.percentile(xs, 2) * step)
    x1 = int(np.percentile(xs, 98) * step)
    y0 = int(np.percentile(ys, 2) * step)
    y1 = int(np.percentile(ys, 98) * step)
    # The outer fiducials span [0.033, 0.967] of the full chart; map detected span back to [0, 1]
    cw = max(16, x1 - x0)
    ch = max(16, y1 - y0)
    if cw < w * 0.2 or ch < h * 0.2:
        return (int(w * 0.15), int(h * 0.15), int(w * 0.85), int(h * 0.85))
    return (x0, y0, x1, y1)


def sample_four_patches(rgb: np.ndarray, bbox: tuple[int, int, int, int],
                        white_level: float, black_level: float) -> dict[str, dict]:
    x0, y0, x1, y1 = bbox
    bw, bh = x1 - x0, y1 - y0
    half_w = max(4, int(bw * 0.08))  # Inner ~45% of each 0.35-wide patch
    half_h = max(4, int(bh * 0.08))
    sat_thr = (white_level - black_level) * 0.92
    out = {}
    for name, (cx_f, cy_f) in PATCH_CENTERS.items():
        cx = int(round(x0 + cx_f * bw))
        cy = int(round(y0 + cy_f * bh))
        rx0 = max(0, cx - half_w)
        rx1 = min(rgb.shape[1], cx + half_w)
        ry0 = max(0, cy - half_h)
        ry1 = min(rgb.shape[0], cy + half_h)
        roi = rgb[ry0:ry1, rx0:rx1, :]
        # Robust trimmed mean (drop top/bottom 10% pixels to suppress dust/hot pixels)
        flat = roi.reshape(-1, 3)
        med = np.median(flat, axis=0)
        mean = np.mean(flat, axis=0)
        p99 = np.percentile(flat, 99, axis=0)
        clipped = bool(np.any(p99 >= sat_thr))
        r, g, b = float(med[0]), float(med[1]), float(med[2])
        out[name] = {
            'R': r,
            'G': g,
            'B': b,
            'R_over_G': r / g if g > 1e-6 else 0.0,
            'B_over_G': b / g if g > 1e-6 else 0.0,
            'clipped': clipped,
            'level_pct': (g / max(1.0, white_level - black_level)) * 100.0,
            'roi': [rx0, ry0, rx1, ry1],
        }
    return out


def solve_lens_wb(ref_frame: RawFrame, tgt_frame: RawFrame,
                  ref_r_q8: int = LWB_GAIN_UNITY, ref_b_q8: int = LWB_GAIN_UNITY,
                  roi_mode: str = 'auto') -> dict:
    ref_rgb = bayer_to_half_rgb(ref_frame)
    tgt_rgb = bayer_to_half_rgb(tgt_frame)

    if roi_mode == 'center':
        ref_bbox = (0, 0, ref_rgb.shape[1], ref_rgb.shape[0])
        tgt_bbox = (0, 0, tgt_rgb.shape[1], tgt_rgb.shape[0])
    else:
        ref_bbox = detect_chart_bbox(ref_rgb)
        tgt_bbox = detect_chart_bbox(tgt_rgb)

    ref_p = sample_four_patches(ref_rgb, ref_bbox, ref_frame.white_level, ref_frame.black_level)
    tgt_p = sample_four_patches(tgt_rgb, tgt_bbox, tgt_frame.white_level, tgt_frame.black_level)

    g_ref = ref_p['gray18']
    g_tgt = tgt_p['gray18']
    if g_ref['G'] <= 1.0 or g_tgt['G'] <= 1.0 or g_ref['R_over_G'] <= 0 or g_ref['B_over_G'] <= 0:
        raise ValueError('18% 灰块信号过低或无效，请检查曝光与色卡对齐')

    ratio_r = g_ref['R_over_G'] / g_tgt['R_over_G']
    ratio_b = g_ref['B_over_G'] / g_tgt['B_over_G']
    lens_r_exact = ref_r_q8 * ratio_r
    lens_b_exact = ref_b_q8 * ratio_b
    lens_r_q8 = int(round(lens_r_exact))
    lens_b_q8 = int(round(lens_b_exact))

    warnings = []
    for tag, pmap in (('REF', ref_p), ('TGT', tgt_p)):
        for pname, p in pmap.items():
            if p['clipped']:
                warnings.append(f'{tag} {pname} 存在高光溢出（>92% 满阱），建议降曝 0.5-1 EV 重拍')
        if pmap['gray18']['level_pct'] < 3.0:
            warnings.append(f'{tag} 18% 灰块曝光偏暗（{pmap["gray18"]["level_pct"]:.1f}% 满阱），信噪比偏低')

    # Verify R, G, B patches after applying solved (lens_r_q8, lens_b_q8) WB correction (CP multiplies)
    eff_r = lens_r_q8 / float(ref_r_q8)
    eff_b = lens_b_q8 / float(ref_b_q8)
    rgb_check = {}
    for pname in ('gray18', 'red', 'green', 'blue'):
        r_ref_rg = ref_p[pname]['R_over_G']
        b_ref_bg = ref_p[pname]['B_over_G']
        # After camera multiplies target WB by eff_r / eff_b:
        r_corr_rg = tgt_p[pname]['R_over_G'] * eff_r
        b_corr_bg = tgt_p[pname]['B_over_G'] * eff_b
        err_r_pct = (r_corr_rg - r_ref_rg) / max(1e-6, r_ref_rg) * 100.0
        err_b_pct = (b_corr_bg - b_ref_bg) / max(1e-6, b_ref_bg) * 100.0
        rgb_check[pname] = {
            'ref_rg': round(r_ref_rg, 4),
            'tgt_rg_before': round(tgt_p[pname]['R_over_G'], 4),
            'tgt_rg_after': round(r_corr_rg, 4),
            'err_r_pct': round(err_r_pct, 2),
            'ref_bg': round(b_ref_bg, 4),
            'tgt_bg_before': round(tgt_p[pname]['B_over_G'], 4),
            'tgt_bg_after': round(b_corr_bg, 4),
            'err_b_pct': round(err_b_pct, 2),
        }

    return {
        'ref_lens': ref_frame.lens_model,
        'target_lens': tgt_frame.lens_model,
        'lens_r_q8': lens_r_q8,
        'lens_b_q8': lens_b_q8,
        'lens_r_exact': round(lens_r_exact, 3),
        'lens_b_exact': round(lens_b_exact, 3),
        'wb_gain_r_mul': round(256.0 / lens_r_q8, 4),
        'wb_gain_b_mul': round(256.0 / lens_b_q8, 4),
        'ref_bbox': list(ref_bbox),
        'tgt_bbox': list(tgt_bbox),
        'patches_check': rgb_check,
        'warnings': warnings,
    }


# ---------------------------------------------------------------------------
# CLI Commands
# ---------------------------------------------------------------------------

def cmd_calibrate(args: argparse.Namespace) -> None:
    ref_frame = load_raw_frame(args.ref)
    tgt_frame = load_raw_frame(args.target)
    lens_name = args.lens_name or tgt_frame.lens_model
    if not lens_name:
        raise SystemExit('错误：目标 RAW 中未读到 EXIF LensModel (0xA434)，请确认镜头写入了真实型号或用 --lens-name 指定')
    lens_name = normalize_lens_name(lens_name)

    res = solve_lens_wb(ref_frame, tgt_frame, args.ref_r, args.ref_b, roi_mode=args.roi_mode)
    res['lens_model_written'] = lens_name
    r_q8 = validate_gain(res['lens_r_q8'], 'lens_r_q8')
    b_q8 = validate_gain(res['lens_b_q8'], 'lens_b_q8')

    if args.out:
        entries: list[LensWBEntry] = []
        if args.append and args.out.exists() and args.out.stat().st_size > 0:
            entries = [e for e in decode_lenswb_bin(args.out.read_bytes()) if e.lens_model != lens_name]
        entries.append(LensWBEntry(lens_name, r_q8, b_q8))
        blob = encode_lenswb_bin(entries)
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_bytes(blob)
        res['output_bin'] = str(args.out)
        res['output_entries'] = len(entries)
        res['output_bytes'] = len(blob)

    print(json.dumps(res, ensure_ascii=False, indent=2))


def cmd_pack(args: argparse.Namespace) -> None:
    entries: list[LensWBEntry] = []
    if args.csv:
        with args.csv.open('r', encoding='utf-8-sig', newline='') as f:
            reader = csv.DictReader(f)
            for row in reader:
                entries.append(LensWBEntry(
                    row['lens_model'].strip(),
                    int(row['lens_r_q8']),
                    int(row['lens_b_q8']),
                ))
    for spec in args.entry or []:
        parts = spec.rsplit(':', 2)
        if len(parts) != 3:
            raise SystemExit(f'--entry 格式应为 "LensModel:R_Q8:B_Q8"，收到：{spec!r}')
        entries.append(LensWBEntry(parts[0], int(parts[1]), int(parts[2])))
    blob = encode_lenswb_bin(entries)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(blob)
    print(f'Wrote {args.out} ({len(blob)} B, {len(entries)} entries)')


def cmd_clear(args: argparse.Namespace) -> None:
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(b'')
    print(f'Wrote 0-byte clear file: {args.out}')


def cmd_inspect(args: argparse.Namespace) -> None:
    data = args.bin.read_bytes()
    if len(data) == 0:
        print(f'{args.bin}: 0-byte CLEAR file (冷启动将清空机内 eMMC 校准表)')
        return
    entries = decode_lenswb_bin(data)
    print(f'{args.bin}: VALID LWBC v1 ({len(data)} B, {len(entries)}/{LWB_MAX_ENTRIES} entries)')
    for i, e in enumerate(entries, 1):
        print(f'  [{i:2d}] {e.lens_model!r:40s}  R_Q8={e.lens_r_q8:3d} (WB x{256.0/e.lens_r_q8:.4f})  B_Q8={e.lens_b_q8:3d} (WB x{256.0/e.lens_b_q8:.4f})')


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='cmd', required=True)

    p_cal = sub.add_parser('calibrate', help='双 RAW 自动解算 (lens_R, lens_B) 并写入 LENSWB.BIN')
    p_cal.add_argument('--ref', type=Path, required=True, help='基准镜头拍摄的四色块 RAW (.ARW)')
    p_cal.add_argument('--target', type=Path, required=True, help='待校准镜头拍摄的四色块 RAW (.ARW)')
    p_cal.add_argument('--lens-name', type=str, default=None, help='覆盖 EXIF LensModel（默认自动读取目标 RAW 的 0xA434）')
    p_cal.add_argument('--ref-r', type=int, default=LWB_GAIN_UNITY, help='基准镜头固有 R_Q8（默认 256）')
    p_cal.add_argument('--ref-b', type=int, default=LWB_GAIN_UNITY, help='基准镜头固有 B_Q8（默认 256）')
    p_cal.add_argument('--roi-mode', choices=('auto', 'center'), default='auto', help='色块定位模式（默认 auto 自动框选）')
    p_cal.add_argument('--out', type=Path, default=None, help='输出 LENSWB.BIN 路径')
    p_cal.add_argument('--append', action='store_true', help='若输出文件已存在，追加/更新该镜头而非覆盖全表')
    p_cal.set_defaults(func=cmd_calibrate)

    p_pack = sub.add_parser('pack', help='手动或从 CSV 批量打包 LENSWB.BIN（上限 10 支镜头）')
    p_pack.add_argument('--csv', type=Path, default=None, help='CSV 路径（列：lens_model,lens_r_q8,lens_b_q8）')
    p_pack.add_argument('--entry', action='append', help='单条记录，格式 "LensModel:R_Q8:B_Q8"，可重复')
    p_pack.add_argument('--out', type=Path, required=True, help='输出 LENSWB.BIN 路径')
    p_pack.set_defaults(func=cmd_pack)

    p_clr = sub.add_parser('clear', help='生成 0 字节清空用 LENSWB.BIN')
    p_clr.add_argument('--out', type=Path, required=True, help='输出路径')
    p_clr.set_defaults(func=cmd_clear)

    p_ins = sub.add_parser('inspect', help='校验并查看 LENSWB.BIN 内容')
    p_ins.add_argument('bin', type=Path, help='LENSWB.BIN 路径')
    p_ins.set_defaults(func=cmd_inspect)

    args = parser.parse_args()
    args.func(args)


if __name__ == '__main__':
    main()
