#include "r5_filter_file.h"

static const uint8_t magic[8]={'R','5','C','U','S','T','5',0};
static const uint8_t model[16]={'I','L','C','E','-','7','R','M','5',0,0,0,0,0,0,0};
static const uint8_t base_ap[32] = {
    0x8e,0xe4,0xd5,0x87,0x6b,0x7e,0x12,0x7d,0xf3,0x9f,0x8f,0x82,0x0b,0x9d,0x21,0x83,
    0x4c,0x30,0x0f,0xf8,0x95,0xe0,0x2c,0xa5,0x22,0x63,0x6e,0xd4,0x73,0x3e,0xfc,0x4b
};
static const uint8_t base_cp[32] = {
    0x8e,0x9e,0x26,0xbf,0x2e,0x4b,0x93,0xfa,0x51,0x42,0xe9,0x61,0xdc,0xf2,0x1c,0xb0,
    0xf4,0x3f,0x88,0x71,0x28,0x38,0x14,0xbe,0x2d,0xcf,0xb0,0xa6,0x94,0xcb,0x5a,0x32
};
static uint32_t u32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static int16_t s16(const uint8_t *p) {
    int32_t v = (int32_t)p[0] | (int32_t)p[1]<<8;
    return (int16_t)(v >= 32768 ? v-65536 : v);
}
static int equal(const uint8_t *a, const uint8_t *b, size_t n) {
    size_t i;
    for (i=0;i<n;i++) if (a[i]!=b[i]) return 0;
    return 1;
}
static int zeros(const uint8_t *p, size_t n) {
    size_t i;
    for (i=0;i<n;i++) if (p[i]) return 0;
    return 1;
}
static void copy(void *out,const void *src,size_t n){
    uint8_t *d=out;const uint8_t *p=src;for(size_t i=0;i<n;i++)d[i]=p[i];
}
static void zero(void *out,size_t n){uint8_t *p=out;for(size_t i=0;i<n;i++)p[i]=0;}
static void put32(uint8_t *p,uint32_t v){for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(v>>(8*i));}

uint32_t r5f_crc_update(uint32_t c,const uint8_t *p,size_t n){
    for(size_t i=0;i<n;i++){c^=p[i];for(unsigned b=0;b<8;b++)c=(c>>1)^(0xedb88320u&(0u-(c&1u)));}
    return c;
}
uint32_t r5f_crc(const uint8_t *p,size_t n){
    return ~r5f_crc_update(~0u,p,n);
}
static uint32_t file_crc_update(uint32_t c,uint32_t offset,const uint8_t *p,size_t n){
    for(size_t i=0;i<n;i++){
        uint32_t pos=offset+(uint32_t)i;
        uint8_t v=(pos>=112u && pos<116u)?0u:p[i];
        c^=v;
        for(unsigned b=0;b<8;b++)c=(c>>1)^(0xedb88320u&(0u-(c&1u)));
    }
    return c;
}
/* Strict UTF-8, 1..capacity-1 bytes followed by zero padding. No C0/C1,
 * overlongs, surrogate scalar or codepoint beyond U+10ffff. */
static int valid_name(const uint8_t *p, unsigned capacity) {
    unsigned i=0,j,n;uint32_t cp,min;
    if(!p[0])return 0;
    while(i<capacity&&p[i]) {
        unsigned a=p[i++];
        if(a<128){if(a<32||a==127)return 0;continue;}
        if(a>=0xc2&&a<=0xdf){n=1;cp=a&31u;min=128;}
        else if(a>=0xe0&&a<=0xef){n=2;cp=a&15u;min=2048;}
        else if(a>=0xf0&&a<=0xf4){n=3;cp=a&7u;min=65536;}
        else return 0;
        for(j=0;j<n;j++){if(i>=capacity||(p[i]&0xc0)!=0x80)return 0;cp=(cp<<6)|(p[i++]&63u);}
        if(cp<min||cp>0x10ffffu||(cp>=0xd800&&cp<=0xdfff)||cp<=159)return 0;
    }
    if(i==capacity)return 0;
    for(;i<capacity;i++)if(p[i])return 0;
    return 1;
}
static int valid_isp_fields(const uint8_t *cc1, const uint8_t *b13, const uint8_t *gam) {
    unsigned i,g,k; uint32_t last=0;
    for(g=0;g<3;g++)for(i=0;i<8;i++) {
        int32_t v=s16(cc1+2*i); if(g)v+=s16(cc1+16*g+2*i);
        if(i<4 ? (v < -1024 || v > 1023) : (v < 0 || v > 1023))return 0;
    }
    for(k=0;k<288;k++){int32_t v=s16(b13+2*k);if(v< -8192 || v>8191)return 0;}
    for(i=0;i<129;i++){uint32_t v=u32(gam+4*i);if((!i && v) || v<last || v>131071)return 0;last=v;}
    return 1;
}
static int valid_grid_bytes(const uint8_t *grid) {
    for(unsigned i=0;i<1215u;i++){int8_t v=(int8_t)grid[i];if(v<-64||v>63)return 0;}
    return 1;
}
static int valid_record(const uint8_t *p) {
    if(u32(p)<1 || u32(p)>R5F_SLOTS || !valid_name(p+4,24) || !valid_name(p+28,64)) return 0;
    return valid_isp_fields(p+92,p+140,p+716);
}
static int valid_preview_record(const uint8_t *p, uint32_t slot) {
    if(u32(p)!=slot || u32(p+4)!=r5f_crc(p+8,R5F_PREVIEW_RECORD-8u)) return 0;
    if(u32(p+1148)!=1u || p[R5F_PREVIEW_RECORD-1u]!=0u) return 0;
    return valid_isp_fields(p+8,p+56,p+632) && valid_grid_bytes(p+1152);
}
static int valid_grid_record(const uint8_t *p, uint32_t slot) {
    if(u32(p)!=slot || u32(p+4)!=r5f_crc(p+8,R5F_GRID_RECORD-8u)) return 0;
    if(p[R5F_GRID_RECORD-1u]!=0u) return 0;
    return valid_grid_bytes(p+8);
}
static int header_valid_basic(const uint8_t *p){
    uint32_t fsz=u32(p+16),count=u32(p+20),mask=u32(p+24),mlut_mask=u32(p+116),preview_mask=u32(p+120);
    uint32_t min_sz=R5F_HEADER + count*R5F_TOC_ENTRY + count*R5F_RECORD;
    if(!equal(p,magic,8) || u32(p+8)!=5u || u32(p+12)!=R5F_HEADER) return 0;
    if(count>R5F_SLOTS || fsz<min_sz || fsz>R5F_MAX) return 0;
    if((mask & ~R5F_MASK) || (mlut_mask & ~mask) || (preview_mask & ~mask) || u32(p+28)!=0u) return 0;
    if(!equal(p+32,model,16) || !equal(p+48,base_ap,32) || !equal(p+80,base_cp,32)) return 0;
    if(!zeros(p+124,4)) return 0;
    return 1;
}
static int exact(const struct r5f_reader *reader,uint32_t offset,uint8_t *out,size_t n){
    for(size_t used=0;used<n;){size_t got=0;
        if(reader->read_at(reader->context,offset+(uint32_t)used,out+used,n-used,&got)||!got||got>n-used)return -1;
        used+=got;
    }return 0;
}
static int check_eof(const struct r5f_reader *reader,uint32_t file_size){
    uint8_t end;size_t got=0;
    if(!file_size)return -1;
    if(exact(reader,file_size-1u,&end,1u)||reader->read_at(reader->context,file_size,&end,1u,&got)||got)return -1;
    return 0;
}
static int span_overlaps(uint32_t a0,uint32_t alen,uint32_t b0,uint32_t blen){
    return a0 < b0 + blen && b0 < a0 + alen;
}
static int add_span(uint32_t *offs,uint32_t *lens,unsigned *cnt,uint32_t off,uint32_t len,uint32_t data_start,uint32_t fsz){
    if((off & 3u) || off<data_start || off>fsz || len>fsz-off)return -1;
    for(unsigned s=0;s<*cnt;s++)
        if(span_overlaps(off,len,offs[s],lens[s]))return -1;
    offs[*cnt]=off;lens[*cnt]=len;(*cnt)++;
    return 0;
}
static int validate_toc_and_build(const struct r5f_reader *reader,const uint8_t header[R5F_HEADER],
                                  struct r5f_index *out,int verify_all){
    struct r5f_index next;
    uint32_t fsz=u32(header+16),count=u32(header+20),mask=u32(header+24);
    uint32_t mlut_mask=u32(header+116),preview_mask=u32(header+120);
    uint32_t data_start=R5F_HEADER + count*R5F_TOC_ENTRY;
    uint32_t found=0u,found_mlut=0u,found_preview=0u,last_slot=0u;
    uint8_t toc[R5F_SLOTS * R5F_TOC_ENTRY];
    uint32_t spans_off[R5F_SLOTS * 3u], spans_len[R5F_SLOTS * 3u];
    unsigned span_cnt=0u;

    if(count && exact(reader,R5F_HEADER,toc,(size_t)count*R5F_TOC_ENTRY))return -1;
    zero(&next,sizeof(next));
    copy(next.header,header,R5F_HEADER);
    next.mask=mask;

    for(uint32_t i=0;i<count;i++){
        const uint8_t *e=toc + i*R5F_TOC_ENTRY;
        uint32_t slot=u32(e+0),flags=u32(e+4),isp_off=u32(e+8),isp_crc=u32(e+12);
        uint32_t m_off=u32(e+16),m_sz=u32(e+20),m_crc=u32(e+24),aux_off=u32(e+28);
        if(slot<1u || slot>R5F_SLOTS || slot<=last_slot)return -1;
        if((flags & ~R5F_SLOT_FLAGS_MASK) ||
           ((flags & R5F_SLOT_HAS_GRID) && (flags & (R5F_SLOT_HAS_MLUT | R5F_SLOT_HAS_PREVIEW))))return -1;
        if(add_span(spans_off,spans_len,&span_cnt,isp_off,R5F_RECORD,data_start,fsz))return -1;

        if(flags & R5F_SLOT_HAS_MLUT){
            if(m_sz!=R5F_MLUT_RAW || add_span(spans_off,spans_len,&span_cnt,m_off,R5F_MLUT_DISK,data_start,fsz))return -1;
            found_mlut |= 1u<<(slot-1u);
        }else{
            if(m_off || m_sz || m_crc)return -1;
        }
        if(flags & R5F_SLOT_HAS_PREVIEW){
            if(add_span(spans_off,spans_len,&span_cnt,aux_off,R5F_PREVIEW_RECORD,data_start,fsz))return -1;
            found_preview |= 1u<<(slot-1u);
        }else if(flags & R5F_SLOT_HAS_GRID){
            if(add_span(spans_off,spans_len,&span_cnt,aux_off,R5F_GRID_RECORD,data_start,fsz))return -1;
        }else{
            if(aux_off)return -1;
        }
        last_slot=slot;
        found |= 1u<<(slot-1u);

        struct r5f_entry *dst=&next.entry[slot-1u];
        dst->offset=isp_off;
        dst->crc=isp_crc;
        dst->mlut_offset=m_off;
        dst->mlut_crc=m_crc;
        dst->flags=flags;
        dst->aux_offset=aux_off;

        if(verify_all){
            uint8_t rec[R5F_RECORD];
            if(exact(reader,isp_off,rec,sizeof(rec)))return -1;
            if(u32(rec)!=slot || r5f_crc(rec,sizeof(rec))!=isp_crc || !valid_record(rec))return -1;
            copy(dst->short_name,rec+4,24);
            copy(dst->full_name,rec+28,64);
            if(flags & R5F_SLOT_HAS_PREVIEW){
                uint8_t prec[R5F_PREVIEW_RECORD];
                if(exact(reader,aux_off,prec,sizeof(prec)) || !valid_preview_record(prec,slot))return -1;
            }else if(flags & R5F_SLOT_HAS_GRID){
                uint8_t grec[R5F_GRID_RECORD];
                if(exact(reader,aux_off,grec,sizeof(grec)) || !valid_grid_record(grec,slot))return -1;
            }
            if(flags & R5F_SLOT_HAS_MLUT){
                uint8_t chunk[2048];
                uint32_t mc=~0u;
                uint32_t rem=R5F_MLUT_RAW,pos=m_off;
                while(rem){
                    size_t take=rem>sizeof(chunk)?sizeof(chunk):rem;
                    if(exact(reader,pos,chunk,take))return -1;
                    mc=r5f_crc_update(mc,chunk,take);
                    pos+=(uint32_t)take;rem-=(uint32_t)take;
                }
                uint8_t pad[2];
                if(exact(reader,m_off+R5F_MLUT_RAW,pad,2u) || pad[0] || pad[1])return -1;
                if((~mc)!=m_crc)return -1;
            }
        }else{
            uint8_t name_hdr[92];
            if(exact(reader,isp_off,name_hdr,sizeof(name_hdr)))return -1;
            if(u32(name_hdr)!=slot || !valid_name(name_hdr+4,24) || !valid_name(name_hdr+28,64))return -1;
            copy(dst->short_name,name_hdr+4,24);
            copy(dst->full_name,name_hdr+28,64);
        }
    }
    if(found!=mask || found_mlut!=mlut_mask || found_preview!=preview_mask)return -1;
    if(verify_all){
        uint8_t chunk[2048];
        uint32_t fc=~0u,pos=0u;
        while(pos<fsz){
            size_t take=(fsz-pos)>sizeof(chunk)?sizeof(chunk):(size_t)(fsz-pos);
            if(exact(reader,pos,chunk,take))return -1;
            fc=file_crc_update(fc,pos,chunk,take);
            pos+=(uint32_t)take;
        }
        if((~fc)!=u32(header+112))return -1;
    }
    copy(out,&next,sizeof(next));
    return 0;
}

int r5f_index_reader(const struct r5f_reader *reader,struct r5f_index *out,int verify_all){
    uint8_t header[R5F_HEADER];
    if(!reader||!reader->read_at||!out)return -1;
    if(exact(reader,0,header,sizeof(header))||!header_valid_basic(header))return -1;
    if(check_eof(reader,u32(header+16)))return -1;
    return validate_toc_and_build(reader,header,out,verify_all);
}

struct mem_ctx {const uint8_t *p; size_t n;};
static int mem_read_at(void *ctx,uint32_t offset,uint8_t *out,size_t n,size_t *actual){
    struct mem_ctx *m=ctx;
    *actual=0;
    if(offset>m->n)return 0;
    size_t avail=m->n - offset;
    size_t take=n<avail?n:avail;
    copy(out,m->p+offset,take);
    *actual=take;
    return 0;
}
int r5f_index_bytes(const uint8_t *p,size_t n,struct r5f_index *out){
    if(!p||!out||n<R5F_HEADER||n>R5F_MAX)return -1;
    {uintptr_t a=(uintptr_t)p,b=(uintptr_t)out;if(b>=a?b-a<n:a-b<sizeof(*out))return -1;}
    struct mem_ctx ctx={p,n};
    struct r5f_reader reader={&ctx,mem_read_at};
    return r5f_index_reader(&reader,out,1);
}

int r5f_read_one(const struct r5f_reader *reader,const struct r5f_index *index,unsigned slot,
                uint8_t compact[R5F_COMPACT],uint8_t preview_out[R5F_PREVIEW_WIRE]){
    uint8_t header[R5F_HEADER],record[R5F_RECORD];const struct r5f_entry *entry;
    if(!reader||!reader->read_at||!index||!compact||slot<1||slot>R5F_SLOTS||!(index->mask&(1u<<(slot-1))))return -1;
    entry=&index->entry[slot-1];
    if(exact(reader,0,header,sizeof(header))||!equal(header,index->header,sizeof(header)))return -1;
    if(check_eof(reader,u32(header+16)))return -1;
    if(exact(reader,entry->offset,record,sizeof(record))||r5f_crc(record,sizeof(record))!=entry->crc||
       u32(record)!=slot||!valid_record(record))return -1;
    zero(compact,R5F_COMPACT);
    if(preview_out)zero(preview_out,R5F_PREVIEW_WIRE);
    copy(compact,record+4,24);
    copy(compact+32,record+92,48);
    copy(compact+80,record+140,576);
    copy(compact+656,record+716,516);
    compact[1172]=1;
    if(entry->flags & R5F_SLOT_HAS_PREVIEW){
        uint8_t prec[R5F_PREVIEW_RECORD];
        if(!entry->aux_offset || exact(reader,entry->aux_offset,prec,sizeof(prec)) ||
           !valid_preview_record(prec,slot)){
            zero(compact,R5F_COMPACT);
            if(preview_out)zero(preview_out,R5F_PREVIEW_WIRE);
            return -1;
        }
        copy(compact+1176,prec+1152,1215u);
        compact[2391]=1u;
        if(preview_out)copy(preview_out,prec+8,R5F_PREVIEW_WIRE);
    }else if(entry->flags & R5F_SLOT_HAS_GRID){
        uint8_t grec[R5F_GRID_RECORD];
        if(!entry->aux_offset || exact(reader,entry->aux_offset,grec,sizeof(grec)) ||
           !valid_grid_record(grec,slot)){
            zero(compact,R5F_COMPACT);
            return -1;
        }
        copy(compact+1176,grec+8,1215u);
    }
    return 0;
}

int r5f_read_mlut(const struct r5f_reader *reader,const struct r5f_index *index,unsigned slot,uint8_t mlut[R5F_MLUT_RAW]){
    uint8_t header[R5F_HEADER],pad[2];const struct r5f_entry *entry;
    if(!reader||!reader->read_at||!index||!mlut||slot<1||slot>R5F_SLOTS||!(index->mask&(1u<<(slot-1))))return -1;
    entry=&index->entry[slot-1];
    if(!(entry->flags & R5F_SLOT_HAS_MLUT) || !entry->mlut_offset)return -1;
    if(exact(reader,0,header,sizeof(header))||!equal(header,index->header,sizeof(header)))return -1;
    if(check_eof(reader,u32(header+16)))return -1;
    /* Verify CRC and trailing 2-byte zero pad before committing? Caller passes a scratch buffer;
     * still read into mlut and verify CRC, zeroing on failure so stale data never leaks. */
    if(exact(reader,entry->mlut_offset,mlut,R5F_MLUT_RAW)||
       exact(reader,entry->mlut_offset+R5F_MLUT_RAW,pad,2u)||pad[0]||pad[1]||
       r5f_crc(mlut,R5F_MLUT_RAW)!=entry->mlut_crc){
        zero(mlut,R5F_MLUT_RAW);
        return -1;
    }
    return 0;
}

void r5f_empty(uint8_t out[R5F_HEADER]){
    zero(out,R5F_HEADER);
    copy(out,magic,8);
    put32(out+8,5u);
    put32(out+12,R5F_HEADER);
    put32(out+16,R5F_HEADER);
    copy(out+32,model,16);
    copy(out+48,base_ap,32);
    copy(out+80,base_cp,32);
    put32(out+112,~file_crc_update(~0u,0u,out,R5F_HEADER));
}
_Static_assert(sizeof(struct r5f_index)==3492,"parameter-free R5CUST5 file index");
