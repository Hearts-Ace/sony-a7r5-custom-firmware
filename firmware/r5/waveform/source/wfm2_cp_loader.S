/* 原厂最后一次映射之后装载两页；保留前一个 mapper 的返回契约。 */
.syntax unified
.arch armv7-a
.thumb
.text
.global wfm2_cp_loader
.thumb_func
wfm2_cp_loader:
    push {r4, lr}
    ldr r4, =wfm2_previous_mapper
    blx r4
    push.w {r0-r3, r5-r8, r12, lr}
    mrs r4, APSR
    ldr r0, =wfm2_rx
    movw r1, #8192
    mov r2, r0
    movs r3, #12
    blx wfm2_native_map
    ldr r6, =wfm2_source
    ldr r0, =0x3e42000
    ldrb r8, [r0]
    cmp r8, #0
    it ne
    ldrne r6, =wfm2_source_nor
    mov r0, r6
    movw r1, #4096
    ldr r2, =0x811c9dc5
    ldr r3, =0x01000193
1:
    ldrb r12, [r0], #1
    eor r2, r2, r12
    mul r2, r3, r2
    subs r1, #1
    bne 1b
    ldr r3, =wfm2_payload_fnv
    cmp r2, r3
    bne invalid
    ldr r5, =wfm2_rx
    movw r7, #4096
2:
    ldr r3, [r6], #4
    str r3, [r5], #4
    subs r7, #4
    bne 2b
    movw r7, #4096
    movs r3, #0
3:
    str r3, [r5], #4
    subs r7, #4
    bne 3b
    ldr r0, =wfm2_rx
    movw r1, #4096
4:
    mcr p15, 0, r0, c7, c10, 1
    adds r0, #32
    subs r1, #32
    bne 4b
    dsb sy
    ldr r0, =wfm2_rx
    movw r1, #4096
    mov r2, r0
    movs r3, #15
    blx wfm2_native_map
    dsb sy
    blx wfm2_native_icache_sync
    msr APSR_nzcvqg, r4
    pop.w {r0-r3, r5-r8, r12, lr}
    pop {r4, pc}
invalid:
    wfi
    b invalid
.ltorg
