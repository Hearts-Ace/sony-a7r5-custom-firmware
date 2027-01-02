#!/usr/bin/env python3
"""Compile the final CP once from original R5 and current source modules.

The filter resident source, sound module and aspect module are linked directly.
No previous custom CP, generated legacy filter source, source-text replacement
or previous-version build script participates.
"""
from pathlib import Path
import argparse
import hashlib
import json
import shutil
import struct
import subprocess
import sys
import zlib

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parent
sys.path.insert(0, str(HERE / 'lib'))
from thumb_link import link
from thumb_ops import bw
from arm_ops import trampoline, branch, mov16
from stock_inputs import apply_recipe, recipe, save, sha

BASE = 0x108000
RX = 0x1195080
RX_END = 0x1197000
SOUND = 0x1a3a000
FL3_GAMMA_SLOT6_OFFSET = 0xdc0
FL3_GAMMA_SLOT6_VA = SOUND + FL3_GAMMA_SLOT6_OFFSET  # 0x1a3adc0 (576 B, 64-byte aligned in SOUND RX tail)
FL3_GAMMA_SLOT6_SHA256 = '993c84866851289a0a822ca7b5fb728ec72555d8cd1de04a6c6f4648895fe967'
# Intact 576-byte FL3 Profile 48 slot [6] Gamma table extracted from 4.76 (9f12ff4, 0x00befdc0..0x00bf0000),
# relocated out of 0x00befdc0 so af_port cp_auto_trampoline (0x00befe9c..0x00beffe8) cannot overwrite pts[55..128].
FL3_GAMMA_SLOT6 = bytes.fromhex(
    '0000000002050000040a0000050f000007140000091900000b1e00000d2300000f280000102d00001232000014370000'
    '163c0000184100001a4600001b4b00001d5000001f550000215a0000235f00002564000026690000286e00002a730000'
    '2c7800002e7d00003082000031870000218c0000f1900000a3950000379a0000b09e00000fa3000054a7000081ab0000'
    '97af000096b3000080b7000054bb000015bf0000c3c200005ec60000e7c900005fcd0000c5d000001cd4000062d70000'
    '99da0000c1dd0000dbe00000e7e30000e5e60000d6e90000baec000091ef00005cf200001bf50000cff7000077fa0000'
    '15fd0000a7ff00002f020100ad040100210701009110010073190100d3210100bc290100373101004c380100053f0100'
    '66450100764b01003c510100bc560100fa5b0100fb600100c2650100546a0100b46e0100727e0100d48b010050970100'
    '42a10100eea901008bb1010044b801003dbe010091c3010058c80100a5cc010088d001000dd4010042d701002eda0100'
    'dbdc01004fdf010091e10100a5e3010091e5010058e70100fee8010086ea0100f3eb010085ee0100c3f00100bcf20100'
    '7af4010006f6010066f70100a1f80100bbf90100b9fa01009efb01006efc01002afd0100d5fd010071fe0100fffe0100'
    '81ff010081ff010081ff010081ff010081ff010081ff010081ff010081ff010081ff0100000001020304050403040403'
    '0000000000000000100001310600000081ff010000000000000000000000000000000000000000000000000002000000'
)
ASPECT_VA = 0x1aa3000
SOUND_SOURCE = 0x1198000
ASPECT_SOURCE = 0x1199000
LOADER_VA = 0x108f20
WFM2_SLOT_VA = 0x108f98
EARLY_STACK_LO = 0x109d5c
EARLY_STACK_HI = 0x109f28
AUX = HERE / 'cp_aux'


def bl(at, target):
    code = bytearray(bw(at, target & ~1))
    struct.pack_into('<H', code, 2, struct.unpack_from('<H', code, 2)[0] | 0x4000)
    return bytes(code)


def build(stock_cp, out):
    out = Path(out).resolve()
    if out.exists():
        raise ValueError('CP output must be a new directory')
    out.mkdir(parents=True)
    baseline = out / 'cp-baseline.bin'
    apply_recipe(stock_cp, baseline, 'cp_baseline')
    raw = baseline.read_bytes()
    # Native grid permutation and original packing contract remain unchanged.
    order = struct.unpack_from('<405H', raw, 0xe8c1d8-BASE)
    assert sorted(order) == list(range(405)), 'Native grid permutation contract'

    commands = []
    compiler = shutil.which('clang')
    if not compiler:
        raise ValueError('clang is required')

    def compile_sources(sources, folder, defines=()):
        folder.mkdir(parents=True)
        objects = []
        for source in sources:
            obj = folder / (source.name + '.o')
            command = [compiler, '--target=arm-none-eabi', '-mthumb', '-march=armv7-a',
                '-mfloat-abi=soft', '-Oz', '-fno-jump-tables', '-ffreestanding',
                '-fno-builtin', '-fno-stack-protector', '-fno-unwind-tables',
                '-fno-asynchronous-unwind-tables', '-ffunction-sections', '-fdata-sections',
                '-fstack-usage', '-Wall', '-Wextra', '-Werror',
                '-I', str(PROJECT / 'cp'), '-I', str(PROJECT / 'common'),
                '-I', str(AUX), '-I', str(AUX / 'aspect'), *defines,
                '-c', str(source), '-o', str(obj)]
            result = subprocess.run(command, capture_output=True, text=True)
            (folder / (source.name + '.log')).write_text(result.stdout + result.stderr)
            commands.append(command)
            if result.returncode:
                raise ValueError('CP compilation failed: ' + source.name + '\n' + result.stdout + result.stderr)
            objects.append(obj)
        return objects

    aspect_meta = json.loads((AUX / 'aspect/contract.json').read_text())
    aspect_sources = [AUX / 'aspect' / name for name in (
        'crop_core.c', 'cp_capture_latch.c', 'cp_wrappers.S', 'raw_emb.c', 'aspect_module_dispatch.S')]
    aspect_objects = compile_sources(aspect_sources, out / 'aspect-objects')
    aspect_code, aspect_symbols = link(aspect_objects, base=ASPECT_VA, read_only=True)
    assert len(aspect_code) < 0x900, f'aspect_code exceeds 0x900 budget before wfm2_cp_late_loader: {len(aspect_code)}'
    assert ASPECT_VA <= (aspect_symbols['aspect_module_dispatch'] & ~1) < ASPECT_VA + 0x900
    aspect_bytes = len(aspect_code)
    filter_sources = sorted((PROJECT / 'cp').glob('*.c')) + sorted((PROJECT / 'cp').glob('*.S'))
    assert filter_sources, 'Missing new filter resident sources'
    filter_objects = compile_sources(filter_sources, out / 'filter-objects',
        ('-mhwdiv=thumb,arm', '-fno-function-sections',
         '-mllvm', '-enable-machine-outliner=always',
         '-mllvm', '-machine-outliner-reruns=2'))
    guard_sources = [AUX / name for name in ('r5_sound_page.S', 'r5_sound_guard_hooks.S', 'r5_sound_gain_guard.S', 'aspect_resident.S', 'cp_lens_stub.S', 'wfm2_cp_veneers.S')]
    guard_objects = compile_sources(guard_sources, out / 'guard-objects', ['-DR5SS_ASPECT_BYTES=' + str(aspect_bytes)])
    native_externals = dict(aspect_module_dispatch=aspect_symbols['aspect_module_dispatch'],
        od_optional_aspect_freeze=aspect_symbols['aspect_freeze_copy'],
        od_optional_aspect_capture=aspect_symbols['aspect_capture_copy'], native_capture=0x4596f5,
        native_dimensions=0x48b9d9, native_pool_release=0xae08c9)
    provisional = dict(r5ss_cp_extended_consume=SOUND | 1, r5ss_cp_completion_hook=SOUND | 1,
        r5ss_cp_gain_hook=SOUND | 1, r5ss_guard_expected_crc_inverse=0xdeadbeef, **native_externals)
    # Honor the ELF section alignments in the resident region. The frozen
    # optional modules retain the original layout and identities.
    _, initial_symbols = link(filter_objects + guard_objects, base=RX, externals=provisional,
                              read_only=True, use_section_alignment=True)
    sound_sources = [AUX / name for name in ('r5_sound_receive.c', 'r5_sound_snapshot.c', 'r5_sound_completion.c',
        'r5_sound_completion_hooks.S', 'r5_sound_completion_state.c', 'r5_sound_gain.c', 'r5_sound_gain_hooks.S')]
    sound_objects = compile_sources(sound_sources, out / 'sound-objects',
        ['-DR5SS_FILTER_CONSUME_ADDRESS=' + hex(initial_symbols['r5_cp_stage413_consume']) + 'u'])
    sound_code, sound_symbols = link(sound_objects, base=SOUND, read_only=True)
    assert sound_symbols['r5ss_cp_extended_consume'] == SOUND | 1 and 0 < len(sound_code) <= FL3_GAMMA_SLOT6_OFFSET, \
        f'sound_code size out of range: {len(sound_code)} > {FL3_GAMMA_SLOT6_OFFSET}'
    stub = (sound_symbols['r5ss_cp_completion_original'] & ~1) - SOUND
    assert sound_code[stub + 4:stub + 8] == bytes.fromhex('dff800f0')
    assert struct.unpack_from('<I', sound_code, stub + 8)[0] == 0x6549e1
    assert len(FL3_GAMMA_SLOT6) == 0x240 and hashlib.sha256(FL3_GAMMA_SLOT6).hexdigest() == FL3_GAMMA_SLOT6_SHA256
    fl3_pts = struct.unpack_from('<129I', FL3_GAMMA_SLOT6, 0)
    assert all(fl3_pts[i] <= fl3_pts[i + 1] for i in range(128)) and fl3_pts[128] == 0x1ff81
    assert FL3_GAMMA_SLOT6[0x21b] == 0x31 and FL3_GAMMA_SLOT6[0x21c] == 0x06
    assert struct.unpack_from('<I', FL3_GAMMA_SLOT6, 0x220)[0] == 0x1ff81
    assert struct.unpack_from('<I', FL3_GAMMA_SLOT6, 0x23c)[0] == 2
    assert len(sound_code) <= FL3_GAMMA_SLOT6_OFFSET and FL3_GAMMA_SLOT6_OFFSET + len(FL3_GAMMA_SLOT6) == 4096
    optional_code = sound_code + bytes(FL3_GAMMA_SLOT6_OFFSET - len(sound_code)) + FL3_GAMMA_SLOT6 + aspect_code
    crc = zlib.crc32(optional_code)
    externals = dict(r5ss_cp_extended_consume=sound_symbols['r5ss_cp_extended_consume'],
        r5ss_cp_completion_hook=sound_symbols['r5ss_cp_completion_hook'],
        r5ss_cp_gain_hook=sound_symbols['r5ss_cp_gain_hook'],
        r5ss_guard_expected_crc_inverse=(~crc) & 0xffffffff, **native_externals)
    audit = {}
    code, symbols = link(filter_objects + guard_objects, base=RX, externals=externals,
                         read_only=True, audit=audit, use_section_alignment=True)
    code = bytearray(code)
    stub = (symbols['r5ss_cp_guard_original'] & ~1) - RX
    assert code[stub + 4:stub + 8] == bytes.fromhex('00bf00bf')
    code[stub + 4:stub + 8] = bw(RX + stub + 4, 0x6549e0)
    resident_used = len(code)
    save(out / 'layout.json', dict(resident_used=resident_used, resident_capacity=RX_END-RX,
        optional_bytes=len(optional_code), filter_sources=[str(p) for p in filter_sources]))
    assert resident_used <= RX_END - RX, ('CP resident capacity exceeded', resident_used, RX_END - RX)
    code += bytes(RX_END - RX - resident_used)
    candidate, patches = bytearray(raw), []

    def patch(va, data, reason, expected=None):
        at = va - BASE
        before = raw[at:at + len(data)]
        assert at >= 0 and len(before) == len(data)
        if expected is not None:
            assert before == expected, ('CP before bytes differ', hex(va), before.hex(), expected.hex())
        assert candidate[at:at + len(data)] == before
        assert all(at + len(data) <= row['offset'] or at >= row['offset'] + len(bytes.fromhex(row['after'])) for row in patches)
        candidate[at:at + len(data)] = data
        patches.append(dict(offset=at, va=hex(va), before=before.hex(), after=bytes(data).hex(), reason=reason))

    # Preserve final native map arguments/flags, reserve resident + SOUND + ASPECT RX pages,
    # and keep the entire [0x109d5c, 0x109f28) CP early-boot stack (sp=0x109f20) 100% untouched.
    loader = bytearray()
    def lcur():
        return LOADER_VA + len(loader)
    def lemit(*words):
        for w in words:
            loader.extend(struct.pack('<I', w))
    lemit(0xe92d4070)  # push {r4, r5, r6, lr} (8-byte AAPCS aligned)
    loader += branch(lcur(), 0x108768, True)
    lemit(0xe92d500f, 0xe10f4000)  # push {r0, r1, r2, r3, ip, lr}; mrs r4, apsr
    # Map 0x01196000 RX (0xf) and 0x01195000 RWX (0xe)
    loader += mov16(0, 0x6000) + mov16(0, 0x119, True)
    lemit(0xe1a02000, 0xe3a01a01, 0xe3a0300f)
    loader += branch(lcur(), 0x108768, True)
    loader += mov16(0, 0x5000) + mov16(0, 0x119, True)
    lemit(0xe1a02000, 0xe3a01a01, 0xe3a0300e)
    loader += branch(lcur(), 0x108768, True)
    # Select SOUND_SOURCE in r5 (RAM 0x01198000 or NOR 0xd1290000); ASPECT_SOURCE follows at +0x1000
    loader += mov16(5, SOUND_SOURCE & 65535) + mov16(5, SOUND_SOURCE >> 16, True)
    loader += mov16(12, 0x2000) + mov16(12, 0x3e4, True)
    lemit(0xe5dcc000, 0xe35c0000)
    sound_nor = 0xd0200000 + SOUND_SOURCE - BASE
    for word in (mov16(5, sound_nor & 65535), mov16(5, sound_nor >> 16, True)):
        lemit((struct.unpack('<I', word)[0] & 0x0fffffff) | 0x10000000)
    # Copy & map SOUND (0x01a3a000) then ASPECT (0x01aa3000, incl. 0x01aa3900 wfm2 early loader)
    loader += mov16(0, SOUND & 65535) + mov16(0, SOUND >> 16, True)
    call1_off = len(loader)
    lemit(0xe320f000)
    loader += mov16(0, ASPECT_VA & 65535) + mov16(0, ASPECT_VA >> 16, True)
    call2_off = len(loader)
    lemit(0xe320f000)
    # 4-instruction WFM2 call slot at WFM2_SLOT_VA (0x108f98): NOPs in 02-cp, patched in 02b-waveform-v2
    assert lcur() == WFM2_SLOT_VA, f'Unexpected WFM2_SLOT_VA: {hex(lcur())} != {hex(WFM2_SLOT_VA)}'
    lemit(0xe320f000, 0xe320f000, 0xe320f000, 0xe320f000)
    lemit(0xe8bd500f, 0xe128f004, 0xe8bd8070)  # pop {r0-r3, ip, lr}; msr apsr_nzcvq, r4; pop {r4, r5, r6, pc}
    # Shared helper: copy 4 KiB from [r5] -> [r0] (advancing r5 by 0x1000) and map [r0..r0+0x1000) RX
    helper_va = lcur()
    lemit(0xe92d4040, 0xe1a06000, 0xe3a02a01)  # push {r6, lr}; mov r6, r0; mov r2, #0x1000
    loop_va = lcur()
    lemit(0xe4953004, 0xe4803004, 0xe2522004)  # ldr r3,[r5],#4; str r3,[r0],#4; subs r2,r2,#4
    jump = struct.unpack('<I', branch(lcur(), loop_va))[0]
    lemit((jump & 0x0fffffff) | 0x10000000)
    lemit(0xe1a00006, 0xe1a02006, 0xe3a01a01, 0xe3a0300f)  # r0=r6, r2=r6, r1=0x1000, r3=0xf
    loader += branch(lcur(), 0x108768, True)
    lemit(0xe8bd8040)  # pop {r6, pc}
    loader[call1_off:call1_off + 4] = branch(LOADER_VA + call1_off, helper_va, True)
    loader[call2_off:call2_off + 4] = branch(LOADER_VA + call2_off, helper_va, True)
    assert len(loader) <= 0xe0, f'0x108f20 loader exceeded 224 B budget: {len(loader)}'
    patch(LOADER_VA, loader, 'Final mapper and immutable sound/aspect copy', bytes(len(loader)))
    patch(0x1086d0, branch(0x1086d0, LOADER_VA, True), 'Final native mapping detour')
    patch(0x128140, struct.pack('<I', 0x118000), 'Include resident initialized RX padding')
    # 0x8a5000 aligns to stock L1 base 0x1a3c000 (0x1197000+0x8a5000); 02c-af overrides to 0x90d000 when L1 moves to 0x1aa4000.
    patch(0x12814c, struct.pack('<I', 0x8a5000), 'Reserve optional pages through 0x1a3c000 (stock L1 base)')
    patch(0x5e3ee8, mov16(3, 0xa000), 'Native clear includes receive owner/state through sound page', mov16(3, 0x9448))
    patch(0x1083ec, mov16(1, 0x3fff), 'Preserve native L1/L2 identity placement', mov16(1, 0x4fff))
    patch(RX, code, 'New on-demand filter and resident guards', bytes(len(code)))
    patch(SOUND_SOURCE, optional_code, 'Immutable sound and aspect copy source', bytes(len(optional_code)))
    patch(0x6549dc, bw(0x6549dc, symbols['r5ss_cp_guard_cleanup'] & ~1), 'Sound cleanup guard', bytes.fromhex('f0b503af'))
    patch(0x1998b8, bw(0x1998b8, symbols['r5ss_cp_guard_gain'] & ~1) + bytes.fromhex('00bf'), 'Owned sound gain guard', bytes.fromhex('28798df80400'))
    for lens_va, lens_before in (
        (0x3f4db0, '76f297f7'),
        (0x3f3fec, '77f279f6'),
        (0x3f47b6, '77f294f2'),
        (0xa64db4, '06f095ff'),
        (0xa64f48, '06f0cbfe'),
    ):
        patch(lens_va, bl(lens_va, symbols['cp_lens_af_stub']), 'A-mount LA-EA5 AF hook', bytes.fromhex(lens_before))
    for name, row in aspect_meta['hooks'].items():
        if name in ('freeze', 'capture', 'pool_reset'):
            continue  # ownership wrappers call the preserved aspect targets
        va = int(row['VA'], 0)
        patch(va, bl(va, symbols['aspect_resident_dispatch']), 'Aspect ' + name, bytes.fromhex(row['source_bytes']))
    hooks = []
    for filename in ('patches.json','receive_patches.json','grid_patches.json','owner_patches.json'):
        rows = json.loads((PROJECT / 'cp' / filename).read_text())
        hooks.extend(rows['patches'] if isinstance(rows, dict) else rows)
    for row in hooks:
        va = int(row['va'], 0) if isinstance(row['va'], str) else row['va']
        kind = row['kind']
        assert kind in ('b','bl','b_nop','b_nop2','bytes'), ('Unsupported hook encoding', kind)
        if kind == 'bytes':
            data = bytes.fromhex(row['after'])
        else:
            target = symbols[row['target']]
            data = bl(va, target) if kind == 'bl' else bw(va, target & ~1)
            if kind in ('b_nop','b_nop2'):
                data += bytes.fromhex('00bf') * (1 if kind == 'b_nop' else 2)
        patch(va, data, row.get('reason', row.get('target', 'Filter bytes')), bytes.fromhex(row['before']))
    for lo, hi in ((0x413df0,0x4140c0),(0x413d24,0x413d5c),(0x107e968,0x107e968+51*7*4)):
        assert candidate[lo-BASE:hi-BASE] == raw[lo-BASE:hi-BASE], ('Native Gamma metadata or fallback changed', hex(lo))
    assert struct.unpack_from('<I', candidate, 0x107eec0 - BASE)[0] == FL3_GAMMA_SLOT6_VA, \
        'FL3 Profile 48 slot [6] Gamma pointer must target relocated SOUND RX tail 0x01a3adc0'
    assert struct.unpack_from('<I', candidate, 0x00befdbc - BASE)[0] == 2, \
        'FL3 Profile 48 slots [0..5] +0x23c trailer at 0x00befdbc must stay 2'
    assert candidate[0x00befdc0 - BASE:0x00bf0000 - BASE] == bytes(0x240), \
        'Old FL3 slot [6] region [0x00befdc0, 0x00bf0000) must be clean stock zeros before 02c-af'
    assert candidate[EARLY_STACK_LO - BASE:EARLY_STACK_HI - BASE] == bytes(EARLY_STACK_HI - EARLY_STACK_LO), \
        'CP early-boot stack [0x109d5c, 0x109f28) must remain completely zero'
    assert candidate[ASPECT_SOURCE + 0x900 - BASE:ASPECT_SOURCE + 0x1000 - BASE] == bytes(0x700), \
        'ASPECT tail [0x1199900, 0x119a000) must remain free for wfm2 early loader'
    reverse = bytearray(candidate)
    for row in reversed(patches):
        before = bytes.fromhex(row['before'])
        reverse[row['offset']:row['offset'] + len(before)] = before
    assert reverse == raw
    # Collapse the declared baseline and final source patches into one audit
    # against the original firmware. Overlapping recipe/final writes are shown
    # by their final bytes, with no intermediate firmware as a build input.
    stock = Path(stock_cp).read_bytes()
    allowed = [(row['offset'], row['offset'] + len(bytes.fromhex(row['after'])))
        for row in recipe('cp_baseline')['patches'] + patches]
    stock_patches = []
    cursor = 0
    while cursor < len(stock):
        if stock[cursor] == candidate[cursor]:
            cursor += 1
            continue
        start = cursor
        while cursor < len(stock) and stock[cursor] != candidate[cursor]:
            assert any(lo <= cursor < hi for lo, hi in allowed), ('Undeclared stock change', cursor)
            cursor += 1
        stock_patches.append(dict(offset=start, before=stock[start:cursor].hex(), after=bytes(candidate[start:cursor]).hex()))
    stock_reverse = bytearray(candidate)
    for row in stock_patches:
        before = bytes.fromhex(row['before'])
        stock_reverse[row['offset']:row['offset'] + len(before)] = before
    assert stock_reverse == stock
    save(out / 'stock-to-final-patches.json', stock_patches)
    target = out / 'cpapp-b.bin'
    target.write_bytes(candidate)
    (out / 'resident.bin').write_bytes(code)
    (out / 'optional.bin').write_bytes(optional_code)
    save(out / 'build.json', dict(passed=True, version='5.26', stock_sha256=sha(stock_cp),
        baseline_sha256=sha(baseline), sha256=sha(target), bytes=len(candidate),
        RX=hex(RX), resident_used=resident_used, resident_capacity=RX_END-RX,
        optional_crc32=hex(crc), optional_bytes=len(optional_code),
        symbols={key:hex(value) for key,value in symbols.items()},
        sound_symbols={key:hex(value) for key,value in sound_symbols.items()},
        aspect_symbols={key:hex(value) for key,value in aspect_symbols.items()},
        patches=patches, compile_commands=commands, link_audit=audit,
        reverse_to_stock_recipe_exact=True, reverse_to_original_stock_exact=True,
        stock_to_final_patch_manifest_sha256=sha(out / 'stock-to-final-patches.json'),
        previous_firmware_input=False, camera_io=False, grid_submission='native-owned-packet-descriptor-synchronous-upload',
        native_grid_permutation='0xe8c1d8', prepared_strength_classes=8,
        prepared_grid_bytes=12960, context_bytes=16496, gamma_ordinates_bytes=516,
        gamma_native_metadata_preserved=True, gamma_outer_unmodified=True,
        gamma_input_owner_offset=12, gamma_wrapper_bytes=24, gamma_wrapper_acquire_bytes=40))
    return target


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stock-cp', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    assert __debug__
    print(build(args.stock_cp, args.output))
