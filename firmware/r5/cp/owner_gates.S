.syntax unified
.arch armv7-a
.thumb

.section .text.od_owner_gates,"ax",%progbits
.thumb_func
od_copy_wrap:
 push {r4,lr}
 mrs r4,apsr
 bl od_field_copy
 msr APSR_nzcvqg,r4
 pop {r4,pc}

.global od_apsr_call_r2
.thumb_func
od_apsr_call_r2:
 push {r4,lr}
 mrs r4,apsr
 blx r2
 msr APSR_nzcvqg,r4
 pop {r4,pc}

.global od_live_color_gate
.thumb_func
od_live_color_gate:
 push {r0-r3,r12,lr}
 mov r0,r11
 addw r1,r8,#0xa40
 bl od_copy_wrap
 pop {r0-r3,r12,lr}
 ldr.w lr,[r8,#0xa40]
 ldr pc,=0x24119f

.global od_photo_color_gate
.thumb_func
od_photo_color_gate:
 push {r0-r3,r12,lr}
 mov r0,lr
 addw r1,r9,#0x104
 bl od_copy_wrap
 pop {r0-r3,r12,lr}
 ldr.w r12,[r9,#0x104]
 ldr pc,=0x2429ab

/* Release root/packet/grid state only when their native stack frame ends. */
.global od_live_frame_end
.thumb_func
od_live_frame_end:
 push {r0-r3,r12,lr}
 add r0,sp,#24
 movw r1,#0x584
 ldr r2,=od_native_frame_end
 bl od_apsr_call_r2
 pop {r0-r3,r12,lr}
 add.w sp,sp,#0x580
 ldr pc,=0x230bf7

.macro PHOTO_FRAME_END name, extent, resume
.global \name
.thumb_func
\name:
 push {r0-r3,r12,lr}
 movw r2,#(\resume & 0xffff)
 b.n od_photo_end_\extent
.endm

PHOTO_FRAME_END od_photo_end0,8e8,0x71771f
PHOTO_FRAME_END od_photo_end1,8e4,0x7179bf
PHOTO_FRAME_END od_photo_end2,8e8,0x717c45
PHOTO_FRAME_END od_photo_end3,8ec,0x717f41
PHOTO_FRAME_END od_photo_end4,8ec,0x71823d
PHOTO_FRAME_END od_photo_end5,8e8,0x7184d1
PHOTO_FRAME_END od_photo_end6,8e8,0x7187c9
PHOTO_FRAME_END od_photo_end7,8e4,0x718acb
PHOTO_FRAME_END od_photo_end8,8e8,0x718d51
PHOTO_FRAME_END od_photo_end9,8e8,0x718fb7
PHOTO_FRAME_END od_photo_end10,8e8,0x71921f
PHOTO_FRAME_END od_photo_end11,8ec,0x719585

.thumb_func
od_photo_end_8e4:
 movw r1,#0x8e4
 b.n od_photo_end_common
.thumb_func
od_photo_end_8e8:
 movw r1,#0x8e8
 b.n od_photo_end_common
.thumb_func
od_photo_end_8ec:
 movw r1,#0x8ec
.thumb_func
od_photo_end_common:
 mrs r12,apsr
 push {r4,r12}
 push {r2,r3}
 add r0,sp,#40
 bl od_native_frame_end
 pop {r2,r3}
 /* The displaced ADD discarded this frame word. Use it for the resume PC
  * only after owner retirement so no continuation data lives below SP. */
 movt r2,#0x71
 str.w r2,[sp,#0x8fc]
 pop {r4,r12}
 msr APSR_nzcvqg,r12
 pop {r0-r3,r12,lr}
 addw sp,sp,#0x8dc
 pop {pc}

.global od_task_retire_gate
.thumb_func
od_task_retire_gate:
 push {r0-r3,r12,lr}
 mov r0,r4
 mov r1,r5
 ldr r2,=od_task_retire
 bl od_apsr_call_r2
 pop {r0-r3,r12,lr}
 ldr r0,[r4]
 str r0,[r5]
 str r5,[r4]
 ldr pc,=0xae09bf

.global od_pool_reset_gate
.thumb_func
od_pool_reset_gate:
 push {r0-r3,r12,lr}
 mov r0,r9
 ldr r2,=od_owners_pool_reset
 bl od_apsr_call_r2
 pop {r0-r3,r12,lr}
 b.w aspect_resident_dispatch

.global od_tone_owner_gate
.thumb_func
od_tone_owner_gate:
 push {r0-r3,r12,lr}
 addw r1,r0,#0xa40
 addw r0,r9,#0xcdc
 bl od_copy_wrap
 pop {r0-r3,r12,lr}
 ldr.w r1,[r0,#0xa40]
 str.w r1,[r9,#0xcdc]
 ldr pc,=0x314ebf

/* Attach the exact source output's owner for the synchronous native input
 * copy. The stack descriptor can be reused immediately after the call. */
.global od_pending_send_gate
.thumb_func
od_pending_send_gate:
 push {r4-r6,lr}
 mov r4,r0
 addw r0,r4,#0x10
 addw r1,r8,#0xcdc
 bl od_field_copy
 mov r0,r4
 ldr r3,=0xaacb17
 blx r3
 mov r5,r0
 addw r0,r4,#0x10
 bl od_field_clear
 mov r0,r5
 pop {r4-r6,pc}

.global od_pending_input_gate
.thumb_func
od_pending_input_gate:
 push {r0-r3,r12,lr}
 addw r0,r4,#0xc
 mov r1,r5
 bl od_copy_wrap
 pop {r0-r3,r12,lr}
 str r3,[r4,#0xc]
 ldrb.w r10,[r5,#4]
 ldr pc,=0xaa8219

.global od_gamma_stack_end
.thumb_func
od_gamma_stack_end:
 push {r0-r3,r12,lr}
 sub.w r0,r7,#0x70
 ldr r2,=od_field_clear
 bl od_apsr_call_r2
 pop {r0-r3,r12,lr}
 mov r0,r5
 mov r1,r6
 ldr pc,=0xaa7785
 .ltorg
