/* CP OPD 1200+ zone metering waveform collector (V2) for Sony ILCE-7RM5 4.00. */
#include <stdint.h>
#include "wfm2_protocol.h"
#include "r5_dcal_proto.h"
#include "r5_mlut_proto.h"
#include "mlut_release.h"
#include "wire.h"

/* Keep shared Thumb helpers out of line within the fixed 16 KiB RX region. */
#define MLUT_NOINLINE __attribute__((noinline))
#define MLUT_PROF_NONE         0u
#define MLUT_PROF_PURE_FILTER  1u

#define OPD_RUN_STATE_VA            0x0192b6b4u /* 2 == OPD active running state */
#define OPD_SCALE_B2C_VA            0x01f13a1eu /* uint16_t readout-mode scale_b2c (nominal 113) */
#define OPD_CTRL_CUR_COMPLETED_OFF  0x1c8u      /* SyncOpdController::current_completed */
#define OPD_SCALE_NOMINAL           113u
#define OPD_BLACK_FLOOR             5u          /* BK4 0x02a6000c black floor */
#define OPD_CLIP_RAW                4090u       /* 12-bit hardware saturation threshold */
#define OPD_MAX_P                   460800u     /* +4.47 EV full-well ceiling (4x 115200); >= maps to 100% IRE */

#define VFX_HIST_INTERLACE_VA       0x02165470u /* 0 == progressive LCD/EVF */
#define VFX_HIST_CONT_VA            0x02165474u /* 1 == continuous LiveView histogram active */
#define VFX_HIST_DONE_CB_VA         0x0193e90cu /* non-zero when continuous or one-shot VFX histogram is armed */

#define CP_GFW_ASPECT_VA            0x0157aadcu /* [GFW + 0xcc]: 0=16:9, 1=4:3, 2=3:2/ASP1, 3=1:1 */
#define CP_GFW_EXEC_MODE_VA         0x0157b7bcu /* [GFW + 0xdac]: 1=Still EE, 2=Movie/S&Q EE, 3=Movie/S&Q REC, 4=PB */
#define CP_EXEC_MODE_STILL_EE       1u
#define CP_EXEC_MODE_MOVIE_EE       2u
#define CP_EXEC_MODE_MOVIE_REC      3u
#define WFM_ASPECT_DESC_VA          0x00bef218u /* 8B read-only descriptor */
#define WFM_ASPECT_DESC_MAGIC_V2    0x32505341u /* 'ASP2': 4.74 native seq@+0 (0x1a39498), sel@+8 (0x1a394a0) */

#define WFM2_STALE_MAX              6u          /* Max consecutive notify ticks without new OPD frame */

#define DCAL_SV_GAIN        (1u << 0)
#define DCAL_SV_MTX2        (1u << 1)
#define DCAL_SV_GAMMA       (1u << 2)
#define DCAL_SV_CHROMA      (1u << 3)
#define DCAL_SV_ENH_EN      (1u << 4)
#define DCAL_SV_ENH8        (1u << 5)
#define DCAL_SV_CABC_EN     (1u << 6)
#define DCAL_SV_CABC_MODE   (1u << 7)
#define DCAL_SV_CABC_P4     (1u << 8)
#define DCAL_SV_CABC_SUB_EN (1u << 9)
#define DCAL_SV_CABC_SUB6   (1u << 10)
#define DCAL_SV_YCC2RGB     (1u << 11)

struct dcal_cp_lcd_state {
    uint32_t cfg_seq;                    /* Seqlock: odd = IPC writing profile, even = stable */
    uint32_t flags;                      /* Active DCAL_F_* bitmask (0 = factory passthrough) */
    uint32_t evf_active;                 /* 1 while EVF (disp!=0 on phys_ch 1) owns VPH P1 */
    uint32_t dsi_busy;                   /* 1 while g_wfm2_cp_state.dsi_pkt is in flight */
    uint32_t dsi_pending;                /* 1 when a concurrent DSI 0x55 update needs re-check */
    uint32_t dsi_gen;                    /* Incremented on EVF switch or SET_LCD to request fresh DSI 0x55 */
    uint32_t dsi_applied_gen;            /* Last dsi_gen successfully emitted (single-writer inside dsi_busy) */
    uint32_t stock_valid_mask;           /* DCAL_SV_* bitmask of cached stock LCD P1 registers */
    uint16_t gain_q8[3];                 /* R, G, B in Q8 (256 = 1.0x) */
    int16_t  mtx2[9];                    /* 3x3 RGB row-major in Q9 (512 = 1.0x) */
    uint16_t gamma[147];               /* R, G, B x 49 pts (0..2047 direct or Q10 scale) */
    uint8_t  chroma4q[32];               /* Custom 32B dual 4-quadrant YCbCr chroma */
    uint8_t  enh_en;                     /* Custom 0xba58f8 enable */
    uint8_t  enh8[8];                    /* Custom 0xba590e 8B params */
    uint8_t  dsi_wrcabc;                 /* ILI7807 DCS 0x55 value */
    uint8_t  vph_cabc_en;                /* DCL3 VPH P1 0xf42a7200 b0 (0=OFF, 1=ON) */
    uint8_t  vph_cabc_mode;              /* DCL3 VPH P1 0xf42a7208 b0..2 (0..7) */
    uint8_t  vph_cabc_p4[4];             /* DCL3 VPH P1 0xf42a7208/7214 4B */
    uint8_t  vph_cabc_sub_en;            /* DCL3 VPH P1 0xf42a7210 b0 */
    uint8_t  vph_cabc_sub6[6] __attribute__((aligned(2))); /* DCL3 VPH P1 0xf42a7204/7210 wire-order 6B */
    uint8_t  stock_gain[3];
    uint8_t  stock_enh_en;
    uint8_t  stock_cabc_en;
    uint8_t  stock_cabc_mode;
    uint8_t  stock_cabc_p4[4];
    uint8_t  stock_cabc_sub_en;
    uint8_t  stock_cabc_sub6[6] __attribute__((aligned(2)));
    uint8_t  stock_chroma4q[32];
    uint8_t  stock_enh8[8];
    uint16_t ycc2rgb[9];                 /* DCL3 pre-masked 11-bit two's complement for 0xba5968 */
    uint16_t stock_ycc2rgb[9];
    uint16_t stock_mtx2[9];
    uint16_t stock_gamma[147];
};

struct mlut_cp_state {
    /* Hot scalar fields packed in first 128 B for 16-bit Thumb ldr/str. */
    uint32_t enabled;             /* 0 = OFF (factory bypass), 1 = user filter active */
    uint32_t mode;                /* MLUT_MODE_* (0=OFF, 1=USER) */
    uint32_t lut_ready;           /* 1 when sram_buf holds valid 48,000 B pure filter SRAM */
    uint32_t lut_gen;             /* Monotonic generation incremented on filter LUT update */
    uint32_t dma_inflight;        /* zero = idle, even = queued, odd = running */
    uint32_t cap_users;           /* Pending Open through successful Close */
    uint32_t cap_ch_mask;         /* Bitmask of VFX ch 0..3 owned by Still Capture Develop */
    uint32_t transaction_busy, start_busy, fault, lv_epoch, lv_stale;
    uint32_t lv_mask, lv_seen, lv_ports, lv_apply_ports, lv_retry;
    uint32_t monitor_only;        /* 0 = burn-in all ports, 1 = Movie PP monitor-only (bypass Port 0) */
    uint32_t lv_attempt, lv_applied, lv_status;
    uint32_t ticket, commit_seq, cap_bypass, cap_busy_errors;
    uint32_t diag_boot_ran, diag_apply_cnt;
    uint32_t upload_seq, upload_bytes;
    uint8_t  ch_loaded_profile[4];/* Last MLUT_PROF_* loaded into VFX ch 0..3 SRAM */
    uint8_t *sram_buf, *upload_buf;
    uint32_t ch_loaded_gen[4];    /* Last prof_gen loaded into VFX ch 0..3 SRAM */
};

struct wfm2_cp_state {
    uint32_t pub_seq;                    /* Monotonic count of published OPD frames */
    uint32_t active_idx;                 /* Latest completed slot index (0 or 1) */
    uint32_t slot_seq[2];                /* Per-slot seqlock: odd = writing, even = stable */
    uint32_t last_seen_seq;              /* Consumer-side last observed pub_seq */
    uint32_t stale_ticks;                /* Consumer-side consecutive unchanged ticks */
    uint8_t  last_aspect;                /* Producer-side cached ASP2 aspect id */
    uint8_t  screen_orient;              /* AP-synced UI screen orientation (WFM2_ORIENT_*) */
    uint8_t  wfm2_enabled;               /* 0 = factory bypass (cold-boot default); 1 = AP Waveform On */
    uint8_t  lwb_active_override;        /* 1 when AP-matched lens WB gain override is active */
    uint32_t lwb_last_crc;               /* FNV-1a of last observed BL_LENS_DATA+0x17b (IPC thread) */
    uint32_t lwb_active_rb;              /* Packed Q8 (b << 16) | r transmittance override (180..350) */
    struct wfm2_wire_frame slots[2] __attribute__((aligned(4)));
    struct dcal_cp_lcd_state dcal __attribute__((aligned(4)));
    uint32_t dsi_pkt[0x258u / 4u] __attribute__((aligned(8)));
    struct mlut_cp_state mlut __attribute__((aligned(4)));
};

_Static_assert(sizeof(struct wfm2_cp_state) <= (R5S_PREVIEW_STAGE_VA - 0x01afd000u),
               "CP WFM2+DCAL+MLUT state must leave tail for R5S_PREVIEW_STAGE");
_Static_assert(R5S_PREVIEW_STAGE_VA + sizeof(struct r5s_preview_stage) <= 0x01aff000u,
               "R5S_PREVIEW_STAGE must fit in CP_RW 8 KiB");
_Static_assert((sizeof(struct wfm2_wire_frame) & 1u) == 0u, "Wire frame size must be 2-byte multiple");

/* Placed at CP_RW 0x01afd000 (sole .bss object in CP module, zeroed by wfm2_cp_late_loader.S). */
struct wfm2_cp_state g_wfm2_cp_state;

/*
 * 224-entry log-indexed C1-continuous extended-highlight knee LUT mapping
 * p = (raw - 5) * scale_b2c in [32, 460799] to 0..99% IRE (raw >= 4090 or p >= 460800 -> 100% IRE).
 * Index: msb = 31 - clz(p) in [5..18], idx = ((msb - 5) << 4) | ((p >> (msb - 4)) & 0xf).
 * S=90.0*sRGB(p/115200) below knee k0=0.60 smoothly joined to log shoulder up to x_max=4.0 (+4.47 EV):
 * 18% gray -> 41..42% IRE, 100% diffuse white (+2.47 EV) -> 83% IRE (warm zone); max error <= 1.15 IRE.
 */
/* Each group of eight uses its first IRE and seven MSB-first 2-bit
 * increments. The low pair is zero. No approximation or interpolation. */
static const uint8_t ire_base[28]={0,0,1,1,1,2,3,4,5,7,8,11,13,16,19,23,27,33,38,45,52,62,71,81,85,91,94,99};
static const uint16_t ire_delta[28]={
    0x0,0x4000,0x0,0x0,0x400,0x4,0x10,
    0x100,0x1010,0x400,0x4104,0x404,0x1104,0x4104,
    0x4444,0x4440,0x5144,0x1444,0x5550,0x5514,0x6594,
    0x5954,0x9954,0x1444,0x5450,0x1044,0x4510,0x40
};

/* Stock eSRAM windows are 5 MiB each, spaced 8 MiB apart. Fold bit 23
 * only for bounds checking. DMA and Pin ownership use the complete SA. */
static inline uint32_t esram_offset(uint32_t sa) {
    return (sa & ~0x00800000u) - 0xfe000000u;
}

/* Stock 0x00cace60 4-entry 64-bit SA -> 32-bit CP VA translation with full range validation. */
static inline uintptr_t opd_sa_to_va(uint32_t sa_lo, uint32_t sa_hi, uint32_t byte_len) {
    if (sa_lo & 1u) return 0u;
    if (sa_hi == 5u && sa_lo < 0x7e000000u && byte_len <= 0x7e000000u - sa_lo) return sa_lo + 0x80000000u;
    if (sa_hi == 8u && sa_lo && sa_lo < 0x80000000u && byte_len <= 0x80000000u - sa_lo) return sa_lo;
    if (!sa_hi) {
        uint32_t off = esram_offset(sa_lo);
        if (off < 0x500000u && byte_len <= 0x500000u - off) return sa_lo;
    }
    return 0u;
}

static MLUT_NOINLINE uint32_t smap_to_ire(uint32_t raw, uint32_t scale) {
    if (raw <= OPD_BLACK_FLOOR) {
        return 0u;
    }
    if (raw >= OPD_CLIP_RAW) {
        return 100u;
    }
    uint32_t p = (raw - OPD_BLACK_FLOOR) * scale;
    if (p < 32u) {
        return 0u;
    }
    if (p >= OPD_MAX_P) {
        return 100u;
    }
    uint32_t msb = 31u - (uint32_t)__builtin_clz(p);
    uint32_t idx = ((msb - 5u) << 4) | ((p >> (msb - 4u)) & 0xfu);
    uint32_t d=ire_delta[idx>>3] >> (16-2*(idx&7));
    d=(d&0x3333u)+((d>>2)&0x3333u);
    d+=d>>4;
    return ire_base[idx>>3]+((d+(d>>8))&15u);
}

/* Exact round(ire * 44 / 100) for all ire in 0..100 without division (0/25/50/75/100 -> 0/11/22/33/44). */
static inline uint32_t ire_to_bin45(uint32_t ire) {
    return ((ire * 44u + 50u) * 5243u) >> 19;
}

/* Exact divisionless quotient floor(num / den) for 0 <= num / den < 32 (margin <= 24).
 * Uses constant shifts only (<< 4 then >>= 1) to stay 100% free of __aeabi_* helpers. */
static inline uint32_t udiv_lt32_u64(uint64_t num, uint64_t den) {
    uint32_t q = 0u;
    uint64_t d = den << 4;
    for (uint32_t bit = 16u; bit != 0u; bit >>= 1) {
        if (num >= d) {
            num -= d;
            q |= bit;
        }
        d >>= 1;
    }
    return q;
}

/* Exact strictly-symmetric inward ceiling single-side margin: ceil(size*(big-small)/(2*big)).
 * Excludes every coarse cell straddling the mask boundary (trading <1 active edge cell per side). */
static uint32_t crop_margin_ceil(uint32_t size, uint64_t big, uint64_t small) {
    uint64_t num = (uint64_t)size * (big - small);
    uint64_t den = big << 1;
    uint32_t margin = udiv_lt32_u64(num + den - 1ULL, den);
    if (2u * margin >= size) {
        margin = (size - 1u) >> 1;
    }
    return margin;
}

static MLUT_NOINLINE uint32_t read_active_custom_aspect(struct wfm2_cp_state *s) {
    const volatile uint32_t *desc = (const volatile uint32_t *)(uintptr_t)WFM_ASPECT_DESC_VA;
    uintptr_t base = desc[1];
    if (desc[0] != WFM_ASPECT_DESC_MAGIC_V2 || base == 0u) {
        s->last_aspect = 0u;
        return 0u;
    }
    const volatile uint32_t *seq_p = (const volatile uint32_t *)(base + 0u);
    const volatile uint32_t *sel_p = (const volatile uint32_t *)(base + 8u);
    uint32_t seq1 = __atomic_load_n(seq_p, __ATOMIC_ACQUIRE);
    if ((seq1 & 1u) != 0u) {
        return s->last_aspect;
    }
    uint32_t id = __atomic_load_n(sel_p, __ATOMIC_ACQUIRE);
    uint32_t seq2 = __atomic_load_n(seq_p, __ATOMIC_ACQUIRE);
    if (seq1 != seq2) {
        return s->last_aspect;
    }
    uint32_t aspect = (id >= 4u && id <= 7u) ? id : 0u;
    s->last_aspect = (uint8_t)aspect;
    return aspect;
}

static MLUT_NOINLINE void cp_zero32(uint32_t *dst, uint32_t n) {
    for (uint32_t i = 0u; i < n; ++i) dst[i] = 0u;
}

static MLUT_NOINLINE void cp_zero8(uint8_t *dst, uint32_t n) {
    for (uint32_t i = 0u; i < n; ++i) dst[i] = 0u;
}

static MLUT_NOINLINE void cp_copy8(uint8_t *dst, const uint8_t *src, uint32_t n) {
    for (uint32_t i = 0u; i < n; ++i) dst[i] = src[i];
}

static MLUT_NOINLINE void mlut_inc(uint32_t *p) {
    __atomic_fetch_add(p, 1u, __ATOMIC_SEQ_CST);
}

static MLUT_NOINLINE void mlut_or_atomic(uint32_t *p, uint32_t v) {
    __atomic_fetch_or(p, v, __ATOMIC_RELEASE);
}

static inline uint32_t lwb_get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static MLUT_NOINLINE uint32_t lwb_fnv(const uint8_t *p, uint32_t n, uint32_t skip_chk) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0u; i < n; ++i) {
        uint8_t b = (skip_chk != 0u && i >= 12u && i < 16u) ? 0u : p[i];
        h ^= b;
        h *= 16777619u;
    }
    return h;
}

/* Preserve queue, source and wait policy for the three RTOS clients.
 * Only AP notifications use the checksum field. Task 171 uses word 3
 * for the profile and DMM uses it for the memory allocation request. */
static MLUT_NOINLINE uint32_t *notify_alloc(uint32_t len,uint32_t dest,uint32_t source,uint32_t wait) {
    typedef int (*alloc_fn)(uint32_t,void **,uint32_t,uint32_t);
    void *q=0;
    if (((alloc_fn)0x0053c221u)(dest,&q,len,wait) || !q) return 0;
    ((void (*)(void *,uint32_t))0x00baaaa1u)(q,source);
    return q;
}
static MLUT_NOINLINE int notify_send(uint32_t *q,uint32_t dest,uint32_t len) {
    typedef int (*io_fn)(uint32_t,void *);
    if (len) q[3]=lwb_fnv((const uint8_t *)q,len,1u);
    if (!((io_fn)0x0053bb55u)(dest,q)) return 1;
    ((io_fn)0x0053c31du)(dest,q);
    return 0;
}

static int lwb_send_notify(uint8_t has_lens, uint32_t lens_crc, const uint8_t name[LWB_NAME_LEN]) {
    uint32_t *words=notify_alloc(LWB_NOTIFY_LEN,WFM2_IPC_AP_SRC,WFM2_IPC_CP_QUEUE,0);
    if (!words) return 0;
    _Static_assert(LWB_NOTIFY_LEN==16u+LWB_NAME_LEN, "lens message");
    uint8_t *q=(uint8_t *)words;
    q[0] = LWB_IPC_TAG;
    q[1] = LWB_IPC_VER;
    q[2] = LWB_OP_LENS_NOTIFY;
    q[3] = has_lens;
    words[1] = LWB_MAGIC;
    words[2] = lens_crc;
    cp_copy8(q + 16u, name, LWB_NAME_LEN);
    return notify_send(words,WFM2_IPC_AP_SRC,LWB_NOTIFY_LEN);
}

static uint32_t lwb_read_lens(uint8_t *out_has_lens, uint8_t name[LWB_NAME_LEN]) {
    cp_zero8(name, LWB_NAME_LEN);
    uint8_t has_lens = 0u;
    uint32_t cur_crc = 0u;
    uint32_t is_emount = *(const volatile uint32_t *)(uintptr_t)0x0110b420u;
    uint32_t handshake = *(const volatile uint32_t *)(uintptr_t)0x018c94d0u;
    const uint8_t *bl = *(const uint8_t * const volatile *)(uintptr_t)0x018c96ecu;
    if (is_emount == 1u && handshake >= 2u && bl != 0) {
        const volatile uint8_t *raw = (const volatile uint8_t *)(bl + 0x17bu);
        uint32_t len = 0u;
        while (len < LWB_NAME_LEN) {
            uint8_t c = raw[len];
            if (c == 0u) break;
            if (c - 0x20u >= 0x5fu) { cp_zero8(name, LWB_NAME_LEN); len = 0u; break; }
            name[len++] = c;
        }
        while (len > 0u && name[len - 1u] == (uint8_t)' ') name[--len] = 0u;
        if (len > 0u) {
            has_lens = 1u;
            cur_crc = lwb_fnv(name, LWB_NAME_LEN, 0u);
            if (!cur_crc) cur_crc = 1u;
        }
    }
    if (out_has_lens != 0) {
        *out_has_lens = has_lens;
    }
    return cur_crc;
}

static MLUT_NOINLINE void lwb_check_and_notify(uint32_t force_notify) {
    struct wfm2_cp_state *s = &g_wfm2_cp_state;
    uint8_t name[LWB_NAME_LEN];
    uint8_t has_lens = 0u;
    uint32_t cur_crc = lwb_read_lens(&has_lens, name);
    uint32_t prev_crc = __atomic_load_n(&s->lwb_last_crc, __ATOMIC_ACQUIRE);
    if (cur_crc != prev_crc) {
        __atomic_store_n(&s->lwb_active_override, 0u, __ATOMIC_RELEASE);
        if (lwb_send_notify(has_lens, cur_crc, name) != 0) {
            __atomic_store_n(&s->lwb_last_crc, cur_crc, __ATOMIC_RELEASE);
        }
    } else if (force_notify != 0u) {
        (void)lwb_send_notify(has_lens, cur_crc, name);
    }
}

void wfm2_cp_on_lens_wb(uint16_t *out_r, uint16_t *out_b) {
    /* Zero-stack, zero-OSAL read-only fast path; bounds and lens CRC validated on SET_WB. */
    struct wfm2_cp_state *s = &g_wfm2_cp_state;
    if (__atomic_load_n(&s->lwb_active_override, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }
    uint32_t rb = __atomic_load_n(&s->lwb_active_rb, __ATOMIC_ACQUIRE);
    *out_r = (uint16_t)(rb & 0xffffu);
    *out_b = (uint16_t)(rb >> 16);
}

#define R5_VPH_WR_RGB_GAIN_FN    0x00ba6129u /* (u32 R, u32 G, u32 B, u32 phys_ch) */
#define R5_VPH_WR_MTX2_FN        0x00ba617bu /* (const u16 *mtx9, u32 phys_ch) */
#define R5_VPH_WR_GAMMA_FN       0x00ba627bu /* (const u16 *gam49x3, u32 phys_ch) */
#define R5_VPH_WR_CHROMA4Q_FN    0x00ba578du /* (const u8 *c32, u32 phys_ch) */
#define R5_VPH_WR_ENH_EN_FN      0x00ba58f9u /* (u32 en, u32 phys_ch) */
#define R5_VPH_WR_ENH8_FN        0x00ba590fu /* (const u8 *p8, u32 phys_ch) */
#define R5_VPH_WR_CABC_EN_FN     0x00ba5e87u /* (u32 en, u32 phys_ch) -> 0xf42a7200 b0 */
#define R5_VPH_WR_CABC_MODE_FN   0x00ba5f69u /* (u32 mode, u32 phys_ch) -> 0xf42a7208 b0..2 */
#define R5_VPH_WR_CABC_P4_FN     0x00ba5f2fu /* (const u8 *p4, u32 phys_ch) -> 0xf42a7208/7214 */
#define R5_VPH_WR_CABC_SUB_EN_FN 0x00ba5e9du /* (u32 en, u32 phys_ch) -> 0xf42a7210 b0 */
#define R5_VPH_WR_CABC_SUB6_FN   0x00ba5eb3u /* (const u8 *p6, u32 phys_ch) -> 0xf42a7204/7210 */
#define R5_VPH_WR_YCC2RGB_FN     0x00ba5969u /* (const u16 *m9, u32 phys_ch) -> 0xf42a7190..71a0 */
#define R5_DSI_SEND_DCS_FN       0x007055e3u /* (void *dcs_msg_0x258) */
#define R5_VPH_P1_WIDTH_REG      0xf42a732cu /* 0x500 == EVF (L=2), else LCD (L=0) */

typedef void (*r5_vph_rgb_gain_fn)(uint32_t r, uint32_t g, uint32_t b, uint32_t phys_ch);
typedef void (*r5_vph_mtx2_fn)(const uint16_t *mtx9, uint32_t phys_ch);
typedef void (*r5_vph_gamma_fn)(const uint16_t *gam49x3, uint32_t phys_ch);
typedef void (*r5_vph_chroma4q_fn)(const uint8_t *c32, uint32_t phys_ch);
typedef void (*r5_vph_enh_en_fn)(uint32_t en, uint32_t phys_ch);
typedef void (*r5_vph_enh8_fn)(const uint8_t *p8, uint32_t phys_ch);
typedef void (*r5_vph_u32_fn)(uint32_t val, uint32_t phys_ch);
typedef void (*r5_vph_u8p_fn)(const uint8_t *ptr, uint32_t phys_ch);
typedef void (*r5_vph_u16p_fn)(const uint16_t *ptr, uint32_t phys_ch);
typedef uint32_t (*r5_dsi_send_dcs_fn)(void *dcs_msg);

static inline int32_t dcal_sext_s11(uint16_t raw) {
    return (int32_t)((uint32_t)raw << 21) >> 21;
}
static inline uint16_t dcal_clamp_s11(int32_t v) {
    v=__builtin_arm_ssat(v,11);
    return (uint16_t)(v & 0x7ff);
}
static inline uint32_t dcal_clamp_u8_gain(uint32_t v) {
    v = __builtin_arm_usat((int32_t)v, 8);
    return v ? v : 1u;
}
static inline uint16_t dcal_clamp_u11(uint32_t v) {
    return (uint16_t)__builtin_arm_usat((int32_t)v,11);
}
static inline uint16_t dcal_get16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* Consistent seqlock snapshot of d->flags plus optional payload bytes when (flags & copy_mask) != 0.
 * Returns active DCAL_F_* bitmask (0 on passthrough or contention after 3 attempts). */
__attribute__((noinline))
static uint32_t dcal_snapshot(const struct dcal_cp_lcd_state *d, uint32_t copy_mask,
                              void *dst, const void *src, uint32_t len, uint32_t *out_gen) {
    for (uint32_t attempt = 0u; attempt < 3u; ++attempt) {
        uint32_t sq1 = __atomic_load_n(&d->cfg_seq, __ATOMIC_ACQUIRE);
        if ((sq1 & 1u) != 0u) {
            continue;
        }
        uint32_t f = d->flags;
        if ((f & copy_mask) != 0u && len != 0u) {
            cp_copy8((uint8_t *)dst, (const uint8_t *)src, len);
        }
        uint32_t gen = (out_gen != 0) ? __atomic_load_n(&d->dsi_gen, __ATOMIC_RELAXED) : 0u;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&d->cfg_seq, __ATOMIC_RELAXED) == sq1) {
            if (out_gen != 0) {
                *out_gen = gen;
            }
            return f;
        }
    }
    return 0u;
}

static MLUT_NOINLINE void dcal_emit_gain(const struct dcal_cp_lcd_state *d, uint32_t r, uint32_t g, uint32_t b, uint32_t phys_ch) {
    uint16_t gain[3];
    uint32_t rgb[3] = { r, g, b };
    if (dcal_snapshot(d, DCAL_F_GAIN, gain, d->gain_q8, sizeof(gain), 0) & DCAL_F_GAIN) {
        for (unsigned i = 0u; i < 3u; ++i)
            rgb[i] = dcal_clamp_u8_gain((rgb[i] * gain[i] + 128u) >> 8);
    }
    ((r5_vph_rgb_gain_fn)(uintptr_t)R5_VPH_WR_RGB_GAIN_FN)(rgb[0], rgb[1], rgb[2], phys_ch);
}

static MLUT_NOINLINE void dcal_emit_mtx2(const struct dcal_cp_lcd_state *d, const uint16_t *stock_mtx, uint32_t phys_ch) {
    int16_t m[9];
    if ((dcal_snapshot(d, DCAL_F_MTX2, m, d->mtx2, sizeof(m), 0) & DCAL_F_MTX2) != 0u) {
        uint16_t out[9];
        /* Stock is column-major. Compute each dot product in place. */
        for (unsigned col=0; col<9; col+=3) {
            for (unsigned row=0; row<3; ++row) {
                int32_t sum=256;
                for (unsigned k=0; k<3; ++k)
                    sum+=m[row*3+k]*dcal_sext_s11(stock_mtx[col+k]);
                out[col+row]=dcal_clamp_s11(sum>>9);
            }
        }
        stock_mtx = out;
    }
    ((r5_vph_mtx2_fn)(uintptr_t)R5_VPH_WR_MTX2_FN)(stock_mtx, phys_ch);
}

static MLUT_NOINLINE void dcal_emit_gamma(const struct dcal_cp_lcd_state *d, const uint16_t *stock_gam, uint32_t phys_ch) {
    uint16_t out[3 * 49];
    uint32_t f = dcal_snapshot(d, DCAL_F_GAMMA_DIRECT | DCAL_F_GAMMA_SCALE, out, d->gamma, sizeof(out), 0);
    if ((f & (DCAL_F_GAMMA_DIRECT | DCAL_F_GAMMA_SCALE)) != 0u) {
        if ((f & DCAL_F_GAMMA_DIRECT) == 0u) {
            for (uint32_t i = 0u; i < 3u * 49u; ++i) {
                uint32_t gs = (uint32_t)(stock_gam[i] & 0x7ffu);
                out[i] = dcal_clamp_u11((gs * (uint32_t)out[i] + 512u) >> 10);
            }
        }
        stock_gam = out;
    }
    ((r5_vph_gamma_fn)(uintptr_t)R5_VPH_WR_GAMMA_FN)(stock_gam, phys_ch);
}

static MLUT_NOINLINE void dcal_stock_valid(uint32_t bit) {
    mlut_or_atomic(&g_wfm2_cp_state.dcal.stock_valid_mask, bit);
}

static MLUT_NOINLINE int dcal_lcd_target(uint32_t phys_ch, uint32_t disp) {
    if (phys_ch != 1u) return 0;
    __atomic_store_n(&g_wfm2_cp_state.dcal.evf_active, disp ? 1u : 0u, __ATOMIC_RELEASE);
    return disp == 0u;
}

void dcal_cp_on_rgb_gain(uint32_t r, uint32_t g, uint32_t b, uint32_t phys_ch, uint32_t disp) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    if (!dcal_lcd_target(phys_ch, disp)) {
        ((r5_vph_rgb_gain_fn)(uintptr_t)R5_VPH_WR_RGB_GAIN_FN)(r, g, b, phys_ch);
        return;
    }
    d->stock_gain[0] = (uint8_t)r;
    d->stock_gain[1] = (uint8_t)g;
    d->stock_gain[2] = (uint8_t)b;
    dcal_stock_valid(DCAL_SV_GAIN);
    dcal_emit_gain(d, r, g, b, phys_ch);
}

void dcal_cp_on_mtx2(const uint16_t *mtx9, uint32_t phys_ch, uint32_t disp) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    if (!dcal_lcd_target(phys_ch, disp) || mtx9 == 0) {
        ((r5_vph_mtx2_fn)(uintptr_t)R5_VPH_WR_MTX2_FN)(mtx9, phys_ch);
        return;
    }
    cp_copy8((uint8_t *)d->stock_mtx2, (const uint8_t *)mtx9, 18u);
    dcal_stock_valid(DCAL_SV_MTX2);
    dcal_emit_mtx2(d, mtx9, phys_ch);
}

static void dcal_maybe_emit_dsi(struct dcal_cp_lcd_state *d);

static const uint8_t k_chroma4q_unity[32] = {
    0x40u, 0x40u, 0x40u, 0x40u, 0x40u, 0x40u, 0x40u, 0x40u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x40u, 0x40u, 0x40u, 0x40u, 0x40u, 0x40u, 0x40u, 0x40u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
};
#define k_enh8_zeros (k_chroma4q_unity + 8u)
/* Sony 0x006605a2 / 0x00b8c1fc neutral VPH P1 CABC bypass parameters. */
static const uint8_t k_cabc_p4_bypass[4] = {0x00u, 0x00u, 0x10u, 0x20u};
/* Sony 0x00531232 standard BT.709 YCbCr->RGB 11-bit signed matrix (Q8=256). */
static const uint16_t k_ycc2rgb_bt709[9] = {
    0x0100u, 0x0100u, 0x0100u,
    0x0000u, 0x07d0u, 0x01dbu,
    0x0193u, 0x0788u, 0x0000u,
};

void dcal_cp_on_gamma(const uint16_t *gam49x3, uint32_t phys_ch, uint32_t disp) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    if (!dcal_lcd_target(phys_ch, disp) || gam49x3 == 0) {
        if (phys_ch == 1u && disp != 0u) mlut_inc(&d->dsi_gen);
        ((r5_vph_gamma_fn)(uintptr_t)R5_VPH_WR_GAMMA_FN)(gam49x3, phys_ch);
        return;
    }
    cp_copy8((uint8_t *)d->stock_gamma, (const uint8_t *)gam49x3, 294u);
    dcal_stock_valid(DCAL_SV_GAMMA);
    dcal_emit_gamma(d, gam49x3, phys_ch);
    dcal_maybe_emit_dsi(d);
}

/* Four one-byte LCD settings share the same capture, snapshot and
 * write protocol. Preserve the full native value on passthrough. */
struct dcal_scalar {
    r5_vph_u32_fn write;
    uint16_t stock, custom, valid, select, bypass, mask;
};

static MLUT_NOINLINE void dcal_emit_scalar(const struct dcal_scalar *reg, uint32_t stock) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    uint8_t val = 0;
    uint32_t f = dcal_snapshot(d, reg->select, &val, (uint8_t *)d + reg->custom, 1u, 0);
    reg->write((f & reg->select) ? val : (f & reg->bypass) ? 0u : stock, 1u);
}

static void dcal_reapply_scalar(const struct dcal_scalar *reg, uint32_t sv) {
    if (sv & reg->valid)
        dcal_emit_scalar(reg, ((uint8_t *)&g_wfm2_cp_state.dcal)[reg->stock]);
}

static MLUT_NOINLINE void dcal_scalar_set(uint32_t v, uint32_t phys_ch, uint32_t disp,
                                          const struct dcal_scalar *reg) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    if (!dcal_lcd_target(phys_ch, disp)) {
        reg->write(v, phys_ch);
        return;
    }
    ((uint8_t *)d)[reg->stock] = (uint8_t)(v & reg->mask);
    dcal_stock_valid(reg->valid);
    dcal_emit_scalar(reg, v);
}

#define DCAL_OFFSET(field) __builtin_offsetof(struct dcal_cp_lcd_state, field)
#define DCAL_SC_ENTRY(name, id, field, on, off, bits) \
    { (r5_vph_u32_fn)(uintptr_t)R5_VPH_WR_##id##_FN, DCAL_OFFSET(stock_##name), \
      DCAL_OFFSET(field), DCAL_SV_##id, on, off, bits }
static const struct dcal_scalar k_dcal_sc[4] = {
    DCAL_SC_ENTRY(enh_en, ENH_EN, enh_en, DCAL_F_ENH8_CUSTOM, DCAL_F_ENH8_BYPASS, 1),
    DCAL_SC_ENTRY(cabc_en, CABC_EN, vph_cabc_en, DCAL_F_VPH_CABC_CUSTOM, DCAL_F_VPH_CABC_BYPASS, 1),
    DCAL_SC_ENTRY(cabc_mode, CABC_MODE, vph_cabc_mode, DCAL_F_VPH_CABC_CUSTOM, DCAL_F_VPH_CABC_BYPASS, 7),
    DCAL_SC_ENTRY(cabc_sub_en, CABC_SUB_EN, vph_cabc_sub_en, DCAL_F_VPH_CABC_SUB, 0, 1),
};
#define DCAL_SCALAR(name, idx) \
    void dcal_cp_on_##name(uint32_t v, uint32_t phys_ch, uint32_t disp) { \
        dcal_scalar_set(v, phys_ch, disp, &k_dcal_sc[idx]); \
    }
DCAL_SCALAR(enh_en, 0)
DCAL_SCALAR(cabc_en, 1)
DCAL_SCALAR(cabc_mode, 2)
DCAL_SCALAR(cabc_sub_en, 3)
#undef DCAL_SC_ENTRY
#undef DCAL_SCALAR

/* All five array writers take (pointer, channel). Use an aligned buffer
 * for both the byte payloads and the 9 halfwords of the YCbCr matrix. */
struct dcal_array {
    void (*write)(const void *, uint32_t);
    const void *fallback;
    uint16_t stock, custom, valid, select, bypass, bytes;
};

static MLUT_NOINLINE void dcal_emit_array(const struct dcal_array *reg, const void *stock) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    uint16_t local[16];
    uint32_t f = dcal_snapshot(d, reg->select, local, (uint8_t *)d + reg->custom, reg->bytes, 0);
    reg->write((f & reg->select) ? local : (f & reg->bypass) ? reg->fallback : stock, 1u);
}

static void dcal_reapply_array(const struct dcal_array *reg, uint32_t sv) {
    if (sv & reg->valid)
        dcal_emit_array(reg, (uint8_t *)&g_wfm2_cp_state.dcal + reg->stock);
}

static MLUT_NOINLINE void dcal_array_set(const void *src, uint32_t phys_ch, uint32_t disp,
                                          const struct dcal_array *reg) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    if (!dcal_lcd_target(phys_ch, disp) || !src) {
        reg->write(src, phys_ch);
        return;
    }
    cp_copy8((uint8_t *)d + reg->stock, (const uint8_t *)src, reg->bytes);
    dcal_stock_valid(reg->valid);
    dcal_emit_array(reg,src);
}

#define DCAL_AR_ENTRY(name, id, sv, field, on, off, alt) \
    { (void (*)(const void *, uint32_t))(uintptr_t)R5_VPH_WR_##id##_FN, alt, \
      DCAL_OFFSET(stock_##name), DCAL_OFFSET(field), DCAL_SV_##sv, on, off, \
      sizeof(((struct dcal_cp_lcd_state *)0)->field) }
static const struct dcal_array k_dcal_ar[5] = {
    DCAL_AR_ENTRY(chroma4q, CHROMA4Q, CHROMA, chroma4q, DCAL_F_CHROMA4Q_CUSTOM, DCAL_F_CHROMA4Q_BYPASS, k_chroma4q_unity),
    DCAL_AR_ENTRY(enh8, ENH8, ENH8, enh8, DCAL_F_ENH8_CUSTOM, DCAL_F_ENH8_BYPASS, k_enh8_zeros),
    DCAL_AR_ENTRY(cabc_p4, CABC_P4, CABC_P4, vph_cabc_p4, DCAL_F_VPH_CABC_CUSTOM, DCAL_F_VPH_CABC_BYPASS, k_cabc_p4_bypass),
    DCAL_AR_ENTRY(cabc_sub6, CABC_SUB6, CABC_SUB6, vph_cabc_sub6, DCAL_F_VPH_CABC_SUB, 0, 0),
    DCAL_AR_ENTRY(ycc2rgb, YCC2RGB, YCC2RGB, ycc2rgb, DCAL_F_YCC2RGB_CUSTOM, DCAL_F_YCC2RGB_BT709, k_ycc2rgb_bt709),
};
#define DCAL_ARRAY(name, idx) \
    void dcal_cp_on_##name(const void *v, uint32_t phys_ch, uint32_t disp) { \
        dcal_array_set(v, phys_ch, disp, &k_dcal_ar[idx]); \
    }
DCAL_ARRAY(chroma4q, 0)
DCAL_ARRAY(enh8, 1)
DCAL_ARRAY(cabc_p4, 2)
DCAL_ARRAY(cabc_sub6, 3)
DCAL_ARRAY(ycc2rgb, 4)
#undef DCAL_AR_ENTRY
#undef DCAL_ARRAY
#undef DCAL_OFFSET

static void dcal_maybe_emit_dsi(struct dcal_cp_lcd_state *d) {
    if (__atomic_load_n(&d->dsi_applied_gen, __ATOMIC_ACQUIRE)
        == __atomic_load_n(&d->dsi_gen, __ATOMIC_ACQUIRE)) {
        return;
    }
    __atomic_store_n(&d->dsi_pending, 1u, __ATOMIC_SEQ_CST);
    if (__atomic_exchange_n(&d->dsi_busy, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }
    for (;;) {
        __atomic_store_n(&d->dsi_pending, 0u, __ATOMIC_SEQ_CST);
        uint32_t gen = 0u;
        uint8_t val = 0u;
        if ((dcal_snapshot(d, DCAL_F_DSI_WRCABC, &val, &d->dsi_wrcabc, 1u, &gen) & DCAL_F_DSI_WRCABC) != 0u
            && __atomic_load_n(&d->evf_active, __ATOMIC_ACQUIRE) == 0u
            && __atomic_load_n(&d->dsi_applied_gen, __ATOMIC_ACQUIRE) != gen) {
            uint32_t *pkt = g_wfm2_cp_state.dsi_pkt;
            cp_zero32(pkt, 0x258u / 4u);
            pkt[0] = 0x10u; /* CMD_DCS */
            pkt[1] = 0x3e8u;
            pkt[2] = 1u;
            pkt[3] = 0x00550015u | ((uint32_t)val << 24);
            /* Sentinel: 0x00227f14 skips writing pkt+0x254 on trylock contention; 0x007055e2 returns pkt+0x254 as rc. */
            pkt[0x254u / 4u] = 0xffffffffu;
            uint32_t rc = ((r5_dsi_send_dcs_fn)(uintptr_t)R5_DSI_SEND_DCS_FN)(pkt);
            if (rc == 0u && pkt[5] == 0u
                && __atomic_load_n(&d->dsi_gen, __ATOMIC_ACQUIRE) == gen) {
                __atomic_store_n(&d->dsi_applied_gen, gen, __ATOMIC_RELEASE);
            }
        }
        __atomic_store_n(&d->dsi_busy, 0u, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&d->dsi_pending, __ATOMIC_SEQ_CST) == 0u ||
            __atomic_exchange_n(&d->dsi_busy, 1u, __ATOMIC_ACQ_REL) != 0u) {
            break;
        }
    }
}

__attribute__((noinline))
static uint32_t dcal_lcd_is_live(const struct dcal_cp_lcd_state *d) {
    return (__atomic_load_n(&d->evf_active, __ATOMIC_ACQUIRE) == 0u
            && *(const volatile uint32_t *)(uintptr_t)R5_VPH_P1_WIDTH_REG != 0x00000500u) ? 1u : 0u;
}

static void dcal_apply_live_lcd(void) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    /* LCD-only: NEVER touch VPH P1 registers while EVF is active! */
    if (dcal_lcd_is_live(d) == 0u) {
        return;
    }
    uint32_t sv = __atomic_load_n(&d->stock_valid_mask, __ATOMIC_ACQUIRE);
    if ((sv & DCAL_SV_GAIN) != 0u) {
        dcal_emit_gain(d, d->stock_gain[0], d->stock_gain[1], d->stock_gain[2], 1u);
    }
    if ((sv & DCAL_SV_MTX2) != 0u) {
        dcal_emit_mtx2(d, d->stock_mtx2, 1u);
    }
    if ((sv & DCAL_SV_GAMMA) != 0u) {
        dcal_emit_gamma(d, d->stock_gamma, 1u);
    }
    for (unsigned i = 0u; i < 4u; ++i) dcal_reapply_scalar(&k_dcal_sc[i], sv);
    for (unsigned i = 0u; i < 5u; ++i) dcal_reapply_array(&k_dcal_ar[i], sv);
    __asm__ volatile ("dsb sy" ::: "memory");
    if ((sv & DCAL_SV_GAMMA) != 0u && dcal_lcd_is_live(d) != 0u) {
        dcal_maybe_emit_dsi(d);
    }
}

/* ================= 4.86 Post-5x9x9 Hardware VFX MLUT 3D-LUT Engine ================= */
#define MLUT_CP_ACT_TSK_VA       0x005c57e0u /* ARM: int32_t act_tsk(int32_t tskid) */
#define MLUT_CP_CLR_INT_VA       0x005e6100u /* ARM: int32_t clr_int(int32_t intno) */
#define MLUT_CP_ENA_INT_VA       0x005bb98cu /* ARM: int32_t ena_int(uint32_t intno) */
#define MLUT_CP_DLY_TSK_VA       0x005caafcu /* ARM: int32_t dly_tsk(uint32_t ms) */
#define MLUT_CP_SNS_DPN_VA       0x005c90bcu /* ARM: non-task, IRQ mask or dispatch disabled */
#define MLUT_CP_MALLOC_VA        0x005ef69cu /* ARM: void *malloc(uint32_t sz) */
#define MLUT_CP_DMAC_OPEN_VA     0x00bb595bu /* Thumb: int32_t dmac_open(uint32_t ch) */
#define MLUT_CP_VFX_HANDLE_CH_VA 0x00525071u /* Thumb: int32_t ddl_VfxHandleToCh(int32_t, u32, u32*) */

#define MLUT_TASK_ID             171
#define MLUT_DMAC_CH             5u
#define MLUT_DMAC_IRQ            0x17fu
#define MLUT_UIPC_QID            0x02ae085au
#define MLUT_TASK_CMD_LOAD       0x4d4c5431u

#define MLUT_VFX_BASE_TBL        ((const uint32_t *)0x00e62be4u)
#define MLUT_VFX_SH1100_TBL      ((volatile uint32_t *)0x0193e6d0u)
#define MLUT_VFX_SH_DUMMY        ((volatile uint32_t *)0x0193e6bcu)
#define MLUT_DUMMY_RB            ((volatile uint32_t *)0x019366b4u)

#define MLUT_ROM_TOP_VA          0x0113b3c4u /* 1 word: 0x00000004 (SEL_E_NORM_WS_CUBE_CDL) */
#define MLUT_ROM_YC2RGB_709F_VA  0x0111a43cu /* 15 words @ +0x080 */
#define MLUT_ROM_L3D_17_VA       0x0113e980u /* 31 words @ +0x400 */
#define MLUT_ROM_RGB2YC_709F_VA  0x0111a3e0u /* 23 words @ +0x480 (MLUT_RGB2YC_REG_FILTERON_BT709F) */

static inline void mlut_dsb(void) {
    __asm__ volatile ("dsb sy" ::: "memory");
}

static inline volatile uint32_t *mlut_reg(uint32_t ch, uint32_t off) {
    return (volatile uint32_t *)(uintptr_t)(0xf4009000u + (ch << 20) + off);
}

static MLUT_NOINLINE void mlut_wr(uint32_t ch, uint32_t off, uint32_t val) {
    volatile uint32_t *p = mlut_reg(ch, off);
    *p = val;
    *MLUT_DUMMY_RB = *p;
    mlut_dsb();
}

static MLUT_NOINLINE void mlut_or(uint32_t ch, uint32_t off, uint32_t mask) {
    volatile uint32_t *p = mlut_reg(ch, off);
    *p = *p | mask;
    *MLUT_DUMMY_RB = *p;
    mlut_dsb();
}

static MLUT_NOINLINE void mlut_wr_block(uint32_t ch, uint32_t off, uint32_t rom_va, uint32_t nwords) {
    const volatile uint32_t *src = (const volatile uint32_t *)(uintptr_t)rom_va;
    for (uint32_t i = 0u; i < nwords; ++i) {
        mlut_wr(ch, off + (i << 2), src[i]);
    }
}

static const uint8_t k_clkrst_offs[4] = { 0x04u, 0x0cu, 0x08u, 0x00u };

static void mlut_clkrst_init(uint32_t ch) {
    for (uint32_t i = 0u; i < 4u; ++i) {
        volatile uint32_t *p = mlut_reg(ch, k_clkrst_offs[i]);
        *p = *p | 1u;
        *p = *p | 0x10000u;
        *MLUT_DUMMY_RB = (*p >> 16) & 1u;
        mlut_dsb();
    }
}

static MLUT_NOINLINE void mlut_clkrst_start(uint32_t ch) {
    for (uint32_t i = 0u; i < 4u; ++i) mlut_or(ch, k_clkrst_offs[i], 1u);
}

static MLUT_NOINLINE uint32_t mlut_ch_to_range(uint32_t ch, uint32_t *lo, uint32_t *hi) {
    static const uint8_t k_rng[7] = { 0x00u, 0x11u, 0x22u, 0x33u, 0x30u, 0x10u, 0x32u };
    if (ch > 6u) return 1u;
    uint32_t v = k_rng[ch];
    *lo = v & 3u; *hi = v >> 4;
    return 0u;
}

static MLUT_NOINLINE void mlut_vfx_set_sh1100_bit(uint32_t ch, uint32_t bit, uint32_t val) {
    uint32_t mask = 1u << bit;
    uint32_t cur = MLUT_VFX_SH1100_TBL[ch];
    uint32_t next = (val != 0u) ? (cur | mask) : (cur & ~mask);
    volatile uint32_t *reg = (volatile uint32_t *)(uintptr_t)(MLUT_VFX_BASE_TBL[ch] + 0x1100u);
    *reg = next;
    MLUT_VFX_SH1100_TBL[ch] = next;
    *MLUT_VFX_SH_DUMMY = *reg;
    mlut_dsb();
}

static MLUT_NOINLINE uint32_t mlut_is_10fc_bypassed(uint32_t ch) {
    uint32_t mux = *(const volatile uint32_t *)(uintptr_t)(MLUT_VFX_BASE_TBL[ch] + 0x10fcu);
    return ((mux & 0x3u) != 0u && (mux & 0x10u) != 0u
            && (mux & 0x100u) != 0u && (mux & 0x1000u) != 0u) ? 1u : 0u;
}

static MLUT_NOINLINE uint32_t mlut_resolve_handle(const uint32_t *handle_ptr, uint32_t *ch_out) {
    if (!handle_ptr) return 1u;
    typedef int32_t (*fn_vfx_ch_t)(int32_t, uint32_t, uint32_t *);
    fn_vfx_ch_t fn = (fn_vfx_ch_t)(uintptr_t)MLUT_CP_VFX_HANDLE_CH_VA;
    uint32_t h = *handle_ptr;
    return (!fn(0, h, ch_out) || !fn(1, h, ch_out)) ? 0u : 1u;
}

static void mlut_dcache_clean(const void *buf, uint32_t len) {
    uintptr_t a = ((uintptr_t)buf) & ~(uintptr_t)31u;
    uintptr_t end = (uintptr_t)buf + len;
    while (a < end) {
        __asm__ volatile ("mcr p15, 0, %0, c7, c10, 1" :: "r"(a) : "memory");
        a += 32u;
    }
    mlut_dsb();
}

static uint32_t mlut_crc32(const uint8_t *p, uint32_t n) {
    uint32_t crc = 0xffffffffu;
    for (uint32_t i = 0u; i < n; ++i) {
        crc ^= (uint32_t)p[i];
        for (uint32_t b = 0u; b < 8u; ++b) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xedb88320u & mask);
        }
    }
    return ~crc;
}

static uint8_t *mlut_alloc_table(uint8_t **buf_ptr) {
    if (!*buf_ptr) {
        typedef void *(*alloc_t)(uint32_t);
        uint8_t *raw=((alloc_t)(uintptr_t)MLUT_CP_MALLOC_VA)(MLUT_SRAM_BYTES+64u);
        if (!raw) return 0;
        *buf_ptr=(uint8_t *)(((uintptr_t)raw+31u)&~(uintptr_t)31u);
    }
    return *buf_ptr;
}

static void mlut_invalidate_hw_and_cache(struct mlut_cp_state *m) {
    for (uint32_t i = 0u; i < 4u; ++i) {
        __atomic_store_n(&m->ch_loaded_gen[i], 0u, __ATOMIC_RELEASE);
        m->ch_loaded_profile[i] = MLUT_PROF_NONE;
    }
}

#define MGET(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define MSET(p,v) __atomic_store_n((p),(v),__ATOMIC_RELEASE)
/* Share acquire loads to fit the 16 KiB CP code region. */
static MLUT_NOINLINE uint32_t mlut_read_cap_users(void) { return MGET(&g_wfm2_cp_state.mlut.cap_users); }
static MLUT_NOINLINE uint32_t mlut_read_lv_epoch(void) { return MGET(&g_wfm2_cp_state.mlut.lv_epoch); }
static MLUT_NOINLINE uint32_t mlut_read_lv_stale(void) { return MGET(&g_wfm2_cp_state.mlut.lv_stale); }
static uint32_t mlut_read_lut_gen(void) { return MGET(&g_wfm2_cp_state.mlut.lut_gen); }
static MLUT_NOINLINE void mlut_delay(void) {
    (void)((int32_t (*)(uint32_t))(uintptr_t)MLUT_CP_DLY_TSK_VA)(1u);
}
static MLUT_NOINLINE int32_t mlut_sns_dpn(void) {
    return ((int32_t (*)(void))MLUT_CP_SNS_DPN_VA)();
}
static MLUT_NOINLINE uint32_t mlut_claim(struct mlut_cp_state *m, uint32_t ticks) {
    for (;;) {
        if (mlut_swap(&m->transaction_busy,0,1)) return 1;
        if (!ticks--) return 0;
        mlut_delay();
    }
}
static uint32_t mlut_post(struct mlut_cp_state *m, uint32_t ch, uint32_t gen, uint32_t ticket) {
    uint32_t *msg=notify_alloc(0x38u,MLUT_UIPC_QID,MLUT_UIPC_QID,0);
    if (!msg) return 0;
    msg[0]=MLUT_TASK_CMD_LOAD;
    msg[1]=ticket;
    msg[2]=ch;
    msg[3]=MLUT_PROF_PURE_FILTER;
    msg[4]=MLUT_UIPC_QID;
    msg[5]=(uint32_t)(uintptr_t)m->sram_buf;
    msg[6]=MLUT_SRAM_WORDS;
    msg[7]=gen;
    cp_zero32(msg + 8u, 6u);
    return notify_send(msg,MLUT_UIPC_QID,0u);
}

void mlut_cp_boot_init(void) {
    typedef int32_t (*fn_u32_t)(uint32_t);
    (void)((fn_u32_t)(uintptr_t)MLUT_CP_ACT_TSK_VA)(MLUT_TASK_ID);
    (void)((fn_u32_t)(uintptr_t)MLUT_CP_CLR_INT_VA)(MLUT_DMAC_IRQ);
    (void)((fn_u32_t)(uintptr_t)MLUT_CP_ENA_INT_VA)(MLUT_DMAC_IRQ);
    (void)((fn_u32_t)(uintptr_t)MLUT_CP_DMAC_OPEN_VA)(MLUT_DMAC_CH);
    __atomic_store_n(&g_wfm2_cp_state.mlut.diag_boot_ran, 1u, __ATOMIC_RELEASE);
}

static MLUT_NOINLINE void mlut_cp_task_pre(uint32_t *msg) {
    static const uint8_t k_zero_regs16[19] = {
        0x10u, 0x11u, 0x14u, 0x15u, 0x18u, 0x19u,
        0x20u, 0x24u, 0x28u, 0x2cu,
        0x30u, 0x34u, 0x38u, 0x39u, 0x3bu,
        0x40u, 0x41u,
        0x50u, 0x54u,
    };
    uint32_t ch = msg[2];
    if (((MLUT_VFX_SH1100_TBL[ch] >> 21) & 1u) == 0u) {
        mlut_vfx_set_sh1100_bit(ch, 21u, 1u);
        mlut_clkrst_init(ch);
    } else if (mlut_is_10fc_bypassed(ch) != 0u) {
        mlut_or(ch, 0x08u, 1u);
        mlut_clkrst_start(ch);
    }
    mlut_vfx_set_sh1100_bit(ch, 28u, 0u);
    for (uint32_t i = 0u; i < 19u; ++i) {
        mlut_wr(ch, (uint32_t)k_zero_regs16[i] << 4, 0u);
    }
    mlut_wr(ch, 0x414u, 0u);
    mlut_wr_block(ch, 0x010u, MLUT_ROM_TOP_VA, 1u);
    mlut_wr_block(ch, 0x080u, MLUT_ROM_YC2RGB_709F_VA, 15u);
    mlut_wr_block(ch, 0x480u, MLUT_ROM_RGB2YC_709F_VA, 23u);
    mlut_wr(ch, 0x4d0u, 0x03ff0000u);
}

/* One queue item, one Task 171 transaction. A cancelled ticket can never
 * touch MMIO. A running transfer owns the source until the stock wait returns. */
void mlut_cp_task_load(uint32_t *msg) {
    struct mlut_cp_state *m=&g_wfm2_cp_state.mlut;
    uint32_t ticket=msg[1], ch=msg[2], prof=msg[3], gen=msg[7];
    if (!ticket || (ticket&1) || ch>=4 || prof!=MLUT_PROF_PURE_FILTER || !gen ||
        !mlut_swap(&m->dma_inflight,ticket,ticket|1u)) return;
    MSET(&m->ch_loaded_gen[ch],0u);
    m->ch_loaded_profile[ch]=0;
    mlut_cp_task_pre(msg);
    msg[0]=1;
    msg[1]=msg[3]=msg[7]=0; /* Original operation 1, no callback */
    int rc=((int (*)(uint32_t *))0x0050cfc5u)(msg);
    if (rc==0 && (MLUT_VFX_SH1100_TBL[ch]&(1u<<21)) && !MGET(&m->fault)) {
        mlut_wr_block(ch,0x400u,MLUT_ROM_L3D_17_VA,31);
        mlut_wr(ch,0x410u,3);
        mlut_wr(ch,0x414u,0x00010101u);
        mlut_wr(ch,0x400u,1);
        mlut_vfx_set_sh1100_bit(ch,28,1);
        m->ch_loaded_profile[ch]=(uint8_t)prof;
        MSET(&m->ch_loaded_gen[ch],gen);
    } else {
        MSET(&m->fault,1u); /* Do not recycle an unconfirmed DMA source. */
    }
    MSET(&m->dma_inflight,0u);
}

static void mlut_send_stat_reply(const struct mlut_cp_state *m) {
    _Static_assert(MLUT_STAT_REPLY_LEN==64u,"MLUT STAT wire layout");
    uint32_t *q=notify_alloc(MLUT_STAT_REPLY_LEN,WFM2_IPC_AP_SRC,WFM2_IPC_CP_QUEUE,0);
    if (!q) return;
    cp_zero32(q, MLUT_STAT_REPLY_LEN / 4u);
    uint32_t flags=m->diag_boot_ran | (m->enabled<<1) | (m->lut_ready<<2)
        | (!!m->dma_inflight<<3) | (!!MGET(&g_wfm2_cp_state.dcal.flags)<<4)
        | (m->fault<<5) | ((MGET(&m->monitor_only)&1u)<<6) | (!!m->cap_busy_errors<<7);
#define STAT_READ(f) __atomic_load_n(&m->f,__ATOMIC_RELAXED)
    q[0]=MLUT_IPC_TAG | (MLUT_IPC_VER<<8) | (MLUT_OP_STAT_REPLY<<16) | (flags<<24);
    q[1]=MLUT_FILE_MAGIC;
    q[2]=STAT_READ(lv_attempt);
    q[4]=STAT_READ(diag_apply_cnt);
    q[7]=STAT_READ(lv_applied);
    q[8]=m->commit_seq;
    q[9]=m->cap_bypass & 65535u;
    q[15]=STAT_READ(lv_status);
#undef STAT_READ
    notify_send(q,WFM2_IPC_AP_SRC,MLUT_STAT_REPLY_LEN);
}

static MLUT_NOINLINE uint32_t ipc_valid(const uint8_t *p, uint32_t n, uint8_t ver) {
    return p[1]==ver && lwb_get32(p+12u)==lwb_fnv(p,n,1u);
}
static MLUT_NOINLINE uint32_t mlut_cp_on_ipc(const uint8_t *p, uint32_t n) {
    struct mlut_cp_state *m = &g_wfm2_cp_state.mlut;
    uint8_t op = p[2];
    if (op == MLUT_OP_QUERY_STAT && n == MLUT_QUERY_STAT_LEN) {
        mlut_send_stat_reply(m);
        return 1u;
    }
    else if (op == MLUT_OP_CHUNK) {
        if (n < MLUT_CHUNK_HDR_LEN) {
            return 1u;
        }
        uint32_t seq = lwb_get32(p + 8u);
        uint32_t off = lwb_get32(p + 16u);
        uint32_t clen = lwb_get32(p + 20u);
        if ((clen - 1u) >= MLUT_CHUNK_MAX_DATA || ((off | clen) & 3u) != 0u
            || off > MLUT_SRAM_BYTES || clen > MLUT_SRAM_BYTES - off
            || n != MLUT_CHUNK_HDR_LEN + clen) {
            return 1u;
        }
        /* Never overwrite a committed DMA source, even on an interrupted retry. */
        if (!off && seq) mlut_inc(&m->lv_epoch);
        if (!seq || !mlut_claim(m,40)) return 1u;
        if (!MGET(&m->fault) && !MGET(&m->dma_inflight)) {
            if (!off) {
                m->upload_seq=seq;
                m->upload_bytes=0;
            }
            if (m->upload_seq==seq && m->upload_bytes==off) {
                uint8_t *dst=mlut_alloc_table(&m->upload_buf);
                if (dst) {
                    cp_copy8(dst + off, p + MLUT_CHUNK_HDR_LEN, clen);
                    m->upload_bytes+=clen;
                }
            }
        }
        MSET(&m->transaction_busy,0u);
        return 1u;
    }
    else if (op==MLUT_OP_SET_MODE && n==MLUT_SET_MODE_LEN) {
        uint32_t seq=lwb_get32(p+8), crc=lwb_get32(p+16);
        if (!seq) return 1u;
        mlut_inc(&m->lv_epoch);
        if (!mlut_claim(m,65)) return 1u;
        uint32_t on=p[3]==MLUT_MODE_USER;
        uint32_t valid=!MGET(&m->dma_inflight) && (p[3]==MLUT_MODE_OFF ||
            (on && !MGET(&m->fault) && m->upload_buf && seq==m->upload_seq &&
             m->upload_bytes==MLUT_SRAM_BYTES && lwb_get32(p+20)==m->upload_bytes &&
             mlut_crc32(m->upload_buf,MLUT_SRAM_BYTES)==crc));
        if (valid) {
            mlut_invalidate_hw_and_cache(m);
            m->lv_retry = 0;
            if (on) {
                uint8_t *buf=m->sram_buf;
                m->sram_buf=m->upload_buf;
                m->upload_buf=buf;
                mlut_dcache_clean(m->sram_buf,MLUT_SRAM_BYTES);
                if (!++m->lut_gen) m->lut_gen=1;
            }
            m->upload_seq=m->upload_bytes=0;
            m->commit_seq=seq;
            uint32_t mon = (on && (lwb_get32(p + 24u) & MLUT_FLAG_MONITOR_ONLY) != 0u) ? 1u : 0u;
            MSET(&m->monitor_only, mon);
            MSET(&m->mode,on);
            MSET(&m->lut_ready,on);
            MSET(&m->enabled,on);
        }
        MSET(&m->transaction_busy,0u);
        if (valid) mlut_send_stat_reply(m);
    }
    else if (op==MLUT_OP_SET_POLICY && n==MLUT_SET_MODE_LEN) {
        uint32_t seq=lwb_get32(p+8);
        if (!seq || p[3]>1u) return 1u;
        if (!mlut_claim(m,40)) return 1u;
        uint32_t mon = (MGET(&m->enabled) && p[3]!=0u) ? 1u : 0u;
        MSET(&m->monitor_only, mon);
        m->commit_seq=seq;
        MSET(&m->transaction_busy,0u);
        mlut_send_stat_reply(m);
    }
    return 1u;
}

static MLUT_NOINLINE uint32_t mlut_ch_needs_load(const struct mlut_cp_state *m, uint32_t ch, uint32_t gen) {
    uint32_t sh = MLUT_VFX_SH1100_TBL[ch];
    if (__atomic_load_n(&m->ch_loaded_gen[ch], __ATOMIC_ACQUIRE) != gen
        || m->ch_loaded_profile[ch] != (uint8_t)MLUT_PROF_PURE_FILTER
        || ((sh >> 21) & 1u) == 0u || ((sh >> 28) & 1u) == 0u) {
        return 1u;
    }
    return 0u;
}

/* Caller holds the exclusive transaction. Even tickets are cancellable
 * until Task 171 claims them. Never cancel a DMA that has already started. */
static MLUT_NOINLINE uint32_t mlut_load(struct mlut_cp_state *m,uint32_t ch,uint32_t gen,
                          unsigned queue_ticks) {
    if (MGET(&m->fault) || MGET(&m->dma_inflight)) return 0;
    if (!mlut_ch_needs_load(m,ch,gen)) return 1;
    m->ticket+=2;
    if (!m->ticket) m->ticket=2;
    uint32_t t=m->ticket;
    MSET(&m->dma_inflight,t);
    if (!mlut_post(m,ch,gen,t)) {
        MSET(&m->dma_inflight,0u);
        return 0;
    }
    for(unsigned i=0;MGET(&m->dma_inflight);i++) {
        if (i==queue_ticks && mlut_swap(&m->dma_inflight,t,0u)) return 0;
        if (i>=1100) { MSET(&m->fault,1u);return 0; }
        mlut_delay();
    }
    return !MGET(&m->fault) && !mlut_ch_needs_load(m,ch,gen);
}

/* Movie and playback may reuse SRAM without a visible 0x1100 reset.
 * VDF can report a transition even if there is no VFX Start in that mode.
 * Only invalidate the actual cache under the transaction lock. */
static MLUT_NOINLINE void mlut_mark_stale(struct mlut_cp_state *m) {
    if (!mlut_read_lv_stale() && mlut_swap(&m->lv_stale,0u,1u)) {
        mlut_inc(&m->lv_epoch);
    }
}
static MLUT_NOINLINE void mlut_refresh_cache(struct mlut_cp_state *m) {
    if (mlut_swap(&m->lv_stale,1u,0u)) {
        mlut_invalidate_hw_and_cache(m);
        m->lv_retry=0;
    }
}
static uint32_t mlut_cap_enter(struct mlut_cp_state *m) {
    for (unsigned i=0; !mlut_swap(&m->start_busy,0,1); ++i) {
        if (i==60 || mlut_sns_dpn()) {
            mlut_inc(&m->cap_busy_errors);
            return 0;
        }
        mlut_delay();
    }
    if (!MGET(&m->dma_inflight)) return 1;
    MSET(&m->start_busy,0u);
    mlut_inc(&m->cap_busy_errors);
    return 0;
}

typedef int32_t (*cap_open_fn)(uint32_t,uint32_t,uint32_t *,uint32_t,uint32_t *);
typedef int32_t (*cap_close_fn)(uint32_t *);
static void cap_release(struct mlut_cp_state *m) {
    uint32_t n;
    do { n=mlut_read_cap_users(); } while(n && !mlut_swap(&m->cap_users,n,n-1));
}
static MLUT_NOINLINE int32_t cap_open(cap_open_fn fn,uint32_t a,uint32_t b,uint32_t *h,uint32_t c,uint32_t *d) {
    struct mlut_cp_state *m=&g_wfm2_cp_state.mlut;
    mlut_inc(&m->cap_users);
    if (!mlut_cap_enter(m)) { cap_release(m); return 3; }
    int32_t rc=fn(a,b,h,c,d);
    if (rc) cap_release(m);
    MSET(&m->start_busy,0u);
    return rc;
}
static MLUT_NOINLINE int32_t cap_close(cap_close_fn fn,uint32_t *h) {
    struct mlut_cp_state *m=&g_wfm2_cp_state.mlut;
    uint32_t raw,lo,hi;
    if (!mlut_cap_enter(m)) return 3;
    if (!mlut_resolve_handle(h,&raw) && !mlut_ch_to_range(raw,&lo,&hi)) {
        for (unsigned i=lo;i<=hi;i++) MSET(&m->ch_loaded_gen[i],0u);
    }
    int32_t rc=fn(h);
    if (!rc) cap_release(m);
    MSET(&m->start_busy,0u);
    return rc;
}
#define CAP_OPEN(name,addr) int32_t name(uint32_t a,uint32_t b,uint32_t *h,uint32_t c,uint32_t *d) { \
    return cap_open((cap_open_fn)(addr),a,b,h,c,d); }
CAP_OPEN(mlut_open_a,0x00524945u)
CAP_OPEN(mlut_open_b,0x00b72f13u)
int32_t mlut_close_a(uint32_t *h) {return cap_close((cap_close_fn)0x00b72731u,h);}
int32_t mlut_close_b(uint32_t *h) {return cap_close((cap_close_fn)0x00b73123u,h);}

/* The stock Start configures all channels synchronously. Freeze once for
 * that call, including its last port. Never publish a partially ready mask. */
int32_t mlut_capture_start(uint32_t a,uint32_t b,uint32_t c,uint32_t d,uint32_t e,const uint32_t *handle) {
    typedef int32_t (*start_fn)(uint32_t,uint32_t,uint32_t,uint32_t,uint32_t,const uint32_t *);
    struct mlut_cp_state *m=&g_wfm2_cp_state.mlut;
    uint32_t raw,lo,hi,bits=0;
    if (!mlut_cap_enter(m)) return 3;
    if (!MGET(&m->enabled) && !MGET(&m->transaction_busy) && !MGET(&m->dma_inflight)) {
        int32_t rc=((start_fn)0x005252b1u)(a,b,c,d,e,handle);
        MSET(&m->start_busy,0u);
        return rc;
    }
    /* Never borrow another Start's route on timeout. A stalled owner must
     * finish before a later call can change shared VFX state. */
    if (!mlut_claim(m,60)) {
        MSET(&m->start_busy,0u);
        mlut_inc(&m->cap_busy_errors);
        return 3;
    }
    mlut_refresh_cache(m);
    if (MGET(&m->enabled) && MGET(&m->lut_ready) && m->lut_gen &&
        !mlut_resolve_handle(handle,&raw) && !mlut_ch_to_range(raw,&lo,&hi)) {
        uint32_t gen=m->lut_gen;
        for(uint32_t ch=lo;ch<=hi;ch++) {
            if (!mlut_load(m,ch,gen,25)) {bits=0;break;}
            bits|=1u<<ch;
        }
    }
    if (!bits && MGET(&m->enabled) && !MGET(&m->dma_inflight)) m->cap_bypass++;
    if (MGET(&m->dma_inflight)) mlut_inc(&m->cap_busy_errors);
    MSET(&m->cap_ch_mask,bits);
    int32_t rc=MGET(&m->dma_inflight) ? 3 :
        ((start_fn)0x005252b1u)(a,b,c,d,e,handle);
    MSET(&m->cap_ch_mask,0u);
    MSET(&m->transaction_busy,0u);
    MSET(&m->start_busy,0u);
    return rc;
}

/* 0x4c8b34 builds one pointer per allocated stripe, including secondary
 * scaler links that have no memory address. Do not treat a VDF Pin as an
 * input surface. Leave every address, DCE setting and completion untouched.
 * 0x5252b0 configures the whole group before kicking the first stripe. */
typedef int32_t (*lv_start_fn)(uint32_t, const uint32_t *, const uint32_t *,
                               const uint32_t *, const uint32_t *, const uint32_t *);
#define MLUT_EXEC (*(const volatile uint32_t *)CP_GFW_EXEC_MODE_VA)
static MLUT_NOINLINE uint32_t mlut_live_changed(uint32_t exec, uint32_t epoch, uint32_t users) {
    return MLUT_EXEC != exec || epoch != mlut_read_lv_epoch() || users != mlut_read_cap_users();
}

static MLUT_NOINLINE uint32_t mlut_live_ports(const uint32_t *params) {
    if (!params) return 0;
    const uint32_t *frame = params + 2;
    if (frame[0] != 0x10000u || frame[0x48/4] != 1u ||
        !frame[0x20/4] || !frame[0x24/4] ||
        frame[0x30/4] > frame[0x20/4]) return 0;
    uint32_t ports = 0;
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t type = frame[(0x150 + i*0x70)/4];
        if (type && type != 0x10000u) return 0;
        if (type) ports |= 1u << i;
    }
    return ports;
}

static MLUT_NOINLINE uint32_t mlut_route_mask(const struct mlut_cp_state *m) {
    return MGET(&m->cap_ch_mask) | MGET(&m->lv_mask);
}

/* Third StartMulti caller, 0x6c49e6, and non-still-EE fallback.
 * Wait briefly for any trailing photo render to drain instead of returning
 * VFX_ERR=3 to native video pipelines. */
int32_t mlut_stock_start(uint32_t header, const uint32_t *p0, const uint32_t *p1,
                         const uint32_t *p2, const uint32_t *p3, const uint32_t *handle) {
    struct mlut_cp_state *m = &g_wfm2_cp_state.mlut;
    lv_start_fn start = (lv_start_fn)0x005252b1u;
    if (MGET(&m->enabled)) mlut_mark_stale(m);
    uint32_t got = 0u;
    for (unsigned i = 0u; ; ++i) {
        if (mlut_swap(&m->start_busy, 0u, 1u)) { got = 1u; break; }
        if (!MGET(&m->enabled) && !MGET(&m->transaction_busy) &&
            !MGET(&m->dma_inflight) && !mlut_route_mask(m))
            return start(header, p0, p1, p2, p3, handle);
        if (i >= 20u || mlut_sns_dpn()) break;
        mlut_delay();
    }
    if (got) {
        for (unsigned i = 0u; MGET(&m->dma_inflight) && i < 20u; ++i) {
            if (mlut_sns_dpn()) break;
            mlut_delay();
        }
    }
    int32_t rc = (MGET(&m->dma_inflight) || (!got && mlut_route_mask(m))) ? 3 :
        start(header, p0, p1, p2, p3, handle);
    if (got) MSET(&m->start_busy, 0u);
    return rc;
}

int32_t mlut_live_start(uint32_t header, const uint32_t *p0, const uint32_t *p1,
                        const uint32_t *p2, const uint32_t *p3, const uint32_t *handle) {
    struct mlut_cp_state *m = &g_wfm2_cp_state.mlut;
    lv_start_fn start = (lv_start_fn)0x005252b1u;
    uint32_t exec = MLUT_EXEC;
    if (!MGET(&m->enabled) || !mlut_is_movie_exec(exec))
        return mlut_stock_start(header, p0, p1, p2, p3, handle);
    mlut_inc(&m->lv_attempt);
    /* The original scratch and per-channel route must never be shared with
     * another Start. A simultaneous IPC upload can still pass stock frames. */
    if (!mlut_swap(&m->start_busy, 0, 1)) {
        MSET(&m->lv_status, 1u);
        return 3;
    }
    if (!mlut_claim(m, 0)) {
        MSET(&m->lv_status, 1u);
        int32_t rc = (mlut_route_mask(m) || MGET(&m->dma_inflight)) ? 3 :
            start(header, p0, p1, p2, p3, handle);
        MSET(&m->start_busy, 0u);
        return rc;
    }
    uint32_t reason = 1, bits = 0, ports = 0, apply_ports = 0, raw, lo = 0, hi = 0;
    const uint32_t *params[4] = {p0, p1, p2, p3};
    mlut_refresh_cache(m);
    uint32_t epoch = mlut_read_lv_epoch(), users = mlut_read_cap_users();
    uint32_t gen = mlut_read_lut_gen();
    if (!gen || !MGET(&m->enabled) || !MGET(&m->lut_ready) ||
        MGET(&m->fault) || MGET(&m->dma_inflight)) goto submit;
    reason = 2;
    if (!handle || ((int32_t (*)(int32_t,uint32_t,uint32_t *))MLUT_CP_VFX_HANDLE_CH_VA)
        (0, *handle, &raw) || mlut_ch_to_range(raw, &lo, &hi)) goto submit;
    reason = 3;
    for (unsigned ch = lo; ch <= hi; ++ch) {
        uint32_t set = mlut_live_ports(params[ch]);
        if (!set || (ports && set != ports)) goto submit;
        ports = set;
    }
    apply_ports = mlut_target_ports(exec, ports, MGET(&m->monitor_only));
    if (!apply_ports) {
        reason = 9u;
        goto submit;
    }
    for (unsigned ch = lo; ch <= hi; ++ch) {
        reason = 4;
        if (mlut_live_changed(exec, epoch, users)) goto submit;
        if (mlut_ch_needs_load(m, ch, gen)) {
            reason = 5;
            if (mlut_sns_dpn()) goto submit;
            reason = 6;
            /* Cancel only an unclaimed ticket. Back off for seven cold
             * requests if the queue is stalled, never wait on a warm frame. */
            if (m->lv_retry) { --m->lv_retry; goto submit; }
            if (!mlut_load(m, ch, gen, 4)) {
                m->lv_retry = 7;
                goto submit;
            }
        }
    }
    reason = 4;
    if (mlut_live_changed(exec, epoch, users) || MGET(&m->fault) || mlut_read_lv_stale()) goto submit;
    for (unsigned ch = lo; ch <= hi; ++ch)
        if (mlut_ch_needs_load(m, ch, gen)) goto submit;
    bits = ((2u << hi) - (1u << lo));
    reason = 0;
submit:
    MSET(&m->lv_ports, ports);
    MSET(&m->lv_apply_ports, apply_ports);
    MSET(&m->lv_seen, 0u);
    MSET(&m->lv_mask, bits);
    int32_t rc = MGET(&m->dma_inflight) ? 3 : start(header, p0, p1, p2, p3, handle);
    MSET(&m->lv_mask, 0u);
    if (rc) reason = 7;
    if (bits && !rc) {
        if (MGET(&m->lv_seen) == bits) {
            mlut_inc(&m->lv_applied);
        } else reason = 8;
    }
    MSET(&m->lv_status, reason | (ports << 4) | (bits << 8) | (apply_ports << 12));
    MSET(&m->transaction_busy, 0u);
    MSET(&m->start_busy, 0u);
    return rc;
}

/* Native launch loop. StartMulti itself discards lower-level errors.
 * Count a channel only after the original per-stripe trigger returns OK.
 * Preserve the original status and never delay or reconfigure here. */
int32_t mlut_live_kick(uint32_t ch) {
    struct mlut_cp_state *m=&g_wfm2_cp_state.mlut;
    uint32_t seen=0;
    if (ch<4u && (MGET(&m->lv_mask)&(1u<<ch))) {
        uint32_t ports=MGET(&m->lv_ports);
        uint32_t apply=MGET(&m->lv_apply_ports);
        uint32_t kept=ports & ~apply;
        uint32_t mux=*(const volatile uint32_t *)(uintptr_t)(MLUT_VFX_BASE_TBL[ch]+0x10fcu);
        uint32_t bypass=(!!(mux&3u)) | ((mux>>3)&2u) | ((mux>>6)&4u) | ((mux>>9)&8u);
        if (((mux>>16)&15u)==ports && (apply&bypass)==0u && (kept&bypass)==kept &&
            !mlut_ch_needs_load(m,ch,mlut_read_lut_gen()))
            seen=1u<<ch;
    }
    int32_t rc=((int32_t (*)(uint32_t))0x00b74367u)(ch);
    if (seen && !rc) mlut_or_atomic(&m->lv_seen, seen);
    return rc;
}

void mlut_cp_on_frame_apply(uint32_t *v13, uint32_t ch, const uint32_t *a1) {
    if (ch >= 4u) {
        return;
    }
    struct mlut_cp_state *m = &g_wfm2_cp_state.mlut;
    uint32_t bit = 1u << ch;
    uint32_t live = MGET(&m->lv_mask) & bit;
    if (!(MGET(&m->cap_ch_mask) & bit) && !live) {
        if (MGET(&m->ch_loaded_gen[ch])) MSET(&m->ch_loaded_gen[ch],0u);
        return;
    }
    uint32_t apply_ports = 0x0fu;
    if (live) {
        if ((uintptr_t)a1 != 0x0215e920u) return; /* StartMulti scratch at 0x52551c */
        uint32_t ports=MGET(&m->lv_ports);
        apply_ports=MGET(&m->lv_apply_ports);
        if (!apply_ports) return;
        for (unsigned i=0; i<4; ++i) {
            uint32_t active=a1[(0x150u + i*0x70u)/4u];
            if ((!!active)!=((ports>>i)&1u) || (active && v13[i]!=1u)) return;
        }
    }
    uint32_t w_in = a1[0x20u / 4u] & 0x7fffu;
    uint32_t w_crop = a1[0x30u / 4u] & 0x7fffu;
    uint32_t eff_w = (a1[0] == 0x10000u && w_crop != 0u && w_crop <= w_in) ? w_crop
                   : (a1[0] == 0x20000u) ? (w_in << 1) : w_in;
    uint32_t eff_h = a1[0x24u / 4u] & 0x7fffu;
    uint32_t any = 0u;
    for (uint32_t i = 0u; i < 4u; ++i) {
        uint32_t base_idx = (0x150u / 4u) + i * (0x70u / 4u);
        if (a1[base_idx] != 0u && v13[i] == 1u && ((apply_ports >> i) & 1u) != 0u) {
            v13[i] = 0u; /* Clear 0x10FC bypass for targeted output port i */
            any = 1u;
        }
    }
    if (any == 0u) {
        return;
    }
    if (!live) mlut_inc(&m->diag_apply_cnt);
    if (mlut_is_10fc_bypassed(ch) != 0u) {
        mlut_clkrst_start(ch);
        mlut_clkrst_start(ch);
    }
    if (eff_w != 0u && eff_h != 0u) {
        mlut_wr(ch, 0x50u, eff_w);
        mlut_wr(ch, 0x54u, eff_h);
    }
}

void mlut_preserve(uint32_t *a, uint32_t ch, uint32_t off) {
    if (ch < 4u && a && (mlut_route_mask(&g_wfm2_cp_state.mlut) & (1u << ch))) {
        uint32_t sh = MLUT_VFX_SH1100_TBL[ch];
        a[off] = (sh >> 21) & 1u;
        a[off+5] = (sh >> 28) & 1u;
    }
}
uint32_t mlut_cp_pre_vfx_open(uint32_t ch) {
    return (ch < 4u) ? MLUT_VFX_SH1100_TBL[ch] : 0u;
}

void mlut_cp_post_vfx_open(uint32_t ch, uint32_t prev_sh) {
    if (ch >= 4u || (prev_sh & (1u << 21)) == 0u) {
        return;
    }
    struct mlut_cp_state *m = &g_wfm2_cp_state.mlut;
    if ((mlut_route_mask(m) & (1u << ch))
        && __atomic_load_n(&m->ch_loaded_gen[ch], __ATOMIC_ACQUIRE) != 0u) {
        mlut_vfx_set_sh1100_bit(ch, 21u, 1u);
        mlut_clkrst_start(ch);
        if ((prev_sh & (1u << 28)) != 0u) {
            mlut_vfx_set_sh1100_bit(ch, 28u, 1u);
        }
    }
}

static MLUT_NOINLINE uint32_t mlut_crc32_wire(const uint8_t *p, uint32_t n) {
    uint32_t crc = 0xffffffffu;
    for (uint32_t i = 0u; i < n; ++i) {
        crc ^= (i >= 28u && i < 32u) ? 0u : (uint32_t)p[i];
        for (uint32_t b = 0u; b < 8u; ++b) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xedb88320u & mask);
        }
    }
    return ~crc;
}

static MLUT_NOINLINE int r5s_preview_isp_valid(const uint8_t *cc1, const uint8_t *b13, const uint8_t *gam) {
    uint32_t last = 0u;
    for (uint32_t g = 0u; g < 3u; ++g) {
        for (uint32_t i = 0u; i < 8u; ++i) {
            int32_t v = (int16_t)dcal_get16(cc1 + 2u * i);
            if (g) v += (int16_t)dcal_get16(cc1 + 16u * g + 2u * i);
            if (i < 4u ? (uint32_t)(v + 1024) > 2047u : (uint32_t)v > 1023u) return 0;
        }
    }
    for (uint32_t i = 0u; i < 288u; ++i) {
        int32_t v = (int16_t)dcal_get16(b13 + 2u * i);
        if ((uint32_t)(v + 8192) > 16383u) return 0;
    }
    for (uint32_t i = 0u; i < 129u; ++i) {
        uint32_t v = lwb_get32(gam + 4u * i);
        if ((!i && v) || v < last || v > 131071u) return 0;
        last = v;
    }
    return 1;
}

static MLUT_NOINLINE uint32_t r5s_cp_on_preview_ipc(const uint8_t *p, uint32_t n) {
    struct r5s_preview_stage *st = R5S_PREVIEW_STAGE;
    uint32_t epoch = lwb_get32(p + 8u);
    uint32_t seq = lwb_get32(p + 12u);
    uint32_t slot = lwb_get32(p + 16u);
    uint32_t digest = lwb_get32(p + 20u);
    uint32_t status = 3u; /* R5S_CONFLICT */
    __atomic_store_n(&st->magic, 0u, __ATOMIC_RELEASE);
    if (p[1] == 1u && !p[3] && epoch && seq && slot >= 1u && slot <= 30u &&
        n == 32u + R5S_PREVIEW_BYTES && lwb_get32(p + 24u) == R5S_PREVIEW_BYTES &&
        lwb_get32(p + 28u) == mlut_crc32_wire(p, n) &&
        digest == mlut_crc32(p + 32u, R5S_PREVIEW_BYTES) &&
        r5s_preview_isp_valid(p + 32u, p + 80u, p + 656u)) {
        cp_copy8(st->data, p + 32u, R5S_PREVIEW_BYTES);
        st->epoch = epoch;
        st->seq = seq;
        st->slot = slot;
        __atomic_store_n(&st->magic, R5S_MAGIC, __ATOMIC_RELEASE);
        status = 0u; /* R5S_OK */
    }
    uint32_t *q = notify_alloc(40u, R5S_QUEUE_AP, WFM2_IPC_CP_QUEUE, 0u);
    if (q) {
        cp_zero32(q, 10u);
        uint8_t *qb = (uint8_t *)q;
        qb[0] = 0xe7u;
        qb[1] = 1u;
        qb[2] = (uint8_t)(R5S_PREVIEW | 0x80u);
        q[1] = R5S_MAGIC;
        q[2] = epoch;
        q[3] = seq;
        q[4] = slot;
        q[5] = digest;
        q[6] = 8u;
        q[8] = status;
        q[9] = 0u;
        q[7] = mlut_crc32_wire(qb, 40u);
        (void)notify_send(q, R5S_QUEUE_AP, 0u);
    }
    return 1u;
}

uint32_t wfm2_cp_on_orient_msg(const uint8_t *p, uint32_t source) {
    if (source != WFM2_IPC_AP_SRC || p == 0) {
        return 0u;
    }
    typedef uint32_t (*fn_msg_size_t)(const void *);
    uint32_t n = ((fn_msg_size_t)(uintptr_t)0x00baad0du)(p);
    if (n < WFM2_IPC_ORIENT_LEN) return 0u;
    uint8_t tag = p[0];
    uint32_t magic = lwb_get32(p + 4u);
    if (tag == 0xe7u && n >= 32u && magic == R5S_MAGIC && p[2] == R5S_PREVIEW) {
        return r5s_cp_on_preview_ipc(p, n);
    }
    if (tag == MLUT_IPC_TAG && n >= MLUT_QUERY_STAT_LEN && magic == MLUT_FILE_MAGIC) {
        return ipc_valid(p,n,MLUT_IPC_VER) ? mlut_cp_on_ipc(p, n) : 1u;
    }
    if (n >= 16u && tag == DCAL_IPC_TAG && magic == DCAL_FILE_MAGIC) {
        if (ipc_valid(p,n,DCAL_IPC_VER)) {
            if (p[2] == DCAL_OP_SET_LCD && n == DCAL_SET_LCD_LEN) {
                struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
                const uint8_t *lp = p + 16u;
                uint32_t sq = __atomic_load_n(&d->cfg_seq, __ATOMIC_RELAXED);
                __atomic_store_n(&d->cfg_seq, sq + 1u, __ATOMIC_RELAXED);
                __atomic_thread_fence(__ATOMIC_ACQ_REL);
                uint32_t raw_flags = lwb_get32(lp + 0u) & (DCAL_F_VALID_MASK & ~DCAL_F_ANALYTIC);
                d->flags = (p[3] != 0u && (raw_flags & DCAL_F_ENABLE) != 0u && (raw_flags & DCAL_F_BYPASS) == 0u)
                         ? raw_flags : 0u;
                for (uint32_t c = 0u; c < 3u; ++c) {
                    uint16_t g = dcal_get16(lp + 4u + c * 2u);
                    d->gain_q8[c] = (g - 1u < 512u) ? g : 256u;
                }
                for (uint32_t i = 0u; i < 9u; ++i) {
                    d->mtx2[i] = (int16_t)__builtin_arm_ssat((int16_t)dcal_get16(lp + 10u + i * 2u), 11);
                    d->ycc2rgb[i] = dcal_clamp_s11((int16_t)dcal_get16(lp + 396u + i * 2u));
                }
                uint16_t *gamma=d->gamma;
                for (unsigned i=0; i<147; ++i)
                    gamma[i]=dcal_clamp_u11(dcal_get16(lp+28+2*i));
                cp_copy8(d->chroma4q, lp + 340u, 32u);
                d->enh_en = lp[372u] ? 1u : 0u;
                cp_copy8(d->enh8, lp + 373u, 8u);
                d->dsi_wrcabc = lp[381u];
                d->vph_cabc_en = lp[382u] ? 1u : 0u;
                d->vph_cabc_mode = (uint8_t)(lp[383u] & 7u);
                static const uint8_t k_p4_m[4] = { 7u, 63u, 63u, 63u };
                static const uint8_t k_s6_m[4] = { 7u, 7u, 3u, 3u };
                for (uint32_t i = 0u; i < 4u; ++i) {
                    d->vph_cabc_p4[i] = (uint8_t)(lp[384u + i] & k_p4_m[i]);
                    d->vph_cabc_sub6[2u + i] = (uint8_t)(lp[389u + i] & k_s6_m[i]);
                }
                d->vph_cabc_sub_en = lp[388u] ? 1u : 0u;
                d->vph_cabc_sub6[0] = lp[394u];
                d->vph_cabc_sub6[1] = lp[395u] & 1u;
                mlut_inc(&d->dsi_gen); /* Force fresh DSI 0x55 emit */
                __atomic_store_n(&d->cfg_seq, sq + 2u, __ATOMIC_RELEASE);
                dcal_apply_live_lcd();
            }
            /* Legacy SET_ANALYTIC has no runtime effect. */
        }
        return 1u;
    }
    if (tag == LWB_IPC_TAG && n >= LWB_QUERY_LEN && magic == LWB_MAGIC) {
        if (ipc_valid(p,n,LWB_IPC_VER)) {
            struct wfm2_cp_state *s = &g_wfm2_cp_state;
            if (p[2] == LWB_OP_SET_WB && n == LWB_SET_WB_LEN) {
                uint32_t pkt_crc = lwb_get32(p + 8u);
                uint32_t cur_crc = __atomic_load_n(&s->lwb_last_crc, __ATOMIC_ACQUIRE);
                if (!p[3]) {
                    if (!pkt_crc || pkt_crc == cur_crc)
                        __atomic_store_n(&s->lwb_active_override, 0u, __ATOMIC_RELEASE);
                } else if (p[3] == 1u && cur_crc && pkt_crc == cur_crc) {
                    uint16_t r = dcal_get16(p + 16u);
                    uint16_t b = dcal_get16(p + 18u);
                    if ((uint32_t)(r - LWB_GAIN_MIN) <= (LWB_GAIN_MAX - LWB_GAIN_MIN)
                        && (uint32_t)(b - LWB_GAIN_MIN) <= (LWB_GAIN_MAX - LWB_GAIN_MIN)) {
                        __atomic_store_n(&s->lwb_active_rb, ((uint32_t)b << 16) | (uint32_t)r, __ATOMIC_RELEASE);
                        __atomic_store_n(&s->lwb_active_override, 1u, __ATOMIC_RELEASE);
                    }
                }
            } else if (p[2] == LWB_OP_QUERY_LENS && n == LWB_QUERY_LEN) {
                lwb_check_and_notify(p[3]);
            }
        }
        return 1u;
    }
    if (n != WFM2_IPC_ORIENT_LEN || tag != WFM2_IPC_ORIENT_TAG || magic != WFM2_IPC_ORIENT_MAGIC) {
        return 0u;
    }
    uint8_t payload = p[2], orient = payload & (uint8_t)~WFM2_IPC_DISABLE_BIT;
    if (p[1] == WFM2_IPC_ORIENT_VER && orient < WFM2_ORIENT_COUNT
        && p[3] == (uint8_t)(payload ^ WFM2_IPC_ORIENT_XOR)
        && lwb_get32(p + 8u) == (WFM2_IPC_ORIENT_MAGIC ^ (uint32_t)payload)) {
        uint8_t en = !(payload & WFM2_IPC_DISABLE_BIT);
        if (en) __atomic_store_n(&g_wfm2_cp_state.screen_orient, orient, __ATOMIC_RELEASE);
        __atomic_store_n(&g_wfm2_cp_state.wfm2_enabled, en, __ATOMIC_RELEASE);
    }
    return 1u;
}

uint32_t wfm2_cp_clamp_vdf_div(uint32_t div) {
    if (__atomic_load_n(&g_wfm2_cp_state.wfm2_enabled, __ATOMIC_RELAXED) != 0u
        && *(const volatile uint32_t *)(uintptr_t)VFX_HIST_CONT_VA != 0u
        && div > 2u) {
        return 2u;
    }
    return div;
}

void wfm2_cp_on_opd_publish(const uint8_t *ctrl) {
    if (*(const volatile uint32_t *)(uintptr_t)OPD_RUN_STATE_VA != 2u || ctrl == 0) {
        return;
    }
    struct wfm2_cp_state *s = &g_wfm2_cp_state;
    if (__atomic_load_n(&s->wfm2_enabled, __ATOMIC_ACQUIRE) == 0u
        || (*(const volatile uint32_t *)(uintptr_t)VFX_HIST_CONT_VA == 0u
            && *(const volatile uint32_t *)(uintptr_t)VFX_HIST_DONE_CB_VA == 0u)) {
        /* Keep slot_seq monotonic (never reset to 0) to avoid seqlock ABA; pack_notify gates on wfm2_enabled/stale_ticks. */
        return;
    }
    const uint8_t *item = *(const uint8_t * const volatile *)(ctrl + OPD_CTRL_CUR_COMPLETED_OFF);
    if (item == 0) {
        return;
    }

    uint32_t sa_lo = *(const volatile uint32_t *)(item + 0x00u);
    uint32_t sa_hi = *(const volatile uint32_t *)(item + 0x04u);
    uint32_t x_size = *(const volatile uint16_t *)(item + 0x0cu);
    uint32_t y_size = *(const volatile uint16_t *)(item + 0x0eu);
    if (x_size - 40u > WFM2_COLS - 40u || y_size - 26u > WFM2_MAX_ROWS - 26u) {
        return;
    }

    uintptr_t smap_va = opd_sa_to_va(sa_lo, sa_hi, x_size * y_size * 2u);
    if (smap_va == 0u) {
        return;
    }
    const uint16_t *smap = (const uint16_t *)smap_va;

    uint32_t scale = *(const volatile uint16_t *)(uintptr_t)OPD_SCALE_B2C_VA;
    if (scale - 16u > 1008u) {
        scale = OPD_SCALE_NOMINAL;
    }

    uint32_t x0 = 0u;
    uint32_t x1 = x_size;
    uint32_t y0 = 0u;
    uint32_t y1 = y_size;
    uint8_t flags = (uint8_t)WFM2_FLAG_VALID;

    /*
     * Determine current frame's physical smap FOV aspect ratio:
     * - 48x26 grid (16:9 native/video readout) has physical base 16:9.
     * - 44x30 and 40x30 grids run on the 3:2 still sensor; use stock item's
     *   full active readout (item+0x10/0x12) and actual smap sensor coverage
     *   Crop_B (item+0x20/0x22) so H/V binning/skipping and isotropic zoom
     *   cancel out: src = (3/2) * (crop_w / full_w) / (crop_h / full_h).
     */
    uint32_t src_num, src_den;
    uint8_t src_aspect;
    if (x_size * 3u > y_size * 5u) {
        src_num = 16u;
        src_den = 9u;
        src_aspect = (uint8_t)WFM2_ASPECT_16_9;
    } else {
        uint32_t full_w = *(const volatile uint16_t *)(item + 0x10u);
        uint32_t full_h = *(const volatile uint16_t *)(item + 0x12u);
        uint32_t crop_w = *(const volatile uint16_t *)(item + 0x20u);
        uint32_t crop_h = *(const volatile uint16_t *)(item + 0x22u);
        if (full_w && full_h && crop_w && crop_h && crop_w <= full_w && crop_h <= full_h) {
            src_num = 3u * crop_w * full_h;
            src_den = 2u * crop_h * full_w;
        } else {
            src_num = 3u;
            src_den = 2u;
        }
        if (src_num * 3u > src_den * 5u) src_aspect = (uint8_t)WFM2_ASPECT_16_9;
        else if (src_num * 20u < src_den * 23u) src_aspect = (uint8_t)WFM2_ASPECT_1_1;
        else if (src_num * 10u < src_den * 14u) src_aspect = (uint8_t)WFM2_ASPECT_4_3;
        else src_aspect = (uint8_t)WFM2_ASPECT_3_2;
    }

    uint32_t exec_mode = *(const volatile uint32_t *)(uintptr_t)CP_GFW_EXEC_MODE_VA;
    uint8_t aspect_id = src_aspect;
    uint32_t do_crop = 0u;
    if (exec_mode - 2u <= 1u) {
        aspect_id = (uint8_t)WFM2_ASPECT_16_9;
        do_crop = 1u;
        s->last_aspect = 0u;
    } else if (exec_mode == CP_EXEC_MODE_STILL_EE) {
        uint32_t gfw_aspect = *(const volatile uint32_t *)(uintptr_t)CP_GFW_ASPECT_VA;
        if (gfw_aspect == 2u) {
            uint32_t custom = read_active_custom_aspect(s);
            aspect_id = custom ? (uint8_t)custom : (uint8_t)WFM2_ASPECT_3_2;
            do_crop = 1u;
        } else {
            s->last_aspect = 0u;
            if (gfw_aspect < 4u) {
                static const uint8_t k_gfw[4] = {
                    (uint8_t)WFM2_ASPECT_16_9, (uint8_t)WFM2_ASPECT_4_3,
                    (uint8_t)WFM2_ASPECT_3_2, (uint8_t)WFM2_ASPECT_1_1
                };
                aspect_id = k_gfw[gfw_aspect];
                do_crop = 1u;
            }
        }
    } else {
        s->last_aspect = 0u;
    }

    /* Unified strictly-symmetric inward ceiling crop against current frame's physical FOV. */
    if (do_crop != 0u) {
        static const uint16_t k_aspect_num[WFM2_ASPECT_COUNT] = {
            3u, 4u, 16u, 1u, 809u, 239u, 5u, 37u
        };
        static const uint16_t k_aspect_den[WFM2_ASPECT_COUNT] = {
            2u, 3u,  9u, 1u, 500u, 100u, 4u, 20u
        };
        uint64_t lhs = (uint64_t)k_aspect_num[aspect_id] * src_den;
        uint64_t rhs = (uint64_t)src_num * (uint64_t)k_aspect_den[aspect_id];
        if (lhs != rhs) {
            uint32_t wide = lhs < rhs;
            uint32_t margin = crop_margin_ceil(wide ? x_size : y_size,
                                               wide ? rhs : lhs,
                                               wide ? lhs : rhs);
            if (margin != 0u) {
                if (wide) { x0 = margin; x1 = x_size - margin; }
                else { y0 = margin; y1 = y_size - margin; }
                flags |= (uint8_t)WFM2_FLAG_ASPECT_CROPPED;
            }
        }
    }

    uint32_t next_idx = (s->active_idx ^ 1u) & 1u;
    uint32_t sseq = s->slot_seq[next_idx];
    __atomic_store_n(&s->slot_seq[next_idx], sseq + 1u, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_ACQ_REL);

    struct wfm2_wire_frame *wf = &s->slots[next_idx];
    uint32_t eff_w = x1 - x0;
    uint32_t eff_h = y1 - y0;
    uint32_t orient = __atomic_load_n(&s->screen_orient, __ATOMIC_ACQUIRE);
    uint32_t is_portrait = (orient != WFM2_ORIENT_LANDSCAPE) ? 1u : 0u;
    uint32_t active_rows = is_portrait ? eff_w : eff_h;
    if (active_rows > WFM2_MAX_ROWS) {
        active_rows = WFM2_MAX_ROWS;
    }

    cp_zero8((uint8_t *)wf, sizeof(*wf));

    for (uint32_t c = 0u; c < WFM2_COLS; ++c) {
        uint8_t cnt[WFM2_BINS];
        cp_zero8(cnt, WFM2_BINS);
        uint32_t c_clip = 0u;
        uint32_t c_crush = 0u;

        /* The two orientations interpolate on different axes, but use
         * the same weights, dominant-cell clipping and packed histogram. */
        uint32_t sc = orient == WFM2_ORIENT_PORTRAIT_CW90 ? WFM2_COLS - 1u - c : c;
        uint32_t extent = is_portrait ? eff_h : eff_w;
        uint32_t pos_q5 = (uint32_t)(((uint64_t)(sc * (extent - 1u) * 32u + 23u) * 0x0572620bu) >> 32);
        uint32_t idx = pos_q5 >> 5;
        uint32_t w1 = pos_q5 & 31u;
        uint32_t w0 = 32u - w1;
        uint32_t step = is_portrait ? x_size : 1u;
        const uint16_t *a = smap + y0 * x_size + x0 + idx * step;
        const uint16_t *b = w1 && idx+1u < extent ? a+step : a;
        for (uint32_t r=0; r<active_rows; ++r) {
            uint32_t j = !is_portrait ? r*x_size : eff_w <= WFM2_MAX_ROWS ? r :
                (uint32_t)(((uint64_t)(r * (eff_w - 1u) + 14u) * 0x08d3dcb1u) >> 32);
            uint32_t ra=a[j], rb=b[j];
            uint32_t ire=smap_to_ire((w0 * ra + w1 * rb + 16u) >> 5, scale);
            if (ire>=100u || (w0>=w1 ? ra : rb)>=OPD_CLIP_RAW) c_clip=1u;
            if (ire<=2u) c_crush=1u;
            cnt[ire_to_bin45(ire)]++;
        }

        uint8_t cbit = (uint8_t)(1u << (c & 7u));
        if (c_clip) { wf->clip_mask[c >> 3u] |= cbit; flags |= (uint8_t)WFM2_FLAG_CLIP_HI; }
        if (c_crush) { wf->crush_mask[c >> 3u] |= cbit; flags |= (uint8_t)WFM2_FLAG_CRUSH_LO; }

        uint8_t *stream = wf->col_stream[c];
        uint32_t bit = 0u;
        for (uint32_t b = 0u; b < WFM2_BINS; ++b) {
            uint32_t n = cnt[b];
            while (n != 0u) {
                stream[bit >> 3u] |= (uint8_t)(1u << (bit & 7u));
                ++bit;
                --n;
            }
            ++bit; /* 0-bit separator between bin b and bin b+1 */
        }
    }

    uint32_t next_pub = s->pub_seq + 1u;
    wf->magic = WFM2_MAGIC;
    wf->seq = (uint16_t)next_pub;
    wf->cols = (uint8_t)WFM2_COLS;
    wf->bins = (uint8_t)WFM2_BINS;
    wf->flags = flags;
    wf->active_rows = (uint8_t)active_rows;
    wf->col_end = (uint8_t)WFM2_COLS;
    wf->aspect_id = aspect_id;
    wf->orient = (uint8_t)orient;

    __atomic_store_n(&s->slot_seq[next_idx], sseq + 2u, __ATOMIC_RELEASE);
    __atomic_store_n(&s->active_idx, next_idx, __ATOMIC_RELEASE);
    __atomic_store_n(&s->pub_seq, next_pub, __ATOMIC_RELEASE);
}

uint32_t wfm2_cp_override_vsync_arm(uint32_t native_arm) {
    if (native_arm) return native_arm;
    return __atomic_load_n(&g_wfm2_cp_state.wfm2_enabled, __ATOMIC_RELAXED)
        && *(const volatile uint32_t *)(uintptr_t)VFX_HIST_CONT_VA == 1u
        && !*(const volatile uint32_t *)(uintptr_t)VFX_HIST_INTERLACE_VA;
}

void wfm2_cp_pack_notify(const uint16_t *y_src, uint8_t *pkt_base) {
    cp_copy8(pkt_base + 0x0au, (const uint8_t *)y_src, 256u);

    uint8_t *tail = pkt_base + 0x10au;
    struct wfm2_cp_state *s = &g_wfm2_cp_state;

    if (__atomic_load_n(&s->wfm2_enabled, __ATOMIC_ACQUIRE) == 0u
        || *(const volatile uint32_t *)(uintptr_t)OPD_RUN_STATE_VA != 2u) {
        s->stale_ticks = WFM2_STALE_MAX + 1u;
        goto zero_all;
    }

    uint32_t cur_pub = __atomic_load_n(&s->pub_seq, __ATOMIC_ACQUIRE);
    if (cur_pub == 0u) goto zero_all;

    if (cur_pub == s->last_seen_seq) {
        if (s->stale_ticks <= WFM2_STALE_MAX) {
            s->stale_ticks++;
        }
    } else {
        s->last_seen_seq = cur_pub;
        s->stale_ticks = 0u;
    }

    if (s->stale_ticks > WFM2_STALE_MAX) goto zero_all;

    for (uint32_t attempt = 0u; attempt < 3u; ++attempt) {
        uint32_t idx = __atomic_load_n(&s->active_idx, __ATOMIC_ACQUIRE) & 1u;
        uint32_t sq1 = __atomic_load_n(&s->slot_seq[idx], __ATOMIC_ACQUIRE);
        if ((sq1 & 1u) != 0u || sq1 == 0u) {
            continue;
        }
        cp_copy8(tail, (const uint8_t *)&s->slots[idx], sizeof(struct wfm2_wire_frame));
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t sq2 = __atomic_load_n(&s->slot_seq[idx], __ATOMIC_ACQUIRE);
        if (sq1 == sq2) {
            cp_zero8(tail + sizeof(struct wfm2_wire_frame),
                     WFM2_NOTIFY_AUX_CAP - sizeof(struct wfm2_wire_frame));
            return;
        }
    }

zero_all:
    cp_zero8(tail, WFM2_NOTIFY_AUX_CAP);
}
