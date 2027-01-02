#ifndef MLUT_RELEASE_H
#define MLUT_RELEASE_H

#include <stdint.h>

static __attribute__((noinline)) uint32_t mlut_swap(uint32_t *p, uint32_t old, uint32_t val) {
    return __atomic_compare_exchange_n(p,&old,val,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
}

/* 5.26 Dual-Track architecture: native VFX 17^3 MLUT runs on Movie/S&Q EE/REC
 * (exec_mode 2 or 3) and Still Capture Develop (mlut_capture_start). Photo EE
 * (exec_mode 1) uses the dedicated Preview ISP + 5x9x9 grid natively with zero
 * VDF/DMM/RC/VFX redraw. */
static inline int mlut_is_movie_exec(uint32_t exec_mode) {
    return exec_mode == 2u || exec_mode == 3u;
}

/* Compute which active VFX output ports receive 17^3 MLUT in Movie/S&Q mode.
 * - monitor_only == 0 (burn-in): all active ports (0..3) apply MLUT.
 * - monitor_only == 1 (PP preview-only): Port 0 (DRAM main recording stream)
 *   stays bypassed; secondary monitor ports (1..3: LCD/EVF/HDMI) apply MLUT.
 *   In Movie Standby (exec_mode == 2, not recording), if only Port 0 is active
 *   with no secondary monitor ports, allow Port 0 so standby preview still
 *   shows the LUT; in Movie REC (exec_mode == 3), NEVER touch Port 0. */
static inline uint32_t mlut_target_ports(uint32_t exec_mode, uint32_t ports, uint32_t monitor_only) {
    if (!monitor_only) return ports;
    uint32_t mon = ports & 0x0eu;
    if (mon != 0u) return mon;
    return (exec_mode == 2u) ? ports : 0u;
}

#endif
