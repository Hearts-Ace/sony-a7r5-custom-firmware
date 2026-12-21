#ifndef R5_DCAL_PROTO_H
#define R5_DCAL_PROTO_H

#include <stdint.h>

/* 800-byte 'DCL2' v2 Display Color Calibration file format (R5 4.82).
 * Extends 4.81 (Gain + MTX2 + 49x3 Gamma) with VPH P1 32B dual 4-quadrant YCbCr
 * chroma matrix (0xba578c), VPH P1 1+8B nonlinear enhancer (0xba58f8/0xba590e),
 * and ILI7807 MIPI DSI DCS 0x55 (WRCABC/CE) override via 0x7055e2. */
#define DCAL_FILE_MAGIC        0x324C4344u /* "DCL2" little-endian */
#define DCAL_FILE_VERSION      2u
#define DCAL_FILE_SIZE         800u
#define DCAL_PROFILE_SIZE      384u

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
#define DCAL_F_VALID_MASK      0x7ffu

/* AP -> CP atomic LCD calibration push over native 0xE7 IPC channel. */
#define DCAL_IPC_TAG           0xe7u
#define DCAL_IPC_VER           2u
#define DCAL_OP_SET_LCD        1u          /* AP -> CP, 400 bytes (16B hdr + 384B lcd profile) */
#define DCAL_SET_LCD_LEN       400u

struct r5_dcal_profile {
    uint32_t flags;         /* +0   DCAL_F_* bitmask */
    uint16_t gain_q8[3];    /* +4   R, G, B in Q8 (1..512, 256 = 1.0x) */
    int16_t  mtx2[9];       /* +10  3x3 RGB row-major in Q9 (-1024..1023, 512 = 1.0x) */
    uint16_t gamma[3][49];  /* +28  R, G, B x 49 pts (0..2047 direct or Q10 1024=1.0 scale) */
    uint16_t pad0;          /* +322 */
    char     name[16];      /* +324 */
    uint8_t  chroma4q[32];  /* +340 Dual 4-quadrant YCbCr chroma matrix (0xba578c) */
    uint8_t  enh_en;        /* +372 Nonlinear enhancer enable (0xba58f8, 0 or 1) */
    uint8_t  enh8[8];       /* +373 Nonlinear enhancer 8-byte params (0xba590e) */
    uint8_t  dsi_wrcabc;    /* +381 ILI7807 DCS 0x55 (WRCABC/CE) value (0x00 = off) */
    uint8_t  pad1[2];       /* +382 */
};

struct r5_dcal_file {
    uint32_t              magic;         /* DCAL_FILE_MAGIC ('DCL2') */
    uint32_t              version;       /* DCAL_FILE_VERSION (2) */
    uint32_t              size;          /* DCAL_FILE_SIZE (800) */
    uint32_t              crc32;         /* IEEE CRC32 over bytes [16..800) */
    uint32_t              master_enable; /* 0 = disabled, 1 = active */
    uint32_t              reserved[3];
    struct r5_dcal_profile lcd;          /* Logical display 0 (LCD) */
    struct r5_dcal_profile evf;          /* Logical display 2 (EVF: ignored on R5 4.82, factory passthrough) */
};

_Static_assert(sizeof(struct r5_dcal_profile) == DCAL_PROFILE_SIZE, "r5_dcal_profile size mismatch");
_Static_assert(sizeof(struct r5_dcal_file) == DCAL_FILE_SIZE, "r5_dcal_file size mismatch");

#endif
