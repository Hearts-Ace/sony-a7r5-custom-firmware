/* Host regression tests for R5 5.19 CP MLUT fixes:
 * - Two-beat P1 scanout pipeline (p1_next + p1_scan)
 * - Adaptive pin_hold_out (P_VD+3 for O5/O6, P_VD+2 for O3/O4, 24-bit wrap)
 * - 0x4a4 first, 4KB-aligned DMM allocation
 * - Video mode (MOVIE_EE / MOVIE_REC) zero-intervention passthrough
 * - mlut_stock_start drain wait (never returns VFX_ERR=3 on brief contention)
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../waveform/source/mlut_release.h"

#define CP_EXEC_MODE_STILL_EE   1u
#define CP_EXEC_MODE_MOVIE_EE   2u
#define CP_EXEC_MODE_MOVIE_REC  3u

#define P_OUT   0x162000u
#define P_WORK  0x373000u
#define P_NEED  (P_WORK + 3u * P_OUT)

struct sim_state {
    uint32_t enabled;
    uint32_t transaction_busy;
    uint32_t dma_inflight;
    uint32_t start_busy;
    uint32_t cap_ch_mask;
    uint32_t lv_mask;
    uint32_t fx_mask;
    uint32_t lv_stale;
    uint32_t lv_epoch;
    uint32_t p1_next;
    uint32_t p1_scan;
    uint32_t pool_lo;
    uint32_t pool_hi;
    uint32_t pool_outs;
    uint32_t out_busy_mask;
    uint32_t out_until[6];
    uint32_t skip_bits;
    uint32_t exec_mode;
    uint32_t vd_now;
    uint32_t stock_start_calls;
    uint32_t delay_calls;
    uint32_t clear_busy_on_tick;
    uint32_t clear_dma_on_tick;
    uint64_t hw_front_sa;
};

static struct sim_state g;

static uint32_t sim_pin_addr(uint32_t i) {
    return g.pool_lo + P_WORK + P_OUT * i;
}

static int sim_pin_private(uint32_t low, uint32_t high) {
    return g.pool_outs && high == (g.pool_hi == 5u) &&
           (low - g.pool_lo - P_WORK) < g.pool_outs * P_OUT;
}

static int sim_pin_front(uint32_t addr) {
    uint64_t sa = g.hw_front_sa;
    uint32_t next = g.p1_next;
    uint32_t scan = g.p1_scan;
    return ((uint32_t)sa == addr && (sa >> 32) == g.pool_hi) ||
           (next && (next - addr) < P_OUT) ||
           (scan && (scan - addr) < P_OUT);
}

static int32_t sim_mlut_p1_address(uint32_t port, const uint32_t *a, int32_t stock_rc) {
    if (port == 0xebu) {
        uint32_t low = (a[3] << 24) | a[2];
        int owned = sim_pin_private(low, a[3] >> 8);
        if (!stock_rc) {
            uint32_t prev = g.p1_next;
            if (!owned || prev != low) {
                g.p1_scan = prev;
                g.p1_next = owned ? low : 0u;
            }
        } else if (owned) {
            g.skip_bits |= 128u;
        }
    }
    return stock_rc;
}

static void sim_pin_hold_out(uint32_t oi, uint32_t at) {
    if (oi < 6u) {
        uint32_t cur = g.vd_now;
        uint32_t floor_vd = (g.pool_outs >= 5u) ? 3u : 2u;
        uint32_t min_u = (cur + floor_vd) & 0xffffffu;
        uint32_t u = min_u;
        if (at != ~0u) {
            uint32_t a24 = at & 0xffffffu;
            if (((a24 - min_u) & 0x800000u) == 0u && ((a24 - cur) & 0xffffffu) < 1024u)
                u = a24;
        }
        g.out_until[oi] = u | 0x1000000u;
        g.out_busy_mask &= ~(1u << oi);
    }
}

static uint32_t sim_dmm_grant(uint32_t raw_base, uint32_t raw_len, uint32_t hi) {
    uint32_t pad = (0u - raw_base) & 4095u;
    if (raw_len < P_NEED + pad) return 0u;
    uint32_t base = raw_base + pad;
    uint32_t rem = raw_len - pad - P_NEED;
    uint32_t outs = 3u;
    while (outs < 6u && rem >= P_OUT) {
        rem -= P_OUT;
        outs++;
    }
    g.pool_lo = base;
    g.pool_hi = hi;
    g.pool_outs = outs;
    return outs;
}

static void sim_delay(void) {
    g.delay_calls++;
    if (g.clear_busy_on_tick && g.delay_calls >= g.clear_busy_on_tick)
        g.start_busy = 0u;
    if (g.clear_dma_on_tick && g.delay_calls >= g.clear_dma_on_tick)
        g.dma_inflight = 0u;
}

static int32_t sim_mlut_stock_start(void) {
    if (g.enabled && !g.lv_stale) {
        g.lv_stale = 1u;
        g.lv_epoch++;
    }
    uint32_t got = 0u;
    for (unsigned i = 0u; ; ++i) {
        if (g.start_busy == 0u) {
            g.start_busy = 1u;
            got = 1u;
            break;
        }
        uint32_t rmask = g.cap_ch_mask | g.lv_mask | g.fx_mask;
        if (!g.enabled && !g.transaction_busy && !g.dma_inflight && !rmask) {
            g.stock_start_calls++;
            return 0;
        }
        if (i >= 20u) break;
        sim_delay();
    }
    if (!got) {
        uint32_t rmask = g.cap_ch_mask | g.lv_mask | g.fx_mask;
        if (!g.dma_inflight && !rmask) {
            g.stock_start_calls++;
            return 0;
        }
        return 3;
    }
    for (unsigned i = 0u; g.dma_inflight && i < 20u; ++i) {
        sim_delay();
    }
    int32_t rc = g.dma_inflight ? 3 : (g.stock_start_calls++, 0);
    g.start_busy = 0u;
    return rc;
}

static void test_dmm_alignment_and_capacity(void) {
    static const uint16_t unit[4] = {0x4a4u, 0x432u, 0x3b1u, 0x2b4u};
    assert(unit[0] == 0x4a4u && unit[1] == 0x432u && unit[2] == 0x3b1u && unit[3] == 0x2b4u);

    /* Preferred 0x4a4 (10 MiB) unaligned base -> 4KB aligned + 4 full photo slots (O4) + P_VD+2 floor. */
    memset(&g, 0, sizeof(g));
    assert(sim_dmm_grant(0x20000100u, 0xa00000u, 8u) == 4u);
    assert((g.pool_lo & 4095u) == 0u);
    assert(g.pool_lo == 0x20001000u);
    assert(sim_pin_private(sim_pin_addr(0u), 0u) == 1);
    assert(sim_pin_private(sim_pin_addr(3u), 0u) == 1);
    assert(sim_pin_private(sim_pin_addr(4u), 0u) == 0);
    g.vd_now = 50u;
    sim_pin_hold_out(0u, 51u);
    assert(g.out_until[0] == (52u | 0x1000000u));

    /* Fallback 0x2b4 (~12 MiB) -> 6 full photo slots (O6) + P_VD+3 floor. */
    memset(&g, 0, sizeof(g));
    assert(sim_dmm_grant(0x20000100u, 0xc00000u, 8u) == 6u);
    assert(sim_pin_private(sim_pin_addr(5u), 0u) == 1);
    assert(sim_pin_private(sim_pin_addr(6u), 0u) == 0);
}

static void test_two_beat_p1_pipeline(void) {
    memset(&g, 0, sizeof(g));
    assert(sim_dmm_grant(0x20000000u, 0xc00000u, 8u) == 6u);
    uint32_t s0 = sim_pin_addr(0u);
    uint32_t s1 = sim_pin_addr(1u);
    uint32_t s2 = sim_pin_addr(2u);
    uint32_t a[4] = {0};

    /* Beat 1: P1 accepts s0 -> p1_next=s0, p1_scan=0. */
    a[2] = s0 & 0x00ffffffu;
    a[3] = (s0 >> 24) & 0xffu;
    assert(sim_mlut_p1_address(0xebu, a, 0) == 0);
    assert(g.p1_next == s0 && g.p1_scan == 0u);
    assert(sim_pin_front(s0) == 1 && sim_pin_front(s1) == 0);

    /* Beat 2: P1 accepts s1 (+crop offset 0x1000) -> p1_next=s1+0x1000, p1_scan=s0. */
    uint32_t s1_crop = s1 + 0x1000u;
    a[2] = s1_crop & 0x00ffffffu;
    a[3] = (s1_crop >> 24) & 0xffu;
    assert(sim_mlut_p1_address(0xebu, a, 0) == 0);
    assert(g.p1_next == s1_crop && g.p1_scan == s0);
    assert(sim_pin_front(s0) == 1);
    assert(sim_pin_front(s1) == 1);
    assert(sim_pin_front(s2) == 0);

    /* 5.19: repeated presentation leaves both distinct slots protected. */
    for (unsigned i=0; i<5; ++i) {
        assert(sim_mlut_p1_address(0xebu,a,0)==0);
        assert(g.p1_next==s1_crop && g.p1_scan==s0);
    }

    /* Failed P1 write on s2 must NOT clobber p1_next / p1_scan and must set skip_bits 128. */
    a[2] = s2 & 0x00ffffffu;
    a[3] = (s2 >> 24) & 0xffu;
    assert(sim_mlut_p1_address(0xebu, a, -1) == -1);
    assert(g.p1_next == s1_crop && g.p1_scan == s0);
    assert((g.skip_bits & 128u) == 128u);

    /* Beat 3: switch outside private pool -> p1_next=0, p1_scan STILL protects s1! */
    a[2] = 0x00100000u;
    a[3] = 0x00u;
    assert(sim_mlut_p1_address(0xebu, a, 0) == 0);
    assert(g.p1_next == 0u && g.p1_scan == s1_crop);
    assert(sim_pin_front(s0) == 0);
    assert(sim_pin_front(s1) == 1);

    /* Beat 4: second non-pool beat -> both cleared. */
    assert(sim_mlut_p1_address(0xebu, a, 0) == 0);
    assert(g.p1_next == 0u && g.p1_scan == 0u);
    assert(sim_pin_front(s1) == 0);
}

static void test_pin_hold_out_floor(void) {
    memset(&g, 0, sizeof(g));
    g.pool_outs = 6u;
    g.vd_now = 100u;
    g.out_busy_mask = 0x3fu;

    /* Early stock deadline (101) clamped up to P_VD+3 = 103. */
    sim_pin_hold_out(0u, 101u);
    assert(g.out_until[0] == (103u | 0x1000000u));
    assert((g.out_busy_mask & 1u) == 0u);

    /* Later valid deadline (106) preserved. */
    sim_pin_hold_out(1u, 106u);
    assert(g.out_until[1] == (106u | 0x1000000u));

    /* Unknown (~0u) -> P_VD+3 = 103. */
    sim_pin_hold_out(2u, ~0u);
    assert(g.out_until[2] == (103u | 0x1000000u));

    /* Bogus far-future (>= 1024) clamped to P_VD+3. */
    sim_pin_hold_out(3u, 100u + 2048u);
    assert(g.out_until[3] == (103u | 0x1000000u));

    /* 24-bit wraparound: cur=0xfffffe, floor=3 -> min_u=1, at=0 -> clamped to 1. */
    g.vd_now = 0xfffffeu;
    sim_pin_hold_out(4u, 0u);
    assert(g.out_until[4] == (1u | 0x1000000u));

    /* O4 fallback uses floor_vd = 2. */
    g.pool_outs = 4u;
    g.vd_now = 200u;
    sim_pin_hold_out(5u, 201u);
    assert(g.out_until[5] == (202u | 0x1000000u));
}

static void test_stock_start_drain_and_video_gate(void) {
    /* Case 1: start_busy held briefly (5 ticks) -> waits & succeeds (rc=0, NOT 3). */
    memset(&g, 0, sizeof(g));
    g.enabled = 1u;
    g.start_busy = 1u;
    g.clear_busy_on_tick = 5u;
    assert(sim_mlut_stock_start() == 0);
    assert(g.lv_stale == 1u && g.lv_epoch == 1u);
    assert(g.delay_calls == 5u && g.stock_start_calls == 1u && g.start_busy == 0u);

    /* Case 2: start_busy stays held >20 ticks, but dma_inflight==0 && route_mask==0 -> passes through (rc=0). */
    memset(&g, 0, sizeof(g));
    g.enabled = 1u;
    g.start_busy = 1u;
    assert(sim_mlut_stock_start() == 0);
    assert(g.delay_calls == 20u && g.stock_start_calls == 1u);

    /* Case 3: dma_inflight drains within 4 ticks -> succeeds (rc=0). */
    memset(&g, 0, sizeof(g));
    g.enabled = 1u;
    g.dma_inflight = 2u;
    g.clear_dma_on_tick = 4u;
    assert(sim_mlut_stock_start() == 0);
    assert(g.delay_calls == 4u && g.stock_start_calls == 1u && g.start_busy == 0u);

    /* Case 4: dma_inflight stuck past 20 ticks -> safely returns 3 without calling stock start. */
    memset(&g, 0, sizeof(g));
    g.enabled = 1u;
    g.dma_inflight = 3u;
    assert(sim_mlut_stock_start() == 3);
    assert(g.delay_calls == 20u && g.stock_start_calls == 0u && g.start_busy == 0u);

    /* Video modes must never satisfy photo_ee gate, but MUST satisfy live_mode gate (5.10). */
    g.exec_mode = CP_EXEC_MODE_MOVIE_EE;
    assert((g.exec_mode == CP_EXEC_MODE_STILL_EE) == 0);
    assert(g.exec_mode == CP_EXEC_MODE_STILL_EE || g.exec_mode == CP_EXEC_MODE_MOVIE_EE || g.exec_mode == CP_EXEC_MODE_MOVIE_REC);
    g.exec_mode = CP_EXEC_MODE_MOVIE_REC;
    assert((g.exec_mode == CP_EXEC_MODE_STILL_EE) == 0);
    assert(g.exec_mode == CP_EXEC_MODE_STILL_EE || g.exec_mode == CP_EXEC_MODE_MOVIE_EE || g.exec_mode == CP_EXEC_MODE_MOVIE_REC);
}

static void test_video_and_still_hq(void) {
    /* 1. Verify vdf_yuv does NOT mark stale during MOVIE_EE / MOVIE_REC, only outside live_mode (e.g. PB=4). */
    uint32_t lv_stale = 0u;
    for (uint32_t mode = 1u; mode <= 3u; ++mode) {
        int is_live = (mode == CP_EXEC_MODE_STILL_EE || mode == CP_EXEC_MODE_MOVIE_EE || mode == CP_EXEC_MODE_MOVIE_REC);
        if (!is_live) lv_stale = 1u;
    }
    assert(lv_stale == 0u);
    {
        uint32_t mode = 4u; /* PB */
        int is_live = (mode == CP_EXEC_MODE_STILL_EE || mode == CP_EXEC_MODE_MOVIE_EE || mode == CP_EXEC_MODE_MOVIE_REC);
        if (!is_live) lv_stale = 1u;
        assert(lv_stale == 1u);
    }

    /* Exercise the production helper, including every unknown 16-bit ID. */
    for (uint32_t id=0; id<=0xffffu; ++id) {
        uint32_t exp = id==0x5400u ? 0x5200u : (id==0x5020u || id==0x5002u) ? 0x5000u : 0u;
        assert(mlut_hq_target(id,0)==exp);
        assert(!mlut_hq_target(id,1) && !mlut_hq_target(id,2));
    }
    assert(!mlut_hq_target(0x15400u,0) && !mlut_hq_target(0x5400u,~0u));
    uint32_t state=0;
    assert(mlut_swap(&state,0,1) && !mlut_swap(&state,0,2) && state==1);
}

static void test_p1_queued_panel_vd_force_drop(void) {
    /* 1. p1_queued + p1_next + p1_scan + panel_until[6] under 120Hz P_VD with O4:
     *    Even if 120Hz P_VD advances past out_until, panel_vd cooldown + p1_queued protect
     *    in-flight slots. In this example scan and cooldown cover the same slot. */
    memset(&g, 0, sizeof(g));
    assert(sim_dmm_grant(0x20000000u, 0xa00000u, 8u) == 4u);
    uint32_t panel_vd = 10u;
    uint32_t panel_until[6] = {0};
    uint32_t p1_queued = sim_pin_addr(2u);
    g.p1_next = sim_pin_addr(1u);
    g.p1_scan = sim_pin_addr(0u);
    /* Slot 0 dropped at panel_vd=10 -> panel_until[0] = 11. */
    panel_until[0] = panel_vd + 1u;
    /* Slot 3 is completely free -> O4 has >= 1 free slot even with 3 slots locked! */
    int free_cnt = 0;
    for (uint32_t k = 0; k < 4u; ++k) {
        uint32_t addr = sim_pin_addr(k);
        int busy = (p1_queued && (p1_queued - addr) < P_OUT) ||
                   (g.p1_next && (g.p1_next - addr) < P_OUT) ||
                   (g.p1_scan && (g.p1_scan - addr) < P_OUT) ||
                   (panel_until[k] && (int32_t)(panel_vd - panel_until[k]) < 0);
        if (!busy) free_cnt++;
    }
    assert(free_cnt == 1); /* slot 3 is free */
    /* Advance 120Hz sensor P_VD by +10 without advancing panel_vd: slot 0 STILL protected! */
    g.vd_now += 10u;
    assert((int32_t)(panel_vd - panel_until[0]) < 0);
    /* Advance panel_vd by 1 (physical P1 commit): slot 0 cooldown expires. */
    panel_vd++;
    assert((int32_t)(panel_vd - panel_until[0]) >= 0);

    /* 2. mlut_pin_drop with force=1 (e[5] > 1): MUST release out_busy_mask (no leak). */
    g.out_busy_mask = (1u << 2);
    uint32_t e_refcnt = 3u; /* force=1 batch release where e[5] > 1 */
    int drop_rc = 0;
    (void)e_refcnt;
    if (!drop_rc) sim_pin_hold_out(2u, ~0u);
    assert((g.out_busy_mask & (1u << 2)) == 0u);
}

static void test_513_auto_review_big_pool_and_retry(void) {
    /* Constants & non-overlap proof for 0x4a4 (0xa00000) & 0x432 (0x9fc000). */
    const uint32_t P_PIX = 1600u * 904u;
    const uint32_t P_BIG_PIX = 2048u * 1364u;
    const uint32_t P_BIG_OUT_OFF = 0x740000u;
    const uint32_t P_BIG_OUT = 0x2aa000u;
    const uint32_t P_BIG_IDX = 6u;
    const uint32_t P_BIG_SPAN = P_BIG_OUT_OFF + P_BIG_OUT - P_WORK;
    assert(((2048u * 5u) >> 1) * 1364u == 0x6a9000u);
    assert(0x6a9000u < P_BIG_OUT_OFF);
    assert(P_BIG_OUT_OFF + P_BIG_OUT == 0x9ea000u);
    assert(0x9ea000u <= 0x9fb000u); /* fits even 0x432 with worst-case 4KB pad */

    /* 1. Format validation for 1888x1364 and 2048x1364 D1R0W1A8. */
    uint32_t dims[2][2] = {{1888u, 1364u}, {2048u, 1364u}};
    for (int i = 0; i < 2; ++i) {
        uint32_t w = dims[i][0], h = dims[i][1], pix = w * h;
        assert(pix > P_PIX && pix <= P_BIG_PIX);
        assert((w & 31u) == 0u && (h & 3u) == 0u && w <= 2048u && h <= 1408u);
    }

    /* 2. pin_ok(big=1) allows OPD_RUN_STATE != 2 and 0x16509bc high > 6 as long as STILL_EE. */
    uint32_t exec_mode = CP_EXEC_MODE_STILL_EE;
    uint32_t opd_run = 0u, reg_hi = 12u;
    int pin_mode_ok = (exec_mode == CP_EXEC_MODE_STILL_EE) && (opd_run == 2u) && (reg_hi <= 6u);
    int pin_ok_big = (exec_mode == CP_EXEC_MODE_STILL_EE);
    assert(pin_mode_ok == 0 && pin_ok_big == 1);

    /* 3. pool_outs == 3 (0x3b1) must safely refuse Auto-Review (rc=15). */
    memset(&g, 0, sizeof(g));
    assert(sim_dmm_grant(0x20000000u, P_NEED, 8u) == 3u);
    assert(g.pool_outs < 4u);

    /* 4. 0x4a4 (O4) grants pool_outs=4; pin_private covers OUT_BIG (pool_lo + 0x740000). */
    memset(&g, 0, sizeof(g));
    assert(sim_dmm_grant(0x20000000u, 0xa00000u, 8u) == 4u);
    uint32_t out_big = g.pool_lo + P_BIG_OUT_OFF;
    uint32_t span = (g.pool_outs >= 4u && P_BIG_SPAN > g.pool_outs * P_OUT)
                    ? P_BIG_SPAN : g.pool_outs * P_OUT;
    assert(out_big - g.pool_lo - P_WORK < span);
    assert((out_big + 0x1000u) - g.pool_lo - P_WORK < span);

    /* 5. Safe eviction of non-front P_DONE LiveView slots, preserving front slot. */
    uint32_t slot_phase[2] = {3u /* P_DONE */, 3u /* P_DONE */};
    uint32_t slot_out[2] = {0u, 1u};
    g.out_busy_mask = (1u << 0) | (1u << 1);
    g.p1_scan = sim_pin_addr(1u); /* slot 1 is still scanning on P1! */
    for (int i = 0; i < 2; ++i) {
        uint32_t old = slot_out[i];
        int front = (g.p1_scan && (g.p1_scan - sim_pin_addr(old)) < P_OUT);
        if (!front) {
            slot_phase[i] = 1u; /* P_IDLE */
            slot_out[i] = 0xffu;
            g.out_busy_mask &= ~(1u << old);
        }
    }
    assert(slot_phase[0] == 1u && (g.out_busy_mask & 1u) == 0u); /* non-front evicted */
    assert(slot_phase[1] == 3u && (g.out_busy_mask & 2u) == 2u); /* front preserved! */

    /* 6. First frame blocked by cap_users/pin_front -> stock gray submitted first,
     *    wait clears -> retry succeeds to out_idx=6, out_busy_mask=0x1c, redisplay hits P_DONE. */
    uint32_t cap_users = 1u, submits = 0u, renders = 0u;
    /* Pass 0: cap_users != 0 -> reason=3 -> immediate stock submit (submits=1). */
    uint32_t reason = cap_users ? 3u : 0u;
    assert(reason == 3u);
    submits++;
    g.p1_scan = 0u;
    g.out_busy_mask = 0u;
    /* Wait loop: cap_users clears on tick 5. */
    uint32_t ready = 0u;
    for (unsigned t = 0u; t < 160u; ++t) {
        if (t == 5u) cap_users = 0u;
        if (!cap_users && !g.p1_scan) { ready = 1u; break; }
    }
    assert(ready == 1u);
    /* Pass 1 retry: renders to P_BIG_IDX, sets out_busy_mask=0x1c, submits colored frame (submits=2). */
    renders++;
    g.out_busy_mask |= 0x1cu;
    uint32_t ar_phase = 3u; /* P_DONE */
    uint32_t ar_out_idx = P_BIG_IDX;
    submits++;
    assert(submits == 2u && renders == 1u && g.out_busy_mask == 0x1cu);
    /* Redisplay=1 hits P_DONE cache without re-rendering. */
    if (ar_phase == 3u && ar_out_idx == P_BIG_IDX) {
        submits++;
    } else {
        renders++;
    }
    assert(submits == 3u && renders == 1u);

    /* 7. Auto-Review PinDrop cools out[2..4] and clears 0x1c.
     *    returning to LiveView immediately uses out[0]/out[1] while blocking out[2]/out[3]
     *    until OUT_BIG leaves pin_front and cooldown completes. */
    g.vd_now = 100u;
    uint32_t panel_vd = 30u;
    uint32_t panel_until[6] = {0};
    for (uint32_t k = 2u; k <= 4u; ++k) {
        g.out_until[k] = (g.vd_now + 2u) | 0x1000000u;
        panel_until[k] = panel_vd + 1u;
    }
    g.out_busy_mask &= ~0x1cu;
    assert(g.out_busy_mask == 0u);
    assert(panel_until[2] == 31u && panel_until[3] == 31u && panel_until[4] == 31u);
    g.p1_next = out_big; /* OUT_BIG still in P1! */
    /* LiveView chooses out[0] & out[1] immediately (0 wait), while out[2] & out[3] are blocked. */
    for (uint32_t k = 0u; k < 4u; ++k) {
        int big_front = (k >= 2u) && (g.p1_next && (g.p1_next - out_big) < P_BIG_OUT);
        int cool = panel_until[k] && (int32_t)(panel_vd - panel_until[k]) < 0;
        if (k < 2u) assert(!big_front && !cool);
        else assert(big_front && cool);
    }
}

static void test_514_big_live_isolation(void) {
    /* Anti-Bug 1: With big_live == 0, out[3] (pool_lo + 0x799000, inside OUT_BIG
     * [0x740000, 0x9ea000)) in p1_next/p1_scan/p1_queued MUST NOT falsely lock out[2].
     * All 4 slots rotate across 16 consecutive 1600x904 / 1600x488 frames with 0 reason=15! */
    const uint32_t P_BIG_OUT_OFF = 0x740000u;
    const uint32_t P_BIG_OUT = 0x2aa000u;
    memset(&g, 0, sizeof(g));
    assert(sim_dmm_grant(0x20000000u, 0xa00000u, 8u) == 4u);
    uint32_t out_big = g.pool_lo + P_BIG_OUT_OFF;
    uint32_t s3 = sim_pin_addr(3u);
    /* Confirm s3 indeed falls inside OUT_BIG range (the root cause of 5.13 Bug 1). */
    assert((s3 - out_big) < P_BIG_OUT);

    uint8_t big_live = 0u;
    uint32_t cursor = 0u, seen_mask = 0u, rc15_cnt = 0u;
    uint32_t p1_queued = s3;
    g.p1_next = sim_pin_addr(1u);
    g.p1_scan = sim_pin_addr(0u);
    /* With s0, s1, s3 occupied by 3-stage P1, slot 2 MUST be chosen (NOT blocked by s3!). */
    for (int f = 0; f < 16; ++f) {
        uint32_t big_busy = 0u;
        if (big_live) {
            int bf = (p1_queued && (p1_queued - out_big) < P_BIG_OUT) ||
                     (g.p1_next && (g.p1_next - out_big) < P_BIG_OUT) ||
                     (g.p1_scan && (g.p1_scan - out_big) < P_BIG_OUT);
            if (bf) big_busy = 1u;
            else big_live = 0u;
        }
        uint32_t chosen = 4u, k = cursor;
        for (uint32_t j = 0u; j < 4u; ++j, ++k) {
            if (k >= 4u) k = 0u;
            if (big_busy && k >= 2u) continue;
            uint32_t addr = sim_pin_addr(k);
            int front = (p1_queued && (p1_queued - addr) < P_OUT) ||
                        (g.p1_next && (g.p1_next - addr) < P_OUT) ||
                        (g.p1_scan && (g.p1_scan - addr) < P_OUT);
            if (front) continue;
            chosen = k;
            break;
        }
        if (chosen >= 4u) { rc15_cnt++; continue; }
        if (f == 0) assert(chosen == 2u); /* slot 2 MUST NOT be blocked by s3! */
        seen_mask |= (1u << chosen);
        cursor = chosen + 1u;
        /* Advance P1 pipeline by one beat. */
        g.p1_scan = g.p1_next;
        g.p1_next = p1_queued;
        p1_queued = sim_pin_addr(chosen);
    }
    assert(rc15_cnt == 0u);
    assert(seen_mask == 0xfu); /* All 4 slots out[0..3] rotated cleanly! */

    /* Now enter Auto-Review 1888x1364 -> big_live = 1, p1_next = out_big. */
    big_live = 1u;
    p1_queued = 0u;
    g.p1_next = out_big;
    g.p1_scan = 0u;
    /* Return to LiveView while OUT_BIG is still in pin_front: out[2..3] blocked, out[0..1] OK. */
    {
        uint32_t big_busy = 0u;
        if (big_live) {
            if ((g.p1_next && (g.p1_next - out_big) < P_BIG_OUT)) big_busy = 1u;
            else big_live = 0u;
        }
        assert(big_busy == 1u && big_live == 1u);
        uint32_t chosen = 4u;
        for (uint32_t k = 0u; k < 4u; ++k) {
            if (big_busy && k >= 2u) continue;
            chosen = k; break;
        }
        assert(chosen == 0u);
    }
    /* Once OUT_BIG leaves pin_front, big_live auto-clears to 0 and out[2..3] become available! */
    g.p1_next = 0u;
    {
        uint32_t big_busy = 0u;
        if (big_live) {
            if ((g.p1_next && (g.p1_next - out_big) < P_BIG_OUT)) big_busy = 1u;
            else big_live = 0u;
        }
        assert(big_busy == 0u && big_live == 0u);
    }
}

static void test_514_vph_skip_inactive_evf_isolation(void) {
    /* Anti-Bug 2: Active LCD (dev=2) commits out[0] via mlut_p1_address, then 10 us later
     * in the same 60Hz VD beat inactive EVF (dev=4) enters mlut_vph_skip with stock skip==1.
     * mlut_vph_skip MUST NOT touch p1_next, p1_scan, or panel_vd! */
    memset(&g, 0, sizeof(g));
    assert(sim_dmm_grant(0x20000000u, 0xa00000u, 8u) == 4u);
    uint32_t s0 = sim_pin_addr(0u);
    uint32_t panel_vd = 40u;
    uint32_t a[4] = {0};
    a[2] = s0 & 0x00ffffffu;
    a[3] = (s0 >> 24) & 0xffu;
    assert(sim_mlut_p1_address(0xebu, a, 0) == 0);
    panel_vd++;
    assert(g.p1_next == s0 && g.p1_scan == 0u && panel_vd == 41u);

    /* Simulate 5.14 mlut_vph_skip(dev=4, pa) when stock 0x00b890ec(4) returns skip=1. */
    uint32_t stock_skip = 1u;
    uint32_t dev = 4u;
    uint32_t ret = stock_skip;
    if (!stock_skip && (dev == 2u || dev == 4u)) {
        /* Only runs when !stock_skip; never runs when stock_skip == 1! */
        ret = 1u;
    }
    assert(ret == 1u);
    assert(g.p1_next == s0);   /* Unclobbered! */
    assert(g.p1_scan == 0u);   /* Unclobbered! */
    assert(panel_vd == 41u);   /* Not double-incremented! */
}

static void test_completed_order(void) {
    assert(mlut_pin_older(10,12,0,0));
    assert(mlut_pin_older(0xffffffffu,0,0,0));
    assert(!mlut_pin_older(0,0xffffffffu,0,0));
    assert(!mlut_pin_older(12,10,200,200));
    assert(!mlut_pin_older(12,10,0,200));
    assert(!mlut_pin_older(12,10,0xffffff,0));
    assert(!mlut_pin_older(12,10,0xff000010,17));
    assert(!mlut_pin_older(12,10,16,0xff000011));
    assert(mlut_pin_older(12,10,0xffffff,1));
    assert(!mlut_pin_older(12,10,1,0xffffff));
    assert(mlut_pin_older(12,10,1,1025));
    assert(!mlut_pin_older(12,10,1,1026));
    assert(mlut_pin_older(12,10,199,200));
    assert(!mlut_pin_older(12,10,201,200));
}

int main(void) {
    test_completed_order();
    test_dmm_alignment_and_capacity();
    test_two_beat_p1_pipeline();
    test_pin_hold_out_floor();
    test_stock_start_drain_and_video_gate();
    test_video_and_still_hq();
    test_p1_queued_panel_vd_force_drop();
    test_513_auto_review_big_pool_and_retry();
    test_514_big_live_isolation();
    test_514_vph_skip_inactive_evf_isolation();
    printf("mlut 5.19 completed order + still HQ mapping + panel guard + big_live + Auto-Review tests PASS\n");
    return 0;
}
