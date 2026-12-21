/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

#include "nvmtl_schedule_policy.h"

@interface NVMTLQueueReservation : NSObject { @public __weak NVMTLCommandBuffer *buffer; } @end
@implementation NVMTLQueueReservation @end
@interface NVMTLSubmissionPart : NSObject {
@public
    nvk_cmdbuf commands;
    NSSet *resources, *surfaces, *copiedSurfaces;
    NSArray *scratch;
    id waitEvent, signalEvent;
    uint64_t value;
    unsigned encoders;
    NSArray *signals;
    nvmtl_inflight *inflight;
    int aheadFailed;
    BOOL waitFolded;
    BOOL aheadEmpty;
    BOOL claimed;
    NSArray<NVMTLBuffer *> *copyInputs;
    BOOL copyInputsPrepared, hasHostCopies;
    // G-SUB v2 (2026-11-08, true 120 Hz): the worker submits a part, marks it, then waits, so later command buffers
    // can go ahead while it waits; read-only host-copy parts may go ahead while no in-flight part writes a host copy.
    BOOL hasHostWrites;      // a written resource of this part is a host-pointer copy (sync_out after completion)
    BOOL workerSubmitted;    // set under the class lock once the worker's vkQueueSubmit returned
    BOOL hostWriteCounted;   // this part holds one count in gsub_hostwrites
    BOOL aheadSubmitting;
    nvmtl_scanout_direct_lease directLeases[NVMTL_DIRECT_PART_MAX];
    uint32_t directLeaseCount;
    nvmtl_surf_dep_set surfDeps;
}
@end
static inline void nvmtl_part_attach_direct_lease(NVMTLSubmissionPart *part, const nvmtl_scanout_direct_lease *lease) {
    if (!part || !lease || !lease->active) return;
    if (part->directLeaseCount < NVMTL_DIRECT_PART_MAX) {
        part->directLeases[part->directLeaseCount++] = *lease;
    } else {
        nvmtl_scanout_direct_lease dropLease = *lease;
        nvmtl_scanout_direct_abort_lease(&dropLease);
    }
}
static inline void nvmtl_part_commit_direct_leases(NVMTLSubmissionPart *part) {
    if (!part || !part->directLeaseCount) return;
    const uint32_t count = part->directLeaseCount;
    part->directLeaseCount = 0;
    for (uint32_t idx = 0; idx < count; idx++) {
        nvmtl_scanout_direct_commit_lease(&part->directLeases[idx]);
    }
}
static inline void nvmtl_part_abort_direct_leases(NVMTLSubmissionPart *part) {
    if (!part || !part->directLeaseCount) return;
    const uint32_t count = part->directLeaseCount;
    part->directLeaseCount = 0;
    for (uint32_t idx = 0; idx < count; idx++) {
        nvmtl_scanout_direct_abort_lease(&part->directLeases[idx]);
    }
}
static inline void nvmtl_part_p3k_stage_lease(NVMTLSubmissionPart *part, nvmtl_p3k_commit_tls *tlsSlot) {
    memset(tlsSlot, 0, sizeof(*tlsSlot));
    if (!part || !part->directLeaseCount) return;
    const nvmtl_scanout_direct_lease *lease0 = &part->directLeases[0];
    if (!lease0->active) return;
    if (g_nvmtl_sd.kext_build < 89ull) return;
    if (!nvmtl_vk_p3k_piggyback_ready()) return;
    nvmtl_vk_p3k_stage_commit_tls(tlsSlot, lease0->surface_id, lease0->slot_idx, lease0->lease_id);
}
static inline void nvmtl_part_p3k_finish_submit(NVMTLSubmissionPart *part, nvmtl_p3k_commit_tls *tlsSlot, int submitRc) {
    const int wasStaged = (tlsSlot && tlsSlot->surface_id != 0u && tlsSlot->lease_id != 0ull) ? 1 : 0;
    nvmtl_vk_p3k_unstage_commit_tls(tlsSlot);
    if (submitRc == 0) {
        if (wasStaged && tlsSlot->committed == 1u && part && part->directLeaseCount > 0u &&
            part->directLeases[0].active &&
            part->directLeases[0].surface_id == tlsSlot->surface_id &&
            part->directLeases[0].slot_idx == tlsSlot->slot_idx &&
            part->directLeases[0].lease_id == tlsSlot->lease_id) {
            part->directLeases[0].active = 0;
            atomic_fetch_add(&g_nvmtl_sd.stat_commit_ok, 1);
            atomic_fetch_add(&g_nvmtl_sd.stat_p3k_piggyback_ok, 1);
        } else if (wasStaged) {
            atomic_fetch_add(&g_nvmtl_sd.stat_p3k_piggyback_fallback, 1);
        }
        nvmtl_part_commit_direct_leases(part);
    } else {
        nvmtl_part_abort_direct_leases(part);
    }
}
static pthread_mutex_t gNVMTLCommandBufferLock;
static _Thread_local uint32_t gNVMTLCBLockDepth;
static pthread_mutex_t gNVMTLAheadStateLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gNVMTLAheadStateCond = PTHREAD_COND_INITIALIZER;
static os_unfair_lock gNVMTLQueueCallbackLock = OS_UNFAIR_LOCK_INIT;
#define NVMTL_INLINE_SCHED_MAX 8u
typedef struct {
    void *cmdBuf;
    void *queueObj;
    void *handlers;
    void *customTarget;
    void *cbGroup;
    void *schedGroup;
    void *inlineGroup;
} nvmtl_inline_sched_item;
typedef struct {
    nvmtl_inline_sched_item items[NVMTL_INLINE_SCHED_MAX];
    uint32_t count;
} nvmtl_inline_sched_batch;
static _Thread_local nvmtl_inline_sched_batch *gNVMTLInlineSchedCollect;
static _Thread_local uint32_t gNVMTLInlineSchedDepth;
static _Thread_local void *gNVMTLActiveSchedCB;
static _Thread_local void *gNVMTLActiveSchedQueue;
static BOOL nvmtl_inline_sched_on(void) {
    static int enabled;
    static dispatch_once_t schedOnce;
    dispatch_once(&schedOnce, ^{
        const char *envVal = getenv("NVMTL_NO_INLINE_SCHED");
        enabled = !(envVal && *envVal && *envVal != '0');
    });
    return enabled != 0;
}
static BOOL nvmtl_p3_inline_on(void) {
    static int envOn = -1;
    if (envOn < 0) {
        const char *e1 = getenv("NVMTL_NO_P3_INLINE");
        const char *e2 = getenv("NVMTL_NO_INLINE_CUSTOM_SCHED");
        const int off = ((e1 && *e1 && *e1 != '0') || (e2 && *e2 && *e2 != '0')) ? 1 : 0;
        envOn = off ? 0 : 1;
    }
    if (!envOn) return NO;
    static _Atomic int fileOff = -1;
    static _Atomic int fileDenied = 0;
    static _Atomic uint64_t checkedNs = 0;
    if (atomic_load_explicit(&fileDenied, memory_order_relaxed)) return YES;
    const uint64_t nowNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    int off = atomic_load_explicit(&fileOff, memory_order_acquire);
    const uint64_t lastNs = atomic_load_explicit(&checkedNs, memory_order_relaxed);
    if (off < 0 || nowNs - lastNs >= 250000000ull) {
        errno = 0;
        if (access("/Users/Shared/gpu/nvmtl-no-p3-inline", F_OK) == 0) {
            off = 1;
        } else {
            if (errno == EPERM || errno == EACCES) {
                atomic_store_explicit(&fileDenied, 1, memory_order_relaxed);
            }
            off = 0;
        }
        atomic_store_explicit(&fileOff, off, memory_order_release);
        atomic_store_explicit(&checkedNs, nowNs, memory_order_relaxed);
    }
    return off == 0;
}
static BOOL nvmtl_queue_has_earlier_unscheduled(__unsafe_unretained NVMTLCommandBuffer *cmdBuf) {
    NVMTLCommandQueue * __unsafe_unretained queueObj = cmdBuf ? cmdBuf->_queue : nil;
    if (!queueObj) return NO;
    NSMutableArray *reservations = queueObj->_reservations;
    for (NVMTLQueueReservation *resItem in reservations) {
        NVMTLCommandBuffer *otherCb = resItem->buffer;
        if (!otherCb) continue;
        if (otherCb == cmdBuf) return NO;
        if (!__atomic_load_n(&otherCb->_wasScheduled, __ATOMIC_ACQUIRE)) return YES;
    }
    return NO;
}
static void nvmtl_drain_inline_sched(nvmtl_inline_sched_batch *batch) {
    if (!batch || !batch->count) return;
    gNVMTLInlineSchedDepth++;
    for (uint32_t itemIdx = 0u; itemIdx < batch->count; itemIdx++) {
        nvmtl_inline_sched_item *item = &batch->items[itemIdx];
        NVMTLCommandBuffer *cmdBuf = (__bridge_transfer NVMTLCommandBuffer *)item->cmdBuf;
        NVMTLCommandQueue *queueObj = (__bridge_transfer NVMTLCommandQueue *)item->queueObj;
        NSArray *handlers = (__bridge_transfer NSArray *)item->handlers;
        dispatch_queue_t customTarget = (__bridge_transfer dispatch_queue_t)item->customTarget;
        dispatch_group_t cbGroup = (__bridge_transfer dispatch_group_t)item->cbGroup;
        dispatch_group_t schedGroup = (__bridge_transfer dispatch_group_t)item->schedGroup;
        dispatch_group_t inlineGroup = (__bridge_transfer dispatch_group_t)item->inlineGroup;
        if (customTarget) {
            dispatch_sync(customTarget, ^{
                void *prevActiveCB = gNVMTLActiveSchedCB;
                void *prevActiveQueue = gNVMTLActiveSchedQueue;
                gNVMTLActiveSchedCB = (__bridge void *)cmdBuf;
                gNVMTLActiveSchedQueue = (__bridge void *)queueObj;
                for (MTLCommandBufferHandler handler in handlers) {
                    handler(cmdBuf);
                }
                gNVMTLActiveSchedCB = prevActiveCB;
                gNVMTLActiveSchedQueue = prevActiveQueue;
            });
        } else {
            void *prevActiveCB = gNVMTLActiveSchedCB;
            void *prevActiveQueue = gNVMTLActiveSchedQueue;
            gNVMTLActiveSchedCB = (__bridge void *)cmdBuf;
            gNVMTLActiveSchedQueue = (__bridge void *)queueObj;
            for (MTLCommandBufferHandler handler in handlers) {
                handler(cmdBuf);
            }
            gNVMTLActiveSchedCB = prevActiveCB;
            gNVMTLActiveSchedQueue = prevActiveQueue;
        }
        os_unfair_lock_lock(&gNVMTLQueueCallbackLock);
        if (queueObj->_scheduledInlineCount > 0u) queueObj->_scheduledInlineCount--;
        os_unfair_lock_unlock(&gNVMTLQueueCallbackLock);
        __atomic_store_n(&cmdBuf->_scheduledNoHandlers, 1, __ATOMIC_RELEASE);
        if (inlineGroup) dispatch_group_leave(inlineGroup);
        if (schedGroup) dispatch_group_leave(schedGroup);
        if (cbGroup) dispatch_group_leave(cbGroup);
    }
    gNVMTLInlineSchedDepth--;
    batch->count = 0u;
}
static inline pthread_mutex_t *nvmtl_cb_lock_ptr(void) {
    static dispatch_once_t lockOnce;
    dispatch_once(&lockOnce, ^{
        pthread_mutexattr_t lockAttr;
        pthread_mutexattr_init(&lockAttr);
        pthread_mutexattr_settype(&lockAttr, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&gNVMTLCommandBufferLock, &lockAttr);
        pthread_mutexattr_destroy(&lockAttr);
    });
    return &gNVMTLCommandBufferLock;
}
static inline void nvmtl_cb_lock(void) {
    pthread_mutex_lock(nvmtl_cb_lock_ptr());
    gNVMTLCBLockDepth++;
}
static inline void nvmtl_cb_unlock(void) {
    gNVMTLCBLockDepth--;
    pthread_mutex_unlock(nvmtl_cb_lock_ptr());
}
static _Atomic uint32_t gNVMTLAheadWaiters;
static inline void nvmtl_ahead_state_broadcast(void) {
    if (!nvmtl_hf_should_broadcast_waiters(nvmtl_hf_pump_on(),
            atomic_load_explicit(&gNVMTLAheadWaiters, memory_order_acquire))) return;
    pthread_mutex_lock(&gNVMTLAheadStateLock);
    pthread_cond_broadcast(&gNVMTLAheadStateCond);
    pthread_mutex_unlock(&gNVMTLAheadStateLock);
}
#include "nvmtl_hdrtrace.h"
static _Atomic unsigned gsub_inflight;
static _Atomic unsigned long long gsub_ahead, gsub_peak;
// Parts submitted (worker or ahead) and not yet completed whose host-pointer copies the GPU writes. While nonzero, no
// part that copies host memory in goes ahead: its sync_in would overwrite what those parts write. A missed decrement
// only keeps that hold on (the behaviour before v2).
static _Atomic long gsub_hostwrites;
static _Atomic unsigned long long gsub2_worker, gsub2_skipclaimed, gsub2_holdclaimed, gsub2_holdhost, gsub2_hostlift,
    gsub2_wsdefer_wait, gsub2_wsdefer_miss;
// touch /tmp/strix-gsub-legacy to go back to the earlier serial worker at once (checked every 250 ms)
static BOOL nvmtl_gsub_v2_on(void) {
    static _Atomic uint64_t next; static _Atomic int on = 1;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (now >= atomic_load(&next)) {
        atomic_store(&next, now + 250000000ull);
        const int v = access("/tmp/strix-gsub-legacy", F_OK) != 0;
        if (v != atomic_exchange(&on, v)) nvlog("commit: G-SUB v2 %s (/tmp/strix-gsub-legacy %s)", v ? "ON" : "OFF", v ? "absent" : "present");
    }
    return atomic_load(&on);
}
// WindowServer's commitAndWaitUntilSubmitted outcomes, rewritten to /tmp/strix-ws-defer.txt every 2 s (nvlog thins
// repeated lines, so its counts cannot be read off the log).
static void nvmtl_ws_defer_stats(NVMTLCommandBuffer *cb, BOOL eligible, BOOL deferred, BOOL full, uint64_t waitNs) {
    static os_unfair_lock lk = OS_UNFAIR_LOCK_INIT;
    static uint64_t n, nDefer, nFull, nSched, why[5], notAll, nShadow, waitFull, waitDefer, waitMaxFull, next;
    static uint32_t fmt, w, h;
    os_unfair_lock_lock(&lk);
    n++;
    if (deferred) { nDefer++; waitDefer += waitNs; if (cb->_wsShadowOnly) nShadow++; }
    else if (full) { nFull++; waitFull += waitNs; if (waitNs > waitMaxFull) waitMaxFull = waitNs; }
    else nSched++;
    if (!deferred) {
        if (eligible) notAll++;                    // safe, but the parts were not all in the ring in time
        else why[cb->_wsDeferWhy < 5 ? cb->_wsDeferWhy : 0]++;   // 0: kernel waits off / other
        if (cb->_wsDeferWhy == 1 && !fmt) { fmt = cb->_wsDeferWhyFmt; w = cb->_wsDeferWhyW; h = cb->_wsDeferWhyH; }
    }
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    BOOL dump = now >= next;
    if (dump) next = now + 2000000000ull;
    char b[800];
    if (dump) snprintf(b, sizeof b,
        "pid %d uptime_ns %llu\ncalls %llu deferred %llu full_wait %llu scheduled_only %llu\n"
        "not_eligible: other %llu vram_iosurface %llu written_host_copy %llu sched_after_publish %llu strict_or_syncout_shadow %llu\n"
        "deferred_with_written_shadow %llu\n"
        "eligible_but_not_all_submitted %llu\nfull_wait avg_us %llu max_us %llu | deferred wait avg_us %llu\n"
        "first vram iosurface: fmt '%c%c%c%c' %ux%u\n"
        "gsub2: worker %llu ahead_past_worker %llu held_claimed %llu held_host %llu host_lift %llu ws_wait_ok %llu ws_wait_miss %llu hostwrites %ld\n",
        getpid(), (unsigned long long)now, n, nDefer, nFull, nSched, why[0], why[1], why[2], why[3], why[4], nShadow, notAll,
        nFull ? waitFull / nFull / 1000 : 0, waitMaxFull / 1000, nDefer ? waitDefer / nDefer / 1000 : 0,
        (fmt >> 24) & 0xff ?: '?', (fmt >> 16) & 0xff ?: '?', (fmt >> 8) & 0xff ?: '?', fmt & 0xff ?: '?', w, h,
        (unsigned long long)atomic_load(&gsub2_worker), (unsigned long long)atomic_load(&gsub2_skipclaimed),
        (unsigned long long)atomic_load(&gsub2_holdclaimed), (unsigned long long)atomic_load(&gsub2_holdhost),
        (unsigned long long)atomic_load(&gsub2_hostlift), (unsigned long long)atomic_load(&gsub2_wsdefer_wait),
        (unsigned long long)atomic_load(&gsub2_wsdefer_miss), (long)atomic_load(&gsub_hostwrites));
    os_unfair_lock_unlock(&lk);
    if (!dump) return;
    nvmtl_stats_write_async("/tmp/strix-ws-defer.txt", b, strlen(b));
}
static BOOL nvmtl_ws_strict_on(void) {
    static _Atomic uint64_t next; static _Atomic int on = 0;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (now >= atomic_load(&next)) { atomic_store(&next, now + 250000000ull); atomic_store(&on, access("/tmp/strix-ws-strict", F_OK) == 0); }
    return atomic_load(&on);
}
static void nvmtl_gsub2_count_hostwrites(NVMTLSubmissionPart *part);
static void nvmtl_gsub2_release_hostwrites(NVMTLSubmissionPart *part);
static void nvmtl_gsub2_census(void) {
    const unsigned long long k = atomic_fetch_add(&gsub2_worker, 1) + 1;
    if (k & (k - 1)) return;
    nvlog("commit: G-SUB v2 worker-submitted %llu | ahead past a worker part %llu | held: claimed %llu host-copy %llu | "
          "host-copy reads lifted %llu | WS defer after waiting %llu, missed %llu | host writes in flight %ld",
          k, (unsigned long long)atomic_load(&gsub2_skipclaimed), (unsigned long long)atomic_load(&gsub2_holdclaimed),
          (unsigned long long)atomic_load(&gsub2_holdhost), (unsigned long long)atomic_load(&gsub2_hostlift),
          (unsigned long long)atomic_load(&gsub2_wsdefer_wait), (unsigned long long)atomic_load(&gsub2_wsdefer_miss),
          (long)atomic_load(&gsub_hostwrites));
}
static NSMutableArray *nvmtl_quarantined_parts;
static int nvmtl_gsub_finish(NVMTLSubmissionPart *part) {
    nvmtl_inflight *const f = part->inflight;
    part->inflight = NULL;
    const int r = nvmtl_vk_submit_finish(f);
    atomic_fetch_sub(&gsub_inflight, 1);
    if (r == 0) nvmtl_vk_inflight_free(f);
    return r;
}
@interface NVMTLPendingSurfaceWrite : NSObject {
@public __weak NVMTLCommandBuffer *buffer; __weak NVMTLTexture *texture; __weak id queue; uint32_t seed;
}
@end
@implementation NVMTLPendingSurfaceWrite @end
// Queue keys and command-buffer references are weak. An abandoned recording is
// never registered; completion removes committed entries without retaining VRAM.
static NSMutableDictionary *nvmtl_surface_writers;
static _Atomic int nvmtl_surface_writers_live;
static _Atomic uint64_t g_pending_writer_bloom;
static NSObject *nvmtl_surface_writers_lock(void) {
    static NSObject *l;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ l = [NSObject new]; });
    return l;
}
// surface id and plane in one tagged NSNumber: no allocation on the per-bind path (it was a formatted string)
static id nvmtl_surface_writer_key(__unsafe_unretained NVMTLTexture *texObj) {
    return @(((unsigned long long)IOSurfaceGetID(texObj->_surf) << 8) | ((unsigned long long)texObj->_plane & 0xff));
}
static BOOL nvmtl_surface_pending_write(__unsafe_unretained NVMTLCommandBuffer *cb, __unsafe_unretained NVMTLTexture *texObj) {
    if (!cb || !texObj || !texObj->_surf) return NO;
    if (atomic_load_explicit(&nvmtl_surface_writers_live, memory_order_acquire) == 0) return NO;
    uint32_t sid = texObj->_surfId;
    if (__builtin_expect(sid == 0u, 0)) {
        sid = (uint32_t)IOSurfaceGetID(texObj->_surf);
        texObj->_surfId = sid;
    }
    if (nvmtl_vk_p1_hotpath_on() && !nvmtl_p1_bloom_might_contain(&g_pending_writer_bloom, sid, (uint32_t)texObj->_plane)) {
        return NO;
    }
    const uint32_t curSeed = IOSurfaceGetSeed(texObj->_surf);
    id key = @(((unsigned long long)sid << 8) | ((unsigned long long)texObj->_plane & 0xff));
    @synchronized (nvmtl_surface_writers_lock()) {
        NSMutableArray *list = nvmtl_surface_writers[key];
        for (NVMTLPendingSurfaceWrite *write in list) {
            NVMTLCommandBuffer *writer = write ? write->buffer : nil;
            NVMTLTexture *backing = write ? write->texture : nil;
            const BOOL sameBacking = backing && (backing == texObj || (backing->_vramOn && texObj->_vramOn));
            if (writer && writer != cb && sameBacking && write->seed == curSeed) return YES;
        }
        return NO;
    }
}
static void nvmtl_surface_register_writes(NVMTLCommandBuffer *cb) {
    NSMutableArray *regKeys = nil;
    NSMutableArray *regEntries = nil;
    for (NVMTLSubmissionPart *part in cb->_parts) {
        if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
        for (NVMTLTexture *t in part->surfaces) {
            if (!t->_surf || t->_hostOn) continue;
            NVMTLPendingSurfaceWrite *write = [NVMTLPendingSurfaceWrite new];
            write->buffer = cb; write->texture = t; write->queue = cb->_queue; write->seed = IOSurfaceGetSeed(t->_surf);
            if (!regKeys) { regKeys = [NSMutableArray new]; regEntries = [NSMutableArray new]; }
            [regKeys addObject:nvmtl_surface_writer_key(t)];
            [regEntries addObject:write];
        }
    }
    if (!regKeys.count) return;
    @synchronized (nvmtl_surface_writers_lock()) {
        if (!nvmtl_surface_writers) nvmtl_surface_writers = [NSMutableDictionary new];
        id q = cb->_queue;
        for (NSUInteger i = 0; i < regKeys.count; i++) {
            id key = regKeys[i];
            NVMTLPendingSurfaceWrite *write = regEntries[i];
            NSMutableArray *list = nvmtl_surface_writers[key];
            if (!list) {
                list = [NSMutableArray arrayWithObject:write];
                nvmtl_surface_writers[key] = list;
            } else {
                BOOL replaced = NO;
                for (NSUInteger j = list.count; j > 0; j--) {
                    NVMTLPendingSurfaceWrite *cur = list[j - 1];
                    if (!cur->buffer || cur->queue == q) {
                        if (!replaced && cur->queue == q) { list[j - 1] = write; replaced = YES; }
                        else [list removeObjectAtIndex:j - 1];
                    }
                }
                if (!replaced) [list addObject:write];
            }
        }
        cb->_swKeys = [regKeys copy];
        uint64_t bloomAdd = 0ull;
        for (NSNumber *kn in regKeys) {
            const unsigned long long kv = [kn unsignedLongLongValue];
            bloomAdd |= nvmtl_p1_surf_bloom_bit((uint32_t)(kv >> 8), (uint32_t)(kv & 0xffull));
        }
        if (bloomAdd) atomic_fetch_or_explicit(&g_pending_writer_bloom, bloomAdd, memory_order_release);
        atomic_store_explicit(&nvmtl_surface_writers_live, (int)nvmtl_surface_writers.count, memory_order_release);
    }
}
// WindowServer frame completion, with NVAccel's nvSurfGpuEscape: each surface a WindowServer command buffer renders is
// marked pending when it commits and ready when the GPU has finished it, and the swap waits for that in the kernel, off
// WindowServer's thread (NVIDIA completes flips on the display's flip event, never in the compositor). The marks go
// through NVK's surface escape because WindowServer's sandbox denies sysctl writes. A mark the kernel does not take (an
// older NVAccel, debug.nvaccel_surface_gpu_on=0) keeps WindowServer's own wait; that answer is re-read every second.
static _Atomic int nvmtl_ws_marks_on = -1;
static _Atomic uint64_t nvmtl_ws_marks_checked;
static _Atomic int nvmtl_ws_amd_on = -1;
static _Atomic uint64_t nvmtl_ws_amd_checked;
static BOOL nvmtl_ws_amd_kernel_waits(void) {
    static int ws = -1;
    if (ws < 0) ws = getprogname() && !strcmp(getprogname(), "WindowServer") && !getenv("NVMTL_WS_WAIT_COMPLETION") && nvmtl_vk_vendor() == 0x1002;
    if (!ws) return NO;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (atomic_load(&nvmtl_ws_amd_on) < 0 || now - atomic_load(&nvmtl_ws_amd_checked) > 1000000000ull) {
        int sg = 0, gc = 0; size_t s1 = sizeof sg, s2 = sizeof gc;
        const int on = (sysctlbyname("debug.nvaccel_surface_gpu", &sg, &s1, NULL, 0) == 0 && sg != 0 &&
                        sysctlbyname("debug.nvaccel_iop_gpucopy", &gc, &s2, NULL, 0) == 0 && gc != 0) ? 1 : 0;
        if (on != atomic_exchange(&nvmtl_ws_amd_on, on))
            nvlog("WindowServer AMD frame completion: %s", on ? "deferred to PhxBringup SDMA scanout (no composite wait here)" : "waiting for each composite here");
        atomic_store(&nvmtl_ws_amd_checked, now);
    }
    return atomic_load(&nvmtl_ws_amd_on) == 1;
}
static BOOL nvmtl_ws_kernel_waits(void) {
    static int ws = -1;
    if (ws < 0) ws = getprogname() && !strcmp(getprogname(), "WindowServer") && !getenv("NVMTL_WS_WAIT_COMPLETION");
    if (!ws) return NO;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (atomic_load(&nvmtl_ws_marks_on) < 0 || now - atomic_load(&nvmtl_ws_marks_checked) > 1000000000ull) {
        const int on = nvmtl_vk_surface_gpu_mark(0, 0) == 0;   // surface 0: a probe the kernel answers and ignores
        if (on != atomic_exchange(&nvmtl_ws_marks_on, on))
            nvlog("WindowServer frame completion: %s", on ? "the swap waits in NVAccel (no composite wait here)" : "waiting for each composite here");
        atomic_store(&nvmtl_ws_marks_checked, now);
    }
    return atomic_load(&nvmtl_ws_marks_on) == 1;
}
static const void *const nvmtl_ws_marks_key = &nvmtl_ws_marks_key;
static void nvmtl_ws_mark(uint32_t sid, BOOL pending) { (void)nvmtl_vk_surface_gpu_mark(sid, pending); }
// Marking WindowServer's surfaces newest in VRAM at commit is only safe when NVAccel's page-off waits for a pending
// surface (NVAccelSurfaceWait). Without that wait a CPU lock or a copied present pages the surface off while the GPU
// is still drawing it: blank window panes, a torn band, a Dock without its icons. Such an accelerator (a package that
// pairs this plugin with an older one) keeps the ordering it was built for: the surface is marked newest after the GPU
// has finished, and the pending marks are released when the whole command buffer has. Read once per process.
static BOOL nvmtl_ws_surface_wait(void) {
    static int on = -1;
    if (on < 0) {
        on = nvmtl_vk_accel_surface_wait() ? 1 : 0;
        nvlog("WindowServer surfaces: %s", on ? "marked newest in VRAM at commit (NVAccel's page-off waits for the GPU)"
                                              : "marked newest after the GPU finishes (NVAccel's page-off does not wait)");
    }
    return on == 1;
}
// What one WindowServer command buffer holds: the surfaces it marked pending in the kernel, and the textures whose shared
// VRAM its commit marked newest. early is fixed at commit (nvmtl_ws_surface_wait): the marks are released part by part.
@interface NVMTLSurfaceHolds : NSObject { @public NSMutableSet *ids; NSSet *dirtied; BOOL early; } @end
@implementation NVMTLSurfaceHolds @end
// A texture whose part has landed while its surface is still held, published by the holder that releases it last.
// dirtied: the commit marked its VRAM newest, so publication is bookkeeping only (nvmtlSurfaceOutDirtied:).
@interface NVMTLDeferredPublication : NSObject { @public NVMTLTexture *texture; BOOL dirtied, copiedOut; __weak NVMTLCommandBuffer *owner; } @end
@implementation NVMTLDeferredPublication @end
// The kernel keeps one pending bit per surface, with no owner. WindowServer commits overlapping command buffers that
// write the same surface, so the holders are counted here and the kernel mark is released only when the last of them has
// finished with it; an older command buffer finishing first would otherwise release a surface the newer one still writes.
// With the early ordering nothing is published while its surface is still held. A dirtied texture's bookkeeping would
// call the surface current with another write in flight; a full publication (a private copy, or a texture whose commit
// mark was refused) locks the surface, and that lock's page-off would wait for a mark only this completion thread can
// release. Those textures wait in nvmtl_ws_deferred for the holder that releases the surface last.
// The lock is its own, never the command-buffer class lock, and nothing that can wait for the accelerator runs under it:
// a page-off waiting for a mark holds the accelerator lock, and the release it waits for must always get through.
static NSCountedSet *nvmtl_ws_pending_holds;
static NSMutableDictionary<NSNumber *, NSMutableArray<NVMTLDeferredPublication *> *> *nvmtl_ws_deferred;
static NSObject *nvmtl_ws_lock(void) {
    static NSObject *lock; static dispatch_once_t once;
    dispatch_once(&once, ^{ lock = [NSObject new]; });
    return lock;
}
static void nvmtl_ws_defer(NVMTLCommandBuffer *owner, NVMTLTexture *t, BOOL dirtied, BOOL copiedOut, uint32_t sid) {
    @synchronized (nvmtl_ws_lock()) {
        if (!nvmtl_ws_deferred) nvmtl_ws_deferred = [NSMutableDictionary new];
        NSMutableArray *waiting = nvmtl_ws_deferred[@(sid)];
        if (!waiting) nvmtl_ws_deferred[@(sid)] = waiting = [NSMutableArray new];
        // a texture written again keeps only its latest place in the order: published at its earlier place, a private
        // copy written between the two would be copied out after it and leave the older pixels current
        for (NSUInteger i = 0; i < waiting.count; i++) if (((NVMTLDeferredPublication *)waiting[i])->texture == t) { [waiting removeObjectAtIndex:i]; break; }
        NVMTLDeferredPublication *d = [NVMTLDeferredPublication new];
        d->texture = t; d->dirtied = dirtied; d->copiedOut = copiedOut; d->owner = owner;
        [waiting addObject:d];
    }
}
// One holder lets go of a surface. The last one releases the kernel mark and moves the textures waiting for it to settled.
static void nvmtl_ws_release(NVMTLSurfaceHolds *holds, uint32_t sid, NSMutableArray *settled) {
    NSNumber *n = @(sid);
    @synchronized (nvmtl_ws_lock()) {
        if (![holds->ids containsObject:n]) return;
        [holds->ids removeObject:n];
        [nvmtl_ws_pending_holds removeObject:n];
        if ([nvmtl_ws_pending_holds countForObject:n]) return;
        nvmtl_ws_mark(sid, NO);
        NSArray *waiting = nvmtl_ws_deferred[n];
        if (waiting) { [settled addObjectsFromArray:waiting]; [nvmtl_ws_deferred removeObjectForKey:n]; }
    }
}
// Publishes what was waiting, after the marks are released. Returns NO when one of cb's own textures could not be
// published (its command buffer fails, as before); another command buffer's has already completed, so that is logged.
static BOOL nvmtl_ws_publish_settled(NSArray *settled, NVMTLCommandBuffer *cb) {
    BOOL ok = YES;
    for (NVMTLDeferredPublication *d in settled) {
        if (d->copiedOut ? [d->texture nvmtlSurfaceOutImported] : (d->dirtied ? [d->texture nvmtlSurfaceOutDirtied:YES] : [d->texture nvmtlSurfaceOut])) continue;
        if (cb && d->owner == cb) ok = NO;
        else nvlog("WindowServer surface %u: publication after its last write refused", (unsigned)IOSurfaceGetID(d->texture->_surf));
    }
    return ok;
}
// Commit, OUTSIDE the command-buffer class lock and before the pending-write records are stamped: the surfaces this
// command buffer writes are marked pending in the kernel before commit returns, so WindowServer's swap that follows finds
// the marks; with the early ordering their shared VRAM is first marked newest.
// A normal IOSurfaceLock waits for GPU work still in flight on the surface (only kIOSurfaceLockAvoidSync skips that),
// and WindowServer relies on it: a window capture locks the surface it is still drawing (SkyLight's
// do_finish_and_clear_capture_state). The VRAM copy was marked newest only after the GPU finished, so a lock that came
// first found the system copy current and read zeros (black screenshots, blank Dock thumbnails, black lock screen).
// Marked here, the lock pages the surface off, and the page-off waits for the pending mark to clear.
// The VRAM mark takes the accelerator lock, which a page-off waiting for a pending surface holds until the completion
// thread releases that surface. So it runs outside the class lock (the completion thread takes that one between command
// buffers), and before this command buffer's own pending marks: with those in first, a page-off of a surface this
// command buffer writes would wait for it, and it cannot complete while its commit waits here. Either way only the
// kernel's 100 ms bound would end the wait, and the page-off would then copy unfinished pixels.
// The VRAM mark moves the IOSurface seed, so the pending-write records are stamped after it
// (nvmtl_surface_register_writes): a record stamped before the move matched nothing, every frame's read of the surface
// still in flight took the CPU path (page-off, wait, 8 MB upload) on the compositor's thread, and a 144 Hz desktop ran
// at 90 frames a second.
static void nvmtl_ws_mark_pending(NVMTLCommandBuffer *cb) {
    if (!nvmtl_ws_kernel_waits()) return;
    NSMutableSet *ids = nil;
    for (NVMTLSubmissionPart *part in cb->_parts) {
        if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
        for (NVMTLTexture *t in part->surfaces) if (t->_surf) {
            if (!ids) ids = [NSMutableSet new];
            [ids addObject:@(IOSurfaceGetID(t->_surf))];
        }
    }
    if (!ids) return;
    NVMTLSurfaceHolds *holds = [NVMTLSurfaceHolds new];
    holds->ids = ids; holds->early = nvmtl_ws_surface_wait();
    if (holds->early) {
        // One kernel mark per surface plane per commit. A surface that several parts of this command buffer write, or
        // that several textures (views, planes' wrappers) share, was marked once for each of them, back to back with no
        // GPU or CPU work between: each mark is an ioctl that takes the accelerator lock, and WindowServer pays them on
        // every composite (#566). The first mark's answer stands for the rest of this loop.
        NSMutableSet *dirtied = [NSMutableSet new];
        NSMutableDictionary<NSNumber *, NSNumber *> *marked = [NSMutableDictionary new];
        for (NVMTLSubmissionPart *part in cb->_parts) {
            if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
            for (NVMTLTexture *t in part->surfaces) {
                if (!t->_surf || !t->_vramOn) continue;
                const uint32_t sid = (uint32_t)IOSurfaceGetID(t->_surf), plane = (uint32_t)t->_plane;
                NSNumber *key = @(((uint64_t)sid << 8) | (plane & 0xffu)), *done = marked[key];
                if (!done) { done = @(nvmtl_vk_surface_dirty(sid, plane)); marked[key] = done; }
                if (!done.intValue) [dirtied addObject:t];
            }
        }
        holds->dirtied = dirtied;
    }
    @synchronized (nvmtl_ws_lock()) {
        if (!nvmtl_ws_pending_holds) nvmtl_ws_pending_holds = [NSCountedSet new];
        for (NSNumber *n in ids) { [nvmtl_ws_pending_holds addObject:n]; nvmtl_ws_mark(n.unsignedIntValue, YES); }
    }
    objc_setAssociatedObject(cb, nvmtl_ws_marks_key, holds, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}
// The GPU has finished part index of cb. Without the early ordering, returns every texture of the part for nvmtlSurfaceOut
// and keeps the marks until the end of the command buffer (nvmtl_ws_mark_ready), as before. With it, returns nothing:
// this command buffer's mark on a surface is released after the last of its parts that writes the surface, and settled
// receives what the releases freed, to be published after them (a CPU lock waiting in the page-off for a mark holds the
// surface's lock, which publication takes). Released earlier, the swap or a capture would read the surface with a later
// part's write still in flight.
static NSArray *nvmtl_ws_part_landed(NVMTLCommandBuffer *cb, NSUInteger index, NSMutableArray *settled) {
    NVMTLSubmissionPart *part = cb->_parts[index];
    NVMTLSurfaceHolds *holds = objc_getAssociatedObject(cb, nvmtl_ws_marks_key);
    NSMutableArray *publish = [NSMutableArray new];
    if (!holds || !holds->early) { for (NVMTLTexture *t in part->surfaces) [publish addObject:t]; return publish; }
    NSMutableArray *last = [NSMutableArray new];
    for (NVMTLTexture *t in part->surfaces) {
        if (!t->_surf) { [publish addObject:t]; continue; }
        const uint32_t sid = (uint32_t)IOSurfaceGetID(t->_surf);
        // deferred before the release below, so the release that turns out to be the last one publishes it
        nvmtl_ws_defer(cb, t, [holds->dirtied containsObject:t], [part->copiedSurfaces containsObject:t], sid);
        BOOL later = NO;
        for (NSUInteger i = index + 1; i < cb->_parts.count && !later; i++) {
            NVMTLSubmissionPart *next = cb->_parts[i];
            if (![next isKindOfClass:[NVMTLSubmissionPart class]]) continue;
            for (NVMTLTexture *other in next->surfaces) if (other->_surf && (uint32_t)IOSurfaceGetID(other->_surf) == sid) { later = YES; break; }
        }
        if (!later) [last addObject:@(sid)];
    }
    for (NSNumber *n in last) nvmtl_ws_release(holds, n.unsignedIntValue, settled);
    return publish;
}
// The command buffer has finished (or failed): every hold it still has is released, and what was waiting is published.
static void nvmtl_ws_mark_ready(NVMTLCommandBuffer *cb) {
    NVMTLSurfaceHolds *holds = objc_getAssociatedObject(cb, nvmtl_ws_marks_key);
    if (!holds) return;
    NSArray *ids; @synchronized (nvmtl_ws_lock()) { ids = holds->ids.allObjects; }
    NSMutableArray *settled = [NSMutableArray new];
    for (NSNumber *n in ids) nvmtl_ws_release(holds, n.unsignedIntValue, settled);
    objc_setAssociatedObject(cb, nvmtl_ws_marks_key, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    (void)nvmtl_ws_publish_settled(settled, nil);
}
static void nvmtl_surface_finish_writes(NVMTLCommandBuffer *cb) {
    nvmtl_ws_mark_ready(cb);
    NSArray *keys = cb->_swKeys;
    if (!keys.count) return;
    @synchronized (nvmtl_surface_writers_lock()) {
        cb->_swKeys = nil;
        for (id key in keys) {
            NSMutableArray *list = nvmtl_surface_writers[key];
            if (!list) continue;
            for (NSUInteger j = list.count; j > 0; j--) {
                NVMTLPendingSurfaceWrite *write = list[j - 1];
                if (!write->buffer || write->buffer == cb) [list removeObjectAtIndex:j - 1];
            }
            if (!list.count) [nvmtl_surface_writers removeObjectForKey:key];
        }
        uint64_t bloom = 0ull;
        for (NSNumber *kn in nvmtl_surface_writers) {
            const unsigned long long kv = [kn unsignedLongLongValue];
            bloom |= nvmtl_p1_surf_bloom_bit((uint32_t)(kv >> 8), (uint32_t)(kv & 0xffull));
        }
        nvmtl_p1_bloom_store(&g_pending_writer_bloom, bloom);
        atomic_store_explicit(&nvmtl_surface_writers_live, (int)nvmtl_surface_writers.count, memory_order_release);
    }
}

static NSMutableDictionary *nvmtl_busy_latest;
static _Atomic uint64_t nvmtl_busy_seq;
static NSObject *nvmtl_busy_lock(void) { static NSObject *l; static dispatch_once_t once; dispatch_once(&once, ^{ l = [NSObject new]; }); return l; }
static BOOL nvmtl_busy_marks_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_SURFACE_BUSY"), *me = getprogname();
        on = !(e && e[0] == '0') && !(me && !strcmp(me, "WindowServer")); }
    return on;
}
static void nvmtl_busy_mark_commit(NVMTLCommandBuffer *cb) {
    if (!nvmtl_busy_marks_on()) return;
    NSMutableDictionary *marks = nil;
    for (NVMTLSubmissionPart *part in cb->_parts) {
        if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
        for (NVMTLTexture *t in part->surfaces) {
            if (!t->_surf) continue;
            NSString *key = nvmtl_surface_writer_key(t);
            if (marks[key]) continue;
            if (!marks) marks = [NSMutableDictionary new];
            const uint64_t seq = atomic_fetch_add(&nvmtl_busy_seq, 1) + 1;
            marks[key] = @[t, @(seq)];
            @synchronized (nvmtl_busy_lock()) {
                if (!nvmtl_busy_latest) nvmtl_busy_latest = [NSMutableDictionary new];
                nvmtl_busy_latest[key] = @(seq);
                nvmtl_busy_write(t->_surf, t->_plane, seq, 0);
            }
        }
    }
    cb->_busyMarks = marks;
}
static void nvmtl_busy_mark_done(NVMTLCommandBuffer *cb) {
    NSDictionary *marks = cb->_busyMarks;
    if (!marks) return;
    cb->_busyMarks = nil;
    for (NSString *key in marks) {
        NSArray *m = marks[key]; NVMTLTexture *t = m[0]; const uint64_t seq = [m[1] unsignedLongLongValue];
        @synchronized (nvmtl_busy_lock()) {
            if ([nvmtl_busy_latest[key] unsignedLongLongValue] != seq) continue;
            [nvmtl_busy_latest removeObjectForKey:key];
            nvmtl_busy_write(t->_surf, t->_plane, seq, 1);
        }
    }
}

@implementation NVMTLSubmissionPart
- (void)dealloc {
    nvmtl_part_abort_direct_leases(self);
    if (inflight) {
        nvlog("commit: G-SUB BUG - a part submitted ahead reached dealloc unfinished; finishing it now");
        if (nvmtl_gsub_finish(self) != 0) {
            (void)CFBridgingRetain(resources); (void)CFBridgingRetain(surfaces); (void)CFBridgingRetain(scratch);
            memset(&commands, 0, sizeof commands);
            return;
        }
    }
    if (commands.cb) nvmtl_vk_cmd_abandon(&commands);
}
@end

static NSMutableArray<NVMTLCommandBuffer *> *nvmtl_pending_buffers;
static BOOL nvmtl_pumping;
static void nvmtl_pump_buffers_ex(BOOL submitInline);
static void nvmtl_pump_buffers_locked_ex(BOOL submitInline);
static void nvmtl_pump_buffers(void);
static BOOL nvmtl_inline_ahead_on(void);
static BOOL nvmtl_async_commit_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_ASYNC_COMMIT"); on = !(e && e[0] == '0');
        nvlog("commit: %s (NVMTL_ASYNC_COMMIT=%s)", on ? "ASYNC (default) - execution worker, submit ahead, queue capacity enforced" : "synchronous (NVMTL_ASYNC_COMMIT=0)", e ? e : "unset"); }
    return on;
}
static _Atomic unsigned long long gSkipEmpty;
static int nvmtl_skip_empty_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_SKIP_EMPTY"); on = !(e && e[0] == '0');
        nvlog("commit: empty submission parts %s (NVMTL_SKIP_EMPTY=%s)", on ? "are NOT submitted" : "are submitted as before b78", e ? e : "unset"); }
    return on;
}

@implementation NVMTLCommandBuffer (EventSubmission)
- (void)nvmtlReserveQueue {
    if (_reservation) return;
    NVMTLQueueReservation *r = [NVMTLQueueReservation new]; r->buffer = self;
    _reservation = r;
    if (!_queue->_reservations) _queue->_reservations = [NSMutableArray new];
    [_queue->_reservations addObject:r];
}
- (void)nvmtlReleaseReservation {
    if (_reservation) [_queue->_reservations removeObjectIdenticalTo:_reservation];
    _reservation = nil;
}
- (void)nvmtlSealPartWithSignal:(id)event value:(uint64_t)value restart:(BOOL)restart {
    if (!_parts) _parts = [NSMutableArray new];
    nvmtl_g79_flush(self);
    NVMTLSubmissionPart *part = [NVMTLSubmissionPart new];
    part->commands = _c;
    memset(&_c, 0, sizeof(_c));
    _encDynInited = 0;
    _encDynDirty = 0;
    _staticTokenBound[0] = NULL;
    _staticTokenBound[1] = NULL;
    _staticParkedMask[0] = 0u;
    _staticParkedMask[1] = 0u;
    memset(_stageStorageMask, 0, sizeof _stageStorageMask);
    if (restart) {
        part->resources = [(NVMTLResSet *)_resources nvmtlTakeAll];
        part->surfaces = [_surfDirty copy];
        memset(_seenRes, 0, sizeof(_seenRes));
        __atomic_store_n(&_seenResCount, 0u, __ATOMIC_RELEASE);
    } else {
        atomic_fetch_add(&gRes2Tick, 1);
        part->resources = _resources;
        _resources = nil;
        memset(_seenRes, 0, sizeof(_seenRes));
        __atomic_store_n(&_seenResCount, 0u, __ATOMIC_RELEASE);
        part->surfaces = _surfDirty;
        _surfDirty = nil;
    }
    part->surfDeps = _surfDeps;
    nvmtl_surf_dep_reset(&_surfDeps);
    if (part->surfaces.count) {
        for (__unsafe_unretained NVMTLTexture *depTex in part->surfaces) {
            __unsafe_unretained NVMTLTexture *depRoot = depTex->_parent ? depTex->_parent : depTex;
            if (depRoot->_surf)
                nvmtl_surf_dep_add_write(&part->surfDeps, (uint32_t)IOSurfaceGetID(depRoot->_surf));
        }
    }
    const BOOL deferWsShadow = restart && !event && !_g79Sig.count;
    NSMutableSet *flushedWsRoots = nil;
    if (part->commands.cb && part->surfaces.count) {
        NSMutableSet *copied = nil;
        for (__unsafe_unretained NVMTLTexture *surfTex in part->surfaces) {
            __unsafe_unretained NVMTLTexture *surfRoot = surfTex->_parent ? surfTex->_parent : surfTex;
            int copyResult = -1;
            if (surfRoot->_wsShadow) {
                if (deferWsShadow) {
                    if (!_wsShdDeferred) _wsShdDeferred = [NSMutableSet new];
                    [_wsShdDeferred addObject:surfTex];
                    atomic_fetch_add(&g_shd_coalesced, 1);
                    copyResult = 0;
                } else if (flushedWsRoots && [flushedWsRoots containsObject:surfRoot]) {
                    copyResult = 0;
                } else {
                    nvmtl_scanout_direct_lease directLease;
                    NVMTLTexture *fusedPrevTex = nil;
                    copyResult = nvmtl_surfout_shadow(self, &part->commands, surfRoot,
                                                      part->directLeaseCount < NVMTL_DIRECT_PART_MAX ? &directLease : NULL,
                                                      &fusedPrevTex);
                    if (copyResult == 0) {
                        nvmtl_part_attach_direct_lease(part, &directLease);
                        if (fusedPrevTex) {
                            if (!part->resources) part->resources = [NVMTLResSet new];
                            [(NVMTLResSet *)part->resources addObject:fusedPrevTex];
                        }
                        if (!flushedWsRoots) flushedWsRoots = [NSMutableSet new];
                        [flushedWsRoots addObject:surfRoot];
                    }
                }
            } else if (surfRoot->_rtShadow) {
                copyResult = nvmtl_surfout_rt_shadow(self, &part->commands, surfRoot);
            } else {
                copyResult = nvmtl_surfout_by_import(&part->commands, surfTex);
            }
            if (copyResult == 0) {
                if (!copied) copied = [NSMutableSet new];
                [copied addObject:surfTex];
                if (!part->resources) part->resources = [NVMTLResSet new];
                [(NVMTLResSet *)part->resources addObject:surfRoot];
            }
        }
        part->copiedSurfaces = copied;
    }
    if (!deferWsShadow && _wsShdDeferred.count) {
        NVMTLSubmissionPart *flushPart = part->commands.cb ? part : nil;
        if (!flushPart) {
            for (NSInteger prevIdx = (NSInteger)_parts.count - 1; prevIdx >= 0; prevIdx--) {
                NVMTLSubmissionPart *cand = _parts[prevIdx];
                if ([cand isKindOfClass:[NVMTLSubmissionPart class]] && cand->commands.cb) {
                    flushPart = cand;
                    break;
                }
            }
        }
        if (flushPart) {
            NSMutableSet *flushSurfaces = (flushPart == part && [flushPart->surfaces isKindOfClass:[NSMutableSet class]])
                ? (NSMutableSet *)flushPart->surfaces
                : [NSMutableSet setWithSet:flushPart->surfaces ?: [NSSet set]];
            NSMutableSet *flushCopied = [flushPart->copiedSurfaces isKindOfClass:[NSMutableSet class]]
                ? (NSMutableSet *)flushPart->copiedSurfaces
                : [NSMutableSet setWithSet:flushPart->copiedSurfaces ?: [NSSet set]];
            for (__unsafe_unretained NVMTLTexture *defTex in _wsShdDeferred) {
                __unsafe_unretained NVMTLTexture *defRoot = defTex->_parent ? defTex->_parent : defTex;
                [flushSurfaces addObject:defTex];
                int copyResult = 0;
                if (!flushedWsRoots || ![flushedWsRoots containsObject:defRoot]) {
                    nvmtl_scanout_direct_lease directLease;
                    NVMTLTexture *fusedPrevTex = nil;
                    copyResult = nvmtl_surfout_shadow(self, &flushPart->commands, defRoot,
                                                      flushPart->directLeaseCount < NVMTL_DIRECT_PART_MAX ? &directLease : NULL,
                                                      &fusedPrevTex);
                    if (copyResult == 0) {
                        nvmtl_part_attach_direct_lease(flushPart, &directLease);
                        if (fusedPrevTex) {
                            if (!flushPart->resources) flushPart->resources = [NVMTLResSet new];
                            [(NVMTLResSet *)flushPart->resources addObject:fusedPrevTex];
                        }
                        if (!flushedWsRoots) flushedWsRoots = [NSMutableSet new];
                        [flushedWsRoots addObject:defRoot];
                    }
                }
                if (copyResult == 0) {
                    [flushCopied addObject:defTex];
                    if (!flushPart->resources) flushPart->resources = [NVMTLResSet new];
                    [(NVMTLResSet *)flushPart->resources addObject:defRoot];
                } else {
                    [flushCopied removeObject:defTex];
                }
            }
            flushPart->surfaces = flushSurfaces;
            flushPart->copiedSurfaces = flushCopied;
        }
        if (restart) [_wsShdDeferred removeAllObjects];
        else _wsShdDeferred = nil;
    }
    if (deferWsShadow && _wsShdDeferred.count) {
        uint32_t keepCount = 0;
        for (uint32_t slotIdx = 0; slotIdx < _shdN; slotIdx++) {
            __unsafe_unretained NVMTLTexture *slotTex = (__bridge NVMTLTexture *)_shdT[slotIdx];
            if (slotTex && slotTex->_wsShadow) {
                if (keepCount != slotIdx) {
                    _shdT[keepCount] = _shdT[slotIdx];
                    memcpy(_shdR[keepCount], _shdR[slotIdx], sizeof(_shdR[0]));
                    _shdReg[keepCount] = _shdReg[slotIdx];
                }
                keepCount++;
            }
        }
        _shdN = keepCount;
    } else {
        _shdN = 0; _shdOverflow = NO;
        memset(_shdReg, 0, sizeof(_shdReg));
    }
    // Another process may read an IOSurface once its writer is scheduled, and nothing orders its queue after ours.
    // A surface whose VRAM is shared is covered by the kernel (a CPU lock's page-off waits for the pending write); one we
    // write through a private image is copied out only after the GPU has finished, and a CPU lock does not wait for that.
    // WindowServer hands ScreenCaptureKit clients their frame once its command buffer is scheduled (Apple's IOSurfaceLock
    // waits for the GPU): a capture client (Parsec's encoder, a screen recorder) read the two-plane NV12 capture surface
    // before the copy-out, so it got the surface's previous frame, and now and then the new one when the copy-out won the
    // race: frames out of order. Such a command buffer reports "scheduled" once its writes are published.
    // Chromium, Chrome and Edge hand their layers to another process from the scheduled callback, and shared family VRAM gives
    // that process no queue dependency on ours: reporting scheduled before the write is published flickered whole pages
    // there. Those processes default to 1; all others to 3.
    // NVMTL_SCHEDULE_AFTER_SURFACE_WRITES=3 does it only for two-plane surfaces written through private images (the
    // NV12 surfaces WindowServer draws captured frames into, so it costs nothing without capture), =2 for every private one,
    // =1 for every surface write, =0 for none.
    static int after = -1;
    if (after < 0) after = nvmtl_schedule_after_mode(getenv("NVMTL_SCHEDULE_AFTER_SURFACE_WRITES"), getprogname());
    if (after && part->surfaces.count) {
        __unsafe_unretained NVMTLTexture *drawable = _present ? (_present->_parent ?: _present) : nil;
        for (__unsafe_unretained NVMTLTexture *surfItem in part->surfaces) {
            if (surfItem == drawable) continue;
            __unsafe_unretained NVMTLTexture *rootTex = surfItem->_parent ? surfItem->_parent : surfItem;
            if (after == 1 || (rootTex->_surf && !rootTex->_vramOn && (after != 3 || IOSurfaceGetPlaneCount(rootTex->_surf) > 1))) _scheduleAfterPublish = YES;
        }
    }
    if (restart) {
        part->scratch = [_scratch copy];
    } else {
        part->scratch = _scratch;
        _scratch = nil;
    }
    part->signalEvent = event; part->value = value;
    part->encoders = _nEnc - _nEncSealed; _nEncSealed = _nEnc;
    if (_g79Sig.count) { part->signals = [_g79Sig copy]; [_g79Sig removeAllObjects]; }
    [_parts addObject:part];
    if (restart) {
        [_surfDirty removeAllObjects];
        [_scratch removeAllObjects];
    }
    // The repeated-setBytes cache points at ring chunks without owning them; the part now owns those chunks and frees
    // them when it completes, which can happen while this command buffer is still being encoded. A cache entry that
    // outlived its chunk was bound and retained again by the next identical setBytes, and the compute encoder's binding
    // table later released a freed object (mediaanalysisd under MPS convolution, endEncoding / .cxx_destruct).
    memset(_g79BRing, 0, sizeof _g79BRing); memset(_g79BLen, 0, sizeof _g79BLen);
    // Recording goes on after this seal, and the encoders' binding tables still name these resources by raw Vulkan
    // handle: a later dispatch snapshots them again without rebinding. The command buffer keeps holding them until it
    // completes, as Metal's do. WAS: only the part held them, so a texture the app had released died when that part
    // completed and the next dispatch wrote its destroyed image view (NVK abort in get_sampled_image_view_desc under
    // nvk_UpdateDescriptorSets: mediaanalysisd, Safari, wallpapers).
    if (restart) {
        NVMTLResSet *partSet = (NVMTLResSet *)part->resources;
        for (id resItem in partSet) {
            if ([resItem isKindOfClass:[NVMTLBuffer class]] && ![partSet nvmtlIsBufferWritten:resItem]) {
                [(NVMTLResSet *)_resources addReadOnlyObject:resItem];
            } else {
                [(NVMTLResSet *)_resources addObject:resItem];
            }
        }
    }
    if (restart && nvmtl_vk_cmd_begin(&_queue->_q, &_c)) {
        _cbError = [NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorOutOfMemory
            userInfo:@{NSLocalizedDescriptionKey:@"Could not allocate recording after event boundary"}];
    }
}
- (void)nvmtlRecordWait:(id)event value:(uint64_t)value {
    if (!event || _committed) return;
    if (nvmtl_g79_on(NVMTL_G79_EV)) {
        BOOL self_ = NO;
        for (NSArray *p in _g79Promised) if (p[0] == event && [p[1] unsignedLongLongValue] >= value) { self_ = YES; break; }
        BOOL held = !self_ && [event respondsToSelector:@selector(signaledValue)]
            && ((uint64_t(*)(id,SEL))objc_msgSend)(event, @selector(signaledValue)) >= value;
        if (self_ || held) {
            if (_g79C2C && nvmtl_g79_on(NVMTL_G79_WFOLD)) { _g79Owed = YES; nvmtl_g79_count(G79C_WAITFOLD); }
            else if (_c.cb) { nvmtl_vk_cmd_barrier(&_c); _g79Owed = NO; _g79C2C = NO; }
            nvmtl_g79_count(self_ ? G79C_WAITSELF : G79C_WAITHELD);
            return;
        }
        nvmtl_g79_count(G79C_WAITSPLIT);
    }
    [self nvmtlSealPartWithSignal:nil value:0 restart:YES];
    NVMTLSubmissionPart *part = [NVMTLSubmissionPart new];
    part->waitEvent = event; part->value = value; [_parts addObject:part];
}
- (void)nvmtlRecordSignal:(id)event value:(uint64_t)value {
    if (!event || _committed) return;
    if (nvmtl_g79_on(NVMTL_G79_EV)) {
        if (!_g79Sig) _g79Sig = [NSMutableArray new];
        if (!_g79Promised) _g79Promised = [NSMutableArray new];
        [_g79Sig addObject:@[event, @(value)]]; [_g79Promised addObject:@[event, @(value)]];
        nvmtl_g79_count(G79C_SIGRIDE);
        return;
    }
    [self nvmtlSealPartWithSignal:event value:value restart:YES];
}
- (void)nvmtlDispatchHandlers:(NSArray *)handlers scheduled:(BOOL)scheduled allowInline:(BOOL)allowInline {
    if (!handlers.count) return;
    NVMTLCommandQueue *queueObj = _queue;
    if (!queueObj) return;
    if (scheduled && allowInline && gNVMTLInlineSchedCollect != NULL &&
        gNVMTLInlineSchedCollect->count < NVMTL_INLINE_SCHED_MAX) {
        BOOL claimedInline = NO;
        dispatch_group_t inlineGroup = nil;
        dispatch_queue_t claimedTarget = nil;
        const pthread_t curThread = pthread_self();
        const BOOL allowCustomInline = nvmtl_p3_inline_on();
        os_unfair_lock_lock(&gNVMTLQueueCallbackLock);
        dispatch_queue_t targetQ = queueObj->_completionQueue;
        BOOL targetInlineOk = (targetQ == nil);
        if (targetQ != nil && allowCustomInline) {
            if (targetQ != dispatch_get_main_queue()) {
                const char *curLabel = dispatch_queue_get_label(DISPATCH_CURRENT_QUEUE_LABEL);
                const char *dstLabel = dispatch_queue_get_label(targetQ);
                if (dstLabel && dstLabel[0] && (!curLabel || strcmp(curLabel, dstLabel) != 0)) {
                    targetInlineOk = YES;
                }
            }
        }
        if (targetInlineOk && queueObj->_scheduledAsyncPending == 0u &&
            (queueObj->_scheduledInlineCount == 0u || pthread_equal(queueObj->_scheduledInlineThread, curThread))) {
            if (!queueObj->_scheduledInlineGroup) queueObj->_scheduledInlineGroup = dispatch_group_create();
            inlineGroup = queueObj->_scheduledInlineGroup;
            queueObj->_scheduledInlineThread = curThread;
            queueObj->_scheduledInlineCount++;
            if (inlineGroup) dispatch_group_enter(inlineGroup);
            claimedTarget = targetQ;
            claimedInline = YES;
        }
        os_unfair_lock_unlock(&gNVMTLQueueCallbackLock);
        if (claimedInline) {
            if (!_callbackGroup) _callbackGroup = dispatch_group_create();
            if (!_scheduledGroup) _scheduledGroup = dispatch_group_create();
            dispatch_group_t cbGroup = _callbackGroup;
            dispatch_group_t schedGroup = _scheduledGroup;
            if (cbGroup) dispatch_group_enter(cbGroup);
            if (schedGroup) dispatch_group_enter(schedGroup);
            nvmtl_inline_sched_item *slot = &gNVMTLInlineSchedCollect->items[gNVMTLInlineSchedCollect->count++];
            slot->cmdBuf = (__bridge_retained void *)self;
            slot->queueObj = (__bridge_retained void *)queueObj;
            slot->handlers = (__bridge_retained void *)handlers;
            slot->customTarget = claimedTarget ? (__bridge_retained void *)claimedTarget : NULL;
            slot->cbGroup = (__bridge_retained void *)cbGroup;
            slot->schedGroup = (__bridge_retained void *)schedGroup;
            slot->inlineGroup = (__bridge_retained void *)inlineGroup;
            return;
        }
    }
    dispatch_queue_t orderQueue;
    dispatch_queue_t customTarget;
    dispatch_group_t waitInline = nil;
    dispatch_group_t waitSchedGroup = (!scheduled && _scheduledGroupActive) ? _scheduledGroup : nil;
    os_unfair_lock_lock(&gNVMTLQueueCallbackLock);
    if (scheduled) {
        if (!queueObj->_scheduledOrderQueue) {
            dispatch_queue_attr_t schedAttr = dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
            queueObj->_scheduledOrderQueue = dispatch_queue_create("com.nvmtl.command-scheduled", schedAttr);
        }
        orderQueue = queueObj->_scheduledOrderQueue;
        if (queueObj->_scheduledInlineCount > 0u) {
            waitInline = queueObj->_scheduledInlineGroup;
        }
        queueObj->_scheduledAsyncPending++;
    } else {
        if (!queueObj->_callbackOrderQueue) {
            dispatch_queue_attr_t queueAttr = dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0);
            queueObj->_callbackOrderQueue = dispatch_queue_create("com.nvmtl.command-callbacks", queueAttr);
        }
        orderQueue = queueObj->_callbackOrderQueue;
    }
    customTarget = queueObj->_completionQueue;
    os_unfair_lock_unlock(&gNVMTLQueueCallbackLock);
    if (!_callbackGroup) _callbackGroup = dispatch_group_create();
    if (scheduled && !_scheduledGroup) _scheduledGroup = dispatch_group_create();
    dispatch_group_t cbGroup = _callbackGroup;
    dispatch_group_t schedGroup = scheduled ? _scheduledGroup : nil;
    if (cbGroup) dispatch_group_enter(cbGroup);
    if (schedGroup) dispatch_group_enter(schedGroup);
    if (!customTarget) {
        dispatch_async(orderQueue, ^{
            if (waitInline) dispatch_group_wait(waitInline, DISPATCH_TIME_FOREVER);
            if (waitSchedGroup) dispatch_group_wait(waitSchedGroup, DISPATCH_TIME_FOREVER);
            void *prevActiveCB = gNVMTLActiveSchedCB;
            void *prevActiveQueue = gNVMTLActiveSchedQueue;
            if (scheduled) {
                gNVMTLActiveSchedCB = (__bridge void *)self;
                gNVMTLActiveSchedQueue = (__bridge void *)queueObj;
            }
            for (MTLCommandBufferHandler handler in handlers) {
                handler(self);
            }
            if (scheduled) {
                gNVMTLActiveSchedCB = prevActiveCB;
                gNVMTLActiveSchedQueue = prevActiveQueue;
            }
            if (scheduled) {
                os_unfair_lock_lock(&gNVMTLQueueCallbackLock);
                if (queueObj->_scheduledAsyncPending > 0u) queueObj->_scheduledAsyncPending--;
                os_unfair_lock_unlock(&gNVMTLQueueCallbackLock);
                __atomic_store_n(&self->_scheduledNoHandlers, 1, __ATOMIC_RELEASE);
            }
            if (schedGroup) dispatch_group_leave(schedGroup);
            if (cbGroup) dispatch_group_leave(cbGroup);
        });
    } else {
        dispatch_async(orderQueue, ^{
            if (waitInline) dispatch_group_wait(waitInline, DISPATCH_TIME_FOREVER);
            if (waitSchedGroup) dispatch_group_wait(waitSchedGroup, DISPATCH_TIME_FOREVER);
            dispatch_sync(customTarget, ^{
                void *prevActiveCB = gNVMTLActiveSchedCB;
                void *prevActiveQueue = gNVMTLActiveSchedQueue;
                if (scheduled) {
                    gNVMTLActiveSchedCB = (__bridge void *)self;
                    gNVMTLActiveSchedQueue = (__bridge void *)queueObj;
                }
                for (MTLCommandBufferHandler handler in handlers) {
                    handler(self);
                }
                if (scheduled) {
                    gNVMTLActiveSchedCB = prevActiveCB;
                    gNVMTLActiveSchedQueue = prevActiveQueue;
                }
            });
            if (scheduled) {
                os_unfair_lock_lock(&gNVMTLQueueCallbackLock);
                if (queueObj->_scheduledAsyncPending > 0u) queueObj->_scheduledAsyncPending--;
                os_unfair_lock_unlock(&gNVMTLQueueCallbackLock);
                __atomic_store_n(&self->_scheduledNoHandlers, 1, __ATOMIC_RELEASE);
            }
            if (schedGroup) dispatch_group_leave(schedGroup);
            if (cbGroup) dispatch_group_leave(cbGroup);
        });
    }
}
- (void)nvmtlDispatchHandlers:(NSArray *)handlers scheduled:(BOOL)scheduled {
    [self nvmtlDispatchHandlers:handlers scheduled:scheduled allowInline:NO];
}
- (void)nvmtlMarkScheduled {
    if (_scheduleAfterPublish) return;
    BOOL canTryInline = NO;
    if (gNVMTLInlineSchedCollect != NULL && _allowInlineScheduled &&
        gNVMTLInlineSchedCollect->count < NVMTL_INLINE_SCHED_MAX) {
        canTryInline = !nvmtl_queue_has_earlier_unscheduled(self);
    }
    [_completionCondition lock];
    if (!_wasScheduled) {
        __atomic_store_n(&_wasScheduled, YES, __ATOMIC_RELEASE);
        _cbstatus = MTLCommandBufferStatusScheduled;
        if (_scheduledHandlers.count) {
            NSArray *handlers = [_scheduledHandlers copy];
            [_scheduledHandlers removeAllObjects];
            _scheduledGroupActive = YES;
            [self nvmtlDispatchHandlers:handlers scheduled:YES allowInline:canTryInline];
        } else {
            __atomic_store_n(&_scheduledNoHandlers, 1, __ATOMIC_RELEASE);
        }
        if (nvmtl_hf_should_broadcast_waiters(nvmtl_hf_pump_on(),
                atomic_load_explicit(&_completionWaiters, memory_order_relaxed))) {
            [_completionCondition broadcast];
        }
    }
    [_completionCondition unlock];
}
- (void)nvmtlMarkAllSubmitted {
    [_completionCondition lock];
    if (!_allPartsSubmitted) {
        _allPartsSubmitted = YES;
        if (nvmtl_hf_should_broadcast_waiters(nvmtl_hf_pump_on(),
                atomic_load_explicit(&_completionWaiters, memory_order_relaxed))) {
            [_completionCondition broadcast];
        }
    }
    [_completionCondition unlock];
}
- (BOOL)nvmtlAllPartsSubmitted {
    [_completionCondition lock];
    const BOOL ok = _allPartsSubmitted;
    [_completionCondition unlock];
    return ok;
}
// v2: WindowServer's frame needs its work in the GPU queue (PhxBringup's scanout copy waits for the ring), not done.
// Wait for the worker or the ahead pass to submit every part; give up after `ms` (the caller then waits for completion).
- (BOOL)nvmtlWaitAllPartsSubmitted:(uint64_t)ms {
    [_completionCondition lock];
    if (_allPartsSubmitted || _executionDone || _cbError) {
        const BOOL ok = _allPartsSubmitted && !_cbError;
        [_completionCondition unlock];
        return ok;
    }
    NSDate *until = [NSDate dateWithTimeIntervalSinceNow:(double)ms / 1000.0];
    BOOL waited = NO;
    atomic_fetch_add_explicit(&_completionWaiters, 1u, memory_order_relaxed);
    while (!_allPartsSubmitted && !_executionDone && !_cbError) {
        waited = YES;
        if (![_completionCondition waitUntilDate:until]) break;
    }
    atomic_fetch_sub_explicit(&_completionWaiters, 1u, memory_order_relaxed);
    const BOOL ok = _allPartsSubmitted && !_cbError;
    [_completionCondition unlock];
    if (waited) atomic_fetch_add(ok ? &gsub2_wsdefer_wait : &gsub2_wsdefer_miss, 1);
    return ok;
}
- (void)nvmtlCollectDeviceTiming:(nvk_cmdbuf *)commands {
    if (!commands->timing.valid) { _gpuTimingInvalid = YES; return; }
    if (!_gpuTimingSeen) { _gpuTiming = commands->timing; _gpuTimingSeen = YES; }
    else {
        _gpuTiming.end_tick = commands->timing.end_tick;
        _gpuTiming.host_after_ns = commands->timing.host_after_ns;
    }
}
- (void)nvmtlFinishExecution:(NSError *)error {
    for (;;) {
        nvmtl_cb_lock();
        _partsRetiring = YES;
        BOOL anySubmitting = NO;
        for (NSUInteger partIdx = _nextPart; partIdx < _parts.count; partIdx++) {
            NVMTLSubmissionPart *checkPart = _parts[partIdx];
            if ([checkPart isKindOfClass:[NVMTLSubmissionPart class]] && checkPart->aheadSubmitting) {
                anySubmitting = YES;
                break;
            }
        }
        if (!anySubmitting) {
            nvmtl_cb_unlock();
            break;
        }
        pthread_mutex_lock(&gNVMTLAheadStateLock);
        nvmtl_cb_unlock();
        pthread_cond_wait(&gNVMTLAheadStateCond, &gNVMTLAheadStateLock);
        pthread_mutex_unlock(&gNVMTLAheadStateLock);
    }
    if (_scheduleAfterPublish) { _scheduleAfterPublish = NO; [self nvmtlMarkScheduled]; }
    for (NSUInteger i = _nextPart; i < _parts.count; i++) {
        NVMTLSubmissionPart *p = _parts[i];
        if (![p isKindOfClass:[NVMTLSubmissionPart class]]) continue;
        nvmtl_part_abort_direct_leases(p);
        if (!p->inflight) continue;
        int result = nvmtl_gsub_finish(p);
        nvmtl_gsub2_release_hostwrites(p);
        if (!result) [self nvmtlCollectDeviceTiming:&p->commands];
        else _gpuTimingInvalid = YES;
        if (result == -2) {
            if (!nvmtl_quarantined_parts) nvmtl_quarantined_parts = [NSMutableArray new];
            [nvmtl_quarantined_parts addObject:p];
        }
    }
    if (!error && _presentations.count) {
        // Present on a serial queue of its own, in order, not on the execution queue: -[CAMetalDrawable present] takes the
        // layer's lock, which -[CAMetalLayer nextDrawable] holds on the app's thread, and a hook inside nextDrawable (the
        // Metal HUD creating its font texture) waits for a command buffer queued behind this one. WAS: inline here, a
        // deadlock (No Man's Sky with MetalForceHudEnabled: white window, main thread in waitUntilCompleted, the execution
        // queue in present). NVMTL_PRESENT_INLINE=1: the old inline presents.
        if (_present) nvmtl_present_dump(_present->_parent ?: _present);   // the finished drawable, before it is handed over
        static dispatch_queue_t presentQ; static int inl = -1; static dispatch_once_t once;
        dispatch_once(&once, ^{
            const char *e = getenv("NVMTL_PRESENT_INLINE"); inl = e && *e && *e != '0';
            presentQ = dispatch_queue_create("nvmtl.present", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
        });
        if (inl) { for (dispatch_block_t action in _presentations) action(); }
        else { NSArray *actions = [_presentations copy]; dispatch_async(presentQ, ^{ for (dispatch_block_t action in actions) action(); }); }
    }
    [_presentations removeAllObjects]; _present = nil;
    double deviceStart = 0, deviceEnd = 0;
    if (!error && _gpuTimingSeen && !_gpuTimingInvalid)
        (void)nvmtl_vk_interval_seconds(&_gpuTiming, &deviceStart, &deviceEnd);
    nvmtl_hdt_done(self, deviceStart, deviceEnd, error != nil);
    nvmtl_surface_finish_writes(self);
    nvmtl_busy_mark_done(self);
    [_completionCondition lock];
    _gpuStart = deviceStart; _gpuEnd = deviceEnd;
    _legacyKernelEnd = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
    _cbError = error; _cbstatus = error ? MTLCommandBufferStatusError : MTLCommandBufferStatusCompleted;
    _executionDone = YES; _allPartsSubmitted = YES;
    if (nvmtl_hf_should_broadcast_waiters(nvmtl_hf_pump_on(),
            atomic_load_explicit(&_completionWaiters, memory_order_relaxed))) {
        [_completionCondition broadcast];
    }
    [_completionCondition unlock];
    nvmtl_cb_lock();
    [_parts removeAllObjects];
    nvmtl_cb_unlock();
    // A finished command buffer lets go of everything only its GPU work needed: the setBytes ring and the scratch
    // buffers it filled, and any resources still listed on it. Apple's command buffers do the same. An app's
    // autorelease pool can keep thousands of finished command buffers alive during a long loop (Geekbench 7 does),
    // and holding these until the command buffer itself died filled VRAM until allocations were refused.
    [_scratch removeAllObjects]; _e78Ring = nil; _e78RingOff = 0; memset(_g79BRing, 0, sizeof _g79BRing);
    [(NVMTLResSet *)_resources removeAllObjects]; [_stTwins removeAllObjects];
    memset(_seenRes, 0, sizeof(_seenRes));
    __atomic_store_n(&_seenResCount, 0u, __ATOMIC_RELEASE);
    // Applications may retain completed command buffers. Pending overwrite
    // bookkeeping must not keep their IOSurfaces and VRAM alive indefinitely.
    [_surfOverwrites removeAllObjects]; _surfOverwrites = nil;
    if (!error) nvmtl_res2_cb_done(self);
    [self nvmtlReleaseCapacity];
}
- (void)nvmtlFinishCallbacks {
    if (nvmtl_cbt_on() && _cbtSeq)
        // C seq create commit firstSubmit gpuStart gpuEnd fenceSeen done nDispatch firstKernel (ns, CLOCK_UPTIME_RAW)
        nvmtl_cbt_line("C %llu %llu %llu %llu %llu %llu %llu %llu %u %s\n", (unsigned long long)_cbtSeq,
            (unsigned long long)_cbtCreate, (unsigned long long)_cbtCommit, (unsigned long long)(_legacyKernelStart * 1e9),
            (unsigned long long)(_gpuStart * 1e9), (unsigned long long)(_gpuEnd * 1e9),
            (unsigned long long)(_gpuTimingSeen ? _gpuTiming.host_after_ns : 0), (unsigned long long)nvmtl_cbt_now(),
            _cbtND, _cbtK[0] ? _cbtK : "-");
    [_completionCondition lock];
    if (_handlers.count) {
        NSArray *handlers = [_handlers copy];
        [_handlers removeAllObjects];
        _callbackGroupActive = YES;
        [self nvmtlDispatchHandlers:handlers scheduled:NO];
    }
    _completionReady = YES;
    if (nvmtl_hf_should_broadcast_waiters(nvmtl_hf_pump_on(),
            atomic_load_explicit(&_completionWaiters, memory_order_relaxed))) {
        [_completionCondition broadcast];
    }
    [_completionCondition unlock];
}
static unsigned nvmtl_gsub_cap(void) {
    static int cap = -1;
    if (cap < 0) { const char *e = getenv("NVMTL_GSUB_INFLIGHT"); int v = e ? atoi(e) : 16;
        cap = v < 1 ? 1 : v > 32 ? 32 : v;
        nvlog("commit: G-SUB submit-ahead %s, at most %d parts in flight (NVMTL_GSUB_INFLIGHT=%s)",
              nvmtl_async_commit_on() && nvmtl_g79_on(NVMTL_G79_SUB) ? "ON" : "off", cap, e ? e : "unset"); }
    return (unsigned)cap;
}
static BOOL nvmtl_gsub_ahead_on(void) { return nvmtl_async_commit_on() && nvmtl_g79_on(NVMTL_G79_SUB) && nvmtl_gsub_cap(); }
static NSMapTable *nvmtl_evfold_submitted;
static _Atomic unsigned long long gEvFold, gEvFoldEmpty;
static BOOL nvmtl_evfold_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_EVFOLD"); on = !(e && e[0] == '0');
        nvlog("commit: sub1 EVFOLD %s - an event wait whose signal is already in the channel %s (NVMTL_EVFOLD=%s)",
              on ? "ON" : "off", on ? "is ordered by the channel, no CPU hold" : "is held until the CPU reads the signal", e ? e : "unset"); }
    return on;
}
static uint64_t nvmtl_evfold_promised(id event) {
    return event ? [[nvmtl_evfold_submitted objectForKey:event] unsignedLongLongValue] : 0;
}
static void nvmtl_evfold_promise(id event, uint64_t value) {
    if (!event || !nvmtl_evfold_on()) return;
    if (!nvmtl_evfold_submitted) nvmtl_evfold_submitted = [NSMapTable weakToStrongObjectsMapTable];
    if (value > nvmtl_evfold_promised(event)) [nvmtl_evfold_submitted setObject:@(value) forKey:event];
}
static void nvmtl_evfold_promise_part(NVMTLSubmissionPart *part) {
    if (part->signalEvent) nvmtl_evfold_promise(part->signalEvent, part->value);
    for (NSArray *s in part->signals) nvmtl_evfold_promise(s[0], [s[1] unsignedLongLongValue]);
}
static void nvmtl_evfold_census(_Atomic unsigned long long *c, const char *what) {
    const unsigned long long k = atomic_fetch_add(c, 1) + 1;
    if (!(k & (k - 1))) nvlog("commit: sub1 EVFOLD %llu %s", k, what);
}
static void nvmtl_gsub_census(void) {
    const unsigned long long k = atomic_load(&gsub_ahead);
    if (k & (k - 1)) return;
    uint64_t s[9]; nvmtl_vk_gsub_nvk_stats(s, 9);
    nvlog("commit: G-SUB %llu parts submitted ahead, peak %llu in flight | NVK %s submits %llu acquires %llu cpuwaits %llu slotwaits %llu fifowaits %llu deferred %llu reaped %llu waits %llu",
          k, (unsigned long long)atomic_load(&gsub_peak), s[0] == ~0ull ? "G-SUB ABSENT" : s[0] ? "async" : "SYNC (NVRM_ASYNC=0)",
          (unsigned long long)s[1], (unsigned long long)s[2], (unsigned long long)s[3], (unsigned long long)s[4],
          (unsigned long long)s[5], (unsigned long long)s[6], (unsigned long long)s[7], (unsigned long long)s[8]);
}
// A texture over a copy-backed buffer must refresh the same bytes as a direct
// buffer binding. Keep direct managed-buffer writeback and copy each backing once.
static NSArray<NVMTLBuffer *> *nvmtl_submission_copies(__unsafe_unretained NSSet *resources, BOOL writtenOnly) {
    if (!resources) return nil;
    static Class resSetClass;
    if (__builtin_expect(!resSetClass, 0)) resSetClass = [NVMTLResSet class];
    NVMTLResSet *resSetView = nil;
    if (object_getClass(resources) == resSetClass) {
        resSetView = (NVMTLResSet *)resources;
        if (!__atomic_load_n(&resSetView->_hasCopyCandidate, __ATOMIC_ACQUIRE)) return nil;
    }
    NSMutableSet<NVMTLBuffer *> *copies = nil;
    for (id resource in resources) {
        if ([resource isKindOfClass:[NVMTLHeapPin class]]) {   // a used heap: its members with a host copy
            NVMTLHeapPin *pin = resource;
            NSArray *nested = nvmtl_submission_copies([NSSet setWithArray:[pin allCopyCandidates]], writtenOnly);
            if (nested.count) { if (!copies) copies = [NSMutableSet new]; [copies addObjectsFromArray:nested]; }
            continue;
        }
        NVMTLBuffer *buffer = nil;
        if ([resource isKindOfClass:[NVMTLBuffer class]]) {
            if (writtenOnly && resSetView && ![resSetView nvmtlIsBufferWritten:resource]) continue;
            buffer = resource;
        }
        else if ([resource isKindOfClass:[NVMTLTexture class]]) {
            NVMTLTexture *texture = resource;
            if (writtenOnly && texture->_usage != MTLTextureUsageUnknown &&
                !(texture->_usage & (MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget))) continue;
            buffer = texture->_backBuf ?: (texture->_parent ? texture->_parent->_backBuf : nil);
        }
        if (!buffer || (!buffer->_hostPtr && !buffer->_shadow.map)) continue;
        if (!copies) copies = [NSMutableSet new];
        [copies addObject:buffer];
    }
    return copies.allObjects;
}
static void nvmtl_prepare_submission_copies(NVMTLSubmissionPart *part) {
    if (part->copyInputsPrepared) return;
    // A sealed part's membership and its buffers' backing modes do not change.
    // The ahead pass can retry a held part many times: discover its upload
    // backings once, but refresh their bytes only when it actually submits.
    part->copyInputs = nvmtl_submission_copies(part->resources, NO);
    for (NVMTLBuffer *buffer in part->copyInputs) {
        if (buffer->_hostPtr) { part->hasHostCopies = YES; break; }
    }
    if (part->hasHostCopies)
        for (NVMTLBuffer *buffer in nvmtl_submission_copies(part->resources, YES))
            if (buffer->_hostPtr) { part->hasHostWrites = YES; break; }
    part->copyInputsPrepared = YES;
}
// under the class lock, before the part's vkQueueSubmit
static void nvmtl_gsub2_count_hostwrites(NVMTLSubmissionPart *part) {
    if (!part->hasHostWrites || part->hostWriteCounted) return;
    part->hostWriteCounted = YES;
    atomic_fetch_add(&gsub_hostwrites, 1);
}
// after the part's sync_out (or its failure)
static void nvmtl_gsub2_release_hostwrites(NVMTLSubmissionPart *part) {
    if (!part->hostWriteCounted) return;
    part->hostWriteCounted = NO;
    atomic_fetch_sub(&gsub_hostwrites, 1);
}
- (BOOL)nvmtlSubmitAhead {
    // a commit still putting its kernel marks in (nvmtlSubmitWithEvents) must not reach the GPU before them
    if (_executionDone || _partsRetiring || _cbError || !_committed || _commitMarking) return NO;
    if (_nextSubmit < _nextPart) _nextSubmit = _nextPart;
    while (_nextSubmit < _parts.count) {
        if (atomic_load(&gsub_inflight) >= nvmtl_gsub_cap()) return NO;
        NVMTLSubmissionPart *part = _parts[_nextSubmit];
        if (![part isKindOfClass:[NVMTLSubmissionPart class]]) return NO;
        if (part->claimed) {
            // the worker has this part; once its vkQueueSubmit returned, the queue orders what follows behind it
            if (part->workerSubmitted && nvmtl_gsub_v2_on()) { _nextSubmit++; atomic_fetch_add(&gsub2_skipclaimed, 1); continue; }
            atomic_fetch_add(&gsub2_holdclaimed, 1);
            return NO;
        }
        if (part->waitEvent) {
            if (!nvmtl_evfold_on() || nvmtl_evfold_promised(part->waitEvent) < part->value) return NO;
            part->waitFolded = YES; _nextSubmit++; nvmtl_evfold_census(&gEvFold, "event waits ordered by the channel (no CPU hold)");
            continue;
        }
        if (!part->commands.cb) return NO;
        if (!part->encoders && !part->resources.count && !part->surfaces.count && !part->scratch.count && nvmtl_skip_empty_on()) {
            if (!nvmtl_evfold_on() || (_nextSubmit + 1 >= _parts.count && (part->signalEvent || part->signals.count))) return NO;
            [self nvmtlMarkScheduled];
        if (!_legacyKernelStart) _legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
            nvmtl_vk_cmd_abandon(&part->commands);
            part->aheadEmpty = YES; _nextSubmit++;
            nvmtl_evfold_promise_part(part);
            nvmtl_evfold_census(&gEvFoldEmpty, "empty split parts retired by the ahead pass");
            continue;
        }
        nvmtl_prepare_submission_copies(part);
        {
            static int hold = -1;
            if (hold < 0) { const char *e = getenv("NVMTL_GSUB_HOSTPTR_LIFT"); hold = (e && *e && *e != '0') ? 0 : 1; }
            if (hold && part->hasHostCopies) {
                // v2: a part that only reads host copies may copy them in now, unless a part still in flight writes one
                // (its result would be overwritten). Parts that write host copies keep waiting for the worker, so a
                // part ahead never writes a host copy another path is about to copy in.
                if (!nvmtl_gsub_v2_on() || part->hasHostWrites || atomic_load(&gsub_hostwrites) > 0) {
                    atomic_fetch_add(&gsub2_holdhost, 1);
                    return NO;
                }
                atomic_fetch_add(&gsub2_hostlift, 1);
            }
        }
        nvmtl_inflight *inflightObj = nvmtl_vk_inflight_new();
        if (!inflightObj) return NO;
        NVMTLSubmissionPart *submitPart = part;
        NSArray<NVMTLBuffer *> *copyList = submitPart->copyInputs;
        const NSUInteger partIndex = _nextSubmit;
        submitPart->aheadSubmitting = YES;
        nvmtl_gsub2_count_hostwrites(submitPart);
        const unsigned long long curInflight = atomic_fetch_add(&gsub_inflight, 1) + 1;
        const BOOL canUnlock = (gNVMTLCBLockDepth == 1u);
        if (canUnlock) nvmtl_cb_unlock();
        for (NVMTLBuffer *copyBuf in copyList) nvmtl_buffer_sync_in(copyBuf);
        nvmtl_p3k_commit_tls p3kTls;
        nvmtl_part_p3k_stage_lease(submitPart, &p3kTls);
        nvmtl_surf_deps_bind_tls(&submitPart->surfDeps);
        const int submitRc = nvmtl_vk_submit_begin(&submitPart->commands, inflightObj);
        nvmtl_surf_deps_bind_tls(NULL);
        nvmtl_part_p3k_finish_submit(submitPart, &p3kTls, submitRc);
        if (canUnlock) nvmtl_cb_lock();
        submitPart->aheadSubmitting = NO;
        if (submitRc) {
            nvmtl_vk_inflight_free(inflightObj);
            atomic_fetch_sub(&gsub_inflight, 1);
            submitPart->aheadFailed = submitRc;
            nvmtl_gsub2_release_hostwrites(submitPart);
            _nextSubmit++;
            nvmtl_ahead_state_broadcast();
            [self nvmtlMarkScheduled];
            return NO;
        }
        submitPart->inflight = inflightObj;
        _nextSubmit++;
        if (!_legacyKernelStart) _legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
        nvmtl_ahead_state_broadcast();
        [self nvmtlMarkScheduled];
        nvmtl_hdt_submit(self, partIndex, submitPart->commands.fx_seq, 'a');
        nvmtl_evfold_promise_part(submitPart);
        if (curInflight > atomic_load(&gsub_peak)) atomic_store(&gsub_peak, curInflight);
        atomic_fetch_add(&gsub_ahead, 1);
        nvmtl_gsub_census();
        if (_executionDone || _partsRetiring || _cbError) return NO;
    }
    [self nvmtlMarkAllSubmitted];
    return YES;
}
static void nvmtl_ahead_kick(void);
static void nvmtl_gsub_ahead_pass1(void);
static BOOL nvmtl_ahead_busy;
static BOOL nvmtl_ahead_rescan;
static void nvmtl_gsub_ahead_pass(void) {
    if (nvmtl_ahead_busy) {
        nvmtl_ahead_rescan = YES;
        return;
    }
    nvmtl_ahead_busy = YES;
    for (;;) {
        nvmtl_ahead_rescan = NO;
        for (int roundIdx = 0; roundIdx < 64; roundIdx++) {
            const unsigned long long beforeFold = atomic_load(&gEvFold);
            nvmtl_gsub_ahead_pass1();
            if (atomic_load(&gEvFold) == beforeFold) break;
        }
        if (!nvmtl_ahead_rescan) break;
    }
    nvmtl_ahead_busy = NO;
}
static void nvmtl_gsub_ahead_pass1(void) {
    const NSUInteger pendingCount = nvmtl_pending_buffers.count;
    if (!pendingCount) return;
    void *stackQueues[64];
    void **queueList = stackQueues;
    NSUInteger queueCap = 64;
    NSUInteger queueCount = 0;
    for (NVMTLCommandBuffer *pendingCb in nvmtl_pending_buffers) {
        NVMTLCommandQueue *queueObj = pendingCb->_queue;
        if (!queueObj) continue;
        void *queuePtr = (__bridge void *)queueObj;
        BOOL alreadySeen = NO;
        for (NSUInteger seenIdx = 0; seenIdx < queueCount; seenIdx++) {
            if (queueList[seenIdx] == queuePtr) {
                alreadySeen = YES;
                break;
            }
        }
        if (alreadySeen) continue;
        if (queueCount == queueCap) {
            const NSUInteger nextCap = queueCap * 2u;
            void **grown = (void **)malloc(nextCap * sizeof(void *));
            if (!grown) break;
            memcpy(grown, queueList, queueCount * sizeof(void *));
            if (queueList != stackQueues) free(queueList);
            queueList = grown;
            queueCap = nextCap;
        }
        queueList[queueCount++] = (__bridge_retained void *)queueObj;
    }
    void *stackTargets[64];
    void **targetList = stackTargets;
    NSUInteger targetCap = 64;
    for (NSUInteger queueIdx = 0; queueIdx < queueCount; queueIdx++) {
        NVMTLCommandQueue *queueObj = (__bridge NVMTLCommandQueue *)queueList[queueIdx];
        NSMutableArray *reservations = queueObj->_reservations;
        const NSUInteger resCount = reservations.count;
        NSUInteger targetCount = 0;
        if (resCount > targetCap) {
            void **grown = (void **)malloc(resCount * sizeof(void *));
            if (grown) {
                if (targetList != stackTargets) free(targetList);
                targetList = grown;
                targetCap = resCount;
            }
        }
        for (NVMTLQueueReservation *resItem in reservations) {
            NVMTLCommandBuffer *resCb = resItem->buffer;
            if (!resCb) continue;
            if (targetCount == targetCap) break;
            targetList[targetCount++] = (__bridge_retained void *)resCb;
        }
        for (NSUInteger targetIdx = 0; targetIdx < targetCount; targetIdx++) {
            NVMTLCommandBuffer *targetCb = (__bridge NVMTLCommandBuffer *)targetList[targetIdx];
            if (![targetCb nvmtlSubmitAhead]) break;
        }
        for (NSUInteger targetIdx = 0; targetIdx < targetCount; targetIdx++) {
            (void)(__bridge_transfer id)targetList[targetIdx];
        }
    }
    if (targetList != stackTargets) free(targetList);
    for (NSUInteger queueIdx = 0; queueIdx < queueCount; queueIdx++) {
        (void)(__bridge_transfer id)queueList[queueIdx];
    }
    if (queueList != stackQueues) free(queueList);
}
- (BOOL)nvmtlAdvancePart {
    if (_executionDone) return NO;
    if (_cbError) { [self nvmtlFinishExecution:_cbError]; return YES; }
    if (_nextPart >= _parts.count) { [self nvmtlFinishExecution:nil]; return YES; }
    NVMTLSubmissionPart *part = _parts[_nextPart];
    BOOL ahead = NO;
    for (;;) {
        nvmtl_cb_lock();
        if (!part->aheadSubmitting) {
            ahead = part->inflight || part->aheadFailed;
            part->claimed = YES;
            nvmtl_cb_unlock();
            break;
        }
        atomic_fetch_add_explicit(&gNVMTLAheadWaiters, 1u, memory_order_release);
        pthread_mutex_lock(&gNVMTLAheadStateLock);
        nvmtl_cb_unlock();
        pthread_cond_wait(&gNVMTLAheadStateCond, &gNVMTLAheadStateLock);
        atomic_fetch_sub_explicit(&gNVMTLAheadWaiters, 1u, memory_order_relaxed);
        pthread_mutex_unlock(&gNVMTLAheadStateLock);
    }
    if (part->waitEvent && !ahead && !part->waitFolded) {
        if (![part->waitEvent respondsToSelector:@selector(signaledValue)]) {
            [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:@"Cannot wait on an event from another backend"}]];
            return YES;
        }
        uint64_t have = ((uint64_t(*)(id,SEL))objc_msgSend)(part->waitEvent,@selector(signaledValue));
        if (have < part->value) {
            nvmtl_cb_lock();
            part->claimed = NO;
            nvmtl_cb_unlock();
            return NO;
        }
    }
    if (!ahead && part->commands.cb && !part->encoders && !part->resources.count && !part->surfaces.count && !part->scratch.count && nvmtl_skip_empty_on()) {
        [self nvmtlMarkScheduled];
        if (!_legacyKernelStart) _legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
        nvmtl_vk_cmd_abandon(&part->commands);
        const unsigned long long k = atomic_fetch_add(&gSkipEmpty, 1);
        if (!k || ((k + 1) & 0xFFF) == 0) nvlog("commit: %llu empty submission parts NOT submitted (no encoder, no resources) - each WAS a full submit + wait", k + 1);
    }
    if (part->commands.cb || ahead) {
        [self nvmtlMarkScheduled];
        if (!_legacyKernelStart) _legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
        int result;
        if (part->inflight) result = nvmtl_gsub_finish(part);
        else if (part->aheadFailed) result = part->aheadFailed;
        else {
            nvmtl_prepare_submission_copies(part);
            nvmtl_inflight *f = nvmtl_gsub_v2_on() ? nvmtl_vk_inflight_new() : NULL;
            if (f) {
                nvmtl_cb_lock();
                nvmtl_gsub2_count_hostwrites(part);
                nvmtl_cb_unlock();
            }
            for (NVMTLBuffer *buffer in part->copyInputs) nvmtl_buffer_sync_in(buffer);
            if (!f) {
                nvmtl_p3k_commit_tls p3kTls;
                nvmtl_part_p3k_stage_lease(part, &p3kTls);
                nvmtl_surf_deps_bind_tls(&part->surfDeps);
                result = nvmtl_vk_submit_wait(&part->commands);
                nvmtl_surf_deps_bind_tls(NULL);
                nvmtl_part_p3k_finish_submit(part, &p3kTls, result);
            } else {
                nvmtl_p3k_commit_tls p3kTls;
                nvmtl_part_p3k_stage_lease(part, &p3kTls);
                nvmtl_surf_deps_bind_tls(&part->surfDeps);
                result = nvmtl_vk_submit_begin(&part->commands, f);
                nvmtl_surf_deps_bind_tls(NULL);
                if (result) {
                    nvmtl_part_p3k_finish_submit(part, &p3kTls, result);
                    nvmtl_vk_inflight_free(f);
                } else {
                    nvmtl_part_p3k_finish_submit(part, &p3kTls, 0);
                    // in the queue: what comes after this part may follow it now instead of after its completion
                    nvmtl_cb_lock();
                    part->inflight = f; atomic_fetch_add(&gsub_inflight, 1);
                    part->workerSubmitted = YES;
                    nvmtl_hdt_submit(self, _nextPart, part->commands.fx_seq, 'w');
                    if (_nextSubmit <= _nextPart) _nextSubmit = _nextPart + 1;
                    nvmtl_evfold_promise_part(part);
                    if (_nextPart + 1 >= _parts.count) [self nvmtlMarkAllSubmitted];
                    if (nvmtl_gsub_ahead_on()) nvmtl_gsub_ahead_pass();
                    nvmtl_cb_unlock();
                    nvmtl_gsub2_census();
                    result = nvmtl_gsub_finish(part);
                }
            }
        }
        if (result == -2) {
            if (!nvmtl_quarantined_parts) nvmtl_quarantined_parts = [NSMutableArray new];
            [nvmtl_quarantined_parts addObject:part];
        }
        if (result == 0) [self nvmtlCollectDeviceTiming:&part->commands];
        BOOL published = result == 0;
        if (published) {
            // the GPU has finished this part: its surfaces' kernel marks are released (nvmtl_ws_part_landed) before the
            // surface work below, which takes the surface's own lock
            NSMutableArray *settled = [NSMutableArray new];
            for (NVMTLTexture *texture in nvmtl_ws_part_landed(self, _nextPart, settled)) {
                const BOOL ok = [part->copiedSurfaces containsObject:texture] ? [texture nvmtlSurfaceOutImported] : [texture nvmtlSurfaceOut];
                if (!ok) published = NO;
            }
            if (!nvmtl_ws_publish_settled(settled, self)) published = NO;
            for (NVMTLBuffer *buffer in nvmtl_submission_copies(part->resources, YES)) nvmtl_buffer_sync_out(buffer);
        }
        nvmtl_gsub2_release_hostwrites(part);
        if (!published) {
            // -3: the command buffer was made after the GPU was lost. Metal reports a removed GPU as DeviceRemoved (11).
            if (result == -3) {
                [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:11
                    userInfo:@{NSLocalizedDescriptionKey:@"The GPU was lost; this command buffer was not executed"}]];
                return YES;
            }
            [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:result ? @"GPU event segment submission failed" : @"Could not publish event segment writes"}]];
            return YES;
        }
    }
    if (part->signalEvent) {
        if (![part->signalEvent respondsToSelector:@selector(setSignaledValue:)]) {
            [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:@"Cannot signal an event from another backend"}]];
            return YES;
        }
        ((void(*)(id,SEL,uint64_t))objc_msgSend)(part->signalEvent,@selector(setSignaledValue:),part->value);
    }
    for (NSArray *s in part->signals) {
        id event = s[0];
        if (![event respondsToSelector:@selector(setSignaledValue:)]) {
            [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:@"Cannot signal an event from another backend"}]];
            return YES;
        }
        ((void(*)(id,SEL,uint64_t))objc_msgSend)(event, @selector(setSignaledValue:), [s[1] unsignedLongLongValue]);
    }
    nvmtl_cb_lock();
    _parts[_nextPart++] = [NSNull null];
    nvmtl_cb_unlock();
    if (_nextPart == _parts.count) { nvtrace("COMPLETE cb %p t=%llu", (__bridge void *)self, (unsigned long long)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000));
        [self nvmtlFinishExecution:nil]; }
    return YES;
}
static void nvmtl_cb_submit_with_events(__unsafe_unretained NVMTLCommandBuffer *cb) {
    nvmtl_cb_lock();
    if (cb->_committed) {
        nvmtl_cb_unlock();
        cb->_allowInlineScheduled = NO;
        return;
    }
    [cb nvmtlReserveQueue];
    __atomic_store_n(&cb->_committed, YES, __ATOMIC_RELEASE);
    cb->_commitMarking = YES;
    if (!__atomic_load_n(&cb->_rep, __ATOMIC_ACQUIRE)) __atomic_store_n(&cb->_rep, nvmtl_ep_enter(), __ATOMIC_RELEASE);
    [cb->_completionCondition lock]; cb->_cbstatus = MTLCommandBufferStatusCommitted; [cb->_completionCondition unlock];
    [cb nvmtlSealPartWithSignal:nil value:0 restart:NO];
    nvmtl_hdt_commit(cb, cb->_parts);
    cb->_wsDeferWhy = cb->_scheduleAfterPublish ? 3 : 0; cb->_wsShadowOnly = NO;
    if (nvmtl_ws_amd_kernel_waits() && !cb->_scheduleAfterPublish) {
        BOOL safe = YES;
        static int copiedOk = -1;
        if (copiedOk < 0) {
            const char *envVal = getenv("NVMTL_WS_DEFER_COPIED");
            copiedOk = !(envVal && envVal[0] == '0');
        }
        static Class partClass;
        if (__builtin_expect(!partClass, 0)) partClass = [NVMTLSubmissionPart class];
        const NSUInteger partCount = cb->_parts.count;
        for (NSUInteger partIdx = 0; partIdx < partCount; partIdx++) {
            __unsafe_unretained NVMTLSubmissionPart *part = cb->_parts[partIdx];
            if (object_getClass(part) != partClass && ![part isKindOfClass:partClass]) continue;
            if (part->surfaces.count) {
                for (__unsafe_unretained NVMTLTexture *texObj in part->surfaces) {
                    __unsafe_unretained NVMTLTexture *rootTex = texObj->_parent ? texObj->_parent : texObj;
                    if (rootTex->_surf && !rootTex->_hostOn && !((copiedOk || rootTex->_wsShadow) && [part->copiedSurfaces containsObject:texObj])) {
                        safe = NO; cb->_wsDeferWhy = 1;
                        cb->_wsDeferWhyFmt = (uint32_t)IOSurfaceGetPixelFormat(rootTex->_surf);
                        cb->_wsDeferWhyW = (uint32_t)IOSurfaceGetWidth(rootTex->_surf); cb->_wsDeferWhyH = (uint32_t)IOSurfaceGetHeight(rootTex->_surf);
                        break;
                    }
                }
            }
            if (!safe) break;
            NSArray<NVMTLBuffer *> *copyList = nvmtl_submission_copies(part->resources, YES);
            const NSUInteger copyCount = copyList.count;
            for (NSUInteger copyIdx = 0; copyIdx < copyCount; copyIdx++) {
                __unsafe_unretained NVMTLBuffer *bufObj = copyList[copyIdx];
                if (bufObj->_hostPtr || bufObj->_syncOut || nvmtl_ws_strict_on()) { safe = NO; cb->_wsDeferWhy = bufObj->_hostPtr ? 2 : 4; break; }
                cb->_wsShadowOnly = YES;
            }
            if (!safe) break;
        }
        cb->_wsDeferSafe = safe;
    }
    {
        BOOL finishSafe = (cb->_committed && !cb->_cbError && !cb->_scheduleAfterPublish &&
                           !cb->_wsFinishUnsafe && cb->_nPresent == 0u &&
                           cb->_wsFwdRenderPasses >= 16u &&
                           cb->_surfDirty.count == 0u && cb->_wsShdDeferred.count == 0u &&
                           cb->_parts.count > 0u);
        if (finishSafe) {
            static Class partClass;
            if (__builtin_expect(!partClass, 0)) partClass = [NVMTLSubmissionPart class];
            const NSUInteger partCount = cb->_parts.count;
            for (NSUInteger partIdx = 0; partIdx < partCount; partIdx++) {
                __unsafe_unretained NVMTLSubmissionPart *part = cb->_parts[partIdx];
                if (object_getClass(part) != partClass && ![part isKindOfClass:partClass]) continue;
                if (part->surfaces.count != 0u || part->copiedSurfaces.count != 0u ||
                    part->waitEvent != nil || part->signalEvent != nil || part->signals.count != 0u) {
                    finishSafe = NO;
                    break;
                }
                NSArray<NVMTLBuffer *> *copyList = nvmtl_submission_copies(part->resources, YES);
                const NSUInteger copyCount = copyList.count;
                for (NSUInteger copyIdx = 0; copyIdx < copyCount; copyIdx++) {
                    __unsafe_unretained NVMTLBuffer *bufObj = copyList[copyIdx];
                    if (bufObj->_hostPtr || bufObj->_syncOut || nvmtl_ws_strict_on()) {
                        finishSafe = NO;
                        break;
                    }
                }
                if (!finishSafe) break;
            }
        }
        cb->_wsFinishPipeSafe = finishSafe;
    }
    nvmtl_cb_unlock();
    nvmtl_ws_mark_pending(cb);
    nvmtl_cb_lock();
    cb->_commitMarking = NO;
    const BOOL submitInline = cb->_preferInlineAhead || (nvmtl_ws_amd_kernel_waits() && nvmtl_inline_ahead_on());
    cb->_preferInlineAhead = NO;
    nvmtl_surface_register_writes(cb);
    nvmtl_busy_mark_commit(cb);
    if (!nvmtl_pending_buffers) nvmtl_pending_buffers = [NSMutableArray new];
    [nvmtl_pending_buffers addObject:cb];
    if (nvmtl_p3_inline_on()) {
        nvmtl_pump_buffers_locked_ex(submitInline);
    } else {
        nvmtl_cb_unlock();
        nvmtl_pump_buffers_ex(submitInline);
    }
    cb->_allowInlineScheduled = NO;
}
- (void)nvmtlSubmitWithEvents {
    nvmtl_cb_submit_with_events(self);
}
@end

static void nvmtl_pump_buffers_sync(void) {
    nvmtl_cb_lock();
    if (nvmtl_pumping) {
        nvmtl_cb_unlock();
        return;
    }
    nvmtl_pumping = YES;
    BOOL progress;
    do {
        progress = NO;
        for (NVMTLCommandBuffer *cmdBuf in [nvmtl_pending_buffers copy]) {
            NSMutableArray *reservations = cmdBuf->_queue->_reservations;
            while (reservations.count && !((NVMTLQueueReservation *)reservations.firstObject)->buffer)
                [reservations removeObjectAtIndex:0];
            if (reservations.firstObject != cmdBuf->_reservation) continue;
            if ([cmdBuf nvmtlAdvancePart]) progress = YES;
            if (cmdBuf->_executionDone) {
                [cmdBuf nvmtlReleaseReservation];
                [nvmtl_pending_buffers removeObjectIdenticalTo:cmdBuf];
                [cmdBuf nvmtlFinishCallbacks];
            }
        }
    } while (progress);
    nvmtl_pumping = NO;
    nvmtl_cb_unlock();
}

static uint64_t nvmtl_pump_generation;
static BOOL nvmtl_commit_ahead_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_COMMIT_AHEAD"); on = !(e && e[0] == '0');
        nvlog("commit: submit-ahead %s (NVMTL_COMMIT_AHEAD=%s)", on ? "also runs at commit while the worker waits" : "runs on the worker only", e ? e : "unset"); }
    return on;
}
// The commit-time ahead pass submits (host copies in, vkQueueSubmit) with the class lock held. On the committing thread
// that stalled WindowServer's window drags on the 2.3.6 kexts within a few thousand flips (I-069, N-160 against N-166),
// so a commit only asks for a pass and returns; one pass at a time runs on nvmtl.ahead. A request that arrives while a
// pass runs makes it run once more, so no commit is left waiting for the worker.
static atomic_int nvmtl_ahead_state; // 0 idle, 1 running, 2 running and asked again
static void nvmtl_ahead_kick(void) {
    static dispatch_once_t once; static dispatch_queue_t ahead;
    dispatch_once(&once, ^{ ahead = dispatch_queue_create("nvmtl.ahead", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0)); });
    if (atomic_exchange(&nvmtl_ahead_state, 2) != 0) return;
    dispatch_async(ahead, ^{
        do {
            atomic_store(&nvmtl_ahead_state, 1);
            @autoreleasepool {
                nvmtl_cb_lock();
                if (nvmtl_pumping) nvmtl_gsub_ahead_pass();
                nvmtl_cb_unlock();
            }
            int running = 1;
            if (atomic_compare_exchange_strong(&nvmtl_ahead_state, &running, 0)) break;
        } while (1);
    });
}
static BOOL nvmtl_inline_ahead_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("NVMTL_NO_INLINE_AHEAD");
        on = !(e && *e && *e != '0');
    }
    return on != 0;
}
// Wakeup pacing: WindowServer waits on an NSCondition (nvmtlWaitAllPartsSubmitted, no QoS donation) for the
// execution worker, and a pump kicked from an event or completion thread inherits that thread's lower QoS. Only
// WindowServer's worker gets USER_INTERACTIVE; every other process keeps the plain serial queue. The marker file
// /Users/Shared/gpu/nvmtl-no-ws-exec-qos turns it off without a reinstall; NVMTL_EXEC_QOS=ui|0 (process knob) forces it
// on or off for offline tests.
static dispatch_queue_attr_t nvmtl_execution_queue_attributes(const char *process) {
    dispatch_queue_attr_t attributes = DISPATCH_QUEUE_SERIAL;
    const char *e = getenv("NVMTL_EXEC_QOS");
    BOOL ui = process && !strcmp(process, "WindowServer") && access("/Users/Shared/gpu/nvmtl-no-ws-exec-qos", F_OK) != 0;
    if (e && *e) ui = !strcmp(e, "ui");
    if (ui) attributes = dispatch_queue_attr_make_with_qos_class(attributes, QOS_CLASS_USER_INTERACTIVE, 0);
    return attributes;
}
static BOOL nvmtl_has_ahead_work_locked(void) {
    for (NVMTLCommandBuffer *pendingCb in nvmtl_pending_buffers) {
        if (pendingCb->_executionDone || pendingCb->_partsRetiring || pendingCb.error != nil ||
            !pendingCb->_committed || pendingCb->_commitMarking) continue;
        const NSUInteger partIdx = pendingCb->_nextSubmit < pendingCb->_nextPart ? pendingCb->_nextPart : pendingCb->_nextSubmit;
        if (partIdx >= pendingCb->_parts.count) continue;
        NVMTLSubmissionPart *part = pendingCb->_parts[partIdx];
        if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
        if (part->claimed && !(part->workerSubmitted && nvmtl_gsub_v2_on())) continue;
        if (part->waitEvent && (!nvmtl_evfold_on() || nvmtl_evfold_promised(part->waitEvent) < part->value)) continue;
        if (part->commands.cb || part->waitEvent) return YES;
    }
    return NO;
}
static void nvmtl_pump_buffers_locked_ex(BOOL submitInline) {
    static dispatch_once_t once; static dispatch_queue_t worker;
    static atomic_int workerQosLogged;
    const BOOL async = nvmtl_async_commit_on();
    if (async) dispatch_once(&once, ^{
        worker = dispatch_queue_create("nvmtl.execution", nvmtl_execution_queue_attributes(getprogname()));
        nvlog("commit: execution worker queue qos 0x%x (%s)", (unsigned)dispatch_queue_get_qos_class(worker, NULL),
              getprogname() ? getprogname() : "?");
    });
    if (!async) {
        nvmtl_cb_unlock();
        nvmtl_vk_clock_refresh();
        nvmtl_pump_buffers_sync();
        return;
    }
    nvmtl_inline_sched_batch inlineBatch;
    inlineBatch.count = 0u;
    const BOOL canCollectInline = (gNVMTLInlineSchedDepth == 0u && gNVMTLInlineSchedCollect == NULL && nvmtl_inline_sched_on());
    if (!nvmtl_pending_buffers.count) {
        nvmtl_cb_unlock();
        return;
    }
    ++nvmtl_pump_generation;
    if (nvmtl_pumping) {
        if (nvmtl_commit_ahead_on() && nvmtl_gsub_ahead_on()) {
            if (submitInline) {
                if (canCollectInline) gNVMTLInlineSchedCollect = &inlineBatch;
                nvmtl_gsub_ahead_pass();
                if (canCollectInline) gNVMTLInlineSchedCollect = NULL;
            } else {
                const int pumpOpt = nvmtl_hf_pump_on();
                if (pumpOpt && nvmtl_ahead_busy) {
                    nvmtl_ahead_rescan = YES;
                } else if (nvmtl_hf_should_kick_ahead(pumpOpt, nvmtl_ahead_busy ? 1 : 0,
                                                        (uint32_t)atomic_load(&gsub_inflight),
                                                        nvmtl_gsub_cap(),
                                                        nvmtl_has_ahead_work_locked() ? 1 : 0)) {
                    nvmtl_ahead_kick();
                }
            }
        }
        nvmtl_cb_unlock();
        nvmtl_drain_inline_sched(&inlineBatch);
        return;
    }
    nvmtl_pumping = YES;
    if (nvmtl_commit_ahead_on() && nvmtl_gsub_ahead_on()) {
        if (canCollectInline) gNVMTLInlineSchedCollect = &inlineBatch;
        nvmtl_gsub_ahead_pass();
        if (canCollectInline) gNVMTLInlineSchedCollect = NULL;
    }
    dispatch_async(worker, ^{
        if (!atomic_exchange(&workerQosLogged, 1)) nvlog("commit: execution worker thread qos 0x%x", (unsigned)qos_class_self());
        for (;;) { @autoreleasepool {
            nvmtl_vk_clock_refresh();
            NSArray *batch; uint64_t generation;
            nvmtl_cb_lock();
            if (nvmtl_gsub_ahead_on()) nvmtl_gsub_ahead_pass();
            batch = [nvmtl_pending_buffers copy]; generation = nvmtl_pump_generation;
            nvmtl_cb_unlock();
            BOOL progress = NO;
            for (NVMTLCommandBuffer *cmdBuf in batch) {
                BOOL eligible;
                nvmtl_cb_lock();
                NSMutableArray *reservations = cmdBuf->_queue->_reservations;
                while (reservations.count && !((NVMTLQueueReservation *)reservations.firstObject)->buffer)
                    [reservations removeObjectAtIndex:0];
                eligible = reservations.firstObject == cmdBuf->_reservation;
                nvmtl_cb_unlock();
                if (!eligible) continue;
                if ([cmdBuf nvmtlAdvancePart]) progress = YES;
                nvmtl_cb_lock();
                if (cmdBuf->_executionDone) {
                    [cmdBuf nvmtlReleaseReservation];
                    [nvmtl_pending_buffers removeObjectIdenticalTo:cmdBuf];
                    [cmdBuf nvmtlFinishCallbacks];
                }
                nvmtl_cb_unlock();
            }
            nvmtl_cb_lock();
            if (!progress && generation == nvmtl_pump_generation) {
                nvmtl_pumping = NO;
                nvmtl_cb_unlock();
                return;
            }
            nvmtl_cb_unlock();
        } }
    });
    nvmtl_cb_unlock();
    nvmtl_drain_inline_sched(&inlineBatch);
}
static void nvmtl_pump_buffers_ex(BOOL submitInline) {
    nvmtl_cb_lock();
    nvmtl_pump_buffers_locked_ex(submitInline);
}
static void nvmtl_pump_buffers(void) { nvmtl_pump_buffers_ex(NO); }

static uint64_t nvmtl_event_read(NSCondition *condition, uint64_t *storage) {
    [condition lock]; uint64_t value = *storage; [condition unlock]; return value;
}
static void nvmtl_event_signal(id event, NSCondition *condition, uint64_t *storage,
                              NSMutableArray *notifications, uint64_t value) {
    NSMutableArray *ready = [NSMutableArray new];
    [condition lock];
    if (value > *storage) *storage = value;
    value = *storage;
    for (NSArray *notification in notifications)
        if ([notification[1] unsignedLongLongValue] <= value) [ready addObject:notification];
    [notifications removeObjectsInArray:ready];
    [condition broadcast]; [condition unlock];
    for (NSArray *notification in ready) {
        MTLSharedEventListener *listener = notification[0];
        MTLSharedEventNotificationBlock block = notification[2];
        dispatch_async(listener.dispatchQueue, ^{ block(event, value); });
    }
    nvmtl_pump_buffers();
}
static void nvmtl_event_notify(id event, NSCondition *condition, uint64_t *storage,
                              NSMutableArray *notifications, MTLSharedEventListener *listener,
                              uint64_t wanted, MTLSharedEventNotificationBlock block) {
    if (!listener || !block) return;
    [condition lock]; uint64_t value = *storage;
    if (value < wanted) [notifications addObject:@[listener, @(wanted), [block copy]]];
    [condition unlock];
    if (value >= wanted) dispatch_async(listener.dispatchQueue, ^{ block(event, value); });
}
static BOOL nvmtl_event_wait(NSCondition *condition, uint64_t *storage, uint64_t wanted, uint64_t milliseconds) {
    NSDate *deadline = milliseconds == UINT64_MAX ? nil : [NSDate dateWithTimeIntervalSinceNow:(double)milliseconds / 1000.0];
    [condition lock];
    while (*storage < wanted) {
        if (!milliseconds) break;
        if (deadline) { if (![condition waitUntilDate:deadline]) break; }
        else [condition wait];
    }
    BOOL done = *storage >= wanted; [condition unlock]; return done;
}
