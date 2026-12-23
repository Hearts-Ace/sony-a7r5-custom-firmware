#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "r5_dcal.h"

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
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

static void reseal(uint8_t buf[DCAL_FILE_SIZE]) {
    put32(buf + 12u, crc32_ieee(buf + 16u, DCAL_FILE_SIZE - 16u));
}

int main(void) {
    uint8_t buf[DCAL_FILE_SIZE];
    struct r5_dcal_profile lcd;
    uint32_t master = 99u;

    /* 1. Empty DCL3 v3 file (0-byte SD file clear path) */
    r5_dcal_encode_empty(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &master) == 0);
    assert(master == 0u && lcd.flags == 0u);
    assert(lcd.vph_cabc_en == 0u && lcd.vph_cabc_mode == 0u);
    assert(lcd.vph_cabc_p4[2] == 0x10u && lcd.vph_cabc_p4[3] == 0x20u);
    assert(lcd.vph_cabc_sub_en == 1u && lcd.vph_cabc_sub_thr == 0u);
    assert(lcd.ycc2rgb[0] == 256 && lcd.ycc2rgb[4] == -48 && lcd.ycc2rgb[6] == 403);

    /* 2. Strictly reject legacy DCL2 v2 (800 B) and DCL1 v1 (712 B) */
    uint8_t old_v2[800];
    memset(old_v2, 0, sizeof(old_v2));
    put32(old_v2 + 0u, 0x324C4344u); /* "DCL2" */
    put32(old_v2 + 4u, 2u);
    put32(old_v2 + 8u, 800u);
    put32(old_v2 + 16u, 1u);
    put32(old_v2 + 12u, crc32_ieee(old_v2 + 16u, sizeof(old_v2) - 16u));
    assert(r5_dcal_parse(old_v2, sizeof(old_v2), &lcd, &master) != 0);

    uint8_t old_v1[712];
    memset(old_v1, 0, sizeof(old_v1));
    put32(old_v1 + 0u, 0x324C4344u);
    put32(old_v1 + 4u, 1u);
    put32(old_v1 + 8u, 712u);
    put32(old_v1 + 12u, crc32_ieee(old_v1 + 16u, sizeof(old_v1) - 16u));
    assert(r5_dcal_parse(old_v1, sizeof(old_v1), &lcd, &master) != 0);

    /* Also reject 864-byte file with old DCL2 magic or version 2 */
    r5_dcal_encode_empty(buf);
    put32(buf + 0u, 0x324C4344u);
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &master) != 0);

    r5_dcal_encode_empty(buf);
    put32(buf + 4u, 2u);
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &master) != 0);

    /* 3. Valid DCL3 v3 with VPH CABC custom, CABC sub, and YCC2RGB custom */
    r5_dcal_encode_empty(buf);
    put32(buf + 16u, 1u); /* master_enable = 1 */
    uint8_t *lp = buf + 32u;
    uint32_t fl = DCAL_F_ENABLE | DCAL_F_CHROMA4Q_BYPASS | DCAL_F_ENH8_BYPASS
                | DCAL_F_VPH_CABC_CUSTOM | DCAL_F_VPH_CABC_SUB | DCAL_F_YCC2RGB_CUSTOM;
    put32(lp + 0u, fl);
    lp[382u] = 0u; /* vph_cabc_en = OFF */
    lp[383u] = 3u; /* vph_cabc_mode */
    lp[384u] = 2u; lp[385u] = 15u; lp[386u] = 16u; lp[387u] = 32u;
    lp[388u] = 0u; /* vph_cabc_sub_en */
    lp[389u] = 4u; lp[390u] = 5u; lp[391u] = 2u; lp[392u] = 3u;
    put16(lp + 394u, 320u); /* vph_cabc_sub_thr */
    const int16_t ym[9] = {256, 256, 256, 0, -48, 475, 403, -120, -12};
    for (unsigned i = 0; i < 9u; i++) put16(lp + 396u + i * 2u, (uint16_t)ym[i]);
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &master) == 0);
    assert(master == 1u && lcd.flags == fl);
    assert(lcd.vph_cabc_en == 0u && lcd.vph_cabc_mode == 3u && lcd.vph_cabc_p4[1] == 15u);
    assert(lcd.vph_cabc_sub_en == 0u && lcd.vph_cabc_sub_thr == 320u && lcd.vph_cabc_sub_p4[3] == 3u);
    assert(lcd.ycc2rgb[8] == -12);

    /* 4. Reject bad CRC, unknown flags, and out-of-range v3 fields */
    buf[32u + 383u] ^= 1u;
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &master) != 0);
    buf[32u + 383u] ^= 1u;
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &master) == 0);

    put32(lp + 0u, fl | (1u << 16));
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &master) != 0);
    put32(lp + 0u, fl);

    lp[382u] = 2u; /* vph_cabc_en > 1 */
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &master) != 0);
    lp[382u] = 0u;

    lp[385u] = 64u; /* vph_cabc_p4[1] > 63 */
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &master) != 0);
    lp[385u] = 15u;

    put16(lp + 394u, 512u); /* vph_cabc_sub_thr > 511 */
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &master) != 0);
    put16(lp + 394u, 320u);

    put16(lp + 396u, (uint16_t)(int16_t)1024); /* ycc2rgb > 1023 */
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &master) != 0);
    put16(lp + 396u, (uint16_t)(int16_t)256);
    reseal(buf);
    assert(r5_dcal_parse(buf, DCAL_FILE_SIZE, &lcd, &master) == 0);

    printf("dcal v3 host tests PASS\n");
    return 0;
}
