#ifndef R5_MLUT_PROTO_H
#define R5_MLUT_PROTO_H

#include <stdint.h>

/* 4.86 Post-5x9x9 17x17x17 VFX MLUT 3D-LUT protocol & file format ('MLT1').
 * 5.07 applies the same hardware MLUT in photo preview, still capture,
 * 1080p movie monitoring and eligible native UHD REC memory outputs.
 * The 1600x904 eSRAM path submits a private matching DCE surface.
 * +8 counts native photo LiveView and REC StartMulti attempts.
 * STAT_REPLY: LCD and EVF each have three u32 fields (frames, address
 * matches, DCD/rate/word/bank nibbles) at +0x10 and +0x28 respectively.
 * In 5.18 the LCD count is low 24 bits. +0x13 holds sticky diagnostics
 * since SET_MODE: bits 0/1 0x5400 remapped/refused, 2..4 LCD and 5..7 EVF
 * inputs seen (1600x904, 1600x488, other). Latest dimensions remain below.
 * +0x32/33: latest decode attempt, SRCD-DSP/SRC respectively. 0 unused,
 * 1 OK, 10+acquire rc, 26 caps, 27/28 read/write target, 30+arb rc,
 * 50+Copy rc, 70+IRQ status, 90 timeout, 91 cancel, 92 release failure.
 * +0x1c successful LV groups, +0x20 accepted SET_MODE sequence,
 * +0x24: low 16 capture bypass count, 4-bit last failure, 4-bit output count.
 * +0x27: sticky SK flags. 0x10 late Pin detected (5.19),
 * 0x20 redisplay, 0x40 private P1 frame withheld
 * before geometry setup, 0x80 P1 rejected an in-pool address at the setter.
 * +0x34/+0x38 LCD/EVF dimensions,
 * +0x3c nibbles from low to high: LV reason, ports, channels, command low byte,
 * eSRAM reason, eSRAM submissions low byte (+0x1a holds upper 16 bits). Flag bits 5/7 are DMA/capture busy errors. */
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
#define MLUT_OP_SET_MODE       1u          /* 32 B: set mode (OFF / USER / TEST) */
#define MLUT_OP_CHUNK          2u          /* 24 + len B: upload SRAM slice (len <= 800) */
#define MLUT_OP_QUERY_STAT     3u          /* 16 B: AP -> CP telemetry poll */
#define MLUT_OP_STAT_REPLY     0x83u       /* 64 B: CP -> AP telemetry snapshot */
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
