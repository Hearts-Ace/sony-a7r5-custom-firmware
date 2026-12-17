/* Always-resident code in the original 4.36 private RX mapping.
 * 4.77 layout: SOUND stays at 0x01a3a000 (4 KiB), aspect_code moved to 0x01aa3000.
 * Zero means both coarse PTEs and every immutable sound/aspect byte match.
 * Nonzero means no sound-page instruction may execute. Leaf uses caller-saved regs only. */
.syntax unified
.arch armv7-a
.thumb
#ifndef R5SS_ASPECT_BYTES
#define R5SS_ASPECT_BYTES 2152
#endif
.section .text.r5ss_cp_sound_page_error,"ax",%progbits
.global r5ss_cp_sound_page_error
.thumb_func
r5ss_cp_sound_page_error:
 mrc p15,0,r0,c2,c0,0
 bfc r0,#0,#14
 ldr r0,[r0,#0x68]
 and r1,r0,#3
 cmp r1,#1
 bne .Lbad
 bfc r0,#0,#10
 ldr r2,[r0,#0xe8]
 ldr r1,=0x1a3a63e
 cmp r2,r1
 bne .Lbad
 ldr r2,[r0,#0x28c]
 ldr r1,=0x1aa363e
 cmp r2,r1
 bne .Lbad
 mov r0,#-1
 ldr r3,=0xedb88320
 ldr r12,=0x1a3a000
 movw r1,#4096
.Lbyte:
 ldrb r2,[r12],#1
 eors r0,r2
 movs r2,#8
.Lbit:
 lsrs r0,r0,#1
 it cs
 eorcs r0,r3
 subs r2,#1
 bne .Lbit
 subs r1,#1
 bne .Lbyte
 ldr r2,=0x1a3b000
 cmp r12,r2
 bne .Ldone
 ldr r12,=0x1aa3000
 movw r1,#R5SS_ASPECT_BYTES
 b .Lbyte
.Ldone:
 ldr r1,=r5ss_guard_expected_crc_inverse
 subs r0,r0,r1
 bx lr
.Lbad:
 movs r0,#1
 bx lr
 .ltorg
