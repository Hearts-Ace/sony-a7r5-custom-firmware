/* 4.93 Post-5x9x9 Hardware VFX MLUT helper (menu-free, driven by r5_filter_runtime).
 * Expands compact 29,478 B Q13 17^3 LUT from R5CUST5 into 48,000 B Sony L3D SRAM
 * layout and streams chunks to CP over the existing 0xe7 MLT1 IPC protocol. */
#include "r5_mlut.h"
#ifndef R5_MLUT_HOST_TEST
#include "r5_runtime_session.h"
#include "r5_native_transport.h"

extern void *r5_stage411_dlsym(void *, const char *);
#endif


static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

static uint16_t get16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

uint32_t r5_mlut_crc32(const uint8_t *p, size_t n) {
    uint32_t c = ~0u;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (unsigned b = 0; b < 8u; b++)
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return ~c;
}

int r5_mlut_expand_q13_to_sram(const uint8_t *compact_29478, uint8_t *sram_48000) {
    if (!compact_29478 || !sram_48000) return -1;
    for (size_t i = 0; i < MLUT_SRAM_BYTES; i++) sram_48000[i] = 0u;
    const uint8_t *src = compact_29478;
    for (uint32_t b = 0u; b < 17u; b++) {
        for (uint32_t g = 0u; g < 17u; g++) {
            for (uint32_t r = 0u; r < 17u; r++) {
                uint16_t rv = get16(src + 0u);
                uint16_t gv = get16(src + 2u);
                uint16_t bv = get16(src + 4u);
                src += 6u;
                uint32_t sb = ((r & 1u) << 2) | ((g & 1u) << 1) | (b & 1u);
                uint32_t idx10 = (r >> 1) * 100u + (g >> 1) * 10u + (b >> 1);
                uint32_t off = sb * 1000u + idx10;
                put16(sram_48000 + (0u * 8000u + off) * 2u, rv);
                put16(sram_48000 + (1u * 8000u + off) * 2u, gv);
                put16(sram_48000 + (2u * 8000u + off) * 2u, bv);
            }
        }
    }
    return 0;
}

#ifndef R5_MLUT_HOST_TEST

static uint32_t g_mlut_seq;

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t wire_fnv(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        uint8_t b = (i >= 12u && i < 16u) ? 0u : p[i];
        h ^= b;
        h *= 16777619u;
    }
    return h;
}

static int send_pkt_retry(const uint8_t *pkt, size_t len) {
    struct timespec64 { int64_t sec, ns; };
    int (*sleep_fn)(const struct timespec64 *, struct timespec64 *) =
        (void *)r5_stage411_dlsym(0, "nanosleep");
    const struct timespec64 retry_pause = {0, 5000000};
    for (unsigned attempt = 0u; attempt < 5u; attempt++) {
        if (!r5_session_current()) return -1;
        if (r5_native_ap_send(0, pkt, len) == 0) return 0;
        if (sleep_fn) (void)sleep_fn(&retry_pause, 0);
    }
    return -1;
}

/* One sender. Only a checksummed CP commit with the same token and mode
 * can finish a transaction. Telemetry alone cannot turn a slot on. */
static uint64_t g_mlut_wait;
static int commit(const uint8_t *pkt,uint32_t seq){
    struct timespec64 { int64_t sec,ns; };
    int (*sleep_fn)(const struct timespec64 *,struct timespec64 *)=
        (void *)r5_stage411_dlsym(0,"nanosleep");
    const struct timespec64 delay={0,2000000};
    if(!sleep_fn || !seq)return -1;
    __atomic_store_n(&g_mlut_wait,((uint64_t)seq<<1)|pkt[3],__ATOMIC_RELEASE);
    if(send_pkt_retry(pkt,MLUT_SET_MODE_LEN)==0){
        for(unsigned i=0;i<100 && r5_session_current();i++){
            if(!__atomic_load_n(&g_mlut_wait,__ATOMIC_ACQUIRE))return 0;
            if(sleep_fn(&delay,0))break;
        }
    }
    __atomic_store_n(&g_mlut_wait,0,__ATOMIC_RELEASE);
    return -1;
}

int r5_mlut_send_off(void) {
    uint8_t pkt[MLUT_SET_MODE_LEN];
    for (size_t i = 0; i < MLUT_SET_MODE_LEN; i++) pkt[i] = 0u;
    pkt[0] = MLUT_IPC_TAG;
    pkt[1] = MLUT_IPC_VER;
    pkt[2] = MLUT_OP_SET_MODE;
    pkt[3] = (uint8_t)MLUT_MODE_OFF;
    put32(pkt + 4u, MLUT_FILE_MAGIC);
    put32(pkt + 8u, ++g_mlut_seq);
    put32(pkt + 12u, wire_fnv(pkt, MLUT_SET_MODE_LEN));
    return commit(pkt,g_mlut_seq);
}

int r5_mlut_push_sram(const uint8_t *sram_48000, uint32_t sram_crc,
                      int (*should_abort)(void *), void *ctx) {
    struct timespec64 { int64_t sec, ns; };
    int (*sleep_fn)(const struct timespec64 *, struct timespec64 *) =
        (void *)r5_stage411_dlsym(0, "nanosleep");
    const struct timespec64 pace = {0, 1000000};
    if (!sram_48000) return -1;
    uint32_t seq = ++g_mlut_seq;
    uint8_t chunk[MLUT_CHUNK_HDR_LEN + MLUT_CHUNK_MAX_DATA];
    unsigned burst = 0u;
    for (uint32_t off = 0u; off < MLUT_SRAM_BYTES; off += MLUT_CHUNK_MAX_DATA) {
        if ((burst & 3u) == 0u) {
            if (!r5_session_current() || (should_abort && should_abort(ctx))) return 1;
        }
        uint32_t clen = MLUT_SRAM_BYTES - off;
        if (clen > MLUT_CHUNK_MAX_DATA) clen = MLUT_CHUNK_MAX_DATA;
        chunk[0] = MLUT_IPC_TAG;
        chunk[1] = MLUT_IPC_VER;
        chunk[2] = MLUT_OP_CHUNK;
        chunk[3] = 0u;
        put32(chunk + 4u, MLUT_FILE_MAGIC);
        put32(chunk + 8u, seq);
        put32(chunk + 12u, 0u);
        put32(chunk + 16u, off);
        put32(chunk + 20u, clen);
        for (uint32_t i = 0u; i < clen; i++) {
            chunk[MLUT_CHUNK_HDR_LEN + i] = sram_48000[off + i];
        }
        put32(chunk + 12u, wire_fnv(chunk, MLUT_CHUNK_HDR_LEN + clen));
        if (send_pkt_retry(chunk, MLUT_CHUNK_HDR_LEN + clen) != 0) return -1;
        burst++;
        if ((burst & 3u) == 0u && sleep_fn) {
            (void)sleep_fn(&pace, 0);
        }
    }
    if (!r5_session_current() || (should_abort && should_abort(ctx))) return 1;
    uint8_t pkt[MLUT_SET_MODE_LEN];
    for (size_t i = 0; i < MLUT_SET_MODE_LEN; i++) pkt[i] = 0u;
    pkt[0] = MLUT_IPC_TAG;
    pkt[1] = MLUT_IPC_VER;
    pkt[2] = MLUT_OP_SET_MODE;
    pkt[3] = (uint8_t)MLUT_MODE_USER;
    put32(pkt + 4u, MLUT_FILE_MAGIC);
    put32(pkt + 8u, seq);
    put32(pkt + 16u, sram_crc);
    put32(pkt + 20u, MLUT_SRAM_BYTES);
    put32(pkt + 12u, wire_fnv(pkt, MLUT_SET_MODE_LEN));
    return commit(pkt,seq);
}

extern uint32_t r5_osal_msg_size(const void *);
#define MLUT_CP_QUEUE 0x90030001u

#ifdef R5_MLUT_DIAG_HELP
static uint64_t g_mlut_stat_next_ms;
static uint32_t g_mlut_diag_seq;
static uint32_t g_mlut_diag_idx;
static char g_mlut_diag_buf[2][192];

static size_t diag_append_str(char *dst, size_t pos, size_t cap, const char *s) {
    while (*s && pos + 1u < cap) dst[pos++] = *s++;
    return pos;
}

static size_t diag_append_u32(char *dst, size_t pos, size_t cap, uint32_t v) {
    char tmp[12];
    size_t n = 0u;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && n < sizeof(tmp));
    while (n > 0u && pos + 1u < cap) dst[pos++] = tmp[--n];
    return pos;
}

void r5_mlut_poll_stat(uint64_t now_ms, uint32_t active) {
    if (!active || !r5_session_current()) return;
    if (now_ms < g_mlut_stat_next_ms) return;
    g_mlut_stat_next_ms = now_ms + 500u;
    uint8_t pkt[MLUT_QUERY_STAT_LEN];
    for (size_t i = 0; i < MLUT_QUERY_STAT_LEN; i++) pkt[i] = 0u;
    pkt[0] = MLUT_IPC_TAG;
    pkt[1] = MLUT_IPC_VER;
    pkt[2] = MLUT_OP_QUERY_STAT;
    pkt[3] = 0u;
    put32(pkt + 4u, MLUT_FILE_MAGIC);
    put32(pkt + 8u, ++g_mlut_diag_seq);
    put32(pkt + 12u, wire_fnv(pkt, MLUT_QUERY_STAT_LEN));
    (void)r5_native_ap_send(0, pkt, MLUT_QUERY_STAT_LEN);
}

#endif
static uint32_t get32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int r5_mlut_inbound(const uint8_t *p, uint32_t source) {
    if (!p || source != MLUT_CP_QUEUE) return 0;
    uint32_t n = r5_osal_msg_size(p);
    if (n < 8u || p[0] != MLUT_IPC_TAG || get32_le(p + 4u) != MLUT_FILE_MAGIC) return 0;
    if (n != MLUT_STAT_REPLY_LEN || p[1] != MLUT_IPC_VER
        || p[2] != MLUT_OP_STAT_REPLY || get32_le(p + 12u) != wire_fnv(p, n)) {
        return 1;
    }
    uint64_t expected=((uint64_t)get32_le(p+0x20u)<<1)|((p[3]>>1)&1u);
    if(expected>1u && ((p[3]>>1)&1u)==((p[3]>>2)&1u))
        (void)__atomic_compare_exchange_n(&g_mlut_wait,&expected,0,0,
                                                     __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
#ifdef R5_MLUT_DIAG_HELP
    uint32_t next = __atomic_load_n(&g_mlut_diag_idx, __ATOMIC_RELAXED) & 1u;
    char *dst = g_mlut_diag_buf[next];
    size_t pos = 0u;
    const size_t cap = sizeof(g_mlut_diag_buf[0]);
    /* Per-device input count / recent VFX primary address matches.
     * D/R/W/A = DCD enable, compression rate, YC word length, bank.
     * F is the number of guarded DCE address submissions, modulo 2^24.
     * R is the last result on the matching eSRAM photo path. */
#define FIELD(label, value) do { \
    pos = diag_append_str(dst, pos, cap, label); \
    pos = diag_append_u32(dst, pos, cap, value); \
} while (0)
    uint32_t status = get32_le(p + 0x3cu);
    uint32_t bypass_word = get32_le(p + 0x24u);
    /* High byte of the LCD counter is a sticky input summary since
     * SET_MODE. Show it first so a short help line still reports AF. */
    uint32_t diag = p[0x13];
    FIELD("AF", diag & 3u);
    for (unsigned i=0; i<2; ++i) {
        uint32_t seen = (diag >> (2u+3u*i)) & 7u;
        FIELD(i ? " EVF" : " LCD", (seen & 1u) ? 904u : (seen & 2u) ? 488u : 0u);
        if ((seen & 3u)==3u) pos = diag_append_str(dst, pos, cap, "+488");
        if (seen & 4u) pos = diag_append_str(dst, pos, cap, "+?");
    }
    FIELD(" F", (status >> 24) | ((get32_le(p+0x18u)>>16)<<8));
    FIELD("R", (status >> 20) & 15u);
    FIELD("/", (bypass_word >> 16) & 15u);
    FIELD(" O", (bypass_word >> 20) & 15u);
    FIELD(" Q", p[0x32]);
    FIELD("/", p[0x33]);
    FIELD(" X", get32_le(p + 0x1cu));
    FIELD("/", get32_le(p + 0x08u));
    FIELD(" P", (status >> 4) & 15u);
    FIELD("H", (status >> 8) & 15u);
    FIELD("S", status & 15u);
    FIELD(" T", (p[3] >> 1) & 1u);
    FIELD(" C", (p[3] >> 4) & 1u);
    FIELD(" B", bypass_word & 0xffffu);
    FIELD(" E", p[3] >> 5);
    FIELD(" L", get32_le(p + 0x10u) & 0xffffffu);
    FIELD(" V", get32_le(p + 0x28u));
    {
        uint32_t sk_word = get32_le(p + 0x14u);
        uint32_t sk_cnt = sk_word & 0xffffu;
        uint32_t sk_fmt = sk_word >> 16;
        uint32_t sk_bits = bypass_word >> 24;
        uint32_t sk_wh = get32_le(p + 0x2cu);
        FIELD(" SK", sk_cnt);
        if (sk_cnt || sk_bits) {
            FIELD("/", sk_bits);
            if (sk_cnt && sk_wh) {
                FIELD(" ", sk_wh & 0xffffu);
                FIELD("x", sk_wh >> 16);
                FIELD(" D", sk_fmt & 15u);
                FIELD("R", (sk_fmt >> 4) & 15u);
                FIELD("W", (sk_fmt >> 8) & 15u);
                FIELD("A", (sk_fmt >> 12) & 15u);
            }
        }
    }
    FIELD(" K", (status >> 12) & 255u);
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t wh = get32_le(p + 0x34u + 4u*i);
        if (wh) {
            uint32_t fmt = get32_le(p + (i ? 0x30u : 0x18u));
            FIELD(i ? " V" : " L", wh & 0xffffu);
            FIELD("x", wh >> 16);
            FIELD(" D", fmt & 15u);
            FIELD("R", (fmt >> 4) & 15u);
            FIELD("W", (fmt >> 8) & 15u);
            FIELD("A", (fmt >> 12) & 15u);
        }
    }
#undef FIELD
    dst[pos] = 0;
    __atomic_store_n(&g_mlut_diag_idx, next + 1u, __ATOMIC_RELEASE);
#endif
    return 1;
}

#ifdef R5_MLUT_DIAG_HELP
const char *r5_mlut_diag_line(void) {
    uint32_t idx = __atomic_load_n(&g_mlut_diag_idx, __ATOMIC_ACQUIRE);
    if (idx == 0u) return 0;
    return g_mlut_diag_buf[(idx - 1u) & 1u];
}
#endif /* R5_MLUT_DIAG_HELP */

#endif /* !R5_MLUT_HOST_TEST */
