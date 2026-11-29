// PhxAGDC: the AppleGraphicsDeviceControl service WindowServer asks, when it starts, for the GPU's framebuffers (vendor
// command 0x980). CoreDisplay builds one display pipe per framebuffer in the reply; with no such service it logs "Unable to
// find display pipe for IOFB service", composites the panel in software, and the software renderer aborts on layers the
// Metal compositor made (2026-10-20). Modeled on NullMoth's NVRMAGDC: one slot, PhxFB, created only on
// `sysctl debug.phxagdc=1` (the M2 arming step), never at boot.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOPlatformExpert.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <libkern/OSAtomic.h>
#include "AppleGraphicsDeviceControl_re.h"
#include "nvrm-agdc-k5.h"

#define AGLOG(fmt, ...) IOLog("PhxAGDC: " fmt "\n", ##__VA_ARGS__)

#pragma pack(push, 1)
struct PhxAGDCVendorInfo {
    uint32_t version;
    char     vendor[0x20];
    uint32_t vendorID;
    uint32_t vendorClass;
};
struct PhxAGDCGPUCapability {
    uint64_t portMask;
    uint64_t portFeatureA, portFeatureB, portFeatureC;
    uint32_t countA, countB, countC, countD;
    uint32_t maxFramebuffers;
    IOService *pciDevice;
    IOService *framebuffer[20];
};
#pragma pack(pop)
static_assert(sizeof(PhxAGDCVendorInfo) == 0x2c, "AGDCVendorInfo_t is 0x2c");
static_assert(sizeof(PhxAGDCGPUCapability) == 0xdc, "AGDCGPUCapability_t is 0xdc");

static IOService *gPci = nullptr;
static IOService *gFBs[2] = { nullptr, nullptr };
static unsigned gFBCount = 0;
static SInt64 gCmds = 0, gRefused = 0, gFbReplies = 0, gK5 = 0;
static int gLastRefused = 0, gLogged = 0;

// The header sizes the base as 0x110 (15.7.9); the padding keeps a larger Tahoe base inside this object, and
// create() refuses when the running base says it is larger still.
class PhxDeviceControl : public AppleGraphicsDeviceControl {
    OSDeclareDefaultStructors(PhxDeviceControl)
    uint8_t _pad[0x300];
public:
    using AppleGraphicsDeviceControl::vendor_doDeviceAttribute;
    IOReturn vendor_doDeviceAttribute(unsigned int cmd, unsigned long *in, unsigned long inSize, unsigned long *out,
                                      unsigned long *outSize, IOExternalMethodArguments *args) override;
};
OSDefineMetaClassAndStructors(PhxDeviceControl, AppleGraphicsDeviceControl)

static bool phxAgdcNoExtEnabled()
{
    char argBuf[8];
    return PE_parse_boot_argn("-strixnoext", argBuf, sizeof argBuf) != 0;
}

static bool readAgdcPropU32(IOService *fbSvc, const char *propKey, uint32_t *valOut)
{
    if (!fbSvc || !propKey || !valOut) return false;
    OSObject *propObj = fbSvc->copyProperty(propKey);
    bool found = false;
    if (OSNumber *propNum = OSDynamicCast(OSNumber, propObj)) {
        *valOut = propNum->unsigned32BitValue();
        found = true;
    } else if (OSBoolean *propBool = OSDynamicCast(OSBoolean, propObj)) {
        *valOut = propBool->isTrue() ? 1u : 0u;
        found = true;
    }
    OSSafeReleaseNULL(propObj);
    return found;
}

static void fillExternalCapTiming(uint32_t timing[NVK5_TIMING_WORDS])
{
    bzero(timing, NVK5_TIMING_WORDS * sizeof(uint32_t));
    timing[NVK5_T_TAG] = NVK5_TIMING_TAG;
    timing[NVK5_T_HVIS] = 3840u;
    timing[NVK5_T_HSS] = 4016u;
    timing[NVK5_T_HSE] = 4104u;
    timing[NVK5_T_HTOT] = 4400u;
    timing[NVK5_T_VVIS] = 2160u;
    timing[NVK5_T_VSS] = 2168u;
    timing[NVK5_T_VSE] = 2178u;
    timing[NVK5_T_VTOT] = 2250u;
    timing[NVK5_T_PCLK] = 594000000u;
    timing[NVK5_T_REFRESH_MHZ] = 60000u;
    timing[NVK5_T_HSYNCPOS] = 1u;
    timing[NVK5_T_VSYNCPOS] = 1u;
}

static void clampExternalCapTiming(uint32_t timing[NVK5_TIMING_WORDS])
{
    const uint32_t curWidth = timing[NVK5_T_HVIS];
    const uint32_t curHeight = timing[NVK5_T_VVIS];
    const uint32_t capWidth = (curWidth > 3840u) ? curWidth : 3840u;
    const uint32_t capHeight = (curHeight > 2160u) ? curHeight : 2160u;
    if (capWidth == 3840u && capHeight == 2160u) {
        fillExternalCapTiming(timing);
        return;
    }
    if (capWidth != curWidth) {
        timing[NVK5_T_HVIS] = capWidth;
        timing[NVK5_T_HSS] = capWidth + 176u;
        timing[NVK5_T_HSE] = capWidth + 264u;
        timing[NVK5_T_HTOT] = capWidth + 560u;
    }
    if (capHeight != curHeight) {
        timing[NVK5_T_VVIS] = capHeight;
        timing[NVK5_T_VSS] = capHeight + 8u;
        timing[NVK5_T_VSE] = capHeight + 18u;
        timing[NVK5_T_VTOT] = capHeight + 90u;
    }
    if (!timing[NVK5_T_PCLK]) {
        timing[NVK5_T_PCLK] = 594000000u;
    }
}

static void panelTimingForFB(IOService *fbSvc, unsigned head_idx, uint32_t timing[NVK5_TIMING_WORDS], bool *onlineOut)
{
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t refreshMhz = 0u;
    uint32_t hTotalProp = 0u;
    uint32_t vTotalProp = 0u;
    uint32_t hSyncOff = 0u;
    uint32_t hSyncWidth = 0u;
    uint32_t vSyncOff = 0u;
    uint32_t vSyncWidth = 0u;
    uint32_t hSyncPos = 1u;
    uint32_t vSyncPos = (head_idx == 0) ? 0u : 1u;
    bool isOnline = (head_idx == 0);
    IOService *ownedFbSvc = nullptr;
    IOService *queryFb = fbSvc;
    if (!queryFb && head_idx == 0u) {
        if (OSDictionary *matchDict = IOService::serviceMatching("PhxAMDFB")) {
            ownedFbSvc = IOService::copyMatchingService(matchDict);
            queryFb = ownedFbSvc;
            matchDict->release();
        }
    }
    if (queryFb) {
        const char *propKeys[5] = { "PhxFBWidth", "PhxFBHeight", "PhxFBRefreshMilliHz", "PhxFBHTotal", "PhxFBVTotal" };
        uint32_t *propDst[5] = { &width, &height, &refreshMhz, &hTotalProp, &vTotalProp };
        for (unsigned prop_idx = 0; prop_idx < 5; prop_idx++) {
            readAgdcPropU32(queryFb, propKeys[prop_idx], propDst[prop_idx]);
        }
        readAgdcPropU32(queryFb, "PhxFBHSyncOff", &hSyncOff);
        readAgdcPropU32(queryFb, "PhxFBHSyncWidth", &hSyncWidth);
        readAgdcPropU32(queryFb, "PhxFBVSyncOff", &vSyncOff);
        readAgdcPropU32(queryFb, "PhxFBVSyncWidth", &vSyncWidth);
        readAgdcPropU32(queryFb, "PhxFBHSyncPos", &hSyncPos);
        readAgdcPropU32(queryFb, "PhxFBVSyncPos", &vSyncPos);
        uint32_t onlineVal = 0u;
        if (readAgdcPropU32(queryFb, "PhxFBOnline", &onlineVal)) {
            isOnline = (onlineVal != 0u);
        }
    }
    OSSafeReleaseNULL(ownedFbSvc);
    if (head_idx == 0u && (!width || !height)) {
        PE_Video consoleVid;
        bzero(&consoleVid, sizeof(consoleVid));
        IOPlatformExpert *platform = IOService::getPlatform();
        if (platform && platform->getConsoleInfo(&consoleVid) == kIOReturnSuccess &&
            consoleVid.v_width >= 640u && consoleVid.v_width <= 16384u &&
            consoleVid.v_height >= 480u && consoleVid.v_height <= 16384u) {
            if (!width) width = static_cast<uint32_t>(consoleVid.v_width);
            if (!height) height = static_cast<uint32_t>(consoleVid.v_height);
        }
    }
    if (onlineOut) *onlineOut = isOnline;
    if (!width) width = (head_idx == 0) ? 1920u : 3840u;
    if (!height) height = (head_idx == 0) ? 1080u : 2160u;
    if (!refreshMhz) refreshMhz = 60000u;
    const bool useVic97 = (head_idx == 1 && width == 3840u && height == 2160u && (!hSyncOff || !hSyncWidth));
    if (!hSyncOff || !hSyncWidth) {
        hSyncOff = useVic97 ? 176u : 48u;
        hSyncWidth = useVic97 ? 88u : 32u;
    }
    if (!vSyncOff || !vSyncWidth) {
        vSyncOff = useVic97 ? 8u : 3u;
        vSyncWidth = useVic97 ? 10u : 6u;
    }
    uint32_t hTotal = hTotalProp > width ? hTotalProp : (useVic97 ? 4400u : width + 160u);
    uint32_t vTotal = vTotalProp > height ? vTotalProp : (useVic97 ? 2250u : height + 46u);
    const uint32_t hSyncStart = width + hSyncOff;
    const uint32_t hSyncEnd = hSyncStart + hSyncWidth;
    const uint32_t vSyncStart = height + vSyncOff;
    const uint32_t vSyncEnd = vSyncStart + vSyncWidth;
    if (hSyncEnd > hTotal) hTotal = hSyncEnd + 16u;
    if (vSyncEnd > vTotal) vTotal = vSyncEnd + 4u;
    bzero(timing, NVK5_TIMING_WORDS * sizeof(uint32_t));
    timing[NVK5_T_TAG] = NVK5_TIMING_TAG;
    timing[NVK5_T_HVIS] = width; timing[NVK5_T_HSS] = hSyncStart; timing[NVK5_T_HSE] = hSyncEnd; timing[NVK5_T_HTOT] = hTotal;
    timing[NVK5_T_VVIS] = height; timing[NVK5_T_VSS] = vSyncStart; timing[NVK5_T_VSE] = vSyncEnd; timing[NVK5_T_VTOT] = vTotal;
    timing[NVK5_T_PCLK] = (uint32_t)(((uint64_t)hTotal * vTotal * refreshMhz + 500ull) / 1000ull);
    timing[NVK5_T_REFRESH_MHZ] = refreshMhz;
    timing[NVK5_T_HSYNCPOS] = hSyncPos ? 1u : 0u;
    timing[NVK5_T_VSYNCPOS] = vSyncPos ? 1u : 0u;
}

IOReturn PhxDeviceControl::vendor_doDeviceAttribute(unsigned int cmd, unsigned long *in, unsigned long inSize,
                                                    unsigned long *out, unsigned long *outSize, IOExternalMethodArguments *)
{
    OSAddAtomic64(1, &gCmds);
    if (cmd == 1) {
        if (!out || !outSize || *outSize != sizeof(PhxAGDCVendorInfo)) return kIOReturnBadArgument;
        PhxAGDCVendorInfo *v = (PhxAGDCVendorInfo *)out;
        bzero(v, sizeof *v);
        v->version = 0x30000; strlcpy(v->vendor, "AMD", sizeof v->vendor); v->vendorID = 0x1002; v->vendorClass = 2;
        return kIOReturnSuccess;
    }
    if (cmd == 0x980) {
        if (!out || !outSize || *outSize != sizeof(PhxAGDCGPUCapability)) return kIOReturnBadArgument;
        PhxAGDCGPUCapability *cap = (PhxAGDCGPUCapability *)out;
        bzero(cap, sizeof *cap);
        const bool dualHead = (gFBCount >= 2 && gFBs[1] != nullptr && !phxAgdcNoExtEnabled());
        if (dualHead) {
            cap->portMask = (1ull << 1) | (1ull << 2);
            cap->countA = cap->countB = cap->countC = cap->countD = 2;
            cap->maxFramebuffers = 2;
            cap->pciDevice = gPci;
            cap->framebuffer[0] = gFBs[0];
            cap->framebuffer[1] = gFBs[1];
            if (OSAddAtomic64(1, &gFbReplies) < 4)
                AGLOG("0x980: two framebuffers (fb0 id %#llx, fb1 id %#llx)",
                      gFBs[0] ? gFBs[0]->getRegistryEntryID() : 0ull,
                      gFBs[1] ? gFBs[1]->getRegistryEntryID() : 0ull);
        } else {
            cap->portMask = 1ull << 1;
            cap->countA = cap->countB = cap->countC = cap->countD = 1;
            cap->maxFramebuffers = 1;
            cap->pciDevice = gPci;
            cap->framebuffer[0] = gFBs[0];
            if (OSAddAtomic64(1, &gFbReplies) < 4)
                AGLOG("0x980: one framebuffer (PhxFB id %#llx)", gFBs[0] ? gFBs[0]->getRegistryEntryID() : 0ull);
        }
        return kIOReturnSuccess;
    }
    // IOPresentment asks for the panel's link (0x921) and plane capabilities (0x711) before it presents through the
    // display pipe; refused, it logged "Unable to acquire capabilities ... 0x80e" and WindowServer composited the panel
    // in software. The firmware lit the panel without telling its timing, so the answer carries the CVT reduced-blanking
    // timing of the mode (NullMoth's K5 replies, nvrm-agdc-k5.h).
    if (cmd == NVK5_CMD_LINKCONFIG || cmd == NVK5_CMD_FBCAPEX) {
        struct nvk5_head heads[2];
        uint32_t timing0[NVK5_TIMING_WORDS];
        uint32_t timing1[NVK5_TIMING_WORDS];
        bool online0 = true;
        bool online1 = false;
        panelTimingForFB(gFBs[0], 0u, timing0, &online0);
        heads[0].t = timing0;
        heads[0].tBytes = sizeof timing0;
        const unsigned headCount = (gFBCount >= 2 && gFBs[1] != nullptr && !phxAgdcNoExtEnabled()) ? 2u : 1u;
        if (headCount >= 2u) {
            panelTimingForFB(gFBs[1], 1u, timing1, &online1);
            if (cmd == NVK5_CMD_LINKCONFIG && !online1) {
                heads[1].t = nullptr;
                heads[1].tBytes = 0;
            } else {
                if (cmd == NVK5_CMD_FBCAPEX) {
                    if (!online1) fillExternalCapTiming(timing1);
                    else clampExternalCapTiming(timing1);
                } else if (!online1) {
                    fillExternalCapTiming(timing1);
                }
                heads[1].t = timing1;
                heads[1].tBytes = sizeof timing1;
            }
        }
        int why = 0;
        int32_t idxOut = -1;
        const int res = nvk5_answer_heads(cmd, in, inSize, out, outSize ? *outSize : 0, heads, headCount, &why, &idxOut);
        if (res == NVK5_R_LINK || res == NVK5_R_CAPS) {
            if (OSAddAtomic64(1, &gK5) < 12) AGLOG("command %#x head %d answered (%s)", cmd, idxOut, res == NVK5_R_LINK ? "link config" : "plane scaler");
            return kIOReturnSuccess;
        }
        if (gLogged < 40) { gLogged++; AGLOG("command %#x head %d not answered (result %d, why %#x)", cmd, idxOut, res, why); }
        if (res == NVK5_R_BADARG) return kIOReturnBadArgument;
        if (res == NVK5_R_NOTFOUND) return kIOReturnNotFound;
    }
    OSAddAtomic64(1, &gRefused); gLastRefused = (int)cmd;
    if (gLogged < 40) { gLogged++; AGLOG("command %#x (in %lu bytes) -> Unsupported [%d/40]", cmd, inSize, gLogged); }
    return kIOReturnUnsupported;
}

static PhxDeviceControl *gAgdc = nullptr;
static int gState = 0, gWant = 0;
static thread_call_t gCall = nullptr;
static SInt32 gBusy = 0;

static void dropTargets()
{
    for (unsigned head_idx = 0; head_idx < 2; head_idx++) OSSafeReleaseNULL(gFBs[head_idx]);
    gFBCount = 0;
    gPci = nullptr;
}

static void agdcWork(thread_call_param_t, thread_call_param_t)
{
    OSIncrementAtomic(&gBusy);
    if (gWant == 1 && !gAgdc) do {
        const OSSymbol *name = OSSymbol::withCStringNoCopy("AppleGraphicsDeviceControl");
        const OSMetaClass *base = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
        OSSafeReleaseNULL(name);
        const unsigned baseSize = base ? base->getClassSize() : 0;
        AGLOG("running AppleGraphicsDeviceControl is %#x bytes (header %#lx, room %#lx)", baseSize,
              sizeof(AppleGraphicsDeviceControl), sizeof(PhxDeviceControl));
        if (!baseSize || baseSize > sizeof(PhxDeviceControl)) { gState = -6; AGLOG("base class larger than this object: not creating"); break; }
        OSDictionary *match0 = IOService::serviceMatching("PhxAMDFB");
        IOService *fb0 = match0 ? IOService::copyMatchingService(match0) : nullptr;
        OSSafeReleaseNULL(match0);
        IOService *pciDev = fb0 ? fb0->getProvider() : nullptr;
        if (!fb0 || !OSDynamicCast(IOPCIDevice, pciDev)) { gState = -1; AGLOG("no PhxFB on a PCI device yet"); OSSafeReleaseNULL(fb0); break; }
        gFBs[0] = fb0;
        gFBs[1] = nullptr;
        gFBCount = 1;
        gPci = pciDev;
        if (!phxAgdcNoExtEnabled()) {
            OSDictionary *match1 = IOService::serviceMatching("StrixAMDFBExt");
            IOService *fb1 = match1 ? IOService::copyMatchingService(match1) : nullptr;
            OSSafeReleaseNULL(match1);
            if (fb1 && fb1->getProvider() == pciDev) {
                gFBs[1] = fb1;
                gFBCount = 2;
            } else {
                OSSafeReleaseNULL(fb1);
            }
        }
        PhxDeviceControl *devCtrl = OSTypeAlloc(PhxDeviceControl);
        if (!devCtrl || !devCtrl->init(nullptr)) { gState = -3; AGLOG("alloc/init failed"); OSSafeReleaseNULL(devCtrl); dropTargets(); break; }
        if (!devCtrl->attach(pciDev)) { gState = -4; AGLOG("attach(%s) failed", pciDev->getName()); devCtrl->release(); dropTargets(); break; }
        if (!devCtrl->start(pciDev)) { gState = -5; AGLOG("AppleGraphicsDeviceControl::start failed"); devCtrl->detach(pciDev); devCtrl->release(); dropTargets(); break; }
        gAgdc = devCtrl; gState = 1;
        AGLOG("UP on %s: %u framebuffer slot(s) (fb0=%s, fb1=%s); vendor calls so far %lld",
              pciDev->getName(), gFBCount, gFBs[0]->getName(), gFBs[1] ? gFBs[1]->getName() : "none", gCmds);
    } while (0);
    else if (gWant == 0 && gAgdc) {
        PhxDeviceControl *d = gAgdc; gAgdc = nullptr;
        bool ok = d->terminate(kIOServiceRequired | kIOServiceSynchronous);
        d->release(); dropTargets(); gState = 2;
        AGLOG("terminate -> %d", ok);
    }
    OSDecrementAtomic(&gBusy);
}

static int phxagdc_sysctl SYSCTL_HANDLER_ARGS
{
    int v = gState;
    int err = sysctl_handle_int(oidp, &v, 0, req);
    if (err || !req->newptr) return err;
    if (v != 0 && v != 1) return EINVAL;
    gWant = v;
    if (!gCall) gCall = thread_call_allocate(agdcWork, nullptr);
    if (!gCall) return ENOMEM;
    thread_call_enter(gCall);
    return 0;
}
SYSCTL_PROC(_debug, OID_AUTO, phxagdc, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0, phxagdc_sysctl, "I",
            "write 1 = create the AppleGraphicsDeviceControl that reports PhxFB to WindowServer, 0 = terminate it; reads the state (1 up, <0 failed step)");
SYSCTL_QUAD(_debug, OID_AUTO, phxagdc_cmds, CTLFLAG_RD | CTLFLAG_LOCKED, &gCmds, "AGDC vendor calls received");
SYSCTL_QUAD(_debug, OID_AUTO, phxagdc_fb_replies, CTLFLAG_RD | CTLFLAG_LOCKED, &gFbReplies, "0x980 framebuffer-list replies");
SYSCTL_QUAD(_debug, OID_AUTO, phxagdc_refused, CTLFLAG_RD | CTLFLAG_LOCKED, &gRefused, "AGDC vendor calls answered Unsupported");
SYSCTL_QUAD(_debug, OID_AUTO, phxagdc_k5, CTLFLAG_RD | CTLFLAG_LOCKED, &gK5, "link-config and plane-capability queries answered");
SYSCTL_INT(_debug, OID_AUTO, phxagdc_last_refused, CTLFLAG_RD | CTLFLAG_LOCKED, &gLastRefused, 0, "last AGDC command refused");

// GPUWrangler records each framebuffer's accelerator (the IOAccelIndex IOAcceleratorFamily publishes when it is
// probed) only when it probes the GPU after the PCI device goes quiet. At boot that is before NMXAccel exists, so
// PhxFB stayed "no accelerator" and CoreDisplay composited it in software however the accelerator came up later
// (GPUWranglerGPUGetFramebufferAccelIndex = 0, 2026-10-20). A busy hold on PhxFB keeps the PCI device from going
// quiet; releasing it after the accelerator is up lets the wrangler see it. Write 1 to hold, 0 to release.
// At boot PhxAMDFB starts held, so GPUWrangler publishes the GPU (and WindowServer opens the panel) only after the
// boot daemon has brought the GPU up, started NMXAccel and armed it, and WindowServer composites on the 780M from its
// first start. The daemon releases the hold; a timer releases it anyway so a failed bring-up costs a delay, not a boot.
static IOService *gHoldFB = nullptr;
static int gHold = 0;
static IOLock *gHoldLock = nullptr;
static thread_call_t gHoldTimer = nullptr;
static void holdSet(bool on, const char *why)
{
    if (!gHoldLock || !gHoldFB) return;
    IOLockLock(gHoldLock);
    if (on && !gHold) { gHold = 1; gHoldFB->adjustBusy(1); AGLOG("busy hold on PhxFB (%s): the GPU stays busy", why); }
    else if (!on && gHold) { gHold = 0; gHoldFB->adjustBusy(-1); AGLOG("busy hold released (%s): the GPU may go quiet", why); }
    IOLockUnlock(gHoldLock);
}
static void holdExpired(thread_call_param_t, thread_call_param_t) { holdSet(false, "timeout"); }
void phxHoldInit(IOService *fb, unsigned bootHoldSec)
{
    if (!gHoldLock) gHoldLock = IOLockAlloc();
    gHoldFB = fb;
    if (!bootHoldSec || !gHoldLock) return;
    if (!gHoldTimer) gHoldTimer = thread_call_allocate(holdExpired, nullptr);
    holdSet(true, "boot");
    if (gHoldTimer) {
        uint64_t d; clock_interval_to_deadline(bootHoldSec, kSecondScale, &d);
        thread_call_enter_delayed(gHoldTimer, d);
    }
}
static int phxhold_sysctl SYSCTL_HANDLER_ARGS
{
    int v = gHold;
    int err = sysctl_handle_int(oidp, &v, 0, req);
    if (err || !req->newptr) return err;
    if (!gHoldFB) return ENXIO;
    holdSet(v != 0, "sysctl");
    return 0;
}
SYSCTL_PROC(_debug, OID_AUTO, phxfb_hold, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0, phxhold_sysctl, "I",
            "1 = hold PhxFB busy (GPUWrangler waits), 0 = release it");

static bool gSysctls = false;
void phxAgdcInstall()
{
    if (gSysctls) return;
    sysctl_register_oid(&sysctl__debug_phxagdc); sysctl_register_oid(&sysctl__debug_phxagdc_cmds);
    sysctl_register_oid(&sysctl__debug_phxagdc_fb_replies); sysctl_register_oid(&sysctl__debug_phxagdc_refused);
    sysctl_register_oid(&sysctl__debug_phxagdc_last_refused); sysctl_register_oid(&sysctl__debug_phxagdc_k5);
    sysctl_register_oid(&sysctl__debug_phxfb_hold);
    gSysctls = true;
}

void phxAgdcRemove()
{
    if (!gSysctls) return;
    sysctl_unregister_oid(&sysctl__debug_phxagdc); sysctl_unregister_oid(&sysctl__debug_phxagdc_cmds);
    sysctl_unregister_oid(&sysctl__debug_phxagdc_fb_replies); sysctl_unregister_oid(&sysctl__debug_phxagdc_refused);
    sysctl_unregister_oid(&sysctl__debug_phxagdc_last_refused); sysctl_unregister_oid(&sysctl__debug_phxagdc_k5);
    sysctl_unregister_oid(&sysctl__debug_phxfb_hold);
    if (gHoldTimer) { thread_call_cancel(gHoldTimer); thread_call_free(gHoldTimer); gHoldTimer = nullptr; }
    holdSet(false, "stop");
    gHoldFB = nullptr;
    gSysctls = false;
    if (gCall) {
        thread_call_cancel(gCall);
        for (int i = 0; gBusy && i < 200; i++) IOSleep(10);
        if (!gBusy) { thread_call_free(gCall); gCall = nullptr; }
    }
    if (gAgdc && !gBusy) { gWant = 0; agdcWork(nullptr, nullptr); }
}
