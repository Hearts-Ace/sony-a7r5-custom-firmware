.text

/* 1. Validator for unlocked menu parameter apid=0x081b (table_0x05557088[0x81b].fn).
 *    Accepts {0 (On), 1 (Off)}; returning non-zero marks the value valid and causes
 *    check_available_param (0x02905440) to treat apid 0x081b as supported.
 */
.section .text.wfm2_val_081b, "ax", %progbits
.balign 4
.global wfm2_val_081b
.type wfm2_val_081b, %function
wfm2_val_081b:
    cmp     w0, #2
    cset    w0, lo
    ret
.size wfm2_val_081b, . - wfm2_val_081b

/* 2. Hook at 0x01885b38 (BL): ux::gfxeng::TextSprite::setString(uint32_t string_id)
 *    x0 = TextSprite*, w1 = uint32_t string_id.
 *    Intercepts exclusive mkey=0x443 IDs 0x0204e599..0x0204e59c; all other IDs
 *    tail-jump directly to wfm2_prev_set_string with zero stack traffic.
 */
.section .text.wfm2_text_hook, "ax", %progbits
.balign 4
.global wfm2_text_hook
.type wfm2_text_hook, %function
wfm2_text_hook:
    movz    w9, #0xe599
    movk    w9, #0x0204, lsl #16
    sub     w9, w1, w9
    cmp     w9, #3
    b.ls    .Lwfm2_text_hit
    b       wfm2_prev_set_string
.Lwfm2_text_hit:
    stp     x0, x30, [sp, #-16]!
    mov     w0, w9
    bl      wfm2_lookup_menu_text
    mov     x1, x0
    ldp     x0, x30, [sp], #16
    b       ap_plt_text_set_cstr
.size wfm2_text_hook, . - wfm2_text_hook

/* 3. Hook at 0x018465fc (B): view_histogram_data::setup(this)
 *    Geometry index [view_histogram + 0x208] sits at [this_data - 0x468]:
 *      0..4 = LiveView / DISP info panel -> V2 hot-toggle dispatcher
 *      5..8 = Playback Y/R/G/B histogram -> stock setup continuation
 */
.section .text.wfm2_ap_setup_entry, "ax", %progbits
.balign 4
.global wfm2_ap_setup_entry
.type wfm2_ap_setup_entry, %function
wfm2_ap_setup_entry:
    sub     x9, x0, #0x468
    ldr     w9, [x9]
    cmp     w9, #4
    b.ls    wfm2_ap_setup_dispatch
    stp     x29, x30, [sp, #-0x50]!
    b       ap_native_setup_cont
.size wfm2_ap_setup_entry, . - wfm2_ap_setup_entry

/* Callable trampoline into stock view_histogram_data::setup(this). */
.section .text.wfm2_native_setup_trampoline, "ax", %progbits
.balign 4
.global wfm2_native_setup_trampoline
.type wfm2_native_setup_trampoline, %function
wfm2_native_setup_trampoline:
    stp     x29, x30, [sp, #-0x50]!
    b       ap_native_setup_cont
.size wfm2_native_setup_trampoline, . - wfm2_native_setup_trampoline

/* 4. Hook at 0x018466d4 (B): view_histogram_data::update(this) */
.section .text.wfm2_ap_update_entry, "ax", %progbits
.balign 4
.global wfm2_ap_update_entry
.type wfm2_ap_update_entry, %function
wfm2_ap_update_entry:
    sub     x9, x0, #0x468
    ldr     w9, [x9]
    cmp     w9, #4
    b.ls    wfm2_ap_update_dispatch
    ldr     x1, [x0, #0x210]
    b       ap_native_update_cont
.size wfm2_ap_update_entry, . - wfm2_ap_update_entry

/* Callable trampoline into stock view_histogram_data::update(this). */
.section .text.wfm2_native_update_trampoline, "ax", %progbits
.balign 4
.global wfm2_native_update_trampoline
.type wfm2_native_update_trampoline, %function
wfm2_native_update_trampoline:
    ldr     x1, [x0, #0x210]
    b       ap_native_update_cont
.size wfm2_native_update_trampoline, . - wfm2_native_update_trampoline
