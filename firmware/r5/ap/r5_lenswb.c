/* 4.79 Per-Lens WB Calibration (AP resident 10-entry table + native menu 0x638).
 * Cold-boot SD import mirrors filter import: 0-byte clears eMMC, valid overwrites,
 * absent/invalid preserves existing eMMC. Entire table stays resident in AP RAM. */
#include "r5_lenswb.h"
#ifndef R5_LENSWB_HOST_TEST
#include "r5_lut_directory.h"
#include "r5_native_lut_directory.h"
#include "r5_runtime_session.h"
#include "r5_native_transport.h"

extern void *r5_stage411_dlsym(void *, const char *);
extern int r5_native_fsys_open(const char *, uint32_t, uint64_t *);
extern int r5_native_fsys_read(uint64_t, void *, uint64_t, uint64_t *);
extern int r5_native_fsys_close(uint64_t);
extern uint32_t r5_osal_msg_size(const void *);
extern const unsigned char r5_native_menu_template[0xc0];
extern const unsigned char r5_native_row_template[0x80];
extern void r5_native_menu_insert(void *, const void *, const void *);
extern void r5_native_row_insert(void *, const void *, const void *);
#endif

#define LOAD(p)  __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define CAS(p, e, v) __atomic_compare_exchange_n((p), (e), (v), 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)

#define CP_QUEUE 0x90030001u
#define LWB_STORE_FILE     "LENSWB.BIN"
#define LWB_STORE_PENDING  "LENSWB.NEW"
#define LWB_CFG_FILE       "LENSWB_CFG.BIN"
#define LWB_CFG_PENDING    "LENSWB_CFG.NEW"
#define LWB_CFG_SIZE       16u

static uint16_t get16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t crc32_ieee(const uint8_t *p, size_t n) {
    uint32_t c = ~0u;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (unsigned b = 0; b < 8; b++)
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return ~c;
}

uint32_t r5_lenswb_fnv1a(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}


/* Trim trailing spaces and NULs, reject control characters. Returns trimmed length, or -1 if invalid. */
static int normalize_name(const uint8_t *raw, size_t raw_len, char out[LWB_NAME_LEN]) {
    size_t len = 0;
    for (size_t i = 0; i < LWB_NAME_LEN; i++) out[i] = 0;
    if (!raw || !raw_len) return -1;
    if (raw_len > LWB_NAME_LEN) raw_len = LWB_NAME_LEN;
    while (len < raw_len && raw[len] != 0) {
        if (raw[len] < 0x20u || raw[len] >= 0x7fu) return -1;
        len++;
    }
    while (len > 0 && raw[len - 1] == ' ') len--;
    if (len == 0) return -1;
    for (size_t i = 0; i < len; i++) out[i] = (char)raw[i];
    return (int)len;
}

void r5_lenswb_encode_empty(uint8_t out[LWB_HEADER_SIZE]) {
    for (size_t i = 0; i < LWB_HEADER_SIZE; i++) out[i] = 0;
    put32(out + 0, LWB_MAGIC);
    put16(out + 4, LWB_VERSION);
    put16(out + 6, LWB_ENTRY_SIZE);
    put16(out + 8, 0u);
    put16(out + 10, 0u);
    put32(out + 12, crc32_ieee(out, 0)); /* 0x00000000 */
}

int r5_lenswb_parse(const uint8_t *bytes, size_t len, struct r5_lenswb_table *out) {
    if (!bytes || !out || len < LWB_HEADER_SIZE || len > LWB_MAX_FILE_SIZE) return -1;
    if (get32(bytes + 0) != LWB_MAGIC) return -1;
    if (get16(bytes + 4) != LWB_VERSION) return -1;
    if (get16(bytes + 6) != LWB_ENTRY_SIZE) return -1;
    uint16_t count = get16(bytes + 8);
    uint16_t reserved = get16(bytes + 10);
    if (count > LWB_MAX_ENTRIES || reserved != 0u) return -1;
    size_t expected = LWB_HEADER_SIZE + (size_t)count * LWB_ENTRY_SIZE;
    if (len != expected) return -1;
    uint32_t crc = get32(bytes + 12);
    if (crc != crc32_ieee(bytes + LWB_HEADER_SIZE, (size_t)count * LWB_ENTRY_SIZE)) return -1;

    struct r5_lenswb_table tmp;
    tmp.count = count;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = bytes + LWB_HEADER_SIZE + i * LWB_ENTRY_SIZE;
        if (normalize_name(e, LWB_NAME_LEN, tmp.entries[i].lens_model) < 0) return -1;
        uint16_t r_q8 = get16(e + 64);
        uint16_t b_q8 = get16(e + 66);
        if (r_q8 < LWB_GAIN_MIN || r_q8 > LWB_GAIN_MAX) return -1;
        if (b_q8 < LWB_GAIN_MIN || b_q8 > LWB_GAIN_MAX) return -1;
        tmp.entries[i].lens_r_q8 = r_q8;
        tmp.entries[i].lens_b_q8 = b_q8;
    }
    *out = tmp;
    return 0;
}

int r5_lenswb_match(const struct r5_lenswb_table *table, const char *raw_name,
                    size_t raw_len, uint16_t *out_r, uint16_t *out_b) {
    char norm[LWB_NAME_LEN];
    if (!table || !table->count || table->count > LWB_MAX_ENTRIES) return 0;
    if (normalize_name((const uint8_t *)raw_name, raw_len, norm) < 0) return 0;
    for (uint32_t i = 0; i < table->count; i++) {
        int eq = 1;
        for (size_t k = 0; k < LWB_NAME_LEN; k++) {
            if (table->entries[i].lens_model[k] != norm[k]) { eq = 0; break; }
            if (norm[k] == 0) break;
        }
        if (eq) {
            if (out_r) *out_r = table->entries[i].lens_r_q8;
            if (out_b) *out_b = table->entries[i].lens_b_q8;
            return 1;
        }
    }
    return 0;
}

#ifndef R5_LENSWB_HOST_TEST

static uint32_t wire_fnv(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        uint8_t b = (i >= 12u && i < 16u) ? 0u : p[i];
        h ^= b;
        h *= 16777619u;
    }
    return h;
}

/* Resident AP RAM state (~800 bytes total). */
static struct r5_lenswb_table g_table;
static uint32_t g_table_valid;
static uint32_t g_menu_on;          /* 0 = 关 (default), 1 = 开 */
static uint32_t g_lens_has_model;
static uint32_t g_lens_matched;
static uint32_t g_lens_crc;
static uint16_t g_matched_r_q8;
static uint16_t g_matched_b_q8;
static uint32_t g_cfg_dirty;
static uint32_t g_sync_dirty;
static uint32_t g_need_query;
static uint32_t g_query_ticks;
static uint32_t g_boot_done;
static uint32_t g_revision;
static uint32_t g_gui_revision;

/* Lock-free inbound mailbox from CP 0xE7 notify. */
static uint32_t g_rx_state;         /* 0=empty, 1=writing, 2=ready */
static uint32_t g_rx_overflow;      /* 1 when a notify arrived while mailbox was busy */
static uint8_t  g_rx_buf[LWB_NOTIFY_LEN];

/* Native menu descriptor & 2 rows (0=关, 1=开). */
struct lwb_pair { uint64_t key; const void *pointer; };
unsigned char r5_lenswb_menu_descriptor[0xc0] __attribute__((aligned(8)));
static unsigned char g_rows[R5_LENSWB_ROW_COUNT][0x80] __attribute__((aligned(8)));
static struct lwb_pair g_menu_pair, g_row_pairs[R5_LENSWB_ROW_COUNT];
static unsigned g_menu_init;

static void bcopy_u8(unsigned char *d, const unsigned char *s, unsigned n) {
    while (n--) *d++ = *s++;
}
static void put32_d(unsigned char *d, unsigned off, uint32_t v) {
    for (unsigned i = 0; i < 4; i++) d[off + i] = (unsigned char)(v >> (8 * i));
}
static void putptr_d(unsigned char *d, unsigned off, const void *v) {
    uintptr_t x = (uintptr_t)v;
    for (unsigned i = 0; i < sizeof x; i++) d[off + i] = (unsigned char)(x >> (8 * i));
}
static unsigned ret_yes(void) { return 1; }

int r5_lenswb_menu_blocked(void) {
    return !(LOAD(&g_table_valid) && LOAD(&g_lens_matched));
}

unsigned r5_lenswb_menu_selected(void) {
    if (r5_lenswb_menu_blocked()) return 0u;
    return LOAD(&g_menu_on) ? 1u : 0u;
}

void r5_lenswb_menu_stage(unsigned raw) {
    (void)raw;
}

int r5_lenswb_menu_commit(unsigned alias) {
    unsigned n = alias - R5_LENSWB_ROW_FIRST;
    if (n >= R5_LENSWB_ROW_COUNT || r5_lenswb_menu_blocked()) return -1;
    STORE(&g_menu_on, n ? 1u : 0u);
    STORE(&g_cfg_dirty, 1u);
    STORE(&g_sync_dirty, 1u);
    __atomic_fetch_add(&g_revision, 1u, __ATOMIC_RELEASE);
    return 0;
}

unsigned r5_lenswb_menu_row_available(unsigned id) {
    unsigned n = id - R5_LENSWB_ROW_FIRST;
    return n < R5_LENSWB_ROW_COUNT && !r5_lenswb_menu_blocked();
}

unsigned r5_lenswb_menu_gui_changed(void) {
    unsigned rev = LOAD(&g_revision);
    if (rev == g_gui_revision) return 0u;
    g_gui_revision = rev;
    return 1u;
}

static void menu_init(void) {
    if (LOAD(&g_menu_init)) return;
    unsigned char *d = r5_lenswb_menu_descriptor;
    bcopy_u8(d, r5_native_menu_template, 0xc0);
    put32_d(d, 0, R5_LENSWB_TITLE_RESOURCE);
    put32_d(d, 4, ~0u);
    put32_d(d, 8, ~0u);
    put32_d(d, 0x0c, R5_LENSWB_HELP_RESOURCE);
    put32_d(d, 0x10, ~0u);
    put32_d(d, 0x18, 0x20000001u);
    put32_d(d, 0x1c, 0x20000001u);
    put32_d(d, 0x20, 0x2edu);
    put32_d(d, 0x24, 0x4cfu);
    put32_d(d, 0x54, R5_LENSWB_ROW_COUNT);
    putptr_d(d, 0x58, g_rows);
    put32_d(d, 0x60, 0x02002290u);
    put32_d(d, 0x64, 0x39fcu);
    putptr_d(d, 0x70, (const void *)ret_yes);
    putptr_d(d, 0x78, (const void *)r5_lenswb_menu_selected);
    putptr_d(d, 0x80, (const void *)r5_lenswb_menu_stage);
    putptr_d(d, 0x88, (const void *)r5_lenswb_menu_commit);
    putptr_d(d, 0x90, 0);
    putptr_d(d, 0x98, 0);
    putptr_d(d, 0xa0, 0);
    putptr_d(d, 0xa8, (const void *)r5_lenswb_menu_blocked);
    putptr_d(d, 0xb0, 0);
    for (unsigned n = 0; n < R5_LENSWB_ROW_COUNT; n++) {
        unsigned char *r = g_rows[n];
        bcopy_u8(r, r5_native_row_template, 0x80);
        put32_d(r, 0, R5_LENSWB_ROW_FIRST + n);
        put32_d(r, 4, R5_LENSWB_ROW_FIRST + n);
        put32_d(r, 8, R5_LENSWB_NAME_RESOURCE + n);
        put32_d(r, 0x0c, ~0u);
        put32_d(r, 0x10, R5_LENSWB_HELP_RESOURCE);
        put32_d(r, 0x14, ~0u);
        put32_d(r, 0x18, 0x4cfu);
        put32_d(r, 0x20, ~0u);
        put32_d(r, 0x24, ~0u);
        put32_d(r, 0x28, ~0u);
        put32_d(r, 0x2c, ~0u);
        put32_d(r, 0x34, n);
        put32_d(r, 0x38, 0x39fcu);
        r[0x6c] = 0x36; r[0x6d] = 0; r[0x6e] = 0x36; r[0x6f] = 0;
        r[0x74] = 0x86; r[0x75] = 0x10; r[0x76] = 0x12; r[0x77] = 0;
        r[0x78] = 0x4f; r[0x79] = 0; put32_d(r, 0x7c, 0);
        g_row_pairs[n].key = R5_LENSWB_ROW_FIRST + n;
        g_row_pairs[n].pointer = r;
    }
    g_menu_pair.key = R5_LENSWB_MENU_ID;
    g_menu_pair.pointer = d;
    STORE(&g_menu_init, 1u);
}

void r5_lenswb_menu_register_extra(void *m) {
    menu_init();
    r5_native_menu_insert(m, &g_menu_pair, &g_menu_pair + 1);
}

void r5_lenswb_rows_register_extra(void *m) {
    menu_init();
    r5_native_row_insert(m, g_row_pairs, g_row_pairs + R5_LENSWB_ROW_COUNT);
}

const char *r5_lenswb_menu_text(unsigned id) {
    if (id == R5_LENSWB_TITLE_RESOURCE) return "副厂矫正";
    if (id == R5_LENSWB_NAME_RESOURCE) return "关";
    if (id == R5_LENSWB_NAME_RESOURCE + 1u) return "开";
    if (id == R5_LENSWB_HELP_RESOURCE) {
        if (!LOAD(&g_table_valid)) return "未导入校准文件（SD根目录LENSWB.BIN）";
        if (!LOAD(&g_lens_has_model)) return "当前镜头无型号信息，已禁用";
        if (!LOAD(&g_lens_matched)) return "当前镜头无匹配校准数据，已禁用";
        return "已匹配当前镜头校准数据；开/关实时生效";
    }
    return 0;
}

/* eMMC atomic file helpers (mirroring r5_filter_store.c). */
struct lwb_store {
    struct r5_lut_directory dir;
    void (*free_fn)(void *);
};

static int lwb_store_begin(struct lwb_store *s) {
    struct r5_lut_directory_api api;
    void *(*alloc_fn)(size_t) = (void *)r5_stage411_dlsym(0, "malloc");
    s->free_fn = (void *)r5_stage411_dlsym(0, "free");
    if (!alloc_fn || !s->free_fn || r5_native_lut_directory_api_init(&api)) return -1;
    void *scratch = alloc_fn(65537u);
    if (!scratch) return -1;
    int rc = r5_lut_directory_acquire(&s->dir, &api, scratch, 65537u);
    s->free_fn(scratch);
    return rc ? -1 : 0;
}

static void lwb_store_end(struct lwb_store *s) {
    if (s->dir.phase == 2) (void)r5_lut_directory_release(&s->dir);
}

static int lwb_emmc_read(struct r5_lut_directory *d, const char *name,
                         uint8_t *buf, size_t max_len, size_t *out_len) {
    int fd = d->api.openat(d->fd, name, 0x8000, 0);
    if (fd < 0) return -1;
    size_t used = 0;
    int rc = 0;
    for (unsigned calls = 0; calls < 64 && used < max_len + 1u; calls++) {
        intptr_t got = d->api.read(fd, buf + used, (max_len + 1u) - used);
        if (got < 0) { rc = -1; break; }
        if (got == 0) break;
        used += (size_t)got;
    }
    if (d->api.close(fd)) rc = -1;
    if (rc || used > max_len) return -1;
    *out_len = used;
    return 0;
}

static int lwb_emmc_atomic_write(struct r5_lut_directory *d, const char *pending,
                                 const char *final_name, const uint8_t *data, size_t len) {
    if (len > LWB_MAX_FILE_SIZE) return -1;
    (void)d->api.unlinkat(d->fd, pending, 0);
    int fd = d->api.openat(d->fd, pending, 0x80c1, 0600);
    if (fd < 0) return -1;
    size_t used = 0;
    int rc = 0;
    while (used < len) {
        intptr_t w = d->api.write(fd, data + used, len - used);
        if (w <= 0 || (size_t)w > len - used) { rc = -1; break; }
        used += (size_t)w;
    }
    if (!rc && d->api.sync(fd)) rc = -1;
    if (d->api.close(fd)) rc = -1;
    if (rc || !r5_session_current()) { (void)d->api.unlinkat(d->fd, pending, 0); return -1; }
    if (d->api.renameat(d->fd, pending, d->fd, final_name)) return -1;
    if (d->api.sync(d->fd)) return -1;
    return 0;
}

static void cfg_encode(uint32_t enabled, uint8_t out[LWB_CFG_SIZE]) {
    put32(out + 0, LWB_MAGIC);
    put32(out + 4, LWB_VERSION);
    put32(out + 8, enabled ? 1u : 0u);
    put32(out + 12, crc32_ieee(out, 12u));
}

static int cfg_decode(const uint8_t buf[LWB_CFG_SIZE], uint32_t *out_enabled) {
    if (get32(buf + 0) != LWB_MAGIC || get32(buf + 4) != LWB_VERSION) return -1;
    uint32_t en = get32(buf + 8);
    if (en > 1u) return -1;
    if (get32(buf + 12) != crc32_ieee(buf, 12u)) return -1;
    *out_enabled = en;
    return 0;
}

static void save_cfg_emmc(uint32_t enabled) {
    struct lwb_store s = {0};
    uint8_t buf[LWB_CFG_SIZE];
    if (lwb_store_begin(&s)) return;
    cfg_encode(enabled, buf);
    (void)lwb_emmc_atomic_write(&s.dir, LWB_CFG_PENDING, LWB_CFG_FILE, buf, LWB_CFG_SIZE);
    lwb_store_end(&s);
}

int r5_lenswb_boot_done(void) {
    return LOAD(&g_boot_done) != 0u;
}

/* Cold-boot SD import + eMMC load. Called from r5_stage411_child after eMMC is available. */
void r5_lenswb_boot(const uint32_t media_live[2], uint32_t required_mask, int cold) {
    if (!r5_session_current()) return;
    if (cold || !LOAD(&g_boot_done)) {
        struct timespec64 { int64_t sec, ns; };
        int (*sleep_fn)(const struct timespec64 *, struct timespec64 *) =
            (void *)r5_stage411_dlsym(0, "nanosleep");
        const struct timespec64 delay = {0, 100000000};
        uint8_t buf[LWB_MAX_FILE_SIZE + 1u];
        size_t imported_len = 0;
        int imported = 0;
        struct r5_lenswb_table parsed;
        uint32_t tried_mask = 0u;

        /* 1. Scan SD slots for root LENSWB.BIN (0-byte clears, valid overwrites).
         * Wait up to 2.5s only if another required slot has not yet reported ready. */
        for (unsigned wait_tick = 0u; wait_tick < 25u && !imported; wait_tick++) {
            if (!r5_session_current()) return;
            for (uint32_t slot = 0; slot < 2u && !imported; slot++) {
                if (tried_mask & (1u << slot)) continue;
                uint32_t m = LOAD(&media_live[slot]);
                if (!(m & 0x80000000u)) continue;
                tried_mask |= (1u << slot);
                if (!(m & 0x40000000u)) continue;
                char drive = (char)(m & 0xffu);
                if (drive < 'A' || drive > 'Z') continue;
                char path[16] = "A:/LENSWB.BIN";
                path[0] = drive;
                uint64_t handle = 0;
                if (r5_native_fsys_open(path, 1u, &handle) != 0) continue;
                size_t used = 0;
                int read_ok = 0;
                for (unsigned calls = 0u; calls < 16u && used < LWB_MAX_FILE_SIZE + 1u; calls++) {
                    uint64_t req = (uint64_t)((LWB_MAX_FILE_SIZE + 1u) - used);
                    uint64_t got = 0;
                    if (r5_native_fsys_read(handle, buf + used, req, &got) != 0 || got > req) break;
                    used += (size_t)got;
                    if (got == 0u) { read_ok = 1; break; }
                }
                if (r5_native_fsys_close(handle) != 0) read_ok = 0;
                if (!read_ok || used > LWB_MAX_FILE_SIZE) continue;
                if (used == 0u) {
                    r5_lenswb_encode_empty(buf);
                    used = LWB_HEADER_SIZE;
                }
                if (r5_lenswb_parse(buf, used, &parsed) == 0) {
                    imported = 1;
                    imported_len = used;
                }
            }
            if (imported || (required_mask & ~tried_mask) == 0u) break;
            if (!sleep_fn || wait_tick == 24u || sleep_fn(&delay, 0)) break;
        }

        /* 2. Publish imported table or load existing eMMC table + persisted toggle. */
        struct lwb_store s = {0};
        if (lwb_store_begin(&s) == 0) {
            int have_table = 0;
            if (imported) {
                if (lwb_emmc_atomic_write(&s.dir, LWB_STORE_PENDING, LWB_STORE_FILE,
                                          buf, imported_len) == 0) {
                    g_table = parsed;
                    have_table = 1;
                }
            }
            if (!have_table) {
                size_t got_len = 0;
                if (lwb_emmc_read(&s.dir, LWB_STORE_FILE, buf, LWB_MAX_FILE_SIZE, &got_len) == 0
                    && r5_lenswb_parse(buf, got_len, &parsed) == 0) {
                    g_table = parsed;
                    have_table = 1;
                }
            }
            uint32_t table_valid = (have_table && g_table.count > 0u) ? 1u : 0u;
            STORE(&g_table_valid, table_valid);

            uint8_t cfg_buf[LWB_CFG_SIZE + 1u];
            size_t cfg_len = 0;
            uint32_t enabled = 0u;
            if (lwb_emmc_read(&s.dir, LWB_CFG_FILE, cfg_buf, LWB_CFG_SIZE, &cfg_len) == 0
                && cfg_len == LWB_CFG_SIZE
                && cfg_decode(cfg_buf, &enabled) == 0) {
                if (!table_valid && enabled != 0u) {
                    /* Menu is grayed out when no table is loaded: force switch to Off. */
                    STORE(&g_menu_on, 0u);
                    STORE(&g_cfg_dirty, 1u);
                } else {
                    STORE(&g_menu_on, enabled);
                }
            } else {
                STORE(&g_menu_on, 0u);
            }
            lwb_store_end(&s);
            STORE(&g_boot_done, 1u);
            __atomic_fetch_add(&g_revision, 1u, __ATOMIC_RELEASE);
        }
    }
    /* On both cold boot and warm wake, ask CP for currently mounted lens. */
    STORE(&g_need_query, 1u);
}

int r5_lenswb_inbound(const uint8_t *p, uint32_t source) {
    if (!p || source != CP_QUEUE) return 0;
    uint32_t n = r5_osal_msg_size(p);
    if (n < 8u || p[0] != LWB_IPC_TAG || get32(p + 4) != LWB_MAGIC) return 0;
    if (n != LWB_NOTIFY_LEN || p[1] != LWB_IPC_VER || p[2] != LWB_OP_LENS_NOTIFY) return 1;
    if (get32(p + 12) != wire_fnv(p, LWB_NOTIFY_LEN)) return 1;
    if (!LOAD(&g_boot_done)) return 1;
    uint32_t zero = 0u;
    if (CAS(&g_rx_state, &zero, 1u)) {
        for (size_t i = 0; i < LWB_NOTIFY_LEN; i++) g_rx_buf[i] = p[i];
        STORE(&g_rx_state, 2u);
    } else {
        STORE(&g_rx_overflow, 1u);
    }
    return 1;
}

static void send_set_wb(void) {
    uint8_t pkt[LWB_SET_WB_LEN];
    for (size_t i = 0; i < LWB_SET_WB_LEN; i++) pkt[i] = 0;
    uint32_t active = (LOAD(&g_table_valid) && LOAD(&g_lens_matched) && LOAD(&g_menu_on)) ? 1u : 0u;
    pkt[0] = LWB_IPC_TAG;
    pkt[1] = LWB_IPC_VER;
    pkt[2] = LWB_OP_SET_WB;
    pkt[3] = (uint8_t)active;
    put32(pkt + 4, LWB_MAGIC);
    put32(pkt + 8, LOAD(&g_lens_crc));
    put16(pkt + 16, active ? g_matched_r_q8 : (uint16_t)LWB_GAIN_UNITY);
    put16(pkt + 18, active ? g_matched_b_q8 : (uint16_t)LWB_GAIN_UNITY);
    put32(pkt + 12, wire_fnv(pkt, LWB_SET_WB_LEN));
    if (r5_native_ap_send(0, pkt, LWB_SET_WB_LEN) != 0) {
        STORE(&g_sync_dirty, 1u);
    }
}

static void send_query_lens(uint8_t force) {
    uint8_t pkt[LWB_QUERY_LEN];
    for (size_t i = 0; i < LWB_QUERY_LEN; i++) pkt[i] = 0;
    pkt[0] = LWB_IPC_TAG;
    pkt[1] = LWB_IPC_VER;
    pkt[2] = LWB_OP_QUERY_LENS;
    pkt[3] = force;
    put32(pkt + 4, LWB_MAGIC);
    put32(pkt + 12, wire_fnv(pkt, LWB_QUERY_LEN));
    if (r5_native_ap_send(0, pkt, LWB_QUERY_LEN) != 0 && force != 0u) {
        STORE(&g_need_query, 1u);
    }
}

void r5_lenswb_service(void) {
    if (!LOAD(&g_boot_done) || !r5_session_current()) return;

    /* 1. Process inbound CP lens notification (boot or hot-swap). */
    if (LOAD(&g_rx_state) == 2u) {
        uint8_t has_lens = g_rx_buf[3];
        uint32_t crc = get32(g_rx_buf + 8);
        char model[LWB_NAME_LEN];
        for (size_t i = 0; i < LWB_NAME_LEN; i++) model[i] = (char)g_rx_buf[16u + i];
        STORE(&g_rx_state, 0u);

        uint16_t r_q8 = LWB_GAIN_UNITY, b_q8 = LWB_GAIN_UNITY;
        uint32_t matched = 0u;
        if (has_lens && LOAD(&g_table_valid)) {
            matched = (uint32_t)r5_lenswb_match(&g_table, model, LWB_NAME_LEN, &r_q8, &b_q8);
        }
        uint32_t prev_has = LOAD(&g_lens_has_model);
        uint32_t prev_matched = LOAD(&g_lens_matched);
        uint32_t prev_crc = LOAD(&g_lens_crc);
        g_matched_r_q8 = r_q8;
        g_matched_b_q8 = b_q8;
        STORE(&g_lens_has_model, has_lens ? 1u : 0u);
        STORE(&g_lens_matched, matched);
        STORE(&g_lens_crc, crc);
        /* Preserve g_menu_on across native/unmatched lens swaps so re-mounting a calibrated
         * 3rd-party lens automatically re-activates LensWB; native lenses stay safely disabled
         * via r5_lenswb_menu_blocked() and send_set_wb() (which gates on g_lens_matched). */
        if (prev_has != (has_lens ? 1u : 0u) || prev_matched != matched || prev_crc != crc) {
            __atomic_fetch_add(&g_revision, 1u, __ATOMIC_RELEASE);
        }
        STORE(&g_sync_dirty, 1u);
    }

    /* If a notification arrived while the mailbox was busy, force a fresh snapshot. */
    if (__atomic_exchange_n(&g_rx_overflow, 0u, __ATOMIC_ACQ_REL)) {
        STORE(&g_need_query, 1u);
    }

    /* 2. Persist menu toggle changes to eMMC (off UI thread). */
    if (__atomic_exchange_n(&g_cfg_dirty, 0u, __ATOMIC_ACQ_REL)) {
        save_cfg_emmc(LOAD(&g_menu_on));
    }

    /* 3. Push active gain/disable command to CP when dirty. */
    if (__atomic_exchange_n(&g_sync_dirty, 0u, __ATOMIC_ACQ_REL)) {
        send_set_wb();
    }

    /* 4. Immediate boot/wake force query + gentle ~1s change-only hot-swap poll (only when table loaded). */
    if (LOAD(&g_table_valid)) {
        if (__atomic_exchange_n(&g_need_query, 0u, __ATOMIC_ACQ_REL)) {
            g_query_ticks = 0u;
            send_query_lens(1u);
        } else if (++g_query_ticks >= 10u) {
            g_query_ticks = 0u;
            send_query_lens(0u);
        }
    }
}

#endif /* !R5_LENSWB_HOST_TEST */
