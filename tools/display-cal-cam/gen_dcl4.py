#!/usr/bin/env python3
"""Generate a 2,064-byte Sony A7R V (ILCE-7RM5) 'DCL4' v4 DCAL.BIN file.

Combines:
  1. Proven VPH P1 LCD hardware base from R5_LCD_PHYSICS_AND_CALIBRATION.md
     (VPH_CABC_BYPASS, CHROMA4Q_BYPASS, ENH8_BYPASS, standard BT.601 YCC2RGB,
      identity MTX2, V3_PHOTO_FINAL GAIN + 49-pt GAMMA_SCALE).
  2. VFX4B MLUT linear-light analytic calibration (1,616 B):
     - Linear-light 3x3 sRGB contraction matrix M_wb in Q14 (16384 = 1.0)
     - 257-point uniform Q20 De-Gamma EOTF (u^2.2, 1048576 = 1.0)
     - 274-point clz log-segmented Q13 Re-Gamma OETF (u^(1/2.2), 8191 = 1.0)

Usage:
  python3 gen_dcl4.py --out DCAL.BIN
"""
import argparse
import math
from pathlib import Path
import struct
import zlib

DCAL_FILE_MAGIC = 0x344C4344  # "DCL4" LE
DCAL_FILE_VERSION = 4
DCAL_PROFILE_SIZE = 416
DCAL_ANALYTIC_SIZE = 1616
DCAL_FILE_SIZE = 32 + DCAL_PROFILE_SIZE + DCAL_ANALYTIC_SIZE  # 2,064 B

# VPH P1 + MLUT flags
DCAL_F_ENABLE = 1 << 0
DCAL_F_MTX2 = 1 << 1
DCAL_F_GAMMA_SCALE = 1 << 3
DCAL_F_GAIN = 1 << 4
DCAL_F_CHROMA4Q_BYPASS = 1 << 6
DCAL_F_ENH8_BYPASS = 1 << 8
DCAL_F_VPH_CABC_BYPASS = 1 << 11
DCAL_F_YCC2RGB_CUSTOM = 1 << 15
DCAL_F_ANALYTIC = 1 << 16

# Analytic flags
DCAL_AF_ENABLE = 1 << 0
DCAL_AF_LIN_MTX = 1 << 1
DCAL_AF_DEGAMMA = 1 << 2
DCAL_AF_REGAMMA = 1 << 3

# Empirically measured Sony A7R5 LCD physical parameters (R5_LCD_PHYSICS_AND_CALIBRATION.md)
# Ideal linear-light P3->sRGB contraction matrix M_wb (rows sum to 1.0)
R5_M_WB = (
    ( 0.8008,  0.2093, -0.0101),
    ( 0.0326,  0.9704, -0.0031),
    ( 0.0107,  0.0857,  0.9035),
)
# Standard BT.601 YCbCr->RGB (Sony 0x005313aa, Q8 = 256)
R5_YCC2RGB_BT601 = (256, 256, 256, 0, -88, 454, 359, -183, 0)
# V3_PHOTO_FINAL white-point gain (Q8 = 256) and 49-pt Gamma scale (Q10 = 1024)
R5_GAIN_Q8 = (248, 253, 256)
R5_GAMMA_TAIL_32_40 = (
    (1085, 1088, 1088, 1086, 1080, 1069, 1055, 1040, 1026),  # R[32..40]
    (1072, 1076, 1078, 1077, 1073, 1066, 1057, 1047, 1036),  # G[32..40]
    (1104, 1106, 1108, 1106, 1099, 1087, 1070, 1052, 1033),  # B[32..40]
)


def build_gamma_scale_49() -> list[list[int]]:
    """Build 3x49 Q10 Gamma scale table preserving V3_PHOTO_FINAL nodes [32..40] and holding [41..48]."""
    out = []
    for c in range(3):
        row = [1024] * 49
        # Smoothly ramp from 1024 at node 0 to tail[0] at node 32, then exact V3_PHOTO_FINAL [32..40]
        t0 = R5_GAMMA_TAIL_32_40[c][0]
        for i in range(32):
            row[i] = int(round(1024 + (t0 - 1024) * (i / 32.0)))
        for j, val in enumerate(R5_GAMMA_TAIL_32_40[c]):
            row[32 + j] = val
        for i in range(41, 49):
            row[i] = R5_GAMMA_TAIL_32_40[c][-1]
        out.append(row)
    return out


def encode_vph_profile(name: str = 'R5_DCL4_MLUT') -> bytes:
    flags = (
        DCAL_F_ENABLE
        | DCAL_F_GAIN
        | DCAL_F_MTX2
        | DCAL_F_GAMMA_SCALE
        | DCAL_F_CHROMA4Q_BYPASS
        | DCAL_F_ENH8_BYPASS
        | DCAL_F_VPH_CABC_BYPASS
        | DCAL_F_YCC2RGB_CUSTOM
        | DCAL_F_ANALYTIC
    )
    mtx2_identity = (512, 0, 0, 0, 512, 0, 0, 0, 512)
    gamma = build_gamma_scale_49()
    name_bytes = name.encode('ascii')[:15].ljust(16, b'\x00')
    chroma4q_unity = bytes([0x40] * 8 + [0x00] * 8 + [0x40] * 8 + [0x00] * 8)

    buf = bytearray(DCAL_PROFILE_SIZE)
    struct.pack_into('<I', buf, 0, flags)
    struct.pack_into('<3H', buf, 4, *R5_GAIN_Q8)
    struct.pack_into('<9h', buf, 10, *mtx2_identity)
    off = 28
    for c in range(3):
        struct.pack_into('<49H', buf, off, *gamma[c])
        off += 98
    struct.pack_into('<H', buf, 322, 0)
    buf[324:340] = name_bytes
    buf[340:372] = chroma4q_unity
    buf[372] = 0  # enh_en
    buf[373:381] = bytes(8)
    buf[381] = 0  # dsi_wrcabc
    buf[382] = 0  # vph_cabc_en = OFF
    buf[383] = 0  # vph_cabc_mode = 0
    buf[384:388] = bytes((0x00, 0x00, 0x10, 0x20))
    buf[388] = 1  # vph_cabc_sub_en (stock default)
    buf[389:393] = bytes((5, 5, 1, 3))
    buf[393] = 0
    struct.pack_into('<H', buf, 394, 0)
    struct.pack_into('<9h', buf, 396, *R5_YCC2RGB_BT601)
    buf[414:416] = b'\x00\x00'
    return bytes(buf)


def build_analytic(gamma_val: float = 2.2) -> tuple[bytes, list[int], list[int], list[int]]:
    aflags = DCAL_AF_ENABLE | DCAL_AF_LIN_MTX | DCAL_AF_DEGAMMA | DCAL_AF_REGAMMA
    lin_mtx = [int(round(x * 16384.0)) for row in R5_M_WB for x in row]
    assert all(-65536 <= m <= 65535 for m in lin_mtx)

    degamma = [0] + [min(1048576, int(round(((i / 256.0) ** gamma_val) * 1048576.0))) for i in range(1, 257)]
    assert degamma[0] == 0 and all(degamma[i] <= degamma[i + 1] <= 1048576 for i in range(256))

    regamma = [0] * 274
    for i in range(1, 16):
        regamma[i] = min(8191, int(round(((i / 1048576.0) ** (1.0 / gamma_val)) * 8191.0)))
    for oct_i in range(16):  # msb = 4..19
        base = 1 << (oct_i + 4)
        step = 1 << oct_i
        for sub in range(16):
            lin = base + sub * step
            regamma[16 + (oct_i << 4) + sub] = min(8191, int(round(((lin / 1048576.0) ** (1.0 / gamma_val)) * 8191.0)))
    regamma[272] = 8191
    regamma[273] = 0
    assert regamma[0] == 0 and all(regamma[i] <= regamma[i + 1] <= 8191 for i in range(272)) and regamma[273] == 0

    buf = bytearray(DCAL_ANALYTIC_SIZE)
    struct.pack_into('<I', buf, 0x000, aflags)
    struct.pack_into('<9i', buf, 0x004, *lin_mtx)
    struct.pack_into('<257I', buf, 0x028, *degamma)
    struct.pack_into('<274H', buf, 0x42c, *regamma)
    return bytes(buf), lin_mtx, degamma, regamma


def self_check_fixed_point(lin_mtx: list[int], degamma: list[int], regamma: list[int], gamma_val: float = 2.2) -> float:
    def eval_dg(q13: int) -> int:
        v = 8192 if q13 >= 8191 else q13
        idx, frac = v >> 5, v & 31
        if idx >= 256:
            return degamma[256]
        return degamma[idx] + (((degamma[idx + 1] - degamma[idx]) * frac + 16) >> 5)

    def eval_rg(lin: int) -> int:
        if lin <= 0:
            return 0
        if lin >= 1048576:
            return 8191
        if lin < 16:
            return regamma[lin]
        msb = lin.bit_length() - 1
        sh = msb - 4
        idx = 16 + (sh << 4) + ((lin >> sh) & 15)
        y0, y1 = regamma[idx], regamma[idx + 1]
        if sh == 0:
            return y0
        frac = lin & ((1 << sh) - 1)
        return y0 + (((y1 - y0) * frac + (1 << (sh - 1))) >> sh)

    max_err_255 = 0.0
    for r in range(17):
        for g in range(17):
            for b in range(17):
                rq = 8191 if r == 16 else (r << 9)
                gq = 8191 if g == 16 else (g << 9)
                bq = 8191 if b == 16 else (b << 9)
                lr, lg, lb = eval_dg(rq), eval_dg(gq), eval_dg(bq)
                elr, elg, elb = (rq / 8191.0) ** gamma_val, (gq / 8191.0) ** gamma_val, (bq / 8191.0) ** gamma_val
                for c in range(3):
                    acc = lin_mtx[c * 3] * lr + lin_mtx[c * 3 + 1] * lg + lin_mtx[c * 3 + 2] * lb
                    q13_out = eval_rg((acc + 8192) >> 14)
                    ex_lin = max(0.0, min(1.0, R5_M_WB[c][0] * elr + R5_M_WB[c][1] * elg + R5_M_WB[c][2] * elb))
                    err = abs((q13_out / 8191.0 - ex_lin ** (1.0 / gamma_val)) * 255.0)
                    if err > max_err_255:
                        max_err_255 = err
    return max_err_255


def generate_dcl4(gamma_val: float = 2.2, name: str = 'R5_DCL4_MLUT') -> tuple[bytes, int, float]:
    lcd_bytes = encode_vph_profile(name=name)
    ana_bytes, lin_mtx, degamma, regamma = build_analytic(gamma_val=gamma_val)
    max_err = self_check_fixed_point(lin_mtx, degamma, regamma, gamma_val=gamma_val)
    assert max_err < 0.5, f'Fixed-point composition error too high: {max_err:.4f}/255'

    out = bytearray(DCAL_FILE_SIZE)
    struct.pack_into('<5I3I', out, 0, DCAL_FILE_MAGIC, DCAL_FILE_VERSION, DCAL_FILE_SIZE, 0, 1, 0, 0, 0)
    out[32:32 + DCAL_PROFILE_SIZE] = lcd_bytes
    out[32 + DCAL_PROFILE_SIZE:] = ana_bytes
    crc = zlib.crc32(out[16:]) & 0xFFFFFFFF
    struct.pack_into('<I', out, 12, crc)
    assert (zlib.crc32(out[16:]) & 0xFFFFFFFF) == crc and len(out) == DCAL_FILE_SIZE
    return bytes(out), crc, max_err


def main() -> None:
    parser = argparse.ArgumentParser(description='Generate Sony A7R5 DCL4 v4 DCAL.BIN (2,064 B)')
    parser.add_argument('--out', type=Path, default=Path('DCAL.BIN'), help='Output DCAL.BIN path')
    parser.add_argument('--gamma', type=float, default=2.2, help='Panel EOTF gamma (default: 2.2)')
    parser.add_argument('--name', type=str, default='R5_DCL4_MLUT', help='Profile label (<=15 ASCII chars)')
    args = parser.parse_args()

    blob, crc, max_err = generate_dcl4(gamma_val=args.gamma, name=args.name)
    args.out.write_bytes(blob)
    print(f'Wrote {args.out} ({len(blob)} B, DCL4 v4, CRC32=0x{crc:08x}, 4913-node max_err={max_err:.4f}/255)')


if __name__ == '__main__':
    main()
