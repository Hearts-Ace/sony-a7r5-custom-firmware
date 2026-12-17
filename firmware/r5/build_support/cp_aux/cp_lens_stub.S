/* A-mount LA-EA5 AF stub (44 bytes, relocated from 0xbef780 into 4.77 CP resident RX).
 * Original caller sites (0x3f4db0, 0x3f3fec, 0x3f47b6, 0xa64db4, 0xa64f48) BL here. */
.syntax unified
.arch armv7-a
.thumb
.section .text.cp_lens_af_stub,"ax",%progbits
.balign 4
.global cp_lens_af_stub
.thumb_func
cp_lens_af_stub:
    push    {r1, r2}
    mrs     r2, apsr
    movw    r0, #0xe5b1
    movt    r0, #0x19c
    ldrb    r0, [r0]
    cmp     r0, #1
    bne     1f
    movw    r1, #0xe357
    movt    r1, #0x119
    ldrb    r1, [r1]
    cmp     r1, #0
    it      eq
    moveq   r0, #0
1:
    msr     APSR_nzcvq, r2
    pop     {r1, r2}
    bx      lr
