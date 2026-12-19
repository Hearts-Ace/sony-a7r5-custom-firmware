#!/usr/bin/env python3
"""Zero-dependency Sony ILCE-7RM5 (4.81+) Display Calibration Solver (DisplayCalCam -> DCAL.BIN).

Usage:
  python3 solve_dcal.py <input.dng> [output_DCAL.BIN] [--name R5_MAC_CAL]
  python3 solve_dcal.py <after.dng> --verify

Pipeline:
  1. Decodes 12-bit linear Apple Lossless JPEG Bayer DNG via dng_bayer_dec (auto-compiled with cc if needed).
  2. Auto-detects all 8 corner fiducial rings (Top = Camera LCD, Bottom = Mac Reference in Portrait).
  3. Solves 3x3 DLT homographies for both screens and samples inner 50% core of all 45 patches.
  4. Applies 4-corner white-fiducial bilinear flat-field correction.
  5. Solves Sony VPH P1 hardware parameters in non-linear voltage/gamma space (matching real hardware):
       - Pre-gamma 8-bit Gain (Q8, <= 256, zero clipping)
       - Unit-row-sum 3x3 MTX2 (Q9, row sums == 512) optimized directly in voltage domain for CIEDE2000
       - Smooth 49-node per-channel Gamma Scale (Q10, 1024 = 1.0)
  6. Encodes and CRC32-verifies the 712-byte 'DCL2' DCAL.BIN for R5 4.81+.
"""
from __future__ import annotations

import argparse
import array
import hashlib
import json
import math
import pathlib
import statistics
import struct
import subprocess
import tempfile
import zlib

RAW_W, RAW_H = 4224, 3024
BL, WL = 528.0, 4095.0 - 528.0
DCAL_FILE_MAGIC = 0x324C4344
DCAL_FILE_VERSION = 1
DCAL_FILE_SIZE = 712


def read_png(path: pathlib.Path):
    data = path.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", f"Not a PNG: {path}"
    pos = 8
    idat = bytearray()
    w = h = ct = 0
    while pos < len(data):
        ln, typ = struct.unpack(">I4s", data[pos : pos + 8])
        chunk = data[pos + 8 : pos + 8 + ln]
        pos += 12 + ln
        if typ == b"IHDR":
            w, h, _bd, ct = struct.unpack(">IIBB", chunk[:10])
        elif typ == b"IDAT":
            idat.extend(chunk)
        elif typ == b"IEND":
            break
    bpp = {2: 3, 6: 4}[ct]
    raw = zlib.decompress(bytes(idat))
    stride = w * bpp
    out = bytearray(h * stride)
    for y in range(h):
        ft = raw[y * (stride + 1)]
        row = raw[y * (stride + 1) + 1 : (y + 1) * (stride + 1)]
        o = y * stride
        for i in range(stride):
            x = row[i]
            a = out[o + i - bpp] if i >= bpp else 0
            b = out[o - stride + i] if y > 0 else 0
            c = out[o - stride + i - bpp] if (y > 0 and i >= bpp) else 0
            if ft == 0:
                v = x
            elif ft == 1:
                v = (x + a) & 0xFF
            elif ft == 2:
                v = (x + b) & 0xFF
            elif ft == 3:
                v = (x + ((a + b) >> 1)) & 0xFF
            elif ft == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                v = (x + pr) & 0xFF
            else:
                raise ValueError(f"Unsupported PNG filter {ft}")
            out[o + i] = v
    return w, h, bpp, bytes(out)


def parse_ref_chart(chart_png: pathlib.Path):
    rw, rh, bpp, buf = read_png(chart_png)

    def ref_px(x: int, y: int):
        o = (y * rw + x) * bpp
        return (buf[o], buf[o + 1], buf[o + 2])

    bg = ref_px(10, 10)

    def find_ref_fid(y0: int, y1: int, x0: int, x1: int):
        sx = sy = n = 0
        for y in range(y0, y1):
            for x in range(x0, x1):
                r, g, b = ref_px(x, y)
                if r > 220 and g > 220 and b > 220:
                    sx += x
                    sy += y
                    n += 1
        return (sx / n, sy / n)

    ref_fids = [
        find_ref_fid(0, 120, 0, 120),
        find_ref_fid(0, 120, rw - 120, rw),
        find_ref_fid(rh - 120, rh, rw - 120, rw),
        find_ref_fid(rh - 120, rh, 0, 120),
    ]

    ys = []
    in_seg = False
    s = 0
    for y in range(100, rh - 100):
        v = ref_px(150, y) != bg
        if v and not in_seg:
            s = y
            in_seg = True
        elif not v and in_seg:
            ys.append((s, y))
            in_seg = False
    assert len(ys) == 8, f"Expected 8 chart rows, got {len(ys)}"

    y_r1 = (ys[1][0] + ys[1][1]) // 2
    xs = []
    in_seg = False
    for x in range(50, rw - 50):
        v = ref_px(x, y_r1) != bg
        if v and not in_seg:
            s = x
            in_seg = True
        elif not v and in_seg:
            xs.append((s, x))
            in_seg = False
    assert len(xs) == 6, f"Expected 6 chart cols, got {len(xs)}"

    patches = []
    for r in range(8):
        for c in range(6):
            if r in (3, 4) and c in (2, 3):
                if (r, c) != (3, 2):
                    continue
                x0, x1, y0, y1 = xs[2][0], xs[3][1], ys[3][0], ys[4][1]
            else:
                x0, x1, y0, y1 = xs[c][0], xs[c][1], ys[r][0], ys[r][1]
            val = ref_px((x0 + x1) // 2, (y0 + y1) // 2)
            patches.append((r, c, x0, y0, x1, y1, val, val[0] == val[1] == val[2]))
    assert len(patches) == 45
    return ref_fids, patches


def ensure_decoder(solver_dir: pathlib.Path) -> pathlib.Path:
    dec = solver_dir / "dng_bayer_dec"
    src = solver_dir / "dng_bayer_dec.c"
    if not dec.exists() or dec.stat().st_mtime < src.stat().st_mtime:
        subprocess.run(["cc", "-O3", str(src), "-o", str(dec)], check=True)
    return dec


def detect_8_fiducials(raw: array.array):
    sw, sh = 1056, 756
    grid = [0.0] * (sw * sh)
    for sy in range(sh):
        y = sy * 2
        r0 = (2 * y) * RAW_W
        r1 = (2 * y + 1) * RAW_W
        off = sy * sw
        for sx in range(sw):
            x = sx * 2
            grid[off + sx] = (0.5 * (raw[r0 + 2 * x + 1] + raw[r1 + 2 * x]) - BL) / WL

    svals = sorted(grid[::17])
    thr = max(svals[int(len(svals) * 0.99)] * 0.45, 0.04)
    vis = bytearray(sw * sh)
    rings = []
    for sy in range(sh):
        row = sy * sw
        for sx in range(sw):
            idx = row + sx
            if grid[idx] > thr and not vis[idx]:
                q = [(sx, sy)]
                vis[idx] = 1
                minx = maxx = sx
                miny = maxy = sy
                cx = cy = 0.0
                area = 0
                for qx, qy in q:
                    area += 1
                    cx += qx
                    cy += qy
                    if qx < minx: minx = qx
                    if qx > maxx: maxx = qx
                    if qy < miny: miny = qy
                    if qy > maxy: maxy = qy
                    for nx, ny in ((qx - 1, qy), (qx + 1, qy), (qx, qy - 1), (qx, qy + 1)):
                        if 0 <= nx < sw and 0 <= ny < sh:
                            ni = ny * sw + nx
                            if grid[ni] > thr and not vis[ni]:
                                vis[ni] = 1
                                q.append((nx, ny))
                w = maxx - minx + 1
                h = maxy - miny + 1
                if 3 <= w <= 16 and 3 <= h <= 16 and 12 <= area <= 60 and 0.65 <= w / h <= 1.5:
                    rings.append((cx / area * 2.0, cy / area * 2.0))

    # Split into Left (x < 1020, A7R5 LCD) and Right (x >= 1020, Mac Ref) in raw landscape sensor space
    left_c = [p for p in rings if 400 <= p[0] < 1020 and 300 <= p[1] <= 1200]
    right_c = [p for p in rings if 1020 <= p[0] <= 1700 and 300 <= p[1] <= 1200]

    def pick_4_corners(pts):
        assert len(pts) >= 4, f"Expected >=4 corner fiducials, found {len(pts)}: {pts}"
        # Find the 4-point subset that forms the cleanest portrait rectangle (aspect h/w ~ 1.34)
        best = None
        n = len(pts)
        for i in range(n):
            for j in range(i + 1, n):
                for k in range(j + 1, n):
                    for m in range(k + 1, n):
                        quad = [pts[i], pts[j], pts[k], pts[m]]
                        tl = min(quad, key=lambda p: p[0] + p[1])
                        br = max(quad, key=lambda p: p[0] + p[1])
                        rem = [p for p in quad if p != tl and p != br]
                        if len(rem) != 2:
                            continue
                        tr, bl = (rem[0], rem[1]) if rem[0][0] > rem[1][0] else (rem[1], rem[0])
                        w1, w2 = tr[0] - tl[0], br[0] - bl[0]
                        h1, h2 = bl[1] - tl[1], br[1] - tr[1]
                        if min(w1, w2) < 90 or min(h1, h2) < 120:
                            continue
                        aspect = 0.5 * (h1 + h2) / (0.5 * (w1 + w2))
                        if not (1.15 <= aspect <= 1.55):
                            continue
                        err = (
                            abs(w1 - w2) / max(w1, 1.0)
                            + abs(h1 - h2) / max(h1, 1.0)
                            + abs(tl[1] - tr[1]) / max(h1, 1.0)
                            + abs(bl[1] - br[1]) / max(h1, 1.0)
                            + abs(tl[0] - bl[0]) / max(w1, 1.0)
                            + abs(tr[0] - br[0]) / max(w1, 1.0)
                            + 0.5 * abs(aspect - 1.34)
                        )
                        if best is None or err < best[0]:
                            best = (err, [br, bl, tl, tr])
        assert best is not None, f"Could not form valid chart rectangle from candidates: {pts}"
        return best[1]

    return pick_4_corners(left_c), pick_4_corners(right_c)


def solve_linear(A, b):
    n = len(b)
    M = [list(A[i]) + [b[i]] for i in range(n)]
    for i in range(n):
        piv = max(range(i, n), key=lambda r: abs(M[r][i]))
        M[i], M[piv] = M[piv], M[i]
        d = M[i][i]
        M[i] = [v / d for v in M[i]]
        for r in range(n):
            if r != i:
                f = M[r][i]
                M[r] = [M[r][k] - f * M[i][k] for k in range(n + 1)]
    return [M[i][n] for i in range(n)]


def mat3_inv(A):
    cols = [solve_linear(A, [1.0 if i == k else 0.0 for i in range(3)]) for k in range(3)]
    return [[cols[c][r] for c in range(3)] for r in range(3)]


def mat3_mul(A, B):
    return [[sum(A[r][k] * B[k][c] for k in range(3)) for c in range(3)] for r in range(3)]


def mat3_vec(A, v):
    return [sum(A[r][c] * v[c] for c in range(3)) for r in range(3)]


def solve_H(src, dst):
    A, b = [], []
    for (x, y), (u, v) in zip(src, dst):
        A.append([x, y, 1, 0, 0, 0, -u * x, -u * y]); b.append(u)
        A.append([0, 0, 0, x, y, 1, -v * x, -v * y]); b.append(v)
    h = solve_linear(A, b) + [1.0]
    return [h[0:3], h[3:6], h[6:9]]


def map_pt(Hm, x, y):
    u = Hm[0][0] * x + Hm[0][1] * y + Hm[0][2]
    v = Hm[1][0] * x + Hm[1][1] * y + Hm[1][2]
    w = Hm[2][0] * x + Hm[2][1] * y + Hm[2][2]
    return u / w, v / w


def interp1d(x, xs, ys):
    if x <= xs[0]: return ys[0]
    if x >= xs[-1]: return ys[-1]
    for i in range(len(xs) - 1):
        if xs[i] <= x <= xs[i + 1]:
            t = (x - xs[i]) / max(xs[i + 1] - xs[i], 1e-9)
            return ys[i] * (1 - t) + ys[i + 1] * t
    return ys[-1]


def encode_dcal_bin(gain_q8, mtx2_q9, gamma_q10, name: str) -> bytes:
    flags = (1 << 0) | (1 << 1) | (1 << 3) | (1 << 4)  # ENABLE | MTX2 | GAMMA_SCALE | GAIN

    def encode_profile(fl, gq8, m9, g49, prof_name: str):
        buf = bytearray(340)
        struct.pack_into("<I", buf, 0, fl)
        struct.pack_into("<3H", buf, 4, *gq8)
        struct.pack_into("<9h", buf, 10, *m9)
        off = 28
        for c in range(3):
            struct.pack_into("<49H", buf, off, *[int(v) for v in g49[c]])
            off += 98
        struct.pack_into("<H", buf, 322, 0)
        nb = prof_name.encode("ascii", errors="ignore")[:15]
        buf[324 : 324 + len(nb)] = nb
        return bytes(buf)

    lcd_bin = encode_profile(flags, gain_q8, mtx2_q9, gamma_q10, name)
    evf_bin = encode_profile(0, [256, 256, 256], [512, 0, 0, 0, 512, 0, 0, 0, 512], [[1024] * 49] * 3, "")
    body = struct.pack("<4I", 1, 0, 0, 0) + lcd_bin + evf_bin
    crc = zlib.crc32(body) & 0xFFFFFFFF
    full = struct.pack("<4I", DCAL_FILE_MAGIC, DCAL_FILE_VERSION, DCAL_FILE_SIZE, crc) + body
    assert len(full) == DCAL_FILE_SIZE
    return full


def sensor_to_lab(rgb, M_cam_to_xyz, wp_xyz):
    xyz = mat3_vec(M_cam_to_xyz, rgb)
    def f(t):
        return t ** (1.0 / 3.0) if t > 0.008856 else 7.787 * t + 16.0 / 116.0
    fx, fy, fz = f(xyz[0] / wp_xyz[0]), f(xyz[1] / wp_xyz[1]), f(xyz[2] / wp_xyz[2])
    return (116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz))


def ciede2000(lab1, lab2) -> float:
    L1, a1, b1 = lab1
    L2, a2, b2 = lab2
    C1 = math.hypot(a1, b1)
    C2 = math.hypot(a2, b2)
    C_bar = 0.5 * (C1 + C2)
    C_bar7 = C_bar ** 7
    G = 0.5 * (1.0 - math.sqrt(C_bar7 / (C_bar7 + 25.0 ** 7)))
    a1p, a2p = (1.0 + G) * a1, (1.0 + G) * a2
    C1p, C2p = math.hypot(a1p, b1), math.hypot(a2p, b2)
    h1p = math.degrees(math.atan2(b1, a1p)) % 360.0 if C1p > 1e-9 else 0.0
    h2p = math.degrees(math.atan2(b2, a2p)) % 360.0 if C2p > 1e-9 else 0.0
    dLp = L2 - L1
    dCp = C2p - C1p
    if C1p * C2p == 0.0:
        dhp = 0.0
    else:
        dh = h2p - h1p
        if abs(dh) <= 180.0:
            dhp = dh
        elif dh > 180.0:
            dhp = dh - 360.0
        else:
            dhp = dh + 360.0
    dHp = 2.0 * math.sqrt(C1p * C2p) * math.sin(math.radians(dhp * 0.5))
    L_barp = 0.5 * (L1 + L2)
    C_barp = 0.5 * (C1p + C2p)
    if C1p * C2p == 0.0:
        h_barp = h1p + h2p
    elif abs(h1p - h2p) <= 180.0:
        h_barp = 0.5 * (h1p + h2p)
    elif h1p + h2p < 360.0:
        h_barp = 0.5 * (h1p + h2p + 360.0)
    else:
        h_barp = 0.5 * (h1p + h2p - 360.0)
    T = (
        1.0
        - 0.17 * math.cos(math.radians(h_barp - 30.0))
        + 0.24 * math.cos(math.radians(2.0 * h_barp))
        + 0.32 * math.cos(math.radians(3.0 * h_barp + 6.0))
        - 0.20 * math.cos(math.radians(4.0 * h_barp - 63.0))
    )
    d_theta = 30.0 * math.exp(-(((h_barp - 275.0) / 25.0) ** 2))
    C_barp7 = C_barp ** 7
    RC = 2.0 * math.sqrt(C_barp7 / (C_barp7 + 25.0 ** 7))
    SL = 1.0 + (0.015 * ((L_barp - 50.0) ** 2)) / math.sqrt(20.0 + ((L_barp - 50.0) ** 2))
    SC = 1.0 + 0.045 * C_barp
    SH = 1.0 + 0.015 * C_barp * T
    RT = -math.sin(math.radians(2.0 * d_theta)) * RC
    return math.sqrt((dLp / SL) ** 2 + (dCp / SC) ** 2 + (dHp / SH) ** 2 + RT * (dCp / SC) * (dHp / SH))


def run_contact_json(json_path: pathlib.Path, out_path: pathlib.Path, name: str, verify: bool):
    data = json.loads(json_path.read_text(encoding="utf-8"))
    lcd_map = {s["index"]: s for s in data.get("lcd", [])}
    mac_map = {s["index"]: s for s in data.get("mac", [])}
    common = sorted(set(lcd_map.keys()) & set(mac_map.keys()))
    assert 1 in common and 9 in common and 10 in common and 11 in common and 12 in common, (
        f"Contact JSON must include at least Black(1), White(9), and RGB(10,11,12); got {common}"
    )

    # Exposure-normalized & black-subtracted linear RGB (cancels both sensor BL and dark current)
    def norm_samples(smap):
        blk = smap[1]
        exp_blk = blk["shutterDenom"] / max(blk["iso"], 1.0)
        b_rgb = [blk["rADU"] * exp_blk, blk["gADU"] * exp_blk, blk["bADU"] * exp_blk]
        out = {}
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
    print(f"Contact mode ({len(common)} matched patches) | Max ADU: LCD={l_max}/4095, MAC={m_max}/4095")
    if max(l_max, m_max) >= 4090:
        print("WARNING: Highlight clipping detected (>= 4090 ADU). Re-shoot bright patches with faster shutter.")

    gray_ids = [i for i in common if lcd_map[i]["targetRGB"][0] == lcd_map[i]["targetRGB"][1] == lcd_map[i]["targetRGB"][2] and lcd_map[i]["targetRGB"][0] >= 50]
    bright_gray = [i for i in gray_ids if lcd_map[i]["targetRGB"][0] >= 120]
    sc = sum(M_map[i][1] for i in bright_gray) / max(sum(L_map[i][1] for i in bright_gray), 1e-9)
    Mn = {i: [M_map[i][c] / sc for c in range(3)] for i in common}

    SRGB_TO_XYZ = [
        [0.4124564, 0.3575761, 0.1804375],
        [0.2126729, 0.7151522, 0.0721750],
        [0.0193339, 0.1191920, 0.9503041],
    ]
    C_mac = [[Mn[10][r], Mn[11][r], Mn[12][r]] for r in range(3)]
    M_c2x = mat3_mul(SRGB_TO_XYZ, mat3_inv(C_mac))
    wp = mat3_vec(M_c2x, Mn[9])

    if verify:
        des = {i: ciede2000(sensor_to_lab(L_map[i], M_c2x, wp), sensor_to_lab(Mn[i], M_c2x, wp)) for i in common}
        non_blk = [des[i] for i in common if i != 1]
        g_vals = [des[i] for i in gray_ids]
        rgb = [des[10], des[11], des[12]]
        cmy = [des[i] for i in (13, 14, 15) if i in des]
        print(f"All {len(non_blk)} patches: mean={statistics.mean(non_blk):.2f} (max={max(non_blk):.2f})")
        print(f"Gray ({len(g_vals)} steps): mean={statistics.mean(g_vals):.2f} (max={max(g_vals):.2f}) | White={des[9]:.2f}")
        if 5 in des and 7 in des:
            print(f"50%/75% Gray: {0.5*(des[5]+des[7]):.2f} ({des[5]:.2f} / {des[7]:.2f})")
        print(f"RGB mean={statistics.mean(rgb):.2f} (R={des[10]:.2f}, G={des[11]:.2f}, B={des[12]:.2f})" +
              (f" | CMY mean={statistics.mean(cmy):.2f}" if cmy else ""))
        return

    # 1. Pre-gamma 8-bit Gain from gray white balance
    r_rats = [(Mn[i][0] / Mn[i][1]) / (L_map[i][0] / L_map[i][1]) for i in gray_ids]
    b_rats = [(Mn[i][2] / Mn[i][1]) / (L_map[i][2] / L_map[i][1]) for i in gray_ids]
    wb_lin = [statistics.median(r_rats), 1.0, statistics.median(b_rats)]
    mw = max(wb_lin)
    gain_q8 = [max(1, min(256, int(round(((v / mw) ** (1.0 / 2.2)) * 256.0)))) for v in wb_lin]
    g_v = [g / 256.0 for g in gain_q8]

    # 2. Voltage-domain VPH P1 MTX2 optimizer (CIEDE2000)
    C_lcd = [[L_map[10][r], L_map[11][r], L_map[12][r]] for r in range(3)]
    C_lcd_inv = mat3_inv(C_lcd)
    v_lcd = {i: [max(0.0, d) ** (1.0 / 2.2) for d in mat3_vec(C_lcd_inv, L_map[i])] for i in common}
    mac_labs = {i: sensor_to_lab(Mn[i], M_c2x, wp) for i in common}

    off = [0, 0, 0, 0, 0, 0]
    def eval_mtx(o):
        M_v = [
            [(512 - o[0] - o[1]) / 512.0, o[0] / 512.0, o[1] / 512.0],
            [o[2] / 512.0, (512 - o[2] - o[3]) / 512.0, o[3] / 512.0],
            [o[4] / 512.0, o[5] / 512.0, (512 - o[4] - o[5]) / 512.0],
        ]
        preds = {}
        for i in common:
            vg = [v_lcd[i][c] * g_v[c] for c in range(3)]
            vm = mat3_vec(M_v, vg)
            d_out = [max(0.0, min(1.0, vm[c])) ** 2.2 for c in range(3)]
            preds[i] = mat3_vec(C_lcd, d_out)
        sc_p = sum(Mn[i][1] for i in bright_gray) / max(sum(preds[i][1] for i in bright_gray), 1e-9)
        loss = 0.0
        for i in common:
            if i == 1:
                continue
            p_s = [preds[i][c] * sc_p for c in range(3)]
            w = 1.5 if (10 <= i <= 15) else 1.0
            loss += w * ciede2000(sensor_to_lab(p_s, M_c2x, wp), mac_labs[i])
        return loss + 0.0005 * sum(x * x for x in o)

    best_loss = eval_mtx(off)
    for step in (32, 16, 8, 4, 2, 1):
        improved = True
        while improved:
            improved = False
            for idx in range(6):
                for delta in (-step, step):
                    cand = off[:]
                    cand[idx] = max(-160, min(160, cand[idx] + delta))
                    if cand[idx] == off[idx]:
                        continue
                    l = eval_mtx(cand)
                    if l < best_loss - 1e-6:
                        best_loss = l
                        off = cand
                        improved = True

    mtx2_q9 = [
        512 - off[0] - off[1], off[0], off[1],
        off[2], 512 - off[2] - off[3], off[3],
        off[4], off[5], 512 - off[4] - off[5],
    ]
    M_v_act = [[mtx2_q9[r * 3 + c] / 512.0 for c in range(3)] for r in range(3)]

    L_gm = {}
    for i in common:
        vg = [v_lcd[i][c] * g_v[c] for c in range(3)]
        vm = mat3_vec(M_v_act, vg)
        L_gm[i] = mat3_vec(C_lcd, [max(0.0, min(1.0, vm[c])) ** 2.2 for c in range(3)])
    gm_sc = sum(Mn[i][1] for i in bright_gray) / max(sum(L_gm[i][1] for i in bright_gray), 1e-9)

    # 3. Smooth 49-node per-channel Gamma Scale
    nodes = [k / 48.0 for k in range(49)]
    gamma_q10 = [[1024] * 49 for _ in range(3)]
    gray_sorted = sorted(gray_ids, key=lambda i: lcd_map[i]["targetRGB"][0])
    for ch in range(3):
        xs_v, rs_v = [0.0], [1.0]
        for i in gray_sorted:
            u = lcd_map[i]["targetRGB"][0] / 255.0
            lv = L_gm[i][ch] * gm_sc
            mv = Mn[i][ch]
            if lv > 1e-4 and mv > 1e-4:
                xs_v.append(u)
                rs_v.append(max(0.92, min(1.08, (mv / lv) ** (1.0 / 2.2))))
        w_end = rs_v[-1]
        rs_v = [1.0] + [max(0.92, min(1.08, v / w_end)) for v in rs_v[1:]]
        rs_v[-1] = 1.0
        sm = [interp1d(x, xs_v, rs_v) for x in nodes]
        for _ in range(4):
            nxt = sm[:]
            for k in range(1, 48):
                nxt[k] = 0.25 * sm[k - 1] + 0.5 * sm[k] + 0.25 * sm[k + 1]
            nxt[0] = 1.0
            nxt[48] = 1.0
            sm = nxt
        gamma_q10[ch] = [max(920, min(1100, int(round(v * 1024.0)))) for v in sm]

    full = encode_dcal_bin(gain_q8, mtx2_q9, gamma_q10, name)
    out_path.write_bytes(full)
    crc = struct.unpack_from("<I", full, 12)[0]
    print(f"gain_q8: {gain_q8} | mtx2_q9: {mtx2_q9}")
    print(f"Wrote {out_path} ({len(full)} B, CRC32=0x{crc:08x}, SHA256={hashlib.sha256(full).hexdigest()[:16]}...)")


def main():
    ap = argparse.ArgumentParser(description="Solve Sony A7R5 4.81+ DCAL.BIN from dual-screen DNG or contact-mode JSON.")
    ap.add_argument("dng", type=pathlib.Path, help="Input linear Bayer DNG or DisplayCalCam contact JSON")
    ap.add_argument("output", type=pathlib.Path, nargs="?", default=pathlib.Path("DCAL.BIN"), help="Output 712-byte DCAL.BIN")
    ap.add_argument("--name", default="R5_MAC_CAL", help="ASCII profile name (max 15 chars)")
    ap.add_argument("--verify", action="store_true", help="Report CIEDE2000 color accuracy without writing DCAL.BIN")
    args = ap.parse_args()

    if args.dng.suffix.lower() == ".json":
        run_contact_json(args.dng, args.output, args.name, args.verify)
        return

    solver_dir = pathlib.Path(__file__).resolve().parent
    chart_png = solver_dir.parent / "charts" / "display_cal_chart_single_portrait.png"
    dec = ensure_decoder(solver_dir)
    ref_fids, patches = parse_ref_chart(chart_png)

    with tempfile.NamedTemporaryFile(suffix=".bin") as tmp:
        subprocess.run([str(dec), str(args.dng), tmp.name], check=True)
        raw = array.array("H")
        raw.frombytes(pathlib.Path(tmp.name).read_bytes())

    left_fids, right_fids = detect_8_fiducials(raw)
    H_lcd = solve_H(ref_fids, left_fids)
    H_mac = solve_H(ref_fids, right_fids)

    def get_rgb(x: int, y: int):
        r0 = (2 * y) * RAW_W
        r1 = (2 * y + 1) * RAW_W
        b = raw[r0 + 2 * x]
        g1 = raw[r0 + 2 * x + 1]
        g2 = raw[r1 + 2 * x]
        r = raw[r1 + 2 * x + 1]
        return ((r - BL) / WL, (0.5 * (g1 + g2) - BL) / WL, (b - BL) / WL)

    def fid_rgb(cx: float, cy: float):
        pts = [get_rgb(x, y) for y in range(int(cy) - 10, int(cy) + 11) for x in range(int(cx) - 10, int(cx) + 11)]
        gmax = max(p[1] for p in pts)
        top = [p for p in pts if p[1] > 0.80 * gmax]
        return [statistics.median([p[c] for p in top]) for c in range(3)]

    def bilinear_ff(corners, u: float, v: float, ch: int):
        logv = [math.log(max(c[ch], 1e-6)) for c in corners]
        lv = (1 - u) * (1 - v) * logv[0] + u * (1 - v) * logv[1] + u * v * logv[2] + (1 - u) * v * logv[3]
        lc = 0.25 * sum(logv)
        return math.exp(lv - lc)

    def samp(Hm, x0, y0, x1, y1):
        mx, my = 0.25 * (x1 - x0), 0.25 * (y1 - y0)
        cs = [map_pt(Hm, x0 + mx, y0 + my), map_pt(Hm, x1 - mx, y0 + my), map_pt(Hm, x1 - mx, y1 - my), map_pt(Hm, x0 + mx, y1 - my)]
        ix0, ix1 = int(round(min(p[0] for p in cs))), int(round(max(p[0] for p in cs)))
        iy0, iy1 = int(round(min(p[1] for p in cs))), int(round(max(p[1] for p in cs)))
        rs, gs, bs = [], [], []
        mxr = 0
        for y in range(iy0, iy1):
            r0 = (2 * y) * RAW_W
            r1 = (2 * y + 1) * RAW_W
            for x in range(ix0, ix1):
                b = raw[r0 + 2 * x]; g1 = raw[r0 + 2 * x + 1]; g2 = raw[r1 + 2 * x]; r = raw[r1 + 2 * x + 1]
                mxr = max(mxr, b, g1, g2, r)
                rs.append((r - BL) / WL); gs.append((0.5 * (g1 + g2) - BL) / WL); bs.append((b - BL) / WL)
        return [statistics.median(rs), statistics.median(gs), statistics.median(bs)], mxr

    fL = [fid_rgb(x, y) for x, y in left_fids]
    fM = [fid_rgb(x, y) for x, y in right_fids]
    x_min, x_max = ref_fids[0][0], ref_fids[1][0]
    y_min, y_max = ref_fids[0][1], ref_fids[2][1]
    uv_p = [(((0.5 * (p[2] + p[4])) - x_min) / (x_max - x_min), ((0.5 * (p[3] + p[5])) - y_min) / (y_max - y_min)) for p in patches]

    L_raw, M_raw = [], []
    max_adu = 0
    for p in patches:
        l, ml = samp(H_lcd, p[2], p[3], p[4], p[5])
        m, mm = samp(H_mac, p[2], p[3], p[4], p[5])
        L_raw.append(l); M_raw.append(m)
        max_adu = max(max_adu, ml, mm)

    print(f"Max ADU: {max_adu} / 4095 | Corner G max/min: LCD={max(c[1] for c in fL)/min(c[1] for c in fL):.2f}x, MAC={max(c[1] for c in fM)/min(c[1] for c in fM):.2f}x")
    if max_adu >= 4090:
        print("WARNING: Highlight clipping detected (>= 4090 ADU). Consider lowering exposure by 1 EV.")

    L0 = [[max(L_raw[i][c] - L_raw[0][c], 0.0) for c in range(3)] for i in range(45)]
    M0 = [[max(M_raw[i][c] - M_raw[0][c], 0.0) for c in range(3)] for i in range(45)]
    L = [[L0[i][c] / bilinear_ff(fL, uv_p[i][0], uv_p[i][1], c) for c in range(3)] for i in range(45)]
    M = [[M0[i][c] / bilinear_ff(fM, uv_p[i][0], uv_p[i][1], c) for c in range(3)] for i in range(45)]

    gray_idx = [i for i, p in enumerate(patches) if p[7]]
    bright_gray = [i for i in gray_idx if patches[i][6][0] >= 118]
    gray10 = [i for i in gray_idx if patches[i][6][0] >= 52]
    scale_luma = sum(M[i][1] for i in bright_gray) / sum(L[i][1] for i in bright_gray)
    M_norm = [[M[i][c] / scale_luma for c in range(3)] for i in range(45)]

    # Build camera-sensor -> CIE XYZ (D65) matrix anchored to Mac reference RGB255 primaries (sRGB)
    SRGB_TO_XYZ = [
        [0.4124564, 0.3575761, 0.1804375],
        [0.2126729, 0.7151522, 0.0721750],
        [0.0193339, 0.1191920, 0.9503041],
    ]
    C_mac_255 = [[M_norm[6][r], M_norm[7][r], M_norm[8][r]] for r in range(3)]
    M_cam_to_xyz = mat3_mul(SRGB_TO_XYZ, mat3_inv(C_mac_255))
    WP_D65 = mat3_vec(M_cam_to_xyz, M_norm[44])

    if args.verify:
        # Evaluate raw (no-FF) CIEDE2000 between A7R5 LCD and Mac Reference
        sc0 = sum(M0[i][1] for i in bright_gray) / sum(L0[i][1] for i in bright_gray)
        M0_n = [[M0[i][c] / sc0 for c in range(3)] for i in range(45)]
        C_m0 = [[M0_n[6][r], M0_n[7][r], M0_n[8][r]] for r in range(3)]
        M_c2x0 = mat3_mul(SRGB_TO_XYZ, mat3_inv(C_m0))
        wp0 = mat3_vec(M_c2x0, M0_n[44])
        des = [ciede2000(sensor_to_lab(L0[i], M_c2x0, wp0), sensor_to_lab(M0_n[i], M_c2x0, wp0)) for i in range(45)]
        all44 = des[1:]
        g10 = [des[i] for i in gray10]
        g5075 = [des[20], des[41]]
        rgb = [des[6], des[7], des[8]]
        cmy = [des[9], des[10], des[11]]
        print(f"Mac/LCD luma ratio: {sc0:.3f} ({math.log2(sc0):+.2f} EV)")
        print(f"All 44 patches: mean={statistics.mean(all44):.2f} (max={max(all44):.2f})")
        print(f"10-step Gray:   mean={statistics.mean(g10):.2f} (max={max(g10):.2f}) | 50%/75% Gray: {statistics.mean(g5075):.2f} ({des[20]:.2f} / {des[41]:.2f})")
        print(f"White={des[44]:.2f} | RGB mean={statistics.mean(rgb):.2f} (R={des[6]:.2f}, G={des[7]:.2f}, B={des[8]:.2f}) | CMY mean={statistics.mean(cmy):.2f} (C={des[9]:.2f}, M={des[10]:.2f}, Y={des[11]:.2f})")
        return

    # 1. Pre-gamma 8-bit Gain from 10-patch gray white balance (applied in gamma/voltage domain)
    r_rats = [(M_norm[i][0] / M_norm[i][1]) / (L[i][0] / L[i][1]) for i in gray10]
    b_rats = [(M_norm[i][2] / M_norm[i][1]) / (L[i][2] / L[i][1]) for i in gray10]
    wb_lin = [statistics.median(r_rats), 1.0, statistics.median(b_rats)]
    max_wb = max(wb_lin)
    wb_norm = [v / max_wb for v in wb_lin]
    gain_q8 = [max(1, min(256, int(round((v ** (1.0 / 2.2)) * 256.0)))) for v in wb_norm]
    g_v = [g / 256.0 for g in gain_q8]
    g_lin_act = [v ** 2.2 for v in g_v]

    # 2. Non-linear voltage-domain VPH P1 MTX2 optimizer (unit-row-sum Q9, row sum == 512)
    # Sony VPH P1 applies MTX2 in non-linear gamma/voltage space BEFORE panel EOTF (~gamma 2.2),
    # so linear-light matrix inversion overshoots primary saturation. Optimize directly against CIEDE2000.
    C_lcd_255 = [[L[6][r], L[7][r], L[8][r]] for r in range(3)]
    C_lcd_inv = mat3_inv(C_lcd_255)
    # Recover per-patch panel drive voltages (v_lcd) from measured linear LCD RGB
    v_lcd = []
    for i in range(45):
        d = mat3_vec(C_lcd_inv, L[i])
        v_lcd.append([max(0.0, d[c]) ** (1.0 / 2.2) for c in range(3)])
    mac_labs = [sensor_to_lab(M_norm[i], M_cam_to_xyz, WP_D65) for i in range(45)]

    # Coordinate search over 6 off-diagonal Q9 elements (diagonal = 512 - off1 - off2)
    off = [0, 0, 0, 0, 0, 0]  # (0,1), (0,2), (1,0), (1,2), (2,0), (2,1)

    def eval_mtx(o):
        M_v = [
            [(512 - o[0] - o[1]) / 512.0, o[0] / 512.0, o[1] / 512.0],
            [o[2] / 512.0, (512 - o[2] - o[3]) / 512.0, o[3] / 512.0],
            [o[4] / 512.0, o[5] / 512.0, (512 - o[4] - o[5]) / 512.0],
        ]
        preds = []
        for i in range(45):
            vg = [v_lcd[i][c] * g_v[c] for c in range(3)]
            vm = mat3_vec(M_v, vg)
            d_out = [max(0.0, min(1.0, vm[c])) ** 2.2 for c in range(3)]
            preds.append(mat3_vec(C_lcd_255, d_out))
        sc_p = sum(M_norm[i][1] for i in bright_gray) / max(sum(preds[i][1] for i in bright_gray), 1e-9)
        loss = 0.0
        for i in range(1, 45):
            p_s = [preds[i][c] * sc_p for c in range(3)]
            de = ciede2000(sensor_to_lab(p_s, M_cam_to_xyz, WP_D65), mac_labs[i])
            # Slight extra weight on primaries/secondaries (6..11) and gray scale
            w = 1.5 if (6 <= i <= 11) else 1.0
            loss += w * de
        # Gentle L2 regularization to keep MTX2 well-conditioned and avoid gamut clipping
        loss += 0.0005 * sum(x * x for x in o)
        return loss

    best_loss = eval_mtx(off)
    for step in (32, 16, 8, 4, 2, 1):
        improved = True
        while improved:
            improved = False
            for idx in range(6):
                for delta in (-step, step):
                    cand = off[:]
                    cand[idx] = max(-160, min(160, cand[idx] + delta))
                    if cand[idx] == off[idx]:
                        continue
                    l = eval_mtx(cand)
                    if l < best_loss - 1e-6:
                        best_loss = l
                        off = cand
                        improved = True

    mtx2_q9 = [
        512 - off[0] - off[1], off[0], off[1],
        off[2], 512 - off[2] - off[3], off[3],
        off[4], off[5], 512 - off[4] - off[5],
    ]
    M_v_act = [[mtx2_q9[r * 3 + c] / 512.0 for c in range(3)] for r in range(3)]

    # Simulate post-Gain + voltage-domain MTX2 response for Gamma Scale solving
    L_gm = []
    for i in range(45):
        vg = [v_lcd[i][c] * g_v[c] for c in range(3)]
        vm = mat3_vec(M_v_act, vg)
        d_out = [max(0.0, min(1.0, vm[c])) ** 2.2 for c in range(3)]
        L_gm.append(mat3_vec(C_lcd_255, d_out))
    gm_scale = sum(M_norm[i][1] for i in bright_gray) / sum(L_gm[i][1] for i in bright_gray)
    L_gm_s = [[L_gm[i][c] * gm_scale for c in range(3)] for i in range(45)]

    # 3. Smooth 49-node per-channel Gamma Scale
    nodes = [k / 48.0 for k in range(49)]
    gamma_q10 = [[1024] * 49 for _ in range(3)]
    gray_sorted = sorted(gray10, key=lambda i: patches[i][6][0])
    for ch in range(3):
        xs_v, rs_v = [0.0], [1.0]
        for i in gray_sorted:
            u = patches[i][6][0] / 255.0
            lv = L_gm_s[i][ch]
            mv = M_norm[i][ch]
            if lv > 1e-4 and mv > 1e-4:
                xs_v.append(u)
                rs_v.append(max(0.92, min(1.08, (mv / lv) ** (1.0 / 2.2))))
        w_end = rs_v[-1]
        rs_v = [1.0] + [max(0.92, min(1.08, v / w_end)) for v in rs_v[1:]]
        rs_v[-1] = 1.0
        sm = [interp1d(x, xs_v, rs_v) for x in nodes]
        for _ in range(4):
            nxt = sm[:]
            for k in range(1, 48):
                nxt[k] = 0.25 * sm[k - 1] + 0.5 * sm[k] + 0.25 * sm[k + 1]
            nxt[0] = 1.0
            nxt[48] = 1.0
            sm = nxt
        gamma_q10[ch] = [max(920, min(1100, int(round(v * 1024.0)))) for v in sm]

    full = encode_dcal_bin(gain_q8, mtx2_q9, gamma_q10, args.name)
    args.output.write_bytes(full)
    crc = struct.unpack_from("<I", full, 12)[0]
    print(f"gain_q8: {gain_q8} | mtx2_q9: {mtx2_q9}")
    print(f"Wrote {args.output} ({len(full)} B, CRC32=0x{crc:08x}, SHA256={hashlib.sha256(full).hexdigest()[:16]}...)")


if __name__ == "__main__":
    main()
