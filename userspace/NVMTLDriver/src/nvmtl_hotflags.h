#ifndef NVMTL_HOTFLAGS_H
#define NVMTL_HOTFLAGS_H

#include <stdatomic.h>
#include <stdint.h>

/*
 * NVMTLDriver unified hot-path flag cache & pure-C pass/barrier/wakeup helpers.
 *
 * Replaces per-draw/per-bind clock_gettime_nsec_np() + 4 atomic loads inside
 * nvmtl_vk_p1_hotpath_on() and nvmtl_vk_p0_snap_mask() with a single relaxed
 * atomic load from g_nvmtl_hot_flags, refreshed at command buffer begin / submit
 * boundaries every 250 ms (preserving full live hot-kill switch capability).
 */

#define NVMTL_HF_REFRESH_NS          250000000ull

/* Bit layout of g_nvmtl_hot_flags */
#define NVMTL_HF_P0_SNAP_MASK        0x0000001fu  /* bits 0..4: NVMTL_P0_SNAP_ALL */
#define NVMTL_HF_P1_HOTPATH          (1u << 5)    /* bit 5: P1 CPU hotpath dedup */
#define NVMTL_HF_SELF_SNAP_SHIFT     6u           /* bits 6..7: 0=off, 1=all, 2=shadow */
#define NVMTL_HF_SELF_SNAP_MASK      (3u << NVMTL_HF_SELF_SNAP_SHIFT)
#define NVMTL_HF_P3K                 (1u << 8)    /* bit 8: Build 89 P3-K1/K2 */
#define NVMTL_HF_PASSOPT             (1u << 9)    /* bit 9: pass/barrier/state opt */
#define NVMTL_HF_PUMP                (1u << 10)   /* bit 10: pump wakeup opt */
#define NVMTL_HF_P3K_PIGGYBACK       (1u << 11)   /* bit 11: direct-commit piggyback */
#define NVMTL_HF_INITIALIZED         (1u << 31)   /* bit 31: cache initialized */

/* Kill-switch file paths */
#define NVMTL_P0_SNAP_DISABLE_FLAG   "/Users/Shared/gpu/nvmtl-no-p0-snap"
#define NVMTL_P3K_DISABLE_FLAG       "/Users/Shared/gpu/nvmtl-no-p3k"
#define NVMTL_P3K_PIGGYBACK_FLAG     "/Users/Shared/gpu/nvmtl-no-p3k-piggyback"
#define NVMTL_PASSOPT_DISABLE_FLAG      "/Users/Shared/gpu/nvmtl-no-passopt"
#define NVMTL_PUMP_DISABLE_FLAG         "/Users/Shared/gpu/nvmtl-no-pump"

#ifndef NVMTL_HOTFLAGS_STANDALONE
extern _Atomic uint32_t g_nvmtl_hot_flags;
uint32_t nvmtl_hot_flags_refresh(int force);

static inline uint32_t nvmtl_hot_flags_read(void) {
    uint32_t flags = atomic_load_explicit(&g_nvmtl_hot_flags, memory_order_relaxed);
    if (__builtin_expect((flags & NVMTL_HF_INITIALIZED) == 0u, 0)) {
        flags = nvmtl_hot_flags_refresh(1);
    }
    return flags;
}

static inline uint32_t nvmtl_vk_p0_snap_mask(void) {
    return nvmtl_hot_flags_read() & NVMTL_HF_P0_SNAP_MASK;
}

static inline int nvmtl_vk_p1_hotpath_on(void) {
    return (nvmtl_hot_flags_read() & NVMTL_HF_P1_HOTPATH) != 0u ? 1 : 0;
}

static inline int nvmtl_vk_self_snap_is_on(void) {
    return (int)((nvmtl_hot_flags_read() & NVMTL_HF_SELF_SNAP_MASK) >> NVMTL_HF_SELF_SNAP_SHIFT);
}

static inline int nvmtl_hf_p3k_on(void) {
    return (nvmtl_hot_flags_read() & NVMTL_HF_P3K) != 0u ? 1 : 0;
}

static inline int nvmtl_hf_p3k_piggyback_on(void) {
    const uint32_t flags = nvmtl_hot_flags_read();
    return ((flags & NVMTL_HF_P3K) != 0u && (flags & NVMTL_HF_P3K_PIGGYBACK) != 0u) ? 1 : 0;
}

static inline int nvmtl_hf_passopt_on(void) {
    return (nvmtl_hot_flags_read() & NVMTL_HF_PASSOPT) != 0u ? 1 : 0;
}

static inline int nvmtl_hf_pump_on(void) {
    return (nvmtl_hot_flags_read() & NVMTL_HF_PUMP) != 0u ? 1 : 0;
}
#endif /* !NVMTL_HOTFLAGS_STANDALONE */

/*
 * Pure-C R3.1 / R3.2 / R3.3 / R4 decision helpers (shared by driver and offline unit tests).
 * Vulkan enum numeric values used directly so this header stays Vulkan-header independent:
 *   VK_ATTACHMENT_LOAD_OP_LOAD = 0, CLEAR = 1, DONT_CARE = 2
 *   VK_ATTACHMENT_STORE_OP_STORE = 0, DONT_CARE = 1
 *   VK_IMAGE_LAYOUT_UNDEFINED = 0, COLOR_ATTACHMENT_OPTIMAL = 2,
 *   DEPTH_STENCIL_ATTACHMENT_OPTIMAL = 3, DEPTH_STENCIL_READ_ONLY_OPTIMAL = 4,
 *   SHADER_READ_ONLY_OPTIMAL = 5
 */
enum {
    NVMTL_HF_LOAD_OP_LOAD      = 0u,
    NVMTL_HF_LOAD_OP_CLEAR     = 1u,
    NVMTL_HF_LOAD_OP_DONT_CARE = 2u,
    NVMTL_HF_STORE_OP_STORE     = 0u,
    NVMTL_HF_STORE_OP_DONT_CARE = 1u
};

/* R3.1: Resolve color attachment loadOp & storeOp with strict pixel safety */
static inline void nvmtl_hf_resolve_col_ops(int passopt_on, int is_load,
                                              int load_dontcare, int store_dontcare,
                                              uint32_t *out_load_op, uint32_t *out_store_op) {
    if (passopt_on && load_dontcare) {
        *out_load_op = NVMTL_HF_LOAD_OP_DONT_CARE;
    } else {
        *out_load_op = is_load ? NVMTL_HF_LOAD_OP_LOAD : NVMTL_HF_LOAD_OP_CLEAR;
    }
    *out_store_op = (passopt_on && store_dontcare)
        ? NVMTL_HF_STORE_OP_DONT_CARE
        : NVMTL_HF_STORE_OP_STORE;
}

/*
 * R3.1: Resolve depth or stencil attachment loadOp & storeOp.
 * ds_attach_mask: 0 = legacy unspecified (both attached), bit0 = depth attached, bit1 = stencil attached.
 * aspect_bit: 1u for depth, 2u for stencil.
 * When an aspect is NOT attached on a combined D/S texture (e.g. MaskCorners stencil-only pass),
 * returns DONT_CARE / DONT_CARE so RADV never emits a slow depth clear or full depth store.
 */
static inline void nvmtl_hf_resolve_ds_ops(int passopt_on, uint8_t ds_attach_mask, uint8_t aspect_bit,
                                             int is_load, int load_dontcare, int store_dontcare,
                                             int aspect_clear_allowed,
                                             uint32_t *out_load_op, uint32_t *out_store_op) {
    if (passopt_on && ds_attach_mask != 0u && (ds_attach_mask & aspect_bit) == 0u) {
        *out_load_op = NVMTL_HF_LOAD_OP_DONT_CARE;
        *out_store_op = NVMTL_HF_STORE_OP_DONT_CARE;
        return;
    }
    if (passopt_on && load_dontcare) {
        *out_load_op = NVMTL_HF_LOAD_OP_DONT_CARE;
    } else if (!is_load && aspect_clear_allowed) {
        *out_load_op = NVMTL_HF_LOAD_OP_CLEAR;
    } else {
        *out_load_op = NVMTL_HF_LOAD_OP_LOAD;
    }
    *out_store_op = (passopt_on && store_dontcare)
        ? NVMTL_HF_STORE_OP_DONT_CARE
        : NVMTL_HF_STORE_OP_STORE;
}

/* R3.2: Returns 1 if oldLayout is pure read-only and needs zero writeback cache flush */
static inline int nvmtl_hf_layout_is_read_only(uint32_t old_layout, int is_depth) {
    if (old_layout == 5u /* VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL */) return 1;
    if (is_depth && old_layout == 4u /* VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL */) return 1;
    return 0;
}

/* R3.3: Returns 1 if end_render_ex may preserve graphics descriptor/VB/push-constant bindings */
static inline int nvmtl_hf_end_render_preserve_bindings(int passopt_on, int was_dyn) {
    return (passopt_on && was_dyn) ? 1 : 0;
}

/* R3.3: Returns 1 if bind_pipeline may skip vb_dirty_mask = ~0u */
static inline int nvmtl_hf_bind_pipe_keep_vb(int passopt_on, uint32_t new_vin_dyn, uint32_t prev_vin_dyn) {
    return (passopt_on && new_vin_dyn == 0u && prev_vin_dyn == 0u) ? 1 : 0;
}

/* R4: Returns 1 if a condition broadcast must be issued */
static inline int nvmtl_hf_should_broadcast_waiters(int pump_opt_on, uint32_t waiter_count) {
    return (!pump_opt_on || waiter_count != 0u) ? 1 : 0;
}

/* R4: Returns 1 if nvmtl_ahead_kick() should be issued when worker is already pumping */
static inline int nvmtl_hf_should_kick_ahead(int pump_opt_on, int ahead_busy,
                                               uint32_t inflight, uint32_t cap,
                                               int has_eligible_work) {
    if (!pump_opt_on) return 1;
    if (ahead_busy) return 0;
    if (inflight >= cap) return 0;
    return has_eligible_work ? 1 : 0;
}

#endif /* NVMTL_HOTFLAGS_H */
