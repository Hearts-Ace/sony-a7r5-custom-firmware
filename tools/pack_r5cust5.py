#!/usr/bin/env python3
"""Desktop packer for Sony ILCE-7RM5 R5CUST5 R5NATIVE.BIN (ISP 3x3 + 1D Gamma + optional 17^3 Q13 MLUT).

Reads a JSON manifest (up to 30 slots) referencing optional 17^3 / 33^3 / 65^3 .cube files
and emits a strictly validated R5CUST5 binary ready for SD root R5NATIVE.BIN.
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
R5F_SLOTS = 30
R5F_SLOT_HAS_MLUT = 1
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


def _encode_name(text: str, cap: int) -> bytes:
    raw = text.encode('utf-8')
    if not 1 <= len(raw) < cap:
        raise ValueError(f'Name {text!r} must be 1..{cap - 1} UTF-8 bytes')
    return raw + bytes(cap - len(raw))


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

    for entry in ordered:
        slot = int(entry['slot'])
        if not 1 <= slot <= R5F_SLOTS or slot in seen:
            raise ValueError(f'Invalid or duplicate slot: {slot}')
        seen.add(slot)
        mask |= 1 << (slot - 1)

        short = _encode_name(entry['short_name'], 24)
        full = _encode_name(entry['full_name'], 64)
        cc1 = [int(v) for grp in entry['cc1_delta'] for v in grp]
        block13 = [int(v) for grp in entry['block13'] for row in grp for v in row]
        gamma = [int(v) for v in entry['gamma_native_129']]
        if len(cc1) != 24 or len(block13) != 288 or len(gamma) != 129:
            raise ValueError(f'Slot {slot}: invalid ISP array dimensions')
        if gamma[0] != 0 or any(a > b or b > 131071 for a, b in zip(gamma, gamma[1:])):
            raise ValueError(f'Slot {slot}: gamma must be monotone with zero origin <= 131071')

        rec = bytearray(R5F_RECORD)
        struct.pack_into('<I24s64s24h288h129I', rec, 0, slot, short, full, *cc1, *block13, *gamma)
        isp_off = data_off + len(payload)
        isp_crc = zlib.crc32(rec) & 0xffffffff
        payload.extend(rec)

        mlut_bytes = None
        if entry.get('cube_path'):
            cpath = Path(entry['cube_path'])
            if not cpath.is_absolute() and base_dir is not None:
                cpath = base_dir / cpath
            mlut_bytes = load_cube_compact_17(cpath)
        elif entry.get('mlut_raw_hex'):
            mlut_bytes = bytes.fromhex(entry['mlut_raw_hex'])
            if len(mlut_bytes) != R5F_MLUT_RAW:
                raise ValueError(f'Slot {slot}: mlut_raw_hex must be {R5F_MLUT_RAW} bytes')

        if mlut_bytes is not None:
            m_off = data_off + len(payload)
            m_crc = zlib.crc32(mlut_bytes) & 0xffffffff
            payload.extend(mlut_bytes + b'\0\0')
            mlut_mask |= 1 << (slot - 1)
            toc.extend(struct.pack('<8I', slot, R5F_SLOT_HAS_MLUT, isp_off, isp_crc, m_off, R5F_MLUT_RAW, m_crc, 0))
        else:
            toc.extend(struct.pack('<8I', slot, 0, isp_off, isp_crc, 0, 0, 0, 0))

    total = R5F_HEADER + len(toc) + len(payload)
    header = bytearray(R5F_HEADER)
    header[:8] = MAGIC
    struct.pack_into('<6I', header, 8, 5, R5F_HEADER, total, count, mask, 0)
    header[32:48] = b'ILCE-7RM5' + bytes(7)
    header[48:80] = AP_SHA
    header[80:112] = CP_SHA
    struct.pack_into('<I', header, 116, mlut_mask)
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
    print(json.dumps({
        'version': 5,
        'magic': 'R5CUST5',
        'bytes': len(blob),
        'entries': len(doc.get('entries', [])),
        'crc32': hex(struct.unpack_from('<I', blob, 112)[0]),
    }, indent=2))


if __name__ == '__main__':
    main()
