#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

typedef struct { int maxcode[17], mincode[17], valptr[17]; uint8_t vals[256]; } HuffDec;
static void build_huff_dec(const uint8_t bits[16], const uint8_t *vals, HuffDec *h) {
    int code = 0, k = 0;
    for (int l = 1; l <= 16; l++) {
        if (bits[l - 1] == 0) { h->maxcode[l] = -1; h->mincode[l] = 0; h->valptr[l] = 0; }
        else { h->valptr[l] = k; h->mincode[l] = code; k += bits[l - 1]; code += bits[l - 1]; h->maxcode[l] = code - 1; }
        code <<= 1;
    }
    memcpy(h->vals, vals, k);
}
typedef struct { const uint8_t *p, *end; uint64_t buf; int nbits; } BitReader;
static inline void br_fill(BitReader *br, int n) {
    while (br->nbits < n && br->p < br->end) {
        uint8_t b = *br->p++;
        if (b == 0xFF && br->p < br->end && *br->p == 0x00) br->p++;
        br->buf = (br->buf << 8) | b; br->nbits += 8;
    }
}
static inline int br_get(BitReader *br, int n) {
    if (n == 0) return 0;
    br_fill(br, n); br->nbits -= n;
    return (int)((br->buf >> br->nbits) & ((1u << n) - 1u));
}
static inline int huff_decode(BitReader *br, const HuffDec *h) {
    int code = 0;
    for (int l = 1; l <= 16; l++) {
        code = (code << 1) | br_get(br, 1);
        if (code <= h->maxcode[l]) return h->vals[h->valptr[l] + (code - h->mincode[l])];
    }
    return 0;
}
static int decode_ljpeg_tile(const uint8_t *tile, size_t len, uint16_t *out, int tile_w, int tile_h) {
    const uint8_t *p = tile + 2, *end = tile + len;
    int prec = 12, h = 0, w = 0, nc = 0;
    HuffDec huffs[4]; memset(huffs, 0, sizeof(huffs));
    int comp_ht[4] = {0, 0, 0, 0};
    const uint8_t *scan = NULL;
    while (p < end) {
        if (*p != 0xFF) break;
        while (p < end && *p == 0xFF) p++;
        if (p >= end) break;
        uint8_t m = *p++; if (m == 0xD9) break;
        int ln = (p[0] << 8) | p[1]; const uint8_t *pay = p + 2;
        if (m == 0xC3) { prec = pay[0]; h = (pay[1]<<8)|pay[2]; w = (pay[3]<<8)|pay[4]; nc = pay[5]; }
        else if (m == 0xC4) {
            const uint8_t *q = pay, *qend = p + ln;
            while (q < qend) {
                int th = (*q++) & 0x0F; const uint8_t *bits = q; q += 16;
                int sum = 0; for (int i = 0; i < 16; i++) sum += bits[i];
                build_huff_dec(bits, q, &huffs[th]); q += sum;
            }
        } else if (m == 0xDA) {
            int ns = pay[0];
            for (int c = 0; c < ns; c++) comp_ht[c] = (pay[1 + 2*c + 1] >> 4) & 0x0F;
            scan = p + ln; break;
        }
        p += ln;
    }
    if (!scan || w * nc != tile_w || h != tile_h) return -1;
    BitReader br = { scan, end, 0, 0 };
    int init_pred = 1 << (prec - 1);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            for (int c = 0; c < nc; c++) {
                int cat = huff_decode(&br, &huffs[comp_ht[c]]);
                int diff = 0;
                if (cat == 16) diff = 32768;
                else if (cat > 0) {
                    int bits = br_get(&br, cat);
                    diff = (bits < (1 << (cat - 1))) ? (bits - ((1 << cat) - 1)) : bits;
                }
                int pred = (x == 0 && y == 0) ? init_pred : (x == 0 ? out[(y - 1) * tile_w + c] : out[y * tile_w + (x - 1) * nc + c]);
                out[y * tile_w + x * nc + c] = (uint16_t)((pred + diff) & 0xFFFF);
            }
    return 0;
}
static int g_be = 0;
static uint16_t rd16(const uint8_t *p) { return g_be ? ((uint16_t)p[0]<<8 | p[1]) : ((uint16_t)p[1]<<8 | p[0]); }
static uint32_t rd32(const uint8_t *p) {
    return g_be ? ((uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | (uint32_t)p[2]<<8 | p[3])
                : ((uint32_t)p[3]<<24 | (uint32_t)p[2]<<16 | (uint32_t)p[1]<<8 | p[0]);
}
int main(int argc, char **argv) {
    if (argc != 3) return 1;
    FILE *f = fopen(argv[1], "rb"); if (!f) return 2;
    fseek(f, 0, SEEK_END); size_t sz = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(sz); if (!b || fread(b, 1, sz, f) != sz) return 3;
    fclose(f);
    g_be = (b[0] == 'M' && b[1] == 'M');
    uint32_t ifd0 = rd32(b + 4); uint16_t n = rd16(b + ifd0);
    int W = 0, H = 0, TW = 0, TH = 0, ntiles = 0;
    uint32_t toff_ptr = 0, tcnt_ptr = 0;
    for (int k = 0; k < n; k++) {
        const uint8_t *e = b + ifd0 + 2 + 12 * k;
        uint16_t tag = rd16(e), typ = rd16(e + 2);
        uint32_t cnt = rd32(e + 4);
        uint32_t val = (typ == 3 && cnt == 1) ? rd16(e + 8) : rd32(e + 8);
        if (tag == 256) W = (int)val; else if (tag == 257) H = (int)val;
        else if (tag == 322) TW = (int)val; else if (tag == 323) TH = (int)val;
        else if (tag == 324) { ntiles = (int)cnt; toff_ptr = val; }
        else if (tag == 325) { tcnt_ptr = val; }
    }
    int tx_n = (W + TW - 1) / TW;
    uint16_t *bayer = calloc((size_t)W * H, sizeof(uint16_t));
    uint16_t *tbuf = malloc((size_t)TW * TH * sizeof(uint16_t));
    for (int t = 0; t < ntiles; t++) {
        uint32_t toff = rd32(b + toff_ptr + 4 * t), tcnt = rd32(b + tcnt_ptr + 4 * t);
        if (decode_ljpeg_tile(b + toff, tcnt, tbuf, TW, TH) != 0) return 4;
        int tx = (t % tx_n) * TW, ty = (t / tx_n) * TH;
        for (int y = 0; y < TH && ty + y < H; y++) {
            int cw = (tx + TW <= W) ? TW : (W - tx);
            memcpy(bayer + (size_t)(ty + y) * W + tx, tbuf + (size_t)y * TW, (size_t)cw * sizeof(uint16_t));
        }
    }
    FILE *fo = fopen(argv[2], "wb"); if (!fo) return 5;
    fwrite(bayer, sizeof(uint16_t), (size_t)W * H, fo);
    fclose(fo); free(tbuf); free(bayer); free(b); return 0;
}
