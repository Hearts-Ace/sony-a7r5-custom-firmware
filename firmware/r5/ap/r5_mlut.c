/* 5.26 Dual-Track Hardware VFX MLUT helper + Video PP LUT native menu (0x63a).
 * Expands compact 29,478 B Q13 17^3 LUT from R5CUST5 into 48,000 B Sony L3D SRAM
 * layout and streams chunks to CP over the existing 0xe7 MLT1 IPC protocol. */
#include "r5_mlut.h"
#ifndef R5_MLUT_HOST_TEST
#include "r5_runtime_session.h"
#include "r5_native_transport.h"

extern void *r5_stage411_dlsym(void *, const char *);
extern const unsigned char r5_native_menu_template[0xc0];
extern const unsigned char r5_native_row_template[0x80];
extern void r5_native_menu_insert(void *, const void *, const void *);
extern void r5_native_row_insert(void *, const void *, const void *);
#endif

#define MLUT_LOAD(p)      __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define MLUT_STORE(p, v)  __atomic_store_n((p), (v), __ATOMIC_RELEASE)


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

/* Native menu 0x63a ("视频PP LUT"): 0 = 仅预览 (safe default under PP), 1 = 烧录视频. */
struct mlut_menu_pair { uint64_t key; const void *pointer; };
unsigned char r5_mlut_video_menu_descriptor[0xc0] __attribute__((aligned(8)));
static unsigned char g_vmenu_rows[R5_MLUT_VIDEO_ROW_COUNT][0x80] __attribute__((aligned(8)));
static struct mlut_menu_pair g_vmenu_pair, g_vrow_pairs[R5_MLUT_VIDEO_ROW_COUNT];
static uint32_t g_vmenu_init;
static uint32_t g_video_lut_mode; /* 0 = 仅预览, 1 = 烧录视频 */
static uint32_t g_video_cfg_dirty;
static uint32_t g_video_rev;
static uint32_t g_video_gui_rev;

static void vcopy_u8(unsigned char *d, const unsigned char *s, unsigned n) {
    while (n--) *d++ = *s++;
}
static void vput32(unsigned char *d, unsigned off, uint32_t v) {
    for (unsigned i = 0; i < 4u; i++) d[off + i] = (unsigned char)(v >> (8u * i));
}
static void vputptr(unsigned char *d, unsigned off, const void *v) {
    uintptr_t x = (uintptr_t)v;
    for (unsigned i = 0; i < sizeof x; i++) d[off + i] = (unsigned char)(x >> (8u * i));
}
static unsigned vret_yes(void) { return 1u; }

int r5_mlut_video_menu_blocked(void) {
    return 0;
}

unsigned r5_mlut_video_menu_selected(void) {
    return MLUT_LOAD(&g_video_lut_mode) ? R5_MLUT_VIDEO_BURN_IN : R5_MLUT_VIDEO_PREVIEW_ONLY;
}

void r5_mlut_video_menu_stage(unsigned raw) {
    (void)raw;
}

int r5_mlut_video_menu_commit(unsigned alias) {
    unsigned n = alias - R5_MLUT_VIDEO_ROW_FIRST;
    if (n >= R5_MLUT_VIDEO_ROW_COUNT) return -1;
    MLUT_STORE(&g_video_lut_mode, n ? R5_MLUT_VIDEO_BURN_IN : R5_MLUT_VIDEO_PREVIEW_ONLY);
    MLUT_STORE(&g_video_cfg_dirty, 1u);
    __atomic_fetch_add(&g_video_rev, 1u, __ATOMIC_RELEASE);
    return 0;
}

unsigned r5_mlut_video_menu_row_available(unsigned id) {
    return (id - R5_MLUT_VIDEO_ROW_FIRST) < R5_MLUT_VIDEO_ROW_COUNT;
}

unsigned r5_mlut_video_menu_gui_changed(void) {
    unsigned rev = MLUT_LOAD(&g_video_rev);
    if (rev == g_video_gui_rev) return 0u;
    g_video_gui_rev = rev;
    return 1u;
}

void r5_mlut_video_init_mode(unsigned mode) {
    if (MLUT_LOAD(&g_video_cfg_dirty)) return;
    MLUT_STORE(&g_video_lut_mode, mode ? R5_MLUT_VIDEO_BURN_IN : R5_MLUT_VIDEO_PREVIEW_ONLY);
    __atomic_fetch_add(&g_video_rev, 1u, __ATOMIC_RELEASE);
}

unsigned r5_mlut_video_preview_only(void) {
    return MLUT_LOAD(&g_video_lut_mode) == R5_MLUT_VIDEO_PREVIEW_ONLY ? 1u : 0u;
}

int r5_mlut_video_consume_cfg_dirty(unsigned *out_mode) {
    if (!__atomic_exchange_n(&g_video_cfg_dirty, 0u, __ATOMIC_ACQ_REL)) return 0;
    if (out_mode) *out_mode = MLUT_LOAD(&g_video_lut_mode) ? R5_MLUT_VIDEO_BURN_IN : R5_MLUT_VIDEO_PREVIEW_ONLY;
    return 1;
}

void r5_mlut_video_mark_cfg_dirty(void) {
    MLUT_STORE(&g_video_cfg_dirty, 1u);
}

static void vmenu_init(void) {
    if (MLUT_LOAD(&g_vmenu_init)) return;
    unsigned char *d = r5_mlut_video_menu_descriptor;
    vcopy_u8(d, r5_native_menu_template, 0xc0);
    vput32(d, 0, R5_MLUT_VIDEO_TITLE_RESOURCE);
    vput32(d, 4, ~0u);
    vput32(d, 8, ~0u);
    vput32(d, 0x0c, R5_MLUT_VIDEO_HELP_RESOURCE);
    vput32(d, 0x10, ~0u);
    vput32(d, 0x18, 0x20000001u);
    vput32(d, 0x1c, 0x20000001u);
    vput32(d, 0x20, 0x2edu);
    vput32(d, 0x24, 0x4cfu);
    vput32(d, 0x54, R5_MLUT_VIDEO_ROW_COUNT);
    vputptr(d, 0x58, g_vmenu_rows);
    vput32(d, 0x60, 0x02002290u);
    vput32(d, 0x64, 0x39fcu);
    vputptr(d, 0x70, (const void *)vret_yes);
    vputptr(d, 0x78, (const void *)r5_mlut_video_menu_selected);
    vputptr(d, 0x80, (const void *)r5_mlut_video_menu_stage);
    vputptr(d, 0x88, (const void *)r5_mlut_video_menu_commit);
    vputptr(d, 0x90, 0);
    vputptr(d, 0x98, 0);
    vputptr(d, 0xa0, 0);
    vputptr(d, 0xa8, (const void *)r5_mlut_video_menu_blocked);
    vputptr(d, 0xb0, 0);
    for (unsigned n = 0; n < R5_MLUT_VIDEO_ROW_COUNT; n++) {
        unsigned char *r = g_vmenu_rows[n];
        vcopy_u8(r, r5_native_row_template, 0x80);
        vput32(r, 0, R5_MLUT_VIDEO_ROW_FIRST + n);
        vput32(r, 4, R5_MLUT_VIDEO_ROW_FIRST + n);
        vput32(r, 8, R5_MLUT_VIDEO_NAME_RESOURCE + n);
        vput32(r, 0x0c, ~0u);
        vput32(r, 0x10, R5_MLUT_VIDEO_HELP_RESOURCE);
        vput32(r, 0x14, ~0u);
        vput32(r, 0x18, 0x4cfu);
        vput32(r, 0x20, ~0u);
        vput32(r, 0x24, ~0u);
        vput32(r, 0x28, ~0u);
        vput32(r, 0x2c, ~0u);
        vput32(r, 0x34, n);
        vput32(r, 0x38, 0x39fcu);
        r[0x6c] = 0x36; r[0x6d] = 0; r[0x6e] = 0x36; r[0x6f] = 0;
        r[0x74] = 0x86; r[0x75] = 0x10; r[0x76] = 0x12; r[0x77] = 0;
        r[0x78] = 0x4f; r[0x79] = 0; vput32(r, 0x7c, 0);
        g_vrow_pairs[n].key = R5_MLUT_VIDEO_ROW_FIRST + n;
        g_vrow_pairs[n].pointer = r;
    }
    g_vmenu_pair.key = R5_MLUT_VIDEO_MENU_ID;
    g_vmenu_pair.pointer = d;
    MLUT_STORE(&g_vmenu_init, 1u);
}

void r5_mlut_video_menu_register_extra(void *m) {
    vmenu_init();
    r5_native_menu_insert(m, &g_vmenu_pair, &g_vmenu_pair + 1);
}

void r5_mlut_video_rows_register_extra(void *m) {
    vmenu_init();
    r5_native_row_insert(m, g_vrow_pairs, g_vrow_pairs + R5_MLUT_VIDEO_ROW_COUNT);
}

const char *r5_mlut_video_menu_text(unsigned id) {
    if (id == R5_MLUT_VIDEO_TITLE_RESOURCE) return "视频PP LUT";
    if (id == R5_MLUT_VIDEO_NAME_RESOURCE) return "仅预览";
    if (id == R5_MLUT_VIDEO_NAME_RESOURCE + 1u) return "烧录视频";
    if (id == R5_MLUT_VIDEO_HELP_RESOURCE) {
        if (r5_mlut_video_preview_only())
            return "PP开录视频仅监看套MLUT，录制保留原PP；非PP始终烧录";
        return "PP开录视频将MLUT烧录进视频文件；非PP始终烧录";
    }
    return 0;
}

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

/* One sender. Only a checksummed CP commit with the same token, enabled state,
 * and monitor-only policy can finish a transaction. Telemetry alone cannot turn a slot on. */
static uint64_t g_mlut_wait;
static int commit(const uint8_t *pkt,uint32_t seq,uint32_t expect_en,uint32_t expect_mon){
    struct timespec64 { int64_t sec,ns; };
    int (*sleep_fn)(const struct timespec64 *,struct timespec64 *)=
        (void *)r5_stage411_dlsym(0,"nanosleep");
    const struct timespec64 delay={0,2000000};
    if(!sleep_fn || !seq)return -1;
    uint64_t want=((uint64_t)seq<<2)|((expect_en&1u)<<1)|(expect_mon&1u);
    __atomic_store_n(&g_mlut_wait,want,__ATOMIC_RELEASE);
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
    return commit(pkt, g_mlut_seq, 0u, 0u);
}

int r5_mlut_send_policy(uint32_t monitor_only) {
    uint8_t pkt[MLUT_SET_MODE_LEN];
    uint32_t mon = monitor_only ? 1u : 0u;
    for (size_t i = 0; i < MLUT_SET_MODE_LEN; i++) pkt[i] = 0u;
    pkt[0] = MLUT_IPC_TAG;
    pkt[1] = MLUT_IPC_VER;
    pkt[2] = MLUT_OP_SET_POLICY;
    pkt[3] = (uint8_t)mon;
    put32(pkt + 4u, MLUT_FILE_MAGIC);
    put32(pkt + 8u, ++g_mlut_seq);
    put32(pkt + 12u, wire_fnv(pkt, MLUT_SET_MODE_LEN));
    return commit(pkt, g_mlut_seq, 1u, mon);
}

int r5_mlut_push_sram(const uint8_t *sram_48000, uint32_t sram_crc, uint32_t monitor_only,
                      int (*should_abort)(void *), void *ctx) {
    struct timespec64 { int64_t sec, ns; };
    int (*sleep_fn)(const struct timespec64 *, struct timespec64 *) =
        (void *)r5_stage411_dlsym(0, "nanosleep");
    const struct timespec64 pace = {0, 1000000};
    if (!sram_48000) return -1;
    uint32_t mon = monitor_only ? 1u : 0u;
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
    put32(pkt + 24u, mon ? MLUT_FLAG_MONITOR_ONLY : 0u);
    put32(pkt + 12u, wire_fnv(pkt, MLUT_SET_MODE_LEN));
    return commit(pkt, seq, 1u, mon);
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
    uint32_t cseq = get32_le(p + 0x20u);
    uint32_t en = (p[3] >> 1) & 1u;
    uint32_t rdy = (p[3] >> 2) & 1u;
    uint32_t mon = (p[3] >> 6) & 1u;
    uint64_t expected = ((uint64_t)cseq << 2) | (en << 1) | mon;
    if (cseq != 0u && en == rdy)
        (void)__atomic_compare_exchange_n(&g_mlut_wait, &expected, 0, 0,
                                          __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
#ifdef R5_MLUT_DIAG_HELP
    uint32_t next = __atomic_load_n(&g_mlut_diag_idx, __ATOMIC_RELAXED) & 1u;
    char *dst = g_mlut_diag_buf[next];
    size_t pos = 0u;
    const size_t cap = sizeof(g_mlut_diag_buf[0]);
#define FIELD(label, value) do { \
    pos = diag_append_str(dst, pos, cap, label); \
    pos = diag_append_u32(dst, pos, cap, value); \
} while (0)
    uint32_t status = get32_le(p + 0x3cu);
    uint32_t bypass_word = get32_le(p + 0x24u);
    pos = diag_append_str(dst, pos, cap, "DUAL526");
    FIELD(" X", get32_le(p + 0x1cu));
    FIELD("/", get32_le(p + 0x08u));
    FIELD(" P", (status >> 4) & 15u);
    FIELD("H", (status >> 8) & 15u);
    FIELD("S", status & 15u);
    FIELD(" M", mon);
    FIELD(" A", get32_le(p + 0x10u));
    FIELD(" B", bypass_word & 0xffffu);
    FIELD(" T", en);
    FIELD(" C", (p[3] >> 4) & 1u);
    FIELD(" E", ((p[3] >> 5) & 1u) | (((p[3] >> 7) & 1u) << 1));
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
