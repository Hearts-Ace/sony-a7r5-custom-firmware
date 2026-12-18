#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "r5_lenswb.h"
#include "shared/r5_filter_menu423.h"
#include "shared/r5_sound_menu437.h"

_Static_assert(R5SOUND_ROW_FIRST + R5SOUND_ROW_COUNT <= R5SOUND_VOLUME_ROW_FIRST,
               "sound/volume row ID overlap");
_Static_assert(R5SOUND_VOLUME_ROW_FIRST + R5SOUND_VOLUME_ROW_COUNT <= R5_FILTER_ROW_FIRST,
               "volume/filter row ID overlap");
_Static_assert(R5_FILTER_ROW_FIRST + R5_FILTER_ROW_COUNT <= R5_LENSWB_ROW_FIRST,
               "filter/lenswb row ID overlap");
_Static_assert(R5_LENSWB_ROW_FIRST == 0x1680u, "lenswb row IDs must start at 0x1680");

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

static size_t build_bin(uint8_t *out, uint16_t count, const char **names,
                        const uint16_t *r_vals, const uint16_t *b_vals) {
    memset(out, 0, LWB_HEADER_SIZE + (size_t)count * LWB_ENTRY_SIZE);
    put32(out + 0, LWB_MAGIC);
    put16(out + 4, LWB_VERSION);
    put16(out + 6, LWB_ENTRY_SIZE);
    put16(out + 8, count);
    put16(out + 10, 0);
    for (uint16_t i = 0; i < count; i++) {
        uint8_t *e = out + LWB_HEADER_SIZE + (size_t)i * LWB_ENTRY_SIZE;
        size_t nl = strlen(names[i]);
        if (nl > LWB_NAME_LEN) nl = LWB_NAME_LEN;
        memcpy(e, names[i], nl);
        put16(e + 64, r_vals[i]);
        put16(e + 66, b_vals[i]);
    }
    put32(out + 12, crc32_ieee(out + LWB_HEADER_SIZE, (size_t)count * LWB_ENTRY_SIZE));
    return LWB_HEADER_SIZE + (size_t)count * LWB_ENTRY_SIZE;
}

int main(void) {
    uint8_t buf[LWB_MAX_FILE_SIZE + 68];
    struct r5_lenswb_table tbl;

    /* 1. Empty header (0-byte SD file clears eMMC via encode_empty) */
    r5_lenswb_encode_empty(buf);
    assert(r5_lenswb_parse(buf, LWB_HEADER_SIZE, &tbl) == 0);
    assert(tbl.count == 0);
    uint16_t r = 0, b = 0;
    assert(r5_lenswb_match(&tbl, "FE 50mm F1.2 GM", 15, &r, &b) == 0);

    /* 2. Valid 2-entry table with trailing spaces */
    const char *names2[2] = {"FE 50mm F1.2 GM   ", "FE 35mm F1.4 GM"};
    uint16_t rv2[2] = {264, 248};
    uint16_t bv2[2] = {242, 270};
    size_t len2 = build_bin(buf, 2, names2, rv2, bv2);
    assert(len2 == LWB_HEADER_SIZE + 2 * LWB_ENTRY_SIZE);
    assert(r5_lenswb_parse(buf, len2, &tbl) == 0);
    assert(tbl.count == 2);

    /* Match exact, match with camera trailing spaces, non-match */
    assert(r5_lenswb_match(&tbl, "FE 50mm F1.2 GM", 15, &r, &b) == 1);
    assert(r == 264 && b == 242);
    assert(r5_lenswb_match(&tbl, "FE 35mm F1.4 GM     ", 20, &r, &b) == 1);
    assert(r == 248 && b == 270);
    assert(r5_lenswb_match(&tbl, "FE 85mm F1.4 GM", 15, &r, &b) == 0);
    assert(r5_lenswb_match(&tbl, "", 0, &r, &b) == 0);
    assert(r5_lenswb_match(&tbl, "   ", 3, &r, &b) == 0);

    /* 3. Bad CRC rejected */
    buf[LWB_HEADER_SIZE + 64] ^= 1u;
    assert(r5_lenswb_parse(buf, len2, &tbl) != 0);
    buf[LWB_HEADER_SIZE + 64] ^= 1u;
    assert(r5_lenswb_parse(buf, len2, &tbl) == 0);

    /* 4. Out-of-range gain rejected (<180 or >350) */
    uint16_t rv_bad[1] = {179};
    uint16_t bv_ok[1] = {256};
    size_t len_bad = build_bin(buf, 1, names2, rv_bad, bv_ok);
    assert(r5_lenswb_parse(buf, len_bad, &tbl) != 0);
    rv_bad[0] = 351;
    len_bad = build_bin(buf, 1, names2, rv_bad, bv_ok);
    assert(r5_lenswb_parse(buf, len_bad, &tbl) != 0);

    /* 5. Max 10 entries accepted; 11 entries rejected */
    const char *names11[11] = {
        "L1", "L2", "L3", "L4", "L5", "L6", "L7", "L8", "L9", "L10", "L11"
    };
    uint16_t rv11[11] = {180, 200, 220, 240, 256, 260, 280, 300, 320, 350, 256};
    uint16_t bv11[11] = {350, 320, 300, 280, 256, 250, 240, 220, 200, 180, 256};
    size_t len10 = build_bin(buf, 10, names11, rv11, bv11);
    assert(len10 == LWB_MAX_FILE_SIZE);
    assert(r5_lenswb_parse(buf, len10, &tbl) == 0);
    assert(tbl.count == 10);
    assert(r5_lenswb_match(&tbl, "L10", 3, &r, &b) == 1 && r == 350 && b == 180);
    size_t len11 = build_bin(buf, 11, names11, rv11, bv11);
    assert(r5_lenswb_parse(buf, len11, &tbl) != 0);

    printf("lenswb host tests PASS\n");
    return 0;
}
