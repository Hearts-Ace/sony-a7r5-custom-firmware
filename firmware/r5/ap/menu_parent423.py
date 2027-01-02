"""Insert native menu peers and relocate the PLT RELA table without growth.

No original evidence is edited. The caller passes its new AP image, after
adding the module PT_LOAD. Every original parent record and PLT relocation is
preserved; the strict reverse patch list restores the original prefix.
"""
import hashlib
import io
import struct
from elftools.elf.elffile import ELFFile
from sound_menu_parent437 import patch_sound_group

GROUP = 0x5053628
DCAL_GROUP = 0x505f148
MENU_ID = 0x635
LENSWB_MENU_ID = 0x638
DCAL_MENU_ID = 0x639
VMLUT_MENU_ID = 0x63a
DESCRIPTOR = 'r5_filter_menu_descriptor'
LENSWB_DESCRIPTOR = 'r5_lenswb_menu_descriptor'
DCAL_DESCRIPTOR = 'r5_dcal_menu_descriptor'
VMLUT_DESCRIPTOR = 'r5_mlut_video_menu_descriptor'


def patch_menu_parent(image, rx_file, runtime_code, module_audit, rx_capacity=65536):
    image = bytearray(image)
    elf = ELFFile(io.BytesIO(image))
    rx = module_audit['rx']
    descriptor = module_audit['symbols'][DESCRIPTOR]
    lenswb_descriptor = module_audit['symbols'][LENSWB_DESCRIPTOR]
    dcal_descriptor = module_audit['symbols'][DCAL_DESCRIPTOR]
    vmlut_descriptor = module_audit['symbols'][VMLUT_DESCRIPTOR]
    sound_descriptor = module_audit['symbols']['r5sound_menu_descriptor']
    volume_descriptor = module_audit['symbols']['r5sound_volume_descriptor']
    rela = elf.get_section_by_name('.rela.dyn')
    plt = elf.get_section_by_name('.rela.plt')
    assert rela['sh_entsize'] == plt['sh_entsize'] == 24
    assert rela['sh_offset']+rela['sh_size'] == plt['sh_offset']
    old_plt = plt.data()
    old_relas = list(struct.iter_unpack('<QQq', rela.data()))
    assert len({a for a, _, _ in old_relas}) == len(old_relas)
    assert not any(a in (GROUP+0x40, GROUP+0x48) for a, _, _ in old_relas if a != GROUP+0x48)
    code_at = (len(runtime_code)+7) & ~7
    appended = bytes(code_at-len(runtime_code))+old_plt
    new_rx_size = len(runtime_code)+len(appended)
    assert new_rx_size <= rx_capacity, 'Menu/RELA copy exceeds reserved RX span'
    plt_va, plt_file = rx+code_at, rx_file+code_at
    assert plt_file+len(old_plt) <= len(image), 'Caller must reserve RX alignment file space'
    changes = []
    def patch(at, after):
        before = bytes(image[at:at+len(after)])
        if before == after: return
        assert len(before) == len(after)
        image[at:at+len(after)] = after
        changes.append(dict(offset=at, before=before.hex(), after=after.hex()))
    def file_at(va):
        for segment in elf.iter_segments():
            if segment['p_type'] == 'PT_LOAD' and segment['p_vaddr'] <= va < segment['p_vaddr']+segment['p_filesz']:
                return segment['p_offset']+va-segment['p_vaddr']
        raise ValueError(hex(va))
    group_file = file_at(GROUP)
    assert struct.unpack_from('<I', image, group_file+8)[0] == 7
    parent = bytes(image[group_file:group_file+0x2e0])
    old_records = [parent[16+i*24:16+(i+1)*24] for i in range(7)]
    assert [struct.unpack_from('<Q', r)[0] for r in old_records] == [0x1f1,0x1f2,0x1f3,0x1f4,0x1f5,0x1f6,0x1f9]
    assert parent[16+7*24:16+9*24] == bytes(48)
    new_records = old_records[:2]+[
        struct.pack('<3Q', MENU_ID, descriptor, 0),
        struct.pack('<3Q', VMLUT_MENU_ID, vmlut_descriptor, 0),
    ]+old_records[2:]
    patch(group_file+8, struct.pack('<I',9))
    patch(group_file+16, b''.join(new_records))
    moved = []
    move_lo, move_hi = GROUP+16+2*24, GROUP+16+7*24
    for i, (address, info, addend) in enumerate(old_relas):
        if move_lo <= address < move_hi:
            assert info == 1027
            patch(rela['sh_offset']+i*24, struct.pack('<QQq', address+48, info, addend))
            moved.append(dict(before=hex(address), after=hex(address+48), addend=hex(addend)))
    assert len(moved) == 5
    # Insert 0x638 (副厂矫正) into 镜头补偿 submenu (0x0585ad88) right below 失真补偿 (0xba),
    # shifting 呼吸补偿 (0xbb, desc 0x05882c48) from index 3 to index 4.
    lens_comp = 0x0585ad88
    lens_comp_file = file_at(lens_comp)
    assert struct.unpack_from('<I', image, lens_comp_file+0x64)[0] == 4
    lc_children = [bytes(image[lens_comp_file+0x70+i*16:lens_comp_file+0x70+(i+1)*16]) for i in range(4)]
    assert [struct.unpack_from('<Q', r)[0] for r in lc_children] == [0xb8, 0xb9, 0xba, 0xbb]
    assert bytes(image[lens_comp_file+0x70+4*16:lens_comp_file+0x70+5*16]) == bytes(16)
    patch(lens_comp_file+0x64, struct.pack('<I', 5))
    patch(lens_comp_file+0x70+3*16, struct.pack('<2Q', LENSWB_MENU_ID, lenswb_descriptor) + lc_children[3])
    lc_moved = 0
    for i, (address, info, addend) in enumerate(old_relas):
        if address == lens_comp + 0x70 + 3*16 + 8:
            assert info == 1027 and addend == 0x05882c48
            patch(rela['sh_offset']+i*24, struct.pack('<QQq', address+16, info, addend))
            lc_moved += 1
    assert lc_moved == 1
    # Append 0x639 (屏幕校色) to Group 0x38 (设置 -> 取景器/显示屏, 0x0505f148) at index 13.
    dcal_group_file = file_at(DCAL_GROUP)
    assert struct.unpack_from('<I', image, dcal_group_file+8)[0] == 13
    assert bytes(image[dcal_group_file+16+13*24:dcal_group_file+16+14*24]) == bytes(24)
    patch(dcal_group_file+8, struct.pack('<I', 14))
    patch(dcal_group_file+16+13*24, struct.pack('<3Q', DCAL_MENU_ID, dcal_descriptor, 0))
    image, sound_changes, sound_relas = patch_sound_group(image, sound_descriptor, volume_descriptor)
    changes.extend(sound_changes)
    new_target = GROUP+16+2*24+8
    vmlut_target = GROUP+16+3*24+8
    lenswb_target = lens_comp+0x70+3*16+8
    dcal_target = DCAL_GROUP+16+13*24+8
    assert new_target == 0x5053670 and vmlut_target == 0x5053688 and lenswb_target == 0x0585ae30 and dcal_target == 0x0505f298
    # Formal4.36 already moves every PLT entry intact to the new RX tail.
    # Six dyn records now consume 144 bytes. No loader table covers later bytes.
    patch(plt_file, old_plt)
    patch(plt['sh_offset'],
          struct.pack('<QQq', new_target, 1027, descriptor) +
          struct.pack('<QQq', vmlut_target, 1027, vmlut_descriptor) +
          struct.pack('<QQq', lenswb_target, 1027, lenswb_descriptor) +
          struct.pack('<QQq', dcal_target, 1027, dcal_descriptor) +
          b''.join(struct.pack('<QQq',*r)for r in sound_relas))
    dynamic = elf.get_section_by_name('.dynamic')
    dynamic_changed = []
    for i, (tag, value) in enumerate(struct.iter_unpack('<qQ', dynamic.data())):
        after = rela['sh_size']+144 if tag == 8 else plt_va if tag == 23 else None
        if after is not None:
            patch(dynamic['sh_offset']+i*16+8, struct.pack('<Q',after))
            dynamic_changed.append(dict(tag=tag,before=hex(value),after=hex(after)))
    assert {r['tag'] for r in dynamic_changed} == {8,23}
    shoff, shentsize = elf['e_shoff'], elf['e_shentsize']
    for i, section in enumerate(elf.iter_sections()):
        if section.name == '.rela.dyn': patch(shoff+i*shentsize+32,struct.pack('<Q',rela['sh_size']+144))
        if section.name == '.rela.plt':
            patch(shoff+i*shentsize+16,struct.pack('<2Q',plt_va,plt_file))
    phoff, phentsize = elf['e_phoff'], elf['e_phentsize']
    for i, segment in enumerate(elf.iter_segments()):
        if segment['p_type']=='PT_LOAD' and segment['p_vaddr']==rx:
            assert segment['p_offset']==rx_file and segment['p_flags']==5
            patch(phoff+i*phentsize+32, struct.pack('<2Q',new_rx_size,new_rx_size))
            break
    else: raise AssertionError('No new RX segment')
    final = ELFFile(io.BytesIO(image))
    new_relas = list(struct.iter_unpack('<QQq', final.get_section_by_name('.rela.dyn').data()))
    assert len(new_relas)==len(old_relas)+6
    assert final.get_section_by_name('.rela.plt').data()==old_plt
    assert len({a for a,_,_ in new_relas})==len(new_relas)
    report = dict(passed=True, menu_id=hex(MENU_ID), vmlut_menu_id=hex(VMLUT_MENU_ID), lenswb_menu_id=hex(LENSWB_MENU_ID), dcal_menu_id=hex(DCAL_MENU_ID), group=hex(GROUP),
        descriptor_symbol=DESCRIPTOR, descriptor=hex(descriptor),
        vmlut_descriptor=hex(vmlut_descriptor), vmlut_relative_target=hex(vmlut_target),
        lenswb_descriptor=hex(lenswb_descriptor), lenswb_relative_target=hex(lenswb_target),
        dcal_descriptor=hex(dcal_descriptor), dcal_relative_target=hex(dcal_target),
        count_before=7,count_after=9,new_index=2,moved_relocations=moved,
        new_relative_target=hex(new_target),new_relative_addend=hex(descriptor),
        added_relative_entries=6,sound_menu=dict(menu_id='0x636',group='0x505fcc8',count_before=8,count_after=10,
            descriptor=hex(sound_descriptor),relative_target=hex(sound_relas[0][0]),original_eight_records_exact=True,
            volume_menu_id='0x637',volume_descriptor=hex(volume_descriptor),volume_relative_target=hex(sound_relas[1][0]),
            native_volume_GL_fields_changed=0,native_825_On_Off_unchanged=True,native_827_record_and_RELA_unchanged=True,
            independent_volume_steps=10,independent_volume_default=5),
        plt_bytes=len(old_plt),plt_sha256=hashlib.sha256(old_plt).hexdigest(),
        plt_old_va=hex(plt['sh_addr']),plt_va=hex(plt_va),plt_file=plt_file,
        original_relative_fast_count_unchanged=True,dynamic_changes=dynamic_changed,
        runtime_source_bytes=len(runtime_code),final_rx_bytes=new_rx_size,
        all_old_parent_entries_in_order=True,all_PLT_relocations_exact=True,
        original_prefix_reverse_via_changes=True)
    return image, changes, report
