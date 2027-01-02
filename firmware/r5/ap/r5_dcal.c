/* LCD Display Color Calibration (AP resident DCL4 v4 profile + analytic + native menu 0x639).
 * Cold-boot SD import mirrors LENSWB: root DCAL.BIN, 0-byte clears eMMC, valid 2,064-byte
 * 'DCL4' v4 overwrites eMMC and enables LCD calibration (strictly rejects legacy DCL1..DCL3);
 * EVF stays 100% factory passthrough. */
#include "r5_dcal.h"
#ifndef R5_DCAL_HOST_TEST
#include "r5_lut_directory.h"
#include "r5_native_lut_directory.h"
#include "r5_runtime_session.h"
#include "r5_native_transport.h"

extern void *r5_stage411_dlsym(void *, const char *);
extern int r5_native_fsys_open(const char *, uint32_t, uint64_t *);
extern int r5_native_fsys_read(uint64_t, void *, uint64_t, uint64_t *);
extern int r5_native_fsys_close(uint64_t);
extern const unsigned char r5_native_menu_template[0xc0];
extern const unsigned char r5_native_row_template[0x80];
extern void r5_native_menu_insert(void *, const void *, const void *);
extern void r5_native_row_insert(void *, const void *, const void *);
#ifdef R5_MLUT_DIAG_HELP
extern const char *r5_mlut_diag_line(void);
#endif
#endif

#define LOAD(p)  __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)

#define DCAL_STORE_FILE    "DCAL.BIN"
#define DCAL_STORE_PENDING "DCAL.NEW"
#define DCAL_CFG_FILE      "DCAL_CFG.BIN"
#define DCAL_CFG_PENDING   "DCAL_CFG.NEW"
#define DCAL_CFG_SIZE      16u

static uint16_t get16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static int16_t gets16(const uint8_t *p) {
    return (int16_t)get16(p);
}
static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static int32_t gets32(const uint8_t *p) {
    return (int32_t)get32(p);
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
        for (unsigned b = 0; b < 8u; b++)
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return ~c;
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

static void profile_identity(struct r5_dcal_profile *p) {
    static const int16_t k_bt709[9] = {256, 256, 256, 0, -48, 475, 403, -120, 0};
    p->flags = 0u;
    p->gain_q8[0] = 256u;
    p->gain_q8[1] = 256u;
    p->gain_q8[2] = 256u;
    for (unsigned i = 0; i < 9u; i++)
        p->mtx2[i] = (i == 0u || i == 4u || i == 8u) ? 512 : 0;
    for (unsigned c = 0; c < 3u; c++)
        for (unsigned i = 0; i < 49u; i++)
            p->gamma[c][i] = 1024u;
    p->pad0 = 0u;
    for (unsigned i = 0; i < 16u; i++)
        p->name[i] = 0;
    for (unsigned i = 0; i < 32u; i++)
        p->chroma4q[i] = ((i & 15u) < 8u) ? 0x40u : 0x00u;
    p->enh_en = 0u;
    for (unsigned i = 0; i < 8u; i++)
        p->enh8[i] = 0u;
    p->dsi_wrcabc = 0u;
    p->vph_cabc_en = 0u;
    p->vph_cabc_mode = 0u;
    p->vph_cabc_p4[0] = 0x00u;
    p->vph_cabc_p4[1] = 0x00u;
    p->vph_cabc_p4[2] = 0x10u;
    p->vph_cabc_p4[3] = 0x20u;
    p->vph_cabc_sub_en = 1u;
    p->vph_cabc_sub_p4[0] = 5u;
    p->vph_cabc_sub_p4[1] = 5u;
    p->vph_cabc_sub_p4[2] = 1u;
    p->vph_cabc_sub_p4[3] = 3u;
    p->pad1 = 0u;
    p->vph_cabc_sub_thr = 0u;
    for (unsigned i = 0; i < 9u; i++)
        p->ycc2rgb[i] = k_bt709[i];
    p->pad2[0] = 0u;
    p->pad2[1] = 0u;
}

static void analytic_identity(struct r5_dcal_analytic *a) {
    a->flags = 0u;
    for (unsigned i = 0; i < 9u; i++)
        a->lin_mtx[i] = (i == 0u || i == 4u || i == 8u) ? 16384 : 0;
    for (unsigned i = 0; i < 257u; i++)
        a->degamma[i] = i << 12; /* Linear identity: i * 4096 in [0..1048576] */
    for (unsigned i = 0; i < 17u; i++)
        a->regamma[i] = 0u;
    for (unsigned oct = 0; oct < 16u; oct++) {
        uint32_t base = 1u << (oct + 4u);
        uint32_t step = 1u << oct;
        for (unsigned sub = 0; sub < 16u; sub++) {
            uint32_t lin = base + sub * step;
            uint32_t q13 = (lin * 8191u + 524288u) >> 20;
            if (q13 > DCAL_REGAMMA_MAX) q13 = DCAL_REGAMMA_MAX;
            a->regamma[16u + (oct << 4) + sub] = (uint16_t)q13;
        }
    }
    a->regamma[272u] = (uint16_t)DCAL_REGAMMA_MAX;
    a->regamma[273u] = 0u;
}

static void encode_profile(const struct r5_dcal_profile *p, uint8_t out[DCAL_PROFILE_SIZE]) {
    put32(out + 0, p->flags & DCAL_F_VALID_MASK);
    for (unsigned c = 0; c < 3u; c++)
        put16(out + 4u + c * 2u, p->gain_q8[c]);
    for (unsigned i = 0; i < 9u; i++)
        put16(out + 10u + i * 2u, (uint16_t)p->mtx2[i]);
    for (unsigned c = 0; c < 3u; c++)
        for (unsigned i = 0; i < 49u; i++)
            put16(out + 28u + (c * 49u + i) * 2u, p->gamma[c][i]);
    put16(out + 322u, 0u);
    for (unsigned i = 0; i < 16u; i++)
        out[324u + i] = (uint8_t)p->name[i];
    for (unsigned i = 0; i < 32u; i++)
        out[340u + i] = p->chroma4q[i];
    out[372u] = p->enh_en ? 1u : 0u;
    for (unsigned i = 0; i < 8u; i++)
        out[373u + i] = p->enh8[i];
    out[381u] = p->dsi_wrcabc;
    out[382u] = p->vph_cabc_en ? 1u : 0u;
    out[383u] = (uint8_t)(p->vph_cabc_mode & 7u);
    out[384u] = (uint8_t)(p->vph_cabc_p4[0] & 7u);
    out[385u] = (uint8_t)(p->vph_cabc_p4[1] & 63u);
    out[386u] = (uint8_t)(p->vph_cabc_p4[2] & 63u);
    out[387u] = (uint8_t)(p->vph_cabc_p4[3] & 63u);
    out[388u] = p->vph_cabc_sub_en ? 1u : 0u;
    out[389u] = (uint8_t)(p->vph_cabc_sub_p4[0] & 7u);
    out[390u] = (uint8_t)(p->vph_cabc_sub_p4[1] & 7u);
    out[391u] = (uint8_t)(p->vph_cabc_sub_p4[2] & 3u);
    out[392u] = (uint8_t)(p->vph_cabc_sub_p4[3] & 3u);
    out[393u] = 0u;
    put16(out + 394u, (uint16_t)(p->vph_cabc_sub_thr & 0x1ffu));
    for (unsigned i = 0; i < 9u; i++)
        put16(out + 396u + i * 2u, (uint16_t)p->ycc2rgb[i]);
    out[414u] = 0u;
    out[415u] = 0u;
}

static void encode_analytic(const struct r5_dcal_analytic *a, uint8_t out[DCAL_ANALYTIC_SIZE]) {
    put32(out + 0x000u, a->flags & DCAL_AF_VALID_MASK);
    for (unsigned i = 0; i < 9u; i++)
        put32(out + 0x004u + i * 4u, (uint32_t)a->lin_mtx[i]);
    for (unsigned i = 0; i < 257u; i++)
        put32(out + 0x028u + i * 4u, a->degamma[i]);
    for (unsigned i = 0; i < 273u; i++)
        put16(out + 0x42cu + i * 2u, a->regamma[i]);
    put16(out + 0x42cu + 273u * 2u, 0u);
}

void r5_dcal_encode_empty(uint8_t out[DCAL_FILE_SIZE]) {
    struct r5_dcal_profile id_lcd;
    struct r5_dcal_analytic id_ana;
    profile_identity(&id_lcd);
    analytic_identity(&id_ana);
    for (size_t i = 0; i < DCAL_FILE_SIZE; i++) out[i] = 0;
    put32(out + 0u, DCAL_FILE_MAGIC);
    put32(out + 4u, DCAL_FILE_VERSION);
    put32(out + 8u, DCAL_FILE_SIZE);
    put32(out + 16u, 0u); /* master_enable = 0 */
    encode_profile(&id_lcd, out + 32u);
    encode_analytic(&id_ana, out + 32u + DCAL_PROFILE_SIZE);
    put32(out + 12u, crc32_ieee(out + 16u, DCAL_FILE_SIZE - 16u));
}

int r5_dcal_parse(const uint8_t *bytes, size_t len,
                  struct r5_dcal_profile *out_lcd,
                  struct r5_dcal_analytic *out_analytic,
                  uint32_t *out_master) {
    if (!bytes || !out_lcd || len != DCAL_FILE_SIZE) return -1;
    if (get32(bytes + 0u) != DCAL_FILE_MAGIC) return -1;
    if (get32(bytes + 4u) != DCAL_FILE_VERSION) return -1;
    if (get32(bytes + 8u) != DCAL_FILE_SIZE) return -1;
    if (get32(bytes + 12u) != crc32_ieee(bytes + 16u, DCAL_FILE_SIZE - 16u)) return -1;

    uint32_t master = get32(bytes + 16u) ? 1u : 0u;
    const uint8_t *lp = bytes + 32u;
    struct r5_dcal_profile tmp;
    profile_identity(&tmp);
    uint32_t raw_flags = get32(lp + 0u);
    if ((raw_flags & ~DCAL_F_VALID_MASK) != 0u) return -1;
    tmp.flags = raw_flags;
    if ((tmp.flags & DCAL_F_GAIN) != 0u) {
        for (unsigned c = 0; c < 3u; c++) {
            uint16_t g = get16(lp + 4u + c * 2u);
            if (g < 1u || g > 512u) return -1;
            tmp.gain_q8[c] = g;
        }
    }
    if ((tmp.flags & DCAL_F_MTX2) != 0u) {
        for (unsigned i = 0; i < 9u; i++) {
            int16_t m = gets16(lp + 10u + i * 2u);
            if (m < -1024 || m > 1023) return -1;
            tmp.mtx2[i] = m;
        }
    }
    if ((tmp.flags & (DCAL_F_GAMMA_DIRECT | DCAL_F_GAMMA_SCALE)) != 0u) {
        for (unsigned c = 0; c < 3u; c++) {
            for (unsigned i = 0; i < 49u; i++) {
                uint16_t gv = get16(lp + 28u + (c * 49u + i) * 2u);
                if (gv > 2047u) return -1;
                tmp.gamma[c][i] = gv;
            }
        }
    }
    tmp.pad0 = 0u;
    for (unsigned i = 0; i < 16u; i++)
        tmp.name[i] = (char)lp[324u + i];
    tmp.name[15] = 0;
    if ((tmp.flags & DCAL_F_CHROMA4Q_CUSTOM) != 0u) {
        for (unsigned i = 0; i < 32u; i++)
            tmp.chroma4q[i] = lp[340u + i];
    }
    if ((tmp.flags & DCAL_F_ENH8_CUSTOM) != 0u) {
        tmp.enh_en = lp[372u] ? 1u : 0u;
        for (unsigned i = 0; i < 8u; i++)
            tmp.enh8[i] = lp[373u + i];
    }
    if ((tmp.flags & DCAL_F_DSI_WRCABC) != 0u) {
        tmp.dsi_wrcabc = lp[381u];
    }
    if ((tmp.flags & DCAL_F_VPH_CABC_CUSTOM) != 0u) {
        if (lp[382u] > 1u || lp[383u] > 7u || lp[384u] > 7u
            || lp[385u] > 63u || lp[386u] > 63u || lp[387u] > 63u) return -1;
        tmp.vph_cabc_en = lp[382u];
        tmp.vph_cabc_mode = lp[383u];
        for (unsigned i = 0; i < 4u; i++)
            tmp.vph_cabc_p4[i] = lp[384u + i];
    }
    if ((tmp.flags & DCAL_F_VPH_CABC_SUB) != 0u) {
        uint16_t thr = get16(lp + 394u);
        if (lp[388u] > 1u || lp[389u] > 7u || lp[390u] > 7u
            || lp[391u] > 3u || lp[392u] > 3u || thr > 511u) return -1;
        tmp.vph_cabc_sub_en = lp[388u];
        for (unsigned i = 0; i < 4u; i++)
            tmp.vph_cabc_sub_p4[i] = lp[389u + i];
        tmp.vph_cabc_sub_thr = thr;
    }
    if ((tmp.flags & DCAL_F_YCC2RGB_CUSTOM) != 0u) {
        for (unsigned i = 0; i < 9u; i++) {
            int16_t m = gets16(lp + 396u + i * 2u);
            if (m < -1024 || m > 1023) return -1;
            tmp.ycc2rgb[i] = m;
        }
    }

    const uint8_t *ap = bytes + 32u + DCAL_PROFILE_SIZE;
    struct r5_dcal_analytic tmp_a;
    analytic_identity(&tmp_a);
    uint32_t raw_aflags = get32(ap + 0x000u);
    if ((raw_aflags & ~DCAL_AF_VALID_MASK) != 0u) return -1;
    tmp_a.flags = raw_aflags;
    if ((raw_aflags & DCAL_AF_LIN_MTX) != 0u) {
        for (unsigned i = 0; i < 9u; i++) {
            int32_t m = gets32(ap + 0x004u + i * 4u);
            if (m < DCAL_LIN_MTX_MIN || m > DCAL_LIN_MTX_MAX) return -1;
            tmp_a.lin_mtx[i] = m;
        }
    }
    if ((raw_aflags & DCAL_AF_DEGAMMA) != 0u) {
        uint32_t prev = 0u;
        for (unsigned i = 0; i < 257u; i++) {
            uint32_t v = get32(ap + 0x028u + i * 4u);
            if (v > DCAL_DEGAMMA_MAX) return -1;
            if (i == 0u) {
                if (v != 0u) return -1;
            } else if (v < prev) {
                return -1;
            }
            tmp_a.degamma[i] = v;
            prev = v;
        }
    }
    if ((raw_aflags & DCAL_AF_REGAMMA) != 0u) {
        uint16_t prev = 0u;
        for (unsigned i = 0; i < 273u; i++) {
            uint16_t v = get16(ap + 0x42cu + i * 2u);
            if (v > DCAL_REGAMMA_MAX) return -1;
            if (i == 0u) {
                if (v != 0u) return -1;
            } else if (v < prev) {
                return -1;
            }
            tmp_a.regamma[i] = v;
            prev = v;
        }
        if (get16(ap + 0x42cu + 273u * 2u) != 0u) return -1;
        tmp_a.regamma[273u] = 0u;
    }

    *out_lcd = tmp;
    if (out_analytic) *out_analytic = tmp_a;
    if (out_master) *out_master = master;
    return 0;
}

void r5_dcal_build_set_lcd_pkt(const struct r5_dcal_profile *lcd, uint32_t active,
                               uint32_t seq, uint8_t out[DCAL_SET_LCD_LEN]) {
    for (size_t i = 0; i < DCAL_SET_LCD_LEN; i++) out[i] = 0u;
    struct r5_dcal_profile payload;
    uint32_t on = (active != 0u && lcd != 0) ? 1u : 0u;
    if (on) {
        payload = *lcd;
        payload.flags = (payload.flags & ~(DCAL_F_BYPASS | DCAL_F_ANALYTIC)) | DCAL_F_ENABLE;
    } else {
        profile_identity(&payload);
    }
    out[0] = DCAL_IPC_TAG;
    out[1] = DCAL_IPC_VER;
    out[2] = DCAL_OP_SET_LCD;
    out[3] = (uint8_t)on;
    put32(out + 4u, DCAL_FILE_MAGIC);
    put32(out + 8u, seq);
    encode_profile(&payload, out + 16u);
    put32(out + 12u, wire_fnv(out, DCAL_SET_LCD_LEN));
}

void r5_dcal_build_set_analytic_pkt(const struct r5_dcal_analytic *analytic, uint32_t active,
                                    uint8_t out[DCAL_SET_ANALYTIC_LEN]) {
    for (size_t i = 0; i < DCAL_SET_ANALYTIC_LEN; i++) out[i] = 0u;
    struct r5_dcal_analytic payload;
    uint32_t on = (active != 0u && analytic != 0 && (analytic->flags & DCAL_AF_ENABLE) != 0u) ? 1u : 0u;
    if (on) {
        payload = *analytic;
    } else {
        analytic_identity(&payload);
    }
    out[0] = DCAL_IPC_TAG;
    out[1] = DCAL_IPC_VER;
    out[2] = DCAL_OP_SET_ANALYTIC;
    out[3] = (uint8_t)on;
    put32(out + 4u, DCAL_FILE_MAGIC);
    encode_analytic(&payload, out + 16u);
    put32(out + 8u, crc32_ieee(out + 16u, DCAL_ANALYTIC_SIZE));
    put32(out + 12u, wire_fnv(out, DCAL_SET_ANALYTIC_LEN));
}

#ifndef R5_DCAL_HOST_TEST

/* Resident AP RAM state. */
static struct r5_dcal_profile g_lcd;
static uint32_t g_dcal_valid;
static uint32_t g_menu_on;
static uint32_t g_cfg_dirty;
static uint32_t g_sync_dirty;
static uint32_t g_sync_seq;
static uint32_t g_boot_done;
static uint32_t g_revision;
static uint32_t g_gui_revision;

/* Native menu descriptor & 2 rows (0=关, 1=开). */
struct dcal_pair { uint64_t key; const void *pointer; };
unsigned char r5_dcal_menu_descriptor[0xc0] __attribute__((aligned(8)));
static unsigned char g_rows[R5_DCAL_ROW_COUNT][0x80] __attribute__((aligned(8)));
static struct dcal_pair g_menu_pair, g_row_pairs[R5_DCAL_ROW_COUNT];
static unsigned g_menu_init;
static uint32_t g_cfg_fail_cnt;

int r5_dcal_boot_done(void) {
    return LOAD(&g_boot_done) != 0u;
}

static void bcopy_u8(unsigned char *d, const unsigned char *s, unsigned n) {
    while (n--) *d++ = *s++;
}
static void put32_d(unsigned char *d, unsigned off, uint32_t v) {
    for (unsigned i = 0; i < 4u; i++) d[off + i] = (unsigned char)(v >> (8u * i));
}
static void putptr_d(unsigned char *d, unsigned off, const void *v) {
    uintptr_t x = (uintptr_t)v;
    for (unsigned i = 0; i < sizeof x; i++) d[off + i] = (unsigned char)(x >> (8u * i));
}
static unsigned ret_yes(void) { return 1u; }

int r5_dcal_menu_blocked(void) {
    return !LOAD(&g_dcal_valid);
}

unsigned r5_dcal_menu_selected(void) {
    if (r5_dcal_menu_blocked()) return 0u;
    return LOAD(&g_menu_on) ? 1u : 0u;
}

void r5_dcal_menu_stage(unsigned raw) {
    (void)raw;
}

int r5_dcal_menu_commit(unsigned alias) {
    unsigned n = alias - R5_DCAL_ROW_FIRST;
    if (n >= R5_DCAL_ROW_COUNT || r5_dcal_menu_blocked()) return -1;
    STORE(&g_menu_on, n ? 1u : 0u);
    STORE(&g_cfg_fail_cnt, 0u);
    STORE(&g_cfg_dirty, 1u);
    STORE(&g_sync_dirty, 1u);
    __atomic_fetch_add(&g_revision, 1u, __ATOMIC_RELEASE);
    return 0;
}

unsigned r5_dcal_menu_row_available(unsigned id) {
    unsigned n = id - R5_DCAL_ROW_FIRST;
    return n < R5_DCAL_ROW_COUNT && !r5_dcal_menu_blocked();
}

unsigned r5_dcal_menu_gui_changed(void) {
    unsigned rev = LOAD(&g_revision);
    if (rev == g_gui_revision) return 0u;
    g_gui_revision = rev;
    return 1u;
}

static void menu_init(void) {
    if (LOAD(&g_menu_init)) return;
    unsigned char *d = r5_dcal_menu_descriptor;
    bcopy_u8(d, r5_native_menu_template, 0xc0);
    put32_d(d, 0, R5_DCAL_TITLE_RESOURCE);
    put32_d(d, 4, ~0u);
    put32_d(d, 8, ~0u);
    put32_d(d, 0x0c, R5_DCAL_HELP_RESOURCE);
    put32_d(d, 0x10, ~0u);
    put32_d(d, 0x18, 0x20000001u);
    put32_d(d, 0x1c, 0x20000001u);
    put32_d(d, 0x20, 0x2edu);
    put32_d(d, 0x24, 0x4cfu);
    put32_d(d, 0x54, R5_DCAL_ROW_COUNT);
    putptr_d(d, 0x58, g_rows);
    put32_d(d, 0x60, 0x02002290u);
    put32_d(d, 0x64, 0x39fcu);
    putptr_d(d, 0x70, (const void *)ret_yes);
    putptr_d(d, 0x78, (const void *)r5_dcal_menu_selected);
    putptr_d(d, 0x80, (const void *)r5_dcal_menu_stage);
    putptr_d(d, 0x88, (const void *)r5_dcal_menu_commit);
    putptr_d(d, 0x90, 0);
    putptr_d(d, 0x98, 0);
    putptr_d(d, 0xa0, 0);
    putptr_d(d, 0xa8, (const void *)r5_dcal_menu_blocked);
    putptr_d(d, 0xb0, 0);
    for (unsigned n = 0; n < R5_DCAL_ROW_COUNT; n++) {
        unsigned char *r = g_rows[n];
        bcopy_u8(r, r5_native_row_template, 0x80);
        put32_d(r, 0, R5_DCAL_ROW_FIRST + n);
        put32_d(r, 4, R5_DCAL_ROW_FIRST + n);
        put32_d(r, 8, R5_DCAL_NAME_RESOURCE + n);
        put32_d(r, 0x0c, ~0u);
        put32_d(r, 0x10, R5_DCAL_HELP_RESOURCE);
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
        g_row_pairs[n].key = R5_DCAL_ROW_FIRST + n;
        g_row_pairs[n].pointer = r;
    }
    g_menu_pair.key = R5_DCAL_MENU_ID;
    g_menu_pair.pointer = d;
    STORE(&g_menu_init, 1u);
}

void r5_dcal_menu_register_extra(void *m) {
    menu_init();
    r5_native_menu_insert(m, &g_menu_pair, &g_menu_pair + 1);
}

void r5_dcal_rows_register_extra(void *m) {
    menu_init();
    r5_native_row_insert(m, g_row_pairs, g_row_pairs + R5_DCAL_ROW_COUNT);
}

const char *r5_dcal_menu_text(unsigned id) {
    if (id == R5_DCAL_TITLE_RESOURCE) return "屏幕校色";
    if (id == R5_DCAL_NAME_RESOURCE) return "关";
    if (id == R5_DCAL_NAME_RESOURCE + 1u) return "开";
    if (id == R5_DCAL_HELP_RESOURCE) {
#ifdef R5_MLUT_DIAG_HELP
        const char *diag = r5_mlut_diag_line();
        if (diag) return diag;
#endif
        if (!LOAD(&g_dcal_valid)) return "未导入校准文件（SD根目录DCAL.BIN）";
        return "已加载LCD校色数据；开/关实时生效（EVF原厂直通）";
    }
    return 0;
}

/* eMMC atomic file helpers (mirroring r5_lenswb.c). */
struct dcal_store {
    struct r5_lut_directory dir;
    void (*free_fn)(void *);
};

static int dcal_store_begin(struct dcal_store *s) {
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

static void dcal_store_end(struct dcal_store *s) {
    if (s->dir.phase == 2) (void)r5_lut_directory_release(&s->dir);
}

static int dcal_emmc_read(struct r5_lut_directory *d, const char *name,
                          uint8_t *buf, size_t max_len, size_t *out_len) {
    int fd = d->api.openat(d->fd, name, 0x8000, 0);
    if (fd < 0) return -1;
    size_t used = 0;
    int rc = 0;
    for (unsigned calls = 0; calls < 64u && used < max_len + 1u; calls++) {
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

static int dcal_emmc_atomic_write(struct r5_lut_directory *d, const char *pending,
                                  const char *final_name, const uint8_t *data, size_t len) {
    if (len > DCAL_FILE_SIZE) return -1;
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

static void cfg_encode(uint32_t enabled, uint8_t out[DCAL_CFG_SIZE]) {
    put32(out + 0, DCAL_FILE_MAGIC);
    put32(out + 4, DCAL_FILE_VERSION);
    put32(out + 8, enabled ? 1u : 0u);
    put32(out + 12, crc32_ieee(out, 12u));
}

static int cfg_decode(const uint8_t buf[DCAL_CFG_SIZE], uint32_t *out_enabled) {
    if (get32(buf + 0) != DCAL_FILE_MAGIC || get32(buf + 4) != DCAL_FILE_VERSION) return -1;
    uint32_t en = get32(buf + 8);
    if (en > 1u) return -1;
    if (get32(buf + 12) != crc32_ieee(buf, 12u)) return -1;
    *out_enabled = en;
    return 0;
}

static int save_cfg_emmc(uint32_t enabled) {
    struct dcal_store s = {0};
    uint8_t buf[DCAL_CFG_SIZE];
    if (dcal_store_begin(&s)) return -1;
    cfg_encode(enabled, buf);
    int rc = dcal_emmc_atomic_write(&s.dir, DCAL_CFG_PENDING, DCAL_CFG_FILE, buf, DCAL_CFG_SIZE);
    dcal_store_end(&s);
    return rc;
}

void r5_dcal_boot(const uint32_t media_live[2], uint32_t required_mask, int cold) {
    if (!r5_session_current()) return;
    if (cold || !LOAD(&g_boot_done)) {
        struct timespec64 { int64_t sec, ns; };
        int (*sleep_fn)(const struct timespec64 *, struct timespec64 *) =
            (void *)r5_stage411_dlsym(0, "nanosleep");
        const struct timespec64 delay = {0, 100000000};
        uint8_t buf[DCAL_FILE_SIZE + 1u];
        int imported = 0;
        struct r5_dcal_profile parsed;
        uint32_t parsed_master = 0u;
        uint32_t tried_mask = 0u;

        /* 1. Scan SD slots for root DCAL.BIN (0-byte clears, valid 2,064B DCL4 v4 overwrites). */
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
                char path[16] = "A:/DCAL.BIN";
                path[0] = drive;
                uint64_t handle = 0;
                if (r5_native_fsys_open(path, 1u, &handle) != 0) continue;
                size_t used = 0;
                int read_ok = 0;
                for (unsigned calls = 0u; calls < 64u && used < DCAL_FILE_SIZE + 1u; calls++) {
                    uint64_t req = (uint64_t)((DCAL_FILE_SIZE + 1u) - used);
                    uint64_t got = 0;
                    if (r5_native_fsys_read(handle, buf + used, req, &got) != 0 || got > req) break;
                    used += (size_t)got;
                    if (got == 0u) { read_ok = 1; break; }
                }
                if (r5_native_fsys_close(handle) != 0) read_ok = 0;
                if (!read_ok || used > DCAL_FILE_SIZE) continue;
                if (used == 0u) {
                    r5_dcal_encode_empty(buf);
                    used = DCAL_FILE_SIZE;
                }
                if (r5_dcal_parse(buf, used, &parsed, 0, &parsed_master) == 0) {
                    imported = 1;
                }
            }
            if (imported || (required_mask & ~tried_mask) == 0u) break;
            if (!sleep_fn || wait_tick == 24u || sleep_fn(&delay, 0)) break;
        }

        /* 2. Publish imported DCL4 or load existing eMMC DCL4 + persisted toggle.
         * Legacy DCL1..DCL3 files left on eMMC are rejected silently -> factory passthrough. */
        struct dcal_store s = {0};
        if (dcal_store_begin(&s) == 0) {
            int have_profile = 0;
            int import_committed = 0;
            uint32_t master_en = 0u;
            if (imported) {
                uint8_t prev_buf[DCAL_FILE_SIZE + 1u];
                size_t prev_len = 0;
                int same_as_emmc = 0;
                if (dcal_emmc_read(&s.dir, DCAL_STORE_FILE, prev_buf, DCAL_FILE_SIZE, &prev_len) == 0
                    && prev_len == DCAL_FILE_SIZE) {
                    same_as_emmc = 1;
                    for (size_t i = 0; i < DCAL_FILE_SIZE; i++) {
                        if (prev_buf[i] != buf[i]) { same_as_emmc = 0; break; }
                    }
                }
                if (same_as_emmc) {
                    /* SD DCAL.BIN unchanged vs eMMC: skip redundant write and preserve saved DCAL_CFG.BIN toggle. */
                    g_lcd = parsed;
                    master_en = parsed_master;
                    have_profile = 1;
                } else if (dcal_emmc_atomic_write(&s.dir, DCAL_STORE_PENDING, DCAL_STORE_FILE,
                                                  buf, DCAL_FILE_SIZE) == 0) {
                    g_lcd = parsed;
                    master_en = parsed_master;
                    have_profile = 1;
                    import_committed = 1;
                }
            }
            if (!have_profile) {
                size_t got_len = 0;
                if (dcal_emmc_read(&s.dir, DCAL_STORE_FILE, buf, DCAL_FILE_SIZE, &got_len) == 0
                    && r5_dcal_parse(buf, got_len, &parsed, 0, &parsed_master) == 0) {
                    g_lcd = parsed;
                    master_en = parsed_master;
                    have_profile = 1;
                }
            }
            uint32_t dcal_valid = (have_profile && master_en != 0u && (g_lcd.flags & DCAL_F_ENABLE) != 0u) ? 1u : 0u;
            if (!dcal_valid) {
                profile_identity(&g_lcd);
            }
            STORE(&g_dcal_valid, dcal_valid);

            if (import_committed) {
                /* Fresh valid import activates immediately; 0-byte clear turns off (dcal_valid == 0). */
                uint32_t next_on = dcal_valid ? 1u : 0u;
                STORE(&g_menu_on, next_on);
                STORE(&g_cfg_fail_cnt, 0u);
                uint8_t cfg_out[DCAL_CFG_SIZE];
                cfg_encode(next_on, cfg_out);
                if (dcal_emmc_atomic_write(&s.dir, DCAL_CFG_PENDING, DCAL_CFG_FILE, cfg_out, DCAL_CFG_SIZE) != 0) {
                    STORE(&g_cfg_dirty, 1u);
                }
            } else {
                uint8_t cfg_buf[DCAL_CFG_SIZE + 1u];
                size_t cfg_len = 0;
                uint32_t enabled = dcal_valid ? 1u : 0u;
                if (dcal_emmc_read(&s.dir, DCAL_CFG_FILE, cfg_buf, DCAL_CFG_SIZE, &cfg_len) == 0
                    && cfg_len == DCAL_CFG_SIZE
                    && cfg_decode(cfg_buf, &enabled) == 0) {
                    if (!dcal_valid && enabled != 0u) {
                        STORE(&g_menu_on, 0u);
                        STORE(&g_cfg_dirty, 1u);
                    } else {
                        STORE(&g_menu_on, enabled);
                    }
                } else {
                    STORE(&g_menu_on, dcal_valid ? 1u : 0u);
                }
            }
            dcal_store_end(&s);
            STORE(&g_boot_done, 1u);
            __atomic_fetch_add(&g_revision, 1u, __ATOMIC_RELEASE);
        }
    }
    /* Push current LCD calibration state to CP on both cold boot and warm wake. */
    STORE(&g_sync_dirty, 1u);
}

static void send_set_lcd(void) {
    uint8_t pkt_lcd[DCAL_SET_LCD_LEN];
    /* Keep DCL4 on disk. Only send the VPH P1 profile. The analytic
     * transform used the unsafe secondary VDF transfer in 4.95. */
    uint32_t active = (LOAD(&g_dcal_valid) && LOAD(&g_menu_on)) ? 1u : 0u;
    r5_dcal_build_set_lcd_pkt(&g_lcd, active, ++g_sync_seq, pkt_lcd);
    if (r5_native_ap_send(0, pkt_lcd, DCAL_SET_LCD_LEN) != 0) {
        STORE(&g_sync_dirty, 1u);
    }
}

void r5_dcal_service(void) {
    if (!LOAD(&g_boot_done) || !r5_session_current()) return;

    if (__atomic_exchange_n(&g_cfg_dirty, 0u, __ATOMIC_ACQ_REL)) {
        if (save_cfg_emmc(LOAD(&g_menu_on)) == 0) {
            STORE(&g_cfg_fail_cnt, 0u);
        } else {
            uint32_t fails = LOAD(&g_cfg_fail_cnt) + 1u;
            STORE(&g_cfg_fail_cnt, fails);
            if (fails < 3u) {
                STORE(&g_cfg_dirty, 1u);
            }
        }
    }

    if (__atomic_exchange_n(&g_sync_dirty, 0u, __ATOMIC_ACQ_REL)) {
        send_set_lcd();
    }
}

#endif /* !R5_DCAL_HOST_TEST */
