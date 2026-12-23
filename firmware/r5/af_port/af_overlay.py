"""A7CR 2.01 -> R5 4.00 AI Auto + A-mount AF + ADAM runtime overlay patcher (self-contained)."""
from __future__ import annotations
from pathlib import Path
import hashlib
import json
import lzma
import os
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile

HERE = Path(__file__).resolve().parent
R5_ROOT = HERE.parent
for _p in (str(R5_ROOT / 'build_support' / 'lib'), str(R5_ROOT / 'build_support' / 'vendor')):
    if _p not in sys.path:
        sys.path.insert(0, _p)

from a7r5dat.ext2_patch import reader as ext2_reader
from a7r5dat.fat import FatImage
from fwtool.sony import dat as sony_dat, fdat as sony_fdat

CP_BASE = 0x108000
AUTO_BASE = 0x1A3B000
LZ_START = 0x10A440 - CP_BASE  # 0x2440
LZ_NEXT = 0x121000 - CP_BASE   # 0x19000
LZ_COUNT = 0x167C0
LZ_FILTERS = [
    dict(id=lzma.FILTER_ARMTHUMB, start_offset=0),
    dict(
        id=lzma.FILTER_LZMA1,
        dict_size=8 << 20,
        lc=2,
        lp=1,
        pb=1,
        mode=lzma.MODE_NORMAL,
        nice_len=64,
        mf=lzma.MF_BT4,
    ),
]

M = 1 << 20
CP_DMM_EDITS = (
    (0x5C, 70 * M, 69 * M),
    (0x64, 0x24600000, 0x24500000),
    (0x70, 172 * M, 178 * M),
    (0x78, 0x2F200000, 0x2F700000),
    (0x84, 54 * M, 49 * M),
    (0x36F8, 16 * M, 14 * M),
    (0x370C, 32 * M, 40 * M),
    (0x6A10, 32 * M, 40 * M),
)
AP_DMM_EDITS = (
    (0xD67C, 0x71D, 0x6FD),
    (0xD6D0, 32 * M, 40 * M),
)

ADAM_BASE = 0x0FE10000
ADAM_HDR_BYTES = 32
ADAM_CAVE_VA = 0x0FE10200
ADAM_CAVE_MAX = 0x3E00  # 15,872 B zero-reference RWX padding before 0x0FE14000 L1 MMU table
ADAM_DONOR_ADDRS = (
    0xFE3719C, 0xFE371A4, 0xFE37A50, 0xFE37A64, 0xFE829FC, 0xFE82A10,
    *range(0xFE14660, 0xFE14680, 4),
    0xFE26688, 0xFE266E8, 0xFE2C0E4, 0xFE2C0E8, 0xFE35F50, 0xFE35F54,
)
ADAM_EXTERNALS = {
    'r5_adam_pose_postproc': 0x0FE2AACC,
    'r5_adam_fcmple': 0x0FE6A1A4,
    'r5_adam_fcmpgt': 0x0FE6A1CC,
    'r5_adam_fmul': 0x0FE69DEC,
    'r5_adam_f2iz': 0x0FE6A23C,
    'r5_adam_pose_box_build': 0x0FE2A43C,
    'r5_adam_pose_accept': 0x0FE2AC6C,
    'r5_adam_pose_normal_cont': 0x0FE2ABF0,
    'r5_adam_i2f': 0x0FE69D40,
    'r5_adam_ui2f': 0x0FE69D38,
    'r5_adam_fdiv': 0x0FE69F84,
    'r5_adam_fsub': 0x0FE69BA4,
    'r5_adam_affine_cont': 0x0FE277B4,
}
ADAM_HOOKS = (
    (0x0FE28000, 'adam_kp1415_caller1', True,  'b10a00eb', 'adam_kp1415_caller1'),
    (0x0FE28234, 'adam_kp1415_caller2', True,  '240a00eb', 'adam_kp1415_caller2'),
    (0x0FE2ABEC, 'adam_kp1415_check',   False, '08c09de5', 'adam_kp1415_check'),
    (0x0FE276A0, 'adam_affine_fix',     False, '28309de5', 'adam_affine_fix'),
)

AP_AUTO_SENDER_VA = 0x08F24000
AP_AUTO_SENDER_OFF = 0x5D04000
AP_AUTO_SENDER_SIZE = 0xAC  # 172 B: 0x4176 6-category sender + copy helper
AP_WFM_SEG_VA = 0x08F20000
AP_WFM_SEG_OFF = 0x5D00000
AP_WFM_RW_VA = 0x08F30000

DONOR_FILES = ('adam_app.bin', 'cpapp-b.bin', 'default.nab')
DONOR_EXPECTED_SHA256 = {
    'adam': 'b8727dfc461d9e7365897102c61174b59d67320ef657bbe4ca2796ee3b608635',
    'cp': '2160603247968bb1e620c06f1448bf56fea6e37cb077c780a99b83082c416d67',
    'nab': 'd2c8ccb36347c6daa661a56935c36de810d9939d27370e913878e8e25bb81bbe',
}

_RECIPE_CACHE = None


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _load_recipes() -> dict:
    global _RECIPE_CACHE
    if _RECIPE_CACHE is None:
        raw = lzma.decompress((HERE / 'af_recipes.json.xz').read_bytes())
        _RECIPE_CACHE = json.loads(raw.decode('utf-8'))
    return _RECIPE_CACHE


def verify_donor_bytes(kind: str, data: bytes) -> bytes:
    expected = DONOR_EXPECTED_SHA256[kind]
    actual = sha(data)
    if actual != expected:
        raise ValueError(f'A7CR 2.01 donor {kind} SHA-256 mismatch: {actual} != {expected}')
    return data


def _extract_a7cr_donor(a7cr_dat: Path) -> dict[str, bytes]:
    """Extract adam_app.bin, cpapp-b.bin, and default.nab from an official A7CR 2.01 BODYDATA.DAT."""
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        fdat_path = tmp / 'a7cr.fdat'
        tar_path = tmp / 'a7cr.tar'
        with Path(a7cr_dat).open('rb') as f:
            d = sony_dat.readDat(f)
            _, stream = sony_fdat.decryptFdat(d.firmwareData)
            with fdat_path.open('wb') as wf:
                shutil.copyfileobj(stream, wf, 4 << 20)
        with fdat_path.open('rb') as f:
            fd = sony_fdat.readFdat(f)
            with tar_path.open('wb') as wf:
                shutil.copyfileobj(fd.firmware, wf, 4 << 20)
        fdat_path.unlink(missing_ok=True)

        want = {
            '0700_part_image/dev/nflasha3': 'n3',
            '0700_part_image/dev/nflasha8': 'n8',
            '0700_part_image/dev/nflasha15': 'n15',
        }
        parts: dict[str, bytes] = {}
        with tarfile.open(tar_path, 'r:') as tf:
            for member in tf:
                name = member.name.lstrip('./')
                if name in want:
                    key = want[name]
                    fobj = tf.extractfile(member)
                    if fobj is None:
                        raise ValueError(f'Missing tar member in A7CR 2.01 DAT: {name}')
                    raw = fobj.read()
                    if key == 'n3':
                        parts['adam'] = bytes(FatImage(bytearray(raw)).read('/adam_app.bin'))
                    elif key == 'n8':
                        parts['cp'] = bytes(FatImage(bytearray(raw)).read('/cpapp-b.bin'))
                    elif key == 'n15':
                        fs = ext2_reader(raw)
                        parts['nab'] = bytes(fs.read_inode(fs.walk('/data/ai_dict/default/default.nab')))
                    if len(parts) == 3:
                        break
        if len(parts) != 3:
            raise ValueError(f'Incomplete A7CR 2.01 donor extraction: got {sorted(parts)}')
        return parts


def load_or_extract_donor(a7cr_dat: Path, cache_dir: Path) -> dict:
    cache_dir = Path(cache_dir)
    cache_dir.mkdir(parents=True, exist_ok=True)
    meta_path = cache_dir / 'donor.json'
    if all((cache_dir / name).is_file() for name in DONOR_FILES):
        cached = {
            'adam': (cache_dir / 'adam_app.bin').read_bytes(),
            'cp': (cache_dir / 'cpapp-b.bin').read_bytes(),
            'nab': (cache_dir / 'default.nab').read_bytes(),
        }
        if all(sha(cached[k]) == DONOR_EXPECTED_SHA256[k] for k in DONOR_EXPECTED_SHA256):
            return cached
    parts = _extract_a7cr_donor(a7cr_dat)
    for k in DONOR_EXPECTED_SHA256:
        verify_donor_bytes(k, parts[k])
    (cache_dir / 'adam_app.bin').write_bytes(parts['adam'])
    (cache_dir / 'cpapp-b.bin').write_bytes(parts['cp'])
    (cache_dir / 'default.nab').write_bytes(parts['nab'])
    meta_path.write_text(json.dumps({
        'a7cr_dat': str(a7cr_dat),
        'hashes': {k: sha(parts[k]) for k in ('adam', 'cp', 'nab')},
        'sizes': {k: len(parts[k]) for k in ('adam', 'cp', 'nab')},
    }, indent=2) + '\n')
    return parts


def _patch_thumb_imm(code: bytearray, at: int, op: str, target: int) -> None:
    h, l = struct.unpack_from('<HH', code, at)
    if op == 'move':
        if (h & 0xFBF0) not in (0xF240, 0xF2C0) or target > 0xFFFF:
            raise ValueError(f'Invalid Thumb MOVW/MOVT @ {at:#x}')
        h = (h & 0xFBF0) | (target >> 12) | ((target >> 1) & 0x400)
        l = (l & 0x8F00) | ((target << 4) & 0x7000) | (target & 0xFF)
    else:
        v = target - (AUTO_BASE + at + 4)
        if (h & 0xF800) != 0xF000 or (l & 0xD000) not in (0x9000, 0xD000) or not (-(1 << 24) <= v < (1 << 24)) or (v & 1):
            raise ValueError(f'Invalid Thumb branch @ {at:#x} -> {target:#x}')
        s = (v >> 24) & 1
        j1 = 1 ^ s ^ ((v >> 23) & 1)
        j2 = 1 ^ s ^ ((v >> 22) & 1)
        h = 0xF000 | (s << 10) | ((v >> 12) & 0x3FF)
        l = (l & 0xD000) | (j1 << 13) | (j2 << 11) | ((v >> 1) & 0x7FF)
    struct.pack_into('<HH', code, at, h, l)


def _build_cp_auto_payload(stock_cp: bytes, donor_cp: bytes, recipe: dict) -> bytes:
    size = recipe['cp_auto_payload_size']
    out = bytearray(size)
    sources = {'r5': stock_cp, 'cr': donor_cp}
    for row in recipe['cp_auto_ops']:
        at, op, *vals = row
        if op in ('branch', 'move'):
            _patch_thumb_imm(out, at, op, vals[0])
            continue
        if op in ('cr', 'r5'):
            start, n = vals
            raw = sources[op][start:start + n]
            if len(raw) != n:
                raise ValueError(f'Donor/stock slice out of bounds: {op} {start:#x}+{n:#x}')
        elif op == 'fill':
            count, v = vals
            raw = bytes([v]) * count
        elif op == 'series':
            count, first, step = vals
            raw = struct.pack(f'<{count}I', *(first + i * step for i in range(count)))
        elif op in ('u8', 'u16', 'u32'):
            fmt = '<' + {'u8': 'B', 'u16': 'H', 'u32': 'I'}[op] * len(vals)
            raw = struct.pack(fmt, *vals)
        else:
            raise ValueError(f'Unknown recipe op: {op!r}')
        out[at:at + len(raw)] = raw
    return bytes(out)


def patch_ap_af(current_ap: bytes, stock_ap: bytes, donor_appFw: bytes | None = None):
    """Apply ap_auto (with 172 B 0x4176 sender at 0x08f24000) + ap_lens onto current_ap."""
    del donor_appFw
    recipe = _load_recipes()
    candidate = bytearray(current_ap)
    patches = []

    def put_patch(group_name: str, start: int, after: bytes, *, expected_before=None):
        end = start + len(after)
        if end > len(candidate):
            raise ValueError(f'AP AF patch out of bounds: {group_name} @ {start:#x}')
        before = bytes(candidate[start:end])
        if expected_before is not None and before != expected_before:
            raise ValueError(f'AP AF preimage conflict: {group_name} @ {start:#x}..{end:#x}')
        candidate[start:end] = after
        patches.append({
            'group': group_name,
            'offset': start,
            'before': before.hex(),
            'after': after.hex(),
        })

    # 1. Place 172 B 0x4176 6-category sender into seg 8 (0x08f20000 RX) at 0x08f24000
    sender_code = bytes.fromhex(recipe['ap_auto_sender_hex'])
    if len(sender_code) != AP_AUTO_SENDER_SIZE:
        raise ValueError(f'Unexpected AP Auto sender length: {len(sender_code)}')
    put_patch('ap_auto_sender', AP_AUTO_SENDER_OFF, sender_code, expected_before=bytes(AP_AUTO_SENDER_SIZE))

    # Extend seg 8 (p_vaddr == 0x08f20000, p_offset == 0x5d00000) filesz & memsz to cover 0x08f240ac
    e_phoff = struct.unpack_from('<Q', candidate, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from('<HH', candidate, 54)
    wfm_ph_off = None
    for idx in range(e_phnum):
        ph_at = e_phoff + idx * e_phentsize
        p_type, _p_flags, p_offset, p_vaddr, _p_paddr, p_filesz, p_memsz = struct.unpack_from('<IIQQQQQ', candidate, ph_at)
        if p_type == 1 and p_vaddr == AP_WFM_SEG_VA and p_offset == AP_WFM_SEG_OFF:
            if p_filesz > (AP_AUTO_SENDER_VA - AP_WFM_SEG_VA) or p_memsz > (AP_AUTO_SENDER_VA - AP_WFM_SEG_VA):
                raise ValueError(f'seg 8 filesz/memsz ({p_filesz:#x}/{p_memsz:#x}) overlaps AP_AUTO_SENDER_VA')
            wfm_ph_off = ph_at
            break
    if wfm_ph_off is None:
        raise ValueError('Failed to locate 0x08f20000 RX PT_LOAD segment in appFw.so')
    new_seg_sz = (AP_AUTO_SENDER_VA - AP_WFM_SEG_VA) + AP_AUTO_SENDER_SIZE
    if AP_WFM_SEG_VA + new_seg_sz > AP_WFM_RW_VA or AP_WFM_SEG_OFF + new_seg_sz > len(candidate):
        raise ValueError(f'Extended seg 8 exceeds RX window or appFw.so size: {new_seg_sz:#x}')
    put_patch('ap_auto_sender_phdr', wfm_ph_off + 32, struct.pack('<QQ', new_seg_sz, new_seg_sz))

    # 2. Apply ap_auto + ap_lens patches
    for group_name, start, before_hex, after_hex in recipe['ap_patches']:
        before = bytes.fromhex(before_hex)
        after = bytes.fromhex(after_hex)
        if stock_ap[start:start + len(before)] != before:
            raise ValueError(f'Stock AP preimage mismatch: {group_name} @ {start:#x}')
        put_patch(group_name, start, after, expected_before=before)

    reverse = bytearray(candidate)
    for row in reversed(patches):
        b = bytes.fromhex(row['before'])
        reverse[row['offset']:row['offset'] + len(b)] = b
    if bytes(reverse) != current_ap:
        raise ValueError('AP AF reverse audit mismatch')
    return bytes(candidate), {
        'operation': 'af_port_ap_auto_and_lens',
        'source_sha256': sha(current_ap),
        'target_sha256': sha(candidate),
        'ap_auto_sender_va': hex(AP_AUTO_SENDER_VA),
        'ap_auto_sender_bytes': AP_AUTO_SENDER_SIZE,
        'patch_count': len(patches),
        'total_bytes': sum(len(bytes.fromhex(r['after'])) for r in patches),
        'patches': patches,
        'reverse_exact': True,
    }


def patch_cp_auto(current_cp: bytes, stock_cp: bytes, stock_n8: bytes, donor_cp: bytes):
    """Apply cp_auto + LZMA-compressed A7CR 2.01 Auto payload + 0xbefe9c trampoline + memory table."""
    del stock_n8
    recipe = _load_recipes()
    if len(stock_cp) != len(current_cp):
        raise ValueError('CP image length mismatch')

    candidate = bytearray(current_cp)
    patches = []

    def apply_bytes(start: int, after: bytes, label: str, *, expected_before: bytes | None = None):
        end = start + len(after)
        before = bytes(candidate[start:end])
        if expected_before is not None and before != expected_before:
            raise ValueError(f'CP Auto preimage conflict: {label} @ file={start:#x} (VA={start+CP_BASE:#x})')
        candidate[start:end] = after
        patches.append({
            'group': label,
            'offset': start,
            'va': start + CP_BASE,
            'before': before.hex(),
            'after': after.hex(),
        })

    # 1. Apply uncompressed cp_auto & 0xae7e9c ARM trampoline patches
    for label, start, before_hex, after_hex in recipe['cp_patches']:
        before = bytes.fromhex(before_hex)
        after = bytes.fromhex(after_hex)
        if stock_cp[start:start + len(before)] != before:
            raise ValueError(f'Stock CP preimage mismatch: {label} @ {start:#x}')
        apply_bytes(start, after, label, expected_before=before)

    # 2. Build & LZMA-compress 403,000 B AI Auto payload from A7CR 2.01 donor_cp + stock_cp
    payload = _build_cp_auto_payload(stock_cp, donor_cp, recipe)
    blob = lzma.compress(payload, format=lzma.FORMAT_RAW, filters=LZ_FILTERS)
    if len(blob) != recipe['cp_auto_lzma_len']:
        raise ValueError(f'CP Auto LZMA length mismatch: {len(blob)} != {recipe["cp_auto_lzma_len"]}')
    part1 = blob[:LZ_COUNT]
    part2 = blob[LZ_COUNT:]
    apply_bytes(LZ_START, part1, 'cp_auto_lzma_part1', expected_before=stock_cp[LZ_START:LZ_START + len(part1)])
    apply_bytes(LZ_NEXT, part2, 'cp_auto_lzma_part2', expected_before=stock_cp[LZ_NEXT:LZ_NEXT + len(part2)])

    if struct.unpack_from('<I', candidate, 0xAE7FE4)[0] != 0x005E3F4C:
        raise ValueError('Unexpected 0xbeffe4 return vector after cp_auto_trampoline')

    # 3. CP memory layout table: preserve aspect_code at 0x01aa3000
    if struct.unpack_from('<I', candidate, 0x20120)[0] != 0x01AF8000:
        raise ValueError('Unexpected RAM top at 0x128120 after cp_auto')
    bss_resv_off = 0x2014C
    apply_bytes(bss_resv_off, struct.pack('<I', 0x0090D000), 'cp_memtable_bss_resv_preserve_1aa3000')

    # Verify early-boot stack [0x109d5c, 0x109f28) remains 100% zero
    if candidate[0x109D5C - CP_BASE:0x109F28 - CP_BASE] != bytes(0x109F28 - 0x109D5C):
        raise ValueError('CP Auto polluted early-boot stack [0x109d5c, 0x109f28)')

    reverse = bytearray(candidate)
    for row in reversed(patches):
        b = bytes.fromhex(row['before'])
        reverse[row['offset']:row['offset'] + len(b)] = b
    if bytes(reverse) != current_cp:
        raise ValueError('CP Auto reverse audit mismatch')

    return bytes(candidate), {
        'operation': 'af_port_cp_auto',
        'source_sha256': sha(current_cp),
        'target_sha256': sha(candidate),
        'patch_count': len(patches),
        'total_bytes': sum(len(bytes.fromhex(r['after'])) for r in patches),
        'reverse_exact': True,
    }


def _arm32_branch(src_va: int, dst_va: int, *, link: bool = False) -> bytes:
    if (src_va & 3) != 0 or (dst_va & 3) != 0:
        raise ValueError(f'ARM32 branch unaligned: {src_va:#x} -> {dst_va:#x}')
    delta = dst_va - (src_va + 8)
    if not (-(1 << 25) <= delta < (1 << 25)):
        raise ValueError(f'ARM32 branch out of range: {src_va:#x} -> {dst_va:#x}')
    opcode = 0xEB000000 if link else 0xEA000000
    return struct.pack('<I', opcode | ((delta >> 2) & 0x00FFFFFF))


def _compile_adam_cave() -> tuple[bytes, dict[str, int]]:
    clang_env = os.environ.get('CLANG')
    compiler = shutil.which(clang_env) if clang_env else shutil.which('clang')
    if compiler is None:
        raise RuntimeError('clang (or CLANG) is required to assemble adam_kp1415_affine.S')
    src = HERE / 'adam_kp1415_affine.S'
    with tempfile.TemporaryDirectory() as td:
        obj = Path(td) / 'adam_cave.o'
        res = subprocess.run(
            [compiler, '--target=armv7a-none-eabi', '-march=armv7-a', '-marm', '-c', str(src), '-o', str(obj)],
            capture_output=True,
            text=True,
        )
        if res.returncode != 0:
            raise ValueError('ADAM cave assembly failed: ' + res.stderr.strip())
        raw = obj.read_bytes()
    if len(raw) < 52 or raw[:4] != b'\x7fELF' or raw[4] != 1 or raw[5] != 1 or struct.unpack_from('<H', raw, 18)[0] != 40:
        raise ValueError('ADAM cave object is not a 32-bit little-endian ARM ELF')
    e_shoff = struct.unpack_from('<I', raw, 32)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from('<HHH', raw, 46)
    secs = [struct.unpack_from('<10I', raw, e_shoff + i * e_shentsize) for i in range(e_shnum)]
    shstr_off = secs[e_shstrndx][4]

    def _sec_name(sh):
        s = shstr_off + sh[0]
        return raw[s:raw.find(b'\x00', s)].decode('ascii')

    text_idx = next((i for i, sh in enumerate(secs) if _sec_name(sh) == '.text.adam_cave'), None)
    sym_idx = next((i for i, sh in enumerate(secs) if sh[1] == 2), None)
    if text_idx is None or sym_idx is None:
        raise ValueError('Missing .text.adam_cave or .symtab in ADAM cave object')
    str_idx = secs[sym_idx][6]
    rel_idx = next((i for i, sh in enumerate(secs) if sh[1] == 9 and sh[7] == text_idx), None)
    if rel_idx is None:
        raise ValueError('Missing SHT_REL section for .text.adam_cave')

    code = bytearray(raw[secs[text_idx][4]:secs[text_idx][4] + secs[text_idx][5]])
    if len(code) == 0 or len(code) > ADAM_CAVE_MAX:
        raise ValueError(f'ADAM cave size out of budget: {len(code)} > {ADAM_CAVE_MAX}')

    sym_off, sym_sz, sym_ent = secs[sym_idx][4], secs[sym_idx][5], secs[sym_idx][9]
    str_off = secs[str_idx][4]
    syms = []
    exports: dict[str, int] = {}
    for i in range(sym_sz // sym_ent):
        st_name, st_val, _st_size, st_info, _st_other, st_shndx = struct.unpack_from('<IIIBBH', raw, sym_off + i * sym_ent)
        name = raw[str_off + st_name:raw.find(b'\x00', str_off + st_name)].decode('ascii')
        syms.append((name, st_val, st_shndx))
        st_bind = st_info >> 4
        if st_shndx == text_idx and st_bind == 1 and name:  # STB_GLOBAL only
            exports[name] = ADAM_CAVE_VA + st_val

    rel_off, rel_sz, rel_ent = secs[rel_idx][4], secs[rel_idx][5], secs[rel_idx][9]
    for i in range(rel_sz // rel_ent):
        r_offset, r_info = struct.unpack_from('<II', raw, rel_off + i * rel_ent)
        r_sym, r_type = r_info >> 8, r_info & 0xFF
        name = syms[r_sym][0]
        if r_type == 40:  # R_ARM_V4BX
            continue
        if r_type not in (28, 29):
            raise ValueError(f'Unsupported ADAM cave reloc {r_type} for {name}')
        if name not in ADAM_EXTERNALS:
            raise ValueError(f'Unknown ADAM cave external symbol: {name!r}')
        target = ADAM_EXTERNALS[name]
        w = struct.unpack_from('<I', code, r_offset)[0]
        if (w >> 28) == 0xF:
            raise ValueError(f'Unsupported unconditional BLX encoding in ADAM cave @ {r_offset:#x}')
        if (w & 0x00FFFFFF) != 0x00FFFFFE:
            raise ValueError(f'Non-zero SHT_REL branch addend in ADAM cave @ {r_offset:#x}: {w:#010x}')
        branch = _arm32_branch(ADAM_CAVE_VA + r_offset, target, link=(r_type == 28))
        bw = struct.unpack('<I', branch)[0]
        struct.pack_into('<I', code, r_offset, (w & 0xF0000000) | (bw & 0x0FFFFFFF))
    return bytes(code), exports


def _patch_dmm(raw: bytes, edits: tuple[tuple[int, int, int], ...]) -> bytes:
    out = bytearray(raw)
    for offset, old, new in edits:
        actual = struct.unpack_from('<I', raw, offset)[0]
        if actual != old:
            raise ValueError(f'DMM baseline mismatch @ {offset:#x}: {actual:#x} != {old:#x}')
        struct.pack_into('<I', out, offset, new)
    return bytes(out)


def patch_ap_dmm(stock_dmm: bytes) -> bytes:
    return _patch_dmm(stock_dmm, AP_DMM_EDITS)


def patch_cp_dmm(stock_n8: bytes) -> bytes:
    out = bytearray(stock_n8)
    fat = FatImage(out)
    fat.patch(out, '/dmmcfg.bin', _patch_dmm(fat.read('/dmmcfg.bin'), CP_DMM_EDITS))
    return bytes(out)


def patch_adam_partition(stock_n3: bytes, donor_adam: bytes) -> bytes:
    n3 = bytearray(stock_n3)
    fat = FatImage(n3)
    adam = bytearray(fat.read('/adam_app.bin'))

    # 1. Apply A7CR 2.01 ADAM MMU & layout words
    for a in ADAM_DONOR_ADDRS:
        i = a - ADAM_BASE + ADAM_HDR_BYTES
        j = i + (0 if a < 0xFE18000 else 0xAC if a < 0xFE27000 else 0x18C if a < 0xFE80000 else 0x200)
        adam[i:i + 4] = donor_adam[j:j + 4]

    # 2. Compile & install KP 14/15 eye rescue + affine scaling cave
    cave_code, exports = _compile_adam_cave()
    cave_off = ADAM_CAVE_VA - ADAM_BASE + ADAM_HDR_BYTES
    if bytes(adam[cave_off:cave_off + len(cave_code)]) != bytes(len(cave_code)):
        raise ValueError(f'ADAM RWX zero cave at {ADAM_CAVE_VA:#x} is not empty')

    edits = [(cave_off, cave_code, 'adam_kp1415_affine_cave')]
    for va, sym, is_link, before_hex, label in ADAM_HOOKS:
        off = va - ADAM_BASE + ADAM_HDR_BYTES
        before = bytes.fromhex(before_hex)
        if bytes(adam[off:off + 4]) != before:
            raise ValueError(f'ADAM hook preimage mismatch: {label} @ {va:#x}')
        after = _arm32_branch(va, exports[sym], link=is_link)
        edits.append((off, after, label))

    spans = sorted((off, off + len(after), label) for off, after, label in edits)
    for (s0, e0, l0), (s1, _e1, l1) in zip(spans, spans[1:]):
        if e0 > s1:
            raise ValueError(f'Overlapping ADAM edits: {l0} ({s0:#x}..{e0:#x}) vs {l1} ({s1:#x})')

    for off, after, _label in edits:
        adam[off:off + len(after)] = after

    fat.patch(n3, '/adam_app.bin', adam)
    return bytes(n3)
