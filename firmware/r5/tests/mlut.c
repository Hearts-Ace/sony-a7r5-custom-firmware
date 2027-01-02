#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "r5_mlut.h"

static uint16_t get16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static size_t sony_sram_off(unsigned ch, unsigned r17, unsigned g17, unsigned b17) {
    unsigned sb = ((r17 & 1u) << 2) | ((g17 & 1u) << 1) | (b17 & 1u);
    unsigned idx10 = (r17 >> 1) * 100u + (g17 >> 1) * 10u + (b17 >> 1);
    return (size_t)(ch * 8000u + sb * 1000u + idx10) * 2u;
}

/* Native menu stubs for testing 0x63a Video PP LUT descriptor/rows. */
const unsigned char r5_native_menu_template[0xc0] = {0};
const unsigned char r5_native_row_template[0x80] = {0};
static unsigned menu_inserts, row_inserts;
void r5_native_menu_insert(void *m, const void *b, const void *e) {
    assert(m && b && e && (const char *)e > (const char *)b);
    menu_inserts++;
}
void r5_native_row_insert(void *m, const void *b, const void *e) {
    assert(m && b && e && (const char *)e > (const char *)b);
    row_inserts++;
}

/* Exercise the production transport, including invalid and missing commit replies. */
static uint32_t tx_seq, offset, failure, sleeps;
static uint32_t read32(const uint8_t *p){
    return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}
static void write32(uint8_t *p,uint32_t x){for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(x>>(8*i));}
static uint32_t checksum(const uint8_t *p,size_t n){
    uint32_t h=2166136261u;
    for(size_t i=0;i<n;i++)h=(h^(i>=12 && i<16?0:p[i]))*16777619u;
    return h;
}
int r5_session_current(void){return 1;}
uint32_t r5_osal_msg_size(const void *p){(void)p;return MLUT_STAT_REPLY_LEN;}
static int sleep_mock(const void *a,void *b){(void)a;(void)b;sleeps++;return 0;}
void *r5_stage411_dlsym(void *ctx,const char *name){
    (void)ctx;assert(!strcmp(name,"nanosleep"));return (void *)sleep_mock;
}
int r5_native_ap_send(void *ctx,const uint8_t *p,size_t n){
    (void)ctx;assert(checksum(p,n)==read32(p+12));
    if(p[2]==MLUT_OP_CHUNK){
        assert(n==824 && read32(p+20)==800 && read32(p+16)==offset);
        if(!offset)tx_seq=read32(p+8);
        assert(tx_seq==read32(p+8));offset+=800;return 0;
    }
    assert((p[2]==MLUT_OP_SET_MODE || p[2]==MLUT_OP_SET_POLICY) && n==32);
    uint32_t exp_en=0, exp_mon=0;
    if(p[2]==MLUT_OP_SET_MODE){
        if(p[3]){assert(offset==48000 && tx_seq==read32(p+8)); exp_en=1; exp_mon=(read32(p+24)&MLUT_FLAG_MONITOR_ONLY)?1u:0u;}
        offset=0;
    }else{
        exp_en=1; exp_mon=p[3]?1u:0u;
    }
    if(failure==1)return 0;
    uint8_t ack[MLUT_STAT_REPLY_LEN]={0xe7,1,MLUT_OP_STAT_REPLY,0};
    ack[3]=(uint8_t)((exp_en?6u:0u) | (exp_mon?0x40u:0u));
    if(failure==2)ack[3]^=6;
    if(failure==3)ack[3]^=4;
    if(failure==7)ack[3]^=0x40; /* wrong monitor_only bit must be rejected */
    write32(ack+4,MLUT_FILE_MAGIC);
    write32(ack+0x10,669u);
    write32(ack+0x1c,88u);
    write32(ack+8,89u);
    write32(ack+0x24,0u);
    write32(ack+0x3c,0x000003f0u);
    write32(ack+32,read32(p+8)-(failure==4));
    write32(ack+12,checksum(ack,MLUT_STAT_REPLY_LEN)+(failure==5));
    assert(r5_mlut_inbound(ack,0x90030001u+(failure==6))==(failure!=6));
    return 0;
}

int main(void) {
    uint8_t *compact = malloc(R5_MLUT_COMPACT_BYTES);
    uint8_t *sram = malloc(MLUT_SRAM_BYTES);
    uint8_t *touched = calloc(MLUT_SRAM_BYTES, 1u);
    assert(compact && sram && touched);

    /* Fill compact 17^3 LUT in .cube order (b outer, g mid, r inner) with distinct Q13 values. */
    size_t pos = 0;
    for (unsigned b = 0; b < 17u; b++) {
        for (unsigned g = 0; g < 17u; g++) {
            for (unsigned r = 0; r < 17u; r++) {
                uint16_t rv = (uint16_t)(r * 512u + g * 7u + b * 3u);
                uint16_t gv = (uint16_t)(g * 512u + b * 5u + r * 2u);
                uint16_t bv = (uint16_t)(b * 512u + r * 11u + g);
                put16(compact + pos + 0u, rv);
                put16(compact + pos + 2u, gv);
                put16(compact + pos + 4u, bv);
                pos += 6u;
            }
        }
    }
    assert(pos == R5_MLUT_COMPACT_BYTES);

    /* Pre-fill sram with garbage to confirm expansion zeroes all unused subbank padding. */
    memset(sram, 0xa5, MLUT_SRAM_BYTES);
    assert(r5_mlut_expand_q13_to_sram(compact, sram) == 0);

    for (unsigned b = 0; b < 17u; b++) {
        for (unsigned g = 0; g < 17u; g++) {
            for (unsigned r = 0; r < 17u; r++) {
                uint16_t exp[3] = {
                    (uint16_t)(r * 512u + g * 7u + b * 3u),
                    (uint16_t)(g * 512u + b * 5u + r * 2u),
                    (uint16_t)(b * 512u + r * 11u + g),
                };
                for (unsigned c = 0; c < 3u; c++) {
                    size_t off = sony_sram_off(c, r, g, b);
                    assert(off + 2u <= MLUT_SRAM_BYTES);
                    assert(get16(sram + off) == exp[c]);
                    touched[off] = 1u;
                    touched[off + 1u] = 1u;
                }
            }
        }
    }
    for (size_t i = 0; i < MLUT_SRAM_BYTES; i++) {
        if (!touched[i]) assert(sram[i] == 0u);
    }

    /* CRC32 determinism & error handling */
    uint32_t c1 = r5_mlut_crc32(sram, MLUT_SRAM_BYTES);
    assert(c1 != 0u);
    sram[1234] ^= 1u;
    assert(r5_mlut_crc32(sram, MLUT_SRAM_BYTES) != c1);
    assert(r5_mlut_expand_q13_to_sram(NULL, sram) != 0);
    assert(r5_mlut_expand_q13_to_sram(compact, NULL) != 0);

    /* Test native 0x63a Video PP LUT menu & persisted mode state */
    {
        int dummy_map = 0;
        unsigned cfg_mode = 99u;
        assert(r5_mlut_video_menu_blocked() == 0);
        assert(r5_mlut_video_menu_selected() == R5_MLUT_VIDEO_PREVIEW_ONLY);
        assert(r5_mlut_video_preview_only() == 1u);
        assert(r5_mlut_video_menu_row_available(R5_MLUT_VIDEO_ROW_FIRST) == 1u);
        assert(r5_mlut_video_menu_row_available(R5_MLUT_VIDEO_ROW_FIRST + 1u) == 1u);
        assert(r5_mlut_video_menu_row_available(R5_MLUT_VIDEO_ROW_FIRST + 2u) == 0u);
        assert(!strcmp(r5_mlut_video_menu_text(R5_MLUT_VIDEO_TITLE_RESOURCE), "视频PP LUT"));
        assert(!strcmp(r5_mlut_video_menu_text(R5_MLUT_VIDEO_NAME_RESOURCE), "仅预览"));
        assert(!strcmp(r5_mlut_video_menu_text(R5_MLUT_VIDEO_NAME_RESOURCE + 1u), "烧录视频"));
        assert(r5_mlut_video_menu_text(R5_MLUT_VIDEO_HELP_RESOURCE) != NULL);
        assert(r5_mlut_video_menu_text(0x12345678u) == NULL);

        r5_mlut_video_menu_register_extra(&dummy_map);
        r5_mlut_video_rows_register_extra(&dummy_map);
        assert(menu_inserts == 1u && row_inserts == 1u);
        assert(read32(r5_mlut_video_menu_descriptor + 0x00) == R5_MLUT_VIDEO_TITLE_RESOURCE);
        assert(read32(r5_mlut_video_menu_descriptor + 0x54) == R5_MLUT_VIDEO_ROW_COUNT);

        assert(r5_mlut_video_menu_commit(R5_MLUT_VIDEO_ROW_FIRST + 2u) == -1);
        assert(r5_mlut_video_menu_commit(R5_MLUT_VIDEO_ROW_FIRST + 1u) == 0);
        assert(r5_mlut_video_menu_selected() == R5_MLUT_VIDEO_BURN_IN);
        assert(r5_mlut_video_preview_only() == 0u);
        assert(r5_mlut_video_menu_gui_changed() == 1u);
        assert(r5_mlut_video_menu_gui_changed() == 0u);
        /* Init must not clobber dirty UI change */
        r5_mlut_video_init_mode(R5_MLUT_VIDEO_PREVIEW_ONLY);
        assert(r5_mlut_video_menu_selected() == R5_MLUT_VIDEO_BURN_IN);
        assert(r5_mlut_video_consume_cfg_dirty(&cfg_mode) == 1 && cfg_mode == R5_MLUT_VIDEO_BURN_IN);
        assert(r5_mlut_video_consume_cfg_dirty(&cfg_mode) == 0);

        r5_mlut_video_init_mode(R5_MLUT_VIDEO_PREVIEW_ONLY);
        assert(r5_mlut_video_menu_selected() == R5_MLUT_VIDEO_PREVIEW_ONLY);
        assert(r5_mlut_video_preview_only() == 1u);
    }

    for(failure=0;failure<=7;failure++){
        sleeps=0;
        assert(r5_mlut_push_sram(sram,r5_mlut_crc32(sram,48000),1u,NULL,NULL)==(failure?-1:0));
        assert(sleeps==(failure?115u:15u));
        assert(r5_mlut_send_policy(0u)==(failure?-1:0));
        assert(r5_mlut_send_policy(1u)==(failure?-1:0));
        assert(r5_mlut_send_off()==(failure?-1:0));
    }
    assert(!strcmp(r5_mlut_diag_line(),"DUAL526 X88/89 P15H3S0 M1 A669 B0 T0 C0 E0"));
    {
        uint8_t z[64]={0xe7,1,MLUT_OP_STAT_REPLY,0x46};
        write32(z+4,MLUT_FILE_MAGIC); write32(z+0x10,10);
        write32(z+12,checksum(z,64));
        assert(r5_mlut_inbound(z,0x90030001u)==1);
        assert(!strcmp(r5_mlut_diag_line(),"DUAL526 X0/0 P0H0S0 M1 A10 B0 T1 C0 E0"));
    }
    free(touched);
    free(sram);
    free(compact);
    printf("mlut 5.26 layout, CRC, 60 chunks, ON/OFF/POLICY ACK, 0x63a menu, DUAL526 diag tests PASS\n");
    return 0;
}
