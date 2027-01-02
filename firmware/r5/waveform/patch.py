"""Sony ILCE-7RM5 (4.00) 波形图 V2（1200+ 区测光表 + 原生菜单开关）AP／CP 装配与逐字节可逆审计。"""
import hashlib
import io
from pathlib import Path
import shutil
import struct
import subprocess
import sys

from elftools.elf.elffile import ELFFile

HERE = Path(__file__).resolve().parent
SOURCE_DIR = HERE / 'source'
_BUILD_LIB = HERE.parent / 'build_support' / 'lib'
if str(_BUILD_LIB) not in sys.path:
    sys.path.insert(0, str(_BUILD_LIB))
import strict_ap_link

STOCK_AP = '41bd8f4cda1f44c7038912837737e1ce6a650065f2108061ada30e5c7f9ce7c7'
STOCK_CP = '3269bf62426339791fcfbe8529698cd4accbe6c3d2ea61cd7c368a90ab7ee7c8'

AP_RX = 0x08f20000
AP_RX_LIMIT = 0x4000  # 16 KiB budget before af_overlay AP_AUTO_SENDER_VA (0x08f24000)
AP_RW = 0x08f30000
AP_PAGE_ALIGN = 0x10000

AP_TEXT_HOOK_VA = 0x01885b38
AP_TEXT_HOOK_STOCK_PREIMAGE = '6e56f997'
AP_TEXT_NATIVE_SET_STRING = 0x016db4f0

AP_VAL_081B_FILE_OFF = 0x05553310
AP_VAL_081B_VA = 0x05563310
AP_VAL_081B_STOCK_TARGET = 0x02905250
AP_VAL_081D_FILE_OFF = 0x05553340
AP_VAL_081D_VA = 0x05563340
AP_VAL_081D_STOCK_TARGET = 0x02905250

CP_BASE = 0x00108000
CP_RX_START = 0x01af9000
CP_RX_LIMIT = 0x01afd000
CP_PAYLOAD_BYTES = CP_RX_LIMIT - CP_RX_START
CP_RW = CP_RX_LIMIT
CP_RW_LIMIT = 0x01aff000
CP_EARLY_LOADER_VA = 0x01aa3900
CP_EARLY_LOADER_FILE_VA = 0x01199900
CP_EARLY_LOADER_MAX = 0x700
CP_WFM2_SLOT_VA = 0x00108f98
CP_EARLY_STACK_LO = 0x00109d5c
CP_EARLY_STACK_HI = 0x00109f28
CP_SOURCE = 0x011c8000
CP_ASPECT_DESC_VA = 0x00bef218
CP_ASPECT_DESC_MAGIC = 0x31505341
CP_ASPECT_DESC_MAGIC_V2 = 0x32505341
CP_LENSWB_VENEER_VA = 0x00bef200
CP_LENSWB_HOOK_VA = 0x00a569bc
CP_LENSWB_HOOK_PREIMAGE = '2080b0bd'
CP_DCAL_HOOKS = (
    (0x001514a6, 0x00bef168, 'mlut_cp_boot_hook', '64f22dda'),
    (0x00b4374e, 0x00bef170, 'mlut_cp_uipc_hook', 'c9f539f4'),
    (0x00b73866, 0x00bef178, 'mlut_cp_frame_hook', 'fef7ecfd'),
    (0x00b764d6, 0x00bef180, 'mlut_cp_preserve_hook', 'faf7bcfd'),
    (0x00b764fc, 0x00bef188, 'mlut_cp_preserve_sub_hook', 'fbf79afd'),
    (0x00b73f50, 0x00bef190, 'mlut_cp_vfx_open_hook', '02f0c9fa'),
    (0x0052fb70, 0x00bef198, 'dcal_cp_cabc_en_hook', '76f289f1'),
    (0x0052fb7a, 0x00bef1a0, 'dcal_cp_cabc_mode_hook', '76f2f5f1'),
    (0x0052fb82, 0x00bef1a8, 'dcal_cp_cabc_p4_hook', '76f2d4f1'),
    (0x00ba0bb0, 0x00bef1b0, 'dcal_cp_cabc_sub_en_hook', '05f074f9'),
    (0x00ba0bd4, 0x00bef1b8, 'dcal_cp_cabc_sub6_hook', '05f06df9'),
    (0x005312e2, 0x00bef1c0, 'dcal_cp_ycc2rgb_hook', '74f241f3'),
    (0x00530846, 0x00bef1c8, 'dcal_cp_chroma4q_hook', '74f2a1f7'),
    (0x00530432, 0x00bef1d0, 'dcal_cp_enh_en_hook', '75f261f2'),
    (0x0053043a, 0x00bef1d8, 'dcal_cp_enh8_hook', '75f268f2'),
    (0x00ba0b9c, 0x00bef1e0, 'dcal_cp_gain_hook', '05f0c4fa'),
    (0x005303fc, 0x00bef1e8, 'dcal_cp_mtx2_hook', '75f2bdf6'),
    (0x0053040c, 0x00bef1f0, 'dcal_cp_gamma_hook', '75f235f7'),
    (0x004c9268, 0x00bef208, 'mlut_live_start', '5cf022f8'),
    (0x00525910, 0x00bef210, 'mlut_live_kick', '4ef229f5'),
    (0x004683ac, 0x00bef1f8, 'mlut_capture_start', 'bcf080ff'),
    (0x00468554, 0x00befdd0, 'mlut_open_a', 'bcf0f6f9'),
    (0x00468582, 0x00befdd8, 'mlut_open_b', '0af3c6f4'),
    (0x004685fc, 0x00befde0, 'mlut_close_a', '0af398f0'),
    (0x00468624, 0x00befde8, 'mlut_close_b', '0af37df5'),
    (0x004687d0, 0x00befde0, 'mlut_close_a', '09f3aef7'),
    (0x006c49e6, 0x00befdf0, 'mlut_stock_start', '60f663fc'),
    (0x004687d8, 0x00befdf8, 'mlut_close_b', '0af3a3f4'),
    (0x006af670, 0x00befe00, 'mlut_pin_add', '00f06afa'),
    (0x006af72c, 0x00befe00, 'mlut_pin_add', '00f00cfa'),
    (0x006af7dc, 0x00befe00, 'mlut_pin_add', '00f0b4f9'),
    (0x006af934, 0x00befe08, 'mlut_pin_by_sa', '49f708f0'),
    (0x006af93a, 0x00befe08, 'mlut_pin_by_sa', '49f79df0'),
    (0x006afaae, 0x00befe10, 'mlut_pin_by_id', '48f74bf7'),
    (0x006afade, 0x00befe10, 'mlut_pin_by_id', '48f7cbf7'),
    (0x00b9c29e, 0x00befe18, 'mlut_vph_skip_hook', 'ecf725ff'),
    (0x00b9d260, 0x00befe20, 'mlut_p1_address', '8df7e8fb'),
    (0x00b9c320, 0x00befe28, 'mlut_vph_commit_hook', 'fef735fc'),
    (0x004a0876, 0x00befe30, 'mlut_hq_hook', '56f2faf5'),
    (0x001f1a84, 0x00befdc0, 'mlut_submit', 'c0f0bef7'),
    (0x00b735d8, 0x00befdc8, 'mlut_cp_preserve_sub_hook', 'fef72cfd'),
)

AP_SOURCES = ('wfm2_ap_hooks.S', 'wfm2_ap.c')
CP_SOURCES = ('wfm2_cp_hooks.S', 'wfm2_cp.c')
CP_FILES = (*CP_SOURCES, 'wfm2_cp_late_loader.S', 'mlut_release.h')

NATIVE_AP = {
    'ap_plt_memcpy': 0x016d9770,
    'ap_plt_init_sprite': 0x016da6e0,
    'ap_plt_vec2_init': 0x016da8d0,
    'ap_plt_set_rect_pos': 0x016da960,
    'ap_plt_set_rect_size': 0x016dbce0,
    'ap_plt_ccolor_init': 0x016da300,
    'ap_plt_set_rect_color': 0x016da040,
    'ap_plt_text_set_cstr': 0x016d9370,
    'ap_plt_osal_alloc': 0x016dc740,
    'ap_plt_osal_send': 0x016dafc0,
    'ap_plt_osal_free': 0x016dca60,
    'ap_plt_osal_set_src': 0x016d99c0,
    'ap_native_setup_cont': 0x01846600,
    'ap_native_update_cont': 0x018466d8,
    'wfm2_native_081b_val': 0x07f23770,
    'wfm2_native_081d_val': 0x07f237b0,
    'wfm2_native_lang_val': 0x07f22318,
    'wfm2_native_direction_val': 0x08014ed8,
    'wfm2_native_mapping_val': 0x07f16f80,
}

AP_REQUIRED_SYMBOLS = (
    'wfm2_val_081b',
    'wfm2_text_hook',
    'wfm2_lcd_hist_disp_hook',
    'wfm2_evf_hist_disp_hook',
    'wfm2_lcd_allinfo_disp_hook',
    'wfm2_evf_allinfo_disp_hook',
    'wfm2_lcd_noinfo_disp_hook',
    'wfm2_evf_noinfo_disp_hook',
    'wfm2_ap_on_notify',
    'wfm2_ap_setup_entry',
    'wfm2_ap_update_entry',
    'g_wfm2_ap_state',
)

AP_MENU_PROD16_PATCHES = (
    (0x05839844, 0x05849844, 'desc_0443_prod16', '0000', '0100'),
    (0x03f5aae4, 0x03f5aae4, 'row0_On_prod16', '0000', '0100'),
    (0x03f5ab64, 0x03f5ab64, 'row1_Off_prod16', '0000', '0100'),
    (0x0586da44, 0x0587da44, 'desc_0446_prod16', '0000', '0100'),
    (0x03fa37e4, 0x03fa37e4, 'row0_0446_On_prod16', '0000', '0100'),
    (0x03fa3864, 0x03fa3864, 'row1_0446_Off_prod16', '0000', '0100'),
)

AP_MENU_STRID_PATCHES = (
    (0x03fa3788, 0x03fa3788, 'row0_0446_On_strid', '13621c02', '24a00002'),
    (0x03fa3808, 0x03fa3808, 'row1_0446_Off_strid', '11621c02', '0fa00002'),
    # 互换 0x446 的开/关参数值（row0 开=1，row1 关=0），使出厂/NVRAM 默认值 0 对应「关」
    (0x03fa37b4, 0x03fa37b4, 'row0_0446_On_val', '00000000', '01000000'),
    (0x03fa3834, 0x03fa3834, 'row1_0446_Off_val', '01000000', '00000000'),
    # 将 desc_0446 的 row_count 由原生 9 项缩减为 2 项（仅保留开/关）
    (0x0586da4c, 0x0587da4c, 'desc_0446_row_count', '09000000', '02000000'),
    # 4.78：将 0x0446（直方图水平线）由「电源设置选项」(0x3b[1]) 与「显示选项」(0x3a[12]) 的休眠槽 0x0444 互换，
    # 使其紧邻「波形图显示」(0x0443) 正下方，并同步更新逆向分组/子页映射及清空静态限定标志（静态/视频全可见）
    (0x0504f838, 0x0505f838, 'group3a_slot12_mkey', '44040000', '46040000'),
    (0x0504fa10, 0x0505fa10, 'group3b_slot1_mkey', '46040000', '44040000'),
    (0x03e2988c, 0x03e2988c, 'rev_group_0444', '3a000000', '3b000000'),
    (0x03e2989c, 0x03e2989c, 'rev_group_0446', '3b000000', '3a000000'),
    (0x03e1e9d4, 0x03e1e9d4, 'rev_page_0444', '3f010000', '40010000'),
    (0x03e1e9e4, 0x03e1e9e4, 'rev_page_0446', '40010000', '3f010000'),
    (0x0586da24, 0x0587da24, 'desc_0446_mode_flags_lo', '01000000', '00000000'),
    (0x0586da28, 0x0587da28, 'desc_0446_mode_flags_hi', '00000100', '00000000'),
)

# 互换 Group 0x3a[12] (0x0505f840) 与 Group 0x3b[1] (0x0505fa18) 的描述符指针及其 .rela.dyn addend
AP_MENU_GROUP_PTR_SWAPS = (
    (0x0504f840, 0x0505f840, 0x05864f70, 0x0587d9f8, 'group3a_slot12_desc_ptr'),
    (0x0504fa18, 0x0505fa18, 0x0587d9f8, 0x05864f70, 'group3b_slot1_desc_ptr'),
)

# MenuBroker 确认分发器（0x01bd9410 -> 0x01bd9348）检查 [desc + 0x90]：
# 为 1 时经 facade->vtable[+0x40]（0x01bd924c）直调 desc+0x80（set_081b @ 0x01c82760）；
# 为 0 时改查 desc+0x88（com），而休眠项 desc_0443 的 com=NULL 会导致选「开」静默空返回。
# 原厂 4.00 全部 30 项无 com 的激活 scr=0x2ed 纯 AP 项（如 apid=0x082d）均置此字节为 1。
AP_MENU_DIRECT_SET_PATCH = (0x05839888, 0x05849888, 'desc_0443_direct_set', '00', '01')

AP_HOOKS = (
    (0x0352aa60, 'wfm2_ap_on_notify', True, '44bb8697', 'hist_notify'),
    (0x018465fc, 'wfm2_ap_setup_entry', False, 'fd7bbba9', 'vhd_setup'),
    (0x018466d4, 'wfm2_ap_update_entry', False, '010841f9', 'vhd_update'),
    (0x02146210, 'wfm2_lcd_hist_disp_hook', False, '0100018b', 'lcd_hist_disp_level'),
    (0x02156e64, 'wfm2_evf_hist_disp_hook', False, '010c018b', 'evf_hist_disp_level'),
    (0x021461c0, 'wfm2_lcd_allinfo_disp_hook', False, '02686138', 'lcd_allinfo_disp_level'),
    (0x02156e40, 'wfm2_evf_allinfo_disp_hook', False, '21f07dd3', 'evf_allinfo_disp_level'),
    (0x021461d8, 'wfm2_lcd_noinfo_disp_hook', False, '0100018b', 'lcd_noinfo_disp_level'),
    (0x02156e4c, 'wfm2_evf_noinfo_disp_hook', False, '010c018b', 'evf_noinfo_disp_level'),
)

NATIVE_CP = {
    'wfm2_native_boot_map': 0x005f13cc,
    'cp_native_vsync_arm_cont': 0x00b8705f,
    'cp_native_notify_cont': 0x001b31b3,
    'cp_native_orient_rx_cont': 0x00496027,
}

CP_HOOKS = (
    (0x002ee810, 'wfm2_cp_opd_publish_hook', True, '85f8e047'),
    (0x00b8705a, 'wfm2_cp_vsync_arm_hook', False, '45ea0104'),
    (0x006a47ec, 'wfm2_cp_vdf_div_hook', True, '99f8cd01'),
    (0x001b319e, 'wfm2_cp_notify_hook', False, '0bf10a01'),
    (0x00496022, 'wfm2_cp_orient_rx_hook', False, '25f07040'),
)


def _align(value, step):
    return (value + step - 1) & ~(step - 1)


def _find_compiler():
    compiler = shutil.which('clang')
    if compiler is None:
        raise ValueError('波形图 V2 构建需要 clang')
    return compiler


def aarch64_branch(address, target, link=False):
    delta = target - address
    if delta & 3 or not -(1 << 27) <= delta < (1 << 27):
        raise ValueError(f'波形图 V2 AP 分支超出 AArch64 直接跳转范围：{address:#x} -> {target:#x}')
    opcode = 0x94000000 if link else 0x14000000
    return struct.pack('<I', opcode | ((delta >> 2) & 0x03ffffff))


def decode_aarch64_bl(address, raw_word):
    if len(raw_word) != 4:
        raise ValueError(f'波形图 V2 AP BL 指令长度非法：{address:#x}')
    word = struct.unpack('<I', raw_word)[0]
    if (word & 0xfc000000) != 0x94000000:
        raise ValueError(f'波形图 V2 AP 目标位点不是合法 AArch64 BL：{address:#x} ({raw_word.hex()})')
    imm26 = word & 0x03ffffff
    if imm26 & (1 << 25):
        imm26 -= 1 << 26
    return address + (imm26 << 2)


def thumb_branch(address, target, link=False):
    clean_target = target & ~1
    delta = clean_target - (address + 4)
    if delta & 1 or not -(1 << 24) <= delta < (1 << 24):
        raise ValueError(f'波形图 V2 CP 分支超出 Thumb-2 直接跳转范围：{address:#x} -> {target:#x}')
    sign = (delta >> 24) & 1
    i1 = (delta >> 23) & 1
    i2 = (delta >> 22) & 1
    j1 = (~i1 ^ sign) & 1
    j2 = (~i2 ^ sign) & 1
    imm10 = (delta >> 12) & 0x3ff
    imm11 = (delta >> 1) & 0x7ff
    hw1 = 0xf000 | (sign << 10) | imm10
    hw2 = (0xd000 if link else 0x9000) | (j1 << 13) | (j2 << 11) | imm11
    return struct.pack('<HH', hw1, hw2)


def _find_rela_offset(elf, target_va, expected_addend):
    rela = elf.get_section_by_name('.rela.dyn')
    if rela is None or int(rela['sh_entsize']) != 24:
        raise ValueError('波形图 V2 AP 缺少有效 .rela.dyn 节')
    raw_rela = rela.data()
    base_off = int(rela['sh_offset'])
    for off in range(0, len(raw_rela), 24):
        r_offset, r_info, r_addend = struct.unpack_from('<QQq', raw_rela, off)
        if r_offset == target_va:
            if r_info != 1027 or r_addend != expected_addend:
                raise ValueError(
                    f'波形图 V2 AP .rela.dyn 前像不符：{target_va:#x} info={r_info} addend={r_addend:#x}'
                )
            return base_off + off + 16
    raise ValueError(f'波形图 V2 AP .rela.dyn 未找到目标重定位：{target_va:#x}')


def _source_fingerprints(names):
    files = [
        Path(__file__),
        SOURCE_DIR / 'wfm2_protocol.h',
        HERE.parent / 'common' / 'r5_dcal_proto.h',
        HERE.parent / 'common' / 'r5_mlut_proto.h',
        *(SOURCE_DIR / n for n in names),
    ]
    return {
        path.relative_to(HERE.parent).as_posix(): hashlib.sha256(path.read_bytes()).hexdigest()
        for path in files
    }


def compile_ap(output, code_address, rw_address=AP_RW, *, prev_set_string=AP_TEXT_NATIVE_SET_STRING):
    compiler = _find_compiler()
    output = Path(output)
    output.mkdir(parents=True, exist_ok=True)
    objects, commands = [], []
    allowed_relocs = {275, 277, 278, 280, 282, 283, 284, 285, 286, 299}
    for name in AP_SOURCES:
        src = SOURCE_DIR / name
        obj = output / (name + '.o')
        cmd = [
            compiler,
            '--target=aarch64-none-elf',
            '-O2',
            '-std=c11',
            '-fPIC',
            '-ffreestanding',
            '-fno-builtin',
            '-fno-stack-protector',
            '-fno-unwind-tables',
            '-fno-asynchronous-unwind-tables',
            '-fno-jump-tables',
            '-mno-outline-atomics',
            '-ffunction-sections',
            '-fdata-sections',
            '-Wall',
            '-Wextra',
            '-Werror',
            '-I', str(SOURCE_DIR),
            '-I', str(HERE.parent / 'common'),
            '-c', str(src),
            '-o', str(obj),
        ]
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode:
            raise ValueError('波形图 V2 AP 编译失败：' + res.stderr.strip())
        with obj.open('rb') as stream:
            obj_elf = ELFFile(stream)
            for sec in obj_elf.iter_sections():
                if sec['sh_type'] != 'SHT_RELA':
                    continue
                syms = obj_elf.get_section(sec['sh_link'])
                for rel in sec.iter_relocations():
                    kind = int(rel['r_info_type'])
                    if kind not in allowed_relocs:
                        sym_name = syms.get_symbol(rel['r_info_sym']).name
                        raise ValueError(f'波形图 V2 AP 含非位置无关重定位：{kind} ({sym_name})')
        commands.append(cmd)
        objects.append(obj)

    bindings = {**NATIVE_AP, 'wfm2_prev_set_string': prev_set_string}
    prefix_len = code_address - AP_RX
    rxdata, rwdata, bss_bytes, all_syms, _relocs, _layout = strict_ap_link.link(
        objects, rx=AP_RX, rw=rw_address, rx_prefix=bytes(prefix_len), externals=bindings
    )
    if rwdata:
        raise ValueError('波形图 V2 AP 不允许包含已初始化可写数据节')
    if bss_bytes == 0 or bss_bytes > AP_PAGE_ALIGN:
        raise ValueError(f'波形图 V2 AP BSS 大小异常：{bss_bytes}')
    if len(rxdata) > AP_RX_LIMIT:
        raise ValueError(f'波形图 V2 AP 代码超出 16 KiB RX 段预算（0x8f20000..0x8f24000）：{len(rxdata)}')
    symbols = {k: v for k, v in all_syms.items() if k not in bindings}
    missing = [name for name in AP_REQUIRED_SYMBOLS if name not in symbols]
    if missing:
        raise ValueError('波形图 V2 AP 缺少必要导出符号：' + ', '.join(missing))
    return rxdata[prefix_len:], bss_bytes, symbols, commands


def patch_ap(current, stock, assembly):
    if hashlib.sha256(stock).hexdigest() != STOCK_AP:
        raise ValueError('波形图 V2 AP 需要精确 Sony 4.00 原厂 appFw.so')
    fingerprints = _source_fingerprints(AP_SOURCES)
    original = ELFFile(io.BytesIO(stock))
    elf = ELFFile(io.BytesIO(current))
    segments = [dict(seg.header) for seg in elf.iter_segments()]
    if (elf['e_phentsize'] != 56 or elf['e_type'] != 'ET_DYN'
            or segments[:6] != [dict(seg.header) for seg in original.iter_segments()]):
        raise ValueError('波形图 V2 AP 原厂 ELF 段头布局不匹配')
    for seg in segments:
        if (seg['p_type'] == 'PT_LOAD'
                and seg['p_vaddr'] < AP_RW + AP_PAGE_ALIGN
                and AP_RX < seg['p_vaddr'] + seg['p_memsz']):
            raise ValueError('波形图 V2 AP 段地址 0x8f20000..0x8f40000 已被占用')

    # 1. 核验全部原厂/当前前像（含链式 text_hook 与 .rela.dyn 重定位）
    if stock[AP_TEXT_HOOK_VA:AP_TEXT_HOOK_VA + 4] != bytes.fromhex(AP_TEXT_HOOK_STOCK_PREIMAGE):
        raise ValueError(f'波形图 V2 AP 原厂 text_hook 前像不符：{AP_TEXT_HOOK_VA:#x}')
    text_before = bytes(current[AP_TEXT_HOOK_VA:AP_TEXT_HOOK_VA + 4])
    prev_target = decode_aarch64_bl(AP_TEXT_HOOK_VA, text_before)
    in_exec_load = any(
        seg['p_type'] == 'PT_LOAD'
        and (seg['p_flags'] & 1)
        and seg['p_vaddr'] <= prev_target < seg['p_vaddr'] + seg['p_filesz']
        for seg in segments
    )
    if prev_target != AP_TEXT_NATIVE_SET_STRING:
        if not in_exec_load or (prev_target & 3) or not -(1 << 27) <= prev_target - AP_RX < (1 << 27):
            raise ValueError(f'波形图 V2 AP text_hook 上游目标越界或不在可执行段：{prev_target:#x}')

    for file_off, _va, label, before_hex, _after_hex in AP_MENU_PROD16_PATCHES:
        if current[file_off:file_off + 2] != bytes.fromhex(before_hex):
            raise ValueError(f'波形图 V2 AP 菜单 prod16 前像不符：{label} @ {file_off:#x}')

    for file_off, _va, label, before_hex, _after_hex in AP_MENU_STRID_PATCHES:
        if current[file_off:file_off + 4] != bytes.fromhex(before_hex):
            raise ValueError(f'波形图 V2 AP 菜单 str_id 前像不符：{label} @ {file_off:#x}')

    ds_off, _ds_va, ds_label, ds_before_hex, ds_after_hex = AP_MENU_DIRECT_SET_PATCH
    if current[ds_off:ds_off + 1] != bytes.fromhex(ds_before_hex):
        raise ValueError(f'波形图 V2 AP 菜单 direct_set 标志前像不符：{ds_label} @ {ds_off:#x}')

    val_before = struct.pack('<Q', AP_VAL_081B_STOCK_TARGET)
    if current[AP_VAL_081B_FILE_OFF:AP_VAL_081B_FILE_OFF + 8] != val_before:
        raise ValueError(f'波形图 V2 AP 校验器指针前像不符：{AP_VAL_081B_FILE_OFF:#x}')
    rela_addend_off = _find_rela_offset(elf, AP_VAL_081B_VA, AP_VAL_081B_STOCK_TARGET)
    if current[rela_addend_off:rela_addend_off + 8] != struct.pack('<q', AP_VAL_081B_STOCK_TARGET):
        raise ValueError(f'波形图 V2 AP .rela.dyn addend 字节不符：{rela_addend_off:#x}')

    val_081d_before = struct.pack('<Q', AP_VAL_081D_STOCK_TARGET)
    if current[AP_VAL_081D_FILE_OFF:AP_VAL_081D_FILE_OFF + 8] != val_081d_before:
        raise ValueError(f'波形图 V2 AP 0x081d 校验器指针前像不符：{AP_VAL_081D_FILE_OFF:#x}')
    rela_081d_addend_off = _find_rela_offset(elf, AP_VAL_081D_VA, AP_VAL_081D_STOCK_TARGET)
    if current[rela_081d_addend_off:rela_081d_addend_off + 8] != struct.pack('<q', AP_VAL_081D_STOCK_TARGET):
        raise ValueError(f'波形图 V2 AP 0x081d .rela.dyn addend 字节不符：{rela_081d_addend_off:#x}')

    group_ptr_swap_changes = []
    for file_off, va, old_ptr, new_ptr, label in AP_MENU_GROUP_PTR_SWAPS:
        if current[file_off:file_off + 8] != struct.pack('<Q', old_ptr):
            raise ValueError(f'波形图 V2 AP 菜单分组指针前像不符：{label} @ {file_off:#x}')
        g_rela_off = _find_rela_offset(elf, va, old_ptr)
        if current[g_rela_off:g_rela_off + 8] != struct.pack('<q', old_ptr):
            raise ValueError(f'波形图 V2 AP 菜单分组 .rela.dyn 前像不符：{label} @ {g_rela_off:#x}')
        group_ptr_swap_changes.append((file_off, struct.pack('<Q', old_ptr), struct.pack('<Q', new_ptr), label))
        group_ptr_swap_changes.append((g_rela_off, struct.pack('<q', old_ptr), struct.pack('<q', new_ptr), f'{label}_rela'))

    for address, _sym, _link, before_hex, label in AP_HOOKS:
        if current[address:address + 4] != bytes.fromhex(before_hex):
            raise ValueError(f'波形图 V2 AP 钩子前像不符：{label} @ {address:#x}')

    header_bytes = (len(segments) + 2) * 56
    code_offset = _align(header_bytes, 16)
    code, bss_bytes, symbols, commands = compile_ap(
        assembly, AP_RX + code_offset, AP_RW, prev_set_string=prev_target
    )

    rx_file = _align(len(current), AP_PAGE_ALIGN)
    rx_bytes = code_offset + len(code)
    rw_file = _align(rx_file + rx_bytes, AP_PAGE_ALIGN)

    segment_types = {
        'PT_LOAD': 1,
        'PT_DYNAMIC': 2,
        'PT_GNU_EH_FRAME': 0x6474e550,
        'PT_GNU_STACK': 0x6474e551,
        'PT_GNU_RELRO': 0x6474e552,
        'PT_PHDR': 6,
    }
    out_segments = []
    for seg in segments:
        copied = dict(seg)
        if copied['p_type'] == 'PT_PHDR':
            copied['p_offset'] = rx_file
            copied['p_vaddr'] = AP_RX
            copied['p_paddr'] = AP_RX
            copied['p_filesz'] = header_bytes
            copied['p_memsz'] = header_bytes
        out_segments.append(copied)
    headers = b''.join(
        struct.pack(
            '<II6Q', segment_types[seg['p_type']], seg['p_flags'],
            *(seg[k] for k in ('p_offset', 'p_vaddr', 'p_paddr',
                               'p_filesz', 'p_memsz', 'p_align')),
        )
        for seg in out_segments
    )
    headers += struct.pack('<II6Q', 1, 5, rx_file, AP_RX, AP_RX, rx_bytes, rx_bytes, AP_PAGE_ALIGN)
    headers += struct.pack('<II6Q', 1, 6, rw_file, AP_RW, AP_RW, 0, bss_bytes, AP_PAGE_ALIGN)

    candidate = bytearray(current)
    candidate.extend(bytes(rx_file - len(candidate)))
    candidate.extend(headers + bytes(code_offset - len(headers)) + code)
    candidate.extend(bytes(rw_file - len(candidate)))

    val_after = struct.pack('<Q', symbols['wfm2_val_081b'])
    changes = [
        *(
            (file_off, bytes.fromhex(before_hex), bytes.fromhex(after_hex), label)
            for file_off, _va, label, before_hex, after_hex in AP_MENU_PROD16_PATCHES
        ),
        *(
            (file_off, bytes.fromhex(before_hex), bytes.fromhex(after_hex), label)
            for file_off, _va, label, before_hex, after_hex in AP_MENU_STRID_PATCHES
        ),
        (ds_off, bytes.fromhex(ds_before_hex), bytes.fromhex(ds_after_hex), ds_label),
        (AP_VAL_081B_FILE_OFF, val_before, val_after, 'val_081b_fn'),
        (rela_addend_off, struct.pack('<q', AP_VAL_081B_STOCK_TARGET), val_after, 'val_081b_rela'),
        (AP_VAL_081D_FILE_OFF, val_081d_before, val_after, 'val_081d_fn'),
        (rela_081d_addend_off, struct.pack('<q', AP_VAL_081D_STOCK_TARGET), val_after, 'val_081d_rela'),
        *group_ptr_swap_changes,
        (AP_TEXT_HOOK_VA, text_before, aarch64_branch(AP_TEXT_HOOK_VA, symbols['wfm2_text_hook'], link=True), 'text_hook'),
        *(
            (address, bytes.fromhex(before_hex), aarch64_branch(address, symbols[name], link), label)
            for address, name, link, before_hex, label in AP_HOOKS
        ),
        (32, current[32:40], struct.pack('<Q', rx_file), 'e_phoff'),
        (56, current[56:58], struct.pack('<H', len(segments) + 2), 'e_phnum'),
    ]
    patches = []
    for offset, before, after, reason in changes:
        if len(before) != len(after) or bytes(candidate[offset:offset + len(before)]) != before:
            raise ValueError(f'波形图 V2 AP 写入前像校验失败：{reason} @ {offset:#x}')
        if any(offset < p['offset'] + len(bytes.fromhex(p['after'])) and p['offset'] < offset + len(after)
               for p in patches):
            raise ValueError(f'波形图 V2 AP 补丁区间重叠：{reason} @ {offset:#x}')
        candidate[offset:offset + len(after)] = after
        patches.append({'offset': offset, 'before': before.hex(), 'after': after.hex(), 'reason': reason})

    reverse = bytearray(candidate[:len(current)])
    for row in reversed(patches):
        at = row['offset']
        raw_before = bytes.fromhex(row['before'])
        reverse[at:at + len(raw_before)] = raw_before
    if bytes(reverse) != current:
        raise ValueError('波形图 V2 AP 反向补丁审计不匹配')

    patched_elf = ELFFile(io.BytesIO(candidate))
    loads = [seg for seg in patched_elf.iter_segments() if seg['p_type'] == 'PT_LOAD']
    for seg in loads:
        if (seg['p_filesz'] > seg['p_memsz']
                or seg['p_offset'] % AP_PAGE_ALIGN != seg['p_vaddr'] % AP_PAGE_ALIGN
                or (seg['p_flags'] & 3) == 3):
            raise ValueError('波形图 V2 AP 生成了非法 PT_LOAD 段属性或对齐')
    for left, right in zip(loads, loads[1:]):
        if _align(left['p_vaddr'] + left['p_memsz'], AP_PAGE_ALIGN) > right['p_vaddr']:
            raise ValueError('波形图 V2 AP PT_LOAD 虚拟地址重叠')
    for sec_name in ('.dynsym', '.dynstr', '.init_array', '.fini_array'):
        old_sec = elf.get_section_by_name(sec_name)
        new_sec = patched_elf.get_section_by_name(sec_name)
        if (old_sec is None) != (new_sec is None) or (
                old_sec is not None and (old_sec.header != new_sec.header or old_sec.data() != new_sec.data())):
            raise ValueError(f'波形图 V2 AP 意外改动了动态节：{sec_name}')
    if _source_fingerprints(AP_SOURCES) != fingerprints:
        raise ValueError('波形图 V2 AP 构建期间源码发生变更')

    return bytes(candidate), {
        'operation': 'waveform_display_v2_ap',
        'implementation_status': 'OFFLINE_VERIFIED_DEVICE_UNTESTED',
        'camera_io': False,
        'source_sha256': hashlib.sha256(current).hexdigest(),
        'target_sha256': hashlib.sha256(candidate).hexdigest(),
        'rx_va': AP_RX,
        'rx_file': rx_file,
        'rx_bytes': rx_bytes,
        'code_va': AP_RX + code_offset,
        'code_bytes': len(code),
        'rw_va': AP_RW,
        'rw_file': rw_file,
        'bss_bytes': bss_bytes,
        'prev_set_string_va': prev_target,
        'val_081b_rela_offset': rela_addend_off,
        'symbols': symbols,
        'bindings': {**NATIVE_AP, 'wfm2_prev_set_string': prev_target},
        'source_fingerprints': fingerprints,
        'patches': patches,
        'commands': commands,
        'reverse_exact': True,
    }


def _thumb_bl_blx(address, target, *, is_call):
    to_thumb = (target & 1) != 0
    if not is_call and not to_thumb:
        raise ValueError(f'Thumb 尾跳不允许直接跳向 ARM 目标：{address:#x} -> {target:#x}')
    if is_call and not to_thumb:
        delta = target - ((address + 4) & ~3)
        if delta & 3 or not -(1 << 24) <= delta < (1 << 24):
            raise ValueError(f'Thumb BLX 超出范围：{address:#x} -> {target:#x}')
        sign = (delta >> 24) & 1
        i1 = (delta >> 23) & 1
        i2 = (delta >> 22) & 1
        j1 = (~i1 ^ sign) & 1
        j2 = (~i2 ^ sign) & 1
        imm10h = (delta >> 12) & 0x3ff
        imm10l = (delta >> 2) & 0x3ff
        hw1 = 0xf000 | (sign << 10) | imm10h
        hw2 = 0xc000 | (j1 << 13) | (j2 << 11) | (imm10l << 1)
        return struct.pack('<HH', hw1, hw2)
    return thumb_branch(address, target, link=is_call)


def _arm_branch(address, target, *, link):
    if target & 3:
        raise ValueError(f'ARM 分支目标未 4 字节对齐：{address:#x} -> {target:#x}')
    delta = target - (address + 8)
    if not -(1 << 25) <= delta < (1 << 25):
        raise ValueError(f'ARM 分支超出范围：{address:#x} -> {target:#x}')
    opcode = 0xeb000000 if link else 0xea000000
    return struct.pack('<I', opcode | ((delta >> 2) & 0x00ffffff))


def _patch_thumb_movw_movt(data, off, value, *, is_movt):
    hw1, hw2 = struct.unpack_from('<HH', data, off)
    imm16 = (value >> 16) & 0xffff if is_movt else value & 0xffff
    imm4 = (imm16 >> 12) & 0xf
    i = (imm16 >> 11) & 1
    imm3 = (imm16 >> 8) & 0x7
    imm8 = imm16 & 0xff
    hw1 = (hw1 & 0xfbf0) | (i << 10) | imm4
    hw2 = (hw2 & 0x8f00) | (imm3 << 12) | imm8
    struct.pack_into('<HH', data, off, hw1, hw2)


def compile_cp(output, code_address=CP_RX_START, *, sources=CP_SOURCES, bindings=NATIVE_CP):
    compiler = _find_compiler()
    output = Path(output)
    output.mkdir(parents=True, exist_ok=True)
    objects, commands = [], []
    for name in sources:
        src = SOURCE_DIR / name
        obj = output / (name + '.o')
        cmd = [
            compiler,
            '--target=armv7a-none-eabi',
            '-march=armv7-a',
            '-mhwdiv=thumb,arm',
            '-mthumb',
            '-mfloat-abi=soft',
            '-Oz',
            '-mllvm', '-enable-machine-outliner=always', '-mllvm', '-machine-outliner-reruns=2',
            '-std=c11',
            '-ffreestanding',
            '-fno-builtin',
            '-fno-stack-protector',
            '-fno-unwind-tables',
            '-fno-asynchronous-unwind-tables',
            '-fno-jump-tables',
            '-fno-function-sections',  # Compact CP text without per-function padding.
            '-fdata-sections',
            '-Wall',
            '-Wextra',
            '-Werror',
            '-I', str(SOURCE_DIR),
            '-I', str(HERE.parent / 'common'),
            '-c', str(src),
            '-o', str(obj),
        ]
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode:
            raise ValueError('波形图 V2 CP 编译失败：' + res.stderr.strip())
        commands.append(cmd)
        objects.append(obj)

    code = bytearray()
    bss_off = 0
    symbols = {}
    globals_ = dict(bindings)
    locals_list = []
    pending = []
    for obj in objects:
        with obj.open('rb') as stream:
            elf = ELFFile(stream)
            symtab = elf.get_section_by_name('.symtab')
            sec_va = {}
            sec_off = {}
            for ix, sec in enumerate(elf.iter_sections()):
                flags = int(sec['sh_flags'])
                size = int(sec['sh_size'])
                if not (flags & 2) or size == 0 or sec.name.startswith('.ARM.exidx'):
                    continue
                align = max(4 if (flags & 4) else 1, int(sec['sh_addralign']))
                if sec['sh_type'] == 'SHT_NOBITS':
                    bss_off = _align(bss_off, align)
                    va = CP_RW + bss_off
                    bss_off += size
                    if CP_RW + bss_off > CP_RW_LIMIT:
                        raise ValueError('波形图 V2 CP 状态超出私有 RW 页')
                    sec_va[ix] = va
                elif sec['sh_type'] == 'SHT_PROGBITS' and not (flags & 1):
                    pad = (-(code_address + len(code))) % align
                    code.extend(bytes(pad))
                    sec_off[ix] = len(code)
                    sec_va[ix] = code_address + len(code)
                    code.extend(sec.data())
                else:
                    raise ValueError(f'波形图 V2 CP 代码槽不允许包含可写数据节：{sec.name}')
            local_syms = {}
            for ix, sym in enumerate(symtab.iter_symbols()):
                shndx = sym['st_shndx']
                if shndx in sec_va:
                    val = sec_va[shndx] + int(sym['st_value'])
                    local_syms[ix] = val
                    if sym['st_info']['bind'] == 'STB_GLOBAL' and sym.name:
                        if sym.name in symbols:
                            raise ValueError(f'波形图 V2 CP 重复全局符号：{sym.name}')
                        symbols[sym.name] = val
                        globals_[sym.name] = val
                elif shndx == 'SHN_COMMON' and sym.name:
                    align = max(1, int(sym['st_value']))
                    bss_off = _align(bss_off, align)
                    val = CP_RW + bss_off
                    bss_off += int(sym['st_size'])
                    if CP_RW + bss_off > CP_RW_LIMIT:
                        raise ValueError('波形图 V2 CP COMMON 状态超出私有 RW 页')
                    local_syms[ix] = val
                    symbols[sym.name] = val
                    globals_[sym.name] = val
            for sec in elf.iter_sections():
                if sec['sh_type'] != 'SHT_REL' or sec['sh_info'] not in sec_off:
                    continue
                base_off = sec_off[sec['sh_info']]
                for rel in sec.iter_relocations():
                    sym = symtab.get_symbol(rel['r_info_sym'])
                    pending.append((len(locals_list), rel['r_info_sym'], sym.name, int(rel['r_info_type']), base_off + int(rel['r_offset'])))
            locals_list.append(local_syms)

    if len(code) == 0:
        raise ValueError('波形图 V2 CP 未生成可执行代码')
    if len(code) > CP_PAYLOAD_BYTES:
        raise ValueError(f'波形图 V2 CP 代码超出 {CP_PAYLOAD_BYTES} B 预算：{code_address + len(code):#x} ({len(code)} B)')

    for oi, si, name, kind, off in pending:
        target = locals_list[oi].get(si, globals_.get(name))
        if target is None:
            raise ValueError(f'波形图 V2 CP 存在未解析符号：{name}')
        at = code_address + off
        if kind == 2:
            addend = struct.unpack_from('<I', code, off)[0]
            struct.pack_into('<I', code, off, (target + addend) & 0xffffffff)
        elif kind == 10:
            code[off:off + 4] = _thumb_bl_blx(at, target, is_call=True)
        elif kind == 30:
            code[off:off + 4] = _thumb_bl_blx(at, target, is_call=False)
        elif kind in (28, 29):
            code[off:off + 4] = _arm_branch(at, target, link=(kind == 28))
        elif kind == 47:
            _patch_thumb_movw_movt(code, off, target, is_movt=False)
        elif kind == 48:
            _patch_thumb_movw_movt(code, off, target, is_movt=True)
        elif kind == 40:
            continue
        else:
            raise ValueError(f'波形图 V2 CP 不支持的重定位类型：{kind} ({name})')
    return bytes(code), symbols, commands


def patch_cp(current, stock, assembly, *, aspect_desc=None, veneers=None):
    if hashlib.sha256(stock).hexdigest() != STOCK_CP or len(current) != len(stock):
        raise ValueError('波形图 V2 CP 需要精确 Sony 4.00 原厂 cpapp-b.bin 及等长当前组件')
    if not veneers or len(veneers) != len(CP_HOOKS):
        raise ValueError(f'波形图 V2 CP 需要 {len(CP_HOOKS)} 个常驻区长跳转跳板地址')
    fingerprints = _source_fingerprints(CP_FILES)
    for start, end, label in (
            (CP_SOURCE, CP_SOURCE + CP_PAYLOAD_BYTES, '文件载荷'),
            (CP_EARLY_LOADER_FILE_VA, CP_EARLY_LOADER_FILE_VA + CP_EARLY_LOADER_MAX, 'ASPECT 尾部早期加载器空隙'),
            (CP_EARLY_STACK_LO, CP_EARLY_STACK_HI, 'CP 早期启动栈保护区'),
            (CP_ASPECT_DESC_VA, CP_ASPECT_DESC_VA + 8, '裁切状态只读描述符槽'),
            (CP_LENSWB_VENEER_VA, CP_LENSWB_VENEER_VA + 8, '镜头白平衡跳板槽'),
            (0x00bef168, 0x00bef200, '屏幕校色/MLUT 跳板槽 A'),
            (0x00bef208, 0x00bef218, 'MLUT VFX 跳板槽 B'),
            (0x00befdc0, 0x00befe38, 'MLUT VPH/VDF/Open/HQ 跳板槽 C')):
        if current[start - CP_BASE:end - CP_BASE] != bytes(end - start):
            raise ValueError(f'波形图 V2 CP {label}已被占用：{start:#x}..{end:#x}')

    for address, _sym, _link, before in CP_HOOKS:
        off = address - CP_BASE
        if current[off:off + 4] != bytes.fromhex(before):
            raise ValueError(f'波形图 V2 CP 钩子前像不符：{address:#x}')
    if current[CP_LENSWB_HOOK_VA - CP_BASE:CP_LENSWB_HOOK_VA - CP_BASE + 4] != bytes.fromhex(CP_LENSWB_HOOK_PREIMAGE):
        raise ValueError(f'镜头白平衡 CP 钩子前像不符：{CP_LENSWB_HOOK_VA:#x}')
    for dcal_va, _veneer_va, _sym, before in CP_DCAL_HOOKS:
        if current[dcal_va - CP_BASE:dcal_va - CP_BASE + 4] != bytes.fromhex(before):
            raise ValueError(f'屏幕校色 CP 钩子前像不符：{dcal_va:#x}')

    code, symbols, commands = compile_cp(assembly, CP_RX_START)
    payload = code + bytes(CP_PAYLOAD_BYTES - len(code))
    fnv = 2166136261
    for byte in payload:
        fnv = ((fnv ^ byte) * 16777619) & 0xffffffff
    loader, _, loader_commands = compile_cp(
        Path(assembly) / 'loader', CP_EARLY_LOADER_VA, sources=('wfm2_cp_late_loader.S',), bindings={
            'wfm2_native_map': 0x00108768,
            'wfm2_native_icache_sync': 0x001081c4,
            'wfm2_rx': CP_RX_START,
            'wfm2_source': CP_SOURCE,
            'wfm2_source_nor': 0xd0200000 + CP_SOURCE - CP_BASE,
            'wfm2_payload_fnv': fnv,
        }
    )
    if len(loader) > CP_EARLY_LOADER_MAX:
        raise ValueError(f'波形图 V2 CP 早期加载器超限：{len(loader)} > {CP_EARLY_LOADER_MAX}')
    commands += loader_commands
    candidate = bytearray(current)
    patches = []

    def put(address, before, after):
        at = address - CP_BASE
        if len(before) != len(after) or bytes(candidate[at:at + len(before)]) != before:
            raise ValueError(f'波形图 V2 CP 写入前像不符：{address:#x}')
        candidate[at:at + len(after)] = after
        patches.append(dict(offset=at, va=address, before=before.hex(), after=after.hex()))

    def arm_bl(src, dst):
        delta = dst - src - 8
        assert delta % 4 == 0 and -(1 << 25) <= delta < (1 << 25)
        return struct.pack('<I', 0xeb000000 | ((delta >> 2) & 0x00ffffff))

    def arm_mov16(reg, imm16, top=False):
        return struct.pack('<I', (0xe3400000 if top else 0xe3000000) | ((imm16 >> 12) << 16) | (reg << 12) | (imm16 & 0xfff))

    wfm2_call_before = struct.pack('<4I', 0xe320f000, 0xe320f000, 0xe320f000, 0xe320f000)
    wfm2_call_after = (
        arm_bl(CP_WFM2_SLOT_VA, 0x001081c4)
        + arm_mov16(12, CP_EARLY_LOADER_VA & 0xffff, False)
        + arm_mov16(12, CP_EARLY_LOADER_VA >> 16, True)
        + struct.pack('<I', 0xe12fff3c)  # blx ip
    )

    put(CP_SOURCE, bytes(CP_PAYLOAD_BYTES), payload)
    put(CP_EARLY_LOADER_FILE_VA, bytes(len(loader)), loader)
    put(CP_WFM2_SLOT_VA, wfm2_call_before, wfm2_call_after)
    if aspect_desc is not None:
        desc_magic, desc_base = aspect_desc
        put(CP_ASPECT_DESC_VA, bytes(8), struct.pack('<II', desc_magic, desc_base))

    for (address, name, link, before), veneer_va in zip(CP_HOOKS, veneers):
        clean_veneer = veneer_va & ~1
        target_thumb = symbols[name] | 1
        # Fill veneer's .word 0 target slot (clean_veneer + 4)
        put(clean_veneer + 4, bytes(4), struct.pack('<I', target_thumb))
        # Branch from native hook site to veneer in 0x01195080..0x01197000
        put(address, bytes.fromhex(before), thumb_branch(address, clean_veneer | 1, link))
    # 4.79 Lens WB transmittance hook at 0x00a569bc via 8B veneer at 0x00bef200
    lenswb_target = symbols['wfm2_cp_lenswb_hook'] | 1
    put(CP_LENSWB_VENEER_VA, bytes(8), bytes.fromhex('dff800f0') + struct.pack('<I', lenswb_target))
    put(CP_LENSWB_HOOK_VA, bytes.fromhex(CP_LENSWB_HOOK_PREIMAGE),
        thumb_branch(CP_LENSWB_HOOK_VA, CP_LENSWB_VENEER_VA | 1, link=False))
    # DCL3 LCD Display Calibration VPH P1 hooks via 12x 8B veneers at 0x00bef198..0x00bef1f8
    # Two capture Close calls share the same target and Thumb veneer.
    dcal_veneers = {}
    for dcal_va, veneer_va, sym_name, before in CP_DCAL_HOOKS:
        target_thumb = symbols[sym_name] | 1
        if veneer_va not in dcal_veneers:
            put(veneer_va, bytes(8), bytes.fromhex('dff800f0') + struct.pack('<I', target_thumb))
            dcal_veneers[veneer_va] = target_thumb
        elif dcal_veneers[veneer_va] != target_thumb:
            raise ValueError(f'CP 跳板目标冲突 {veneer_va:#x}')
        put(dcal_va, bytes.fromhex(before), thumb_branch(dcal_va, veneer_va | 1, link=True))

    reverse = bytearray(candidate)
    for row in reversed(patches):
        at = row['offset']
        raw_before = bytes.fromhex(row['before'])
        reverse[at:at + len(raw_before)] = raw_before
    if bytes(reverse) != current:
        raise ValueError('波形图 V2 CP 反向补丁审计不匹配')
    if candidate[CP_EARLY_STACK_LO - CP_BASE:CP_EARLY_STACK_HI - CP_BASE] != bytes(CP_EARLY_STACK_HI - CP_EARLY_STACK_LO):
        raise ValueError('波形图 V2 CP 污染了早期启动栈区间 [0x109d5c, 0x109f28)')
    if symbols.get('g_wfm2_cp_state') != CP_RW:
        raise ValueError('波形图 V2 CP 状态结构地址与 RW 页首不符')
    if _source_fingerprints(CP_FILES) != fingerprints:
        raise ValueError('波形图 V2 CP 构建期间源码发生变更')

    return bytes(candidate), {
        'operation': 'waveform_display_v2_cp_477',
        'implementation_status': 'OFFLINE_VERIFIED_DEVICE_UNTESTED',
        'camera_io': False,
        'source_sha256': hashlib.sha256(current).hexdigest(),
        'target_sha256': hashlib.sha256(candidate).hexdigest(),
        'rx_va': CP_RX_START,
        'rx_limit': CP_RX_LIMIT,
        'code_bytes': len(code),
        'rw_va': CP_RW,
        'rw_limit': CP_RW_LIMIT,
        'aspect_desc_va': CP_ASPECT_DESC_VA,
        'aspect_desc_magic': aspect_desc[0] if aspect_desc is not None else CP_ASPECT_DESC_MAGIC,
        'aspect_desc_base': aspect_desc[1] if aspect_desc is not None else 0,
        'loader_va': CP_EARLY_LOADER_VA,
        'loader_bytes': len(loader),
        'veneers': [hex(v) for v in veneers],
        'payload_source_va': CP_SOURCE,
        'payload_bytes': len(payload),
        'payload_sha256': hashlib.sha256(payload).hexdigest(),
        'page_table_root': 0x1aa4000,
        'symbols': symbols,
        'bindings': NATIVE_CP,
        'source_fingerprints': fingerprints,
        'patches': patches,
        'commands': commands,
        'reverse_exact': True,
    }
