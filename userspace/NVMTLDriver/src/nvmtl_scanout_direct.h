#ifndef NVMTL_SCANOUT_DIRECT_H
#define NVMTL_SCANOUT_DIRECT_H

#include <sys/mman.h>
#include "phx_scanout_direct_abi.h"
#include "nvmtl_p3k_client.h"
#include "nvmtl_hotflags.h"

#define NVMTL_PHXN_UC_TYPE         0x4E34384Eu
#define NVMTL_PHXN_SEL_HELLO       0u
#define NVMTL_PHXN_ABI_VERSION     1u
#define NVMTL_PHXN_HELLO_F_MINOR   (1u << 8)
#define NVMTL_DIRECT_PART_MAX      4u
#define NVMTL_SD_SYSCTL_CACHE_NS   250000000ull
#define NVMTL_SD_DIRTY_FILE_FLAG   "/Users/Shared/gpu/nvmtl-no-direct-dirty"
#define NVMTL_SD_DIRTY_STATS_FILE  "/tmp/strix-ws-direct-dirty.txt"
#define NVMTL_SD_DIRTY_BIN_COUNT   5u
#define NVMTL_SD_FUSED_FILE_FLAG   "/Users/Shared/gpu/nvmtl-no-fused-diff"
#define NVMTL_SD_FUSED_STATS_FILE  "/tmp/strix-ws-fused-diff.txt"
#define NVMTL_SD_P3_SAMESURF_FLAG  "/Users/Shared/gpu/nvmtl-no-p3-samesurf"

enum {
    NVMTL_SD_STATE_DEAD   = -1,
    NVMTL_SD_STATE_UNINIT = 0,
    NVMTL_SD_STATE_READY  = 1
};

typedef struct nvmtl_scanout_direct_lease {
    uint32_t surface_id;
    uint32_t slot_idx;
    uint64_t lease_id;
    uint64_t epoch;
    uint8_t  active;
} nvmtl_scanout_direct_lease;

typedef struct nvmtl_scanout_direct_test_ops {
    int (*query_direct_sysctl)(void);
    int (*bind_slots)(const struct phxn_scanout_bind_in *in, struct phxn_scanout_bind_out *out,
                      uint64_t *out_build, int *out_kr);
    int (*acquire)(const struct phxn_scanout_acquire_in *in, struct phxn_scanout_acquire_out *out, int *out_kr);
    int (*commit)(const struct phxn_scanout_commit_in *in, struct phxn_scanout_commit_out *out, int *out_kr);
    int (*abort)(const struct phxn_scanout_abort_in *in, int *out_kr);
    int (*copy_slot)(nvk_cmdbuf *c, nvk_image *img, const nvk_buffer *dst, size_t off, size_t row_bytes,
                     uint32_t x, uint32_t y, uint32_t w, uint32_t h);
} nvmtl_scanout_direct_test_ops;

typedef struct nvmtl_scanout_direct_stats {
    int      state;
    uint64_t direct_ok;
    uint64_t direct_commit_ok;
    uint64_t direct_commit_fail;
    uint64_t direct_abort;
    uint64_t direct_fallback;
    uint64_t direct_stale_flush;
    uint64_t direct_sync_dual;
    uint64_t direct_bind_attempts;
} nvmtl_scanout_direct_stats;

typedef struct nvmtl_scanout_direct_dirty_stats {
    uint64_t frames;
    uint64_t partial_frames;
    uint64_t full_frames;
    uint64_t full_resets;
    uint64_t total_rects;
    uint64_t copy_px_sum;
    uint64_t frame_px_sum;
    uint64_t screen_px_sum;
    uint64_t copy_bins[NVMTL_SD_DIRTY_BIN_COUNT];   /* <=5%, <=15%, <=35%, <=70%, >70% */
    uint64_t frame_bins[NVMTL_SD_DIRTY_BIN_COUNT];  /* <=5%, <=15%, <=35%, <=70%, >70% */
    uint8_t  dirty_enabled;
    uint8_t  slot_full[PHX_SCANOUT_DIRECT_SLOT_COUNT];
    uint8_t  slot_rect_count[PHX_SCANOUT_DIRECT_SLOT_COUNT];
    uint8_t  pad;
} nvmtl_scanout_direct_dirty_stats;

typedef struct nvmtl_scanout_direct_fused_stats {
    uint64_t fused_frames;
    uint64_t fallback_copy2;
    uint64_t fb_no_prev;
    uint64_t fb_same_surf;
    uint64_t fb_prev_dirty;
    uint64_t fb_disabled;
    uint64_t fb_nodcc;
    uint64_t fb_other;
    uint64_t mask_resets;
    uint64_t enabled_frames;
    uint8_t  fused_enabled;
    uint8_t  need_mask_reset;
    char     shader_variant[24];
} nvmtl_scanout_direct_fused_stats;

typedef int (*nvmtl_sd_copy_rects_fn)(nvk_cmdbuf *c, nvk_image *img, const nvk_buffer *dst, size_t off,
                                      size_t row_bytes, const uint32_t (*rects)[4], uint32_t rect_count);
typedef uint64_t (*nvmtl_sd_ext_counter_fn)(void);

typedef struct nvmtl_sd_mib_u64 {
    int    mib[4];
    size_t mib_len;
    int    state; /* 0 = uninit, 1 = ready, -1 = failed */
} nvmtl_sd_mib_u64;

typedef struct nvmtl_scanout_direct_ctx {
    os_unfair_lock lock;
    _Atomic int state;
    _Atomic int sysctl_cached;
    _Atomic uint64_t sysctl_checked_ns;
    _Atomic int logged_mode;
    io_connect_t conn;
    uint64_t kext_build;
    uintptr_t slot_va[PHX_SCANOUT_DIRECT_SLOT_COUNT];
    size_t va_len;
    nvk_buffer slot_buf[PHX_SCANOUT_DIRECT_SLOT_COUNT];
    uint32_t active_width;
    uint32_t active_height;
    uint32_t active_pitch;
    uint64_t slot_max_bytes;
    uint64_t active_bytes;
    nvmtl_sd_region slot_dirty[PHX_SCANOUT_DIRECT_SLOT_COUNT];
    uint64_t dirty_epoch;
    uint32_t dirty_w;
    uint32_t dirty_h;
    uint32_t dirty_pitch;
    uint32_t dirty_fmt;
    uint64_t dirty_copies;
    uint64_t dirty_reclaims;
    uint32_t dirty_ext_gen;
    uint8_t  dirty_ext_gen_valid;
    uint8_t  dirty_tracking_valid;
    uint8_t  fused_tracking_valid;
    uint8_t  fused_need_mask_reset;
    void    *fused_last_tex_ptr;
    uint64_t fused_last_gen;
    void    *fused_ref_tex_ptr;
    uint64_t fused_ref_gen;
    uint8_t  fused_same_surf_slots;
    nvmtl_sd_mib_u64 mib_copies;
    nvmtl_sd_mib_u64 mib_reclaims;
    _Atomic uint64_t stat_ok;
    _Atomic uint64_t stat_commit_ok;
    _Atomic uint64_t stat_commit_fail;
    _Atomic uint64_t stat_abort;
    _Atomic uint64_t stat_fallback;
    _Atomic uint64_t stat_stale_flush;
    _Atomic uint64_t stat_sync_dual;
    _Atomic uint64_t stat_bind_attempts;
    _Atomic uint64_t stat_skip_copyfwd;
    _Atomic uint64_t stat_p3k_extgen_hits;
    _Atomic uint64_t stat_p3k_piggyback_ok;
    _Atomic uint64_t stat_p3k_piggyback_fallback;
    _Atomic int      skip_override;
    _Atomic int      dirty_override;
    _Atomic int      dirty_file_off_cached;
    _Atomic uint64_t dirty_file_checked_ns;
    _Atomic int      dirty_logged_mode;
    _Atomic int      fused_override;
    _Atomic int      fused_file_off_cached;
    _Atomic uint64_t fused_file_checked_ns;
    _Atomic int      fused_logged_mode;
    _Atomic int      samesurf_file_off_cached;
    _Atomic uint64_t flags_checked_ns;
    _Atomic uint64_t stat_fused_same_surf_hits;
    _Atomic uint64_t stat_fused_frames;
    _Atomic uint64_t stat_fused_fb_no_prev;
    _Atomic uint64_t stat_fused_fb_same_surf;
    _Atomic uint64_t stat_fused_fb_prev_dirty;
    _Atomic uint64_t stat_fused_fb_disabled;
    _Atomic uint64_t stat_fused_fb_nodcc;
    _Atomic uint64_t stat_fused_fb_other;
    _Atomic uint64_t stat_fused_mask_resets;
    _Atomic uint64_t stat_fused_enabled_sum;
    _Atomic uint64_t stat_dirty_frames;
    _Atomic uint64_t stat_dirty_partial_frames;
    _Atomic uint64_t stat_dirty_full_frames;
    _Atomic uint64_t stat_dirty_full_resets;
    _Atomic uint64_t stat_dirty_total_rects;
    _Atomic uint64_t stat_dirty_copy_px_sum;
    _Atomic uint64_t stat_dirty_frame_px_sum;
    _Atomic uint64_t stat_dirty_screen_px_sum;
    _Atomic uint64_t stat_dirty_copy_bins[NVMTL_SD_DIRTY_BIN_COUNT];
    _Atomic uint64_t stat_dirty_frame_bins[NVMTL_SD_DIRTY_BIN_COUNT];
} nvmtl_scanout_direct_ctx;

static nvmtl_scanout_direct_ctx g_nvmtl_sd = {
    .lock = OS_UNFAIR_LOCK_INIT,
    .state = NVMTL_SD_STATE_UNINIT,
    .sysctl_cached = -1,
    .logged_mode = -1,
    .conn = IO_OBJECT_NULL,
    .skip_override = -1,
    .dirty_override = -1,
    .dirty_file_off_cached = -1,
    .dirty_logged_mode = -1,
    .fused_need_mask_reset = 1u,
    .fused_override = -1,
    .fused_file_off_cached = -1,
    .fused_logged_mode = -1,
    .samesurf_file_off_cached = -1,
};
static const nvmtl_scanout_direct_test_ops *g_nvmtl_sd_test_ops = NULL;
static nvmtl_sd_copy_rects_fn g_nvmtl_sd_copy_rects_hook = NULL;
static nvmtl_sd_ext_counter_fn g_nvmtl_sd_test_copies_fn = NULL;
static nvmtl_sd_ext_counter_fn g_nvmtl_sd_test_reclaims_fn = NULL;
static __weak NVMTLTexture *g_nvmtl_sd_last_direct_tex = nil;
static __weak NVMTLTexture *g_nvmtl_sd_ref_tex = nil;
static char g_nvmtl_sd_fused_flag_path[256] = NVMTL_SD_FUSED_FILE_FLAG;

static BOOL nvmtl_is_windowserver(void);
extern int nvmtl_vk_buffer_import_host(void *ptr, size_t size, nvk_buffer *out);
extern void nvmtl_vk_buffer_destroy(nvk_buffer *b);
extern int nvmtl_vk_cmd_copy_image_rect_to_buffer(nvk_cmdbuf *c, nvk_image *img, const nvk_buffer *dst, size_t off,
                                                  size_t row_bytes, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
extern int nvmtl_vk_cmd_copy_image_rects_to_buffer(nvk_cmdbuf *c, nvk_image *img, const nvk_buffer *dst, size_t off,
                                                   size_t row_bytes, const uint32_t (*rects)[4], uint32_t rect_count);

static int nvmtl_sd_test_mode(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *envVal = getenv("NVMTL_SCANOUT_DIRECT_TEST");
        cached = (envVal && envVal[0] == '1') ? 1 : 0;
    }
    return cached;
}

static int nvmtl_sd_test_force(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *envVal = getenv("NVMTL_SCANOUT_DIRECT_FORCE");
        cached = (nvmtl_sd_test_mode() && envVal && envVal[0] == '1') ? 1 : 0;
    }
    return cached;
}

static inline int nvmtl_scanout_direct_is_ready(void) {
    return atomic_load_explicit(&g_nvmtl_sd.state, memory_order_acquire) == NVMTL_SD_STATE_READY;
}

static inline uint32_t nvmtl_sd_area_bin(uint64_t areaPx, uint64_t screenPx) {
    if (!screenPx) return 4u;
    if (areaPx * 100ull <= 5ull * screenPx)  return 0u;
    if (areaPx * 100ull <= 15ull * screenPx) return 1u;
    if (areaPx * 100ull <= 35ull * screenPx) return 2u;
    if (areaPx * 100ull <= 70ull * screenPx) return 3u;
    return 4u;
}

static void nvmtl_sd_mark_all_full_locked(void) {
    for (uint32_t idx = 0u; idx < PHX_SCANOUT_DIRECT_SLOT_COUNT; idx++) {
        g_nvmtl_sd.slot_dirty[idx].full = 1u;
        g_nvmtl_sd.slot_dirty[idx].count = 0u;
    }
    g_nvmtl_sd.fused_need_mask_reset = 1u;
    g_nvmtl_sd.fused_same_surf_slots = 0u;
    g_nvmtl_sd_ref_tex = nil;
    g_nvmtl_sd.fused_ref_tex_ptr = NULL;
    g_nvmtl_sd.fused_ref_gen = 0ull;
    atomic_fetch_add(&g_nvmtl_sd.stat_dirty_full_resets, 1);
}

static void nvmtl_scanout_direct_mark_all_full(void) {
    if (!nvmtl_scanout_direct_is_ready()) return;
    os_unfair_lock_lock(&g_nvmtl_sd.lock);
    nvmtl_sd_mark_all_full_locked();
    g_nvmtl_sd.dirty_ext_gen_valid = 0u;
    g_nvmtl_sd.dirty_tracking_valid = 0u;
    g_nvmtl_sd.fused_tracking_valid = 0u;
    os_unfair_lock_unlock(&g_nvmtl_sd.lock);
}

static void nvmtl_scanout_direct_on_shadow_dealloc(const void *texPtr) {
    if (!texPtr) return;
    os_unfair_lock_lock(&g_nvmtl_sd.lock);
    if (g_nvmtl_sd.fused_last_tex_ptr == texPtr) {
        g_nvmtl_sd.fused_last_tex_ptr = NULL;
        g_nvmtl_sd.fused_last_gen = 0ull;
        g_nvmtl_sd.fused_need_mask_reset = 1u;
        g_nvmtl_sd.fused_same_surf_slots = 0u;
        g_nvmtl_sd_ref_tex = nil;
        g_nvmtl_sd.fused_ref_tex_ptr = NULL;
        g_nvmtl_sd.fused_ref_gen = 0ull;
    } else if (g_nvmtl_sd.fused_ref_tex_ptr == texPtr) {
        g_nvmtl_sd.fused_ref_tex_ptr = NULL;
        g_nvmtl_sd.fused_ref_gen = 0ull;
        g_nvmtl_sd.fused_same_surf_slots = 0u;
        g_nvmtl_sd_ref_tex = nil;
    }
    os_unfair_lock_unlock(&g_nvmtl_sd.lock);
}

static void nvmtl_sd_refresh_flags_if_due(uint64_t nowNs) {
    const uint64_t lastNs = atomic_load_explicit(&g_nvmtl_sd.flags_checked_ns, memory_order_relaxed);
    const int dirtyCached = atomic_load_explicit(&g_nvmtl_sd.dirty_file_off_cached, memory_order_acquire);
    const int fusedCached = atomic_load_explicit(&g_nvmtl_sd.fused_file_off_cached, memory_order_acquire);
    const int ssCached = atomic_load_explicit(&g_nvmtl_sd.samesurf_file_off_cached, memory_order_acquire);
    if (dirtyCached >= 0 && fusedCached >= 0 && ssCached >= 0 &&
        nowNs - lastNs < NVMTL_SD_SYSCTL_CACHE_NS) {
        return;
    }
    char fusedPath[256];
    os_unfair_lock_lock(&g_nvmtl_sd.lock);
    strlcpy(fusedPath, g_nvmtl_sd_fused_flag_path, sizeof(fusedPath));
    os_unfair_lock_unlock(&g_nvmtl_sd.lock);
    const int dirtyOff = (access(NVMTL_SD_DIRTY_FILE_FLAG, F_OK) == 0) ? 1 : 0;
    const int fusedOff = (fusedPath[0] && access(fusedPath, F_OK) == 0) ? 1 : 0;
    const int ssOff = (access(NVMTL_SD_P3_SAMESURF_FLAG, F_OK) == 0) ? 1 : 0;
    atomic_store_explicit(&g_nvmtl_sd.dirty_file_off_cached, dirtyOff, memory_order_release);
    atomic_store_explicit(&g_nvmtl_sd.fused_file_off_cached, fusedOff, memory_order_release);
    atomic_store_explicit(&g_nvmtl_sd.samesurf_file_off_cached, ssOff, memory_order_release);
    atomic_store_explicit(&g_nvmtl_sd.dirty_file_checked_ns, nowNs, memory_order_relaxed);
    atomic_store_explicit(&g_nvmtl_sd.fused_file_checked_ns, nowNs, memory_order_relaxed);
    atomic_store_explicit(&g_nvmtl_sd.flags_checked_ns, nowNs, memory_order_relaxed);
}

static int nvmtl_scanout_direct_p3_samesurf_enabled_at(uint64_t nowNs) {
    static int envCached = -1;
    if (envCached < 0) {
        const char *envVal = getenv("NVMTL_NO_P3_SAMESURF");
        envCached = (envVal && envVal[0] && envVal[0] != '0') ? 0 : 1;
    }
    if (!envCached) return 0;
    nvmtl_sd_refresh_flags_if_due(nowNs);
    return atomic_load_explicit(&g_nvmtl_sd.samesurf_file_off_cached, memory_order_acquire) ? 0 : 1;
}

static int nvmtl_scanout_direct_fused_enabled_at(uint64_t nowNs) {
    const int ov = atomic_load_explicit(&g_nvmtl_sd.fused_override, memory_order_acquire);
    if (ov >= 0) return ov ? 1 : 0;
    if (nvmtl_sd_test_mode()) {
        const char *envFused = getenv("NVMTL_DIRECT_FUSED_DIFF");
        if (envFused && envFused[0] == '0') return 0;
    } else {
        static int envCached = -1;
        if (envCached < 0) {
            const char *envFused = getenv("NVMTL_DIRECT_FUSED_DIFF");
            envCached = (envFused && envFused[0] == '0') ? 0 : 1;
        }
        if (!envCached) return 0;
    }
    nvmtl_sd_refresh_flags_if_due(nowNs);
    const int fileOff = atomic_load_explicit(&g_nvmtl_sd.fused_file_off_cached, memory_order_acquire);
    const int enabled = fileOff ? 0 : 1;
    if (!enabled && atomic_exchange(&g_nvmtl_sd.fused_logged_mode, 0) == 1) {
        nvlog("ws-shadow direct fused: OFF (hot-disabled via file flag)");
    }
    return enabled;
}

static int nvmtl_scanout_direct_fused_enabled(void) {
    return nvmtl_scanout_direct_fused_enabled_at(clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
}

static void nvmtl_sd_write_fused_stats_file(uint64_t totalFrames) {
    const char *customPath = getenv("NVMTL_DIRECT_FUSED_STATS_PATH");
    const char *targetPath = NULL;
    if (customPath && customPath[0]) {
        targetPath = customPath;
    } else if (!nvmtl_sd_test_mode() && nvmtl_is_windowserver()) {
        targetPath = NVMTL_SD_FUSED_STATS_FILE;
    }
    if (!targetPath) return;
    const uint64_t fusedFrames = atomic_load(&g_nvmtl_sd.stat_fused_frames);
    const uint64_t fbNoPrev = atomic_load(&g_nvmtl_sd.stat_fused_fb_no_prev);
    const uint64_t fbSameSurf = atomic_load(&g_nvmtl_sd.stat_fused_fb_same_surf);
    const uint64_t fbPrevDirty = atomic_load(&g_nvmtl_sd.stat_fused_fb_prev_dirty);
    const uint64_t fbDisabled = atomic_load(&g_nvmtl_sd.stat_fused_fb_disabled);
    const uint64_t fbNodcc = atomic_load(&g_nvmtl_sd.stat_fused_fb_nodcc);
    const uint64_t fbOther = atomic_load(&g_nvmtl_sd.stat_fused_fb_other);
    const uint64_t fbTotal = fbNoPrev + fbSameSurf + fbPrevDirty + fbDisabled + fbNodcc + fbOther;
    const uint64_t maskResets = atomic_load(&g_nvmtl_sd.stat_fused_mask_resets);
    const uint64_t sameSurfHits = atomic_load(&g_nvmtl_sd.stat_fused_same_surf_hits);
    const uint64_t enabledSum = atomic_load(&g_nvmtl_sd.stat_fused_enabled_sum);
    const double avgFusedEnabled = totalFrames ? ((double)enabledSum / (double)totalFrames) : 0.0;
    const char *variantName = nvmtl_vk_fused_diff_variant_name();
    char buf[768];
    const int len = snprintf(
        buf, sizeof(buf),
        "pid %d uptime_ns %llu fused_on %d shader_variant %s\n"
        "fused_frames %llu same_surf_hits %llu fallback_copy2 %llu mask_resets %llu avg_fused_enabled %.4f\n"
        "fallback_reasons: no_prev %llu same_surf %llu prev_dirty %llu disabled %llu nodcc %llu other %llu\n",
        getpid(), (unsigned long long)clock_gettime_nsec_np(CLOCK_UPTIME_RAW),
        nvmtl_scanout_direct_fused_enabled(),
        variantName ? variantName : "none",
        (unsigned long long)fusedFrames,
        (unsigned long long)sameSurfHits,
        (unsigned long long)fbTotal,
        (unsigned long long)maskResets,
        avgFusedEnabled,
        (unsigned long long)fbNoPrev,
        (unsigned long long)fbSameSurf,
        (unsigned long long)fbPrevDirty,
        (unsigned long long)fbDisabled,
        (unsigned long long)fbNodcc,
        (unsigned long long)fbOther);
    if (len > 0) {
        nvmtl_stats_write_async(targetPath, buf, (size_t)len < sizeof(buf) ? (size_t)len : sizeof(buf) - 1u);
    }
}

static int nvmtl_scanout_direct_dirty_rect_enabled_at(uint64_t nowNs) {
    const int ov = atomic_load_explicit(&g_nvmtl_sd.dirty_override, memory_order_acquire);
    if (ov >= 0) return ov ? 1 : 0;
    static int envCached = -1;
    if (envCached < 0) {
        const char *envRect = getenv("NVMTL_DIRECT_DIRTY_RECT");
        const char *envTrack = getenv("NVMTL_DIRECT_DIRTY_TRACK");
        const int offByEnv = ((envRect && envRect[0] == '0') || (envTrack && envTrack[0] == '0')) ? 1 : 0;
        envCached = offByEnv ? 0 : 1;
    }
    if (!envCached) return 0;
    nvmtl_sd_refresh_flags_if_due(nowNs);
    const int fileOff = atomic_load_explicit(&g_nvmtl_sd.dirty_file_off_cached, memory_order_acquire);
    const int enabled = fileOff ? 0 : 1;
    if (atomic_exchange(&g_nvmtl_sd.dirty_logged_mode, enabled) != enabled) {
        nvlog("ws-shadow direct dirty: mode=%s (env=%d file_off=%d)",
              enabled ? "ON (4-rect 3-slot)" : "OFF (fullscreen)", envCached, fileOff);
    }
    return enabled;
}

static int nvmtl_scanout_direct_dirty_rect_enabled(void) {
    return nvmtl_scanout_direct_dirty_rect_enabled_at(clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
}

static int nvmtl_sd_read_mib_u64(nvmtl_sd_mib_u64 *entry, const char *sysctlName, uint64_t *outVal) {
    if (!entry || !sysctlName || !outVal) return -1;
    if (entry->state == 0) {
        size_t len = 4u;
        if (sysctlnametomib(sysctlName, entry->mib, &len) == 0 && len > 0u) {
            entry->mib_len = len;
            entry->state = 1;
        } else {
            entry->state = -1;
            return -1;
        }
    }
    if (entry->state != 1) return -1;
    uint64_t rawVal = 0ull;
    size_t rawSz = sizeof(rawVal);
    if (sysctl(entry->mib, (u_int)entry->mib_len, &rawVal, &rawSz, NULL, 0) != 0 || rawSz != sizeof(rawVal)) {
        return -1;
    }
    *outVal = rawVal;
    return 0;
}

static int nvmtl_sd_read_ext_counters(uint64_t *outCopies, uint64_t *outReclaims) {
    if (g_nvmtl_sd_test_copies_fn || g_nvmtl_sd_test_reclaims_fn) {
        *outCopies = g_nvmtl_sd_test_copies_fn ? g_nvmtl_sd_test_copies_fn() : 0ull;
        *outReclaims = g_nvmtl_sd_test_reclaims_fn ? g_nvmtl_sd_test_reclaims_fn() : 0ull;
        return 0;
    }
    if (nvmtl_sd_test_mode() && g_nvmtl_sd_test_ops != NULL) {
        *outCopies = 0ull;
        *outReclaims = 0ull;
        return 0;
    }
    const int rcCopies = nvmtl_sd_read_mib_u64(&g_nvmtl_sd.mib_copies, "debug.phxscanout_copies", outCopies);
    const int rcReclaims = nvmtl_sd_read_mib_u64(&g_nvmtl_sd.mib_reclaims, PHX_SYSCTL_SCANOUT_DIRECT_RECLAIMS, outReclaims);
    return (rcCopies == 0 && rcReclaims == 0) ? 0 : -1;
}

static void nvmtl_sd_write_dirty_stats_file(uint64_t frames) {
    const char *customPath = getenv("NVMTL_DIRECT_DIRTY_STATS_PATH");
    const char *targetPath = NULL;
    if (customPath && customPath[0]) {
        targetPath = customPath;
    } else if (!nvmtl_sd_test_mode() && nvmtl_is_windowserver()) {
        targetPath = NVMTL_SD_DIRTY_STATS_FILE;
    }
    if (!targetPath) return;
    const uint64_t partialFrames = atomic_load(&g_nvmtl_sd.stat_dirty_partial_frames);
    const uint64_t fullFrames = atomic_load(&g_nvmtl_sd.stat_dirty_full_frames);
    const uint64_t fullResets = atomic_load(&g_nvmtl_sd.stat_dirty_full_resets);
    const uint64_t totalRects = atomic_load(&g_nvmtl_sd.stat_dirty_total_rects);
    const uint64_t copyPx = atomic_load(&g_nvmtl_sd.stat_dirty_copy_px_sum);
    const uint64_t framePx = atomic_load(&g_nvmtl_sd.stat_dirty_frame_px_sum);
    const uint64_t screenPx = atomic_load(&g_nvmtl_sd.stat_dirty_screen_px_sum);
    const double avgCopyPct = screenPx ? (100.0 * (double)copyPx / (double)screenPx) : 100.0;
    const double avgFramePct = screenPx ? (100.0 * (double)framePx / (double)screenPx) : 100.0;
    const double avgRects = frames ? ((double)totalRects / (double)frames) : 0.0;
    char buf[768];
    const int len = snprintf(
        buf, sizeof(buf),
        "pid %d uptime_ns %llu dirty_on %d\n"
        "frames %llu partial_frames %llu full_frames %llu full_resets %llu\n"
        "avg_copy_pct %.2f avg_frame_pct %.2f avg_rects %.2f\n"
        "copy_bins: <=5%% %llu <=15%% %llu <=35%% %llu <=70%% %llu >70%% %llu\n"
        "frame_bins: <=5%% %llu <=15%% %llu <=35%% %llu <=70%% %llu >70%% %llu\n"
        "direct: commits %llu aborts %llu fallbacks %llu copyfwd_skips %llu\n",
        getpid(), (unsigned long long)clock_gettime_nsec_np(CLOCK_UPTIME_RAW),
        nvmtl_scanout_direct_dirty_rect_enabled(),
        (unsigned long long)frames,
        (unsigned long long)partialFrames,
        (unsigned long long)fullFrames,
        (unsigned long long)fullResets,
        avgCopyPct, avgFramePct, avgRects,
        (unsigned long long)atomic_load(&g_nvmtl_sd.stat_dirty_copy_bins[0]),
        (unsigned long long)atomic_load(&g_nvmtl_sd.stat_dirty_copy_bins[1]),
        (unsigned long long)atomic_load(&g_nvmtl_sd.stat_dirty_copy_bins[2]),
        (unsigned long long)atomic_load(&g_nvmtl_sd.stat_dirty_copy_bins[3]),
        (unsigned long long)atomic_load(&g_nvmtl_sd.stat_dirty_copy_bins[4]),
        (unsigned long long)atomic_load(&g_nvmtl_sd.stat_dirty_frame_bins[0]),
        (unsigned long long)atomic_load(&g_nvmtl_sd.stat_dirty_frame_bins[1]),
        (unsigned long long)atomic_load(&g_nvmtl_sd.stat_dirty_frame_bins[2]),
        (unsigned long long)atomic_load(&g_nvmtl_sd.stat_dirty_frame_bins[3]),
        (unsigned long long)atomic_load(&g_nvmtl_sd.stat_dirty_frame_bins[4]),
        (unsigned long long)atomic_load(&g_nvmtl_sd.stat_commit_ok),
        (unsigned long long)atomic_load(&g_nvmtl_sd.stat_abort),
        (unsigned long long)atomic_load(&g_nvmtl_sd.stat_fallback),
        (unsigned long long)atomic_load(&g_nvmtl_sd.stat_skip_copyfwd));
    if (len > 0) {
        nvmtl_stats_write_async(targetPath, buf, (size_t)len < sizeof(buf) ? (size_t)len : sizeof(buf) - 1u);
    }
}

static int nvmtl_scanout_direct_skip_intermediate_enabled(void) {
    const int ov = atomic_load_explicit(&g_nvmtl_sd.skip_override, memory_order_acquire);
    if (ov >= 0) return ov ? 1 : 0;
    static int cached = -1;
    if (cached < 0) {
        const char *envVal = getenv("NVMTL_DIRECT_SKIP_INTERMEDIATE");
        cached = (envVal && envVal[0] == '0') ? 0 : 1;
        nvlog("ws-shadow direct copy-fwd: skip intermediate copy-forward CB is %s (NVMTL_DIRECT_SKIP_INTERMEDIATE=%s)",
              cached ? "ON" : "OFF", envVal ? envVal : "unset");
    }
    return cached;
}

static BOOL nvmtl_scanout_direct_is_copy_forward_cb(__unsafe_unretained NVMTLCommandBuffer *cb,
                                                    __unsafe_unretained NVMTLTexture *dstRoot) {
    if (!nvmtl_scanout_direct_skip_intermediate_enabled()) return NO;
    if (!cb || !dstRoot || !dstRoot->_wsShadow || !dstRoot->_surf) return NO;
    if (cb->_nEnc != 1u || cb->_wsFwdRenderPasses != 1u) return NO;
    if (cb->_nEnqueue != 0u) return NO;
    if (cb->_nHandlers != 0u || (cb->_scheduledHandlers && cb->_scheduledHandlers.count != 0u)) return NO;
    if (cb->_nPresent != 0u) return NO;
    if (cb->_parts && cb->_parts.count != 0u) return NO;
    if (cb->_signals && cb->_signals.count != 0u) return NO;
    if (cb->_shdN != 1u || cb->_shdOverflow || cb->_shdT[0] != (__bridge void *)dstRoot) return NO;
    if (cb->_wsFwdFragWsShadowCount == 0u || cb->_wsFwdFragOtherTexCount != 0u) return NO;
    if (!cb->_wsFwdFragWsShadowSrc || cb->_wsFwdFragWsShadowSrc == (void *)1) return NO;
    if (cb->_wsFwdFragWsShadowSrc == (__bridge void *)dstRoot) return NO;
    if (cb->_wsFwdFragWsShadowW != dstRoot->_i.w ||
        cb->_wsFwdFragWsShadowH != dstRoot->_i.h ||
        cb->_wsFwdFragWsShadowFmt != dstRoot->_fmt) return NO;
    return YES;
}

static int nvmtl_scanout_direct_enabled(int lutActive) {
    if (atomic_load_explicit(&g_nvmtl_sd.state, memory_order_acquire) == NVMTL_SD_STATE_DEAD)
        return 0;
    const int testMode = nvmtl_sd_test_mode();
    if (!testMode) {
        static int envOff = -1;
        if (envOff < 0) {
            const char *ev = getenv("NVMTL_SCANOUT_DIRECT");
            envOff = (ev && ev[0] == '0') ? 1 : 0;
        }
        if (envOff) return 0;
    }
    if (!testMode) {
        if (!nvmtl_is_windowserver() || !lutActive || nvmtl_vk_vendor() != 0x1002u)
            return 0;
    } else if (g_nvmtl_sd_test_ops && g_nvmtl_sd_test_ops->query_direct_sysctl) {
        return g_nvmtl_sd_test_ops->query_direct_sysctl() ? 1 : 0;
    } else if (nvmtl_sd_test_force()) {
        return 1;
    }
    const uint64_t nowNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    int val = atomic_load_explicit(&g_nvmtl_sd.sysctl_cached, memory_order_acquire);
    const uint64_t lastNs = atomic_load_explicit(&g_nvmtl_sd.sysctl_checked_ns, memory_order_relaxed);
    if (val < 0 || nowNs - lastNs >= NVMTL_SD_SYSCTL_CACHE_NS) {
        int rawVal = 0;
        size_t rawSz = sizeof(rawVal);
        val = (sysctlbyname(PHX_SYSCTL_SCANOUT_DIRECT, &rawVal, &rawSz, NULL, 0) == 0 && rawVal != 0) ? 1 : 0;
        atomic_store_explicit(&g_nvmtl_sd.sysctl_cached, val, memory_order_release);
        atomic_store_explicit(&g_nvmtl_sd.sysctl_checked_ns, nowNs, memory_order_relaxed);
        const int prevLogged = atomic_exchange(&g_nvmtl_sd.logged_mode, val);
        if (prevLogged != val) {
            if (prevLogged >= 0) nvmtl_scanout_direct_mark_all_full();
            if (val != 0) nvlog("ws-shadow direct: sysctl %s=1 detected", PHX_SYSCTL_SCANOUT_DIRECT);
        }
    }
    return val != 0;
}

static int nvmtl_sd_alloc_placeholder_vas(uintptr_t outVa[PHX_SCANOUT_DIRECT_SLOT_COUNT], size_t *outLen) {
    const size_t keepSize = (size_t)PHX_SCANOUT_DIRECT_SLOT_COUNT * (size_t)PHX_SCANOUT_DIRECT_SLOT_STRIDE;
    const size_t alignBytes = (size_t)PHX_SCANOUT_DIRECT_VA_ALIGN;
    const size_t rawSize = keepSize + alignBytes;
    void *raw = mmap(NULL, rawSize, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (raw == MAP_FAILED) return -1;
    const uintptr_t rawAddr = (uintptr_t)raw;
    const uintptr_t alignedAddr = (rawAddr + alignBytes - 1u) & ~(uintptr_t)(alignBytes - 1u);
    const size_t headTrim = (size_t)(alignedAddr - rawAddr);
    const size_t tailTrim = rawSize - headTrim - keepSize;
    if (headTrim > 0) munmap((void *)rawAddr, headTrim);
    if (tailTrim > 0) munmap((void *)(alignedAddr + keepSize), tailTrim);
    for (uint32_t idx = 0; idx < PHX_SCANOUT_DIRECT_SLOT_COUNT; idx++) {
        outVa[idx] = alignedAddr + (uintptr_t)idx * (uintptr_t)PHX_SCANOUT_DIRECT_SLOT_STRIDE;
    }
    *outLen = keepSize;
    return 0;
}

static void nvmtl_sd_free_placeholder_vas(uintptr_t slotVa[PHX_SCANOUT_DIRECT_SLOT_COUNT], size_t *vaLen) {
    if (slotVa[0] && *vaLen) {
        munmap((void *)slotVa[0], *vaLen);
    }
    for (uint32_t idx = 0; idx < PHX_SCANOUT_DIRECT_SLOT_COUNT; idx++) slotVa[idx] = 0;
    *vaLen = 0;
}

static int nvmtl_sd_iokit_open_and_bind(const struct phxn_scanout_bind_in *bindIn,
                                        struct phxn_scanout_bind_out *bindOut,
                                        io_connect_t *outConn,
                                        uint64_t *outBuild,
                                        int *outKr) {
    *outConn = IO_OBJECT_NULL;
    *outBuild = 0;
    *outKr = kIOReturnError;
    CFMutableDictionaryRef match = IOServiceMatching("PhxBringup");
    if (!match) return -1;
    io_service_t svc = IOServiceGetMatchingService(NVMTL_IO_MAIN_PORT, match);
    if (!svc) {
        *outKr = kIOReturnNotFound;
        return -1;
    }
    io_connect_t conn = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), NVMTL_PHXN_UC_TYPE, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS || conn == IO_OBJECT_NULL) {
        *outKr = (int)kr;
        return -1;
    }
    uint64_t helloIn[2] = { NVMTL_PHXN_ABI_VERSION, NVMTL_PHXN_HELLO_F_MINOR };
    uint64_t helloOut[4] = { 0, 0, 0, 0 };
    uint32_t helloOutCnt = 4;
    kr = IOConnectCallScalarMethod(conn, NVMTL_PHXN_SEL_HELLO, helloIn, 2, helloOut, &helloOutCnt);
    if (kr != KERN_SUCCESS) {
        IOServiceClose(conn);
        *outKr = (int)kr;
        return -1;
    }
    *outBuild = helloOut[1];
    size_t bindOutSz = sizeof(*bindOut);
    memset(bindOut, 0, sizeof(*bindOut));
    kr = IOConnectCallStructMethod(conn, PHXN_SEL_SCANOUT_BIND_SLOTS,
                                   bindIn, sizeof(*bindIn),
                                   bindOut, &bindOutSz);
    if (kr != KERN_SUCCESS || bindOutSz != sizeof(*bindOut)) {
        IOServiceClose(conn);
        *outKr = (int)kr;
        return -1;
    }
    *outConn = conn;
    *outKr = kIOReturnSuccess;
    return 0;
}

static void nvmtl_sd_unbind_conn(io_connect_t conn) {
    struct phxn_scanout_bind_in unbindIn;
    struct phxn_scanout_bind_out unbindOut;
    memset(&unbindIn, 0, sizeof(unbindIn));
    memset(&unbindOut, 0, sizeof(unbindOut));
    unbindIn.abi_version = PHX_SCANOUT_DIRECT_ABI_VER;
    unbindIn.flags = PHX_SD_BIND_F_UNBIND;
    if (g_nvmtl_sd_test_ops && g_nvmtl_sd_test_ops->bind_slots) {
        uint64_t build = 0;
        int kr = 0;
        (void)g_nvmtl_sd_test_ops->bind_slots(&unbindIn, &unbindOut, &build, &kr);
        return;
    }
    if (conn != IO_OBJECT_NULL) {
        size_t outSz = sizeof(unbindOut);
        (void)IOConnectCallStructMethod(conn, PHXN_SEL_SCANOUT_BIND_SLOTS,
                                        &unbindIn, sizeof(unbindIn),
                                        &unbindOut, &outSz);
    }
}

static int nvmtl_scanout_direct_ensure_init(void) {
    const int cur = atomic_load_explicit(&g_nvmtl_sd.state, memory_order_acquire);
    if (cur == NVMTL_SD_STATE_READY) return 0;
    if (cur == NVMTL_SD_STATE_DEAD) return -1;
    os_unfair_lock_lock(&g_nvmtl_sd.lock);
    const int lockedCur = atomic_load_explicit(&g_nvmtl_sd.state, memory_order_relaxed);
    if (lockedCur != NVMTL_SD_STATE_UNINIT) {
        os_unfair_lock_unlock(&g_nvmtl_sd.lock);
        return lockedCur == NVMTL_SD_STATE_READY ? 0 : -1;
    }
    atomic_fetch_add(&g_nvmtl_sd.stat_bind_attempts, 1);
    uintptr_t slotVa[PHX_SCANOUT_DIRECT_SLOT_COUNT] = { 0, 0, 0 };
    size_t vaLen = 0;
    if (nvmtl_sd_alloc_placeholder_vas(slotVa, &vaLen) != 0) {
        nvlog("ws-shadow direct: disabled (mmap 3x32MiB PROT_NONE placeholder failed, errno=%d); staying on shadow copy path", errno);
        atomic_store_explicit(&g_nvmtl_sd.state, NVMTL_SD_STATE_DEAD, memory_order_release);
        os_unfair_lock_unlock(&g_nvmtl_sd.lock);
        return -1;
    }
    struct phxn_scanout_bind_in bindIn;
    struct phxn_scanout_bind_out bindOut;
    memset(&bindIn, 0, sizeof(bindIn));
    memset(&bindOut, 0, sizeof(bindOut));
    bindIn.abi_version = PHX_SCANOUT_DIRECT_ABI_VER;
    bindIn.flags = 0u;
    for (uint32_t idx = 0; idx < PHX_SCANOUT_DIRECT_SLOT_COUNT; idx++) {
        bindIn.slot_va[idx] = (uint64_t)slotVa[idx];
    }
    bindIn.slot_size = PHX_SCANOUT_DIRECT_SLOT_STRIDE;
    bindIn.reserved = 0ull;

    io_connect_t conn = IO_OBJECT_NULL;
    uint64_t kextBuild = 0;
    int kr = 0;
    int bindRc = -1;
    if (g_nvmtl_sd_test_ops && g_nvmtl_sd_test_ops->bind_slots) {
        bindRc = g_nvmtl_sd_test_ops->bind_slots(&bindIn, &bindOut, &kextBuild, &kr);
    } else {
        bindRc = nvmtl_sd_iokit_open_and_bind(&bindIn, &bindOut, &conn, &kextBuild, &kr);
    }
    if (bindRc != 0 || bindOut.abi_version != PHX_SCANOUT_DIRECT_ABI_VER ||
        bindOut.slot_count != PHX_SCANOUT_DIRECT_SLOT_COUNT ||
        bindOut.slot_max_bytes < PHX_SCANOUT_DIRECT_SLOT_STRIDE) {
        if (conn != IO_OBJECT_NULL) {
            nvmtl_sd_unbind_conn(conn);
            IOServiceClose(conn);
        }
        nvmtl_sd_free_placeholder_vas(slotVa, &vaLen);
        nvlog("ws-shadow direct: disabled (PhxBringup build %llu SCANOUT_BIND_SLOTS unsupported/failed rc=%d kr=0x%x abi=%u slots=%u); staying on shadow copy path",
              (unsigned long long)kextBuild, bindRc, (unsigned)kr, bindOut.abi_version, bindOut.slot_count);
        atomic_store_explicit(&g_nvmtl_sd.state, NVMTL_SD_STATE_DEAD, memory_order_release);
        os_unfair_lock_unlock(&g_nvmtl_sd.lock);
        return -1;
    }
    nvk_buffer slotBuf[PHX_SCANOUT_DIRECT_SLOT_COUNT];
    memset(slotBuf, 0, sizeof(slotBuf));
    int importFailed = 0;
    for (uint32_t idx = 0; idx < PHX_SCANOUT_DIRECT_SLOT_COUNT; idx++) {
        if (nvmtl_vk_buffer_import_host((void *)slotVa[idx], (size_t)PHX_SCANOUT_DIRECT_SLOT_STRIDE, &slotBuf[idx]) != 0) {
            importFailed = 1;
            for (uint32_t j = 0; j < idx; j++) {
                nvmtl_vk_buffer_destroy(&slotBuf[j]);
            }
            break;
        }
    }
    if (importFailed) {
        nvmtl_sd_unbind_conn(conn);
        if (conn != IO_OBJECT_NULL) IOServiceClose(conn);
        nvmtl_sd_free_placeholder_vas(slotVa, &vaLen);
        nvlog("ws-shadow direct: disabled (nvmtl_vk_buffer_import_host failed on 3x32MiB slots); staying on shadow copy path");
        atomic_store_explicit(&g_nvmtl_sd.state, NVMTL_SD_STATE_DEAD, memory_order_release);
        os_unfair_lock_unlock(&g_nvmtl_sd.lock);
        return -1;
    }
    g_nvmtl_sd.conn = conn;
    g_nvmtl_sd.kext_build = kextBuild;
    for (uint32_t idx = 0; idx < PHX_SCANOUT_DIRECT_SLOT_COUNT; idx++) {
        g_nvmtl_sd.slot_va[idx] = slotVa[idx];
        g_nvmtl_sd.slot_buf[idx] = slotBuf[idx];
    }
    g_nvmtl_sd.va_len = vaLen;
    g_nvmtl_sd.active_width = bindOut.active_width;
    g_nvmtl_sd.active_height = bindOut.active_height;
    g_nvmtl_sd.active_pitch = bindOut.active_pitch;
    g_nvmtl_sd.slot_max_bytes = bindOut.slot_max_bytes ? bindOut.slot_max_bytes : PHX_SCANOUT_DIRECT_SLOT_STRIDE;
    g_nvmtl_sd.active_bytes = bindOut.active_bytes;
    for (uint32_t idx = 0u; idx < PHX_SCANOUT_DIRECT_SLOT_COUNT; idx++) {
        g_nvmtl_sd.slot_dirty[idx].full = 1u;
        g_nvmtl_sd.slot_dirty[idx].count = 0u;
    }
    g_nvmtl_sd.dirty_epoch = bindOut.epoch;
    g_nvmtl_sd.dirty_w = bindOut.active_width;
    g_nvmtl_sd.dirty_h = bindOut.active_height;
    g_nvmtl_sd.dirty_pitch = bindOut.active_pitch;
    g_nvmtl_sd.dirty_fmt = 0u;
    g_nvmtl_sd.dirty_copies = 0ull;
    g_nvmtl_sd.dirty_reclaims = 0ull;
    g_nvmtl_sd.dirty_ext_gen = 0u;
    g_nvmtl_sd.dirty_ext_gen_valid = 0u;
    g_nvmtl_sd.dirty_tracking_valid = 0u;
    g_nvmtl_sd.fused_tracking_valid = 0u;
    g_nvmtl_sd.fused_need_mask_reset = 1u;
    g_nvmtl_sd.fused_last_tex_ptr = NULL;
    g_nvmtl_sd.fused_last_gen = 0ull;
    g_nvmtl_sd_last_direct_tex = nil;
    atomic_store_explicit(&g_nvmtl_sd.state, NVMTL_SD_STATE_READY, memory_order_release);
    os_unfair_lock_unlock(&g_nvmtl_sd.lock);
    nvlog("ws-shadow direct: initialized 3x32MiB VRAM carve-out slots (PhxBringup build %llu, pipe0=%ux%u pitch=%u)",
          (unsigned long long)kextBuild, bindOut.active_width, bindOut.active_height, bindOut.active_pitch);
    return 0;
}

static void nvmtl_scanout_direct_abort_raw(uint32_t surfaceId, uint32_t slotIdx, uint64_t leaseId, uint32_t flags) {
    if (!nvmtl_scanout_direct_is_ready()) return;
    nvmtl_scanout_direct_mark_all_full();
    struct phxn_scanout_abort_in abortIn;
    memset(&abortIn, 0, sizeof(abortIn));
    abortIn.abi_version = PHX_SCANOUT_DIRECT_ABI_VER;
    abortIn.surface_id = surfaceId;
    abortIn.slot_idx = slotIdx;
    abortIn.flags = flags;
    abortIn.lease_id = leaseId;
    atomic_fetch_add(&g_nvmtl_sd.stat_abort, 1);
    if (g_nvmtl_sd_test_ops && g_nvmtl_sd_test_ops->abort) {
        int kr = 0;
        (void)g_nvmtl_sd_test_ops->abort(&abortIn, &kr);
        return;
    }
    if (g_nvmtl_sd.conn != IO_OBJECT_NULL) {
        (void)IOConnectCallStructMethod(g_nvmtl_sd.conn, PHXN_SEL_SCANOUT_ABORT,
                                        &abortIn, sizeof(abortIn), NULL, NULL);
    }
}

static inline void nvmtl_scanout_direct_invalidate_sid(uint32_t surfaceId) {
    if (!surfaceId || !nvmtl_scanout_direct_is_ready()) return;
    nvmtl_scanout_direct_abort_raw(surfaceId, PHX_SCANOUT_DIRECT_SLOT_INVALID, 0ull, PHX_SD_ABORT_F_INVALIDATE_SID);
}

static void nvmtl_scanout_direct_commit_lease(nvmtl_scanout_direct_lease *lease) {
    if (!lease || !lease->active) return;
    lease->active = 0;
    if (!nvmtl_scanout_direct_is_ready()) return;
    struct phxn_scanout_commit_in commitIn;
    struct phxn_scanout_commit_out commitOut;
    memset(&commitIn, 0, sizeof(commitIn));
    memset(&commitOut, 0, sizeof(commitOut));
    commitIn.abi_version = PHX_SCANOUT_DIRECT_ABI_VER;
    commitIn.surface_id = lease->surface_id;
    commitIn.slot_idx = lease->slot_idx;
    commitIn.flags = PHX_SD_COMMIT_F_AUTO_SEQ;
    commitIn.lease_id = lease->lease_id;
    commitIn.gfx_seq = 0ull;
    int kr = 0;
    int rc = -1;
    if (g_nvmtl_sd_test_ops && g_nvmtl_sd_test_ops->commit) {
        rc = g_nvmtl_sd_test_ops->commit(&commitIn, &commitOut, &kr);
    } else if (g_nvmtl_sd.conn != IO_OBJECT_NULL) {
        size_t outSz = sizeof(commitOut);
        kern_return_t iokr = IOConnectCallStructMethod(g_nvmtl_sd.conn, PHXN_SEL_SCANOUT_COMMIT,
                                                       &commitIn, sizeof(commitIn),
                                                       &commitOut, &outSz);
        kr = (int)iokr;
        rc = (iokr == KERN_SUCCESS && outSz == sizeof(commitOut)) ? 0 : -1;
    }
    if (rc == 0) {
        atomic_fetch_add(&g_nvmtl_sd.stat_commit_ok, 1);
    } else {
        const unsigned long long failCount = atomic_fetch_add(&g_nvmtl_sd.stat_commit_fail, 1) + 1;
        if (failCount <= 8 || !(failCount & (failCount - 1))) {
            nvlog("ws-shadow direct: SCANOUT_COMMIT failed (#%llu, sid=%u slot=%u lease=%llu kr=0x%x)",
                  failCount, lease->surface_id, lease->slot_idx, (unsigned long long)lease->lease_id, (unsigned)kr);
        }
        nvmtl_scanout_direct_abort_raw(lease->surface_id, lease->slot_idx, lease->lease_id,
                                       PHX_SD_ABORT_F_DROP_LEASE | PHX_SD_ABORT_F_INVALIDATE_SID);
    }
}

static void nvmtl_scanout_direct_abort_lease(nvmtl_scanout_direct_lease *lease) {
    if (!lease || !lease->active) return;
    lease->active = 0;
    nvmtl_scanout_direct_abort_raw(lease->surface_id, lease->slot_idx, lease->lease_id,
                                   PHX_SD_ABORT_F_DROP_LEASE | PHX_SD_ABORT_F_INVALIDATE_SID);
}

static int nvmtl_scanout_direct_try_record(__unsafe_unretained NVMTLCommandBuffer *cb,
                                           nvk_cmdbuf *c, __unsafe_unretained NVMTLTexture *r, size_t rowBytes,
                                           const nvmtl_sd_region *frameReg,
                                           nvmtl_scanout_direct_lease *outLease, uint32_t *outSyncMs,
                                           NVMTLTexture * __autoreleasing *outFusedPrevTex) {
    *outSyncMs = 0;
    if (outFusedPrevTex) *outFusedPrevTex = nil;
    if (!outLease || nvmtl_scanout_direct_ensure_init() != 0) return -1;
    const uint32_t width = r->_i.w;
    const uint32_t height = r->_i.h;
    const uint32_t bpp = r->_i.bpp ? r->_i.bpp : 4u;
    const uint64_t bytes = (uint64_t)height * (uint64_t)rowBytes;
    const uint32_t surfFmt = (uint32_t)IOSurfaceGetPixelFormat(r->_surf);
    const BOOL is10Bit = (r->_fmt == MTLPixelFormatBGR10A2Unorm ||
                          r->_fmt == MTLPixelFormatRGB10A2Unorm ||
                          surfFmt == 0x6C313072u) ? YES : NO;
    const BOOL matchBindGeom = (g_nvmtl_sd.active_width != 0u &&
                                width == g_nvmtl_sd.active_width &&
                                height == g_nvmtl_sd.active_height &&
                                rowBytes == (size_t)g_nvmtl_sd.active_pitch);
    const BOOL matchDefaultPipe0 = (width == 2880u && height == 1800u && rowBytes == 2880u * 4u);
    const uint32_t sid = (uint32_t)IOSurfaceGetID(r->_surf);
    if (!is10Bit || bpp != 4u || !bytes || bytes > g_nvmtl_sd.slot_max_bytes ||
        (!matchBindGeom && !matchDefaultPipe0)) {
        if (r->_directSysramStale) nvmtl_scanout_direct_invalidate_sid(sid);
        nvmtl_scanout_direct_mark_all_full();
        atomic_fetch_add(&g_nvmtl_sd.stat_fallback, 1);
        return -1;
    }
    if (nvmtl_scanout_direct_is_copy_forward_cb(cb, r)) {
        const unsigned long long skipCount = atomic_fetch_add(&g_nvmtl_sd.stat_skip_copyfwd, 1) + 1;
        if (skipCount <= 4 || !(skipCount & (skipCount - 1)) || (skipCount & 0xFFF) == 0) {
            nvlog_census("ws-shadow direct copy-fwd: skipped intermediate copy-forward CB #%llu (sid=%u %ux%u)",
                         skipCount, sid, width, height);
        }
        return 1;
    }
    struct phxn_scanout_acquire_in acqIn;
    struct phxn_scanout_acquire_out acqOut;
    memset(&acqIn, 0, sizeof(acqIn));
    memset(&acqOut, 0, sizeof(acqOut));
    (void)nvmtl_hot_flags_refresh(0);
    const int p3kExtGenOn = (nvmtl_hf_p3k_on() && nvmtl_p3k_ext_gen_enabled()) ? 1 : 0;
    acqIn.abi_version = PHX_SCANOUT_DIRECT_ABI_VER;
    acqIn.surface_id = sid;
    acqIn.width = width;
    acqIn.height = height;
    acqIn.pitch = (uint32_t)rowBytes;
    acqIn.flags = PHX_SD_ACQ_F_10BIT | PHX_SD_ACQ_F_FULL_FRAME | (p3kExtGenOn ? PHX_SD_ACQ_F_RETURN_EXT_GEN : 0u);
    acqIn.bytes = bytes;
    int kr = 0;
    int acqRc = -1;
    if (g_nvmtl_sd_test_ops && g_nvmtl_sd_test_ops->acquire) {
        acqRc = g_nvmtl_sd_test_ops->acquire(&acqIn, &acqOut, &kr);
    } else if (g_nvmtl_sd.conn != IO_OBJECT_NULL) {
        size_t outSz = sizeof(acqOut);
        kern_return_t iokr = IOConnectCallStructMethod(g_nvmtl_sd.conn, PHXN_SEL_SCANOUT_ACQUIRE,
                                                       &acqIn, sizeof(acqIn),
                                                       &acqOut, &outSz);
        kr = (int)iokr;
        acqRc = (iokr == KERN_SUCCESS && outSz == sizeof(acqOut)) ? 0 : -1;
    }
    if (acqRc != 0 || acqOut.status != PHX_SD_ACQ_OK ||
        acqOut.slot_idx >= PHX_SCANOUT_DIRECT_SLOT_COUNT || acqOut.lease_id == 0ull) {
        if (acqRc == 0 && acqOut.status == PHX_SD_ACQ_DISABLED) {
            atomic_store_explicit(&g_nvmtl_sd.sysctl_cached, 0, memory_order_release);
            atomic_store_explicit(&g_nvmtl_sd.sysctl_checked_ns, clock_gettime_nsec_np(CLOCK_UPTIME_RAW), memory_order_relaxed);
            if (atomic_exchange(&g_nvmtl_sd.logged_mode, 0) != 0) {
                nvlog("ws-shadow direct: disabled via ACQUIRE status (hot-switched to 0)");
            }
        }
        nvmtl_scanout_direct_mark_all_full();
        atomic_fetch_add(&g_nvmtl_sd.stat_fallback, 1);
        return -1;
    }
    const uint32_t slotIdx = acqOut.slot_idx;
    uint32_t inlineExtGen = 0u;
    const int hasInlineExtGen = p3kExtGenOn ? phx_sd_unpack_ext_gen(acqOut.reserved, &inlineExtGen) : 0;
    uint64_t curCopies = 0ull, curReclaims = 0ull;
    int extRc = 0;
    if (hasInlineExtGen) {
        atomic_fetch_add(&g_nvmtl_sd.stat_p3k_extgen_hits, 1);
    } else {
        extRc = nvmtl_sd_read_ext_counters(&curCopies, &curReclaims);
    }
    const uint64_t flagNowNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    const int dirtyEnabled = nvmtl_scanout_direct_dirty_rect_enabled_at(flagNowNs);

    nvmtl_sd_region effFrameReg;
    memset(&effFrameReg, 0, sizeof(effFrameReg));
    if (!frameReg || frameReg->full || frameReg->count == 0u) {
        effFrameReg.full = 1u;
    } else {
        effFrameReg = *frameReg;
    }

    nvmtl_sd_region copyRegion;
    memset(&copyRegion, 0, sizeof(copyRegion));
    NVMTLTexture *prevTex = nil;
    uint64_t lastDirectGen = 0ull;
    NVMTLTexture *refTex = nil;
    uint64_t refGen = 0ull;
    uint8_t prevSameSlots = 0u;
    int doMaskReset = 1;
    const int hasTestCopyHook = (g_nvmtl_sd_copy_rects_hook != NULL ||
                                 (g_nvmtl_sd_test_ops && g_nvmtl_sd_test_ops->copy_slot != NULL)) ? 1 : 0;
    const int fusedEnabled = nvmtl_scanout_direct_fused_enabled_at(flagNowNs);
    const int sameSurfEnabled = nvmtl_scanout_direct_p3_samesurf_enabled_at(flagNowNs);
    const int dccOn = nvmtl_vk_wsshadow_dcc_on();
    const BOOL fusedGeomFmtOk = (width == 2880u && height == 1800u && rowBytes == 11520u &&
                                 r->_fmt == MTLPixelFormatBGR10A2Unorm && r->_i.fmt == 58u) ? YES : NO;
    os_unfair_lock_lock(&g_nvmtl_sd.lock);
    const int extCountersChanged = hasInlineExtGen
        ? (!g_nvmtl_sd.dirty_ext_gen_valid || inlineExtGen != g_nvmtl_sd.dirty_ext_gen)
        : (g_nvmtl_sd.dirty_ext_gen_valid || extRc != 0 ||
           curCopies != g_nvmtl_sd.dirty_copies || curReclaims != g_nvmtl_sd.dirty_reclaims);
    const int extCountersOk = hasInlineExtGen || (extRc == 0);
    const int extStateChanged = (!g_nvmtl_sd.fused_tracking_valid ||
                                 acqOut.epoch != g_nvmtl_sd.dirty_epoch ||
                                 width != g_nvmtl_sd.dirty_w ||
                                 height != g_nvmtl_sd.dirty_h ||
                                 (uint32_t)rowBytes != g_nvmtl_sd.dirty_pitch ||
                                 surfFmt != g_nvmtl_sd.dirty_fmt ||
                                 extCountersChanged);
    const int needReset = (!dirtyEnabled ||
                           !g_nvmtl_sd.dirty_tracking_valid ||
                           acqOut.epoch != g_nvmtl_sd.dirty_epoch ||
                           width != g_nvmtl_sd.dirty_w ||
                           height != g_nvmtl_sd.dirty_h ||
                           (uint32_t)rowBytes != g_nvmtl_sd.dirty_pitch ||
                           surfFmt != g_nvmtl_sd.dirty_fmt ||
                           extCountersChanged);
    if (extStateChanged) {
        g_nvmtl_sd.fused_need_mask_reset = 1u;
        g_nvmtl_sd.fused_same_surf_slots = 0u;
        g_nvmtl_sd_ref_tex = nil;
        g_nvmtl_sd.fused_ref_tex_ptr = NULL;
        g_nvmtl_sd.fused_ref_gen = 0ull;
    }
    if (needReset) {
        if (g_nvmtl_sd.dirty_tracking_valid || !dirtyEnabled || extRc != 0) {
            if (!extStateChanged && !dirtyEnabled) {
                for (uint32_t idx = 0u; idx < PHX_SCANOUT_DIRECT_SLOT_COUNT; idx++) {
                    g_nvmtl_sd.slot_dirty[idx].full = 1u;
                    g_nvmtl_sd.slot_dirty[idx].count = 0u;
                }
                atomic_fetch_add(&g_nvmtl_sd.stat_dirty_full_resets, 1);
            } else {
                nvmtl_sd_mark_all_full_locked();
            }
        } else {
            for (uint32_t idx = 0u; idx < PHX_SCANOUT_DIRECT_SLOT_COUNT; idx++) {
                g_nvmtl_sd.slot_dirty[idx].full = 1u;
                g_nvmtl_sd.slot_dirty[idx].count = 0u;
            }
        }
        g_nvmtl_sd.dirty_epoch = acqOut.epoch;
        g_nvmtl_sd.dirty_w = width;
        g_nvmtl_sd.dirty_h = height;
        g_nvmtl_sd.dirty_pitch = (uint32_t)rowBytes;
        g_nvmtl_sd.dirty_fmt = surfFmt;
        if (extCountersOk) {
            if (hasInlineExtGen) {
                g_nvmtl_sd.dirty_ext_gen = inlineExtGen;
                g_nvmtl_sd.dirty_ext_gen_valid = 1u;
            } else {
                g_nvmtl_sd.dirty_copies = curCopies;
                g_nvmtl_sd.dirty_reclaims = curReclaims;
                g_nvmtl_sd.dirty_ext_gen_valid = 0u;
            }
            g_nvmtl_sd.dirty_tracking_valid = dirtyEnabled ? 1u : 0u;
            g_nvmtl_sd.fused_tracking_valid = 1u;
        } else {
            g_nvmtl_sd.dirty_ext_gen_valid = 0u;
            g_nvmtl_sd.dirty_tracking_valid = 0u;
            g_nvmtl_sd.fused_tracking_valid = 0u;
        }
    } else if (extStateChanged) {
        g_nvmtl_sd.dirty_epoch = acqOut.epoch;
        g_nvmtl_sd.dirty_w = width;
        g_nvmtl_sd.dirty_h = height;
        g_nvmtl_sd.dirty_pitch = (uint32_t)rowBytes;
        g_nvmtl_sd.dirty_fmt = surfFmt;
        if (extCountersOk) {
            if (hasInlineExtGen) {
                g_nvmtl_sd.dirty_ext_gen = inlineExtGen;
                g_nvmtl_sd.dirty_ext_gen_valid = 1u;
            } else {
                g_nvmtl_sd.dirty_copies = curCopies;
                g_nvmtl_sd.dirty_reclaims = curReclaims;
                g_nvmtl_sd.dirty_ext_gen_valid = 0u;
            }
            g_nvmtl_sd.fused_tracking_valid = 1u;
        } else {
            g_nvmtl_sd.dirty_ext_gen_valid = 0u;
            g_nvmtl_sd.fused_tracking_valid = 0u;
        }
    }
    if (!dirtyEnabled) {
        copyRegion.full = 1u;
        copyRegion.count = 0u;
        for (uint32_t idx = 0u; idx < PHX_SCANOUT_DIRECT_SLOT_COUNT; idx++) {
            g_nvmtl_sd.slot_dirty[idx].full = 1u;
            g_nvmtl_sd.slot_dirty[idx].count = 0u;
        }
    } else {
        copyRegion = g_nvmtl_sd.slot_dirty[slotIdx];
        nvmtl_sd_region_union(&copyRegion, &effFrameReg, width, height);
        g_nvmtl_sd.slot_dirty[slotIdx].full = 0u;
        g_nvmtl_sd.slot_dirty[slotIdx].count = 0u;
        for (uint32_t other = 0u; other < PHX_SCANOUT_DIRECT_SLOT_COUNT; other++) {
            if (other == slotIdx) continue;
            nvmtl_sd_region_union(&g_nvmtl_sd.slot_dirty[other], &effFrameReg, width, height);
        }
    }
    prevTex = g_nvmtl_sd_last_direct_tex;
    lastDirectGen = g_nvmtl_sd.fused_last_gen;
    refTex = g_nvmtl_sd_ref_tex;
    refGen = g_nvmtl_sd.fused_ref_gen;
    prevSameSlots = g_nvmtl_sd.fused_same_surf_slots;
    doMaskReset = g_nvmtl_sd.fused_need_mask_reset ? 1 : 0;
    os_unfair_lock_unlock(&g_nvmtl_sd.lock);

    uint32_t copyRects[NVMTL_SD_DIRTY_MAX_RECTS][4];
    uint32_t copyRectCount = 0u;
    if (copyRegion.full || copyRegion.count == 0u) {
        copyRects[0][0] = 0u;
        copyRects[0][1] = 0u;
        copyRects[0][2] = width;
        copyRects[0][3] = height;
        copyRectCount = 1u;
    } else {
        copyRectCount = copyRegion.count;
        for (uint32_t i = 0u; i < copyRectCount; i++) {
            copyRects[i][0] = copyRegion.r[i].x0;
            copyRects[i][1] = copyRegion.r[i].y0;
            copyRects[i][2] = copyRegion.r[i].x1;
            copyRects[i][3] = copyRegion.r[i].y1;
        }
    }

    enum {
        FUSED_FB_NONE = 0,
        FUSED_FB_NO_PREV,
        FUSED_FB_SAME_SURF,
        FUSED_FB_PREV_DIRTY,
        FUSED_FB_DISABLED,
        FUSED_FB_NODCC,
        FUSED_FB_OTHER
    };
    int fusedFbReason = FUSED_FB_NONE;
    int usedFused = 0;
    int sameSurfReuse = 0;
    int copyRc = 0;
    NVMTLTexture *diffRefTex = prevTex;
    uint64_t diffRefGen = lastDirectGen;
    uint32_t checkMask = 1u << slotIdx;
    uint32_t dirtyOr = 0u;
    if (hasTestCopyHook) {
        fusedFbReason = FUSED_FB_OTHER;
    } else if (!fusedEnabled) {
        fusedFbReason = FUSED_FB_DISABLED;
    } else if (!dccOn) {
        fusedFbReason = FUSED_FB_NODCC;
    } else if (!fusedGeomFmtOk) {
        fusedFbReason = FUSED_FB_OTHER;
    } else if (prevTex == nil) {
        fusedFbReason = FUSED_FB_NO_PREV;
    } else if (prevTex == r) {
        if (sameSurfEnabled && !doMaskReset && refTex != nil && refTex != r &&
            atomic_load_explicit(&refTex->_wsWriteGen, memory_order_acquire) == refGen) {
            diffRefTex = refTex;
            diffRefGen = refGen;
            dirtyOr = (uint32_t)(prevSameSlots & 7u);
            checkMask = (dirtyOr & (1u << slotIdx)) ? 7u : (1u << slotIdx);
            sameSurfReuse = 1;
        } else {
            fusedFbReason = (sameSurfEnabled && !doMaskReset && refTex != nil && refTex != r)
                ? FUSED_FB_PREV_DIRTY : FUSED_FB_SAME_SURF;
        }
    }
    if (fusedFbReason == FUSED_FB_NONE &&
        atomic_load_explicit(&diffRefTex->_wsWriteGen, memory_order_acquire) != diffRefGen) {
        fusedFbReason = FUSED_FB_PREV_DIRTY;
    } else if (fusedFbReason == FUSED_FB_NONE &&
               (!diffRefTex->_wsShadow || !diffRefTex->_i.img || !diffRefTex->_i.view ||
                diffRefTex->_i.w != width || diffRefTex->_i.h != height ||
                diffRefTex->_fmt != r->_fmt || diffRefTex->_i.fmt != r->_i.fmt)) {
        fusedFbReason = FUSED_FB_OTHER;
    } else if (fusedFbReason == FUSED_FB_NONE) {
        copyRc = nvmtl_vk_cmd_fused_diff_detile_ex(c, &r->_i, &diffRefTex->_i,
                                                   &g_nvmtl_sd.slot_buf[slotIdx], 0, rowBytes,
                                                   slotIdx, doMaskReset, checkMask, dirtyOr);
        if (copyRc == 0) {
            usedFused = 1;
            if (outFusedPrevTex) *outFusedPrevTex = diffRefTex;
        } else {
            fusedFbReason = FUSED_FB_OTHER;
            copyRc = 0;
        }
    }

    if (!usedFused) {
        if (g_nvmtl_sd_copy_rects_hook) {
            copyRc = g_nvmtl_sd_copy_rects_hook(c, &r->_i, &g_nvmtl_sd.slot_buf[slotIdx], 0, rowBytes,
                                                (const uint32_t (*)[4])copyRects, copyRectCount);
        } else if (g_nvmtl_sd_test_ops && g_nvmtl_sd_test_ops->copy_slot) {
            for (uint32_t i = 0u; i < copyRectCount; i++) {
                copyRc = g_nvmtl_sd_test_ops->copy_slot(c, &r->_i, &g_nvmtl_sd.slot_buf[slotIdx], 0, rowBytes,
                                                        copyRects[i][0], copyRects[i][1],
                                                        copyRects[i][2] - copyRects[i][0],
                                                        copyRects[i][3] - copyRects[i][1]);
                if (copyRc != 0) break;
            }
        } else {
            const uint32_t fullRect[1][4] = { { 0u, 0u, width, height } };
            copyRc = nvmtl_vk_cmd_copy_image_rects_to_buffer(c, &r->_i, &g_nvmtl_sd.slot_buf[slotIdx], 0, rowBytes,
                                                             fullRect, 1u);
        }
    }
    if (copyRc != 0) {
        nvmtl_scanout_direct_abort_raw(sid, slotIdx, acqOut.lease_id,
                                       PHX_SD_ABORT_F_DROP_LEASE | PHX_SD_ABORT_F_INVALIDATE_SID);
        atomic_fetch_add(&g_nvmtl_sd.stat_fallback, 1);
        return -1;
    }
    const uint64_t curWriteGen = atomic_load_explicit(&r->_wsWriteGen, memory_order_acquire);
    os_unfair_lock_lock(&g_nvmtl_sd.lock);
    if (usedFused) {
        g_nvmtl_sd.fused_need_mask_reset = 0u;
        if (sameSurfReuse) {
            g_nvmtl_sd.fused_same_surf_slots = (uint8_t)((prevSameSlots | (1u << slotIdx)) & 7u);
        } else {
            g_nvmtl_sd_ref_tex = prevTex;
            g_nvmtl_sd.fused_ref_tex_ptr = (__bridge void *)prevTex;
            g_nvmtl_sd.fused_ref_gen = lastDirectGen;
            g_nvmtl_sd.fused_same_surf_slots = (uint8_t)(1u << slotIdx);
        }
        for (uint32_t idx = 0u; idx < PHX_SCANOUT_DIRECT_SLOT_COUNT; idx++) {
            g_nvmtl_sd.slot_dirty[idx].full = 1u;
            g_nvmtl_sd.slot_dirty[idx].count = 0u;
        }
    } else {
        g_nvmtl_sd.fused_need_mask_reset = 1u;
        g_nvmtl_sd.fused_same_surf_slots = 0u;
        g_nvmtl_sd_ref_tex = nil;
        g_nvmtl_sd.fused_ref_tex_ptr = NULL;
        g_nvmtl_sd.fused_ref_gen = 0ull;
    }
    g_nvmtl_sd_last_direct_tex = r;
    g_nvmtl_sd.fused_last_tex_ptr = (__bridge void *)r;
    g_nvmtl_sd.fused_last_gen = curWriteGen;
    os_unfair_lock_unlock(&g_nvmtl_sd.lock);

    if (fusedEnabled) atomic_fetch_add(&g_nvmtl_sd.stat_fused_enabled_sum, 1);
    if (usedFused) {
        atomic_fetch_add(&g_nvmtl_sd.stat_fused_frames, 1);
        if (sameSurfReuse) atomic_fetch_add(&g_nvmtl_sd.stat_fused_same_surf_hits, 1);
        if (doMaskReset) atomic_fetch_add(&g_nvmtl_sd.stat_fused_mask_resets, 1);
        if (atomic_exchange(&g_nvmtl_sd.fused_logged_mode, 1) != 1) {
            nvlog("ws-shadow direct fused: ON (single-pass %s 16x8 3-slot bitmask + 2-deep samesurf, %ux%u BGR10A2)",
                  nvmtl_vk_fused_diff_variant_name(), width, height);
        }
    } else {
        switch (fusedFbReason) {
            case FUSED_FB_NO_PREV:    atomic_fetch_add(&g_nvmtl_sd.stat_fused_fb_no_prev, 1); break;
            case FUSED_FB_SAME_SURF:  atomic_fetch_add(&g_nvmtl_sd.stat_fused_fb_same_surf, 1); break;
            case FUSED_FB_PREV_DIRTY: atomic_fetch_add(&g_nvmtl_sd.stat_fused_fb_prev_dirty, 1); break;
            case FUSED_FB_DISABLED:   atomic_fetch_add(&g_nvmtl_sd.stat_fused_fb_disabled, 1); break;
            case FUSED_FB_NODCC:      atomic_fetch_add(&g_nvmtl_sd.stat_fused_fb_nodcc, 1); break;
            default:                  atomic_fetch_add(&g_nvmtl_sd.stat_fused_fb_other, 1); break;
        }
    }
    outLease->surface_id = sid;
    outLease->slot_idx = slotIdx;
    outLease->lease_id = acqOut.lease_id;
    outLease->epoch = acqOut.epoch;
    outLease->active = 1u;
    *outSyncMs = acqOut.sysram_sync_ms;
    const unsigned long long okCount = atomic_fetch_add(&g_nvmtl_sd.stat_ok, 1) + 1;
    const uint64_t screenPx = (uint64_t)width * (uint64_t)height;
    const uint64_t copiedPx = nvmtl_sd_region_area(&copyRegion, width, height);
    const uint64_t framePx = nvmtl_sd_region_area(&effFrameReg, width, height);
    const uint64_t dFrames = atomic_fetch_add(&g_nvmtl_sd.stat_dirty_frames, 1) + 1;
    if (copyRegion.full) atomic_fetch_add(&g_nvmtl_sd.stat_dirty_full_frames, 1);
    else atomic_fetch_add(&g_nvmtl_sd.stat_dirty_partial_frames, 1);
    atomic_fetch_add(&g_nvmtl_sd.stat_dirty_total_rects, (uint64_t)copyRectCount);
    atomic_fetch_add(&g_nvmtl_sd.stat_dirty_copy_px_sum, copiedPx);
    atomic_fetch_add(&g_nvmtl_sd.stat_dirty_frame_px_sum, framePx);
    atomic_fetch_add(&g_nvmtl_sd.stat_dirty_screen_px_sum, screenPx);
    atomic_fetch_add(&g_nvmtl_sd.stat_dirty_copy_bins[nvmtl_sd_area_bin(copiedPx, screenPx)], 1);
    atomic_fetch_add(&g_nvmtl_sd.stat_dirty_frame_bins[nvmtl_sd_area_bin(framePx, screenPx)], 1);
    if (dFrames == 1ull || (dFrames & 0xFFull) == 0ull) {
        nvmtl_sd_write_dirty_stats_file(dFrames);
        nvmtl_sd_write_fused_stats_file(dFrames);
    }
    if (!(okCount & (okCount - 1)) || (okCount & 0xFFF) == 0) {
        const uint64_t totScr = atomic_load(&g_nvmtl_sd.stat_dirty_screen_px_sum);
        const double avgCopyPct = totScr ? (100.0 * (double)atomic_load(&g_nvmtl_sd.stat_dirty_copy_px_sum) / (double)totScr) : 100.0;
        const double avgFramePct = totScr ? (100.0 * (double)atomic_load(&g_nvmtl_sd.stat_dirty_frame_px_sum) / (double)totScr) : 100.0;
        const double avgRects = dFrames ? ((double)atomic_load(&g_nvmtl_sd.stat_dirty_total_rects) / (double)dFrames) : 0.0;
        nvlog("ws-shadow direct dirty: frames=%llu on=%d avg_copy=%.1f%% avg_frame=%.1f%% rects=%.2f bins=[<=5:%llu <=15:%llu <=35:%llu <=70:%llu >70:%llu] resets=%llu",
              (unsigned long long)dFrames, dirtyEnabled, avgCopyPct, avgFramePct, avgRects,
              (unsigned long long)atomic_load(&g_nvmtl_sd.stat_dirty_copy_bins[0]),
              (unsigned long long)atomic_load(&g_nvmtl_sd.stat_dirty_copy_bins[1]),
              (unsigned long long)atomic_load(&g_nvmtl_sd.stat_dirty_copy_bins[2]),
              (unsigned long long)atomic_load(&g_nvmtl_sd.stat_dirty_copy_bins[3]),
              (unsigned long long)atomic_load(&g_nvmtl_sd.stat_dirty_copy_bins[4]),
              (unsigned long long)atomic_load(&g_nvmtl_sd.stat_dirty_full_resets));
    }
    if (!(okCount & (okCount - 1)) || (okCount & 0xFFF) == 0) {
        nvlog_census("ws-shadow direct census: %llu direct frames, %llu commits, %llu aborts, %llu fallbacks, %llu stale-flushes, %llu sync-duals, %llu copyfwd-skips",
                     okCount,
                     (unsigned long long)atomic_load(&g_nvmtl_sd.stat_commit_ok),
                     (unsigned long long)atomic_load(&g_nvmtl_sd.stat_abort),
                     (unsigned long long)atomic_load(&g_nvmtl_sd.stat_fallback),
                     (unsigned long long)atomic_load(&g_nvmtl_sd.stat_stale_flush),
                     (unsigned long long)atomic_load(&g_nvmtl_sd.stat_sync_dual),
                     (unsigned long long)atomic_load(&g_nvmtl_sd.stat_skip_copyfwd));
    }
    return 0;
}

__attribute__((visibility("default")))
void nvmtl_scanout_direct_set_test_ops(const nvmtl_scanout_direct_test_ops *ops) {
    if (!nvmtl_sd_test_mode()) return;
    os_unfair_lock_lock(&g_nvmtl_sd.lock);
    g_nvmtl_sd_test_ops = ops;
    os_unfair_lock_unlock(&g_nvmtl_sd.lock);
}

__attribute__((visibility("default")))
void nvmtl_scanout_direct_reset_for_test(void) {
    if (!nvmtl_sd_test_mode()) return;
    os_unfair_lock_lock(&g_nvmtl_sd.lock);
    if (atomic_load(&g_nvmtl_sd.state) == NVMTL_SD_STATE_READY) {
        for (uint32_t idx = 0; idx < PHX_SCANOUT_DIRECT_SLOT_COUNT; idx++) {
            if (g_nvmtl_sd.slot_buf[idx].buf) {
                nvmtl_vk_buffer_destroy(&g_nvmtl_sd.slot_buf[idx]);
            }
        }
        nvmtl_sd_unbind_conn(g_nvmtl_sd.conn);
        if (g_nvmtl_sd.conn != IO_OBJECT_NULL) {
            IOServiceClose(g_nvmtl_sd.conn);
            g_nvmtl_sd.conn = IO_OBJECT_NULL;
        }
        nvmtl_sd_free_placeholder_vas(g_nvmtl_sd.slot_va, &g_nvmtl_sd.va_len);
    }
    atomic_store(&g_nvmtl_sd.state, NVMTL_SD_STATE_UNINIT);
    atomic_store(&g_nvmtl_sd.sysctl_cached, -1);
    atomic_store(&g_nvmtl_sd.sysctl_checked_ns, 0);
    atomic_store(&g_nvmtl_sd.logged_mode, -1);
    g_nvmtl_sd.active_width = 0;
    g_nvmtl_sd.active_height = 0;
    g_nvmtl_sd.active_pitch = 0;
    g_nvmtl_sd.slot_max_bytes = 0;
    g_nvmtl_sd.active_bytes = 0;
    atomic_store(&g_nvmtl_sd.stat_ok, 0);
    atomic_store(&g_nvmtl_sd.stat_commit_ok, 0);
    atomic_store(&g_nvmtl_sd.stat_commit_fail, 0);
    atomic_store(&g_nvmtl_sd.stat_abort, 0);
    atomic_store(&g_nvmtl_sd.stat_fallback, 0);
    atomic_store(&g_nvmtl_sd.stat_stale_flush, 0);
    atomic_store(&g_nvmtl_sd.stat_sync_dual, 0);
    atomic_store(&g_nvmtl_sd.stat_bind_attempts, 0);
    atomic_store(&g_nvmtl_sd.stat_skip_copyfwd, 0);
    atomic_store(&g_nvmtl_sd.skip_override, -1);
    atomic_store(&g_nvmtl_sd.dirty_override, -1);
    atomic_store(&g_nvmtl_sd.dirty_file_off_cached, -1);
    atomic_store(&g_nvmtl_sd.dirty_file_checked_ns, 0);
    atomic_store(&g_nvmtl_sd.dirty_logged_mode, -1);
    for (uint32_t idx = 0u; idx < PHX_SCANOUT_DIRECT_SLOT_COUNT; idx++) {
        g_nvmtl_sd.slot_dirty[idx].full = 1u;
        g_nvmtl_sd.slot_dirty[idx].count = 0u;
    }
    g_nvmtl_sd.dirty_epoch = 0ull;
    g_nvmtl_sd.dirty_w = 0u;
    g_nvmtl_sd.dirty_h = 0u;
    g_nvmtl_sd.dirty_pitch = 0u;
    g_nvmtl_sd.dirty_fmt = 0u;
    g_nvmtl_sd.dirty_copies = 0ull;
    g_nvmtl_sd.dirty_reclaims = 0ull;
    g_nvmtl_sd.dirty_tracking_valid = 0u;
    g_nvmtl_sd.fused_tracking_valid = 0u;
    g_nvmtl_sd.fused_need_mask_reset = 1u;
    g_nvmtl_sd.fused_last_tex_ptr = NULL;
    g_nvmtl_sd.fused_last_gen = 0ull;
    g_nvmtl_sd_last_direct_tex = nil;
    g_nvmtl_sd.fused_ref_tex_ptr = NULL;
    g_nvmtl_sd.fused_ref_gen = 0ull;
    g_nvmtl_sd.fused_same_surf_slots = 0u;
    g_nvmtl_sd_ref_tex = nil;
    strlcpy(g_nvmtl_sd_fused_flag_path, NVMTL_SD_FUSED_FILE_FLAG, sizeof(g_nvmtl_sd_fused_flag_path));
    atomic_store(&g_nvmtl_sd.fused_override, -1);
    atomic_store(&g_nvmtl_sd.fused_file_off_cached, -1);
    atomic_store(&g_nvmtl_sd.fused_file_checked_ns, 0);
    atomic_store(&g_nvmtl_sd.fused_logged_mode, -1);
    atomic_store(&g_nvmtl_sd.samesurf_file_off_cached, -1);
    atomic_store(&g_nvmtl_sd.flags_checked_ns, 0);
    atomic_store(&g_nvmtl_sd.stat_fused_same_surf_hits, 0);
    atomic_store(&g_nvmtl_sd.stat_fused_frames, 0);
    atomic_store(&g_nvmtl_sd.stat_fused_fb_no_prev, 0);
    atomic_store(&g_nvmtl_sd.stat_fused_fb_same_surf, 0);
    atomic_store(&g_nvmtl_sd.stat_fused_fb_prev_dirty, 0);
    atomic_store(&g_nvmtl_sd.stat_fused_fb_disabled, 0);
    atomic_store(&g_nvmtl_sd.stat_fused_fb_nodcc, 0);
    atomic_store(&g_nvmtl_sd.stat_fused_fb_other, 0);
    atomic_store(&g_nvmtl_sd.stat_fused_mask_resets, 0);
    atomic_store(&g_nvmtl_sd.stat_fused_enabled_sum, 0);
    memset(&g_nvmtl_sd.mib_copies, 0, sizeof(g_nvmtl_sd.mib_copies));
    memset(&g_nvmtl_sd.mib_reclaims, 0, sizeof(g_nvmtl_sd.mib_reclaims));
    atomic_store(&g_nvmtl_sd.stat_dirty_frames, 0);
    atomic_store(&g_nvmtl_sd.stat_dirty_partial_frames, 0);
    atomic_store(&g_nvmtl_sd.stat_dirty_full_frames, 0);
    atomic_store(&g_nvmtl_sd.stat_dirty_full_resets, 0);
    atomic_store(&g_nvmtl_sd.stat_dirty_total_rects, 0);
    atomic_store(&g_nvmtl_sd.stat_dirty_copy_px_sum, 0);
    atomic_store(&g_nvmtl_sd.stat_dirty_frame_px_sum, 0);
    atomic_store(&g_nvmtl_sd.stat_dirty_screen_px_sum, 0);
    for (uint32_t b = 0u; b < NVMTL_SD_DIRTY_BIN_COUNT; b++) {
        atomic_store(&g_nvmtl_sd.stat_dirty_copy_bins[b], 0);
        atomic_store(&g_nvmtl_sd.stat_dirty_frame_bins[b], 0);
    }
    g_nvmtl_sd_copy_rects_hook = NULL;
    g_nvmtl_sd_test_copies_fn = NULL;
    g_nvmtl_sd_test_reclaims_fn = NULL;
    os_unfair_lock_unlock(&g_nvmtl_sd.lock);
}

__attribute__((visibility("default")))
uint64_t nvmtl_scanout_direct_get_skip_count(void) {
    return atomic_load(&g_nvmtl_sd.stat_skip_copyfwd);
}

__attribute__((visibility("default")))
void nvmtl_scanout_direct_set_skip_override_for_test(int val) {
    if (!nvmtl_sd_test_mode()) return;
    atomic_store_explicit(&g_nvmtl_sd.skip_override, val < 0 ? -1 : (val ? 1 : 0), memory_order_release);
}

__attribute__((visibility("default")))
void nvmtl_scanout_direct_set_dirty_override_for_test(int val) {
    if (!nvmtl_sd_test_mode()) return;
    atomic_store_explicit(&g_nvmtl_sd.dirty_override, val < 0 ? -1 : (val ? 1 : 0), memory_order_release);
}

__attribute__((visibility("default")))
void nvmtl_scanout_direct_set_ext_counters_for_test(nvmtl_sd_ext_counter_fn queryCopies,
                                                  nvmtl_sd_ext_counter_fn queryReclaims) {
    if (!nvmtl_sd_test_mode()) return;
    os_unfair_lock_lock(&g_nvmtl_sd.lock);
    g_nvmtl_sd_test_copies_fn = queryCopies;
    g_nvmtl_sd_test_reclaims_fn = queryReclaims;
    os_unfair_lock_unlock(&g_nvmtl_sd.lock);
}

__attribute__((visibility("default")))
void nvmtl_scanout_direct_set_copy_rects_hook_for_test(nvmtl_sd_copy_rects_fn hookFn) {
    if (!nvmtl_sd_test_mode()) return;
    os_unfair_lock_lock(&g_nvmtl_sd.lock);
    g_nvmtl_sd_copy_rects_hook = hookFn;
    os_unfair_lock_unlock(&g_nvmtl_sd.lock);
}

__attribute__((visibility("default")))
void nvmtl_scanout_direct_get_dirty_stats(nvmtl_scanout_direct_dirty_stats *outStats) {
    if (!outStats) return;
    memset(outStats, 0, sizeof(*outStats));
    outStats->frames = atomic_load(&g_nvmtl_sd.stat_dirty_frames);
    outStats->partial_frames = atomic_load(&g_nvmtl_sd.stat_dirty_partial_frames);
    outStats->full_frames = atomic_load(&g_nvmtl_sd.stat_dirty_full_frames);
    outStats->full_resets = atomic_load(&g_nvmtl_sd.stat_dirty_full_resets);
    outStats->total_rects = atomic_load(&g_nvmtl_sd.stat_dirty_total_rects);
    outStats->copy_px_sum = atomic_load(&g_nvmtl_sd.stat_dirty_copy_px_sum);
    outStats->frame_px_sum = atomic_load(&g_nvmtl_sd.stat_dirty_frame_px_sum);
    outStats->screen_px_sum = atomic_load(&g_nvmtl_sd.stat_dirty_screen_px_sum);
    for (uint32_t b = 0u; b < NVMTL_SD_DIRTY_BIN_COUNT; b++) {
        outStats->copy_bins[b] = atomic_load(&g_nvmtl_sd.stat_dirty_copy_bins[b]);
        outStats->frame_bins[b] = atomic_load(&g_nvmtl_sd.stat_dirty_frame_bins[b]);
    }
    outStats->dirty_enabled = (uint8_t)(nvmtl_scanout_direct_dirty_rect_enabled() ? 1u : 0u);
    os_unfair_lock_lock(&g_nvmtl_sd.lock);
    for (uint32_t s = 0u; s < PHX_SCANOUT_DIRECT_SLOT_COUNT; s++) {
        outStats->slot_full[s] = g_nvmtl_sd.slot_dirty[s].full;
        outStats->slot_rect_count[s] = g_nvmtl_sd.slot_dirty[s].count;
    }
    os_unfair_lock_unlock(&g_nvmtl_sd.lock);
}

__attribute__((visibility("default")))
void nvmtl_scanout_direct_get_stats(nvmtl_scanout_direct_stats *outStats) {
    if (!outStats) return;
    outStats->state = atomic_load(&g_nvmtl_sd.state);
    outStats->direct_ok = atomic_load(&g_nvmtl_sd.stat_ok);
    outStats->direct_commit_ok = atomic_load(&g_nvmtl_sd.stat_commit_ok);
    outStats->direct_commit_fail = atomic_load(&g_nvmtl_sd.stat_commit_fail);
    outStats->direct_abort = atomic_load(&g_nvmtl_sd.stat_abort);
    outStats->direct_fallback = atomic_load(&g_nvmtl_sd.stat_fallback);
    outStats->direct_stale_flush = atomic_load(&g_nvmtl_sd.stat_stale_flush);
    outStats->direct_sync_dual = atomic_load(&g_nvmtl_sd.stat_sync_dual);
    outStats->direct_bind_attempts = atomic_load(&g_nvmtl_sd.stat_bind_attempts);
}

__attribute__((visibility("default")))
void nvmtl_scanout_direct_set_fused_override_for_test(int val) {
    if (!nvmtl_sd_test_mode()) return;
    atomic_store_explicit(&g_nvmtl_sd.fused_override, val < 0 ? -1 : (val ? 1 : 0), memory_order_release);
}

__attribute__((visibility("default")))
void nvmtl_scanout_direct_set_fused_flag_path_for_test(const char *path) {
    if (!nvmtl_sd_test_mode()) return;
    os_unfair_lock_lock(&g_nvmtl_sd.lock);
    if (path && path[0]) strlcpy(g_nvmtl_sd_fused_flag_path, path, sizeof(g_nvmtl_sd_fused_flag_path));
    else strlcpy(g_nvmtl_sd_fused_flag_path, NVMTL_SD_FUSED_FILE_FLAG, sizeof(g_nvmtl_sd_fused_flag_path));
    os_unfair_lock_unlock(&g_nvmtl_sd.lock);
    atomic_store_explicit(&g_nvmtl_sd.fused_file_off_cached, -1, memory_order_release);
    atomic_store_explicit(&g_nvmtl_sd.fused_file_checked_ns, 0, memory_order_relaxed);
}

__attribute__((visibility("default")))
void nvmtl_scanout_direct_invalidate_fused_file_cache_for_test(void) {
    if (!nvmtl_sd_test_mode()) return;
    atomic_store_explicit(&g_nvmtl_sd.fused_file_off_cached, -1, memory_order_release);
    atomic_store_explicit(&g_nvmtl_sd.fused_file_checked_ns, 0, memory_order_relaxed);
}

__attribute__((visibility("default")))
void nvmtl_scanout_direct_get_fused_stats(nvmtl_scanout_direct_fused_stats *outStats) {
    if (!outStats) return;
    memset(outStats, 0, sizeof(*outStats));
    outStats->fused_frames = atomic_load(&g_nvmtl_sd.stat_fused_frames);
    outStats->fb_no_prev = atomic_load(&g_nvmtl_sd.stat_fused_fb_no_prev);
    outStats->fb_same_surf = atomic_load(&g_nvmtl_sd.stat_fused_fb_same_surf);
    outStats->fb_prev_dirty = atomic_load(&g_nvmtl_sd.stat_fused_fb_prev_dirty);
    outStats->fb_disabled = atomic_load(&g_nvmtl_sd.stat_fused_fb_disabled);
    outStats->fb_nodcc = atomic_load(&g_nvmtl_sd.stat_fused_fb_nodcc);
    outStats->fb_other = atomic_load(&g_nvmtl_sd.stat_fused_fb_other);
    outStats->fallback_copy2 = outStats->fb_no_prev + outStats->fb_same_surf + outStats->fb_prev_dirty +
                               outStats->fb_disabled + outStats->fb_nodcc + outStats->fb_other;
    outStats->mask_resets = atomic_load(&g_nvmtl_sd.stat_fused_mask_resets);
    outStats->enabled_frames = atomic_load(&g_nvmtl_sd.stat_fused_enabled_sum);
    outStats->fused_enabled = (uint8_t)(nvmtl_scanout_direct_fused_enabled() ? 1u : 0u);
    os_unfair_lock_lock(&g_nvmtl_sd.lock);
    outStats->need_mask_reset = g_nvmtl_sd.fused_need_mask_reset;
    os_unfair_lock_unlock(&g_nvmtl_sd.lock);
    const char *vname = nvmtl_vk_fused_diff_variant_name();
    strlcpy(outStats->shader_variant, vname ? vname : "none", sizeof(outStats->shader_variant));
}

#endif /* NVMTL_SCANOUT_DIRECT_H */
