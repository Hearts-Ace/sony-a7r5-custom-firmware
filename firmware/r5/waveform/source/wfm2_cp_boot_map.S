/* 后续 BOOT 重映射保留尾部两页；空闲链仍按完整原厂范围退役。 */
.syntax unified
.arch armv7-a
.arm
.section .text.wfm2_cp_boot_map,"ax",%progbits
.balign 4
.global wfm2_cp_boot_map
.type wfm2_cp_boot_map,%function
wfm2_cp_boot_map:
    movw ip, #0x8000
    movt ip, #0x10
    cmp r1, ip
    bne 1f
    mov ip, #0x20000
    cmp r2, ip
    bne 1f
    movw r2, #0xe000
    movt r2, #1
1:
    b wfm2_native_boot_map
.size wfm2_cp_boot_map, .-wfm2_cp_boot_map
