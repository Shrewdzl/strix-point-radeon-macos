#include "../include/StrixAMDFB.hpp"
#include "../include/StrixHdrToneMap.h"
#include "../include/StrixPqMath109.h"
#include "../include/StrixPipeColor.h"

// Pipe colour state (allocated on the first strixSetPipeColor from PhxAccel).
struct StrixPipeColorState {
    StrixPipeColorV1 cur;                 // the whole state PhxAccel sent last
    StrixPipeColor::Decision dec;
    StrixPipeColor::GamcorPlan plan;
    uint32_t loadedHash;                  // FNV-1a of the LUT whose plan sits in the GAMCOR RAM selected last
    bool loaded;                          // GAMCOR selected with that plan
    bool active;                          // a pipe colour has been received
    uint32_t gamutWords[6];
    uint32_t gamcorCtrl;
};
static uint32_t spcLutHash(const int32_t lut[3][256])
{
    uint32_t h = 2166136261u;
    const uint8_t *p = reinterpret_cast<const uint8_t *>(lut);
    for (size_t i = 0; i < sizeof(int32_t) * 3u * 256u; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}
// Without HDR signalling the panel caps at its SDR peak whatever the DPCD backlight says (measured 2026-11-08),
// so HDR mode holds the backlight there and the tone map (include/StrixHdrToneMap.h) is built for that peak.
static constexpr uint32_t kHdrModeMillinits = DCN35::OLED_MAX_SDR_MILLINITS;
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <mach/vm_param.h>
#include <IOKit/IOPlatformExpert.h>

// 1.5.1: the panel powers up at a fixed 150 nits and corebrightnessd restores only its own slider model at boot,
// never the hardware (on a real Mac the firmware has already applied the saved level). Keep the user's SDR level in
// NVRAM, written 2 s after the slider settles, and put it back on the panel at start.
static const char kSdrNvramKey[] = "strix-sdr-millinits";
static constexpr uint32_t kSdrPersistDelayMs = 2000;
static thread_call_t gSdrPersistCall = nullptr;
static uint32_t      gSdrPersistedMillinits = 0;

// ============================================================================
// Pure Integer Math Helpers (No SSE / Floating Point in XNU Kernel!)
// ============================================================================
namespace {

static uint32_t isqrt64(uint64_t n)
{
    if (n == 0) return 0;
    uint64_t x = n;
    uint64_t y = (x + 1ULL) >> 1;
    while (y < x) {
        x = y;
        y = (x + n / x) >> 1;
    }
    return (uint32_t)x;
}

// Perceptual 0..1024 slider -> Millinits (4,000..496,000) quadratic curve
// Never returns 0 so dragging the slider to 0% stays at 4.0 nits instead of blacking out the screen.
static uint32_t levelToMillinits(uint32_t level)
{
    if (level == 0) return DCN35::OLED_MIN_MILLINITS;
    if (level >= (uint32_t)StrixBacklightHandler::kMaxBrightnessLevel) {
        return DCN35::OLED_MAX_SDR_MILLINITS;
    }
    uint64_t span = DCN35::OLED_MAX_SDR_MILLINITS - DCN35::OLED_MIN_MILLINITS; // 492,000
    uint64_t denom = (uint64_t)StrixBacklightHandler::kMaxBrightnessLevel *
                     (uint64_t)StrixBacklightHandler::kMaxBrightnessLevel;     // 1,048,576
    return DCN35::OLED_MIN_MILLINITS + (uint32_t)((span * level * level + denom / 2) / denom);
}

// Millinits (4,000..496,000) -> Perceptual 0..1024 slider
static uint32_t millinitsToLevel(uint32_t mn)
{
    if (mn <= DCN35::OLED_MIN_MILLINITS) return 1;
    if (mn >= DCN35::OLED_MAX_SDR_MILLINITS) return StrixBacklightHandler::kMaxBrightnessLevel;
    uint64_t span = DCN35::OLED_MAX_SDR_MILLINITS - DCN35::OLED_MIN_MILLINITS;
    uint64_t scaled = ((uint64_t)(mn - DCN35::OLED_MIN_MILLINITS) * 1048576ULL) / span;
    uint32_t lv = isqrt64(scaled);
    if (lv < 1) lv = 1;
    if (lv > (uint32_t)StrixBacklightHandler::kMaxBrightnessLevel) {
        lv = StrixBacklightHandler::kMaxBrightnessLevel;
    }
    return lv;
}

// Millinits <-> Linear 0..65535 (used by macOS 15 CoreBrightness DSDevice / CoreDisplay EDR)
// 1.0.5: the linear domain spans the panel's full HDR range (4..1107 nits) instead of the SDR
// range. The user slider (brightness 0..1024) still tops out at 496 nits, so SDR never exceeds
// the factory SDR peak, but CoreDisplay's EDR backlight boost (linear = sdrLinear * headroom)
// can now drive the TCON up to its 1107-nit HDR peak. CurrentHeadroom = 1/linear therefore
// reports the real physical headroom (e.g. 1107/164 = 6.75x at 164-nit SDR).
#ifdef STRIX_LINEAR_SDR_ONLY   // rollback build: 1.0.4 behaviour (linear 65535 == 496 nits)
static constexpr uint32_t kLinearMaxMillinits = DCN35::OLED_MAX_SDR_MILLINITS;
#else
static constexpr uint32_t kLinearMaxMillinits = DCN35::OLED_MAX_HDR_MILLINITS;
#endif

static uint32_t linearToMillinits(uint32_t lin)
{
    (void)kLinearMaxMillinits;
    return StrixPq109::linearToMillinits(lin);
}

static uint32_t millinitsToLinear(uint32_t mn)
{
    return StrixPq109::millinitsToLinear(mn);
}

static uint32_t linearToMillinitsScaled(uint32_t linVal, bool hdrScale)
{
    if (hdrScale) return linearToMillinits(linVal);
    if (linVal == 0U) return 0U;
    if (linVal >= (uint32_t)StrixBacklightHandler::kMaxLinearLevel) {
        return DCN35::OLED_MAX_SDR_MILLINITS;
    }
    uint32_t scaledMn = (uint32_t)(((uint64_t)linVal * (uint64_t)DCN35::OLED_MAX_SDR_MILLINITS + 32767ULL) /
                                   (uint64_t)StrixBacklightHandler::kMaxLinearLevel);
    if (scaledMn < DCN35::OLED_MIN_MILLINITS) scaledMn = DCN35::OLED_MIN_MILLINITS;
    return scaledMn;
}

static uint32_t millinitsToLinearScaled(uint32_t mnVal, bool hdrScale)
{
    if (hdrScale) return millinitsToLinear(mnVal);
    if (mnVal == 0U) return 0U;
    if (mnVal >= DCN35::OLED_MAX_SDR_MILLINITS) {
        return (uint32_t)StrixBacklightHandler::kMaxLinearLevel;
    }
    uint32_t linVal = (uint32_t)(((uint64_t)mnVal * (uint64_t)StrixBacklightHandler::kMaxLinearLevel +
                                  (uint64_t)(DCN35::OLED_MAX_SDR_MILLINITS / 2U)) /
                                 (uint64_t)DCN35::OLED_MAX_SDR_MILLINITS);
    if (linVal < 1U) linVal = 1U;
    return linVal;
}

static uint32_t minUsableLinearForScale(bool hdrScale)
{
    if (hdrScale) return (uint32_t)StrixBacklightHandler::kMinUsableLinearLevel;
    return millinitsToLinearScaled(DCN35::OLED_MIN_MILLINITS, false);
}

static bool edidBlockChecksumOk(const uint8_t blockData[128])
{
    uint32_t byteSum = 0U;
    for (uint32_t byteIdx = 0U; byteIdx < 128U; byteIdx++) {
        byteSum += blockData[byteIdx];
    }
    return (byteSum & 0xffU) == 0U;
}

static uint32_t snapStandardMilliHz(uint32_t rawMilliHz)
{
    static const uint32_t kStandardRates[11] = {
        48000U, 50000U, 60000U, 75000U, 90000U, 100000U,
        120000U, 144000U, 165000U, 200000U, 240000U
    };
    for (uint32_t rateIdx = 0U; rateIdx < 11U; rateIdx++) {
        uint32_t targetRate = kStandardRates[rateIdx];
        uint32_t tolMilliHz = targetRate / 160U;
        if (rawMilliHz + tolMilliHz >= targetRate && rawMilliHz <= targetRate + tolMilliHz) {
            return targetRate;
        }
    }
    return rawMilliHz;
}

static const char *backlightBackendName(StrixAMDFB::BacklightBackend backendKind)
{
    switch (backendKind) {
        case StrixAMDFB::kBacklightSamsungMillinits:
            return "oled-dpcd";
        case StrixAMDFB::kBacklightVesaAux:
            return "vesa-edp-aux";
        case StrixAMDFB::kBacklightDcnPwm:
            return "dcn-pwm";
        default:
            return "none";
    }
}

static StrixAMDFB *gActiveStrixFB = nullptr;
static int         gStrixXdrSysctlVal = 0;
static bool        gStrixSysctlRegistered = false;

static void strixSdrPersistThunk(thread_call_param_t p0, thread_call_param_t)
{
    StrixAMDFB *fb = (StrixAMDFB *)p0;
    fb->persistSdrMillinits();
    fb->release();
}
// HDR mode policy (sysctl debug.strix_hdr_tonemap):
//   4 (default) = 1.6.0 Route-B always-on PQ (CoreDisplay EDR mode 2 + DCN gamma2.2->HDR_MULT->BT.2020->PQ 1107 nits)
//   2 (default) = real HDR10 SDP (PQ/BT.2020 1107 nits) + progressive UI/midtone boost in OGAM
//   1           = pure unboosted HDR10 SDP (panel decodes native macOS PQ)
//   3           = SDR-pipe fallback (no SDP; 496-nit cap + 2.2x gain + BT.2020->BT.709)
//   0           = pure SDR passthrough (DPCD 0x320 + MPC_OUT0_CSC, instant runtime fallback)
static int gStrixHdrToneMap = 0;
static int gStrixDither = 1;
SYSCTL_INT(_debug, OID_AUTO, strix_dither, CTLFLAG_RW | CTLFLAG_LOCKED, &gStrixDither, 0,
           "StrixAMDFB: 1 = FMT 10-bit spatial dither with 30-bit scan-out");

static int strix_hdr_tonemap_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    int val = gStrixHdrToneMap;
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err || !req->newptr) return err;
    if (val < 0 || val > 4) return EINVAL;
    gStrixHdrToneMap = val;
    if (gActiveStrixFB) {
        gActiveStrixFB->refreshHdrHardwareState(false);
        gActiveStrixFB->cursorApplyColor();
    }
    return 0;
}

SYSCTL_PROC(_debug, OID_AUTO, strix_hdr_tonemap,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            nullptr, 0, strix_hdr_tonemap_sysctl, "I",
            "StrixAMDFB HDR mode: 0=SDR bypass(default), 4=Route-B PQ, 2=HDR10+boost, 1=pure HDR10, 3=SDR fallback");

static int gStrixWakeRefreshes = 0;
static int strix_wake_refresh_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    int val = gStrixWakeRefreshes;
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err || !req->newptr) return err;
    if (val != 0 && gActiveStrixFB) {
        gActiveStrixFB->wakeRefresh();
        gStrixWakeRefreshes++;
        IOLog("StrixFB: wake refresh forced (%d)\n", gStrixWakeRefreshes);
    }
    return 0;
}

SYSCTL_PROC(_debug, OID_AUTO, strix_wake_refresh,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            nullptr, 0, strix_wake_refresh_sysctl, "I",
            "StrixAMDFB: write 1 after S4 wake to force reload OGAM LUT, HDR10 SDP and HW cursor");

// Pipe colour (PhxAccel strixSetPipeColor, only sent while debug.phxagdc_lut is on).
static int gStrixPipeColor = 1;
static int gStrixGamcor = 1;
static int gStrixEnc22Mode = 1;
static SInt64 gSpcCalls, gSpcIgnored, gSpcBad, gSpcIdent, gSpcEnc22, gSpcOther, gSpcApprox, gSpcOffset, gSpcModeSkip,
              gSpcGamcorLoads, gSpcGamcorKept, gSpcGamcorFail, gSpcApplied, gSpcEnc22Toe;
static int strix_pipecolor_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int val = gStrixPipeColor;
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err || !req->newptr) return err;
    if (val < 0 || val > 1) return EINVAL;
    gStrixPipeColor = val;
    if (gActiveStrixFB) gActiveStrixFB->pipeColorReapply();
    return 0;
}
SYSCTL_PROC(_debug, OID_AUTO, strix_pipecolor, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            nullptr, 0, strix_pipecolor_sysctl, "I",
            "StrixAMDFB: 1 = program the pipe colour PhxAccel sends with the hardware LUT (default), 0 = ignore it");
static int strix_gamcor_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int val = gStrixGamcor;
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err || !req->newptr) return err;
    if (val < 0 || val > 1) return EINVAL;
    gStrixGamcor = val;
    if (gActiveStrixFB) gActiveStrixFB->pipeColorReapply();
    return 0;
}
SYSCTL_PROC(_debug, OID_AUTO, strix_gamcor, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            nullptr, 0, strix_gamcor_sysctl, "I",
            "StrixAMDFB: 1 = non-trivial post gamma curves go to DPP0 CM_GAMCOR (default), 0 = GAMCOR bypassed");
static int strix_enc22_mode_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int val = gStrixEnc22Mode;
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err || !req->newptr) return err;
    if (val < 0 || val > 1) return EINVAL;
    gStrixEnc22Mode = val;
    if (gActiveStrixFB) gActiveStrixFB->pipeColorReapply();
    return 0;
}
SYSCTL_PROC(_debug, OID_AUTO, strix_enc22_mode, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            nullptr, 0, strix_enc22_mode_sysctl, "I",
            "StrixAMDFB: 1 = gamma-1/2.2 post gamma with sampled toe (Night Shift) takes exact path (default), 0 = strict test");
static int gSpcStatusPad;
static int strix_pipecolor_stats_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    char buf[768];
    if (gActiveStrixFB) gActiveStrixFB->pipeColorStatus(buf, sizeof buf);
    else snprintf(buf, sizeof buf, "no StrixAMDFB");
    return sysctl_handle_string(oidp, buf, sizeof buf, req);
}
SYSCTL_PROC(_debug, OID_AUTO, strix_pipecolor_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            &gSpcStatusPad, 0, strix_pipecolor_stats_sysctl, "A", "StrixAMDFB: pipe colour counters and current state");

static int strix_xdr_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    int val = gStrixXdrSysctlVal;
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err || !req->newptr) return err;
    if (!gActiveStrixFB) return ENXIO;
    bool enable = (val != 0);
    if (!gActiveStrixFB->setXdrPeakMode(enable)) return EIO;
    gStrixXdrSysctlVal = enable ? 1 : 0;
    return 0;
}

SYSCTL_PROC(_debug, OID_AUTO, strix_xdr_peak,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            nullptr, 0, strix_xdr_sysctl, "I",
            "StrixAMDFB: toggle OLED/HDR peak luminance override mode");

// ----------------------------------------------------------------------------
// 1.5.0 hardware cursor policy. WindowServer composites the cursor itself whenever setCursorImage fails, so
// debug.strix_hwcursor=0 hands it back at the next cursor-shape change (hover a text field / a link).
//   strix_hwcursor          0 = software cursor, 1 = hardware cursor in SDR and HDR (default)
//   strix_hwcursor_hdr      0 = software cursor while HDR10 is on, 1 = hardware (default)
//   strix_hwcursor_hdr_rom  HDR: 1 = cursor sRGB degamma ROM (the plane's PQ degamma does not apply to the cursor)
//   strix_hwcursor_hdr_scale  HDR: CUR0_FP_SCALE, fp16 (0x3c00 = 1.0, 0x3800 = 0.5, 0x4000 = 2.0)
// Boot-arg -strixswcursor: never report a hardware cursor (WindowServer then never asks for one).
// ----------------------------------------------------------------------------
static int gStrixHwCursor = 1, gStrixHwCursorHdr = 1, gStrixHwCursorHdrRom = 1, gStrixHwCursorHdrScale = 0x3c00;
static int gStrixHwCursorLockRegs = 1;
static SInt64 gCurImagesOk, gCurImagesFail, gCurStates, gCurPolicyOff;

static int strix_hwcursor_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg2)
    int *slot = (int *)arg1;
    int val = *slot;
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err || !req->newptr) return err;
    if (slot == &gStrixHwCursorHdrScale) { if (val < 0 || val > 0xffff) return EINVAL; }
    else if (val < 0 || val > 1) return EINVAL;
    *slot = val;
    // Not hidden here: WindowServer keeps the hardware cursor until setCursorImage refuses the next shape, so hiding
    // now would leave no pointer at all until then.
    if (gActiveStrixFB) gActiveStrixFB->cursorApplyColor();
    return 0;
}
SYSCTL_PROC(_debug, OID_AUTO, strix_hwcursor, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            &gStrixHwCursor, 0, strix_hwcursor_sysctl, "I",
            "StrixAMDFB: 1 = DCN hardware cursor (default), 0 = WindowServer software cursor from the next shape change");
SYSCTL_PROC(_debug, OID_AUTO, strix_hwcursor_hdr, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            &gStrixHwCursorHdr, 0, strix_hwcursor_sysctl, "I",
            "StrixAMDFB: 1 = hardware cursor also in HDR10 mode (default), 0 = software cursor while HDR10 is on");
SYSCTL_PROC(_debug, OID_AUTO, strix_hwcursor_hdr_rom, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            &gStrixHwCursorHdrRom, 0, strix_hwcursor_sysctl, "I",
            "StrixAMDFB HDR10: 1 = cursor sRGB degamma ROM (CUR0_ROM_EN), 0 = raw cursor values");
SYSCTL_PROC(_debug, OID_AUTO, strix_hwcursor_hdr_scale, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            &gStrixHwCursorHdrScale, 0, strix_hwcursor_sysctl, "I",
            "StrixAMDFB HDR10: cursor CUR0_FP_SCALE (fp16; 0x3c00 = 1.0)");
SYSCTL_INT(_debug, OID_AUTO, strix_hwcursor_lock, CTLFLAG_RW | CTLFLAG_LOCKED, &gStrixHwCursorLockRegs, 0,
           "StrixAMDFB: 1 = CUR_VUPDATE_LOCK around cursor register updates (latch together)");
SYSCTL_QUAD(_debug, OID_AUTO, strix_hwcursor_images, CTLFLAG_RD | CTLFLAG_LOCKED, &gCurImagesOk, "hardware cursor images loaded");
SYSCTL_QUAD(_debug, OID_AUTO, strix_hwcursor_fail, CTLFLAG_RD | CTLFLAG_LOCKED, &gCurImagesFail,
            "cursor images refused (format/size/not ready): WindowServer drew those itself");
SYSCTL_QUAD(_debug, OID_AUTO, strix_hwcursor_moves, CTLFLAG_RD | CTLFLAG_LOCKED, &gCurStates, "setCursorState calls");
SYSCTL_QUAD(_debug, OID_AUTO, strix_hwcursor_policy_off, CTLFLAG_RD | CTLFLAG_LOCKED, &gCurPolicyOff,
            "cursor images handed back to software by the sysctl policy");
namespace StrixCur {
constexpr uint32_t SEG2 = 0x34C0u, SEG3 = 0x9000u;
constexpr uint32_t PRIMARY_ADDR = SEG2 + 0x60a, PRIMARY_ADDR_HI = SEG2 + 0x60b;
constexpr uint32_t SETTINGS = SEG2 + 0x65b;                      // HUBPREQ0_CURSOR_SETTINGS
constexpr uint32_t CTRL = SEG2 + 0x678, ADDR = SEG2 + 0x679, ADDR_HI = SEG2 + 0x67a, SIZE = SEG2 + 0x67b;
constexpr uint32_t POS = SEG2 + 0x67c, HOT = SEG2 + 0x67d, DST = SEG2 + 0x67f;   // CURSOR0_0_*
constexpr uint32_t CNVC = SEG2 + 0xcf1, FPSB = SEG2 + 0xcf4;     // CNVC_CUR0_CURSOR0_CONTROL / _FP_SCALE_BIAS
constexpr uint32_t VLOCK = SEG3 + 0x3ab;                         // CUR_VUPDATE_LOCK_SET0 (MPC tree 0)
constexpr uint32_t CTRL_ENABLE = 0x1, CTRL_2X = 0x10, CTRL_MODE = 0x700, CTRL_TMZ = 0x1000, CTRL_PITCH = 0x30000,
                   CTRL_LPC = 0x1F000000;
constexpr uint32_t CNVC_ENABLE = 0x1, CNVC_EXPAND = 0x2, CNVC_ROM = 0x8, CNVC_MODE = 0x70;
constexpr uint32_t kModeUnPremul = 3;     // CURSOR_MODE_COLOR_UN_PRE_MULTIPLIED_ALPHA: convertCursorImage un-premultiplies
constexpr uint64_t kScanBuf0 = 0x8000000ull, kScanBuf1 = 0xA000000ull;   // PhxBringup kScanBufOff
constexpr uint64_t kSlotOff = 0x9F00000ull, kSlotBytes = 0x40000ull;      // 2 x 256 KiB at the tail of buffer 0
constexpr uint32_t kMax = 256;
}
static int gCurStatusPad;
static int strix_hwcursor_status_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    char buf[512];
    if (gActiveStrixFB) gActiveStrixFB->cursorStatus(buf, sizeof buf);
    else snprintf(buf, sizeof buf, "no StrixAMDFB");
    return sysctl_handle_string(oidp, buf, sizeof buf, req);
}
SYSCTL_PROC(_debug, OID_AUTO, strix_hwcursor_status, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            &gCurStatusPad, 0, strix_hwcursor_status_sysctl, "A", "hardware cursor state and registers");

} // namespace

// ============================================================================
// 1. StrixBacklightHandler Implementation
// ============================================================================
OSDefineMetaClassAndStructors(StrixBacklightHandler, IODisplayParameterHandler)

bool StrixBacklightHandler::initWithOwner(StrixAMDFB *owner)
{
    if (!IODisplayParameterHandler::init()) return false;
    fOwner    = owner;
    fDisplay  = nullptr;
    bool hdrScale = owner ? owner->usesHdrLinearScale() : false;
    uint32_t savedMn = owner ? owner->getSavedSdrMillinits() : DCN35::OLED_DEFAULT_MILLINITS;
    fCurLevel = millinitsToLevel(savedMn);
    fLastLin  = millinitsToLinearScaled(savedMn, hdrScale);
    fPowerState = (UInt32)kMaxPowerState;
    uint32_t noDsyp = 0;
    fUsePowerState = !PE_parse_boot_argn("-strixnodsyp", &noDsyp, sizeof(noDsyp));
    setProperty("IOMatchCategory", "IODisplayParameters");
    return true;
}

void StrixBacklightHandler::stop(IOService *provider)
{
    fOwner   = nullptr;
    fDisplay = nullptr;
    IODisplayParameterHandler::stop(provider);
}

void StrixBacklightHandler::free(void)
{
    fOwner   = nullptr;
    fDisplay = nullptr;
    IODisplayParameterHandler::free();
}

bool StrixBacklightHandler::setDisplay(IODisplay *display)
{
    if (!display || !fOwner) return false;
    fDisplay = display;

    OSObject *prop = display->copyProperty(gIODisplayParametersKey);
    OSDictionary *existing = OSDynamicCast(OSDictionary, prop);
    OSDictionary *params = existing ? OSDictionary::withDictionary(existing, 8)
                                    : OSDictionary::withCapacity(8);
    OSSafeReleaseNULL(prop);
    if (!params) return false;

    uint32_t mn  = fOwner->getSavedSdrMillinits();
    bool hdrScale = fOwner->usesHdrLinearScale();
    uint32_t lv  = millinitsToLevel(mn);
    uint32_t lin = millinitsToLinearScaled(mn, hdrScale);
    uint32_t minUsableLin = minUsableLinearForScale(hdrScale);
    fCurLevel = lv;
    fLastLin  = lin;
    fPowerState = (UInt32)kMaxPowerState;

    IODisplay::addParameter(params, gIODisplayBrightnessKey, 0, kMaxBrightnessLevel);
    IODisplay::setParameter(params, gIODisplayBrightnessKey, (SInt32)lv);

    IODisplay::addParameter(params, gIODisplayLinearBrightnessKey, 0, kMaxLinearLevel);
    IODisplay::setParameter(params, gIODisplayLinearBrightnessKey, (SInt32)lin);

    IODisplay::addParameter(params, gIODisplayUsableLinearBrightnessKey, (SInt32)minUsableLin, kMaxLinearLevel);
    IODisplay::setParameter(params, gIODisplayUsableLinearBrightnessKey, (SInt32)lin);

    IODisplay::addParameter(params, gIODisplayBrightnessProbeKey, 0, kMaxBrightnessLevel);
    IODisplay::setParameter(params, gIODisplayBrightnessProbeKey, (SInt32)lv);

    IODisplay::addParameter(params, gIODisplayLinearBrightnessProbeKey, 0, kMaxLinearLevel);
    IODisplay::setParameter(params, gIODisplayLinearBrightnessProbeKey, (SInt32)lin);

    if (fUsePowerState) {
        IODisplay::addParameter(params, gIODisplayPowerStateKey, 0, kMaxPowerState);
        IODisplay::setParameter(params, gIODisplayPowerStateKey, kMaxPowerState);
    }

    IODisplay::addParameter(params, gIODisplayParametersCommitKey, 0, 1);

    // Must invoke setProperty(const OSSymbol*, OSObject*) so IODisplay injects "ownr" = fbRegID
    display->setProperty(gIODisplayParametersKey, params);
    params->release();

    IOLog("StrixFB: Native kernel backlight handler bound to %s (initial %u.%u nits, slider %u/%d, dsyp=%d)\n",
          display->getMetaClass()->getClassName(), mn / 1000U, (mn % 1000U) / 100U,
          lv, kMaxBrightnessLevel, fUsePowerState ? 1 : 0);
    return true;
}

bool StrixBacklightHandler::doIntegerSet(OSDictionary * /*params*/,
                                         const OSSymbol *paramName,
                                         UInt32 value)
{
    if (!fOwner || !paramName) return false;

    // Note: IODisplay::setForKey passes the INNER sub-dictionary {"min", "max", "value"}
    // as `params`. To update sibling parameters in "IODisplayParameters" (such as
    // updating "linear-brightness-probe" when CoreBrightness writes "brightness-probe"),
    // we retrieve the outer displayParams dictionary from fDisplay.
    if (paramName == gIODisplayBrightnessKey ||
        paramName == gIODisplayBrightnessProbeKey) {
        if (value > (UInt32)kMaxBrightnessLevel) value = (UInt32)kMaxBrightnessLevel;
        fCurLevel = value;
        bool hdrScale = fOwner->usesHdrLinearScale();
        uint32_t mn  = levelToMillinits(value);
        uint32_t lin = millinitsToLinearScaled(mn, hdrScale);
        if (fUsePowerState || value > 1) {
            fLastLin = lin;
        }
        // 1.5.2: AppleBacklightDisplay::updatePowerParam writes 0 (display off) or fMinBrightness + 1 (dim) on power
        // changes and the wake comes back through linear-brightness, so those levels must not become the saved slider.
        fOwner->setPanelMillinits(mn, 6, value > 1, lin, false);

        if (fDisplay) {
            OSObject *prop = fDisplay->copyProperty(gIODisplayParametersKey);
            OSDictionary *displayParams = OSDynamicCast(OSDictionary, prop);
            if (displayParams) {
                IODisplay::setParameter(displayParams, gIODisplayBrightnessKey, (SInt32)value);
                IODisplay::setParameter(displayParams, gIODisplayBrightnessProbeKey, (SInt32)value);
                IODisplay::setParameter(displayParams, gIODisplayLinearBrightnessProbeKey, (SInt32)lin);
                IODisplay::setParameter(displayParams, gIODisplayLinearBrightnessKey, (SInt32)lin);
                IODisplay::setParameter(displayParams, gIODisplayUsableLinearBrightnessKey, (SInt32)lin);
            }
            OSSafeReleaseNULL(prop);
        }
        return true;
    }

    if (paramName == gIODisplayLinearBrightnessKey ||
        paramName == gIODisplayUsableLinearBrightnessKey) {
        if (value > (UInt32)kMaxLinearLevel) value = (UInt32)kMaxLinearLevel;
        if (value > 0) {
            fLastLin = value;
        }
        // linear-brightness is the ACTUAL backlight level. CoreDisplay raises it above the
        // user's slider level during EDR (backlight boost + SDR pixel dimming). Never mirror it
        // back into "brightness"/"brightness-probe" (the user slider), otherwise corebrightnessd
        // sees a user-brightness change, re-asserts the slider and kills the EDR boost.
        bool hdrScale = fOwner->usesHdrLinearScale();
        uint32_t mn = linearToMillinitsScaled(value, hdrScale);
        fOwner->setPanelMillinits(mn, 6, false, value, value == 0); // allow 0 on display power-off; do not persist EDR

        if (fDisplay) {
            OSObject *prop = fDisplay->copyProperty(gIODisplayParametersKey);
            OSDictionary *displayParams = OSDynamicCast(OSDictionary, prop);
            if (displayParams) {
                IODisplay::setParameter(displayParams, gIODisplayLinearBrightnessKey, (SInt32)value);
                IODisplay::setParameter(displayParams, gIODisplayUsableLinearBrightnessKey, (SInt32)value);
            }
            OSSafeReleaseNULL(prop);
        }
        return true;
    }

    if (paramName == gIODisplayLinearBrightnessProbeKey) {
        if (value > (UInt32)kMaxLinearLevel) value = (UInt32)kMaxLinearLevel;
        bool hdrScale = fOwner->usesHdrLinearScale();
        uint32_t mn = linearToMillinitsScaled(value, hdrScale);
        uint32_t lv = millinitsToLevel(mn);
        if (fDisplay) {
            OSObject *prop = fDisplay->copyProperty(gIODisplayParametersKey);
            OSDictionary *displayParams = OSDynamicCast(OSDictionary, prop);
            if (displayParams) {
                IODisplay::setParameter(displayParams, gIODisplayLinearBrightnessProbeKey, (SInt32)value);
                IODisplay::setParameter(displayParams, gIODisplayBrightnessProbeKey, (SInt32)lv);
            }
            OSSafeReleaseNULL(prop);
        }
        return true;
    }

    if (fUsePowerState && paramName == gIODisplayPowerStateKey) {
        if (value > (UInt32)kMaxPowerState) value = (UInt32)kMaxPowerState;
        UInt32 prevState = fPowerState;
        fPowerState = value;
        if (value == 0) {
            fOwner->setPanelMillinits(0, 6, false, 0, true);
        } else if (value == 1) {
            bool hdrScale = fOwner->usesHdrLinearScale();
            uint32_t dimMn = levelToMillinits(1);
            uint32_t dimLin = millinitsToLinearScaled(dimMn, hdrScale);
            if (fLastLin > 0 && fLastLin < dimLin) {
                dimLin = fLastLin;
                dimMn = linearToMillinitsScaled(dimLin, hdrScale);
            }
            fOwner->setPanelMillinits(dimMn, 6, false, dimLin, false);
        } else {
            bool hdrScale = fOwner->usesHdrLinearScale();
            uint32_t restoreLin = fLastLin;
            if (restoreLin == 0) {
                restoreLin = millinitsToLinearScaled(fOwner->getSavedSdrMillinits(), hdrScale);
            }
            uint32_t restoreMn = linearToMillinitsScaled(restoreLin, hdrScale);
            fOwner->setPanelMillinits(restoreMn, 6, false, restoreLin, false);
        }
        if (prevState != value) {
            IOLog("StrixFB: dsyp %u -> %u (lastLin=%u)\n",
                  (unsigned)prevState, (unsigned)value, (unsigned)fLastLin);
        }
        if (fDisplay) {
            OSObject *prop = fDisplay->copyProperty(gIODisplayParametersKey);
            OSDictionary *displayParams = OSDynamicCast(OSDictionary, prop);
            if (displayParams) {
                IODisplay::setParameter(displayParams, gIODisplayPowerStateKey, (SInt32)value);
            }
            OSSafeReleaseNULL(prop);
        }
        return true;
    }

    if (paramName == gIODisplayParametersCommitKey) {
        return true;
    }

    return false;
}

bool StrixBacklightHandler::doDataSet(const OSSymbol * /*paramName*/, OSData * /*value*/)
{
    return false;
}

bool StrixBacklightHandler::doUpdate(void)
{
    if (!fDisplay || !fOwner) return false;
    OSObject *prop = fDisplay->copyProperty(gIODisplayParametersKey);
    OSDictionary *existing = OSDynamicCast(OSDictionary, prop);
    if (!existing) {
        OSSafeReleaseNULL(prop);
        return setDisplay(fDisplay);
    }
    OSDictionary *params = OSDictionary::withDictionary(existing, 8);
    OSSafeReleaseNULL(prop);
    if (!params) return false;

    uint32_t mn = fOwner->getSavedSdrMillinits();
    bool hdrScale = fOwner->usesHdrLinearScale();
    IODisplay::setParameter(params, gIODisplayBrightnessKey, (SInt32)millinitsToLevel(mn));
    IODisplay::setParameter(params, gIODisplayLinearBrightnessKey, (SInt32)millinitsToLinearScaled(mn, hdrScale));
    fDisplay->setProperty(gIODisplayParametersKey, params);
    params->release();
    return true;
}

// ============================================================================
// 2. StrixBacklightDisplay Implementation (IOBacklightDisplay guarantee)
// ============================================================================
OSDefineMetaClassAndStructors(StrixBacklightDisplay, IOBacklightDisplay)

IOService *StrixBacklightDisplay::probe(IOService *provider, SInt32 *score)
{
    if (!IOBacklightDisplay::probe(provider, score)) return nullptr;
    IODisplayConnect *conn = getConnection();
    if (!conn) return nullptr;
    if (!OSDynamicCast(StrixAMDFB, conn->getFramebuffer())) return nullptr;
    uintptr_t connFlagsVal = 0;
    if (conn->getAttributeForConnection(kConnectionFlags, &connFlagsVal) != kIOReturnSuccess ||
        (connFlagsVal & kIOConnectionBuiltIn) == 0) {
        return nullptr;
    }
    return this;
}

bool StrixBacklightDisplay::start(IOService *provider)
{
    if (!IOBacklightDisplay::start(provider)) return false;
    if (IODisplayConnect *conn = getConnection()) {
        if (IOFramebuffer *fb = conn->getFramebuffer()) {
            fb->setProperty("built-in", this, 0);
        }
    }
    IOLog("StrixFB: StrixBacklightDisplay attached as native internal laptop panel\n");
    return true;
}

// ============================================================================
// 3. StrixAMDFB Implementation
// ============================================================================
OSDefineMetaClassAndStructors(StrixAMDFB, PhxAMDFB)

IOService *StrixAMDFB::probe(IOService *provider, SInt32 *score)
{
    uint32_t dummy = 0;
    if (PE_parse_boot_argn("-strixfboff", &dummy, sizeof(dummy))) {
        IOLog("StrixFB: -strixfboff set, deferring to original PhxAMDFB\n");
        return nullptr;
    }
    if (PE_parse_boot_argn("-phxfboff", &dummy, sizeof(dummy))) {
        IOLog("StrixFB: -phxfboff set, leaving firmware framebuffer\n");
        return nullptr;
    }
    return PhxAMDFB::probe(provider, score);
}

bool StrixAMDFB::usesHdrLinearScale(void) const
{
    return (fBacklightBackend == kBacklightSamsungMillinits) &&
           (fIsSamsungAtna40 || fPqPipeActive || gStrixHdrToneMap == 4);
}

uint32_t StrixAMDFB::maxScaledWidth(void) const
{
    uint32_t doubledW = fWidth * 2U;
    return (doubledW > 7680U) ? doubledW : 7680U;
}

uint32_t StrixAMDFB::maxScaledHeight(void) const
{
    uint32_t doubledH = fHeight * 2U;
    return (doubledH > 4320U) ? doubledH : 4320U;
}

bool StrixAMDFB::start(IOService *provider)
{
    fMmioMap           = nullptr;
    fMmio              = nullptr;
    fMmioBytes         = 0;
    fHwLock            = nullptr;
    fBacklightNub      = nullptr;
    fBacklightHandler  = nullptr;
    fCurrentMode       = kMode120Hz;
    fHwHTotal          = 2992;
    fHwVTotal120       = 1920;
    fHwVTotal60        = 3840;
    fOtgControlReg     = DCN35::OTG0_CONTROL_STX;
    fOtgVertPosReg     = DCN35::OTG0_VERT_POS_STX;
    fCurrentMillinits  = DCN35::OLED_DEFAULT_MILLINITS;
    fSavedSdrMillinits = DCN35::OLED_DEFAULT_MILLINITS;
    fXdrOverrideActive = false;
    fHdr10Active       = false;
    fHdrSdpActive      = false;
    fPqPipeActive      = false;
    fExposeHdr10Twins  = false;
    fHdrToneMapKind    = 0;
    fCurrentHdrMult    = StrixPq109::kHdrMultIdentity;
    fNsGainSdr[0] = fNsGainSdr[1] = fNsGainSdr[2] = 8192U;
    fNsGainLin[0] = fNsGainLin[1] = fNsGainLin[2] = 8192U;
    fCurrentDepth      = 0;
    fScanoutPixFmt     = 0;
    fEnable30Bit       = false;
    bzero(fScaledModes, sizeof(fScaledModes));
    fScaledModeCount     = 0;
    bzero(&fActiveScaledCopy, sizeof(fActiveScaledCopy));
    fHasActiveScaledCopy = false;
    fEnableScaledModes   = true;
    fCurModeWidth        = 0;
    fCurModeHeight       = 0;
    fExtFb               = nullptr;
    fNoExt               = false;
    fPipeColor           = nullptr;
    bzero(fEdid, sizeof(fEdid));
    fEdidLen             = 0;
    fEdidMfgId           = 0;
    fEdidProdCode        = 0;
    fEdidBpc             = 0;
    fEdidMaxVRate        = 60U;
    fEdidSupportsHdr10   = false;
    fIsSamsungAtna40     = false;
    fIsBuiltInPanel      = false;
    fDrrSupported        = false;
    fUsedStandaloneBase  = false;
    strlcpy(fPanelName, "AMD Internal eDP Display", sizeof(fPanelName));
    fImageWidthMm        = 0;
    fImageHeightMm       = 0;
    fBacklightBackend    = kBacklightNone;
    fVesaAux16Bit        = false;
    fPwmPeriod           = 0;
    fPwmBitCnt           = 0;
    fPwmFracEn           = false;
    fPwmMaxActive        = 0;
    bzero(fPrimaryModes, sizeof(fPrimaryModes));
    fPrimaryRateCount    = 0;
    bzero(fEdidTimings, sizeof(fEdidTimings));
    fEdidTimingCount     = 0;
    fGopDefaultVTotal    = 0;
    fGopMeasuredMilliHz  = 60000U;
    gStrixHdrToneMap     = 0;
    {
        uint32_t flag = 0;
        if (PE_parse_boot_argn("-strixhdr10modes", &flag, sizeof(flag))) {
            fExposeHdr10Twins = true;
        }
        if (PE_parse_boot_argn("-strixnoscaled", &flag, sizeof(flag))) {
            fEnableScaledModes = false;
        }
        if (PE_parse_boot_argn("-strixnoext", &flag, sizeof(flag))) {
            fNoExt = true;
        }
    }

    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return false;

    PE_Video earlyConsole;
    bzero(&earlyConsole, sizeof(earlyConsole));
    uint32_t gopWidth = 1920U;
    uint32_t gopHeight = 1080U;
    if (getPlatform() && getPlatform()->getConsoleInfo(&earlyConsole) == kIOReturnSuccess &&
        earlyConsole.v_width >= 640UL && earlyConsole.v_height >= 480UL &&
        earlyConsole.v_width <= 16384UL && earlyConsole.v_height <= 16384UL) {
        gopWidth = (uint32_t)earlyConsole.v_width;
        gopHeight = (uint32_t)earlyConsole.v_height;
        fWidth = gopWidth;
        fHeight = gopHeight;
        fRowBytes = (uint32_t)earlyConsole.v_rowBytes;
    }

    fHwLock = IOLockAlloc();
    if (!fHwLock) return false;

    uint16_t devId = pci->extendedConfigRead16(kIOPCIConfigDeviceID);
    if (devId == 0x1900U || devId == 0x15bfU || devId == 0x15c8U) {
        fOtgControlReg = DCN35::OTG0_CONTROL_PHX;
        fOtgVertPosReg = DCN35::OTG0_VERT_POS_PHX;
    }

    setName("PhxAMDFB");

    // Map BAR 5 (DCN 3.5 MMIO registers) once for fast in-kernel hardware control
    fMmioMap = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress5, 0);
    uint32_t gopHTotal = gopWidth + 160U;
    uint32_t gopVTotal = gopHeight + 45U;
    uint32_t gopMeasuredMilliHz = 60000U;
    if (fMmioMap) {
        fMmio      = (volatile uint32_t *)fMmioMap->getVirtualAddress();
        fMmioBytes = fMmioMap->getLength();

        gopMeasuredMilliHz = measureOtg0RefreshMilliHz(&gopHTotal, &gopVTotal);
        fGopMeasuredMilliHz = gopMeasuredMilliHz;
        fGopDefaultVTotal = gopVTotal;
        detectDisplayCapabilities();
        parsePrimaryEdid(gopWidth, gopHeight);
        buildPrimaryModeTable(gopWidth, gopHeight, gopHTotal, gopVTotal, gopMeasuredMilliHz);
        probeBacklightBackend();

        if (fBacklightBackend != kBacklightNone) {
            uint32_t persistedMn = readPersistedSdrMillinits();
            if (persistedMn != 0U) {
                IOLog("StrixFB: NVRAM %s %u mNits (panel came up at %u)\n",
                      kSdrNvramKey, persistedMn, fCurrentMillinits);
                fSavedSdrMillinits     = persistedMn;
                fCurrentMillinits      = persistedMn;
                gSdrPersistedMillinits = persistedMn;
            }
        }
        fCurrentHdrMult = StrixPq109::cfU6M12FromMillinits(fCurrentMillinits);
        if (gStrixHdrToneMap == 4) {
            refreshHdrHardwareState(true);
        } else if (fBacklightBackend != kBacklightNone && gSdrPersistedMillinits != 0U) {
            setPanelMillinits(gSdrPersistedMillinits, 16, false);
        }
    } else {
        buildPrimaryModeTable(gopWidth, gopHeight, gopHTotal, gopVTotal, gopMeasuredMilliHz);
    }

    if (!gSdrPersistCall && fBacklightBackend != kBacklightNone) {
        gSdrPersistCall = thread_call_allocate(strixSdrPersistThunk, this);
    }

    if (fIsBuiltInPanel && fBacklightBackend != kBacklightNone) {
        fBacklightNub = OSTypeAlloc(IOService);
        if (fBacklightNub && fBacklightNub->init()) {
            fBacklightNub->setName("backlight");
            if (fBacklightNub->attach(this)) {
                fBacklightNub->start(this);
                fBacklightNub->registerService(kIOServiceSynchronous);

                fBacklightHandler = OSTypeAlloc(StrixBacklightHandler);
                if (fBacklightHandler && fBacklightHandler->initWithOwner(this)) {
                    if (fBacklightHandler->attach(fBacklightNub)) {
                        fBacklightHandler->start(fBacklightNub);
                        fBacklightHandler->registerService(kIOServiceSynchronous);
                    } else {
                        OSSafeReleaseNULL(fBacklightHandler);
                    }
                } else {
                    OSSafeReleaseNULL(fBacklightHandler);
                }
            } else {
                OSSafeReleaseNULL(fBacklightNub);
            }
        } else {
            OSSafeReleaseNULL(fBacklightNub);
        }
    }

    // Hardware cursor buffers exist before IOFramebuffer::start, whose open probes setCursorImage.
    fCurLock = IOSimpleLockAlloc();
    fCurTmp  = (uint8_t *)IOMallocAligned(StrixCur::kMax * StrixCur::kMax * 4, PAGE_SIZE);
    if (fCurTmp) bzero(fCurTmp, StrixCur::kMax * StrixCur::kMax * 4);

    setProperty("IOFBDependentID", kPhxDependentGroupId, 64);
    setProperty("IOFBDependentIndex", 0ULL, 32);

    bool baseStarted = PhxAMDFB::start(provider);
    if (!baseStarted) {
        IOLog("StrixFB: PhxAMDFB::start declined, starting standalone framebuffer base\n");
        baseStarted = startStandaloneBase(provider);
        if (!baseStarted) {
            cleanupStrixResources();
            return false;
        }
        fUsedStandaloneBase = true;
    }
    if (!fIsBuiltInPanel) {
        removeProperty("built-in");
    }
    if (const PrimaryModeEntry *activeEntry = findPrimaryMode(fCurrentMode)) {
        fHTotal = activeEntry->hTotal;
        fVTotal = activeEntry->vTotal;
        fRefreshMilliHz = activeEntry->refreshMilliHz;
        fFrameNs = 1000000000000ULL / (uint64_t)activeEntry->refreshMilliHz;
        nanoseconds_to_absolutetime(fFrameNs, &gPhxFrameAbs);
        setProperty("PhxFBRefreshMilliHz", fRefreshMilliHz, 32);
        setProperty("PhxFBHTotal", fHTotal, 32);
        setProperty("PhxFBVTotal", fVTotal, 32);
    }
    if (gPhxFrameAbs) {
        gPhxFrameAbsHead[0] = gPhxFrameAbs;
    }

    gActiveStrixFB = this;
    if (!gStrixSysctlRegistered) {
        sysctl_register_oid(&sysctl__debug_strix_xdr_peak);
        sysctl_register_oid(&sysctl__debug_strix_dither);
        sysctl_register_oid(&sysctl__debug_strix_hdr_tonemap);
        sysctl_register_oid(&sysctl__debug_strix_wake_refresh);
        sysctl_register_oid(&sysctl__debug_strix_hwcursor);
        sysctl_register_oid(&sysctl__debug_strix_hwcursor_hdr);
        sysctl_register_oid(&sysctl__debug_strix_hwcursor_hdr_rom);
        sysctl_register_oid(&sysctl__debug_strix_hwcursor_hdr_scale);
        sysctl_register_oid(&sysctl__debug_strix_hwcursor_lock);
        sysctl_register_oid(&sysctl__debug_strix_hwcursor_images);
        sysctl_register_oid(&sysctl__debug_strix_hwcursor_fail);
        sysctl_register_oid(&sysctl__debug_strix_hwcursor_moves);
        sysctl_register_oid(&sysctl__debug_strix_hwcursor_policy_off);
        sysctl_register_oid(&sysctl__debug_strix_hwcursor_status);
        sysctl_register_oid(&sysctl__debug_strix_pipecolor);
        sysctl_register_oid(&sysctl__debug_strix_gamcor);
        sysctl_register_oid(&sysctl__debug_strix_pipecolor_stats);
        sysctl_register_oid(&sysctl__debug_strix_enc22_mode);
        gStrixSysctlRegistered = true;
    }

    setProperty("StrixNativeDriver", kOSBooleanTrue);
    setProperty("StrixPanelModel", fPanelName);
    setProperty("StrixBuiltInPanel", fIsBuiltInPanel ? kOSBooleanTrue : kOSBooleanFalse);
    setProperty("StrixBacklightBackend", backlightBackendName(fBacklightBackend));
    setProperty("StrixEnable30Bit", fEnable30Bit ? kOSBooleanTrue : kOSBooleanFalse);
    setProperty("StrixDrrSupported", fDrrSupported ? kOSBooleanTrue : kOSBooleanFalse);
    setProperty("StrixHDR10Active", kOSBooleanFalse);
    setProperty("StrixPqPipeActive", fPqPipeActive ? kOSBooleanTrue : kOSBooleanFalse);
    if (fEdidLen >= 128U) {
        if (OSData *edidProp = OSData::withBytes(fEdid, fEdidLen)) {
            setProperty(kIODisplayEDIDKey, edidProp);
            edidProp->release();
        }
    }
    fCurModeWidth  = fWidth;
    fCurModeHeight = fHeight;
    cursorApplyColor();
    publishTimingRange();
    if (fEnableScaledModes) {
        publishScalerInfo();
    }
    if (!fNoExt && fPci) {
        StrixAMDFBExt *extFb = OSTypeAlloc(StrixAMDFBExt);
        if (extFb && extFb->initWithPrimary(this)) {
            if (extFb->attach(fPci)) {
                if (extFb->start(fPci)) {
                    extFb->registerService();
                    fExtFb = extFb;
                } else {
                    extFb->detach(fPci);
                    OSSafeReleaseNULL(extFb);
                }
            } else {
                OSSafeReleaseNULL(extFb);
            }
        } else {
            OSSafeReleaseNULL(extFb);
        }
    }
    IOLog("StrixFB: 1.9.0 active (%s, %ux%u@%umHz, builtin=%d, bl=%s, 10bit=%d, drr=%d, edid=%uB, modes=%u, pqPipe=%d, ext=%d)\n",
          fPanelName, fWidth, fHeight, fRefreshMilliHz, fIsBuiltInPanel ? 1 : 0,
          backlightBackendName(fBacklightBackend), fEnable30Bit ? 1 : 0, fDrrSupported ? 1 : 0,
          fEdidLen, (unsigned)getDisplayModeCount(), fPqPipeActive ? 1 : 0, fExtFb ? 1 : 0);
    return true;
}

void StrixAMDFB::cleanupStrixResources(void)
{
    if (fExtFb) {
        fExtFb->terminate(kIOServiceRequired | kIOServiceSynchronous);
        OSSafeReleaseNULL(fExtFb);
    }
    if (gActiveStrixFB == this) gActiveStrixFB = nullptr;
    if (gSdrPersistCall) {
        if (thread_call_cancel(gSdrPersistCall)) release();
        thread_call_free(gSdrPersistCall);
        gSdrPersistCall = nullptr;
    }
    if (gStrixSysctlRegistered) {
        sysctl_unregister_oid(&sysctl__debug_strix_xdr_peak);
        sysctl_unregister_oid(&sysctl__debug_strix_dither);
        sysctl_unregister_oid(&sysctl__debug_strix_hdr_tonemap);
        sysctl_unregister_oid(&sysctl__debug_strix_wake_refresh);
        sysctl_unregister_oid(&sysctl__debug_strix_hwcursor);
        sysctl_unregister_oid(&sysctl__debug_strix_hwcursor_hdr);
        sysctl_unregister_oid(&sysctl__debug_strix_hwcursor_hdr_rom);
        sysctl_unregister_oid(&sysctl__debug_strix_hwcursor_hdr_scale);
        sysctl_unregister_oid(&sysctl__debug_strix_hwcursor_lock);
        sysctl_unregister_oid(&sysctl__debug_strix_hwcursor_images);
        sysctl_unregister_oid(&sysctl__debug_strix_hwcursor_fail);
        sysctl_unregister_oid(&sysctl__debug_strix_hwcursor_moves);
        sysctl_unregister_oid(&sysctl__debug_strix_hwcursor_policy_off);
        sysctl_unregister_oid(&sysctl__debug_strix_hwcursor_status);
        sysctl_unregister_oid(&sysctl__debug_strix_pipecolor);
        sysctl_unregister_oid(&sysctl__debug_strix_gamcor);
        sysctl_unregister_oid(&sysctl__debug_strix_pipecolor_stats);
        sysctl_unregister_oid(&sysctl__debug_strix_enc22_mode);
        gStrixSysctlRegistered = false;
    }
    if (fPipeColor) {
        IOFree(fPipeColor, sizeof(StrixPipeColorState));
        fPipeColor = nullptr;
    }
    if (fMmio && fCurLock) cursorHide();
    OSSafeReleaseNULL(fCurMap);
    fCurKva = nullptr;
    fCurReady = false;
    if (fCurTmp) { IOFreeAligned(fCurTmp, StrixCur::kMax * StrixCur::kMax * 4); fCurTmp = nullptr; }
    if (fCurLock) { IOSimpleLockFree(fCurLock); fCurLock = nullptr; }
    if (fBacklightHandler) {
        fBacklightHandler->terminate(kIOServiceSynchronous);
        OSSafeReleaseNULL(fBacklightHandler);
    }
    if (fBacklightNub) {
        fBacklightNub->terminate(kIOServiceSynchronous);
        OSSafeReleaseNULL(fBacklightNub);
    }
    OSSafeReleaseNULL(fMmioMap);
    fMmio      = nullptr;
    fMmioBytes = 0;
    if (fHwLock) {
        IOLockFree(fHwLock);
        fHwLock = nullptr;
    }
}

void StrixAMDFB::stop(IOService *provider)
{
    cleanupStrixResources();
    if (fUsedStandaloneBase) {
        stopStandaloneBase(provider);
    } else {
        PhxAMDFB::stop(provider);
    }
}

// ----------------------------------------------------------------------------
// 1. Native AppleBacklightDisplay Sense Hook
// ----------------------------------------------------------------------------
IOReturn StrixAMDFB::getAppleSense(IOIndex connectIndex,
                                   UInt32 *senseType,
                                   UInt32 *primary,
                                   UInt32 *extended,
                                   UInt32 *displayType)
{
    if (connectIndex != 0) return kIOReturnBadArgument;
    if (!fIsBuiltInPanel) {
        return IOFramebuffer::getAppleSense(connectIndex, senseType, primary, extended, displayType);
    }
    if (senseType)   *senseType   = 0;
    if (primary)     *primary     = 0;
    if (extended)    *extended    = 0;
    if (displayType) *displayType = kPanelTFTConnect; // Required by AppleBacklightDisplay::probe()!
    return kIOReturnSuccess;
}

bool StrixAMDFB::hasDDCConnect(IOIndex connectIndex)
{
    if (connectIndex != 0) return false;
    return fEdidLen >= 128U;
}

IOReturn StrixAMDFB::getDDCBlock(IOIndex connectIndex, UInt32 blockNumber,
                                 IOSelect blockType, IOOptionBits,
                                 UInt8 *data, IOByteCount *length)
{
    if (connectIndex != 0 || blockType != kIODDCBlockTypeEDID || !data || !length || blockNumber == 0U) {
        return kIOReturnBadArgument;
    }
    if (*length < 128U) return kIOReturnOverrun;
    uint32_t blockOff = (blockNumber - 1U) * 128U;
    if (blockOff + 128U > fEdidLen) {
        return kIOReturnNoDevice;
    }
    bcopy(fEdid + blockOff, data, 128U);
    *length = 128U;
    return kIOReturnSuccess;
}

// ----------------------------------------------------------------------------
// 2. Native System Night Shift & Hardware Color Matrix (DCN 3.5 MPC_OUT0_CSC)
// ----------------------------------------------------------------------------
IOReturn StrixAMDFB::setGammaTable(UInt32 channelCount, UInt32 dataCount,
                                   UInt32 dataWidth, void *data)
{
    return setGammaTable(channelCount, dataCount, dataWidth, data, true);
}

IOReturn StrixAMDFB::setGammaTable(UInt32 channelCount, UInt32 dataCount,
                                   UInt32 dataWidth, void *data, bool /*syncToVBL*/)
{
    if (!fMmio || !fHwLock) return kIOReturnSuccess;

    // Identity reset when data is NULL or empty
    if (!data || dataCount == 0 || (channelCount != 1 && channelCount < 3)) {
        fNsGainSdr[0] = fNsGainSdr[1] = fNsGainSdr[2] = 8192U;
        fNsGainLin[0] = fNsGainLin[1] = fNsGainLin[2] = 8192U;
        IOLockLock(fHwLock);
        if (fHdrToneMapKind == 4) applyPqGamutLocked(false);
        else applyHardwareCscLocked(8192, 8192, 8192);
        IOLockUnlock(fHwLock);
        return kIOReturnSuccess;
    }

    uint32_t rPeak = 0, gPeak = 0, bPeak = 0;
    uint32_t maxSampleVal = 255;

    if (dataWidth <= 8) {
        const uint8_t *tbl = static_cast<const uint8_t *>(data);
        maxSampleVal = (dataWidth == 8 || dataWidth == 0) ? 255U : ((1U << dataWidth) - 1U);
        if (channelCount == 1) {
            rPeak = gPeak = bPeak = tbl[dataCount - 1];
        } else {
            rPeak = tbl[dataCount - 1];
            gPeak = tbl[2 * dataCount - 1];
            bPeak = tbl[3 * dataCount - 1];
        }
    } else {
        const uint16_t *tbl = static_cast<const uint16_t *>(data);
        if (channelCount == 1) {
            rPeak = gPeak = bPeak = tbl[dataCount - 1];
        } else {
            rPeak = tbl[dataCount - 1];
            gPeak = tbl[2 * dataCount - 1];
            bPeak = tbl[3 * dataCount - 1];
        }
        uint32_t naturalMax = (dataWidth >= 16) ? 65535U : ((1U << dataWidth) - 1U);
        // macOS WindowServer passes 16-bit left-justified 0..65535 when dataWidth == 16
        maxSampleVal = (rPeak > naturalMax || gPeak > naturalMax || bPeak > naturalMax)
                     ? 65535U : naturalMax;
    }

    if (maxSampleVal == 0) maxSampleVal = 65535U;

    // Convert endpoint white-point gain to DCN 3.5 S2.13 fixed-point (8192 == 1.0)
    uint32_t c11 = (uint32_t)(((uint64_t)rPeak * 8192ULL + maxSampleVal / 2) / maxSampleVal);
    uint32_t c22 = (uint32_t)(((uint64_t)gPeak * 8192ULL + maxSampleVal / 2) / maxSampleVal);
    uint32_t c33 = (uint32_t)(((uint64_t)bPeak * 8192ULL + maxSampleVal / 2) / maxSampleVal);
    if (c11 > 16383U) c11 = 16383U;
    if (c22 > 16383U) c22 = 16383U;
    if (c33 > 16383U) c33 = 16383U;
    fNsGainSdr[0] = c11;
    fNsGainSdr[1] = c22;
    fNsGainSdr[2] = c33;
    fNsGainLin[0] = StrixPq109::gamma22GainS213(rPeak, maxSampleVal);
    fNsGainLin[1] = StrixPq109::gamma22GainS213(gPeak, maxSampleVal);
    fNsGainLin[2] = StrixPq109::gamma22GainS213(bPeak, maxSampleVal);

    IOLockLock(fHwLock);
    if (fHdrToneMapKind == 4) applyPqGamutLocked(false);
    else applyHardwareCscLocked(c11, c22, c33);
    IOLockUnlock(fHwLock);
    return kIOReturnSuccess;
}

bool StrixAMDFB::applyHardwareCscLocked(uint32_t rS213, uint32_t gS213, uint32_t bS213)
{
    uint32_t otg = rreg32(fOtgControlReg);
    if (otg == 0xffffffffU || (otg & 1U) == 0) return false;

    // Pure zero-loss hardware bypass when near 1.0 identity (6500K / Night Shift OFF):
    // Keeps ASUS factory MPCC_MCM0 3D LUT untouched with zero gray washout!
    if (rS213 >= 8150 && rS213 <= 8234 &&
        gS213 >= 8150 && gS213 <= 8234 &&
        bS213 >= 8150 && bS213 <= 8234) {
        wreg32(DCN35::MPC_OUT0_CSC_MODE, 0x00000000U);
        return true;
    }

    wreg32(DCN35::MPCC0_UPDATE_LOCK_SEL,  0x00000000U);
    wreg32(DCN35::MPC_OUT0_CSC_C11_C12_A, rS213 & 0xffffU);
    wreg32(DCN35::MPC_OUT0_CSC_C13_C14_A, 0x00000000U);
    wreg32(DCN35::MPC_OUT0_CSC_C21_C22_A, (gS213 & 0xffffU) << 16);
    wreg32(DCN35::MPC_OUT0_CSC_C23_C24_A, 0x00000000U);
    wreg32(DCN35::MPC_OUT0_CSC_C31_C32_A, 0x00000000U);
    wreg32(DCN35::MPC_OUT0_CSC_C33_C34_A, bS213 & 0xffffU);
    wreg32(DCN35::MPC_OUT0_CSC_MODE,      0x00000001U);
    return true;
}

// ----------------------------------------------------------------------------
// 3. Native 120Hz / 60Hz Multi-Mode System Settings Implementation
// ----------------------------------------------------------------------------
const StrixAMDFB::ScaledModeEntry *StrixAMDFB::findScaledMode(IODisplayModeID modeID) const
{
    for (uint32_t idx = 0; idx < fScaledModeCount; idx++) {
        if (fScaledModes[idx].modeID == modeID) {
            return &fScaledModes[idx];
        }
    }
    if (fHasActiveScaledCopy && fActiveScaledCopy.modeID == modeID) {
        return &fActiveScaledCopy;
    }
    return nullptr;
}

bool StrixAMDFB::isAnyValidMode(IODisplayModeID modeID) const
{
    if (isValidMode(modeID)) return true;
    return findScaledMode(modeID) != nullptr;
}

const StrixAMDFB::PrimaryModeEntry *StrixAMDFB::findPrimaryMode(IODisplayModeID modeID) const
{
    if (isPrimarySdrMode(modeID)) {
        return &fPrimaryModes[(uint32_t)modeID - 1U];
    }
    if (isPrimaryHdrMode(modeID)) {
        return &fPrimaryModes[(uint32_t)modeID - fPrimaryRateCount - 1U];
    }
    if (const ScaledModeEntry *scaledEntry = findScaledMode(modeID)) {
        if (scaledEntry->primaryIdx < fPrimaryRateCount) {
            return &fPrimaryModes[scaledEntry->primaryIdx];
        }
    }
    return (fPrimaryRateCount > 0U) ? &fPrimaryModes[0] : nullptr;
}

uint32_t StrixAMDFB::primaryIndexForMode(IODisplayModeID modeID) const
{
    if (isPrimarySdrMode(modeID)) {
        return (uint32_t)modeID - 1U;
    }
    if (isPrimaryHdrMode(modeID)) {
        return (uint32_t)modeID - fPrimaryRateCount - 1U;
    }
    if (const ScaledModeEntry *scaledEntry = findScaledMode(modeID)) {
        if (scaledEntry->primaryIdx < fPrimaryRateCount) {
            return scaledEntry->primaryIdx;
        }
    }
    return 0U;
}

uint32_t StrixAMDFB::modeRefreshMilliHz(IODisplayModeID modeID) const
{
    if (const ScaledModeEntry *scaledEntry = findScaledMode(modeID)) {
        return scaledEntry->refreshMilliHz;
    }
    if (const PrimaryModeEntry *primaryEntry = findPrimaryMode(modeID)) {
        return primaryEntry->refreshMilliHz;
    }
    return fRefreshMilliHz ? fRefreshMilliHz : 60000U;
}

bool StrixAMDFB::isModeHdr(IODisplayModeID modeID) const
{
    if (isPrimaryHdrMode(modeID)) return true;
    if (isPrimarySdrMode(modeID)) return false;
    const ScaledModeEntry *entry = findScaledMode(modeID);
    return entry ? (entry->dynamicRange == kIODynamicRangeHDR10) : false;
}

void StrixAMDFB::modeDimensions(IODisplayModeID modeID, uint32_t *wOut, uint32_t *hOut) const
{
    const ScaledModeEntry *entry = findScaledMode(modeID);
    if (entry) {
        if (wOut) *wOut = entry->scaledWidth;
        if (hOut) *hOut = entry->scaledHeight;
    } else {
        if (wOut) *wOut = fWidth;
        if (hOut) *hOut = fHeight;
    }
}

bool StrixAMDFB::validateScaledTimingV2(const IODetailedTimingInformationV2 *v2,
                                        uint32_t *swOut, uint32_t *shOut,
                                        uint32_t *hzOut, uint32_t *milliHzOut, uint32_t *primaryIdxOut) const
{
    if (!v2 || !fEnableScaledModes) return false;
    if (v2->horizontalActive != fWidth || v2->verticalActive != fHeight) return false;
    if (v2->scalerFlags & kIOScaleRotateFlags) return false;
    if (v2->horizontalScaledInset != 0 || v2->verticalScaledInset != 0) return false;
    if (v2->dynamicRange != 0 &&
        v2->dynamicRange != kIODynamicRangeSDR &&
        !(fExposeHdr10Twins && v2->dynamicRange == kIODynamicRangeHDR10)) {
        return false;
    }

    uint64_t hTotal = (uint64_t)v2->horizontalActive + (uint64_t)v2->horizontalBlanking;
    uint64_t vTotal = (uint64_t)v2->verticalActive + (uint64_t)v2->verticalBlanking;
    uint64_t framePixels = hTotal * vTotal;
    if (framePixels == 0 || v2->pixelClock == 0) return false;
    uint64_t hz = (v2->pixelClock + (framePixels / 2ULL)) / framePixels;
    uint32_t canonHz = 0;
    uint32_t matchedMilliHz = 0;
    uint32_t matchedIdx = 0;
    bool rateMatched = false;
    for (uint32_t modeIdx = 0U; modeIdx < fPrimaryRateCount; modeIdx++) {
        uint32_t entryMilliHz = fPrimaryModes[modeIdx].refreshMilliHz;
        uint32_t entryHz = (entryMilliHz + 500U) / 1000U;
        if (hz + 2ULL >= (uint64_t)entryHz && hz <= (uint64_t)entryHz + 2ULL) {
            canonHz = entryHz;
            matchedMilliHz = entryMilliHz;
            matchedIdx = modeIdx;
            rateMatched = true;
            break;
        }
    }
    if (!rateMatched) {
        return false;
    }

    uint32_t scaledW = v2->horizontalScaled ? v2->horizontalScaled : v2->horizontalActive;
    uint32_t scaledH = v2->verticalScaled   ? v2->verticalScaled   : v2->verticalActive;
    uint32_t limW = maxScaledWidth();
    uint32_t limH = maxScaledHeight();
    if (scaledW < 640U || scaledH < 480U || scaledW > limW || scaledH > limH) return false;
    if ((scaledW & 1U) || (scaledH & 1U)) return false;

    if (swOut) *swOut = scaledW;
    if (shOut) *shOut = scaledH;
    if (hzOut) *hzOut = canonHz;
    if (milliHzOut) *milliHzOut = matchedMilliHz;
    if (primaryIdxOut) *primaryIdxOut = matchedIdx;
    return true;
}

IOItemCount StrixAMDFB::getDisplayModeCount(void)
{
    uint32_t primaryTotal = fExposeHdr10Twins ? (fPrimaryRateCount * 2U) : fPrimaryRateCount;
    return primaryTotal + fScaledModeCount;
}

IOReturn StrixAMDFB::getDisplayModes(IODisplayModeID *allDisplayModes)
{
    if (!allDisplayModes) return kIOReturnBadArgument;
    uint32_t pos = 0;
    for (uint32_t modeIdx = 0U; modeIdx < fPrimaryRateCount; modeIdx++) {
        allDisplayModes[pos++] = (IODisplayModeID)(modeIdx + 1U);
    }
    if (fExposeHdr10Twins) {
        for (uint32_t modeIdx = 0U; modeIdx < fPrimaryRateCount; modeIdx++) {
            allDisplayModes[pos++] = (IODisplayModeID)(fPrimaryRateCount + modeIdx + 1U);
        }
    }
    for (uint32_t idx = 0; idx < fScaledModeCount; idx++) {
        allDisplayModes[pos++] = fScaledModes[idx].modeID;
    }
    return kIOReturnSuccess;
}

IOReturn StrixAMDFB::getInformationForDisplayMode(IODisplayModeID displayMode,
                                                  IODisplayModeInformation *info)
{
    if (!info || !isAnyValidMode(displayMode)) {
        return kIOReturnBadArgument;
    }
    if (const ScaledModeEntry *entry = findScaledMode(displayMode)) {
        bzero(info, sizeof(*info));
        info->nominalWidth  = entry->scaledWidth;
        info->nominalHeight = entry->scaledHeight;
        info->maxDepthIndex = fEnable30Bit ? 1 : 0;
        info->imageWidth    = (UInt16)fImageWidthMm;
        info->imageHeight   = (UInt16)fImageHeightMm;
        info->refreshRate   = (IOFixed1616)(((uint64_t)entry->refreshMilliHz << 16) / 1000ULL);
        info->flags         = (entry->dynamicRange == kIODynamicRangeHDR10)
                              ? 0x00c00003U
                              : 0x00c0000bU;
        return kIOReturnSuccess;
    }
    const PrimaryModeEntry *primaryEntry = findPrimaryMode(displayMode);
    uint32_t rateMilliHz = primaryEntry ? primaryEntry->refreshMilliHz : 60000U;
    if (isPrimaryHdrMode(displayMode)) {
        bzero(info, sizeof(*info));
        info->nominalWidth  = fWidth;
        info->nominalHeight = fHeight;
        info->maxDepthIndex = fEnable30Bit ? 1 : 0;
        info->imageWidth    = (UInt16)fImageWidthMm;
        info->imageHeight   = (UInt16)fImageHeightMm;
        info->refreshRate   = (IOFixed1616)(((uint64_t)rateMilliHz << 16) / 1000ULL);
        info->flags         = 0x00c00003U;
        return kIOReturnSuccess;
    }
    bzero(info, sizeof(*info));
    info->nominalWidth  = fWidth;
    info->nominalHeight = fHeight;
    info->maxDepthIndex = fEnable30Bit ? 1 : 0;
    info->imageWidth    = (UInt16)fImageWidthMm;
    info->imageHeight   = (UInt16)fImageHeightMm;
    info->refreshRate   = (IOFixed1616)(((uint64_t)rateMilliHz << 16) / 1000ULL);

    if (displayMode == 1) {
        info->flags       = 0x02c0000fU;
    } else {
        info->flags       = 0x00c0000bU;
    }
    return kIOReturnSuccess;
}

IOReturn StrixAMDFB::getPixelInformation(IODisplayModeID displayMode, IOIndex depth,
                                         IOPixelAperture aperture,
                                         IOPixelInformation *pixelInfo)
{
    if (!pixelInfo || !isAnyValidMode(displayMode) || aperture != 0 ||
        depth < 0 || depth > (fEnable30Bit ? 1 : 0)) {
        return kIOReturnUnsupportedMode;
    }
    uint32_t modeW = fWidth;
    uint32_t modeH = fHeight;
    uint32_t rowBytes = fRowBytes;
    if (const ScaledModeEntry *entry = findScaledMode(displayMode)) {
        modeW    = entry->scaledWidth;
        modeH    = entry->scaledHeight;
        rowBytes = modeW * 4U;
    }
    bzero(pixelInfo, sizeof(*pixelInfo));
    pixelInfo->bytesPerRow       = rowBytes;      // 4 bytes/pixel for both depths
    pixelInfo->bytesPerPlane     = 0;
    pixelInfo->bitsPerPixel      = 32;
    pixelInfo->pixelType         = kIORGBDirectPixels;
    pixelInfo->componentCount    = 3;
    if (depth == 1) {
        // 'l10r' ARGB2101010: A[31:30] R[29:20] G[19:10] B[9:0] == DCN SURFACE_PIXEL_FORMAT 10
        pixelInfo->bitsPerComponent  = 10;
        pixelInfo->componentMasks[0] = 0x3ff00000U;
        pixelInfo->componentMasks[1] = 0x000ffc00U;
        pixelInfo->componentMasks[2] = 0x000003ffU;
        strlcpy(pixelInfo->pixelFormat, kIO30BitDirectPixels, sizeof(pixelInfo->pixelFormat));
    } else {
        pixelInfo->bitsPerComponent  = 8;
        pixelInfo->componentMasks[0] = 0x00ff0000U;
        pixelInfo->componentMasks[1] = 0x0000ff00U;
        pixelInfo->componentMasks[2] = 0x000000ffU;
        strlcpy(pixelInfo->pixelFormat, IO32BitDirectPixels, sizeof(pixelInfo->pixelFormat));
    }
    pixelInfo->activeWidth       = modeW;
    pixelInfo->activeHeight      = modeH;
    return kIOReturnSuccess;
}

IOReturn StrixAMDFB::getTimingInfoForDisplayMode(IODisplayModeID displayMode,
                                                 IOTimingInformation *info)
{
    if (!info || !isAnyValidMode(displayMode)) {
        return kIOReturnUnsupportedMode;
    }
    if (const ScaledModeEntry *entry = findScaledMode(displayMode)) {
        bzero(info, sizeof(*info));
        info->appleTimingID   = timingInvalid;
        info->flags           = kIODetailedTimingValid | kIOScalingInfoValid;
        info->detailedInfo.v2 = entry->timing;
        return kIOReturnSuccess;
    }
    bzero(info, sizeof(*info));
    info->appleTimingID = timingInvalid;
    info->flags         = kIODetailedTimingValid;

    const PrimaryModeEntry *primaryEntry = findPrimaryMode(displayMode);
    uint32_t hTotalVal = primaryEntry ? primaryEntry->hTotal : fHwHTotal;
    uint32_t vTotalVal = primaryEntry ? primaryEntry->vTotal : fVTotal;
    uint32_t hBlank = (hTotalVal > fWidth)  ? (hTotalVal - fWidth)  : 112U;
    uint32_t vBlank = (vTotalVal > fHeight) ? (vTotalVal - fHeight) : 45U;
    uint64_t pixClk = primaryEntry ? primaryEntry->pixelClockHz : 0ULL;
    if (pixClk == 0ULL) {
        uint32_t rateMilliHz = primaryEntry ? primaryEntry->refreshMilliHz : 60000U;
        pixClk = ((uint64_t)hTotalVal * (uint64_t)vTotalVal * (uint64_t)rateMilliHz) / 1000ULL;
    }

    IODetailedTimingInformationV2 &v2 = info->detailedInfo.v2;
    v2.pixelClock               = pixClk;
    v2.minPixelClock            = pixClk;
    v2.maxPixelClock            = pixClk;
    v2.horizontalActive         = fWidth;
    v2.horizontalBlanking       = hBlank;
    v2.horizontalSyncOffset     = primaryEntry ? primaryEntry->hSyncOff : 48U;
    v2.horizontalSyncPulseWidth = primaryEntry ? primaryEntry->hSyncWidth : 32U;
    v2.verticalActive           = fHeight;
    v2.verticalBlanking         = vBlank;
    v2.verticalSyncOffset       = primaryEntry ? primaryEntry->vSyncOff : 3U;
    v2.verticalSyncPulseWidth   = primaryEntry ? primaryEntry->vSyncWidth : 6U;
    v2.horizontalSyncConfig     = (primaryEntry && primaryEntry->hSyncPos) ? 1U : 0U;
    v2.verticalSyncConfig       = (primaryEntry && primaryEntry->vSyncPos) ? 1U : 0U;
    v2.numLinks                 = 1;
    v2.pixelEncoding            = kIOPixelEncodingRGB444;
    v2.bitsPerColorComponent    = fEnable30Bit ? kIOBitsPerColorComponent10 : kIOBitsPerColorComponent8;
    // Phase 1: the HDR10 twin differs ONLY in dynamicRange, so CoreDisplay's
    // DetailedTimingsEqual() pairing is guaranteed to match its SDR sibling.
    v2.colorimetry              = kIOColorimetrysRGB;
    v2.dynamicRange             = isPrimaryHdrMode(displayMode) ? kIODynamicRangeHDR10 : kIODynamicRangeSDR;
    return kIOReturnSuccess;
}

IOReturn StrixAMDFB::validateDetailedTiming(void *description, IOByteCount descripSize)
{
    if (!description || !fEnableScaledModes) {
        return kIOReturnUnsupported;
    }
    IOFBDisplayModeDescription *modeDesc = nullptr;
    IODetailedTimingInformationV2 *v2 = nullptr;
    if (descripSize == sizeof(IOFBDisplayModeDescription)) {
        modeDesc = static_cast<IOFBDisplayModeDescription *>(description);
        v2 = &modeDesc->timingInfo.detailedInfo.v2;
    } else if (descripSize == sizeof(IODetailedTimingInformationV2)) {
        v2 = static_cast<IODetailedTimingInformationV2 *>(description);
    } else {
        return kIOReturnBadArgument;
    }

    uint32_t scaledW = 0, scaledH = 0, canonHz = 0;
    uint32_t matchedMilliHz = 0, matchedPrimaryIdx = 0;
    if (!validateScaledTimingV2(v2, &scaledW, &scaledH, &canonHz, &matchedMilliHz, &matchedPrimaryIdx)) {
        return kIOReturnUnsupportedMode;
    }
    if (modeDesc) {
        modeDesc->info.nominalWidth  = scaledW;
        modeDesc->info.nominalHeight = scaledH;
        modeDesc->info.maxDepthIndex = fEnable30Bit ? 1 : 0;
        modeDesc->info.refreshRate   = (IOFixed1616)(((uint64_t)matchedMilliHz << 16) / 1000ULL);
        modeDesc->info.flags        |= kDisplayModeAcceleratorBackedFlag;
    }
    return kIOReturnSuccess;
}

IOReturn StrixAMDFB::setDetailedTimings(OSArray *array)
{
    if (!fEnableScaledModes) {
        return kIOReturnUnsupported;
    }
    uint32_t newCount = 0;
    if (array) {
        unsigned int count = array->getCount();
        for (unsigned int idx = 0; idx < count && newCount < kMaxScaledModes; idx++) {
            OSData *item = OSDynamicCast(OSData, array->getObject(idx));
            if (!item || item->getLength() < sizeof(IODetailedTimingInformationV2)) continue;
            IODetailedTimingInformationV2 v2;
            bcopy(item->getBytesNoCopy(), &v2, sizeof(v2));
            IODisplayModeID modeID = (IODisplayModeID)v2.__reservedA[0];
            if ((((uint32_t)modeID) & 0x80000000U) == 0) continue;
            bool dup = false;
            for (uint32_t prev = 0; prev < newCount; prev++) {
                if (fScaledModes[prev].modeID == modeID) { dup = true; break; }
            }
            if (dup) continue;
            uint32_t scaledW = 0, scaledH = 0, canonHz = 0;
            uint32_t matchedMilliHz = 0, matchedPrimaryIdx = 0;
            if (!validateScaledTimingV2(&v2, &scaledW, &scaledH, &canonHz, &matchedMilliHz, &matchedPrimaryIdx)) continue;
            ScaledModeEntry &slot = fScaledModes[newCount++];
            slot.modeID       = modeID;
            slot.scaledWidth  = scaledW;
            slot.scaledHeight = scaledH;
            slot.refreshHz    = canonHz;
            slot.refreshMilliHz = matchedMilliHz;
            slot.primaryIdx   = matchedPrimaryIdx;
            slot.dynamicRange = v2.dynamicRange ? v2.dynamicRange : kIODynamicRangeSDR;
            slot.timing       = v2;
        }
    }
    fScaledModeCount = newCount;
    IOLog("StrixFB: setDetailedTimings installed %u scaled modes\n", fScaledModeCount);
    return kIOReturnSuccess;
}

IOReturn StrixAMDFB::getCurrentDisplayMode(IODisplayModeID *displayMode, IOIndex *depth)
{
    if (displayMode) *displayMode = fCurrentMode;
    if (depth)       *depth       = fCurrentDepth;
    return kIOReturnSuccess;
}

IOReturn StrixAMDFB::connectFlags(IOIndex /*connectIndex*/,
                                  IODisplayModeID displayMode,
                                  IOOptionBits *flags)
{
    if (!flags) return kIOReturnSuccess;
    if (displayMode == 1) {
        *flags = kDisplayModeValidFlag | kDisplayModeSafeFlag | kDisplayModeDefaultFlag;
    } else if (isAnyValidMode(displayMode)) {
        *flags = kDisplayModeValidFlag | kDisplayModeSafeFlag;
    } else {
        *flags = 0;
    }
    return kIOReturnSuccess;
}

IOReturn StrixAMDFB::setDisplayMode(IODisplayModeID displayMode, IOIndex depth)
{
    if (depth < 0 || depth > (fEnable30Bit ? 1 : 0) || !isAnyValidMode(displayMode)) {
        return kIOReturnUnsupportedMode;
    }
    if (depth != fCurrentDepth) {
        // Only bookkeeping here: the HUBP pixel format follows the frames PhxAccel actually
        // copies (strixScanoutFormat), so the panel never decodes 8-bit pixels as 10-bit.
        fCurrentDepth = depth;
        setProperty("StrixFramebufferDepth", depth == 1 ? 30U : 24U, 32);
        IOLog("StrixFB: framebuffer depth -> %s\n", depth == 1 ? "30-bit ARGB2101010" : "32-bit ARGB8888");
    }
    if (displayMode == fCurrentMode) return kIOReturnSuccess;

    bool wantHdr = isModeHdr(displayMode);
    if (primaryIndexForMode(displayMode) != primaryIndexForMode(fCurrentMode)) {
        if (!switchRefreshModeHardware(displayMode)) {
            return kIOReturnDeviceError;
        }
    }
    fCurrentMode = displayMode;
    if (const ScaledModeEntry *entry = findScaledMode(displayMode)) {
        fActiveScaledCopy    = *entry;
        fHasActiveScaledCopy = true;
        fCurModeWidth        = entry->scaledWidth;
        fCurModeHeight       = entry->scaledHeight;
    } else {
        fHasActiveScaledCopy = false;
        fCurModeWidth        = fWidth;
        fCurModeHeight       = fHeight;
    }
    if (fCurModeWidth != fWidth || fCurModeHeight != fHeight) {
        cursorHide();
    }
    if (wantHdr != fHdr10Active) {
        applyHdr10SignalState(wantHdr);
        cursorApplyColor();    // the cursor's degamma / scale follow the SDR/HDR pipe
    }
    IOLog("StrixFB: setDisplayMode 0x%x (%ux%u @%uHz, physical %ux%u)\n",
          (unsigned)displayMode, fCurModeWidth, fCurModeHeight,
          (modeRefreshMilliHz(displayMode) + 500U) / 1000U, fWidth, fHeight);
    return kIOReturnSuccess;
}

// ----------------------------------------------------------------------------
// HDR10 signalling (1.4.0: real VSC + HDR SMD SDP + progressive UI/midtone boost).
//   debug.strix_hdr_tonemap = 2 (default): real HDR10 SDP (1107-nit PQ/BT.2020) + OGAM progressive boost
//   debug.strix_hdr_tonemap = 1          : pure unboosted HDR10 SDP
//   debug.strix_hdr_tonemap = 3          : SDR-pipe fallback (no SDP; 496-nit cap + 2.2x gain + BT.709)
//   debug.strix_hdr_tonemap = 0          : raw passthrough
// ----------------------------------------------------------------------------
void StrixAMDFB::applyHdr10SignalState(bool enable)
{
    fHdr10Active = enable;
    setProperty("StrixHDR10Active", enable ? kOSBooleanTrue : kOSBooleanFalse);
    refreshHdrHardwareState(false);
}

void StrixAMDFB::refreshHdrHardwareState(bool forceReload)
{
    int mode = (gStrixHdrToneMap == 4) ? 4 : (fHdr10Active ? gStrixHdrToneMap : 0);
    bool wantSdp = (mode == 1 || mode == 2 || mode == 4);
    int  wantLut = (mode == 4) ? 4 : ((mode == 2) ? 2 : ((mode == 3) ? 3 : 0));

    bool leftSdp = false;
    bool leftFallback = (fHdrToneMapKind == 3 && wantLut != 3);

    // 1. If leaving real HDR10 SDP mode, stop SDP + MSA_MISC=0x40 first.
    if (!wantSdp && (fHdrSdpActive || forceReload)) {
        if (fHdrSdpActive) leftSdp = true;
        programHdr10Sdp(false);
        fHdrSdpActive = false;
    }

    // 2. Program or bypass the in-pipe DPP/MPCC0 OGAM curve.
    if (wantLut != fHdrToneMapKind || (wantLut != 0 && forceReload)) {
        if (wantLut == 0) {
            if (leftFallback) {
                // Step down 496-nit SDR fallback backlight before removing its LUT to avoid any bright flash.
                setPanelMillinits(fXdrOverrideActive ? DCN35::OLED_MAX_HDR_MILLINITS : fSavedSdrMillinits, 16, false);
                IOSleep(120);
            }
            fHdrToneMapKind = 0;
            programHdrToneMap(0);
        } else if (programHdrToneMap(wantLut)) {
            fHdrToneMapKind = wantLut;
        } else {
            IOLog("StrixFB: HDR tone map kind %d failed to load\n", wantLut);
        }
    }

    // 3. Enable real HDR10 SDP after the curve is ready so the panel switches cleanly in one frame.
    if (wantSdp && (!fHdrSdpActive || forceReload)) {
        if (programHdr10Sdp(true)) {
            fHdrSdpActive = true;
        } else {
            IOLog("StrixFB: HDR10 SDP failed to start\n");
        }
    }

    // 4. Synchronize DPCD backlight:
    //    - Mode 3 (SDR fallback) locks DPCD 0x320 to 496 nits.
    //    - Leaving SDP / Mode 3 restores the user's saved SDR brightness once TCON exits PQ mode.
    if (fHdrToneMapKind == 3) {
        setPanelMillinits(kHdrModeMillinits, 16, false);
    } else if ((leftSdp || leftFallback) && fHdrToneMapKind != 4) {
        if (leftSdp) IOSleep(35);
        uint32_t target = fCurrentMillinits ? fCurrentMillinits : fSavedSdrMillinits;
        if (fXdrOverrideActive) target = DCN35::OLED_MAX_HDR_MILLINITS;
        setPanelMillinits(target, 12, false);
    }

    fPqPipeActive = (fHdrToneMapKind == 4) || (fHdrSdpActive && fHdr10Active);
    setProperty("StrixHDR10SDP", fHdrSdpActive ? kOSBooleanTrue : kOSBooleanFalse);
    setProperty("StrixHDRToneMap", (fHdrToneMapKind != 0) ? kOSBooleanTrue : kOSBooleanFalse);
    setProperty("StrixPqPipeActive", fPqPipeActive ? kOSBooleanTrue : kOSBooleanFalse);
    setProperty("StrixHDRMode", (uint32_t)mode, 32);
    setProperty("StrixCurrentHdrMult", fCurrentHdrMult, 32);
    setProperty("StrixCurrentMillinits", fCurrentMillinits, 32);
    IOLog("StrixFB: HDR10 %s -> mode=%d sdp=%d lut=%d\n",
          fHdr10Active ? "ACTIVE" : "OFF", mode, fHdrSdpActive ? 1 : 0, fHdrToneMapKind);
}

// DCN 3.5 DIO0 / VPG0 Secondary Data Packet registers (verified on Strix Point + Samsung ATNA40HQ01-0).
static constexpr uint32_t kVpg0PacketAccessCtrl = 0x05528;
static constexpr uint32_t kVpg0PacketData       = 0x05529;
static constexpr uint32_t kVpg0ImmediateUpdate  = 0x0552b;
static constexpr uint32_t kVpg0GenericStatus    = 0x0552c; // bit 4 = VPG_GENERIC_CONFLICT_CLR
static constexpr uint32_t kVpg0MemPwr           = 0x0552d; // 0x1 = wake, 0x110 = light sleep
static constexpr uint32_t kDp0MsaMisc           = 0x055e4; // bit 6 = MISC1 VSC colorimetry indicator
static constexpr uint32_t kDp0SecCntl           = 0x05601; // bit 0 = STREAM_EN, bit 20 = GSP0, bit 23 = GSP3
static constexpr uint32_t kDp0SecCntl1          = 0x05602; // 0x10 = GSP0 priority, line 0

bool StrixAMDFB::programHdr10Sdp(bool enable)
{
    if (!fMmio || !fHwLock) return false;

    if (!enable) {
        IOLockLock(fHwLock);
        if (rreg32(kDp0SecCntl) == 0xffffffffU) { IOLockUnlock(fHwLock); return false; }
        wreg32(kDp0MsaMisc, 0U);
        IOLockUnlock(fHwLock);
        IOSleep(20); // let panel observe MISC1 bit6 = 0 before stopping VSC stream
        IOLockLock(fHwLock);
        wreg32(kDp0SecCntl, 0U);
        wreg32(kDp0SecCntl1, 0U);
        wreg32(kVpg0MemPwr, 0x00000110U);
        IOLockUnlock(fHwLock);
        return true;
    }

    // Slot 0: DP 1.4 VSC SDP rev 5 — RGB, BT.2020 (SB16=0x06), 10 bpc VESA full range (SB17=0x02)
    static const uint32_t kVscSlot0[9] = {
        0x13050700U, 0U, 0U, 0U, 0U, 0x00000206U, 0U, 0U, 0U
    };
    // Slot 3: CTA-861.3 HDR Static Metadata InfoFrame SDP (v1.3) — Type 1, EOTF = 2 (SMPTE ST 2084 PQ)
    static const uint32_t kHdrSmdSlot3[9] = {
        0x4c1d8700U, 0x00021a01U, 0U, 0U, 0U, 0U, 0U, 0U, 0U
    };

    IOLockLock(fHwLock);
    if (rreg32(kDp0SecCntl) == 0xffffffffU) { IOLockUnlock(fHwLock); return false; }
    wreg32(kVpg0MemPwr, 0x00000001U);
    IODelay(50);
    wreg32(kVpg0GenericStatus, 0x00000010U);
    for (uint32_t k = 0; k < 9; k++) {
        wreg32(kVpg0PacketAccessCtrl, k);
        wreg32(kVpg0PacketData, kVscSlot0[k]);
    }
    for (uint32_t k = 0; k < 9; k++) {
        wreg32(kVpg0PacketAccessCtrl, 27U + k);
        wreg32(kVpg0PacketData, kHdrSmdSlot3[k]);
    }
    wreg32(kVpg0ImmediateUpdate, 0x00000009U); // latch GSP0 + GSP3 immediately
    wreg32(kDp0SecCntl1, 0x00000010U);
    wreg32(kDp0SecCntl, 0x00900001U);          // STREAM_ENABLE | GSP0 | GSP3
    IOLockUnlock(fHwLock);

    // Transmit valid VSC + HDR SMD packets for ~3 frames at 120 Hz before asserting MSA_MISC bit 6.
    IOSleep(25);

    IOLockLock(fHwLock);
    if ((gStrixHdrToneMap == 4) || (fHdr10Active && (gStrixHdrToneMap == 1 || gStrixHdrToneMap == 2))) {
        wreg32(kDp0MsaMisc, 0x00000040U);
    }
    IOLockUnlock(fHwLock);
    return true;
}

// Registers come from include/StrixHdrToneMap.h (MPCC0 OGAM block + DPP0 PRE_DEGAM / CM gamut remap).
// None of them is used by the firmware or by amdgpu on this panel, and the MCM block is not touched.
static constexpr uint32_t kMpcc0MemPwrCtrl   = 0x0900d;    // MPCC_OGAM_MEM_PWR_DIS bit2, PWR_STATE [9:8]
static constexpr uint32_t kMpcc0MemPwrSleep  = 0x00000220; // value found at boot (LUT RAM shut down)
static constexpr uint32_t kOgamControl       = 0x090a8;
static constexpr uint32_t kPreDegam          = 0x041ad;
static constexpr uint32_t kCm0Control        = 0x041e0;    // bit 0 = CM_BYPASS (GOP leaves 1; must be 0 for CM0)
static constexpr uint32_t kCm0PostCscCtrl    = 0x041e1;
static constexpr uint32_t kGamutRemapControl = 0x041ee;
static constexpr uint32_t kGamutRemapSetA0   = 0x041ef;    // 0x041ef..0x041f4
static constexpr uint32_t kGamutRemapSetB0   = 0x041f5;    // 0x041f5..0x041fa
static constexpr uint32_t kCm0BiasCrR        = 0x041fb;
static constexpr uint32_t kCm0BiasYGCbB      = 0x041fc;
static constexpr uint32_t kCm0GamcorCtrl     = 0x041fd;
static constexpr uint32_t kCm0HdrMultCoef    = 0x04247;    // FP0.6.12 (0x1f000 == 1.0 == 80 nits)
static constexpr uint32_t kCm0Dealpha        = 0x0424b;
static constexpr uint32_t kCm0CoefFormat     = 0x0424c;
// DPP0 CM_GAMCOR (dcn_3_5_0_offset.h, BASE_IDX2 0x034c0) and its LUT RAM power
static constexpr uint32_t kCm0GamcorLutIndex = 0x041fe;    // [8:0]
static constexpr uint32_t kCm0GamcorLutData  = 0x041ff;    // [17:0]
static constexpr uint32_t kCm0GamcorLutCtrl  = 0x04200;    // WRITE_COLOR_MASK [2:0] (4 R, 2 G, 1 B), HOST_SEL bit 6 (1 = RAM B)
static constexpr uint32_t kCm0GamcorRamA0    = 0x04201;    // RAMA_START_CNTL_B .. RAMA_REGION_32_33 (35 registers)
static constexpr uint32_t kCm0GamcorRamB0    = 0x04224;    // RAMB_START_CNTL_B .. RAMB_REGION_32_33
static constexpr uint32_t kCm0MemPwrCtrl     = 0x04248;    // GAMCOR_MEM_PWR_FORCE [1:0], GAMCOR_MEM_PWR_DIS bit 2
static constexpr uint32_t kCm0MemPwrStatus   = 0x04249;    // GAMCOR_MEM_PWR_STATE [1:0] (0 = on)

bool StrixAMDFB::pipeColorOwnsGamut(void) const
{
    return gStrixPipeColor && fPipeColor && fPipeColor->active;
}

bool StrixAMDFB::applyPqGamutLocked(bool forceSetA)
{
    return applyColorLocked(forceSetA, false);
}

bool StrixAMDFB::applyColorLocked(bool forceSetA, bool touchGamcor)
{
    uint32_t otg = rreg32(fOtgControlReg);
    if (otg == 0xffffffffU || (otg & 1U) == 0) return false;

    uint32_t words[6];
    const bool owned = pipeColorOwnsGamut();
    if (owned) StrixPipeColor::composeGamutWords(kPanelToBt2020Q20, fPipeColor->cur.matrixQ16, words);
    else StrixPq109::buildPanelToBt2020Words(fNsGainLin[0], fNsGainLin[1], fNsGainLin[2], words);

    uint32_t gamcorCtrl = 0U;
    if (touchGamcor && owned && fPipeColor->dec.useGamcor && gStrixGamcor) {
        if (!loadGamcorLocked(forceSetA, &gamcorCtrl)) {
            gamcorCtrl = 0U;
            OSAddAtomic64(1, &gSpcGamcorFail);
        }
    }

    // CM_GAMUT_REMAP_MODE_CURRENT is bits [3:2] (1 = Set A active, 2 = Set B active).
    uint32_t curMode = (rreg32(kGamutRemapControl) >> 2) & 0x3U;
    bool useSetB = (!forceSetA && curMode == 1U);
    uint32_t baseReg = useSetB ? kGamutRemapSetB0 : kGamutRemapSetA0;
    for (uint32_t i = 0; i < 6U; i++) {
        wreg32(baseReg + i, words[i]);
    }
    if (touchGamcor) {
        wreg32(kCm0GamcorCtrl, gamcorCtrl);
        if (fPipeColor) {
            fPipeColor->gamcorCtrl = gamcorCtrl;
            if (gamcorCtrl == 0U) fPipeColor->loaded = false;
        }
    }
    wreg32(kGamutRemapControl, useSetB ? 2U : 1U);
    // Never apply post-OGAM CSC in non-linear PQ space.
    wreg32(DCN35::MPC_OUT0_CSC_MODE, 0x00000000U);
    if (fPipeColor) for (uint32_t i = 0; i < 6U; i++) fPipeColor->gamutWords[i] = words[i];
    return true;
}

bool StrixAMDFB::loadGamcorLocked(bool forceRamA, uint32_t *ctrlOut)
{
    StrixPipeColorState *st = fPipeColor;
    if (!st) return false;
    const uint32_t hash = spcLutHash(st->cur.lutQ16);
    uint32_t ctrlNow = rreg32(kCm0GamcorCtrl);
    if (ctrlNow == 0xffffffffU) return false;
    if (!forceRamA && st->loaded && st->loadedHash == hash && st->gamcorCtrl != 0U) {
        *ctrlOut = st->gamcorCtrl;
        OSAddAtomic64(1, &gSpcGamcorKept);
        return true;
    }
    for (int t = 0; !forceRamA && t < 10; t++) {
        const bool wantRam = (ctrlNow & 0x3U) == 2U;
        const bool settled = !wantRam || ((((ctrlNow >> 4) & 0x3U) == 2U) && (((ctrlNow >> 2) & 1U) == ((ctrlNow >> 6) & 1U)));
        if (settled) break;
        IOSleep(1);
        ctrlNow = rreg32(kCm0GamcorCtrl);
    }
    const uint32_t pwr = rreg32(kCm0MemPwrCtrl);
    wreg32(kCm0MemPwrCtrl, (pwr & ~0x7U) | 0x4U);
    bool awake = false;
    for (int t = 0; t < 200; t++) {
        if ((rreg32(kCm0MemPwrStatus) & 0x3U) == 0U) { awake = true; break; }
        IODelay(1);
    }
    if (!awake) return false;
    StrixPipeColor::buildGamcorPlan(st->cur.lutQ16, &st->plan);
    const bool curIsRamA = (((ctrlNow >> 4) & 0x3U) == 2U) && (((ctrlNow >> 6) & 0x1U) == 0U);
    const bool useB = !forceRamA && curIsRamA;
    const uint32_t base = useB ? kCm0GamcorRamB0 : kCm0GamcorRamA0;
    for (uint32_t i = 0; i < 35U; i++) wreg32(base + i, st->plan.setup[i]);
    static const uint32_t kChanMask[3] = { 4U, 2U, 1U };
    for (uint32_t c = 0; c < 3U; c++) {
        wreg32(kCm0GamcorLutCtrl, (useB ? 0x40U : 0U) | kChanMask[c]);
        for (uint32_t j = 0; j < SPC_PWL_POINTS; j++) {
            wreg32(kCm0GamcorLutIndex, j);
            wreg32(kCm0GamcorLutData, st->plan.data[c][j]);
        }
    }
    st->loadedHash = hash;
    st->loaded = true;
    *ctrlOut = 2U | (useB ? 4U : 0U);
    OSAddAtomic64(1, &gSpcGamcorLoads);
    return true;
}

IOReturn StrixAMDFB::setPipeColor(const StrixPipeColorV1 *pc)
{
    OSAddAtomic64(1, &gSpcCalls);
    if (!pc || pc->magic != STRIX_PIPE_COLOR_MAGIC || pc->size != sizeof(StrixPipeColorV1) || pc->head != 0U) {
        OSAddAtomic64(1, &gSpcBad);
        return kIOReturnBadArgument;
    }
    if (!gStrixPipeColor) { OSAddAtomic64(1, &gSpcIgnored); return kIOReturnSuccess; }
    if (!fMmio || !fHwLock) return kIOReturnNotReady;
    if (!fPipeColor) {
        StrixPipeColorState *st = static_cast<StrixPipeColorState *>(IOMallocZero(sizeof(StrixPipeColorState)));
        if (!st) return kIOReturnNoMemory;
        IOLockLock(fHwLock);
        if (!fPipeColor) { fPipeColor = st; st = nullptr; }
        IOLockUnlock(fHwLock);
        if (st) IOFree(st, sizeof(StrixPipeColorState));
    }
    IOLockLock(fHwLock);
    StrixPipeColorState *st = fPipeColor;
    st->cur = *pc;
    st->dec = StrixPipeColor::decideMode(st->cur, gStrixGamcor != 0, gStrixEnc22Mode);
    st->active = true;
    OSAddAtomic64(1, st->dec.lutClass == StrixPipeColor::kLutIdentity ? &gSpcIdent :
                     st->dec.lutClass == StrixPipeColor::kLutEnc22 ? &gSpcEnc22 :
                     st->dec.lutClass == StrixPipeColor::kLutEnc22Toe ? &gSpcEnc22Toe : &gSpcOther);
    if (st->dec.approx) OSAddAtomic64(1, &gSpcApprox);
    if (st->dec.matrixOffset) OSAddAtomic64(1, &gSpcOffset);
    if (fHdrToneMapKind != 4) {
        OSAddAtomic64(1, &gSpcModeSkip);
        IOLockUnlock(fHwLock);
        return kIOReturnSuccess;
    }
    if (applyColorLocked(false, true)) OSAddAtomic64(1, &gSpcApplied);
    IOLockUnlock(fHwLock);
    return kIOReturnSuccess;
}

void StrixAMDFB::pipeColorReapply(void)
{
    if (!fMmio || !fHwLock || !fPipeColor) return;
    IOLockLock(fHwLock);
    fPipeColor->dec = StrixPipeColor::decideMode(fPipeColor->cur, gStrixGamcor != 0, gStrixEnc22Mode);
    fPipeColor->loaded = false;
    if (fHdrToneMapKind == 4) applyColorLocked(false, true);
    IOLockUnlock(fHwLock);
}

void StrixAMDFB::pipeColorStatus(char *buf, size_t len)
{
    const StrixPipeColorState *st = fPipeColor;
    const uint32_t ctrl = fMmio ? rreg32(kCm0GamcorCtrl) : 0U;
    const uint32_t gctl = fMmio ? rreg32(kGamutRemapControl) : 0U;
    snprintf(buf, len,
             "enabled=%d gamcor_enabled=%d calls=%lld bad=%lld ignored=%lld applied=%lld ident=%lld enc22=%lld other=%lld "
             "approx=%lld offset=%lld mode_skip=%lld gamcor_loads=%lld gamcor_kept=%lld gamcor_fail=%lld | active=%d "
             "class=%d mat_ident=%d use_gamcor=%d diff_ident=%d diff_enc22=%d txn=%u words=[%08x %08x %08x %08x %08x %08x] "
             "CM_GAMCOR_CONTROL=0x%x GAMUT_REMAP_CONTROL=0x%x | enc22_mode=%d enc22_toe=%lld diff_enc22_body=%d",
             gStrixPipeColor, gStrixGamcor, gSpcCalls, gSpcBad, gSpcIgnored, gSpcApplied, gSpcIdent, gSpcEnc22, gSpcOther,
             gSpcApprox, gSpcOffset, gSpcModeSkip, gSpcGamcorLoads, gSpcGamcorKept, gSpcGamcorFail,
             st ? (int)st->active : 0, st ? (int)st->dec.lutClass : -1, st ? (int)st->dec.matrixIdentity : -1,
             st ? (int)st->dec.useGamcor : -1, st ? st->dec.diffIdent : -1, st ? st->dec.diffEnc : -1, st ? st->cur.txnId : 0U,
             st ? st->gamutWords[0] : 0U, st ? st->gamutWords[1] : 0U, st ? st->gamutWords[2] : 0U,
             st ? st->gamutWords[3] : 0U, st ? st->gamutWords[4] : 0U, st ? st->gamutWords[5] : 0U, ctrl, gctl,
             gStrixEnc22Mode, gSpcEnc22Toe, st ? st->dec.diffEncBody : -1);
}

bool StrixAMDFB::programHdrToneMap(int kind)
{
    if (!fMmio || !fHwLock) return false;
    IOLockLock(fHwLock);
    if (rreg32(kOgamControl) == 0xffffffffU) { IOLockUnlock(fHwLock); return false; }
    if (kind == 0) {
        wreg32(kPreDegam, 0);
        wreg32(kCm0Control, 1U);                        // restore GOP CM_BYPASS = 1
        wreg32(kGamutRemapControl, 0);
        wreg32(kCm0HdrMultCoef, StrixPq109::kHdrMultIdentity);
        wreg32(kOgamControl, 0);
        applyHardwareCscLocked(fNsGainSdr[0], fNsGainSdr[1], fNsGainSdr[2]);
        IOLockUnlock(fHwLock);
        IOSleep(20);                                    // let OGAM_MODE=bypass latch before the RAM sleeps
        IOLockLock(fHwLock);
        if (fHdrToneMapKind == 0) wreg32(kMpcc0MemPwrCtrl, kMpcc0MemPwrSleep);
        IOLockUnlock(fHwLock);
        return true;
    }

    if (kind == 4) {
        if (fCurrentMillinits > 0U && fCurrentHdrMult == 0U) {
            fCurrentHdrMult = StrixPq109::cfU6M12FromMillinits(fCurrentMillinits);
        }
        const size_t n = sizeof(kStrixB109OgamRam) / sizeof(kStrixB109OgamRam[0]);
        wreg32(kStrixB109OgamRam[0].addr, kStrixB109OgamRam[0].value); // wake OGAM LUT RAM
        bool awake = false;
        for (int t = 0; t < 100; t++) {
            if (((rreg32(kMpcc0MemPwrCtrl) >> 8) & 3U) == 0) { awake = true; break; }
            IODelay(10);
        }
        if (!awake) { IOLockUnlock(fHwLock); return false; }
        for (size_t i = 1; i < n; i++) {
            wreg32(kStrixB109OgamRam[i].addr, kStrixB109OgamRam[i].value);
        }
        // Stage CM0 clean sub-blocks, panel->BT.2020 (+ Night Shift) matrix, and current HDR_MULT while CM_BYPASS=1
        wreg32(kCm0Control, 1U);
        wreg32(kCm0PostCscCtrl, 0U);
        wreg32(kCm0BiasCrR, 0U);
        wreg32(kCm0BiasYGCbB, 0U);
        wreg32(kCm0GamcorCtrl, 0U);
        wreg32(kCm0Dealpha, 0U);
        wreg32(kCm0CoefFormat, 0U);
        applyColorLocked(true, pipeColorOwnsGamut());
        wreg32(kCm0HdrMultCoef, fCurrentHdrMult);
        // Enable ROM gamma 2.2 PRE_DEGAM, un-bypass CM0, and switch MPCC0 OGAM to RAM A
        wreg32(kPreDegam, 0x00000011U);
        wreg32(kCm0Control, 0x00000000U);
        wreg32(kOgamControl, 0x00000002U);
        bool ok = ((rreg32(kPreDegam) & 0x7fU) == 0x11U) && ((rreg32(kCm0Control) & 0x1U) == 0U);
        IOLockUnlock(fHwLock);
        return ok;
    }

    const StrixRegWrite *tbl = (kind == 2) ? kStrixHdr10BoostMap : kStrixHdrSdrFallbackMap;
    const size_t n = (kind == 2)
        ? (sizeof(kStrixHdr10BoostMap) / sizeof(kStrixHdr10BoostMap[0]))
        : (sizeof(kStrixHdrSdrFallbackMap) / sizeof(kStrixHdrSdrFallbackMap[0]));

    wreg32(tbl[0].addr, tbl[0].value);                  // wake the OGAM LUT RAM
    bool awake = false;
    for (int t = 0; t < 100; t++) {
        if (((rreg32(kMpcc0MemPwrCtrl) >> 8) & 3U) == 0) { awake = true; break; }
        IODelay(10);
    }
    if (!awake) { IOLockUnlock(fHwLock); return false; }
    for (size_t i = 1; i < n; i++) wreg32(tbl[i].addr, tbl[i].value);
    bool ok = ((rreg32(kPreDegam) & 0x7fU) == 0x51U);
    IOLockUnlock(fHwLock);
    return ok;
}

// ----------------------------------------------------------------------------
// 10-bit scan-out: HUBP0 SURFACE_PIXEL_FORMAT + FMT spatial dither, as amdgpu programs them.
// The DP link already runs at 10 bpc (DP_PIXEL_FORMAT 0x42000000, same as Linux), so no link,
// MSA or SDP register is touched. HUBP surface registers are double-buffered and latch at the
// next VUPDATE, together with the SDMA scan-buffer flip PhxBringup issues right after.
// debug.strix_dither: 1 (default) = 10-bit spatial dither while 30-bit frames are shown.
// ----------------------------------------------------------------------------

IOReturn StrixAMDFB::setScanoutFormat(uint32_t bpc, bool force)
{
    if (bpc != 8 && bpc != 10) return kIOReturnBadArgument;
    if (bpc == 10 && !fEnable30Bit) return kIOReturnUnsupported;
    if (!fMmio || !fHwLock) return kIOReturnNotReady;
    const uint32_t want = (bpc == 10) ? DCN35::SURF_FMT_ARGB2101010 : DCN35::SURF_FMT_ARGB8888;
    if (!force && want == fScanoutPixFmt) return kIOReturnSuccess;

    IOLockLock(fHwLock);
    uint32_t cfg = rreg32(DCN35::HUBP0_DCSURF_SURFACE_CONFIG);
    if (cfg == 0xffffffffU) { IOLockUnlock(fHwLock); return kIOReturnNotReady; }
    uint32_t cur = cfg & 0x7fU;
    if (cur != DCN35::SURF_FMT_ARGB8888 && cur != DCN35::SURF_FMT_ARGB2101010) {
        // Something else owns the plane (unexpected format): leave it alone.
        IOLockUnlock(fHwLock);
        return kIOReturnUnsupported;
    }
    wreg32(DCN35::HUBP0_DCSURF_SURFACE_CONFIG, (cfg & ~0x7fU) | want);
    wreg32(DCN35::FMT0_FMT_BIT_DEPTH_CONTROL, (bpc == 10 && gStrixDither) ? DCN35::FMT_DITHER_10BPC : 0U);
    fScanoutPixFmt = want;
    IOLockUnlock(fHwLock);

    setProperty("StrixScanoutBpc", bpc, 32);
    IOLog("StrixFB: scan-out surface -> %s%s\n",
          bpc == 10 ? "ARGB2101010 (10 bpc)" : "ARGB8888",
          force ? " (wake force)" : "");
    return kIOReturnSuccess;
}

void StrixAMDFB::wakeRefresh(void)
{
    const bool running10Bit = fEnable30Bit &&
                              (fScanoutPixFmt == DCN35::SURF_FMT_ARGB2101010 ||
                               (fScanoutPixFmt == 0U && fCurrentDepth == 1));
    if (running10Bit) {
        setScanoutFormat(10U, true);
    }

    if (fMmio && fHwLock && fDrrSupported && fPrimaryRateCount > 1U) {
        const PrimaryModeEntry *activeEntry = findPrimaryMode(fCurrentMode);
        if (activeEntry && activeEntry->vTotal != 0U) {
            const uint32_t rawVt = rreg32(DCN35::OTG0_V_TOTAL);
            if (rawVt != 0xffffffffU) {
                const uint32_t curVTotal = (rawVt & 0xffffU) + 1U;
                if (curVTotal != activeEntry->vTotal && activeEntry->vTotal != fGopDefaultVTotal) {
                    switchRefreshModeHardware(fCurrentMode);
                }
            }
        }
    }

    const bool pqActiveNow = fPqPipeActive || fHdrSdpActive || fHdrToneMapKind != 0 ||
                             gStrixHdrToneMap == 4 || fHdr10Active;
    if (pqActiveNow) {
        refreshHdrHardwareState(true);
    } else if (fMmio && fHwLock) {
        if (fNsGainSdr[0] != 8192U || fNsGainSdr[1] != 8192U || fNsGainSdr[2] != 8192U) {
            IOLockLock(fHwLock);
            applyHardwareCscLocked(fNsGainSdr[0], fNsGainSdr[1], fNsGainSdr[2]);
            IOLockUnlock(fHwLock);
        }
        if (fBacklightBackend != kBacklightNone) {
            uint32_t targetMn = fXdrOverrideActive ? DCN35::OLED_MAX_HDR_MILLINITS : fSavedSdrMillinits;
            setPanelMillinits(targetMn, 12, false);
        }
    }

    if (fCurProgrammed) {
        cursorReprogram();
    } else if (fCurReady) {
        cursorApplyColor();
    }
    if (fExtFb) {
        fExtFb->forceWake();
    }
}

// IOFBTimingRange is copied by CoreDisplay (IODisplayInstallTimings) into IOFBConnect+0x128;
// Display::SupportsHDRMode() requires supportedDynamicRangeModes & kIORangeDynamicRangeHDR10.
// Ranges are deliberately generous so IOCheckTimingWithDisplay never culls our fixed modes.
void StrixAMDFB::publishTimingRange(void)
{
    IODisplayTimingRangeV2 r;
    bzero(&r, sizeof(r));
    uint64_t minClk = ~0ULL;
    uint64_t maxClk = 0ULL;
    uint32_t maxHz = 60U;
    uint32_t refHTotal = fHwHTotal ? fHwHTotal : (fWidth + 160U);
    for (uint32_t modeIdx = 0U; modeIdx < fPrimaryRateCount; modeIdx++) {
        const PrimaryModeEntry &modeRef = fPrimaryModes[modeIdx];
        uint64_t modeClk = modeRef.pixelClockHz;
        if (modeClk == 0ULL) {
            modeClk = ((uint64_t)modeRef.hTotal * (uint64_t)modeRef.vTotal * (uint64_t)modeRef.refreshMilliHz) / 1000ULL;
        }
        if (modeClk > 0ULL && modeClk < minClk) minClk = modeClk;
        if (modeClk > maxClk) maxClk = modeClk;
        uint32_t modeHz = (modeRef.refreshMilliHz + 500U) / 1000U;
        if (modeHz > maxHz) maxHz = modeHz;
        if (modeRef.hTotal > 0U) refHTotal = modeRef.hTotal;
    }
    if (maxClk == 0ULL) {
        maxClk = ((uint64_t)refHTotal * (uint64_t)(fHeight + 45U) * 60000ULL) / 1000ULL;
        minClk = maxClk;
    }
    if (fEdidMaxVRate > maxHz && fEdidMaxVRate <= 480U) {
        maxHz = fEdidMaxVRate;
    }
    uint32_t scaledMaxW = maxScaledWidth();
    uint32_t scaledMaxH = maxScaledHeight();
    uint32_t activeMaxW = (scaledMaxW > 8192U) ? scaledMaxW : 8192U;
    uint32_t activeMaxH = (scaledMaxH > 8192U) ? scaledMaxH : 8192U;
    uint32_t minLineVal = (refHTotal > 0U) ? (uint32_t)((minClk / refHTotal) / 2ULL) : 15000U;
    uint32_t maxLineVal = (refHTotal > 0U) ? (uint32_t)((maxClk / refHTotal) * 2ULL) : 300000U;
    if (minLineVal == 0U) minLineVal = 15000U;
    if (maxLineVal < minLineVal) maxLineVal = minLineVal * 2U;
    r.version                       = kIOTimingRangeV2;
    r.minPixelClock                 = minClk - (minClk / 10ULL);
    r.maxPixelClock                 = maxClk + (maxClk / 10ULL);
    r.maxPixelError                 = 0;
    r.supportedSyncFlags            = kIORangeSupportsSeparateSyncs;
    r.minFrameRate                  = 24;
    r.maxFrameRate                  = maxHz + 1U;
    r.minLineRate                   = minLineVal;
    r.maxLineRate                   = maxLineVal;
    r.maxHorizontalTotal            = activeMaxW;
    r.maxVerticalTotal              = activeMaxH;
    r.charSizeHorizontalActive = r.charSizeHorizontalBlanking = r.charSizeHorizontalSyncOffset =
    r.charSizeHorizontalSyncPulse = r.charSizeVerticalActive = r.charSizeVerticalBlanking =
    r.charSizeVerticalSyncOffset = r.charSizeVerticalSyncPulse = r.charSizeHorizontalBorderLeft =
    r.charSizeHorizontalBorderRight = r.charSizeVerticalBorderTop = r.charSizeVerticalBorderBottom =
    r.charSizeHorizontalTotal = r.charSizeVerticalTotal = 1;
    r.minHorizontalActiveClocks     = 640;   r.maxHorizontalActiveClocks     = activeMaxW;
    r.minHorizontalBlankingClocks   = 1;     r.maxHorizontalBlankingClocks   = 4096;
    r.minHorizontalSyncOffsetClocks = 1;     r.maxHorizontalSyncOffsetClocks = 4096;
    r.minHorizontalPulseWidthClocks = 1;     r.maxHorizontalPulseWidthClocks = 4096;
    r.minVerticalActiveClocks       = 480;   r.maxVerticalActiveClocks       = activeMaxH;
    r.minVerticalBlankingClocks     = 1;     r.maxVerticalBlankingClocks     = 8192;
    r.minVerticalSyncOffsetClocks   = 1;     r.maxVerticalSyncOffsetClocks   = 8192;
    r.minVerticalPulseWidthClocks   = 1;     r.maxVerticalPulseWidthClocks   = 8192;
    r.maxNumLinks                   = 1;
    r.supportedPixelEncoding        = kIORangePixelEncodingRGB444;
    r.supportedBitsPerColorComponent= fEnable30Bit
                                    ? (kIORangeBitsPerColorComponent8 | kIORangeBitsPerColorComponent10)
                                    : kIORangeBitsPerColorComponent8;
    r.supportedColorimetryModes     = kIORangeColorimetryNativeRGB | kIORangeColorimetrysRGB |
                                      kIORangeColorimetryDCIP3 | kIORangeColorimetryBT2020 |
                                      kIORangeColorimetryBT2100;
    r.supportedDynamicRangeModes    = (fExposeHdr10Twins || fIsSamsungAtna40 || fEdidSupportsHdr10)
                                    ? (kIORangeDynamicRangeSDR | kIORangeDynamicRangeHDR10)
                                    : kIORangeDynamicRangeSDR;
    OSData *d = OSData::withBytes(&r, sizeof(r));
    if (d) {
        setProperty(kIOFBTimingRangeKey, d);
        d->release();
    }
}

void StrixAMDFB::publishScalerInfo(void)
{
    IODisplayScalerInformation scalerInfo;
    bzero(&scalerInfo, sizeof(scalerInfo));
    scalerInfo.version             = 0;
    scalerInfo.scalerFeatures      = kIOScaleCanUpSamplePixels | kIOScaleCanDownSamplePixels;
    scalerInfo.maxHorizontalPixels = maxScaledWidth();
    scalerInfo.maxVerticalPixels   = maxScaledHeight();
    OSData *data = OSData::withBytes(&scalerInfo, sizeof(scalerInfo));
    if (data) {
        setProperty(kIOFBScalerInfoKey, data);
        data->release();
    }
}

bool StrixAMDFB::switchRefreshModeHardware(IODisplayModeID targetMode)
{
    if (!fMmio || !fHwLock || !fDrrSupported) return false;

    const PrimaryModeEntry *targetEntry = findPrimaryMode(targetMode);
    if (!targetEntry || targetEntry->vTotal <= fHeight) return false;

    uint32_t targetVTotal = targetEntry->vTotal;
    uint32_t targetRegVal = targetVTotal - 1U;
    uint32_t targetMHz    = targetEntry->refreshMilliHz;

    IOLockLock(fHwLock);
    uint32_t otg = rreg32(fOtgControlReg);
    if (otg == 0xffffffffU || (otg & 1U) == 0) {
        IOLockUnlock(fHwLock);
        return false;
    }

    // Wait for safe active scanline region (100 .. fHeight - 200) so shrinking
    // V_TOTAL from 3839 -> 1919 never strands OTG V_COUNT past V_TOTAL!
    uint32_t safeUpper = (fHeight > 300) ? (fHeight - 200) : 1500U;
    for (int i = 0; i < 400; i++) {
        uint32_t vpos = rreg32(fOtgVertPosReg) & 0xffffU;
        if (vpos >= 100U && vpos <= safeUpper) break;
        IODelay(40);
    }

    wreg32(DCN35::OTG0_V_TOTAL, targetRegVal);
    IOLockUnlock(fHwLock);

    fCurrentMode    = targetMode;
    fVTotal         = targetVTotal;
    fRefreshMilliHz = targetMHz;
    fFrameNs        = 1000000000000ULL / targetMHz;
    nanoseconds_to_absolutetime(fFrameNs, &gPhxFrameAbs);
    gPhxFrameAbsHead[0] = gPhxFrameAbs;

    setProperty("PhxFBRefreshMilliHz", fRefreshMilliHz, 32);
    setProperty("PhxFBVTotal", fVTotal, 32);

    IOLog("StrixFB: Zero-blackout native mode switch -> %u Hz (V_TOTAL=%u)\n",
          targetMHz / 1000U, targetVTotal);
    return true;
}

// ----------------------------------------------------------------------------
// 4. DCN 3.5 DP_AUX0 Hardware Driver -> Samsung TCON DPCD 0x00320
//    Bit-for-bit identical to hardware-verified mesboot / oledbrightnessd
// ----------------------------------------------------------------------------
int StrixAMDFB::auxXferLocked(uint8_t reqCmd, uint32_t dpcdAddr,
                              const uint8_t *wdata, uint32_t len, uint8_t *rdata)
{
    if (!fMmio || len == 0 || len > 16) return -1;
    uint32_t otg = rreg32(fOtgControlReg);
    if (otg == 0xffffffffU || (otg & 1U) == 0) return -1;

    wreg32(DCN35::DP_AUX0_ARB_CONTROL, 0x00010000U);
    bool arbOk = false;
    for (int i = 0; i < 400; i++) {
        uint32_t arb = rreg32(DCN35::DP_AUX0_ARB_CONTROL);
        if (arb != 0xffffffffU && (arb & 0x0cU) == 0x04U) {
            arbOk = true;
            break;
        }
        IODelay(25);
    }
    if (!arbOk) {
        wreg32(DCN35::DP_AUX0_ARB_CONTROL, 0x00020000U);
        return -1;
    }

    uint32_t ictrl = rreg32(DCN35::DP_AUX0_SW_INT_CONTROL);
    wreg32(DCN35::DP_AUX0_SW_INT_CONTROL, ictrl | 0x2U);

    bool isRead = (reqCmd & 0x10U) != 0;
    uint32_t txBytes = isRead ? 4U : (len + 4U);
    wreg32(DCN35::DP_AUX0_SW_CONTROL, txBytes << 16);

    uint32_t b0 = (uint32_t)(reqCmd | ((dpcdAddr >> 16) & 0x0fU));
    wreg32(DCN35::DP_AUX0_SW_DATA, 0x80000000U | (b0 << 8));
    wreg32(DCN35::DP_AUX0_SW_DATA, dpcdAddr & 0xff00U);
    wreg32(DCN35::DP_AUX0_SW_DATA, (dpcdAddr & 0xffU) << 8);
    wreg32(DCN35::DP_AUX0_SW_DATA, ((len - 1U) & 0xffU) << 8);

    if (!isRead && wdata) {
        for (uint32_t i = 0; i < len; i++) {
            wreg32(DCN35::DP_AUX0_SW_DATA, ((uint32_t)wdata[i]) << 8);
        }
    }

    wreg32(DCN35::DP_AUX0_SW_CONTROL, (txBytes << 16) | 0x1U);

    uint32_t status = 0;
    bool done = false;
    for (int i = 0; i < 400; i++) {
        status = rreg32(DCN35::DP_AUX0_SW_STATUS);
        if (status != 0xffffffffU && (status & 0x1U) != 0) {
            done = true;
            break;
        }
        IODelay(25);
    }
    if (!done) {
        wreg32(DCN35::DP_AUX0_ARB_CONTROL, 0x00020000U);
        return -2;
    }

    int ret = -3;
    if ((status & 0xde5580U) == 0) {
        uint32_t replyBytes = (status >> 24) & 0x1fU;
        if (replyBytes > 0) {
            uint8_t rbuf[32];
            bzero(rbuf, sizeof(rbuf));
            wreg32(DCN35::DP_AUX0_SW_DATA, 0x80000001U);
            for (uint32_t i = 0; i <= replyBytes; i++) {
                uint32_t w = rreg32(DCN35::DP_AUX0_SW_DATA);
                uint32_t idx = (w >> 16) & 0x1fU;
                if (idx < replyBytes) {
                    rbuf[idx] = (uint8_t)((w >> 8) & 0xffU);
                }
            }
            ret = (int)(rbuf[0] & 0x30U);
            if (ret == 0 && isRead && rdata && replyBytes >= 2U) {
                uint32_t ncopy = replyBytes - 1U;
                if (ncopy > len) ncopy = len;
                bcopy(&rbuf[1], rdata, ncopy);
            }
        } else {
            ret = -2;
        }
    }

    ictrl = rreg32(DCN35::DP_AUX0_SW_INT_CONTROL);
    wreg32(DCN35::DP_AUX0_SW_INT_CONTROL, ictrl | 0x2U);
    wreg32(DCN35::DP_AUX0_ARB_CONTROL, 0x00020000U);
    return ret;
}

bool StrixAMDFB::dpcdReadLocked(uint32_t dpcdAddr, uint8_t *outBuf, uint32_t len)
{
    for (int tries = 0; tries < 7; tries++) {
        int rc = auxXferLocked(0x90U, dpcdAddr, nullptr, len, outBuf);
        if (rc == 0) return true;
        if (rc != 0x20) break;
        IODelay(300);
    }
    return false;
}

bool StrixAMDFB::dpcdWrite6Locked(uint32_t dpcdAddr, const uint8_t data[6])
{
    return dpcdWriteLocked(dpcdAddr, data, 6U);
}

bool StrixAMDFB::dpcdWriteLocked(uint32_t dpcdAddr, const uint8_t *data, uint32_t len)
{
    if (!data || len == 0U || len > 16U) return false;
    for (uint32_t tryIdx = 0U; tryIdx < 7U; tryIdx++) {
        int retCode = auxXferLocked(0x80U, dpcdAddr, data, len, nullptr);
        if ((retCode & ~0x10) == 0) return true;
        if (retCode != 0x20) break;
        IODelay(300);
    }
    return false;
}

int StrixAMDFB::auxI2cXferLocked(uint8_t reqCmd, uint32_t i2cAddr,
                                 const uint8_t *wdata, uint32_t len,
                                 uint8_t *rdata, uint32_t *gotLenOut)
{
    if (gotLenOut) *gotLenOut = 0U;
    if (!fMmio || len > 16U) return -1;
    uint32_t otgVal = rreg32(fOtgControlReg);
    if (otgVal == 0xffffffffU || (otgVal & 1U) == 0U) return -1;

    wreg32(DCN35::DP_AUX0_ARB_CONTROL, 0x00010000U);
    bool arbOk = false;
    for (uint32_t pollIdx = 0U; pollIdx < 400U; pollIdx++) {
        uint32_t arbVal = rreg32(DCN35::DP_AUX0_ARB_CONTROL);
        if (arbVal != 0xffffffffU && (arbVal & 0x0cU) == 0x04U) {
            arbOk = true;
            break;
        }
        IODelay(25);
    }
    if (!arbOk) {
        wreg32(DCN35::DP_AUX0_ARB_CONTROL, 0x00020000U);
        return -1;
    }

    uint32_t intCtrl = rreg32(DCN35::DP_AUX0_SW_INT_CONTROL);
    wreg32(DCN35::DP_AUX0_SW_INT_CONTROL, intCtrl | 0x2U);

    bool isRead = (reqCmd & 0x10U) != 0U;
    uint32_t txBytes = (len == 0U) ? 3U : (isRead ? 4U : (len + 4U));
    wreg32(DCN35::DP_AUX0_SW_CONTROL, txBytes << 16);

    uint32_t headerByte0 = (uint32_t)(reqCmd | ((i2cAddr >> 16) & 0x0fU));
    wreg32(DCN35::DP_AUX0_SW_DATA, 0x80000000U | (headerByte0 << 8));
    wreg32(DCN35::DP_AUX0_SW_DATA, i2cAddr & 0xff00U);
    wreg32(DCN35::DP_AUX0_SW_DATA, (i2cAddr & 0xffU) << 8);
    if (len > 0U) {
        wreg32(DCN35::DP_AUX0_SW_DATA, ((len - 1U) & 0xffU) << 8);
        if (!isRead && wdata) {
            for (uint32_t byteIdx = 0U; byteIdx < len; byteIdx++) {
                wreg32(DCN35::DP_AUX0_SW_DATA, ((uint32_t)wdata[byteIdx]) << 8);
            }
        }
    }

    wreg32(DCN35::DP_AUX0_SW_CONTROL, (txBytes << 16) | 0x1U);

    uint32_t statusVal = 0U;
    bool doneFlag = false;
    for (uint32_t pollIdx = 0U; pollIdx < 400U; pollIdx++) {
        statusVal = rreg32(DCN35::DP_AUX0_SW_STATUS);
        if (statusVal != 0xffffffffU && (statusVal & 0x1U) != 0U) {
            doneFlag = true;
            break;
        }
        IODelay(25);
    }
    if (!doneFlag) {
        wreg32(DCN35::DP_AUX0_ARB_CONTROL, 0x00020000U);
        return -2;
    }

    int retCode = -3;
    if ((statusVal & 0xde5580U) == 0U) {
        uint32_t replyBytes = (statusVal >> 24) & 0x1fU;
        if (replyBytes > 0U) {
            uint8_t replyBuf[32];
            bzero(replyBuf, sizeof(replyBuf));
            wreg32(DCN35::DP_AUX0_SW_DATA, 0x80000001U);
            for (uint32_t readIdx = 0U; readIdx <= replyBytes; readIdx++) {
                uint32_t fifoWord = rreg32(DCN35::DP_AUX0_SW_DATA);
                uint32_t slotIdx = (fifoWord >> 16) & 0x1fU;
                if (slotIdx < replyBytes) {
                    replyBuf[slotIdx] = (uint8_t)((fifoWord >> 8) & 0xffU);
                }
            }
            uint32_t auxStatus = replyBuf[0] & 0x30U;
            uint32_t i2cStatus = replyBuf[0] & 0xc0U;
            if (auxStatus == 0x20U || i2cStatus == 0x80U) {
                retCode = 0x20;
            } else if (auxStatus == 0x00U && i2cStatus == 0x00U) {
                retCode = 0;
                if (isRead && rdata && replyBytes >= 2U) {
                    uint32_t copyLen = replyBytes - 1U;
                    if (copyLen > len) copyLen = len;
                    bcopy(&replyBuf[1], rdata, copyLen);
                    if (gotLenOut) *gotLenOut = copyLen;
                }
            } else {
                retCode = 0x10;
            }
        } else {
            retCode = -2;
        }
    }

    intCtrl = rreg32(DCN35::DP_AUX0_SW_INT_CONTROL);
    wreg32(DCN35::DP_AUX0_SW_INT_CONTROL, intCtrl | 0x2U);
    wreg32(DCN35::DP_AUX0_ARB_CONTROL, 0x00020000U);
    return retCode;
}

bool StrixAMDFB::readEdidBlockLocked(uint32_t blockIdx, uint8_t outBlock[128])
{
    if (!outBlock || blockIdx >= 4U) return false;
    bzero(outBlock, 128U);
    uint8_t segVal = (uint8_t)(blockIdx >> 1);
    uint8_t offsetVal = (uint8_t)((blockIdx & 1U) * 128U);

    if (segVal > 0U) {
        bool segOk = false;
        for (uint32_t tryIdx = 0U; tryIdx < 12U; tryIdx++) {
            int retCode = auxI2cXferLocked(0x40U, 0x30U, &segVal, 1U, nullptr, nullptr);
            if (retCode == 0) {
                segOk = true;
                break;
            }
            if (retCode != 0x20) break;
            IODelay(400);
        }
        if (!segOk) {
            auxI2cXferLocked(0x00U, 0x50U, nullptr, 0U, nullptr, nullptr);
            return false;
        }
    }

    bool offOk = false;
    for (uint32_t tryIdx = 0U; tryIdx < 12U; tryIdx++) {
        int retCode = auxI2cXferLocked(0x40U, 0x50U, &offsetVal, 1U, nullptr, nullptr);
        if (retCode == 0) {
            offOk = true;
            break;
        }
        if (retCode != 0x20) break;
        IODelay(400);
    }
    if (!offOk) {
        auxI2cXferLocked(0x00U, 0x50U, nullptr, 0U, nullptr, nullptr);
        return false;
    }

    uint32_t receivedBytes = 0U;
    uint32_t guardSteps = 0U;
    while (receivedBytes < 128U && guardSteps < 96U) {
        guardSteps++;
        uint32_t reqLen = 128U - receivedBytes;
        if (reqLen > 16U) reqLen = 16U;
        uint32_t gotLen = 0U;
        int retCode = -1;
        for (uint32_t tryIdx = 0U; tryIdx < 12U; tryIdx++) {
            retCode = auxI2cXferLocked(0x50U, 0x50U, nullptr, reqLen, outBlock + receivedBytes, &gotLen);
            if (retCode == 0) break;
            if (retCode != 0x20) break;
            IODelay(400);
        }
        if (retCode != 0 || gotLen == 0U) {
            auxI2cXferLocked(0x00U, 0x50U, nullptr, 0U, nullptr, nullptr);
            return false;
        }
        receivedBytes += gotLen;
    }

    auxI2cXferLocked(0x00U, 0x50U, nullptr, 0U, nullptr, nullptr);
    return receivedBytes == 128U;
}

void StrixAMDFB::readPrimaryEdidLocked(void)
{
    fEdidLen = 0U;
    bzero(fEdid, sizeof(fEdid));
    uint8_t blockBuf[128];
    if (!readEdidBlockLocked(0U, blockBuf)) {
        return;
    }
    if (blockBuf[0] != 0x00U || blockBuf[1] != 0xffU || blockBuf[2] != 0xffU || blockBuf[3] != 0xffU ||
        blockBuf[4] != 0xffU || blockBuf[5] != 0xffU || blockBuf[6] != 0xffU || blockBuf[7] != 0x00U) {
        return;
    }
    if (!edidBlockChecksumOk(blockBuf)) {
        return;
    }
    bcopy(blockBuf, fEdid, 128U);
    fEdidLen = 128U;

    uint32_t extCount = blockBuf[126];
    uint32_t totalBlocks = 1U + extCount;
    if (totalBlocks > 4U) totalBlocks = 4U;
    for (uint32_t blockIdx = 1U; blockIdx < totalBlocks; blockIdx++) {
        if (!readEdidBlockLocked(blockIdx, blockBuf)) {
            break;
        }
        if (!edidBlockChecksumOk(blockBuf)) {
            break;
        }
        bcopy(blockBuf, fEdid + (blockIdx * 128U), 128U);
        fEdidLen = (blockIdx + 1U) * 128U;
    }
}

void StrixAMDFB::appendPrimaryEdidTiming(const PrimaryEdidTiming &timingEntry)
{
    if (fEdidTimingCount >= 16U) return;
    if (timingEntry.width < 640U || timingEntry.height < 480U) return;
    if (timingEntry.hTotal <= timingEntry.width || timingEntry.vTotal <= timingEntry.height) return;
    if (timingEntry.pixelClockHz == 0ULL || timingEntry.refreshMilliHz < 23000U || timingEntry.refreshMilliHz > 480000U) return;
    fEdidTimings[fEdidTimingCount++] = timingEntry;
    uint32_t entryHz = (timingEntry.refreshMilliHz + 500U) / 1000U;
    if (entryHz > fEdidMaxVRate && entryHz <= 480U) {
        fEdidMaxVRate = entryHz;
    }
}

void StrixAMDFB::parsePrimaryEdidDtd(const uint8_t *descPtr)
{
    if (!descPtr) return;
    uint32_t pclk10k = (uint32_t)descPtr[0] | ((uint32_t)descPtr[1] << 8);
    if (pclk10k == 0U) {
        if (descPtr[2] == 0U && descPtr[3] == 0xfdU) {
            uint8_t rangeFlags = descPtr[4];
            uint32_t maxV = (uint32_t)descPtr[6] + ((rangeFlags & 0x02U) ? 255U : 0U);
            if (maxV >= 24U && maxV <= 480U && maxV > fEdidMaxVRate) {
                fEdidMaxVRate = maxV;
            }
        }
        return;
    }
    uint8_t sigByte = descPtr[17];
    if ((sigByte & 0x80U) != 0U) return;
    uint32_t hAct = (uint32_t)descPtr[2] | (((uint32_t)descPtr[4] & 0xf0U) << 4);
    uint32_t hBlk = (uint32_t)descPtr[3] | (((uint32_t)descPtr[4] & 0x0fU) << 8);
    uint32_t vAct = (uint32_t)descPtr[5] | (((uint32_t)descPtr[7] & 0xf0U) << 4);
    uint32_t vBlk = (uint32_t)descPtr[6] | (((uint32_t)descPtr[7] & 0x0fU) << 8);
    if (hAct < 640U || vAct < 480U || hBlk == 0U || vBlk == 0U) return;
    uint32_t hOff = (uint32_t)descPtr[8] | (((uint32_t)descPtr[11] & 0xc0U) << 2);
    uint32_t hWid = (uint32_t)descPtr[9] | (((uint32_t)descPtr[11] & 0x30U) << 4);
    uint32_t vOff = (((uint32_t)descPtr[10] & 0xf0U) >> 4) | (((uint32_t)descPtr[11] & 0x0cU) << 2);
    uint32_t vWid = ((uint32_t)descPtr[10] & 0x0fU) | (((uint32_t)descPtr[11] & 0x03U) << 4);
    uint32_t hTot = hAct + hBlk;
    uint32_t vTot = vAct + vBlk;
    uint64_t pclkHz = (uint64_t)pclk10k * 10000ULL;
    uint64_t framePix = (uint64_t)hTot * (uint64_t)vTot;
    if (framePix == 0ULL) return;

    PrimaryEdidTiming timingEntry;
    bzero(&timingEntry, sizeof(timingEntry));
    timingEntry.width          = hAct;
    timingEntry.height         = vAct;
    timingEntry.hTotal         = hTot;
    timingEntry.vTotal         = vTot;
    timingEntry.hSyncOff       = hOff ? hOff : 48U;
    timingEntry.hSyncWidth     = hWid ? hWid : 32U;
    timingEntry.vSyncOff       = vOff ? vOff : 3U;
    timingEntry.vSyncWidth     = vWid ? vWid : 6U;
    timingEntry.hSyncPos       = ((sigByte & 0x18U) == 0x18U && (sigByte & 0x02U) != 0U) ? 1U : 0U;
    timingEntry.vSyncPos       = ((sigByte & 0x18U) == 0x18U && (sigByte & 0x04U) != 0U) ? 1U : 0U;
    timingEntry.pixelClockHz   = pclkHz;
    timingEntry.refreshMilliHz = snapStandardMilliHz((uint32_t)((pclkHz * 1000ULL + (framePix / 2ULL)) / framePix));
    appendPrimaryEdidTiming(timingEntry);
}

void StrixAMDFB::parsePrimaryEdidDisplayId(const uint8_t *blockPtr)
{
    if (!blockPtr || blockPtr[0] != 0x70U) return;
    uint32_t secLen = blockPtr[2];
    uint32_t endOff = 5U + secLen;
    if (endOff > 126U) endOff = 126U;
    uint32_t curOff = 5U;
    while (curOff + 3U <= endOff) {
        uint8_t subTag = blockPtr[curOff];
        uint32_t subLen = blockPtr[curOff + 2U];
        if (curOff + 3U + subLen > endOff) break;
        const uint8_t *payPtr = blockPtr + curOff + 3U;
        if (subTag == 0x03U || subTag == 0x22U) {
            uint64_t clkScale = (subTag == 0x22U) ? 1000ULL : 10000ULL;
            for (uint32_t descOff = 0U; descOff + 20U <= subLen; descOff += 20U) {
                const uint8_t *descPtr = payPtr + descOff;
                uint8_t flagsByte = descPtr[3];
                if ((flagsByte & 0x10U) != 0U) continue;
                uint32_t pclkRaw = (uint32_t)descPtr[0] | ((uint32_t)descPtr[1] << 8) | ((uint32_t)descPtr[2] << 16);
                uint64_t pclkHz = ((uint64_t)pclkRaw + 1ULL) * clkScale;
                uint32_t hAct = ((uint32_t)descPtr[4] | ((uint32_t)descPtr[5] << 8)) + 1U;
                uint32_t hBlk = ((uint32_t)descPtr[6] | ((uint32_t)descPtr[7] << 8)) + 1U;
                uint32_t hSyncOffRaw = (uint32_t)descPtr[8] | ((uint32_t)descPtr[9] << 8);
                uint32_t hOff = (hSyncOffRaw & 0x7fffU) + 1U;
                uint32_t hPos = (hSyncOffRaw & 0x8000U) ? 1U : 0U;
                uint32_t hWid = ((uint32_t)descPtr[10] | ((uint32_t)descPtr[11] << 8)) + 1U;
                uint32_t vAct = ((uint32_t)descPtr[12] | ((uint32_t)descPtr[13] << 8)) + 1U;
                uint32_t vBlk = ((uint32_t)descPtr[14] | ((uint32_t)descPtr[15] << 8)) + 1U;
                uint32_t vSyncOffRaw = (uint32_t)descPtr[16] | ((uint32_t)descPtr[17] << 8);
                uint32_t vOff = (vSyncOffRaw & 0x7fffU) + 1U;
                uint32_t vPos = (vSyncOffRaw & 0x8000U) ? 1U : 0U;
                uint32_t vWid = ((uint32_t)descPtr[18] | ((uint32_t)descPtr[19] << 8)) + 1U;
                uint32_t hTot = hAct + hBlk;
                uint32_t vTot = vAct + vBlk;
                uint64_t framePix = (uint64_t)hTot * (uint64_t)vTot;
                if (framePix == 0ULL) continue;

                PrimaryEdidTiming timingEntry;
                bzero(&timingEntry, sizeof(timingEntry));
                timingEntry.width          = hAct;
                timingEntry.height         = vAct;
                timingEntry.hTotal         = hTot;
                timingEntry.vTotal         = vTot;
                timingEntry.hSyncOff       = hOff;
                timingEntry.hSyncWidth     = hWid;
                timingEntry.vSyncOff       = vOff;
                timingEntry.vSyncWidth     = vWid;
                timingEntry.hSyncPos       = hPos;
                timingEntry.vSyncPos       = vPos;
                timingEntry.pixelClockHz   = pclkHz;
                timingEntry.refreshMilliHz = snapStandardMilliHz((uint32_t)((pclkHz * 1000ULL + (framePix / 2ULL)) / framePix));
                appendPrimaryEdidTiming(timingEntry);
            }
        }
        curOff += 3U + subLen;
    }
}

void StrixAMDFB::parsePrimaryEdid(uint32_t activeWidth, uint32_t activeHeight)
{
    fEdidTimingCount = 0U;
    bzero(fEdidTimings, sizeof(fEdidTimings));
    fEdidMfgId = 0U;
    fEdidProdCode = 0U;
    fEdidBpc = 0U;
    fEdidSupportsHdr10 = false;
    fIsSamsungAtna40 = false;
    fImageWidthMm = 0U;
    fImageHeightMm = 0U;

    if (fEdidLen >= 128U) {
        fEdidMfgId = (uint16_t)((((uint32_t)fEdid[8] << 8) | (uint32_t)fEdid[9]) & 0xffffU);
        fEdidProdCode = (uint16_t)(((uint32_t)fEdid[10] | ((uint32_t)fEdid[11] << 8)) & 0xffffU);
        char pnpStr[4];
        pnpStr[0] = (char)('@' + ((fEdidMfgId >> 10) & 0x1fU));
        pnpStr[1] = (char)('@' + ((fEdidMfgId >> 5) & 0x1fU));
        pnpStr[2] = (char)('@' + (fEdidMfgId & 0x1fU));
        pnpStr[3] = '\0';

        if ((fEdidMfgId == 0x4c83U || fEdidMfgId == 0x4ca3U) && fEdidProdCode == 0x4203U) {
            fIsSamsungAtna40 = true;
        }

        if ((fEdid[20] & 0x80U) != 0U) {
            uint32_t depthCode = (fEdid[20] >> 4) & 0x07U;
            if (depthCode == 1U) fEdidBpc = 6U;
            else if (depthCode == 2U) fEdidBpc = 8U;
            else if (depthCode == 3U) fEdidBpc = 10U;
            else if (depthCode == 4U) fEdidBpc = 12U;
            else if (depthCode == 5U) fEdidBpc = 14U;
            else if (depthCode == 6U) fEdidBpc = 16U;
        }

        uint32_t dtdClk0 = (uint32_t)fEdid[54] | ((uint32_t)fEdid[55] << 8);
        if (dtdClk0 != 0U) {
            uint32_t dtdWidthMm = (uint32_t)fEdid[66] | (((uint32_t)fEdid[68] & 0xf0U) << 4);
            uint32_t dtdHeightMm = (uint32_t)fEdid[67] | (((uint32_t)fEdid[68] & 0x0fU) << 8);
            if (dtdWidthMm >= 80U && dtdWidthMm <= 2500U && dtdHeightMm >= 50U && dtdHeightMm <= 1600U) {
                fImageWidthMm = dtdWidthMm;
                fImageHeightMm = dtdHeightMm;
            }
        }
        if ((fImageWidthMm == 0U || fImageHeightMm == 0U) && fEdid[21] > 0U && fEdid[22] > 0U) {
            fImageWidthMm = (uint32_t)fEdid[21] * 10U;
            fImageHeightMm = (uint32_t)fEdid[22] * 10U;
        }

        char monName[16];
        bzero(monName, sizeof(monName));
        for (uint32_t descIdx = 0U; descIdx < 4U; descIdx++) {
            const uint8_t *descPtr = &fEdid[54U + descIdx * 18U];
            if (descPtr[0] == 0U && descPtr[1] == 0U && descPtr[2] == 0U && descPtr[3] == 0xfcU) {
                uint32_t outPos = 0U;
                for (uint32_t charIdx = 0U; charIdx < 13U; charIdx++) {
                    uint8_t chByte = descPtr[5U + charIdx];
                    if (chByte == 0x0aU || chByte == 0x00U) break;
                    if (chByte >= 0x20U && chByte <= 0x7eU) {
                        monName[outPos++] = (char)chByte;
                    }
                }
                while (outPos > 0U && monName[outPos - 1U] == ' ') {
                    monName[--outPos] = '\0';
                }
                monName[outPos] = '\0';
            }
            parsePrimaryEdidDtd(descPtr);
        }

        if (monName[0] != '\0') {
            snprintf(fPanelName, sizeof(fPanelName), "%s %s", pnpStr, monName);
        } else {
            snprintf(fPanelName, sizeof(fPanelName), "%s Display (0x%04x)", pnpStr, (unsigned)fEdidProdCode);
        }

        uint32_t blockCount = fEdidLen / 128U;
        for (uint32_t blockIdx = 1U; blockIdx < blockCount; blockIdx++) {
            const uint8_t *blkPtr = &fEdid[blockIdx * 128U];
            if (blkPtr[0] == 0x02U) {
                uint32_t dtdStart = blkPtr[2];
                if (dtdStart >= 4U && dtdStart <= 127U) {
                    uint32_t curOff = 4U;
                    while (curOff < dtdStart) {
                        uint8_t hdrByte = blkPtr[curOff];
                        uint32_t tagCode = (hdrByte >> 5) & 0x07U;
                        uint32_t payLen = hdrByte & 0x1fU;
                        if (curOff + 1U + payLen > dtdStart) break;
                        const uint8_t *payPtr = &blkPtr[curOff + 1U];
                        if (tagCode == 7U && payLen >= 2U && payPtr[0] == 0x06U) {
                            if ((payPtr[1] & 0x04U) != 0U) {
                                fEdidSupportsHdr10 = true;
                            }
                        }
                        curOff += 1U + payLen;
                    }
                    for (uint32_t dtdOff = dtdStart; dtdOff + 18U <= 127U; dtdOff += 18U) {
                        if (blkPtr[dtdOff] == 0U && blkPtr[dtdOff + 1U] == 0U) break;
                        parsePrimaryEdidDtd(&blkPtr[dtdOff]);
                    }
                }
            } else if (blkPtr[0] == 0x70U) {
                parsePrimaryEdidDisplayId(blkPtr);
            }
        }
    } else {
        strlcpy(fPanelName,
                fIsBuiltInPanel ? "AMD Internal eDP Display" : "AMD External Display",
                sizeof(fPanelName));
    }

    if (fImageWidthMm == 0U || fImageHeightMm == 0U) {
        uint32_t estW = (activeWidth * 254U + 550U) / 1100U;
        uint32_t estH = (activeHeight * 254U + 550U) / 1100U;
        if (estW < 150U) estW = 300U;
        if (estH < 90U) estH = 190U;
        fImageWidthMm = estW;
        fImageHeightMm = estH;
    }

    uint32_t flagVal = 0U;
    bool forceSdr = PE_parse_boot_argn("-strixsdr", &flagVal, sizeof(flagVal));
    uint32_t explicitHdr = 0U;
    bool hasExplicitHdr = PE_parse_boot_argn("strixhdr", &explicitHdr, sizeof(explicitHdr));
    if (forceSdr) {
        gStrixHdrToneMap = 0;
    } else if (hasExplicitHdr && explicitHdr <= 4U) {
        gStrixHdrToneMap = (int)explicitHdr;
    } else if (fIsSamsungAtna40) {
        gStrixHdrToneMap = 4;
    } else {
        gStrixHdrToneMap = 0;
    }

    bool force8Bit = PE_parse_boot_argn("-strix8bit", &flagVal, sizeof(flagVal));
    bool force10Bit = PE_parse_boot_argn("-strix10bit", &flagVal, sizeof(flagVal));
    bool plistDisable30 = false;
    if (OSBoolean *propBool = OSDynamicCast(OSBoolean, getProperty("StrixEnable30Bit"))) {
        if (!propBool->isTrue()) plistDisable30 = true;
    }
    if (force8Bit || plistDisable30) {
        fEnable30Bit = false;
    } else if (force10Bit) {
        fEnable30Bit = true;
    } else {
        bool link10Bpc = false;
        if (fMmio) {
            uint32_t digFeClk = rreg32(DCN35::DIG0_DIG_FE_CLK_CNTL);
            uint32_t digFeMode = digFeClk & 0x07U;
            if (digFeClk != 0xffffffffU && (digFeMode == 0U || digFeMode == 5U)) {
                uint32_t dpPixFmt = rreg32(DCN35::DP0_DP_PIXEL_FORMAT);
                uint32_t dpDepth = (dpPixFmt >> 24) & 0x07U;
                if (dpPixFmt != 0xffffffffU && dpDepth >= 2U && dpDepth <= 4U) {
                    link10Bpc = true;
                }
            }
            if (!link10Bpc) {
                uint32_t fmtBitDepth = rreg32(DCN35::FMT0_FMT_BIT_DEPTH_CONTROL);
                if (fmtBitDepth != 0xffffffffU && fmtBitDepth == DCN35::FMT_DITHER_10BPC) {
                    link10Bpc = true;
                }
            }
        }
        if (fEdidBpc == 6U || fEdidBpc == 8U) {
            fEnable30Bit = false;
        } else if (link10Bpc && (fEdidBpc >= 10U || fEdidBpc == 0U || fIsSamsungAtna40)) {
            fEnable30Bit = true;
        } else {
            fEnable30Bit = false;
        }
    }
}

uint32_t StrixAMDFB::measureOtg0RefreshMilliHz(uint32_t *hTotalOut, uint32_t *vTotalOut)
{
    uint32_t htVal = (rreg32(DCN35::OTG0_H_TOTAL) & 0xffffU) + 1U;
    uint32_t vtVal = (rreg32(DCN35::OTG0_V_TOTAL) & 0xffffU) + 1U;
    if (hTotalOut && htVal >= 640U && htVal <= 16384U) *hTotalOut = htVal;
    if (vTotalOut && vtVal >= 480U && vtVal <= 16384U) *vTotalOut = vtVal;

    uint32_t otgCtl = rreg32(fOtgControlReg);
    if (otgCtl == 0xffffffffU || (otgCtl & 1U) == 0U) {
        return 60000U;
    }

    uint32_t lastFrame = rreg32(fOtgVertPosReg) & 0xffffffU;
    uint64_t deadlineAbs = 0ULL;
    clock_interval_to_deadline(700U, kMillisecondScale, &deadlineAbs);
    uint64_t startAbs = 0ULL;
    uint64_t endAbs = 0ULL;
    uint32_t frameCount = 0U;

    while (mach_absolute_time() < deadlineAbs) {
        IODelay(50);
        uint32_t curFrame = rreg32(fOtgVertPosReg) & 0xffffffU;
        if (curFrame != lastFrame) {
            uint64_t nowAbs = mach_absolute_time();
            if (startAbs == 0ULL) {
                startAbs = nowAbs;
            } else {
                frameCount += (curFrame - lastFrame) & 0xffffffU;
                if (frameCount >= 20U) {
                    endAbs = nowAbs;
                    break;
                }
            }
            lastFrame = curFrame;
        }
    }

    uint64_t elapsedNs = 0ULL;
    if (endAbs > startAbs) {
        absolutetime_to_nanoseconds(endAbs - startAbs, &elapsedNs);
    }
    if (elapsedNs == 0ULL || frameCount < 4U) {
        return 60000U;
    }
    uint32_t rawMilliHz = (uint32_t)((1000000000000ULL * (uint64_t)frameCount) / elapsedNs);
    if (rawMilliHz < 23000U || rawMilliHz > 480000U) {
        return 60000U;
    }
    return snapStandardMilliHz(rawMilliHz);
}

void StrixAMDFB::detectDisplayCapabilities(void)
{
    fIsBuiltInPanel = false;
    if (!fMmio || !fHwLock) return;

    uint32_t digFeClk = rreg32(DCN35::DIG0_DIG_FE_CLK_CNTL);
    uint32_t digFeEn = rreg32(DCN35::DIG0_DIG_FE_EN_CNTL);
    uint32_t digFeMode = digFeClk & 0x07U;
    bool dig0IsDp = (digFeClk != 0xffffffffU && digFeEn != 0xffffffffU &&
                     (digFeEn & 0x1U) != 0U && (digFeMode == 0U || digFeMode == 5U));

    uint32_t pwrState = rreg32(DCN35::PWRSEQ0_PANEL_PWRSEQ_STATE);
    uint32_t pwrCntl = rreg32(DCN35::PWRSEQ0_PANEL_PWRSEQ_CNTL);
    bool pwrseqOn = (pwrState != 0xffffffffU && (pwrState & 0x1fU) == 0x1fU) ||
                    (pwrCntl != 0xffffffffU && (pwrCntl & 0x01U) != 0U);

    uint8_t dpcdHead[4] = {0, 0, 0, 0};
    uint8_t edpCap[4] = {0, 0, 0, 0};
    IOLockLock(fHwLock);
    bool dpcdOk = dpcdReadLocked(0x00000U, dpcdHead, 4U);
    bool edpCapOk = dpcdOk && dpcdReadLocked(DCN35::DPCD_EDP_DPCD_REV, edpCap, 4U);
    if (dpcdOk) {
        readPrimaryEdidLocked();
    }
    IOLockUnlock(fHwLock);

    bool validDpcdRev = dpcdOk && (dpcdHead[0] >= 0x10U && dpcdHead[0] <= 0x14U);
    bool edpCapPresent = edpCapOk && (edpCap[0] >= 0x01U || edpCap[1] != 0U || edpCap[2] != 0U);
    fIsBuiltInPanel = validDpcdRev && dig0IsDp && (edpCapPresent || pwrseqOn);

    uint32_t bootFlag = 0U;
    if (PE_parse_boot_argn("-strixbuiltin", &bootFlag, sizeof(bootFlag))) {
        fIsBuiltInPanel = true;
    } else if (PE_parse_boot_argn("-strixextonly", &bootFlag, sizeof(bootFlag))) {
        fIsBuiltInPanel = false;
    }
}

void StrixAMDFB::buildPrimaryModeTable(uint32_t activeWidth, uint32_t activeHeight,
                                       uint32_t gopHTotal, uint32_t gopVTotal, uint32_t gopMilliHz)
{
    bzero(fPrimaryModes, sizeof(fPrimaryModes));
    fPrimaryRateCount = 0U;
    fDrrSupported = false;

    if (gopHTotal <= activeWidth) gopHTotal = activeWidth + 160U;
    if (gopVTotal <= activeHeight) gopVTotal = activeHeight + 45U;
    if (gopMilliHz < 23000U || gopMilliHz > 480000U) gopMilliHz = 60000U;
    fHwHTotal = gopHTotal;

    const PrimaryEdidTiming *nativeTimings[16];
    uint32_t nativeCount = 0U;
    for (uint32_t idx = 0U; idx < fEdidTimingCount && nativeCount < 16U; idx++) {
        if (fEdidTimings[idx].width == activeWidth && fEdidTimings[idx].height == activeHeight) {
            nativeTimings[nativeCount++] = &fEdidTimings[idx];
        }
    }

    const PrimaryEdidTiming *baseTiming = nullptr;
    for (uint32_t idx = 0U; idx < nativeCount; idx++) {
        uint32_t diffRate = (nativeTimings[idx]->refreshMilliHz > gopMilliHz)
                            ? (nativeTimings[idx]->refreshMilliHz - gopMilliHz)
                            : (gopMilliHz - nativeTimings[idx]->refreshMilliHz);
        if (diffRate <= 2500U) {
            baseTiming = nativeTimings[idx];
            break;
        }
    }
    if (!baseTiming && nativeCount > 0U) {
        baseTiming = nativeTimings[0];
    }

    uint64_t gopPixClk = ((uint64_t)gopHTotal * (uint64_t)gopVTotal * (uint64_t)gopMilliHz) / 1000ULL;
    auto addPrimaryRate = [this](const PrimaryModeEntry &candEntry) {
        if (fPrimaryRateCount >= kMaxPrimaryModes) return;
        for (uint32_t prevIdx = 0U; prevIdx < fPrimaryRateCount; prevIdx++) {
            uint32_t prevRate = fPrimaryModes[prevIdx].refreshMilliHz;
            if (prevRate + 1500U >= candEntry.refreshMilliHz &&
                candEntry.refreshMilliHz + 1500U >= prevRate) {
                return;
            }
        }
        fPrimaryModes[fPrimaryRateCount++] = candEntry;
    };

    PrimaryModeEntry gopEntry;
    bzero(&gopEntry, sizeof(gopEntry));
    gopEntry.refreshMilliHz = gopMilliHz;
    gopEntry.hTotal         = gopHTotal;
    gopEntry.vTotal         = gopVTotal;
    gopEntry.hSyncOff       = baseTiming ? baseTiming->hSyncOff : 48U;
    gopEntry.hSyncWidth     = baseTiming ? baseTiming->hSyncWidth : 32U;
    gopEntry.vSyncOff       = baseTiming ? baseTiming->vSyncOff : 3U;
    gopEntry.vSyncWidth     = baseTiming ? baseTiming->vSyncWidth : 6U;
    gopEntry.hSyncPos       = baseTiming ? baseTiming->hSyncPos : 1U;
    gopEntry.vSyncPos       = baseTiming ? baseTiming->vSyncPos : 0U;
    gopEntry.pixelClockHz   = gopPixClk;
    gopEntry.isGopDefault   = true;
    addPrimaryRate(gopEntry);

    if (baseTiming && nativeCount >= 2U) {
        for (uint32_t idx = 0U; idx < nativeCount; idx++) {
            const PrimaryEdidTiming *otherTiming = nativeTimings[idx];
            if (otherTiming == baseTiming) continue;
            uint64_t clkDiff = (otherTiming->pixelClockHz > baseTiming->pixelClockHz)
                               ? (otherTiming->pixelClockHz - baseTiming->pixelClockHz)
                               : (baseTiming->pixelClockHz - otherTiming->pixelClockHz);
            uint64_t clkTol = baseTiming->pixelClockHz / 200ULL;
            uint32_t hDiff = (otherTiming->hTotal > baseTiming->hTotal)
                             ? (otherTiming->hTotal - baseTiming->hTotal)
                             : (baseTiming->hTotal - otherTiming->hTotal);
            if (clkDiff <= clkTol && hDiff <= 2U && otherTiming->vTotal != baseTiming->vTotal && baseTiming->vTotal > 0U) {
                uint32_t scaledVTotal = (uint32_t)(((uint64_t)gopVTotal * (uint64_t)otherTiming->vTotal +
                                                    (uint64_t)(baseTiming->vTotal / 2U)) /
                                                   (uint64_t)baseTiming->vTotal);
                if (scaledVTotal > activeHeight + 16U && scaledVTotal <= 8192U) {
                    uint32_t drrMilliHz = snapStandardMilliHz((uint32_t)((gopPixClk * 1000ULL + ((uint64_t)gopHTotal * (uint64_t)scaledVTotal / 2ULL)) /
                                                                         ((uint64_t)gopHTotal * (uint64_t)scaledVTotal)));
                    PrimaryModeEntry drrEntry = gopEntry;
                    drrEntry.refreshMilliHz = drrMilliHz;
                    drrEntry.vTotal         = scaledVTotal;
                    drrEntry.vSyncOff       = otherTiming->vSyncOff;
                    drrEntry.vSyncWidth     = otherTiming->vSyncWidth;
                    drrEntry.isGopDefault   = false;
                    addPrimaryRate(drrEntry);
                    fDrrSupported = true;
                }
            }
        }
    }

    uint32_t explicitVTotal = 0U;
    bool hasVTotalOverride = PE_parse_boot_argn("strixvtotal", &explicitVTotal, sizeof(explicitVTotal)) ||
                             PE_parse_boot_argn("-strixvtotal", &explicitVTotal, sizeof(explicitVTotal));
    if (!fDrrSupported && (fIsSamsungAtna40 || hasVTotalOverride)) {
        uint32_t altVTotal = 0U;
        if (explicitVTotal > activeHeight + 16U && explicitVTotal <= 8192U && explicitVTotal != gopVTotal) {
            altVTotal = explicitVTotal;
        } else if (gopVTotal > 3000U && gopVTotal <= 6000U && (gopVTotal / 2U) > activeHeight + 16U) {
            altVTotal = gopVTotal / 2U;
        } else if (gopVTotal >= 1000U && gopVTotal <= 3000U && (gopVTotal * 2U) <= 8192U) {
            altVTotal = gopVTotal * 2U;
        }
        if (altVTotal != 0U) {
            uint32_t altMilliHz = snapStandardMilliHz((uint32_t)((gopPixClk * 1000ULL + ((uint64_t)gopHTotal * (uint64_t)altVTotal / 2ULL)) /
                                                                 ((uint64_t)gopHTotal * (uint64_t)altVTotal)));
            PrimaryModeEntry altEntry = gopEntry;
            altEntry.refreshMilliHz = altMilliHz;
            altEntry.vTotal         = altVTotal;
            altEntry.isGopDefault   = false;
            addPrimaryRate(altEntry);
            fDrrSupported = true;
        }
    }

    for (uint32_t outerIdx = 0U; outerIdx < fPrimaryRateCount; outerIdx++) {
        for (uint32_t innerIdx = outerIdx + 1U; innerIdx < fPrimaryRateCount; innerIdx++) {
            if (fPrimaryModes[innerIdx].refreshMilliHz > fPrimaryModes[outerIdx].refreshMilliHz) {
                PrimaryModeEntry tmpEntry = fPrimaryModes[outerIdx];
                fPrimaryModes[outerIdx] = fPrimaryModes[innerIdx];
                fPrimaryModes[innerIdx] = tmpEntry;
            }
        }
    }
    for (uint32_t modeIdx = 0U; modeIdx < fPrimaryRateCount; modeIdx++) {
        fPrimaryModes[modeIdx].modeID = (IODisplayModeID)(modeIdx + 1U);
    }

    uint32_t gopModeIdx = 0U;
    for (uint32_t modeIdx = 0U; modeIdx < fPrimaryRateCount; modeIdx++) {
        if (fPrimaryModes[modeIdx].isGopDefault) {
            gopModeIdx = modeIdx;
            break;
        }
    }
    fCurrentMode = (IODisplayModeID)(gopModeIdx + 1U);

    uint32_t force60Flag = 0U;
    bool keepLowerRate = PE_parse_boot_argn("-strix60", &force60Flag, sizeof(force60Flag));
    if (fDrrSupported && fPrimaryRateCount > 1U && gopModeIdx != 0U && !keepLowerRate && fMmio && fHwLock) {
        uint32_t targetVTotal = fPrimaryModes[0].vTotal;
        uint32_t safeUpper = (activeHeight > 300U) ? (activeHeight - 200U) : 1000U;
        for (uint32_t waitIdx = 0U; waitIdx < 400U; waitIdx++) {
            uint32_t curVPos = rreg32(fOtgVertPosReg) & 0xffffU;
            if (curVPos >= 100U && curVPos <= safeUpper) break;
            IODelay(40);
        }
        wreg32(DCN35::OTG0_V_TOTAL, targetVTotal - 1U);
        IODelay(200);
        fCurrentMode = 1;
    }

    if (fPrimaryRateCount > 0U) {
        fHwVTotal120 = fPrimaryModes[0].vTotal;
        fHwVTotal60  = fPrimaryModes[fPrimaryRateCount - 1U].vTotal;
    }
}

void StrixAMDFB::probeBacklightBackend(void)
{
    fBacklightBackend = kBacklightNone;
    if (!fIsBuiltInPanel || !fMmio || !fHwLock) return;

    uint8_t edpCap[4] = {0, 0, 0, 0};
    uint8_t nitsBuf[4] = {0, 0, 0, 0};
    uint8_t vesaBlBuf[4] = {0, 0, 0, 0};

    IOLockLock(fHwLock);
    bool edpCapOk = dpcdReadLocked(DCN35::DPCD_EDP_DPCD_REV, edpCap, 4U);
    bool nitsOk = dpcdReadLocked(DCN35::DPCD_SOURCE_BACKLIGHT_NITS, nitsBuf, 4U);
    bool vesaReadOk = (edpCapOk && (edpCap[1] & 0x04U) != 0U) &&
                      dpcdReadLocked(DCN35::DPCD_EDP_DISPLAY_CONTROL, vesaBlBuf, 4U);
    IOLockUnlock(fHwLock);

    if (nitsOk) {
        uint32_t readMn = (uint32_t)nitsBuf[0] |
                          ((uint32_t)nitsBuf[1] << 8) |
                          ((uint32_t)nitsBuf[2] << 16) |
                          ((uint32_t)nitsBuf[3] << 24);
        bool validNitsVal = (readMn >= DCN35::OLED_MIN_MILLINITS && readMn <= DCN35::OLED_MAX_HDR_MILLINITS);
        if (fIsSamsungAtna40 || (validNitsVal && (edpCapOk && ((edpCap[3] & 0x01U) != 0U || edpCap[0] >= 0x04U)))) {
            fBacklightBackend = kBacklightSamsungMillinits;
            if (readMn >= DCN35::OLED_MIN_MILLINITS && readMn <= DCN35::OLED_MAX_SDR_MILLINITS) {
                fCurrentMillinits = readMn;
                fSavedSdrMillinits = readMn;
            }
            return;
        }
    }

    if (vesaReadOk) {
        fBacklightBackend = kBacklightVesaAux;
        fVesaAux16Bit = (edpCap[2] & 0x04U) != 0U;
        uint32_t curFrac16 = fVesaAux16Bit
                             ? (((uint32_t)vesaBlBuf[2] << 8) | (uint32_t)vesaBlBuf[3])
                             : ((uint32_t)vesaBlBuf[2] << 8);
        if (curFrac16 > 0U) {
            uint32_t initMn = linearToMillinitsScaled(curFrac16, false);
            fCurrentMillinits = initMn;
            fSavedSdrMillinits = initMn;
        }
        return;
    }

    uint32_t pwmCntl = rreg32(DCN35::PWRSEQ0_BL_PWM_CNTL);
    uint32_t pwmPeriodReg = rreg32(DCN35::PWRSEQ0_BL_PWM_PERIOD_CNTL);
    uint32_t rawPeriod = pwmPeriodReg & 0xffffU;
    if (pwmCntl != 0xffffffffU && pwmPeriodReg != 0xffffffffU &&
        (pwmCntl & 0x80000000U) != 0U && rawPeriod > 0U) {
        fBacklightBackend = kBacklightDcnPwm;
        fPwmPeriod = rawPeriod;
        fPwmBitCnt = (pwmPeriodReg >> 16) & 0x0fU;
        fPwmFracEn = (pwmCntl & 0x40000000U) != 0U;
        if (fPwmFracEn && fPwmBitCnt > 0U && fPwmBitCnt <= 16U) {
            uint32_t shiftedMax = fPwmPeriod << (16U - fPwmBitCnt);
            fPwmMaxActive = (shiftedMax > 0xffffU) ? 0xffffU : shiftedMax;
        } else {
            fPwmMaxActive = fPwmPeriod;
        }
        if (fPwmMaxActive > 0U) {
            uint32_t curActive = pwmCntl & 0xffffU;
            if (curActive > fPwmMaxActive) curActive = fPwmMaxActive;
            uint32_t curFrac16 = (uint32_t)(((uint64_t)curActive * 65535ULL + (fPwmMaxActive / 2U)) / (uint64_t)fPwmMaxActive);
            if (curFrac16 > 0U) {
                uint32_t initMn = linearToMillinitsScaled(curFrac16, false);
                fCurrentMillinits = initMn;
                fSavedSdrMillinits = initMn;
            }
        }
    }
}

bool StrixAMDFB::setPanelMillinits(uint32_t millinits, uint16_t frameTransitions, bool saveAsSdr,
                                   uint32_t exactLin, bool allowZero)
{
    if (!fMmio || !fHwLock || fBacklightBackend == kBacklightNone) return false;
    uint32_t hdrMult = 0U;
    if (allowZero && millinits == 0U) {
        hdrMult = 0U;
    } else {
        if (millinits < DCN35::OLED_MIN_MILLINITS) {
            millinits = DCN35::OLED_MIN_MILLINITS;
        }
        if (millinits > DCN35::OLED_MAX_HDR_MILLINITS) {
            millinits = DCN35::OLED_MAX_HDR_MILLINITS;
        }
        if (saveAsSdr && millinits <= DCN35::OLED_MAX_SDR_MILLINITS) {
            fSavedSdrMillinits = millinits;
            scheduleSdrPersist();
        }
        // While XDR 1107-nit cinema override is active, remember SDR slider adjustments
        // without dropping the panel out of 1107-nit peak mode until XDR closes.
        if (fXdrOverrideActive && saveAsSdr) {
            return true;
        }
        hdrMult = (exactLin <= StrixPq109::kMaxLinear109)
                ? StrixPq109::cfU6M12FromLinear(exactLin)
                : StrixPq109::cfU6M12FromMillinits(millinits);
    }

    // 1.6.0 Route-B always-on PQ: single double-buffered register write to CM0_CM_HDR_MULT_COEF (no slow DPCD 0x320).
    if (fHdrToneMapKind == 4) {
        IOLockLock(fHwLock);
        uint32_t otg = rreg32(fOtgControlReg);
        bool ok = (otg != 0xffffffffU && (otg & 1U) != 0);
        if (ok) {
            wreg32(kCm0HdrMultCoef, hdrMult);
            fCurrentHdrMult   = hdrMult;
            fCurrentMillinits = millinits;
        }
        IOLockUnlock(fHwLock);
        if (ok) {
            setProperty("StrixCurrentMillinits", millinits, 32);
            setProperty("StrixCurrentHdrMult", hdrMult, 32);
        }
        return ok;
    }

    fCurrentHdrMult = hdrMult;
    uint32_t dpcdMn = (millinits < DCN35::OLED_MIN_MILLINITS) ? DCN35::OLED_MIN_MILLINITS : millinits;
    // Mode 3 (SDR-pipe 496-nit fallback without SDP) requires DPCD backlight locked at 496 nits.
    // In real HDR10 SDP modes (1 & 2), the panel is driven by PQ luminance directly and ignores 0x320.
    if (fHdrToneMapKind == 3 && dpcdMn != kHdrModeMillinits) {
        return true;
    }

    if (fBacklightBackend == kBacklightVesaAux) {
        uint32_t frac16 = 0U;
        if (!(allowZero && millinits == 0U)) {
            uint32_t minLin = minUsableLinearForScale(false);
            frac16 = (exactLin <= (uint32_t)StrixBacklightHandler::kMaxLinearLevel)
                     ? exactLin
                     : millinitsToLinearScaled(dpcdMn, false);
            if (frac16 < minLin) frac16 = minLin;
            if (frac16 > 65535U) frac16 = 65535U;
        }
        uint8_t curCtl[2] = {0, 0};
        IOLockLock(fHwLock);
        bool readOk = dpcdReadLocked(DCN35::DPCD_EDP_DISPLAY_CONTROL, curCtl, 2U);
        uint8_t dispCtl = readOk ? curCtl[0] : 0U;
        uint8_t modeSet = readOk ? curCtl[1] : 0x02U;
        modeSet = (uint8_t)((modeSet & ~0x03U) | 0x02U);
        dispCtl = (frac16 > 0U) ? (uint8_t)(dispCtl | 0x01U) : (uint8_t)(dispCtl & ~0x01U);
        bool writeOk = dpcdWriteLocked(DCN35::DPCD_EDP_BACKLIGHT_MODE_SET, &modeSet, 1U);
        if (fVesaAux16Bit) {
            uint8_t levelBytes[2] = { (uint8_t)(frac16 >> 8), (uint8_t)(frac16 & 0xffU) };
            writeOk = dpcdWriteLocked(DCN35::DPCD_EDP_BACKLIGHT_BRIGHTNESS_MSB, levelBytes, 2U) && writeOk;
        } else {
            uint32_t level8 = (frac16 + 128U) >> 8;
            if (frac16 > 0U && level8 == 0U) level8 = 1U;
            if (level8 > 0xffU) level8 = 0xffU;
            uint8_t levelByte = (uint8_t)level8;
            writeOk = dpcdWriteLocked(DCN35::DPCD_EDP_BACKLIGHT_BRIGHTNESS_MSB, &levelByte, 1U) && writeOk;
        }
        writeOk = dpcdWriteLocked(DCN35::DPCD_EDP_DISPLAY_CONTROL, &dispCtl, 1U) && writeOk;
        if (writeOk) {
            fCurrentMillinits = (frac16 == 0U) ? 0U : dpcdMn;
        }
        IOLockUnlock(fHwLock);
        if (writeOk) setProperty("StrixCurrentMillinits", fCurrentMillinits, 32);
        return writeOk;
    }

    if (fBacklightBackend == kBacklightDcnPwm) {
        if (fPwmMaxActive == 0U) return false;
        uint32_t targetActive = 0U;
        if (!(allowZero && millinits == 0U)) {
            uint32_t minLin = minUsableLinearForScale(false);
            uint32_t frac16 = (exactLin <= (uint32_t)StrixBacklightHandler::kMaxLinearLevel)
                              ? exactLin
                              : millinitsToLinearScaled(dpcdMn, false);
            if (frac16 < minLin) frac16 = minLin;
            if (frac16 > 65535U) frac16 = 65535U;
            targetActive = (uint32_t)(((uint64_t)frac16 * (uint64_t)fPwmMaxActive + 32767ULL) / 65535ULL);
            uint32_t minSafeActive = fPwmMaxActive / 100U;
            if (minSafeActive == 0U) minSafeActive = 1U;
            if (targetActive < minSafeActive) targetActive = minSafeActive;
            if (targetActive > fPwmMaxActive) targetActive = fPwmMaxActive;
        }
        IOLockLock(fHwLock);
        uint32_t curCntl = rreg32(DCN35::PWRSEQ0_BL_PWM_CNTL);
        uint32_t lockReg = rreg32(DCN35::PWRSEQ0_BL_PWM_GRP1_REG_LOCK);
        bool writeOk = (curCntl != 0xffffffffU && (curCntl & 0x80000000U) != 0U);
        if (writeOk) {
            if (lockReg != 0xffffffffU) {
                wreg32(DCN35::PWRSEQ0_BL_PWM_GRP1_REG_LOCK, lockReg | 0x1U);
            }
            wreg32(DCN35::PWRSEQ0_BL_PWM_CNTL, (curCntl & 0xffff0000U) | (targetActive & 0xffffU));
            if (lockReg != 0xffffffffU) {
                wreg32(DCN35::PWRSEQ0_BL_PWM_GRP1_REG_LOCK, lockReg & ~0x1U);
            }
            fCurrentMillinits = (targetActive == 0U) ? 0U : dpcdMn;
        }
        IOLockUnlock(fHwLock);
        if (writeOk) setProperty("StrixCurrentMillinits", fCurrentMillinits, 32);
        return writeOk;
    }

    uint8_t pkt[6];
    pkt[0] = (uint8_t)(dpcdMn & 0xffU);
    pkt[1] = (uint8_t)((dpcdMn >> 8) & 0xffU);
    pkt[2] = (uint8_t)((dpcdMn >> 16) & 0xffU);
    pkt[3] = (uint8_t)((dpcdMn >> 24) & 0xffU);
    pkt[4] = (uint8_t)(frameTransitions & 0xffU);
    pkt[5] = (uint8_t)((frameTransitions >> 8) & 0xffU);

    IOLockLock(fHwLock);
    bool ok = dpcdWrite6Locked(DCN35::DPCD_SOURCE_BACKLIGHT_NITS, pkt);
    if (ok) fCurrentMillinits = dpcdMn;
    IOLockUnlock(fHwLock);

    if (ok) setProperty("StrixCurrentMillinits", dpcdMn, 32);
    return ok;
}

bool StrixAMDFB::setXdrPeakMode(bool enable)
{
    if (fBacklightBackend != kBacklightSamsungMillinits && fHdrToneMapKind != 4) {
        return false;
    }
    fXdrOverrideActive = enable;
    uint32_t target = (fHdrToneMapKind == 3) ? kHdrModeMillinits : (enable ? DCN35::OLED_MAX_HDR_MILLINITS : fSavedSdrMillinits);
    return setPanelMillinits(target, 16, false);
}

uint32_t StrixAMDFB::readPersistedSdrMillinits(void)
{
    IORegistryEntry *opts = IORegistryEntry::fromPath("/options", gIODTPlane);
    if (!opts) return 0;
    OSObject *o = opts->copyProperty(kSdrNvramKey);
    opts->release();
    uint32_t mn = 0;
    if (OSData *d = OSDynamicCast(OSData, o)) {
        if (d->getLength() == 4) {
            const uint8_t *p = (const uint8_t *)d->getBytesNoCopy();
            mn = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        }
    }
    OSSafeReleaseNULL(o);
    if (mn < DCN35::OLED_MIN_MILLINITS || mn > DCN35::OLED_MAX_SDR_MILLINITS) return 0;
    return mn;
}

void StrixAMDFB::scheduleSdrPersist(void)
{
    if (!gSdrPersistCall) return;
    uint64_t deadline = 0;
    clock_interval_to_deadline(kSdrPersistDelayMs, kMillisecondScale, &deadline);
    retain();
    if (thread_call_enter_delayed(gSdrPersistCall, deadline)) release();
}

void StrixAMDFB::persistSdrMillinits(void)
{
    uint32_t mn = fSavedSdrMillinits;
    if (mn < DCN35::OLED_MIN_MILLINITS || mn > DCN35::OLED_MAX_SDR_MILLINITS) return;
    if (mn == gSdrPersistedMillinits) return;
    IORegistryEntry *opts = IORegistryEntry::fromPath("/options", gIODTPlane);
    if (!opts) return;
    const uint8_t le[4] = { (uint8_t)mn, (uint8_t)(mn >> 8), (uint8_t)(mn >> 16), (uint8_t)(mn >> 24) };
    bool ok = false;
    if (OSData *d = OSData::withBytes(le, sizeof le)) {
        ok = opts->setProperty(kSdrNvramKey, d);
        d->release();
    }
    if (ok) {
        if (OSString *why = OSString::withCString("strixfb")) {
            opts->setProperty("IONVRAM-FORCESYNCNOW-PROPERTY", why);
            why->release();
        }
        gSdrPersistedMillinits = mn;
        setProperty("StrixPersistedSdrMillinits", mn, 32);
    }
    opts->release();
    IOLog("StrixFB: NVRAM %s <- %u mNits (%s)\n", kSdrNvramKey, mn, ok ? "ok" : "refused");
}

// ============================================================================
// 5. Complete Rewritten IOFramebuffer & NMXAccel Bridge Methods
// ============================================================================
void StrixAMDFB::setupCarveOutAliasIfNeeded(void)
{
    if (fAliasRamMap || fAliasProbeTries > 2 || !fPci || !fBarConsoleMap) return;
    if (!OSCompareAndSwap(0, 1, &fAliasLock)) return;
    fAliasProbeTries++;

    uint64_t carveOutPhys = 0;
    if (OSIterator *iter = fPci->getClientIterator()) {
        while (OSObject *obj = iter->getNextObject()) {
            IOService *svc = OSDynamicCast(IOService, obj);
            if (!svc) continue;
            if (OSNumber *num = OSDynamicCast(OSNumber, svc->getProperty("phx-fb-phys"))) {
                carveOutPhys = num->unsigned64BitValue();
                break;
            }
        }
        iter->release();
    }

    if (carveOutPhys != 0 && fScanoutBarOffset != ~0ULL) {
        IOPhysicalAddress sysScanPhys = carveOutPhys + fScanoutBarOffset;
        IOByteCount byteLen = (IOByteCount)fHeight * fRowBytes;
        if (IODeviceMemory *mem = IODeviceMemory::withRange(sysScanPhys, byteLen)) {
            IOMemoryMap *wcMap = mem->map(kIOMapWriteCombineCache);
            mem->release();
            if (wcMap) {
                const uint32_t *barPtr = (const uint32_t *)fBarConsoleMap->getVirtualAddress();
                const uint32_t *ramPtr = (const uint32_t *)wcMap->getVirtualAddress();
                uint32_t totalWords = (uint32_t)(byteLen >> 2);
                uint32_t step = (totalWords >> 12) ? (totalWords >> 12) : 1U;
                uint32_t samples = 0, matches = 0, nonZero = 0;
                for (uint32_t w = 0; w < totalWords; w += step) {
                    samples++;
                    if (ramPtr[w] == barPtr[w]) matches++;
                    if (barPtr[w] != 0) nonZero++;
                }
                if (samples > 0 && matches == samples && nonZero > 0) {
                    fAliasRamMap = wcMap;
                    fAliasProbeTries = 3;
                    IOLog("StrixFB: UMA carve-out alias verified at system RAM 0x%llx (%u/%u matched)\n",
                          (unsigned long long)sysScanPhys, matches, samples);
                } else {
                    wcMap->release();
                }
            }
        }
    }

    fAliasLock = 0;
}

IOReturn StrixAMDFB::callPlatformFunction(const OSSymbol *functionName,
                                          bool waitForFunction,
                                          void *p1, void *p2,
                                          void *p3, void *p4)
{
    if (!functionName) {
        return IOFramebuffer::callPlatformFunction(functionName, waitForFunction, p1, p2, p3, p4);
    }

    if (functionName->isEqualTo("nvScanoutInfo")) {
        NVRMVramRequest *req = static_cast<NVRMVramRequest *>(p1);
        if (!req || req->version != 2) return kIOReturnBadArgument;
        if (!fBarConsoleMap) return kIOReturnNotReady;

        setupCarveOutAliasIfNeeded();
        IOMemoryMap *activeMap = fAliasRamMap ? fAliasRamMap : fBarConsoleMap;
        req->virtAddr  = (void *)activeMap->getVirtualAddress();
        req->physAddr  = fConsolePhys;
        req->allocSize = (((uint64_t)fHeight * fRowBytes) + 0xfffULL) & ~0xfffULL;
        req->width     = fWidth;
        req->height    = fHeight;
        req->rowBytes  = fRowBytes;
        return kIOReturnSuccess;
    }

    if (functionName->isEqualTo("phxGpuCopy")) {
        if (!fBringupService && fBringupProbeTries <= 2 && fPci) {
            fBringupProbeTries++;
            if (OSIterator *iter = fPci->getClientIterator()) {
                while (OSObject *obj = iter->getNextObject()) {
                    IOService *svc = OSDynamicCast(IOService, obj);
                    if (!svc) continue;
                    OSNumber *build = OSDynamicCast(OSNumber, svc->getProperty("phx-build"));
                    if (build && build->unsigned32BitValue() >= 36) {
                        fBringupService = svc;
                        fBringupService->retain();
                        break;
                    }
                }
                iter->release();
            }
        }
        if (!fBringupService || !p1 || fScanoutBarOffset == ~0ULL) return kIOReturnUnsupported;
        uint64_t byteLen = (uint64_t)(uintptr_t)p2;
        if ((uint64_t)fHeight * fRowBytes < byteLen) return kIOReturnBadArgument;

        const OSSymbol *copySym = OSSymbol::withCStringNoCopy("phxScanoutCopy");
        if (!copySym) return kIOReturnNoMemory;
        IOReturn kr = fBringupService->callPlatformFunction(copySym, false, p1, p2,
                                                            (void *)(uintptr_t)fScanoutBarOffset, p3);
        copySym->release();
        return kr;
    }

    if (functionName->isEqualTo("strixScanoutFormat")) {
        // PhxAccel (StrixArc 1.2 patch): p1 = 10 before an l10r frame goes to the panel unnarrowed,
        // 8 before a BGRA/narrowed frame. Success means HUBP now decodes that layout.
        return setScanoutFormat((uint32_t)(uintptr_t)p1);
    }

    if (functionName->isEqualTo("strixSetPipeColor")) {
        return setPipeColor(static_cast<const StrixPipeColorV1 *>(p1));
    }

    if (functionName->isEqualTo("phxGpuRelease")) {
        if (fBringupService) {
            if (const OSSymbol *sym = OSSymbol::withCStringNoCopy("phxScanoutRelease")) {
                fBringupService->callPlatformFunction(sym, false, nullptr, nullptr, nullptr, nullptr);
                sym->release();
            }
        }
        return kIOReturnSuccess;
    }

    if (functionName->isEqualTo("nvAllocVram")) {
        return strixVramAlloc(static_cast<NVRMVramRequest *>(p1));
    }
    if (functionName->isEqualTo("nvFreeVram")) {
        return strixVramFree(static_cast<NVRMVramRequest *>(p1));
    }
    if (functionName->isEqualTo("nvRmHandles") ||
        functionName->isEqualTo("nvGpuVaAlloc") ||
        functionName->isEqualTo("nvGpuVaMap") ||
        functionName->isEqualTo("nvGpuVaFree")) {
        return strixRmCall(functionName, p1);
    }

    return IOFramebuffer::callPlatformFunction(functionName, waitForFunction, p1, p2, p3, p4);
}

IOReturn StrixAMDFB::strixVramAlloc(NVRMVramRequest *req)
{
    if (!req || req->version != 2) return kIOReturnBadArgument;
    if (req->reqSize == 0) return kIOReturnNoMemory;

    uint64_t aligned = (req->reqSize + 0xfffULL) & ~0xfffULL;
    uint64_t dynCapBytes = (max_mem > 0ULL) ? (max_mem / 8ULL) : (1ULL << 30);
    const uint64_t minCapBytes = 512ULL << 20;
    const uint64_t maxCapBytes = 8ULL << 30;
    if (dynCapBytes < minCapBytes) dynCapBytes = minCapBytes;
    if (dynCapBytes > maxCapBytes) dynCapBytes = maxCapBytes;
    const int64_t vramCap = (int64_t)dynCapBytes;
    int64_t prev = OSAddAtomic64((int64_t)aligned, &fVramBytesOut);
    if (prev + (int64_t)aligned > vramCap) {
        OSAddAtomic64(-(int64_t)aligned, &fVramBytesOut);
        fVramLogCount++;
        return kIOReturnNoMemory;
    }

    IORangeScalar subOffset = 0;
    if (fPoolAllocator && fPoolAllocator->allocate(aligned, &subOffset, 0x1000)) {
        IOSubMemoryDescriptor *sub = IOSubMemoryDescriptor::withSubRange(
            fPoolMem, subOffset, aligned, kIODirectionInOut);
        if (sub) {
            void *va = (uint8_t *)fPoolVirt + subOffset;
            bzero(va, aligned);
            req->memDesc   = sub;
            req->virtAddr  = va;
            req->allocSize = aligned;
            req->flags     = 0;
            req->physAddr  = fPoolPhys + subOffset;
            req->totalOut  = fVramBytesOut;
            fVramLogCount++;
            return kIOReturnSuccess;
        }
        fPoolAllocator->deallocate(subOffset, aligned);
    }

    IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        kIOMemoryKernelUserShared | kIOMemoryPhysicallyContiguous | kIODirectionInOut,
        aligned, 0xfffffffff000ULL);
    if (buf) {
        if (buf->prepare() == kIOReturnSuccess) {
            void *va = buf->getBytesNoCopy();
            bzero(va, aligned);
            req->memDesc   = buf;
            req->virtAddr  = va;
            req->allocSize = aligned;
            req->flags     = 0;
            req->physAddr  = buf->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
            req->totalOut  = fVramBytesOut;
            fVramLogCount++;
            return kIOReturnSuccess;
        }
        buf->release();
    }

    OSAddAtomic64(-(int64_t)aligned, &fVramBytesOut);
    fVramLogCount++;
    return kIOReturnNoMemory;
}

IOReturn StrixAMDFB::strixVramFree(NVRMVramRequest *req)
{
    if (!req || req->version != 2) return kIOReturnBadArgument;

    if (IOSubMemoryDescriptor *sub = OSDynamicCast(IOSubMemoryDescriptor, req->memDesc)) {
        if (!fPoolAllocator || req->virtAddr < fPoolVirt) return kIOReturnBadArgument;
        uint64_t off = (uint64_t)((uint8_t *)req->virtAddr - (uint8_t *)fPoolVirt);
        IOByteCount len = sub->getLength();
        if (off + len > fPoolSize) return kIOReturnBadArgument;
        OSAddAtomic64(-(int64_t)len, &fVramBytesOut);
        fPoolAllocator->deallocate(off, len);
        sub->release();
        return kIOReturnSuccess;
    }

    if (IOBufferMemoryDescriptor *buf = OSDynamicCast(IOBufferMemoryDescriptor, req->memDesc)) {
        IOByteCount len = buf->getLength();
        OSAddAtomic64(-(int64_t)len, &fVramBytesOut);
        buf->complete();
        buf->release();
        return kIOReturnSuccess;
    }

    return kIOReturnBadArgument;
}

IOReturn StrixAMDFB::strixRmCall(const OSSymbol *sym, void *arg)
{
    if (!arg) return kIOReturnBadArgument;

    if (sym->isEqualTo("nvRmHandles")) {
        NVRmHandlesReply *rep = static_cast<NVRmHandlesReply *>(arg);
        if (rep->version != 1) return kIOReturnBadArgument;
        rep->fbService  = this;
        rep->hClient    = 0x50480001U;
        rep->hDevice    = 0x50480002U;
        rep->hSubDevice = 0x50480003U;
        return kIOReturnSuccess;
    }

    NVGpuVaRequest *va = static_cast<NVGpuVaRequest *>(arg);
    if (va->version != 1) return kIOReturnBadArgument;

    if (sym->isEqualTo("nvGpuVaAlloc")) {
        uint64_t sz = (va->size + 0xfffULL) & ~0xfffULL;
        if (!fGpuVaAllocator || sz == 0) {
            va->status = 1;
            return kIOReturnNoSpace;
        }
        uint64_t align = (va->align >= 0x1000 && (va->align & (va->align - 1)) == 0)
                       ? va->align : 0x1000ULL;
        IORangeScalar off = 0;
        if (!fGpuVaAllocator->allocate(sz, &off, (uint32_t)align)) {
            va->status = 1;
            return kIOReturnNoSpace;
        }
        va->gpuVa   = 0x100000000000ULL + off;
        va->allocId = (uint32_t)(OSIncrementAtomic(&fRmHandleSeq) + 1);
        va->status  = 0;
        return kIOReturnSuccess;
    }

    if (sym->isEqualTo("nvGpuVaMap")) {
        va->mapId  = (uint32_t)(OSIncrementAtomic(&fRmHandleSeq) + 1);
        va->status = 0;
        return kIOReturnSuccess;
    }

    if (sym->isEqualTo("nvGpuVaFree")) {
        if (!(va->flags & 1U) && fGpuVaAllocator && (va->gpuVa >> 44) == 1ULL) {
            uint64_t off = va->gpuVa - 0x100000000000ULL;
            if ((off >> 40) == 0) {
                uint64_t sz = (va->size + 0xfffULL) & ~0xfffULL;
                fGpuVaAllocator->deallocate(off, sz);
            }
        }
        va->status = 0;
        return kIOReturnSuccess;
    }

    return kIOReturnUnsupported;
}

IOReturn StrixAMDFB::setPowerState(unsigned long ordinal, IOService * /*device*/)
{
    handleEvent(ordinal >= 1 ? kIOFBNotifyDidPowerOn : kIOFBNotifyWillPowerOff, nullptr);
    return IOPMAckImplied;
}

bool StrixAMDFB::isConsoleDevice(void) { return !fOtherFbPresent; }

IODeviceMemory *StrixAMDFB::getApertureRange(IOPixelAperture aperture)
{
    if (aperture != kIOFBSystemAperture) return nullptr;
    return IODeviceMemory::withRange(fConsolePhys, (IOByteCount)fHeight * fRowBytes);
}

IODeviceMemory *StrixAMDFB::getVRAMRange(void) { return getApertureRange(kIOFBSystemAperture); }
IOReturn StrixAMDFB::enableController(void)    { return kIOReturnSuccess; }
const char *StrixAMDFB::getPixelFormats(void)
{
    static const char kFormats[] = IO32BitDirectPixels "\0" kIO30BitDirectPixels "\0";
    return fEnable30Bit ? kFormats : IO32BitDirectPixels "\0";
}
UInt64 StrixAMDFB::getPixelFormatsForDisplayMode(IODisplayModeID, IOIndex) { return 0; }
IOReturn StrixAMDFB::setApertureEnable(IOPixelAperture, IOOptionBits) { return kIOReturnSuccess; }
IOReturn StrixAMDFB::setStartupDisplayMode(IODisplayModeID, IOIndex)  { return kIOReturnSuccess; }
IOReturn StrixAMDFB::getStartupDisplayMode(IODisplayModeID *m, IOIndex *d)
{
    IOReturn r = getCurrentDisplayMode(m, d);
    if (r == kIOReturnSuccess && d && fEnable30Bit) *d = 1;   // prefer 30-bit ARGB2101010 at login
    return r;
}
IOReturn StrixAMDFB::setCLUTWithEntries(IOColorEntry *, UInt32, UInt32, IOOptionBits) { return kIOReturnSuccess; }

IOReturn StrixAMDFB::setAttribute(IOSelect attribute, uintptr_t value)
{
    if (attribute == kIOWindowServerActiveAttribute) return kIOReturnSuccess;
    if (attribute == kIOPowerAttribute) {
        if (value) {
            IOReturn r = IOFramebuffer::setAttribute(kIOPowerAttribute, value);
            handleEvent(kIOFBNotifyDidPowerOn, nullptr);
            if (gStrixHdrToneMap == 4 || fHdr10Active || fPqPipeActive) {
                if (fCurrentMillinits == 0U) {
                    fCurrentMillinits = fSavedSdrMillinits;
                    fCurrentHdrMult   = StrixPq109::cfU6M12FromMillinits(fCurrentMillinits);
                }
                refreshHdrHardwareState(true);
            } else {
                if (fMmio && fHwLock &&
                    (fNsGainSdr[0] != 8192U || fNsGainSdr[1] != 8192U || fNsGainSdr[2] != 8192U)) {
                    IOLockLock(fHwLock);
                    applyHardwareCscLocked(fNsGainSdr[0], fNsGainSdr[1], fNsGainSdr[2]);
                    IOLockUnlock(fHwLock);
                }
                if (fBacklightBackend != kBacklightNone) {
                    setPanelMillinits(fXdrOverrideActive ? DCN35::OLED_MAX_HDR_MILLINITS : fSavedSdrMillinits, 12, false);
                }
            }
            cursorReprogram();                               // DCN may have lost the cursor registers
            return (r == kIOReturnUnsupported) ? kIOReturnSuccess : r;
        } else {
            handleEvent(kIOFBNotifyWillPowerOff, nullptr);
            IOReturn r = IOFramebuffer::setAttribute(kIOPowerAttribute, 0);
            return (r == kIOReturnUnsupported) ? kIOReturnSuccess : r;
        }
    }
    return IOFramebuffer::setAttribute(attribute, value);
}

IOReturn StrixAMDFB::getAttribute(IOSelect attribute, uintptr_t *value)
{
    if (attribute == kIOWindowServerActiveAttribute) {
        if (value) *value = 1;
        return kIOReturnSuccess;
    }
    if (attribute == kIOHardwareCursorAttribute) {
        uint32_t sw = 0;
        if (!fCurTmp || !fCurLock || PE_parse_boot_argn("-strixswcursor", &sw, sizeof(sw)))
            return kIOReturnUnsupported;
        if (value) *value = 1;   // kIOFBHWCursorSupported
        return kIOReturnSuccess;
    }
    return IOFramebuffer::getAttribute(attribute, value);
}

IOItemCount StrixAMDFB::getConnectionCount(void) { return 1; }

IOReturn StrixAMDFB::setAttributeForConnection(IOIndex connectIndex, IOSelect attribute, uintptr_t value)
{
    switch (attribute) {
        case kConnectionPower:
        case kConnectionFlags:
        case kConnectionColorMode:
        case kConnectionColorModesSupported:
        case 'cyuu':
        case 'dflg':
        case 'bpc ':
        case 'bpb ':
        case 0x00647064:
        case 0x00677264:
            return kIOReturnSuccess;
        default:
            return IOFramebuffer::setAttributeForConnection(connectIndex, attribute, value);
    }
}

IOReturn StrixAMDFB::getAttributeForConnection(IOIndex connectIndex, IOSelect attribute, uintptr_t *value)
{
    if (connectIndex != 0) return kIOReturnBadArgument;
    if (attribute == kConnectionSupportsHLDDCSense) {
        return (fEdidLen >= 128U) ? kIOReturnSuccess : kIOReturnUnsupported;
    }
    if (!value) return kIOReturnBadArgument;
    switch (attribute) {
        case kConnectionFlags:
            *value = fIsBuiltInPanel ? kIOConnectionBuiltIn : 0U;
            return kIOReturnSuccess;
        case kConnectionEnable:
        case 'cena':
        case kConnectionColorMode:
        case kConnectionColorModesSupported:
            *value = 1;
            return kIOReturnSuccess;
        case 'bpc ':
        case 0x00647064:
        case 0x00677264:
            *value = fEnable30Bit ? 2U : 1U;
            return kIOReturnSuccess;
        default:
            return IOFramebuffer::getAttributeForConnection(0, attribute, value);
    }
}

void StrixAMDFB::initStandalonePool(void)
{
    static const IOByteCount trySizes[3] = {
        512ULL * 1024ULL * 1024ULL,
        256ULL * 1024ULL * 1024ULL,
        128ULL * 1024ULL * 1024ULL
    };
    const mach_vm_address_t physMask = 0xfffffffff000ULL;
    const IOOptionBits memOpts = kIOMemoryKernelUserShared | kIOMemoryPhysicallyContiguous | kIODirectionInOut;
    IOBufferMemoryDescriptor *poolDesc = nullptr;
    IOByteCount chosenBytes = 0;

    for (uint32_t sizeIdx = 0U; sizeIdx < 3U; sizeIdx++) {
        poolDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, memOpts, trySizes[sizeIdx], physMask);
        if (poolDesc) {
            if (poolDesc->prepare() == kIOReturnSuccess) {
                chosenBytes = trySizes[sizeIdx];
                break;
            }
            poolDesc->release();
            poolDesc = nullptr;
        }
    }
    if (!poolDesc) return;

    fPoolAllocator = IORangeAllocator::withRange(chosenBytes, 0x1000, 0, IORangeAllocator::kLocking);
    if (!fPoolAllocator) {
        poolDesc->complete();
        poolDesc->release();
        return;
    }
    fPoolMem  = poolDesc;
    fPoolVirt = poolDesc->getBytesNoCopy();
    fPoolSize = chosenBytes;
    fPoolPhys = poolDesc->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
}

void StrixAMDFB::standaloneVblFire(void *param0, void *)
{
    StrixAMDFB *selfPtr = static_cast<StrixAMDFB *>(param0);
    if (!selfPtr || selfPtr->fStopping) return;

    uint64_t nowAbs = mach_absolute_time();
    uint64_t targetAbs = selfPtr->fVblNextDeadline;
    uint64_t lead50Us = 0ULL;
    nanoseconds_to_absolutetime(50000ULL, &lead50Us);
    if (targetAbs > nowAbs + lead50Us) {
        thread_call_enter_delayed(selfPtr->fVblTimer, targetAbs);
        return;
    }

    gPhxVblLastAbs = targetAbs ? targetAbs : nowAbs;
    gPhxVblLastAbsHead[0] = gPhxVblLastAbs;
    __sync_fetch_and_add(&gPhxVblSeq, 1ULL);
    __sync_fetch_and_add(&gPhxVblSeqHead[0], 1ULL);

    for (uint32_t slotIdx = 0U; slotIdx < 4U; slotIdx++) {
        if (selfPtr->fVblSlots[slotIdx].handler) {
            selfPtr->fVblSlots[slotIdx].handler(selfPtr->fVblSlots[slotIdx].target, selfPtr->fVblSlots[slotIdx].ref);
        }
    }

    uint64_t periodAbs = 0ULL;
    nanoseconds_to_absolutetime(selfPtr->fFrameNs ? selfPtr->fFrameNs : 16666667ULL, &periodAbs);
    uint64_t curNow = mach_absolute_time();
    uint64_t nextAbs = (selfPtr->fVblNextDeadline && selfPtr->fVblNextDeadline + periodAbs > curNow)
                       ? (selfPtr->fVblNextDeadline + periodAbs)
                       : (curNow + periodAbs);
    selfPtr->fVblNextDeadline = nextAbs;
    uint64_t stageLead = 0ULL;
    nanoseconds_to_absolutetime(1500000ULL, &stageLead);
    thread_call_enter_delayed(selfPtr->fVblTimer, (nextAbs > stageLead) ? (nextAbs - stageLead) : nextAbs);
}

bool StrixAMDFB::startStandaloneBase(IOService *provider)
{
    fPci = OSDynamicCast(IOPCIDevice, provider);
    if (!fPci) return false;

    if (OSIterator *clientIter = fPci->getClientIterator()) {
        while (OSObject *clientObj = clientIter->getNextObject()) {
            if (clientObj != this && OSDynamicCast(IOFramebuffer, clientObj)) {
                fOtherFbPresent = true;
            }
        }
        clientIter->release();
    }

    PE_Video consoleInfo;
    bzero(&consoleInfo, sizeof(consoleInfo));
    if (!getPlatform() || getPlatform()->getConsoleInfo(&consoleInfo) != kIOReturnSuccess ||
        !consoleInfo.v_baseAddr || consoleInfo.v_depth != 32UL ||
        !consoleInfo.v_width || !consoleInfo.v_height ||
        consoleInfo.v_rowBytes < consoleInfo.v_width * 4UL ||
        consoleInfo.v_width > 16384UL || consoleInfo.v_height > 16384UL) {
        return false;
    }

    fWidth    = (uint32_t)consoleInfo.v_width;
    fHeight   = (uint32_t)consoleInfo.v_height;
    fRowBytes = (uint32_t)consoleInfo.v_rowBytes;

    IOPhysicalAddress consolePhys = 0;
    if ((consoleInfo.v_baseAddr >> 47) < 0x1ffffUL) {
        consolePhys = (IOPhysicalAddress)consoleInfo.v_baseAddr;
    } else {
        const uint32_t *consoleVa = (const uint32_t *)consoleInfo.v_baseAddr;
        IOItemCount barCount = fPci->getDeviceMemoryCount();
        for (IOItemCount barIdx = 0U; barIdx < barCount && !consolePhys; barIdx++) {
            IODeviceMemory *barMem = fPci->getDeviceMemoryWithIndex(barIdx);
            if (!barMem || barMem->getLength() < (IOByteCount)fHeight * fRowBytes) continue;
            IODeviceMemory *subMem = IODeviceMemory::withSubRange(barMem, 0, 0x10000);
            if (!subMem) continue;
            IOMemoryMap *probeMap = subMem->map(kIOMapInhibitCache);
            subMem->release();
            if (!probeMap) continue;
            const uint32_t *barVa = (const uint32_t *)probeMap->getVirtualAddress();
            uint32_t matchCount = 0U;
            uint32_t nonZeroCount = 0U;
            for (uint32_t wordIdx = 0U; wordIdx < 0x4000U; wordIdx++) {
                uint32_t wordVal = consoleVa[wordIdx];
                if (wordVal == barVa[wordIdx]) matchCount++;
                if (wordVal != 0U) nonZeroCount++;
            }
            if (matchCount == 0x4000U && nonZeroCount > 0U) {
                consolePhys = barMem->getPhysicalAddress();
            }
            probeMap->release();
        }
    }
    if (!consolePhys) return false;

    fConsolePhys = consolePhys & ~0xfffULL;
    fScanoutBarOffset = ~0ULL;
    for (IOItemCount barIdx = 0U; barIdx < fPci->getDeviceMemoryCount(); barIdx++) {
        IODeviceMemory *barMem = fPci->getDeviceMemoryWithIndex(barIdx);
        if (!barMem) continue;
        IOPhysicalAddress barBase = barMem->getPhysicalAddress();
        if (fConsolePhys >= barBase && (fConsolePhys - barBase) < barMem->getLength()) {
            if (barIdx == 0U) fScanoutBarOffset = fConsolePhys - barBase;
            break;
        }
    }

    if (IODeviceMemory *fbMem = IODeviceMemory::withRange(fConsolePhys, (IOByteCount)fHeight * fRowBytes)) {
        fBarConsoleMap = fbMem->map(kIOMapWriteCombineCache);
        fbMem->release();
    }
    if (!fBarConsoleMap) return false;

    if (!IOFramebuffer::start(provider)) {
        OSSafeReleaseNULL(fBarConsoleMap);
        return false;
    }

    fGpuVaAllocator = IORangeAllocator::withRange(0xffffffffffULL, 0x1000, 0, IORangeAllocator::kLocking);
    initStandalonePool();

    if (fIsBuiltInPanel) {
        setProperty("built-in", kOSBooleanTrue);
    }
    setProperty("PhxFBWidth", fWidth, 32);
    setProperty("PhxFBHeight", fHeight, 32);

    const PrimaryModeEntry *activeEntry = findPrimaryMode(fCurrentMode);
    fRefreshMilliHz = activeEntry ? activeEntry->refreshMilliHz : (fGopMeasuredMilliHz ? fGopMeasuredMilliHz : 60000U);
    fHTotal = activeEntry ? activeEntry->hTotal : fHwHTotal;
    fVTotal = activeEntry ? activeEntry->vTotal : fHwVTotal120;
    fFrameNs = 1000000000000ULL / (uint64_t)fRefreshMilliHz;
    nanoseconds_to_absolutetime(fFrameNs, &gPhxFrameAbs);
    gPhxFrameAbsHead[0] = gPhxFrameAbs;

    setProperty("PhxFBRefreshMilliHz", fRefreshMilliHz, 32);
    if (fHTotal != 0U) {
        setProperty("PhxFBHTotal", fHTotal, 32);
        setProperty("PhxFBVTotal", fVTotal, 32);
    }

    fStopping = false;
    fVblTimer = thread_call_allocate(&StrixAMDFB::standaloneVblFire, this);
    if (fVblTimer) {
        clock_interval_to_deadline((uint32_t)(fFrameNs / 1000ULL), kMicrosecondScale, &fVblNextDeadline);
        thread_call_enter_delayed(fVblTimer, fVblNextDeadline);
    }

    static IOPMPowerState standalonePowerStates[2] = {
        { 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
        { 1, kIOPMDeviceUsable, IOPMPowerOn, IOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 }
    };
    registerPowerDriver(this, standalonePowerStates, 2);

    phxHoldInit(this, 120);
    phxAgdcInstall();
    return true;
}

void StrixAMDFB::stopStandaloneBase(IOService *provider)
{
    fStopping = true;
    if (fBringupService) {
        if (const OSSymbol *relSym = OSSymbol::withCStringNoCopy("phxScanoutRelease")) {
            fBringupService->callPlatformFunction(relSym, false, nullptr, nullptr, nullptr, nullptr);
            relSym->release();
        }
    }
    phxAgdcRemove();
    if (fVblTimer) {
        thread_call_cancel(fVblTimer);
        while (!thread_call_free(fVblTimer)) {
            thread_call_cancel(fVblTimer);
            IOSleep(5);
        }
        fVblTimer = nullptr;
    }
    gPhxFrameAbs = 0ULL;
    gPhxFrameAbsHead[0] = 0ULL;
    OSSafeReleaseNULL(fAliasRamMap);
    OSSafeReleaseNULL(fBringupService);
    OSSafeReleaseNULL(fBarConsoleMap);
    OSSafeReleaseNULL(fGpuVaAllocator);
    OSSafeReleaseNULL(fPoolAllocator);
    if (fPoolMem) {
        fPoolMem->complete();
        OSSafeReleaseNULL(fPoolMem);
    }
    fPoolVirt = nullptr;
    fPoolSize = 0;
    fPoolPhys = 0;
    IOFramebuffer::stop(provider);
}

IOReturn StrixAMDFB::registerForInterruptType(IOSelect interruptType, IOFBInterruptProc proc,
                                              OSObject *target, void *ref, void **interruptRef)
{
    if (interruptType == kIOFBConnectInterruptType) {
        fConnectSlot.handler = proc;
        fConnectSlot.target  = target;
        fConnectSlot.ref     = ref;
        if (interruptRef) *interruptRef = &fConnectSlot;
        return kIOReturnSuccess;
    }
    if (interruptType != kIOFBVBLInterruptType) return kIOReturnUnsupported;

    for (uint32_t i = 0; i < 4; i++) {
        if (!fVblSlots[i].handler) {
            fVblSlots[i].target  = target;
            fVblSlots[i].ref     = ref;
            fVblSlots[i].handler = proc;
            IOLog("StrixFB: VBL handler %u: %s\n", i,
                  target ? target->getMetaClass()->getClassName() : "(no target)");
            if (interruptRef) *interruptRef = &fVblSlots[i];
            return kIOReturnSuccess;
        }
    }
    return kIOReturnNoResources;
}

IOReturn StrixAMDFB::unregisterInterrupt(void *interruptRef)
{
    for (int i = 0; i < 4; i++) {
        if (interruptRef == &fVblSlots[i]) fVblSlots[i].handler = nullptr;
    }
    return kIOReturnSuccess;
}

IOReturn StrixAMDFB::setInterruptState(void *, UInt32) { return kIOReturnSuccess; }

// ============================================================================
// 6. Hardware cursor (1.5.0)
// ============================================================================
// WindowServer drew the cursor into every composite; with a foreground app redrawing in front the composites ran 3-6 ms and
// the pointer moved at the compositor's rate. The DCN cursor plane is fetched and blended by the display engine on
// every refresh, so the pointer moves at 120 Hz whatever the compositor does.
// Registers: Linux dcn_3_5_0_offset.h / _sh_mask.h (DCN base segment 2 = 0x34C0, segment 3 = 0x9000); programming
// order: dcn20_hubp.c hubp2_cursor_set_attributes / _set_position, dcn30_dpp.c dpp3_set_cursor_attributes.


bool StrixAMDFB::cursorInit(void)
{
    if (fCurReady) return true;
    if (fCurInitTries > 20 || !fMmio || !fPci || !fCurTmp || !fCurLock) return false;
    fCurInitTries++;
    uint64_t phys = 0, mc = 0;
    uint64_t cursorSlotOff = 0ULL;
    bool hasDedicatedSlot = false;
    if (OSIterator *it = fPci->getClientIterator()) {
        while (OSObject *o = it->getNextObject()) {
            IOService *svc = OSDynamicCast(IOService, o);
            if (!svc) continue;
            OSNumber *p = OSDynamicCast(OSNumber, svc->getProperty("phx-fb-phys"));
            OSNumber *m = OSDynamicCast(OSNumber, svc->getProperty("phx-fb-mc-base"));
            if (p && m) {
                phys = p->unsigned64BitValue();
                mc = m->unsigned64BitValue();
                if (OSNumber *curOffNum = OSDynamicCast(OSNumber, svc->getProperty("phx-vram-cursor-off"))) {
                    cursorSlotOff = curOffNum->unsigned64BitValue();
                    if (cursorSlotOff != 0ULL) hasDedicatedSlot = true;
                }
                break;
            }
        }
        it->release();
    }
    if (!phys || !mc) return false;
    const uint64_t prim = ((uint64_t)(rreg32(StrixCur::PRIMARY_ADDR_HI) & 0xffffU) << 32) | rreg32(StrixCur::PRIMARY_ADDR);
    const uint64_t frameBytes = (uint64_t)fHeight * (uint64_t)fRowBytes;
    const uint64_t cursorTotalBytes = 2ULL * StrixCur::kSlotBytes;
    uint64_t slotOff = hasDedicatedSlot ? cursorSlotOff : StrixCur::kSlotOff;
    bool scanoutMatchesLegacy = (prim == mc + StrixCur::kScanBuf0 || prim == mc + StrixCur::kScanBuf1);
    bool scanoutInCarveout = (prim >= mc) && ((prim - mc) >= 0x1000000ULL) && ((prim - mc) < 0x40000000ULL);
    if ((!hasDedicatedSlot && !scanoutMatchesLegacy) || (hasDedicatedSlot && !scanoutMatchesLegacy && !scanoutInCarveout)) {
        if (fCurInitTries <= 3)
            IOLog("StrixFB: hw cursor waits: primary surface 0x%llx is not a PhxBringup scan-out buffer (mc 0x%llx)\n",
                  (unsigned long long)prim, (unsigned long long)mc);
        return false;
    }
    uint64_t primOff = prim - mc;
    bool overlapsPrimary = (slotOff < primOff + frameBytes) && (primOff < slotOff + cursorTotalBytes);
    if (overlapsPrimary) return false;
    if (!hasDedicatedSlot && frameBytes > (StrixCur::kSlotOff - StrixCur::kScanBuf0)) return false;
    IODeviceMemory *mem = IODeviceMemory::withRange(phys + slotOff, cursorTotalBytes);
    if (!mem) return false;
    IOMemoryMap *map = mem->map(kIOMapWriteCombineCache);
    mem->release();
    if (!map) return false;
    fCurMap = map;
    fCurKva = (volatile uint8_t *)map->getVirtualAddress();
    for (uint64_t i = 0; i < 2 * StrixCur::kSlotBytes; i += 4) *(volatile uint32_t *)(fCurKva + i) = 0;
    __asm__ __volatile__("sfence" ::: "memory");
    fCurMc = mc + slotOff;
    fCurReady = true;
    IOLog("StrixFB: hw cursor ready: slots at carve-out 0x%llx (mc 0x%llx, dedicated=%d)\n",
          (unsigned long long)slotOff, (unsigned long long)fCurMc, hasDedicatedSlot ? 1 : 0);
    return true;
}

// Called with fCurLock held.
void StrixAMDFB::cursorProgramImageLocked(void)
{
    using namespace StrixCur;
    const uint64_t a = fCurMc + (uint64_t)fCurSlot * kSlotBytes;
    const uint32_t pitchEnum = fCurPitch == 64 ? 0 : fCurPitch == 128 ? 1 : 2;
    const uint32_t lpc = fCurW <= 32 ? 4 : fCurW <= 64 ? 3 : fCurW <= 128 ? 2 : 1;   // hubp2_get_lines_per_chunk
    wreg32(ADDR_HI, (uint32_t)(a >> 32) & 0xffffU);
    wreg32(ADDR, (uint32_t)a);
    wreg32(SIZE, (fCurW << 16) | fCurH);
    uint32_t ctl = rreg32(CTRL) & ~(CTRL_MODE | CTRL_PITCH | CTRL_LPC | CTRL_2X | CTRL_TMZ);
    wreg32(CTRL, ctl | (kModeUnPremul << 8) | (pitchEnum << 16) | (lpc << 24));
    wreg32(SETTINGS, (rreg32(SETTINGS) & ~0x3FFU) | (3U << 8));   // CHUNK_HDL_ADJUST 3, DST_Y_OFFSET 0
}

// Called with fCurLock held.
void StrixAMDFB::cursorProgramPositionLocked(void)
{
    using namespace StrixCur;
    int32_t x = fCurX - fCurAdjX, y = fCurY - fCurAdjY;   // top-left of the converted image
    uint32_t hx = 0, hy = 0;
    if (x < 0) { hx = (uint32_t)-x; x = 0; }
    if (y < 0) { hy = (uint32_t)-y; y = 0; }
    const bool en = fCurProgrammed && fCurVisible && hx < fCurW && hy < fCurH && hx < 256 && hy < 256 &&
                    (uint32_t)x < fWidth && (uint32_t)y < fHeight;
    wreg32(POS, ((uint32_t)x << 16) | (uint32_t)y);
    wreg32(HOT, (hx << 16) | hy);
    wreg32(DST, 0);                                   // earliest fetch deadline: never late
    const uint32_t ctl = rreg32(CTRL), cnvc = rreg32(CNVC);
    wreg32(CTRL, en ? (ctl | CTRL_ENABLE) : (ctl & ~CTRL_ENABLE));
    wreg32(CNVC, en ? (cnvc | CNVC_ENABLE) : (cnvc & ~CNVC_ENABLE));
}

void StrixAMDFB::cursorApplyColor(void)
{
    using namespace StrixCur;
    if (!fCurLock || !fMmio) return;
    const bool pqCur = fPqPipeActive || fHdr10Active;
    const IOInterruptState is = IOSimpleLockLockDisableInterrupt(fCurLock);
    uint32_t c = rreg32(CNVC) & ~(CNVC_EXPAND | CNVC_ROM | CNVC_MODE);
    c |= kModeUnPremul << 4;
    if (pqCur && gStrixHwCursorHdrRom) c |= CNVC_ROM;
    wreg32(CNVC, c);
    const uint32_t scale = pqCur ? (uint32_t)gStrixHwCursorHdrScale & 0xffffU : 0x3c00U;
    wreg32(FPSB, (rreg32(FPSB) & 0xffff0000U) | scale);
    IOSimpleLockUnlockEnableInterrupt(fCurLock, is);
}

void StrixAMDFB::cursorHide(void)
{
    using namespace StrixCur;
    if (!fCurLock || !fMmio) return;
    const IOInterruptState is = IOSimpleLockLockDisableInterrupt(fCurLock);
    fCurProgrammed = false;
    wreg32(CTRL, rreg32(CTRL) & ~CTRL_ENABLE);
    wreg32(CNVC, rreg32(CNVC) & ~CNVC_ENABLE);
    IOSimpleLockUnlockEnableInterrupt(fCurLock, is);
}

void StrixAMDFB::cursorReprogram(void)
{
    if (!fCurLock || !fCurReady || !fCurProgrammed) return;
    if (fCurKva && fCurTmp && fCurW && fCurH &&
        fCurW <= StrixCur::kMax && fCurH <= StrixCur::kMax &&
        (fCurPitch == 64 || fCurPitch == 128 || fCurPitch == 256) && fCurPitch >= fCurW) {
        const uint32_t curW = fCurW, curH = fCurH, curPitch = fCurPitch, curSlot = fCurSlot & 1U;
        volatile uint8_t *dst = fCurKva + (uint64_t)curSlot * StrixCur::kSlotBytes;
        for (uint32_t row = 0; row < curH; row++) {
            const uint32_t *srcRow = (const uint32_t *)(fCurTmp + (size_t)row * curW * 4);
            volatile uint32_t *dstRow = (volatile uint32_t *)(dst + (size_t)row * curPitch * 4);
            for (uint32_t col = 0; col < curW; col++) dstRow[col] = srcRow[col];
            for (uint32_t col = curW; col < curPitch; col++) dstRow[col] = 0;
        }
        __asm__ __volatile__("sfence" ::: "memory");
    }
    const IOInterruptState is = IOSimpleLockLockDisableInterrupt(fCurLock);
    if (gStrixHwCursorLockRegs) wreg32(StrixCur::VLOCK, 1);
    cursorProgramImageLocked();
    cursorProgramPositionLocked();
    if (gStrixHwCursorLockRegs) wreg32(StrixCur::VLOCK, 0);
    IOSimpleLockUnlockEnableInterrupt(fCurLock, is);
    cursorApplyColor();
}

IOReturn StrixAMDFB::setCursorImage(void *cursorImage)
{
    using namespace StrixCur;
    IOHardwareCursorDescriptor desc;
    bzero(&desc, sizeof desc);
    desc.majorVersion = kHardwareCursorDescriptorMajorVersion;
    desc.minorVersion = kHardwareCursorDescriptorMinorVersion;
    desc.width = kMax;
    desc.height = kMax;
    desc.bitDepth = 32;            // direct ARGB8888, straight alpha
    IOHardwareCursorInfo info;
    bzero(&info, sizeof info);
    info.majorVersion = kHardwareCursorInfoMajorVersion;
    info.minorVersion = kHardwareCursorInfoMinorVersion;
    info.hardwareCursorData = fCurTmp;
    // Always offered: the first call (IOFramebuffer's postOpen probe) records this descriptor in IOFBCursorInfo.
    if (!fCurTmp || !convertCursorImage(cursorImage, &desc, &info)) {
        OSAddAtomic64(1, &gCurImagesFail);
        if (fCurProgrammed) cursorHide();
        return kIOReturnUnsupported;
    }
    if (!gStrixHwCursor || ((fPqPipeActive || fHdr10Active) && !gStrixHwCursorHdr) ||
        (fCurModeWidth != 0 && (fCurModeWidth != fWidth || fCurModeHeight != fHeight))) {
        OSAddAtomic64(1, &gCurPolicyOff);
        if (fCurProgrammed) cursorHide();
        return kIOReturnUnsupported;
    }
    const uint32_t w = info.cursorWidth, h = info.cursorHeight;
    if (!cursorInit() || !w || !h || w > kMax || h > kMax) {
        OSAddAtomic64(1, &gCurImagesFail);
        if (fCurProgrammed) cursorHide();
        return kIOReturnUnsupported;
    }
    // convertCursorImage pads the shape so its hot spot lands at (4,4) when the shape allows; setCursorState's x,y
    // are the unpadded image's top-left (cursorLoc - hotSpot), so the padding moves the image back.
    int32_t adjX = 0, adjY = 0;
    if (priv) {
        const unsigned idx = ((uintptr_t)cursorImage != 0) ? 1 : 0;
        adjX = (int32_t)info.cursorHotSpotX - (int32_t)priv->hotSpot[idx].x;
        adjY = (int32_t)info.cursorHotSpotY - (int32_t)priv->hotSpot[idx].y;
        if (adjX < 0 || adjX > 8) adjX = 0;
        if (adjY < 0 || adjY > 8) adjY = 0;
    }
    const uint32_t pitch = w <= 64 ? 64 : w <= 128 ? 128 : 256;
    const uint32_t slot = fCurSlot ^ 1;
    volatile uint8_t *dst = fCurKva + (uint64_t)slot * kSlotBytes;
    for (uint32_t r = 0; r < h; r++) {
        const uint32_t *s = (const uint32_t *)(fCurTmp + (size_t)r * w * 4);
        volatile uint32_t *d = (volatile uint32_t *)(dst + (size_t)r * pitch * 4);
        for (uint32_t c = 0; c < w; c++) d[c] = s[c];
    }
    __asm__ __volatile__("sfence" ::: "memory");

    const IOInterruptState is = IOSimpleLockLockDisableInterrupt(fCurLock);
    fCurSlot = slot; fCurW = w; fCurH = h; fCurPitch = pitch; fCurAdjX = adjX; fCurAdjY = adjY;
    fCurProgrammed = true;
    if (gStrixHwCursorLockRegs) wreg32(VLOCK, 1);
    cursorProgramImageLocked();
    cursorProgramPositionLocked();
    if (gStrixHwCursorLockRegs) wreg32(VLOCK, 0);
    IOSimpleLockUnlockEnableInterrupt(fCurLock, is);
    cursorApplyColor();
    OSAddAtomic64(1, &gCurImagesOk);
    return kIOReturnSuccess;
}

IOReturn StrixAMDFB::setCursorState(SInt32 x, SInt32 y, bool visible)
{
    OSAddAtomic64(1, &gCurStates);
    if (!fCurLock) return kIOReturnSuccess;
    const IOInterruptState is = IOSimpleLockLockDisableInterrupt(fCurLock);
    fCurX = x; fCurY = y; fCurVisible = visible;
    if (fCurProgrammed) {
        if (gStrixHwCursorLockRegs) wreg32(StrixCur::VLOCK, 1);
        cursorProgramPositionLocked();
        if (gStrixHwCursorLockRegs) wreg32(StrixCur::VLOCK, 0);
    }
    IOSimpleLockUnlockEnableInterrupt(fCurLock, is);
    return kIOReturnSuccess;
}

void StrixAMDFB::cursorStatus(char *buf, size_t len)
{
    using namespace StrixCur;
    snprintf(buf, len,
             "ready %d programmed %d visible %d hdr %d pq %d | %ux%u pitch %u slot %u adj %d,%d pos %d,%d | mc 0x%llx | "
             "CTRL 0x%08x SIZE 0x%08x POS 0x%08x HOT 0x%08x ADDR 0x%04x%08x CNVC 0x%08x FPSB 0x%08x | "
             "images %lld fail %lld policy_off %lld moves %lld",
             fCurReady, fCurProgrammed, fCurVisible, fHdr10Active, fPqPipeActive, fCurW, fCurH, fCurPitch, fCurSlot, fCurAdjX, fCurAdjY,
             fCurX, fCurY, (unsigned long long)fCurMc,
             fMmio ? rreg32(CTRL) : 0, fMmio ? rreg32(SIZE) : 0, fMmio ? rreg32(POS) : 0, fMmio ? rreg32(HOT) : 0,
             fMmio ? rreg32(ADDR_HI) : 0, fMmio ? rreg32(ADDR) : 0, fMmio ? rreg32(CNVC) : 0, fMmio ? rreg32(FPSB) : 0,
             gCurImagesOk, gCurImagesFail, gCurPolicyOff, gCurStates);
}
