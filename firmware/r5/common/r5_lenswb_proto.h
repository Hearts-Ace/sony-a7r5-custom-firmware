#ifndef R5_LENSWB_PROTO_H
#define R5_LENSWB_PROTO_H

#include <stdint.h>

#define LWB_MAGIC          0x4342574Cu /* "LWBC" little-endian */
#define LWB_VERSION        1u
#define LWB_MAX_ENTRIES    10u
#define LWB_NAME_LEN       64u
#define LWB_ENTRY_SIZE     68u         /* 64B lens_model + 2B r_q8 + 2B b_q8 */
#define LWB_HEADER_SIZE    16u
#define LWB_MAX_FILE_SIZE  (LWB_HEADER_SIZE + LWB_MAX_ENTRIES * LWB_ENTRY_SIZE) /* 696 B */

#define LWB_GAIN_MIN       180u
#define LWB_GAIN_MAX       350u
#define LWB_GAIN_UNITY     256u

#define LWB_IPC_TAG        0xe7u
#define LWB_IPC_VER        1u
#define LWB_OP_LENS_NOTIFY 1u          /* CP -> AP, 80 bytes */
#define LWB_OP_SET_WB      2u          /* AP -> CP, 24 bytes */
#define LWB_OP_QUERY_LENS  3u          /* AP -> CP, 16 bytes */

#define LWB_NOTIFY_LEN     80u
#define LWB_SET_WB_LEN     24u
#define LWB_QUERY_LEN      16u

struct r5_lenswb_entry {
    char     lens_model[LWB_NAME_LEN];
    uint16_t lens_r_q8;
    uint16_t lens_b_q8;
};

struct r5_lenswb_table {
    uint32_t count;
    struct r5_lenswb_entry entries[LWB_MAX_ENTRIES];
};

#endif
