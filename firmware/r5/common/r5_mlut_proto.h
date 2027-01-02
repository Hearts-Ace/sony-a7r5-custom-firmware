#ifndef R5_MLUT_PROTO_H
#define R5_MLUT_PROTO_H

#include <stdint.h>

/* 5.26 Dual-Track Post-5x9x9 17x17x17 VFX MLUT 3D-LUT protocol & file format ('MLT1').
 * Photo LiveView (LCD 60Hz, EVF 60Hz/120Hz, AF, magnifier) stays 100% on Sony's
 * factory display pipeline using each filter's dedicated Preview ISP + 5x9x9 grid.
 * Still Capture (JPEG/HEIF) and Movie/S&Q (EE + REC) run the Capture/Final smooth
 * front-end + native VFX hardware 17^3 MLUT (zero VDF/DMM/RC photo redraw).
 * STAT_REPLY (64 B):
 *   +0x03 flags: bit0 boot, bit1 enabled, bit2 lut_ready, bit3 dma_inflight,
 *                bit4 dcal_active, bit5 fault, bit6 monitor_only, bit7 cap_busy_errors
 *   +0x08 movie StartMulti attempts (lv_attempt)
 *   +0x10 still capture MLUT frames applied (diag_apply_cnt)
 *   +0x1c movie MLUT frames applied (lv_applied)
 *   +0x20 accepted SET_MODE/SET_POLICY sequence (commit_seq)
 *   +0x24 low 16: still capture bypass count (cap_bypass)
 *   +0x3c movie VFX status nibbles: reason | (ports << 4) | (bits << 8) | (apply_ports << 12). */
#define MLUT_FILE_MAGIC        0x31544c4du /* "MLT1" little-endian */
#define MLUT_FILE_VERSION      1u
#define MLUT_SRAM_BYTES        0xbb80u     /* 48,000 B = 3 ch x 8 subbanks x 500 u32 */
#define MLUT_SRAM_WORDS        0x2ee0u     /* 12,000 u32 words */
#define MLUT_FILE_HEADER_SIZE  32u
#define MLUT_FILE_SIZE         (MLUT_FILE_HEADER_SIZE + MLUT_SRAM_BYTES) /* 48,032 B */

/* Operating modes (menu 0x63a rows 0..2). */
#define MLUT_MODE_OFF          0u /* Cold-boot safe default: 100% factory bypass */
#define MLUT_MODE_USER         1u /* Imported user 17^3/33^3/65^3 .cube or MLUT.BIN */
#define MLUT_MODE_TEST         2u /* Built-in smooth warm-cinema test 17^3 LUT (volatile) */

/* AP -> CP IPC messages over existing 0xe7 channel (disambiguated by magic 'MLT1'). */
#define MLUT_IPC_TAG           0xe7u
#define MLUT_IPC_VER           1u
#define MLUT_OP_SET_MODE       1u          /* 32 B: set mode (OFF / USER / TEST) + policy flags */
#define MLUT_OP_CHUNK          2u          /* 24 + len B: upload SRAM slice (len <= 800) */
#define MLUT_OP_QUERY_STAT     3u          /* 16 B: AP -> CP telemetry poll */
#define MLUT_OP_SET_POLICY     4u          /* 32 B: update Movie monitor-only policy without re-upload */
#define MLUT_OP_STAT_REPLY     0x83u       /* 64 B: CP -> AP telemetry snapshot */
#define MLUT_FLAG_MONITOR_ONLY (1u << 0)   /* Movie REC bypasses Port 0 (clean Log rec), applies Ports 1..3 */
#define MLUT_SET_MODE_LEN      32u
#define MLUT_CHUNK_HDR_LEN     24u
#define MLUT_CHUNK_MAX_DATA    800u        /* 60 chunks x 800 B = 48,000 B exactly */
#define MLUT_QUERY_STAT_LEN    16u
#define MLUT_STAT_REPLY_LEN    64u

/* File header layout (32 bytes, little-endian):
 *   +0x00 u32 magic      = MLUT_FILE_MAGIC ('MLT1')
 *   +0x04 u32 version    = MLUT_FILE_VERSION (1)
 *   +0x08 u32 sram_bytes = MLUT_SRAM_BYTES (48000)
 *   +0x0c u32 crc32      = IEEE CRC32 over SRAM payload bytes [32..48032)
 *   +0x10 char name[16]  = NUL-terminated ASCII label (optional)
 *
 * Wire packet MLUT_OP_SET_MODE (32 bytes):
 *   +0x00 u8  tag        = MLUT_IPC_TAG (0xe7)
 *   +0x01 u8  ver        = MLUT_IPC_VER (1)
 *   +0x02 u8  op         = MLUT_OP_SET_MODE (1)
 *   +0x03 u8  mode       = MLUT_MODE_* (0..2)
 *   +0x04 u32 magic      = MLUT_FILE_MAGIC ('MLT1')
 *   +0x08 u32 seq        = monotonic AP sync sequence
 *   +0x0c u32 fnv        = FNV-1a over packet with bytes [12..16) zeroed
 *   +0x10 u32 lut_crc    = IEEE CRC32 of uploaded 48,000 B SRAM (for USER mode)
 *   +0x14 u32 lut_bytes  = MLUT_SRAM_BYTES (for USER mode) or 0
 *   +0x18 u32 flags      = reserved (0)
 *   +0x1c u32 reserved   = 0
 *
 * Wire packet MLUT_OP_CHUNK (24 + chunk_len bytes):
 *   +0x00 u8  tag        = MLUT_IPC_TAG (0xe7)
 *   +0x01 u8  ver        = MLUT_IPC_VER (1)
 *   +0x02 u8  op         = MLUT_OP_CHUNK (2)
 *   +0x03 u8  reserved   = 0
 *   +0x04 u32 magic      = MLUT_FILE_MAGIC ('MLT1')
 *   +0x08 u32 seq        = upload generation token
 *   +0x0c u32 fnv        = FNV-1a over packet with bytes [12..16) zeroed
 *   +0x10 u32 offset     = byte offset in [0, 48000), 4-byte aligned
 *   +0x14 u32 chunk_len  = bytes in [4, 800], 4-byte aligned, offset+chunk_len <= 48000
 *   +0x18 u8  data[chunk_len]
 */

#endif
