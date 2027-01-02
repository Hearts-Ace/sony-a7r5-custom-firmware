#ifndef R5_MLUT_H
#define R5_MLUT_H

#include <stddef.h>
#include <stdint.h>
#include "r5_mlut_proto.h"

#define R5_MLUT_COMPACT_POINTS 4913u  /* 17 * 17 * 17 */
#define R5_MLUT_COMPACT_BYTES  29478u /* 4913 * 3 * sizeof(uint16_t) */

/* Pure helpers (host-testable without camera IO, -mgeneral-regs-only safe). */
uint32_t r5_mlut_crc32(const uint8_t *p, size_t n);
/* Expand 29,478 B compact Q13 17^3 LUT (b outer, g mid, r inner, little-endian u16 RGB)
 * into 48,000 B Sony VFX L3D 8-subbank SRAM layout. Returns 0 on success. */
int r5_mlut_expand_q13_to_sram(const uint8_t *compact_29478, uint8_t *sram_48000);

/* Runtime IPC senders (called exclusively from r5_filter_service worker thread). */
int r5_mlut_send_off(void);
/* Stream 48,000 B SRAM via 60x800 B MLUT_OP_CHUNK + MLUT_OP_SET_MODE(USER).
 * should_abort(ctx) is polled every 4 chunks; returning non-zero aborts immediately.
 * Returns 0 on success, 1 on abort, -1 on transport error. */
int r5_mlut_push_sram(const uint8_t *sram_48000, uint32_t sram_crc,
                      int (*should_abort)(void *), void *ctx);

int r5_mlut_inbound(const uint8_t *p, uint32_t source);
#ifdef R5_MLUT_DIAG_HELP
/* 5.07 read-only VPH/VFX diagnostics in display calibration help. */
void r5_mlut_poll_stat(uint64_t now_ms, uint32_t active);
const char *r5_mlut_diag_line(void);
#endif

#endif
