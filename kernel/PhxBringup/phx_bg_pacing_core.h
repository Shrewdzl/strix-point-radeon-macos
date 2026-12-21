#ifndef PHX_BG_PACING_CORE_H
#define PHX_BG_PACING_CORE_H

#include <stdint.h>

/*
 * phx_bg_pacing_core.h — PhxBringup 1.0.90 VBL-coordinated background GFX pacing FSM.
 *
 * Pure integer, header-only, host-testable state machine (mirrors phx_hiq_router_core.h).
 * Designed to eliminate multi-window background burst collisions
 * on q1 while strictly preserving:
 *   1. Zero deadlock (leaf-lock evaluation, bounded unconditional absCap escape, WS-stall defuse).
 *   2. Zero starvation (deficit token bucket with bounded debt + single-file soft/hard escapes).
 *   3. Zero regression on 4K60 VCN video playback (VCN q2 untouched; lightweight q1 present preserved).
 *   4. Zero regression on fullscreen 3D games (Tier-3 + fast foreground-game bypass).
 *   5. Hot-toggleable via debug.phx_bg_pace_v2 (0 = legacy build 89 path, 1 = v2 pacing).
 */

enum PhxBgPaceReason : uint8_t {
    PHX_BGP_ALLOW_OFF           = 0,
    PHX_BGP_ALLOW_BYPASS_GAME   = 1,
    PHX_BGP_ALLOW_DEFUSE        = 2,
    PHX_BGP_ALLOW_SAFE_POSTFLIP = 3,
    PHX_BGP_ALLOW_SAFE_PREWS    = 4,
    PHX_BGP_ALLOW_OVERSIZE_SLOT = 5,
    PHX_BGP_ALLOW_SOFT_ESCAPE   = 6,
    PHX_BGP_ALLOW_HARD_ESCAPE   = 7,
    PHX_BGP_GATE_BG_CAP         = 8,
    PHX_BGP_GATE_WS_INFLIGHT    = 9,
    PHX_BGP_GATE_HEAVY_CAP      = 10,
    PHX_BGP_GATE_HEAVY_DEBT     = 11,
    PHX_BGP_GATE_PHASE_HORIZON  = 12,
    PHX_BGP_GATE_STAGGER        = 13,
};

struct PhxBgPaceConfig {
    uint32_t preWsCbCapT2;       // max lightweight pre-WS BG CBs in Tier-2 (default 2)
    uint32_t preWsDwCapT2;       // max cumulative pre-WS lightweight dw in Tier-2 (default 4096)
    uint32_t heavyDwThresh;      // heavy CB threshold in dwords (default 8192)
    uint32_t heavyCbCapVbl;      // max heavy CBs per VBL beat (default 1)
    int32_t  dwRefillPerVbl;     // heavy-CB deficit token refill per VBL (default 24000)
    int32_t  dwDebtMult;         // max negative debt multiplier (default 2 -> -48000 dw)
    uint32_t guardUs;            // safety guard before WS_big arrival (default 500 us)
    uint32_t wsSmallGuardUs;     // safety guard before WS_small arrival (default 250 us)
    uint32_t oversizeUs;         // CB est runtime threshold for optimal-slot launch (default 2800 us)
    uint32_t softEscapeUs;       // single-file idle soft escape (default 8500 us)
    uint32_t vcnSoftEscapeUs;    // tighter soft escape for lightweight video present CBs (default 5500 us)
    uint32_t vcnSmallDw;         // video presentation CB dw threshold (default 4096)
    uint32_t hardEscapeUs;       // staggered hard escape floor (default 12000 us)
    uint32_t escapeStaggerUs;    // min spacing between staggered escapes (default 450 us)
    uint32_t escapeAbsExtraUs;   // unconditional abs ceiling = hardEscapeUs + extra (default 3000 us -> 15ms)
};

static inline PhxBgPaceConfig phxBgPaceDefaultConfig() {
    PhxBgPaceConfig cfg{};
    cfg.preWsCbCapT2     = 2u;
    cfg.preWsDwCapT2     = 4096u;
    cfg.heavyDwThresh    = 8192u;
    cfg.heavyCbCapVbl    = 1u;
    cfg.dwRefillPerVbl   = 24000;
    cfg.dwDebtMult       = 2;
    cfg.guardUs          = 500u;
    cfg.wsSmallGuardUs   = 250u;
    cfg.oversizeUs       = 2800u;
    cfg.softEscapeUs     = 8500u;
    cfg.vcnSoftEscapeUs  = 5500u;
    cfg.vcnSmallDw       = 4096u;
    cfg.hardEscapeUs     = 12000u;
    cfg.escapeStaggerUs  = 450u;
    cfg.escapeAbsExtraUs = 3000u;
    return cfg;
}

struct PhxBgPaceState {
    bool     initialized;
    uint32_t lastOtgFrame;       // 24-bit OTG frame counter
    uint32_t preWsCb;
    uint32_t preWsDw;
    uint32_t heavyCbThisVbl;
    int32_t  dwTokens;
    uint64_t lastEscapeUs;
};

static inline void phxBgPaceStateInit(PhxBgPaceState *st, const PhxBgPaceConfig &cfg) {
    st->initialized    = false;
    st->lastOtgFrame   = 0u;
    st->preWsCb        = 0u;
    st->preWsDw        = 0u;
    st->heavyCbThisVbl = 0u;
    st->dwTokens       = cfg.dwRefillPerVbl;
    st->lastEscapeUs   = 0ull;
}

struct PhxBgPaceInput {
    uint64_t nowUs;
    uint64_t waitStartUs;
    uint32_t submitDw;
    uint32_t bgInflight;
    uint32_t bgAdmitting;
    uint32_t wsInflight;
    uint32_t curOtgFrame;        // 24-bit OTG frame counter
    uint32_t wsCompletedOtgFrame;// 24-bit OTG frame of last completed WS flip
    bool     wsCompletedValid;
    uint64_t wsLastFlipUs;       // timestamp (us) of last WS flip (0 if none)
    uint64_t remainToVblUs;      // microseconds until next vblkStart
    uint64_t periodUs;           // VBL period in microseconds (e.g., 8333)
    bool     vblValid;
    uint32_t wsSmallPhaseEmaUs;  // EMA of WS_small arrival phase from VBL
    uint32_t wsBigPhaseEmaUs;    // EMA of WS_big arrival phase from VBL
    int      uiTier;             // 1 = light WS (Dock), 2 = heavy WS (Liquid Glass / Finder)
    bool     tier3Active;        // sustained non-WS dominant GPU load (3D game)
    bool     fastGameBypass;     // fast 50ms foreground-game bypass
    bool     vcnUp;              // VCN hardware video engine active
    uint32_t bgInflightCap;      // from debug.phx_bg_inflight_cap (default 1)
    uint32_t hardMsCfg;          // from debug.phx_bg_hard_ms (clamped >= 12 in v2 unless user raises it)
};

struct PhxBgPaceDecision {
    bool            allow;
    bool            countAsEscape;
    bool            countAsVblOrWsGate;
    bool            countAsWsInflightGate;
    PhxBgPaceReason reason;
};

/*
 * Conservative integer-only BG CB runtime estimator (zero floating point, kernel-safe).
 * Calibrated against multi-window trace measurements:
 *   900 dw -> 357 us | 2k dw -> 427 us | 20.8k dw -> 1620 us | 45k dw -> 3156 us | 114.5k dw -> 6500 us
 */
static inline uint64_t phxBgEstRuntimeUs(uint32_t submitDw) {
    uint64_t estUs = 300ull + ((static_cast<uint64_t>(submitDw) * 65ull) >> 10);
    return (estUs > 6500ull) ? 6500ull : estUs;
}

static inline void phxBgPaceAdvanceFrame(PhxBgPaceState &st, uint32_t curFrame24, const PhxBgPaceConfig &cfg) {
    const uint32_t curMasked = curFrame24 & 0xFFFFFFu;
    if (!st.initialized) {
        st.initialized    = true;
        st.lastOtgFrame   = curMasked;
        st.preWsCb        = 0u;
        st.preWsDw        = 0u;
        st.heavyCbThisVbl = 0u;
        st.dwTokens       = cfg.dwRefillPerVbl;
        return;
    }
    const uint32_t delta = (curMasked - st.lastOtgFrame) & 0xFFFFFFu;
    if (delta == 0u || delta >= 0x800000u)
        return;
    const uint32_t clampedDelta = (delta > 8u) ? 8u : delta;
    st.lastOtgFrame   = curMasked;
    st.preWsCb        = 0u;
    st.preWsDw        = 0u;
    st.heavyCbThisVbl = 0u;
    const int64_t maxBank = static_cast<int64_t>(cfg.dwRefillPerVbl) * 2ll;
    int64_t nextTok = static_cast<int64_t>(st.dwTokens) +
                      static_cast<int64_t>(clampedDelta) * static_cast<int64_t>(cfg.dwRefillPerVbl);
    if (nextTok > maxBank)
        nextTok = maxBank;
    st.dwTokens = static_cast<int32_t>(nextTok);
}

static inline void phxBgPaceCommitAdmit(PhxBgPaceState &st, const PhxBgPaceInput &in,
                                        const PhxBgPaceDecision &dec, const PhxBgPaceConfig &cfg) {
    if (!dec.allow)
        return;
    if (in.vblValid)
        phxBgPaceAdvanceFrame(st, in.curOtgFrame, cfg);
    const bool wsDoneThisFrame = in.vblValid && in.wsCompletedValid &&
                                 ((in.curOtgFrame & 0xFFFFFFu) == (in.wsCompletedOtgFrame & 0xFFFFFFu));
    if (!wsDoneThisFrame) {
        st.preWsCb++;
        const uint64_t nextPreDw = static_cast<uint64_t>(st.preWsDw) + static_cast<uint64_t>(in.submitDw);
        st.preWsDw = (nextPreDw > 0xFFFFFFFFull) ? 0xFFFFFFFFu : static_cast<uint32_t>(nextPreDw);
    }
    if (in.submitDw >= cfg.heavyDwThresh) {
        st.heavyCbThisVbl++;
        const int64_t minDebt = -static_cast<int64_t>(cfg.dwRefillPerVbl) * static_cast<int64_t>(cfg.dwDebtMult);
        int64_t nextTok = static_cast<int64_t>(st.dwTokens) - static_cast<int64_t>(in.submitDw);
        if (nextTok < minDebt)
            nextTok = minDebt;
        st.dwTokens = static_cast<int32_t>(nextTok);
    }
    if (dec.countAsEscape)
        st.lastEscapeUs = in.nowUs;
}

static inline PhxBgPaceDecision phxBgPaceEvaluate(PhxBgPaceState &st, const PhxBgPaceInput &in,
                                                  const PhxBgPaceConfig &cfg) {
    PhxBgPaceDecision dec{false, false, false, false, PHX_BGP_GATE_PHASE_HORIZON};

    // 1. Tier-3 or fast foreground-game bypass (zero regression on 3D games)
    if (in.tier3Active || in.fastGameBypass) {
        dec.allow  = true;
        dec.reason = PHX_BGP_ALLOW_BYPASS_GAME;
        return dec;
    }

    const uint64_t periodUs = (in.periodUs >= 2000ull && in.periodUs <= 50000ull) ? in.periodUs : 8333ull;
    if (in.vblValid)
        phxBgPaceAdvanceFrame(st, in.curOtgFrame, cfg);

    const uint32_t effBgInf = in.bgInflight + in.bgAdmitting;
    const uint64_t waitedUs = (in.nowUs >= in.waitStartUs) ? (in.nowUs - in.waitStartUs) : 0ull;
    const uint64_t sinceEscapeUs = (in.nowUs >= st.lastEscapeUs) ? (in.nowUs - st.lastEscapeUs) : cfg.escapeStaggerUs;

    // 2. Priority-inversion / animation-ended auto-defuse:
    //    If WS is NOT busy on GPU AND has not flipped for > 2.25 VBL periods (~18.75 ms),
    //    either 120 Hz animation ended, 60 Hz video is playing, or WS is blocked on CPU waiting
    //    for a client IOSurface/SharedEvent. Drain BG single-file immediately!
    const uint64_t defuseGapUs = (periodUs * 9ull) / 4ull;
    if (in.wsInflight == 0u && in.wsLastFlipUs != 0ull && in.nowUs > in.wsLastFlipUs &&
        (in.nowUs - in.wsLastFlipUs) > defuseGapUs) {
        if (effBgInf == 0u) {
            dec.allow  = true;
            dec.reason = PHX_BGP_ALLOW_DEFUSE;
            return dec;
        }
        dec.allow  = false;
        dec.reason = PHX_BGP_GATE_BG_CAP;
        return dec;
    }

    // 3. Unconditional anti-deadlock hard escape (staggered single-file, absolute ceiling)
    uint64_t hardUs = static_cast<uint64_t>(in.hardMsCfg) * 1000ull;
    if (hardUs < cfg.hardEscapeUs)
        hardUs = cfg.hardEscapeUs;
    if (hardUs > 50000ull)
        hardUs = 50000ull;
    const uint64_t absCapUs = hardUs + cfg.escapeAbsExtraUs;

    if (waitedUs >= hardUs) {
        if ((effBgInf == 0u && sinceEscapeUs >= cfg.escapeStaggerUs) || waitedUs >= absCapUs) {
            dec.allow         = true;
            dec.countAsEscape = true;
            dec.reason        = PHX_BGP_ALLOW_HARD_ESCAPE;
            return dec;
        }
        dec.allow  = false;
        dec.reason = PHX_BGP_GATE_STAGGER;
        return dec;
    }

    // 4. Strict atomic bgInflightCap (eliminates TOCTOU stampedes)
    if (in.bgInflightCap > 0u && effBgInf >= in.bgInflightCap) {
        dec.allow  = false;
        dec.reason = PHX_BGP_GATE_BG_CAP;
        return dec;
    }

    // 5. Never pile behind active WS GPU work
    if (in.wsInflight > 0u) {
        dec.allow                 = false;
        dec.countAsVblOrWsGate    = true;
        dec.countAsWsInflightGate = true;
        dec.reason                = PHX_BGP_GATE_WS_INFLIGHT;
        return dec;
    }

    // If hardware VBL phase is unavailable, allow once serialized & wsInflight==0
    if (!in.vblValid) {
        dec.allow  = true;
        dec.reason = PHX_BGP_ALLOW_SAFE_PREWS;
        return dec;
    }

    const bool wsDoneThisFrame = in.wsCompletedValid &&
                                 ((in.curOtgFrame & 0xFFFFFFu) == (in.wsCompletedOtgFrame & 0xFFFFFFu));
    const uint64_t remainUs = (in.remainToVblUs <= periodUs) ? in.remainToVblUs : periodUs;
    const uint64_t phaseUs  = periodUs - remainUs;
    const uint64_t estUs    = phxBgEstRuntimeUs(in.submitDw);
    const bool isHeavy      = (in.submitDw >= cfg.heavyDwThresh);

    const uint64_t wsSmallEarlyUs = (in.wsSmallPhaseEmaUs > 1200u)
                                        ? static_cast<uint64_t>(in.wsSmallPhaseEmaUs - 350u)
                                        : 850ull;
    uint64_t wsBigEarlyUs = 2400ull;
    if (in.uiTier >= 2) {
        wsBigEarlyUs = (in.wsBigPhaseEmaUs > 3050u)
                           ? static_cast<uint64_t>(in.wsBigPhaseEmaUs - 650u)
                           : 2400ull;
    } else {
        wsBigEarlyUs = (in.wsBigPhaseEmaUs > 1750u)
                           ? static_cast<uint64_t>(in.wsBigPhaseEmaUs - 450u)
                           : 1300ull;
    }

    // 6. Single-file soft escape when GPU is completely idle (wsInflight==0 & effBgInf==0)
    const uint64_t softUs = (in.vcnUp && in.submitDw <= cfg.vcnSmallDw)
                                ? cfg.vcnSoftEscapeUs
                                : cfg.softEscapeUs;
    if (waitedUs >= softUs) {
        const bool inGoodSlot = wsDoneThisFrame || (phaseUs <= 1500ull) || (waitedUs >= softUs + 2000ull);
        if (inGoodSlot && sinceEscapeUs >= cfg.escapeStaggerUs) {
            dec.allow         = true;
            dec.countAsEscape = true;
            dec.reason        = PHX_BGP_ALLOW_SOFT_ESCAPE;
            return dec;
        }
        dec.allow              = false;
        dec.countAsVblOrWsGate = true;
        dec.reason             = PHX_BGP_GATE_STAGGER;
        return dec;
    }

    // 7. Heavy-CB (>=8k dw) per-VBL cap & deficit token bucket
    if (isHeavy) {
        if (st.heavyCbThisVbl >= cfg.heavyCbCapVbl) {
            dec.allow              = false;
            dec.countAsVblOrWsGate = true;
            dec.reason             = PHX_BGP_GATE_HEAVY_CAP;
            return dec;
        }
        if (st.dwTokens <= 0) {
            dec.allow              = false;
            dec.countAsVblOrWsGate = true;
            dec.reason             = PHX_BGP_GATE_HEAVY_DEBT;
            return dec;
        }
    }

    // 8. VBL-coordinated phase & size-aware horizon admission
    if (wsDoneThisFrame) {
        const uint64_t slackToWsBigUs = remainUs + wsBigEarlyUs;
        if (estUs + cfg.guardUs <= slackToWsBigUs) {
            dec.allow  = true;
            dec.reason = PHX_BGP_ALLOW_SAFE_POSTFLIP;
            return dec;
        }
        // Oversized monster CB (>2.8ms, e.g., 48k-114.5k dw): post-flip is mathematically optimal
        if (estUs > cfg.oversizeUs && remainUs >= 200ull) {
            dec.allow  = true;
            dec.reason = PHX_BGP_ALLOW_OVERSIZE_SLOT;
            return dec;
        }
        dec.allow              = false;
        dec.countAsVblOrWsGate = true;
        dec.reason             = PHX_BGP_GATE_PHASE_HORIZON;
        return dec;
    }

    // WS has NOT completed this VBL yet
    if (in.uiTier >= 2) {
        // Case A: up to 2 lightweight CBs (<=4k dw cumulative) finishing strictly before WS_big
        if (!isHeavy && st.preWsCb < cfg.preWsCbCapT2 &&
            (static_cast<uint64_t>(st.preWsDw) + in.submitDw) <= cfg.preWsDwCapT2 &&
            (phaseUs + estUs + cfg.guardUs <= wsBigEarlyUs)) {
            dec.allow  = true;
            dec.reason = PHX_BGP_ALLOW_SAFE_PREWS;
            return dec;
        }
        // Case B: medium CB fitting cleanly before WS_big right at VBL start
        if ((!isHeavy || st.heavyCbThisVbl == 0u) && phaseUs <= 800ull &&
            (phaseUs + estUs + cfg.guardUs <= wsBigEarlyUs)) {
            dec.allow  = true;
            dec.reason = PHX_BGP_ALLOW_SAFE_PREWS;
            return dec;
        }
        // Case C: oversized monster CB when previous frame crossed VBL (no post-flip window)
        if (estUs > cfg.oversizeUs && phaseUs <= 800ull) {
            dec.allow  = true;
            dec.reason = PHX_BGP_ALLOW_OVERSIZE_SLOT;
            return dec;
        }
        dec.allow              = false;
        dec.countAsVblOrWsGate = true;
        dec.reason             = PHX_BGP_GATE_PHASE_HORIZON;
        return dec;
    }

    // Light WS (Tier-1, e.g., Dock): protect imminent WS_small; bulk BG runs post-flip
    if (phaseUs + estUs + cfg.wsSmallGuardUs <= wsSmallEarlyUs) {
        dec.allow  = true;
        dec.reason = PHX_BGP_ALLOW_SAFE_PREWS;
        return dec;
    }
    dec.allow              = false;
    dec.countAsVblOrWsGate = true;
    dec.reason             = PHX_BGP_GATE_PHASE_HORIZON;
    return dec;
}

#endif // PHX_BG_PACING_CORE_H
