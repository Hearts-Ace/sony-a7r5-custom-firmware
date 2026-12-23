"""A7R5-Toolbox (A7CR 2.01 -> R5 4.00) AI Auto + A-mount AF overlay extractor & patcher for 4.77."""
from pathlib import Path
import json
import struct
import sys

import os

def _resolve_toolbox_core() -> Path:
    env_dir = os.environ.get('A7R5_TOOLBOX_CORE')
    if env_dir:
        return Path(env_dir).expanduser().resolve()
    here = Path(__file__).resolve()
    for base in here.parents:
        for candidate in (base / 'A7R5-Toolbox' / 'core', base / 'projects' / 'firmware' / 'A7R5-Toolbox' / 'core'):
            if (candidate / 'r5core').is_dir():
                return candidate
    raise RuntimeError('A7R5-Toolbox core not found; set A7R5_TOOLBOX_CORE=/path/to/A7R5-Toolbox/core')

TOOLBOX_CORE = _resolve_toolbox_core()
if str(TOOLBOX_CORE) not in sys.path:
    sys.path.insert(0, str(TOOLBOX_CORE))

from r5core.format import donor_parts, FatImage, sha
from r5core.patches import build as tb_build, ROOT as TB_RECIPE_ROOT
import shutil
import subprocess
import tempfile

from r5core.transform import cp_image as tb_cp_image
from r5core.rules import (
    cp_config as tb_cp_config,
    adam_image as tb_adam_image,
    dmm as tb_dmm,
    AP_EDITS,
)
from r5core.features import MAP as TB_MAP

HERE = Path(__file__).resolve().parent
CP_BASE = 0x108000

ADAM_BASE = 0x0FE10000
ADAM_HDR_BYTES = 32
ADAM_CAVE_VA = 0x0FE10200
ADAM_CAVE_MAX = 0x3E00  # 15,872 B zero-reference RWX padding before 0x0FE14000 L1 MMU table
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

AP_LENS_OFFSET = 0x515C7A8
AP_AUTO_BRANCH_OFF = 0x3552960
TB_AUTO_SENDER_OFF = 0x5D08B60
TB_AUTO_SENDER_VA = 0x08F08B60
TB_AUTO_SENDER_SIZE = 0xAC  # 172 B: 0x08f08b60..0x08f08c0c (0x4176 6-category sender + copy helper)
AP_AUTO_SENDER_VA = 0x08F24000
AP_AUTO_SENDER_OFF = 0x5D04000
AP_WFM_SEG_VA = 0x08F20000
AP_WFM_SEG_OFF = 0x5D00000
AP_WFM_RW_VA = 0x08F30000
DONOR_FILES = ('adam_app.bin', 'cpapp-b.bin', 'default.nab', 'appFw.so')
DONOR_EXPECTED_SHA256 = {
    'adam': 'b8727dfc461d9e7365897102c61174b59d67320ef657bbe4ca2796ee3b608635',
    'cp': '2160603247968bb1e620c06f1448bf56fea6e37cb077c780a99b83082c416d67',
    'nab': 'd2c8ccb36347c6daa661a56935c36de810d9939d27370e913878e8e25bb81bbe',
    'appFw': '6848096ac8c0c736dd084ee813215c2937c055908c36660cf274ba7249db608e',
}


def verify_donor_bytes(kind: str, data: bytes) -> bytes:
    expected = DONOR_EXPECTED_SHA256[kind]
    actual = sha(data)
    if actual != expected:
        raise ValueError(f'A7CR 2.01 donor {kind} SHA-256 mismatch: {actual} != {expected}')
    return data


def _arm64_branch(src_va: int, dst_va: int, *, link: bool = False) -> bytes:
    delta = dst_va - src_va
    if delta % 4 != 0 or not (-(1 << 27) <= delta < (1 << 27)):
        raise ValueError(f'ARM64 branch out of range: {src_va:#x} -> {dst_va:#x}')
    opcode = 0x94000000 if link else 0x14000000
    return struct.pack('<I', opcode | ((delta >> 2) & 0x03FFFFFF))


def _relocate_ap_auto_sender(tb_ap: bytes, target_va: int) -> bytes:
    """Extract Toolbox's 172 B 0x4176 sender from 0x08f08b60 and relocate its two external BLs."""
    code = bytearray(tb_ap[TB_AUTO_SENDER_OFF:TB_AUTO_SENDER_OFF + TB_AUTO_SENDER_SIZE])
    if len(code) != TB_AUTO_SENDER_SIZE:
        raise ValueError('Toolbox AP Auto sender slice truncated')
    # Verify expected external BL targets at +0x44 (0x369448c) and +0x64 (0x355882c)
    for rel_off, expected_target in ((0x44, 0x0369448C), (0x64, 0x0355882C)):
        old_word = struct.unpack_from('<I', code, rel_off)[0]
        if (old_word >> 26) != 0x25:  # BL
            raise ValueError(f'Expected ARM64 BL at sender+{rel_off:#x}, got {old_word:#010x}')
        imm26 = old_word & 0x03FFFFFF
        if imm26 & 0x02000000:
            imm26 -= 0x04000000
        actual_target = TB_AUTO_SENDER_VA + rel_off + imm26 * 4
        if actual_target != expected_target:
            raise ValueError(f'Unexpected sender+{rel_off:#x} BL target: {actual_target:#x} != {expected_target:#x}')
        code[rel_off:rel_off + 4] = _arm64_branch(target_va + rel_off, expected_target, link=True)
    return bytes(code)


def load_or_extract_donor(a7cr_dat: Path, cache_dir: Path) -> dict:
    cache_dir = Path(cache_dir)
    cache_dir.mkdir(parents=True, exist_ok=True)
    meta_path = cache_dir / 'donor.json'
    if meta_path.exists() and all((cache_dir / name).is_file() for name in DONOR_FILES):
        meta = json.loads(meta_path.read_text())
        if meta.get('a7cr_dat') == str(a7cr_dat):
            cached = {
                'adam': (cache_dir / 'adam_app.bin').read_bytes(),
                'cp': (cache_dir / 'cpapp-b.bin').read_bytes(),
                'nab': (cache_dir / 'default.nab').read_bytes(),
                'appFw': (cache_dir / 'appFw.so').read_bytes(),
            }
            if all(sha(cached[k]) == DONOR_EXPECTED_SHA256[k] for k in DONOR_EXPECTED_SHA256):
                return cached
    parts = donor_parts(a7cr_dat, cache_dir)
    for k in DONOR_EXPECTED_SHA256:
        verify_donor_bytes(k, parts[k])
    (cache_dir / 'adam_app.bin').write_bytes(parts['adam'])
    (cache_dir / 'cpapp-b.bin').write_bytes(parts['cp'])
    (cache_dir / 'default.nab').write_bytes(parts['nab'])
    (cache_dir / 'appFw.so').write_bytes(parts['appFw'])
    meta_path.write_text(json.dumps({
        'a7cr_dat': str(a7cr_dat),
        'hashes': {k: sha(parts[k]) for k in ('adam', 'cp', 'nab', 'appFw')},
        'sizes': {k: len(parts[k]) for k in ('adam', 'cp', 'nab', 'appFw')},
    }, indent=2) + '\n')
    return parts


def patch_ap_af(current_ap: bytes, stock_ap: bytes, donor_appFw: bytes):
    """Apply Toolbox ap_auto (with relocated 172 B 0x4176 sender) + ap_lens onto current_ap."""
    targets = json.loads((TB_RECIPE_ROOT / 'targets.json').read_text())
    ap_size = targets['main']['files']['/lib/appFw.so']['size']
    full_ap = tb_build(
        'appFw', 'main',
        stock_ap.ljust(ap_size, b'\0'),
        {'r5': stock_ap, 'cr': donor_appFw},
    )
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

    # 1. Place relocated 172 B 0x4176 6-category sender into seg 8 (0x08f20000 RX) at 0x08f24000
    sender_code = _relocate_ap_auto_sender(full_ap, AP_AUTO_SENDER_VA)
    put_patch('ap_auto_sender', AP_AUTO_SENDER_OFF, sender_code, expected_before=bytes(TB_AUTO_SENDER_SIZE))

    # Extend seg 8 (p_vaddr == 0x08f20000, p_offset == 0x5d00000) filesz & memsz to cover 0x08f240ac
    e_phoff = struct.unpack_from('<Q', candidate, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from('<HH', candidate, 54)
    wfm_ph_off = None
    for idx in range(e_phnum):
        ph_at = e_phoff + idx * e_phentsize
        p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz = struct.unpack_from('<IIQQQQQ', candidate, ph_at)
        if p_type == 1 and p_vaddr == AP_WFM_SEG_VA and p_offset == AP_WFM_SEG_OFF:
            if p_filesz > (AP_AUTO_SENDER_VA - AP_WFM_SEG_VA) or p_memsz > (AP_AUTO_SENDER_VA - AP_WFM_SEG_VA):
                raise ValueError(f'seg 8 filesz/memsz ({p_filesz:#x}/{p_memsz:#x}) overlaps AP_AUTO_SENDER_VA')
            wfm_ph_off = ph_at
            break
    if wfm_ph_off is None:
        raise ValueError('Failed to locate 0x08f20000 RX PT_LOAD segment in appFw.so')
    new_seg_sz = (AP_AUTO_SENDER_VA - AP_WFM_SEG_VA) + TB_AUTO_SENDER_SIZE
    if AP_WFM_SEG_VA + new_seg_sz > AP_WFM_RW_VA or AP_WFM_SEG_OFF + new_seg_sz > len(candidate):
        raise ValueError(f'Extended seg 8 exceeds RX window or appFw.so size: {new_seg_sz:#x}')
    put_patch('ap_auto_sender_phdr', wfm_ph_off + 32, struct.pack('<QQ', new_seg_sz, new_seg_sz))

    # 2. Apply ap_auto + ap_lens (strictly excluding REA ap_shared)
    groups = [
        ('ap_auto', TB_MAP['ap_auto']),
        ('ap_lens', [(AP_LENS_OFFSET, 1)]),
    ]
    for group_name, regions in groups:
        for start, length in regions:
            end = start + length
            if end > len(stock_ap) or end > len(candidate):
                raise ValueError(f'AP AF patch out of bounds: {group_name} @ {start:#x}')
            before = stock_ap[start:end]
            after = bytes(full_ap[start:end])
            if group_name == 'ap_auto' and start == AP_AUTO_BRANCH_OFF:
                # Redirect branch from Toolbox 0x08f08b60 -> our 0x08f24000
                if after != _arm64_branch(AP_AUTO_BRANCH_OFF, TB_AUTO_SENDER_VA, link=False):
                    raise ValueError(f'Unexpected Toolbox branch at {start:#x}: {after.hex()}')
                after = _arm64_branch(AP_AUTO_BRANCH_OFF, AP_AUTO_SENDER_VA, link=False)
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
        'ap_auto_sender_bytes': TB_AUTO_SENDER_SIZE,
        'patch_count': len(patches),
        'total_bytes': sum(len(bytes.fromhex(r['after'])) for r in patches),
        'patches': patches,
        'reverse_exact': True,
    }


def patch_cp_auto(current_cp: bytes, stock_cp: bytes, stock_n8: bytes, donor_cp: bytes):
    """Apply Toolbox cp_auto + compressed stream + 0xbefe9c trampoline + memory table onto 4.77 CP."""
    targets = json.loads((TB_RECIPE_ROOT / 'targets.json').read_text())
    tb_p8 = tb_cp_image(tb_cp_config(stock_n8, 'main'), donor_cp, 'main', targets['main'])
    tb_cp = FatImage(tb_p8).read('/cpapp-b.bin')
    if len(tb_cp) != len(current_cp) or len(stock_cp) != len(current_cp):
        raise ValueError('CP image length mismatch')

    candidate = bytearray(current_cp)
    patches = []

    def apply_region(start: int, length: int, label: str, *, allow_non_stock: bool = False):
        end = start + length
        before = bytes(candidate[start:end])
        after = tb_cp[start:end]
        if not allow_non_stock and before != stock_cp[start:end]:
            raise ValueError(f'CP Auto preimage conflict: {label} @ file={start:#x} (VA={start+CP_BASE:#x})')
        candidate[start:end] = after
        patches.append({
            'group': label,
            'offset': start,
            'va': start + CP_BASE,
            'before': before.hex(),
            'after': after.hex(),
        })

    # 1. All cp_auto regions from features.txt (includes 0x109000..0x109d5a, 0x109f29..0x10a425,
    #    compressed stream [0x10a440, 0x120c00) & [0x121000, 0x128000), trampoline page 0x120c00..0x121000,
    #    and all Auto hooks + high-RAM page-table/stack shifts 0x5f06c6..0x5f0d4d, 0x12815c/168)
    for start, length in TB_MAP['cp_auto']:
        apply_region(start, length, 'cp_auto')

    # 2. 0xae7e9c..0xae7fe8 (VA 0xbefe9c..0xbeffe8): Auto ARM trampoline (332 B),
    #    keeping original return vector 0xbeffe4 = 0x005e3f4c untouched.
    apply_region(0xAE7E9C, 0x14C, 'cp_auto_trampoline')
    if struct.unpack_from('<I', candidate, 0xAE7FE4)[0] != 0x005E3F4C:
        raise ValueError('Unexpected 0xbeffe4 return vector after cp_auto_trampoline')

    # 3. CP memory layout table updates:
    #    - 0x128120: RAM top 0x1af8000 (already set by cp_auto region 0x20005..0x20123; assert here)
    #    - 0x12814c: 0x0090d000 so 0x01197000 + 0x0090d000 == 0x01aa4000 == *(0x12815c),
    #      preventing 0x005f0c3c (bl #0x5f0da4) from unmapping aspect_code at 0x01aa3000!
    #    (0x128128/134/140 are already identical; 0x12815c/168 are already in cp_auto;
    #     0x5e3ee8 stays at 4.76's 0xa000 so BSS clear stops cleanly at 0x1a3a000 before SOUND.)
    if struct.unpack_from('<I', candidate, 0x20120)[0] != 0x01AF8000:
        raise ValueError('Unexpected RAM top at 0x128120 after cp_auto')
    bss_resv_off = 0x2014C
    bss_resv_before = bytes(candidate[bss_resv_off:bss_resv_off + 4])
    bss_resv_after = struct.pack('<I', 0x0090D000)
    candidate[bss_resv_off:bss_resv_off + 4] = bss_resv_after
    patches.append({
        'group': 'cp_memtable_bss_resv_preserve_1aa3000',
        'offset': bss_resv_off,
        'va': bss_resv_off + CP_BASE,
        'before': bss_resv_before.hex(),
        'after': bss_resv_after.hex(),
    })

    # Verify early-boot stack [0x109d5c, 0x109f28) remains 100% zero
    if candidate[0x109D5C - CP_BASE:0x109F28 - CP_BASE] != bytes(0x109F28 - 0x109D5C):
        raise ValueError('CP Auto polluted early-boot stack [0x109d5c, 0x109f28)')

    # Verify exact reverse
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
        # Preserve original condition bits (top 4 bits) while setting opcode+imm24
        bw = struct.unpack('<I', branch)[0]
        struct.pack_into('<I', code, r_offset, (w & 0xF0000000) | (bw & 0x0FFFFFFF))
    return bytes(code), exports


def patch_ap_dmm(stock_dmm: bytes) -> bytes:
    return bytes(tb_dmm(stock_dmm, AP_EDITS))


def patch_cp_dmm(stock_n8: bytes) -> bytes:
    return bytes(tb_cp_config(stock_n8, 'main'))


def patch_adam_partition(stock_n3: bytes, donor_adam: bytes) -> bytes:
    n3 = bytearray(tb_adam_image(stock_n3, donor_adam, 'main'))
    fat = FatImage(n3)
    adam = bytearray(fat.read('/adam_app.bin'))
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
