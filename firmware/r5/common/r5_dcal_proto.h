#ifndef R5_DCAL_PROTO_H
#define R5_DCAL_PROTO_H

#include <stdint.h>

/* 864-byte 'DCL3' v3 Display Color Calibration file format (R5 4.86+, breaks DCL2 v2).
 * Full BIONZ XR VPH P1 LCD color/CABC pipeline control:
 *   - RGB Gain (0xba6128), 3x3 MTX2 (0xba617a), 49x3 Gamma (0xba627a)
 *   - 32B dual 4-quadrant YCbCr chroma matrix (0xba578c)
 *   - 1+8B nonlinear enhancer (0xba58f8 / 0xba590e)
 *   - ILI7807 MIPI DSI DCS 0x55 override (0x7055e2)
 *   - VPH P1 on-chip CABC engine (0xf42a7200/7208/7214 via 0xba5e86/0xba5f68/0xba5f2e)
 *   - VPH P1 CABC sub-block (0xf42a7204/7210 via 0xba5e9c/0xba5eb2)
 *   - VPH P1 YCbCr->RGB 3x3 s11 matrix (0xf42a7190..71a0 via 0xba5968) */
#define DCAL_FILE_MAGIC        0x334C4344u /* "DCL3" little-endian (strictly rejects DCL1/DCL2) */
#define DCAL_FILE_VERSION      3u
#define DCAL_FILE_SIZE         864u
#define DCAL_PROFILE_SIZE      416u

/* Per-display calibration flags (VPH P1 + ILI7807 hardware-verified semantics). */
#define DCAL_F_ENABLE          (1u << 0)  /* Master enable for this display */
#define DCAL_F_MTX2            (1u << 1)  /* Apply 3x3 RGB Q9 matrix (512 = 1.0x) */
#define DCAL_F_GAMMA_DIRECT    (1u << 2)  /* Apply calibrated 49x3 11-bit Gamma directly */
#define DCAL_F_GAMMA_SCALE     (1u << 3)  /* Scale Sony brightness-dependent Gamma by cal/1024 */
#define DCAL_F_GAIN            (1u << 4)  /* Multiply Sony factory (R,G,B) gain by gain_q8/256 */
#define DCAL_F_BYPASS          (1u << 5)  /* Temporary raw bypass */
#define DCAL_F_CHROMA4Q_BYPASS (1u << 6)  /* Force VPH P1 0xba578c 4-quadrant YCbCr chroma to unity (0x40x8+0x00x8 x2) */
#define DCAL_F_CHROMA4Q_CUSTOM (1u << 7)  /* Write custom chroma4q[32] to VPH P1 0xba578c */
#define DCAL_F_ENH8_BYPASS     (1u << 8)  /* Force VPH P1 0xba58f8 enable=0 & 0xba590e all-zero */
#define DCAL_F_ENH8_CUSTOM     (1u << 9)  /* Write custom enh_en + enh8[8] to VPH P1 0xba58f8/0xba590e */
#define DCAL_F_DSI_WRCABC      (1u << 10) /* Send MIPI DSI DCS 15 00 55 <dsi_wrcabc> to ILI7807 via 0x7055e2 */
#define DCAL_F_VPH_CABC_BYPASS (1u << 11) /* Force VPH P1 on-chip CABC OFF (en=0, mode=0, p4={0,0,0x10,0x20}) */
#define DCAL_F_VPH_CABC_CUSTOM (1u << 12) /* Write custom vph_cabc_en / vph_cabc_mode / vph_cabc_p4[4] */
#define DCAL_F_VPH_CABC_SUB    (1u << 13) /* Write custom vph_cabc_sub_en (0xba5e9c) + thr/p4 (0xba5eb2) */
#define DCAL_F_YCC2RGB_BT709   (1u << 14) /* Force VPH P1 0xba5968 YCbCr->RGB matrix to exact BT.709 */
#define DCAL_F_YCC2RGB_CUSTOM  (1u << 15) /* Write custom 9x s11 ycc2rgb[9] to VPH P1 0xba5968 */
#define DCAL_F_VALID_MASK      0xffffu

/* AP -> CP atomic LCD calibration push over native 0xE7 IPC channel. */
#define DCAL_IPC_TAG           0xe7u
#define DCAL_IPC_VER           3u
#define DCAL_OP_SET_LCD        1u          /* AP -> CP, 432 bytes (16B hdr + 416B lcd profile) */
#define DCAL_SET_LCD_LEN       432u

struct r5_dcal_profile {
    uint32_t flags;              /* +0   DCAL_F_* bitmask */
    uint16_t gain_q8[3];         /* +4   R, G, B in Q8 (1..512, 256 = 1.0x) */
    int16_t  mtx2[9];            /* +10  3x3 RGB row-major in Q9 (-1024..1023, 512 = 1.0x) */
    uint16_t gamma[3][49];       /* +28  R, G, B x 49 pts (0..2047 direct or Q10 1024=1.0 scale) */
    uint16_t pad0;               /* +322 */
    char     name[16];           /* +324 */
    uint8_t  chroma4q[32];       /* +340 Dual 4-quadrant YCbCr chroma matrix (0xba578c) */
    uint8_t  enh_en;             /* +372 Nonlinear enhancer enable (0xba58f8, 0 or 1) */
    uint8_t  enh8[8];            /* +373 Nonlinear enhancer 8-byte params (0xba590e) */
    uint8_t  dsi_wrcabc;         /* +381 ILI7807 DCS 0x55 (WRCABC/CE) value (0x00 = off) */
    uint8_t  vph_cabc_en;        /* +382 VPH P1 0xf42a7200 b0 (0=OFF, 1=ON) via 0xba5e86 */
    uint8_t  vph_cabc_mode;      /* +383 VPH P1 0xf42a7208 b0..2 (0..7) via 0xba5f68 */
    uint8_t  vph_cabc_p4[4];     /* +384 VPH P1 0xf42a7208/7214 ([0]:0..7, [1..3]:0..63) via 0xba5f2e */
    uint8_t  vph_cabc_sub_en;    /* +388 VPH P1 0xf42a7210 b0 (0 or 1) via 0xba5e9c */
    uint8_t  vph_cabc_sub_p4[4]; /* +389 VPH P1 0xf42a7210 ([0..1]:0..7, [2..3]:0..3) via 0xba5eb2[2..5] */
    uint8_t  pad1;               /* +393 */
    uint16_t vph_cabc_sub_thr;   /* +394 VPH P1 0xf42a7204 b0..8 (0..511) via 0xba5eb2[0..1] */
    int16_t  ycc2rgb[9];         /* +396 VPH P1 0xf42a7190..71a0 9x s11 (-1024..1023, Q8=256) via 0xba5968 */
    uint8_t  pad2[2];            /* +414 */
};

struct r5_dcal_file {
    uint32_t              magic;         /* DCAL_FILE_MAGIC ('DCL3') */
    uint32_t              version;       /* DCAL_FILE_VERSION (3) */
    uint32_t              size;          /* DCAL_FILE_SIZE (864) */
    uint32_t              crc32;         /* IEEE CRC32 over bytes [16..864) */
    uint32_t              master_enable; /* 0 = disabled, 1 = active */
    uint32_t              reserved[3];
    struct r5_dcal_profile lcd;          /* Logical display 0 (LCD) */
    struct r5_dcal_profile evf;          /* Logical display 2 (EVF: ignored, 100% factory passthrough) */
};

_Static_assert(sizeof(struct r5_dcal_profile) == DCAL_PROFILE_SIZE, "r5_dcal_profile size mismatch");
_Static_assert(sizeof(struct r5_dcal_file) == DCAL_FILE_SIZE, "r5_dcal_file size mismatch");
_Static_assert(__builtin_offsetof(struct r5_dcal_profile, vph_cabc_en) == 382u, "vph_cabc_en offset");
_Static_assert(__builtin_offsetof(struct r5_dcal_profile, vph_cabc_sub_thr) == 394u, "vph_cabc_sub_thr offset");
_Static_assert(__builtin_offsetof(struct r5_dcal_profile, ycc2rgb) == 396u, "ycc2rgb offset");

#endif
