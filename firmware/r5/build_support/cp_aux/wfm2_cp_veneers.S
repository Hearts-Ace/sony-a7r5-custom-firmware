/* Five 8-byte Thumb-2 long-branch veneers in 0x01195080..0x01197000 for waveform V2
 * hooks placed at 0x01af9000 (above stack top 0x01af8000 with a 4 KiB guard page).
 * Each veneer is: ldr.w pc, [pc, #0]; .word target (filled by waveform/patch.py). */
.syntax unified
.arch armv7-a
.thumb
.section .text.wfm2_cp_veneers,"ax",%progbits
.balign 4
.global wfm2_cp_veneer_0
.global wfm2_cp_veneer_1
.global wfm2_cp_veneer_2
.global wfm2_cp_veneer_3
.global wfm2_cp_veneer_4
.thumb_func
wfm2_cp_veneer_0:
    ldr.w   pc, [pc, #0]
    .word   0
.thumb_func
wfm2_cp_veneer_1:
    ldr.w   pc, [pc, #0]
    .word   0
.thumb_func
wfm2_cp_veneer_2:
    ldr.w   pc, [pc, #0]
    .word   0
.thumb_func
wfm2_cp_veneer_3:
    ldr.w   pc, [pc, #0]
    .word   0
.thumb_func
wfm2_cp_veneer_4:
    ldr.w   pc, [pc, #0]
    .word   0
