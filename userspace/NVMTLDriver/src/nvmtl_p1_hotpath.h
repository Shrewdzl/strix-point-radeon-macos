#ifndef NVMTL_P1_HOTPATH_H
#define NVMTL_P1_HOTPATH_H

#include <stdatomic.h>
#include <stdint.h>

#define NVMTL_P1_HOTPATH_DISABLE_FLAG "/Users/Shared/gpu/nvmtl-no-p1-hotpath"

#define NVMTL_STAGE_DIRTY_VERT      (1u << 0)
#define NVMTL_STAGE_DIRTY_FRAG      (1u << 1)
#define NVMTL_STAGE_DIRTY_PIPE      (1u << 2)
#define NVMTL_STAGE_DIRTY_SAMPLE_PC (1u << 3)
#define NVMTL_STAGE_DIRTY_ALL       0x0fu

static inline uint64_t nvmtl_p1_surf_bloom_bit(uint32_t surf_id, uint32_t plane) {
    const uint32_t idx = ((surf_id * 2654435761u) ^ (plane & 0xffu)) & 63u;
    return 1ull << idx;
}

static inline int nvmtl_p1_bloom_might_contain(_Atomic uint64_t *bloom, uint32_t surf_id, uint32_t plane) {
    const uint64_t bits = atomic_load_explicit(bloom, memory_order_acquire);
    return (bits & nvmtl_p1_surf_bloom_bit(surf_id, plane)) != 0ull ? 1 : 0;
}

static inline void nvmtl_p1_bloom_add(_Atomic uint64_t *bloom, uint32_t surf_id, uint32_t plane) {
    atomic_fetch_or_explicit(bloom, nvmtl_p1_surf_bloom_bit(surf_id, plane), memory_order_release);
}

static inline void nvmtl_p1_bloom_store(_Atomic uint64_t *bloom, uint64_t mask) {
    atomic_store_explicit(bloom, mask, memory_order_release);
}

/* Pure-C dirty-bit state machine helpers (shared between driver & unit tests) */
typedef struct nvmtl_p1_dirty_state {
    uint8_t stage_bind_dirty;
    uint32_t vb_dirty_mask;
    uint32_t vb_valid_mask;
    uint32_t vb_dyn_stride_mask;
    const void *bound_emb_pso;
    const void *sample_pc_layout;
} nvmtl_p1_dirty_state;

static inline void nvmtl_p1_dirty_reset_all(nvmtl_p1_dirty_state *st) {
    st->stage_bind_dirty = NVMTL_STAGE_DIRTY_ALL;
    st->vb_dirty_mask = ~0u;
    st->vb_valid_mask = 0u;
    st->vb_dyn_stride_mask = 0u;
    st->bound_emb_pso = NULL;
    st->sample_pc_layout = NULL;
}

static inline void nvmtl_p1_dirty_on_pass_restart(nvmtl_p1_dirty_state *st) {
    st->stage_bind_dirty = NVMTL_STAGE_DIRTY_ALL;
    st->vb_dirty_mask = ~0u;
    st->vb_valid_mask = 0u;
    st->vb_dyn_stride_mask = 0u;
    st->bound_emb_pso = NULL;
    st->sample_pc_layout = NULL;
}

static inline void nvmtl_p1_dirty_on_slot_change(nvmtl_p1_dirty_state *st, uint32_t set, uint32_t binding, uint32_t nbuf) {
    if (set <= 1u) {
        st->stage_bind_dirty |= (uint8_t)(1u << set);
        if (set == 0u && binding < nbuf) {
            st->vb_dirty_mask |= (1u << binding);
        }
    }
}

static inline void nvmtl_p1_dirty_on_pipe_change(nvmtl_p1_dirty_state *st, int vin_dyn) {
    st->stage_bind_dirty |= (NVMTL_STAGE_DIRTY_VERT | NVMTL_STAGE_DIRTY_FRAG | NVMTL_STAGE_DIRTY_PIPE);
    st->vb_dirty_mask = ~0u;
    if (!vin_dyn) st->vb_dyn_stride_mask = 0u;
}

static inline int nvmtl_p1_can_skip_vertex_inputs(const nvmtl_p1_dirty_state *st, uint32_t vin_mask, uint32_t vin_dyn) {
    return ((st->vb_dirty_mask & vin_mask) == 0u &&
            (st->vb_valid_mask & vin_mask) == vin_mask &&
            (!vin_dyn || (st->vb_dyn_stride_mask & vin_dyn) == vin_dyn)) ? 1 : 0;
}

#endif
