#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "r5_dcal.h"

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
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
static uint32_t fnv1a_wire(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        uint8_t b = (i >= 12u && i < 16u) ? 0u : p[i];
        h ^= b;
        h *= 16777619u;
    }
    return h;
}

static void reseal(uint8_t buf[DCAL_FILE_SIZE]) {
    put32(buf + 12u, crc32_ieee(buf + 16u, DCAL_FILE_SIZE - 16u));
}

static void fill_r5_analytic_bytes(uint8_t *ap) {
    /* Real A7R5 linear-light M_wb (R5_LCD_PHYSICS_AND_CALIBRATION.md) in Q14 (16384 = 1.0) */
    static const double k_mwb[9] = {
         0.8008,  0.2093, -0.0101,
         0.0326,  0.9704, -0.0031,
         0.0107,  0.0857,  0.9035,
    };
    put32(ap + 0x000u, DCAL_AF_ENABLE | DCAL_AF_LIN_MTX | DCAL_AF_DEGAMMA | DCAL_AF_REGAMMA);
    for (unsigned i = 0; i < 9u; i++) {
        int32_t q14 = (int32_t)llround(k_mwb[i] * 16384.0);
        put32(ap + 0x004u + i * 4u, (uint32_t)q14);
    }
    for (unsigned i = 0; i < 257u; i++) {
        double u = (double)i / 256.0;
        uint32_t v = (uint32_t)llround(pow(u, 2.2) * 1048576.0);
        if (i == 0u) v = 0u;
        if (v > DCAL_DEGAMMA_MAX) v = DCAL_DEGAMMA_MAX;
        put32(ap + 0x028u + i * 4u, v);
    }
    for (unsigned i = 0; i < 16u; i++) {
        double u = (double)i / 1048576.0;
        uint16_t v = (uint16_t)llround(pow(u, 1.0 / 2.2) * 8191.0);
        if (i == 0u) v = 0u;
        put16(ap + 0x42cu + i * 2u, v);
    }
    for (unsigned oct = 0; oct < 16u; oct++) {
        uint32_t base = 1u << (oct + 4u);
        uint32_t step = 1u << oct;
        for (unsigned sub = 0; sub < 16u; sub++) {
            uint32_t lin = base + sub * step;
            double u = (double)lin / 1048576.0;
            uint16_t v = (uint16_t)llround(pow(u, 1.0 / 2.2) * 8191.0);
            if (v > DCAL_REGAMMA_MAX) v = (uint16_t)DCAL_REGAMMA_MAX;
            put16(ap + 0x42cu + (16u + (oct << 4) + sub) * 2u, v);
        }
    }
    put16(ap + 0x42cu + 272u * 2u, (uint16_t)DCAL_REGAMMA_MAX);
    put16(ap + 0x42cu + 273u * 2u, 0u);
}

static uint32_t cp_eval_degamma(const struct r5_dcal_analytic *a, uint32_t q13) {
    uint32_t v = (q13 >= 8191u) ? 8192u : q13;
    uint32_t idx = v >> 5;
    uint32_t frac = v & 31u;
    if (idx >= 256u) return a->degamma[256u];
    uint32_t y0 = a->degamma[idx];
    uint32_t y1 = a->degamma[idx + 1u];
    return y0 + (((y1 - y0) * frac + 16u) >> 5);
}

static uint16_t cp_eval_regamma(const struct r5_dcal_analytic *a, int64_t lin) {
    if (lin <= 0) return 0u;
    if (lin >= (int64_t)DCAL_DEGAMMA_MAX) return (uint16_t)DCAL_REGAMMA_MAX;
    uint32_t u = (uint32_t)lin;
    if (u < 16u) return a->regamma[u];
    uint32_t msb = 31u - (uint32_t)__builtin_clz(u); /* 4..19 */
    uint32_t sh = msb - 4u;                          /* 0..15 */
    uint32_t idx = 16u + (sh << 4) + ((u >> sh) & 15u);
    uint32_t y0 = a->regamma[idx];
    uint32_t y1 = a->regamma[idx + 1u];
    if (sh == 0u) return (uint16_t)y0;
    uint32_t frac = u & ((1u << sh) - 1u);
    return (uint16_t)(y0 + (((y1 - y0) * frac + (1u << (sh - 1u))) >> sh));
}

int main(void) {
    uint8_t buf[DCAL_FILE_SIZE];
    struct r5_dcal_profile lcd;
    struct r5_dcal_analytic ana;
    uint32_t master = 99u;

    /* 1. Empty DCL4 v4 file (0-byte SD file clear path) */
    r5_dcal_encode_empty(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) == 0);
    assert(master == 0u && lcd.flags == 0u && ana.flags == 0u);
    assert(lcd.vph_cabc_en == 0u && lcd.vph_cabc_mode == 0u);
    assert(lcd.vph_cabc_p4[2] == 0x10u && lcd.vph_cabc_p4[3] == 0x20u);
    assert(lcd.ycc2rgb[0] == 256 && lcd.ycc2rgb[4] == -48 && lcd.ycc2rgb[6] == 403);
    assert(ana.lin_mtx[0] == 16384 && ana.lin_mtx[4] == 16384 && ana.lin_mtx[8] == 16384);
    assert(ana.degamma[0] == 0u && ana.degamma[256] == DCAL_DEGAMMA_MAX);
    assert(ana.regamma[0] == 0u && ana.regamma[272] == DCAL_REGAMMA_MAX && ana.regamma[273] == 0u);

    /* 2. Strictly reject legacy DCL3 (864 B), DCL2 (800 B), DCL1 (712 B) */
    uint8_t old_v3[864];
    memset(old_v3, 0, sizeof(old_v3));
    put32(old_v3 + 0u, 0x334C4344u); /* "DCL3" */
    put32(old_v3 + 4u, 3u);
    put32(old_v3 + 8u, 864u);
    put32(old_v3 + 16u, 1u);
    put32(old_v3 + 12u, crc32_ieee(old_v3 + 16u, sizeof(old_v3) - 16u));
    assert(r5_dcal_parse(old_v3, sizeof(old_v3), &lcd, &ana, &master) != 0);

    uint8_t old_v2[800];
    memset(old_v2, 0, sizeof(old_v2));
    put32(old_v2 + 0u, 0x324C4344u); /* "DCL2" */
    put32(old_v2 + 4u, 2u);
    put32(old_v2 + 8u, 800u);
    put32(old_v2 + 12u, crc32_ieee(old_v2 + 16u, sizeof(old_v2) - 16u));
    assert(r5_dcal_parse(old_v2, sizeof(old_v2), &lcd, &ana, &master) != 0);

    /* Also reject 2,064 B file with old DCL3 magic or version 3 */
    r5_dcal_encode_empty(buf);
    put32(buf + 0u, 0x334C4344u);
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) != 0);

    r5_dcal_encode_empty(buf);
    put32(buf + 4u, 3u);
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) != 0);

    /* 3. Valid DCL4 v4 with VPH P1 base + real A7R5 analytic calibration */
    r5_dcal_encode_empty(buf);
    put32(buf + 16u, 1u); /* master_enable = 1 */
    uint8_t *lp = buf + 32u;
    uint8_t *ap = buf + 32u + DCAL_PROFILE_SIZE;
    uint32_t fl = DCAL_F_ENABLE | DCAL_F_GAIN | DCAL_F_MTX2 | DCAL_F_GAMMA_SCALE
                | DCAL_F_CHROMA4Q_BYPASS | DCAL_F_ENH8_BYPASS | DCAL_F_VPH_CABC_BYPASS
                | DCAL_F_YCC2RGB_CUSTOM | DCAL_F_ANALYTIC;
    put32(lp + 0u, fl);
    put16(lp + 4u, 248u); put16(lp + 6u, 253u); put16(lp + 8u, 256u);
    const int16_t ym601[9] = {256, 256, 256, 0, -88, 454, 359, -183, 0};
    for (unsigned i = 0; i < 9u; i++) put16(lp + 396u + i * 2u, (uint16_t)ym601[i]);
    fill_r5_analytic_bytes(ap);
    reseal(buf);

    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) == 0);
    assert(master == 1u && lcd.flags == fl);
    assert(ana.flags == (DCAL_AF_ENABLE | DCAL_AF_LIN_MTX | DCAL_AF_DEGAMMA | DCAL_AF_REGAMMA));
    assert(ana.lin_mtx[0] == 13120 && ana.lin_mtx[1] == 3429 && ana.lin_mtx[2] == -165);
    assert(ana.degamma[0] == 0u && ana.degamma[256] == DCAL_DEGAMMA_MAX);
    assert(ana.regamma[0] == 0u && ana.regamma[272] == DCAL_REGAMMA_MAX && ana.regamma[273] == 0u);

    /* 4. Reject bad CRC, unknown flags, out-of-range analytic fields, and monotonicity violations */
    buf[32u + DCAL_PROFILE_SIZE + 8u] ^= 1u;
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) != 0);
    buf[32u + DCAL_PROFILE_SIZE + 8u] ^= 1u;
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) == 0);

    put32(lp + 0u, fl | (1u << 17)); /* unknown lcd flag */
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) != 0);
    put32(lp + 0u, fl);

    put32(ap + 0x000u, DCAL_AF_VALID_MASK | (1u << 4)); /* unknown analytic flag */
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) != 0);
    put32(ap + 0x000u, DCAL_AF_VALID_MASK);

    /* lin_mtx out-of-range (> 65535 and < -65536) */
    uint32_t saved_m0 = get32(ap + 0x004u);
    put32(ap + 0x004u, (uint32_t)65536);
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) != 0);
    put32(ap + 0x004u, (uint32_t)(-65537));
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) != 0);
    put32(ap + 0x004u, saved_m0);

    /* degamma[0] != 0, non-monotonic dip, and > 1048576 */
    put32(ap + 0x028u, 1u);
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) != 0);
    put32(ap + 0x028u, 0u);

    uint32_t saved_dg100 = get32(ap + 0x028u + 100u * 4u);
    put32(ap + 0x028u + 100u * 4u, get32(ap + 0x028u + 99u * 4u) - 1u);
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) != 0);
    put32(ap + 0x028u + 100u * 4u, saved_dg100);

    put32(ap + 0x028u + 256u * 4u, DCAL_DEGAMMA_MAX + 1u);
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) != 0);
    put32(ap + 0x028u + 256u * 4u, DCAL_DEGAMMA_MAX);

    /* regamma[0] != 0, non-monotonic dip, > 8191, and regamma[273] != 0 */
    put16(ap + 0x42cu, 1u);
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) != 0);
    put16(ap + 0x42cu, 0u);

    uint16_t saved_rg100 = (uint16_t)(ap[0x42cu + 100u * 2u] | (ap[0x42cu + 100u * 2u + 1u] << 8));
    put16(ap + 0x42cu + 100u * 2u, (uint16_t)(saved_rg100 - 100u));
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) != 0);
    put16(ap + 0x42cu + 100u * 2u, saved_rg100);

    put16(ap + 0x42cu + 272u * 2u, 8192u);
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) != 0);
    put16(ap + 0x42cu + 272u * 2u, 8191u);

    put16(ap + 0x42cu + 273u * 2u, 1u);
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) != 0);
    put16(ap + 0x42cu + 273u * 2u, 0u);

    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &ana, &master) == 0);

    /* 5. VPH-only runtime packet plus legacy analytic serialization fixture */
    uint8_t pkt_lcd[DCAL_SET_LCD_LEN];
    uint8_t pkt_ana[DCAL_SET_ANALYTIC_LEN];

    r5_dcal_build_set_lcd_pkt(&lcd, 1u, 7u, pkt_lcd);
    r5_dcal_build_set_analytic_pkt(&ana, 1u, pkt_ana);
    assert(pkt_lcd[0] == DCAL_IPC_TAG && pkt_lcd[1] == 4u && pkt_lcd[2] == DCAL_OP_SET_LCD && pkt_lcd[3] == 1u);
    assert(get32(pkt_lcd + 4u) == DCAL_FILE_MAGIC && get32(pkt_lcd + 8u) == 7u);
    assert(get32(pkt_lcd + 12u) == fnv1a_wire(pkt_lcd, DCAL_SET_LCD_LEN));
    assert(get32(pkt_lcd + 16u) == (fl & ~DCAL_F_ANALYTIC));
    assert(lcd.flags == fl);

    assert(pkt_ana[0] == DCAL_IPC_TAG && pkt_ana[1] == 4u && pkt_ana[2] == DCAL_OP_SET_ANALYTIC && pkt_ana[3] == 1u);
    assert(get32(pkt_ana + 4u) == DCAL_FILE_MAGIC);
    assert(get32(pkt_ana + 8u) == crc32_ieee(pkt_ana + 16u, DCAL_ANALYTIC_SIZE));
    assert(get32(pkt_ana + 12u) == fnv1a_wire(pkt_ana, DCAL_SET_ANALYTIC_LEN));
    assert(get32(pkt_ana + 16u) == (DCAL_AF_ENABLE | DCAL_AF_LIN_MTX | DCAL_AF_DEGAMMA | DCAL_AF_REGAMMA));

    /* OFF state: both packets carry active == 0 and identity/zero flags */
    r5_dcal_build_set_lcd_pkt(&lcd, 0u, 8u, pkt_lcd);
    r5_dcal_build_set_analytic_pkt(&ana, 0u, pkt_ana);
    assert(pkt_lcd[3] == 0u && get32(pkt_lcd + 16u) == 0u);
    assert(get32(pkt_lcd + 12u) == fnv1a_wire(pkt_lcd, DCAL_SET_LCD_LEN));
    assert(pkt_ana[3] == 0u && get32(pkt_ana + 16u) == 0u);
    assert(get32(pkt_ana + 8u) == crc32_ieee(pkt_ana + 16u, DCAL_ANALYTIC_SIZE));
    assert(get32(pkt_ana + 12u) == fnv1a_wire(pkt_ana, DCAL_SET_ANALYTIC_LEN));

    /* 6. Real A7R5 M_wb fixed-point composition accuracy across all 4,913 17^3 nodes (< 0.5/255) */
    static const double k_mwb[3][3] = {
        { 0.8008,  0.2093, -0.0101 },
        { 0.0326,  0.9704, -0.0031 },
        { 0.0107,  0.0857,  0.9035 },
    };
    double max_err_255 = 0.0;
    for (unsigned r = 0; r < 17u; r++) {
        for (unsigned g = 0; g < 17u; g++) {
            for (unsigned b = 0; b < 17u; b++) {
                uint32_t rq = (r == 16u) ? 8191u : (r << 9);
                uint32_t gq = (g == 16u) ? 8191u : (g << 9);
                uint32_t bq = (b == 16u) ? 8191u : (b << 9);
                uint32_t lr = cp_eval_degamma(&ana, rq);
                uint32_t lg = cp_eval_degamma(&ana, gq);
                uint32_t lb = cp_eval_degamma(&ana, bq);
                double er_lin = pow((double)rq / 8191.0, 2.2);
                double eg_lin = pow((double)gq / 8191.0, 2.2);
                double eb_lin = pow((double)bq / 8191.0, 2.2);
                for (unsigned c = 0; c < 3u; c++) {
                    int64_t acc = (int64_t)ana.lin_mtx[c * 3u + 0u] * (int64_t)lr
                                + (int64_t)ana.lin_mtx[c * 3u + 1u] * (int64_t)lg
                                + (int64_t)ana.lin_mtx[c * 3u + 2u] * (int64_t)lb;
                    int64_t lin_out = (acc + 8192) >> 14;
                    uint16_t q13_out = cp_eval_regamma(&ana, lin_out);
                    double exact_lin = k_mwb[c][0] * er_lin + k_mwb[c][1] * eg_lin + k_mwb[c][2] * eb_lin;
                    if (exact_lin < 0.0) exact_lin = 0.0;
                    if (exact_lin > 1.0) exact_lin = 1.0;
                    double exact_255 = pow(exact_lin, 1.0 / 2.2) * 255.0;
                    double got_255 = ((double)q13_out / 8191.0) * 255.0;
                    double err = fabs(got_255 - exact_255);
                    if (err > max_err_255) max_err_255 = err;
                }
            }
        }
    }
    assert(max_err_255 < 0.5);
    printf("dcal v4 host tests PASS (4913-node fixed-point max_err=%.4f/255)\n", max_err_255);
    return 0;
}
