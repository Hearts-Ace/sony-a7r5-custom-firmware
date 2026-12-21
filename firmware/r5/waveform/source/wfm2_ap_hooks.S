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
 *    Intercepts exclusive mkey=0x443 IDs 0x0204e599..0x0204e59c (idx 0..3) and
 *    mkey=0x446 IDs 0x021c6d92/0x021c6d7f/0x021c6d93/0x021c6d81 (idx 4..7);
 *    all other IDs tail-jump directly to wfm2_prev_set_string with zero stack traffic.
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
    movz    w10, #0x6d7f
    movk    w10, #0x021c, lsl #16
    cmp     w1, w10
    b.eq    .Lwfm2_text_446_5
    add     w10, w10, #2          /* 0x021c6d81 */
    cmp     w1, w10
    b.eq    .Lwfm2_text_446_7
    add     w10, w10, #0x11       /* 0x021c6d92 */
    cmp     w1, w10
    b.eq    .Lwfm2_text_446_4
    add     w10, w10, #1          /* 0x021c6d93 */
    cmp     w1, w10
    b.eq    .Lwfm2_text_446_6
    b       wfm2_prev_set_string
.Lwfm2_text_446_4:
    mov     w9, #4
    b       .Lwfm2_text_hit
.Lwfm2_text_446_5:
    mov     w9, #5
    b       .Lwfm2_text_hit
.Lwfm2_text_446_6:
    mov     w9, #6
    b       .Lwfm2_text_hit
.Lwfm2_text_446_7:
    mov     w9, #7
.Lwfm2_text_hit:
    stp     x0, x30, [sp, #-16]!
    mov     w0, w9
    bl      wfm2_lookup_menu_text
    mov     x1, x0
    ldp     x0, x30, [sp], #16
    b       ap_plt_text_set_cstr
.size wfm2_text_hook, . - wfm2_text_hook

/* 2b. Hook at 0x02146210 (B): LCD DISP Histogram visibility column (Still + Movie + Fallback).
 *     All 3 LCD switch tables converge at 0x02146210 with x0 = 0x4257b08 and
 *     x1 = sxtw(widget_id) * 5. Widget 6 (No242_Digitallevel) has x1 == 30.
 *     When apid 0x081d == 1 (On; default 0 = Off), return 1 so the native
 *     dual-axis electronic level displays on Histogram & Waveform views.
 */
.section .text.wfm2_lcd_hist_disp_hook, "ax", %progbits
.balign 4
.global wfm2_lcd_hist_disp_hook
.type wfm2_lcd_hist_disp_hook, %function
wfm2_lcd_hist_disp_hook:
    cmp     x1, #30
    b.ne    .Lwfm2_lcd_hist_stock
    adrp    x9, wfm2_native_081d_val
    ldr     w9, [x9, :lo12:wfm2_native_081d_val]
    cmp     w9, #1
    b.ne    .Lwfm2_lcd_hist_stock
    mov     w0, #1
    ret
.Lwfm2_lcd_hist_stock:
    add     x1, x0, x1
    ldrb    w0, [x1, #3]
    ret
.size wfm2_lcd_hist_disp_hook, . - wfm2_lcd_hist_disp_hook

/* 2c. Hook at 0x02156e64 (B): EVF DISP Histogram visibility column (Still + Movie + Fallback).
 *     Widget 5 is No269_Digitallevel; x0 = EVF table base (0x425ebb8), x1 = sxtw(w1).
 *     apid 0x081d == 1 (On; default 0 = Off).
 */
.section .text.wfm2_evf_hist_disp_hook, "ax", %progbits
.balign 4
.global wfm2_evf_hist_disp_hook
.type wfm2_evf_hist_disp_hook, %function
wfm2_evf_hist_disp_hook:
    cmp     w1, #5
    b.ne    .Lwfm2_evf_hist_stock
    adrp    x9, wfm2_native_081d_val
    ldr     w9, [x9, :lo12:wfm2_native_081d_val]
    cmp     w9, #1
    b.ne    .Lwfm2_evf_hist_stock
    mov     w0, #1
    ret
.Lwfm2_evf_hist_stock:
    add     x1, x0, x1, lsl #3
    ldrb    w0, [x1, #3]
    ret
.size wfm2_evf_hist_disp_hook, . - wfm2_evf_hist_disp_hook

/* 2d. Hook at 0x021461c0 (B): LCD DISP All-Info visibility column (Still + Movie + Fallback).
 *     All 3 LCD switch tables converge at 0x021461c0 with x0 = 0x4257b08 and
 *     x1 = sxtw(widget_id) * 5. Widget 6 (No242_Digitallevel) has x1 == 30.
 *     When apid 0x081d == 1 (On), return 1 so the electronic level also shows on All-Info.
 */
.section .text.wfm2_lcd_allinfo_disp_hook, "ax", %progbits
.balign 4
.global wfm2_lcd_allinfo_disp_hook
.type wfm2_lcd_allinfo_disp_hook, %function
wfm2_lcd_allinfo_disp_hook:
    cmp     x1, #30
    b.ne    .Lwfm2_lcd_allinfo_stock
    adrp    x9, wfm2_native_081d_val
    ldr     w9, [x9, :lo12:wfm2_native_081d_val]
    cmp     w9, #1
    b.ne    .Lwfm2_lcd_allinfo_stock
    mov     w0, #1
    ret
.Lwfm2_lcd_allinfo_stock:
    ldrb    w0, [x0, x1]
    ret
.size wfm2_lcd_allinfo_disp_hook, . - wfm2_lcd_allinfo_disp_hook

/* 2e. Hook at 0x02156e40 (B): EVF DISP All-Info visibility column (Still + Movie + Fallback).
 *     All 3 EVF switch tables converge at 0x02156e40 with x0 = 0x425ebb8 and x1 = sxtw(w1).
 *     Widget 5 is No269_Digitallevel; apid 0x081d == 1 (On).
 */
.section .text.wfm2_evf_allinfo_disp_hook, "ax", %progbits
.balign 4
.global wfm2_evf_allinfo_disp_hook
.type wfm2_evf_allinfo_disp_hook, %function
wfm2_evf_allinfo_disp_hook:
    cmp     w1, #5
    b.ne    .Lwfm2_evf_allinfo_stock
    adrp    x9, wfm2_native_081d_val
    ldr     w9, [x9, :lo12:wfm2_native_081d_val]
    cmp     w9, #1
    b.ne    .Lwfm2_evf_allinfo_stock
    mov     w0, #1
    ret
.Lwfm2_evf_allinfo_stock:
    lsl     x1, x1, #3
    ldrb    w0, [x0, x1]
    ret
.size wfm2_evf_allinfo_disp_hook, . - wfm2_evf_allinfo_disp_hook

/* 2f. Hook at 0x021461d8 (B): LCD DISP No-Info visibility column (Still + Movie + Fallback).
 *     All 3 LCD switch tables converge at 0x021461d8 with x0 = 0x4257b08 and
 *     x1 = sxtw(widget_id) * 5. Widget 6 (No242_Digitallevel) has x1 == 30.
 */
.section .text.wfm2_lcd_noinfo_disp_hook, "ax", %progbits
.balign 4
.global wfm2_lcd_noinfo_disp_hook
.type wfm2_lcd_noinfo_disp_hook, %function
wfm2_lcd_noinfo_disp_hook:
    cmp     x1, #30
    b.ne    .Lwfm2_lcd_noinfo_stock
    adrp    x9, wfm2_native_081d_val
    ldr     w9, [x9, :lo12:wfm2_native_081d_val]
    cmp     w9, #1
    b.ne    .Lwfm2_lcd_noinfo_stock
    mov     w0, #1
    ret
.Lwfm2_lcd_noinfo_stock:
    add     x1, x0, x1
    ldrb    w0, [x1, #1]
    ret
.size wfm2_lcd_noinfo_disp_hook, . - wfm2_lcd_noinfo_disp_hook

/* 2g. Hook at 0x02156e4c (B): EVF DISP No-Info visibility column (Still + Movie + Fallback).
 *     All 3 EVF switch tables converge at 0x02156e4c with x0 = 0x425ebb8 and x1 = sxtw(w1).
 *     Widget 5 is No269_Digitallevel; apid 0x081d == 1 (On).
 */
.section .text.wfm2_evf_noinfo_disp_hook, "ax", %progbits
.balign 4
.global wfm2_evf_noinfo_disp_hook
.type wfm2_evf_noinfo_disp_hook, %function
wfm2_evf_noinfo_disp_hook:
    cmp     w1, #5
    b.ne    .Lwfm2_evf_noinfo_stock
    adrp    x9, wfm2_native_081d_val
    ldr     w9, [x9, :lo12:wfm2_native_081d_val]
    cmp     w9, #1
    b.ne    .Lwfm2_evf_noinfo_stock
    mov     w0, #1
    ret
.Lwfm2_evf_noinfo_stock:
    add     x1, x0, x1, lsl #3
    ldrb    w0, [x1, #1]
    ret
.size wfm2_evf_noinfo_disp_hook, . - wfm2_evf_noinfo_disp_hook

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
