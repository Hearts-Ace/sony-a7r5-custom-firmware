.syntax unified
.arch armv7-a
.thumb

.macro GRID_SAVE
 push {r0-r3,r12,lr}
 mrs r12,apsr
 push {r4,r12}
.endm
.macro GRID_RESTORE
 pop {r4,r12}
 msr APSR_nzcvqg,r12
 pop {r0-r3,r12,lr}
.endm

.section .text.od_grid_source_gate,"ax",%progbits
.global od_grid_source_gate
.thumb_func
od_grid_source_gate:
 push {r0-r3,r12,lr}
 mov r0,r9
 mov r1,r8
 bl od_grid_source
 cmp r0,#0
 beq 1f
 cmp r0,#3
 beq 2f
 subs r0,#1
 str r0,[sp,#8]
 pop {r0-r3,r12,lr}
 ldr.w r0,[r8,#8]
 mov r6,r0
 ldr.w r3,[r8,#0x10]
 ldrb.w r10,[r3,#0xb]
 ldr pc,=0x231069
1:
 pop {r0-r3,r12,lr}
 /* Replay original CMP for adjacent IT. */
 cmp r2,#0
 str.w r2,[r5,#0x184]
 ldr pc,=0x230ee7
2:
 pop {r0-r3,r12,lr}
 movs r0,#2
 movs r1,#1
 movs r2,#0
 str.w r2,[r5,#0x184]
 ldr pc,=0x230eeb
 .ltorg

.section .text.od_grid_snapshot_gate,"ax",%progbits
.global od_grid_snapshot_gate
.thumb_func
od_grid_snapshot_gate:
 push {r0-r3,r12,lr}
 adds r0,#0x4c
 bl od_grid_snapshot
 pop {r0-r3,r12,lr}
 ldm.w r1,{r2-r6}
 /* The displaced ADDS produces the continuation's condition flags. */
 adds r0,#0x4c
 add.w r0,r0,#0x14
 ldr pc,=0x2310d9
 .ltorg

.section .text.od_grid_packet_gate,"ax",%progbits
.global od_grid_packet_gate
.thumb_func
od_grid_packet_gate:
 GRID_SAVE
 mov r0,r10
 ldr r1,[sp,#24] /* saved native env in r12 */
 bl od_grid_packet
 GRID_RESTORE
 ldrd r0,r1,[r12,#0x44]
 ldr pc,=0x728c13
 .ltorg

.section .text.od_grid_clear_gates,"ax",%progbits
.thumb_func
od_grid_clear_common:
 mrs r12,apsr
 push {r4,r12}
 bl od_grid_field_clear
 pop {r4,r12}
 msr APSR_nzcvqg,r12
 pop {r0-r3,r12,lr}
 pop {pc}

.global od_grid_state_clear_gate
.thumb_func
od_grid_state_clear_gate:
 sub sp,#4
 push {r0-r3,r12,lr}
 ldr r0,=0x719f73
 str r0,[sp,#24]
 add.w r0,r2,#0x20
 b.n od_grid_clear_common

.global od_grid_packet_reset0
.thumb_func
od_grid_packet_reset0:
 sub sp,#4
 push {r0-r3,r12,lr}
 ldr r0,=0x71437f
 str r0,[sp,#24]
 add.w r0,r6,#0x350
 b.n od_grid_clear_common

.global od_grid_packet_reset1
.thumb_func
od_grid_packet_reset1:
 sub sp,#4
 push {r0-r3,r12,lr}
 ldr r0,=0x7299d1
 str r0,[sp,#24]
 add.w r0,r4,#0x350
 b.n od_grid_clear_common
 .ltorg

.section .text.od_grid_fixed_reset,"ax",%progbits
.global od_grid_fixed_reset
.thumb_func
od_grid_fixed_reset:
 GRID_SAVE
 bl od_grid_fixed_init
 GRID_RESTORE
 movw r0,#0x7f98
 ldr pc,=0xaacfa5
 .ltorg

/* The only AA entry is wrapped. Original prologue and continuation remain
 * byte-for-byte; the two stacked arguments retain their original ABI. */
.section .text.od_grid_aa_original,"ax",%progbits
.global od_grid_aa_original
.thumb_func
od_grid_aa_original:
 push {r4-r7,lr}
 add r7,sp,#12
 ldr pc,=0x414f49
 .ltorg

.section .text.od_grid_uploaded_gate,"ax",%progbits
.global od_grid_uploaded_gate
.thumb_func
od_grid_uploaded_gate:
 ldr r2,[r6,#28]
 b.w od_grid_uploaded
