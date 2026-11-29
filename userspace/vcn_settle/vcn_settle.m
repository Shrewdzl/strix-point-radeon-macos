#import <CoreFoundation/CoreFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "vcn_settle_payload.h"

typedef struct {
    int decodedCount;
    int errorCount;
    OSStatus lastStatus;
} SettleDecodeStats;

typedef void (*RegisterPluginFn)(void);

static const char *const kStrixPluginPath =
    "/Library/Video/Plug-Ins/StrixVCNDecoder.bundle/Contents/MacOS/StrixVCNDecoder";

static int64_t monotonicNowMs(void) {
    struct timespec nowSpec;
    if (clock_gettime(CLOCK_MONOTONIC, &nowSpec) != 0) {
        return 0;
    }
    return ((int64_t)nowSpec.tv_sec * 1000LL) + ((int64_t)nowSpec.tv_nsec / 1000000LL);
}

static void settleDecodeCallback(
    void *refcon,
    void *sourceFrameRefCon,
    OSStatus decodeStatus,
    VTDecodeInfoFlags infoFlags,
    CVImageBufferRef imageBuffer,
    CMTime presentationTime,
    CMTime presentationDuration) {
    (void)sourceFrameRefCon;
    (void)infoFlags;
    (void)presentationTime;
    (void)presentationDuration;
    SettleDecodeStats *stats = (SettleDecodeStats *)refcon;
    if (decodeStatus == noErr && imageBuffer != NULL) {
        stats->decodedCount++;
    } else {
        stats->errorCount++;
        stats->lastStatus = decodeStatus;
    }
}

static int queryUsingHardwareDecoder(VTDecompressionSessionRef session) {
    CFBooleanRef hwFlag = NULL;
    OSStatus propStatus = VTSessionCopyProperty(
        session,
        kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,
        kCFAllocatorDefault,
        &hwFlag);
    if (propStatus == noErr && hwFlag != NULL) {
        int result = CFBooleanGetValue(hwFlag) ? 1 : 0;
        CFRelease(hwFlag);
        return result;
    }
    return 0;
}

static OSStatus buildH264FormatDescription(CMVideoFormatDescriptionRef *formatOut) {
    CFDataRef avccData = CFDataCreate(
        kCFAllocatorDefault,
        kVcnSettleAvccBytes,
        (CFIndex)kVcnSettleAvccSize);
    if (avccData == NULL) {
        return kCMFormatDescriptionError_AllocationFailed;
    }

    const void *atomKeys[1] = { CFSTR("avcC") };
    const void *atomVals[1] = { avccData };
    CFDictionaryRef atomsDict = CFDictionaryCreate(
        kCFAllocatorDefault,
        atomKeys,
        atomVals,
        1,
        &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);
    CFRelease(avccData);
    if (atomsDict == NULL) {
        return kCMFormatDescriptionError_AllocationFailed;
    }

    const void *extKeys[1] = { kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms };
    const void *extVals[1] = { atomsDict };
    CFDictionaryRef extDict = CFDictionaryCreate(
        kCFAllocatorDefault,
        extKeys,
        extVals,
        1,
        &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);
    CFRelease(atomsDict);
    if (extDict == NULL) {
        return kCMFormatDescriptionError_AllocationFailed;
    }

    OSStatus fmtStatus = CMVideoFormatDescriptionCreate(
        kCFAllocatorDefault,
        kCMVideoCodecType_H264,
        kVcnSettleWidth,
        kVcnSettleHeight,
        extDict,
        formatOut);
    CFRelease(extDict);
    return fmtStatus;
}

static OSStatus createSampleBufferForFrame(
    CMVideoFormatDescriptionRef formatDesc,
    size_t frameIdx,
    CMSampleBufferRef *sampleOut) {
    const uint8_t *frameBytes = kVcnSettleFrames[frameIdx];
    size_t frameSize = kVcnSettleFrameSizes[frameIdx];
    CMBlockBufferRef blockBuf = NULL;
    OSStatus blockStatus = CMBlockBufferCreateWithMemoryBlock(
        kCFAllocatorDefault,
        NULL,
        frameSize,
        kCFAllocatorDefault,
        NULL,
        0,
        frameSize,
        0,
        &blockBuf);
    if (blockStatus != kCMBlockBufferNoErr || blockBuf == NULL) {
        return blockStatus != noErr ? blockStatus : kCMBlockBufferBlockAllocationFailedErr;
    }

    OSStatus copyStatus = CMBlockBufferReplaceDataBytes(
        frameBytes,
        blockBuf,
        0,
        frameSize);
    if (copyStatus != kCMBlockBufferNoErr) {
        CFRelease(blockBuf);
        return copyStatus;
    }

    CMSampleTimingInfo timingInfo;
    timingInfo.duration = CMTimeMake(kVcnSettleFrameDuration, kVcnSettleTimescale);
    timingInfo.presentationTimeStamp = CMTimeMake(
        (int64_t)frameIdx * kVcnSettleFrameDuration,
        kVcnSettleTimescale);
    timingInfo.decodeTimeStamp = kCMTimeInvalid;

    OSStatus sampleStatus = CMSampleBufferCreateReady(
        kCFAllocatorDefault,
        blockBuf,
        formatDesc,
        1,
        1,
        &timingInfo,
        1,
        &frameSize,
        sampleOut);
    CFRelease(blockBuf);
    return sampleStatus;
}

int main(int argc, const char *argv[]) {
    alarm(8);
    int64_t startMs = monotonicNowMs();
    int quietMode = 0;

    for (int argIdx = 1; argIdx < argc; argIdx++) {
        if (strcmp(argv[argIdx], "--quiet") == 0 || strcmp(argv[argIdx], "-q") == 0) {
            quietMode = 1;
        }
    }

    void *pluginHandle = dlopen(kStrixPluginPath, RTLD_NOW | RTLD_LOCAL);
    if (pluginHandle == NULL) {
        if (!quietMode) {
            fprintf(stderr, "vcn_settle: fail stage=dlopen err=%s\n", dlerror());
        }
        return 2;
    }

    void *registerSym = dlsym(pluginHandle, "StrixVCN_RegisterInProcess");
    if (registerSym == NULL) {
        if (!quietMode) {
            fprintf(stderr, "vcn_settle: fail stage=dlsym\n");
        }
        return 3;
    }
    RegisterPluginFn registerPlugin = (RegisterPluginFn)registerSym;
    registerPlugin();

    CMVideoFormatDescriptionRef formatDesc = NULL;
    OSStatus fmtStatus = buildH264FormatDescription(&formatDesc);
    if (fmtStatus != noErr || formatDesc == NULL) {
        if (!quietMode) {
            fprintf(stderr, "vcn_settle: fail stage=format status=%d\n", (int)fmtStatus);
        }
        return 4;
    }

    const void *specKeys[2] = {
        kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder,
        kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder,
    };
    const void *specVals[2] = {
        kCFBooleanTrue,
        kCFBooleanTrue,
    };
    CFDictionaryRef decoderSpec = CFDictionaryCreate(
        kCFAllocatorDefault,
        specKeys,
        specVals,
        2,
        &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);

    int32_t pixelFormatValue = (int32_t)kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    CFNumberRef pixelFormatNumber = CFNumberCreate(
        kCFAllocatorDefault,
        kCFNumberSInt32Type,
        &pixelFormatValue);
    CFDictionaryRef ioSurfaceProps = CFDictionaryCreate(
        kCFAllocatorDefault,
        NULL,
        NULL,
        0,
        &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);

    CFDictionaryRef dstAttrs = NULL;
    if (pixelFormatNumber != NULL && ioSurfaceProps != NULL) {
        const void *dstKeys[2] = {
            kCVPixelBufferPixelFormatTypeKey,
            kCVPixelBufferIOSurfacePropertiesKey,
        };
        const void *dstVals[2] = {
            pixelFormatNumber,
            ioSurfaceProps,
        };
        dstAttrs = CFDictionaryCreate(
            kCFAllocatorDefault,
            dstKeys,
            dstVals,
            2,
            &kCFTypeDictionaryKeyCallBacks,
            &kCFTypeDictionaryValueCallBacks);
    }

    if (pixelFormatNumber != NULL) {
        CFRelease(pixelFormatNumber);
    }
    if (ioSurfaceProps != NULL) {
        CFRelease(ioSurfaceProps);
    }

    if (decoderSpec == NULL || dstAttrs == NULL) {
        if (decoderSpec != NULL) {
            CFRelease(decoderSpec);
        }
        if (dstAttrs != NULL) {
            CFRelease(dstAttrs);
        }
        CFRelease(formatDesc);
        if (!quietMode) {
            fprintf(stderr, "vcn_settle: fail stage=attrs\n");
        }
        return 5;
    }

    SettleDecodeStats decodeStats = { 0, 0, noErr };
    VTDecompressionOutputCallbackRecord callbackRecord = {
        settleDecodeCallback,
        &decodeStats,
    };
    VTDecompressionSessionRef session = NULL;
    OSStatus createStatus = VTDecompressionSessionCreate(
        kCFAllocatorDefault,
        formatDesc,
        decoderSpec,
        dstAttrs,
        &callbackRecord,
        &session);
    CFRelease(decoderSpec);
    CFRelease(dstAttrs);

    if (createStatus != noErr || session == NULL) {
        CFRelease(formatDesc);
        if (!quietMode) {
            fprintf(stderr, "vcn_settle: fail stage=create status=%d\n", (int)createStatus);
        }
        return 6;
    }

    int submitErrors = 0;
    OSStatus lastSubmitStatus = noErr;
    for (size_t frameIdx = 0; frameIdx < kVcnSettleFrameCount; frameIdx++) {
        CMSampleBufferRef sampleBuf = NULL;
        OSStatus sampleStatus = createSampleBufferForFrame(formatDesc, frameIdx, &sampleBuf);
        if (sampleStatus != noErr || sampleBuf == NULL) {
            submitErrors++;
            lastSubmitStatus = sampleStatus;
            break;
        }
        VTDecodeInfoFlags decodeFlags = 0;
        OSStatus decodeStatus = VTDecompressionSessionDecodeFrame(
            session,
            sampleBuf,
            0,
            NULL,
            &decodeFlags);
        CFRelease(sampleBuf);
        if (decodeStatus != noErr) {
            submitErrors++;
            lastSubmitStatus = decodeStatus;
        }
    }

    OSStatus waitStatus = VTDecompressionSessionWaitForAsynchronousFrames(session);
    int usingHw = queryUsingHardwareDecoder(session);
    VTDecompressionSessionInvalidate(session);
    CFRelease(session);
    CFRelease(formatDesc);

    int64_t elapsedMs = monotonicNowMs() - startMs;
    int allOk = (usingHw == 1
        && decodeStats.decodedCount == (int)kVcnSettleFrameCount
        && decodeStats.errorCount == 0
        && submitErrors == 0
        && waitStatus == noErr);

    if (allOk) {
        if (!quietMode) {
            printf(
                "vcn_settle: ok hw=%d frames=%d ms=%lld\n",
                usingHw,
                decodeStats.decodedCount,
                (long long)elapsedMs);
        }
        return 0;
    }

    if (!quietMode) {
        fprintf(
            stderr,
            "vcn_settle: fail hw=%d frames=%d cb_err=%d sub_err=%d wait=%d last_cb=%d last_sub=%d ms=%lld\n",
            usingHw,
            decodeStats.decodedCount,
            decodeStats.errorCount,
            submitErrors,
            (int)waitStatus,
            (int)decodeStats.lastStatus,
            (int)lastSubmitStatus,
            (long long)elapsedMs);
    }
    return 1;
}
