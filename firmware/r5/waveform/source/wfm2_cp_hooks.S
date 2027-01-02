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
    mov     r0, r5
    b.w     wfm2_cp_on_opd_publish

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

/* 8..18. VPH P1 DCAL tail-call hooks (packed in one section without per-stub 4B padding) */
.section .text.dcal_cp_hooks, "ax", %progbits
.balign 4
.global dcal_cp_mtx2_hook
.thumb_func
dcal_cp_mtx2_hook:
    mov     r2, r4
    b.w     dcal_cp_on_mtx2

.global dcal_cp_gamma_hook
.thumb_func
dcal_cp_gamma_hook:
    mov     r2, r4
    b.w     dcal_cp_on_gamma

.global dcal_cp_chroma4q_hook
.thumb_func
dcal_cp_chroma4q_hook:
    mov     r2, r5
    b.w     dcal_cp_on_chroma4q

.global dcal_cp_enh_en_hook
.thumb_func
dcal_cp_enh_en_hook:
    mov     r2, r4
    b.w     dcal_cp_on_enh_en

.global dcal_cp_enh8_hook
.thumb_func
dcal_cp_enh8_hook:
    mov     r2, r4
    b.w     dcal_cp_on_enh8

.global dcal_cp_cabc_en_hook
.thumb_func
dcal_cp_cabc_en_hook:
    mov     r2, r5
    b.w     dcal_cp_on_cabc_en

.global dcal_cp_cabc_mode_hook
.thumb_func
dcal_cp_cabc_mode_hook:
    mov     r2, r5
    b.w     dcal_cp_on_cabc_mode

.global dcal_cp_cabc_p4_hook
.thumb_func
dcal_cp_cabc_p4_hook:
    mov     r2, r5
    b.w     dcal_cp_on_cabc_p4

.global dcal_cp_cabc_sub_en_hook
.thumb_func
dcal_cp_cabc_sub_en_hook:
    mov     r2, r4
    b.w     dcal_cp_on_cabc_sub_en

.global dcal_cp_cabc_sub6_hook
.thumb_func
dcal_cp_cabc_sub6_hook:
    mov     r2, r4
    b.w     dcal_cp_on_cabc_sub6

.global dcal_cp_ycc2rgb_hook
.thumb_func
dcal_cp_ycc2rgb_hook:
    mov     r2, sb
    b.w     dcal_cp_on_ycc2rgb

/* 19. 4.86 MLUT boot init hook at 0x001514a6 (wraps BL 0x00bb5904 DMAC init) */
.section .text.mlut_cp_boot_hook, "ax", %progbits
.balign 4
.global mlut_cp_boot_hook
.thumb_func
mlut_cp_boot_hook:
    push    {r4, lr}
    ldr     r4, 1f
    blx     r4                  /* original DMAC init 0x00bb5904 */
    bl      mlut_cp_boot_init   /* activate Task 171, IRQ 0x17F, DMAC ch 5 (zero MMIO) */
    pop     {r4, pc}
    .balign 4
1:  .word   0x00bb5905

/* 20. 4.86 MLUT Task 171 dispatch hook at 0x00b4374e (wraps BL 0x0050cfc4(r0=msg)) */
.section .text.mlut_cp_uipc_hook, "ax", %progbits
.balign 4
.global mlut_cp_uipc_hook
.thumb_func
mlut_cp_uipc_hook:
    ldr     r1, [r0]
    ldr     r2, 1f
    cmp     r1, r2
    beq     .Lmlut_task_load
    ldr.w   pc, 3f
.Lmlut_task_load:
    b.w     mlut_cp_task_load
    .balign 4
1:  .word   0x4d4c5431
3:  .word   0x0050cfc5

/* 21. 4.86 MLUT VFX4B per-frame 0x10FC bypass hook at 0x00b73866 (BL 0x00b72442(r0=v13, r1=ch), r5=a1) */
.section .text.mlut_cp_frame_hook, "ax", %progbits
.balign 4
.global mlut_cp_frame_hook
.thumb_func
mlut_cp_frame_hook:
    push    {r0-r3, r12, lr}
    mov     r2, r5
    bl      mlut_cp_on_frame_apply
    pop     {r0-r3, r12, lr}
    ldr.w   pc, 1f
    .balign 4
1:  .word   0x00b72443

/* 22. 4.86 MLUT VFX4B preserve bit 21/28 hook at 0x00b764d6 (BL 0x00b71052(r0=a1, r1=ch)) */
.section .text.mlut_cp_preserve_hook, "ax", %progbits
.balign 4
.global mlut_cp_preserve_hook
.thumb_func
mlut_cp_preserve_hook:
    push    {r0-r3, r12, lr}
    movs    r2, #174
    bl      mlut_preserve
    pop     {r0-r3, r12, lr}
    ldr.w   pc, 1f
    .balign 4
1:  .word   0x00b71053

/* 23. 4.86 MLUT VFX4B preserve sub-struct bit 21/28 hook at 0x00b764fc (BL 0x00b72034(r0=s612, r1=ch)) */
.section .text.mlut_cp_preserve_sub_hook, "ax", %progbits
.balign 4
.global mlut_cp_preserve_sub_hook
.thumb_func
mlut_cp_preserve_sub_hook:
    push    {r0-r3, r12, lr}
    movs    r2, #21
    bl      mlut_preserve
    pop     {r0-r3, r12, lr}
    ldr.w   pc, 1f
    .balign 4
1:  .word   0x00b72035

/* 24. 4.86 MLUT VFX4B HW Open hook at 0x00b73f50 (wraps BL 0x00b764e6(r0=ctx, r1=ch)) */
.section .text.mlut_cp_vfx_open_hook, "ax", %progbits
.balign 4
.global mlut_cp_vfx_open_hook
.thumb_func
mlut_cp_vfx_open_hook:
    push    {r4, r5, r6, lr}
    mov     r4, r0
    mov     r5, r1
    mov     r0, r1
    bl      mlut_cp_pre_vfx_open
    mov     r6, r0
    mov     r0, r4
    mov     r1, r5
    ldr     r12, 1f
    blx     r12
    mov     r4, r0
    mov     r0, r5
    mov     r1, r6
    bl      mlut_cp_post_vfx_open
    mov     r0, r4
    pop     {r4, r5, r6, pc}
    .balign 4
1:  .word   0x00b764e7


/* The original memory-manager release paths hold the entry in r4/r6.
 * Pass the entry to the observer with the three stock arguments intact. */
.section .text.mlut_pin_by_sa, "ax", %progbits
.balign 4
.global mlut_pin_by_sa
.thumb_func
mlut_pin_by_sa:
    mov r3,r4
    b.w mlut_pin_drop
.global mlut_pin_by_id
.thumb_func
mlut_pin_by_id:
    mov r3,r6
    b.w mlut_pin_drop

/* VPH 0xb9c29e: r0 = logical display, r8 = selected PA descriptor. */
.section .text.mlut_vph_skip_hook, "ax", %progbits
.balign 4
.global mlut_vph_skip_hook
.thumb_func
mlut_vph_skip_hook:
    mov r1, r8
    b.w mlut_vph_skip

/* VPH 0xb9c320: atomic commit wrapper (0xb9ab8e + 0xb892f8 + 0xb9c166) -> 0xb9c36b. */
.section .text.mlut_vph_commit_hook, "ax", %progbits
.balign 4
.global mlut_vph_commit_hook
.thumb_func
mlut_vph_commit_hook:
    bl      mlut_vph_commit
    ldr.w   pc, 1f
    .balign 4
1:  .word   0x00b9c36b

/* R5 4.00 still live-view selector. Forward the actual crop flag to
 * the policy and return to the stock builder with only r1 adjusted.
 * The original fifth and sixth arguments remain on the caller stack. */
.section .text.mlut_hq_hook, "ax", %progbits
.balign 4
.global mlut_hq_hook
.thumb_func
mlut_hq_hook:
    push    {r0, r2, r3, lr}
    ldr     r2, [sp, #16]
    bl      mlut_hq_mode
    mov     r1, r0
    pop.w   {r0, r2, r3, lr}
    ldr.w   pc, 1f
    .balign 4
1:  .word   0x00af746f
