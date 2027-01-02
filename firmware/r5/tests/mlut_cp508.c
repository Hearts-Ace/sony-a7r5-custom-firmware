/* Host regression tests for R5 5.26 CP MLUT dual-track behavior:
 * - Photo preview (STILL_EE=1) and Playback (PB=4) NEVER enter MLUT VFX live path
 * - Movie/S&Q (MOVIE_EE=2, MOVIE_REC=3) enter native VFX 17^3 MLUT live path
 * - mlut_stock_start drain wait protects native photo/video pipelines from VFX_ERR=3
 * - mlut_swap atomic CAS helper
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../waveform/source/mlut_release.h"

#define CP_EXEC_MODE_STILL_EE   1u
#define CP_EXEC_MODE_MOVIE_EE   2u
#define CP_EXEC_MODE_MOVIE_REC  3u
#define CP_EXEC_MODE_PB         4u

struct sim_state {
    uint32_t enabled;
    uint32_t transaction_busy;
    uint32_t dma_inflight;
    uint32_t start_busy;
    uint32_t cap_ch_mask;
    uint32_t lv_mask;
    uint32_t lv_stale;
    uint32_t lv_epoch;
    uint32_t stock_start_calls;
    uint32_t delay_calls;
    uint32_t clear_busy_on_tick;
    uint32_t clear_dma_on_tick;
};

static struct sim_state g;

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
        if (mlut_swap(&g.start_busy, 0u, 1u)) {
            got = 1u;
            break;
        }
        uint32_t rmask = g.cap_ch_mask | g.lv_mask;
        if (!g.enabled && !g.transaction_busy && !g.dma_inflight && !rmask) {
            g.stock_start_calls++;
            return 0;
        }
        if (i >= 20u) break;
        sim_delay();
    }
    if (got) {
        for (unsigned i = 0u; g.dma_inflight && i < 20u; ++i) {
            sim_delay();
        }
    }
    int32_t rc = (g.dma_inflight || (!got && (g.cap_ch_mask | g.lv_mask))) ? 3 : (g.stock_start_calls++, 0);
    if (got) g.start_busy = 0u;
    return rc;
}

static void test_movie_exec_gate(void) {
    assert(mlut_is_movie_exec(0u) == 0);
    assert(mlut_is_movie_exec(CP_EXEC_MODE_STILL_EE) == 0);
    assert(mlut_is_movie_exec(CP_EXEC_MODE_MOVIE_EE) == 1);
    assert(mlut_is_movie_exec(CP_EXEC_MODE_MOVIE_REC) == 1);
    assert(mlut_is_movie_exec(CP_EXEC_MODE_PB) == 0);
    assert(mlut_is_movie_exec(5u) == 0);
    assert(mlut_is_movie_exec(~0u) == 0);

    uint32_t state = 0u;
    assert(mlut_swap(&state, 0u, 1u) == 1 && state == 1u);
    assert(mlut_swap(&state, 0u, 2u) == 0 && state == 1u);
    assert(mlut_swap(&state, 1u, 0u) == 1 && state == 0u);
}

static void test_stock_start_drain(void) {
    /* Brief start_busy contention drains cleanly without VFX_ERR=3. */
    memset(&g, 0, sizeof(g));
    g.enabled = 1u;
    g.start_busy = 1u;
    g.clear_busy_on_tick = 5u;
    assert(sim_mlut_stock_start() == 0);
    assert(g.lv_stale == 1u && g.lv_epoch == 1u);
    assert(g.delay_calls == 5u && g.stock_start_calls == 1u && g.start_busy == 0u);

    /* start_busy held >20 ticks with idle DMA/route still passes through safely. */
    memset(&g, 0, sizeof(g));
    g.enabled = 1u;
    g.start_busy = 1u;
    assert(sim_mlut_stock_start() == 0);
    assert(g.delay_calls == 20u && g.stock_start_calls == 1u);

    /* Brief dma_inflight drains cleanly within 4 ticks. */
    memset(&g, 0, sizeof(g));
    g.enabled = 1u;
    g.dma_inflight = 2u;
    g.clear_dma_on_tick = 4u;
    assert(sim_mlut_stock_start() == 0);
    assert(g.delay_calls == 4u && g.stock_start_calls == 1u && g.start_busy == 0u);

    /* Stuck dma_inflight past 20 ticks refuses stock start safely with rc=3. */
    memset(&g, 0, sizeof(g));
    g.enabled = 1u;
    g.dma_inflight = 3u;
    assert(sim_mlut_stock_start() == 3);
    assert(g.delay_calls == 20u && g.stock_start_calls == 0u && g.start_busy == 0u);
}

static void test_monitor_only_port_gating(void) {
    /* Burn-in (monitor_only == 0): all active ports receive MLUT in both EE and REC. */
    for (uint32_t ports = 1u; ports <= 15u; ++ports) {
        assert(mlut_target_ports(CP_EXEC_MODE_MOVIE_EE, ports, 0u) == ports);
        assert(mlut_target_ports(CP_EXEC_MODE_MOVIE_REC, ports, 0u) == ports);
    }

    /* Preview-only (monitor_only == 1) in Movie REC (mode 3):
     * Port 0 (main DRAM recording output) MUST NEVER be enabled!
     * Secondary ports 1..3 (LCD/EVF/HDMI) receive MLUT. */
    assert(mlut_target_ports(CP_EXEC_MODE_MOVIE_REC, 0x1u, 1u) == 0x0u);
    assert(mlut_target_ports(CP_EXEC_MODE_MOVIE_REC, 0x2u, 1u) == 0x2u);
    assert(mlut_target_ports(CP_EXEC_MODE_MOVIE_REC, 0x3u, 1u) == 0x2u);
    assert(mlut_target_ports(CP_EXEC_MODE_MOVIE_REC, 0x5u, 1u) == 0x4u);
    assert(mlut_target_ports(CP_EXEC_MODE_MOVIE_REC, 0x7u, 1u) == 0x6u);
    assert(mlut_target_ports(CP_EXEC_MODE_MOVIE_REC, 0xfu, 1u) == 0xeu);

    /* Preview-only in Movie Standby (mode 2, NOT recording):
     * Prefer secondary monitor ports 1..3 when present; if only Port 0 is active
     * in standby, allow Port 0 so standby LCD/EVF still displays LUT. */
    assert(mlut_target_ports(CP_EXEC_MODE_MOVIE_EE, 0x1u, 1u) == 0x1u);
    assert(mlut_target_ports(CP_EXEC_MODE_MOVIE_EE, 0x2u, 1u) == 0x2u);
    assert(mlut_target_ports(CP_EXEC_MODE_MOVIE_EE, 0x3u, 1u) == 0x2u);
    assert(mlut_target_ports(CP_EXEC_MODE_MOVIE_EE, 0x7u, 1u) == 0x6u);
    assert(mlut_target_ports(CP_EXEC_MODE_MOVIE_EE, 0xfu, 1u) == 0xeu);

    /* Verify 0x10FC mux verification math for preview-only (ports=0x3, apply=0x2, kept=0x1). */
    uint32_t ports = 0x3u, apply = 0x2u, kept = ports & ~apply;
    /* Port 0 bypassed (bits 0..1 = 1), Port 1 MLUT active (bit 4 = 0), active enable = 0x3 << 16 */
    uint32_t mux_good = (0x3u << 16) | 0x1u;
    uint32_t bypass_good = (!!(mux_good & 3u)) | ((mux_good >> 3) & 2u) | ((mux_good >> 6) & 4u) | ((mux_good >> 9) & 8u);
    assert(((mux_good >> 16) & 15u) == ports && (apply & bypass_good) == 0u && (kept & bypass_good) == kept);
    /* Port 0 accidentally cleared (bits 0..1 = 0): kept check MUST catch it! */
    uint32_t mux_bad = (0x3u << 16) | 0x0u;
    uint32_t bypass_bad = (!!(mux_bad & 3u)) | ((mux_bad >> 3) & 2u) | ((mux_bad >> 6) & 4u) | ((mux_bad >> 9) & 8u);
    assert((kept & bypass_bad) != kept);
}

int main(void) {
    test_movie_exec_gate();
    test_stock_start_drain();
    test_monitor_only_port_gating();
    printf("mlut 5.26 movie-only VFX gate + PP monitor-only port gating + stock drain wait tests PASS\n");
    return 0;
}
