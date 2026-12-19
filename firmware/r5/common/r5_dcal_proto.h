#ifndef R5_DCAL_PROTO_H
#define R5_DCAL_PROTO_H

#include <stdint.h>

/* 712-byte 'DCL2' Display Color Calibration file format (100% compatible with M4 erlla). */
#define DCAL_FILE_MAGIC        0x324C4344u /* "DCL2" little-endian */
#define DCAL_FILE_VERSION      1u
#define DCAL_FILE_SIZE         712u
#define DCAL_PROFILE_SIZE      340u

/* Per-display calibration flags (VPH P1 hardware-verified semantics). */
#define DCAL_F_ENABLE          (1u << 0) /* Master enable for this display */
#define DCAL_F_MTX2            (1u << 1) /* Apply 3x3 RGB Q9 matrix (512 = 1.0x) */
#define DCAL_F_GAMMA_DIRECT    (1u << 2) /* Apply calibrated 49x3 11-bit Gamma directly */
#define DCAL_F_GAMMA_SCALE     (1u << 3) /* Scale Sony brightness-dependent Gamma by cal/1024 */
#define DCAL_F_GAIN            (1u << 4) /* Multiply Sony factory (R,G,B) gain by gain_q8/256 */
#define DCAL_F_BYPASS          (1u << 5) /* Temporary raw bypass */

/* AP -> CP atomic LCD calibration push over native 0xE7 IPC channel. */
#define DCAL_IPC_TAG           0xe7u
#define DCAL_IPC_VER           1u
#define DCAL_OP_SET_LCD        1u          /* AP -> CP, 356 bytes (16B hdr + 340B lcd profile) */
#define DCAL_SET_LCD_LEN       356u

struct r5_dcal_profile {
    uint32_t flags;
    uint16_t gain_q8[3];    /* R, G, B in Q8 (1..512, 256 = 1.0x) */
    int16_t  mtx2[9];       /* 3x3 RGB row-major in Q9 (-1024..1023, 512 = 1.0x) */
    uint16_t gamma[3][49];  /* R, G, B x 49 pts (0..2047 direct or Q10 1024=1.0 scale) */
    uint16_t pad0;
    char     name[16];
};

struct r5_dcal_file {
    uint32_t              magic;         /* DCAL_FILE_MAGIC ('DCL2') */
    uint32_t              version;       /* DCAL_FILE_VERSION (1) */
    uint32_t              size;          /* DCAL_FILE_SIZE (712) */
    uint32_t              crc32;         /* IEEE CRC32 over bytes [16..712) */
    uint32_t              master_enable; /* 0 = disabled, 1 = active */
    uint32_t              reserved[3];
    struct r5_dcal_profile lcd;          /* Logical display 0 (LCD) */
    struct r5_dcal_profile evf;          /* Logical display 2 (EVF: ignored on R5 4.81, factory passthrough) */
};

_Static_assert(sizeof(struct r5_dcal_profile) == DCAL_PROFILE_SIZE, "r5_dcal_profile size mismatch");
_Static_assert(sizeof(struct r5_dcal_file) == DCAL_FILE_SIZE, "r5_dcal_file size mismatch");

#endif
