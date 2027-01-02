/* 4.92 early-boot WFM2 + DCAL + MLUT CP loader, linked at 0x01aa3900 (inside the unused tail
 * [0x01aa3900, 0x01aa4000) of the 4 KiB ASPECT page, stored at ASPECT_SOURCE+0x900 =
 * 0x01199900 and copied into RAM by 0x00108f20). Strictly outside the CP early-boot
 * stack [0x00109d5c, 0x00109f20) and outside r5_sound_page.S CRC [0x01aa3000, +0x868).
 *
 * Called from 0x00108f98 BEFORE 0x005e3f04 BSS clear and BEFORE 0x005efac8 kernel MMU init:
 * 1) Maps 0x01af9000..0x01aff000 (24 KiB in the static gap [0x01af8000, 0x01b00000), leaving
 *    a 4 KiB guard page above stack top 0x01af8000 and 4 KiB free below 0x01b00000) RW via 0x00108768,
 * 2) Verifies FNV-1a from CP_SOURCE (0x011c8000) / NOR (0xd12c0000) over 16 KiB,
 * 3) Copies 16 KiB RX code to 0x01af9000..0x01afd000, zeroes 8 KiB RW state at 0x01afd000..0x01aff000,
 * 4) Cleans D-cache, remaps 0x01af9000..0x01afd000 (16 KiB) RX, syncs I-cache via 0x001081c4, returns. */
.syntax unified
.arch armv7-a
.arm
.section .text.wfm2_cp_early_loader,"ax",%progbits
.balign 4
.global wfm2_cp_early_loader
wfm2_cp_early_loader:
    push    {r4-r8, lr}
    /* Map 0x01af9000..0x01aff000 (24 KiB) RW via early-boot 0x00108768 */
    ldr     r0, =wfm2_rx
    mov     r1, #24576
    mov     r2, r0
    mov     r3, #12
    ldr     r12, =wfm2_native_map
    blx     r12
    /* Select RAM (0x011c8000, intact before 0x005e3f04 BSS clear) or NOR via 0x03e42000 */
    ldr     r6, =wfm2_source
    ldr     r0, =0x03e42000
    ldrb    r8, [r0]
    cmp     r8, #0
    ldrne   r6, =wfm2_source_nor
    /* Verify FNV-1a over 16384-byte payload */
    mov     r0, r6
    mov     r1, #16384
    ldr     r2, =0x811c9dc5
    ldr     r3, =0x01000193
1:
    ldrb    r12, [r0], #1
    eor     r2, r2, r12
    mul     r2, r3, r2
    subs    r1, r1, #1
    bne     1b
    ldr     r3, =wfm2_payload_fnv
    cmp     r2, r3
    bne     .Linvalid
    /* Copy 16 KiB RX code to 0x01af9000 and zero 8 KiB RW state at 0x01afd000 */
    ldr     r5, =wfm2_rx
    mov     r7, #16384
2:
    ldr     r3, [r6], #4
    str     r3, [r5], #4
    subs    r7, r7, #4
    bne     2b
    mov     r7, #8192
    mov     r3, #0
3:
    str     r3, [r5], #4
    subs    r7, r7, #4
    bne     3b
    /* Clean D-cache to PoC over 0x01af9000..0x01afd000 (16 KiB) */
    ldr     r0, =wfm2_rx
    mov     r1, #16384
4:
    mcr     p15, 0, r0, c7, c10, 1
    add     r0, r0, #32
    subs    r1, r1, #32
    bne     4b
    dsb     sy
    /* Remap 0x01af9000..0x01afd000 (16 KiB) RX via early-boot 0x00108768 */
    ldr     r0, =wfm2_rx
    mov     r1, #16384
    mov     r2, r0
    mov     r3, #15
    ldr     r12, =wfm2_native_map
    blx     r12
    dsb     sy
    /* Sync I-cache + branch predictor via 0x001081c4 */
    ldr     r12, =wfm2_native_icache_sync
    blx     r12
    pop     {r4-r8, pc}
.Linvalid:
    wfi
    b       .Linvalid
.ltorg
