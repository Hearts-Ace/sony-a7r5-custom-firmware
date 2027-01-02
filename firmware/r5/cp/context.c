#include "context.h"
#include "owners.h"
#include "control.h"
#ifndef CP_EXEC_MODE_LOAD
#define CP_EXEC_MODE_LOAD() (*(const volatile uint32_t *)0x0157b7bcu)
#endif
/* Descriptor Look byte to native still/movie profile. Zero rows are
 * unrecognized; ST is distinguishable by its nonzero movie profile. */
static const uint8_t look_profile[][2]={
 [0]={0,21},[1]={1,22},[2]={2,23},[3]={6,27},[5]={53,53},
 [13]={53,53},[15]={41,45},[16]={42,46},[17]={43,47},
 [18]={44,48},[19]={54,56},[20]={55,57},
};
void od_color_accept(void){
 const uintptr_t color_field=0x157aa10u+0xa40u;
 unsigned look=*(const uint32_t *)color_field;
 struct r5g_lease next={0,0};
 /* Full mode settings can suppress Creative Look while keeping the user
  * selection available for the next native Look setting. */
 if(look<sizeof(look_profile)/sizeof(look_profile[0])&&look_profile[look][1]&&
    r5g_owner_read(&OD_STATE->submit.pool,&OD_STATE->submit.current,&next)!=R5G_OK)return;
 (void)od_field_take(color_field,&next);od_work_drop(&next);
}
int od_match(const struct od_context *c,const uint32_t *w,unsigned actual,unsigned snapshot){
 if(!c||!w||!w[0]||!w[1])return 0;
 const uint8_t *s=(const void *)(uintptr_t)w[0];
 unsigned look=s[0x2e];
 if(look>=sizeof(look_profile)/sizeof(look_profile[0])||s[3]>snapshot)return 0;
 const uint8_t *p=look_profile[look];
 if(!p[1]||(actual!=p[0]&&actual!=p[1])||actual!=((const uint8_t *)(uintptr_t)w[1])[0x25])return 0;
 if(!c->has_preview||s[1])return 1;
 return (p[0]!=p[1]?actual==p[0]:CP_EXEC_MODE_LOAD()==1u)?2:1;
}
int od_available(const uint32_t *w,unsigned a){struct r5g_lease lease;const struct od_context *c=od_work_pin(w,&lease);int ok=od_match(c,w,a,0);od_work_drop(&lease);return ok;}
void od_cc1(const uint16_t *original,const uint16_t *cal,uint16_t *out,const uint32_t *w,unsigned a){
 struct r5g_lease lease;const struct od_context *c=od_work_pin(w,&lease);const uint16_t *v=original;unsigned i;int m;
 if((uintptr_t)original!=0x16b1e34u&&(uintptr_t)original!=0x16b1e64u&&(m=od_match(c,w,a,0)))
  v=(const void *)(m==2?c->preview.cc1:c->value.cc1);
 for(i=0;i<8;i++){uint16_t b=(uint16_t)(cal[i]+v[i]);out[i]=b;out[8+i]=(uint16_t)((int16_t)b+v[8+i]);out[16+i]=(uint16_t)((int16_t)b+v[16+i]);}
 od_work_drop(&lease);
}
void od_matrix(uint16_t *out,uint32_t hue,const uint32_t *w,uint32_t a){
 struct r5g_lease lease;const struct od_context *c=od_work_pin(w,&lease);const uint16_t *cal;unsigned e;
 int m=od_match(c,w,a,0);
 if(!m){od_work_drop(&lease);((void(*)(uint16_t *,uint32_t,const uint32_t *,uint32_t))0x71e41fu)(out,hue,w,a);return;}
 const uint8_t *b13=m==2?c->preview.block13:c->value.block13;
 cal=(const void *)(uintptr_t)(w[1]+0x1a0u);if(hue>15)hue=0;
 for(e=0;e<3;e++){const uint16_t *k=(const void *)(b13+e*192+hue*12);
  for(unsigned r=0;r<3;r++){uint16_t a=k[2*r],b=k[2*r+1];
   out[r]=(uint16_t)(cal[r]+a+b);out[r?0:1]=(uint16_t)-a;out[r==2?1:2]=(uint16_t)-b;out+=3;
  }
 }
 od_work_drop(&lease);
}
/* Native metadata stays in the original table. This span is read
 * synchronously by the original inner builder under the returned lease.
 * aa7f80 advances past the container header; aa8212 stores the native
 * color owner field at +0xc in the resulting Gamma input.
 * Native r0 is 0 for live EE (0xaa6840) and 1 for still capture (0xaa7220/7776). */
const uint8_t *od_gamma_acquire(const void *input,struct r5g_lease *lease,unsigned cap_mode){
 const struct od_context *c=od_field_pin((uintptr_t)input+0xcu,lease);
 if(!c)return 0;
 if(c->has_preview&&!cap_mode&&CP_EXEC_MODE_LOAD()==1u)return c->preview.gamma;
 return c->value.gamma;
}
