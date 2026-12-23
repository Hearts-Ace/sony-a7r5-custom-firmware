#!/usr/bin/env python3
"""
Sony ILCE-7RM5 (A7R5) Firmware 4.83 (4.82+) Hardware LCD Calibration Solver (Contact Mode)
================================================================================
Generates and verifies 800-byte 'DCL2' v2 DCAL.BIN files for the BIONZ XR VPH P1
display pipeline (pre-gamma Gain + 3x3 MTX2 + 49-node per-channel Gamma Scale +
32B 4-quadrant YCbCr chroma matrix + 1+8B nonlinear enhancer) and Ilitek ILI7807
MIPI DSI DCS 0x55 (WRCABC/CE) override from 18-patch 5x-telephoto contact
measurements (DCAL_CONTACT_V2 JSON).

Verified A7R5 Hardware Physics:
  1. SDR 0..255 maps non-uniformly onto VPH P1 Gamma nodes 0..40 (nodes 0..15
     step 16, nodes 16..40 step 32; nodes 41..48 are >100% headroom and must
     stay flat = node 40).
  2. VPH P1 initializes two active factory nonlinear blocks on LCD:
     - 0xba578c: 32B dual 4-quadrant YCbCr chroma matrix
     - 0xba58f8 / 0xba590e: 1+8B nonlinear enhancer
     Plus the LCD DDIC is Ilitek ILI7807 (MIPI DSI DCS 0x55 WRCABC/CE).
  3. VPH P1 MTX2 operates in gamma-encoded (~2.2) space; keeping row sums == 512
     leaves neutral grays and white strictly invariant while decoupling chromaticity.

Usage:
  # 1-shot open-loop calibration from uncalibrated 18-patch JSON:
  python3 solve_dcal.py DCAL_CONTACT_uncal.json -o DCAL.BIN [--bypass-all3]

  # Optional 2nd-round closed-loop refinement from post-calibration JSON:
  python3 solve_dcal.py DCAL_CONTACT_after.json --refine DCAL.BIN -o DCAL_v2.BIN

  # Verify full ΔE00, pure chromaticity ΔE00 (Y-matched), and CIE 1976 Δu'v':
  python3 solve_dcal.py DCAL_CONTACT_after.json --verify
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

DCAL_FILE_MAGIC = 0x324C4344  # 'DCL2'
DCAL_FILE_VERSION = 2
DCAL_FILE_SIZE = 800
DCAL_PROFILE_SIZE = 384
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

CHROMA4Q_UNITY = bytes(([0x40] * 8 + [0x00] * 8) * 2)

# Empirically verified non-uniform Sony VPH P1 49-node Gamma index mapping
# (measured via R1->R2->R3 differential response on ILCE-7RM5 FW 4.81)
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
# DCL2 v2 Binary Codec (800 Bytes)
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
) -> bytes:
    if flags is None:
        flags = DCAL_F_ENABLE | DCAL_F_MTX2 | DCAL_F_GAMMA_SCALE | DCAL_F_GAIN
    if (flags & ~0x7FF) != 0:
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
        return bytes(buf)

    lcd_bin = encode_profile(flags, gain_q8, mtx2_q9, gamma_q10, name, chroma4q, enh_en, enh8, dsi_wrcabc)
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
    )
    body = struct.pack("<4I", 1, 0, 0, 0) + lcd_bin + evf_bin
    crc = zlib.crc32(body) & 0xFFFFFFFF
    full = struct.pack("<4I", DCAL_FILE_MAGIC, DCAL_FILE_VERSION, DCAL_FILE_SIZE, crc) + body
    assert len(full) == DCAL_FILE_SIZE
    return full


def decode_dcal_bin_full(path: Path) -> dict:
    blob = path.read_bytes()
    if len(blob) != DCAL_FILE_SIZE:
        raise ValueError(f"Expected {DCAL_FILE_SIZE}-byte DCL2 v2 DCAL.BIN, got {len(blob)} bytes")
    magic, ver, size, crc = struct.unpack_from("<4I", blob, 0)
    if magic != DCAL_FILE_MAGIC or ver != DCAL_FILE_VERSION or size != DCAL_FILE_SIZE:
        raise ValueError("Invalid DCL2 v2 DCAL.BIN header")
    if (zlib.crc32(blob[16:]) & 0xFFFFFFFF) != crc:
        raise ValueError("DCAL.BIN CRC32 mismatch")
    master_enable = struct.unpack_from("<I", blob, 16)[0]
    lcd = blob[32 : 32 + DCAL_PROFILE_SIZE]
    flags = struct.unpack_from("<I", lcd, 0)[0]
    gain_q8 = list(struct.unpack_from("<3H", lcd, 4))
    mtx2_q9 = list(struct.unpack_from("<9h", lcd, 10))
    gamma_q10 = [list(struct.unpack_from("<49H", lcd, 28 + c * 98)) for c in range(3)]
    name = lcd[324:340].split(b"\x00", 1)[0].decode("ascii", errors="ignore")
    return {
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
    }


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

    # White-anchored luminance alignment (G channel of #9 White_100)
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
        ("6 RGBCMY (non-additive)", [i for i in range(10, 16) if i in metrics]),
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
    """
    Compute luminance-decoupled, encoded-domain (gamma ~2.2) pure-chromaticity MTX2
    with strict row sums == 512 (zero neutral-gray perturbation).

    1. Build white-balanced primary matrices C_lcd_wb, C_mac_wb so C * [1,1,1]^T == White.
    2. Compute linear chromaticity transfer M_wb = C_lcd_wb^-1 * C_mac_wb (auto row sum = 1).
    3. Apply verified gamma-2.2 encoded-domain damping so Green/Cyan/Yellow/Natural
       chromaticity pulls cleanly inward without crashing Red/Magenta brightness,
       balancing R_Magenta (512 - m01) with B_Magenta (512 - m21).
    """
    C_lcd = [[L_map[10][r], L_map[11][r], L_map[12][r]] for r in range(3)]
    C_mac = [[Mn[10][r], Mn[11][r], Mn[12][r]] for r in range(3)]
    alpha = mat3_vec(mat3_inv(C_lcd), Mn[9])
    beta = mat3_vec(mat3_inv(C_mac), Mn[9])
    C_lcd_wb = [[C_lcd[r][c] * alpha[c] for c in range(3)] for r in range(3)]
    C_mac_wb = [[C_mac[r][c] * beta[c] for c in range(3)] for r in range(3)]
    M_wb = mat3_mul(mat3_inv(C_lcd_wb), C_mac_wb)

    # Convert to Q9 off-diagonals with encoded-domain Magenta-balanced damping
    raw_q9 = [[M_wb[r][c] * 512.0 for c in range(3)] for r in range(3)]
    m21 = max(-24, min(52, round(raw_q9[2][1] * 1.12)))
    # Cap m01 close to m21 (+6 headroom) so R_Magenta = 512 - m01 matches B_Magenta = 512 - m21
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


def solve_open_loop(
    json_path: Path,
    out_path: Path,
    name: str,
    extra_flags: int = 0,
    dsi_wrcabc: int = 0,
) -> None:
    _, lcd_map, common, L_map, Mn, _, _, _, _ = load_contact_json(json_path)

    # 1. Pre-gamma coarse Gain from #9 White_100 (capped <= 256)
    w_rat = [(Mn[9][c] / max(L_map[9][c], 1e-9)) ** (1.0 / 2.2) for c in range(3)]
    max_wr = max(w_rat)
    gain_q8 = [max(220, min(256, round(256.0 * (w_rat[c] / max_wr)))) for c in range(3)]
    gain_f = [g / 256.0 for g in gain_q8]

    # 2. Exact 49-node Gamma Scale mapped onto SDR nodes 0..NODE_WHITE (40), 41..48 flat
    gray_ids = _gray_patch_ids(common, lcd_map)
    gamma_q10: list[list[int]] = []
    for c in range(3):
        xs = [0.0]
        ys = [1024.0]
        for idx in gray_ids:
            code_u8 = float(lcd_map[idx]["targetRGB"][0])
            node_x = interp1d(HW_GAMMA_CODE_XS, HW_GAMMA_NODE_YS, code_u8)
            if L_map[idx][c] > 1e-9 and Mn[idx][c] > 1e-9:
                # Total drive scale needed in gamma-2.2 domain, divided by pre-gamma gain_f[c]
                need = ((Mn[idx][c] / L_map[idx][c]) ** (1.0 / 2.2)) / gain_f[c]
                xs.append(node_x)
                ys.append(max(768.0, min(1360.0, 1024.0 * need)))
        # Anchor node 0 gently to first measured gray
        if len(ys) > 1:
            ys[0] = 0.5 * 1024.0 + 0.5 * ys[1]
        curve = [interp1d(xs, ys, float(n)) for n in range(NODE_WHITE + 1)]
        curve = smooth_curve(curve, passes=1)
        row = [max(700, min(1400, round(v))) for v in curve]
        row.extend([row[NODE_WHITE]] * (49 - len(row)))
        gamma_q10.append(row)

    # 3. Luminance-decoupled pure-chromaticity MTX2 (strict row sums == 512)
    mtx2_q9 = solve_decoupled_mtx2(L_map, Mn)

    flags = DCAL_F_ENABLE | DCAL_F_MTX2 | DCAL_F_GAMMA_SCALE | DCAL_F_GAIN | extra_flags
    blob = encode_dcal_bin(gain_q8, mtx2_q9, gamma_q10, name, flags=flags, dsi_wrcabc=dsi_wrcabc)
    out_path.write_bytes(blob)
    crc = struct.unpack_from("<I", blob, 12)[0]
    sha = hashlib.sha256(blob).hexdigest()[:16]
    print(f"Generated 1-shot DCAL.BIN (DCL2 v2) -> {out_path}")
    print(f"  Size={len(blob)} B | Name={name} | Flags=0x{flags:03x} | CRC32=0x{crc:08x} | SHA256={sha}...")
    print(f"  gain_q8={gain_q8}")
    print(f"  mtx2_q9={[mtx2_q9[0:3], mtx2_q9[3:6], mtx2_q9[6:9]]}")
    for c, ch in enumerate("RGB"):
        print(f"  gamma {ch}[32..40]={gamma_q10[c][32:41]}")


def solve_refine(
    json_path: Path,
    prev_bin: Path,
    out_path: Path,
    name: str,
    damping: float = 0.85,
    extra_flags: int = 0,
    dsi_wrcabc: int | None = None,
) -> None:
    prev = decode_dcal_bin_full(prev_bin)
    if prev["master_enable"] == 0 or (prev["flags"] & DCAL_F_ENABLE) == 0 or (prev["flags"] & DCAL_F_BYPASS) != 0:
        raise ValueError(f"Cannot refine disabled/bypassed/cleared DCAL.BIN: {prev_bin}")
    if (prev["flags"] & DCAL_F_GAMMA_DIRECT) != 0 or (prev["flags"] & DCAL_F_GAMMA_SCALE) == 0:
        raise ValueError(f"solve_refine requires a DCAL_F_GAMMA_SCALE profile (got flags=0x{prev['flags']:03x})")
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

    base_mask = DCAL_F_GAIN | DCAL_F_MTX2
    preserved_base = prev["flags"] & base_mask
    v2_mask = DCAL_F_CHROMA4Q_BYPASS | DCAL_F_CHROMA4Q_CUSTOM | DCAL_F_ENH8_BYPASS | DCAL_F_ENH8_CUSTOM | DCAL_F_DSI_WRCABC
    preserved_v2 = prev["flags"] & v2_mask
    if extra_flags & DCAL_F_CHROMA4Q_BYPASS:
        preserved_v2 &= ~DCAL_F_CHROMA4Q_CUSTOM
    if extra_flags & DCAL_F_ENH8_BYPASS:
        preserved_v2 &= ~DCAL_F_ENH8_CUSTOM
    flags = DCAL_F_ENABLE | DCAL_F_GAMMA_SCALE | preserved_base | preserved_v2 | extra_flags
    eff_dsi = prev["dsi_wrcabc"] if dsi_wrcabc is None else dsi_wrcabc
    blob = encode_dcal_bin(
        gain_q8,
        mtx2_q9,
        new_gam,
        name,
        flags=flags,
        chroma4q=prev["chroma4q"],
        enh_en=prev["enh_en"],
        enh8=prev["enh8"],
        dsi_wrcabc=eff_dsi,
    )
    out_path.write_bytes(blob)
    crc = struct.unpack_from("<I", blob, 12)[0]
    sha = hashlib.sha256(blob).hexdigest()[:16]
    print(f"Refined DCAL.BIN (DCL2 v2, {prev_name} -> {name}) -> {out_path}")
    print(f"  Size={len(blob)} B | Flags=0x{flags:03x} | CRC32=0x{crc:08x} | SHA256={sha}...")
    print(f"  gain_q8={gain_q8} | mtx2_q9={[mtx2_q9[0:3], mtx2_q9[3:6], mtx2_q9[6:9]]}")
    for c, ch in enumerate("RGB"):
        print(f"  gamma {ch}[32..40]={new_gam[c][32:41]}")


def main() -> None:
    ap = argparse.ArgumentParser(description="Sony A7R5 4.83 (4.82+) Contact-Mode Hardware LCD Calibration Solver (DCL2 v2)")
    ap.add_argument("input", type=Path, help="DCAL_CONTACT_*.json exported from DisplayCalCam")
    ap.add_argument("-o", "--out", type=Path, default=Path("DCAL.BIN"), help="Output DCAL.BIN path")
    ap.add_argument("--name", default="R5_5X_CAL", help="Profile name inside DCAL.BIN (max 15 ASCII chars)")
    ap.add_argument("--refine", type=Path, default=None, help="Existing DCAL.BIN for 2nd-round closed-loop refinement")
    ap.add_argument("--verify", action="store_true", help="Evaluate Full ΔE00, Pure Chromaticity ΔE00, and Δu'v'")
    ap.add_argument("--bypass-chroma4q", action="store_true", help="Bypass VPH P1 0xba578c 4-quadrant YCbCr chroma matrix")
    ap.add_argument("--bypass-enh8", action="store_true", help="Bypass VPH P1 0xba58f8/0xba590e nonlinear enhancer")
    ap.add_argument("--dsi-wrcabc", type=lambda s: int(s, 0), default=None, help="Send ILI7807 MIPI DSI DCS 0x55 value (e.g. 0x00)")
    ap.add_argument("--bypass-all3", action="store_true", help="Enable all 3 v2 bypasses (chroma4q + enh8 + DSI 0x55=0x00)")
    args = ap.parse_args()

    if args.dsi_wrcabc is not None and not (0 <= args.dsi_wrcabc <= 255):
        raise SystemExit(f"--dsi-wrcabc must be in 0..255, got {args.dsi_wrcabc}")
    extra_flags = 0
    dsi_val: int | None = None
    if args.bypass_all3 or args.bypass_chroma4q:
        extra_flags |= DCAL_F_CHROMA4Q_BYPASS
    if args.bypass_all3 or args.bypass_enh8:
        extra_flags |= DCAL_F_ENH8_BYPASS
    if args.bypass_all3 or args.dsi_wrcabc is not None:
        extra_flags |= DCAL_F_DSI_WRCABC
        dsi_val = 0 if args.dsi_wrcabc is None else args.dsi_wrcabc

    if args.verify:
        verify_contact_json(args.input)
    elif args.refine is not None:
        solve_refine(args.input, args.refine, args.out, args.name, extra_flags=extra_flags, dsi_wrcabc=dsi_val)
    else:
        solve_open_loop(args.input, args.out, args.name, extra_flags=extra_flags, dsi_wrcabc=0 if dsi_val is None else dsi_val)


if __name__ == "__main__":
    main()
