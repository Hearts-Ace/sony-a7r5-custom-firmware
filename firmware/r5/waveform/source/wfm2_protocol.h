#ifndef WFM2_PROTOCOL_H
#define WFM2_PROTOCOL_H

#include <stdint.h>

#define WFM2_MAGIC          0x334d4657u /* "WFM3" little-endian */
#define WFM2_COLS           48u         /* Full hardware OPD max width (16:9 1:1, 3:2/4:3/1:1 Q5 resampled) */
#define WFM2_BINS           45u         /* 0..44: exact 2 px/bin on plot_h=89, 0/25/50/75/100 -> 0/11/22/33/44 */
#define WFM2_MAX_ROWS       30u         /* Hardware OPD y_size upper bound */
#define WFM2_COL_BYTES      10u         /* 80 bits >= WFM2_MAX_ROWS + (WFM2_BINS - 1) = 74 bits */
#define WFM2_MASK_BYTES     6u          /* 48 bits: 1 bit per column */
#define WFM2_NOTIFY_AUX_CAP 768u /* fp + 0x10a .. fp + 0x409 in 0x40a packet */

/* Header flags */
#define WFM2_FLAG_VALID          0x01u /* Fresh valid OPD metering frame */
#define WFM2_FLAG_CLIP_HI        0x02u /* Any column clipped (ire >= 100 or raw_dom >= 4090) */
#define WFM2_FLAG_CRUSH_LO       0x04u /* Any column crushed <= 2% IRE */
#define WFM2_FLAG_HMAP_CLIP      0x08u /* Reserved (0: hmap bitfield unconfirmed) */
#define WFM2_FLAG_ASPECT_CROPPED 0x10u /* Software ROI crop active on smap (target aspect != physical smap base) */

/* Active crop / display aspect ratio IDs carried in wfm2_wire_frame.aspect_id */
#define WFM2_ASPECT_3_2          0u /* Native 3:2 (default) */
#define WFM2_ASPECT_4_3          1u /* Native 4:3 */
#define WFM2_ASPECT_16_9         2u /* Native 16:9 (still & movie/S&Q) */
#define WFM2_ASPECT_1_1          3u /* Native 1:1 */
#define WFM2_ASPECT_1_618        4u /* Custom 1.618:1 (809/500) */
#define WFM2_ASPECT_2_39         5u /* Custom 2.39:1 (239/100) */
#define WFM2_ASPECT_5_4          6u /* Custom 5:4 (5/4) */
#define WFM2_ASPECT_1_85         7u /* Custom 1.85:1 (37/20) */
#define WFM2_ASPECT_COUNT        8u

/* Screen UI orientation IDs carried in wfm2_wire_frame.orient and AP->CP WFMO packet */
#define WFM2_ORIENT_LANDSCAPE      0u /* Horizontal UI: screen L->R = sensor x0 -> x1-1 */
#define WFM2_ORIENT_PORTRAIT_CW90  1u /* Vertical UI ((dir==1)!=(map==4)): screen L->R = sensor y1-1 -> y0 */
#define WFM2_ORIENT_PORTRAIT_CCW90 2u /* Vertical UI ((dir==2)!=(map==4)): screen L->R = sensor y0 -> y1-1 */
#define WFM2_ORIENT_COUNT          3u

/* AP -> CP 12-byte one-way orientation & enable sync packet on CP_QUEUE (0x90030001, src 0x80020002) */
#define WFM2_IPC_AP_SRC            0x80020002u
#define WFM2_IPC_CP_QUEUE          0x90030001u
#define WFM2_IPC_ORIENT_TAG        0xe8u
#define WFM2_IPC_ORIENT_VER        1u
#define WFM2_IPC_ORIENT_MAGIC      0x4f4d4657u /* "WFMO" little-endian */
#define WFM2_IPC_ORIENT_XOR        0x5au
#define WFM2_IPC_ORIENT_LEN        12u
#define WFM2_IPC_DISABLE_BIT       0x80u       /* Bit 7 of msg[2]: 1 = Waveform Off (CP bypass), 0 = On */

/* 4.79 Per-Lens WB Calibration 0xE7 IPC constants (mirrors common/r5_lenswb_proto.h) */
#define LWB_MAGIC                  0x4342574Cu /* "LWBC" little-endian */
#define LWB_IPC_TAG                0xe7u
#define LWB_IPC_VER                1u
#define LWB_OP_LENS_NOTIFY         1u
#define LWB_OP_SET_WB              2u
#define LWB_OP_QUERY_LENS          3u
#define LWB_NOTIFY_LEN             80u
#define LWB_SET_WB_LEN             24u
#define LWB_QUERY_LEN              16u
#define LWB_NAME_LEN               64u
#define LWB_GAIN_MIN               180u
#define LWB_GAIN_MAX               350u

/* Packed in 0x210c200d tail starting at +0x10a (only 2-byte alignment guaranteed). */
struct __attribute__((packed)) wfm2_wire_frame {
    uint32_t magic;                                 /* 0x000: WFM2_MAGIC ("WFM3") */
    uint16_t seq;                                   /* 0x004: monotonic frame counter */
    uint8_t  cols;                                  /* 0x006: WFM2_COLS (48) */
    uint8_t  bins;                                  /* 0x007: WFM2_BINS (45) */
    uint8_t  flags;                                 /* 0x008: WFM2_FLAG_* */
    uint8_t  active_rows;                           /* 0x009: active vertical metering rows (1..30) */
    uint8_t  col_start;                             /* 0x00a: active start col (0..47) */
    uint8_t  col_end;                               /* 0x00b: active end col exclusive (1..48) */
    uint8_t  peak_ire;                              /* 0x00c: frame peak IRE (0..100) */
    uint8_t  floor_ire;                             /* 0x00d: frame floor IRE (0..100) */
    uint8_t  aspect_id;                             /* 0x00e: WFM2_ASPECT_* (0..7) */
    uint8_t  orient;                                /* 0x00f: WFM2_ORIENT_* (0..2) */
    uint8_t  clip_mask[WFM2_MASK_BYTES];            /* 0x010..0x015: bit c = col c clip alert */
    uint8_t  crush_mask[WFM2_MASK_BYTES];           /* 0x016..0x01b: bit c = col c crush alert */
    uint8_t  col_stream[WFM2_COLS][WFM2_COL_BYTES]; /* 0x01c..0x1fb: 48 x 10B LSB-first Stars-and-Bars */
};

_Static_assert(sizeof(struct wfm2_wire_frame) == 508u, "WFM3 Plan-B wire frame must be 508 bytes");
_Static_assert(__builtin_offsetof(struct wfm2_wire_frame, aspect_id) == 0x0eu, "aspect_id offset must be 0x0e");
_Static_assert(__builtin_offsetof(struct wfm2_wire_frame, orient) == 0x0fu, "orient offset must be 0x0f");
_Static_assert(sizeof(struct wfm2_wire_frame) <= WFM2_NOTIFY_AUX_CAP, "WFM3 wire frame exceeds 768B notify tail");
_Static_assert(WFM2_MAX_ROWS + (WFM2_BINS - 1u) <= WFM2_COL_BYTES * 8u,
               "Stars-and-Bars column stream capacity insufficient");
_Static_assert(WFM2_MASK_BYTES * 8u >= WFM2_COLS, "Column alert mask must cover all columns");

#endif
