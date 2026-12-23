#!/usr/bin/env python3
"""
Sony ILCE-7RM5 (A7R5) Hardware LCD Calibration Solver — DCL3 v3 (864 Bytes)
===========================================================================
Generates, inspects, refines, and verifies 864-byte 'DCL3' v3 DCAL.BIN files
(strictly incompatible with legacy DCL1/DCL2) for the BIONZ XR VPH P1 LCD
display pipeline:
  - Pre-gamma RGB Gain (0xba6128)
  - 3x3 RGB MTX2 (0xba617a)
  - 49-node per-channel Gamma Scale / Direct (0xba627a)
  - 32B dual 4-quadrant YCbCr chroma matrix (0xba578c)
  - 1+8B nonlinear enhancer (0xba58f8 / 0xba590e)
  - VPH P1 on-chip hardware CABC engine (0xf42a7200/7208/7214 via 0xba5e86/0xba5f68/0xba5f2e)
  - VPH P1 CABC sub-block (0xf42a7204/7210 via 0xba5e9c/0xba5eb2)
  - VPH P1 YCbCr->RGB 3x3 s11 matrix (0xf42a7190..71a0 via 0xba5968)
  - Optional ILI7807 MIPI DSI DCS 0x55 override (0x7055e2)

Usage:
  # Generate a pure hardware bypass DCAL.BIN (VPH CABC OFF + Chroma4Q/Enh8 bypass + BT.709):
  python3 solve_dcal.py --bypass-only --bypass-all -o DCAL.BIN

  # 1-shot open-loop calibration from uncalibrated 18-patch JSON:
  python3 solve_dcal.py DCAL_CONTACT_uncal.json -o DCAL.BIN --bypass-all

  # Optional 2nd-round closed-loop refinement from post-calibration JSON:
  python3 solve_dcal.py DCAL_CONTACT_after.json --refine DCAL.BIN -o DCAL_v2.BIN

  # Verify full ΔE00, pure chromaticity ΔE00 (Y-matched), and CIE 1976 Δu'v':
  python3 solve_dcal.py DCAL_CONTACT_after.json --verify

  # Inspect any DCL3 v3 DCAL.BIN:
  python3 solve_dcal.py --inspect DCAL.BIN
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import statistics
import struct
import zlib
from pathlib import Path

DCAL_FILE_MAGIC = 0x334C4344  # 'DCL3' (strictly rejects legacy DCL1/DCL2)
DCAL_FILE_VERSION = 3
DCAL_FILE_SIZE = 864
DCAL_PROFILE_SIZE = 416
NODE_WHITE = 40               # Verified A7R5 VPH P1 SDR 255 -> node 40 (41..48 = HDR headroom)

DCAL_F_ENABLE = 1 << 0
DCAL_F_MTX2 = 1 << 1
DCAL_F_GAMMA_DIRECT = 1 << 2
DCAL_F_GAMMA_SCALE = 1 << 3
DCAL_F_GAIN = 1 << 4
DCAL_F_BYPASS = 1 << 5
DCAL_F_CHROMA4Q_BYPASS = 1 << 6
DCAL_F_CHROMA4Q_CUSTOM = 1 << 7
DCAL_F_ENH8_BYPASS = 1 << 8
DCAL_F_ENH8_CUSTOM = 1 << 9
DCAL_F_DSI_WRCABC = 1 << 10
DCAL_F_VPH_CABC_BYPASS = 1 << 11
DCAL_F_VPH_CABC_CUSTOM = 1 << 12
DCAL_F_VPH_CABC_SUB = 1 << 13
DCAL_F_YCC2RGB_BT709 = 1 << 14
DCAL_F_YCC2RGB_CUSTOM = 1 << 15
DCAL_F_VALID_MASK = 0xFFFF

CHROMA4Q_UNITY = bytes(([0x40] * 8 + [0x00] * 8) * 2)
VPH_CABC_P4_BYPASS = bytes([0x00, 0x00, 0x10, 0x20])  # Sony 0x006605a2 / 0x00b8c1fc neutral
VPH_CABC_SUB_P4_STOCK = bytes([5, 5, 1, 3])           # Sony 0x00660002 +0x40..0x43 stock LCD
YCC2RGB_BT709 = [256, 256, 256, 0, -48, 475, 403, -120, 0]
YCC2RGB_BT601 = [256, 256, 256, 0, -88, 454, 359, -183, 0]  # Sony 0x005313aa standard BT.601 (matches A7R5 JPEG/Still YCbCr)

# Empirically verified non-uniform Sony VPH P1 49-node Gamma index mapping
HW_GAMMA_CODE_XS = [0.0, 26.0, 64.0, 102.0, 128.0, 166.0, 191.0, 230.0, 255.0]
HW_GAMMA_NODE_YS = [0.0, 8.0, 15.0, 23.0, 26.5, 30.0, 32.5, 36.0, 40.0]

SRGB_TO_XYZ = [
    [0.4124564, 0.3575761, 0.1804375],
    [0.2126729, 0.7151522, 0.0721750],
    [0.0193339, 0.1191920, 0.9503041],
]


# ---------------------------------------------------------------------------
# Linear Algebra & Colorimetry (Zero External Dependencies)
# ---------------------------------------------------------------------------
def mat3_mul(A: list[list[float]], B: list[list[float]]) -> list[list[float]]:
    return [[sum(A[i][k] * B[k][j] for k in range(3)) for j in range(3)] for i in range(3)]


def mat3_vec(A: list[list[float]], v: list[float]) -> list[float]:
    return [sum(A[i][k] * v[k] for k in range(3)) for i in range(3)]


def mat3_inv(m: list[list[float]]) -> list[list[float]]:
    a, b, c = m[0]
    d, e, f = m[1]
    g, h, i = m[2]
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    if abs(det) < 1e-12:
        raise ValueError("Singular 3x3 matrix")
    inv_d = 1.0 / det
    return [
        [(e * i - f * h) * inv_d, (c * h - b * i) * inv_d, (b * f - c * e) * inv_d],
        [(f * g - d * i) * inv_d, (a * i - c * g) * inv_d, (c * d - a * f) * inv_d],
        [(d * h - e * g) * inv_d, (b * g - a * h) * inv_d, (a * e - b * d) * inv_d],
    ]


def xyz_to_lab(xyz: list[float], wp: list[float]) -> tuple[float, float, float]:
    def f(t: float) -> float:
        return t ** (1.0 / 3.0) if t > 0.008856 else 7.787 * t + 16.0 / 116.0

    fx = f(max(xyz[0], 0.0) / max(wp[0], 1e-12))
    fy = f(max(xyz[1], 0.0) / max(wp[1], 1e-12))
    fz = f(max(xyz[2], 0.0) / max(wp[2], 1e-12))
    return (116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz))


def xyz_to_uv(xyz: list[float]) -> tuple[float, float]:
    X, Y, Z = xyz
    denom = X + 15.0 * Y + 3.0 * Z
    if denom <= 1e-12:
        return (0.0, 0.0)
    return (4.0 * X / denom, 9.0 * Y / denom)


def ciede2000(lab1: tuple[float, float, float], lab2: tuple[float, float, float]) -> float:
    L1, a1, b1 = lab1
    L2, a2, b2 = lab2
    C1 = math.hypot(a1, b1)
    C2 = math.hypot(a2, b2)
    Cbar = 0.5 * (C1 + C2)
    Cbar7 = Cbar**7
    G = 0.5 * (1.0 - math.sqrt(Cbar7 / (Cbar7 + 25.0**7)))
    a1p = (1.0 + G) * a1
    a2p = (1.0 + G) * a2
    C1p = math.hypot(a1p, b1)
    C2p = math.hypot(a2p, b2)

    def hp(ap: float, bp: float) -> float:
        if ap == 0.0 and bp == 0.0:
            return 0.0
        ang = math.degrees(math.atan2(bp, ap))
        return ang + 360.0 if ang < 0.0 else ang

    h1p, h2p = hp(a1p, b1), hp(a2p, b2)
    dLp = L2 - L1
    dCp = C2p - C1p
    if C1p * C2p == 0.0:
        dhp = 0.0
    else:
        diff = h2p - h1p
        if abs(diff) <= 180.0:
            dhp = diff
        elif diff > 180.0:
            dhp = diff - 360.0
        else:
            dhp = diff + 360.0
    dHp = 2.0 * math.sqrt(C1p * C2p) * math.sin(math.radians(dhp / 2.0))

    Lbp = 0.5 * (L1 + L2)
    Cbp = 0.5 * (C1p + C2p)
    if C1p * C2p == 0.0:
        hbp = h1p + h2p
    elif abs(h1p - h2p) <= 180.0:
        hbp = 0.5 * (h1p + h2p)
    elif h1p + h2p < 360.0:
        hbp = 0.5 * (h1p + h2p + 360.0)
    else:
        hbp = 0.5 * (h1p + h2p - 360.0)

    T = (
        1.0
        - 0.17 * math.cos(math.radians(hbp - 30.0))
        + 0.24 * math.cos(math.radians(2.0 * hbp))
        + 0.32 * math.cos(math.radians(3.0 * hbp + 6.0))
        - 0.20 * math.cos(math.radians(4.0 * hbp - 63.0))
    )
    dTheta = 30.0 * math.exp(-(((hbp - 275.0) / 25.0) ** 2))
    Cbp7 = Cbp**7
    RC = 2.0 * math.sqrt(Cbp7 / (Cbp7 + 25.0**7))
    L50_2 = (Lbp - 50.0) ** 2
    SL = 1.0 + (0.015 * L50_2) / math.sqrt(20.0 + L50_2)
    SC = 1.0 + 0.045 * Cbp
    SH = 1.0 + 0.015 * Cbp * T
    RT = -math.sin(math.radians(2.0 * dTheta)) * RC
    return math.sqrt(
        (dLp / SL) ** 2 + (dCp / SC) ** 2 + (dHp / SH) ** 2 + RT * (dCp / SC) * (dHp / SH)
    )


def interp1d(xs: list[float], ys: list[float], x: float) -> float:
    if x <= xs[0]:
        return ys[0]
    if x >= xs[-1]:
        return ys[-1]
    for i in range(len(xs) - 1):
        if xs[i] <= x <= xs[i + 1]:
            t = (x - xs[i]) / max(xs[i + 1] - xs[i], 1e-12)
            return ys[i] * (1.0 - t) + ys[i + 1] * t
    return ys[-1]


# ---------------------------------------------------------------------------
# DCL3 v3 Binary Codec (864 Bytes — Strictly Incompatible with DCL1/DCL2)
# ---------------------------------------------------------------------------
def encode_dcal_bin(
    gain_q8: list[int],
    mtx2_q9: list[int],
    gamma_q10: list[list[int]],
    name: str,
    *,
    flags: int | None = None,
    chroma4q: bytes = CHROMA4Q_UNITY,
    enh_en: int = 0,
    enh8: bytes = bytes(8),
    dsi_wrcabc: int = 0,
    vph_cabc_en: int = 0,
    vph_cabc_mode: int = 0,
    vph_cabc_p4: bytes = VPH_CABC_P4_BYPASS,
    vph_cabc_sub_en: int = 1,
    vph_cabc_sub_p4: bytes = VPH_CABC_SUB_P4_STOCK,
    vph_cabc_sub_thr: int = 0,
    ycc2rgb: list[int] = YCC2RGB_BT709,
) -> bytes:
    if flags is None:
        flags = DCAL_F_ENABLE | DCAL_F_MTX2 | DCAL_F_GAMMA_SCALE | DCAL_F_GAIN
    if (flags & ~DCAL_F_VALID_MASK) != 0:
        raise ValueError(f"Unsupported DCAL flags bits: 0x{flags:x}")
    if len(gain_q8) != 3 or any(not (1 <= int(v) <= 512) for v in gain_q8):
        raise ValueError(f"gain_q8 must have 3 values in 1..512, got {gain_q8}")
    if len(mtx2_q9) != 9 or any(not (-1024 <= int(v) <= 1023) for v in mtx2_q9):
        raise ValueError(f"mtx2_q9 must have 9 values in -1024..1023, got {mtx2_q9}")
    if len(gamma_q10) != 3 or any(len(ch) != 49 or any(not (0 <= int(v) <= 2047) for v in ch) for ch in gamma_q10):
        raise ValueError("gamma_q10 must be 3x49 values in 0..2047")
    if len(chroma4q) != 32:
        raise ValueError(f"chroma4q must be 32 bytes, got {len(chroma4q)}")
    if len(enh8) != 8:
        raise ValueError(f"enh8 must be 8 bytes, got {len(enh8)}")
    if not (0 <= int(dsi_wrcabc) <= 255):
        raise ValueError(f"dsi_wrcabc must be in 0..255, got {dsi_wrcabc}")
    if int(vph_cabc_en) not in (0, 1):
        raise ValueError(f"vph_cabc_en must be 0 or 1, got {vph_cabc_en}")
    if not (0 <= int(vph_cabc_mode) <= 7):
        raise ValueError(f"vph_cabc_mode must be 0..7, got {vph_cabc_mode}")
    if len(vph_cabc_p4) != 4 or vph_cabc_p4[0] > 7 or any(b > 63 for b in vph_cabc_p4[1:]):
        raise ValueError(f"vph_cabc_p4 must be 4B with [0]<=7 and [1..3]<=63, got {list(vph_cabc_p4)}")
    if int(vph_cabc_sub_en) not in (0, 1):
        raise ValueError(f"vph_cabc_sub_en must be 0 or 1, got {vph_cabc_sub_en}")
    if (
        len(vph_cabc_sub_p4) != 4
        or vph_cabc_sub_p4[0] > 7
        or vph_cabc_sub_p4[1] > 7
        or vph_cabc_sub_p4[2] > 3
        or vph_cabc_sub_p4[3] > 3
    ):
        raise ValueError(f"vph_cabc_sub_p4 out of range: {list(vph_cabc_sub_p4)}")
    if not (0 <= int(vph_cabc_sub_thr) <= 511):
        raise ValueError(f"vph_cabc_sub_thr must be 0..511, got {vph_cabc_sub_thr}")
    if len(ycc2rgb) != 9 or any(not (-1024 <= int(v) <= 1023) for v in ycc2rgb):
        raise ValueError(f"ycc2rgb must have 9 values in -1024..1023, got {ycc2rgb}")

    def encode_profile(
        fl: int,
        gq8: list[int],
        m9: list[int],
        g49: list[list[int]],
        prof_name: str,
        c4q: bytes,
        e_en: int,
        e8: bytes,
        wrcabc: int,
        cabc_en: int,
        cabc_mode: int,
        cabc_p4: bytes,
        sub_en: int,
        sub_p4: bytes,
        sub_thr: int,
        ycc9: list[int],
    ) -> bytes:
        buf = bytearray(DCAL_PROFILE_SIZE)
        struct.pack_into("<I", buf, 0, fl)
        struct.pack_into("<3H", buf, 4, *[int(v) for v in gq8])
        struct.pack_into("<9h", buf, 10, *[int(v) for v in m9])
        off = 28
        for c in range(3):
            struct.pack_into("<49H", buf, off, *[int(v) for v in g49[c]])
            off += 98
        struct.pack_into("<H", buf, 322, 0)
        nb = prof_name.encode("ascii", errors="ignore")[:15]
        buf[324 : 324 + len(nb)] = nb
        buf[340:372] = c4q
        buf[372] = 1 if e_en else 0
        buf[373:381] = e8
        buf[381] = int(wrcabc) & 0xFF
        buf[382] = 1 if cabc_en else 0
        buf[383] = int(cabc_mode) & 7
        buf[384:388] = cabc_p4
        buf[388] = 1 if sub_en else 0
        buf[389:393] = sub_p4
        buf[393] = 0
        struct.pack_into("<H", buf, 394, int(sub_thr) & 0x1FF)
        struct.pack_into("<9h", buf, 396, *[int(v) for v in ycc9])
        buf[414] = 0
        buf[415] = 0
        return bytes(buf)

    lcd_bin = encode_profile(
        flags, gain_q8, mtx2_q9, gamma_q10, name, chroma4q, enh_en, enh8, dsi_wrcabc,
        vph_cabc_en, vph_cabc_mode, vph_cabc_p4, vph_cabc_sub_en, vph_cabc_sub_p4, vph_cabc_sub_thr, ycc2rgb,
    )
    evf_bin = encode_profile(
        0,
        [256, 256, 256],
        [512, 0, 0, 0, 512, 0, 0, 0, 512],
        [[1024] * 49] * 3,
        "",
        CHROMA4Q_UNITY,
        0,
        bytes(8),
        0,
        0,
        0,
        VPH_CABC_P4_BYPASS,
        1,
        VPH_CABC_SUB_P4_STOCK,
        0,
        YCC2RGB_BT709,
    )
    body = struct.pack("<4I", 1, 0, 0, 0) + lcd_bin + evf_bin
    crc = zlib.crc32(body) & 0xFFFFFFFF
    full = struct.pack("<4I", DCAL_FILE_MAGIC, DCAL_FILE_VERSION, DCAL_FILE_SIZE, crc) + body
    assert len(full) == DCAL_FILE_SIZE
    return full


def decode_dcal_bin_full(path: Path) -> dict:
    blob = path.read_bytes()
    if len(blob) != DCAL_FILE_SIZE:
        raise ValueError(f"Expected {DCAL_FILE_SIZE}-byte DCL3 v3 DCAL.BIN, got {len(blob)} bytes")
    magic, ver, size, crc = struct.unpack_from("<4I", blob, 0)
    if magic != DCAL_FILE_MAGIC or ver != DCAL_FILE_VERSION or size != DCAL_FILE_SIZE:
        raise ValueError(
            f"Invalid DCL3 v3 DCAL.BIN header (magic=0x{magic:08x}, ver={ver}, size={size}; legacy DCL1/DCL2 unsupported)"
        )
    if (zlib.crc32(blob[16:]) & 0xFFFFFFFF) != crc:
        raise ValueError("DCAL.BIN CRC32 mismatch")
    master_enable = struct.unpack_from("<I", blob, 16)[0]
    lcd = blob[32 : 32 + DCAL_PROFILE_SIZE]
    flags = struct.unpack_from("<I", lcd, 0)[0]
    if (flags & ~DCAL_F_VALID_MASK) != 0:
        raise ValueError(f"Unsupported DCL3 flags bits: 0x{flags:x}")
    gain_q8 = list(struct.unpack_from("<3H", lcd, 4))
    mtx2_q9 = list(struct.unpack_from("<9h", lcd, 10))
    gamma_q10 = [list(struct.unpack_from("<49H", lcd, 28 + c * 98)) for c in range(3)]
    name = lcd[324:340].split(b"\x00", 1)[0].decode("ascii", errors="ignore")
    return {
        "crc32": crc,
        "sha256": hashlib.sha256(blob).hexdigest(),
        "master_enable": master_enable,
        "flags": flags,
        "gain_q8": gain_q8,
        "mtx2_q9": mtx2_q9,
        "gamma_q10": gamma_q10,
        "name": name,
        "chroma4q": bytes(lcd[340:372]),
        "enh_en": int(lcd[372]),
        "enh8": bytes(lcd[373:381]),
        "dsi_wrcabc": int(lcd[381]),
        "vph_cabc_en": int(lcd[382]),
        "vph_cabc_mode": int(lcd[383]),
        "vph_cabc_p4": bytes(lcd[384:388]),
        "vph_cabc_sub_en": int(lcd[388]),
        "vph_cabc_sub_p4": bytes(lcd[389:393]),
        "vph_cabc_sub_thr": int(struct.unpack_from("<H", lcd, 394)[0]),
        "ycc2rgb": list(struct.unpack_from("<9h", lcd, 396)),
    }


def format_flags(flags: int) -> str:
    names = [
        (DCAL_F_ENABLE, "ENABLE"),
        (DCAL_F_MTX2, "MTX2"),
        (DCAL_F_GAMMA_DIRECT, "GAMMA_DIRECT"),
        (DCAL_F_GAMMA_SCALE, "GAMMA_SCALE"),
        (DCAL_F_GAIN, "GAIN"),
        (DCAL_F_BYPASS, "BYPASS"),
        (DCAL_F_CHROMA4Q_BYPASS, "CHROMA4Q_BYPASS"),
        (DCAL_F_CHROMA4Q_CUSTOM, "CHROMA4Q_CUSTOM"),
        (DCAL_F_ENH8_BYPASS, "ENH8_BYPASS"),
        (DCAL_F_ENH8_CUSTOM, "ENH8_CUSTOM"),
        (DCAL_F_DSI_WRCABC, "DSI_WRCABC"),
        (DCAL_F_VPH_CABC_BYPASS, "VPH_CABC_BYPASS"),
        (DCAL_F_VPH_CABC_CUSTOM, "VPH_CABC_CUSTOM"),
        (DCAL_F_VPH_CABC_SUB, "VPH_CABC_SUB"),
        (DCAL_F_YCC2RGB_BT709, "YCC2RGB_BT709"),
        (DCAL_F_YCC2RGB_CUSTOM, "YCC2RGB_CUSTOM"),
    ]
    active = [n for bit, n in names if flags & bit]
    return "|".join(active) if active else "NONE"


def inspect_dcal_bin(path: Path) -> None:
    d = decode_dcal_bin_full(path)
    print(f"DCL3 v3 DCAL.BIN: {path}")
    print(f"  Size={DCAL_FILE_SIZE} B | Master={d['master_enable']} | Name={d['name']!r}")
    print(f"  CRC32=0x{d['crc32']:08x} | SHA256={d['sha256'][:16]}...")
    print(f"  Flags=0x{d['flags']:04x} ({format_flags(d['flags'])})")
    print(f"  gain_q8={d['gain_q8']} | mtx2_q9={[d['mtx2_q9'][0:3], d['mtx2_q9'][3:6], d['mtx2_q9'][6:9]]}")
    print(f"  vph_cabc: en={d['vph_cabc_en']}, mode={d['vph_cabc_mode']}, p4={[hex(b) for b in d['vph_cabc_p4']]}")
    print(f"  vph_cabc_sub: en={d['vph_cabc_sub_en']}, thr={d['vph_cabc_sub_thr']}, p4={list(d['vph_cabc_sub_p4'])}")
    print(f"  ycc2rgb={d['ycc2rgb']} | dsi_wrcabc=0x{d['dsi_wrcabc']:02x}")
    for c, ch in enumerate("RGB"):
        print(f"  gamma {ch}[32..40]={d['gamma_q10'][c][32:41]}")


# ---------------------------------------------------------------------------
# Contact JSON Loader & Colorimetry Evaluator
# ---------------------------------------------------------------------------
def load_contact_json(json_path: Path):
    data = json.loads(json_path.read_text(encoding="utf-8"))
    lcd_map = {s["index"]: s for s in data.get("lcd", [])}
    mac_map = {s["index"]: s for s in data.get("mac", [])}
    common = sorted(set(lcd_map) & set(mac_map))
    for req in (1, 9, 10, 11, 12):
        if req not in common:
            raise ValueError(f"Contact JSON missing required patch #{req}; matched={common}")

    def norm_samples(smap: dict[int, dict]) -> tuple[dict[int, list[float]], int]:
        blk = smap[1]
        exp_blk = blk["shutterDenom"] / max(blk["iso"], 1.0)
        b_rgb = [blk["rADU"] * exp_blk, blk["gADU"] * exp_blk, blk["bADU"] * exp_blk]
        out: dict[int, list[float]] = {}
        max_adu = 0
        for idx in common:
            s = smap[idx]
            max_adu = max(max_adu, int(s.get("maxADU", 0)))
            ef = s["shutterDenom"] / max(s["iso"], 1.0)
            out[idx] = [
                max(s["rADU"] * ef - b_rgb[0], 0.0),
                max(s["gADU"] * ef - b_rgb[1], 0.0),
                max(s["bADU"] * ef - b_rgb[2], 0.0),
            ]
        return out, max_adu

    L_map, l_max = norm_samples(lcd_map)
    M_map, m_max = norm_samples(mac_map)

    sc = M_map[9][1] / max(L_map[9][1], 1e-9)
    Mn = {i: [M_map[i][c] / sc for c in range(3)] for i in common}

    C_mac = [[Mn[10][r], Mn[11][r], Mn[12][r]] for r in range(3)]
    M_c2x = mat3_mul(SRGB_TO_XYZ, mat3_inv(C_mac))
    wp = mat3_vec(M_c2x, Mn[9])
    return data, lcd_map, common, L_map, Mn, M_c2x, wp, l_max, m_max


def verify_contact_json(json_path: Path) -> None:
    data, lcd_map, common, L_map, Mn, M_c2x, wp, l_max, m_max = load_contact_json(json_path)
    lens = data.get("cameraLens", "unknown")
    burst = data.get("burstFrames", 1)
    print(f"Contact Verify ({len(common)} patches | {lens} | {burst}-frame burst | Max ADU: LCD={l_max}, MAC={m_max})")

    metrics = {}
    for i in common:
        if i == 1:
            continue
        xl = mat3_vec(M_c2x, L_map[i])
        xm = mat3_vec(M_c2x, Mn[i])
        ll, lm = xyz_to_lab(xl, wp), xyz_to_lab(xm, wp)
        sy = xm[1] / max(xl[1], 1e-12)
        ll_ym = xyz_to_lab([c * sy for c in xl], wp)
        u1, v1 = xyz_to_uv(xl)
        u2, v2 = xyz_to_uv(xm)
        metrics[i] = {
            "name": lcd_map[i]["name"],
            "full": ciede2000(ll, lm),
            "chroma": ciede2000(ll_ym, lm),
            "duv": math.hypot(u1 - u2, v1 - v2),
            "y_rat": xl[1] / max(xm[1], 1e-12),
            "rat": [L_map[i][c] / max(Mn[i][c], 1e-9) for c in range(3)],
        }

    groups = [
        ("All 17 patches", [i for i in common if i != 1]),
        ("11 Realistic (no RGBCMY)", [i for i in common if i not in (1, 10, 11, 12, 13, 14, 15)]),
        ("Gray 25..100% (7 steps)", [i for i in range(3, 10) if i in metrics]),
        ("50% / 75% Gray", [i for i in (5, 7) if i in metrics]),
        ("White 100% (#9)", [9]),
        ("3 Natural (Sky/Skin/Fol)", [i for i in (16, 17, 18) if i in metrics]),
        ("6 RGBCMY", [i for i in range(10, 16) if i in metrics]),
    ]
    print("\n--- Summary (CIEDE2000 Full / Pure Chromaticity / CIE 1976 Δu'v') ---")
    for label, ids in groups:
        if not ids:
            continue
        mf = statistics.mean(metrics[i]["full"] for i in ids)
        xf = max(metrics[i]["full"] for i in ids)
        mc = statistics.mean(metrics[i]["chroma"] for i in ids)
        mu = statistics.mean(metrics[i]["duv"] for i in ids)
        print(f"  {label:26s} | Full: {mf:5.2f} (max {xf:5.2f}) | Chroma: {mc:5.2f} | Δu'v': {mu:.4f}")

    print("\n--- Per-Patch Breakdown ---")
    for i in sorted(metrics):
        m = metrics[i]
        r = m["rat"]
        print(
            f"  #{i:2d} {m['name']:14s} | Full={m['full']:5.2f} | Chroma={m['chroma']:5.2f} "
            f"| Δu'v'={m['duv']:.4f} | Y={m['y_rat']:.3f} | RGB_rat=[{r[0]:.3f},{r[1]:.3f},{r[2]:.3f}]"
        )


# ---------------------------------------------------------------------------
# Luminance-Decoupled Solver (1-Shot Open-Loop + Optional 2nd-Round Refine)
# ---------------------------------------------------------------------------
def smooth_curve(vals: list[float], passes: int = 2) -> list[float]:
    arr = list(vals)
    n = len(arr)
    for _ in range(passes):
        nxt = list(arr)
        for i in range(1, n - 1):
            nxt[i] = 0.25 * arr[i - 1] + 0.50 * arr[i] + 0.25 * arr[i + 1]
        arr = nxt
    return arr


def solve_decoupled_mtx2(L_map: dict[int, list[float]], Mn: dict[int, list[float]]) -> list[int]:
    C_lcd = [[L_map[10][r], L_map[11][r], L_map[12][r]] for r in range(3)]
    C_mac = [[Mn[10][r], Mn[11][r], Mn[12][r]] for r in range(3)]
    alpha = mat3_vec(mat3_inv(C_lcd), Mn[9])
    beta = mat3_vec(mat3_inv(C_mac), Mn[9])
    C_lcd_wb = [[C_lcd[r][c] * alpha[c] for c in range(3)] for r in range(3)]
    C_mac_wb = [[C_mac[r][c] * beta[c] for c in range(3)] for r in range(3)]
    M_wb = mat3_mul(mat3_inv(C_lcd_wb), C_mac_wb)

    raw_q9 = [[M_wb[r][c] * 512.0 for c in range(3)] for r in range(3)]
    m21 = max(-24, min(52, round(raw_q9[2][1] * 1.12)))
    m01 = max(-24, min(m21 + 6, round(raw_q9[0][1] * 0.56)))
    m02 = max(-20, min(12, round(raw_q9[0][2] * 2.0) - 2))
    m10 = max(-16, min(32, round(raw_q9[1][0] * 1.15)))
    m12 = max(-16, min(16, round(raw_q9[1][2] * 1.25)))
    m20 = max(-16, min(16, round(raw_q9[2][0] * 1.00)))

    mtx_q9 = [
        512 - m01 - m02, m01, m02,
        m10, 512 - m10 - m12, m12,
        m20, m21, 512 - m20 - m21,
    ]
    for r in range(3):
        assert sum(mtx_q9[r * 3 : (r + 1) * 3]) == 512
    return mtx_q9


def _gray_patch_ids(common: list[int], lcd_map: dict[int, dict]) -> list[int]:
    return sorted(
        (
            i for i in common
            if i >= 2
            and lcd_map[i]["targetRGB"][0] == lcd_map[i]["targetRGB"][1] == lcd_map[i]["targetRGB"][2]
        ),
        key=lambda i: lcd_map[i]["targetRGB"][0],
    )


def _write_and_report(blob: bytes, out_path: Path, header: str) -> None:
    out_path.write_bytes(blob)
    d = decode_dcal_bin_full(out_path)
    print(f"{header} -> {out_path}")
    print(f"  Size={len(blob)} B | Name={d['name']} | CRC32=0x{d['crc32']:08x} | SHA256={d['sha256'][:16]}...")
    print(f"  Flags=0x{d['flags']:04x} ({format_flags(d['flags'])})")
    print(f"  gain_q8={d['gain_q8']} | mtx2_q9={[d['mtx2_q9'][0:3], d['mtx2_q9'][3:6], d['mtx2_q9'][6:9]]}")
    if d["flags"] & (DCAL_F_VPH_CABC_BYPASS | DCAL_F_VPH_CABC_CUSTOM):
        print(f"  vph_cabc: en={d['vph_cabc_en']}, mode={d['vph_cabc_mode']}, p4={[hex(b) for b in d['vph_cabc_p4']]}")
    if d["flags"] & DCAL_F_VPH_CABC_SUB:
        print(f"  vph_cabc_sub: en={d['vph_cabc_sub_en']}, thr={d['vph_cabc_sub_thr']}, p4={list(d['vph_cabc_sub_p4'])}")
    if d["flags"] & (DCAL_F_YCC2RGB_BT709 | DCAL_F_YCC2RGB_CUSTOM):
        print(f"  ycc2rgb={d['ycc2rgb']}")
    for c, ch in enumerate("RGB"):
        print(f"  gamma {ch}[32..40]={d['gamma_q10'][c][32:41]}")


def solve_open_loop(json_path: Path, out_path: Path, name: str, extra_flags: int, hw_opts: dict) -> None:
    _, lcd_map, common, L_map, Mn, _, _, _, _ = load_contact_json(json_path)

    w_rat = [(Mn[9][c] / max(L_map[9][c], 1e-9)) ** (1.0 / 2.2) for c in range(3)]
    max_wr = max(w_rat)
    gain_q8 = [max(220, min(256, round(256.0 * (w_rat[c] / max_wr)))) for c in range(3)]
    gain_f = [g / 256.0 for g in gain_q8]

    gray_ids = _gray_patch_ids(common, lcd_map)
    gamma_q10: list[list[int]] = []
    for c in range(3):
        xs = [0.0]
        ys = [1024.0]
        for idx in gray_ids:
            code_u8 = float(lcd_map[idx]["targetRGB"][0])
            node_x = interp1d(HW_GAMMA_CODE_XS, HW_GAMMA_NODE_YS, code_u8)
            if L_map[idx][c] > 1e-9 and Mn[idx][c] > 1e-9:
                need = ((Mn[idx][c] / L_map[idx][c]) ** (1.0 / 2.2)) / gain_f[c]
                xs.append(node_x)
                ys.append(max(768.0, min(1360.0, 1024.0 * need)))
        if len(ys) > 1:
            ys[0] = 0.5 * 1024.0 + 0.5 * ys[1]
        curve = [interp1d(xs, ys, float(n)) for n in range(NODE_WHITE + 1)]
        curve = smooth_curve(curve, passes=1)
        row = [max(700, min(1400, round(v))) for v in curve]
        row.extend([row[NODE_WHITE]] * (49 - len(row)))
        gamma_q10.append(row)

    mtx2_q9 = solve_decoupled_mtx2(L_map, Mn)
    flags = DCAL_F_ENABLE | DCAL_F_MTX2 | DCAL_F_GAMMA_SCALE | DCAL_F_GAIN | extra_flags
    blob = encode_dcal_bin(gain_q8, mtx2_q9, gamma_q10, name, flags=flags, **hw_opts)
    _write_and_report(blob, out_path, "Generated 1-shot DCAL.BIN (DCL3 v3)")


def solve_refine(
    json_path: Path,
    prev_bin: Path,
    out_path: Path,
    name: str,
    extra_flags: int,
    hw_overrides: dict,
    damping: float = 0.85,
) -> None:
    prev = decode_dcal_bin_full(prev_bin)
    if prev["master_enable"] == 0 or (prev["flags"] & DCAL_F_ENABLE) == 0 or (prev["flags"] & DCAL_F_BYPASS) != 0:
        raise ValueError(f"Cannot refine disabled/bypassed/cleared DCAL.BIN: {prev_bin}")
    if (prev["flags"] & DCAL_F_GAMMA_DIRECT) != 0 or (prev["flags"] & DCAL_F_GAMMA_SCALE) == 0:
        raise ValueError(f"solve_refine requires a DCAL_F_GAMMA_SCALE profile (got flags=0x{prev['flags']:04x})")
    gain_q8, mtx2_q9, prev_gam, prev_name = prev["gain_q8"], prev["mtx2_q9"], prev["gamma_q10"], prev["name"]
    _, lcd_map, common, L_map, Mn, _, _, _, _ = load_contact_json(json_path)

    gray_ids = _gray_patch_ids(common, lcd_map)
    new_gam: list[list[int]] = []
    for c in range(3):
        xs = [0.0]
        mults = [1.0]
        for idx in gray_ids:
            code_u8 = float(lcd_map[idx]["targetRGB"][0])
            node_x = interp1d(HW_GAMMA_CODE_XS, HW_GAMMA_NODE_YS, code_u8)
            if L_map[idx][c] > 1e-9 and Mn[idx][c] > 1e-9:
                corr = (Mn[idx][c] / L_map[idx][c]) ** (damping / 2.2)
                xs.append(node_x)
                mults.append(max(0.90, min(1.10, corr)))
        if len(mults) > 1:
            mults[0] = 0.5 + 0.5 * mults[1]
        curve = [prev_gam[c][n] * interp1d(xs, mults, float(n)) for n in range(NODE_WHITE + 1)]
        curve = smooth_curve(curve, passes=1)
        row = [max(700, min(1400, round(v))) for v in curve]
        row.extend([row[NODE_WHITE]] * (49 - len(row)))
        new_gam.append(row)

    preserved_base = prev["flags"] & (DCAL_F_GAIN | DCAL_F_MTX2)
    v3_mask = (
        DCAL_F_CHROMA4Q_BYPASS | DCAL_F_CHROMA4Q_CUSTOM
        | DCAL_F_ENH8_BYPASS | DCAL_F_ENH8_CUSTOM
        | DCAL_F_DSI_WRCABC
        | DCAL_F_VPH_CABC_BYPASS | DCAL_F_VPH_CABC_CUSTOM
        | DCAL_F_VPH_CABC_SUB
        | DCAL_F_YCC2RGB_BT709 | DCAL_F_YCC2RGB_CUSTOM
    )
    preserved_v3 = prev["flags"] & v3_mask
    if extra_flags & DCAL_F_CHROMA4Q_BYPASS:
        preserved_v3 &= ~DCAL_F_CHROMA4Q_CUSTOM
    if extra_flags & DCAL_F_ENH8_BYPASS:
        preserved_v3 &= ~DCAL_F_ENH8_CUSTOM
    if extra_flags & DCAL_F_VPH_CABC_BYPASS:
        preserved_v3 &= ~DCAL_F_VPH_CABC_CUSTOM
    if extra_flags & DCAL_F_VPH_CABC_CUSTOM:
        preserved_v3 &= ~DCAL_F_VPH_CABC_BYPASS
    if extra_flags & DCAL_F_YCC2RGB_BT709:
        preserved_v3 &= ~DCAL_F_YCC2RGB_CUSTOM
    if extra_flags & DCAL_F_YCC2RGB_CUSTOM:
        preserved_v3 &= ~DCAL_F_YCC2RGB_BT709
    flags = DCAL_F_ENABLE | DCAL_F_GAMMA_SCALE | preserved_base | preserved_v3 | extra_flags

    merged_hw = {
        "chroma4q": prev["chroma4q"],
        "enh_en": prev["enh_en"],
        "enh8": prev["enh8"],
        "dsi_wrcabc": prev["dsi_wrcabc"],
        "vph_cabc_en": prev["vph_cabc_en"],
        "vph_cabc_mode": prev["vph_cabc_mode"],
        "vph_cabc_p4": prev["vph_cabc_p4"],
        "vph_cabc_sub_en": prev["vph_cabc_sub_en"],
        "vph_cabc_sub_p4": prev["vph_cabc_sub_p4"],
        "vph_cabc_sub_thr": prev["vph_cabc_sub_thr"],
        "ycc2rgb": prev["ycc2rgb"],
    }
    merged_hw.update(hw_overrides)
    blob = encode_dcal_bin(gain_q8, mtx2_q9, new_gam, name, flags=flags, **merged_hw)
    _write_and_report(blob, out_path, f"Refined DCAL.BIN (DCL3 v3, {prev_name} -> {name})")


def _parse_int_csv(text: str, expected_len: int, label: str) -> list[int]:
    vals = [int(tok.strip(), 0) for tok in text.split(",") if tok.strip() != ""]
    if len(vals) != expected_len:
        raise SystemExit(f"{label} expects {expected_len} comma-separated integers, got {len(vals)}")
    return vals


def main() -> None:
    ap = argparse.ArgumentParser(description="Sony A7R5 Hardware LCD Calibration Solver (DCL3 v3, 864 B)")
    ap.add_argument("input", type=Path, nargs="?", default=None, help="DCAL_CONTACT_*.json exported from DisplayCalCam")
    ap.add_argument("-o", "--out", type=Path, default=Path("DCAL.BIN"), help="Output DCAL.BIN path")
    ap.add_argument("--name", default="R5_DCL3_CAL", help="Profile name inside DCAL.BIN (max 15 ASCII chars)")
    ap.add_argument("--refine", type=Path, default=None, help="Existing DCL3 v3 DCAL.BIN for 2nd-round closed-loop refinement")
    ap.add_argument("--verify", action="store_true", help="Evaluate Full ΔE00, Pure Chromaticity ΔE00, and Δu'v'")
    ap.add_argument("--inspect", type=Path, default=None, help="Decode and display a DCL3 v3 DCAL.BIN file")
    ap.add_argument("--bypass-only", action="store_true", help="Emit identity Gain/MTX2/Gamma DCL3 v3 with selected hardware flags (no JSON needed)")

    # Hardware pipeline control flags
    ap.add_argument("--bypass-all", action="store_true", help="Enable full linear bypass (VPH CABC OFF + Chroma4Q unity + Enh8 OFF + exact BT.601 YCC2RGB)")
    ap.add_argument("--bypass-vph-cabc", action="store_true", help="Disable VPH P1 on-chip CABC (0xf42a7200 b0=0, mode=0, p4={0,0,0x10,0x20})")
    ap.add_argument("--vph-cabc-en", type=int, choices=(0, 1), default=None, help="Custom VPH P1 CABC enable (0=OFF, 1=ON) at 0xf42a7200 b0")
    ap.add_argument("--vph-cabc-mode", type=int, default=None, help="Custom VPH P1 CABC mode (0..7) at 0xf42a7208 b0..2")
    ap.add_argument("--vph-cabc-p4", type=str, default=None, help="Custom VPH P1 CABC 4B params (a,b,c,d; a:0..7, b..d:0..63)")
    ap.add_argument("--vph-cabc-sub-en", type=int, choices=(0, 1), default=None, help="Custom VPH P1 CABC sub-block enable (0..1) at 0xf42a7210 b0")
    ap.add_argument("--vph-cabc-sub-thr", type=int, default=None, help="Custom VPH P1 CABC sub-block 9-bit threshold (0..511) at 0xf42a7204")
    ap.add_argument("--vph-cabc-sub-p4", type=str, default=None, help="Custom VPH P1 CABC sub-block 4B (a,b,c,d; a..b:0..7, c..d:0..3) at 0xf42a7210")
    ap.add_argument("--bypass-ycc2rgb-bt601", action="store_true", help="Force VPH P1 0xba5968 YCbCr->RGB matrix to exact BT.601 [256,256,256,0,-88,454,359,-183,0]")
    ap.add_argument("--bypass-ycc2rgb-bt709", action="store_true", help="Force VPH P1 0xba5968 YCbCr->RGB matrix to exact BT.709")
    ap.add_argument("--ycc2rgb", type=str, default=None, help="Custom 9x s11 YCbCr->RGB coefficients (comma-separated, Q8=256)")
    ap.add_argument("--bypass-chroma4q", action="store_true", help="Bypass VPH P1 0xba578c 4-quadrant YCbCr chroma matrix")
    ap.add_argument("--bypass-enh8", action="store_true", help="Bypass VPH P1 0xba58f8/0xba590e nonlinear enhancer")
    ap.add_argument("--dsi-wrcabc", type=lambda s: int(s, 0), default=None, help="Optional ILI7807 MIPI DSI DCS 0x55 value (e.g. 0x00)")
    args = ap.parse_args()

    if args.inspect is not None:
        inspect_dcal_bin(args.inspect)
        return

    extra_flags = 0
    hw_overrides: dict = {}

    if args.bypass_all or args.bypass_chroma4q:
        extra_flags |= DCAL_F_CHROMA4Q_BYPASS
    if args.bypass_all or args.bypass_enh8:
        extra_flags |= DCAL_F_ENH8_BYPASS
    if args.dsi_wrcabc is not None:
        if not (0 <= args.dsi_wrcabc <= 255):
            raise SystemExit(f"--dsi-wrcabc must be in 0..255, got {args.dsi_wrcabc}")
        extra_flags |= DCAL_F_DSI_WRCABC
        hw_overrides["dsi_wrcabc"] = args.dsi_wrcabc

    custom_cabc = args.vph_cabc_en is not None or args.vph_cabc_mode is not None or args.vph_cabc_p4 is not None
    if custom_cabc:
        extra_flags |= DCAL_F_VPH_CABC_CUSTOM
        if args.vph_cabc_en is not None:
            hw_overrides["vph_cabc_en"] = args.vph_cabc_en
        if args.vph_cabc_mode is not None:
            hw_overrides["vph_cabc_mode"] = args.vph_cabc_mode
        if args.vph_cabc_p4 is not None:
            hw_overrides["vph_cabc_p4"] = bytes(_parse_int_csv(args.vph_cabc_p4, 4, "--vph-cabc-p4"))
    elif args.bypass_all or args.bypass_vph_cabc:
        extra_flags |= DCAL_F_VPH_CABC_BYPASS

    custom_sub = (
        args.vph_cabc_sub_en is not None
        or args.vph_cabc_sub_thr is not None
        or args.vph_cabc_sub_p4 is not None
    )
    if custom_sub:
        extra_flags |= DCAL_F_VPH_CABC_SUB
        if args.vph_cabc_sub_en is not None:
            hw_overrides["vph_cabc_sub_en"] = args.vph_cabc_sub_en
        if args.vph_cabc_sub_thr is not None:
            hw_overrides["vph_cabc_sub_thr"] = args.vph_cabc_sub_thr
        if args.vph_cabc_sub_p4 is not None:
            hw_overrides["vph_cabc_sub_p4"] = bytes(_parse_int_csv(args.vph_cabc_sub_p4, 4, "--vph-cabc-sub-p4"))

    if args.ycc2rgb is not None:
        extra_flags |= DCAL_F_YCC2RGB_CUSTOM
        hw_overrides["ycc2rgb"] = _parse_int_csv(args.ycc2rgb, 9, "--ycc2rgb")
    elif args.bypass_ycc2rgb_bt709:
        extra_flags |= DCAL_F_YCC2RGB_BT709
    elif args.bypass_all or args.bypass_ycc2rgb_bt601:
        extra_flags |= DCAL_F_YCC2RGB_CUSTOM
        hw_overrides["ycc2rgb"] = list(YCC2RGB_BT601)

    if args.bypass_only:
        flags = DCAL_F_ENABLE | extra_flags
        if flags == DCAL_F_ENABLE:
            flags |= DCAL_F_VPH_CABC_BYPASS | DCAL_F_CHROMA4Q_BYPASS | DCAL_F_ENH8_BYPASS | DCAL_F_YCC2RGB_CUSTOM
            hw_overrides["ycc2rgb"] = list(YCC2RGB_BT601)
        blob = encode_dcal_bin(
            [256, 256, 256],
            [512, 0, 0, 0, 512, 0, 0, 0, 512],
            [[1024] * 49] * 3,
            args.name,
            flags=flags,
            **hw_overrides,
        )
        _write_and_report(blob, args.out, "Generated bypass-only DCAL.BIN (DCL3 v3)")
        return

    if args.input is None:
        ap.error("input DCAL_CONTACT_*.json is required unless --bypass-only or --inspect is used")

    if args.verify:
        verify_contact_json(args.input)
    elif args.refine is not None:
        solve_refine(args.input, args.refine, args.out, args.name, extra_flags=extra_flags, hw_overrides=hw_overrides)
    else:
        solve_open_loop(args.input, args.out, args.name, extra_flags=extra_flags, hw_opts=hw_overrides)


if __name__ == "__main__":
    main()
