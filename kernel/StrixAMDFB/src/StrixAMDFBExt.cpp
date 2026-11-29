#include "../include/StrixAMDFB.hpp"
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>

namespace {

static StrixAMDFBExt *gActiveStrixExtFB = nullptr;
static bool gExtSysctlRegistered = false;
static int gExtRefreshCount = 0;
static int gExtOnlineSysctl = 0;
static SInt64 gExtVblTicksSysctl = 0;
static int gExtStatusPad = 0;

static int strix_ext_refresh_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    int curVal = gExtRefreshCount;
    int errCode = sysctl_handle_int(oidp, &curVal, 0, req);
    if (errCode || !req->newptr) return errCode;
    if (curVal != 0 && gActiveStrixExtFB) {
        if (curVal == 3) {
            gActiveStrixExtFB->completeModeSwitchFromBringup();
        } else {
            bool forceNotify = (curVal == 2);
            gActiveStrixExtFB->refreshFromBringup(forceNotify);
            if (forceNotify) {
                gActiveStrixExtFB->forceWake();
            }
        }
        gExtRefreshCount++;
    }
    return 0;
}

SYSCTL_PROC(_debug, OID_AUTO, strix_ext_refresh,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
            nullptr, 0, strix_ext_refresh_sysctl, "I",
            "StrixAMDFBExt: write 1 to sync HDMI state, 2 to also force connect notify and wake, 3 to finish mode switch silently");

SYSCTL_INT(_debug, OID_AUTO, strix_ext_online, CTLFLAG_RD | CTLFLAG_LOCKED,
           &gExtOnlineSysctl, 0,
           "StrixAMDFBExt: 1 when HDMI external display is online");

SYSCTL_QUAD(_debug, OID_AUTO, strix_ext_vbl_n, CTLFLAG_RD | CTLFLAG_LOCKED,
            &gExtVblTicksSysctl,
            "StrixAMDFBExt: OTG1 VBL tick counter");

static int strix_ext_status_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    char statusBuf[384];
    if (gActiveStrixExtFB) {
        gActiveStrixExtFB->formatStatus(statusBuf, sizeof(statusBuf));
    } else {
        snprintf(statusBuf, sizeof(statusBuf), "inactive");
    }
    return sysctl_handle_string(oidp, statusBuf, sizeof(statusBuf), req);
}

SYSCTL_PROC(_debug, OID_AUTO, strix_ext_status,
            CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
            &gExtStatusPad, 0, strix_ext_status_sysctl, "A",
            "StrixAMDFBExt: external display status summary");

struct ExtWorkLoopGate : public IOWorkLoop {
    static void wakeEvent(IOWorkLoop *workLoop, void *eventPtr) {
        static_cast<ExtWorkLoopGate *>(workLoop)->wakeupGate(eventPtr, false);
    }
};

struct CtaVicTimingEntry {
    uint32_t vic;
    uint32_t width;
    uint32_t height;
    uint32_t refreshMilliHz;
    uint64_t pixelClockHz;
    uint32_t hTotal;
    uint32_t vTotal;
    uint32_t hSyncOff;
    uint32_t hSyncWidth;
    uint32_t vSyncOff;
    uint32_t vSyncWidth;
    uint32_t hSyncPos;
    uint32_t vSyncPos;
};

static const CtaVicTimingEntry kCtaVicTable[] = {
    {   1U,  640U,  480U,  60000U,  25175000ULL,  800U,  525U,  16U,  96U, 10U,  2U, 0U, 0U },
    {   2U,  720U,  480U,  60000U,  27000000ULL,  858U,  525U,  16U,  62U,  9U,  6U, 0U, 0U },
    {   3U,  720U,  480U,  60000U,  27000000ULL,  858U,  525U,  16U,  62U,  9U,  6U, 0U, 0U },
    {   4U, 1280U,  720U,  60000U,  74250000ULL, 1650U,  750U, 110U,  40U,  5U,  5U, 1U, 1U },
    {  16U, 1920U, 1080U,  60000U, 148500000ULL, 2200U, 1125U,  88U,  44U,  4U,  5U, 1U, 1U },
    {  17U,  720U,  576U,  50000U,  27000000ULL,  864U,  625U,  12U,  64U,  5U,  5U, 0U, 0U },
    {  18U,  720U,  576U,  50000U,  27000000ULL,  864U,  625U,  12U,  64U,  5U,  5U, 0U, 0U },
    {  19U, 1280U,  720U,  50000U,  74250000ULL, 1980U,  750U, 440U,  40U,  5U,  5U, 1U, 1U },
    {  31U, 1920U, 1080U,  50000U, 148500000ULL, 2640U, 1125U, 528U,  44U,  4U,  5U, 1U, 1U },
    {  32U, 1920U, 1080U,  24000U,  74250000ULL, 2750U, 1125U, 638U,  44U,  4U,  5U, 1U, 1U },
    {  33U, 1920U, 1080U,  25000U,  74250000ULL, 2640U, 1125U, 528U,  44U,  4U,  5U, 1U, 1U },
    {  34U, 1920U, 1080U,  30000U,  74250000ULL, 2200U, 1125U,  88U,  44U,  4U,  5U, 1U, 1U },
    {  41U, 1280U,  720U, 100000U, 148500000ULL, 1980U,  750U, 440U,  40U,  5U,  5U, 1U, 1U },
    {  47U, 1280U,  720U, 120000U, 148500000ULL, 1650U,  750U, 110U,  40U,  5U,  5U, 1U, 1U },
    {  63U, 1920U, 1080U, 120000U, 297000000ULL, 2200U, 1125U,  88U,  44U,  4U,  5U, 1U, 1U },
    {  64U, 1920U, 1080U, 100000U, 297000000ULL, 2640U, 1125U, 528U,  44U,  4U,  5U, 1U, 1U },
    {  68U, 1280U,  720U,  50000U,  74250000ULL, 1980U,  750U, 440U,  40U,  5U,  5U, 1U, 1U },
    {  69U, 1280U,  720U,  60000U,  74250000ULL, 1650U,  750U, 110U,  40U,  5U,  5U, 1U, 1U },
    {  73U, 1920U, 1080U,  24000U,  74250000ULL, 2750U, 1125U, 638U,  44U,  4U,  5U, 1U, 1U },
    {  76U, 1920U, 1080U,  60000U, 148500000ULL, 2200U, 1125U,  88U,  44U,  4U,  5U, 1U, 1U },
    {  89U, 2560U, 1080U,  50000U, 185625000ULL, 3300U, 1125U, 548U,  44U,  4U,  5U, 1U, 1U },
    {  90U, 2560U, 1080U,  60000U, 198000000ULL, 3000U, 1100U, 248U,  44U,  4U,  5U, 1U, 1U },
    {  91U, 2560U, 1080U, 100000U, 371250000ULL, 2970U, 1250U, 218U,  44U,  4U,  5U, 1U, 1U },
    {  92U, 2560U, 1080U, 120000U, 495000000ULL, 3300U, 1250U, 548U,  44U,  4U,  5U, 1U, 1U },
    {  93U, 3840U, 2160U,  24000U, 297000000ULL, 5500U, 2250U, 1276U, 88U,  8U, 10U, 1U, 1U },
    {  94U, 3840U, 2160U,  25000U, 297000000ULL, 5280U, 2250U, 1056U, 88U,  8U, 10U, 1U, 1U },
    {  95U, 3840U, 2160U,  30000U, 297000000ULL, 4400U, 2250U, 176U,  88U,  8U, 10U, 1U, 1U },
    {  96U, 3840U, 2160U,  50000U, 594000000ULL, 5280U, 2250U, 1056U, 88U,  8U, 10U, 1U, 1U },
    {  97U, 3840U, 2160U,  60000U, 594000000ULL, 4400U, 2250U, 176U,  88U,  8U, 10U, 1U, 1U },
    {  98U, 4096U, 2160U,  24000U, 297000000ULL, 5500U, 2250U, 1020U, 88U,  8U, 10U, 1U, 1U },
    {  99U, 4096U, 2160U,  25000U, 297000000ULL, 5280U, 2250U,  968U, 88U,  8U, 10U, 1U, 1U },
    { 100U, 4096U, 2160U,  30000U, 297000000ULL, 4400U, 2250U,   88U, 88U,  8U, 10U, 1U, 1U },
    { 101U, 4096U, 2160U,  50000U, 594000000ULL, 5280U, 2250U,  968U, 88U,  8U, 10U, 1U, 1U },
    { 102U, 4096U, 2160U,  60000U, 594000000ULL, 4400U, 2250U,   88U, 88U,  8U, 10U, 1U, 1U },
    { 103U, 3840U, 2160U,  24000U, 297000000ULL, 5500U, 2250U, 1276U, 88U,  8U, 10U, 1U, 1U },
    { 104U, 3840U, 2160U,  25000U, 297000000ULL, 5280U, 2250U, 1056U, 88U,  8U, 10U, 1U, 1U },
    { 105U, 3840U, 2160U,  30000U, 297000000ULL, 4400U, 2250U, 176U,  88U,  8U, 10U, 1U, 1U },
    { 106U, 3840U, 2160U,  50000U, 594000000ULL, 5280U, 2250U, 1056U, 88U,  8U, 10U, 1U, 1U },
    { 107U, 3840U, 2160U,  60000U, 594000000ULL, 4400U, 2250U, 176U,  88U,  8U, 10U, 1U, 1U },
};

static bool extEdidChecksumValid(const uint8_t *blockPtr)
{
    uint32_t sumVal = 0U;
    for (uint32_t byteIdx = 0U; byteIdx < 128U; byteIdx++) {
        sumVal += blockPtr[byteIdx];
    }
    return (sumVal & 0xffU) == 0U;
}

static uint32_t extSnapMilliHz(uint32_t rawMilliHz)
{
    static const uint32_t kRates[14] = {
        24000U, 25000U, 30000U, 48000U, 50000U, 60000U, 75000U,
        90000U, 100000U, 120000U, 144000U, 160000U, 165000U, 240000U
    };
    for (uint32_t rateIdx = 0U; rateIdx < 14U; rateIdx++) {
        uint32_t targetRate = kRates[rateIdx];
        uint32_t tolMilliHz = targetRate / 160U;
        if (rawMilliHz + tolMilliHz >= targetRate && rawMilliHz <= targetRate + tolMilliHz) {
            return targetRate;
        }
    }
    return rawMilliHz;
}

}

OSDefineMetaClassAndStructors(StrixAMDFBExt, IOFramebuffer)

bool StrixAMDFBExt::initWithPrimary(StrixAMDFB *primaryFb)
{
    if (!IOFramebuffer::init()) return false;
    fPrimary           = primaryFb;
    fPci               = nullptr;
    fBringupService    = nullptr;
    fBringupProbeTries = 0;
    fMmioMap           = nullptr;
    fMmio              = nullptr;
    fMmioBytes         = 0;
    fBarMap            = nullptr;
    fBar0Phys          = 0;
    fStateLock         = nullptr;
    fOnline            = false;
    fOnlineAtomic      = 0;
    fHdmiGeneration    = 0;
    fPhysWidth         = 1920U;
    fPhysHeight        = 1080U;
    fRefreshMilliHz    = 60000U;
    fHTotal            = 2200U;
    fVTotal            = 1125U;
    fHSyncOff          = 88U;
    fHSyncWidth        = 44U;
    fVSyncOff          = 4U;
    fVSyncWidth        = 5U;
    fHSyncPos          = 1U;
    fVSyncPos          = 1U;
    fPhysPitchBytes    = 1920U * 4U;
    fFbBarOff          = kPhxExtStaticBarOff;
    fEdidLen           = 0;
    bzero(fEdid, sizeof(fEdid));
    fImageWidthMm      = 600U;
    fImageHeightMm     = 340U;
    fFrameNsAtomic     = 16666667ULL;
    fEdidMaxVRate      = 60U;
    fEdidMaxHRateKhz   = 255U;
    fEdidMaxTmdsMhz    = 340U;
    fHwPhysWidth       = 1920U;
    fHwPhysHeight      = 1080U;
    fHwRefreshMilliHz  = 60000U;
    fModeSwitchingAtomic  = 0U;
    fVblResetAtomic       = 0U;
    fSwitchStartAbsAtomic = 0ULL;
    fLastReqSeq           = 0U;
    fCurrentMode       = kExtNativeMode;
    fCurrentDepth      = 0;
    bzero(fPhysModes, sizeof(fPhysModes));
    fPhysModeCount       = 0U;
    bzero(fScaledModes, sizeof(fScaledModes));
    fScaledModeCount     = 0;
    bzero(&fActiveScaledCopy, sizeof(fActiveScaledCopy));
    fHasActiveScaledCopy = false;
    fEnableScaledModes   = true;
    bzero(fVblSlots, sizeof(fVblSlots));
    bzero(&fConnectSlot, sizeof(fConnectSlot));
    fVblThread         = nullptr;
    fVblThreadExited   = 0;
    fStopping          = false;
    fVblWakeEvt        = 0;
    fVblNextDeadline   = 0;
    fVblTrimNs         = 0;
    fVblPhaseUs        = 0;
    fVblTicks          = 0;
    fVblAdjCount       = 0;
    uint32_t noScaledFlag = 0;
    if (PE_parse_boot_argn("-strixnoscaled", &noScaledFlag, sizeof(noScaledFlag))) {
        fEnableScaledModes = false;
    }
    return true;
}

void StrixAMDFBExt::applyOfflineDefaultsLocked(void)
{
    fOnline         = false;
    fPhysWidth      = 1920U;
    fPhysHeight     = 1080U;
    fRefreshMilliHz = 60000U;
    fHTotal         = 2200U;
    fVTotal         = 1125U;
    fHSyncOff       = 88U;
    fHSyncWidth     = 44U;
    fVSyncOff       = 4U;
    fVSyncWidth     = 5U;
    fHSyncPos       = 1U;
    fVSyncPos       = 1U;
    fPhysPitchBytes = 1920U * 4U;
    fFbBarOff       = kPhxExtStaticBarOff;
    fEdidLen        = 0;
    bzero(fEdid, sizeof(fEdid));
    fImageWidthMm   = 600U;
    fImageHeightMm  = 340U;
    fEdidMaxVRate   = 60U;
    fEdidMaxHRateKhz = 255U;
    fEdidMaxTmdsMhz = 340U;
    fHwPhysWidth    = 1920U;
    fHwPhysHeight   = 1080U;
    fHwRefreshMilliHz = 60000U;
    fLastReqSeq     = 0U;
    fCurrentMode    = kExtNativeMode;
    fCurrentDepth   = 0;
    fScaledModeCount     = 0;
    fHasActiveScaledCopy = false;
    rebuildPhysModesLocked();
    __atomic_store_n(&fModeSwitchingAtomic, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&fVblResetAtomic, 1U, __ATOMIC_RELEASE);
    __atomic_store_n(&fSwitchStartAbsAtomic, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&fOnlineAtomic, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&fFrameNsAtomic, 16666667ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&gPhxFrameAbsHead[1], 0ULL, __ATOMIC_RELEASE);
}

bool StrixAMDFBExt::samePhysTiming(uint32_t widthA, uint32_t heightA, uint32_t refreshA,
                                   uint32_t widthB, uint32_t heightB, uint32_t refreshB)
{
    if (widthA != widthB || heightA != heightB) return false;
    return (refreshA + 1500U >= refreshB) && (refreshB + 1500U >= refreshA);
}

void StrixAMDFBExt::makeStandardPhysMode(ExtPhysModeEntry *outMode,
                                         uint32_t widthVal, uint32_t heightVal,
                                         uint32_t refreshMilliHzVal, uint64_t pixelClockVal,
                                         uint32_t hTotalVal, uint32_t vTotalVal,
                                         uint32_t hSyncOffVal, uint32_t hSyncWidthVal,
                                         uint32_t vSyncOffVal, uint32_t vSyncWidthVal,
                                         uint32_t hSyncPosVal, uint32_t vSyncPosVal,
                                         uint32_t flagsVal)
{
    if (!outMode) return;
    bzero(outMode, sizeof(*outMode));
    outMode->width          = widthVal;
    outMode->height         = heightVal;
    outMode->refreshMilliHz = refreshMilliHzVal;
    outMode->pixelClockHz   = pixelClockVal;
    outMode->hTotal         = hTotalVal;
    outMode->vTotal         = vTotalVal;
    outMode->hSyncOff       = hSyncOffVal;
    outMode->hSyncWidth     = hSyncWidthVal;
    outMode->vSyncOff       = vSyncOffVal;
    outMode->vSyncWidth     = vSyncWidthVal;
    outMode->hSyncPos       = hSyncPosVal;
    outMode->vSyncPos       = vSyncPosVal;
    outMode->flags          = flagsVal;
}

void StrixAMDFBExt::appendEdidCandidateLocked(ExtEdidParseState *parseState,
                                              const ExtPhysModeEntry &candMode,
                                              bool isDetailed,
                                              bool isPreferred) const
{
    if (!parseState) return;
    if (candMode.width < 640U || candMode.height < 480U) return;
    if (candMode.width > kExtMaxScaledWidth || candMode.height > kExtMaxScaledHeight) return;
    if (candMode.hTotal <= candMode.width || candMode.vTotal <= candMode.height) return;
    if (candMode.pixelClockHz == 0ULL || candMode.refreshMilliHz < 23000U || candMode.refreshMilliHz > 360000U) return;

    if (candMode.width > parseState->maxWidth) parseState->maxWidth = candMode.width;
    if (candMode.height > parseState->maxHeight) parseState->maxHeight = candMode.height;
    uint32_t candHz = (candMode.refreshMilliHz + 500U) / 1000U;
    if (candHz >= 24U && candHz <= 360U && candHz > parseState->maxVRateHz) {
        parseState->maxVRateHz = candHz;
    }
    if (isPreferred && !parseState->hasPreferred) {
        parseState->hasPreferred = true;
        parseState->prefWidth = candMode.width;
        parseState->prefHeight = candMode.height;
        parseState->prefRefreshMilliHz = candMode.refreshMilliHz;
    }

    for (uint32_t prevIdx = 0U; prevIdx < parseState->candidateCount; prevIdx++) {
        ExtPhysModeEntry &existing = parseState->candidates[prevIdx];
        if (samePhysTiming(existing.width, existing.height, existing.refreshMilliHz,
                           candMode.width, candMode.height, candMode.refreshMilliHz)) {
            if (isDetailed && !existing.isDetailed) {
                existing = candMode;
                existing.isDetailed = true;
            }
            return;
        }
    }
    if (parseState->candidateCount < kExtMaxCandModes) {
        ExtPhysModeEntry &dstSlot = parseState->candidates[parseState->candidateCount++];
        dstSlot = candMode;
        dstSlot.isDetailed = isDetailed;
    }
}

void StrixAMDFBExt::appendCtaVicCandidateLocked(ExtEdidParseState *parseState,
                                                uint32_t vicCode,
                                                bool isNative) const
{
    if (!parseState || vicCode == 0U) return;
    const uint32_t tableLen = (uint32_t)(sizeof(kCtaVicTable) / sizeof(kCtaVicTable[0]));
    for (uint32_t rowIdx = 0U; rowIdx < tableLen; rowIdx++) {
        if (kCtaVicTable[rowIdx].vic == vicCode) {
            const CtaVicTimingEntry &vicRow = kCtaVicTable[rowIdx];
            ExtPhysModeEntry vicMode;
            makeStandardPhysMode(&vicMode, vicRow.width, vicRow.height, vicRow.refreshMilliHz,
                                 vicRow.pixelClockHz, vicRow.hTotal, vicRow.vTotal,
                                 vicRow.hSyncOff, vicRow.hSyncWidth, vicRow.vSyncOff, vicRow.vSyncWidth,
                                 vicRow.hSyncPos, vicRow.vSyncPos, 0x00c0000bU);
            appendEdidCandidateLocked(parseState, vicMode, false, isNative);
            return;
        }
    }
}

void StrixAMDFBExt::parseEdidDtdDescriptorLocked(const uint8_t *descPtr,
                                                 ExtEdidParseState *parseState,
                                                 bool markPreferred) const
{
    if (!descPtr || !parseState) return;
    uint32_t pclk10k = (uint32_t)descPtr[0] | ((uint32_t)descPtr[1] << 8);
    if (pclk10k == 0U) {
        if (descPtr[2] == 0U && descPtr[3] == 0xfdU) {
            uint8_t rangeFlags = descPtr[4];
            uint32_t maxV = (uint32_t)descPtr[6] + ((rangeFlags & 0x02U) ? 255U : 0U);
            uint32_t maxH = (uint32_t)descPtr[8] + ((rangeFlags & 0x08U) ? 255U : 0U);
            if (maxV >= 24U && maxV <= 480U && maxV > parseState->maxVRateHz) {
                parseState->maxVRateHz = maxV;
            }
            if (maxH >= 15U && maxH <= 600U && maxH > parseState->maxHRateKhz) {
                parseState->maxHRateKhz = maxH;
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

    uint32_t dtdMilliHz = extSnapMilliHz((uint32_t)((pclkHz * 1000ULL + (framePix / 2ULL)) / framePix));
    uint32_t hPos = ((sigByte & 0x18U) == 0x18U && (sigByte & 0x02U) != 0U) ? 1U : 0U;
    uint32_t vPos = ((sigByte & 0x18U) == 0x18U && (sigByte & 0x04U) != 0U) ? 1U : 0U;

    ExtPhysModeEntry dtdMode;
    makeStandardPhysMode(&dtdMode, hAct, vAct, dtdMilliHz, pclkHz,
                         hTot, vTot, hOff ? hOff : 48U, hWid ? hWid : 32U,
                         vOff ? vOff : 4U, vWid ? vWid : 5U, hPos, vPos, 0x00c0000bU);
    appendEdidCandidateLocked(parseState, dtdMode, true, markPreferred);
}

void StrixAMDFBExt::parseEdidDisplayIdBlockLocked(const uint8_t *blockPtr,
                                                  ExtEdidParseState *parseState) const
{
    if (!blockPtr || !parseState || blockPtr[0] != 0x70U) return;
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
                bool isPref = (flagsByte & 0x80U) != 0U;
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
                uint32_t rateMilliHz = extSnapMilliHz((uint32_t)((pclkHz * 1000ULL + (framePix / 2ULL)) / framePix));

                ExtPhysModeEntry didMode;
                makeStandardPhysMode(&didMode, hAct, vAct, rateMilliHz, pclkHz,
                                     hTot, vTot, hOff, hWid, vOff, vWid, hPos, vPos, 0x00c0000bU);
                appendEdidCandidateLocked(parseState, didMode, true, isPref);
            }
        }
        curOff += 3U + subLen;
    }
}

void StrixAMDFBExt::parseEdidCapabilitiesLocked(ExtEdidParseState *parseState) const
{
    if (!parseState) return;
    bzero(parseState, sizeof(*parseState));
    parseState->maxWidth    = fPhysWidth;
    parseState->maxHeight   = fPhysHeight;
    parseState->maxVRateHz  = (fRefreshMilliHz + 500U) / 1000U;
    if (parseState->maxVRateHz < 60U) parseState->maxVRateHz = 60U;

    bool validHdr = (fEdidLen >= 128U &&
                     fEdid[0] == 0x00U && fEdid[1] == 0xffU && fEdid[2] == 0xffU && fEdid[3] == 0xffU &&
                     fEdid[4] == 0xffU && fEdid[5] == 0xffU && fEdid[6] == 0xffU && fEdid[7] == 0x00U &&
                     extEdidChecksumValid(&fEdid[0]));
    if (validHdr) {
        for (uint32_t descIdx = 0U; descIdx < 4U; descIdx++) {
            parseEdidDtdDescriptorLocked(&fEdid[54U + descIdx * 18U], parseState, descIdx == 0U);
        }
        uint32_t blockCount = fEdidLen / 128U;
        if (blockCount > 4U) blockCount = 4U;
        for (uint32_t blockIdx = 1U; blockIdx < blockCount; blockIdx++) {
            const uint8_t *blkPtr = &fEdid[blockIdx * 128U];
            if (!extEdidChecksumValid(blkPtr)) continue;
            if (blkPtr[0] == 0x02U) {
                uint32_t dtdStart = blkPtr[2];
                if (dtdStart >= 4U && dtdStart <= 127U) {
                    uint32_t blkPos = 4U;
                    while (blkPos < dtdStart) {
                        uint8_t hdrByte = blkPtr[blkPos];
                        uint32_t tagCode = (hdrByte >> 5) & 0x07U;
                        uint32_t dataLen = hdrByte & 0x1fU;
                        if (blkPos + 1U + dataLen > dtdStart) break;
                        const uint8_t *payPtr = &blkPtr[blkPos + 1U];
                        if (tagCode == 2U) {
                            for (uint32_t svdIdx = 0U; svdIdx < dataLen; svdIdx++) {
                                uint8_t rawSvd = payPtr[svdIdx];
                                bool isNativeSvd = (rawSvd >= 129U && rawSvd <= 192U);
                                uint32_t vicNum = isNativeSvd ? (uint32_t)(rawSvd & 0x7fU) : (uint32_t)rawSvd;
                                appendCtaVicCandidateLocked(parseState, vicNum, isNativeSvd);
                            }
                        } else if (tagCode == 3U && dataLen >= 3U) {
                            if (payPtr[0] == 0x03U && payPtr[1] == 0x0cU && payPtr[2] == 0x00U && dataLen >= 7U) {
                                uint32_t tmds14 = (uint32_t)payPtr[6] * 5U;
                                if (tmds14 > parseState->maxTmdsMhz) parseState->maxTmdsMhz = tmds14;
                            } else if (payPtr[0] == 0xd8U && payPtr[1] == 0x5dU && payPtr[2] == 0xc4U && dataLen >= 5U) {
                                uint32_t tmds20 = (uint32_t)payPtr[4] * 5U;
                                if (tmds20 > parseState->maxTmdsMhz) parseState->maxTmdsMhz = tmds20;
                            }
                        }
                        blkPos += 1U + dataLen;
                    }
                    for (uint32_t ceaOff = dtdStart; ceaOff + 18U <= 127U; ceaOff += 18U) {
                        if (blkPtr[ceaOff] == 0U && blkPtr[ceaOff + 1U] == 0U) break;
                        parseEdidDtdDescriptorLocked(&blkPtr[ceaOff], parseState, false);
                    }
                }
            } else if (blkPtr[0] == 0x70U) {
                parseEdidDisplayIdBlockLocked(blkPtr, parseState);
            }
        }
    }

    if (parseState->maxTmdsMhz == 0U) {
        parseState->maxTmdsMhz = 600U;
    }
    if (parseState->maxTmdsMhz > 600U) {
        parseState->maxTmdsMhz = 600U;
    }
    if (parseState->maxHRateKhz == 0U) {
        parseState->maxHRateKhz = (parseState->maxVRateHz >= 235U) ? 320U : 255U;
    }
}

void StrixAMDFBExt::rebuildPhysModesLocked(void)
{
    bzero(fPhysModes, sizeof(fPhysModes));
    fPhysModeCount = 0U;

    if (!fOnline) {
        makeStandardPhysMode(&fPhysModes[0], 1920U, 1080U, 60000U, 148500000ULL,
                             2200U, 1125U, 88U, 44U, 4U, 5U, 1U, 1U, 0x02c0000fU);
        fPhysModes[0].modeID = kExtNativeMode;
        fPhysModeCount = 1U;
        return;
    }

    ExtEdidParseState parseState;
    parseEdidCapabilitiesLocked(&parseState);
    fEdidMaxVRate    = parseState.maxVRateHz;
    fEdidMaxHRateKhz = parseState.maxHRateKhz;
    fEdidMaxTmdsMhz  = parseState.maxTmdsMhz;

    uint64_t tmdsLimitHz = (uint64_t)parseState.maxTmdsMhz * 1000000ULL + 3000000ULL;
    if (tmdsLimitHz > 603000000ULL) {
        tmdsLimitHz = 603000000ULL;
    }

    uint64_t activePixClk = ((uint64_t)fHTotal * (uint64_t)fVTotal * (uint64_t)fRefreshMilliHz) / 1000ULL;
    ExtPhysModeEntry activeMode;
    makeStandardPhysMode(&activeMode, fPhysWidth, fPhysHeight, fRefreshMilliHz, activePixClk,
                         fHTotal, fVTotal, fHSyncOff, fHSyncWidth, fVSyncOff, fVSyncWidth,
                         fHSyncPos, fVSyncPos, 0x00c0000bU);
    appendEdidCandidateLocked(&parseState, activeMode, false, false);

    ExtPhysModeEntry filteredList[kExtMaxCandModes];
    uint32_t filteredCount = 0U;
    for (uint32_t candIdx = 0U; candIdx < parseState.candidateCount; candIdx++) {
        const ExtPhysModeEntry &candRef = parseState.candidates[candIdx];
        bool isActiveHw = samePhysTiming(candRef.width, candRef.height, candRef.refreshMilliHz,
                                         fPhysWidth, fPhysHeight, fRefreshMilliHz);
        uint64_t frameBytes = (uint64_t)candRef.width * (uint64_t)candRef.height * 4ULL;
        if (!isActiveHw) {
            if (candRef.pixelClockHz > tmdsLimitHz) continue;
            if (frameBytes > kPhxExtApertureBytes) continue;
        }
        filteredList[filteredCount++] = candRef;
    }

    for (uint32_t outerIdx = 0U; outerIdx < filteredCount; outerIdx++) {
        for (uint32_t innerIdx = outerIdx + 1U; innerIdx < filteredCount; innerIdx++) {
            uint64_t areaOuter = (uint64_t)filteredList[outerIdx].width * (uint64_t)filteredList[outerIdx].height;
            uint64_t areaInner = (uint64_t)filteredList[innerIdx].width * (uint64_t)filteredList[innerIdx].height;
            bool shouldSwap = (areaInner > areaOuter) ||
                              (areaInner == areaOuter &&
                               filteredList[innerIdx].refreshMilliHz > filteredList[outerIdx].refreshMilliHz);
            if (shouldSwap) {
                ExtPhysModeEntry tmpEntry = filteredList[outerIdx];
                filteredList[outerIdx] = filteredList[innerIdx];
                filteredList[innerIdx] = tmpEntry;
            }
        }
    }

    uint32_t copyCount = (filteredCount > kExtMaxPhysModes) ? kExtMaxPhysModes : filteredCount;
    for (uint32_t modeIdx = 0U; modeIdx < copyCount; modeIdx++) {
        fPhysModes[modeIdx] = filteredList[modeIdx];
        fPhysModes[modeIdx].modeID = (IODisplayModeID)(modeIdx + 1U);
        fPhysModes[modeIdx].flags = 0x00c0000bU;
    }
    fPhysModeCount = copyCount;

    if (fPhysModeCount > 0U && !findPhysModeByGeomLocked(fPhysWidth, fPhysHeight, fRefreshMilliHz)) {
        uint32_t replaceIdx = (fPhysModeCount < kExtMaxPhysModes) ? fPhysModeCount++ : (kExtMaxPhysModes - 1U);
        fPhysModes[replaceIdx] = activeMode;
        fPhysModes[replaceIdx].modeID = (IODisplayModeID)(replaceIdx + 1U);
        fPhysModes[replaceIdx].flags = 0x00c0000bU;
    }

    uint32_t defaultIdx = 0U;
    bool defaultChosen = false;
    if (parseState.hasPreferred) {
        for (uint32_t modeIdx = 0U; modeIdx < fPhysModeCount; modeIdx++) {
            if (samePhysTiming(fPhysModes[modeIdx].width, fPhysModes[modeIdx].height,
                               fPhysModes[modeIdx].refreshMilliHz,
                               parseState.prefWidth, parseState.prefHeight, parseState.prefRefreshMilliHz)) {
                defaultIdx = modeIdx;
                defaultChosen = true;
                break;
            }
        }
    }
    if (!defaultChosen) {
        for (uint32_t modeIdx = 0U; modeIdx < fPhysModeCount; modeIdx++) {
            if (samePhysTiming(fPhysModes[modeIdx].width, fPhysModes[modeIdx].height,
                               fPhysModes[modeIdx].refreshMilliHz,
                               fPhysWidth, fPhysHeight, fRefreshMilliHz)) {
                defaultIdx = modeIdx;
                defaultChosen = true;
                break;
            }
        }
    }
    if (fPhysModeCount > 0U) {
        fPhysModes[defaultIdx].flags = 0x02c0000fU;
    }
    uint32_t highestHz = 60U;
    for (uint32_t modeIdx = 0U; modeIdx < fPhysModeCount; modeIdx++) {
        uint32_t entryHz = (fPhysModes[modeIdx].refreshMilliHz + 500U) / 1000U;
        if (entryHz > highestHz) highestHz = entryHz;
    }
    if (highestHz > fEdidMaxVRate) fEdidMaxVRate = highestHz;
}

void StrixAMDFBExt::parseEdidPhysicalMmLocked(void)
{
    uint32_t parsedW = 600U;
    uint32_t parsedH = 340U;
    if (fEdidLen >= 128U) {
        uint32_t dtdClk = (uint32_t)fEdid[54] | ((uint32_t)fEdid[55] << 8);
        if (dtdClk != 0U) {
            uint32_t dtdW = (uint32_t)fEdid[66] | (((uint32_t)fEdid[68] & 0xf0U) << 4);
            uint32_t dtdH = (uint32_t)fEdid[67] | (((uint32_t)fEdid[68] & 0x0fU) << 8);
            if (dtdW >= 100U && dtdW <= 2500U && dtdH >= 60U && dtdH <= 1600U) {
                parsedW = dtdW;
                parsedH = dtdH;
            }
        }
        if (parsedW == 600U && parsedH == 340U && fEdid[21] > 0U && fEdid[22] > 0U) {
            parsedW = (uint32_t)fEdid[21] * 10U;
            parsedH = (uint32_t)fEdid[22] * 10U;
        }
    }
    fImageWidthMm  = parsedW;
    fImageHeightMm = parsedH;
}

IOService *StrixAMDFBExt::ensureBringupService(void)
{
    if (fBringupService) return fBringupService;
    if (!fPci || fBringupProbeTries >= 8U) return nullptr;
    fBringupProbeTries++;
    if (OSIterator *clientIter = fPci->getClientIterator()) {
        while (OSObject *itemObj = clientIter->getNextObject()) {
            IOService *svcObj = OSDynamicCast(IOService, itemObj);
            if (!svcObj) continue;
            OSNumber *buildNum = OSDynamicCast(OSNumber, svcObj->getProperty("phx-build"));
            if (buildNum && buildNum->unsigned32BitValue() >= 36U) {
                fBringupService = svcObj;
                fBringupService->retain();
                break;
            }
        }
        clientIter->release();
    }
    if (!fBringupService) {
        if (OSIterator *childIter = fPci->getChildIterator(gIOServicePlane)) {
            while (OSObject *itemObj = childIter->getNextObject()) {
                IOService *svcObj = OSDynamicCast(IOService, itemObj);
                if (!svcObj) continue;
                OSNumber *buildNum = OSDynamicCast(OSNumber, svcObj->getProperty("phx-build"));
                if (buildNum && buildNum->unsigned32BitValue() >= 36U) {
                    fBringupService = svcObj;
                    fBringupService->retain();
                    break;
                }
            }
            childIter->release();
        }
    }
    return fBringupService;
}

bool StrixAMDFBExt::start(IOService *provider)
{
    IOPCIDevice *pciDev = OSDynamicCast(IOPCIDevice, provider);
    if (!pciDev) return false;
    fPci = pciDev;

    fStateLock = IOLockAlloc();
    if (!fStateLock) return false;

    IODeviceMemory *bar0Mem = pciDev->getDeviceMemoryWithIndex(0);
    if (!bar0Mem || bar0Mem->getLength() < (kPhxExtStaticBarOff + kPhxExtApertureBytes)) {
        cleanupResources();
        return false;
    }
    fBar0Phys = bar0Mem->getPhysicalAddress();
    IODeviceMemory *extAperMem = IODeviceMemory::withRange(fBar0Phys + kPhxExtStaticBarOff, kPhxExtApertureBytes);
    if (!extAperMem) {
        cleanupResources();
        return false;
    }
    fBarMap = extAperMem->map(kIOMapWriteCombineCache);
    extAperMem->release();
    if (!fBarMap) {
        cleanupResources();
        return false;
    }

    fMmioMap = pciDev->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress5, 0);
    if (fMmioMap) {
        fMmio      = (volatile uint32_t *)fMmioMap->getVirtualAddress();
        fMmioBytes = fMmioMap->getLength();
    }

    IOLockLock(fStateLock);
    applyOfflineDefaultsLocked();
    IOLockUnlock(fStateLock);

    ensureBringupService();
    syncHdmiState(false, false, false);

    setName("StrixAMDFBExt");
    setProperty("IOFBDependentID", kPhxDependentGroupId, 64);
    setProperty("IOFBDependentIndex", 1ULL, 32);

    if (!IOFramebuffer::start(provider)) {
        cleanupResources();
        return false;
    }

    publishRegistryState();

    static IOPMPowerState extPowerStates[2] = {
        { 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
        { 1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },
    };
    registerPowerDriver(this, extPowerStates, 2);

    fStopping = false;
    fVblThreadExited = 0;
    if (kernel_thread_start(&StrixAMDFBExt::vblThreadEntry, this, &fVblThread) == KERN_SUCCESS && fVblThread) {
        thread_set_thread_name(fVblThread, "StrixExt-VBL");
    } else {
        fVblThread = nullptr;
    }

    gActiveStrixExtFB = this;
    gExtOnlineSysctl = fOnline ? 1 : 0;
    if (!gExtSysctlRegistered) {
        sysctl_register_oid(&sysctl__debug_strix_ext_refresh);
        sysctl_register_oid(&sysctl__debug_strix_ext_online);
        sysctl_register_oid(&sysctl__debug_strix_ext_vbl_n);
        sysctl_register_oid(&sysctl__debug_strix_ext_status);
        gExtSysctlRegistered = true;
    }

    IOLog("StrixFBExt: 1.9.0 active (online=%d, %ux%u@%umHz, physModes=%u, edid=%uB, barOff=0x%x)\n",
          fOnline ? 1 : 0, fPhysWidth, fPhysHeight, fRefreshMilliHz, fPhysModeCount, fEdidLen, fFbBarOff);
    return true;
}

void StrixAMDFBExt::cleanupResources(void)
{
    fStopping = true;
    if (gActiveStrixExtFB == this) {
        gActiveStrixExtFB = nullptr;
        gExtOnlineSysctl = 0;
    }
    if (gExtSysctlRegistered) {
        sysctl_unregister_oid(&sysctl__debug_strix_ext_refresh);
        sysctl_unregister_oid(&sysctl__debug_strix_ext_online);
        sysctl_unregister_oid(&sysctl__debug_strix_ext_vbl_n);
        sysctl_unregister_oid(&sysctl__debug_strix_ext_status);
        gExtSysctlRegistered = false;
    }
    if (fVblThread) {
        thread_wakeup(&fVblWakeEvt);
        for (uint32_t waitIdx = 0; waitIdx < 400U && !__atomic_load_n(&fVblThreadExited, __ATOMIC_ACQUIRE); waitIdx++) {
            IOSleep(5);
        }
        thread_deallocate(fVblThread);
        fVblThread = nullptr;
    }
    __atomic_store_n(&gPhxFrameAbsHead[1], 0ULL, __ATOMIC_RELEASE);
    if (fBringupService) {
        if (const OSSymbol *relSym = OSSymbol::withCStringNoCopy("phxScanoutReleasePipe")) {
            fBringupService->callPlatformFunction(relSym, false, (void *)(uintptr_t)1U, nullptr, nullptr, nullptr);
            relSym->release();
        }
        OSSafeReleaseNULL(fBringupService);
    }
    OSSafeReleaseNULL(fBarMap);
    OSSafeReleaseNULL(fMmioMap);
    fMmio = nullptr;
    fMmioBytes = 0;
    if (fStateLock) {
        IOLockFree(fStateLock);
        fStateLock = nullptr;
    }
    fPrimary = nullptr;
    fPci = nullptr;
}

void StrixAMDFBExt::stop(IOService *provider)
{
    cleanupResources();
    IOFramebuffer::stop(provider);
}

void StrixAMDFBExt::free(void)
{
    cleanupResources();
    IOFramebuffer::free();
}

void StrixAMDFBExt::publishTimingRange(uint32_t physW, uint32_t physH, uint32_t refreshMhz,
                                       uint32_t edidMaxV, uint32_t edidMaxHKhz)
{
    IODisplayTimingRangeV2 rangeInfo;
    bzero(&rangeInfo, sizeof(rangeInfo));
    uint32_t maxHz = (refreshMhz + 500U) / 1000U;
    if (edidMaxV > maxHz) maxHz = edidMaxV;
    if (maxHz < 240U) maxHz = 240U;
    uint32_t maxLineHz = 300000U;
    if (edidMaxHKhz * 1000U > maxLineHz) maxLineHz = edidMaxHKhz * 1000U;
    rangeInfo.version                        = kIOTimingRangeV2;
    rangeInfo.minPixelClock                  = 25000000ULL;
    rangeInfo.maxPixelClock                  = 650000000ULL;
    rangeInfo.maxPixelError                  = 0;
    rangeInfo.supportedSyncFlags             = kIORangeSupportsSeparateSyncs;
    rangeInfo.minFrameRate                   = 24;
    rangeInfo.maxFrameRate                   = maxHz;
    rangeInfo.minLineRate                    = 15000;
    rangeInfo.maxLineRate                    = maxLineHz;
    rangeInfo.maxHorizontalTotal             = 8192;
    rangeInfo.maxVerticalTotal               = 8192;
    rangeInfo.charSizeHorizontalActive       = 1;
    rangeInfo.charSizeHorizontalBlanking     = 1;
    rangeInfo.charSizeHorizontalSyncOffset   = 1;
    rangeInfo.charSizeHorizontalSyncPulse    = 1;
    rangeInfo.charSizeVerticalActive         = 1;
    rangeInfo.charSizeVerticalBlanking       = 1;
    rangeInfo.charSizeVerticalSyncOffset     = 1;
    rangeInfo.charSizeVerticalSyncPulse      = 1;
    rangeInfo.charSizeHorizontalBorderLeft   = 1;
    rangeInfo.charSizeHorizontalBorderRight  = 1;
    rangeInfo.charSizeVerticalBorderTop      = 1;
    rangeInfo.charSizeVerticalBorderBottom   = 1;
    rangeInfo.charSizeHorizontalTotal        = 1;
    rangeInfo.charSizeVerticalTotal          = 1;
    rangeInfo.minHorizontalActiveClocks      = 640;
    rangeInfo.maxHorizontalActiveClocks      = (physW > kExtMaxScaledWidth) ? physW : kExtMaxScaledWidth;
    rangeInfo.minHorizontalBlankingClocks    = 1;
    rangeInfo.maxHorizontalBlankingClocks    = 4096;
    rangeInfo.minHorizontalSyncOffsetClocks  = 1;
    rangeInfo.maxHorizontalSyncOffsetClocks  = 4096;
    rangeInfo.minHorizontalPulseWidthClocks  = 1;
    rangeInfo.maxHorizontalPulseWidthClocks  = 4096;
    rangeInfo.minVerticalActiveClocks        = 480;
    rangeInfo.maxVerticalActiveClocks        = (physH > kExtMaxScaledHeight) ? physH : kExtMaxScaledHeight;
    rangeInfo.minVerticalBlankingClocks      = 1;
    rangeInfo.maxVerticalBlankingClocks      = 8192;
    rangeInfo.minVerticalSyncOffsetClocks    = 1;
    rangeInfo.maxVerticalSyncOffsetClocks    = 8192;
    rangeInfo.minVerticalPulseWidthClocks    = 1;
    rangeInfo.maxVerticalPulseWidthClocks    = 8192;
    rangeInfo.maxNumLinks                    = 1;
    rangeInfo.supportedPixelEncoding         = kIORangePixelEncodingRGB444;
    rangeInfo.supportedBitsPerColorComponent = kIORangeBitsPerColorComponent8;
    rangeInfo.supportedColorimetryModes      = kIORangeColorimetryNativeRGB |
                                               kIORangeColorimetrysRGB |
                                               kIORangeColorimetryDCIP3;
    rangeInfo.supportedDynamicRangeModes     = kIORangeDynamicRangeSDR;
    if (OSData *rangeData = OSData::withBytes(&rangeInfo, sizeof(rangeInfo))) {
        setProperty(kIOFBTimingRangeKey, rangeData);
        rangeData->release();
    }
}

void StrixAMDFBExt::publishScalerInfo(void)
{
    IODisplayScalerInformation scalerInfo;
    bzero(&scalerInfo, sizeof(scalerInfo));
    scalerInfo.version             = 0;
    scalerInfo.scalerFeatures      = kIOScaleCanUpSamplePixels | kIOScaleCanDownSamplePixels;
    scalerInfo.maxHorizontalPixels = kExtMaxScaledWidth;
    scalerInfo.maxVerticalPixels   = kExtMaxScaledHeight;
    if (OSData *scalerData = OSData::withBytes(&scalerInfo, sizeof(scalerInfo))) {
        setProperty(kIOFBScalerInfoKey, scalerData);
        scalerData->release();
    }
}

void StrixAMDFBExt::publishPhxFbProperties(void)
{
    bool onlineSnap = false;
    uint64_t genSnap = 0;
    uint32_t physW = 1920U;
    uint32_t physH = 1080U;
    uint32_t refreshMhz = 60000U;
    uint32_t hTot = 2200U;
    uint32_t vTot = 1125U;
    uint32_t hSyncOff = 88U;
    uint32_t hSyncW = 44U;
    uint32_t vSyncOff = 4U;
    uint32_t vSyncW = 5U;
    uint32_t hSyncPos = 1U;
    uint32_t vSyncPos = 1U;

    if (fStateLock) IOLockLock(fStateLock);
    onlineSnap  = fOnline;
    genSnap     = fHdmiGeneration;
    physW       = fPhysWidth;
    physH       = fPhysHeight;
    refreshMhz  = fRefreshMilliHz;
    hTot        = fHTotal;
    vTot        = fVTotal;
    hSyncOff    = fHSyncOff;
    hSyncW      = fHSyncWidth;
    vSyncOff    = fVSyncOff;
    vSyncW      = fVSyncWidth;
    hSyncPos    = fHSyncPos;
    vSyncPos    = fVSyncPos;
    if (fStateLock) IOLockUnlock(fStateLock);

    gExtOnlineSysctl = onlineSnap ? 1 : 0;
    setProperty("StrixExtOnline", onlineSnap ? kOSBooleanTrue : kOSBooleanFalse);
    setProperty("StrixExtGeneration", genSnap, 64);
    setProperty("PhxFBOnline", onlineSnap ? 1ULL : 0ULL, 32);
    setProperty("PhxFBWidth", physW, 32);
    setProperty("PhxFBHeight", physH, 32);
    setProperty("PhxFBRefreshMilliHz", refreshMhz, 32);
    setProperty("PhxFBHTotal", hTot, 32);
    setProperty("PhxFBVTotal", vTot, 32);
    setProperty("PhxFBHSyncOff", hSyncOff, 32);
    setProperty("PhxFBHSyncWidth", hSyncW, 32);
    setProperty("PhxFBVSyncOff", vSyncOff, 32);
    setProperty("PhxFBVSyncWidth", vSyncW, 32);
    setProperty("PhxFBHSyncPos", hSyncPos, 32);
    setProperty("PhxFBVSyncPos", vSyncPos, 32);
}

void StrixAMDFBExt::publishRegistryState(void)
{
    bool onlineSnap = false;
    uint32_t physW = 1920U;
    uint32_t physH = 1080U;
    uint32_t refreshMhz = 60000U;
    uint32_t edidMaxVSnap = 60U;
    uint32_t edidMaxHSnap = 255U;
    uint32_t edidLenSnap = 0;
    uint8_t edidBuf[kExtMaxEdidBytes];

    publishPhxFbProperties();

    if (fStateLock) IOLockLock(fStateLock);
    onlineSnap   = fOnline;
    physW        = fPhysWidth;
    physH        = fPhysHeight;
    refreshMhz   = fRefreshMilliHz;
    edidMaxVSnap = fEdidMaxVRate;
    edidMaxHSnap = fEdidMaxHRateKhz;
    edidLenSnap = fEdidLen;
    if (edidLenSnap > 0U && edidLenSnap <= sizeof(edidBuf)) {
        bcopy(fEdid, edidBuf, edidLenSnap);
    }
    if (fStateLock) IOLockUnlock(fStateLock);

    if (onlineSnap && edidLenSnap >= 128U) {
        if (OSData *edidData = OSData::withBytes(edidBuf, edidLenSnap)) {
            setProperty(kIODisplayEDIDKey, edidData);
            edidData->release();
        }
    } else {
        removeProperty(kIODisplayEDIDKey);
    }

    publishTimingRange(physW, physH, refreshMhz, edidMaxVSnap, edidMaxHSnap);
    if (fEnableScaledModes) {
        publishScalerInfo();
    }
}

bool StrixAMDFBExt::syncHdmiState(bool notifyChange, bool forceNotify, bool silentSwitchComplete)
{
    IOService *bringupSvc = ensureBringupService();
    if (silentSwitchComplete && bringupSvc) {
        PhxHdmiModeReq reqSnap;
        bzero(&reqSnap, sizeof(reqSnap));
        if (const OSSymbol *qSym = OSSymbol::withCStringNoCopy("phxHdmiGetModeReq")) {
            IOReturn reqRet = bringupSvc->callPlatformFunction(qSym, false, &reqSnap, nullptr, nullptr, nullptr);
            qSym->release();
            if (reqRet == kIOReturnSuccess && (reqSnap.flags & kPhxHdmiReqFlagSwitching) != 0U) {
                return false;
            }
        }
    }

    PhxHdmiState hdmiSnap;
    bzero(&hdmiSnap, sizeof(hdmiSnap));
    IOReturn queryRet = kIOReturnUnsupported;

    if (bringupSvc) {
        if (const OSSymbol *getV2Sym = OSSymbol::withCStringNoCopy("phxHdmiGetStateV2")) {
            queryRet = bringupSvc->callPlatformFunction(getV2Sym, false, &hdmiSnap, nullptr, nullptr, nullptr);
            getV2Sym->release();
        }
        if (queryRet != kIOReturnSuccess) {
            bzero(&hdmiSnap, sizeof(hdmiSnap));
            if (const OSSymbol *getV1Sym = OSSymbol::withCStringNoCopy("phxHdmiGetState")) {
                queryRet = bringupSvc->callPlatformFunction(getV1Sym, false, &hdmiSnap, nullptr, nullptr, nullptr);
                getV1Sym->release();
            }
        }
    }

    bool newOnline = (queryRet == kIOReturnSuccess &&
                      (hdmiSnap.version == kPhxHdmiStateVerV1 || hdmiSnap.version == kPhxHdmiStateVerV2) &&
                      (hdmiSnap.flags & kPhxHdmiFlagOnline) != 0U &&
                      hdmiSnap.width >= 640U &&
                      hdmiSnap.height >= 480U &&
                      hdmiSnap.width <= kExtMaxScaledWidth &&
                      hdmiSnap.height <= kExtMaxScaledHeight);

    bool stateChanged = false;
    bool wentOffline = false;

    IOLockLock(fStateLock);
    bool prevOnline = fOnline;
    uint64_t prevGen = fHdmiGeneration;
    uint32_t prevW = fPhysWidth;
    uint32_t prevH = fPhysHeight;
    uint32_t prevRefresh = fRefreshMilliHz;
    uint32_t prevEdidLen = fEdidLen;

    if (!newOnline) {
        if (prevOnline || hdmiSnap.generation != prevGen) {
            stateChanged = prevOnline;
            wentOffline = prevOnline;
            fHdmiGeneration = hdmiSnap.generation;
        }
        applyOfflineDefaultsLocked();
    } else {
        uint32_t validRefresh = hdmiSnap.refresh_mhz;
        if (validRefresh < 24000U || validRefresh > 360000U) {
            validRefresh = 60000U;
        }
        uint32_t validHTot = (hdmiSnap.h_total > hdmiSnap.width) ? hdmiSnap.h_total : (hdmiSnap.width + 160U);
        uint32_t validVTot = (hdmiSnap.v_total > hdmiSnap.height) ? hdmiSnap.v_total : (hdmiSnap.height + 45U);
        uint32_t validHSyncOff = hdmiSnap.h_sync_off ? hdmiSnap.h_sync_off : 48U;
        uint32_t validHSyncW = hdmiSnap.h_sync_width ? hdmiSnap.h_sync_width : 32U;
        uint32_t validVSyncOff = hdmiSnap.v_sync_off ? hdmiSnap.v_sync_off : 4U;
        uint32_t validVSyncW = hdmiSnap.v_sync_width ? hdmiSnap.v_sync_width : 5U;
        uint32_t validPitchPx = (hdmiSnap.pitch_px >= hdmiSnap.width) ? hdmiSnap.pitch_px : hdmiSnap.width;
        uint64_t validPitchBytes = (uint64_t)validPitchPx * 4ULL;
        if (validPitchBytes * (uint64_t)hdmiSnap.height > kPhxExtApertureBytes) {
            validPitchBytes = (uint64_t)hdmiSnap.width * 4ULL;
        }
        uint32_t validBarOff = (hdmiSnap.fb_bar_off == kPhxExtStaticBarOff) ? hdmiSnap.fb_bar_off : kPhxExtStaticBarOff;
        uint32_t validEdidLen = 0;
        uint32_t maxAllowedEdid = (hdmiSnap.version == kPhxHdmiStateVerV1) ? 256U : kExtMaxEdidBytes;
        if (hdmiSnap.edid_len >= 128U && hdmiSnap.edid_len <= maxAllowedEdid && (hdmiSnap.edid_len % 128U) == 0U) {
            validEdidLen = hdmiSnap.edid_len;
        }

        bool edidChanged = (validEdidLen != prevEdidLen);
        if (!edidChanged && validEdidLen > 0U) {
            for (uint32_t byteIdx = 0U; byteIdx < validEdidLen; byteIdx++) {
                if (fEdid[byteIdx] != hdmiSnap.edid[byteIdx]) {
                    edidChanged = true;
                    break;
                }
            }
        }
        bool geomChanged = (!prevOnline || prevW != hdmiSnap.width || prevH != hdmiSnap.height || prevRefresh != validRefresh);
        stateChanged = (geomChanged || edidChanged || prevGen != hdmiSnap.generation);

        fOnline         = true;
        fHdmiGeneration = hdmiSnap.generation;
        fHwPhysWidth    = hdmiSnap.width;
        fHwPhysHeight   = hdmiSnap.height;
        fHwRefreshMilliHz = validRefresh;
        fPhysWidth      = hdmiSnap.width;
        fPhysHeight     = hdmiSnap.height;
        fRefreshMilliHz = validRefresh;
        fHTotal         = validHTot;
        fVTotal         = validVTot;
        fHSyncOff       = validHSyncOff;
        fHSyncWidth     = validHSyncW;
        fVSyncOff       = validVSyncOff;
        fVSyncWidth     = validVSyncW;
        fHSyncPos       = (hdmiSnap.flags & kPhxHdmiFlagHsyncPos) ? 1U : 0U;
        fVSyncPos       = (hdmiSnap.flags & kPhxHdmiFlagVsyncPos) ? 1U : 0U;
        fPhysPitchBytes = (uint32_t)validPitchBytes;
        fFbBarOff       = validBarOff;

        if (!silentSwitchComplete) {
            fEdidLen = validEdidLen;
            bzero(fEdid, sizeof(fEdid));
            if (validEdidLen > 0U) {
                bcopy(hdmiSnap.edid, fEdid, validEdidLen);
            }
            parseEdidPhysicalMmLocked();
            rebuildPhysModesLocked();

            if (!prevOnline || edidChanged || !isAnyValidModeLocked(fCurrentMode)) {
                fScaledModeCount     = 0;
                fHasActiveScaledCopy = false;
                const ExtPhysModeEntry *matchedPhys = findPhysModeByGeomLocked(fPhysWidth, fPhysHeight, fRefreshMilliHz);
                fCurrentMode         = matchedPhys ? matchedPhys->modeID : kExtNativeMode;
                fCurrentDepth        = 0;
            } else if (geomChanged) {
                const ExtPhysModeEntry *matchedPhys = findPhysModeByGeomLocked(fPhysWidth, fPhysHeight, fRefreshMilliHz);
                if (matchedPhys) {
                    fCurrentMode         = matchedPhys->modeID;
                    fHasActiveScaledCopy = false;
                }
            }
            fVblTrimNs = 0;
        } else {
            if (!samePhysTiming(hdmiSnap.width, hdmiSnap.height, validRefresh, prevW, prevH, prevRefresh)) {
                const ExtPhysModeEntry *matchedPhys = findPhysModeByGeomLocked(fPhysWidth, fPhysHeight, fRefreshMilliHz);
                if (matchedPhys) {
                    fCurrentMode         = matchedPhys->modeID;
                    fHasActiveScaledCopy = false;
                }
            }
            fVblTrimNs = 0;
        }

        uint64_t newFrameNs = 1000000000000ULL / (uint64_t)validRefresh;
        uint64_t frameAbs = 0;
        nanoseconds_to_absolutetime(newFrameNs, &frameAbs);
        __atomic_store_n(&fFrameNsAtomic, newFrameNs, __ATOMIC_RELEASE);
        __atomic_store_n(&gPhxFrameAbsHead[1], frameAbs, __ATOMIC_RELEASE);
        __atomic_store_n(&fOnlineAtomic, 1U, __ATOMIC_RELEASE);
        __atomic_store_n(&fVblResetAtomic, 1U, __ATOMIC_RELEASE);
        __atomic_store_n(&fModeSwitchingAtomic, 0U, __ATOMIC_RELEASE);
    }
    IOLockUnlock(fStateLock);

    if (wentOffline && bringupSvc) {
        if (const OSSymbol *relSym = OSSymbol::withCStringNoCopy("phxScanoutReleasePipe")) {
            bringupSvc->callPlatformFunction(relSym, false, (void *)(uintptr_t)1U, nullptr, nullptr, nullptr);
            relSym->release();
        }
    }

    if (notifyChange) {
        if (silentSwitchComplete) {
            publishPhxFbProperties();
        } else {
            publishRegistryState();
        }
    }
    thread_wakeup(&fVblWakeEvt);

    if (silentSwitchComplete) {
        IOLog("StrixFBExt: silent mode switch complete (online=%d, gen=%llu, %ux%u@%umHz, pitch=%u, curMode=0x%x)\n",
              fOnline ? 1 : 0, (unsigned long long)fHdmiGeneration,
              fPhysWidth, fPhysHeight, fRefreshMilliHz, fPhysPitchBytes, (unsigned)fCurrentMode);
        return stateChanged;
    }

    if (notifyChange && (stateChanged || forceNotify)) {
        IOFBInterruptProc connProc = __atomic_load_n(&fConnectSlot.handler, __ATOMIC_ACQUIRE);
        if (connProc) {
            connProc(fConnectSlot.target, fConnectSlot.ref);
        }
        IOLog("StrixFBExt: HDMI state sync (online=%d, gen=%llu, %ux%u@%umHz, physModes=%u, edid=%uB, notified=%d)\n",
              fOnline ? 1 : 0, (unsigned long long)fHdmiGeneration,
              fPhysWidth, fPhysHeight, fRefreshMilliHz, fPhysModeCount, fEdidLen, connProc ? 1 : 0);
    }
    return stateChanged;
}

void StrixAMDFBExt::refreshFromBringup(bool forceConnectNotify)
{
    syncHdmiState(true, forceConnectNotify, false);
}

void StrixAMDFBExt::completeModeSwitchFromBringup(void)
{
    syncHdmiState(true, false, true);
}

void StrixAMDFBExt::formatStatus(char *outBuf, size_t outLen)
{
    if (!outBuf || outLen == 0) return;
    if (fStateLock) IOLockLock(fStateLock);
    uint32_t switchingNow = __atomic_load_n(&fModeSwitchingAtomic, __ATOMIC_ACQUIRE);
    snprintf(outBuf, outLen,
             "online=%d gen=%llu phys=%ux%u@%umHz pitch=%u edid=%uB physModes=%u scaled=%u switching=%u reqSeq=%u curMode=0x%x vbl=%lld phaseUs=%lld",
             fOnline ? 1 : 0, (unsigned long long)fHdmiGeneration,
             fPhysWidth, fPhysHeight, fRefreshMilliHz, fPhysPitchBytes,
             fEdidLen, fPhysModeCount, fScaledModeCount, switchingNow, fLastReqSeq,
             (unsigned)fCurrentMode, (long long)fVblTicks, (long long)fVblPhaseUs);
    if (fStateLock) IOLockUnlock(fStateLock);
}

const StrixAMDFBExt::ExtPhysModeEntry *StrixAMDFBExt::findPhysModeLocked(IODisplayModeID modeID) const
{
    for (uint32_t modeIdx = 0U; modeIdx < fPhysModeCount; modeIdx++) {
        if (fPhysModes[modeIdx].modeID == modeID) return &fPhysModes[modeIdx];
    }
    return nullptr;
}

const StrixAMDFBExt::ExtPhysModeEntry *StrixAMDFBExt::findPhysModeByGeomLocked(uint32_t widthVal,
                                                                               uint32_t heightVal,
                                                                               uint32_t refreshMilliHzVal) const
{
    for (uint32_t modeIdx = 0U; modeIdx < fPhysModeCount; modeIdx++) {
        if (samePhysTiming(fPhysModes[modeIdx].width, fPhysModes[modeIdx].height,
                           fPhysModes[modeIdx].refreshMilliHz,
                           widthVal, heightVal, refreshMilliHzVal)) {
            return &fPhysModes[modeIdx];
        }
    }
    return nullptr;
}

bool StrixAMDFBExt::hasHigherThan1080pPhysModeLocked(void) const
{
    for (uint32_t modeIdx = 0U; modeIdx < fPhysModeCount; modeIdx++) {
        if (fPhysModes[modeIdx].width > 1920U || fPhysModes[modeIdx].height > 1080U) {
            return true;
        }
    }
    return false;
}

const StrixAMDFBExt::ExtScaledModeEntry *StrixAMDFBExt::findScaledModeLocked(IODisplayModeID modeID) const
{
    for (uint32_t modeIdx = 0; modeIdx < fScaledModeCount; modeIdx++) {
        if (fScaledModes[modeIdx].modeID == modeID) return &fScaledModes[modeIdx];
    }
    if (fHasActiveScaledCopy && fActiveScaledCopy.modeID == modeID) {
        return &fActiveScaledCopy;
    }
    return nullptr;
}

bool StrixAMDFBExt::isAnyValidModeLocked(IODisplayModeID modeID) const
{
    return (findPhysModeLocked(modeID) != nullptr) || (findScaledModeLocked(modeID) != nullptr);
}

bool StrixAMDFBExt::validateScaledTimingLocked(const IODetailedTimingInformationV2 *timingV2,
                                               uint32_t *scaledWOut,
                                               uint32_t *scaledHOut,
                                               uint32_t *refreshMilliHzOut,
                                               IODisplayModeID *physModeIDOut) const
{
    if (!timingV2 || !fEnableScaledModes) return false;
    if (timingV2->scalerFlags & kIOScaleRotateFlags) return false;
    if (timingV2->horizontalScaledInset != 0U || timingV2->verticalScaledInset != 0U) return false;
    if (timingV2->dynamicRange != 0U && timingV2->dynamicRange != kIODynamicRangeSDR) return false;

    uint64_t timingHTot = (uint64_t)timingV2->horizontalActive + (uint64_t)timingV2->horizontalBlanking;
    uint64_t timingVTot = (uint64_t)timingV2->verticalActive + (uint64_t)timingV2->verticalBlanking;
    uint64_t framePixels = timingHTot * timingVTot;
    if (framePixels == 0ULL || timingV2->pixelClock == 0ULL) return false;

    uint64_t calcHz = (timingV2->pixelClock + (framePixels / 2ULL)) / framePixels;
    const ExtPhysModeEntry *matchedPhys = nullptr;
    for (uint32_t modeIdx = 0U; modeIdx < fPhysModeCount; modeIdx++) {
        const ExtPhysModeEntry &physEntry = fPhysModes[modeIdx];
        if (physEntry.width != timingV2->horizontalActive || physEntry.height != timingV2->verticalActive) {
            continue;
        }
        uint32_t entryHz = (physEntry.refreshMilliHz + 500U) / 1000U;
        if (calcHz + 2ULL >= (uint64_t)entryHz && calcHz <= (uint64_t)entryHz + 2ULL) {
            matchedPhys = &physEntry;
            break;
        }
    }
    if (!matchedPhys) return false;

    uint32_t scaledW = timingV2->horizontalScaled ? timingV2->horizontalScaled : timingV2->horizontalActive;
    uint32_t scaledH = timingV2->verticalScaled ? timingV2->verticalScaled : timingV2->verticalActive;
    if (scaledW < 640U || scaledH < 480U || scaledW > kExtMaxScaledWidth || scaledH > kExtMaxScaledHeight) return false;
    if ((scaledW & 1U) || (scaledH & 1U)) return false;

    if (matchedPhys->width == 1920U && matchedPhys->height == 1080U &&
        hasHigherThan1080pPhysModeLocked() &&
        (scaledW != 1920U || scaledH != 1080U)) {
        return false;
    }

    if (scaledWOut) *scaledWOut = scaledW;
    if (scaledHOut) *scaledHOut = scaledH;
    if (refreshMilliHzOut) *refreshMilliHzOut = matchedPhys->refreshMilliHz;
    if (physModeIDOut) *physModeIDOut = matchedPhys->modeID;
    return true;
}

bool StrixAMDFBExt::isConsoleDevice(void)
{
    return false;
}

IODeviceMemory *StrixAMDFBExt::getApertureRange(IOPixelAperture aperture)
{
    if (aperture != kIOFBSystemAperture || fBar0Phys == 0) return nullptr;
    return IODeviceMemory::withRange(fBar0Phys + fFbBarOff, kPhxExtApertureBytes);
}

IODeviceMemory *StrixAMDFBExt::getVRAMRange(void)
{
    return getApertureRange(kIOFBSystemAperture);
}

IOReturn StrixAMDFBExt::enableController(void)
{
    return kIOReturnSuccess;
}

const char *StrixAMDFBExt::getPixelFormats(void)
{
    return IO32BitDirectPixels "\0";
}

IOItemCount StrixAMDFBExt::getDisplayModeCount(void)
{
    IOLockLock(fStateLock);
    IOItemCount totalModes = fPhysModeCount + fScaledModeCount;
    IOLockUnlock(fStateLock);
    return totalModes;
}

IOReturn StrixAMDFBExt::getDisplayModes(IODisplayModeID *allDisplayModes)
{
    if (!allDisplayModes) return kIOReturnBadArgument;
    IOLockLock(fStateLock);
    uint32_t outPos = 0;
    for (uint32_t physIdx = 0U; physIdx < fPhysModeCount; physIdx++) {
        allDisplayModes[outPos++] = fPhysModes[physIdx].modeID;
    }
    for (uint32_t modeIdx = 0; modeIdx < fScaledModeCount; modeIdx++) {
        allDisplayModes[outPos++] = fScaledModes[modeIdx].modeID;
    }
    IOLockUnlock(fStateLock);
    return kIOReturnSuccess;
}

IOReturn StrixAMDFBExt::getInformationForDisplayMode(IODisplayModeID displayMode,
                                                     IODisplayModeInformation *info)
{
    if (!info) return kIOReturnBadArgument;
    IOLockLock(fStateLock);
    if (!isAnyValidModeLocked(displayMode)) {
        IOLockUnlock(fStateLock);
        return kIOReturnBadArgument;
    }
    bzero(info, sizeof(*info));
    if (const ExtScaledModeEntry *entry = findScaledModeLocked(displayMode)) {
        info->nominalWidth  = entry->scaledWidth;
        info->nominalHeight = entry->scaledHeight;
        info->maxDepthIndex = 0;
        info->imageWidth    = (UInt16)fImageWidthMm;
        info->imageHeight   = (UInt16)fImageHeightMm;
        info->refreshRate   = (IOFixed1616)(((uint64_t)entry->physRefreshMilliHz << 16) / 1000ULL);
        info->flags         = 0x00c0000bU;
    } else if (const ExtPhysModeEntry *physEntry = findPhysModeLocked(displayMode)) {
        info->nominalWidth  = physEntry->width;
        info->nominalHeight = physEntry->height;
        info->maxDepthIndex = 0;
        info->imageWidth    = (UInt16)fImageWidthMm;
        info->imageHeight   = (UInt16)fImageHeightMm;
        info->refreshRate   = (IOFixed1616)(((uint64_t)physEntry->refreshMilliHz << 16) / 1000ULL);
        info->flags         = physEntry->flags;
    }
    IOLockUnlock(fStateLock);
    return kIOReturnSuccess;
}

UInt64 StrixAMDFBExt::getPixelFormatsForDisplayMode(IODisplayModeID, IOIndex)
{
    return 0;
}

IOReturn StrixAMDFBExt::getPixelInformation(IODisplayModeID displayMode, IOIndex depth,
                                            IOPixelAperture aperture,
                                            IOPixelInformation *pixelInfo)
{
    if (!pixelInfo || aperture != 0 || depth != 0) {
        return kIOReturnUnsupportedMode;
    }
    IOLockLock(fStateLock);
    if (!isAnyValidModeLocked(displayMode)) {
        IOLockUnlock(fStateLock);
        return kIOReturnUnsupportedMode;
    }
    uint32_t modeW = fPhysWidth;
    uint32_t modeH = fPhysHeight;
    uint32_t rowBytes = fPhysPitchBytes;
    if (const ExtScaledModeEntry *entry = findScaledModeLocked(displayMode)) {
        modeW    = entry->scaledWidth;
        modeH    = entry->scaledHeight;
        rowBytes = modeW * 4U;
    } else if (const ExtPhysModeEntry *physEntry = findPhysModeLocked(displayMode)) {
        modeW    = physEntry->width;
        modeH    = physEntry->height;
        rowBytes = (physEntry->width == fPhysWidth && physEntry->height == fPhysHeight)
                   ? fPhysPitchBytes
                   : (physEntry->width * 4U);
    }
    IOLockUnlock(fStateLock);

    bzero(pixelInfo, sizeof(*pixelInfo));
    pixelInfo->bytesPerRow       = rowBytes;
    pixelInfo->bytesPerPlane     = 0;
    pixelInfo->bitsPerPixel      = 32;
    pixelInfo->pixelType         = kIORGBDirectPixels;
    pixelInfo->componentCount    = 3;
    pixelInfo->bitsPerComponent  = 8;
    pixelInfo->componentMasks[0] = 0x00ff0000U;
    pixelInfo->componentMasks[1] = 0x0000ff00U;
    pixelInfo->componentMasks[2] = 0x000000ffU;
    strlcpy(pixelInfo->pixelFormat, IO32BitDirectPixels, sizeof(pixelInfo->pixelFormat));
    pixelInfo->activeWidth       = modeW;
    pixelInfo->activeHeight      = modeH;
    return kIOReturnSuccess;
}

IOReturn StrixAMDFBExt::getTimingInfoForDisplayMode(IODisplayModeID displayMode,
                                                    IOTimingInformation *info)
{
    if (!info) return kIOReturnBadArgument;
    IOLockLock(fStateLock);
    if (!isAnyValidModeLocked(displayMode)) {
        IOLockUnlock(fStateLock);
        return kIOReturnUnsupportedMode;
    }
    bzero(info, sizeof(*info));
    info->appleTimingID = timingInvalid;
    if (const ExtScaledModeEntry *entry = findScaledModeLocked(displayMode)) {
        info->flags           = kIODetailedTimingValid | kIOScalingInfoValid;
        info->detailedInfo.v2 = entry->timing;
        IOLockUnlock(fStateLock);
        return kIOReturnSuccess;
    }

    const ExtPhysModeEntry *physEntry = findPhysModeLocked(displayMode);
    if (!physEntry) {
        IOLockUnlock(fStateLock);
        return kIOReturnUnsupportedMode;
    }

    info->flags = kIODetailedTimingValid;
    uint32_t hBlank = (physEntry->hTotal > physEntry->width) ? (physEntry->hTotal - physEntry->width) : 160U;
    uint32_t vBlank = (physEntry->vTotal > physEntry->height) ? (physEntry->vTotal - physEntry->height) : 45U;
    uint64_t pixClk = physEntry->pixelClockHz;
    if (pixClk == 0ULL) {
        pixClk = ((uint64_t)physEntry->hTotal * (uint64_t)physEntry->vTotal * (uint64_t)physEntry->refreshMilliHz) / 1000ULL;
    }
    IODetailedTimingInformationV2 &timingV2 = info->detailedInfo.v2;
    timingV2.pixelClock               = pixClk;
    timingV2.minPixelClock            = pixClk;
    timingV2.maxPixelClock            = pixClk;
    timingV2.horizontalActive         = physEntry->width;
    timingV2.horizontalBlanking       = hBlank;
    timingV2.horizontalSyncOffset     = physEntry->hSyncOff;
    timingV2.horizontalSyncPulseWidth = physEntry->hSyncWidth;
    timingV2.verticalActive           = physEntry->height;
    timingV2.verticalBlanking         = vBlank;
    timingV2.verticalSyncOffset       = physEntry->vSyncOff;
    timingV2.verticalSyncPulseWidth   = physEntry->vSyncWidth;
    timingV2.horizontalSyncConfig     = physEntry->hSyncPos ? 1U : 0U;
    timingV2.verticalSyncConfig       = physEntry->vSyncPos ? 1U : 0U;
    timingV2.numLinks                 = 1;
    timingV2.pixelEncoding            = kIOPixelEncodingRGB444;
    timingV2.bitsPerColorComponent    = kIOBitsPerColorComponent8;
    timingV2.colorimetry              = kIOColorimetrysRGB;
    timingV2.dynamicRange             = kIODynamicRangeSDR;
    IOLockUnlock(fStateLock);
    return kIOReturnSuccess;
}

IOReturn StrixAMDFBExt::validateDetailedTiming(void *description, IOByteCount descripSize)
{
    if (!description || !fEnableScaledModes) {
        return kIOReturnUnsupported;
    }
    IOFBDisplayModeDescription *modeDesc = nullptr;
    IODetailedTimingInformationV2 *timingV2 = nullptr;
    if (descripSize == sizeof(IOFBDisplayModeDescription)) {
        modeDesc = static_cast<IOFBDisplayModeDescription *>(description);
        timingV2 = &modeDesc->timingInfo.detailedInfo.v2;
    } else if (descripSize == sizeof(IODetailedTimingInformationV2)) {
        timingV2 = static_cast<IODetailedTimingInformationV2 *>(description);
    } else {
        return kIOReturnBadArgument;
    }

    uint32_t scaledW = 0;
    uint32_t scaledH = 0;
    uint32_t refreshMilliHz = 0;
    IODisplayModeID physModeID = 0;
    IOLockLock(fStateLock);
    bool validOk = validateScaledTimingLocked(timingV2, &scaledW, &scaledH, &refreshMilliHz, &physModeID);
    IOLockUnlock(fStateLock);
    if (!validOk) {
        return kIOReturnUnsupportedMode;
    }
    if (modeDesc) {
        modeDesc->info.nominalWidth  = scaledW;
        modeDesc->info.nominalHeight = scaledH;
        modeDesc->info.maxDepthIndex = 0;
        modeDesc->info.refreshRate   = (IOFixed1616)(((uint64_t)refreshMilliHz << 16) / 1000ULL);
        modeDesc->info.flags        |= kDisplayModeAcceleratorBackedFlag;
    }
    return kIOReturnSuccess;
}

IOReturn StrixAMDFBExt::setDetailedTimings(OSArray *array)
{
    if (!fEnableScaledModes) {
        return kIOReturnUnsupported;
    }
    IOLockLock(fStateLock);
    uint32_t newCount = 0;
    if (array) {
        unsigned int arrayCount = array->getCount();
        for (unsigned int arrIdx = 0; arrIdx < arrayCount && newCount < kExtMaxScaledModes; arrIdx++) {
            OSData *itemData = OSDynamicCast(OSData, array->getObject(arrIdx));
            if (!itemData || itemData->getLength() < sizeof(IODetailedTimingInformationV2)) continue;
            IODetailedTimingInformationV2 timingV2;
            bcopy(itemData->getBytesNoCopy(), &timingV2, sizeof(timingV2));
            IODisplayModeID modeID = (IODisplayModeID)timingV2.__reservedA[0];
            if ((((uint32_t)modeID) & 0x80000000U) == 0U) continue;
            bool isDup = false;
            for (uint32_t prevIdx = 0; prevIdx < newCount; prevIdx++) {
                if (fScaledModes[prevIdx].modeID == modeID) {
                    isDup = true;
                    break;
                }
            }
            if (isDup) continue;
            uint32_t scaledW = 0;
            uint32_t scaledH = 0;
            uint32_t refreshMilliHz = 0;
            IODisplayModeID physModeID = 0;
            if (!validateScaledTimingLocked(&timingV2, &scaledW, &scaledH, &refreshMilliHz, &physModeID)) continue;
            const ExtPhysModeEntry *physEntry = findPhysModeLocked(physModeID);
            if (!physEntry) continue;
            ExtScaledModeEntry &slotRef = fScaledModes[newCount++];
            slotRef.modeID             = modeID;
            slotRef.physModeID         = physEntry->modeID;
            slotRef.physWidth          = physEntry->width;
            slotRef.physHeight         = physEntry->height;
            slotRef.physRefreshMilliHz = physEntry->refreshMilliHz;
            slotRef.scaledWidth        = scaledW;
            slotRef.scaledHeight       = scaledH;
            slotRef.timing             = timingV2;
        }
    }
    fScaledModeCount = newCount;
    IOLockUnlock(fStateLock);
    IOLog("StrixFBExt: setDetailedTimings installed %u scaled modes\n", newCount);
    return kIOReturnSuccess;
}

IOReturn StrixAMDFBExt::getCurrentDisplayMode(IODisplayModeID *displayMode, IOIndex *depth)
{
    IOLockLock(fStateLock);
    if (displayMode) *displayMode = fCurrentMode;
    if (depth) *depth = fCurrentDepth;
    IOLockUnlock(fStateLock);
    return kIOReturnSuccess;
}

IOReturn StrixAMDFBExt::setDisplayMode(IODisplayModeID displayMode, IOIndex depth)
{
    if (depth != 0) return kIOReturnUnsupportedMode;
    bool needHwSwitch = false;
    uint32_t reqPhysW = 0U;
    uint32_t reqPhysH = 0U;
    uint32_t reqPhysRefresh = 0U;

    IOLockLock(fStateLock);
    const ExtScaledModeEntry *scaledEntry = findScaledModeLocked(displayMode);
    const ExtPhysModeEntry *targetPhys = nullptr;
    if (scaledEntry) {
        targetPhys = findPhysModeLocked(scaledEntry->physModeID);
        if (!targetPhys) {
            targetPhys = findPhysModeByGeomLocked(scaledEntry->physWidth, scaledEntry->physHeight,
                                                  scaledEntry->physRefreshMilliHz);
        }
    } else {
        targetPhys = findPhysModeLocked(displayMode);
    }
    if (!targetPhys) {
        IOLockUnlock(fStateLock);
        return kIOReturnUnsupportedMode;
    }

    fCurrentMode = displayMode;
    fCurrentDepth = 0;
    if (scaledEntry) {
        fActiveScaledCopy    = *scaledEntry;
        fHasActiveScaledCopy = true;
    } else {
        fHasActiveScaledCopy = false;
    }

    bool switchingNow = (__atomic_load_n(&fModeSwitchingAtomic, __ATOMIC_ACQUIRE) != 0U);
    bool sameAsTarget = samePhysTiming(targetPhys->width, targetPhys->height, targetPhys->refreshMilliHz,
                                       fPhysWidth, fPhysHeight, fRefreshMilliHz);
    bool sameAsHw = samePhysTiming(targetPhys->width, targetPhys->height, targetPhys->refreshMilliHz,
                                   fHwPhysWidth, fHwPhysHeight, fHwRefreshMilliHz);
    needHwSwitch = fOnline && (!sameAsTarget || (!switchingNow && !sameAsHw));

    if (needHwSwitch) {
        fPhysWidth      = targetPhys->width;
        fPhysHeight     = targetPhys->height;
        fRefreshMilliHz = targetPhys->refreshMilliHz;
        fHTotal         = targetPhys->hTotal;
        fVTotal         = targetPhys->vTotal;
        fHSyncOff       = targetPhys->hSyncOff;
        fHSyncWidth     = targetPhys->hSyncWidth;
        fVSyncOff       = targetPhys->vSyncOff;
        fVSyncWidth     = targetPhys->vSyncWidth;
        fHSyncPos       = targetPhys->hSyncPos;
        fVSyncPos       = targetPhys->vSyncPos;
        fPhysPitchBytes = targetPhys->width * 4U;
        fVblTrimNs      = 0;

        uint64_t newFrameNs = 1000000000000ULL / (uint64_t)targetPhys->refreshMilliHz;
        uint64_t frameAbs = 0ULL;
        nanoseconds_to_absolutetime(newFrameNs, &frameAbs);
        __atomic_store_n(&fFrameNsAtomic, newFrameNs, __ATOMIC_RELEASE);
        __atomic_store_n(&gPhxFrameAbsHead[1], frameAbs, __ATOMIC_RELEASE);
        __atomic_store_n(&fOnlineAtomic, 1U, __ATOMIC_RELEASE);
        __atomic_store_n(&fVblResetAtomic, 1U, __ATOMIC_RELEASE);
        __atomic_store_n(&fSwitchStartAbsAtomic, mach_absolute_time(), __ATOMIC_RELEASE);
        __atomic_store_n(&fModeSwitchingAtomic, 1U, __ATOMIC_RELEASE);

        reqPhysW       = targetPhys->width;
        reqPhysH       = targetPhys->height;
        reqPhysRefresh = targetPhys->refreshMilliHz;
    }
    IOLockUnlock(fStateLock);

    if (needHwSwitch) {
        publishPhxFbProperties();
        IOService *bringupSvc = ensureBringupService();
        IOReturn reqRet = kIOReturnUnsupported;
        uint32_t outSeq = 0U;
        if (bringupSvc) {
            PhxHdmiModeReq modeReq;
            bzero(&modeReq, sizeof(modeReq));
            modeReq.version     = kPhxHdmiReqVer;
            modeReq.op          = kPhxHdmiReqOpSet;
            modeReq.width       = reqPhysW;
            modeReq.height      = reqPhysH;
            modeReq.refresh_mhz = reqPhysRefresh;
            modeReq.flags       = 0U;
            if (const OSSymbol *reqSym = OSSymbol::withCStringNoCopy("phxHdmiRequestMode")) {
                reqRet = bringupSvc->callPlatformFunction(reqSym, false, &modeReq, &outSeq, nullptr, nullptr);
                reqSym->release();
            }
        }
        if (reqRet == kIOReturnSuccess) {
            IOLockLock(fStateLock);
            fLastReqSeq = outSeq;
            IOLockUnlock(fStateLock);
            IOLog("StrixFBExt: requested async mode %ux%u@%umHz seq=%u (modeID=0x%x)\n",
                  reqPhysW, reqPhysH, reqPhysRefresh, outSeq, (unsigned)displayMode);
        } else {
            __atomic_store_n(&fModeSwitchingAtomic, 0U, __ATOMIC_RELEASE);
            IOLog("StrixFBExt: phxHdmiRequestMode failed ret=0x%x for %ux%u@%umHz\n",
                  (unsigned)reqRet, reqPhysW, reqPhysH, reqPhysRefresh);
        }
        thread_wakeup(&fVblWakeEvt);
    }
    return kIOReturnSuccess;
}

IOReturn StrixAMDFBExt::setApertureEnable(IOPixelAperture, IOOptionBits)
{
    return kIOReturnSuccess;
}

IOReturn StrixAMDFBExt::setStartupDisplayMode(IODisplayModeID, IOIndex)
{
    return kIOReturnSuccess;
}

IOReturn StrixAMDFBExt::getStartupDisplayMode(IODisplayModeID *displayMode, IOIndex *depth)
{
    return getCurrentDisplayMode(displayMode, depth);
}

IOReturn StrixAMDFBExt::setCLUTWithEntries(IOColorEntry *, UInt32, UInt32, IOOptionBits)
{
    return kIOReturnSuccess;
}

IOReturn StrixAMDFBExt::setGammaTable(UInt32, UInt32, UInt32, void *)
{
    return kIOReturnSuccess;
}

IOReturn StrixAMDFBExt::setGammaTable(UInt32, UInt32, UInt32, void *, bool)
{
    return kIOReturnSuccess;
}

IOReturn StrixAMDFBExt::setPowerState(unsigned long powerStateOrdinal, IOService *)
{
    handleEvent(powerStateOrdinal >= 1UL ? kIOFBNotifyDidPowerOn : kIOFBNotifyWillPowerOff, nullptr);
    return kIOPMAckImplied;
}

IOReturn StrixAMDFBExt::wakeGated(OSObject *targetObj, void *, void *, void *, void *)
{
    StrixAMDFBExt *selfPtr = static_cast<StrixAMDFBExt *>(targetObj);
    selfPtr->pagingState = true;
    if (IOWorkLoop *workLoop = selfPtr->getControllerWorkLoop()) {
        ExtWorkLoopGate::wakeEvent(workLoop, &selfPtr->fServerConnect);
    }
    return kIOReturnSuccess;
}

void StrixAMDFBExt::forceWake(void)
{
    IOWorkLoop *workLoop = getControllerWorkLoop();
    if (workLoop) {
        workLoop->runAction(&StrixAMDFBExt::wakeGated, this);
    } else {
        pagingState = true;
    }
    deliverFramebufferNotification(kIOFBNotifyDidWake, (void *)true);
    deliverFramebufferNotification(kIOFBNotifyDidPowerOn, (void *)false);
}

IOReturn StrixAMDFBExt::setAttribute(IOSelect attribute, uintptr_t value)
{
    if (attribute == kIOWindowServerActiveAttribute) return kIOReturnSuccess;
    if (attribute == kIOPowerAttribute) {
        if (value) {
            IOReturn baseRet = IOFramebuffer::setAttribute(kIOPowerAttribute, value);
            handleEvent(kIOFBNotifyDidPowerOn, nullptr);
            return (baseRet == kIOReturnUnsupported) ? kIOReturnSuccess : baseRet;
        }
        handleEvent(kIOFBNotifyWillPowerOff, nullptr);
        IOReturn baseRet = IOFramebuffer::setAttribute(kIOPowerAttribute, 0);
        return (baseRet == kIOReturnUnsupported) ? kIOReturnSuccess : baseRet;
    }
    return IOFramebuffer::setAttribute(attribute, value);
}

IOReturn StrixAMDFBExt::getAttribute(IOSelect attribute, uintptr_t *value)
{
    if (attribute == kIOWindowServerActiveAttribute) {
        if (value) *value = 1;
        return kIOReturnSuccess;
    }
    if (attribute == kIOHardwareCursorAttribute) {
        return kIOReturnUnsupported;
    }
    return IOFramebuffer::getAttribute(attribute, value);
}

IOItemCount StrixAMDFBExt::getConnectionCount(void)
{
    return 1;
}

IOReturn StrixAMDFBExt::setAttributeForConnection(IOIndex connectIndex, IOSelect attribute, uintptr_t value)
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

IOReturn StrixAMDFBExt::getAttributeForConnection(IOIndex connectIndex, IOSelect attribute, uintptr_t *value)
{
    if (connectIndex != 0) return kIOReturnBadArgument;
    if (attribute == kConnectionSupportsHLDDCSense) {
        return kIOReturnSuccess;
    }
    if (!value) return kIOReturnBadArgument;
    switch (attribute) {
        case kConnectionFlags:
            *value = 0;
            return kIOReturnSuccess;
        case kConnectionEnable:
        case kConnectionCheckEnable:
            *value = (__atomic_load_n(&fOnlineAtomic, __ATOMIC_ACQUIRE) != 0U) ? 1U : 0U;
            return kIOReturnSuccess;
        case kConnectionColorMode:
        case kConnectionColorModesSupported:
            *value = 1;
            return kIOReturnSuccess;
        case 'bpc ':
        case 0x00647064:
        case 0x00677264:
            *value = 1;
            return kIOReturnSuccess;
        default:
            return IOFramebuffer::getAttributeForConnection(0, attribute, value);
    }
}

bool StrixAMDFBExt::hasDDCConnect(IOIndex connectIndex)
{
    if (connectIndex != 0) return false;
    IOLockLock(fStateLock);
    bool hasEdid = (fOnline && fEdidLen >= 128U);
    IOLockUnlock(fStateLock);
    return hasEdid;
}

IOReturn StrixAMDFBExt::getDDCBlock(IOIndex connectIndex, UInt32 blockNumber,
                                    IOSelect blockType, IOOptionBits,
                                    UInt8 *data, IOByteCount *length)
{
    if (connectIndex != 0 || blockType != kIODDCBlockTypeEDID || !data || !length || blockNumber == 0U) {
        return kIOReturnBadArgument;
    }
    if (*length < 128U) return kIOReturnOverrun;
    IOLockLock(fStateLock);
    uint32_t blockOff = (blockNumber - 1U) * 128U;
    if (!fOnline || blockOff + 128U > fEdidLen) {
        IOLockUnlock(fStateLock);
        return kIOReturnNoDevice;
    }
    bcopy(fEdid + blockOff, data, 128U);
    IOLockUnlock(fStateLock);
    *length = 128U;
    return kIOReturnSuccess;
}

IOReturn StrixAMDFBExt::connectFlags(IOIndex connectIndex, IODisplayModeID displayMode, IOOptionBits *flags)
{
    if (!flags) return kIOReturnSuccess;
    if (connectIndex != 0) {
        *flags = 0;
        return kIOReturnSuccess;
    }
    IOLockLock(fStateLock);
    if (const ExtPhysModeEntry *physEntry = findPhysModeLocked(displayMode)) {
        if ((physEntry->flags & kDisplayModeDefaultFlag) != 0U) {
            *flags = kDisplayModeValidFlag | kDisplayModeSafeFlag | kDisplayModeDefaultFlag;
        } else {
            *flags = kDisplayModeValidFlag | kDisplayModeSafeFlag;
        }
    } else if (findScaledModeLocked(displayMode) != nullptr) {
        *flags = kDisplayModeValidFlag | kDisplayModeSafeFlag;
    } else {
        *flags = 0;
    }
    IOLockUnlock(fStateLock);
    return kIOReturnSuccess;
}

IOReturn StrixAMDFBExt::registerForInterruptType(IOSelect interruptType, IOFBInterruptProc proc,
                                                 OSObject *target, void *ref, void **interruptRef)
{
    if (interruptType == kIOFBConnectInterruptType) {
        fConnectSlot.target = target;
        fConnectSlot.ref    = ref;
        __atomic_store_n(&fConnectSlot.handler, proc, __ATOMIC_RELEASE);
        if (interruptRef) *interruptRef = &fConnectSlot;
        return kIOReturnSuccess;
    }
    if (interruptType != kIOFBVBLInterruptType) return kIOReturnUnsupported;

    for (uint32_t slotIdx = 0; slotIdx < 4U; slotIdx++) {
        if (!__atomic_load_n(&fVblSlots[slotIdx].handler, __ATOMIC_ACQUIRE)) {
            fVblSlots[slotIdx].target = target;
            fVblSlots[slotIdx].ref    = ref;
            __atomic_store_n(&fVblSlots[slotIdx].handler, proc, __ATOMIC_RELEASE);
            if (interruptRef) *interruptRef = &fVblSlots[slotIdx];
            return kIOReturnSuccess;
        }
    }
    return kIOReturnNoResources;
}

IOReturn StrixAMDFBExt::unregisterInterrupt(void *interruptRef)
{
    if (interruptRef == &fConnectSlot) {
        __atomic_store_n(&fConnectSlot.handler, (IOFBInterruptProc)nullptr, __ATOMIC_RELEASE);
        return kIOReturnSuccess;
    }
    for (uint32_t slotIdx = 0; slotIdx < 4U; slotIdx++) {
        if (interruptRef == &fVblSlots[slotIdx]) {
            __atomic_store_n(&fVblSlots[slotIdx].handler, (IOFBInterruptProc)nullptr, __ATOMIC_RELEASE);
        }
    }
    return kIOReturnSuccess;
}

IOReturn StrixAMDFBExt::setInterruptState(void *, UInt32)
{
    return kIOReturnSuccess;
}

IOReturn StrixAMDFBExt::callPlatformFunction(const OSSymbol *functionName,
                                             bool waitForFunction,
                                             void *param1, void *param2,
                                             void *param3, void *param4)
{
    if (!functionName) {
        return IOFramebuffer::callPlatformFunction(functionName, waitForFunction, param1, param2, param3, param4);
    }

    if (functionName->isEqualTo("nvScanoutInfo")) {
        NVRMVramRequest *vramReq = static_cast<NVRMVramRequest *>(param1);
        if (!vramReq || vramReq->version != 2U) return kIOReturnBadArgument;
        if (!fBarMap) return kIOReturnNotReady;

        IOLockLock(fStateLock);
        uint32_t physW = fPhysWidth;
        uint32_t physH = fPhysHeight;
        uint32_t pitchBytes = fPhysPitchBytes;
        uint32_t barOff = fFbBarOff;
        IOLockUnlock(fStateLock);

        vramReq->virtAddr  = (void *)fBarMap->getVirtualAddress();
        vramReq->physAddr  = fBar0Phys + barOff;
        vramReq->allocSize = kPhxExtApertureBytes;
        vramReq->width     = physW;
        vramReq->height    = physH;
        vramReq->rowBytes  = pitchBytes;
        return kIOReturnSuccess;
    }

    if (functionName->isEqualTo("phxGpuCopy")) {
        if (__atomic_load_n(&fModeSwitchingAtomic, __ATOMIC_ACQUIRE) != 0U) {
            return kIOReturnBusy;
        }
        if (__atomic_load_n(&fOnlineAtomic, __ATOMIC_ACQUIRE) == 0U) {
            return kIOReturnNotReady;
        }
        IOService *bringupSvc = ensureBringupService();
        if (!bringupSvc || !param1) return kIOReturnUnsupported;

        uint64_t byteLen = (uint64_t)(uintptr_t)param2;
        IOLockLock(fStateLock);
        uint64_t frameBytes = (uint64_t)fPhysHeight * (uint64_t)fPhysPitchBytes;
        uint32_t barOff = fFbBarOff;
        IOLockUnlock(fStateLock);
        if (byteLen == 0ULL || byteLen > frameBytes || byteLen > kPhxExtApertureBytes) {
            return kIOReturnBadArgument;
        }

        PhxScanPipeCall pipeCall;
        pipeCall.pipeIdx   = 1U;
        pipeCall.staticOff = barOff;
        const OSSymbol *copySym = OSSymbol::withCStringNoCopy("phxScanoutCopyPipe");
        if (!copySym) return kIOReturnNoMemory;
        IOReturn copyRet = bringupSvc->callPlatformFunction(copySym, false, param1, param2, &pipeCall, param3);
        copySym->release();
        return copyRet;
    }

    if (functionName->isEqualTo("phxGpuRelease")) {
        IOService *bringupSvc = ensureBringupService();
        if (bringupSvc) {
            if (const OSSymbol *relSym = OSSymbol::withCStringNoCopy("phxScanoutReleasePipe")) {
                bringupSvc->callPlatformFunction(relSym, false, (void *)(uintptr_t)1U, nullptr, nullptr, nullptr);
                relSym->release();
            }
        }
        return kIOReturnSuccess;
    }

    if (functionName->isEqualTo("strixScanoutFormat")) {
        uint32_t reqBpc = (uint32_t)(uintptr_t)param1;
        return (reqBpc == 8U) ? kIOReturnSuccess : kIOReturnUnsupported;
    }

    if (functionName->isEqualTo("nvAllocVram") ||
        functionName->isEqualTo("nvFreeVram") ||
        functionName->isEqualTo("nvRmHandles") ||
        functionName->isEqualTo("nvGpuVaAlloc") ||
        functionName->isEqualTo("nvGpuVaMap") ||
        functionName->isEqualTo("nvGpuVaFree")) {
        if (!fPrimary) return kIOReturnNotReady;
        return fPrimary->callPlatformFunction(functionName, waitForFunction, param1, param2, param3, param4);
    }

    return IOFramebuffer::callPlatformFunction(functionName, waitForFunction, param1, param2, param3, param4);
}

uint64_t StrixAMDFBExt::computeLockedFrameNs(uint64_t baseFrameNs, uint64_t lateNs)
{
    if (__atomic_load_n(&fModeSwitchingAtomic, __ATOMIC_ACQUIRE) != 0U) {
        fVblTrimNs = 0;
        fVblPhaseUs = 0;
        return baseFrameNs;
    }
    if (!fMmio || baseFrameNs < 2000000ULL || baseFrameNs > 50000000ULL) {
        return baseFrameNs;
    }
    int64_t trimNs = fVblTrimNs;
    if (trimNs > 100000LL) trimNs = 100000LL;
    else if (trimNs < -100000LL) trimNs = -100000LL;

    if (lateNs > 500000ULL) {
        return (uint64_t)((int64_t)baseFrameNs + trimNs);
    }

    uint32_t otgCtl = readMmio32(DCN35::OTG1_CONTROL);
    if (otgCtl == 0xffffffffU || (otgCtl & 1U) == 0U) {
        return baseFrameNs;
    }
    uint32_t vTotal = (readMmio32(DCN35::OTG1_V_TOTAL) & 0x7fffU) + 1U;
    uint32_t vBlkStart = readMmio32(DCN35::OTG1_V_BLANK_START_END) & 0x7fffU;
    uint32_t vPos = readMmio32(DCN35::OTG1_STATUS_POSITION) & 0x7fffU;
    if (vTotal < 200U || vTotal > 8192U || vBlkStart >= vTotal || vPos >= vTotal) {
        return baseFrameNs;
    }

    int32_t lineDiff = (int32_t)vPos - (int32_t)vBlkStart;
    int32_t halfLines = (int32_t)(vTotal / 2U);
    if (lineDiff > halfLines) lineDiff -= (int32_t)vTotal;
    else if (lineDiff < -halfLines) lineDiff += (int32_t)vTotal;

    int64_t errNs = ((int64_t)lineDiff * (int64_t)baseFrameNs) / (int64_t)vTotal - (int64_t)lateNs;
    int64_t halfNs = (int64_t)(baseFrameNs / 2ULL);
    if (errNs > halfNs) errNs -= (int64_t)baseFrameNs;
    else if (errNs < -halfNs) errNs += (int64_t)baseFrameNs;

    fVblPhaseUs = errNs / 1000LL;
    if (errNs <= 300000LL && errNs >= -300000LL) {
        trimNs -= errNs / 256LL;
        if (trimNs > 100000LL) trimNs = 100000LL;
        else if (trimNs < -100000LL) trimNs = -100000LL;
        fVblTrimNs = trimNs;
    }
    int64_t propStep = -errNs / 8LL;
    if (propStep > 80000LL) propStep = 80000LL;
    else if (propStep < -80000LL) propStep = -80000LL;
    if (errNs > 25000LL || errNs < -25000LL) {
        OSAddAtomic64(1, &fVblAdjCount);
    }
    return (uint64_t)((int64_t)baseFrameNs + trimNs + propStep);
}

void StrixAMDFBExt::deliverVblTick(uint64_t nowAbs)
{
    if (__atomic_load_n(&fModeSwitchingAtomic, __ATOMIC_ACQUIRE) != 0U) {
        uint64_t startAbs = __atomic_load_n(&fSwitchStartAbsAtomic, __ATOMIC_ACQUIRE);
        if (startAbs != 0ULL && nowAbs > startAbs) {
            uint64_t elapsedNs = 0ULL;
            absolutetime_to_nanoseconds(nowAbs - startAbs, &elapsedNs);
            if (elapsedNs > 12000000000ULL) {
                __atomic_store_n(&fModeSwitchingAtomic, 0U, __ATOMIC_RELEASE);
                IOLog("StrixFBExt: mode switch watchdog timeout after 12s, resuming scanout\n");
            }
        }
    }
    uint64_t lateNs = 0;
    uint64_t dueAbs = fVblNextDeadline;
    if (dueAbs && nowAbs > dueAbs) {
        absolutetime_to_nanoseconds(nowAbs - dueAbs, &lateNs);
    }
    OSAddAtomic64(1, &fVblTicks);
    gExtVblTicksSysctl = fVblTicks;
    gPhxVblLastAbsHead[1] = dueAbs ? dueAbs : nowAbs;
    __atomic_add_fetch(&gPhxVblSeqHead[1], 1ULL, __ATOMIC_RELEASE);

    uint64_t baseFrameNs = __atomic_load_n(&fFrameNsAtomic, __ATOMIC_ACQUIRE);
    uint64_t nextFrameNs = computeLockedFrameNs(baseFrameNs, lateNs);

    for (uint32_t slotIdx = 0; slotIdx < 4U; slotIdx++) {
        IOFBInterruptProc slotProc = __atomic_load_n(&fVblSlots[slotIdx].handler, __ATOMIC_ACQUIRE);
        if (slotProc) {
            slotProc(fVblSlots[slotIdx].target, fVblSlots[slotIdx].ref);
        }
    }

    uint64_t periodAbs = 0;
    nanoseconds_to_absolutetime(nextFrameNs, &periodAbs);
    uint64_t curAbs = mach_absolute_time();
    if (fVblNextDeadline && fVblNextDeadline + periodAbs > curAbs) {
        fVblNextDeadline = fVblNextDeadline + periodAbs;
    } else {
        fVblNextDeadline = curAbs + periodAbs;
    }
}

void StrixAMDFBExt::runVblLoop(void)
{
    uint64_t epsAbs = 0;
    uint64_t leadAbs = 0;
    uint64_t spinAbs = 0;
    nanoseconds_to_absolutetime(10000ULL, &epsAbs);
    nanoseconds_to_absolutetime(1500000ULL, &leadAbs);
    nanoseconds_to_absolutetime(80000ULL, &spinAbs);

    while (!fStopping) {
        if (__atomic_load_n(&fOnlineAtomic, __ATOMIC_ACQUIRE) == 0U) {
            fVblNextDeadline = 0;
            fVblTrimNs = 0;
            __atomic_store_n(&gPhxFrameAbsHead[1], 0ULL, __ATOMIC_RELEASE);
            uint64_t idleWake = 0;
            clock_interval_to_deadline(100U, kMillisecondScale, &idleWake);
            assert_wait_deadline(&fVblWakeEvt, THREAD_UNINT, idleWake);
            thread_block(THREAD_CONTINUE_NULL);
            continue;
        }

        if (fVblNextDeadline == 0ULL) {
            uint64_t frameNs = __atomic_load_n(&fFrameNsAtomic, __ATOMIC_ACQUIRE);
            uint64_t periodAbs = 0;
            nanoseconds_to_absolutetime(frameNs, &periodAbs);
            __atomic_store_n(&gPhxFrameAbsHead[1], periodAbs, __ATOMIC_RELEASE);
            fVblNextDeadline = mach_absolute_time() + periodAbs;
        }

        uint64_t dueAbs = fVblNextDeadline;
        while (!fStopping && __atomic_load_n(&fOnlineAtomic, __ATOMIC_ACQUIRE) != 0U) {
            if (__atomic_exchange_n(&fVblResetAtomic, 0U, __ATOMIC_ACQ_REL) != 0U) {
                uint64_t frameNs = __atomic_load_n(&fFrameNsAtomic, __ATOMIC_ACQUIRE);
                uint64_t periodAbs = 0ULL;
                nanoseconds_to_absolutetime(frameNs, &periodAbs);
                __atomic_store_n(&gPhxFrameAbsHead[1], periodAbs, __ATOMIC_RELEASE);
                dueAbs = mach_absolute_time() + periodAbs;
                fVblNextDeadline = dueAbs;
            }
            uint64_t curAbs = mach_absolute_time();
            if (curAbs + epsAbs >= dueAbs) break;
            uint64_t remAbs = dueAbs - curAbs;
            if (remAbs <= spinAbs) {
                clock_delay_until(dueAbs);
                break;
            }
            uint64_t targetAbs = dueAbs;
            if (remAbs > leadAbs) {
                targetAbs = dueAbs - leadAbs;
            } else {
                uint64_t stepBack = (remAbs / 4ULL > spinAbs) ? (remAbs / 4ULL) : spinAbs;
                targetAbs = (remAbs > stepBack) ? (dueAbs - stepBack) : dueAbs;
            }
            assert_wait_deadline(&fVblWakeEvt, THREAD_UNINT, targetAbs);
            thread_block(THREAD_CONTINUE_NULL);
        }
        if (fStopping) break;
        if (__atomic_load_n(&fOnlineAtomic, __ATOMIC_ACQUIRE) == 0U) continue;
        deliverVblTick(mach_absolute_time());
    }

    __atomic_store_n(&fVblThreadExited, 1, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}

void StrixAMDFBExt::vblThreadEntry(void *paramObj, wait_result_t)
{
    StrixAMDFBExt *selfPtr = static_cast<StrixAMDFBExt *>(paramObj);
    selfPtr->runVblLoop();
}
