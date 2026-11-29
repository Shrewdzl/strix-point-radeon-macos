#ifndef STRIX_PHXAMDFB_LAYOUT_H
#define STRIX_PHXAMDFB_LAYOUT_H

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOSubMemoryDescriptor.h>
#include <IOKit/IORangeAllocator.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/graphics/IODisplay.h>
#include <IOKit/graphics/IOGraphicsTypes.h>
#include <IOKit/ndrvsupport/IOMacOSVideo.h>
#include <libkern/OSAtomic.h>

// ============================================================================
// 1. Exported bridge symbols in com.luuumi.PhxAccel (shared with NMXAccel/AGDC)
// ============================================================================
extern "C" {
    extern uint64_t gPhxVblLastAbs;
    extern uint64_t gPhxFrameAbs;
    extern volatile uint64_t gPhxVblSeq;
    extern uint64_t gPhxVblLastAbsHead[5];
    extern uint64_t gPhxFrameAbsHead[5];
    extern volatile uint64_t gPhxVblSeqHead[5];
}

extern void phxHoldInit(IOService *fb, unsigned int seconds);
extern void phxAgdcInstall(void);
extern void phxAgdcRemove(void);

// ============================================================================
// 2. Inter-driver structures reconstructed from PhxAMDFB::callPlatformFunction,
//    PhxAMDFB::vramAlloc/vramFree, and PhxAMDFB::rmCall
// ============================================================================

// Passed via callPlatformFunction("nvScanoutInfo" / "nvAllocVram" / "nvFreeVram")
struct NVRMVramRequest {
    uint32_t            version;        // +0x00: must be 2
    uint32_t            _pad04;         // +0x04
    uint64_t            reqSize;        // +0x08: requested allocation bytes
    uint64_t            allocSize;      // +0x10: page-aligned allocated bytes
    IOPhysicalAddress   physAddr;       // +0x18: physical address of buffer/scanout
    void *              virtAddr;       // +0x20: kernel virtual address
    IOMemoryDescriptor *memDesc;        // +0x28: backing IOMemoryDescriptor*
    int64_t             totalOut;       // +0x30: total bytes currently allocated
    uint32_t            width;          // +0x38: scanout width (for nvScanoutInfo)
    uint32_t            height;         // +0x3c: scanout height (for nvScanoutInfo)
    uint32_t            rowBytes;       // +0x40: scanout pitch (for nvScanoutInfo)
    uint32_t            _pad44;         // +0x44
    uint64_t            flags;          // +0x48: reserved/zeroed on alloc
};

// Passed via callPlatformFunction("nvRmHandles")
struct NVRmHandlesReply {
    uint32_t            version;        // +0x00: must be 1
    uint32_t            _pad04;         // +0x04
    IOService *         fbService;      // +0x08: PhxAMDFB instance pointer
    uint32_t            hClient;        // +0x10: 0x50480001 ('PH\0\1')
    uint32_t            hDevice;        // +0x14: 0x50480002 ('PH\0\2')
    uint32_t            hSubDevice;     // +0x18: 0x50480003 ('PH\0\3')
};

// Passed via callPlatformFunction("nvGpuVaAlloc" / "nvGpuVaMap" / "nvGpuVaFree")
struct NVGpuVaRequest {
    uint32_t            version;        // +0x00: must be 1
    uint32_t            flags;          // +0x04: bit 0 = external/skip free
    uint64_t            _reserved08[3]; // +0x08..0x1f
    uint32_t            mapId;          // +0x20: atomic map ID
    uint32_t            allocId;        // +0x24: atomic VA alloc ID
    uint64_t            size;           // +0x28: byte size
    uint64_t            align;          // +0x30: alignment (power of 2, >= 0x1000)
    uint64_t            gpuVa;          // +0x38: allocated GPU VA (base 0x100000000000ULL)
    uint32_t            _pad40;         // +0x40
    uint32_t            status;         // +0x44: 0 = ok, 1 = failed
};

// Interrupt callback slot inside PhxAMDFB (0x18 = 24 bytes)
struct PhxInterruptSlot {
    IOFBInterruptProc   handler;        // +0x00
    OSObject *          target;         // +0x08
    void *              ref;            // +0x10
};

static constexpr uint32_t kPhxHdmiStateVerV1   = 1U;
static constexpr uint32_t kPhxHdmiStateVerV2   = 2U;
static constexpr uint32_t kPhxHdmiStateVer     = kPhxHdmiStateVerV2;
static constexpr uint32_t kPhxHdmiFlagOnline   = (1U << 0);
static constexpr uint32_t kPhxHdmiFlagScdcOk   = (1U << 1);
static constexpr uint32_t kPhxHdmiFlagHubpRdy  = (1U << 2);
static constexpr uint32_t kPhxHdmiFlagHsyncPos = (1U << 3);
static constexpr uint32_t kPhxHdmiFlagVsyncPos = (1U << 4);
static constexpr uint32_t kPhxExtStaticBarOff  = 0x0E000000U;
static constexpr uint64_t kPhxExtApertureBytes = (32ULL << 20);
static constexpr uint64_t kPhxDependentGroupId = 0x5048584600000001ULL;

struct PhxHdmiState {
    uint32_t version;
    uint32_t flags;
    uint32_t width;
    uint32_t height;
    uint32_t refresh_mhz;
    uint32_t h_total;
    uint32_t v_total;
    uint32_t h_sync_off;
    uint32_t h_sync_width;
    uint32_t v_sync_off;
    uint32_t v_sync_width;
    uint32_t pitch_px;
    uint32_t fb_bar_off;
    uint32_t edid_len;
    uint64_t generation;
    uint8_t  edid[512];
};

static_assert(sizeof(PhxHdmiState) == 576, "PhxHdmiState layout must match PhxNativeABI.h");

struct PhxScanPipeCall {
    uint32_t pipeIdx;
    uint64_t staticOff;
};

static constexpr uint32_t kPhxHdmiReqVer           = 1U;
static constexpr uint32_t kPhxHdmiReqOpQuery       = 0U;
static constexpr uint32_t kPhxHdmiReqOpAck         = 1U;
static constexpr uint32_t kPhxHdmiReqOpSet         = 2U;
static constexpr uint32_t kPhxHdmiReqFlagSwitching = (1U << 0);
static constexpr uint32_t kPhxHdmiReqFlagAckOk     = (1U << 1);
static constexpr uint32_t kPhxHdmiReqFlagAckFail   = (1U << 2);

struct PhxHdmiModeReq {
    uint32_t version;
    uint32_t op;
    uint32_t req_seq;
    uint32_t ack_seq;
    uint32_t width;
    uint32_t height;
    uint32_t refresh_mhz;
    uint32_t flags;
};

static_assert(sizeof(PhxHdmiModeReq) == 32, "PhxHdmiModeReq layout must match PhxNativeABI.h");

// ============================================================================
// 3. AMD RDNA 3 / 3.5 (DCN 3.5, Strix Point 880M / Phoenix 780M) Register Offsets
//    All offsets are 32-bit DWORD indices into PCI BAR 5 (0x24) MMIO space.
// ============================================================================
namespace DCN35 {
    // OTG0 Timing & Scanline Position (verified from rdna3_chip_strix_point + Ubuntu 6.17)
    static constexpr uint32_t OTG0_H_TOTAL              = 0x04fea; // [15:0] H_TOTAL - 1 (0x0baf = 2991 -> 2992)
    static constexpr uint32_t OTG0_V_TOTAL              = 0x04fef; // [15:0] V_TOTAL - 1 (0x077f = 1919 -> 120Hz; 0x0eff = 3839 -> 60Hz)
    static constexpr uint32_t OTG0_CONTROL_PHX          = 0x05001; // Phoenix 780M OTG0_OTG_CONTROL
    static constexpr uint32_t OTG0_CONTROL_STX          = 0x05003; // Strix Point 880M OTG0_OTG_CONTROL (bit 0 = MASTER_EN)
    static constexpr uint32_t OTG0_VERT_POS_PHX         = 0x0500c; // Phoenix 780M vertical position
    static constexpr uint32_t OTG0_VERT_POS_STX         = 0x0500d; // Strix Point 880M vertical position / frame counter
    static constexpr uint32_t OTG1_V_TOTAL              = 0x0506f;
    static constexpr uint32_t OTG1_V_BLANK_START_END    = 0x05078;
    static constexpr uint32_t OTG1_CONTROL              = 0x05083;
    static constexpr uint32_t OTG1_STATUS_POSITION      = 0x0508a;

    // 10-bit scan-out (StrixAMDFB 1.2.0). Values from the Linux amdgpu capture.
    static constexpr uint32_t HUBP0_DCSURF_SURFACE_CONFIG = 0x03aa5; // [6:0] SURFACE_PIXEL_FORMAT: 8 = ARGB8888, 10 = ARGB2101010
    static constexpr uint32_t FMT0_FMT_BIT_DEPTH_CONTROL  = 0x04d01; // Linux 10 bpc: 0x0060d100 (spatial dither to 10 bit)
    static constexpr uint32_t SURF_FMT_ARGB8888          = 8;
    static constexpr uint32_t SURF_FMT_ARGB2101010       = 10;
    static constexpr uint32_t FMT_DITHER_10BPC           = 0x0060d100;

    // MPCC0 & MPC_OUT0 12-bit Hardware Color Space Conversion Matrix (Night Shift / Gamma tint)
    static constexpr uint32_t MPCC0_UPDATE_LOCK_SEL     = 0x09005; // 0 = unlock / sync to OTG0 VUPDATE
    static constexpr uint32_t MPC_OUT0_CSC_MODE         = 0x093f1; // 0 = pure bypass (preserves ASUS 3D LUT), 1 = Set A active
    static constexpr uint32_t MPC_OUT0_CSC_C11_C12_A    = 0x093f2; // [15:0] C11 (R->R, S2.13: 0x2000 = 1.0), [31:16] C12
    static constexpr uint32_t MPC_OUT0_CSC_C13_C14_A    = 0x093f3; // [15:0] C13, [31:16] C14 (R offset)
    static constexpr uint32_t MPC_OUT0_CSC_C21_C22_A    = 0x093f4; // [15:0] C21, [31:16] C22 (G->G, S2.13 << 16)
    static constexpr uint32_t MPC_OUT0_CSC_C23_C24_A    = 0x093f5; // [15:0] C23, [31:16] C24 (G offset)
    static constexpr uint32_t MPC_OUT0_CSC_C31_C32_A    = 0x093f6; // [15:0] C31, [31:16] C32
    static constexpr uint32_t MPC_OUT0_CSC_C33_C34_A    = 0x093f7; // [15:0] C33 (B->B, S2.13), [31:16] C34 (B offset)

    // DP_AUX0 Hardware Channel (exact DCN 3.5 offsets verified on Strix Point 880M)
    static constexpr uint32_t DP_AUX0_SW_CONTROL        = 0x05411; // (tx_bytes << 16) | 0x1 (GO)
    static constexpr uint32_t DP_AUX0_ARB_CONTROL       = 0x05412; // 0x10000 = SW_REQ, (val & 0x0c)==0x04 = GRANTED, 0x20000 = DONE
    static constexpr uint32_t DP_AUX0_SW_INT_CONTROL    = 0x05413; // bit 1 (0x2) = SW_DONE_ACK
    static constexpr uint32_t DP_AUX0_SW_STATUS         = 0x05414; // bit 0 = SW_DONE, [28:24] = reply byte count
    static constexpr uint32_t DP_AUX0_SW_DATA           = 0x05416; // FIFO port (0x80000000|(b0<<8) write reset, 0x80000001 read reset)
    static constexpr uint32_t DIG0_DIG_FE_CLK_CNTL      = 0x05554;
    static constexpr uint32_t DIG0_DIG_FE_EN_CNTL       = 0x05555;
    static constexpr uint32_t DP0_DP_PIXEL_FORMAT       = 0x055df;
    static constexpr uint32_t PWRSEQ0_PANEL_PWRSEQ_CNTL = 0x063d4;
    static constexpr uint32_t PWRSEQ0_PANEL_PWRSEQ_STATE = 0x063d5;
    static constexpr uint32_t PWRSEQ0_BL_PWM_CNTL       = 0x063d9;
    static constexpr uint32_t PWRSEQ0_BL_PWM_PERIOD_CNTL = 0x063db;
    static constexpr uint32_t PWRSEQ0_BL_PWM_GRP1_REG_LOCK = 0x063dc;

    // Samsung ATNA40HQ01-0 eDP Luminance Control (VESA / AMD Source-Based Tone Mapping & Millinits)
    static constexpr uint32_t DPCD_SOURCE_BACKLIGHT_NITS = 0x00320; // 4B LE target millinits + 2B LE frame transition count
    static constexpr uint32_t DPCD_EDP_DPCD_REV          = 0x00700;
    static constexpr uint32_t DPCD_EDP_DISPLAY_CONTROL   = 0x00720;
    static constexpr uint32_t DPCD_EDP_BACKLIGHT_MODE_SET = 0x00721;
    static constexpr uint32_t DPCD_EDP_BACKLIGHT_BRIGHTNESS_MSB = 0x00722;
    static constexpr uint32_t DPCD_EDP_BACKLIGHT_BRIGHTNESS_LSB = 0x00723;
    static constexpr uint32_t OLED_MIN_MILLINITS         = 4000;    //   4.0 nits (0.4% safe dark-room floor)
    static constexpr uint32_t OLED_MAX_SDR_MILLINITS     = 496000;  // 496.0 nits (100% factory SDR peak)
    static constexpr uint32_t OLED_MAX_HDR_MILLINITS     = 1107000; // 1107.0 nits (100% factory HDR peak)
    static constexpr uint32_t OLED_DEFAULT_MILLINITS     = 280000;  // 280.0 nits fallback
}

// ============================================================================
// 4. Exact Binary-Compatible Declaration of PhxAMDFB (sizeof == 0x308 == 776)
//    Reconstructed 1:1 from PhxAccel.kext (0x0f5b0 .. 0x12e10)
// ============================================================================
class PhxAMDFB : public IOFramebuffer {
    OSDeclareDefaultStructors(PhxAMDFB)

protected:
    IOPCIDevice *               fPci;               // +0x1d0
    IOMemoryMap *               fBarConsoleMap;     // +0x1d8: WC mapping of BAR scanout surface
    IOMemoryMap *               fAliasRamMap;       // +0x1e0: System RAM carve-out alias mapping
    IOService *                 fBringupService;    // +0x1e8: PhxBringup (build >= 36 for SDMA scanout)
    uint32_t                    fBringupProbeTries; // +0x1f0
    uint32_t                    _pad1f4;            // +0x1f4
    uint64_t                    fScanoutBarOffset;  // +0x1f8: initialized to -1ULL
    uint32_t                    fAliasProbeTries;   // +0x200
    volatile UInt32             fAliasLock;         // +0x204: CAS spin flag
    PhxInterruptSlot            fVblSlots[4];       // +0x208 .. +0x267 (4 * 24 bytes)
    PhxInterruptSlot            fConnectSlot;       // +0x268 .. +0x27f ('dci ' slot)
    thread_call_t               fVblTimer;          // +0x280: kernel high-priority VBL timer
    uint64_t                    fVblNextDeadline;   // +0x288: Mach absolute time of next VBL
    bool                        fStopping;          // +0x290
    bool                        fOtherFbPresent;    // +0x291
    uint8_t                     _pad292[6];         // +0x292 .. +0x297
    IOPhysicalAddress           fConsolePhys;       // +0x298: physical base of UEFI GOP console
    uint32_t                    fWidth;             // +0x2a0: e.g. 2880
    uint32_t                    fHeight;            // +0x2a4: e.g. 1800
    uint32_t                    fRowBytes;          // +0x2a8: e.g. 11520
    uint32_t                    _pad2ac;            // +0x2ac
    uint64_t                    fFrameNs;           // +0x2b0: frame period in ns (8333333 @ 120Hz)
    uint32_t                    fRefreshMilliHz;    // +0x2b8: refresh rate in mHz (120000 @ 120Hz)
    uint32_t                    fHTotal;            // +0x2bc: OTG0 H_TOTAL
    uint32_t                    fVTotal;            // +0x2c0: OTG0 V_TOTAL
    uint32_t                    _pad2c4;            // +0x2c4
    IORangeAllocator *          fGpuVaAllocator;    // +0x2c8: 1TB VA allocator above 0x100000000000ULL
    volatile int64_t            fVramBytesOut;      // +0x2d0: atomic VRAM bytes allocated
    volatile int32_t            fRmHandleSeq;       // +0x2d8: atomic RM handle counter
    uint32_t                    fVramLogCount;      // +0x2dc: log throttle counter (<= 16)
    IOBufferMemoryDescriptor *  fPoolMem;           // +0x2e0: contiguous VRAM backing pool
    IORangeAllocator *          fPoolAllocator;     // +0x2e8: pool sub-range allocator
    void *                      fPoolVirt;          // +0x2f0: kernel virtual base of pool
    IOPhysicalAddress           fPoolPhys;          // +0x2f8: physical base of pool
    uint64_t                    fPoolSize;          // +0x300: total byte size of pool

public:
    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual IOReturn callPlatformFunction(const OSSymbol *functionName,
                                          bool waitForFunction,
                                          void *p1, void *p2,
                                          void *p3, void *p4) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setPowerState(unsigned long powerStateOrdinal,
                                   IOService *whatDevice) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setGammaTable(UInt32 channelCount, UInt32 dataCount,
                                   UInt32 dataWidth, void *data, bool syncToVBL) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setGammaTable(UInt32 channelCount, UInt32 dataCount,
                                   UInt32 dataWidth, void *data) APPLE_KEXT_OVERRIDE;
    virtual bool isConsoleDevice(void) APPLE_KEXT_OVERRIDE;
    virtual IODeviceMemory *getApertureRange(IOPixelAperture aperture) APPLE_KEXT_OVERRIDE;
    virtual IODeviceMemory *getVRAMRange(void) APPLE_KEXT_OVERRIDE;
    virtual IOReturn enableController(void) APPLE_KEXT_OVERRIDE;
    virtual const char *getPixelFormats(void) APPLE_KEXT_OVERRIDE;
    virtual IOItemCount getDisplayModeCount(void) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getDisplayModes(IODisplayModeID *allDisplayModes) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getInformationForDisplayMode(IODisplayModeID displayMode,
                                                  IODisplayModeInformation *info) APPLE_KEXT_OVERRIDE;
    virtual UInt64 getPixelFormatsForDisplayMode(IODisplayModeID displayMode,
                                                 IOIndex depth) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getPixelInformation(IODisplayModeID displayMode, IOIndex depth,
                                         IOPixelAperture aperture,
                                         IOPixelInformation *pixelInfo) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getCurrentDisplayMode(IODisplayModeID *displayMode,
                                           IOIndex *depth) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setDisplayMode(IODisplayModeID displayMode,
                                    IOIndex depth) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setApertureEnable(IOPixelAperture aperture,
                                       IOOptionBits enable) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setStartupDisplayMode(IODisplayModeID displayMode,
                                           IOIndex depth) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getStartupDisplayMode(IODisplayModeID *displayMode,
                                           IOIndex *depth) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setCLUTWithEntries(IOColorEntry *colors, UInt32 index,
                                        UInt32 numEntries, IOOptionBits options) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setAttribute(IOSelect attribute, uintptr_t value) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getAttribute(IOSelect attribute, uintptr_t *value) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getTimingInfoForDisplayMode(IODisplayModeID displayMode,
                                                 IOTimingInformation *info) APPLE_KEXT_OVERRIDE;
    virtual IOItemCount getConnectionCount(void) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setAttributeForConnection(IOIndex connectIndex,
                                               IOSelect attribute,
                                               uintptr_t value) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getAttributeForConnection(IOIndex connectIndex,
                                               IOSelect attribute,
                                               uintptr_t *value) APPLE_KEXT_OVERRIDE;
    virtual IOReturn connectFlags(IOIndex connectIndex,
                                  IODisplayModeID displayMode,
                                  IOOptionBits *flags) APPLE_KEXT_OVERRIDE;
    virtual IOReturn registerForInterruptType(IOSelect interruptType,
                                              IOFBInterruptProc proc,
                                              OSObject *target,
                                              void *ref,
                                              void **interruptRef) APPLE_KEXT_OVERRIDE;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Woverloaded-virtual"
    virtual IOReturn unregisterInterrupt(void *interruptRef) APPLE_KEXT_OVERRIDE;
#pragma clang diagnostic pop
    virtual IOReturn setInterruptState(void *interruptRef, UInt32 state) APPLE_KEXT_OVERRIDE;

protected:
    void poolInit(void);
    void measureRefresh(void);
    static void vblFire(void *param0, void *param1);
    IOReturn vramAlloc(NVRMVramRequest *req);
    IOReturn vramFree(NVRMVramRequest *req);
    IOReturn rmCall(const OSSymbol *sym, void *arg);
};

static_assert(sizeof(IOFramebuffer) == 0x1d0, "IOFramebuffer base size must be 0x1d0");
static_assert(sizeof(PhxAMDFB) == 0x308, "PhxAMDFB total size must match binary 0x308");

#endif // STRIX_PHXAMDFB_LAYOUT_H
