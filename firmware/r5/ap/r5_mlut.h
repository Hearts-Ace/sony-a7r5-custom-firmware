#ifndef R5_MLUT_H
#define R5_MLUT_H

#include <stddef.h>
#include <stdint.h>
#include "r5_mlut_proto.h"

#define R5_MLUT_COMPACT_POINTS 4913u  /* 17 * 17 * 17 */
#define R5_MLUT_COMPACT_BYTES  29478u /* 4913 * 3 * sizeof(uint16_t) */

/* Native menu 0x63a: Video PP MLUT Output Mode (拍摄 -> 颜色/色调, below 自定义滤镜). */
#define R5_MLUT_VIDEO_MENU_ID        0x63au
#define R5_MLUT_VIDEO_ROW_FIRST      0x1688u
#define R5_MLUT_VIDEO_ROW_COUNT      2u
#define R5_MLUT_VIDEO_TITLE_RESOURCE 0x02ff4720u
#define R5_MLUT_VIDEO_NAME_RESOURCE  0x02ff4721u /* +0=仅预览, +1=烧录视频 */
#define R5_MLUT_VIDEO_HELP_RESOURCE  0x02ff4723u
#define R5_MLUT_VIDEO_PREVIEW_ONLY   0u          /* Safe default under PP: clean Log rec, LUT preview */
#define R5_MLUT_VIDEO_BURN_IN        1u          /* Bake 17^3 MLUT into recorded PP video */

extern unsigned char r5_mlut_video_menu_descriptor[0xc0];

/* Pure helpers (host-testable without camera IO, -mgeneral-regs-only safe). */
uint32_t r5_mlut_crc32(const uint8_t *p, size_t n);
/* Expand 29,478 B compact Q13 17^3 LUT (b outer, g mid, r inner, little-endian u16 RGB)
 * into 48,000 B Sony VFX L3D 8-subbank SRAM layout. Returns 0 on success. */
int r5_mlut_expand_q13_to_sram(const uint8_t *compact_29478, uint8_t *sram_48000);

/* Native menu integration hooks (UI thread, zero IO). */
void r5_mlut_video_menu_register_extra(void *m);
void r5_mlut_video_rows_register_extra(void *m);
unsigned r5_mlut_video_menu_row_available(unsigned id);
const char *r5_mlut_video_menu_text(unsigned id);
unsigned r5_mlut_video_menu_gui_changed(void);
unsigned r5_mlut_video_menu_selected(void);
void r5_mlut_video_menu_stage(unsigned raw);
int r5_mlut_video_menu_commit(unsigned alias);
int r5_mlut_video_menu_blocked(void);

/* Boot / worker helpers for persisted Video PP LUT mode. */
void r5_mlut_video_init_mode(unsigned mode);
unsigned r5_mlut_video_preview_only(void);
int r5_mlut_video_consume_cfg_dirty(unsigned *out_mode);
void r5_mlut_video_mark_cfg_dirty(void);

/* Runtime IPC senders (called exclusively from r5_filter_service worker thread). */
int r5_mlut_send_off(void);
/* Stream 48,000 B SRAM via 60x800 B MLUT_OP_CHUNK + MLUT_OP_SET_MODE(USER, monitor_only).
 * should_abort(ctx) is polled every 4 chunks; returning non-zero aborts immediately.
 * Returns 0 on success, 1 on abort, -1 on transport error. */
int r5_mlut_push_sram(const uint8_t *sram_48000, uint32_t sram_crc, uint32_t monitor_only,
                      int (*should_abort)(void *), void *ctx);
/* Update Movie monitor-only policy (0=burn-in all ports, 1=bypass Port 0) without re-upload. */
int r5_mlut_send_policy(uint32_t monitor_only);

int r5_mlut_inbound(const uint8_t *p, uint32_t source);
#ifdef R5_MLUT_DIAG_HELP
/* 5.07 read-only VPH/VFX diagnostics in display calibration help. */
void r5_mlut_poll_stat(uint64_t now_ms, uint32_t active);
const char *r5_mlut_diag_line(void);
#endif

#endif
