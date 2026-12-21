//
//  phx_alib_auto_core.h — Pure integer AC/DC auto-ALIB(1) debounce/dedup/wake-sync FSM (build 86).
//  Shared by PhxBringup.cpp (-mno-sse kernel build) and host unit test test_alib_auto_fsm.cpp.
//
#pragma once

#include <stdint.h>

struct PhxAlibDispatch {
    bool run;
    int32_t mode;
    bool isAuto;
    int8_t reqAc;
};

struct PhxAlibAutoFsm {
    static constexpr uint64_t kDebounceNs = 500ull * 1000ull * 1000ull;
    static constexpr uint64_t kRetryBackoffNs = 5000ull * 1000ull * 1000ull;
    static constexpr uint8_t kMinStableSamples = 2u;
    static constexpr uint8_t kMaxRetries = 3u;

    int8_t lastSyncedAc = -1;
    int8_t manualHoldAc = -1;
    int8_t observedAc = -1;
    uint8_t stableSamples = 0u;
    uint64_t observedSinceNs = 0ull;

    bool inFlight = false;
    bool manualQueued = false;
    int32_t manualWant = -1;
    bool autoQueued = false;
    int8_t autoWantAc = -1;

    uint8_t failCount = 0u;
    uint64_t retryAfterNs = 0ull;

    uint32_t autoTriggerCount = 0u;
    uint32_t autoSuccessCount = 0u;
    uint32_t autoFailCount = 0u;

    void resetAll() {
        lastSyncedAc = -1;
        manualHoldAc = -1;
        observedAc = -1;
        stableSamples = 0u;
        observedSinceNs = 0ull;
        inFlight = false;
        manualQueued = false;
        manualWant = -1;
        autoQueued = false;
        autoWantAc = -1;
        failCount = 0u;
        retryAfterNs = 0ull;
        autoTriggerCount = 0u;
        autoSuccessCount = 0u;
        autoFailCount = 0u;
    }

    void onPause() {
        autoQueued = false;
        autoWantAc = -1;
        manualQueued = false;
        manualWant = -1;
    }

    void onWakeReset() {
        lastSyncedAc = -1;
        manualHoldAc = -1;
        observedAc = -1;
        stableSamples = 0u;
        observedSinceNs = 0ull;
        autoQueued = false;
        autoWantAc = -1;
        failCount = 0u;
        retryAfterNs = 0ull;
    }

    void onAutoToggle(bool enabled) {
        if (!enabled) {
            autoQueued = false;
            autoWantAc = -1;
        } else {
            observedAc = -1;
            stableSamples = 0u;
            observedSinceNs = 0ull;
            failCount = 0u;
            retryAfterNs = 0ull;
        }
    }

    bool onSampleAc(uint8_t acinRaw, bool autoEnabled, bool powerActive, bool acadReady, uint64_t nowNs) {
        const int8_t ac = acinRaw ? 1 : 0;
        if (ac != observedAc) {
            observedAc = ac;
            observedSinceNs = nowNs;
            stableSamples = 1u;
            autoQueued = false;
            autoWantAc = -1;
            failCount = 0u;
            retryAfterNs = 0ull;
            if (manualHoldAc != -1 && manualHoldAc != ac)
                manualHoldAc = -1;
            return false;
        }
        if (stableSamples < 255u)
            stableSamples++;

        if (!autoEnabled || !powerActive || !acadReady)
            return false;
        if (stableSamples < kMinStableSamples)
            return false;
        if (nowNs < observedSinceNs || (nowNs - observedSinceNs) < kDebounceNs)
            return false;
        if (ac == lastSyncedAc)
            return false;
        if (manualHoldAc == ac)
            return false;
        if (autoQueued && autoWantAc == ac)
            return false;
        if (failCount >= kMaxRetries)
            return false;
        if (retryAfterNs != 0ull && nowNs < retryAfterNs)
            return false;

        autoQueued = true;
        autoWantAc = ac;
        autoTriggerCount++;
        return !inFlight;
    }

    bool queueManual(int32_t mode) {
        if (mode < 0 || mode > 5)
            return false;
        manualQueued = true;
        manualWant = mode;
        return !inFlight;
    }

    PhxAlibDispatch beginDispatch(bool powerActive) {
        PhxAlibDispatch out{false, -1, false, -1};
        if (!powerActive || inFlight)
            return out;
        if (manualQueued) {
            out.run = true;
            out.mode = manualWant;
            out.isAuto = false;
            out.reqAc = (manualWant == 0) ? 1 : ((manualWant == 1) ? 0 : -1);
            manualQueued = false;
            manualWant = -1;
            inFlight = true;
            return out;
        }
        if (autoQueued) {
            out.run = true;
            out.mode = (autoWantAc == 1) ? 0 : 1;
            out.isAuto = true;
            out.reqAc = autoWantAc;
            autoQueued = false;
            autoWantAc = -1;
            inFlight = true;
            return out;
        }
        return out;
    }

    bool completeDispatch(const PhxAlibDispatch &req, bool succeeded, bool powerActive, uint64_t nowNs) {
        inFlight = false;
        if (req.reqAc == 0 || req.reqAc == 1) {
            if (succeeded) {
                lastSyncedAc = req.reqAc;
                failCount = 0u;
                retryAfterNs = 0ull;
                if (req.isAuto) {
                    autoSuccessCount++;
                    manualHoldAc = -1;
                } else {
                    if (observedAc != -1 && observedAc != req.reqAc)
                        manualHoldAc = observedAc;
                    else
                        manualHoldAc = -1;
                }
            } else if (req.isAuto) {
                autoFailCount++;
                if (failCount < 255u)
                    failCount++;
                retryAfterNs = nowNs + kRetryBackoffNs;
            }
        }
        return powerActive && (manualQueued || autoQueued);
    }
};
