#ifndef STRIX_AMDFB_HPP
#define STRIX_AMDFB_HPP

#include "PhxAMDFB_Layout.h"

class StrixAMDFB;
class StrixAMDFBExt;
struct StrixPipeColorState;
struct StrixPipeColorV1;

// ============================================================================
// StrixBacklightHandler: Native Kernel IODisplayParameterHandler
// ============================================================================
class StrixBacklightHandler : public IODisplayParameterHandler {
    OSDeclareDefaultStructors(StrixBacklightHandler)

private:
    StrixAMDFB *    fOwner;
    IODisplay *     fDisplay;
    UInt32          fCurLevel;      // 0 .. kMaxBrightnessLevel (1024)
    UInt32          fLastLin;       // 1 .. kMaxLinearLevel (65535), restored on dsyp=2
    UInt32          fPowerState;    // 0 = off, 1 = dim, 2 = on
    bool            fUsePowerState; // false when -strixnodsyp boot-arg is set

public:
    static constexpr SInt32 kMaxBrightnessLevel = 1024;
    static constexpr SInt32 kMaxLinearLevel     = 65535;
    static constexpr SInt32 kMinUsableLinearLevel = 237; // 4.00 nits on proportional 0..1107 nit scale
    static constexpr SInt32 kMaxPowerState      = 2;     // kIODisplayPowerStateOn

    bool initWithOwner(StrixAMDFB *owner);
    virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void free(void) APPLE_KEXT_OVERRIDE;

    virtual bool setDisplay(IODisplay *display) APPLE_KEXT_OVERRIDE;
    virtual bool doIntegerSet(OSDictionary *params,
                              const OSSymbol *paramName,
                              UInt32 value) APPLE_KEXT_OVERRIDE;
    virtual bool doDataSet(const OSSymbol *paramName,
                           OSData *value) APPLE_KEXT_OVERRIDE;
    virtual bool doUpdate(void) APPLE_KEXT_OVERRIDE;
};

// ============================================================================
// StrixBacklightDisplay: Guaranteed IOBacklightDisplay fallback (score 2500)
// ============================================================================
class StrixBacklightDisplay : public IOBacklightDisplay {
    OSDeclareDefaultStructors(StrixBacklightDisplay)

public:
    virtual IOService *probe(IOService *provider, SInt32 *score) APPLE_KEXT_OVERRIDE;
    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
};

// ============================================================================
// StrixAMDFB: Full C++ Rewritten & Upgraded IOFramebuffer Driver
// Inherits binary layout (0x308) & OSMetaClass hierarchy from PhxAMDFB
// (so PhxAGDC's serviceMatching("PhxAMDFB") matches natively), while overriding
// 100% of all IOFramebuffer virtual methods with our clean C++ implementation
// so zero hidden ('t') symbols in PhxAccel are ever referenced.
// ============================================================================
class StrixAMDFB : public PhxAMDFB {
    OSDeclareDefaultStructors(StrixAMDFB)

public:
    static constexpr IODisplayModeID kMode120Hz    = 1;
    static constexpr IODisplayModeID kMode60Hz     = 2;
    // 1.1.0: HDR10 twins. Identical detailed timing, dynamicRange = kIODynamicRangeHDR10.
    // CoreDisplay::Display::SupportsHDRMode() looks up the HDR10 twin of the current mode via
    // FindIOModeIDForIODynamicRange(); its presence (plus IOFBTimingRange HDR10 bit and an EDID
    // with ST2084 EOTF) is what makes the "High Dynamic Range" switch appear in Settings.
    static constexpr IODisplayModeID kMode120HzHDR = 3;
    static constexpr IODisplayModeID kMode60HzHDR  = 4;
    static constexpr uint32_t kMaxPrimaryModes = 4;
    static constexpr uint32_t kMaxEdidBytes = 512;

    enum BacklightBackend : uint32_t {
        kBacklightNone = 0,
        kBacklightSamsungMillinits = 1,
        kBacklightVesaAux = 2,
        kBacklightDcnPwm = 3
    };

    inline bool isPrimarySdrMode(IODisplayModeID modeID) const {
        return modeID >= 1 && (uint32_t)modeID <= fPrimaryRateCount;
    }
    inline bool isPrimaryHdrMode(IODisplayModeID modeID) const {
        return fExposeHdr10Twins &&
               (uint32_t)modeID > fPrimaryRateCount &&
               (uint32_t)modeID <= (fPrimaryRateCount * 2U);
    }
    inline bool isValidMode(IODisplayModeID modeID) const {
        return isPrimarySdrMode(modeID) || isPrimaryHdrMode(modeID);
    }

private:
    struct PrimaryModeEntry {
        IODisplayModeID modeID;
        uint32_t        refreshMilliHz;
        uint32_t        hTotal;
        uint32_t        vTotal;
        uint32_t        hSyncOff;
        uint32_t        hSyncWidth;
        uint32_t        vSyncOff;
        uint32_t        vSyncWidth;
        uint32_t        hSyncPos;
        uint32_t        vSyncPos;
        uint64_t        pixelClockHz;
        bool            isGopDefault;
    };

    struct PrimaryEdidTiming {
        uint32_t width;
        uint32_t height;
        uint32_t hTotal;
        uint32_t vTotal;
        uint32_t hSyncOff;
        uint32_t hSyncWidth;
        uint32_t vSyncOff;
        uint32_t vSyncWidth;
        uint32_t hSyncPos;
        uint32_t vSyncPos;
        uint64_t pixelClockHz;
        uint32_t refreshMilliHz;
    };

    IOMemoryMap *           fMmioMap;
    volatile uint32_t *     fMmio;
    IOByteCount             fMmioBytes;
    IOLock *                fHwLock;
    IOService *             fBacklightNub;
    StrixBacklightHandler * fBacklightHandler;
    IODisplayModeID         fCurrentMode;
    uint32_t                fHwHTotal;
    uint32_t                fHwVTotal120;
    uint32_t                fHwVTotal60;
    uint32_t                fOtgControlReg;
    uint32_t                fOtgVertPosReg;
    uint32_t                fCurrentMillinits;
    uint32_t                fSavedSdrMillinits;
    bool                    fXdrOverrideActive;
    bool                    fHdr10Active;      // current mode is an HDR10 twin
    bool                    fHdrSdpActive;     // VPG0 VSC+HDR10 SDP + DP_MSA_MISC=0x40 active
    bool                    fPqPipeActive;     // 1.6.0: Route-B PQ pipe or HDR10 PQ active
    bool                    fExposeHdr10Twins; // false by default (hides Mode 4 HDR toggle; -strixhdr10modes re-enables)
    int                     fHdrToneMapKind;   // 0 = bypass, 2 = HDR10 PQ boost, 3 = SDR fallback, 4 = Route-B always-on PQ
    uint32_t                fCurrentHdrMult;   // DCN CM0_CM_HDR_MULT_COEF (0x04247) FP0.6.12 value
    uint32_t                fNsGainSdr[3];     // Night Shift S2.13 gains in gamma-2.2 domain (for SDR fallback)
    uint32_t                fNsGainLin[3];     // Night Shift S2.13 gains in linear domain (for Route-B CM0 gamut remap)
    IOIndex                 fCurrentDepth;     // 0 = 32-bit ARGB8888, 1 = 30-bit ARGB2101010
    bool                    fEnable30Bit;      // personality key StrixEnable30Bit (default true)
    uint32_t                fScanoutPixFmt;    // last SURFACE_PIXEL_FORMAT we programmed (0 = untouched)

    // 1.5.0: DCN 3.5 hardware cursor (HUBP0 CURSOR0 + DPP0 CNVC_CUR0). The image lives in two 256 KiB slots in the
    // unused tail of PhxBringup's scan-out buffer 0 (carve-out 0x9F00000; a 2880x1800 frame ends at 0x93C6800).
    IOMemoryMap *           fCurMap;           // write-combined CPU view of the two slots
    volatile uint8_t *      fCurKva;
    uint64_t                fCurMc;            // DCN (MC) address of slot 0
    uint8_t *               fCurTmp;           // convertCursorImage target, 256 x 256 x 4
    IOSimpleLock *          fCurLock;          // setCursorState can come from the cursor interrupt path
    uint32_t                fCurW, fCurH, fCurPitch, fCurSlot;
    int32_t                 fCurAdjX, fCurAdjY;   // padding convertCursorImage added left/top of the shape
    int32_t                 fCurX, fCurY;         // last setCursorState position (image top-left, before padding)
    bool                    fCurReady;         // slots mapped, MC base verified
    bool                    fCurProgrammed;    // an image is in the hardware
    bool                    fCurVisible;
    uint8_t                 fCurInitTries;

    static constexpr uint32_t kMaxScaledModes = 32;
    struct ScaledModeEntry {
        IODisplayModeID               modeID;
        uint32_t                      scaledWidth;
        uint32_t                      scaledHeight;
        uint32_t                      refreshHz;
        uint32_t                      refreshMilliHz;
        uint32_t                      primaryIdx;
        uint16_t                      dynamicRange;
        IODetailedTimingInformationV2 timing;
    };
    ScaledModeEntry         fScaledModes[kMaxScaledModes];
    uint32_t                fScaledModeCount;
    ScaledModeEntry         fActiveScaledCopy;
    bool                    fHasActiveScaledCopy;
    bool                    fEnableScaledModes;
    uint32_t                fCurModeWidth;
    uint32_t                fCurModeHeight;
    StrixAMDFBExt *         fExtFb;
    bool                    fNoExt;
    StrixPipeColorState *   fPipeColor;

    uint8_t                 fEdid[kMaxEdidBytes];
    uint32_t                fEdidLen;
    uint16_t                fEdidMfgId;
    uint16_t                fEdidProdCode;
    uint32_t                fEdidBpc;
    uint32_t                fEdidMaxVRate;
    bool                    fEdidSupportsHdr10;
    bool                    fIsSamsungAtna40;
    bool                    fIsBuiltInPanel;
    bool                    fDrrSupported;
    bool                    fUsedStandaloneBase;
    char                    fPanelName[64];
    uint32_t                fImageWidthMm;
    uint32_t                fImageHeightMm;
    BacklightBackend        fBacklightBackend;
    bool                    fVesaAux16Bit;
    uint32_t                fPwmPeriod;
    uint32_t                fPwmBitCnt;
    bool                    fPwmFracEn;
    uint32_t                fPwmMaxActive;
    PrimaryModeEntry        fPrimaryModes[kMaxPrimaryModes];
    uint32_t                fPrimaryRateCount;
    PrimaryEdidTiming       fEdidTimings[16];
    uint32_t                fEdidTimingCount;
    uint32_t                fGopDefaultVTotal;
    uint32_t                fGopMeasuredMilliHz;

public:
    // Lifecycle (chains to exported PhxAMDFB::start / PhxAMDFB::stop)
    virtual IOService *probe(IOService *provider, SInt32 *score) APPLE_KEXT_OVERRIDE;
    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;

    // Complete IOFramebuffer Virtual Table Overrides (zero hidden PhxAMDFB 't' deps)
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
    virtual IOReturn validateDetailedTiming(void *description,
                                            IOByteCount descripSize) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setDetailedTimings(OSArray *array) APPLE_KEXT_OVERRIDE;
    virtual IOItemCount getConnectionCount(void) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setAttributeForConnection(IOIndex connectIndex,
                                               IOSelect attribute,
                                               uintptr_t value) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getAttributeForConnection(IOIndex connectIndex,
                                               IOSelect attribute,
                                               uintptr_t *value) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getAppleSense(IOIndex connectIndex,
                                   UInt32 *senseType,
                                   UInt32 *primary,
                                   UInt32 *extended,
                                   UInt32 *displayType) APPLE_KEXT_OVERRIDE;
    virtual bool hasDDCConnect(IOIndex connectIndex) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getDDCBlock(IOIndex connectIndex, UInt32 blockNumber,
                                 IOSelect blockType, IOOptionBits options,
                                 UInt8 *data, IOByteCount *length) APPLE_KEXT_OVERRIDE;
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
    virtual IOReturn setCursorImage(void *cursorImage) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setCursorState(SInt32 x, SInt32 y, bool visible) APPLE_KEXT_OVERRIDE;

    // Hardware cursor helpers (public for the sysctl handlers)
    void cursorApplyColor(void);       // CNVC mode / degamma ROM / FP scale for the current SDR/HDR state
    void cursorHide(void);
    void cursorReprogram(void);        // after display wake: image registers + position from the cached state
    void cursorStatus(char *buf, size_t len);

    // Hardware helpers
    uint32_t getSavedSdrMillinits(void) const { return fSavedSdrMillinits; }
    bool isHdr10ModeActive(void) const { return fHdr10Active; }
    bool isPqPipeActive(void) const { return fPqPipeActive; }
    bool usesHdrLinearScale(void) const;
    BacklightBackend getBacklightBackend(void) const { return fBacklightBackend; }
    bool isBuiltInPanel(void) const { return fIsBuiltInPanel; }
    bool setPanelMillinits(uint32_t millinits, uint16_t frameTransitions, bool saveAsSdr,
                           uint32_t exactLin = 0xffffffffU, bool allowZero = false);
    bool setXdrPeakMode(bool enable);
    void refreshHdrHardwareState(bool forceReload);
    void wakeRefresh(void);
    IOReturn setPipeColor(const StrixPipeColorV1 *pc);
    void pipeColorReapply(void);
    void pipeColorStatus(char *buf, size_t len);
    void persistSdrMillinits(void);    // 1.5.1: thread call target, writes fSavedSdrMillinits to NVRAM

private:
    inline uint32_t rreg32(uint32_t regIdx) const {
        if (!fMmio || ((IOByteCount)(regIdx + 1) * 4 > fMmioBytes)) return 0xffffffffU;
        return fMmio[regIdx];
    }
    inline void wreg32(uint32_t regIdx, uint32_t val) {
        if (!fMmio || ((IOByteCount)(regIdx + 1) * 4 > fMmioBytes)) return;
        fMmio[regIdx] = val;
    }

    void setupCarveOutAliasIfNeeded(void);
    IOReturn strixVramAlloc(NVRMVramRequest *req);
    IOReturn strixVramFree(NVRMVramRequest *req);
    IOReturn strixRmCall(const OSSymbol *sym, void *arg);
    int  auxXferLocked(uint8_t reqCmd, uint32_t dpcdAddr, const uint8_t *wdata, uint32_t len, uint8_t *rdata);
    int  auxI2cXferLocked(uint8_t reqCmd, uint32_t i2cAddr, const uint8_t *wdata, uint32_t len, uint8_t *rdata, uint32_t *gotLenOut);
    bool dpcdReadLocked(uint32_t dpcdAddr, uint8_t *outBuf, uint32_t len);
    bool dpcdWriteLocked(uint32_t dpcdAddr, const uint8_t *data, uint32_t len);
    bool dpcdWrite6Locked(uint32_t dpcdAddr, const uint8_t data[6]);
    bool readEdidBlockLocked(uint32_t blockIdx, uint8_t outBlock[128]);
    void readPrimaryEdidLocked(void);
    void appendPrimaryEdidTiming(const PrimaryEdidTiming &timingEntry);
    void parsePrimaryEdidDtd(const uint8_t *descPtr);
    void parsePrimaryEdidDisplayId(const uint8_t *blockPtr);
    void parsePrimaryEdid(uint32_t activeWidth, uint32_t activeHeight);
    uint32_t measureOtg0RefreshMilliHz(uint32_t *hTotalOut, uint32_t *vTotalOut);
    void buildPrimaryModeTable(uint32_t activeWidth, uint32_t activeHeight,
                               uint32_t gopHTotal, uint32_t gopVTotal, uint32_t gopMilliHz);
    void detectDisplayCapabilities(void);
    void probeBacklightBackend(void);
    uint32_t maxScaledWidth(void) const;
    uint32_t maxScaledHeight(void) const;
    bool startStandaloneBase(IOService *provider);
    void stopStandaloneBase(IOService *provider);
    void initStandalonePool(void);
    static void standaloneVblFire(void *param0, void *param1);
    bool applyHardwareCscLocked(uint32_t rS213, uint32_t gS213, uint32_t bS213);
    bool applyPqGamutLocked(bool forceSetA);
    bool applyColorLocked(bool forceSetA, bool touchGamcor);
    bool loadGamcorLocked(bool forceRamA, uint32_t *ctrlOut);
    bool pipeColorOwnsGamut(void) const;
    bool switchRefreshModeHardware(IODisplayModeID targetMode);
    void publishTimingRange(void);
    void publishScalerInfo(void);
    const ScaledModeEntry *findScaledMode(IODisplayModeID modeID) const;
    const PrimaryModeEntry *findPrimaryMode(IODisplayModeID modeID) const;
    uint32_t primaryIndexForMode(IODisplayModeID modeID) const;
    uint32_t modeRefreshMilliHz(IODisplayModeID modeID) const;
    bool isAnyValidMode(IODisplayModeID modeID) const;
    bool isModeHdr(IODisplayModeID modeID) const;
    void modeDimensions(IODisplayModeID modeID, uint32_t *wOut, uint32_t *hOut) const;
    bool validateScaledTimingV2(const IODetailedTimingInformationV2 *v2,
                                uint32_t *swOut, uint32_t *shOut,
                                uint32_t *hzOut, uint32_t *milliHzOut, uint32_t *primaryIdxOut) const;
    void applyHdr10SignalState(bool enable);
    bool programHdr10Sdp(bool enable);
    bool programHdrToneMap(int kind);
    IOReturn setScanoutFormat(uint32_t bpc, bool force = false);
    void cleanupStrixResources(void);
    uint32_t readPersistedSdrMillinits(void);
    void scheduleSdrPersist(void);
    bool cursorInit(void);
    void cursorProgramImageLocked(void);
    void cursorProgramPositionLocked(void);
};

class StrixAMDFBExt : public IOFramebuffer {
    OSDeclareDefaultStructors(StrixAMDFBExt)

public:
    static constexpr IODisplayModeID kExtNativeMode      = 1;
    static constexpr uint32_t        kExtMaxPhysModes    = 32;
    static constexpr uint32_t        kExtMaxEdidBytes    = 512;
    static constexpr uint32_t        kExtMaxCandModes    = 64;
    static constexpr uint32_t        kExtMaxScaledModes  = 160;
    static constexpr uint32_t        kExtMaxScaledWidth  = 7680;
    static constexpr uint32_t        kExtMaxScaledHeight = 4320;

private:
    struct ExtPhysModeEntry {
        IODisplayModeID modeID;
        uint32_t        width;
        uint32_t        height;
        uint32_t        refreshMilliHz;
        uint64_t        pixelClockHz;
        uint32_t        hTotal;
        uint32_t        vTotal;
        uint32_t        hSyncOff;
        uint32_t        hSyncWidth;
        uint32_t        vSyncOff;
        uint32_t        vSyncWidth;
        uint32_t        hSyncPos;
        uint32_t        vSyncPos;
        uint32_t        flags;
        bool            isDetailed;
    };

    struct ExtEdidParseState {
        uint32_t         maxWidth;
        uint32_t         maxHeight;
        uint32_t         maxVRateHz;
        uint32_t         maxHRateKhz;
        uint32_t         maxTmdsMhz;
        bool             hasPreferred;
        uint32_t         prefWidth;
        uint32_t         prefHeight;
        uint32_t         prefRefreshMilliHz;
        ExtPhysModeEntry candidates[kExtMaxCandModes];
        uint32_t         candidateCount;
    };

    struct ExtScaledModeEntry {
        IODisplayModeID               modeID;
        IODisplayModeID               physModeID;
        uint32_t                      physWidth;
        uint32_t                      physHeight;
        uint32_t                      physRefreshMilliHz;
        uint32_t                      scaledWidth;
        uint32_t                      scaledHeight;
        IODetailedTimingInformationV2 timing;
    };

    StrixAMDFB *            fPrimary;
    IOPCIDevice *           fPci;
    IOService *             fBringupService;
    uint32_t                fBringupProbeTries;
    IOMemoryMap *           fMmioMap;
    volatile uint32_t *     fMmio;
    IOByteCount             fMmioBytes;
    IOMemoryMap *           fBarMap;
    IOPhysicalAddress       fBar0Phys;
    IOLock *                fStateLock;

    bool                    fOnline;
    volatile uint32_t       fOnlineAtomic;
    uint64_t                fHdmiGeneration;
    uint32_t                fPhysWidth;
    uint32_t                fPhysHeight;
    uint32_t                fRefreshMilliHz;
    uint32_t                fHTotal;
    uint32_t                fVTotal;
    uint32_t                fHSyncOff;
    uint32_t                fHSyncWidth;
    uint32_t                fVSyncOff;
    uint32_t                fVSyncWidth;
    uint32_t                fHSyncPos;
    uint32_t                fVSyncPos;
    uint32_t                fPhysPitchBytes;
    uint32_t                fFbBarOff;
    uint32_t                fEdidLen;
    uint8_t                 fEdid[kExtMaxEdidBytes];
    uint32_t                fImageWidthMm;
    uint32_t                fImageHeightMm;
    volatile uint64_t       fFrameNsAtomic;
    uint32_t                fEdidMaxVRate;
    uint32_t                fEdidMaxHRateKhz;
    uint32_t                fEdidMaxTmdsMhz;
    uint32_t                fHwPhysWidth;
    uint32_t                fHwPhysHeight;
    uint32_t                fHwRefreshMilliHz;
    volatile uint32_t       fModeSwitchingAtomic;
    volatile uint32_t       fVblResetAtomic;
    volatile uint64_t       fSwitchStartAbsAtomic;
    uint32_t                fLastReqSeq;

    IODisplayModeID         fCurrentMode;
    IOIndex                 fCurrentDepth;
    ExtPhysModeEntry        fPhysModes[kExtMaxPhysModes];
    uint32_t                fPhysModeCount;
    ExtScaledModeEntry      fScaledModes[kExtMaxScaledModes];
    uint32_t                fScaledModeCount;
    ExtScaledModeEntry      fActiveScaledCopy;
    bool                    fHasActiveScaledCopy;
    bool                    fEnableScaledModes;

    PhxInterruptSlot        fVblSlots[4];
    PhxInterruptSlot        fConnectSlot;
    thread_t                fVblThread;
    volatile int            fVblThreadExited;
    volatile bool           fStopping;
    char                    fVblWakeEvt;
    uint64_t                fVblNextDeadline;
    int64_t                 fVblTrimNs;
    int64_t                 fVblPhaseUs;
    SInt64                  fVblTicks;
    SInt64                  fVblAdjCount;

public:
    bool initWithPrimary(StrixAMDFB *primaryFb);
    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void free(void) APPLE_KEXT_OVERRIDE;

    virtual IOReturn callPlatformFunction(const OSSymbol *functionName,
                                          bool waitForFunction,
                                          void *param1, void *param2,
                                          void *param3, void *param4) APPLE_KEXT_OVERRIDE;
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
    virtual IOReturn validateDetailedTiming(void *description,
                                            IOByteCount descripSize) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setDetailedTimings(OSArray *array) APPLE_KEXT_OVERRIDE;
    virtual IOItemCount getConnectionCount(void) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setAttributeForConnection(IOIndex connectIndex,
                                               IOSelect attribute,
                                               uintptr_t value) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getAttributeForConnection(IOIndex connectIndex,
                                               IOSelect attribute,
                                               uintptr_t *value) APPLE_KEXT_OVERRIDE;
    virtual bool hasDDCConnect(IOIndex connectIndex) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getDDCBlock(IOIndex connectIndex, UInt32 blockNumber,
                                 IOSelect blockType, IOOptionBits options,
                                 UInt8 *data, IOByteCount *length) APPLE_KEXT_OVERRIDE;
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

    void refreshFromBringup(bool forceConnectNotify);
    void completeModeSwitchFromBringup(void);
    void forceWake(void);
    void formatStatus(char *outBuf, size_t outLen);

private:
    inline uint32_t readMmio32(uint32_t regIdx) const {
        if (!fMmio || ((IOByteCount)(regIdx + 1U) * 4U > fMmioBytes)) return 0xffffffffU;
        return fMmio[regIdx];
    }

    static bool samePhysTiming(uint32_t widthA, uint32_t heightA, uint32_t refreshA,
                               uint32_t widthB, uint32_t heightB, uint32_t refreshB);
    static void makeStandardPhysMode(ExtPhysModeEntry *outMode,
                                     uint32_t widthVal, uint32_t heightVal,
                                     uint32_t refreshMilliHzVal, uint64_t pixelClockVal,
                                     uint32_t hTotalVal, uint32_t vTotalVal,
                                     uint32_t hSyncOffVal, uint32_t hSyncWidthVal,
                                     uint32_t vSyncOffVal, uint32_t vSyncWidthVal,
                                     uint32_t hSyncPosVal, uint32_t vSyncPosVal,
                                     uint32_t flagsVal);
    IOService *ensureBringupService(void);
    void applyOfflineDefaultsLocked(void);
    void parseEdidPhysicalMmLocked(void);
    void appendEdidCandidateLocked(ExtEdidParseState *parseState, const ExtPhysModeEntry &candMode,
                                   bool isDetailed, bool isPreferred) const;
    void appendCtaVicCandidateLocked(ExtEdidParseState *parseState, uint32_t vicCode, bool isNative) const;
    void parseEdidDtdDescriptorLocked(const uint8_t *descPtr, ExtEdidParseState *parseState,
                                      bool markPreferred) const;
    void parseEdidDisplayIdBlockLocked(const uint8_t *blockPtr, ExtEdidParseState *parseState) const;
    void parseEdidCapabilitiesLocked(ExtEdidParseState *parseState) const;
    void rebuildPhysModesLocked(void);
    void publishPhxFbProperties(void);
    void publishRegistryState(void);
    void publishTimingRange(uint32_t physW, uint32_t physH, uint32_t refreshMhz,
                            uint32_t edidMaxV, uint32_t edidMaxHKhz);
    void publishScalerInfo(void);
    bool syncHdmiState(bool notifyChange, bool forceNotify, bool silentSwitchComplete);
    const ExtPhysModeEntry *findPhysModeLocked(IODisplayModeID modeID) const;
    const ExtPhysModeEntry *findPhysModeByGeomLocked(uint32_t widthVal, uint32_t heightVal,
                                                     uint32_t refreshMilliHzVal) const;
    bool hasHigherThan1080pPhysModeLocked(void) const;
    const ExtScaledModeEntry *findScaledModeLocked(IODisplayModeID modeID) const;
    bool isAnyValidModeLocked(IODisplayModeID modeID) const;
    bool validateScaledTimingLocked(const IODetailedTimingInformationV2 *timingV2,
                                    uint32_t *scaledWOut,
                                    uint32_t *scaledHOut,
                                    uint32_t *refreshMilliHzOut,
                                    IODisplayModeID *physModeIDOut) const;
    uint64_t computeLockedFrameNs(uint64_t baseFrameNs, uint64_t lateNs);
    void deliverVblTick(uint64_t nowAbs);
    void runVblLoop(void);
    void cleanupResources(void);

    static void vblThreadEntry(void *paramObj, wait_result_t waitResult);
    static IOReturn wakeGated(OSObject *targetObj, void *arg0, void *arg1, void *arg2, void *arg3);
};

#endif // STRIX_AMDFB_HPP
