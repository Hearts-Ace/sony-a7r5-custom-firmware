/* CP OPD 1200+ zone metering waveform collector (V2) for Sony ILCE-7RM5 4.00. */
#include <stdint.h>
#include "wfm2_protocol.h"
#include "r5_dcal_proto.h"
#include "r5_mlut_proto.h"
#include "mlut_release.h"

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

/* Diagnostics never provide a DMA address or influence routing. */
struct view_diag {
    uint32_t frames, matches, wh, format;
};
struct pin_slot {
    uint32_t sa,phase,serial,out_idx;
    const uint32_t *owner;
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
    uint32_t p1_queued, p1_next, p1_scan, panel_vd; /* 3-stage P1 pipeline + panel VD */
    uint32_t pool_lo, pool_hi, pool_outs, out_busy_mask;
    uint32_t pin_busy, poison, cool, last, last_fail, sent;
    uint32_t out_cursor, pool_stop, pool_handle;
    uint32_t lv_mask, lv_seen, lv_ports, lv_retry;
    uint32_t fx_mask, fx_routed, fx_result, fx_wh;
    uint32_t rc_id, rc_result, rc_report, rc_prefer;
    uint32_t lv_attempt, lv_applied, lv_status, lv_sync;
    uint32_t ticket, commit_seq, cap_bypass, cap_busy_errors;
    uint32_t diag_boot_ran, diag_apply_cnt, skip_bits, skip_fmt;
    uint32_t upload_seq, upload_bytes;
    uint16_t pool_seq;
    uint8_t  big_live;
    uint8_t  ch_loaded_profile[4];/* Last MLUT_PROF_* loaded into VFX ch 0..3 SRAM */
    uint8_t *sram_buf, *upload_buf;
    uint32_t fx_cb[2];
    uint32_t ch_loaded_gen[4];    /* Last prof_gen loaded into VFX ch 0..3 SRAM */
    uint32_t out_until[6];
    uint32_t panel_until[6];      /* Independent panel_vd cooldown (never mixed with P_VD) */
    uint32_t hq_diag; /* Readout requests and per-panel input sizes, cleared on SET_MODE. */
    uint32_t pool_bytes; /* Aligned DMM grant, including scratch. */
    uint32_t serial;
    /* One completed output across both source pools. pin_busy serializes
     * updates and reads. The pool's bus bank stays fixed for its lifetime. */
    uint32_t ready_wh, ready_epoch, ready_idx, ready_serial, ready_crt;
    /* 5.21 1-frame delayed decode (decode frame_{N-1} after >=1 VD). */
    uint32_t pend[4]; /* 0:wh 1:serial 2:crt 3:vd */
    struct pin_slot *pend_slot;
    struct view_diag view[2];     /* LCD and EVF are sampled independently. */
    struct pin_slot slots[8];
    uint32_t params[202] __attribute__((aligned(8)));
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

_Static_assert(sizeof(struct wfm2_cp_state) <= 8192u, "CP WFM2+DCAL+MLUT state must fit in 8 KiB RW");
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
    uint32_t flags=m->diag_boot_ran | (m->enabled<<1) | (m->lut_ready<<2)
        | (!!m->dma_inflight<<3) | (!!MGET(&g_wfm2_cp_state.dcal.flags)<<4)
        | (m->fault<<5) | (!!m->cap_busy_errors<<7);
#define STAT_READ(f) __atomic_load_n(&m->f,__ATOMIC_RELAXED)
    uint32_t sent=STAT_READ(sent);
    q[0]=MLUT_IPC_TAG | (MLUT_IPC_VER<<8) | (MLUT_OP_STAT_REPLY<<16) | (flags<<24);
    q[1]=MLUT_FILE_MAGIC;
    q[2]=STAT_READ(lv_attempt);
    q[3]=0;
    q[4]=(STAT_READ(view[0].frames)&0xffffffu) | (STAT_READ(hq_diag)<<24);
    q[5]=(STAT_READ(view[0].matches)&65535u) | (STAT_READ(skip_fmt)<<16);
    q[6]=STAT_READ(view[0].format) | ((sent<<8)&0xffff0000u);
    q[7]=STAT_READ(lv_applied);
    q[8]=m->commit_seq;
    q[9]=(m->cap_bypass&65535u) | ((STAT_READ(last_fail)&15u)<<16)
        | ((STAT_READ(pool_outs)&15u)<<20) | (STAT_READ(skip_bits)<<24);
    q[10]=STAT_READ(view[1].frames);
    q[11]=STAT_READ(view[1].matches);
    q[12]=STAT_READ(view[1].format) | (STAT_READ(rc_report)<<16);
    q[13]=STAT_READ(view[0].wh);
    q[14]=STAT_READ(view[1].wh);
    q[15]=STAT_READ(lv_status) | STAT_READ(lv_sync)
        | ((STAT_READ(last)&15u)<<20) | (sent<<24);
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
            m->big_live=0u; m->pend[1]=0u; MSET(&m->ready_wh,0u);
            MSET(&m->hq_diag,0u);
            MSET(&m->p1_queued,0u);
            m->commit_seq=seq;
            MSET(&m->mode,on);
            MSET(&m->lut_ready,on);
            MSET(&m->enabled,on);
        }
        MSET(&m->transaction_busy,0u);
        if (valid) mlut_send_stat_reply(m);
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
static MLUT_NOINLINE uint32_t mlut_photo_ee(void) {
    return MLUT_EXEC == CP_EXEC_MODE_STILL_EE;
}
static MLUT_NOINLINE uint32_t mlut_live_mode(void) {
    return MLUT_EXEC - 1u <= 2u;
}
static MLUT_NOINLINE uint32_t mlut_live_changed(uint32_t epoch, uint32_t users) {
    return !mlut_live_mode() || epoch != mlut_read_lv_epoch() || users != mlut_read_cap_users();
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
    return MGET(&m->cap_ch_mask) | MGET(&m->lv_mask) | MGET(&m->fx_mask);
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
    if (!MGET(&m->enabled) || !mlut_live_mode())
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
    uint32_t reason = 1, bits = 0, ports = 0, raw, lo = 0, hi = 0;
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
    for (unsigned ch = lo; ch <= hi; ++ch) {
        reason = 4;
        if (mlut_live_changed(epoch, users)) goto submit;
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
    if (mlut_live_changed(epoch, users) || MGET(&m->fault) || mlut_read_lv_stale()) goto submit;
    for (unsigned ch = lo; ch <= hi; ++ch)
        if (mlut_ch_needs_load(m, ch, gen)) goto submit;
    bits = ((2u << hi) - (1u << lo));
    reason = 0;
submit:
    MSET(&m->lv_ports, ports);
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
    MSET(&m->lv_status, reason | (ports << 4) | (bits << 8));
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
        uint32_t mux=*(const volatile uint32_t *)(uintptr_t)(MLUT_VFX_BASE_TBL[ch]+0x10fcu);
        uint32_t bypass=(!!(mux&3u)) | ((mux>>3)&2u) | ((mux>>6)&4u) | ((mux>>9)&8u);
        if (((mux>>16)&15u)==ports && (ports&bypass)==0u &&
            !mlut_ch_needs_load(m,ch,mlut_read_lut_gen()))
            seen=1u<<ch;
    }
    int good=0;
    if (ch<4 && (MGET(&m->fx_mask)&(1u<<ch))) {
        const volatile uint32_t *r=(const volatile uint32_t *)(0xf4000000u+(ch<<20));
        good=(r[0x10fc/4]&0xf0003u)==0x10000u && !r[0x2024/4] &&
              r[0x2054/4]==1 && r[0x2058/4]==0u && MGET(&m->fx_routed) && ((r[0x2028/4]&0xffffu)|(r[0x202c/4]<<16))==m->fx_wh;
    }
    int32_t rc=((int32_t (*)(uint32_t))0x00b74367u)(ch);
    if (!rc && good) MSET(&m->fx_routed,2);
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
    uint32_t simple = MGET(&m->fx_mask) & bit;
    if (simple) {
        if ((uintptr_t)a1!=0x0215ef70u+ch*0x360u || a1[0x48/4]!=1 ||
            a1[0x198/4]!=3u || v13[0]!=1) return;
        MSET(&m->fx_routed,1u);
    }
    if (!simple && !(MGET(&m->cap_ch_mask) & bit) && !live) {
        if (MGET(&m->ch_loaded_gen[ch])) MSET(&m->ch_loaded_gen[ch],0u);
        return;
    }
    if (live) {
        if ((uintptr_t)a1 != 0x0215e920u) return; /* StartMulti scratch at 0x52551c */
        uint32_t ports=MGET(&m->lv_ports);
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
        if (a1[base_idx] != 0u && v13[i] == 1u) {
            v13[i] = 0u; /* Clear 0x10FC bypass for active output port i */
            any = 1u;
        }
    }
    if (any == 0u) {
        return;
    }
    if (!simple && !live) mlut_inc(&m->diag_apply_cnt);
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

/* Observe the original descriptor before any temporary submit override.
 * VPH keeps the original DCD metadata and lifetime callback.
 * 0x6a23e0..f4: +30 DCD enable, +34 YC word length, +38 DCD rate.
 * Address comparisons are diagnostic hints only, never ownership tests. */
static MLUT_NOINLINE uint32_t vdf_desc_fmt(const uint32_t *d) {
    uint32_t lo = d[0], hi = d[1];
    uint32_t bank = (hi == 5u || hi == 8u) ? hi :
                    (!hi && esram_offset(lo) < 0x500000u) ? 1u + ((lo >> 23) & 1u) : 0u;
    return (d[12] & 15u) | ((d[14] & 15u) << 4) | ((d[13] & 15u) << 8) | (bank << 12);
}

static MLUT_NOINLINE void mlut_skip_bits(uint32_t bits) {
    mlut_or_atomic(&g_wfm2_cp_state.mlut.skip_bits, bits);
}

static MLUT_NOINLINE void mlut_record_skip(struct mlut_cp_state *m, const uint32_t *d, uint32_t bits) {
    mlut_skip_bits(bits);
    mlut_inc(&m->view[0].matches);
    __atomic_store_n(&m->view[1].matches, d[2], __ATOMIC_RELAXED);
    __atomic_store_n(&m->skip_fmt, vdf_desc_fmt(d), __ATOMIC_RELAXED);
}

static inline void mlut_cp_on_vdf_yuv(const uint32_t *desc) {
    struct mlut_cp_state *m = &g_wfm2_cp_state.mlut;
    if (!desc || (!MGET(&m->enabled) && !MGET(&g_wfm2_cp_state.dcal.flags))) return;
    if (!mlut_live_mode()) {
        if (MGET(&m->enabled)) mlut_mark_stale(m);
        return;
    }
    if (!mlut_photo_ee()) return;
    if (*(const volatile uint32_t *)OPD_RUN_STATE_VA != 2u) return;
    uint32_t dev = desc[0x68u / 4u];
    if (dev != 2u && dev != 4u) return;
    /* Sample the native command, independent of transient SyncYCOut bits. */
    __atomic_store_n(&m->lv_sync,((uint32_t)*(const volatile uint8_t *)0x0164eef4u)<<12,__ATOMIC_RELAXED);
    struct view_diag *v = &m->view[dev == 4u];
    __atomic_store_n(&v->format,vdf_desc_fmt(desc),__ATOMIC_RELAXED);
    __atomic_store_n(&v->wh,desc[2],__ATOMIC_RELAXED);
    mlut_inc(&v->frames);
}

/* Photo VPH inputs: A1/A2 eSRAM, or A8 DRAM observed during AF and EVF.
 * Private DRAM: one packed 20bpp surface and 3..6 DCE W1 R0 outputs.
 * Movies use the native VFX route, outside this photo-only display pool.
 * All sizes are page-rounded. No pixel writes to an original Pin. */
#define P_PIX (1600u*904u)
#define P_AF_PIX (1600u*488u)
#define P_OUT 0x162000u
#define P_WORK 0x373000u
#define P_NEED (P_WORK+3*P_OUT)
#define P_BIG_PIX (2048u*1364u)
#define P_BIG_OUT_OFF 0x740000u
#define P_BIG_OUT 0x2aa000u
#define P_BIG_IDX 6u
/* Large output overlaps regular slots 2, 3 and (for O5/O6) 4. */
#define P_BIG_MASK 0x1cu
_Static_assert(P_BIG_OUT_OFF >= P_WORK+2*P_OUT && P_BIG_OUT_OFF < P_WORK+3*P_OUT &&
               P_BIG_OUT_OFF+P_BIG_OUT > P_WORK+4*P_OUT &&
               P_BIG_OUT_OFF+P_BIG_OUT <= P_WORK+5*P_OUT, "large output overlap");
#define P_BIG_SPAN (P_BIG_OUT_OFF+P_BIG_OUT-P_WORK)
#define P_VD (*(volatile uint32_t *)0x016a730cu)
#define P_CTL 0x0061003cu
#define P_STATE (&g_wfm2_cp_state.mlut)
enum { P_EMPTY, P_IDLE, P_READING, P_DONE, P_DROPPING };

/* See ArakiW HD60, R5 4.00 BL at 0x4a0876. Keep the native mode builder,
 * timing, callbacks and crop logic. This cannot dictate the final VDF size.
 * Group is the same five-bit selector consumed at 0x49ffcc. */
/* Verified in cpapp-b.bin 0x4bb038: GFW+0x158 (EVF FPS mode == 1) and
 * GFW+0x150 (STILL_HI_SPEED_EE_FRAME_RATE_MODE: 0=60/50, 1=120/100, 2=240/200). */
static MLUT_NOINLINE int mlut_evf_high_fps(void) {
    return *(const volatile uint32_t *)0x0157ab68u == 1u &&
           *(const volatile uint32_t *)0x0157ab60u != 0u;
}

uint32_t mlut_hq_mode(const uint32_t *obj, uint32_t mode, uint32_t crop) {
    struct mlut_cp_state *m=P_STATE;
    uint32_t target=mlut_hq_target(mode,crop);
    if (!target || mlut_evf_high_fps() ||
        !MGET(&m->enabled) || !MGET(&m->lut_ready) ||
        !mlut_photo_ee() || mlut_read_cap_users()) return mode;
    uint32_t group=(*(const volatile uint32_t *)(obj[3]+0xc5cu)>>16)&31u;
    if (group>6u) return mode;
    /* Native 0xaf7820 also tries 0x5200 as its first full-frame
     * alternative to 0x5400. Respect the driver's current exclusion. */
    typedef const uint32_t *(*get_driver)(uint32_t);
    typedef uint32_t (*supports)(const uint32_t *,uint32_t);
    const uint32_t *driver=((get_driver)0x0095cacdu)(0);
    int ok=driver && *driver && ((supports)0x0095cc0du)(driver,target);
    mlut_or_atomic(&m->hq_diag,ok ? 1u : 2u);
    return ok ? target : mode;
}

static inline int vd_waiting(uint32_t until) {
    return until && ((P_VD - until) & 0x800000u);
}
static inline int panel_waiting(const struct mlut_cp_state *m, uint32_t k) {
    uint32_t pu = m->panel_until[k];
    return pu && (int32_t)(MGET(&m->panel_vd) - pu) < 0;
}
static MLUT_NOINLINE int pin_slot_cool(const struct mlut_cp_state *m, uint32_t k) {
    return vd_waiting(m->out_until[k]) || panel_waiting(m, k);
}
static MLUT_NOINLINE void pin_mask_clear(struct mlut_cp_state *m, uint32_t oi) {
    __atomic_fetch_and(&m->out_busy_mask, ~((oi == P_BIG_IDX) ? P_BIG_MASK : (1u << oi)), __ATOMIC_RELEASE);
}
static MLUT_NOINLINE void pin_clear_slot(struct pin_slot *p) {
    p->sa = 0u;
    MSET(&p->phase, P_EMPTY);
}
/* pin_busy serializes producers. A drop taking P_DONE holds the bit
 * until the VD deadlines are set. A producer reclaiming an unreferenced
 * output first takes P_DONE exclusively. Failed drops leave the bit set. */
static MLUT_NOINLINE void pin_hold_out(struct mlut_cp_state *m, uint32_t oi, uint32_t at) {
    uint32_t cur = P_VD;
    uint32_t floor_vd = (MGET(&m->pool_outs) >= 5u) ? 3u : 2u;
    uint32_t min_u = (cur + floor_vd) & 0xffffffu;
    uint32_t u = min_u;
    if (at != ~0u) {
        uint32_t a24 = at & 0xffffffu;
        if (((a24 - min_u) & 0x800000u) == 0u && ((a24 - cur) & 0xffffffu) < 1024u)
            u = a24;
    }
    uint32_t pvd = MGET(&m->panel_vd);
    uint32_t pu = pvd ? (pvd + 1u) : 0u;
    uint32_t lo = (oi == P_BIG_IDX) ? 2u : oi;
    uint32_t hi = (oi == P_BIG_IDX) ? 4u : oi;
    for (uint32_t k = lo; k <= hi; ++k) {
        m->out_until[k] = u | 0x1000000u;
        m->panel_until[k] = pu;
    }
    pin_mask_clear(m, oi);
}

/* The DMM A8 roots span [0x20000000, 2^32). Unlike the CP VA mapping,
 * the RC and VPH engines use the full bus address (stock 0xcacd00).
 * Registration has no dimensions. Require space for the smaller AF
 * frame here, then check the actual span and owner length at submit.
 * Both address words survive registration, lookup, DMA and release. */
static MLUT_NOINLINE int pin_range(uint32_t lo,uint32_t hi,uint32_t bytes) {
    return hi ? hi==8 && lo>=0x20000000u && lo<=0u-bytes
              : esram_offset(lo)<=0x500000u-bytes;
}

/* Track source Pins separately from processed outputs, including the
 * Pin already registered when a filter is switched on. */
int32_t mlut_pin_add(uint32_t *base, const uint32_t *src, uint16_t *idx) {
    typedef int32_t (*add_fn)(uint32_t*,const uint32_t*,uint16_t*);
    int32_t rc=((add_fn)0x006afb49u)(base,src,idx);
    struct mlut_cp_state *m=P_STATE;
    uint32_t need=src[3]?P_AF_PIX:4096u;
    if (rc || !mlut_photo_ee() || !idx || *idx>=104 ||
        (uintptr_t)base!=0x012002d0u || (src[2]&63) ||
        !pin_range(src[2],src[3],need) || src[4]<need) return rc;
    struct pin_slot *free=0;
    for(unsigned i=0;i<8u;i++) {
        struct pin_slot *p=&m->slots[i];
        uint32_t ph=MGET(&p->phase);
        if (ph!=P_EMPTY && p->sa==src[2] && p->owner && p->owner[3]==src[3]) {
            /* Conflicting handles must never borrow each other's output. */
            p->owner=0;
            MSET(&p->phase,ph==P_READING ? P_DROPPING : P_EMPTY);
            return rc;
        }
        if (ph==P_EMPTY && !free) free=p;
    }
    if (free) {
        free->serial=__atomic_add_fetch(&m->serial,1u,__ATOMIC_RELAXED);
        free->sa=src[2];
        free->owner=base+14u*(*idx);
        MSET(&free->phase,P_IDLE);
    }
    return rc;
}

int32_t mlut_pin_drop(uint32_t h,uint32_t at,uint32_t tag,const uint32_t *e) {
    typedef int32_t (*drop_fn)(uint32_t,uint32_t,uint32_t);
    int32_t rc=((drop_fn)((e[8]&255u)?0x001f8949u:0x001f8a79u))(h,at,tag);
    struct mlut_cp_state *m=P_STATE;
    for (unsigned i=0;i<8u;i++) {
        struct pin_slot *p=&m->slots[i];
        if (p->owner==e && e[2]==p->sa) {
            uint32_t prev=__atomic_exchange_n(&p->phase,P_DROPPING,__ATOMIC_ACQ_REL);
            p->owner=0;
            if (prev==P_DONE && !rc) pin_hold_out(m,p->out_idx,at);
            if (prev!=P_READING) pin_clear_slot(p);
        }
    }
    return rc;
}

/* Stock DMM async single-block request. Prefer 0x4a4 (4 full outputs),
 * fallback to 0x432/0x3b1/0x2b4. Divisionless. */
static MLUT_NOINLINE int pin_memory(struct mlut_cp_state *m) {
    if (m->pool_hi) return 1;
    if (m->pool_stop) return 0;
    typedef int32_t (*control)(uint32_t,uint32_t,uintptr_t);
    typedef int32_t (*send)(uint32_t,void*);
    typedef int32_t (*recv)(uint32_t,void*,uint32_t);
    typedef uint32_t (*meta)(void*);
    control ctl = (control)0x0053cd41u;
    uint32_t q=0;
    if (ctl(0x2a,0x80,(uintptr_t)&q) || !q) return 0;
    uint32_t *b=notify_alloc(40,P_CTL,q,1);
    if (b) {
        cp_zero32(b, 10u);
        static const uint16_t unit[4]={0x4a4u,0x432u,0x3b1u,0x2b4u};
        uint16_t seq=++m->pool_seq;
        b[0]=32; b[1]=unit[(seq-1u)&3u]; b[3]=~0u; b[4]=q; b[5]=0x10000u|seq;
        if (notify_send(b,P_CTL,0)) {
            m->pool_stop=1;
            b=0;
            if (!((recv)0x0053c3c5u)(q,&b,30) && b) {
                uint32_t len=((meta)0x00baad0du)(b);
                if (len>=8 && ((meta)0x00baaaa7u)(b)==P_CTL &&
                    (uint16_t)b[0]==0x8020u && (b[1]>>16)==seq) {
                    if (b[0]>>16) m->pool_stop=0;
                    else if (len>=36 && (uint16_t)b[2]==1 && b[3]!=~0u &&
                        (b[7]==5 || b[7]==8) && b[6]<=0u-b[8]) {
                        uint32_t pad=(0u-b[6])&4095u;
                        if (b[8]>=P_NEED+pad) {
                            uint32_t base=b[6]+pad;
                            /* A subtraction loop becomes UDIV with Clang -Oz.
                             * The grant already covers three slots. Count at most three more. */
                            uint32_t rem=b[8]-pad-P_NEED;
                            uint32_t outs=3u+(rem>=P_OUT)+(rem>=2u*P_OUT)+(rem>=3u*P_OUT);
                            m->pool_bytes=b[8]-pad;
                            m->pool_lo=base; m->pool_hi=b[7]; m->pool_handle=b[3];
                            MSET(&m->pool_outs,outs);
                        }
                    }
                }
                ((send)0x0053c31du)(q,b);
            }
        }
    }
    ctl(0x4a,0,q);
    return m->pool_hi!=0u; /* only a validated grant sets pool_hi */
}

static void pin_rc_complete(uint32_t err,uint32_t id) {
    if (id==MGET(&P_STATE->rc_id)) {
        MSET(&P_STATE->rc_result,err);
    }
}
static void pin_fx_complete(uint32_t err) {
    MSET(&P_STATE->fx_result,err);
}
static MLUT_NOINLINE uint32_t pin_wait(uint32_t *result, uint32_t limit) {
    for(unsigned n=0;n<limit && MGET(result)==~0u;n++) mlut_delay();
    return MGET(result);
}
/* Both engines use memory-to-memory Copy with a pair of IRQs.
 * The VDF Pin is already available in memory. As in the stock VDF
 * memory copy at 0x203ff2, leave word 0 zero (no MTG sync source).
 * Use mode-1 arbitration from 0x203a98 for the two W1 profiles. */
static MLUT_NOINLINE unsigned pin_try_decode(const uint32_t *frame, unsigned src) {
    struct mlut_cp_state *m=P_STATE;
    typedef int32_t (*acquire)(uint32_t,uint32_t*,uint32_t*);
    typedef int32_t (*arb)(uint32_t,uint32_t,const uint32_t*);
    typedef int32_t (*copy)(uint32_t,uint32_t*,uintptr_t,uint32_t*);
    uint32_t id=0,caps=0,seq[4]; seq[0]=0;
    uint32_t wh=frame[2];
    uint32_t mask=src ? 0x40109u : 0x100109u;
    uint32_t rc=((acquire)0x0051e119u)(mask,&id,&caps);
    if (rc) return 10u+(rc&15u);
    unsigned ch=id>>16, status=26;
    uintptr_t release_fn=0x0051e1ddu;
    if ((src ? ch>=4 : ch!=12) || (caps&mask)!=mask) goto release;
    const volatile uint32_t *rd=(const volatile uint32_t *)
        (src ? 0xf300159cu+(ch<<10) : 0xf30025a0u);
    /* Stock RC TARGET masks: DRAM uses the low nibble, eSRAM the high. */
    if (!(*rd & (frame[1] ? 0x0fu : 0xf0u))) {status=27; goto release;}
    if (!(rd[16]&15u)) {status=28; goto release;}
    uint32_t arb_data[2]={0x10704u,555u|(128u<<16)};
    rc=((arb)0x0051eb05u)(id,1,arb_data);
    if (rc) {status=30u+(rc&15u); goto release;}
    uint32_t *a=m->params;
    release_fn=0x006c2289u;
    cp_zero32(a, 66u);
    uint32_t w=wh&0xffffu, h=wh>>16;
    for(unsigned i=0;i<2;i++) {
        uint32_t *d=a+i*32;
        d[2]=1; d[4]=i?m->pool_lo:frame[0]; d[5]=i?m->pool_hi:frame[1];
        d[6]=i?((w*5u)>>1)*h:w*h;
        d[20]=d[22]=d[24]=wh;
        d[28]=i?3:7; /* DCD W1 -> uncompressed PACK10 */
    }
    MSET(&m->rc_id,id);
    MSET(&m->rc_result,~0u);
    rc=((copy)0x0051e905u)(id,a,(uintptr_t)pin_rc_complete,seq);
    status=50u+(rc&15u);
    if (!rc) {
        uint32_t result=pin_wait(&m->rc_result, (w*h > P_PIX) ? 40u : 12u);
        status=result==~0u ? 90u : result ? 70u+(result&15u) : 1u;
    }
    /* Completion can win the race between our last check and Cancel.
     * Only accept "already gone" with a matching completed callback.
     * Discard the late frame even in that case. */
    if (status!=1 && MGET(&m->rc_result)==~0u) {
        if (seq[0]) {
            rc=((int32_t (*)(uint32_t*))0x0051e695u)(seq);
            if (rc && (rc!=4 || MGET(&m->rc_result)==~0u)) goto uncertain;
        } else if (!rc) goto uncertain;
    }
release:
    /* Stock VDF reset-and-release for configured handles only. */
    if (((int32_t (*)(uint32_t))release_fn)(id)) {
        m->poison=1;return 92;
    }
    return status;
uncertain:
    m->poison=1;
    return 91;
}

static MLUT_NOINLINE int pin_decode(struct mlut_cp_state *m,const uint32_t *frame) {
    /* Prefer the dedicated DSP decoder, keeping all four SRCs available.
     * Only retry before issuing Copy. After a submitted transfer fails,
     * prefer the other engine on the next eligible frame. */
    unsigned src=m->rc_prefer, report=0, status;
    for (unsigned i=0;i<2;i++) {
        status=pin_try_decode(frame,src);
        report |= status << (src*8);
        if (status==1 || status>=50) break;
        src^=1;
    }
    __atomic_store_n(&m->rc_report,report,__ATOMIC_RELAXED);
    /* Only back off across frames after Copy or an uncertain release.
     * A busy decoder or a TARGET refusal can clear on the next Pin. */
    if (status>=50) {
        m->rc_prefer=src^1;
        m->cool=(5u<<8)|7u;
    }
    return status==1 ? 1 : status==27 || status==28 ? 2 : 0;
}

static MLUT_NOINLINE uint32_t pin_addr(uint32_t i) {
    return P_STATE->pool_lo + (i == P_BIG_IDX ? P_BIG_OUT_OFF : P_WORK + P_OUT * i);
}

/* Protect current receiver SA, queued submit SA, staged next P1 SA,
 * and currently scanning P1 SA across hardware VD double-buffering. */
static MLUT_NOINLINE int pin_front(uint32_t dev, uint32_t addr, uint32_t span) {
    uint64_t sa = ((uint64_t (*)(uint32_t))0x00b84651u)(dev);
    uint32_t queued = MGET(&P_STATE->p1_queued);
    uint32_t next = MGET(&P_STATE->p1_next);
    uint32_t scan = MGET(&P_STATE->p1_scan);
    return ((sa >> 32) == P_STATE->pool_hi && (uint32_t)sa - addr < span) ||
           (queued && queued - addr < span) ||
           (next && next - addr < span) ||
           (scan && scan - addr < span);
}

static MLUT_NOINLINE int pin_private(uint32_t low, uint32_t high) {
    struct mlut_cp_state *m = P_STATE;
    return MGET(&m->pool_outs) && high == (m->pool_hi == 5u) &&
           low - m->pool_lo - P_WORK < m->pool_bytes-P_WORK;
}

/* P1 address setter (sole updater of p1_scan/p1_next/panel_vd). */
int32_t mlut_p1_address(uint32_t port, const uint32_t *a) {
    int32_t rc = ((int32_t (*)(uint32_t, const uint32_t *))0x00b2aa35u)(port, a);
    if (port == 0xebu) {
        uint32_t low = (a[3] << 24) | a[2];
        int owned = pin_private(low, a[3] >> 8);
        if (!rc) {
            struct mlut_cp_state *m = P_STATE;
            uint32_t prev = MGET(&m->p1_next);
            /* Keep the last distinct scan across repeated presentations.
             * Two consecutive stock addresses drain both reservations. */
            if (!owned || prev!=low) {
                MSET(&m->p1_scan, prev);
                MSET(&m->p1_next, owned ? low : 0u);
            }
            mlut_inc(&m->panel_vd);
        } else if (owned || MGET(&P_STATE->p1_next)) mlut_skip_bits(128u);
    }
    return rc;
}

static MLUT_NOINLINE uint32_t mlut_photo_disp(uint32_t dev) {
    return (dev == 2u || (dev == 4u && !mlut_evf_high_fps())) &&
           MGET(&P_STATE->enabled) && mlut_photo_ee();
}

/* Check the P1 read port before a private handoff or a stock restore. */
uint32_t mlut_vph_skip(uint32_t dev, uint32_t *pa) {
    uint32_t skip = ((uint32_t (*)(uint32_t))0x00b890edu)(dev);
    if (!skip && mlut_photo_disp(dev) &&
        ((const volatile uint32_t *)0x0193e9a0u)[dev - 2u] == 1u) {
        uint32_t prev = MGET(&P_STATE->p1_next);
        if (!prev && !pin_private(pa[0],pa[1])) return 0u;
        if (!((uint32_t (*)(uint32_t))0x00b2a16fu)(0xebu)) return 0u;
        mlut_skip_bits(64u);
        /* As at 0xb9bb56, only a fresh head may post a completion. */
        if (((const uint8_t *)pa)[-7] != 1u) pa[34]=0u;
        return 1u;
    }
    return skip;
}

/* Keep P1 geometry and address updates together on photo MLUT displays. */
void mlut_vph_commit(uint32_t dev, uint32_t arg1) {
    typedef void (*fn_ab8e_t)(uint32_t, uint32_t);
    typedef uint32_t (*fn_92f8_t)(uint32_t);
    typedef void (*fn_c166_t)(uint32_t);
    uint32_t lock = mlut_photo_disp(dev);
    uint32_t cpsr = 0u;
    if (lock) {
        __asm__ volatile ("mrs %0, cpsr\n\tcpsid i" : "=r"(cpsr) :: "memory");
    }
    ((fn_ab8e_t)0x00b9ab8fu)(dev, arg1);
    if (!((fn_92f8_t)0x00b892f9u)(dev)) {
        ((fn_c166_t)0x00b9c167u)(dev);
    }
    if (lock && !(cpsr & 0x80u)) {
        __asm__ volatile ("cpsie i" ::: "memory");
    }
}

/* Simple transfer uses its own per-channel scratch. Request the stock
 * bit-31 handle (arg 4 == 0) for W1 DCE. Never edit a handle or a Pin. */
static MLUT_NOINLINE unsigned pin_render(struct mlut_cp_state *m, uint32_t addr, uint32_t gen, uint32_t wh, uint32_t dev) {
    typedef int32_t (*open_fn)(uint32_t,uint32_t,uint32_t*,uint32_t,uint32_t,uint32_t*);
    typedef int32_t (*fx)(uint32_t*,uint32_t*,uint32_t*);
    uint32_t h=0,mode=0,ch=4,reason=9;
    if (((open_fn)0x00524e39u)(15,1,&h,0,0,&mode)) {
        /* Open can reserve a channel and assign a handle before failing. */
        if (!h) return 8;
        reason=8;
        goto close;
    }
    if (!(h>>31) || mlut_resolve_handle(&h,&ch) || ch>=4) goto close;
    MSET(&m->ch_loaded_gen[ch],0);
    if (!mlut_photo_ee() || !mlut_load(m,ch,gen,4)) goto close;
    uint32_t *a=m->params;
    cp_zero32(a, 202u);
    uint32_t w=wh&0xffffu, ht=wh>>16;
    for(unsigned i=0;i<2;i++) {
        uint32_t *d=a+4+84*i;
        d[0]=0x10000;
        d[2]=i?addr:m->pool_lo;
        d[3]=m->pool_hi;
        d[4]=d[8]=d[12]=w;
        d[5]=d[9]=d[13]=ht;
        d[18]=i?3u:1u;
    }
    a[200]=1;
    /* 0x6c3d4e uses time parameters, not dimensions (222/128 for photo PACK10). */
    uint32_t qos[2]={0x10704u,222u|(128u<<16)};
    reason=10;
    if (((int32_t (*)(uint32_t,const uint32_t*,uint32_t*))0x00525b0du)(1,qos,&h) ||
        mlut_read_cap_users() || mlut_read_lv_stale()) goto close;
    /* Open and LUT upload may sleep while the VPH receiver advances. */
    uint32_t big = (addr == pin_addr(P_BIG_IDX));
    if (pin_front(dev, big ? m->pool_lo + P_WORK : addr, big ? P_BIG_SPAN : P_OUT)) { reason=15; goto close; }
    if (!mlut_photo_ee()) goto close;
    m->fx_cb[0]=2; m->fx_cb[1]=(uintptr_t)pin_fx_complete;
    m->fx_wh=wh;
    MSET(&m->fx_result,~0u);
    MSET(&m->fx_mask,1u<<ch);
    MSET(&m->fx_routed,0);
    int32_t rc=((fx)0x00b72ccfu)(a,m->fx_cb,&h);
    MSET(&m->fx_mask,0u);
    reason=11;
    if (!rc) {
        uint32_t status=pin_wait(&m->fx_result, big ? 40u : 12u);
        /* Stock VfxClose (0x00b72730 -> 0x005251c0) does NOT halt active DMA
         * and unconditionally asserts SoC reset + clock gate; never close on timeout. */
        if (status==~0u) {m->poison=1;return 12;}
        if (!status && MGET(&m->fx_routed)==2) reason=0;
    }
close:
    if (ch<4) MSET(&m->ch_loaded_gen[ch],0u);
    if (MGET(&m->dma_inflight) || ((cap_close_fn)0x00b72731u)(&h)) {
        m->poison=1;return 13;
    }
    return reason;
}

static int pin_mode(void) {
    return mlut_photo_ee() && *(const volatile uint32_t *)OPD_RUN_STATE_VA==2u &&
        ((*(const volatile uint32_t *)0x016509bcu>>16)&31u)<=6u;
}

static MLUT_NOINLINE int pin_ok(uint32_t big) {
    return big ? mlut_photo_ee() : pin_mode();
}

static MLUT_NOINLINE int pin_slot_busy(const struct mlut_cp_state *m, uint32_t dev, uint32_t idx) {
    /* Every slot overlapped by a large output gets the same deadline. */
    int big=(idx==P_BIG_IDX);
    return (!big && idx>=m->pool_outs) || pin_slot_cool(m,big ? 2u : idx) ||
           pin_front(dev,pin_addr(idx),big ? P_BIG_OUT : P_OUT);
}

static MLUT_NOINLINE int pin_pool_busy(const struct mlut_cp_state *m, uint32_t dev, uint32_t check_mask) {
    if (pin_front(dev, m->pool_lo + P_WORK, P_BIG_SPAN)) return 1;
    uint32_t n = m->pool_outs;
    uint32_t mask = check_mask ? MGET(&m->out_busy_mask) : 0u;
    for (uint32_t k = 0u; k < n; ++k) {
        if ((mask & (1u << k)) || pin_slot_cool(m, k)) return 1;
    }
    return 0;
}

static MLUT_NOINLINE uint32_t pin_choose(struct mlut_cp_state *m,uint32_t dev,uint32_t big) {
    uint32_t n_outs=m->pool_outs;
    /* Old source ownership does not imply a display reference. Discard
     * private copies once the queue, scanout and both deadlines permit.
     * Auto-review keeps its reservation across small frame submissions. */
    for (unsigned i=0; i<8u; ++i) {
        struct pin_slot *q=&m->slots[i];
        if (MGET(&q->phase)!=P_DONE) continue;
        uint32_t old=q->out_idx;
        if ((big || old!=P_BIG_IDX) && !pin_slot_busy(m, dev, old) &&
            mlut_swap(&q->phase, P_DONE, P_IDLE)) pin_mask_clear(m, old);
    }
    if (big) {
        if (m->pool_bytes<P_BIG_OUT_OFF+P_BIG_OUT || pin_pool_busy(m, dev, 1u)) return 0xffu;
        /* The large decode overwrites normal output space. */
        MSET(&m->ready_wh,0u);
        return P_BIG_IDX;
    } else {
        uint32_t big_busy=0u;
        if (m->big_live) {
            big_busy=pin_front(dev,pin_addr(P_BIG_IDX),P_BIG_OUT);
            if (!big_busy) m->big_live=0u;
        }
        uint32_t k=m->out_cursor;
        for (unsigned j=0;j<n_outs;j++,k++) {
            if (k>=n_outs) k=0u;
            if (big_busy && k>=2u) continue;
            if (MGET(&m->ready_wh) && k==m->ready_idx) continue;
            if ((MGET(&m->out_busy_mask)&(1u<<k)) || pin_slot_busy(m, dev, k)) continue;
            m->out_cursor=k+1u;
            return k;
        }
    }
    return 0xffu;
}

static MLUT_NOINLINE unsigned pin_transfer(struct mlut_cp_state *m,const uint32_t *frame,uint32_t chosen,uint32_t gen,uint32_t epoch) {
    unsigned rc,wh=frame[2];
    rc=6;
    if (!mlut_photo_ee()) return rc;
    rc=5;
    int decoded=pin_decode(m,frame);
    if (decoded!=1) { if (decoded==2) rc=15; return rc; }
    rc=6;
    if (!mlut_swap(&m->start_busy,0,1)) return rc;
    if (mlut_claim(m,0)) {
        mlut_refresh_cache(m);
        if (!MGET(&m->dma_inflight) && !mlut_read_cap_users() && !MGET(&m->fault) &&
            mlut_photo_ee() && MGET(&m->enabled) && MGET(&m->lut_ready) &&
            gen==mlut_read_lut_gen() && epoch==mlut_read_lv_epoch()) {
            rc=pin_render(m,pin_addr(chosen),gen,wh,frame[26]);
            if (!rc && (!mlut_photo_ee() || epoch!=mlut_read_lv_epoch()
                || mlut_read_cap_users())) rc=7;
        }
        MSET(&m->transaction_busy,0);
    }
    MSET(&m->start_busy,0);
    return rc;
}

static MLUT_NOINLINE int pin_run(struct mlut_cp_state *m,struct pin_slot *p,uint32_t *frame,const uint32_t *owner) {
    uint32_t wh=frame[2], sa=frame[0], hi=frame[1], crt=frame[35];
    uint32_t bytes=(wh&65535u)*(wh>>16), big=(bytes>P_PIX);
    uint32_t gen=mlut_read_lut_gen(), epoch=mlut_read_lv_epoch();
    uint32_t ready_match=(MGET(&m->ready_wh)==wh && epoch==m->ready_epoch);
    uint32_t serial=p ? p->serial : m->ready_serial+1u;
    if (ready_match) {
        if (p && serial==m->ready_serial) return 0;
        if (!big && mlut_pin_older(serial,m->ready_serial,crt,m->ready_crt)) {
            mlut_skip_bits(16u);
            return 0;
        }
    }
    uint32_t orig_sa=sa, orig_hi=hi;
    if (!big) {
        /* 5.21: Decode previous frame (pending) after >=1 VD while its Pin is
         * alive; never synchronously read in-flight frame_N. */
        uint32_t *pd=m->pend, vd=P_VD&0xffffffu;
        uint32_t p_wh=pd[0], p_ser=pd[1], p_crt=pd[2], p_vd=pd[3];
        struct pin_slot *ps=m->pend_slot;
        if (p && (!p_ser || (int32_t)(serial-p_ser)>0)) {
            pd[0]=wh; pd[1]=serial; pd[2]=crt&0xffffffu; pd[3]=vd;
            m->pend_slot=p;
        }
        if (ready_match && p_ser && p_ser==m->ready_serial) return 0;
        const uint32_t *po=ps ? ps->owner : 0;
        if (!p_ser || !po || p_wh!=wh) return 17;
        if (vd==p_vd || (p_crt && vd==p_crt)) return 18;
        p=ps; owner=po; sa=ps->sa; hi=po[3]; serial=p_ser; crt=p_crt;
    }
    unsigned phase=p ? MGET(&p->phase) : P_EMPTY;
    if (phase==P_DONE) {
        unsigned old=p->out_idx;
        if (!mlut_swap(&p->phase,P_DONE,P_IDLE)) return 2;
        pin_hold_out(m,old,~0u);
    } else if (phase!=P_IDLE) return 1;
    if (m->poison) return 13;
    if (m->cool&255u) return (--m->cool)>>8; /* reason:count */
    if (mlut_sns_dpn() || mlut_read_cap_users()) return 3;
    if (!pin_memory(m)) {m->cool=(4u<<8)|60;return 4;}
    if (!pin_ok(big) || !MGET(&m->enabled) || mlut_read_cap_users() || epoch!=mlut_read_lv_epoch()) return 6;
    if (!mlut_swap(&p->phase,P_IDLE,P_READING)) return 2;
    /* DMM may have slept through a last drop and slot reassignment. */
    uint32_t chosen=0xffu;
    unsigned rc=2;
    if (p->serial!=serial || p->sa!=sa || p->owner!=owner || owner[2]!=sa || owner[3]!=hi ||
        owner[4]<bytes) goto out;
    /* A8 may also back our own pool. Never read our scratch or outputs. */
    if (hi==m->pool_hi && (sa-m->pool_lo < m->pool_bytes || m->pool_lo-sa < bytes)) goto out;
    chosen=pin_choose(m,frame[26],big);
    if (chosen==0xffu) { rc=15; goto out; }
    frame[0]=sa; frame[1]=hi;
    rc=pin_transfer(m,frame,chosen,gen,epoch);
    frame[0]=orig_sa; frame[1]=orig_hi;
out:
    if (!rc) {
        mlut_or_atomic(&m->out_busy_mask, (chosen == P_BIG_IDX) ? P_BIG_MASK : (1u << chosen));
        p->out_idx=chosen;
    }
    if (!mlut_swap(&p->phase,P_READING,rc?P_IDLE:P_DONE)) {
        if (!rc) pin_hold_out(m,chosen,~0u);
        pin_clear_slot(p);
        return 2;
    }
    if (!rc) {
        /* Only publish a completed transfer after VFX callback, routing
         * and input ownership checks. No dependency on the source lifetime. */
        m->ready_idx=chosen;
        m->ready_crt=crt;
        m->ready_serial=serial;
        m->ready_epoch=epoch;
        MSET(&m->ready_wh,wh);
    }
    return rc;
}

static __attribute__((always_inline)) inline uint32_t pin_ready(struct mlut_cp_state *m,uint32_t wh,uint32_t big) {
    if (MGET(&m->ready_wh)==wh && m->ready_epoch==mlut_read_lv_epoch() &&
        MGET(&m->enabled) && pin_ok(big)) return pin_addr(m->ready_idx);
    return 0;
}

/* Use a stack-local address for exactly one stock submit.
 * Source object, metadata, post-submit diagnostics and release all see
 * the original address. Video modes (MOVIE_EE / MOVIE_REC) pass through
 * immediately with zero DMM/RC/VFX intervention. */
int32_t mlut_submit(uint32_t *d,uint32_t redisplay) {
    typedef int32_t (*submit_fn)(uint32_t*,uint32_t);
    submit_fn submit=(submit_fn)0x006b2a05u;
    struct mlut_cp_state *m=P_STATE;
    mlut_cp_on_vdf_yuv(d);
    if (!d || !MGET(&m->enabled) || !mlut_photo_ee() ||
        (d[26] == 4u && mlut_evf_high_fps())) {
        m->big_live=0u;
        m->pend[1]=0u;
        MSET(&m->ready_wh,0u);
        goto passthrough;
    }
    if (d[26]!=2u && d[26]!=4u)
        return submit(d,redisplay);
    if (redisplay) mlut_skip_bits(32u);
    uint32_t wh=d[2], w=wh&0xffffu, h=wh>>16, pix=w*h, big=(pix>P_PIX), bad=0u;
    /* Observe input geometry before format checks, even on stock fallback.
     * Each display retains 904, 488 and other geometries independently. */
    uint32_t seen=wh==(1600u|(904u<<16)) ? 1u : wh==(1600u|(488u<<16)) ? 2u : 4u;
    mlut_or_atomic(&m->hq_diag,seen<<(d[26]==2u ? 2u : 5u));
    uint32_t hi=d[1];
    if (big) {
        if (hi!=8u || (w&31u) || (h&3u) || w>2048u || h>1408u || pix>P_BIG_PIX) bad|=1u;
    } else {
        /* Photo 1600-wide 904/488 R0 only. */
        if (hi && (hi!=8u || seen==4u)) bad|=1u;
        else if (w-64u>1536u || (w&63u) || h-64u>1024u || (h&7u) || pix>P_PIX) bad|=4u;
    }
    if (!bad && !pin_range(d[0],hi,pix)) bad|=2u;
    if (d[12]!=1u || d[13]!=1u || d[14]!=0u) bad|=8u;
    if (bad) {
        mlut_record_skip(m,d,bad);
        goto passthrough;
    }
    unsigned bw=0u;
    while (!mlut_swap(&m->pin_busy,0u,1u)) {
        if (++bw>8u || mlut_sns_dpn()) {
            mlut_record_skip(m,d,0u); /* contention counts separately from a VPH hold */
            goto passthrough;
        }
        mlut_delay();
    }
    uint32_t lo=d[0],dst=0,reason=1;
    struct pin_slot *p_found=0;
    const uint32_t *owner_found=0;
    int32_t rc=0;
    if (pin_ok(big)) {
        for(unsigned i=0;i<8u;i++) {
            struct pin_slot *p=&m->slots[i];
            const uint32_t *owner=p->owner;
            if (p->sa!=lo || !owner || owner[3]!=hi) continue;
            p_found=p; owner_found=owner;
            break;
        }
    } else reason=14;
    if (big) m->pend[1]=0u;
    for (unsigned pass=0u; ; ++pass) {
        if (reason!=14u) {
            reason=(uint32_t)pin_run(m,p_found,d,owner_found);
            if (d[26]==4u && reason) { m->lv_attempt++; m->lv_status |= 1u<<(reason&7u); }
        }
        if (!reason || (!big && reason!=14u)) {
            dst=pin_ready(m,wh,big);
            if (dst) reason=0;
            else if (!reason) reason=2;
        }
        __atomic_store_n(&m->last,reason,__ATOMIC_RELAXED);
        if (reason) __atomic_store_n(&m->last_fail,reason,__ATOMIC_RELAXED);
        if (pass && reason) break;
        if (!reason) {
            d[0]=dst; d[1]=m->pool_hi;
            if (big) m->big_live=1u;
            mlut_inc(&m->sent);
        }
        MSET(&m->p1_queued, reason ? 0u : dst);
        rc=submit(d,redisplay);
        d[0]=lo; d[1]=hi;
        if (pass || !big || !(reason==3u || reason==6u || reason==15u) ||
            !p_found || m->pool_bytes<P_BIG_OUT_OFF+P_BIG_OUT || mlut_sns_dpn()) break;
        uint32_t ready=0u;
        for (unsigned t=0u; t<160u; ++t) {
            if (!mlut_photo_ee() || !MGET(&m->enabled) || MGET(&p_found->phase)!=P_IDLE) break;
            if (!mlut_read_cap_users() && !pin_pool_busy(m, d[26], 0u)) { ready=1u; break; }
            mlut_delay();
        }
        if (!ready) break;
    }
    MSET(&m->pin_busy,0);
    return rc;
passthrough:
    MSET(&m->p1_queued, 0u);
    return submit(d,redisplay);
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
