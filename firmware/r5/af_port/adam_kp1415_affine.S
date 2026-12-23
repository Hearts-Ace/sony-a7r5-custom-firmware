/* A7CR 2.01 / FX2 ADAM AI runtime upgrades for Sony ILCE-7RM5 (4.00) adam_app.bin.
 * Placed into the verified 15,872 B zero-reference RWX cave at VA 0x0FE10200 (L2=0x136, XN=0, AP=3):
 *   1. Human pose keypoint 14/15 (R/L Eye) rescue branch when neck kp[1].score <= 0
 *      and nose/reye/leye are valid, gated by CP->ADAM request +0x26 flag.
 *   2. Candidate box aspect-ratio affine crop scaling fix (multiply center-pad
 *      translation offsets by sx = dx/crop_w and sy = dy/crop_h: x_min - (0.5*(w-crop_w)-pad_x)*sx).
 */
.syntax unified
.arm
.arch armv7-a

.section .text.adam_cave, "ax", %progbits
.balign 64

/* Hook 1a: Caller 1 at R5 0x0FE28000 (replaces: bl 0x0FE2AACC) */
.global adam_kp1415_caller1
adam_kp1415_caller1:
    ldrb    r12, [r6, #0x26]
    str     r12, .Lkp_flag
    b       r5_adam_pose_postproc

/* Hook 1b: Caller 2 at R5 0x0FE28234 (replaces: bl 0x0FE2AACC) */
.global adam_kp1415_caller2
adam_kp1415_caller2:
    mov     r12, #0
    str     r12, .Lkp_flag
    b       r5_adam_pose_postproc

/* Hook 1c: Inside R5 0x0FE2AACC at 0x0FE2ABEC (replaces: ldr r12, [sp, #0x8])
 * Verified on R5 disassembly:
 *   - 0x0FE6A1A4 = __aeabi_fcmple(r0, r1) (soft-FP libgcc 0x0FE6A168 -> movls 1 / movhi 0)
 *   - 0x0FE6A1CC = __aeabi_fcmpgt(r0, r1) (swaps r0/r1 -> 0x0FE6A168 -> movlo 1 / movhs 0)
 *   - 0x0FE2ABF0 immediately overwrites r0, r1, r6, r11
 *   - 0x0FE2AC6C immediately overwrites r0, r1, r2, r3, r4 (live-in: r5, r6=sp+0x24, r7, r8, r9)
 */
.global adam_kp1415_check
adam_kp1415_check:
    ldr     r0, .Lkp_flag
    cmp     r0, #0
    beq     .Lkp_normal
    ldr     r0, [r9, #0x9ec]            /* kp[1].score (Neck) */
    mov     r1, #0
    bl      r5_adam_fcmple
    cmp     r0, #0
    beq     .Lkp_normal
    ldr     r0, [r9, #0xa94]            /* kp[15].score (Left Eye) */
    mov     r1, #0
    bl      r5_adam_fcmpgt
    cmp     r0, #0
    beq     .Lkp_normal
    ldr     r0, [r9, #0xa88]            /* kp[14].score (Right Eye) */
    mov     r1, #0
    bl      r5_adam_fcmpgt
    cmp     r0, #0
    beq     .Lkp_normal

    /* All 3 conditions met (kp[0] Nose > 0 already verified at 0x0FE2ABBC): filter with KP 0,1,2,5,8,11,14,15 retention mask */
    adr     r4, adam_kp1415_mask_m4
    add     r6, sp, #36
    add     r11, sp, #36
    ldr     r0, [sp, #0x8]
    b       .Lkp_loop_entry
.Lkp_loop:
    ldr     r0, [r10, #-0xc]
.Lkp_loop_entry:
    mov     r1, #0
    add     r10, r10, #12
    movt    r1, #0x4280                 /* 64.0f */
    bl      r5_adam_fmul
    bl      r5_adam_f2iz
    ldr     r3, [r4, #4]!
    str     r0, [r11, #4]!
    cmp     r3, #0
    streq   r8, [r10, #-0x18]           /* mask excluded keypoint with -1.0f */
    cmp     r10, r7
    bne     .Lkp_loop

    ldr     r1, .Lkp_buf_base           /* 0x0FE952F8 */
    ldr     r0, [sp, #0x4]
    bl      r5_adam_pose_box_build
    b       r5_adam_pose_accept         /* 0x0FE2AC6C (skip neck<=0 rejection) */

.Lkp_normal:
    ldr     r12, [sp, #0x8]             /* original instruction at 0x0FE2ABEC */
    b       r5_adam_pose_normal_cont    /* 0x0FE2ABF0 */

/* Hook 2: Candidate box aspect-ratio affine crop scaling fix at R5 0x0FE276A0
 * (replaces: ldr r3, [sp, #0x28]). Preserves r4 (rect_ptr) and r7 (y_min).
 * Verified on R5 disassembly: 0x0FE2741C exits immediately (mov r0,#1; add sp,#404; pop {r4-r11,pc}).
 */
.global adam_affine_fix
adam_affine_fix:
    ldr     r3, [sp, #0x28]             /* pad */
    rsb     r0, r10, r8                 /* x_max - x_min */
    ldrh    r9, [r4, #8]                /* crop_w */
    mov     r6, #0
    add     r0, r0, r3
    bl      r5_adam_i2f
    mov     r11, r0
    cmp     r9, #0
    moveq   r0, #0
    beq     .Laff_sx_done
    mov     r0, r9
    bl      r5_adam_ui2f
    mov     r1, r0
    mov     r0, r11
    bl      r5_adam_fdiv                /* r0 = sx = (x_max - x_min + pad) / crop_w */
.Laff_sx_done:
    mov     r11, r0                     /* save sx */
    ldr     r1, [sp, #0x18]             /* scale_x */
    bl      r5_adam_fmul                /* out[0] = sx * scale_x */
    ldr     r3, [sp, #0x2c]             /* out_ptr */
    str     r0, [r3, #0x0]
    str     r6, [r3, #0x4]
    mov     r0, r10                     /* x_min */
    mov     r10, r3                     /* r10 = out_ptr for exit */
    bl      r5_adam_i2f
    mov     r8, r0                      /* r8 = (float)x_min */
    ldr     r2, [sp, #0xc]              /* w */
    rsb     r0, r9, r2                  /* w - crop_w */
    bl      r5_adam_i2f
    mov     r1, #0x3f000000             /* 0.5f */
    bl      r5_adam_fmul
    mov     r9, r0
    ldrh    r0, [r4, #20]               /* pad_x */
    bl      r5_adam_i2f
    mov     r1, r0
    mov     r0, r9
    bl      r5_adam_fsub                /* 0.5*(w - crop_w) - pad_x (0x0FE69BA4 = __aeabi_fsub) */
    mov     r1, r11                     /* * sx (A7CR/FX2 fix) */
    bl      r5_adam_fmul
    mov     r1, r0
    mov     r0, r8                      /* x_min - (...) */
    bl      r5_adam_fsub
    str     r0, [r10, #0x8]             /* out[2] */

    ldr     r3, [sp, #0x28]             /* pad */
    rsb     r0, r7, r5                  /* y_max - y_min */
    ldrh    r9, [r4, #10]               /* crop_h */
    str     r6, [r10, #0xc]             /* out[3] = 0 */
    add     r0, r0, r3
    bl      r5_adam_i2f
    mov     r11, r0
    cmp     r9, #0
    moveq   r0, #0
    beq     .Laff_sy_done
    mov     r0, r9
    bl      r5_adam_ui2f
    mov     r1, r0
    mov     r0, r11
    bl      r5_adam_fdiv                /* r0 = sy = (y_max - y_min + pad) / crop_h */
.Laff_sy_done:
    mov     r11, r0                     /* save sy */
    ldr     r1, [sp, #0x1c]             /* scale_y */
    bl      r5_adam_fmul                /* out[4] = sy * scale_y */
    str     r0, [r10, #0x10]
    mov     r0, r7                      /* y_min */
    bl      r5_adam_i2f
    mov     r8, r0                      /* r8 = (float)y_min */
    ldr     r3, [sp, #0x10]             /* h */
    rsb     r0, r9, r3                  /* h - crop_h */
    bl      r5_adam_i2f
    mov     r1, #0x3f000000             /* 0.5f */
    bl      r5_adam_fmul
    mov     r9, r0
    ldrh    r0, [r4, #22]               /* pad_y */
    bl      r5_adam_i2f
    mov     r1, r0
    mov     r0, r9
    bl      r5_adam_fsub                /* 0.5*(h - crop_h) - pad_y (0x0FE69BA4 = __aeabi_fsub) */
    mov     r1, r11                     /* * sy (A7CR/FX2 fix) */
    bl      r5_adam_fmul
    mov     r1, r0
    mov     r0, r8                      /* y_min - (...) */
    bl      r5_adam_fsub
    str     r0, [r10, #0x14]            /* out[5] */
    b       r5_adam_affine_cont         /* 0x0FE277B4 */

.balign 4
.Lkp_buf_base:
    .word   0x0FE952F8

/* Pre-indexed mask base (4 bytes before 18-entry mask): retains 0,1,2,5,8,11,14,15 */
adam_kp1415_mask_m4:
    .word   0
    .word   1, 1, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 1, 0, 0

/* Dedicated 64B cache-line aligned mutable flag slot (isolated from instructions) */
.balign 64
.Lkp_flag:
    .word   0
