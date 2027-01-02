#!/usr/bin/env python3
"""Desktop packer for Sony ILCE-7RM5 5.26 R5CUST5 R5NATIVE.BIN.

Supports all four 5.26 R5CUST5 slot types in one package (up to 30 slots):
  1. Dual-Track (flags = HAS_MLUT | HAS_PREVIEW = 3):
       - Final/Capture + Movie ISP (1,232 B smooth CC1 + Block13 + Gamma)
       - Photo Preview Record (2,368 B dedicated Preview CC1 + Block13 + Gamma + 5x9x9 grid)
       - Hardware 17^3 Q13 MLUT (29,480 B on disk = 29,478 B compact Q13 + 2 B zero pad)
  2. Pure 5x9x9 (flags = HAS_GRID = 4):
       - Classic ISP (1,232 B) + 5x9x9 Grid Record (1,224 B)
  3. Legacy 5.25 MLUT-only (flags = HAS_MLUT = 1, aux_offset = 0)
  4. ISP-only (flags = 0, aux_offset = 0)

Inputs may be inline JSON arrays or paths to single-slot trained R5CUST4/R5CUST5 BINs
(`capture_bin`, `preview_bin`, `isp_bin`) plus `mlut_bin` (29,478 B) or `cube_path`.
"""
from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
import struct
import zlib

AP_SHA = bytes.fromhex('8ee4d5876b7e127df39f8f820b9d21834c300ff895e02ca522636ed4733efc4b')
CP_SHA = bytes.fromhex('8e9e26bf2e4b93fa5142e961dcf21cb0f43f8871283814be2dcfb0a694cb5a32')
MAGIC = b'R5CUST5\0'
R5F_HEADER = 128
R5F_TOC_ENTRY = 32
R5F_RECORD = 1232
R5F_PREVIEW_RECORD = 2368
R5F_GRID_RECORD = 1224
R5F_SLOTS = 30
R5F_SLOT_HAS_MLUT = 1
R5F_SLOT_HAS_PREVIEW = 2
R5F_SLOT_HAS_GRID = 4
R5F_MLUT_RAW = 29478
R5F_MLUT_DISK = 29480


def _float_to_q13(v: float) -> int:
    if not math.isfinite(v) or v <= 0.0:
        return 0
    q = int(math.floor(v * 8192.0 + 0.5))
    return 65535 if q > 65535 else q


def load_cube_compact_17(path: Path) -> bytes:
    """Parse 17^3 / 33^3 / 65^3 .cube into 29,478 B compact Q13 (b outer, g mid, r inner)."""
    size = 0
    rows: list[tuple[int, int, int]] = []
    for raw_line in path.read_text(encoding='utf-8-sig').splitlines():
        line = raw_line.split('#', 1)[0].strip()
        if not line:
            continue
        toks = line.split()
        head = toks[0]
        if head[0].isalpha():
            if head == 'LUT_3D_SIZE':
                size = int(toks[1])
                if size not in (17, 33, 65):
                    raise ValueError(f'Unsupported LUT_3D_SIZE {size} in {path}')
            elif head == 'LUT_1D_SIZE':
                raise ValueError(f'1D LUT not supported: {path}')
            continue
        if len(toks) != 3:
            raise ValueError(f'Invalid RGB triplet in {path}: {line!r}')
        rows.append((_float_to_q13(float(toks[0])),
                     _float_to_q13(float(toks[1])),
                     _float_to_q13(float(toks[2]))))
    if size == 0 or len(rows) != size ** 3:
        raise ValueError(f'Cube entry count mismatch in {path}: got {len(rows)}, expected {size**3}')
    step = (size - 1) // 16
    out = bytearray(R5F_MLUT_RAW)
    pos = 0
    for b17 in range(17):
        b = b17 * step
        for g17 in range(17):
            g = g17 * step
            for r17 in range(17):
                r = r17 * step
                rv, gv, bv = rows[(b * size + g) * size + r]
                struct.pack_into('<3H', out, pos, rv, gv, bv)
                pos += 6
    assert pos == R5F_MLUT_RAW
    return bytes(out)


def parse_r5cust4_slot(src: Path | bytes, record_index: int = 0) -> dict:
    """Parse one 2,452 B record from a trained R5CUST4 BIN into validated integer arrays."""
    raw = src.read_bytes() if isinstance(src, Path) else bytes(src)
    if len(raw) < 128 or raw[:8] != b'R5CUST4\0':
        raise ValueError(f'Expected R5CUST4 binary, got magic={raw[:8]!r}')
    ver, hdr, fsz, count, _mask = struct.unpack_from('<5I', raw, 8)
    if ver != 4 or hdr != 128 or fsz != len(raw) or not 0 <= record_index < count:
        raise ValueError(f'Invalid R5CUST4 header: ver={ver} fsz={fsz}/{len(raw)} count={count}')
    crc_exp = struct.unpack_from('<I', raw, 112)[0]
    crc_got = zlib.crc32(raw[:112] + bytes(4) + raw[116:]) & 0xffffffff
    if crc_got != crc_exp:
        raise ValueError(f'R5CUST4 CRC32 mismatch: got {crc_got:#x}, expected {crc_exp:#x}')
    off = 128 + record_index * 2452
    rec = raw[off:off + 2452]
    if len(rec) != 2452:
        raise ValueError('Truncated R5CUST4 record')
    slot = struct.unpack_from('<I', rec, 0)[0]
    short_name = rec[4:28].split(b'\0', 1)[0].decode('utf-8')
    full_name = rec[28:92].split(b'\0', 1)[0].decode('utf-8')
    cc1_flat = list(struct.unpack_from('<24h', rec, 92))
    b13_flat = list(struct.unpack_from('<288h', rec, 140))
    gamma = list(struct.unpack_from('<129I', rec, 716))
    grid = list(struct.unpack_from('<1215b', rec, 1232))
    return {
        'slot': slot,
        'short_name': short_name,
        'full_name': full_name,
        'cc1_flat': cc1_flat,
        'block13_flat': b13_flat,
        'gamma_native_129': gamma,
        'grid_1215': grid,
    }


def _resolve_path(val: str | Path, base_dir: Path | None) -> Path:
    p = Path(val)
    if not p.is_absolute() and base_dir is not None:
        p = base_dir / p
    return p


def _encode_name(text: str, cap: int) -> bytes:
    raw = text.encode('utf-8')
    if not 1 <= len(raw) < cap:
        raise ValueError(f'Name {text!r} must be 1..{cap - 1} UTF-8 bytes')
    return raw + bytes(cap - len(raw))


def _flatten(obj) -> list[int]:
    if isinstance(obj, (list, tuple)):
        out: list[int] = []
        for item in obj:
            out.extend(_flatten(item))
        return out
    return [int(obj)]


def _validate_isp(slot: int, label: str, cc1: list[int], b13: list[int], gamma: list[int]) -> bytes:
    if len(cc1) != 24 or len(b13) != 288 or len(gamma) != 129:
        raise ValueError(f'Slot {slot} ({label}): invalid ISP array sizes ({len(cc1)}, {len(b13)}, {len(gamma)})')
    for g in range(3):
        for i in range(8):
            v = cc1[i] + (cc1[8 * g + i] if g else 0)
            if (i < 4 and not -1024 <= v <= 1023) or (i >= 4 and not 0 <= v <= 1023):
                raise ValueError(f'Slot {slot} ({label}): CC1[{g}][{i}]={v} out of range')
    for k, v in enumerate(b13):
        if not -8192 <= v <= 8191:
            raise ValueError(f'Slot {slot} ({label}): Block13[{k}]={v} out of range')
    if gamma[0] != 0 or any(a > b or b > 131071 for a, b in zip(gamma, gamma[1:])):
        raise ValueError(f'Slot {slot} ({label}): Gamma must start at 0, be monotone, and <= 131071')
    return struct.pack('<24h288h129I', *cc1, *b13, *gamma)


def _validate_grid(slot: int, label: str, grid: list[int]) -> bytes:
    if len(grid) != 1215:
        raise ValueError(f'Slot {slot} ({label}): expected 1215 grid bytes, got {len(grid)}')
    for i, v in enumerate(grid):
        if not -64 <= v <= 63:
            raise ValueError(f'Slot {slot} ({label}): grid[{i}]={v} out of [-64, 63]')
    return struct.pack('<1215b', *grid)


def _extract_isp_source(obj: dict, base_dir: Path | None, bin_key: str | None = None) -> tuple[list[int], list[int], list[int], list[int] | None, str | None, str | None]:
    if bin_key and obj.get(bin_key):
        parsed = parse_r5cust4_slot(_resolve_path(obj[bin_key], base_dir))
        return (
            parsed['cc1_flat'],
            parsed['block13_flat'],
            parsed['gamma_native_129'],
            parsed['grid_1215'],
            parsed['short_name'],
            parsed['full_name'],
        )
    cc1 = _flatten(obj['cc1_flat'] if 'cc1_flat' in obj else obj['cc1_delta'])
    b13 = _flatten(obj['block13_flat'] if 'block13_flat' in obj else obj['block13'])
    gam = _flatten(obj['gamma_native_129'])
    grid = None
    if 'grid_1215' in obj:
        grid = _flatten(obj['grid_1215'])
    elif 'grid_5x9x9' in obj:
        g = obj['grid_5x9x9']
        grid = _flatten(g['coefficients'] if isinstance(g, dict) else g)
    return cc1, b13, gam, grid, obj.get('short_name'), obj.get('full_name')


def pack_r5cust5(entries: list[dict], base_dir: Path | None = None) -> bytes:
    if not 0 <= len(entries) <= R5F_SLOTS:
        raise ValueError(f'Expected 0..{R5F_SLOTS} entries, got {len(entries)}')
    seen = set()
    ordered = sorted(entries, key=lambda e: int(e['slot']))
    count = len(ordered)
    data_off = R5F_HEADER + count * R5F_TOC_ENTRY
    toc = bytearray()
    payload = bytearray()
    mask = 0
    mlut_mask = 0
    preview_mask = 0

    for entry in ordered:
        slot = int(entry['slot'])
        if not 1 <= slot <= R5F_SLOTS or slot in seen:
            raise ValueError(f'Invalid or duplicate slot: {slot}')
        seen.add(slot)
        mask |= 1 << (slot - 1)

        # 1. Primary (Final/Capture or Single-Track) ISP
        if entry.get('capture_bin'):
            cc1, b13, gamma, primary_grid, def_short, def_full = _extract_isp_source(entry, base_dir, 'capture_bin')
        elif entry.get('isp_bin'):
            cc1, b13, gamma, primary_grid, def_short, def_full = _extract_isp_source(entry, base_dir, 'isp_bin')
        else:
            cc1, b13, gamma, primary_grid, def_short, def_full = _extract_isp_source(entry, base_dir)

        short = _encode_name(entry.get('short_name') or def_short or f'F{slot}', 24)
        full = _encode_name(entry.get('full_name') or def_full or f'Filter {slot}', 64)
        isp_wire = _validate_isp(slot, 'capture', cc1, b13, gamma)
        rec = struct.pack('<I24s64s', slot, short, full) + isp_wire
        assert len(rec) == R5F_RECORD
        isp_off = data_off + len(payload)
        isp_crc = zlib.crc32(rec) & 0xffffffff
        payload.extend(rec)

        # 2. Optional 17^3 Q13 MLUT
        mlut_bytes = None
        if entry.get('mlut_bin'):
            mlut_bytes = _resolve_path(entry['mlut_bin'], base_dir).read_bytes()
            if len(mlut_bytes) != R5F_MLUT_RAW:
                raise ValueError(f'Slot {slot}: mlut_bin must be {R5F_MLUT_RAW} bytes, got {len(mlut_bytes)}')
        elif entry.get('cube_path'):
            mlut_bytes = load_cube_compact_17(_resolve_path(entry['cube_path'], base_dir))
        elif entry.get('mlut_raw_hex'):
            mlut_bytes = bytes.fromhex(entry['mlut_raw_hex'])
            if len(mlut_bytes) != R5F_MLUT_RAW:
                raise ValueError(f'Slot {slot}: mlut_raw_hex must be {R5F_MLUT_RAW} bytes')

        # 3. Optional Dual-Track Preview Record OR Classic 5x9x9 Grid Record
        flags = 0
        aux_off = 0
        has_preview = bool(entry.get('preview_bin') or entry.get('preview'))
        if has_preview:
            if entry.get('preview_bin'):
                p_cc1, p_b13, p_gam, p_grid, _, _ = _extract_isp_source(entry, base_dir, 'preview_bin')
            else:
                p_cc1, p_b13, p_gam, p_grid, _, _ = _extract_isp_source(entry['preview'], base_dir)
            p_isp_wire = _validate_isp(slot, 'preview', p_cc1, p_b13, p_gam)
            p_grid_wire = _validate_grid(slot, 'preview', p_grid if p_grid is not None else [0] * 1215)
            body = p_isp_wire + struct.pack('<I', 1) + p_grid_wire + b'\0'
            assert len(body) == R5F_PREVIEW_RECORD - 8
            prec = struct.pack('<2I', slot, zlib.crc32(body) & 0xffffffff) + body
            aux_off = data_off + len(payload)
            payload.extend(prec)
            flags |= R5F_SLOT_HAS_PREVIEW
            preview_mask |= 1 << (slot - 1)
        elif mlut_bytes is None and (entry.get('include_grid', True) and primary_grid is not None and any(primary_grid)):
            g_wire = _validate_grid(slot, 'grid', primary_grid)
            body = g_wire + b'\0'
            assert len(body) == R5F_GRID_RECORD - 8
            grec = struct.pack('<2I', slot, zlib.crc32(body) & 0xffffffff) + body
            aux_off = data_off + len(payload)
            payload.extend(grec)
            flags |= R5F_SLOT_HAS_GRID

        m_off = m_sz = m_crc = 0
        if mlut_bytes is not None:
            m_off = data_off + len(payload)
            m_sz = R5F_MLUT_RAW
            m_crc = zlib.crc32(mlut_bytes) & 0xffffffff
            payload.extend(mlut_bytes + b'\0\0')
            flags |= R5F_SLOT_HAS_MLUT
            mlut_mask |= 1 << (slot - 1)

        toc.extend(struct.pack('<8I', slot, flags, isp_off, isp_crc, m_off, m_sz, m_crc, aux_off))

    total = R5F_HEADER + len(toc) + len(payload)
    header = bytearray(R5F_HEADER)
    header[:8] = MAGIC
    struct.pack_into('<6I', header, 8, 5, R5F_HEADER, total, count, mask, 0)
    header[32:48] = b'ILCE-7RM5' + bytes(7)
    header[48:80] = AP_SHA
    header[80:112] = CP_SHA
    struct.pack_into('<2I', header, 116, mlut_mask, preview_mask)
    out = bytearray(header) + toc + payload
    struct.pack_into('<I', out, 112, zlib.crc32(out) & 0xffffffff)
    return bytes(out)


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('manifest', type=Path, help='JSON manifest with "entries" list')
    p.add_argument('-o', '--output', type=Path, required=True, help='Output R5NATIVE.BIN path')
    args = p.parse_args()
    doc = json.loads(args.manifest.read_text(encoding='utf-8'))
    blob = pack_r5cust5(doc.get('entries', []), base_dir=args.manifest.resolve().parent)
    args.output.write_bytes(blob)
    mlut_mask, preview_mask = struct.unpack_from('<2I', blob, 116)
    print(json.dumps({
        'version': 5,
        'magic': 'R5CUST5',
        'bytes': len(blob),
        'entries': len(doc.get('entries', [])),
        'mlut_mask': hex(mlut_mask),
        'preview_mask': hex(preview_mask),
        'crc32': hex(struct.unpack_from('<I', blob, 112)[0]),
    }, indent=2))


if __name__ == '__main__':
    main()
