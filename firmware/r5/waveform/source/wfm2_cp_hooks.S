.syntax unified
.thumb
.arch armv7-a

/* 1. OPD frame publish hook at 0x002ee810 (BL, replaces: strb.w r4, [r5, #0x7e0] = 85f8e047) */
.section .text.wfm2_cp_opd_publish_hook, "ax", %progbits
.balign 4
.global wfm2_cp_opd_publish_hook
.thumb_func
wfm2_cp_opd_publish_hook:
    strb.w  r4, [r5, #0x7e0]
    push    {r4, lr}
    mov     r0, r5
    bl      wfm2_cp_on_opd_publish
    pop     {r4, pc}

/* 2. VFXMIX0 VSYNC progressive arm hook at 0x00b8705a (B.W, replaces: orr.w r4, r5, r1 = 45ea0104) */
.section .text.wfm2_cp_vsync_arm_hook, "ax", %progbits
.balign 4
.global wfm2_cp_vsync_arm_hook
.thumb_func
wfm2_cp_vsync_arm_hook:
    orr.w   r0, r5, r1
    push    {r1, lr}
    bl      wfm2_cp_override_vsync_arm
    pop     {r1, lr}
    mov     r4, r0
    ldr     pc, =cp_native_vsync_arm_cont
    .ltorg

/* 3. VDF histogram divider clamp hook at 0x006a47ec (BL, replaces: ldrb.w r0, [sb, #0x1cd] = 99f8cd01) */
.section .text.wfm2_cp_vdf_div_hook, "ax", %progbits
.balign 4
.global wfm2_cp_vdf_div_hook
.thumb_func
wfm2_cp_vdf_div_hook:
    cmp     r5, #2
    it      hi
    movhi   r5, #2
    ldrb.w  r0, [sb, #0x1cd]
    bx      lr

/* 4. LiveView histogram notify pack hook at 0x001b319e (B.W, replaces: add.w r1, fp, #0xa = 0bf10a01) */
.section .text.wfm2_cp_notify_hook, "ax", %progbits
.balign 4
.global wfm2_cp_notify_hook
.thumb_func
wfm2_cp_notify_hook:
    mov     r1, fp
    bl      wfm2_cp_pack_notify
    ldr     pc, =cp_native_notify_cont
    .ltorg

/* 5. CP queue 0x90030001 early AP->CP orientation (0xe8) & LensWB (0xe7 LWBC) intercept at 0x00496022 */
.section .text.wfm2_cp_orient_rx_hook, "ax", %progbits
.balign 4
.global wfm2_cp_orient_rx_hook
.thumb_func
wfm2_cp_orient_rx_hook:
    ldrb    r0, [r6]
    cmp     r0, #0xe8
    beq     2f
    cmp     r0, #0xe7
    bne     1f
2:
    push    {r1-r3, r4, r12, lr}
    mov     r0, r6
    mov     r1, r5
    bl      wfm2_cp_on_orient_msg
    cmp     r0, #0
    pop     {r1-r3, r4, r12, lr}
    beq     1f
    ldr     pc, =0x0049606f
1:
    bic     r0, r5, #0xf0000000
    ldr     pc, =cp_native_orient_rx_cont
    .ltorg

/* 6. E-mount lens WB transmittance exit hook at 0x00a569bc (B.W, replaces: strh r0, [r4]; pop {r4, r5, r7, pc} = 2080b0bd) */
.section .text.wfm2_cp_lenswb_hook, "ax", %progbits
.balign 4
.global wfm2_cp_lenswb_hook
.thumb_func
wfm2_cp_lenswb_hook:
    strh    r0, [r4]
    push    {r0, r1}
    mov     r0, r5
    mov     r1, r4
    bl      wfm2_cp_on_lens_wb
    pop     {r0, r1}
    pop     {r4, r5, r7, pc}
