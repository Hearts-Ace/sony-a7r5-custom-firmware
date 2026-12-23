/* CP OPD 1200+ zone metering waveform collector (V2) for Sony ILCE-7RM5 4.00. */
#include <stdint.h>
#include "wfm2_protocol.h"
#include "r5_dcal_proto.h"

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
    uint16_t gamma[3][49];               /* R, G, B x 49 pts (0..2047 direct or Q10 scale) */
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
    uint16_t stock_gamma[3][49];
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
};

_Static_assert(sizeof(struct wfm2_cp_state) <= 3200u, "CP WFM2+DCAL state must fit comfortably in 4 KiB RW");
_Static_assert((sizeof(struct wfm2_wire_frame) & 1u) == 0u, "Wire frame size must be 2-byte multiple");

/* Placed at CP_RW 0x01afb000 (sole .bss object in CP module, zeroed by wfm2_cp_late_loader.S). */
struct wfm2_cp_state g_wfm2_cp_state;

/*
 * 224-byte log-indexed C1-continuous extended-highlight knee LUT mapping
 * p = (raw - 5) * scale_b2c in [32, 460799] to 0..99% IRE (raw >= 4090 or p >= 460800 -> 100% IRE).
 * Index: msb = 31 - clz(p) in [5..18], idx = ((msb - 5) << 4) | ((p >> (msb - 4)) & 0xf).
 * S=90.0*sRGB(p/115200) below knee k0=0.60 smoothly joined to log shoulder up to x_max=4.0 (+4.47 EV):
 * 18% gray -> 41..42% IRE, 100% diffuse white (+2.47 EV) -> 83% IRE (warm zone); max error <= 1.15 IRE.
 */
static const uint8_t k_smap_to_ire_lut[224] = {
      0,   0,   0,   0,   0,   0,   0,   0,   0,   1,   1,   1,   1,   1,   1,   1,
      1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,
      1,   1,   1,   2,   2,   2,   2,   2,   2,   2,   2,   2,   2,   2,   2,   3,
      3,   3,   3,   3,   3,   3,   4,   4,   4,   4,   4,   4,   5,   5,   5,   5,
      5,   5,   6,   6,   6,   6,   7,   7,   7,   7,   7,   8,   8,   8,   8,   8,
      8,   9,   9,   9,  10,  10,  10,  11,  11,  11,  11,  12,  12,  12,  12,  13,
     13,  13,  14,  14,  15,  15,  15,  16,  16,  17,  17,  17,  18,  18,  18,  19,
     19,  20,  20,  21,  21,  22,  22,  23,  23,  24,  24,  25,  25,  26,  26,  26,
     27,  28,  29,  29,  30,  31,  31,  32,  33,  33,  34,  35,  35,  36,  36,  37,
     38,  39,  40,  41,  42,  43,  44,  44,  45,  46,  47,  48,  49,  49,  50,  51,
     52,  53,  55,  56,  57,  59,  60,  61,  62,  63,  64,  66,  67,  68,  69,  70,
     71,  73,  74,  76,  77,  78,  79,  80,  81,  81,  82,  83,  83,  84,  84,  85,
     85,  86,  87,  88,  88,  89,  90,  90,  91,  91,  92,  92,  92,  93,  93,  94,
     94,  95,  95,  96,  97,  97,  98,  98,  99,  99,  99,  99,  99, 100, 100, 100,
};

/* Stock 0x00cace60 4-entry 64-bit SA -> 32-bit CP VA translation with full range validation. */
static inline uintptr_t opd_sa_to_va(uint32_t sa_lo, uint32_t sa_hi, uint32_t byte_len) {
    uint32_t va = 0u;
    if (sa_hi == 5u) {
        if (sa_lo < 0x7e000000u && byte_len <= 0x7e000000u - sa_lo) {
            va = sa_lo + 0x80000000u;
        }
    } else if (sa_hi == 8u) {
        if (sa_lo != 0u && sa_lo < 0x80000000u && byte_len <= 0x80000000u - sa_lo) {
            va = sa_lo;
        }
    } else if (sa_hi == 0u) {
        if (sa_lo >= 0xfe000000u && sa_lo < 0xfe500000u && byte_len <= 0xfe500000u - sa_lo) {
            va = sa_lo;
        } else if (sa_lo >= 0xfe800000u && sa_lo < 0xfed00000u && byte_len <= 0xfed00000u - sa_lo) {
            va = sa_lo;
        }
    }
    if ((va & 1u) != 0u) {
        return 0u;
    }
    return (uintptr_t)va;
}

static inline uint32_t smap_to_ire(uint32_t raw, uint32_t scale) {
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
    return k_smap_to_ire_lut[idx];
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

static uint32_t read_active_custom_aspect(struct wfm2_cp_state *s) {
    const volatile uint32_t *desc = (const volatile uint32_t *)(uintptr_t)WFM_ASPECT_DESC_VA;
    uintptr_t base = desc[1];
    if (desc[0] != WFM_ASPECT_DESC_MAGIC_V2 || base == 0u) {
        s->last_aspect = 0u;
        return 0u;
    }
    const volatile uint32_t *seq_p = (const volatile uint32_t *)(base + 0u);
    const volatile uint32_t *sel_p = (const volatile uint32_t *)(base + 8u);
    if (*(const volatile uint32_t *)(uintptr_t)CP_GFW_ASPECT_VA != 2u) {
        s->last_aspect = 0u;
        return 0u;
    }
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

static void zero_u16(uint8_t *dst, uint32_t count_u16) {
    volatile uint16_t *p = (volatile uint16_t *)dst;
    for (uint32_t i = 0u; i < count_u16; ++i) {
        p[i] = 0u;
    }
}

static uint32_t lwb_get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void lwb_put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t lwb_fnv(const uint8_t *p, uint32_t n, uint32_t skip_chk) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0u; i < n; ++i) {
        uint8_t b = (skip_chk != 0u && i >= 12u && i < 16u) ? 0u : p[i];
        h ^= b;
        h *= 16777619u;
    }
    return h;
}

static int lwb_send_notify(uint8_t has_lens, uint32_t lens_crc, const uint8_t name[LWB_NAME_LEN]) {
    typedef int (*fn_alloc_t)(uint32_t, void **, uint32_t, uint32_t);
    typedef void (*fn_set_src_t)(void *, uint32_t);
    typedef int (*fn_send_t)(uint32_t, void *);
    typedef int (*fn_free_t)(uint32_t, void *);
    void *allocation = 0;
    if (((fn_alloc_t)(uintptr_t)0x0053c221u)(WFM2_IPC_AP_SRC, &allocation, LWB_NOTIFY_LEN, 0u) != 0
        || allocation == 0) {
        return 0;
    }
    uint8_t *q = (uint8_t *)allocation;
    ((fn_set_src_t)(uintptr_t)0x00baaaa1u)(q, WFM2_IPC_CP_QUEUE);
    for (uint32_t i = 0u; i < LWB_NOTIFY_LEN; ++i) {
        q[i] = 0u;
    }
    q[0] = LWB_IPC_TAG;
    q[1] = LWB_IPC_VER;
    q[2] = LWB_OP_LENS_NOTIFY;
    q[3] = has_lens;
    lwb_put32(q + 4u, LWB_MAGIC);
    lwb_put32(q + 8u, lens_crc);
    for (uint32_t i = 0u; i < LWB_NAME_LEN; ++i) {
        q[16u + i] = name[i];
    }
    lwb_put32(q + 12u, lwb_fnv(q, LWB_NOTIFY_LEN, 1u));
    if (((fn_send_t)(uintptr_t)0x0053bb55u)(WFM2_IPC_AP_SRC, q) != 0) {
        (void)((fn_free_t)(uintptr_t)0x0053c31du)(WFM2_IPC_AP_SRC, q);
        return 0;
    }
    return 1;
}

static uint32_t lwb_read_lens(uint8_t *out_has_lens, uint8_t name[LWB_NAME_LEN]) {
    for (uint32_t i = 0u; i < LWB_NAME_LEN; ++i) {
        name[i] = 0u;
    }
    uint8_t has_lens = 0u;
    uint32_t cur_crc = 0u;
    uint32_t is_emount = *(const volatile uint32_t *)(uintptr_t)0x0110b420u;
    uint32_t handshake = *(const volatile uint32_t *)(uintptr_t)0x018c94d0u;
    const uint8_t *bl = *(const uint8_t * const volatile *)(uintptr_t)0x018c96ecu;
    if (is_emount == 1u && handshake >= 2u && bl != 0) {
        const volatile uint8_t *raw = (const volatile uint8_t *)(bl + 0x17bu);
        uint32_t len = 0u;
        uint32_t bad = 0u;
        while (len < LWB_NAME_LEN) {
            uint8_t c = raw[len];
            if (c == 0u) break;
            if (c < 0x20u || c >= 0x7fu) { bad = 1u; break; }
            name[len++] = c;
        }
        if (bad == 0u) {
            while (len > 0u && name[len - 1u] == (uint8_t)' ') {
                name[--len] = 0u;
            }
            if (len > 0u) {
                has_lens = 1u;
                cur_crc = lwb_fnv(name, LWB_NAME_LEN, 0u);
                if (cur_crc == 0u) cur_crc = 1u;
            }
        } else {
            for (uint32_t i = 0u; i < LWB_NAME_LEN; ++i) name[i] = 0u;
        }
    }
    if (out_has_lens != 0) {
        *out_has_lens = has_lens;
    }
    return cur_crc;
}

static void lwb_check_and_notify(uint32_t force_notify) {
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
    int32_t v = (int32_t)(raw & 0x7ffu);
    if (v & 0x400) v -= 0x800;
    return v;
}
static inline uint16_t dcal_clamp_s11(int32_t v) {
    if (v > 1023) v = 1023;
    if (v < -1024) v = -1024;
    return (uint16_t)(v & 0x7ff);
}
static inline uint32_t dcal_clamp_u8_gain(uint32_t v) {
    if (v < 1u) return 1u;
    if (v > 255u) return 255u;
    return v;
}
static inline uint16_t dcal_clamp_u11(uint32_t v) {
    return (v > 2047u) ? 2047u : (uint16_t)v;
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
            uint8_t *dp = (uint8_t *)dst;
            const uint8_t *sp = (const uint8_t *)src;
            for (uint32_t i = 0u; i < len; ++i) {
                dp[i] = sp[i];
            }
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

static void dcal_emit_gain(const struct dcal_cp_lcd_state *d, uint32_t r, uint32_t g, uint32_t b, uint32_t phys_ch) {
    uint16_t gain[3];
    if ((dcal_snapshot(d, DCAL_F_GAIN, gain, d->gain_q8, sizeof(gain), 0) & DCAL_F_GAIN) != 0u) {
        r = dcal_clamp_u8_gain((r * (uint32_t)gain[0] + 128u) >> 8);
        g = dcal_clamp_u8_gain((g * (uint32_t)gain[1] + 128u) >> 8);
        b = dcal_clamp_u8_gain((b * (uint32_t)gain[2] + 128u) >> 8);
    }
    ((r5_vph_rgb_gain_fn)(uintptr_t)R5_VPH_WR_RGB_GAIN_FN)(r, g, b, phys_ch);
}

static void dcal_emit_mtx2(const struct dcal_cp_lcd_state *d, const uint16_t *stock_mtx, uint32_t phys_ch) {
    int16_t m[9];
    if ((dcal_snapshot(d, DCAL_F_MTX2, m, d->mtx2, sizeof(m), 0) & DCAL_F_MTX2) != 0u) {
        uint16_t out[9];
        int32_t b[9];
        /* Hardware VPH MTX2 is column-major: hw[col*3+row] = M[row][col]. */
        for (uint32_t row = 0u; row < 3u; ++row) {
            for (uint32_t col = 0u; col < 3u; ++col) {
                b[row * 3u + col] = dcal_sext_s11(stock_mtx[col * 3u + row]);
            }
        }
        for (uint32_t row = 0u; row < 3u; ++row) {
            int32_t a0 = (int32_t)m[row * 3u + 0u];
            int32_t a1 = (int32_t)m[row * 3u + 1u];
            int32_t a2 = (int32_t)m[row * 3u + 2u];
            for (uint32_t col = 0u; col < 3u; ++col) {
                int32_t sum = a0 * b[0u + col] + a1 * b[3u + col] + a2 * b[6u + col];
                out[col * 3u + row] = dcal_clamp_s11((sum + 256) >> 9);
            }
        }
        ((r5_vph_mtx2_fn)(uintptr_t)R5_VPH_WR_MTX2_FN)(out, phys_ch);
    } else {
        ((r5_vph_mtx2_fn)(uintptr_t)R5_VPH_WR_MTX2_FN)(stock_mtx, phys_ch);
    }
}

static void dcal_emit_gamma(const struct dcal_cp_lcd_state *d, const uint16_t *stock_gam, uint32_t phys_ch) {
    uint16_t out[3 * 49];
    uint32_t f = dcal_snapshot(d, DCAL_F_GAMMA_DIRECT | DCAL_F_GAMMA_SCALE, out, d->gamma, sizeof(out), 0);
    if ((f & (DCAL_F_GAMMA_DIRECT | DCAL_F_GAMMA_SCALE)) != 0u) {
        if ((f & DCAL_F_GAMMA_DIRECT) == 0u) {
            for (uint32_t i = 0u; i < 3u * 49u; ++i) {
                uint32_t gs = (uint32_t)(stock_gam[i] & 0x7ffu);
                out[i] = dcal_clamp_u11((gs * (uint32_t)out[i] + 512u) >> 10);
            }
        }
        ((r5_vph_gamma_fn)(uintptr_t)R5_VPH_WR_GAMMA_FN)(out, phys_ch);
        return;
    }
    ((r5_vph_gamma_fn)(uintptr_t)R5_VPH_WR_GAMMA_FN)(stock_gam, phys_ch);
}

void dcal_cp_on_rgb_gain(uint32_t r, uint32_t g, uint32_t b, uint32_t phys_ch, uint32_t disp) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    if (phys_ch == 1u && disp != 0u) {
        __atomic_store_n(&d->evf_active, 1u, __ATOMIC_RELEASE);
    }
    if (disp != 0u || phys_ch != 1u) {
        ((r5_vph_rgb_gain_fn)(uintptr_t)R5_VPH_WR_RGB_GAIN_FN)(r, g, b, phys_ch);
        return;
    }
    __atomic_store_n(&d->evf_active, 0u, __ATOMIC_RELEASE);
    d->stock_gain[0] = (uint8_t)r;
    d->stock_gain[1] = (uint8_t)g;
    d->stock_gain[2] = (uint8_t)b;
    __atomic_fetch_or(&d->stock_valid_mask, DCAL_SV_GAIN, __ATOMIC_RELEASE);
    dcal_emit_gain(d, r, g, b, phys_ch);
}

void dcal_cp_on_mtx2(const uint16_t *mtx9, uint32_t phys_ch, uint32_t disp) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    if (phys_ch == 1u && disp != 0u) {
        __atomic_store_n(&d->evf_active, 1u, __ATOMIC_RELEASE);
    }
    if (disp != 0u || phys_ch != 1u || mtx9 == 0) {
        ((r5_vph_mtx2_fn)(uintptr_t)R5_VPH_WR_MTX2_FN)(mtx9, phys_ch);
        return;
    }
    __atomic_store_n(&d->evf_active, 0u, __ATOMIC_RELEASE);
    for (uint32_t i = 0u; i < 9u; ++i) {
        d->stock_mtx2[i] = mtx9[i];
    }
    __atomic_fetch_or(&d->stock_valid_mask, DCAL_SV_MTX2, __ATOMIC_RELEASE);
    dcal_emit_mtx2(d, mtx9, phys_ch);
}

static void dcal_maybe_emit_dsi(struct dcal_cp_lcd_state *d);

static const uint8_t k_chroma4q_unity[32] = {
    0x40u, 0x40u, 0x40u, 0x40u, 0x40u, 0x40u, 0x40u, 0x40u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x40u, 0x40u, 0x40u, 0x40u, 0x40u, 0x40u, 0x40u, 0x40u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
};
static const uint8_t k_enh8_zeros[8] = {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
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
    if (phys_ch == 1u && disp != 0u) {
        /* EVF became active on VPH P1: track EVF ownership and bump dsi_gen for next EVF->LCD switch. */
        __atomic_store_n(&d->evf_active, 1u, __ATOMIC_RELEASE);
        __atomic_fetch_add(&d->dsi_gen, 1u, __ATOMIC_RELEASE);
    }
    if (disp != 0u || phys_ch != 1u || gam49x3 == 0) {
        ((r5_vph_gamma_fn)(uintptr_t)R5_VPH_WR_GAMMA_FN)(gam49x3, phys_ch);
        return;
    }
    __atomic_store_n(&d->evf_active, 0u, __ATOMIC_RELEASE);
    for (uint32_t c = 0u; c < 3u; ++c) {
        for (uint32_t i = 0u; i < 49u; ++i) {
            d->stock_gamma[c][i] = gam49x3[c * 49u + i];
        }
    }
    __atomic_fetch_or(&d->stock_valid_mask, DCAL_SV_GAMMA, __ATOMIC_RELEASE);
    dcal_emit_gamma(d, gam49x3, phys_ch);
    dcal_maybe_emit_dsi(d);
}

static void dcal_emit_chroma4q(const struct dcal_cp_lcd_state *d, const uint8_t *stock_c32, uint32_t phys_ch) {
    uint8_t local_c32[32];
    uint32_t f = dcal_snapshot(d, DCAL_F_CHROMA4Q_CUSTOM, local_c32, d->chroma4q, 32u, 0);
    const uint8_t *src = ((f & DCAL_F_CHROMA4Q_CUSTOM) != 0u) ? local_c32
                       : ((f & DCAL_F_CHROMA4Q_BYPASS) != 0u) ? k_chroma4q_unity : stock_c32;
    ((r5_vph_chroma4q_fn)(uintptr_t)R5_VPH_WR_CHROMA4Q_FN)(src, phys_ch);
}

static void dcal_emit_enh_en(const struct dcal_cp_lcd_state *d, uint32_t stock_en, uint32_t phys_ch) {
    uint8_t custom_en = 0u;
    uint32_t f = dcal_snapshot(d, DCAL_F_ENH8_CUSTOM, &custom_en, &d->enh_en, 1u, 0);
    uint32_t out_en = ((f & DCAL_F_ENH8_CUSTOM) != 0u) ? (uint32_t)custom_en
                    : ((f & DCAL_F_ENH8_BYPASS) != 0u) ? 0u : stock_en;
    ((r5_vph_enh_en_fn)(uintptr_t)R5_VPH_WR_ENH_EN_FN)(out_en, phys_ch);
}

static void dcal_emit_enh8(const struct dcal_cp_lcd_state *d, const uint8_t *stock_p8, uint32_t phys_ch) {
    uint8_t local_p8[8];
    uint32_t f = dcal_snapshot(d, DCAL_F_ENH8_CUSTOM, local_p8, d->enh8, 8u, 0);
    const uint8_t *src = ((f & DCAL_F_ENH8_CUSTOM) != 0u) ? local_p8
                       : ((f & DCAL_F_ENH8_BYPASS) != 0u) ? k_enh8_zeros : stock_p8;
    ((r5_vph_enh8_fn)(uintptr_t)R5_VPH_WR_ENH8_FN)(src, phys_ch);
}

static void dcal_emit_cabc_en(const struct dcal_cp_lcd_state *d, uint32_t stock_en, uint32_t phys_ch) {
    uint8_t custom_en = 0u;
    uint32_t f = dcal_snapshot(d, DCAL_F_VPH_CABC_CUSTOM, &custom_en, &d->vph_cabc_en, 1u, 0);
    uint32_t out_en = ((f & DCAL_F_VPH_CABC_CUSTOM) != 0u) ? (uint32_t)custom_en
                    : ((f & DCAL_F_VPH_CABC_BYPASS) != 0u) ? 0u : stock_en;
    ((r5_vph_u32_fn)(uintptr_t)R5_VPH_WR_CABC_EN_FN)(out_en, phys_ch);
}

static void dcal_emit_cabc_mode(const struct dcal_cp_lcd_state *d, uint32_t stock_mode, uint32_t phys_ch) {
    uint8_t custom_mode = 0u;
    uint32_t f = dcal_snapshot(d, DCAL_F_VPH_CABC_CUSTOM, &custom_mode, &d->vph_cabc_mode, 1u, 0);
    uint32_t out_mode = ((f & DCAL_F_VPH_CABC_CUSTOM) != 0u) ? (uint32_t)custom_mode
                      : ((f & DCAL_F_VPH_CABC_BYPASS) != 0u) ? 0u : stock_mode;
    ((r5_vph_u32_fn)(uintptr_t)R5_VPH_WR_CABC_MODE_FN)(out_mode, phys_ch);
}

static void dcal_emit_cabc_p4(const struct dcal_cp_lcd_state *d, const uint8_t *stock_p4, uint32_t phys_ch) {
    uint8_t local_p4[4];
    uint32_t f = dcal_snapshot(d, DCAL_F_VPH_CABC_CUSTOM, local_p4, d->vph_cabc_p4, 4u, 0);
    const uint8_t *src = ((f & DCAL_F_VPH_CABC_CUSTOM) != 0u) ? local_p4
                       : ((f & DCAL_F_VPH_CABC_BYPASS) != 0u) ? k_cabc_p4_bypass : stock_p4;
    ((r5_vph_u8p_fn)(uintptr_t)R5_VPH_WR_CABC_P4_FN)(src, phys_ch);
}

static void dcal_emit_cabc_sub_en(const struct dcal_cp_lcd_state *d, uint32_t stock_en, uint32_t phys_ch) {
    uint8_t custom_en = 0u;
    uint32_t f = dcal_snapshot(d, DCAL_F_VPH_CABC_SUB, &custom_en, &d->vph_cabc_sub_en, 1u, 0);
    uint32_t out_en = ((f & DCAL_F_VPH_CABC_SUB) != 0u) ? (uint32_t)custom_en : stock_en;
    ((r5_vph_u32_fn)(uintptr_t)R5_VPH_WR_CABC_SUB_EN_FN)(out_en, phys_ch);
}

static void dcal_emit_cabc_sub6(const struct dcal_cp_lcd_state *d, const uint8_t *stock_p6, uint32_t phys_ch) {
    uint8_t local_p6[6] __attribute__((aligned(2)));
    uint32_t f = dcal_snapshot(d, DCAL_F_VPH_CABC_SUB, local_p6, d->vph_cabc_sub6, 6u, 0);
    const uint8_t *src = ((f & DCAL_F_VPH_CABC_SUB) != 0u) ? local_p6 : stock_p6;
    ((r5_vph_u8p_fn)(uintptr_t)R5_VPH_WR_CABC_SUB6_FN)(src, phys_ch);
}

static void dcal_emit_ycc2rgb(const struct dcal_cp_lcd_state *d, const uint16_t *stock_m9, uint32_t phys_ch) {
    uint16_t local_m9[9];
    uint32_t f = dcal_snapshot(d, DCAL_F_YCC2RGB_CUSTOM, local_m9, d->ycc2rgb, sizeof(local_m9), 0);
    const uint16_t *src = ((f & DCAL_F_YCC2RGB_CUSTOM) != 0u) ? local_m9
                        : ((f & DCAL_F_YCC2RGB_BT709) != 0u) ? k_ycc2rgb_bt709 : stock_m9;
    ((r5_vph_u16p_fn)(uintptr_t)R5_VPH_WR_YCC2RGB_FN)(src, phys_ch);
}

static void dcal_maybe_emit_dsi(struct dcal_cp_lcd_state *d) {
    if (__atomic_load_n(&d->dsi_applied_gen, __ATOMIC_ACQUIRE)
        == __atomic_load_n(&d->dsi_gen, __ATOMIC_ACQUIRE)) {
        return;
    }
    uint32_t fast_gen = 0u;
    if ((dcal_snapshot(d, 0u, 0, 0, 0u, &fast_gen) & DCAL_F_DSI_WRCABC) == 0u) {
        return;
    }
    if (__atomic_load_n(&d->dsi_applied_gen, __ATOMIC_ACQUIRE) == fast_gen) {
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
            for (uint32_t i = 0u; i < (0x258u / 4u); ++i) {
                pkt[i] = 0u;
            }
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

void dcal_cp_on_chroma4q(const uint8_t *c32, uint32_t phys_ch, uint32_t disp) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    if (phys_ch == 1u && disp != 0u) {
        __atomic_store_n(&d->evf_active, 1u, __ATOMIC_RELEASE);
    }
    if (disp != 0u || phys_ch != 1u || c32 == 0) {
        ((r5_vph_chroma4q_fn)(uintptr_t)R5_VPH_WR_CHROMA4Q_FN)(c32, phys_ch);
        return;
    }
    __atomic_store_n(&d->evf_active, 0u, __ATOMIC_RELEASE);
    for (uint32_t i = 0u; i < 32u; ++i) {
        d->stock_chroma4q[i] = c32[i];
    }
    __atomic_fetch_or(&d->stock_valid_mask, DCAL_SV_CHROMA, __ATOMIC_RELEASE);
    dcal_emit_chroma4q(d, c32, phys_ch);
}

void dcal_cp_on_enh_en(uint32_t en, uint32_t phys_ch, uint32_t disp) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    if (phys_ch == 1u && disp != 0u) {
        __atomic_store_n(&d->evf_active, 1u, __ATOMIC_RELEASE);
    }
    if (disp != 0u || phys_ch != 1u) {
        ((r5_vph_enh_en_fn)(uintptr_t)R5_VPH_WR_ENH_EN_FN)(en, phys_ch);
        return;
    }
    __atomic_store_n(&d->evf_active, 0u, __ATOMIC_RELEASE);
    d->stock_enh_en = (uint8_t)(en & 1u);
    __atomic_fetch_or(&d->stock_valid_mask, DCAL_SV_ENH_EN, __ATOMIC_RELEASE);
    dcal_emit_enh_en(d, en, phys_ch);
}

void dcal_cp_on_enh8(const uint8_t *p8, uint32_t phys_ch, uint32_t disp) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    if (phys_ch == 1u && disp != 0u) {
        __atomic_store_n(&d->evf_active, 1u, __ATOMIC_RELEASE);
    }
    if (disp != 0u || phys_ch != 1u || p8 == 0) {
        ((r5_vph_enh8_fn)(uintptr_t)R5_VPH_WR_ENH8_FN)(p8, phys_ch);
        return;
    }
    __atomic_store_n(&d->evf_active, 0u, __ATOMIC_RELEASE);
    for (uint32_t i = 0u; i < 8u; ++i) {
        d->stock_enh8[i] = p8[i];
    }
    __atomic_fetch_or(&d->stock_valid_mask, DCAL_SV_ENH8, __ATOMIC_RELEASE);
    dcal_emit_enh8(d, p8, phys_ch);
}

void dcal_cp_on_cabc_en(uint32_t en, uint32_t phys_ch, uint32_t disp) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    if (phys_ch == 1u && disp != 0u) {
        __atomic_store_n(&d->evf_active, 1u, __ATOMIC_RELEASE);
    }
    if (disp != 0u || phys_ch != 1u) {
        ((r5_vph_u32_fn)(uintptr_t)R5_VPH_WR_CABC_EN_FN)(en, phys_ch);
        return;
    }
    __atomic_store_n(&d->evf_active, 0u, __ATOMIC_RELEASE);
    d->stock_cabc_en = (uint8_t)(en & 1u);
    __atomic_fetch_or(&d->stock_valid_mask, DCAL_SV_CABC_EN, __ATOMIC_RELEASE);
    dcal_emit_cabc_en(d, en, phys_ch);
}

void dcal_cp_on_cabc_mode(uint32_t mode, uint32_t phys_ch, uint32_t disp) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    if (phys_ch == 1u && disp != 0u) {
        __atomic_store_n(&d->evf_active, 1u, __ATOMIC_RELEASE);
    }
    if (disp != 0u || phys_ch != 1u) {
        ((r5_vph_u32_fn)(uintptr_t)R5_VPH_WR_CABC_MODE_FN)(mode, phys_ch);
        return;
    }
    __atomic_store_n(&d->evf_active, 0u, __ATOMIC_RELEASE);
    d->stock_cabc_mode = (uint8_t)(mode & 7u);
    __atomic_fetch_or(&d->stock_valid_mask, DCAL_SV_CABC_MODE, __ATOMIC_RELEASE);
    dcal_emit_cabc_mode(d, mode, phys_ch);
}

void dcal_cp_on_cabc_p4(const uint8_t *p4, uint32_t phys_ch, uint32_t disp) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    if (phys_ch == 1u && disp != 0u) {
        __atomic_store_n(&d->evf_active, 1u, __ATOMIC_RELEASE);
    }
    if (disp != 0u || phys_ch != 1u || p4 == 0) {
        ((r5_vph_u8p_fn)(uintptr_t)R5_VPH_WR_CABC_P4_FN)(p4, phys_ch);
        return;
    }
    __atomic_store_n(&d->evf_active, 0u, __ATOMIC_RELEASE);
    for (uint32_t i = 0u; i < 4u; ++i) {
        d->stock_cabc_p4[i] = p4[i];
    }
    __atomic_fetch_or(&d->stock_valid_mask, DCAL_SV_CABC_P4, __ATOMIC_RELEASE);
    dcal_emit_cabc_p4(d, p4, phys_ch);
}

void dcal_cp_on_cabc_sub_en(uint32_t en, uint32_t phys_ch, uint32_t disp) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    if (phys_ch == 1u && disp != 0u) {
        __atomic_store_n(&d->evf_active, 1u, __ATOMIC_RELEASE);
    }
    if (disp != 0u || phys_ch != 1u) {
        ((r5_vph_u32_fn)(uintptr_t)R5_VPH_WR_CABC_SUB_EN_FN)(en, phys_ch);
        return;
    }
    __atomic_store_n(&d->evf_active, 0u, __ATOMIC_RELEASE);
    d->stock_cabc_sub_en = (uint8_t)(en & 1u);
    __atomic_fetch_or(&d->stock_valid_mask, DCAL_SV_CABC_SUB_EN, __ATOMIC_RELEASE);
    dcal_emit_cabc_sub_en(d, en, phys_ch);
}

void dcal_cp_on_cabc_sub6(const uint8_t *p6, uint32_t phys_ch, uint32_t disp) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    if (phys_ch == 1u && disp != 0u) {
        __atomic_store_n(&d->evf_active, 1u, __ATOMIC_RELEASE);
    }
    if (disp != 0u || phys_ch != 1u || p6 == 0) {
        ((r5_vph_u8p_fn)(uintptr_t)R5_VPH_WR_CABC_SUB6_FN)(p6, phys_ch);
        return;
    }
    __atomic_store_n(&d->evf_active, 0u, __ATOMIC_RELEASE);
    for (uint32_t i = 0u; i < 6u; ++i) {
        d->stock_cabc_sub6[i] = p6[i];
    }
    __atomic_fetch_or(&d->stock_valid_mask, DCAL_SV_CABC_SUB6, __ATOMIC_RELEASE);
    dcal_emit_cabc_sub6(d, p6, phys_ch);
}

void dcal_cp_on_ycc2rgb(const uint16_t *m9, uint32_t phys_ch, uint32_t disp) {
    struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
    if (phys_ch == 1u && disp != 0u) {
        __atomic_store_n(&d->evf_active, 1u, __ATOMIC_RELEASE);
    }
    if (disp != 0u || phys_ch != 1u || m9 == 0) {
        ((r5_vph_u16p_fn)(uintptr_t)R5_VPH_WR_YCC2RGB_FN)(m9, phys_ch);
        return;
    }
    __atomic_store_n(&d->evf_active, 0u, __ATOMIC_RELEASE);
    for (uint32_t i = 0u; i < 9u; ++i) {
        d->stock_ycc2rgb[i] = m9[i];
    }
    __atomic_fetch_or(&d->stock_valid_mask, DCAL_SV_YCC2RGB, __ATOMIC_RELEASE);
    dcal_emit_ycc2rgb(d, m9, phys_ch);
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
        dcal_emit_gamma(d, &d->stock_gamma[0][0], 1u);
    }
    if ((sv & DCAL_SV_CHROMA) != 0u) {
        dcal_emit_chroma4q(d, d->stock_chroma4q, 1u);
    }
    if ((sv & DCAL_SV_ENH_EN) != 0u) {
        dcal_emit_enh_en(d, d->stock_enh_en, 1u);
    }
    if ((sv & DCAL_SV_ENH8) != 0u) {
        dcal_emit_enh8(d, d->stock_enh8, 1u);
    }
    if ((sv & DCAL_SV_CABC_EN) != 0u) {
        dcal_emit_cabc_en(d, d->stock_cabc_en, 1u);
    }
    if ((sv & DCAL_SV_CABC_MODE) != 0u) {
        dcal_emit_cabc_mode(d, d->stock_cabc_mode, 1u);
    }
    if ((sv & DCAL_SV_CABC_P4) != 0u) {
        dcal_emit_cabc_p4(d, d->stock_cabc_p4, 1u);
    }
    if ((sv & DCAL_SV_CABC_SUB_EN) != 0u) {
        dcal_emit_cabc_sub_en(d, d->stock_cabc_sub_en, 1u);
    }
    if ((sv & DCAL_SV_CABC_SUB6) != 0u) {
        dcal_emit_cabc_sub6(d, d->stock_cabc_sub6, 1u);
    }
    if ((sv & DCAL_SV_YCC2RGB) != 0u) {
        dcal_emit_ycc2rgb(d, d->stock_ycc2rgb, 1u);
    }
    __asm__ volatile ("dsb sy" ::: "memory");
    if ((sv & DCAL_SV_GAMMA) != 0u && dcal_lcd_is_live(d) != 0u) {
        dcal_maybe_emit_dsi(d);
    }
}

uint32_t wfm2_cp_on_orient_msg(const uint8_t *p, uint32_t source) {
    if (source != WFM2_IPC_AP_SRC || p == 0) {
        return 0u;
    }
    typedef uint32_t (*fn_msg_size_t)(const void *);
    uint32_t n = ((fn_msg_size_t)(uintptr_t)0x00baad0du)(p);
    if (p[0] == DCAL_IPC_TAG && n == DCAL_SET_LCD_LEN && lwb_get32(p + 4u) == DCAL_FILE_MAGIC) {
        if (p[1] == DCAL_IPC_VER && p[2] == DCAL_OP_SET_LCD && lwb_get32(p + 12u) == lwb_fnv(p, n, 1u)) {
            struct dcal_cp_lcd_state *d = &g_wfm2_cp_state.dcal;
            const uint8_t *lp = p + 16u;
            uint32_t sq = __atomic_load_n(&d->cfg_seq, __ATOMIC_RELAXED);
            __atomic_store_n(&d->cfg_seq, sq + 1u, __ATOMIC_RELAXED);
            __atomic_thread_fence(__ATOMIC_ACQ_REL);
            uint32_t raw_flags = lwb_get32(lp + 0u) & DCAL_F_VALID_MASK;
            d->flags = (p[3] != 0u && (raw_flags & DCAL_F_ENABLE) != 0u && (raw_flags & DCAL_F_BYPASS) == 0u)
                     ? raw_flags : 0u;
            for (uint32_t c = 0u; c < 3u; ++c) {
                uint16_t g = dcal_get16(lp + 4u + c * 2u);
                d->gain_q8[c] = (g >= 1u && g <= 512u) ? g : 256u;
            }
            for (uint32_t i = 0u; i < 9u; ++i) {
                int16_t m = (int16_t)dcal_get16(lp + 10u + i * 2u);
                if (m > 1023) m = 1023;
                if (m < -1024) m = -1024;
                d->mtx2[i] = m;
            }
            for (uint32_t c = 0u; c < 3u; ++c) {
                for (uint32_t i = 0u; i < 49u; ++i) {
                    uint16_t gv = dcal_get16(lp + 28u + (c * 49u + i) * 2u);
                    d->gamma[c][i] = (gv <= 2047u) ? gv : 2047u;
                }
            }
            for (uint32_t i = 0u; i < 32u; ++i) {
                d->chroma4q[i] = lp[340u + i];
            }
            d->enh_en = lp[372u] ? 1u : 0u;
            for (uint32_t i = 0u; i < 8u; ++i) {
                d->enh8[i] = lp[373u + i];
            }
            d->dsi_wrcabc = lp[381u];
            d->vph_cabc_en = lp[382u] ? 1u : 0u;
            d->vph_cabc_mode = (uint8_t)(lp[383u] & 7u);
            d->vph_cabc_p4[0] = (uint8_t)(lp[384u] & 7u);
            d->vph_cabc_p4[1] = (uint8_t)(lp[385u] & 63u);
            d->vph_cabc_p4[2] = (uint8_t)(lp[386u] & 63u);
            d->vph_cabc_p4[3] = (uint8_t)(lp[387u] & 63u);
            d->vph_cabc_sub_en = lp[388u] ? 1u : 0u;
            uint16_t sub_thr = dcal_get16(lp + 394u) & 0x1ffu;
            d->vph_cabc_sub6[0] = (uint8_t)(sub_thr & 0xffu);
            d->vph_cabc_sub6[1] = (uint8_t)(sub_thr >> 8);
            d->vph_cabc_sub6[2] = (uint8_t)(lp[389u] & 7u);
            d->vph_cabc_sub6[3] = (uint8_t)(lp[390u] & 7u);
            d->vph_cabc_sub6[4] = (uint8_t)(lp[391u] & 3u);
            d->vph_cabc_sub6[5] = (uint8_t)(lp[392u] & 3u);
            for (uint32_t i = 0u; i < 9u; ++i) {
                int16_t ym = (int16_t)dcal_get16(lp + 396u + i * 2u);
                d->ycc2rgb[i] = dcal_clamp_s11((int32_t)ym);
            }
            __atomic_fetch_add(&d->dsi_gen, 1u, __ATOMIC_RELAXED); /* Force fresh DSI 0x55 emit */
            __atomic_store_n(&d->cfg_seq, sq + 2u, __ATOMIC_RELEASE);
            dcal_apply_live_lcd();
        }
        return 1u;
    }
    if (p[0] == LWB_IPC_TAG && n >= LWB_QUERY_LEN && lwb_get32(p + 4u) == LWB_MAGIC) {
        if (p[1] == LWB_IPC_VER && lwb_get32(p + 12u) == lwb_fnv(p, n, 1u)) {
            struct wfm2_cp_state *s = &g_wfm2_cp_state;
            if (p[2] == LWB_OP_SET_WB && n == LWB_SET_WB_LEN) {
                uint32_t pkt_crc = lwb_get32(p + 8u);
                uint32_t cur_crc = __atomic_load_n(&s->lwb_last_crc, __ATOMIC_ACQUIRE);
                if (p[3] == 0u) {
                    if (pkt_crc == 0u || pkt_crc == cur_crc) {
                        __atomic_store_n(&s->lwb_active_override, 0u, __ATOMIC_RELEASE);
                    }
                } else if (p[3] == 1u && cur_crc != 0u && pkt_crc == cur_crc) {
                    uint16_t r = (uint16_t)((uint16_t)p[16] | ((uint16_t)p[17] << 8));
                    uint16_t b = (uint16_t)((uint16_t)p[18] | ((uint16_t)p[19] << 8));
                    if (r >= LWB_GAIN_MIN && r <= LWB_GAIN_MAX
                        && b >= LWB_GAIN_MIN && b <= LWB_GAIN_MAX) {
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
    if (n != WFM2_IPC_ORIENT_LEN || p[0] != WFM2_IPC_ORIENT_TAG) {
        return 0u;
    }
    uint32_t magic = lwb_get32(p + 4u);
    if (magic != WFM2_IPC_ORIENT_MAGIC) {
        return 0u;
    }
    uint8_t ver = p[1];
    uint8_t payload = p[2];
    uint8_t orient = (uint8_t)(payload & (uint8_t)~WFM2_IPC_DISABLE_BIT);
    uint8_t disabled = (uint8_t)((payload & WFM2_IPC_DISABLE_BIT) != 0u ? 1u : 0u);
    uint8_t chk = p[3];
    uint32_t token = lwb_get32(p + 8u);
    if (ver == WFM2_IPC_ORIENT_VER && orient < WFM2_ORIENT_COUNT
        && chk == (uint8_t)(payload ^ WFM2_IPC_ORIENT_XOR)
        && token == (WFM2_IPC_ORIENT_MAGIC ^ (uint32_t)payload)) {
        if (disabled != 0u) {
            __atomic_store_n(&g_wfm2_cp_state.wfm2_enabled, 0u, __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&g_wfm2_cp_state.screen_orient, orient, __ATOMIC_RELEASE);
            __atomic_store_n(&g_wfm2_cp_state.wfm2_enabled, 1u, __ATOMIC_RELEASE);
        }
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
    if (x_size < 40u || x_size > WFM2_COLS || y_size < 26u || y_size > WFM2_MAX_ROWS) {
        return;
    }

    uintptr_t smap_va = opd_sa_to_va(sa_lo, sa_hi, x_size * y_size * 2u);
    if (smap_va == 0u) {
        return;
    }
    const uint16_t *smap = (const uint16_t *)smap_va;

    uint32_t scale = *(const volatile uint16_t *)(uintptr_t)OPD_SCALE_B2C_VA;
    if (scale < 16u || scale > 1024u) {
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
    uint64_t src_num, src_den;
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
        if (full_w != 0u && full_h != 0u && crop_w != 0u && crop_h != 0u
            && crop_w <= full_w && crop_h <= full_h) {
            src_num = 3ULL * (uint64_t)crop_w * (uint64_t)full_h;
            src_den = 2ULL * (uint64_t)crop_h * (uint64_t)full_w;
        } else {
            src_num = 3u;
            src_den = 2u;
        }
        if (src_num * 3ULL > src_den * 5ULL) {
            src_aspect = (uint8_t)WFM2_ASPECT_16_9;
        } else if (src_num * 20ULL < src_den * 23ULL) {
            src_aspect = (uint8_t)WFM2_ASPECT_1_1;
        } else if (src_num * 10ULL < src_den * 14ULL) {
            src_aspect = (uint8_t)WFM2_ASPECT_4_3;
        } else {
            src_aspect = (uint8_t)WFM2_ASPECT_3_2;
        }
    }

    uint32_t exec_mode = *(const volatile uint32_t *)(uintptr_t)CP_GFW_EXEC_MODE_VA;
    uint8_t aspect_id = src_aspect;
    uint32_t do_crop = 0u;

    if (exec_mode == CP_EXEC_MODE_MOVIE_EE || exec_mode == CP_EXEC_MODE_MOVIE_REC) {
        /* Movie / S&Q EE & REC: strictly block GFW+0xcc & ASP1, output 16:9. */
        s->last_aspect = 0u;
        aspect_id = (uint8_t)WFM2_ASPECT_16_9;
        do_crop = 1u;
    } else if (exec_mode == CP_EXEC_MODE_STILL_EE) {
        uint32_t gfw_aspect = *(const volatile uint32_t *)(uintptr_t)CP_GFW_ASPECT_VA;
        if (gfw_aspect == 0u) {
            s->last_aspect = 0u;
            aspect_id = (uint8_t)WFM2_ASPECT_16_9;
            do_crop = 1u;
        } else if (gfw_aspect == 1u) {
            s->last_aspect = 0u;
            aspect_id = (uint8_t)WFM2_ASPECT_4_3;
            do_crop = 1u;
        } else if (gfw_aspect == 2u) {
            uint32_t custom = read_active_custom_aspect(s);
            aspect_id = (custom >= 4u && custom <= 7u)
                ? (uint8_t)custom : (uint8_t)WFM2_ASPECT_3_2;
            do_crop = 1u;
        } else if (gfw_aspect == 3u) {
            s->last_aspect = 0u;
            aspect_id = (uint8_t)WFM2_ASPECT_1_1;
            do_crop = 1u;
        } else {
            s->last_aspect = 0u;
            aspect_id = src_aspect;
        }
    } else {
        s->last_aspect = 0u;
        aspect_id = src_aspect;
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
        uint64_t rhs = src_num * (uint64_t)k_aspect_den[aspect_id];
        if (lhs < rhs) {
            uint32_t margin = crop_margin_ceil(x_size, rhs, lhs);
            if (margin != 0u) {
                x0 = margin;
                x1 = x_size - margin;
                flags |= (uint8_t)WFM2_FLAG_ASPECT_CROPPED;
            }
        } else if (lhs > rhs) {
            uint32_t margin = crop_margin_ceil(y_size, lhs, rhs);
            if (margin != 0u) {
                y0 = margin;
                y1 = y_size - margin;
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
    if (orient >= WFM2_ORIENT_COUNT) {
        orient = WFM2_ORIENT_LANDSCAPE;
    }
    uint32_t is_portrait = (orient != WFM2_ORIENT_LANDSCAPE) ? 1u : 0u;
    uint32_t active_rows = is_portrait ? eff_w : eff_h;
    if (active_rows > WFM2_MAX_ROWS) {
        active_rows = WFM2_MAX_ROWS;
    }

    for (uint32_t i = 0u; i < WFM2_MASK_BYTES; ++i) {
        wf->clip_mask[i] = 0u;
        wf->crush_mask[i] = 0u;
    }

    for (uint32_t c = 0u; c < WFM2_COLS; ++c) {
        uint8_t cnt[WFM2_BINS];
        for (uint32_t b = 0u; b < WFM2_BINS; ++b) {
            cnt[b] = 0u;
        }
        uint32_t c_clip = 0u;
        uint32_t c_crush = 0u;

        if (is_portrait == 0u) {
            /* Landscape: screen L->R = sensor x0 -> x1-1, aggregate vertically along sensor y. */
            uint32_t pos_q5 = (eff_w > 1u)
                ? (uint32_t)(((uint64_t)(c * (eff_w - 1u) * 32u + 23u) * 0x0572620bu) >> 32)
                : 0u;
            uint32_t idx0 = pos_q5 >> 5;
            uint32_t w1 = pos_q5 & 31u;
            uint32_t w0 = 32u - w1;
            uint32_t sx_a = x0 + idx0;
            uint32_t sx_b = (w1 != 0u && idx0 + 1u < eff_w) ? (sx_a + 1u) : sx_a;
            const uint16_t *cell_a = smap + y0 * x_size + sx_a;
            const uint16_t *cell_b = smap + y0 * x_size + sx_b;
            for (uint32_t r = 0u; r < active_rows; ++r) {
                uint32_t ra = *cell_a;
                uint32_t rb = *cell_b;
                cell_a += x_size;
                cell_b += x_size;
                uint32_t raw = (w0 * ra + w1 * rb + 16u) >> 5;
                uint32_t raw_dom = (w0 >= w1) ? ra : rb;
                uint32_t ire = smap_to_ire(raw, scale);
                if (ire >= 100u || raw_dom >= OPD_CLIP_RAW) {
                    c_clip = 1u;
                }
                if (ire <= 2u) {
                    c_crush = 1u;
                }
                cnt[ire_to_bin45(ire)]++;
            }
        } else {
            /* Portrait: screen L->R = sensor y (CW90: y1-1->y0, CCW90: y0->y1-1), aggregate along sensor x. */
            uint32_t sc = (orient == WFM2_ORIENT_PORTRAIT_CW90) ? (WFM2_COLS - 1u - c) : c;
            uint32_t pos_q5 = (eff_h > 1u)
                ? (uint32_t)(((uint64_t)(sc * (eff_h - 1u) * 32u + 23u) * 0x0572620bu) >> 32)
                : 0u;
            uint32_t idx0 = pos_q5 >> 5;
            uint32_t w1 = pos_q5 & 31u;
            uint32_t w0 = 32u - w1;
            uint32_t sy_a = y0 + idx0;
            uint32_t sy_b = (w1 != 0u && idx0 + 1u < eff_h) ? (sy_a + 1u) : sy_a;
            const uint16_t *row_a = smap + sy_a * x_size + x0;
            const uint16_t *row_b = smap + sy_b * x_size + x0;
            for (uint32_t r = 0u; r < active_rows; ++r) {
                uint32_t rx = (eff_w <= WFM2_MAX_ROWS)
                    ? r
                    : (uint32_t)(((uint64_t)(r * (eff_w - 1u) + 14u) * 0x08d3dcb1u) >> 32);
                uint32_t ra = row_a[rx];
                uint32_t rb = row_b[rx];
                uint32_t raw = (w0 * ra + w1 * rb + 16u) >> 5;
                uint32_t raw_dom = (w0 >= w1) ? ra : rb;
                uint32_t ire = smap_to_ire(raw, scale);
                if (ire >= 100u || raw_dom >= OPD_CLIP_RAW) {
                    c_clip = 1u;
                }
                if (ire <= 2u) {
                    c_crush = 1u;
                }
                cnt[ire_to_bin45(ire)]++;
            }
        }

        if (c_clip != 0u) {
            wf->clip_mask[c >> 3u] |= (uint8_t)(1u << (c & 7u));
            flags |= (uint8_t)WFM2_FLAG_CLIP_HI;
        }
        if (c_crush != 0u) {
            wf->crush_mask[c >> 3u] |= (uint8_t)(1u << (c & 7u));
            flags |= (uint8_t)WFM2_FLAG_CRUSH_LO;
        }

        uint8_t *stream = wf->col_stream[c];
        for (uint32_t i = 0u; i < WFM2_COL_BYTES; ++i) {
            stream[i] = 0u;
        }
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
    wf->col_start = 0u;
    wf->col_end = (uint8_t)WFM2_COLS;
    wf->peak_ire = 0u;
    wf->floor_ire = 0u;
    wf->aspect_id = aspect_id;
    wf->orient = (uint8_t)orient;

    __atomic_store_n(&s->slot_seq[next_idx], sseq + 2u, __ATOMIC_RELEASE);
    __atomic_store_n(&s->active_idx, next_idx, __ATOMIC_RELEASE);
    __atomic_store_n(&s->pub_seq, next_pub, __ATOMIC_RELEASE);
}

uint32_t wfm2_cp_override_vsync_arm(uint32_t native_arm) {
    if (native_arm != 0u) {
        return native_arm;
    }
    if (__atomic_load_n(&g_wfm2_cp_state.wfm2_enabled, __ATOMIC_RELAXED) == 0u) {
        return 0u;
    }
    if (*(const volatile uint32_t *)(uintptr_t)VFX_HIST_CONT_VA == 1u
        && *(const volatile uint32_t *)(uintptr_t)VFX_HIST_INTERLACE_VA == 0u) {
        return 1u;
    }
    return 0u;
}

void wfm2_cp_pack_notify(const uint16_t *y_src, uint8_t *pkt_base) {
    volatile uint16_t *y_dst = (volatile uint16_t *)(pkt_base + 0x0au);
    for (uint32_t i = 0u; i < 128u; ++i) {
        y_dst[i] = y_src[i];
    }

    uint8_t *tail = pkt_base + 0x10au;
    struct wfm2_cp_state *s = &g_wfm2_cp_state;

    if (__atomic_load_n(&s->wfm2_enabled, __ATOMIC_ACQUIRE) == 0u
        || *(const volatile uint32_t *)(uintptr_t)OPD_RUN_STATE_VA != 2u) {
        s->stale_ticks = WFM2_STALE_MAX + 1u;
        zero_u16(tail, WFM2_NOTIFY_AUX_CAP / 2u);
        return;
    }

    uint32_t cur_pub = __atomic_load_n(&s->pub_seq, __ATOMIC_ACQUIRE);
    if (cur_pub == 0u) {
        zero_u16(tail, WFM2_NOTIFY_AUX_CAP / 2u);
        return;
    }

    if (cur_pub == s->last_seen_seq) {
        if (s->stale_ticks <= WFM2_STALE_MAX) {
            s->stale_ticks++;
        }
    } else {
        s->last_seen_seq = cur_pub;
        s->stale_ticks = 0u;
    }

    if (s->stale_ticks > WFM2_STALE_MAX) {
        zero_u16(tail, WFM2_NOTIFY_AUX_CAP / 2u);
        return;
    }

    uint32_t copied = 0u;
    for (uint32_t attempt = 0u; attempt < 3u; ++attempt) {
        uint32_t idx = __atomic_load_n(&s->active_idx, __ATOMIC_ACQUIRE) & 1u;
        uint32_t sq1 = __atomic_load_n(&s->slot_seq[idx], __ATOMIC_ACQUIRE);
        if ((sq1 & 1u) != 0u || sq1 == 0u) {
            continue;
        }
        const volatile uint16_t *src = (const volatile uint16_t *)(const void *)&s->slots[idx];
        volatile uint16_t *dst = (volatile uint16_t *)tail;
        for (uint32_t i = 0u; i < sizeof(struct wfm2_wire_frame) / 2u; ++i) {
            dst[i] = src[i];
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t sq2 = __atomic_load_n(&s->slot_seq[idx], __ATOMIC_ACQUIRE);
        if (sq1 == sq2) {
            copied = 1u;
            break;
        }
    }

    if (copied != 0u) {
        zero_u16(tail + sizeof(struct wfm2_wire_frame),
                 (WFM2_NOTIFY_AUX_CAP - sizeof(struct wfm2_wire_frame)) / 2u);
    } else {
        zero_u16(tail, WFM2_NOTIFY_AUX_CAP / 2u);
    }
}
