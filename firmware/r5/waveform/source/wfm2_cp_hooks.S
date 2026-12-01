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
    b.w     cp_native_vsync_arm_cont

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
    b.w     cp_native_notify_cont
