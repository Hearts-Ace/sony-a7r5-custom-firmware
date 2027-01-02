#include "r5_filter_store.h"
#include "r5_runtime_session.h"
#include "r5_native_lut_directory.h"
extern void *r5_stage411_dlsym(void *,const char *);
#define R5_STREAM_CHUNK 16384u
struct store {
    struct r5_lut_directory directory;
    intptr_t (*pread)(int,void *,size_t,int64_t);
    void (*free)(void *);
    void *scratch;
    uintptr_t file;
    int opened;
};
static int begin(struct store *s){
    struct r5_lut_directory_api api;
    void *(*allocate)(size_t)=(void *)r5_stage411_dlsym(0,"malloc");
    s->free=(void *)r5_stage411_dlsym(0,"free");
    s->pread=(void *)r5_stage411_dlsym(0,"pread");
    if(!allocate||!s->free||!s->pread||r5_native_lut_directory_api_init(&api))return -1;
    s->scratch=allocate(65537);if(!s->scratch)return -1;
    if(r5_lut_directory_acquire(&s->directory,&api,s->scratch,65537)){s->free(s->scratch);s->scratch=0;return -1;}
    /* Mountinfo scratch is never retained during file IO or transport waits. */
    s->free(s->scratch);s->scratch=0;return 0;
}
static int end(struct store *s,int result){
    if(s->opened&&r5_lut_directory_close(&s->directory,s->file))result=-1;
    if(s->directory.phase==2&&r5_lut_directory_release(&s->directory))result=-1;
    if(s->scratch)s->free(s->scratch);return result;
}
static int read_at(void *ctx,uint32_t offset,uint8_t *out,size_t n,size_t *actual){
    struct store *s=ctx;intptr_t got;
    *actual=0;if(!s->opened||n>32768u)return -1;
    got=s->pread((int)s->file,out,n,(int64_t)offset);
    if(got<0||(size_t)got>n)return -1;*actual=(size_t)got;return 0;
}
int r5_filter_store_available(void){struct store s={0};if(begin(&s))return -1;return end(&s,0);}
int r5_filter_store_index(struct r5f_index *index){
    struct store s={0};struct r5f_reader reader={&s,read_at};int rc;
    if(!index||begin(&s))return -1;
    rc=r5_lut_directory_read_open(&s.directory,R5_LOOK_STORE,&s.file);
    if(rc)return end(&s,rc==1?1:-1);s.opened=1;
    /* Lightweight index: reads only header + TOC + slot names (<4 KiB).
     * Rejects residual R5CUST4 cleanly with return code 2 (R5_INVALID). */
    rc=r5f_index_reader(&reader,index,0)?2:0;
    return end(&s,rc);
}
static int write_all(struct store *s,const uint8_t *buf,size_t len){
    size_t used=0;
    while(used<len){
        size_t wrote=0;
        if(r5_lut_directory_write(&s->directory,s->file,buf+used,len-used,&wrote)||!wrote||wrote>len-used)return -1;
        used+=wrote;
    }
    return 0;
}
int r5_filter_store_publish_stream(int (*read_next)(void *,uint8_t *,size_t,size_t *),
                                   void *ctx,struct r5f_index *index,uint32_t *out_bytes){
    struct store s={0};struct r5f_index next;struct r5f_reader reader={&s,read_at};
    void *(*allocate)(size_t)=(void *)r5_stage411_dlsym(0,"malloc");
    uint8_t *chunk;size_t total=0;int rc=-1;
    if(out_bytes)*out_bytes=0;
    if(!read_next||!index||!allocate||begin(&s))return -1;
    chunk=allocate(R5_STREAM_CHUNK);if(!chunk)return end(&s,-1);
    s.scratch=chunk;
    if(r5_lut_directory_unlink(&s.directory,R5_LOOK_PENDING)||
       r5_lut_directory_create(&s.directory,R5_LOOK_PENDING,&s.file))goto done;
    s.opened=1;
    for(;;){
        size_t got=0;
        if(!r5_session_current())goto done;
        if(read_next(ctx,chunk,R5_STREAM_CHUNK,&got))goto done;
        if(!got)break;
        if(got>R5_STREAM_CHUNK || total>R5F_MAX || got>R5F_MAX-total)goto done;
        if(write_all(&s,chunk,got))goto done;
        total+=got;
    }
    if(out_bytes)*out_bytes=(uint32_t)total;
    if(total==0){
        uint8_t empty[R5F_HEADER];
        r5f_empty(empty);
        if(write_all(&s,empty,sizeof(empty)))goto done;
    }
    if(r5_lut_directory_sync(&s.directory,s.file))goto done;
    if(r5_lut_directory_close(&s.directory,s.file)){s.opened=0;goto done;}s.opened=0;
    if(r5_lut_directory_read_open(&s.directory,R5_LOOK_PENDING,&s.file))goto done;s.opened=1;
    /* Full streaming verification on R5NATIVE.NEW: header, TOC, non-overlap,
     * EOF, every 1232 B ISP record, every 29480 B MLUT CRC32, and whole-file CRC32. */
    if(r5f_index_reader(&reader,&next,1))goto done;
    if(r5_lut_directory_close(&s.directory,s.file)){s.opened=0;goto done;}s.opened=0;
    if(!r5_session_current()||
       s.directory.api.renameat(s.directory.fd,"R5NATIVE.NEW",s.directory.fd,"R5NATIVE.BIN")||
       s.directory.api.sync(s.directory.fd))goto done;
    *index=next;rc=0;
done:
    if(rc){
        if(s.opened){(void)r5_lut_directory_close(&s.directory,s.file);s.opened=0;}
        (void)r5_lut_directory_unlink(&s.directory,R5_LOOK_PENDING);
    }
    return end(&s,rc);
}
int r5_filter_store_read(const struct r5f_index *index,unsigned slot,
                        uint8_t compact[R5F_COMPACT],uint8_t preview_out[R5F_PREVIEW_WIRE]){
    struct store s={0};struct r5f_reader reader={&s,read_at};int rc;
    if(begin(&s))return -1;
    rc=r5_lut_directory_read_open(&s.directory,R5_LOOK_STORE,&s.file);
    if(rc)return end(&s,-1);s.opened=1;
    rc=r5f_read_one(&reader,index,slot,compact,preview_out);return end(&s,rc);
}
int r5_filter_store_read_mlut(const struct r5f_index *index,unsigned slot,uint8_t mlut[R5F_MLUT_RAW]){
    struct store s={0};struct r5f_reader reader={&s,read_at};int rc;
    if(begin(&s))return -1;
    rc=r5_lut_directory_read_open(&s.directory,R5_LOOK_STORE,&s.file);
    if(rc)return end(&s,-1);s.opened=1;
    rc=r5f_read_mlut(&reader,index,slot,mlut);return end(&s,rc);
}

#define R5_FILTER_SELECTION_FILE "R5FILTER.BIN"
#define R5_FILTER_SELECTION_PENDING "R5FILTER.NEW"
#define R5_VIDEO_MLUT_FILE "R5VMLUT.BIN"
#define R5_VIDEO_MLUT_PENDING "R5VMLUT.NEW"
static uint32_t get32(const uint8_t *p){return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static void put32(uint8_t *p,uint32_t v){p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8);p[2]=(uint8_t)(v>>16);p[3]=(uint8_t)(v>>24);}
static uint32_t crc(const uint8_t *p,unsigned n,unsigned at){uint32_t c=~0u;unsigned i,j;for(i=0;i<n;i++){c^=(i>=at && i<at+4)?0:p[i];for(j=0;j<8;j++)c=(c>>1)^((0u-(c&1u))&0xedb88320u);}return ~c;}
static int ready(struct r5_lut_directory *d){return d && d->phase==2 && d->fd>=0 && d->api.openat && d->api.read && d->api.write && d->api.close && d->api.sync && d->api.renameat && d->api.unlinkat && d->api.error_number;}
static void encode_u24(const uint8_t magic[8],unsigned value,uint8_t p[24]){
    unsigned i;for(i=0;i<24;i++)p[i]=0;for(i=0;i<8;i++)p[i]=magic[i];
    put32(p+8,1);put32(p+12,value);put32(p+20,crc(p,24,20));
}
static int decode_u24(const uint8_t magic[8],unsigned max_val,const uint8_t p[24],unsigned *out){
    uint8_t expected[24];unsigned i,value=get32(p+12);if(value>max_val)return -1;
    encode_u24(magic,value,expected);for(i=0;i<24;i++)if(p[i]!=expected[i])return -1;*out=value;return 0;
}
static int read_exact(struct r5_lut_directory *d,const char *name,uint8_t p[24]){
    int fd,rc=R5_IO_ERROR;uint8_t bytes[25];size_t used=0;unsigned calls=0;intptr_t got;
    fd=d->api.openat(d->fd,name,0x8000,0);
    if(fd<0){int *e=d->api.error_number();return e && *e==2?R5_ABSENT:R5_IO_ERROR;}
    while(calls++<26){got=d->api.read(fd,bytes+used,25-used);if(got<0 || (size_t)got>25-used)break;
        if(!got){if(used==24){unsigned i;for(i=0;i<24;i++)p[i]=bytes[i];rc=R5_IMPORTED;}else rc=R5_INVALID;break;}
        used+=(size_t)got;if(used==25){rc=R5_INVALID;break;}}
    if(d->api.close(fd))return R5_IO_ERROR;return rc;
}
static int u24_load(struct r5_lut_directory *d,const char *name,const uint8_t magic[8],unsigned max_val,unsigned *out){
    uint8_t p[24];unsigned value;int rc;if(!ready(d) || !out)return R5_INVALID;
    rc=read_exact(d,name,p);if(rc!=R5_IMPORTED)return rc;
    if(decode_u24(magic,max_val,p,&value))return R5_INVALID;*out=value;return R5_IMPORTED;
}
static int u24_save(struct r5_lut_directory *d,const char *pending,const char *final_name,
                    const uint8_t magic[8],unsigned max_val,unsigned value){
    uint8_t expected[24],check[24];int fd,rc=2;unsigned i;size_t used=0;intptr_t wrote;
    if(!ready(d) || value>max_val)return 1;encode_u24(magic,value,expected);
    /* Sole worker owns this exact staging basename. A prior interrupted stage
     * is discarded before exclusive create; active BIN is never truncated. */
    if(d->api.unlinkat(d->fd,pending,0)){int *e=d->api.error_number();if(!e || *e!=2)return 2;}
    fd=d->api.openat(d->fd,pending,0x80c1,0600);if(fd<0)return 2;
    while(used<24){wrote=d->api.write(fd,expected+used,24-used);if(wrote<=0 || (size_t)wrote>24-used)goto close;used+=(size_t)wrote;}
    if(!d->api.sync(fd))rc=0;
close:
    if(d->api.close(fd))rc=2;
    if(rc){(void)d->api.unlinkat(d->fd,pending,0);return rc;}
    if(read_exact(d,pending,check)!=R5_IMPORTED)return 2;
    for(i=0;i<24;i++)if(check[i]!=expected[i])return 2;
    if(!r5_session_current()||d->api.renameat(d->fd,pending,d->fd,final_name))return 3;
    if(d->api.sync(d->fd))return 3;return 0;
}

int r5_filter_store_selection(unsigned *selected,int write){
    static const uint8_t magic[8]={'R','5','S','E','L','4',0,0};
    struct store s={0};int rc;
    if(!selected||begin(&s))return -1;
    rc=write?u24_save(&s.directory,R5_FILTER_SELECTION_PENDING,R5_FILTER_SELECTION_FILE,magic,R5F_SLOTS,*selected)
            :u24_load(&s.directory,R5_FILTER_SELECTION_FILE,magic,R5F_SLOTS,selected);
    return end(&s,rc);
}
int r5_filter_store_video_mlut(unsigned *mode,int write){
    static const uint8_t magic[8]={'R','5','V','M','L','U','T',0};
    struct store s={0};int rc;
    if(!mode||begin(&s))return -1;
    rc=write?u24_save(&s.directory,R5_VIDEO_MLUT_PENDING,R5_VIDEO_MLUT_FILE,magic,1u,*mode)
            :u24_load(&s.directory,R5_VIDEO_MLUT_FILE,magic,1u,mode);
    return end(&s,rc);
}
