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
    push    {r0-r3, r12, lr}
    mov     r0, r5
    bl      wfm2_cp_clamp_vdf_div
    mov     r5, r0
    pop     {r0-r3, r12, lr}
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

/* 5. CP queue 0x90030001 early AP->CP orientation (0xe8), LensWB (0xe7 LWBC) & DCAL (0xe7 DCL3) intercept at 0x00496022 */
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

/* 7. 4.81 VPH P1 RGB Gain hook at 0x00ba0b9c (BL 0x00ba6128(r0=R, r1=G, r2=B, r3=phys_ch), r4=logical_disp) */
.section .text.dcal_cp_gain_hook, "ax", %progbits
.balign 4
.global dcal_cp_gain_hook
.thumb_func
dcal_cp_gain_hook:
    push    {r4, lr}
    sub     sp, sp, #8
    str     r4, [sp, #0]
    bl      dcal_cp_on_rgb_gain
    add     sp, sp, #8
    pop     {r4, pc}

/* 8. 4.81 VPH P1 3x3 MTX2 hook at 0x005303fc (BL 0x00ba617a(r0=mtx9, r1=phys_ch), r4=logical_disp) */
.section .text.dcal_cp_mtx2_hook, "ax", %progbits
.balign 4
.global dcal_cp_mtx2_hook
.thumb_func
dcal_cp_mtx2_hook:
    push    {r4, lr}
    mov     r2, r4
    bl      dcal_cp_on_mtx2
    pop     {r4, pc}

/* 9. 4.81 VPH P1 49x3 Gamma hook at 0x0053040c (BL 0x00ba627a(r0=gam49x3, r1=phys_ch), r4=logical_disp) */
.section .text.dcal_cp_gamma_hook, "ax", %progbits
.balign 4
.global dcal_cp_gamma_hook
.thumb_func
dcal_cp_gamma_hook:
    push    {r4, lr}
    mov     r2, r4
    bl      dcal_cp_on_gamma
    pop     {r4, pc}

/* 10. 4.82 VPH P1 32B 4-quadrant YCbCr Chroma hook at 0x00530846 (BL 0x00ba578c(r0=c32, r1=phys_ch), r5=logical_disp) */
.section .text.dcal_cp_chroma4q_hook, "ax", %progbits
.balign 4
.global dcal_cp_chroma4q_hook
.thumb_func
dcal_cp_chroma4q_hook:
    push    {r4, lr}
    mov     r2, r5
    bl      dcal_cp_on_chroma4q
    pop     {r4, pc}

/* 11. 4.82 VPH P1 8B enhancer enable hook at 0x00530432 (BL 0x00ba58f8(r0=en, r1=phys_ch), r4=logical_disp) */
.section .text.dcal_cp_enh_en_hook, "ax", %progbits
.balign 4
.global dcal_cp_enh_en_hook
.thumb_func
dcal_cp_enh_en_hook:
    push    {r4, lr}
    mov     r2, r4
    bl      dcal_cp_on_enh_en
    pop     {r4, pc}

/* 12. 4.82 VPH P1 8B enhancer params hook at 0x0053043a (BL 0x00ba590e(r0=p8, r1=phys_ch), r4=logical_disp) */
.section .text.dcal_cp_enh8_hook, "ax", %progbits
.balign 4
.global dcal_cp_enh8_hook
.thumb_func
dcal_cp_enh8_hook:
    push    {r4, lr}
    mov     r2, r4
    bl      dcal_cp_on_enh8
    pop     {r4, pc}

/* 13. DCL3 VPH P1 CABC enable hook at 0x0052fb70 (BL 0x00ba5e86(r0=en, r1=phys_ch), r5=logical_disp) */
.section .text.dcal_cp_cabc_en_hook, "ax", %progbits
.balign 4
.global dcal_cp_cabc_en_hook
.thumb_func
dcal_cp_cabc_en_hook:
    push    {r4, lr}
    mov     r2, r5
    bl      dcal_cp_on_cabc_en
    pop     {r4, pc}

/* 14. DCL3 VPH P1 CABC mode hook at 0x0052fb7a (BL 0x00ba5f68(r0=mode, r1=phys_ch), r5=logical_disp) */
.section .text.dcal_cp_cabc_mode_hook, "ax", %progbits
.balign 4
.global dcal_cp_cabc_mode_hook
.thumb_func
dcal_cp_cabc_mode_hook:
    push    {r4, lr}
    mov     r2, r5
    bl      dcal_cp_on_cabc_mode
    pop     {r4, pc}

/* 15. DCL3 VPH P1 CABC 4B params hook at 0x0052fb82 (BL 0x00ba5f2e(r0=p4, r1=phys_ch), r5=logical_disp) */
.section .text.dcal_cp_cabc_p4_hook, "ax", %progbits
.balign 4
.global dcal_cp_cabc_p4_hook
.thumb_func
dcal_cp_cabc_p4_hook:
    push    {r4, lr}
    mov     r2, r5
    bl      dcal_cp_on_cabc_p4
    pop     {r4, pc}

/* 16. DCL3 VPH P1 CABC sub-block enable hook at 0x00ba0bb0 (BL 0x00ba5e9c(r0=en, r1=phys_ch), r4=logical_disp) */
.section .text.dcal_cp_cabc_sub_en_hook, "ax", %progbits
.balign 4
.global dcal_cp_cabc_sub_en_hook
.thumb_func
dcal_cp_cabc_sub_en_hook:
    push    {r4, lr}
    mov     r2, r4
    bl      dcal_cp_on_cabc_sub_en
    pop     {r4, pc}

/* 17. DCL3 VPH P1 CABC sub-block 6B params hook at 0x00ba0bd4 (BL 0x00ba5eb2(r0=p6, r1=phys_ch), r4=logical_disp) */
.section .text.dcal_cp_cabc_sub6_hook, "ax", %progbits
.balign 4
.global dcal_cp_cabc_sub6_hook
.thumb_func
dcal_cp_cabc_sub6_hook:
    push    {r4, lr}
    mov     r2, r4
    bl      dcal_cp_on_cabc_sub6
    pop     {r4, pc}

/* 18. DCL3 VPH P1 YCbCr->RGB 3x3 s11 matrix hook at 0x005312e2 (BL 0x00ba5968(r0=m9, r1=phys_ch), sb/r9=logical_disp) */
.section .text.dcal_cp_ycc2rgb_hook, "ax", %progbits
.balign 4
.global dcal_cp_ycc2rgb_hook
.thumb_func
dcal_cp_ycc2rgb_hook:
    push    {r4, lr}
    mov     r2, sb
    bl      dcal_cp_on_ycc2rgb
    pop     {r4, pc}
