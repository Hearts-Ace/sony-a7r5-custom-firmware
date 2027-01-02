#ifndef R5_FILTER_FILE_H
#define R5_FILTER_FILE_H
#include <stdint.h>
#include <stddef.h>
#define R5F_HEADER 128u
#define R5F_TOC_ENTRY 32u
#define R5F_RECORD 1232u
#define R5F_PREVIEW_RECORD 2368u
#define R5F_GRID_RECORD 1224u
#define R5F_SLOTS 30u
#define R5F_MASK 0x3fffffffu
#define R5F_SLOT_HAS_MLUT 1u
#define R5F_SLOT_HAS_PREVIEW 2u
#define R5F_SLOT_HAS_GRID 4u
#define R5F_SLOT_FLAGS_MASK (R5F_SLOT_HAS_MLUT | R5F_SLOT_HAS_PREVIEW | R5F_SLOT_HAS_GRID)
#define R5F_MLUT_RAW 29478u
#define R5F_MLUT_DISK 29480u
#define R5F_PREVIEW_WIRE 1140u
#define R5F_MAX (R5F_HEADER + R5F_SLOTS*R5F_TOC_ENTRY + R5F_SLOTS*(R5F_RECORD + R5F_PREVIEW_RECORD + R5F_MLUT_DISK))
#define R5F_COMPACT 2392u
struct r5f_entry {
    uint32_t offset, crc;
    uint32_t mlut_offset, mlut_crc, flags;
    uint32_t aux_offset;
    char short_name[24], full_name[64];
};
/* Only names, offsets, flags and checksums survive boot. No color or MLUT data. */
struct r5f_index {
    uint8_t header[R5F_HEADER];
    uint32_t mask;
    struct r5f_entry entry[R5F_SLOTS];
};
struct r5f_reader {
    void *context;
    /* Exact-position read; returns 0 and actual bytes, including EOF. */
    int (*read_at)(void *,uint32_t,uint8_t *,size_t,size_t *);
};
uint32_t r5f_crc(const uint8_t *,size_t);
uint32_t r5f_crc_update(uint32_t,const uint8_t *,size_t);
int r5f_index_bytes(const uint8_t *,size_t,struct r5f_index *);
/* Streaming reader-based indexer. verify_all=0 reads only header/TOC/names (<4 KiB);
 * verify_all=1 performs full file CRC32, ISP/Preview/Grid record and MLUT CRC32 validation. */
int r5f_index_reader(const struct r5f_reader *,struct r5f_index *,int verify_all);
/* Validate indexed identity and only the selected slot's records. Builds 2392 B CP wire
 * compact payload (Final ISP + Preview/Classic 5x9x9 grid + dual_preview flag at byte 2391)
 * and, when HAS_PREVIEW and preview_out!=NULL, populates 1140 B Preview ISP wire payload. */
int r5f_read_one(const struct r5f_reader *,const struct r5f_index *,unsigned,
                uint8_t compact[R5F_COMPACT],uint8_t preview_out[R5F_PREVIEW_WIRE]);
/* Validate indexed identity and read the selected slot's 29,478 B compact Q13 MLUT. */
int r5f_read_mlut(const struct r5f_reader *,const struct r5f_index *,unsigned,
                  uint8_t mlut[R5F_MLUT_RAW]);
/* Empty SD file is the deliberate clear action, represented by this canonical
 * R5CUST5 header on eMMC. */
void r5f_empty(uint8_t [R5F_HEADER]);
#endif
