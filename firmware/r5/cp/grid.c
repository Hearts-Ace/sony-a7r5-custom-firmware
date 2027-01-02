#include "grid.h"
#include "context.h"
#include "owners.h"
#include "grid_owners.h"
#include "control.h"

#define PTR(T,x) ((T *)(uintptr_t)(x))
#define ORDER 0xe8c1d8u
#define LIVE_FORCE_REBUILD (*PTR(volatile uint8_t, 0x16bacb4u))
void od_grid_prepare(struct od_context *c)
{
    const uint16_t *order = PTR(const uint16_t, ORDER);
    const int8_t *grid = (const void *)c->value.grid;
    for (unsigned level = 0; level < 8; ++level) {
        for (unsigned i = 0; i < 405; ++i) {
            uint32_t p = 0;
            for (unsigned ch = 0; ch < 3; ++ch) {
                int v = grid[ch * 405u + i];
                if (level)
                    v = v * (int)level >> 3;
                p |= ((uint32_t)v & 127u) << (22u - 10u * ch);
            }
            c->packed_grid[level][order[i]] = p;
        }
    }
}

static __attribute__((noinline)) unsigned od_grid_camera(const uint8_t *root)
{
    return ((unsigned (*)(uint32_t, unsigned))(uintptr_t)0x415161u)(
        *(const uint32_t *)(const void *)(root + 0x1ec), root[3]);
}

static unsigned od_grid_level(const uint8_t *root)
{
    return root[0x2f] <= 7 ? root[0x2f] : 0;
}

static __attribute__((noinline)) int od_grid_pin(
    const uint32_t *work, struct r5g_lease *pin, unsigned live)
{
    const uint8_t *root = PTR(const uint8_t, work[0]);
    const uint8_t *env = PTR(const uint8_t, work[1]);
    const struct od_context *ctx = od_work_pin(work, pin);
    int m;
    if (!root[0x36] && (m = od_match(ctx, work, env[0x25], 1)) &&
        (!live || (env[6] <= 1 && ctx->value.grid_enabled == 1)))
        return m;
    od_work_drop(pin);
    return 0;
}

static __attribute__((noinline)) void *od_grid_zero(void *dst, uint32_t size)
{
    return ((void *(*)(void *, uint32_t))(uintptr_t)0x5f58b0u)(dst, size);
}

/* Keep the original detector's port and settings history current. The
 * custom source rebuilds for a new owner, preview/final switch, strength
 * or native force request. */
unsigned od_grid_live_changed(const uint32_t *work, const uint32_t *out)
{
    unsigned changed = ((unsigned (*)(const uint32_t *, const uint32_t *))
                         (uintptr_t)0x231235u)(work, out);
    const uint8_t *root = PTR(const uint8_t, work[0]);
    unsigned index = PTR(const uint8_t, out[4])[0xb];
    unsigned camera = od_grid_camera(root);
    if (camera >= 4 || index >= 3)
        return changed;
    struct r5g_lease pin;
    unsigned built = __atomic_load_n(&OD_STATE->grid_built[camera][index], __ATOMIC_RELAXED);
    int m = od_grid_pin(work, &pin, 1);
    if (!m)
        return built || changed;
    unsigned key = (m == 2 ? 0x80000000u : 0u) | (pin.ticket << 3) | od_grid_level(root);
    od_work_drop(&pin);
    return key != built || LIVE_FORCE_REBUILD;
}

/* Substitute the packed table only at native live build calls. The original
 * controller owns the buffer, upload request, acknowledgement and cleanup.
 * In dual-track mode (has_preview), Photo EE uploads preview 5x9x9 while
 * Movie EE/REC uploads an all-zero identity 5x9x9 ahead of VFX 17^3 MLUT. */
void od_grid_live_build(const uint32_t *work, const uint32_t *out)
{
    const uint8_t *root = PTR(const uint8_t, work[0]);
    const uint8_t *env = PTR(const uint8_t, work[1]);
    uint8_t *history = PTR(uint8_t, out[3]);
    unsigned index = PTR(const uint8_t, out[4])[0xb];
    uintptr_t base = *(const uint32_t *)(const void *)(history + 0x6b0);
    void *table = base && index < 3 ? PTR(void, base + index * 1620u) : 0;
    unsigned camera = od_grid_camera(root);
    struct r5g_lease pin;
    int m = camera < 4 && table ? od_grid_pin(work, &pin, 1) : 0;
    if (m) {
        const struct od_context *ctx = pin.data;
        unsigned level = od_grid_level(root);
        unsigned prev = m == 2 ? 0x80000000u : 0u;
        /* State 3 consumes the flag in the original controller. During
         * state 4 this build satisfies the request in place. Consume it
         * before copying so an arrival during the copy remains pending. */
        if (history[0x27] == 4)
            LIVE_FORCE_REBUILD = 0;
        if (ctx->has_preview && !prev)
            od_grid_zero(table, 1620);
        else
            od_native_memcpy(table, ctx->packed_grid[level], 1620);
        __atomic_store_n(&OD_STATE->grid_built[camera][index], prev | (pin.ticket << 3) | level, __ATOMIC_RELEASE);
        od_work_drop(&pin);
        return;
    }
    ((void (*)(const uint32_t *, const uint32_t *))(uintptr_t)0x231655u)(work, out);
    if (camera < 4 && index < 3 && __atomic_load_n(&OD_STATE->grid_built[camera][index], __ATOMIC_RELAXED)) {
        /* In mode 1 the stock builder fills the inline table, while the
         * live uploader keeps reading the external buffer. Restore both. */
        if (table && env[6] == 1)
            od_native_memcpy(table, history + 0x5c, 1620);
        __atomic_store_n(&OD_STATE->grid_built[camera][index], 0, __ATOMIC_RELAXED);
    }
}

/* 0: displaced stock source classification. 1/2: disabled/enabled custom
 * still candidate; 3: custom metadata through the native live controller. */
unsigned od_grid_source(const uint32_t *work, const uint32_t *out)
{
    const uint8_t *root = PTR(const uint8_t, work[0]);
    const uint8_t *env = PTR(const uint8_t, work[1]);
    uint8_t *state = PTR(uint8_t, out[2]);
    uint32_t *field = (void *)(state + 0x20);
    unsigned index = PTR(const uint8_t, out[4])[0xb];
    struct r5g_lease pin;
    unsigned still = root[1];
    const struct od_context *c = od_grid_pin(work, &pin, !still) ? pin.data : 0;
    if (!still || !c) {
        (void)od_grid_state_stock(state);
        if (c) {
            od_work_drop(&pin);
            if (od_grid_camera(root) < 4)
                return 3;
        }
        return 0;
    }

    unsigned level = od_grid_level(root);
    unsigned selected = !c->has_preview && c->value.grid_enabled == 1 &&
        still == 1 && !root[2] && !env[6] &&
        ((env[0xc] == 6 && index == 3) || (env[0xc] == 0xb && index == 1));
    if (!selected || !od_grid_state_own(state, &pin, level)) {
        selected = 0;
        (void)od_grid_field_clear(field);
    }
    od_work_drop(&pin);

    *(uint32_t *)(void *)(state + 0x184) = 0;
    state[0x188] = selected;
    state[0x189] = 2u * selected;
    state[0x19] = state[0x1a] = 0x20;
    state[0x1b] = env[3] == 0;
    state[0x24] = selected;
    if (index <= 2)
        PTR(uint8_t, out[5])[index] = selected;
    if (root[3]) {
        uint8_t *snap = PTR(uint8_t, out[1]);
        *(uint32_t *)(void *)(snap + 0x60) = 0;
        snap[0x64] = selected;
        snap[0x65] = 2u * selected;
    }
    return selected + 1u;
}

void od_grid_snapshot(uint8_t *dst, const uint8_t *src)
{
    uint32_t *d = (void *)dst;
    const uint32_t *s = (const void *)src;
    d[0] = s[0];
    d[1] = s[1];
    d[3] = s[3];
    d[4] = s[4];
    if (!od_grid_field_copy(d + 2, s + 2)) {
        dst[0] = 0;
        dst[12] = 0;
    }
}

void od_grid_packet(uint8_t *packet, const uint8_t *env)
{
    uint32_t *dst = (void *)(packet + 0x350);
    const uint32_t *src = (const void *)(env + 0x44);
    dst[1] = src[1];
    if (!od_grid_field_copy(dst, src)) {
        packet[0x33c] = 0;
        packet[0x354] = 0;
    }
}

void od_grid_descriptor(uint8_t *desc, const uint8_t *packet)
{
    if (!desc)
        return;
    od_native_memcpy(desc, packet + 0x33c, 19);
    desc[0x18] = packet[0x354];
    if (!od_grid_field_copy((void *)(desc + 0x14), (const void *)(packet + 0x350))) {
        desc[0] = 0;
        desc[0x18] = 0;
    }
}

void od_grid_aa(uint32_t d, uint32_t a, uint32_t flags, const uint8_t *desc,
                uint32_t copy, uint32_t dst)
{
    extern void od_grid_aa_original(uint32_t, uint32_t, uint32_t, const uint8_t *, uint32_t, uint32_t);
    const uint32_t *source = (const void *)(desc + 0x14);
    uint32_t word = __atomic_load_n(source, __ATOMIC_ACQUIRE);
    uint32_t aa_key = 0;
    uint8_t local[32] __attribute__((aligned(4)));
    od_native_memcpy(local, desc, 28);
    /* Even a stock read must not send the mutable original descriptor to AA
     * after classification. Its writer could install a token before the
     * original upload branch's pointer load. The local word is stable. */
    struct r5g_lease pin = {0, 0};
    if ((word & 0xf0000000u) == OD_GRID_MARKER) {
        unsigned level;
        const struct od_context *c = od_grid_desc_pin(desc, &pin, &level);
        if (c && word == (OD_GRID_MARKER | (pin.ticket << 3) | level) &&
                 word == __atomic_load_n(source, __ATOMIC_ACQUIRE)) {
            aa_key = word & ~OD_GRID_MARKER;
            word = (uint32_t)(uintptr_t)c->packed_grid[level];
        } else {
            local[0] = 0;
            local[0x18] = 0;
            word = 0;
        }
    }
    *(uint32_t *)(void *)(local + 0x14) = word;
    *(uint32_t *)(void *)(local + 0x1c) = aa_key;
    od_grid_aa_original(d, a, flags, local, copy, dst);
    od_work_drop(&pin);
}

/* AA reaches this call only after choosing a real CamCore and a direct
 * SRAM write. Tagged photo3 and photo7 can replace its last live table. */
void od_grid_uploaded(const void *port, const void *table, unsigned photo_key)
{
    ((void (*)(const void *, const void *))(uintptr_t)0x757069u)(port, table);
    if (photo_key) {
        unsigned camera = ((unsigned (*)(const void *))(uintptr_t)0x25df9du)(port);
        if (camera < 4)
            for (unsigned i = 0; i < 3; ++i)
                if (__atomic_load_n(&OD_STATE->grid_built[camera][i], __ATOMIC_RELAXED) != photo_key)
                    __atomic_store_n(&OD_STATE->grid_built[camera][i], 0, __ATOMIC_RELAXED);
    }
}

/* The live ping-pong copy starts at native output +0x908. The grid state
 * starts eight bytes into it, so its source word is at block +0x28. */
void *od_grid_live_copy(uint8_t *dst, const uint8_t *src, uint32_t size)
{
    void *result = od_native_memcpy(dst, src, size);
    if (size == 0x110u && !od_grid_field_copy((void *)(dst + 0x28), (const void *)(src + 0x28))) {
        dst[0x20] = 0; /* state+0x18 */
        dst[0x2c] = 0; /* state+0x24 */
    }
    return result;
}

static __attribute__((noinline)) void od_grid_reset_built(void)
{
    (void)od_grid_zero(OD_STATE->grid_built, sizeof(OD_STATE->grid_built));
    __atomic_thread_fence(__ATOMIC_RELEASE);
}

/* Native live initialization clears both packet/state banks and its
 * independent snapshot. Retire their owners before the original zero. */
void *od_grid_live_reset(void *dst, uint32_t size)
{
    od_grid_reset_built();
    od_grid_forget_range((uintptr_t)dst, size);
    return od_grid_zero(dst, size);
}

void od_grid_fixed_init(void)
{
    od_grid_reset_built();
    od_grid_forget_range(0x18e82ecu, 4);
}
