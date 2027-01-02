#ifndef MLUT_RELEASE_H
#define MLUT_RELEASE_H

#include <stdint.h>

static __attribute__((noinline)) uint32_t mlut_swap(uint32_t *p, uint32_t old, uint32_t val) {
    return __atomic_compare_exchange_n(p,&old,val,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
}

/* Both full-frame high-speed modes use the same native callback family.
 * Only substitute the mode with the 488-line readout. Leave the normal
 * 904-line modes, APS-C, magnifier and all other inputs unchanged. */
static inline uint32_t mlut_hq_target(uint32_t mode, uint32_t crop) {
    if (crop) return 0u;
    if (mode == 0x5400u) return 0x5200u;
    if (mode == 0x5020u || mode == 0x5002u) return 0x5000u;
    return 0u;
}

/* VDF descriptor +0x8c is a creation VD, not a unique ID. On R5 a
 * missing type-2 record and wrap can both yield zero. Only accept a
 * bounded reverse step between nonzero 24-bit stamps. The registration
 * serial also catches a retained Pin after the creation window expires. */
static inline int mlut_pin_older(uint32_t serial, uint32_t last,
                                 uint32_t crt, uint32_t previous) {
    return (int32_t)(serial-last)<0 ||
        (crt-1u<0xffffffu && previous-1u<0xffffffu &&
         ((previous-crt-1u)&0xffffffu)<1024u);
}
#endif
