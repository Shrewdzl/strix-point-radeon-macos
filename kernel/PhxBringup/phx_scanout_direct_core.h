//
//  phx_scanout_direct_core.h — Pipe 0 3-slot 5-state ring lease engine for PhxBringup (build 85).
//  Pure C++17 (no IOKit/XNU dependencies) so PhxBringup.kext and host unit tests run identical logic.
//
#ifndef PHX_SCANOUT_DIRECT_CORE_H
#define PHX_SCANOUT_DIRECT_CORE_H

#include "phx_scanout_direct_abi.h"

struct PhxDirectHwSnap {
    uint64_t gopMcBase;
    uint64_t inUseMc;
    uint64_t progMc;
    bool     pending;
    bool     pipe0Ready;
    bool     pipe1Active;
    uint32_t activeWidth;
    uint32_t activeHeight;
    uint32_t activePitch;
    uint64_t activeBytes;
};

struct PhxDirectStatsDelta {
    uint64_t busy;
    uint64_t stale;
    uint64_t staleSuperseded;
    uint64_t reclaims;
};

struct PhxDirectSlot {
    uint32_t state;
    uint32_t surfaceId;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t flags;
    uint64_t bytes;
    uint64_t leaseId;
    uint64_t gfxSeq;
    uint64_t acquireNs;
    uint64_t commitNs;
    int32_t  ownerPid;
    uint32_t reserved;
};

struct PhxScanoutDirectEngine {
    static constexpr uint32_t kSlotCount = PHX_SCANOUT_DIRECT_SLOT_COUNT;
    static constexpr uint32_t kMaxPipe0Sids = 4u;
    static constexpr uint64_t kSlotOff[kSlotCount] = {
        PHX_SCANOUT_P0_SLOT0_OFF,
        PHX_SCANOUT_P0_SLOT1_OFF,
        PHX_SCANOUT_P0_SLOT2_OFF,
    };

    PhxDirectSlot slots[kSlotCount]{};
    uint64_t nextLeaseId{0};
    uint64_t epoch{1};
    uint32_t nextCursor{0};
    uint32_t pipe0Sids[kMaxPipe0Sids]{};

    static void clearSlot(PhxDirectSlot &slot) {
        slot = PhxDirectSlot{};
        slot.state = PHX_SLOT_FREE;
    }

    static bool isHwInUse(uint32_t idx, const PhxDirectHwSnap &hw) {
        if (!hw.pipe0Ready || idx >= kSlotCount)
            return false;
        return (hw.gopMcBase + kSlotOff[idx]) == hw.inUseMc;
    }

    static bool isHwPending(uint32_t idx, const PhxDirectHwSnap &hw) {
        if (!hw.pipe0Ready || idx >= kSlotCount)
            return false;
        const uint64_t slotMc = hw.gopMcBase + kSlotOff[idx];
        if (slotMc == hw.inUseMc)
            return false;
        return slotMc == hw.progMc;
    }

    static bool isHwPinned(uint32_t idx, const PhxDirectHwSnap &hw) {
        return isHwInUse(idx, hw) || isHwPending(idx, hw);
    }

    void notePipe0Sid(uint32_t surfaceId) {
        if (surfaceId == 0u)
            return;
        for (uint32_t idx = 0u; idx < kMaxPipe0Sids; idx++) {
            if (pipe0Sids[idx] == surfaceId) {
                for (uint32_t moveIdx = idx; moveIdx > 0u; moveIdx--)
                    pipe0Sids[moveIdx] = pipe0Sids[moveIdx - 1u];
                pipe0Sids[0] = surfaceId;
                return;
            }
        }
        for (uint32_t shiftIdx = kMaxPipe0Sids - 1u; shiftIdx > 0u; shiftIdx--)
            pipe0Sids[shiftIdx] = pipe0Sids[shiftIdx - 1u];
        pipe0Sids[0] = surfaceId;
    }

    bool isKnownPipe0Sid(uint32_t surfaceId) const {
        if (surfaceId == 0u)
            return false;
        for (uint32_t idx = 0u; idx < kMaxPipe0Sids; idx++) {
            if (pipe0Sids[idx] == surfaceId)
                return true;
        }
        return false;
    }

    void clearPipe0Sids() {
        for (uint32_t idx = 0u; idx < kMaxPipe0Sids; idx++)
            pipe0Sids[idx] = 0u;
    }

    void reconcile(const PhxDirectHwSnap &hw, uint64_t nowNs, PhxDirectStatsDelta &stats) {
        for (uint32_t idx = 0u; idx < kSlotCount; idx++) {
            PhxDirectSlot &slot = slots[idx];
            const bool hwInUseNow = isHwInUse(idx, hw);
            const bool hwPendingNow = isHwPending(idx, hw);
            if (hwInUseNow) {
                if (slot.state == PHX_SLOT_READY)
                    stats.stale++;
                else if (slot.state == PHX_SLOT_WRITING)
                    stats.reclaims++;
                slot.state = PHX_SLOT_SCANNING;
                slot.leaseId = 0ull;
            } else if (hwPendingNow) {
                if (slot.state == PHX_SLOT_READY)
                    stats.stale++;
                else if (slot.state == PHX_SLOT_WRITING)
                    stats.reclaims++;
                slot.state = PHX_SLOT_PENDING_FLIP;
                slot.leaseId = 0ull;
            } else {
                if (slot.state == PHX_SLOT_SCANNING || slot.state == PHX_SLOT_PENDING_FLIP) {
                    clearSlot(slot);
                } else if (slot.state == PHX_SLOT_WRITING) {
                    if (nowNs >= slot.acquireNs && (nowNs - slot.acquireNs) >= PHX_SCANOUT_LEASE_TIMEOUT_NS) {
                        clearSlot(slot);
                        stats.reclaims++;
                    }
                }
            }
        }
    }

    uint32_t invalidateReadyForSid(uint32_t surfaceId, PhxDirectStatsDelta &stats, bool countSuperseded = false) {
        if (surfaceId == 0u)
            return 0u;
        uint32_t dropped = 0u;
        for (uint32_t idx = 0u; idx < kSlotCount; idx++) {
            if (slots[idx].state == PHX_SLOT_READY && slots[idx].surfaceId == surfaceId) {
                clearSlot(slots[idx]);
                if (countSuperseded)
                    stats.staleSuperseded++;
                else
                    stats.stale++;
                dropped++;
            }
        }
        return dropped;
    }

    void acquire(const phxn_scanout_acquire_in &req, int32_t callerPid, bool bindActive, bool directEnabled,
                 const PhxDirectHwSnap &hw, uint64_t nowNs, uint32_t syncMs,
                 phxn_scanout_acquire_out &out, PhxDirectStatsDelta &stats) {
        out = phxn_scanout_acquire_out{};
        out.status = PHX_SD_ACQ_NOT_READY;
        out.slot_idx = PHX_SCANOUT_DIRECT_SLOT_INVALID;
        out.lease_id = 0ull;
        out.epoch = epoch;
        out.sysram_sync_ms = syncMs;
        out.reserved = 0u;

        reconcile(hw, nowNs, stats);
        invalidateReadyForSid(req.surface_id, stats, true);

        if (!directEnabled) {
            out.status = PHX_SD_ACQ_DISABLED;
            return;
        }
        if (!bindActive || !hw.pipe0Ready) {
            out.status = PHX_SD_ACQ_NOT_READY;
            return;
        }
        const uint64_t expectedBytes = static_cast<uint64_t>(req.height) * static_cast<uint64_t>(req.pitch);
        if ((req.flags & PHX_SD_ACQ_F_10BIT) == 0u ||
            req.surface_id == 0u ||
            req.width == 0u || req.height == 0u || req.pitch == 0u ||
            req.bytes == 0ull || req.bytes > PHX_SCANOUT_DIRECT_SLOT_STRIDE ||
            req.bytes != expectedBytes ||
            req.bytes != hw.activeBytes ||
            req.pitch != hw.activePitch ||
            req.width != hw.activeWidth ||
            req.height != hw.activeHeight) {
            out.status = PHX_SD_ACQ_GEOM_MISMATCH;
            return;
        }
        if (hw.pipe1Active && !isKnownPipe0Sid(req.surface_id)) {
            out.status = PHX_SD_ACQ_SURFACE_NOT_PIPE0;
            return;
        }

        uint32_t chosen = PHX_SCANOUT_DIRECT_SLOT_INVALID;
        for (uint32_t step = 0u; step < kSlotCount; step++) {
            const uint32_t cand = (nextCursor + step) % kSlotCount;
            if (slots[cand].state == PHX_SLOT_FREE && !isHwPinned(cand, hw)) {
                chosen = cand;
                break;
            }
        }
        if (chosen == PHX_SCANOUT_DIRECT_SLOT_INVALID) {
            stats.busy++;
            out.status = PHX_SD_ACQ_NO_FREE_SLOT;
            return;
        }

        const uint64_t lease = ++nextLeaseId;
        PhxDirectSlot &slot = slots[chosen];
        slot = PhxDirectSlot{};
        slot.state = PHX_SLOT_WRITING;
        slot.surfaceId = req.surface_id;
        slot.width = req.width;
        slot.height = req.height;
        slot.pitch = req.pitch;
        slot.flags = req.flags;
        slot.bytes = req.bytes;
        slot.leaseId = lease;
        slot.gfxSeq = 0ull;
        slot.acquireNs = nowNs;
        slot.commitNs = 0ull;
        slot.ownerPid = callerPid;
        nextCursor = (chosen + 1u) % kSlotCount;

        out.status = PHX_SD_ACQ_OK;
        out.slot_idx = chosen;
        out.lease_id = lease;
        out.epoch = epoch;
    }

    bool commit(const phxn_scanout_commit_in &req, int32_t callerPid, uint64_t resolvedSeq,
                bool directEnabled, const PhxDirectHwSnap &hw, uint64_t nowNs,
                phxn_scanout_commit_out &out, PhxDirectStatsDelta &stats) {
        out = phxn_scanout_commit_out{};
        out.epoch = epoch;
        reconcile(hw, nowNs, stats);
        if (req.slot_idx >= kSlotCount || req.lease_id == 0ull || req.surface_id == 0u)
            return false;
        PhxDirectSlot &slot = slots[req.slot_idx];
        if (slot.state != PHX_SLOT_WRITING ||
            slot.leaseId != req.lease_id ||
            slot.surfaceId != req.surface_id ||
            slot.ownerPid != callerPid) {
            return false;
        }
        if (!directEnabled || !hw.pipe0Ready || isHwPinned(req.slot_idx, hw)) {
            clearSlot(slot);
            stats.stale++;
            return false;
        }
        for (uint32_t idx = 0u; idx < kSlotCount; idx++) {
            if (idx != req.slot_idx && slots[idx].state == PHX_SLOT_READY && slots[idx].surfaceId == req.surface_id) {
                clearSlot(slots[idx]);
                stats.stale++;
            }
        }
        const uint64_t stamped = (req.gfx_seq != 0ull) ? req.gfx_seq : resolvedSeq;
        slot.state = PHX_SLOT_READY;
        slot.gfxSeq = stamped;
        slot.commitNs = nowNs;
        out.stamped_seq = stamped;
        out.epoch = epoch;
        return true;
    }

    bool commitFast(const phxn_scanout_commit_in &req, int32_t callerPid, uint64_t resolvedSeq,
                    bool directEnabled, bool pipe0ReadySoft, bool slotPinnedSoft,
                    uint64_t nowNs, phxn_scanout_commit_out &out, PhxDirectStatsDelta &stats) {
        out = phxn_scanout_commit_out{};
        out.epoch = epoch;
        if (req.slot_idx >= kSlotCount || req.lease_id == 0ull || req.surface_id == 0u)
            return false;
        PhxDirectSlot &slot = slots[req.slot_idx];
        if (slot.state == PHX_SLOT_WRITING &&
            nowNs >= slot.acquireNs &&
            (nowNs - slot.acquireNs) >= PHX_SCANOUT_LEASE_TIMEOUT_NS) {
            clearSlot(slot);
            stats.reclaims++;
            return false;
        }
        if (slot.state != PHX_SLOT_WRITING ||
            slot.leaseId != req.lease_id ||
            slot.surfaceId != req.surface_id ||
            slot.ownerPid != callerPid) {
            return false;
        }
        if (!directEnabled || !pipe0ReadySoft || slotPinnedSoft) {
            clearSlot(slot);
            stats.stale++;
            return false;
        }
        for (uint32_t idx = 0u; idx < kSlotCount; idx++) {
            if (idx != req.slot_idx && slots[idx].state == PHX_SLOT_READY && slots[idx].surfaceId == req.surface_id) {
                clearSlot(slots[idx]);
                stats.stale++;
            }
        }
        const uint64_t stamped = (req.gfx_seq != 0ull) ? req.gfx_seq : resolvedSeq;
        slot.state = PHX_SLOT_READY;
        slot.gfxSeq = stamped;
        slot.commitNs = nowNs;
        out.stamped_seq = stamped;
        out.epoch = epoch;
        return true;
    }

    void abort(const phxn_scanout_abort_in &req, int32_t callerPid,
               const PhxDirectHwSnap &hw, uint64_t nowNs, PhxDirectStatsDelta &stats) {
        reconcile(hw, nowNs, stats);
        if ((req.flags & PHX_SD_ABORT_F_DROP_LEASE) != 0u && req.lease_id != 0ull) {
            if (req.slot_idx < kSlotCount) {
                PhxDirectSlot &slot = slots[req.slot_idx];
                if (slot.state == PHX_SLOT_WRITING &&
                    slot.leaseId == req.lease_id &&
                    (callerPid <= 0 || slot.ownerPid == callerPid)) {
                    clearSlot(slot);
                }
            } else {
                for (uint32_t idx = 0u; idx < kSlotCount; idx++) {
                    PhxDirectSlot &slot = slots[idx];
                    if (slot.state == PHX_SLOT_WRITING &&
                        slot.leaseId == req.lease_id &&
                        (callerPid <= 0 || slot.ownerPid == callerPid)) {
                        clearSlot(slot);
                        break;
                    }
                }
            }
        }
        if ((req.flags & PHX_SD_ABORT_F_INVALIDATE_SID) != 0u && req.surface_id != 0u)
            invalidateReadyForSid(req.surface_id, stats);
    }

    uint32_t findReadySlot(uint32_t surfaceId, uint32_t width, uint32_t height,
                           uint32_t pitch, uint64_t bytes) const {
        uint32_t best = PHX_SCANOUT_DIRECT_SLOT_INVALID;
        uint64_t bestLease = 0ull;
        for (uint32_t idx = 0u; idx < kSlotCount; idx++) {
            const PhxDirectSlot &slot = slots[idx];
            if (slot.state == PHX_SLOT_READY &&
                slot.surfaceId == surfaceId &&
                slot.width == width &&
                slot.height == height &&
                slot.pitch == pitch &&
                slot.bytes == bytes &&
                (slot.flags & PHX_SD_ACQ_F_10BIT) != 0u) {
                if (best == PHX_SCANOUT_DIRECT_SLOT_INVALID || slot.leaseId > bestLease) {
                    best = idx;
                    bestLease = slot.leaseId;
                }
            }
        }
        return best;
    }

    bool hasWritingSlot(uint32_t surfaceId) const {
        if (surfaceId == 0u)
            return false;
        for (uint32_t idx = 0u; idx < kSlotCount; idx++) {
            if (slots[idx].state == PHX_SLOT_WRITING && slots[idx].surfaceId == surfaceId)
                return true;
        }
        return false;
    }

    void markPendingFlip(uint32_t slotIdx) {
        if (slotIdx >= kSlotCount)
            return;
        for (uint32_t idx = 0u; idx < kSlotCount; idx++) {
            if (idx != slotIdx && slots[idx].state == PHX_SLOT_PENDING_FLIP)
                clearSlot(slots[idx]);
        }
        slots[slotIdx].state = PHX_SLOT_PENDING_FLIP;
        slots[slotIdx].leaseId = 0ull;
    }

    void noteExternalFlip(uint32_t slotIdx, PhxDirectStatsDelta &stats) {
        if (slotIdx >= kSlotCount)
            return;
        for (uint32_t idx = 0u; idx < kSlotCount; idx++) {
            if (idx != slotIdx && slots[idx].state == PHX_SLOT_PENDING_FLIP)
                clearSlot(slots[idx]);
        }
        if (slots[slotIdx].state == PHX_SLOT_READY)
            stats.stale++;
        else if (slots[slotIdx].state == PHX_SLOT_WRITING)
            stats.reclaims++;
        clearSlot(slots[slotIdx]);
        slots[slotIdx].state = PHX_SLOT_PENDING_FLIP;
    }

    void onDisable(const PhxDirectHwSnap &hw, uint64_t nowNs, PhxDirectStatsDelta &stats) {
        reconcile(hw, nowNs, stats);
        epoch++;
        for (uint32_t idx = 0u; idx < kSlotCount; idx++) {
            if (slots[idx].state == PHX_SLOT_READY) {
                clearSlot(slots[idx]);
                stats.stale++;
            }
        }
    }

    void onResetAll(bool clearSids, PhxDirectStatsDelta &stats) {
        epoch++;
        for (uint32_t idx = 0u; idx < kSlotCount; idx++) {
            if (slots[idx].state == PHX_SLOT_READY)
                stats.stale++;
            else if (slots[idx].state == PHX_SLOT_WRITING)
                stats.reclaims++;
            clearSlot(slots[idx]);
        }
        nextCursor = 0u;
        if (clearSids)
            clearPipe0Sids();
    }

    void onClientExit(int32_t pid, PhxDirectStatsDelta &stats) {
        if (pid <= 0)
            return;
        for (uint32_t idx = 0u; idx < kSlotCount; idx++) {
            if (slots[idx].ownerPid == pid) {
                if (slots[idx].state == PHX_SLOT_WRITING) {
                    clearSlot(slots[idx]);
                    stats.reclaims++;
                } else if (slots[idx].state == PHX_SLOT_READY) {
                    clearSlot(slots[idx]);
                    stats.stale++;
                }
            }
        }
    }
};

#endif /* PHX_SCANOUT_DIRECT_CORE_H */
