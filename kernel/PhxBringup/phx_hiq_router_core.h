#ifndef PHX_HIQ_ROUTER_CORE_H
#define PHX_HIQ_ROUTER_CORE_H

#include <stdint.h>

/*
 * phx_hiq_router_core.h — build 88 zero-deadlock dual-GFX queue (q1/q3) router core.
 *
 * Hardware invariant on GC 11.5 (Strix Point / Radeon 890M):
 *   q1 (ME0 Pipe 0, queue 0, prio=0) and q3 (ME0 Pipe 0, queue 1, prio=15) share ME0 Pipe 0.
 *   Emitting PKT3_WAIT_REG_MEM (0x3C) on q3 waiting for a q1 fence creates an unrecoverable
 *   hardware priority-inversion deadlock when q3 preempts ME0 Pipe 0 before q1 executes its
 *   RELEASE_MEM.
 *
 * Structural zero-deadlock rules enforced here:
 *   1. q3 NEVER emits PKT3_WAIT_REG_MEM waiting on q1 (needWaitQ1 is unconditionally false).
 *   2. q1 NEVER emits PKT3_WAIT_REG_MEM waiting on q3.
 *   3. If a q3-eligible submit has any unretired q1 dependency (same-client selfQ1Seq OR
 *      cross-client/conservative crossDepQ1), route this submit to q1 (natural hardware FIFO).
 *   4. When a client transitions q3 -> q1 while its own prior q3 submit (selfQ3Seq) is still
 *      in flight, drain selfQ3Seq on CPU with gpuLock released (guaranteed deadlock-free
 *      because q3 never waits on q1 and runs at prio=15).
 *   5. Cross-engine hardware wait PKT3_WAIT_REG_MEM is allowed ONLY from q3 (ME0) to q0
 *      (independent MEC1 Compute engine, acyclic DAG ME0 -> MEC1, guarded against 32-bit wrap).
 */

enum PhxHiqRouteTarget : uint8_t {
    PHX_HIQ_ROUTE_Q1 = 1,
    PHX_HIQ_ROUTE_Q3 = 3,
};

enum PhxHiqRouteReason : uint8_t {
    PHX_HIQ_REASON_NOT_ELIGIBLE     = 0,
    PHX_HIQ_REASON_Q3_NOT_READY     = 1,
    PHX_HIQ_REASON_Q3_CLEAN         = 2,
    PHX_HIQ_REASON_Q3_DEP_DONE      = 3,
    PHX_HIQ_REASON_Q3_WAIT_Q0       = 4,
    PHX_HIQ_REASON_FB_Q1_SELF       = 5,
    PHX_HIQ_REASON_FB_Q1_CROSS_DEP  = 6,
    PHX_HIQ_REASON_Q0_WRAP_CPU_WAIT = 7,
};

struct PhxHiqRouteInput {
    bool wantHiq;
    int hiqMode;
    bool q3Ready;
    bool q1Ready;
    bool q0Ready;
    uint64_t q1Done;
    uint64_t q0Done;
    uint64_t selfQ1Seq;
    uint64_t selfQ3Seq;
    uint64_t selfQ0Seq;
    uint64_t crossDepQ1;
    uint64_t crossDepQ0;
    bool allowQ0CpuWait;
};

struct PhxHiqRouteDecision {
    PhxHiqRouteTarget target;
    PhxHiqRouteReason reason;
    bool needWaitQ0;
    bool needWaitQ1;        // HARD INVARIANT: ALWAYS false
    bool needAcquireMem;    // emit PKT3_ACQUIRE_MEM (GL2_INV|GL1_INV|GL0_INV|GLK_INV) on q3
    bool needQ0WrapCpuWait; // bounded CPU wait on q0 across 32-bit epoch boundary
    uint64_t depSeqQ0;
    uint64_t depSeqQ1;
};

static inline bool phxHiqSeq32Done(uint32_t done32, uint32_t dep32) {
    return static_cast<int32_t>(done32 - dep32) >= 0;
}

static inline bool phxHiqSeqDone(uint64_t done64, uint64_t dep64) {
    if (dep64 == 0ull)
        return true;
    if (done64 < dep64)
        return false;
    const uint64_t delta = done64 - dep64;
    if (delta < 0x80000000ull)
        return phxHiqSeq32Done(static_cast<uint32_t>(done64), static_cast<uint32_t>(dep64));
    return true;
}

static inline bool phxHiqSeq32WrapEpoch(uint64_t done64, uint64_t dep64) {
    return dep64 > done64 && ((dep64 >> 32) != (done64 >> 32));
}

static inline bool phxHiqNeedsSelfQ3Drain(bool targetIsQ1, bool q3Ready, uint64_t q3Done, uint64_t selfQ3Seq) {
    return targetIsQ1 && q3Ready && selfQ3Seq > 0ull && !phxHiqSeqDone(q3Done, selfQ3Seq);
}

static inline PhxHiqRouteDecision phxHiqDecideRoute(const PhxHiqRouteInput &in) {
    PhxHiqRouteDecision out{};
    out.target = PHX_HIQ_ROUTE_Q1;
    out.reason = PHX_HIQ_REASON_NOT_ELIGIBLE;
    out.needWaitQ0 = false;
    out.needWaitQ1 = false;
    out.needAcquireMem = false;
    out.needQ0WrapCpuWait = false;
    out.depSeqQ0 = 0ull;
    out.depSeqQ1 = 0ull;

    if (!in.wantHiq || in.hiqMode == 0)
        return out;

    if (!in.q3Ready) {
        out.reason = PHX_HIQ_REASON_Q3_NOT_READY;
        return out;
    }

    const uint64_t effDepQ1 = (in.selfQ1Seq > in.crossDepQ1) ? in.selfQ1Seq : in.crossDepQ1;
    const uint64_t effDepQ0 = (in.selfQ0Seq > in.crossDepQ0) ? in.selfQ0Seq : in.crossDepQ0;
    out.depSeqQ1 = effDepQ1;
    out.depSeqQ0 = effDepQ0;

    // Rule 3a: same-client prior q1 submission still in flight -> route to q1 (hardware FIFO).
    if (in.q1Ready && in.selfQ1Seq > 0ull && !phxHiqSeqDone(in.q1Done, in.selfQ1Seq)) {
        out.target = PHX_HIQ_ROUTE_Q1;
        out.reason = PHX_HIQ_REASON_FB_Q1_SELF;
        return out;
    }

    // Rule 3b: cross-client (or hiq=2 conservative) q1 dependency still in flight -> route to q1.
    if (in.q1Ready && in.crossDepQ1 > 0ull && !phxHiqSeqDone(in.q1Done, in.crossDepQ1)) {
        out.target = PHX_HIQ_ROUTE_Q1;
        out.reason = PHX_HIQ_REASON_FB_Q1_CROSS_DEP;
        return out;
    }

    // All q1 dependencies (both self and cross-client) are guaranteed retired at this point.
    // Rule 5: check independent MEC1 Compute queue q0 dependency.
    if (in.q0Ready && effDepQ0 > 0ull && !phxHiqSeqDone(in.q0Done, effDepQ0)) {
        if (phxHiqSeq32WrapEpoch(in.q0Done, effDepQ0)) {
            if (in.allowQ0CpuWait) {
                out.target = PHX_HIQ_ROUTE_Q3;
                out.reason = PHX_HIQ_REASON_Q0_WRAP_CPU_WAIT;
                out.needQ0WrapCpuWait = true;
                return out;
            }
            // Never emit a broken 32-bit unsigned WAIT_REG_MEM across a 32-bit wrap boundary.
            out.target = PHX_HIQ_ROUTE_Q1;
            out.reason = PHX_HIQ_REASON_FB_Q1_CROSS_DEP;
            return out;
        }
        out.target = PHX_HIQ_ROUTE_Q3;
        out.reason = PHX_HIQ_REASON_Q3_WAIT_Q0;
        out.needWaitQ0 = true;
        out.needWaitQ1 = false;
        out.needAcquireMem = true;
        return out;
    }

    // Zero-wait fast path directly on q3.
    out.target = PHX_HIQ_ROUTE_Q3;
    out.needWaitQ0 = false;
    out.needWaitQ1 = false;
    const bool hadAnyDep = (effDepQ1 > 0ull) || (effDepQ0 > 0ull);
    const bool switchedFromQ1 = (in.selfQ1Seq > 0ull) && (in.selfQ1Seq > in.selfQ3Seq);
    out.needAcquireMem = hadAnyDep || switchedFromQ1;
    out.reason = hadAnyDep ? PHX_HIQ_REASON_Q3_DEP_DONE : PHX_HIQ_REASON_Q3_CLEAN;
    return out;
}

#endif /* PHX_HIQ_ROUTER_CORE_H */
