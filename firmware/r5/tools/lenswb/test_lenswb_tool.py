#!/usr/bin/env python3
"""End-to-end test for 4.79 Lens WB Chart + Dual-RAW Solver + Firmware C Parser."""
from pathlib import Path
import json
import shutil
import struct
import subprocess
import sys
import tempfile
import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import generate_chart
import lenswb_tool


def write_synthetic_arw(path: Path, lens_model: str, r_mul: float, b_mul: float,
                        w: int = 800, h: int = 560, black: int = 512) -> None:
    """Synthesize a valid 16-bit Uncompressed RGGB TIFF/ARW of the 4-patch chart."""
    bayer = np.full((h, w), black + 120, dtype=np.uint16)  # Matte black surround
    # Chart spans [0.10..0.90] inside the sensor frame
    cx0, cy0, cx1, cy1 = int(w * 0.10), int(h * 0.10), int(w * 0.90), int(h * 0.90)
    cw, ch = cx1 - cx0, cy1 - cy0

    def paint_bayer(x0f, y0f, x1f, y1f, lin_r, lin_g, lin_b):
        px0 = (cx0 + int(x0f * cw)) & ~1
        px1 = (cx0 + int(x1f * cw)) & ~1
        py0 = (cy0 + int(y0f * ch)) & ~1
        py1 = (cy0 + int(y1f * ch)) & ~1
        r_dn = int(round(black + lin_r * r_mul * 4000.0))
        g_dn = int(round(black + lin_g * 4000.0))
        b_dn = int(round(black + lin_b * b_mul * 4000.0))
        bayer[py0:py1:2, px0:px1:2] = r_dn
        bayer[py0:py1:2, px0 + 1:px1:2] = g_dn
        bayer[py0 + 1:py1:2, px0:px1:2] = g_dn
        bayer[py0 + 1:py1:2, px0 + 1:px1:2] = b_dn

    # Paint 4 corner concentric fiducials (bright -> dark -> bright, matching generate_chart.py)
    aspect = generate_chart.CHART_SPEC['width_mm'] / generate_chart.CHART_SPEC['height_mm']
    for fx, fy in generate_chart.CHART_SPEC['fiducials']:
        for rx, val in ((0.022, 1.8), (0.014, 0.0), (0.006, 1.8)):
            ry = rx * aspect
            paint_bayer(fx - rx, fy - ry, fx + rx, fy + ry, val, val, val)

    # Paint 4 calibration patches (linear reflectance approx)
    lin_patches = {
        'gray18': (0.50, 0.50, 0.50),
        'red':    (0.85, 0.14, 0.12),
        'green':  (0.16, 0.72, 0.20),
        'blue':   (0.14, 0.25, 0.82),
    }
    for name, p in generate_chart.CHART_SPEC['patches'].items():
        lr, lg, lb = lin_patches[name]
        paint_bayer(p['x0'], p['y0'], p['x1'], p['y1'], lr, lg, lb)

    # Pack minimal valid little-endian TIFF with ExifIFD (LensModel 0xA434) & BlackLevel 0x7310
    pixel_bytes = bayer.astype('<u2').tobytes()
    lens_bytes = lens_model.encode('ascii') + b'\x00'
    # Layout: [0..8) header, [8..) IFD0 (9 entries = 2+108+4=114 B -> pad to 128),
    # [128..) ExifIFD (1 entry = 2+12+4=18 B -> pad to 160),
    # [160..) lens_bytes (pad to 256), [256..) pixel_bytes
    ifd0_off = 8
    exif_off = 128
    lens_off = 160
    pix_off = 256

    def entry(tag, typ, cnt, val):
        return struct.pack('<HHII', tag, typ, cnt, val)

    ifd0_entries = [
        entry(0x0100, 4, 1, w),
        entry(0x0101, 4, 1, h),
        entry(0x0102, 3, 1, 16),
        entry(0x0103, 3, 1, 1),          # Uncompressed
        entry(0x0111, 4, 1, pix_off),    # StripOffsets
        entry(0x0117, 4, 1, len(pixel_bytes)),
        entry(0x7310, 3, 1, black),      # Sony BlackLevel2
        entry(0x828E, 1, 4, struct.unpack('<I', bytes([0, 1, 1, 2]))[0]),  # RGGB
        entry(0x8769, 4, 1, exif_off),   # ExifIFD
        entry(0xC61A, 3, 1, black),      # DNG BlackLevel
        entry(0xC61D, 3, 1, 16383),      # DNG WhiteLevel
    ]
    ifd0_blob = struct.pack('<H', len(ifd0_entries)) + b''.join(ifd0_entries) + struct.pack('<I', 0)

    exif_entries = [
        entry(0xA434, 2, len(lens_bytes), lens_off if len(lens_bytes) > 4 else struct.unpack('<I', lens_bytes.ljust(4, b'\x00'))[0]),
    ]
    exif_blob = struct.pack('<H', len(exif_entries)) + b''.join(exif_entries) + struct.pack('<I', 0)

    out = bytearray(pix_off)
    out[0:8] = struct.pack('<2sHI', b'II', 42, ifd0_off)
    out[ifd0_off:ifd0_off + len(ifd0_blob)] = ifd0_blob
    out[exif_off:exif_off + len(exif_blob)] = exif_blob
    out[lens_off:lens_off + len(lens_bytes)] = lens_bytes
    out.extend(pixel_bytes)
    path.write_bytes(out)


def main() -> None:
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        # 1. Generate SVG + PNG chart
        svg = tmp / 'chart.svg'
        png = tmp / 'chart.png'
        generate_chart.render_svg(svg)
        w, h = generate_chart.render_png(png, dpi=150)
        assert svg.stat().st_size > 500 and png.stat().st_size > 1000 and w > 1000 and h > 700

        # 2. Synthesize Reference + Target ARWs (target has cool cast; compensation: R=274/256, B=238/256)
        ref_arw = tmp / 'ref.ARW'
        tgt_arw = tmp / 'tgt.ARW'
        out_bin = tmp / 'LENSWB.BIN'
        write_synthetic_arw(ref_arw, 'FE 50mm F1.2 GM', 1.0, 1.0)
        write_synthetic_arw(tgt_arw, 'FE 35mm F1.4 GM', 256.0 / 274.0, 256.0 / 238.0)

        # 3. Run calibrate CLI
        res = subprocess.run(
            [sys.executable, str(HERE / 'lenswb_tool.py'), 'calibrate',
             '--ref', str(ref_arw), '--target', str(tgt_arw), '--out', str(out_bin)],
            capture_output=True, text=True, check=True,
        )
        data = json.loads(res.stdout)
        assert data['lens_model_written'] == 'FE 35mm F1.4 GM', data
        assert data['lens_r_q8'] == 274 and data['lens_b_q8'] == 238, data
        assert data['wb_gain_r_mul'] == round(274 / 256.0, 4) and data['wb_gain_b_mul'] == round(238 / 256.0, 4), data
        for pname, pinfo in data['patches_check'].items():
            assert abs(pinfo['err_r_pct']) < 0.5 and abs(pinfo['err_b_pct']) < 0.5, (pname, pinfo)

        # 4. Append a second lens and verify with actual 4.79 firmware C parser!
        tgt2_arw = tmp / 'tgt2.ARW'
        write_synthetic_arw(tgt2_arw, 'FE 85mm F1.4 GM II', 256.0 / 244.0, 256.0 / 268.0)
        subprocess.run(
            [sys.executable, str(HERE / 'lenswb_tool.py'), 'calibrate',
             '--ref', str(ref_arw), '--target', str(tgt2_arw), '--out', str(out_bin), '--append'],
            capture_output=True, text=True, check=True,
        )
        ins = subprocess.run(
            [sys.executable, str(HERE / 'lenswb_tool.py'), 'inspect', str(out_bin)],
            capture_output=True, text=True, check=True,
        )
        assert '2/10 entries' in ins.stdout and 'FE 35mm F1.4 GM' in ins.stdout and 'FE 85mm F1.4 GM II' in ins.stdout and 'WB x1.0703' in ins.stdout and 'WB x0.9297' in ins.stdout

        # 5. Cross-verify LENSWB.BIN bytes directly against firmware C ap/r5_lenswb.c!
        fw_root = HERE.parent.parent
        c_src = fw_root / 'ap/r5_lenswb.c'
        if shutil.which('clang') and c_src.exists():
            c_test = tmp / 'verify_fw.c'
            c_test.write_text(
                '#include <assert.h>\n#include <stdio.h>\n#include "r5_lenswb.h"\n'
                'int main(int argc, char **argv) {\n'
                '  (void)argc; FILE *f = fopen(argv[1], "rb"); assert(f);\n'
                '  uint8_t buf[LWB_MAX_FILE_SIZE]; size_t n = fread(buf, 1, sizeof(buf), f); fclose(f);\n'
                '  struct r5_lenswb_table t; assert(r5_lenswb_parse(buf, n, &t) == 0);\n'
                '  assert(t.count == 2);\n'
                '  uint16_t r=0, b=0;\n'
                '  assert(r5_lenswb_match(&t, "FE 35mm F1.4 GM   ", 18, &r, &b) == 1 && r == 274 && b == 238);\n'
                '  assert(r5_lenswb_match(&t, "FE 85mm F1.4 GM II", 18, &r, &b) == 1 && r == 244 && b == 268);\n'
                '  printf("FW_C_PARSER_CROSS_CHECK_PASS\\n"); return 0;\n'
                '}\n'
            )
            exe = tmp / 'verify_fw'
            subprocess.run(
                ['clang', '-std=c11', '-O1', '-DR5_LENSWB_HOST_TEST', '-Wall', '-Wextra', '-Werror',
                 '-I', str(fw_root / 'ap'), '-I', str(fw_root / 'common'),
                 str(c_test), str(c_src), '-o', str(exe)],
                check=True,
            )
            c_run = subprocess.run([str(exe), str(out_bin)], capture_output=True, text=True, check=True)
            assert 'FW_C_PARSER_CROSS_CHECK_PASS' in c_run.stdout
        else:
            print('SKIP_FW_C_CHECK (clang or ap/r5_lenswb.c unavailable)')

        print('ALL LENSWB TOOL & FIRMWARE CROSS-CHECKS PASSED!')
        print(ins.stdout.strip())


if __name__ == '__main__':
    main()
