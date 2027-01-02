/* One AP worker owns file I/O, commands, MLUT sync, and recovery. A prepared
 * cookie is attached to one native color task; only its native CP acceptance commits. */
#include "r5_filter_runtime.h"
#include "r5_filter_store.h"
#include "r5_runtime_session.h"
#include "r5_mlut.h"
#include "job.h"
extern void *r5_stage411_dlsym(void *,const char *);
extern int r5_native_ap_send(void *,const uint8_t *,size_t);
extern uint32_t r5_osal_msg_size(const void *);
extern void r5_native_creative_sequence_request(const void *);
extern void r5_native_refresh_construct425(void *,const void *);
extern void r5_native_refresh_execute425(void *);
extern void r5_native_serialize_color(uint32_t,uint32_t,uint8_t *);
#ifdef R5_MLUT_DIAG_HELP
extern unsigned r5_dcal_menu_selected(void);
#endif
#define LOAD(p) __atomic_load_n((p),__ATOMIC_ACQUIRE)
#define STORE(p,v) __atomic_store_n((p),(v),__ATOMIC_RELEASE)
#define CAS(p,e,v) __atomic_compare_exchange_n((p),(e),(v),0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)
#define JOB_RUNNING 0x01000000u
#define JOB_FINISHED 0x02000000u
#define ACK_FINISHED 0x80000000u
#define CP_QUEUE 0x90030001u
#define ACK_OK 0u
#define ACK_BUSY 1u
#define ACK_STALE 2u
#define ACK_ACCEPTED 6u
struct key {uint32_t epoch,seq,slot,digest;};
struct reply {uint32_t status,detail;};
struct time_value {int64_t sec,ns;};
typedef int (*clock_fn)(int,struct time_value *);
typedef int (*sleep_fn)(const void *,void *);
static const struct time_value pause={0,10000000};
static struct r5f_index catalog;
static uint32_t published,ready,applied,isp_applied,dirty,service_busy,command_state,command_sequence;
static uint64_t desired,handled;
static uint32_t saved,saved_valid,sequence,token,synced,attempts;
static uint64_t retry_at,attempted,collect_at;
static uint32_t collect_pending;
static uint32_t mlut_active_slot,mlut_pending_slot,mlut_policy_synced;
static uint64_t mlut_retry_at,mlut_policy_retry_at,video_cfg_retry_at;
/* PREPARE, ABORT or COLLECT responses use the synchronous worker mailbox.
 * An unsolicited ACCEPT can arrive while the native task is still running. */
static uint32_t inbox_state;
static uint8_t inbox[40];
static uint64_t accept_stamp;
static uint32_t accept_epoch,accept_slot,accept_digest;
static const uint32_t job_request[8]={0,1};
static uint32_t job_state;
static uintptr_t job_object;
/* If ABORT times out, keep the key (never the payload). Reconcile it before
 * any later file read or PREPARE; the old operation might already be active. */
static struct {struct key key;uint64_t want;uint32_t logical_slot,cookie,executed,accepted,explicit_command;} recovery;
static uint32_t get32(const uint8_t *p){return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static void put32(uint8_t *p,uint32_t v){for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(v>>(8*i));}
static uint32_t wire_crc(const uint8_t *p,size_t n){uint32_t c=~0u;for(size_t i=0;i<n;i++){c^=(i>=28&&i<32)?0:p[i];for(unsigned b=0;b<8;b++)c=(c>>1)^(0xedb88320u&(0u-(c&1u)));}return ~c;}
static int current(void){return LOAD(&ready)&&r5_session_current();}
static clock_fn clock_source(void){return (clock_fn)r5_stage411_dlsym(0,"clock_gettime");}
static sleep_fn sleep_source(void){return (sleep_fn)r5_stage411_dlsym(0,"nanosleep");}
static int now(clock_fn f,uint64_t *out){struct time_value t;
    if(!f||f(1,&t)||t.sec<0||t.ns<0||t.ns>=1000000000||(uint64_t)t.sec>(UINT64_MAX-10000)/1000)return -1;
    *out=(uint64_t)t.sec*1000+(uint64_t)t.ns/1000000;return 0;
}
unsigned r5_filter_selected(void){return LOAD(&applied);}
unsigned r5_filter_pending(void){return LOAD(&desired)!=LOAD(&handled)||LOAD(&dirty);}
unsigned r5_filter_command_state(void){return LOAD(&command_state);}
unsigned r5_filter_command_sequence(void){return LOAD(&command_sequence);}
/* Same aligned word as the native PP getter. Do not recursively enter the
 * menu settings lock or write native parameters from the filter worker. */
extern const uint32_t *r5_native_pp_pointer(void);
extern void r5_native_pp_browse(unsigned);
extern void r5_native_pp_commit(unsigned);
static unsigned pp_active(void){return LOAD(r5_native_pp_pointer())!=0u;}
unsigned r5_filter_blocks_pp(void){return 0u;}
void r5_pp_browse(unsigned value){r5_native_pp_browse(value);}
void r5_pp_commit(unsigned row){r5_native_pp_commit(row);}
static uint32_t installed_mask(void){return LOAD(&published)?catalog.mask:0;}
uint32_t r5_filter_available_mask(void){return installed_mask();}
const char *r5_filter_short_name(unsigned n){return n&&n<=R5F_SLOTS&&(installed_mask()&(1u<<(n-1)))?catalog.entry[n-1].short_name:0;}
const char *r5_filter_full_name(unsigned n){return n&&n<=R5F_SLOTS&&(installed_mask()&(1u<<(n-1)))?catalog.entry[n-1].full_name:0;}
int r5_filter_catalog_ready(const struct r5f_index *index,unsigned selected,unsigned persisted){
    if(!index||index->mask&~R5F_MASK||selected>R5F_SLOTS)return -1;
    if(LOAD(&published)){
        const uint8_t *a=(const uint8_t *)&catalog,*b=(const uint8_t *)index;
        for(size_t i=0;i<sizeof(catalog);i++)if(a[i]!=b[i])return -1;
    }else{catalog=*index;STORE(&published,1);}
    if(selected&&!(catalog.mask&(1u<<(selected-1)))){selected=0;persisted=0;}
    {uint64_t old=LOAD(&desired);if(!(old>>32))(void)CAS(&desired,&old,selected);}
    saved=selected;saved_valid=persisted;synced=0;STORE(&isp_applied,0);attempted=UINT64_MAX;attempts=0;retry_at=0;
    mlut_pending_slot=0;mlut_retry_at=0;mlut_policy_synced=~0u;mlut_policy_retry_at=0;video_cfg_retry_at=0; /* Reconcile on resume. */
    recovery.key.seq=0;STORE(&accept_stamp,0);STORE(&job_state,0);STORE(&job_object,0);
    token=r5_session_epoch()+1;collect_pending=1;collect_at=0;
    if(LOAD(&command_state)==3)STORE(&command_state,0);STORE(&dirty,1);STORE(&ready,1);return 0;
}
int r5_filter_request(unsigned n){
    uint32_t state=LOAD(&command_state),serial;uint64_t old;
    if(n>R5F_SLOTS||!current()||(n&&!(r5_filter_available_mask()&(1u<<(n-1)))))return -1;
    do{if(state==1||state==4)return -1;}while(!CAS(&command_state,&state,4));
    old=LOAD(&desired);serial=(uint32_t)(old>>32);if(serial==UINT32_MAX){STORE(&command_state,3);return -1;}
    serial++;STORE(&command_sequence,serial);STORE(&desired,((uint64_t)serial<<32)|n);STORE(&command_state,1);return 0;
}
void r5_filter_refresh_construct425(void *object,const void *params){
    uint32_t state=LOAD(&job_state);
    r5_native_refresh_construct425(object,params);
    if(params==job_request+4&&state&&!(state&~R5S_COOKIE_MAX)&&state==LOAD(&job_state))STORE(&job_object,(uintptr_t)object);
}
void r5_filter_refresh_execute425(void *object){
    struct r5j_object copy;uint32_t state=LOAD(&job_state),running=state|JOB_RUNNING;
    if(state&&!(state&~R5S_COOKIE_MAX)&&current()&&(uintptr_t)object==LOAD(&job_object)&&CAS(&job_state,&state,running)){
        if(!r5j_copy(&copy,object,state)){
            r5_native_refresh_execute425(&copy);
            (void)CAS(&job_state,&running,state|JOB_FINISHED);return;
        }
        (void)CAS(&job_state,&running,0);
    }
    r5_native_refresh_execute425(object);
}
void r5_filter_serialize_color(uint32_t mode,uint32_t look,uint8_t out[4]){
    r5j_serialize_color(mode,look,out,r5_native_serialize_color);
}
static int same_key(const uint8_t *p,const struct key *key){
    return get32(p+8)==key->epoch&&get32(p+12)==key->seq&&get32(p+16)==key->slot&&get32(p+20)==key->digest;
}
static int ack_format(const uint8_t *p){return p[1]==1&&!p[3]&&get32(p+24)==8&&wire_crc(p,40)==get32(p+28);}
int r5_filter_inbound(const uint8_t *p,uint32_t source){
    uint32_t n,zero=0;if(!p||source!=CP_QUEUE)return 0;n=r5_osal_msg_size(p);
    if(n<8||p[0]!=0xe7||get32(p+4)!=R5S_MAGIC)return 0;
    if(n!=40||!ack_format(p))return 1;
    if(p[2]==(R5S_ACCEPT|0x80)){
        uint64_t stamp=LOAD(&accept_stamp);uint32_t cookie=get32(p+36);
        struct key k={LOAD(&accept_epoch),(uint32_t)(stamp>>32),LOAD(&accept_slot),LOAD(&accept_digest)};
        if(cookie&&(uint32_t)stamp==cookie&&same_key(p,&k)&&get32(p+32)==ACK_OK)
            (void)CAS(&accept_stamp,&stamp,stamp|ACK_FINISHED);
        return 1;
    }
    if(!CAS(&inbox_state,&zero,1))return 1;
    for(unsigned i=0;i<40;i++)inbox[i]=p[i];STORE(&inbox_state,2);return 1;
}
static void header(uint8_t *p,unsigned op,const struct key *key){
    uint32_t plen=(op==R5S_PREPARE&&key->slot)?R5F_COMPACT:
                  (op==R5S_PREVIEW&&key->slot)?R5F_PREVIEW_WIRE:0u;
    for(unsigned i=0;i<32;i++)p[i]=0;p[0]=0xe7;p[1]=1;p[2]=(uint8_t)op;
    put32(p+4,R5S_MAGIC);put32(p+8,key->epoch);put32(p+12,key->seq);put32(p+16,key->slot);
    put32(p+20,key->digest);put32(p+24,plen);
}
static int exchange(uint8_t *packet,size_t length,const struct key *key,unsigned budget,struct reply *reply){
    clock_fn clock=clock_source();sleep_fn sleep=sleep_source();uint64_t start,last,t;uint32_t old;
    if(!sleep||now(clock,&start))return -1;last=start;
    for(unsigned poll=0;;poll++){
        old=LOAD(&inbox_state);if(old!=1&&CAS(&inbox_state,&old,3))break;
        if(poll==10||sleep(&pause,0))return -1;
    }
    STORE(&inbox_state,0);put32(packet+28,wire_crc(packet,length));
    for(unsigned poll=0;poll<=budget/10;poll++){
        if(!current()||now(clock,&t)||t<last||t-start>=budget)return -1;last=t;
        if(poll%10==0&&r5_native_ap_send(0,packet,length))return -1;
        if(LOAD(&inbox_state)==2){
            if(inbox[2]==(packet[2]|0x80)&&same_key(inbox,key)&&get32(inbox+32)<=ACK_ACCEPTED){
                reply->status=get32(inbox+32);reply->detail=get32(inbox+36);STORE(&inbox_state,0);
                if(reply->status!=ACK_BUSY)return 0;
            }else STORE(&inbox_state,0);
        }
        if(sleep(&pause,0))return -1;
    }return -1;
}
static void native_submit(const struct key *key,uint32_t cookie,uint32_t *executed,uint32_t *accepted){
    uint64_t start,last,t,stamp=((uint64_t)key->seq<<32)|cookie;
    clock_fn clock=clock_source();sleep_fn sleep=sleep_source();
    *executed=*accepted=0;
    if(!current()||!sleep||now(clock,&start))return;last=start;
    STORE(&accept_epoch,key->epoch);STORE(&accept_slot,key->slot);STORE(&accept_digest,key->digest);STORE(&accept_stamp,stamp);
    STORE(&job_object,0);STORE(&job_state,cookie);
    r5_native_creative_sequence_request(job_request);
    for(unsigned poll=0;poll<501;poll++){
        uint32_t state=LOAD(&job_state);
        *executed=(state==(cookie|JOB_FINISHED));*accepted=(LOAD(&accept_stamp)==(stamp|ACK_FINISHED));
        if((*executed&&*accepted)||!state||!current()||now(clock,&t)||t<last||t-start>=5000)break;last=t;
        if(sleep(&pause,0))break;
    }
    *executed=(__atomic_exchange_n(&job_state,0,__ATOMIC_ACQ_REL)==(cookie|JOB_FINISHED));STORE(&job_object,0);
    *accepted=(__atomic_exchange_n(&accept_stamp,0,__ATOMIC_ACQ_REL)==(stamp|ACK_FINISHED));
}
static int slot_has_mlut(unsigned n){
    return n>=1u && n<=R5F_SLOTS && (catalog.mask&(1u<<(n-1u))) && (catalog.entry[n-1u].flags & R5F_SLOT_HAS_MLUT);
}
static int mlut_should_abort(void *ctx){
    uint64_t want=*(const uint64_t *)ctx;
    return !current() || LOAD(&desired)!=want;
}
static uint32_t mlut_want_monitor_only(void){
    return (pp_active() && r5_mlut_video_preview_only()) ? 1u : 0u;
}
static void video_cfg_sync_step(uint64_t t){
    unsigned mode=R5_MLUT_VIDEO_PREVIEW_ONLY;
    if(t<video_cfg_retry_at)return;
    if(!r5_mlut_video_consume_cfg_dirty(&mode))return;
    if(r5_filter_store_video_mlut(&mode,1)==0){
        video_cfg_retry_at=0;
    }else{
        r5_mlut_video_mark_cfg_dirty();
        video_cfg_retry_at=t+1000;
    }
}
static void mlut_policy_sync_step(uint64_t t){
    if(!synced || !mlut_active_slot || mlut_active_slot==~0u || mlut_pending_slot)return;
    uint32_t want_mon=mlut_want_monitor_only();
    if(mlut_policy_synced==want_mon || t<mlut_policy_retry_at)return;
    if(r5_mlut_send_policy(want_mon)==0){
        mlut_policy_synced=want_mon;
        mlut_policy_retry_at=0;
    }else{
        mlut_policy_retry_at=t+250;
    }
}
static void mlut_sync_step(uint64_t t){
    uint32_t slot=mlut_pending_slot;
    if(!synced || !slot || slot!=LOAD(&applied) || t<mlut_retry_at)return;
    if(!slot_has_mlut(slot)){
        mlut_pending_slot=0;
        return;
    }
    void *(*alloc_fn)(size_t)=(void *)r5_stage411_dlsym(0,"malloc");
    void (*free_fn)(void *)=(void *)r5_stage411_dlsym(0,"free");
    if(!alloc_fn||!free_fn){mlut_retry_at=t+1000;return;}
    uint8_t *buf=alloc_fn(R5F_MLUT_RAW+MLUT_SRAM_BYTES);
    if(!buf){mlut_retry_at=t+1000;return;}
    uint8_t *raw=buf;
    uint8_t *sram=buf+R5F_MLUT_RAW;
    uint64_t want=LOAD(&desired);
    uint32_t want_mon=mlut_want_monitor_only();
    int rc=-1;
    if(r5_filter_store_read_mlut(&catalog,slot,raw)==0 &&
       r5_mlut_expand_q13_to_sram(raw,sram)==0){
        uint32_t scrc=r5_mlut_crc32(sram,MLUT_SRAM_BYTES);
        mlut_active_slot=~0u; /* Unknown until CP confirms this generation. */
        mlut_policy_synced=~0u;
        rc=r5_mlut_push_sram(sram,scrc,want_mon,mlut_should_abort,&want);
    }
    free_fn(buf);
    if(rc==0){
        mlut_active_slot=slot;
        mlut_policy_synced=want_mon;
        mlut_policy_retry_at=0;
        mlut_pending_slot=0;
        mlut_retry_at=0;
    }else if(rc==1){
        /* Aborted by newer UI switch or power loss; next tick handles new desired. */
        mlut_pending_slot=0;
    }else{
        mlut_retry_at=t+1000;
    }
}
static int save(unsigned n){unsigned v=n;if(r5_filter_store_selection(&v,1))return -1;saved=n;saved_valid=1;return 0;}
static void finish(uint64_t want,unsigned n,unsigned explicit_command,int active,int complete,uint64_t t){
    if(!current())return;
    if(active){
        synced=1;STORE(&applied,n);STORE(&dirty,0);
        if(slot_has_mlut(n)){
            if(mlut_active_slot!=n){mlut_pending_slot=n;mlut_retry_at=0;}
        }else{
            mlut_pending_slot=0;
            /* Caller already confirmed OFF before switching away from an active MLUT slot. */
        }
        if(complete&&(!saved_valid||saved!=n)&&save(n))complete=0;
    }
    if(!current())return;
    if(complete){
        STORE(&handled,want);
        /* The active slot has changed. Report success to the UI only
         * after the CP confirms the matching MLUT commit. */
        if(explicit_command){
            if(mlut_pending_slot)mlut_sync_step(t);
            if(current())STORE(&command_state,mlut_pending_slot?3:2);
        }
        return;
    }
    if(!explicit_command){retry_at=t+1000;return;}
    /* If OFF succeeded but switching ISP failed, reconcile the surviving owner. */
    unsigned prior=r5_filter_selected();
    if(synced && slot_has_mlut(prior) && mlut_active_slot!=prior){
        mlut_pending_slot=prior;mlut_retry_at=0;
    }
    want=(want&0xffffffff00000000ull)|prior;STORE(&desired,want);STORE(&handled,want);STORE(&command_state,3);
}
static void recover(uint64_t t){
    struct reply r;uint8_t packet[32];struct key key=recovery.key;
    if(t<retry_at)return;
    header(packet,R5S_ABORT,&key);
    if(exchange(packet,sizeof(packet),&key,350,&r)){retry_at=t+500;return;}
    if(r.status==ACK_ACCEPTED&&recovery.cookie&&r.detail==recovery.cookie)recovery.accepted=1;
    else if(r.status!=ACK_OK&&r.status!=ACK_STALE){retry_at=t+500;return;}
    if(!current())return;
    if(recovery.accepted)STORE(&isp_applied,key.slot);
    finish(recovery.want,recovery.logical_slot,recovery.explicit_command,recovery.accepted,recovery.accepted&&recovery.executed,t);
    recovery.key.seq=0;collect_pending=1;collect_at=0;
}
static void collect(uint64_t t){
    struct reply r;uint8_t packet[32];struct key key={token,0,0,0};
    if(!collect_pending||t<collect_at||sequence==UINT32_MAX)return;collect_at=t+1000;
    key.seq=++sequence;header(packet,R5S_COLLECT,&key);
    if(!exchange(packet,sizeof(packet),&key,40,&r)&&r.status==ACK_OK&&!r.detail)collect_pending=0;
}
static int mlut_turn_off_if_needed(uint64_t want,unsigned n,unsigned explicit_command,uint64_t t){
    if(mlut_active_slot && (!synced || mlut_active_slot!=n)){
        /* A lost OFF reply can mean CP already disabled the old table. */
        mlut_active_slot=~0u;
        if(r5_mlut_send_off()){
            retry_at=t+250;
            if(explicit_command && attempts>=3)finish(want,n,1,0,0,t);
            return -1;
        }
        mlut_active_slot=0;
        mlut_pending_slot=0;
        mlut_policy_synced=~0u;
    }
    return 0;
}
static void prepare(uint64_t want,unsigned n,unsigned isp_n,unsigned explicit_command,uint64_t t){
    uint8_t packet[32+R5F_COMPACT],preview_pkt[32+R5F_PREVIEW_WIRE];
    struct key key={token,0,isp_n,0};struct reply r;uint32_t executed=0,accepted=0,cookie=0;
    if(isp_n && r5_filter_store_read(&catalog,isp_n,packet+32,preview_pkt+32)){
        finish(want,n,explicit_command,0,0,t);return;
    }
    if(mlut_turn_off_if_needed(want,n,explicit_command,t))return;
    if(sequence>=UINT32_MAX-1u){
        finish(want,n,explicit_command,0,0,t);return;
    }
    if(isp_n && packet[32+2391]){
        struct key pkey={token,++sequence,isp_n,r5f_crc(preview_pkt+32,R5F_PREVIEW_WIRE)};
        header(preview_pkt,R5S_PREVIEW,&pkey);
        if(exchange(preview_pkt,sizeof(preview_pkt),&pkey,1350,&r) || r.status!=ACK_OK){
            finish(want,n,explicit_command,0,0,t);return;
        }
    }
    key.seq=++sequence;if(isp_n)key.digest=r5f_crc(packet+32,R5F_COMPACT);
    header(packet,R5S_PREPARE,&key);
    if(!exchange(packet,isp_n?sizeof(packet):32,&key,1350,&r)){
        if((r.status==ACK_OK||r.status==ACK_ACCEPTED)&&r.detail&&r.detail<=R5S_COOKIE_MAX){
            cookie=r.detail;
            if(r.status==ACK_OK)native_submit(&key,cookie,&executed,&accepted);
            else if(r.status==ACK_ACCEPTED)accepted=1;
        }else if(r.status!=ACK_OK&&r.status!=ACK_ACCEPTED){
            finish(want,n,explicit_command,0,0,t);collect_pending=1;collect_at=0;return;
        }
    }
    if(!current())return;
    if(executed&&accepted){STORE(&isp_applied,isp_n);finish(want,n,explicit_command,1,1,t);collect_pending=1;collect_at=0;return;}
    recovery.key=key;recovery.want=want;recovery.logical_slot=n;recovery.cookie=cookie;recovery.executed=executed;recovery.accepted=accepted;
    recovery.explicit_command=explicit_command;retry_at=0;recover(t);
}
void r5_filter_service(void){
    uint64_t want,t;unsigned n,isp_n,state,explicit_command;uint32_t busy=0;
    if(!r5_session_current()||!CAS(&service_busy,&busy,1))return;
    if(now(clock_source(),&t))goto done_notime;
    if(!LOAD(&ready))goto done;
    video_cfg_sync_step(t);
    if(recovery.key.seq){
        recover(t);
        if(!recovery.key.seq&&!LOAD(&dirty)&&LOAD(&desired)==LOAD(&handled)){
            mlut_sync_step(t);
            mlut_policy_sync_step(t);
        }
        goto done;
    }
    state=LOAD(&command_state);if(state==4)goto done;
    /* Update Movie monitor-only policy immediately if PP or menu toggle changed. */
    mlut_policy_sync_step(t);
    /* Decouple front-end ISP from back-end 17^3 MLUT: PP ON forces front-end
     * ISP to 0 while keeping applied/desired and 17^3 MLUT active; PP OFF
     * restores front-end ISP to applied without interrupting MLUT. */
    if(synced && state!=1 && LOAD(&isp_applied)!=(pp_active()?0u:LOAD(&applied))){
        STORE(&dirty,1);
        if(state==3)STORE(&command_state,0);
        state=0;attempts=0;retry_at=0;
    }
    want=LOAD(&desired);n=(unsigned)want;explicit_command=state==1;
    if(state==3||(!LOAD(&dirty)&&want==LOAD(&handled))){
        mlut_sync_step(t);
        mlut_policy_sync_step(t);
        collect(t);
        goto done;
    }
    if(n>R5F_SLOTS||(n&&!(catalog.mask&(1u<<(n-1))))){finish(want,n,explicit_command,0,0,t);goto done;}
    isp_n=pp_active()?0u:n;
    if(attempted!=want){attempted=want;attempts=0;retry_at=0;}
    if(!isp_n && attempts>=30 && t>=retry_at)attempts=0;
    if(t<retry_at||attempts>=30){collect(t);goto done;}
    attempts++;
    if(synced && LOAD(&isp_applied)==isp_n){
        if(n==r5_filter_selected())finish(want,n,explicit_command,1,1,t);
        else if(!mlut_turn_off_if_needed(want,n,explicit_command,t))finish(want,n,explicit_command,1,1,t);
    }else prepare(want,n,isp_n,explicit_command,t);
    /* Push newly committed slot's MLUT immediately after R5S_ACCEPT or PP-mode switch. */
    if(!LOAD(&dirty)&&LOAD(&desired)==LOAD(&handled)){
        mlut_sync_step(t);
        mlut_policy_sync_step(t);
    }
done:
#ifdef R5_MLUT_DIAG_HELP
    r5_mlut_poll_stat(t,mlut_active_slot!=0u||mlut_pending_slot!=0u||r5_dcal_menu_selected()!=0u);
#endif
done_notime:STORE(&service_busy,0);
}
