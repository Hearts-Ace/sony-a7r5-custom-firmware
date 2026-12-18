#!/usr/bin/env python3
"""Generate 4-patch Lens WB Calibration Target (18% Gray, R, G, B) in SVG + 300 DPI PNG.

Zero third-party dependencies (pure Python stdlib: struct + zlib).
Physical layout: A4 Landscape (297 x 210 mm), matte-black anti-flare surround,
4 high-contrast corner fiducials, and 2x2 isolated uniform patches:
  TL = 18% Neutral Gray (sRGB 119,119,119; linear Y ~= 0.184)
  TR = Calibration Red  (sRGB 185, 52, 52)
  BL = Calibration Green(sRGB  58,152, 72)
  BR = Calibration Blue (sRGB  50, 92,178)
"""
from pathlib import Path
import argparse
import struct
import zlib

# Normalized coordinates of the 4 patch centers and sizes (fraction of canvas W, H)
# Canvas aspect = 297:210 (A4 landscape).
CHART_SPEC = {
    'width_mm': 297.0,
    'height_mm': 210.0,
    'bg_rgb': (20, 20, 20),       # Matte black anti-flare surround
    'frame_rgb': (180, 180, 180), # Thin alignment guide
    'patches': {
        'gray18': {'rgb': (119, 119, 119), 'x0': 0.12, 'y0': 0.12, 'x1': 0.47, 'y1': 0.47, 'label': '18% GRAY'},
        'red':    {'rgb': (185,  52,  52), 'x0': 0.53, 'y0': 0.12, 'x1': 0.88, 'y1': 0.47, 'label': 'RED'},
        'green':  {'rgb': ( 58, 152,  72), 'x0': 0.12, 'y0': 0.53, 'x1': 0.47, 'y1': 0.88, 'label': 'GREEN'},
        'blue':   {'rgb': ( 50,  92, 178), 'x0': 0.53, 'y0': 0.53, 'x1': 0.88, 'y1': 0.88, 'label': 'BLUE'},
    },
    # Corner fiducial centers (white square + black core + white dot)
    'fiducials': [
        (0.055, 0.065),
        (0.945, 0.065),
        (0.055, 0.935),
        (0.945, 0.935),
    ],
}


def _png_chunk(tag: bytes, payload: bytes) -> bytes:
    crc = zlib.crc32(tag + payload) & 0xffffffff
    return struct.pack('>I', len(payload)) + tag + payload + struct.pack('>I', crc)


def write_png_rgb(path: Path, width: int, height: int, rgb_rows: list[bytes], dpi: int = 300) -> None:
    sig = b'\x89PNG\r\n\x1a\n'
    ihdr = struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)
    ppm = int(round(dpi / 0.0254))
    phys = struct.pack('>IIB', ppm, ppm, 1)
    raw = b''.join(b'\x00' + row for row in rgb_rows)
    idat = zlib.compress(raw, level=6)
    data = sig + _png_chunk(b'IHDR', ihdr) + _png_chunk(b'pHYs', phys) + _png_chunk(b'IDAT', idat) + _png_chunk(b'IEND', b'')
    path.write_bytes(data)


def render_png(out_path: Path, dpi: int = 300) -> tuple[int, int]:
    w = int(round(CHART_SPEC['width_mm'] / 25.4 * dpi))
    h = int(round(CHART_SPEC['height_mm'] / 25.4 * dpi))
    bg = bytes(CHART_SPEC['bg_rgb'])
    # Build pixel buffer row-by-row using bytearray for speed
    rows = [bytearray(bg * w) for _ in range(h)]

    def fill_rect(x0f: float, y0f: float, x1f: float, y1f: float, rgb: tuple[int, int, int]) -> None:
        ix0 = max(0, min(w, int(round(x0f * w))))
        ix1 = max(0, min(w, int(round(x1f * w))))
        iy0 = max(0, min(h, int(round(y0f * h))))
        iy1 = max(0, min(h, int(round(y1f * h))))
        if ix1 <= ix0 or iy1 <= iy0:
            return
        span = bytes(rgb) * (ix1 - ix0)
        b0, b1 = ix0 * 3, ix1 * 3
        for y in range(iy0, iy1):
            rows[y][b0:b1] = span

    # Thin outer alignment frame around the 2x2 patch area
    f_rgb = CHART_SPEC['frame_rgb']
    t = 0.0025
    fill_rect(0.095, 0.095, 0.905, 0.095 + t, f_rgb)
    fill_rect(0.095, 0.905 - t, 0.905, 0.905, f_rgb)
    fill_rect(0.095, 0.095, 0.095 + t, 0.905, f_rgb)
    fill_rect(0.905 - t, 0.095, 0.905, 0.905, f_rgb)

    # 4 corner fiducial targets (concentric white -> black -> white squares)
    for fx, fy in CHART_SPEC['fiducials']:
        r1x, r1y = 0.022, 0.022 * (CHART_SPEC['width_mm'] / CHART_SPEC['height_mm'])
        r2x, r2y = 0.014, 0.014 * (CHART_SPEC['width_mm'] / CHART_SPEC['height_mm'])
        r3x, r3y = 0.006, 0.006 * (CHART_SPEC['width_mm'] / CHART_SPEC['height_mm'])
        fill_rect(fx - r1x, fy - r1y, fx + r1x, fy + r1y, (235, 235, 235))
        fill_rect(fx - r2x, fy - r2y, fx + r2x, fy + r2y, (20, 20, 20))
        fill_rect(fx - r3x, fy - r3y, fx + r3x, fy + r3y, (235, 235, 235))

    # 4 uniform calibration patches
    for p in CHART_SPEC['patches'].values():
        fill_rect(p['x0'], p['y0'], p['x1'], p['y1'], p['rgb'])

    write_png_rgb(out_path, w, h, [bytes(r) for r in rows], dpi=dpi)
    return w, h


def render_svg(out_path: Path) -> None:
    W = CHART_SPEC['width_mm']
    H = CHART_SPEC['height_mm']
    bg = '#%02x%02x%02x' % CHART_SPEC['bg_rgb']
    fr = '#%02x%02x%02x' % CHART_SPEC['frame_rgb']
    lines = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}mm" height="{H}mm" viewBox="0 0 {W} {H}">',
        f'  <rect x="0" y="0" width="{W}" height="{H}" fill="{bg}"/>',
        f'  <rect x="{0.095*W:.2f}" y="{0.095*H:.2f}" width="{0.81*W:.2f}" height="{0.81*H:.2f}" fill="none" stroke="{fr}" stroke-width="0.6"/>',
    ]
    for fx, fy in CHART_SPEC['fiducials']:
        cx, cy = fx * W, fy * H
        for half, col in ((6.5, '#ebebeb'), (4.1, '#141414'), (1.8, '#ebebeb')):
            lines.append(f'  <rect x="{cx-half:.2f}" y="{cy-half:.2f}" width="{2*half:.2f}" height="{2*half:.2f}" fill="{col}"/>')
    for p in CHART_SPEC['patches'].values():
        x, y = p['x0'] * W, p['y0'] * H
        pw, ph = (p['x1'] - p['x0']) * W, (p['y1'] - p['y0']) * H
        col = '#%02x%02x%02x' % p['rgb']
        lines.append(f'  <rect x="{x:.2f}" y="{y:.2f}" width="{pw:.2f}" height="{ph:.2f}" fill="{col}"/>')
    lines.append(
        f'  <text x="{W/2:.2f}" y="{0.965*H:.2f}" fill="#8a8a8a" font-family="Helvetica, Arial, sans-serif" '
        f'font-size="4.2" text-anchor="middle">R5 4.79 LENS WB 4-PATCH TARGET (TL: 18% GRAY | TR: RED | BL: GREEN | BR: BLUE)</text>'
    )
    lines.append('</svg>\n')
    out_path.write_text('\n'.join(lines), encoding='utf-8')


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out-dir', type=Path, default=Path(__file__).resolve().parent)
    parser.add_argument('--dpi', type=int, default=300)
    args = parser.parse_args()
    args.out_dir.mkdir(parents=True, exist_ok=True)
    svg_path = args.out_dir / 'lenswb_chart_4patch_a4.svg'
    png_path = args.out_dir / f'lenswb_chart_4patch_a4_{args.dpi}dpi.png'
    render_svg(svg_path)
    w, h = render_png(png_path, dpi=args.dpi)
    print(f'Generated SVG: {svg_path}')
    print(f'Generated PNG: {png_path} ({w}x{h} @ {args.dpi} DPI)')


if __name__ == '__main__':
    main()
