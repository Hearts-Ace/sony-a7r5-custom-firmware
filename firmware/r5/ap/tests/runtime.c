/* AP owner handoff with stateful CP actor, MLUT cold-boot safety, and Look sentinels. */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "r5_filter_runtime.h"
#include "r5_mlut.h"
#include "job.h"
static uint32_t pp,pp_calls,off_fail;
const uint32_t *r5_native_pp_pointer(void){return &pp;}
void r5_native_pp_browse(unsigned n){pp_calls++;pp=n;}
void r5_native_pp_commit(unsigned n){pp_calls++;pp=n?n-0x867u:0;}
extern void r5_pp_browse(unsigned);
extern void r5_pp_commit(unsigned);
static unsigned epoch=1,live=1,active,reads,mlut_reads,mlut_pushes,mlut_offs,mlut_policies,mlut_last_mon,vcfg_saves,vcfg_mode,vcfg_dirty,saves,preview_sends,prepare_sends,abort_sends,collect_sends,requests,tags,stock;
static unsigned mode,slot_focus,initial_look,look_gets,look_sets,repeats,save_error,retired,previous_cookie,power_loss;
static unsigned prep_slot,prep_cookie,phase,prev_epoch,prev_seq,prev_slot;
static uint64_t tick;
static uint8_t prep[32];
static struct r5j_object exact,foreign;
static int deferred;
static uint32_t crc(const uint8_t *p,size_t n){uint32_t c=~0u;for(size_t i=0;i<n;i++){c^=(i>=28&&i<32)?0:p[i];for(unsigned b=0;b<8;b++)c=(c>>1)^(0xedb88320u&(0u-(c&1u)));}return ~c;}
static uint32_t get32(const uint8_t *p){return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static void put32(uint8_t *p,uint32_t n){for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(n>>(8*i));}
static void check(int ok,const char *what){if(!ok){fprintf(stderr,"mode %u FAIL %s\n",mode,what);exit(1);}}
struct time_value {int64_t sec,ns;};
static int clock_value(int id,struct time_value *out){(void)id;out->sec=(int64_t)(tick/1000);out->ns=(int64_t)(tick%1000)*1000000;return 0;}
static int sleep_value(const void *in,void *out){const struct time_value *t=in;(void)out;tick+=(uint64_t)t->sec*1000+(uint64_t)t->ns/1000000;return 0;}
void *r5_stage411_dlsym(void *handle,const char *name){
    (void)handle;
    if(!strcmp(name,"clock_gettime"))return (void *)clock_value;
    if(!strcmp(name,"nanosleep"))return (void *)sleep_value;
    if(!strcmp(name,"malloc"))return (void *)malloc;
    if(!strcmp(name,"free"))return (void *)free;
    return 0;
}
int r5_session_current(void){return live;}
uint32_t r5_session_epoch(void){return epoch;}
uint32_t r5_osal_msg_size(const void *p){(void)p;return 40;}
unsigned r5_filter_pt_native_get(void){look_gets++;return initial_look;}
void r5_filter_pt_native_set(unsigned n){(void)n;look_sets++;}
/* MLUT host stubs */
int r5_filter_store_read_mlut(const struct r5f_index *index,unsigned slot,uint8_t out[R5F_MLUT_RAW]){
    check(index && slot==r5_filter_selected() && (index->entry[slot-1].flags & R5F_SLOT_HAS_MLUT),"MLUT read only for accepted MLUT slot");
    mlut_reads++;
    memset(out,(int)(slot & 0xffu),R5F_MLUT_RAW);
    return 0;
}
uint32_t r5_mlut_crc32(const uint8_t *p,size_t n){uint32_t c=~0u;for(size_t i=0;i<n;i++){c^=p[i];for(unsigned b=0;b<8;b++)c=(c>>1)^(0xedb88320u&(0u-(c&1u)));}return ~c;}
int r5_mlut_expand_q13_to_sram(const uint8_t *compact_29478,uint8_t *sram_48000){
    check(compact_29478 && sram_48000,"expand non-null");
    memset(sram_48000,compact_29478[0],MLUT_SRAM_BYTES);
    return 0;
}
int r5_mlut_send_off(void){mlut_offs++;mlut_last_mon=0;return off_fail?-1:0;}
int r5_mlut_push_sram(const uint8_t *sram_48000,uint32_t sram_crc,uint32_t monitor_only,int (*should_abort)(void *),void *ctx){
    check(sram_48000 && sram_crc==r5_mlut_crc32(sram_48000,MLUT_SRAM_BYTES),"push valid sram+crc");
    check(r5_filter_selected()!=0 && (active!=0 || pp!=0),"MLUT push strictly after CP sync");
    if(should_abort && should_abort(ctx))return 1;
    mlut_pushes++;mlut_last_mon=monitor_only?1u:0u;
    return mode==17 && mlut_pushes==1 ? -1 : 0;
}
int r5_mlut_send_policy(uint32_t monitor_only){
    mlut_policies++;mlut_last_mon=monitor_only?1u:0u;
    return 0;
}
unsigned r5_mlut_video_preview_only(void){return vcfg_mode==R5_MLUT_VIDEO_PREVIEW_ONLY?1u:0u;}
int r5_mlut_video_consume_cfg_dirty(unsigned *out){if(!vcfg_dirty)return 0;vcfg_dirty=0;if(out)*out=vcfg_mode;return 1;}
void r5_mlut_video_mark_cfg_dirty(void){vcfg_dirty=1;}
int r5_filter_store_video_mlut(unsigned *m,int write){check(write==1 && m && *m<=1u,"save video mlut mode");vcfg_saves++;return 0;}
static void send_ack(const uint8_t *request,unsigned op,unsigned status,unsigned detail,unsigned corrupt){
    uint8_t a[40];memcpy(a,request,32);a[2]=(uint8_t)(op|0x80);put32(a+24,8);put32(a+32,status);put32(a+36,detail);
    if(corrupt==1)put32(a+12,get32(a+12)-1);
    if(corrupt==2)put32(a+8,get32(a+8)-1);
    put32(a+28,crc(a,sizeof(a)));if(corrupt==3)a[28]^=1;
    check(r5_filter_inbound(a,0x90030001u)==1,"private response consumed");
}
void r5_native_serialize_color(uint32_t mode_native,uint32_t look,uint8_t *out){out[0]=(uint8_t)(mode_native?0:look);}
void r5_native_refresh_construct425(void *object,const void *params){
    (void)params;memset(object,0x39,sizeof(exact));put32((uint8_t *)object+0x1c,initial_look);
    if(object==&exact&&slot_focus==1&&mode==6)((uint8_t *)object)[0x1d]=1;
}
void r5_native_refresh_execute425(void *object){
    uint8_t *p=object,wire[4]={0};unsigned look=get32(p+0x1c),cookie;
    if(object==&exact||object==&foreign){stock++;check(!(look&R5S_TAG),"native objects never mutated");return;}
    check((look&255)==initial_look,"tagged copy preserves stock selector");
    r5_filter_serialize_color(0,look,wire);
    check(wire[0]==initial_look,"stock color byte untouched");
    cookie=((uint32_t)wire[1]|(uint32_t)wire[2]<<8|(uint32_t)(wire[3]&0x7f)<<16);
    check(wire[3]&0x80,"tag bit set");check(cookie==prep_cookie&&phase==1,"native work consumes exact prepared cookie");tags++;
    if(slot_focus==1&&mode==7)return;
    if(active)retired=2;active=prep_slot;phase=2;
    if(slot_focus==1&&(mode==3||mode==13))return;
    if(slot_focus==1&&mode==9){send_ack(prep,R5S_ACCEPT,0,cookie,2);send_ack(prep,R5S_ACCEPT,0,cookie+1,0);send_ack(prep,R5S_ACCEPT,0,cookie,3);}
    send_ack(prep,R5S_ACCEPT,0,cookie,0);
}
void r5_native_creative_sequence_request(const void *params){
    requests++;check(!look_gets&&!look_sets,"stock Look untouched");
    check(*(const uint32_t *)((const uint8_t *)params+4)==1,"stock E4 enqueue flags");
    r5_filter_refresh_construct425(&foreign,&foreign);r5_filter_refresh_execute425(&foreign);
    r5_filter_refresh_construct425(&exact,(const uint8_t *)params+16);
    if(slot_focus==1&&mode==4){deferred=1;return;}
    if(slot_focus==1&&mode==5&&!power_loss++){live=0;epoch++;return;}
    r5_filter_refresh_execute425(&exact);
    check(!(get32((const uint8_t *)&exact+0x1c)&R5S_TAG),"original constructed bytes retained");
}
int r5_filter_store_read(const struct r5f_index *index,unsigned n,uint8_t out[R5F_COMPACT],uint8_t preview_out[R5F_PREVIEW_WIRE]){
    check(index&&n==slot_focus&&n,"only selected record read");reads++;
    if((mode==8&&n==1)||(mode==12&&n==2))return -1;
    for(unsigned i=0;i<R5F_COMPACT;i++)out[i]=(uint8_t)(n+i);
    unsigned dual=(index->entry[n-1].flags & R5F_SLOT_HAS_PREVIEW)!=0u;
    out[2391]=(uint8_t)dual;
    if(preview_out){
        for(unsigned i=0;i<R5F_PREVIEW_WIRE;i++)preview_out[i]=dual?(uint8_t)(n*3u+i):0u;
    }
    return 0;
}
uint32_t r5f_crc(const uint8_t *p,size_t n){uint32_t c=~0u;for(size_t i=0;i<n;i++){c^=p[i];for(unsigned b=0;b<8;b++)c=(c>>1)^(0xedb88320u&(0u-(c&1u)));}return ~c;}
int r5_filter_store_selection(unsigned *n,int write){check(write==1&&*n==r5_filter_selected(),"save only authoritative active slot");saves++;if(mode==10&&*n==1&&!save_error++)return -1;return 0;}
int r5_native_ap_send(void *ctx,const uint8_t *p,size_t length){
    unsigned n=get32(p+16),op=p[2];(void)ctx;
    check(p[0]==0xe7&&p[1]==1&&!p[3]&&get32(p+4)==R5S_MAGIC,"wire envelope");check(crc(p,length)==get32(p+28),"request checksum");
    size_t expect_len=(op==R5S_PREPARE&&n)?(32+R5F_COMPACT):(op==R5S_PREVIEW&&n)?(32+R5F_PREVIEW_WIRE):32;
    check(length==expect_len,"only one prepared/preview record or control");
    check(get32(p+8)==epoch+1&&get32(p+12),"AP session identity");
    if(op==R5S_PREVIEW){
        preview_sends++;check(n==(pp?0u:slot_focus)&&n,"preview sent only for active dual-track slot");
        check(get32(p+24)==R5F_PREVIEW_WIRE&&get32(p+20)==r5f_crc(p+32,R5F_PREVIEW_WIRE),"preview digest and length");
        if(n==1&&mode==19){send_ack(p,op,3,0,0);return 0;}
        prev_epoch=get32(p+8);prev_seq=get32(p+12);prev_slot=n;
        send_ack(p,op,0,0,0);
    }else if(op==R5S_PREPARE){
        prepare_sends++;check(n==(pp?0u:slot_focus),"only intended prepare: no rollback and no prefetch");
        check((n&&get32(p+24)==R5F_COMPACT&&get32(p+20)==r5f_crc(p+32,R5F_COMPACT))||(!n&&!get32(p+20)&&!get32(p+24)),"record digest and Off layout");
        if(n&&p[32+2391])check(prev_epoch==get32(p+8)&&prev_slot==n&&prev_seq+1u==get32(p+12),"dual-track prepare follows matching R5S_PREVIEW");
        if(n==1&&mode==1&&repeats++<3){send_ack(p,op,1,0,0);return 0;}
        if(n==1&&mode==2){send_ack(p,op,4,0,0);return 0;}
        if(memcmp(prep+8,p+8,16)){memcpy(prep,p,32);prep_slot=n;prep_cookie=++previous_cookie;phase=1;}
        if(n==1&&mode==11)return 0;
        send_ack(p,op,phase==2?6u:0u,prep_cookie,n==1&&mode==14&&!repeats++?1u:0u);
    }else if(op==R5S_ABORT){
        abort_sends++;check(!memcmp(prep+8,p+8,16),"abort exact key");
        if(n==1&&mode==13&&abort_sends<=4)return 0;
        send_ack(p,op,phase==2?6u:0u,phase==2?prep_cookie:0,0);if(phase!=2)phase=0;
    }else if(op==R5S_COLLECT){
        collect_sends++;check(!n&&!get32(p+20)&&!get32(p+24),"collect no filter data");
        if(retired)retired--;send_ack(p,op,0,retired,0);
    }else check(0,"unknown AP op");
    return 0;
}
static void request(unsigned n){slot_focus=n;check(!r5_filter_request(n),"UI request");r5_filter_service();}
int main(int argc,char **argv){
    struct r5f_index index={0};unsigned before,prevrequests,prevtags;
    mode=argc>1?(unsigned)atoi(argv[1]):0;initial_look=argc>2?(unsigned)atoi(argv[2]):0;index.mask=4095;
    for(unsigned i=0;i<12;i++){
        index.entry[i].short_name[0]=(char)('A'+i);index.entry[i].full_name[0]=(char)('a'+i);
        if((i&1u)==0u){index.entry[i].flags=R5F_SLOT_HAS_MLUT|R5F_SLOT_HAS_PREVIEW;index.entry[i].mlut_offset=4096u+i*32768u;index.entry[i].aux_offset=1024u+i*4096u;}
    }
    if(mode==16)pp=15;
    check(!r5_filter_catalog_ready(&index,mode==16?1:0,1),"catalog ready");r5_filter_service();
    if(mode==16){
        /* 5.26: Boot with PP ON + saved MLUT slot 1 keeps ISP=0, preserves slot 1, pushes 17^3 MLUT with preview-only policy. */
        check(!active && !reads && r5_filter_selected()==1 && mlut_pushes==1 && mlut_last_mon==1 && !mlut_offs && !r5_filter_pending() && requests==1 && tags==1,"PP boot syncs ISP=0 and pushes saved MLUT with preview-only");
        check(r5_filter_available_mask()==index.mask && saves==0 && !strcmp(r5_filter_short_name(1),"A"),"PP preserves catalog and saved filter");
        /* Turning PP OFF restores front-end ISP=1 and flips CP policy to burn-in without re-pushing 48KB MLUT. */
        r5_pp_commit(0x867);slot_focus=1;r5_filter_service();
        check(!pp && active==1 && r5_filter_selected()==1 && reads==1 && mlut_pushes==1 && mlut_policies==1 && mlut_last_mon==0 && !mlut_offs,"PP OFF restores ISP and switches policy to burn-in without re-pushing MLUT");
        puts("PP boot, ISP restore and video policy PASS");return 0;
    }
    check(!active&&!reads&&!mlut_pushes&&!mlut_offs&&!r5_filter_pending()&&requests==1&&tags==1,"boot Off tagged no record/MLUT I/O");
    if(mode==18){
        request(1);off_fail=1;request(0);
        for(unsigned i=0;i<2;i++){tick+=300;r5_filter_service();}
        check(active==1 && r5_filter_command_state()==3 && mlut_offs==3,"unknown OFF preserves ISP owner");
        check(mlut_pushes==2,"reconfirm the old MLUT after lost OFF replies");
        off_fail=0;request(0);
        check(!active && mlut_offs==4 && r5_filter_command_state()==2,"subsequent OFF reconciled");
        puts("lost OFF and rollback PASS");return 0;
    }
    if(mode==17){
        request(1);
        check(active==1 && mlut_pushes==1 && r5_filter_command_state()==3,"missing ACK never reports success");
        tick+=1100;r5_filter_service();
        check(mlut_pushes==2 && requests==2,"retry without duplicate owner switch");
        request(1);check(r5_filter_command_state()==2 && mlut_pushes==2,"confirmed upload recognized");
        request(0);check(!active && mlut_offs==1,"OFF after retry");
        puts("MLUT ACK loss PASS");return 0;
    }
    if(mode==15){
        /* 5.10: PP and Custom Filter coexist freely; PP ON zeroes ISP while keeping 17^3 MLUT. */
        for(unsigned n=1;n<16;n++){
            pp=n;check(r5_filter_available_mask()==index.mask,"PP does not block custom mask");
        }
        /* Switch slots under PP ON: skips R5S_PREPARE/native_submit, pushes/turns off MLUT directly with preview-only default. */
        pp=5;
        request(1);check(!active && r5_filter_selected()==1 && requests==1 && mlut_pushes==1 && mlut_last_mon==1 && !mlut_offs && r5_filter_command_state()==2,"PP ON slot 1 MLUT-only preview-only");
        /* Toggle Video PP LUT -> Burn-In while PP ON: persists config + updates CP policy immediately without re-uploading 48KB. */
        vcfg_mode=R5_MLUT_VIDEO_BURN_IN;vcfg_dirty=1;r5_filter_service();
        check(vcfg_saves==1 && mlut_pushes==1 && mlut_policies==1 && mlut_last_mon==0,"PP ON toggle burn-in persists and updates policy");
        /* Toggle back to Preview-Only while PP ON. */
        vcfg_mode=R5_MLUT_VIDEO_PREVIEW_ONLY;vcfg_dirty=1;r5_filter_service();
        check(vcfg_saves==2 && mlut_pushes==1 && mlut_policies==2 && mlut_last_mon==1,"PP ON toggle preview-only persists and updates policy");
        request(3);check(!active && r5_filter_selected()==3 && requests==1 && mlut_pushes==2 && mlut_last_mon==1 && mlut_offs==1 && r5_filter_command_state()==2,"PP ON slot 1->3 MLUT-only");
        request(2);check(!active && r5_filter_selected()==2 && requests==1 && mlut_pushes==2 && mlut_offs==2 && r5_filter_command_state()==2,"PP ON slot 3->2 non-MLUT");
        request(0);check(!active && r5_filter_selected()==0 && requests==1 && mlut_pushes==2 && mlut_offs==2 && r5_filter_command_state()==2,"PP ON slot 2->0 OFF");
        /* PP OFF -> activate slot 1 (ISP+MLUT, always burn-in when PP OFF) -> PP browse/commit -> ISP clears & policy flips to preview-only. */
        r5_pp_commit(0x867);check(!pp && pp_calls==1,"PP off");
        request(1);check(active==1 && r5_filter_selected()==1 && mlut_pushes==3 && mlut_last_mon==0 && requests==2,"PP OFF activates ISP+MLUT burn-in");
        r5_pp_browse(2);check(pp==2,"PP browse passes through while filter active");
        r5_pp_commit(0x86a);check(pp==3,"PP commit passes through while filter active");
        slot_focus=0;r5_filter_service();
        check(!active && r5_filter_selected()==1 && requests==3 && mlut_pushes==3 && mlut_policies==3 && mlut_last_mon==1 && mlut_offs==2,"PP ON clears ISP and switches policy to preview-only");
        /* PP OFF restores front-end ISP=1 and burn-in policy seamlessly. */
        r5_pp_browse(0);slot_focus=1;r5_filter_service();
        check(active==1 && r5_filter_selected()==1 && requests==4 && mlut_pushes==3 && mlut_policies==4 && mlut_last_mon==0 && mlut_offs==2,"PP OFF restores ISP=1 and burn-in without MLUT re-upload");
        request(0);check(!active && !r5_filter_selected() && mlut_offs==3,"OFF clears ISP and MLUT");
        puts("PP, video policy toggle and custom 17^3 MLUT coexistence PASS");return 0;
    }
    request(1);
    if(mode==5){
        check(r5_filter_pending()&&r5_filter_selected()==0&&active==0&&!mlut_pushes,"sleep did not publish selection or push MLUT");
        live=1;check(!r5_filter_catalog_ready(&index,0,1),"resume catalog");r5_filter_service();
        check(r5_filter_selected()==1&&active==1&&r5_filter_command_state()==2&&mlut_pushes==1,"new epoch completes original UI selection + MLUT");
    }else if(mode==2||mode==4||mode==6||mode==7||mode==8||mode==11||mode==19){
        check(r5_filter_command_state()==3&&r5_filter_selected()==0&&active==0&&!mlut_pushes,"failure before acceptance keeps previous owner and skips MLUT");
        if(mode==19)check(preview_sends==1&&prepare_sends==1,"preview rejection aborts before slot PREPARE");
        if(deferred){before=tags;r5_filter_refresh_execute425(&exact);check(tags==before,"late native object is untagged");}
    }else if(mode==10){
        check(r5_filter_command_state()==3&&r5_filter_selected()==1&&active==1,"save failure truthfully exposes accepted owner");
        before=reads;prevrequests=requests;request(1);
        check(r5_filter_command_state()==2&&reads==before&&requests==prevrequests&&mlut_pushes==1,"same accepted choice retries save without file or native task");
    }else{
        if(mode==13){
            check(r5_filter_pending()&&r5_filter_command_state()==1&&!mlut_pushes,"uncertain abort stays pending without MLUT push");
            before=reads;prevrequests=requests;tick+=1000;r5_filter_service();
            check(before==reads&&prevrequests==requests,"recover via exact control only");
        }
        check(r5_filter_selected()==1&&active==1&&r5_filter_command_state()==2,"exact native acceptance publishes 1");
        check(requests==2&&reads==1&&tags==2&&mlut_pushes==1,"one record, one exact native job, and one MLUT push");
        if(mode==12){request(2);check(r5_filter_command_state()==3&&r5_filter_selected()==1&&active==1&&requests==2&&!mlut_offs&&mlut_pushes==1,"read failure preserves current MLUT");}
        else{
            for(unsigned n=1;n<=12;n++){
                prevrequests=requests;prevtags=tags;
                request(n);
                check(r5_filter_selected()==n&&active==n,"numbered owner");
                check(requests==prevrequests+(n!=1)&&tags==prevtags+(n!=1),"one native job per actual change");
            }
            check(mlut_pushes==6&&mlut_offs==6&&preview_sends==6,"6 odd dual-track slots pushed preview+MLUT and 6 transitions sent OFF");
            before=reads;prevrequests=requests;request(0);check(!active&&!r5_filter_selected()&&reads==before&&requests==prevrequests+1,"Off tagged without file read");
            tick+=1000;r5_filter_service();check(collect_sends==1&&retired==1,"Off non-viewing retirement collects initially");
            tick+=1000;r5_filter_service();check(collect_sends==2&&!retired,"Off polls until no retired owner");
            tick+=1000;r5_filter_service();check(collect_sends==2,"Off stops polling when retired count zero");
            request(0);check(reads==before&&requests==prevrequests+1,"same durable Off no extra work");
        }
    }
    check(!strcmp(r5_filter_short_name(1),"A"),"short name");index.entry[0].short_name[0]='Z';check(r5_filter_catalog_ready(&index,0,1)==-1,"changed running catalog rejected");
    check(!strcmp(r5_filter_short_name(1),"A")&&!look_gets&&!look_sets,"original look untouched and catalog immutable");
    printf("mode=%u look=%u reads=%u mlut_push=%u mlut_off=%u native_jobs=%u tags=%u stock=%u saves=%u prepare=%u abort=%u collect=%u PASS\n",mode,initial_look,reads,mlut_pushes,mlut_offs,requests,tags,stock,saves,prepare_sends,abort_sends,collect_sends);return 0;
}
