/* CP control actor. Heavy preparation runs before the native settings lock;
 * only native 402f acceptance publishes the immutable parameter owner. */
#include "context.h"
#include "grid.h"
#include "control.h"
#include "owners.h"
#define AP_QUEUE R5S_QUEUE_AP
#define CP_QUEUE 0x90030001u
#define FN(a,t) ((t)(uintptr_t)(a))
struct __attribute__((packed)) u32p { uint32_t v; };
static uint32_t get(const uint8_t *p){return ((const struct u32p *)p)->v;}
static __attribute__((noinline)) uint32_t crc(const uint8_t *p,unsigned n,int wire){uint32_t c=~0u;for(unsigned i=0;i<n;i++){c^=wire&&i>=28&&i<32?0:p[i];for(unsigned k=0;k<8;k++)c=(c>>1)^(0xedb88320u&(0u-(c&1u)));}return ~c;}
struct __attribute__((packed)) i16p { int16_t v; };
static int signed16(const uint8_t *p){return ((const struct i16p *)p)->v;}
static int name_valid(const uint8_t *p){unsigned i=0;if(!p[0])return 0;
 while(i<32&&p[i]){if(p[i]<32||p[i]==127)return 0;i++;}
 if(i==32)return 0;for(;i<32;i++)if(p[i])return 0;return 1;
}
static int valid(const uint8_t *p){uint32_t last=0;unsigned i,g;
 if(!name_valid(p)||get(p+1172)!=1||p[2391]>1u)return 0;
 for(g=0;g<3;g++)for(i=0;i<8;i++){int v=signed16(p+32+2*i);if(g)v+=signed16(p+32+16*g+2*i);if(i<4?(uint32_t)(v+1024)>2047u:(uint32_t)v>1023u)return 0;}
 for(i=0;i<288;i++){if((uint32_t)(signed16(p+80+2*i)+8192)>16383u)return 0;}
 for(i=0;i<129;i++){uint32_t v=get(p+656+4*i);if((!i&&v)||v<last||v>131071)return 0;last=v;}
 for(i=0;i<1215;i++){if((uint32_t)((int8_t)p[1176+i]+64)>127u)return 0;}
 return 1;
}
static void dispose(void *p){FN(0x5ef73cu,void(*)(void *))(p);}
static void *prepare(const void *p){
 struct od_context *c=FN(0x5ef69cu,void*(*)(uint32_t))(sizeof(*c));
 if(!c)return 0;
 od_native_memcpy(&c->value,p,sizeof(c->value));
 c->has_preview=c->value.dual_preview;
 if(c->has_preview)od_native_memcpy(&c->preview,R5S_PREVIEW_STAGE->data,sizeof(c->preview));
 od_grid_prepare(c);return c;
}
static __attribute__((noinline)) void reply(struct r5s_key key,unsigned op,unsigned status,unsigned detail){
 typedef int(*alloc_fn)(uint32_t,void **,uint32_t,uint32_t);
 void *allocation=0;
 if(FN(0x53c221u,alloc_fn)(AP_QUEUE,&allocation,40,0)||!allocation)return;
 uint32_t *w=allocation;
 FN(0xbaaaa1u,void(*)(void *,uint32_t))(w,CP_QUEUE);
 w[0]=0x000001e7u|((op|0x80u)<<16);
 w[1]=R5S_MAGIC;w[2]=key.epoch;w[3]=key.sequence;
 w[4]=key.slot;w[5]=key.digest;w[6]=8u;
 w[8]=status;w[9]=detail;w[7]=crc(allocation,40,1);
 if(FN(0x53bb55u,int(*)(uint32_t,void *))(AP_QUEUE,w))
  (void)FN(0x53c31du,int(*)(uint32_t,void *))(AP_QUEUE,w);
}
__attribute__((noinline)) unsigned od_collect(void){
 r5g_collect(&OD_STATE->submit.pool,dispose);
 unsigned outstanding=0;
 for(unsigned i=0;i<R5G_CELLS;i++){
  struct r5g_cell *c=&OD_STATE->submit.pool.cells[i];
  if(__atomic_load_n(&c->state,__ATOMIC_ACQUIRE)&&
     c->ticket!=OD_STATE->submit.current&&c->ticket!=OD_STATE->submit.pending.ticket)outstanding++;
 }
 return outstanding;
}
/* This ABI is also called through the sound dispatcher. The early native
 * receive hook consumes matching filter frames first, before acquiring 0x24. */
int r5_cp_stage413_consume(const uint8_t *p,uint32_t source){
 if(source!=AP_QUEUE||!p)return 0;
 unsigned n=FN(0xbaad0du,unsigned(*)(const void *))(p);
 if(n<8||p[0]!=0xe7||get(p+4)!=R5S_MAGIC)return 0;
 if(n<32||n>2424)return 1;
 struct r5s_key key={get(p+8),get(p+12),get(p+16),get(p+20)};
 unsigned op=p[2],status=R5S_CONFLICT,detail=0;
 if(p[1]!=1||p[3]||!key.epoch||!key.sequence||key.slot>30||get(p+28)!=crc(p,n,1))goto done;
 if(op==R5S_PREPARE){
  if(key.slot){
   if(n!=2424||get(p+24)!=2392||key.digest!=crc(p+32,2392,0)||!valid(p+32))goto done;
   if(p[32+2391]){
    const struct r5s_preview_stage *st=R5S_PREVIEW_STAGE;
    if(__atomic_load_n(&st->magic,__ATOMIC_ACQUIRE)!=R5S_MAGIC||
       st->epoch!=key.epoch||st->slot!=key.slot||st->seq+1u!=key.sequence)goto done;
   }
  }else if(n!=32||get(p+24)||key.digest)goto done;
  status=r5s_prepare(&OD_STATE->submit,key,p+32,prepare,dispose,&detail);
 }else if(op==R5S_ABORT){
  if(n!=32||get(p+24))goto done;
  status=r5s_abort(&OD_STATE->submit,key,dispose);detail=OD_STATE->submit.cookie;
 }else if(op==R5S_COLLECT){
  if(n!=32||get(p+24)||key.slot||key.digest)goto done;
  status=R5S_OK;detail=od_collect();
 }
done:reply(key,op,status,detail);return 1;
}
/* Called by the original 5-message discriminator, with lock 0x24 held.
 * Tagged stale jobs are not allowed to fall through as ordinary color sets.
 * No table preparation, allocation, free or reply occurs in this boundary. */
unsigned od_native_dispatch(const uint8_t *p,uint32_t source){
 unsigned n=FN(0xbaad0du,unsigned(*)(const void *))(p);
 uint32_t header=n>=4?get(p):0;
 int commit=0;
 if((header&0xffff00ffu)==0x402f0005u){
  int status=r5s_accept402f(&OD_STATE->submit,p,n,source);
  if(status==R5S_DUPLICATE){
   OD_STATE->accept_pending=1;
   return 1;
  }
  commit=status==R5S_OK;
  if(!commit&&status!=R5S_STOCK)return 1;
 }
 unsigned result=FN(0x345b99u,unsigned(*)(const uint8_t *,uint32_t))(p,source);
 /* The native 4063 handler applies its embedded 402f under this lock. */
 if(commit||(n==12&&header==0x402f0005u)||
    (result&&source==AP_QUEUE&&(n==0x960||n==0x97c)&&header==0x40630005u))
  od_color_accept();
 if(commit)OD_STATE->accept_pending=1;
 return result;
}
/* Still in the same serialized receiver, after its native unlock and before
 * freeing this message. An ACCEPT cannot be re-associated with a later key. */
void od_receive_complete(void){
 if(OD_STATE->accept_pending){
  OD_STATE->accept_pending=0;
  reply(OD_STATE->submit.key,R5S_ACCEPT,R5S_OK,OD_STATE->submit.cookie);
 }
}
