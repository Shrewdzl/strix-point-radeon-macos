#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <IOSurface/IOSurface.h>
#include <VideoToolbox/VideoToolbox.h>
#include <IOKit/IOKitLib.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <immintrin.h>
#include <math.h>
#include <os/log.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

// ============================================================================
// Private CoreMedia / VideoToolbox Plug-In SPI Declarations (macOS 15 x86_64)
// ============================================================================
typedef CFTypeRef CMBaseObjectRef;
typedef uint64_t CMBaseClassID;
typedef CFTypeRef VTVideoDecoderRef;
// kCMVideoCodecType_AV1 ('av01') & kCMVideoCodecType_VP9 ('vp09'); defined locally so older SDKs still build
#define kStrixCodecType_AV1           ((CMVideoCodecType)0x61763031)
#define kStrixCodecType_VP9           ((CMVideoCodecType)0x76703039)
#define kStrixPixelFormat_ARGB2101010 ((OSType)0x6C313072) /* 'l10r' = kCVPixelFormatType_ARGB2101010LEPacked */
typedef CFTypeRef VTDecoderSessionRef;
typedef void *VTDecodeFrameRef;

extern CMBaseClassID VTVideoDecoderGetClassID(void);
extern CMBaseObjectRef VTVideoDecoderGetCMBaseObject(VTVideoDecoderRef decoder);
extern OSStatus CMDerivedObjectCreate(
    CFAllocatorRef allocator,
    const void *vtable,
    CMBaseClassID baseClassID,
    CMBaseObjectRef *objectOut
);
extern void *CMBaseObjectGetDerivedStorage(CMBaseObjectRef obj);

extern OSStatus VTDecoderSessionSetPixelBufferAttributes(
    VTDecoderSessionRef session,
    CFDictionaryRef attributes
);
extern CVPixelBufferPoolRef VTDecoderSessionGetPixelBufferPool(
    VTDecoderSessionRef session
);
extern OSStatus VTDecoderSessionEmitDecodedFrame(
    VTDecoderSessionRef session,
    VTDecodeFrameRef frameRef,
    OSStatus status,
    VTDecodeInfoFlags infoFlags,
    CVPixelBufferRef pixelBuffer
);
extern OSStatus VTRegisterVideoDecoderWithInfo(
    CMVideoCodecType codecType,
    CFDictionaryRef info,
    void *createInstanceFn
);
extern const CFStringRef kVTVideoDecoder_IsHardwareAccelerated;
extern const CFStringRef kVTVideoDecoder_AllowSandboxedDecode;
extern const CFStringRef kVTDecompressionPropertyKey_ThrottleForBackground;

#pragma pack(push, 4)
typedef struct {
    uint32_t version;             // 1
    size_t derivedStorageSize;    // sizeof(void *) = 8
    Boolean (*equal)(CMBaseObjectRef a, CMBaseObjectRef b);
    OSStatus (*invalidate)(CMBaseObjectRef obj);
    OSStatus (*finalize)(CMBaseObjectRef obj);
    CFStringRef (*copyDebugDescription)(CMBaseObjectRef obj);
    OSStatus (*copyProperty)(CMBaseObjectRef obj, CFStringRef key, CFAllocatorRef alloc, void *valOut);
    OSStatus (*setProperty)(CMBaseObjectRef obj, CFStringRef key, CFTypeRef val);
    void *reserved[4];
} StrixCMBaseVTable;

typedef struct {
    uint32_t version;             // 3
    OSStatus (*startSession)(VTVideoDecoderRef dec, VTDecoderSessionRef session, CMVideoFormatDescriptionRef fmt);
    OSStatus (*decodeFrame)(VTVideoDecoderRef dec, VTDecodeFrameRef frameRef, CMSampleBufferRef sbuf, VTDecodeFrameFlags flags, VTDecodeInfoFlags *infoOut);
    OSStatus (*copySupportedProperties)(VTVideoDecoderRef dec, CFDictionaryRef *dictOut);
    void *reserved0;
    void *reserved1;
    Boolean (*canAcceptFormatDescription)(VTVideoDecoderRef dec, CMFormatDescriptionRef fmt);
    OSStatus (*finishDelayedFrames)(VTVideoDecoderRef dec);
    OSStatus (*startTileSession)(VTVideoDecoderRef dec, void *tileSession, CMVideoFormatDescriptionRef fmt);
    void *decodeTile;
    void *finishDelayedTiles;
    void *reserved2;
} StrixVTDecoderVTable;
#pragma pack(pop)

typedef struct {
    uint64_t version;             // 0
    const StrixCMBaseVTable *baseClass;
    const StrixVTDecoderVTable *derivedClass;
} StrixCMClass;

// ============================================================================
// Minimal FFmpeg 8.1 (libavcodec.62 / libavutil.60) C Declarations
// Verified binary offsets for x86_64 StrixArc FFmpeg build:
//   AVCodecContext: extradata=+0x48, extradata_size=+0x50, width=+0x70, height=+0x74, get_format=+0xc0,
//                   hw_frames_ctx=+0x228, hw_device_ctx=+0x230
//   AVHWFramesContext: initial_pool_size=+0x38, width=+0x44, height=+0x48
//   AVPacket:       pts=+0x08, dts=+0x10, data=+0x18, size=+0x20
//   AVFrame:        data[0..7]=+0x00, linesize[0..7]=+0x40, width=+0x68, height=+0x6c, format=+0x74, pts=+0x88
// ============================================================================
typedef struct AVBufferRef AVBufferRef;
typedef struct AVDictionary AVDictionary;
typedef struct AVCodec AVCodec;

extern const AVCodec *avcodec_find_decoder_by_name(const char *name);
extern void *avcodec_alloc_context3(const AVCodec *codec);
extern int avcodec_open2(void *avctx, const AVCodec *codec, AVDictionary **options);
extern void avcodec_free_context(void **avctx);
extern void avcodec_flush_buffers(void *avctx);
extern int avcodec_send_packet(void *avctx, const void *avpkt);
extern int avcodec_receive_frame(void *avctx, void *frame);
extern void *av_packet_alloc(void);
extern int av_new_packet(void *pkt, int size);
extern void av_packet_free(void **pkt);
extern void av_packet_unref(void *pkt);
extern void *av_frame_alloc(void);
extern void av_frame_free(void **frame);
extern void av_frame_unref(void *frame);
extern void *av_mallocz(size_t size);
extern void av_freep(void *ptr);
extern AVBufferRef *av_buffer_create(uint8_t *data, size_t size, void (*free_fn)(void *opaque, uint8_t *data), void *opaque, int flags);
extern AVBufferRef *av_buffer_ref(const AVBufferRef *buf);
extern void av_buffer_unref(AVBufferRef **buf);
extern int av_dict_set(AVDictionary **pm, const char *key, const char *value, int flags);
extern void av_dict_free(AVDictionary **m);
extern int av_hwdevice_find_type_by_name(const char *name);
extern int av_hwdevice_ctx_create(AVBufferRef **device_ctx, int type, const char *device, AVDictionary *opts, int flags);
extern int av_hwframe_transfer_data(void *dst, const void *src, int flags);
extern int av_hwframe_transfer_get_formats(AVBufferRef *hwframe_ctx, int dir, int **formats, int flags);
extern int avcodec_get_hw_frames_parameters(void *avctx, AVBufferRef *device_ref, int hw_pix_fmt, AVBufferRef **out_frames_ref);
extern int av_hwframe_ctx_init(AVBufferRef *ref);
extern int av_get_pix_fmt(const char *name);
extern void av_log_set_level(int level);
extern void *av_frame_clone(const void *src);
extern int avcodec_default_get_buffer2(void *avctx, void *frame, int flags);

#define AV_NOPTS_VAL ((int64_t)0x8000000000000000ULL)
#define STRIX_AVERROR_EXTERNAL (-(int)((uint32_t)'E' | ((uint32_t)'X' << 8) | ((uint32_t)'T' << 16) | ((uint32_t)' ' << 24)))
#define STRIX_VK_QUEUE_VIDEO_DECODE_BIT_KHR 0x00000020u
#define STRIX_VKCAP_QUEUE (1u << 0)
#define STRIX_VKCAP_H264  (1u << 1)
#define STRIX_VKCAP_H265  (1u << 2)
#define STRIX_VKCAP_AV1   (1u << 3)
#define STRIX_VKCAP_VP9   (1u << 4)
#define STRIX_RING_SIZE 24
#define MAX_PENDING_FRAMES 128
#define STRIX_AVCTX_GET_BUFFER2_OFF 0x198
#define STRIX_CAPTURE_MAX 8
#define STRIX_HELD_MAX 32
#define STRIX_TP_HOLD_CAP 17
#define STRIX_LEGACY_WINDOW 32
#define STRIX_STALL_MS 500
#define STRIX_REQ_FMT_MAX 8
#define STRIX_FOURCC_X420 ((OSType)0x78343230)
#define STRIX_FOURCC_XF20 ((OSType)0x78663230)

enum {
    STRIX_STAT_DIRECT_SESSIONS = 0,
    STRIX_STAT_LEGACY_SESSIONS,
    STRIX_STAT_DIRECT_EMITS,
    STRIX_STAT_TP_EMITS,
    STRIX_STAT_NOPIC_DROPS,
    STRIX_STAT_WINDOW_DROPS,
    STRIX_STAT_TIMEOUT_DROPS,
    STRIX_STAT_TIMEOUT_EMITS,
    STRIX_STAT_TP_FORCED_EMITS,
    STRIX_STAT_RANGE_CONV_FRAMES,
    STRIX_STAT_RANGE_CONV_NS,
    STRIX_STAT_REQ_FMT_MATCH,
    STRIX_STAT_REQ_FMT_CONVERT,
    STRIX_STAT_REQ_FMT_UNSUPPORTED,
    STRIX_STAT_CAPTURE_EXTRA,
    STRIX_STAT_FIELD_DEFER,
    STRIX_STAT_XFER_FAIL,
    STRIX_STAT_COUNT
};

static _Atomic uint64_t g_strix_stats[STRIX_STAT_COUNT];

static inline void strix_stat_add(int stat_idx, uint64_t amount) {
    atomic_fetch_add_explicit(&g_strix_stats[stat_idx], amount, memory_order_relaxed);
}

static inline uint64_t strix_now_ns(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

__attribute__((visibility("default")))
int StrixVCN_CopyStats(uint64_t *out_values, int max_count) {
    if (out_values) {
        for (int stat_idx = 0; stat_idx < max_count && stat_idx < STRIX_STAT_COUNT; stat_idx++) {
            out_values[stat_idx] = atomic_load_explicit(&g_strix_stats[stat_idx], memory_order_relaxed);
        }
    }
    return STRIX_STAT_COUNT;
}

typedef void *(*StrixVkGetInstanceProcAddrFn)(void *instance, const char *name);
typedef struct {
    uint32_t queueFlags;
    uint32_t queueCount;
    uint32_t timestampValidBits;
    uint32_t minImageTransferGranularity[3];
} StrixVkQueueFamilyProperties;
typedef struct {
    char extensionName[256];
    uint32_t specVersion;
} StrixVkExtensionProperties;
typedef void (*StrixVkGetPhysDevQFPropsFn)(void *physDev, uint32_t *count, StrixVkQueueFamilyProperties *props);
typedef int32_t (*StrixVkEnumDevExtPropsFn)(void *physDev, const char *layerName, uint32_t *count, StrixVkExtensionProperties *props);

typedef struct StrixAlignedRing {
    _Atomic int refcount;
    int w;
    int h;
    OSType fmt;
    uint32_t cursor;
    IOSurfaceRef surf[STRIX_RING_SIZE];
    _Atomic int in_flight[STRIX_RING_SIZE];
} StrixAlignedRing;

typedef struct {
    StrixAlignedRing *ring;
    int slot;
} StrixSlotToken;

// ============================================================================
// Global Shared Vulkan VCN Device Singleton
// ============================================================================
static pthread_once_t g_static_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_vcn_lock = PTHREAD_MUTEX_INITIALIZER;
static AVBufferRef *g_vk_dev = NULL;
static int g_vk_refcount = 0;
static uint32_t g_vk_decode_caps = 0;
static _Atomic int g_saw_gvax_on = 0;
static _Atomic int *g_active_hw_reject = NULL;
static int g_fmt_vulkan = -1;
static int g_fmt_nv12 = -1;
static int g_fmt_p010le = -1;
static int g_fmt_yuv420p = -1;
static int g_fmt_yuv420p10le = -1;
static CFDictionaryRef g_supported_props = NULL;

static int query_nmx_gvax_decode(void) {
    io_service_t nmx = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("NMXAccel"));
    if (!nmx) return -1;
    CFTypeRef prop = IORegistryEntryCreateCFProperty(nmx, CFSTR("IOGVAXDecode"), kCFAllocatorDefault, 0);
    IOObjectRelease(nmx);
    if (!prop) return 0;
    int val = 0;
    if (CFGetTypeID(prop) == CFNumberGetTypeID()) {
        CFNumberGetValue((CFNumberRef)prop, kCFNumberIntType, &val);
    }
    CFRelease(prop);
    if (val != 0) {
        atomic_store(&g_saw_gvax_on, 1);
        return 1;
    }
    return 0;
}

static Boolean check_phx_vcn_up(void) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PhxBringup"));
    if (svc) {
        CFTypeRef hung = IORegistryEntryCreateCFProperty(svc, CFSTR("phx-vcn-hung"), kCFAllocatorDefault, 0);
        if (hung) {
            int hval = 0;
            if (CFGetTypeID(hung) == CFNumberGetTypeID()) {
                CFNumberGetValue((CFNumberRef)hung, kCFNumberIntType, &hval);
            }
            CFRelease(hung);
            if (hval != 0) {
                IOObjectRelease(svc);
                return false;
            }
        }
        CFTypeRef prop = IORegistryEntryCreateCFProperty(svc, CFSTR("phx-vcn"), kCFAllocatorDefault, 0);
        IOObjectRelease(svc);
        if (prop) {
            int val = 0;
            if (CFGetTypeID(prop) == CFNumberGetTypeID()) {
                CFNumberGetValue((CFNumberRef)prop, kCFNumberIntType, &val);
            }
            CFRelease(prop);
            return (val == 1);
        }
    }

    int gvax = query_nmx_gvax_decode();
    if (gvax == 1) return true;
    if (gvax == 0 && atomic_load(&g_saw_gvax_on) != 0) {
        return false;
    }
    return (!svc || getenv("RADV_DARWIN_PROXY") != NULL);
}

static uint32_t codec_required_vkcap(CMVideoCodecType codec_type) {
    if (codec_type == kCMVideoCodecType_H264) return STRIX_VKCAP_QUEUE | STRIX_VKCAP_H264;
    if (codec_type == kStrixCodecType_AV1) return STRIX_VKCAP_QUEUE | STRIX_VKCAP_AV1;
    if (codec_type == kStrixCodecType_VP9) return STRIX_VKCAP_QUEUE | STRIX_VKCAP_VP9;
    return STRIX_VKCAP_QUEUE | STRIX_VKCAP_H265;
}

static uint32_t probe_vulkan_decode_caps(AVBufferRef *vk_dev, int vk_type) {
    if (!vk_dev) return 0;
    uint8_t *dev_ctx = *(uint8_t **)((uint8_t *)vk_dev + 8);
    if (!dev_ctx) return 0;
    int dtype = *(int *)(dev_ctx + 0x08);
    if (dtype != vk_type) return 0;
    uint8_t *vk_ctx = *(uint8_t **)(dev_ctx + 0x10);
    if (!vk_ctx) return 0;

    StrixVkGetInstanceProcAddrFn gpa = *(StrixVkGetInstanceProcAddrFn *)(vk_ctx + 0x08);
    void *inst = *(void **)(vk_ctx + 0x10);
    void *phys = *(void **)(vk_ctx + 0x18);
    if (!gpa || !inst || !phys) return 0;

    StrixVkGetPhysDevQFPropsFn get_qf =
        (StrixVkGetPhysDevQFPropsFn)gpa(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    StrixVkEnumDevExtPropsFn enum_ext =
        (StrixVkEnumDevExtPropsFn)gpa(inst, "vkEnumerateDeviceExtensionProperties");
    if (!get_qf || !enum_ext) return 0;

    uint32_t qcount = 0;
    get_qf(phys, &qcount, NULL);
    if (qcount == 0 || qcount > 64) return 0;
    StrixVkQueueFamilyProperties *qprops =
        (StrixVkQueueFamilyProperties *)calloc(qcount, sizeof(*qprops));
    if (!qprops) return 0;
    get_qf(phys, &qcount, qprops);
    Boolean has_decode_queue = false;
    for (uint32_t idx = 0; idx < qcount; idx++) {
        if (qprops[idx].queueCount > 0 &&
            (qprops[idx].queueFlags & STRIX_VK_QUEUE_VIDEO_DECODE_BIT_KHR) != 0) {
            has_decode_queue = true;
            break;
        }
    }
    free(qprops);
    if (!has_decode_queue) return 0;

    uint32_t ecount = 0;
    if (enum_ext(phys, NULL, &ecount, NULL) != 0 || ecount == 0 || ecount > 2048) return 0;
    StrixVkExtensionProperties *eprops =
        (StrixVkExtensionProperties *)calloc(ecount, sizeof(*eprops));
    if (!eprops) return 0;
    uint32_t caps = 0;
    Boolean has_decode_ext = false;
    if (enum_ext(phys, NULL, &ecount, eprops) == 0) {
        for (uint32_t idx = 0; idx < ecount; idx++) {
            const char *name = eprops[idx].extensionName;
            if (strcmp(name, "VK_KHR_video_decode_queue") == 0) {
                has_decode_ext = true;
            } else if (strcmp(name, "VK_KHR_video_decode_h264") == 0) {
                caps |= STRIX_VKCAP_H264;
            } else if (strcmp(name, "VK_KHR_video_decode_h265") == 0) {
                caps |= STRIX_VKCAP_H265;
            } else if (strcmp(name, "VK_KHR_video_decode_av1") == 0) {
                caps |= STRIX_VKCAP_AV1;
            } else if (strcmp(name, "VK_KHR_video_decode_vp9") == 0) {
                caps |= STRIX_VKCAP_VP9;
            }
        }
    }
    free(eprops);
    if (!has_decode_ext) return 0;
    return caps | STRIX_VKCAP_QUEUE;
}

static void init_static_once(void) {
    av_log_set_level(16); // AV_LOG_ERROR
    g_fmt_vulkan = av_get_pix_fmt("vulkan");
    g_fmt_nv12 = av_get_pix_fmt("nv12");
    g_fmt_p010le = av_get_pix_fmt("p010le");
    g_fmt_yuv420p = av_get_pix_fmt("yuv420p");
    g_fmt_yuv420p10le = av_get_pix_fmt("yuv420p10le");

    CFDictionaryRef empty = CFDictionaryCreate(
        kCFAllocatorDefault, NULL, NULL, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks
    );
    if (empty) {
        const void *keys[4] = {
            kVTDecompressionPropertyKey_RealTime,
            kVTDecompressionPropertyKey_ThreadCount,
            kVTDecompressionPropertyKey_ThrottleForBackground,
            kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder
        };
        const void *vals[4] = { empty, empty, empty, empty };
        g_supported_props = CFDictionaryCreate(
            kCFAllocatorDefault, keys, vals, 4,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks
        );
        CFRelease(empty);
    }
}

static void invalidate_vulkan_device_cache(void) {
    pthread_mutex_lock(&g_vcn_lock);
    if (g_vk_dev) {
        av_buffer_unref(&g_vk_dev);
        g_vk_dev = NULL;
    }
    g_vk_decode_caps = 0;
    pthread_mutex_unlock(&g_vcn_lock);
}

static AVBufferRef *acquire_vulkan_device(CMVideoCodecType codec_type) {
    if (!check_phx_vcn_up()) return NULL;
    pthread_once(&g_static_once, init_static_once);

    uint32_t need_caps = codec_required_vkcap(codec_type);
    pthread_mutex_lock(&g_vcn_lock);
    if (!g_vk_dev) {
        int vk_type = av_hwdevice_find_type_by_name("vulkan");
        if (vk_type > 0) {
            AVDictionary *opts = NULL;
            av_dict_set(&opts, "avoid_host_import", "1", 0);
            if (av_hwdevice_ctx_create(&g_vk_dev, vk_type, "0", opts, 0) < 0) {
                g_vk_dev = NULL;
                g_vk_decode_caps = 0;
            } else {
                g_vk_decode_caps = probe_vulkan_decode_caps(g_vk_dev, vk_type);
                if ((g_vk_decode_caps & STRIX_VKCAP_QUEUE) == 0) {
                    av_buffer_unref(&g_vk_dev);
                    g_vk_dev = NULL;
                    g_vk_decode_caps = 0;
                }
            }
            av_dict_free(&opts);
        }
    }
    AVBufferRef *ret = NULL;
    if (g_vk_dev && (g_vk_decode_caps & need_caps) == need_caps) {
        ret = av_buffer_ref(g_vk_dev);
        if (ret) g_vk_refcount++;
    }
    pthread_mutex_unlock(&g_vcn_lock);
    return ret;
}

static void release_vulkan_device(void) {
    pthread_mutex_lock(&g_vcn_lock);
    if (g_vk_refcount > 0) {
        g_vk_refcount--;
        if (g_vk_refcount == 0 && g_vk_dev) {
            av_buffer_unref(&g_vk_dev);
            g_vk_dev = NULL;
            g_vk_decode_caps = 0;
        }
    }
    pthread_mutex_unlock(&g_vcn_lock);
}

static int strix_get_format_hw_only(void *avctx, const int *fmts) {
    (void)avctx;
    for (const int *fmt_ptr = fmts; *fmt_ptr != -1; fmt_ptr++) {
        if (*fmt_ptr == g_fmt_vulkan) return g_fmt_vulkan;
    }
    if (g_active_hw_reject) atomic_store(g_active_hw_reject, 1);
    return -1;
}

// VP9 output frames are allocated 64-aligned (width and height). On VCN 4.0.5 RADV only offers distinct
// DPB/output images; the DPB is 64-aligned (pitch 192 for a 160-wide stream) while FFmpeg sizes the output
// pool to coded_width (pitch 160). VP9 profile 2 inter frames then read their references wrongly from the
// second 8-row tile band on whenever width % 64 is 1..32 (854x480, 160x90 ...); 8-bit tolerates the
// mismatch. Equal pitches make every libvpx 10-bit vector bit-exact (vp9conf, 2026-11-14).
// Frames still carry the coded width/height, so transfers and pixel buffers keep the real size.
static int strix_get_format_vp9(void *avctx, const int *fmts) {
    for (const int *p = fmts; *p != -1; p++) {
        if (*p != g_fmt_vulkan) continue;
        AVBufferRef *dev = *(AVBufferRef **)((uint8_t *)avctx + 0x230);
        AVBufferRef **slot = (AVBufferRef **)((uint8_t *)avctx + 0x228);
        AVBufferRef *ref = NULL;
        if (!dev || avcodec_get_hw_frames_parameters(avctx, dev, g_fmt_vulkan, &ref) < 0 || !ref) break;
        uint8_t *fc = *(uint8_t **)((uint8_t *)ref + 8);
        int *pool = (int *)(fc + 0x38), *w = (int *)(fc + 0x44), *h = (int *)(fc + 0x48);
        *w = (*w + 63) & ~63;
        *h = (*h + 63) & ~63;
        if (*pool) *pool += 3;
        if (av_hwframe_ctx_init(ref) < 0) {
            av_buffer_unref(&ref);
            break;
        }
        av_buffer_unref(slot);
        *slot = ref;
        return g_fmt_vulkan;
    }
    if (g_active_hw_reject) atomic_store(g_active_hw_reject, 1);
    return -1;
}

// ============================================================================
// Per-Session Decoder Context
// ============================================================================
typedef struct {
    int in_use;
    int do_not_display;
    int64_t pts_key;
    uint64_t seq;
    VTDecodeFrameRef frameRef;
} PendingFrame;

typedef struct {
    int in_use;
    VTDecodeFrameRef frameRef;
    CVPixelBufferRef pixel_buffer;
    int64_t pts_key;
    uint64_t seq;
} HeldFrame;

typedef struct {
    pthread_mutex_t mutex;
    CMVideoCodecType codec_type; // 'avc1', 'hvc1', 'hev1'
    VTDecoderSessionRef session;
    CMVideoFormatDescriptionRef format_desc;
    CFDataRef extradata_cf;

    uint8_t *avctx;
    uint8_t *pkt;
    uint8_t *hw_frame;
    uint8_t *sw_frame;

    int width;
    int height;
    Boolean full_range;
    Boolean is_10bit;
    Boolean is_bt2020;
    Boolean has_vk_ref;
    OSType pool_pix_fmt;
    int32_t pool_w;
    int32_t pool_h;

    // Reusable 4K-page-aligned host transfer buffer (avoids 30-60 mmap/munmap + page-faults/s)
    uint8_t *scratch_buf;
    size_t scratch_cap;

    // Ref-counted 24-slot 4096B-page-aligned bi-planar IOSurface ring with exact CVPixelBuffer
    // release tracking (prevents reusing a surface while still queued in Chrome's VideoRenderer/Dawn!)
    StrixAlignedRing *aligned_ring;

    Boolean real_time;
    Boolean throttle_bg;
    int32_t thread_count;
    _Atomic int hw_format_rejected;
    _Atomic int hw_broken;
    _Atomic int hw_session_active;
    int consec_xfer_errors;

    uint64_t next_seq;
    int64_t last_order_ts;
    Boolean has_last_ts;
    int64_t max_seen_pts;
    Boolean has_last_pts;
    Boolean temporal_processing;
    Boolean first_frame_seen;
    int nal_length_size;
    PendingFrame pending[MAX_PENDING_FRAMES];

    _Atomic int refcount;
    Boolean dead;
    Boolean direct_mode;
    Boolean field_defer;
    int capture_count;
    uint8_t *capture_frames[STRIX_CAPTURE_MAX];
    Boolean open_valid;
    uint8_t *open_frame;
    VTDecodeFrameRef open_ref;
    int open_dnd;
    int64_t open_pts;
    uint64_t open_seq;
    HeldFrame held[STRIX_HELD_MAX];
    Boolean out_seen;
    int64_t out_max_pts;
    Boolean req_fmt_loaded;
    int req_fmt_count;
    OSType req_fmts[STRIX_REQ_FMT_MAX];
    int lut_key;
    uint16_t lut_luma[1024];
    uint16_t lut_chroma[1024];
    uint64_t last_activity_ns;
    VTDecodeInfoFlags last_base_info;
    dispatch_source_t watchdog;
    Boolean watchdog_armed;
} StrixDecoderCtx;

static void *g_active_capture = NULL;

static void strix_capture_append(StrixDecoderCtx *ctx, void *frame) {
    uint8_t *clone = (uint8_t *)av_frame_clone(frame);
    if (!clone) return;
    if (ctx->capture_count < STRIX_CAPTURE_MAX) {
        ctx->capture_frames[ctx->capture_count++] = clone;
        return;
    }
    strix_stat_add(STRIX_STAT_CAPTURE_EXTRA, 1);
    if (ctx->codec_type == kCMVideoCodecType_H264) {
        av_frame_free((void **)&ctx->capture_frames[STRIX_CAPTURE_MAX - 1]);
        ctx->capture_frames[STRIX_CAPTURE_MAX - 1] = clone;
    } else {
        av_frame_free((void **)&clone);
    }
}

static int strix_capture_get_buffer2(void *avctx, void *frame, int flags) {
    int rc = avcodec_default_get_buffer2(avctx, frame, flags);
    if (rc >= 0 && g_active_capture) {
        strix_capture_append((StrixDecoderCtx *)g_active_capture, frame);
    }
    return rc;
}

static void strix_capture_clear(StrixDecoderCtx *ctx) {
    for (int cap_idx = 0; cap_idx < STRIX_CAPTURE_MAX; cap_idx++) {
        if (ctx->capture_frames[cap_idx]) {
            av_frame_free((void **)&ctx->capture_frames[cap_idx]);
        }
    }
    ctx->capture_count = 0;
}

static uint8_t *strix_capture_take_current(StrixDecoderCtx *ctx) {
    if (ctx->capture_count <= 0) {
        ctx->capture_count = 0;
        return NULL;
    }
    int pick_idx = (ctx->codec_type == kCMVideoCodecType_H264) ? ctx->capture_count - 1 : 0;
    uint8_t *chosen = ctx->capture_frames[pick_idx];
    ctx->capture_frames[pick_idx] = NULL;
    if (ctx->capture_count > 1) {
        strix_stat_add(STRIX_STAT_CAPTURE_EXTRA, (uint64_t)(ctx->capture_count - 1));
    }
    strix_capture_clear(ctx);
    return chosen;
}

static int strix_held_count(const StrixDecoderCtx *ctx) {
    int count = 0;
    for (int held_idx = 0; held_idx < STRIX_HELD_MAX; held_idx++) {
        if (ctx->held[held_idx].in_use) count++;
    }
    return count;
}

static int strix_held_min_index(const StrixDecoderCtx *ctx) {
    int best = -1;
    for (int held_idx = 0; held_idx < STRIX_HELD_MAX; held_idx++) {
        const HeldFrame *entry = &ctx->held[held_idx];
        if (!entry->in_use) continue;
        if (best < 0 || entry->pts_key < ctx->held[best].pts_key ||
            (entry->pts_key == ctx->held[best].pts_key && entry->seq < ctx->held[best].seq)) {
            best = held_idx;
        }
    }
    return best;
}

static void strix_held_emit_index(StrixDecoderCtx *ctx, int held_idx, VTDecodeInfoFlags base_info) {
    HeldFrame *entry = &ctx->held[held_idx];
    VTDecodeFrameRef fref = entry->frameRef;
    CVPixelBufferRef pixel_buffer = entry->pixel_buffer;
    entry->in_use = 0;
    entry->frameRef = NULL;
    entry->pixel_buffer = NULL;
    if (ctx->session && fref) {
        if (pixel_buffer) {
            VTDecoderSessionEmitDecodedFrame(ctx->session, fref, noErr, base_info, pixel_buffer);
        } else {
            VTDecoderSessionEmitDecodedFrame(ctx->session, fref, noErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
        }
    }
    if (pixel_buffer) CFRelease(pixel_buffer);
    strix_stat_add(STRIX_STAT_TP_EMITS, 1);
}

static void strix_held_emit_upto(StrixDecoderCtx *ctx, int64_t limit_pts, VTDecodeInfoFlags base_info) {
    while (1) {
        int min_idx = strix_held_min_index(ctx);
        if (min_idx < 0 || ctx->held[min_idx].pts_key > limit_pts) break;
        strix_held_emit_index(ctx, min_idx, base_info);
    }
}

static void strix_held_emit_all(StrixDecoderCtx *ctx, VTDecodeInfoFlags base_info) {
    while (1) {
        int min_idx = strix_held_min_index(ctx);
        if (min_idx < 0) break;
        strix_held_emit_index(ctx, min_idx, base_info);
    }
}

static void strix_held_fail_all(StrixDecoderCtx *ctx, OSStatus err, VTDecodeInfoFlags base_info) {
    for (int held_idx = 0; held_idx < STRIX_HELD_MAX; held_idx++) {
        HeldFrame *entry = &ctx->held[held_idx];
        if (!entry->in_use) continue;
        VTDecodeFrameRef fref = entry->frameRef;
        CVPixelBufferRef pixel_buffer = entry->pixel_buffer;
        entry->in_use = 0;
        entry->frameRef = NULL;
        entry->pixel_buffer = NULL;
        if (pixel_buffer) CFRelease(pixel_buffer);
        if (ctx->session && fref) {
            VTDecoderSessionEmitDecodedFrame(ctx->session, fref, err, kVTDecodeInfo_FrameDropped | base_info, NULL);
        }
    }
}

static void strix_held_insert(StrixDecoderCtx *ctx, VTDecodeFrameRef fref, CVPixelBufferRef pixel_buffer,
                              int64_t pts_key, uint64_t seq, VTDecodeInfoFlags base_info) {
    int free_idx = -1;
    for (int held_idx = 0; held_idx < STRIX_HELD_MAX; held_idx++) {
        if (!ctx->held[held_idx].in_use) {
            free_idx = held_idx;
            break;
        }
    }
    if (free_idx < 0) {
        free_idx = strix_held_min_index(ctx);
        strix_held_emit_index(ctx, free_idx, base_info);
        strix_stat_add(STRIX_STAT_TP_FORCED_EMITS, 1);
    }
    HeldFrame *entry = &ctx->held[free_idx];
    entry->in_use = 1;
    entry->frameRef = fref;
    entry->pixel_buffer = pixel_buffer;
    entry->pts_key = pts_key;
    entry->seq = seq;
}

static void strix_open_discard(StrixDecoderCtx *ctx, OSStatus err, VTDecodeInfoFlags base_info) {
    if (!ctx->open_valid) return;
    VTDecodeFrameRef fref = ctx->open_ref;
    if (ctx->open_frame) av_frame_free((void **)&ctx->open_frame);
    ctx->open_valid = false;
    ctx->open_ref = NULL;
    if (ctx->session && fref) {
        VTDecoderSessionEmitDecodedFrame(ctx->session, fref, err, kVTDecodeInfo_FrameDropped | base_info, NULL);
    }
}

typedef CFDictionaryRef (*StrixGetDestAttrsFn)(VTDecoderSessionRef session);

static void strix_append_requested_format(StrixDecoderCtx *ctx, CFTypeRef fmt_val) {
    if (!fmt_val || CFGetTypeID(fmt_val) != CFNumberGetTypeID() || ctx->req_fmt_count >= STRIX_REQ_FMT_MAX) return;
    int64_t fmt_num = 0;
    if (CFNumberGetValue((CFNumberRef)fmt_val, kCFNumberSInt64Type, &fmt_num)) {
        ctx->req_fmts[ctx->req_fmt_count++] = (OSType)(uint32_t)fmt_num;
    }
}

static void strix_load_requested_formats(StrixDecoderCtx *ctx) {
    static StrixGetDestAttrsFn get_dest_fn = NULL;
    static dispatch_once_t get_dest_once;
    dispatch_once(&get_dest_once, ^{
        get_dest_fn = (StrixGetDestAttrsFn)dlsym(RTLD_DEFAULT, "VTDecoderSessionGetDestinationPixelBufferAttributes");
    });
    ctx->req_fmt_loaded = true;
    ctx->req_fmt_count = 0;
    if (!get_dest_fn || !ctx->session) return;
    CFDictionaryRef dest_attrs = get_dest_fn(ctx->session);
    if (!dest_attrs || CFGetTypeID(dest_attrs) != CFDictionaryGetTypeID()) return;
    CFTypeRef fmt_val = CFDictionaryGetValue(dest_attrs, kCVPixelBufferPixelFormatTypeKey);
    if (!fmt_val) return;
    if (CFGetTypeID(fmt_val) == CFArrayGetTypeID()) {
        CFIndex fmt_total = CFArrayGetCount((CFArrayRef)fmt_val);
        for (CFIndex fmt_idx = 0; fmt_idx < fmt_total; fmt_idx++) {
            strix_append_requested_format(ctx, CFArrayGetValueAtIndex((CFArrayRef)fmt_val, fmt_idx));
        }
    } else {
        strix_append_requested_format(ctx, fmt_val);
    }
}

static void add_int32_to_dict(CFMutableDictionaryRef dict, CFStringRef key, int32_t val) {
    CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &val);
    if (num) {
        CFDictionarySetValue(dict, key, num);
        CFRelease(num);
    }
}

static OSStatus ensure_pixel_buffer_pool(StrixDecoderCtx *ctx, int w, int h, OSType pix_fmt) {
    if (ctx->pool_pix_fmt == pix_fmt && ctx->pool_w == w && ctx->pool_h == h) {
        return noErr;
    }
    CFMutableDictionaryRef attrs = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 6,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks
    );
    if (!attrs) return kVTAllocationFailedErr;

    // Single-plane page-aligned RGB ('BGRA' for 8-bit SDR, 'l10r' ARGB2101010 for 10-bit HDR):
    // 4 bytes/pixel, +0 offset, 256B pitch-aligned -> 100% zero-copy host import in NVMTLDriver & WindowServer!
    add_int32_to_dict(attrs, kCVPixelBufferPixelFormatTypeKey, (int32_t)pix_fmt);
    add_int32_to_dict(attrs, kCVPixelBufferWidthKey, w);
    add_int32_to_dict(attrs, kCVPixelBufferHeightKey, h);
    add_int32_to_dict(attrs, kCVPixelBufferBytesPerRowAlignmentKey, 256);

    CFDictionaryRef io_surf = CFDictionaryCreate(
        kCFAllocatorDefault, NULL, NULL, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks
    );
    if (io_surf) {
        CFDictionarySetValue(attrs, kCVPixelBufferIOSurfacePropertiesKey, io_surf);
        CFRelease(io_surf);
    }

    OSStatus err = VTDecoderSessionSetPixelBufferAttributes(ctx->session, attrs);
    CFRelease(attrs);
    if (err == noErr) {
        ctx->pool_pix_fmt = pix_fmt;
        ctx->pool_w = w;
        ctx->pool_h = h;
    }
    return err;
}

// Global state tracking whether this process registered via StrixVCN_RegisterInProcess (e.g. Chrome GPU process)
// vs out-of-process VTDecoderXPCService (QuickTime / AVPlayerLayer).
// Chrome explicitly requests '420v' (8-bit) / 'x420' (10-bit P010) in destinationImageBufferAttributes;
// emitting native NV12/P010 in-process avoids both YUV->BGRA and Apple's VTPixelTransferSession BGRA->420v round-trip!
static int g_in_process_client = 0;

static Boolean strix_is_chromium_process(void) {
    const char *proc_name = getprogname();
    if (!proc_name) {
        return false;
    }
    return strstr(proc_name, "Chrome") != NULL ||
           strstr(proc_name, "Chromium") != NULL ||
           strstr(proc_name, "Edge") != NULL ||
           strstr(proc_name, "Brave") != NULL ||
           strstr(proc_name, "Arc") != NULL ||
           strstr(proc_name, "Electron") != NULL ||
           strstr(proc_name, "Helper (GPU)") != NULL;
}

static inline Boolean strix_half_4k_enabled(void) {
    const char *env_flag = getenv("STRIX_VCN_HALF_4K");
    return env_flag != NULL && strcmp(env_flag, "1") == 0;
}

static inline OSType select_preferred_pool_format(Boolean is_10bit, Boolean full_range) {
    if (g_in_process_client) {
        if (is_10bit) {
            return full_range ? (OSType)0x78663230 /* 'xf20' */ : (OSType)0x78343230 /* 'x420' */;
        }
        return full_range ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
                          : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    }
    return is_10bit ? kStrixPixelFormat_ARGB2101010 : kCVPixelFormatType_32BGRA;
}

static Boolean strix_is_supported_out_fmt(OSType fmt) {
    return fmt == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
           fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange ||
           fmt == STRIX_FOURCC_X420 ||
           fmt == STRIX_FOURCC_XF20 ||
           fmt == kCVPixelFormatType_32BGRA ||
           fmt == kStrixPixelFormat_ARGB2101010;
}

static OSType strix_choose_output_format(StrixDecoderCtx *ctx, Boolean frame_10bit) {
    OSType natural = select_preferred_pool_format(frame_10bit, ctx->full_range);
    if (!g_in_process_client) return natural;
    if (!ctx->req_fmt_loaded) strix_load_requested_formats(ctx);
    if (ctx->req_fmt_count <= 0) return natural;
    for (int req_idx = 0; req_idx < ctx->req_fmt_count; req_idx++) {
        if (ctx->req_fmts[req_idx] == natural) {
            strix_stat_add(STRIX_STAT_REQ_FMT_MATCH, 1);
            return natural;
        }
    }
    for (int req_idx = 0; req_idx < ctx->req_fmt_count; req_idx++) {
        if (strix_is_supported_out_fmt(ctx->req_fmts[req_idx])) {
            strix_stat_add(STRIX_STAT_REQ_FMT_CONVERT, 1);
            return ctx->req_fmts[req_idx];
        }
    }
    strix_stat_add(STRIX_STAT_REQ_FMT_UNSUPPORTED, 1);
    return natural;
}

static uint16_t strix_range_code(double value, int out_max) {
    long rounded = lround(value);
    if (rounded < 0) rounded = 0;
    if (rounded > out_max) rounded = out_max;
    return (uint16_t)rounded;
}

static void strix_build_range_luts(StrixDecoderCtx *ctx, int in_bits, int out_bits, Boolean in_full, Boolean out_full) {
    int key = 0x100000 | in_bits | (out_bits << 8) | ((in_full ? 1 : 0) << 16) | ((out_full ? 1 : 0) << 17);
    if (ctx->lut_key == key) return;
    const int in_max = (1 << in_bits) - 1;
    const int out_max = (1 << out_bits) - 1;
    const double in_step = (double)(1 << (in_bits - 8));
    const double out_step = (double)(1 << (out_bits - 8));
    const double in_center = (double)(1 << (in_bits - 1));
    const double out_center = (double)(1 << (out_bits - 1));
    for (int code = 0; code <= in_max; code++) {
        double luma_norm = in_full ? (double)code / (double)in_max
                                   : ((double)code - 16.0 * in_step) / (219.0 * in_step);
        double chroma_norm = in_full ? ((double)code - in_center) / (double)in_max
                                     : ((double)code - 128.0 * in_step) / (224.0 * in_step);
        double luma_out = out_full ? luma_norm * (double)out_max
                                   : 16.0 * out_step + luma_norm * 219.0 * out_step;
        double chroma_out = out_full ? out_center + chroma_norm * (double)out_max
                                     : 128.0 * out_step + chroma_norm * 224.0 * out_step;
        ctx->lut_luma[code] = strix_range_code(luma_out, out_max);
        ctx->lut_chroma[code] = strix_range_code(chroma_out, out_max);
    }
    ctx->lut_key = key;
}

static inline uint16_t strix_read_code(const uint8_t *row_ptr, int col, int src_kind) {
    switch (src_kind) {
        case 1: return (uint16_t)(((const uint16_t *)row_ptr)[col] >> 6);
        case 2: return (uint16_t)(((const uint16_t *)row_ptr)[col] & 0x3FFu);
        default: return row_ptr[col];
    }
}

static void strix_copy_with_range_lut(StrixDecoderCtx *ctx, uint8_t *frame, int src_fmt, int width, int height,
                                      uint8_t *dst_y, size_t dst_bpr_y, uint8_t *dst_uv, size_t dst_bpr_uv,
                                      Boolean dst_10bit, Boolean dst_full) {
    const Boolean src_planar = (src_fmt == g_fmt_yuv420p || src_fmt == g_fmt_yuv420p10le);
    const int src_kind = (src_fmt == g_fmt_p010le) ? 1 : (src_fmt == g_fmt_yuv420p10le) ? 2 : 0;
    const int in_bits = (src_kind == 0) ? 8 : 10;
    const int out_bits = dst_10bit ? 10 : 8;
    strix_build_range_luts(ctx, in_bits, out_bits, ctx->full_range, dst_full);

    uint8_t *src_luma = *(uint8_t **)(frame + 0x00);
    uint8_t *src_cb = *(uint8_t **)(frame + 0x08);
    uint8_t *src_cr = *(uint8_t **)(frame + 0x10);
    const int stride_luma = *(int *)(frame + 0x40);
    const int stride_cb = *(int *)(frame + 0x44);
    const int stride_cr = *(int *)(frame + 0x48);
    const int chroma_w = (width + 1) / 2;
    const int chroma_h = (height + 1) / 2;
    const uint16_t *lut_luma = ctx->lut_luma;
    const uint16_t *lut_chroma = ctx->lut_chroma;

    for (int row = 0; row < height; row++) {
        const uint8_t *src_row = src_luma + (size_t)row * (size_t)stride_luma;
        if (dst_10bit) {
            uint16_t *out_row = (uint16_t *)(dst_y + (size_t)row * dst_bpr_y);
            for (int col = 0; col < width; col++) out_row[col] = (uint16_t)(lut_luma[strix_read_code(src_row, col, src_kind)] << 6);
        } else {
            uint8_t *out_row = dst_y + (size_t)row * dst_bpr_y;
            for (int col = 0; col < width; col++) out_row[col] = (uint8_t)lut_luma[strix_read_code(src_row, col, src_kind)];
        }
    }
    for (int row = 0; row < chroma_h; row++) {
        const uint8_t *cb_row = src_cb + (size_t)row * (size_t)stride_cb;
        const uint8_t *cr_row = src_planar ? src_cr + (size_t)row * (size_t)stride_cr : NULL;
        for (int col = 0; col < chroma_w; col++) {
            uint16_t cb_code = src_planar ? strix_read_code(cb_row, col, src_kind) : strix_read_code(cb_row, 2 * col, src_kind);
            uint16_t cr_code = src_planar ? strix_read_code(cr_row, col, src_kind) : strix_read_code(cb_row, 2 * col + 1, src_kind);
            if (dst_10bit) {
                uint16_t *out_row = (uint16_t *)(dst_uv + (size_t)row * dst_bpr_uv);
                out_row[2 * col] = (uint16_t)(lut_chroma[cb_code] << 6);
                out_row[2 * col + 1] = (uint16_t)(lut_chroma[cr_code] << 6);
            } else {
                uint8_t *out_row = dst_uv + (size_t)row * dst_bpr_uv;
                out_row[2 * col] = (uint8_t)lut_chroma[cb_code];
                out_row[2 * col + 1] = (uint8_t)lut_chroma[cr_code];
            }
        }
    }
}

static void attach_color_properties(CMVideoFormatDescriptionRef fmt, CVPixelBufferRef pb, Boolean is_bt2020) {
    if (!pb) return;
    if (fmt) {
        CFStringRef keys[4] = {
            kCMFormatDescriptionExtension_YCbCrMatrix,
            kCMFormatDescriptionExtension_ColorPrimaries,
            kCMFormatDescriptionExtension_TransferFunction,
            kCMFormatDescriptionExtension_ChromaLocationTopField
        };
        CFStringRef cv_keys[4] = {
            kCVImageBufferYCbCrMatrixKey,
            kCVImageBufferColorPrimariesKey,
            kCVImageBufferTransferFunctionKey,
            kCVImageBufferChromaLocationTopFieldKey
        };
        for (int i = 0; i < 4; i++) {
            CFTypeRef val = CMFormatDescriptionGetExtension(fmt, keys[i]);
            if (val) {
                CVBufferSetAttachment(pb, cv_keys[i], val, kCVAttachmentMode_ShouldPropagate);
            }
        }
        CFStringRef hdr_src[3] = {
            CFSTR("MasteringDisplayColorVolume"),
            CFSTR("ContentLightLevelInfo"),
            CFSTR("AmbientViewingEnvironment")
        };
        for (int i = 0; i < 3; i++) {
            CFTypeRef v = CMFormatDescriptionGetExtension(fmt, hdr_src[i]);
            if (v) CVBufferSetAttachment(pb, hdr_src[i], v, kCVAttachmentMode_ShouldPropagate);
        }
    }
    if (!fmt || !CMFormatDescriptionGetExtension(fmt, kCMFormatDescriptionExtension_YCbCrMatrix)) {
        CVBufferSetAttachment(pb, kCVImageBufferYCbCrMatrixKey,
                              is_bt2020 ? kCVImageBufferYCbCrMatrix_ITU_R_2020 : kCVImageBufferYCbCrMatrix_ITU_R_709_2,
                              kCVAttachmentMode_ShouldPropagate);
    }
    if (!fmt || !CMFormatDescriptionGetExtension(fmt, kCMFormatDescriptionExtension_ColorPrimaries)) {
        CVBufferSetAttachment(pb, kCVImageBufferColorPrimariesKey,
                              is_bt2020 ? kCVImageBufferColorPrimaries_ITU_R_2020 : kCVImageBufferColorPrimaries_ITU_R_709_2,
                              kCVAttachmentMode_ShouldPropagate);
    }
}

static void attach_rgb_color_properties(CMVideoFormatDescriptionRef fmt, CVPixelBufferRef pb, Boolean is_bt2020, Boolean is_10bit) {
    if (!pb) return;
    // RGB buffers ('BGRA' / 'l10r') must NOT carry a YCbCr matrix attachment:
    // CoreVideo/ColorSync treat them as RGB, and Chromium's VideoToolboxFrameConverter
    // disables YCbCr overlay scanout so SkiaRenderer composites 10-bit PQ RGB directly.
    CVBufferRemoveAttachment(pb, kCVImageBufferYCbCrMatrixKey);
    CVBufferRemoveAttachment(pb, kCVImageBufferChromaLocationTopFieldKey);

    CFTypeRef prim = fmt ? CMFormatDescriptionGetExtension(fmt, kCMFormatDescriptionExtension_ColorPrimaries) : NULL;
    if (!prim) {
        prim = is_bt2020 ? kCVImageBufferColorPrimaries_ITU_R_2020 : kCVImageBufferColorPrimaries_ITU_R_709_2;
    }
    CVBufferSetAttachment(pb, kCVImageBufferColorPrimariesKey, prim, kCVAttachmentMode_ShouldPropagate);

    CFTypeRef trc = fmt ? CMFormatDescriptionGetExtension(fmt, kCMFormatDescriptionExtension_TransferFunction) : NULL;
    if (!trc && !is_10bit) {
        trc = kCVImageBufferTransferFunction_ITU_R_709_2;
    }
    if (trc) {
        CVBufferSetAttachment(pb, kCVImageBufferTransferFunctionKey, trc, kCVAttachmentMode_ShouldPropagate);
    }

    if (fmt) {
        CFStringRef hdr_src[3] = {
            CFSTR("MasteringDisplayColorVolume"),
            CFSTR("ContentLightLevelInfo"),
            CFSTR("AmbientViewingEnvironment")
        };
        for (int i = 0; i < 3; i++) {
            CFTypeRef v = CMFormatDescriptionGetExtension(fmt, hdr_src[i]);
            if (v) CVBufferSetAttachment(pb, hdr_src[i], v, kCVAttachmentMode_ShouldPropagate);
        }
    }
}

static inline uint8_t clip_u8(int v) {
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static inline uint32_t clip_u10(int v) {
    return (uint32_t)(v < 0 ? 0 : (v > 1023 ? 1023 : v));
}

static inline void get_target_bgra_dims(int src_width, int src_height, int *out_width, int *out_height, Boolean *half_scale) {
    if (strix_half_4k_enabled() && src_width > 2560 && (src_width & 1) == 0 && (src_height & 1) == 0) {
        *out_width = src_width / 2;
        *out_height = src_height / 2;
        *half_scale = true;
    } else {
        *out_width = src_width;
        *out_height = src_height;
        *half_scale = false;
    }
}

// ============================================================================
// Zen 5 AVX2 SIMD YCbCr (NV12 / P010LE) -> RGB ('BGRA' 8-bit / 'l10r' 10-bit)
// Q10 fixed-point arithmetic in 32-bit lanes (zero 16-bit overflow on HDR highlights)
// + non-temporal streaming stores (_mm256_stream_si256) to eliminate destination RFO!
// ============================================================================
static inline void store_256_nt_or_u(uint32_t *dst, __m256i val) {
    if (((uintptr_t)dst & 31u) == 0) {
        _mm256_stream_si256((__m256i *)dst, val);
    } else {
        _mm256_storeu_si256((__m256i *)dst, val);
    }
}

static inline __m256i pack_8px_bgra8(__m256i l, __m256i r_uv, __m256i g_uv, __m256i b_uv) {
    const __m256i zero  = _mm256_setzero_si256();
    const __m256i c255  = _mm256_set1_epi32(255);
    const __m256i alpha = _mm256_set1_epi32((int)0xFF000000u);
    __m256i r = _mm256_min_epi32(_mm256_max_epi32(_mm256_srai_epi32(_mm256_add_epi32(l, r_uv), 10), zero), c255);
    __m256i g = _mm256_min_epi32(_mm256_max_epi32(_mm256_srai_epi32(_mm256_add_epi32(l, g_uv), 10), zero), c255);
    __m256i b = _mm256_min_epi32(_mm256_max_epi32(_mm256_srai_epi32(_mm256_add_epi32(l, b_uv), 10), zero), c255);
    return _mm256_or_si256(alpha, _mm256_or_si256(_mm256_slli_epi32(r, 16), _mm256_or_si256(_mm256_slli_epi32(g, 8), b)));
}

static inline __m256i pack_8px_l10r(__m256i l, __m256i r_uv, __m256i g_uv, __m256i b_uv) {
    const __m256i zero  = _mm256_setzero_si256();
    const __m256i c1023 = _mm256_set1_epi32(1023);
    const __m256i alpha = _mm256_set1_epi32((int)0xC0000000u);
    __m256i r = _mm256_min_epi32(_mm256_max_epi32(_mm256_srai_epi32(_mm256_add_epi32(l, r_uv), 10), zero), c1023);
    __m256i g = _mm256_min_epi32(_mm256_max_epi32(_mm256_srai_epi32(_mm256_add_epi32(l, g_uv), 10), zero), c1023);
    __m256i b = _mm256_min_epi32(_mm256_max_epi32(_mm256_srai_epi32(_mm256_add_epi32(l, b_uv), 10), zero), c1023);
    return _mm256_or_si256(alpha, _mm256_or_si256(_mm256_slli_epi32(r, 20), _mm256_or_si256(_mm256_slli_epi32(g, 10), b)));
}

static void convert_yuv_to_rgb_parallel(
    uint8_t *dst_rgb, size_t bpr_rgb,
    const uint8_t *src0, int ls0,
    const uint8_t *src1, int ls1,
    const uint8_t *src2, int ls2,
    int w, int h, int fmt,
    Boolean full_range, Boolean is_bt2020, Boolean half_scale, Boolean dst_is_l10r
) {
    const Boolean src_10bit = (fmt == g_fmt_p010le || fmt == g_fmt_yuv420p10le);
    // Select Q10 matrix coefficients (BT.2020 NCL vs BT.709)
    int y_bias, y_mul, rv_mul, gu_mul, gv_mul, bu_mul;
    if (dst_is_l10r) {
        y_bias = full_range ? 0 : 64;
        y_mul  = full_range ? 1024 : 1196;
        if (is_bt2020) {
            rv_mul = full_range ? 1510 : 1724;
            gu_mul = full_range ?  169 :  193;
            gv_mul = full_range ?  585 :  667;
            bu_mul = full_range ? 1927 : 2200;
        } else {
            rv_mul = full_range ? 1613 : 1836;
            gu_mul = full_range ?  192 :  218;
            gv_mul = full_range ?  479 :  546;
            bu_mul = full_range ? 1901 : 2163;
        }
    } else {
        y_bias = full_range ? 0 : 16;
        y_mul  = full_range ? 1024 : 1192;
        if (is_bt2020) {
            rv_mul = full_range ? 1510 : 1724;
            gu_mul = full_range ?  169 :  192;
            gv_mul = full_range ?  585 :  667;
            bu_mul = full_range ? 1927 : 2200;
        } else {
            rv_mul = full_range ? 1613 : 1836;
            gu_mul = full_range ?  192 :  218;
            gv_mul = full_range ?  479 :  546;
            bu_mul = full_range ? 1901 : 2163;
        }
    }

    int pair_rows = h / 2;
    size_t out_px = half_scale ? ((size_t)(w / 2) * (size_t)(h / 2)) : ((size_t)w * (size_t)h);
    size_t chunks = (out_px >= 1920u * 1080u) ? 2 : 1;

    dispatch_apply(chunks, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^(size_t slice) {
        int pr_start = (int)((slice * (size_t)pair_rows) / chunks);
        int pr_end   = (int)(((slice + 1) * (size_t)pair_rows) / chunks);
        int cw = w / 2;

        const __m256i vy_bias = _mm256_set1_epi32(y_bias);
        const __m256i vy_mul  = _mm256_set1_epi32(y_mul);
        const __m256i vrv     = _mm256_set1_epi32(rv_mul);
        const __m256i vgu     = _mm256_set1_epi32(gu_mul);
        const __m256i vgv     = _mm256_set1_epi32(gv_mul);
        const __m256i vbu     = _mm256_set1_epi32(bu_mul);
        const __m256i vround  = _mm256_set1_epi32(512);
        const __m256i vc128   = _mm256_set1_epi32(128);
        const __m256i vc512   = _mm256_set1_epi32(512);
        const __m256i vm_ff   = _mm256_set1_epi32(0xff);
        const __m256i vm_ffff = _mm256_set1_epi32(0xffff);

        if (half_scale) {
            for (int pr = pr_start; pr < pr_end; pr++) {
                int y0 = pr * 2, y1 = y0 + 1;
                uint32_t * __restrict d = (uint32_t *)(dst_rgb + (size_t)pr * bpr_rgb);
                int cx = 0;

                if (fmt == g_fmt_nv12 && !dst_is_l10r) {
                    const uint8_t * __restrict sy0 = src0 + (size_t)y0 * ls0;
                    const uint8_t * __restrict sy1 = src0 + (size_t)y1 * ls0;
                    const uint8_t * __restrict suv = src1 + (size_t)pr * ls1;
                    const __m128i ones8 = _mm_set1_epi8(1);
                    const __m128i two16 = _mm_set1_epi16(2);
                    for (; cx + 8 <= cw; cx += 8) {
                        __m128i r0 = _mm_maddubs_epi16(_mm_loadu_si128((const __m128i *)(sy0 + 2 * cx)), ones8);
                        __m128i r1 = _mm_maddubs_epi16(_mm_loadu_si128((const __m128i *)(sy1 + 2 * cx)), ones8);
                        __m256i yv = _mm256_cvtepu16_epi32(_mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(r0, r1), two16), 2));
                        __m256i uv = _mm256_cvtepu16_epi32(_mm_loadu_si128((const __m128i *)(suv + 2 * cx)));
                        __m256i du = _mm256_sub_epi32(_mm256_and_si256(uv, vm_ff), vc128);
                        __m256i dv = _mm256_sub_epi32(_mm256_srli_epi32(uv, 8), vc128);
                        __m256i l    = _mm256_add_epi32(_mm256_mullo_epi32(_mm256_sub_epi32(yv, vy_bias), vy_mul), vround);
                        __m256i r_uv = _mm256_mullo_epi32(dv, vrv);
                        __m256i g_uv = _mm256_sub_epi32(_mm256_setzero_si256(), _mm256_add_epi32(_mm256_mullo_epi32(du, vgu), _mm256_mullo_epi32(dv, vgv)));
                        __m256i b_uv = _mm256_mullo_epi32(du, vbu);
                        store_256_nt_or_u(d + cx, pack_8px_bgra8(l, r_uv, g_uv, b_uv));
                    }
                    for (; cx < cw; cx++) {
                        int y_avg = ((int)sy0[2 * cx] + (int)sy0[2 * cx + 1] + (int)sy1[2 * cx] + (int)sy1[2 * cx + 1] + 2) >> 2;
                        int du = (int)suv[2 * cx] - 128, dv = (int)suv[2 * cx + 1] - 128;
                        int l = y_mul * (y_avg - y_bias) + 512;
                        d[cx] = (uint32_t)clip_u8((l + bu_mul * du) >> 10)
                              | ((uint32_t)clip_u8((l - gu_mul * du - gv_mul * dv) >> 10) << 8)
                              | ((uint32_t)clip_u8((l + rv_mul * dv) >> 10) << 16)
                              | 0xFF000000u;
                    }
                } else if (fmt == g_fmt_p010le && dst_is_l10r) {
                    const uint16_t * __restrict sy0 = (const uint16_t *)(src0 + (size_t)y0 * ls0);
                    const uint16_t * __restrict sy1 = (const uint16_t *)(src0 + (size_t)y1 * ls0);
                    const uint16_t * __restrict suv = (const uint16_t *)(src1 + (size_t)pr * ls1);
                    const __m256i ones16 = _mm256_set1_epi16(1);
                    const __m256i two32  = _mm256_set1_epi32(2);
                    for (; cx + 8 <= cw; cx += 8) {
                        __m256i r0 = _mm256_madd_epi16(_mm256_srli_epi16(_mm256_loadu_si256((const __m256i *)(sy0 + 2 * cx)), 6), ones16);
                        __m256i r1 = _mm256_madd_epi16(_mm256_srli_epi16(_mm256_loadu_si256((const __m256i *)(sy1 + 2 * cx)), 6), ones16);
                        __m256i yv = _mm256_srli_epi32(_mm256_add_epi32(_mm256_add_epi32(r0, r1), two32), 2);
                        __m256i uv = _mm256_loadu_si256((const __m256i *)(suv + 2 * cx));
                        __m256i du = _mm256_sub_epi32(_mm256_srli_epi32(_mm256_and_si256(uv, vm_ffff), 6), vc512);
                        __m256i dv = _mm256_sub_epi32(_mm256_srli_epi32(uv, 22), vc512);
                        __m256i l    = _mm256_add_epi32(_mm256_mullo_epi32(_mm256_sub_epi32(yv, vy_bias), vy_mul), vround);
                        __m256i r_uv = _mm256_mullo_epi32(dv, vrv);
                        __m256i g_uv = _mm256_sub_epi32(_mm256_setzero_si256(), _mm256_add_epi32(_mm256_mullo_epi32(du, vgu), _mm256_mullo_epi32(dv, vgv)));
                        __m256i b_uv = _mm256_mullo_epi32(du, vbu);
                        store_256_nt_or_u(d + cx, pack_8px_l10r(l, r_uv, g_uv, b_uv));
                    }
                    for (; cx < cw; cx++) {
                        int y_avg = ((int)(sy0[2 * cx] >> 6) + (int)(sy0[2 * cx + 1] >> 6) + (int)(sy1[2 * cx] >> 6) + (int)(sy1[2 * cx + 1] >> 6) + 2) >> 2;
                        int du = (int)(suv[2 * cx] >> 6) - 512, dv = (int)(suv[2 * cx + 1] >> 6) - 512;
                        int l = y_mul * (y_avg - y_bias) + 512;
                        d[cx] = 0xC0000000u
                              | (clip_u10((l + rv_mul * dv) >> 10) << 20)
                              | (clip_u10((l - gu_mul * du - gv_mul * dv) >> 10) << 10)
                              | clip_u10((l + bu_mul * du) >> 10);
                    }
                } else {
                    // Generic scalar path (P010->BGRA fallback or planar YUV420P/YUV420P10LE)
                    for (; cx < cw; cx++) {
                        int y_avg, du, dv;
                        if (src_10bit) {
                            const uint16_t *sy0w = (const uint16_t *)(src0 + (size_t)y0 * ls0);
                            const uint16_t *sy1w = (const uint16_t *)(src0 + (size_t)y1 * ls0);
                            int sh = (fmt == g_fmt_p010le) ? (dst_is_l10r ? 6 : 8) : (dst_is_l10r ? 0 : 2);
                            y_avg = (((int)(sy0w[2 * cx] >> sh) & 1023) + ((int)(sy0w[2 * cx + 1] >> sh) & 1023) +
                                     ((int)(sy1w[2 * cx] >> sh) & 1023) + ((int)(sy1w[2 * cx + 1] >> sh) & 1023) + 2) >> 2;
                            if (fmt == g_fmt_p010le) {
                                const uint16_t *suvw = (const uint16_t *)(src1 + (size_t)pr * ls1);
                                du = ((int)(suvw[2 * cx] >> sh) & 1023) - (dst_is_l10r ? 512 : 128);
                                dv = ((int)(suvw[2 * cx + 1] >> sh) & 1023) - (dst_is_l10r ? 512 : 128);
                            } else {
                                const uint16_t *suw = (const uint16_t *)(src1 + (size_t)pr * ls1);
                                const uint16_t *svw = (const uint16_t *)(src2 + (size_t)pr * ls2);
                                du = ((int)(suw[cx] >> sh) & 1023) - (dst_is_l10r ? 512 : 128);
                                dv = ((int)(svw[cx] >> sh) & 1023) - (dst_is_l10r ? 512 : 128);
                            }
                        } else {
                            const uint8_t *sy0b = src0 + (size_t)y0 * ls0, *sy1b = src0 + (size_t)y1 * ls0;
                            y_avg = ((int)sy0b[2 * cx] + (int)sy0b[2 * cx + 1] + (int)sy1b[2 * cx] + (int)sy1b[2 * cx + 1] + 2) >> 2;
                            if (fmt == g_fmt_nv12) {
                                const uint8_t *suvb = src1 + (size_t)pr * ls1;
                                du = (int)suvb[2 * cx] - 128; dv = (int)suvb[2 * cx + 1] - 128;
                            } else {
                                du = (int)(src1 + (size_t)pr * ls1)[cx] - 128;
                                dv = (int)(src2 + (size_t)pr * ls2)[cx] - 128;
                            }
                        }
                        int l = y_mul * (y_avg - y_bias) + 512;
                        if (dst_is_l10r) {
                            d[cx] = 0xC0000000u
                                  | (clip_u10((l + rv_mul * dv) >> 10) << 20)
                                  | (clip_u10((l - gu_mul * du - gv_mul * dv) >> 10) << 10)
                                  | clip_u10((l + bu_mul * du) >> 10);
                        } else {
                            d[cx] = (uint32_t)clip_u8((l + bu_mul * du) >> 10)
                                  | ((uint32_t)clip_u8((l - gu_mul * du - gv_mul * dv) >> 10) << 8)
                                  | ((uint32_t)clip_u8((l + rv_mul * dv) >> 10) << 16)
                                  | 0xFF000000u;
                        }
                    }
                }
            }
            _mm_sfence();
            return;
        }

        // Full 1:1 resolution path
        for (int pr = pr_start; pr < pr_end; pr++) {
            int y0 = pr * 2, y1 = y0 + 1;
            uint32_t * __restrict d0 = (uint32_t *)(dst_rgb + (size_t)y0 * bpr_rgb);
            uint32_t * __restrict d1 = (uint32_t *)(dst_rgb + (size_t)y1 * bpr_rgb);
            int cx = 0;

            if (fmt == g_fmt_nv12 && !dst_is_l10r) {
                const uint8_t * __restrict sy0 = src0 + (size_t)y0 * ls0;
                const uint8_t * __restrict sy1 = src0 + (size_t)y1 * ls0;
                const uint8_t * __restrict suv = src1 + (size_t)pr * ls1;
                // 4 chroma pairs = 8 horizontal pixels per AVX2 vector
                for (; cx + 4 <= cw; cx += 4) {
                    __m128i uv64  = _mm_loadl_epi64((const __m128i *)(suv + 2 * cx));
                    __m256i uv256 = _mm256_cvtepu16_epi32(_mm_unpacklo_epi16(uv64, uv64));
                    __m256i du    = _mm256_sub_epi32(_mm256_and_si256(uv256, vm_ff), vc128);
                    __m256i dv    = _mm256_sub_epi32(_mm256_srli_epi32(uv256, 8), vc128);
                    __m256i r_uv  = _mm256_add_epi32(_mm256_mullo_epi32(dv, vrv), vround);
                    __m256i g_uv  = _mm256_sub_epi32(vround, _mm256_add_epi32(_mm256_mullo_epi32(du, vgu), _mm256_mullo_epi32(dv, vgv)));
                    __m256i b_uv  = _mm256_add_epi32(_mm256_mullo_epi32(du, vbu), vround);

                    __m256i yv0 = _mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i *)(sy0 + 2 * cx)));
                    __m256i yv1 = _mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i *)(sy1 + 2 * cx)));
                    __m256i l0  = _mm256_mullo_epi32(_mm256_sub_epi32(yv0, vy_bias), vy_mul);
                    __m256i l1  = _mm256_mullo_epi32(_mm256_sub_epi32(yv1, vy_bias), vy_mul);

                    store_256_nt_or_u(d0 + 2 * cx, pack_8px_bgra8(l0, r_uv, g_uv, b_uv));
                    store_256_nt_or_u(d1 + 2 * cx, pack_8px_bgra8(l1, r_uv, g_uv, b_uv));
                }
                for (; cx < cw; cx++) {
                    int du = (int)suv[2 * cx] - 128, dv = (int)suv[2 * cx + 1] - 128;
                    int r_uv = rv_mul * dv + 512, g_uv = -gu_mul * du - gv_mul * dv + 512, b_uv = bu_mul * du + 512;
                    int l00 = y_mul * ((int)sy0[2 * cx] - y_bias), l01 = y_mul * ((int)sy0[2 * cx + 1] - y_bias);
                    int l10 = y_mul * ((int)sy1[2 * cx] - y_bias), l11 = y_mul * ((int)sy1[2 * cx + 1] - y_bias);
                    d0[2 * cx]     = (uint32_t)clip_u8((l00 + b_uv) >> 10) | ((uint32_t)clip_u8((l00 + g_uv) >> 10) << 8) | ((uint32_t)clip_u8((l00 + r_uv) >> 10) << 16) | 0xFF000000u;
                    d0[2 * cx + 1] = (uint32_t)clip_u8((l01 + b_uv) >> 10) | ((uint32_t)clip_u8((l01 + g_uv) >> 10) << 8) | ((uint32_t)clip_u8((l01 + r_uv) >> 10) << 16) | 0xFF000000u;
                    d1[2 * cx]     = (uint32_t)clip_u8((l10 + b_uv) >> 10) | ((uint32_t)clip_u8((l10 + g_uv) >> 10) << 8) | ((uint32_t)clip_u8((l10 + r_uv) >> 10) << 16) | 0xFF000000u;
                    d1[2 * cx + 1] = (uint32_t)clip_u8((l11 + b_uv) >> 10) | ((uint32_t)clip_u8((l11 + g_uv) >> 10) << 8) | ((uint32_t)clip_u8((l11 + r_uv) >> 10) << 16) | 0xFF000000u;
                }
            } else if (fmt == g_fmt_p010le && dst_is_l10r) {
                const uint16_t * __restrict sy0 = (const uint16_t *)(src0 + (size_t)y0 * ls0);
                const uint16_t * __restrict sy1 = (const uint16_t *)(src0 + (size_t)y1 * ls0);
                const uint16_t * __restrict suv = (const uint16_t *)(src1 + (size_t)pr * ls1);
                for (; cx + 4 <= cw; cx += 4) {
                    __m128i uv128 = _mm_loadu_si128((const __m128i *)(suv + 2 * cx));
                    __m256i uv256 = _mm256_set_m128i(_mm_unpackhi_epi32(uv128, uv128), _mm_unpacklo_epi32(uv128, uv128));
                    __m256i du    = _mm256_sub_epi32(_mm256_srli_epi32(_mm256_and_si256(uv256, vm_ffff), 6), vc512);
                    __m256i dv    = _mm256_sub_epi32(_mm256_srli_epi32(uv256, 22), vc512);
                    __m256i r_uv  = _mm256_add_epi32(_mm256_mullo_epi32(dv, vrv), vround);
                    __m256i g_uv  = _mm256_sub_epi32(vround, _mm256_add_epi32(_mm256_mullo_epi32(du, vgu), _mm256_mullo_epi32(dv, vgv)));
                    __m256i b_uv  = _mm256_add_epi32(_mm256_mullo_epi32(du, vbu), vround);

                    __m256i yv0 = _mm256_srli_epi32(_mm256_cvtepu16_epi32(_mm_loadu_si128((const __m128i *)(sy0 + 2 * cx))), 6);
                    __m256i yv1 = _mm256_srli_epi32(_mm256_cvtepu16_epi32(_mm_loadu_si128((const __m128i *)(sy1 + 2 * cx))), 6);
                    __m256i l0  = _mm256_mullo_epi32(_mm256_sub_epi32(yv0, vy_bias), vy_mul);
                    __m256i l1  = _mm256_mullo_epi32(_mm256_sub_epi32(yv1, vy_bias), vy_mul);

                    store_256_nt_or_u(d0 + 2 * cx, pack_8px_l10r(l0, r_uv, g_uv, b_uv));
                    store_256_nt_or_u(d1 + 2 * cx, pack_8px_l10r(l1, r_uv, g_uv, b_uv));
                }
                for (; cx < cw; cx++) {
                    int du = (int)(suv[2 * cx] >> 6) - 512, dv = (int)(suv[2 * cx + 1] >> 6) - 512;
                    int r_uv = rv_mul * dv + 512, g_uv = -gu_mul * du - gv_mul * dv + 512, b_uv = bu_mul * du + 512;
                    int l00 = y_mul * ((int)(sy0[2 * cx] >> 6) - y_bias), l01 = y_mul * ((int)(sy0[2 * cx + 1] >> 6) - y_bias);
                    int l10 = y_mul * ((int)(sy1[2 * cx] >> 6) - y_bias), l11 = y_mul * ((int)(sy1[2 * cx + 1] >> 6) - y_bias);
                    d0[2 * cx]     = 0xC0000000u | (clip_u10((l00 + r_uv) >> 10) << 20) | (clip_u10((l00 + g_uv) >> 10) << 10) | clip_u10((l00 + b_uv) >> 10);
                    d0[2 * cx + 1] = 0xC0000000u | (clip_u10((l01 + r_uv) >> 10) << 20) | (clip_u10((l01 + g_uv) >> 10) << 10) | clip_u10((l01 + b_uv) >> 10);
                    d1[2 * cx]     = 0xC0000000u | (clip_u10((l10 + r_uv) >> 10) << 20) | (clip_u10((l10 + g_uv) >> 10) << 10) | clip_u10((l10 + b_uv) >> 10);
                    d1[2 * cx + 1] = 0xC0000000u | (clip_u10((l11 + r_uv) >> 10) << 20) | (clip_u10((l11 + g_uv) >> 10) << 10) | clip_u10((l11 + b_uv) >> 10);
                }
            } else {
                // Generic scalar path
                for (; cx < cw; cx++) {
                    int y00, y01, y10, y11, du, dv;
                    if (src_10bit) {
                        const uint16_t *sy0w = (const uint16_t *)(src0 + (size_t)y0 * ls0);
                        const uint16_t *sy1w = (const uint16_t *)(src0 + (size_t)y1 * ls0);
                        int sh = (fmt == g_fmt_p010le) ? (dst_is_l10r ? 6 : 8) : (dst_is_l10r ? 0 : 2);
                        y00 = (sy0w[2 * cx] >> sh) & 1023; y01 = (sy0w[2 * cx + 1] >> sh) & 1023;
                        y10 = (sy1w[2 * cx] >> sh) & 1023; y11 = (sy1w[2 * cx + 1] >> sh) & 1023;
                        if (fmt == g_fmt_p010le) {
                            const uint16_t *suvw = (const uint16_t *)(src1 + (size_t)pr * ls1);
                            du = ((int)(suvw[2 * cx] >> sh) & 1023) - (dst_is_l10r ? 512 : 128);
                            dv = ((int)(suvw[2 * cx + 1] >> sh) & 1023) - (dst_is_l10r ? 512 : 128);
                        } else {
                            const uint16_t *suw = (const uint16_t *)(src1 + (size_t)pr * ls1);
                            const uint16_t *svw = (const uint16_t *)(src2 + (size_t)pr * ls2);
                            du = ((int)(suw[cx] >> sh) & 1023) - (dst_is_l10r ? 512 : 128);
                            dv = ((int)(svw[cx] >> sh) & 1023) - (dst_is_l10r ? 512 : 128);
                        }
                    } else {
                        const uint8_t *sy0b = src0 + (size_t)y0 * ls0, *sy1b = src0 + (size_t)y1 * ls0;
                        y00 = sy0b[2 * cx]; y01 = sy0b[2 * cx + 1]; y10 = sy1b[2 * cx]; y11 = sy1b[2 * cx + 1];
                        if (fmt == g_fmt_nv12) {
                            const uint8_t *suvb = src1 + (size_t)pr * ls1;
                            du = (int)suvb[2 * cx] - 128; dv = (int)suvb[2 * cx + 1] - 128;
                        } else {
                            du = (int)(src1 + (size_t)pr * ls1)[cx] - 128;
                            dv = (int)(src2 + (size_t)pr * ls2)[cx] - 128;
                        }
                    }
                    int r_uv = rv_mul * dv + 512, g_uv = -gu_mul * du - gv_mul * dv + 512, b_uv = bu_mul * du + 512;
                    int l00 = y_mul * (y00 - y_bias), l01 = y_mul * (y01 - y_bias);
                    int l10 = y_mul * (y10 - y_bias), l11 = y_mul * (y11 - y_bias);
                    if (dst_is_l10r) {
                        d0[2 * cx]     = 0xC0000000u | (clip_u10((l00 + r_uv) >> 10) << 20) | (clip_u10((l00 + g_uv) >> 10) << 10) | clip_u10((l00 + b_uv) >> 10);
                        d0[2 * cx + 1] = 0xC0000000u | (clip_u10((l01 + r_uv) >> 10) << 20) | (clip_u10((l01 + g_uv) >> 10) << 10) | clip_u10((l01 + b_uv) >> 10);
                        d1[2 * cx]     = 0xC0000000u | (clip_u10((l10 + r_uv) >> 10) << 20) | (clip_u10((l10 + g_uv) >> 10) << 10) | clip_u10((l10 + b_uv) >> 10);
                        d1[2 * cx + 1] = 0xC0000000u | (clip_u10((l11 + r_uv) >> 10) << 20) | (clip_u10((l11 + g_uv) >> 10) << 10) | clip_u10((l11 + b_uv) >> 10);
                    } else {
                        d0[2 * cx]     = (uint32_t)clip_u8((l00 + b_uv) >> 10) | ((uint32_t)clip_u8((l00 + g_uv) >> 10) << 8) | ((uint32_t)clip_u8((l00 + r_uv) >> 10) << 16) | 0xFF000000u;
                        d0[2 * cx + 1] = (uint32_t)clip_u8((l01 + b_uv) >> 10) | ((uint32_t)clip_u8((l01 + g_uv) >> 10) << 8) | ((uint32_t)clip_u8((l01 + r_uv) >> 10) << 16) | 0xFF000000u;
                        d1[2 * cx]     = (uint32_t)clip_u8((l10 + b_uv) >> 10) | ((uint32_t)clip_u8((l10 + g_uv) >> 10) << 8) | ((uint32_t)clip_u8((l10 + r_uv) >> 10) << 16) | 0xFF000000u;
                        d1[2 * cx + 1] = (uint32_t)clip_u8((l11 + b_uv) >> 10) | ((uint32_t)clip_u8((l11 + g_uv) >> 10) << 8) | ((uint32_t)clip_u8((l11 + r_uv) >> 10) << 16) | 0xFF000000u;
                    }
                }
            }
        }
        _mm_sfence();
    });
}

static void strix_ring_release(StrixAlignedRing *ring) {
    if (!ring) return;
    if (atomic_fetch_sub_explicit(&ring->refcount, 1, memory_order_acq_rel) == 1) {
        for (int i = 0; i < STRIX_RING_SIZE; i++) {
            if (ring->surf[i]) {
                CFRelease(ring->surf[i]);
                ring->surf[i] = NULL;
            }
        }
        free(ring);
    }
}

static void clear_aligned_ring(StrixDecoderCtx *ctx) {
    if (ctx->aligned_ring) {
        strix_ring_release(ctx->aligned_ring);
        ctx->aligned_ring = NULL;
    }
}

static void strix_slot_token_dealloc(void *ptr, void *info) {
    (void)info;
    StrixSlotToken *tok = (StrixSlotToken *)ptr;
    if (tok) {
        if (tok->ring && tok->slot >= 0 && tok->slot < STRIX_RING_SIZE) {
            atomic_store_explicit(&tok->ring->in_flight[tok->slot], 0, memory_order_release);
            strix_ring_release(tok->ring);
        }
        free(tok);
    }
}

static CFAllocatorRef get_slot_token_allocator(void) {
    static CFAllocatorRef s_alloc = NULL;
    static dispatch_once_t s_once;
    dispatch_once(&s_once, ^{
        CFAllocatorContext c = { 0, NULL, NULL, NULL, NULL, NULL, NULL, strix_slot_token_dealloc, NULL };
        s_alloc = CFAllocatorCreate(kCFAllocatorDefault, &c);
    });
    return s_alloc;
}

static IOSurfaceRef create_page_aligned_biplanar_iosurface(int w, int h, OSType pix_fmt) {
    const Boolean is_10 = (pix_fmt == (OSType)0x78343230 || pix_fmt == (OSType)0x78663230);
    const int32_t bpe0 = is_10 ? 2 : 1;
    const int32_t bpe1 = is_10 ? 4 : 2;
    const int32_t cw = (w + 1) / 2;
    const int32_t ch = (h + 1) / 2;
    const int32_t row0 = (w * bpe0 + 255) & ~255;
    const int32_t row1 = (cw * bpe1 + 255) & ~255;
    const int32_t sz0  = row0 * h;
    const int32_t off1 = (sz0 + 4095) & ~4095;   // 4096B page-aligned Plane 1 offset!
    const int32_t sz1  = row1 * ch;
    const int32_t total = (off1 + sz1 + 4095) & ~4095;

    CFMutableDictionaryRef p0 = CFDictionaryCreateMutable(kCFAllocatorDefault, 6, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFMutableDictionaryRef p1 = CFDictionaryCreateMutable(kCFAllocatorDefault, 6, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFMutableDictionaryRef top = CFDictionaryCreateMutable(kCFAllocatorDefault, 6, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!p0 || !p1 || !top) {
        if (p0) CFRelease(p0);
        if (p1) CFRelease(p1);
        if (top) CFRelease(top);
        return NULL;
    }

    add_int32_to_dict(p0, kIOSurfacePlaneWidth, w);
    add_int32_to_dict(p0, kIOSurfacePlaneHeight, h);
    add_int32_to_dict(p0, kIOSurfacePlaneBytesPerElement, bpe0);
    add_int32_to_dict(p0, kIOSurfacePlaneBytesPerRow, row0);
    add_int32_to_dict(p0, kIOSurfacePlaneOffset, 0);      // Plane 0 @ +0 (4096B page-aligned!)
    add_int32_to_dict(p0, kIOSurfacePlaneSize, sz0);

    add_int32_to_dict(p1, kIOSurfacePlaneWidth, cw);
    add_int32_to_dict(p1, kIOSurfacePlaneHeight, ch);
    add_int32_to_dict(p1, kIOSurfacePlaneBytesPerElement, bpe1);
    add_int32_to_dict(p1, kIOSurfacePlaneBytesPerRow, row1);
    add_int32_to_dict(p1, kIOSurfacePlaneOffset, off1);   // Plane 1 @ 4096B-aligned!
    add_int32_to_dict(p1, kIOSurfacePlaneSize, sz1);

    const void *planes[2] = { p0, p1 };
    CFArrayRef plane_arr = CFArrayCreate(kCFAllocatorDefault, planes, 2, &kCFTypeArrayCallBacks);
    add_int32_to_dict(top, kIOSurfaceWidth, w);
    add_int32_to_dict(top, kIOSurfaceHeight, h);
    add_int32_to_dict(top, kIOSurfacePixelFormat, (int32_t)pix_fmt);
    add_int32_to_dict(top, kIOSurfaceAllocSize, total);
    if (plane_arr) {
        CFDictionarySetValue(top, kIOSurfacePlaneInfo, plane_arr);
        CFRelease(plane_arr);
    }

    IOSurfaceRef surf = IOSurfaceCreate(top);
    CFRelease(p0);
    CFRelease(p1);
    CFRelease(top);

    // Pre-initialize UV plane to neutral chroma (0x80 for 8-bit, 0x8000 for 10-bit P010LE)
    // so an untouched surface is black rather than (Y=0,Cb=0,Cr=0) neon green!
    if (surf && IOSurfaceLock(surf, 0, NULL) == kIOReturnSuccess) {
        uint8_t *uv = (uint8_t *)IOSurfaceGetBaseAddressOfPlane(surf, 1);
        if (uv) {
            if (is_10) {
                uint16_t *uv16 = (uint16_t *)uv;
                size_t cnt = (size_t)sz1 / 2u;
                for (size_t i = 0; i < cnt; i++) uv16[i] = 0x8000u;
            } else {
                memset(uv, 0x80, (size_t)sz1);
            }
        }
        IOSurfaceUnlock(surf, 0, NULL);
    }
    return surf;
}

static CVPixelBufferRef acquire_aligned_biplanar_pixelbuffer(StrixDecoderCtx *ctx, int w, int h, OSType pix_fmt) {
    StrixAlignedRing *ring = ctx->aligned_ring;
    if (!ring || ring->w != w || ring->h != h || ring->fmt != pix_fmt) {
        clear_aligned_ring(ctx);
        ring = (StrixAlignedRing *)calloc(1, sizeof(StrixAlignedRing));
        if (!ring) return NULL;
        atomic_init(&ring->refcount, 1);
        ring->w = w;
        ring->h = h;
        ring->fmt = pix_fmt;
        ctx->aligned_ring = ring;
    }

    IOSurfaceRef chosen = NULL;
    int chosen_slot = -1;

    // Strict Round-Robin across all 24 slots:
    // - If the next round-robin slot hasn't been allocated yet, allocate it first (fills all 24 slots before reuse!).
    // - Only reuse a slot when BOTH `in_flight[idx] == 0` (Chrome's CVPixelBuffer & GPU sync_token completed)
    //   AND `!IOSurfaceIsInUse(s)`.
    for (int k = 0; k < STRIX_RING_SIZE; k++) {
        uint32_t idx = (ring->cursor + (uint32_t)k) % (uint32_t)STRIX_RING_SIZE;
        IOSurfaceRef s = ring->surf[idx];
        if (!s) {
            s = create_page_aligned_biplanar_iosurface(w, h, pix_fmt);
            if (!s) return NULL;
            ring->surf[idx] = s;
            atomic_store_explicit(&ring->in_flight[idx], 1, memory_order_release);
            ring->cursor = (idx + 1u) % (uint32_t)STRIX_RING_SIZE;
            chosen = s;
            chosen_slot = (int)idx;
            break;
        }
        if (atomic_load_explicit(&ring->in_flight[idx], memory_order_acquire) == 0 && !IOSurfaceIsInUse(s)) {
            atomic_store_explicit(&ring->in_flight[idx], 1, memory_order_release);
            ring->cursor = (idx + 1u) % (uint32_t)STRIX_RING_SIZE;
            chosen = s;
            chosen_slot = (int)idx;
            break;
        }
    }

    Boolean transient = false;
    if (!chosen) {
        chosen = create_page_aligned_biplanar_iosurface(w, h, pix_fmt);
        if (!chosen) return NULL;
        transient = true;
    }

    CVPixelBufferRef pb = NULL;
    CVReturn rc = CVPixelBufferCreateWithIOSurface(kCFAllocatorDefault, chosen, NULL, &pb);
    if (transient) {
        CFRelease(chosen);
        return (rc == kCVReturnSuccess) ? pb : NULL;
    }
    if (rc != kCVReturnSuccess || !pb) {
        atomic_store_explicit(&ring->in_flight[chosen_slot], 0, memory_order_release);
        return NULL;
    }

    // Attach lifetime tracker token: released ONLY when Chrome finishes GPU rendering & destroys `pb`!
    StrixSlotToken *tok = (StrixSlotToken *)malloc(sizeof(StrixSlotToken));
    if (tok) {
        atomic_fetch_add_explicit(&ring->refcount, 1, memory_order_relaxed);
        tok->ring = ring;
        tok->slot = chosen_slot;
        CFDataRef guard = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, (const UInt8 *)tok, sizeof(StrixSlotToken), get_slot_token_allocator());
        if (guard) {
            CVBufferSetAttachment(pb, CFSTR("org.strixarc.slot_guard"), guard, kCVAttachmentMode_ShouldNotPropagate);
            CFRelease(guard);
        } else {
            atomic_store_explicit(&ring->in_flight[chosen_slot], 0, memory_order_release);
            strix_ring_release(ring);
            free(tok);
        }
    } else {
        atomic_store_explicit(&ring->in_flight[chosen_slot], 0, memory_order_release);
    }
    return pb;
}

static CVPixelBufferRef copy_avframe_to_pixelbuffer(StrixDecoderCtx *ctx, uint8_t *frame) {
    int w = *(int *)(frame + 0x68);
    int h = *(int *)(frame + 0x6c);
    int fmt = *(int *)(frame + 0x74);
    if (w <= 0 || h <= 0) return NULL;

    const Boolean frame_10bit = (fmt == g_fmt_p010le || fmt == g_fmt_yuv420p10le);
    OSType target_ostype = strix_choose_output_format(ctx, frame_10bit);
    int out_w = w, out_h = h;
    Boolean half_scale = false;
    const Boolean want_rgb_pool = (target_ostype == kCVPixelFormatType_32BGRA || target_ostype == kStrixPixelFormat_ARGB2101010);
    if (want_rgb_pool) {
        get_target_bgra_dims(w, h, &out_w, &out_h, &half_scale);
    }

    CVPixelBufferRef pb = NULL;
    if (!want_rgb_pool && g_in_process_client) {
        // Bypass macOS's +32B unaligned bi-planar pool; use our 4096B page-aligned IOSurface ring!
        pb = acquire_aligned_biplanar_pixelbuffer(ctx, out_w, out_h, target_ostype);
        if (!pb) return NULL;
    } else {
        if (ensure_pixel_buffer_pool(ctx, out_w, out_h, target_ostype) != noErr) {
            return NULL;
        }
        CVPixelBufferPoolRef pool = VTDecoderSessionGetPixelBufferPool(ctx->session);
        if (!pool) return NULL;
        if (CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &pb) != kCVReturnSuccess || !pb) {
            return NULL;
        }
    }

    if (CVPixelBufferLockBaseAddress(pb, 0) != kCVReturnSuccess) {
        CFRelease(pb);
        return NULL;
    }

    uint8_t *src0 = *(uint8_t **)(frame + 0x00);
    uint8_t *src1 = *(uint8_t **)(frame + 0x08);
    uint8_t *src2 = *(uint8_t **)(frame + 0x10);
    int ls0 = *(int *)(frame + 0x40);
    int ls1 = *(int *)(frame + 0x44);
    int ls2 = *(int *)(frame + 0x48);
    int uv_h = (h + 1) / 2;
    int uv_w = (w + 1) / 2;

    OSType actual_fmt = CVPixelBufferGetPixelFormatType(pb);
    Boolean want_8bit_nv12 = (actual_fmt == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
                              actual_fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange);
    Boolean want_10bit_p010 = (actual_fmt == (OSType)0x78343230 || actual_fmt == (OSType)0x78663230);

    if (actual_fmt == kCVPixelFormatType_32BGRA || actual_fmt == kStrixPixelFormat_ARGB2101010) {
        uint8_t *dst_rgb = (uint8_t *)CVPixelBufferGetBaseAddress(pb);
        size_t bpr_rgb = CVPixelBufferGetBytesPerRow(pb);
        Boolean do_half = half_scale && ((int)CVPixelBufferGetWidth(pb) == out_w);
        Boolean dst_l10r = (actual_fmt == kStrixPixelFormat_ARGB2101010);
        convert_yuv_to_rgb_parallel(dst_rgb, bpr_rgb, src0, ls0, src1, ls1, src2, ls2,
                                    w, h, fmt, ctx->full_range, ctx->is_bt2020, do_half, dst_l10r);
        CVPixelBufferUnlockBaseAddress(pb, 0);
        attach_rgb_color_properties(ctx->format_desc, pb, ctx->is_bt2020, frame_10bit);
        return pb;
    }

    uint8_t *dst_y = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
    size_t dst_bpr_y = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
    uint8_t *dst_uv = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
    size_t dst_bpr_uv = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);

    const Boolean dst_full_range = (actual_fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange ||
                                    actual_fmt == STRIX_FOURCC_XF20);
    const Boolean known_src = (fmt == g_fmt_nv12 || fmt == g_fmt_p010le || fmt == g_fmt_yuv420p || fmt == g_fmt_yuv420p10le);
    if ((want_8bit_nv12 || want_10bit_p010) && known_src && dst_full_range != ctx->full_range) {
        uint64_t conv_start_ns = strix_now_ns();
        strix_copy_with_range_lut(ctx, frame, fmt, w, h, dst_y, dst_bpr_y, dst_uv, dst_bpr_uv,
                                  want_10bit_p010, dst_full_range);
        strix_stat_add(STRIX_STAT_RANGE_CONV_NS, strix_now_ns() - conv_start_ns);
        strix_stat_add(STRIX_STAT_RANGE_CONV_FRAMES, 1);
    } else if ((fmt == g_fmt_nv12 && want_8bit_nv12) || (fmt == g_fmt_p010le && want_10bit_p010)) {
        const size_t bpp_y  = (fmt == g_fmt_p010le) ? 2u : 1u;
        const size_t row_y  = (size_t)w * bpp_y;
        const size_t row_uv = (size_t)uv_w * 2u * bpp_y;
        // AVX2 non-temporal streaming plane copy: bypasses destination cache read-for-ownership (RFO),
        // cutting memory bandwidth in half (50MB -> 25MB on 4K P010) and avoiding L2/L3 cache pollution!
        for (int y = 0; y < h; y++) {
            uint8_t * __restrict d = dst_y + (size_t)y * dst_bpr_y;
            const uint8_t * __restrict s = src0 + (size_t)y * ls0;
            size_t x = 0;
            if (((uintptr_t)d & 31u) == 0) {
                for (; x + 64 <= row_y; x += 64) {
                    __m256i v0 = _mm256_loadu_si256((const __m256i *)(s + x));
                    __m256i v1 = _mm256_loadu_si256((const __m256i *)(s + x + 32));
                    _mm256_stream_si256((__m256i *)(d + x), v0);
                    _mm256_stream_si256((__m256i *)(d + x + 32), v1);
                }
            }
            if (x < row_y) memcpy(d + x, s + x, row_y - x);
        }
        for (int y = 0; y < uv_h; y++) {
            uint8_t * __restrict d = dst_uv + (size_t)y * dst_bpr_uv;
            const uint8_t * __restrict s = src1 + (size_t)y * ls1;
            size_t x = 0;
            if (((uintptr_t)d & 31u) == 0) {
                for (; x + 64 <= row_uv; x += 64) {
                    __m256i v0 = _mm256_loadu_si256((const __m256i *)(s + x));
                    __m256i v1 = _mm256_loadu_si256((const __m256i *)(s + x + 32));
                    _mm256_stream_si256((__m256i *)(d + x), v0);
                    _mm256_stream_si256((__m256i *)(d + x + 32), v1);
                }
            }
            if (x < row_uv) memcpy(d + x, s + x, row_uv - x);
        }
        _mm_sfence();
    } else if (fmt == g_fmt_p010le && want_8bit_nv12) {
        for (int y = 0; y < h; y++) {
            uint8_t *d = dst_y + (size_t)y * dst_bpr_y;
            const uint16_t *sy = (const uint16_t *)(src0 + (size_t)y * ls0);
            for (int x = 0; x < w; x++) d[x] = (uint8_t)(sy[x] >> 8);
        }
        for (int y = 0; y < uv_h; y++) {
            uint8_t *d = dst_uv + (size_t)y * dst_bpr_uv;
            const uint16_t *suv = (const uint16_t *)(src1 + (size_t)y * ls1);
            int cols = uv_w * 2;
            for (int x = 0; x < cols; x++) d[x] = (uint8_t)(suv[x] >> 8);
        }
    } else if (fmt == g_fmt_nv12 && want_10bit_p010) {
        for (int y = 0; y < h; y++) {
            uint16_t *d = (uint16_t *)(dst_y + (size_t)y * dst_bpr_y);
            const uint8_t *sy = src0 + (size_t)y * ls0;
            for (int x = 0; x < w; x++) d[x] = (uint16_t)sy[x] << 8;
        }
        for (int y = 0; y < uv_h; y++) {
            uint16_t *d = (uint16_t *)(dst_uv + (size_t)y * dst_bpr_uv);
            const uint8_t *suv = src1 + (size_t)y * ls1;
            int cols = uv_w * 2;
            for (int x = 0; x < cols; x++) d[x] = (uint16_t)suv[x] << 8;
        }
    } else if (fmt == g_fmt_yuv420p) {
        for (int y = 0; y < h; y++) {
            memcpy(dst_y + (size_t)y * dst_bpr_y, src0 + (size_t)y * ls0, (size_t)w);
        }
        for (int y = 0; y < uv_h; y++) {
            uint8_t *d = dst_uv + (size_t)y * dst_bpr_uv;
            const uint8_t *su = src1 + (size_t)y * ls1;
            const uint8_t *sv = src2 + (size_t)y * ls2;
            for (int x = 0; x < uv_w; x++) {
                d[2 * x] = su[x];
                d[2 * x + 1] = sv[x];
            }
        }
    } else if (fmt == g_fmt_yuv420p10le) {
        for (int y = 0; y < h; y++) {
            uint16_t *d = (uint16_t *)(dst_y + (size_t)y * dst_bpr_y);
            const uint16_t *sy = (const uint16_t *)(src0 + (size_t)y * ls0);
            for (int x = 0; x < w; x++) d[x] = (uint16_t)(sy[x] << 6);
        }
        for (int y = 0; y < uv_h; y++) {
            uint16_t *d = (uint16_t *)(dst_uv + (size_t)y * dst_bpr_uv);
            const uint16_t *su = (const uint16_t *)(src1 + (size_t)y * ls1);
            const uint16_t *sv = (const uint16_t *)(src2 + (size_t)y * ls2);
            for (int x = 0; x < uv_w; x++) {
                d[2 * x] = (uint16_t)(su[x] << 6);
                d[2 * x + 1] = (uint16_t)(sv[x] << 6);
            }
        }
    }

    CVPixelBufferUnlockBaseAddress(pb, 0);
    if (!g_in_process_client || !strix_is_chromium_process()) {
        attach_color_properties(ctx->format_desc, pb, ctx->is_bt2020);
    }
    return pb;
}

static int pop_pending_frame(StrixDecoderCtx *ctx, int64_t out_pts, VTDecodeFrameRef *fref_out, int *dnd_out) {
    int best = -1;
    if (out_pts != AV_NOPTS_VAL) {
        for (int i = 0; i < MAX_PENDING_FRAMES; i++) {
            if (ctx->pending[i].in_use && ctx->pending[i].pts_key == out_pts) {
                if (best < 0 || ctx->pending[i].seq < ctx->pending[best].seq) {
                    best = i;
                }
            }
        }
    }
    if (best < 0) {
        for (int i = 0; i < MAX_PENDING_FRAMES; i++) {
            if (ctx->pending[i].in_use) {
                if (best < 0 || ctx->pending[i].pts_key < ctx->pending[best].pts_key ||
                    (ctx->pending[i].pts_key == ctx->pending[best].pts_key && ctx->pending[i].seq < ctx->pending[best].seq)) {
                    best = i;
                }
            }
        }
    }
    if (best < 0) return -1;
    *fref_out = ctx->pending[best].frameRef;
    *dnd_out = ctx->pending[best].do_not_display;
    ctx->pending[best].in_use = 0;
    ctx->pending[best].frameRef = NULL;
    return 0;
}

static void drop_all_pending(StrixDecoderCtx *ctx) {
    for (int i = 0; i < MAX_PENDING_FRAMES; i++) {
        if (ctx->pending[i].in_use) {
            VTDecodeFrameRef fref = ctx->pending[i].frameRef;
            ctx->pending[i].in_use = 0;
            ctx->pending[i].frameRef = NULL;
            if (ctx->session && fref) {
                VTDecoderSessionEmitDecodedFrame(ctx->session, fref, noErr, kVTDecodeInfo_FrameDropped, NULL);
            }
        }
    }
}

static void fail_all_pending_locked(StrixDecoderCtx *ctx, OSStatus err, VTDecodeInfoFlags base_info) {
    for (int idx = 0; idx < MAX_PENDING_FRAMES; idx++) {
        if (ctx->pending[idx].in_use) {
            VTDecodeFrameRef fref = ctx->pending[idx].frameRef;
            ctx->pending[idx].in_use = 0;
            ctx->pending[idx].frameRef = NULL;
            if (ctx->session && fref) {
                VTDecoderSessionEmitDecodedFrame(ctx->session, fref, err,
                                                 kVTDecodeInfo_FrameDropped | base_info, NULL);
            }
        }
    }
}

static void noop_buf_free(void *opaque, uint8_t *data) {
    (void)opaque;
    (void)data;
}

// Fast-path: transfer Vulkan decoded frame directly into locked IOSurface-backed CVPixelBuffer
// (eliminates 25MB/frame mmap/munmap page faults and eliminates intermediate CPU memcpy).
static CVPixelBufferRef transfer_hwframe_direct_to_pixelbuffer(StrixDecoderCtx *ctx, uint8_t *hw_frame) {
    // Under IOAccelNMXNativeProxy (VTDecoderXPCService sandbox), avoid per-IOSurface host import
    if (getenv("RADV_DARWIN_PROXY")) return NULL;
    int w = *(int *)(hw_frame + 0x68);
    int h = *(int *)(hw_frame + 0x6c);
    AVBufferRef *hw_fctx = *(AVBufferRef **)(hw_frame + 0x148);
    if (w <= 0 || h <= 0 || !hw_fctx) return NULL;

    int *fmts = NULL;
    if (av_hwframe_transfer_get_formats(hw_fctx, 0, &fmts, 0) < 0 || !fmts) {
        return NULL;
    }
    int sw_fmt = fmts[0];
    av_freep(&fmts);

    OSType target_ostype = 0;
    if (!ctx->is_10bit || sw_fmt == g_fmt_nv12) {
        target_ostype = ctx->full_range
            ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
            : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    } else if (sw_fmt == g_fmt_p010le) {
        target_ostype = ctx->full_range
            ? (OSType)0x78663230 /* 'xf20' */
            : (OSType)0x78343230 /* 'x420' */;
    } else {
        return NULL;
    }

    if (ensure_pixel_buffer_pool(ctx, w, h, target_ostype) != noErr) return NULL;
    CVPixelBufferPoolRef pool = VTDecoderSessionGetPixelBufferPool(ctx->session);
    if (!pool) return NULL;

    CVPixelBufferRef pb = NULL;
    if (CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &pb) != kCVReturnSuccess || !pb) {
        return NULL;
    }

    OSType actual_fmt = CVPixelBufferGetPixelFormatType(pb);
    Boolean match_nv12 = (sw_fmt == g_fmt_nv12) &&
                         (actual_fmt == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
                          actual_fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange);
    Boolean match_p010 = (sw_fmt == g_fmt_p010le) &&
                         (actual_fmt == (OSType)0x78343230 || actual_fmt == (OSType)0x78663230);
    if ((!match_nv12 && !match_p010) || CVPixelBufferGetPlaneCount(pb) < 2) {
        CFRelease(pb);
        return NULL;
    }

    if (CVPixelBufferLockBaseAddress(pb, 0) != kCVReturnSuccess) {
        CFRelease(pb);
        return NULL;
    }

    uint8_t *dst_y = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
    size_t bpr_y = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
    uint8_t *dst_uv = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
    size_t bpr_uv = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
    size_t min_row = (sw_fmt == g_fmt_p010le) ? ((size_t)w * 2) : (size_t)w;
    if (bpr_y < min_row) {
        CVPixelBufferUnlockBaseAddress(pb, 0);
        CFRelease(pb);
        return NULL;
    }

    av_frame_unref(ctx->sw_frame);
    *(uint8_t **)(ctx->sw_frame + 0x00) = dst_y;
    *(uint8_t **)(ctx->sw_frame + 0x08) = dst_uv;
    *(int *)(ctx->sw_frame + 0x40) = (int)bpr_y;
    *(int *)(ctx->sw_frame + 0x44) = (int)bpr_uv;
    *(int *)(ctx->sw_frame + 0x68) = w;
    *(int *)(ctx->sw_frame + 0x6c) = h;
    *(int *)(ctx->sw_frame + 0x74) = sw_fmt;
    *(AVBufferRef **)(ctx->sw_frame + 0xb8) = av_buffer_create(dst_y, bpr_y * (size_t)h, noop_buf_free, NULL, 0);

    pthread_mutex_lock(&g_vcn_lock);
    int trc = av_hwframe_transfer_data(ctx->sw_frame, hw_frame, 0);
    pthread_mutex_unlock(&g_vcn_lock);

    av_frame_unref(ctx->sw_frame);
    CVPixelBufferUnlockBaseAddress(pb, 0);

    if (trc < 0) {
        CFRelease(pb);
        return NULL;
    }
    if (!g_in_process_client || !strix_is_chromium_process()) {
        attach_color_properties(ctx->format_desc, pb, ctx->is_bt2020);
    }
    return pb;
}

static int transfer_hwframe_reusable(StrixDecoderCtx *ctx, uint8_t *hw_src) {
    int w = *(int *)(hw_src + 0x68);
    int h = *(int *)(hw_src + 0x6c);
    AVBufferRef *hw_fctx = *(AVBufferRef **)(hw_src + 0x148);
    int sw_fmt = ctx->is_10bit ? g_fmt_p010le : g_fmt_nv12;

    if (w > 0 && h > 0 && hw_fctx && sw_fmt >= 0) {
        int ls = ((w * (ctx->is_10bit ? 2 : 1)) + 255) & ~255;
        size_t y_bytes = (size_t)ls * (size_t)h;
        size_t uv_bytes = (size_t)ls * (size_t)((h + 1) / 2);
        size_t need = (y_bytes + uv_bytes + 4095u) & ~(size_t)4095u;

        if (need > ctx->scratch_cap) {
            if (ctx->scratch_buf) {
                free(ctx->scratch_buf);
                ctx->scratch_buf = NULL;
                ctx->scratch_cap = 0;
            }
            void *p = NULL;
            if (posix_memalign(&p, 4096, need) == 0 && p) {
                ctx->scratch_buf = (uint8_t *)p;
                ctx->scratch_cap = need;
            }
        }
        if (ctx->scratch_buf) {
            av_frame_unref(ctx->sw_frame);
            *(uint8_t **)(ctx->sw_frame + 0x00) = ctx->scratch_buf;
            *(uint8_t **)(ctx->sw_frame + 0x08) = ctx->scratch_buf + y_bytes;
            *(int *)(ctx->sw_frame + 0x40) = ls;
            *(int *)(ctx->sw_frame + 0x44) = ls;
            *(int *)(ctx->sw_frame + 0x68) = w;
            *(int *)(ctx->sw_frame + 0x6c) = h;
            *(int *)(ctx->sw_frame + 0x74) = sw_fmt;
            *(AVBufferRef **)(ctx->sw_frame + 0xb8) = av_buffer_create(ctx->scratch_buf, need, noop_buf_free, NULL, 0);

            pthread_mutex_lock(&g_vcn_lock);
            int trc = av_hwframe_transfer_data(ctx->sw_frame, hw_src, 0);
            pthread_mutex_unlock(&g_vcn_lock);
            if (trc == 0) return 0;
            if (trc == STRIX_AVERROR_EXTERNAL) return trc;
        }
    }

    // Fallback to FFmpeg-allocated transfer buffer if format changed mid-stream
    pthread_mutex_lock(&g_vcn_lock);
    av_frame_unref(ctx->sw_frame);
    int trc = av_hwframe_transfer_data(ctx->sw_frame, hw_src, 0);
    pthread_mutex_unlock(&g_vcn_lock);
    return trc;
}

static void strix_fail_everything(StrixDecoderCtx *ctx, OSStatus err, VTDecodeInfoFlags base_info) {
    strix_capture_clear(ctx);
    strix_open_discard(ctx, err, base_info);
    strix_held_fail_all(ctx, err, base_info);
    fail_all_pending_locked(ctx, err, base_info);
}

static OSStatus strix_direct_finish_picture(StrixDecoderCtx *ctx, uint8_t *pic_frame, VTDecodeFrameRef fref,
                                            int dnd, int64_t pts_key, uint64_t seq, VTDecodeInfoFlags base_info) {
    if (dnd) {
        av_frame_free((void **)&pic_frame);
        if (ctx->session && fref) {
            VTDecoderSessionEmitDecodedFrame(ctx->session, fref, noErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
        }
        return noErr;
    }
    if (ctx->avctx) {
        int vis_w = *(int *)(ctx->avctx + 0x70);
        int vis_h = *(int *)(ctx->avctx + 0x74);
        int cur_w = *(int *)(pic_frame + 0x68);
        int cur_h = *(int *)(pic_frame + 0x6c);
        if (vis_w > 0 && vis_h > 0 && vis_w <= cur_w && vis_h <= cur_h) {
            *(int *)(pic_frame + 0x68) = vis_w;
            *(int *)(pic_frame + 0x6c) = vis_h;
        }
    }
    CVPixelBufferRef pb = NULL;
    int trc = transfer_hwframe_reusable(ctx, pic_frame);
    if (trc == 0) {
        ctx->consec_xfer_errors = 0;
        pb = copy_avframe_to_pixelbuffer(ctx, ctx->sw_frame);
    }
    av_frame_unref(ctx->sw_frame);
    av_frame_free((void **)&pic_frame);

    if (!pb) {
        strix_stat_add(STRIX_STAT_XFER_FAIL, 1);
        Boolean fatal_xfer = (trc == STRIX_AVERROR_EXTERNAL) ||
                             (trc < 0 && (!check_phx_vcn_up() || ++ctx->consec_xfer_errors >= 3));
        if (fatal_xfer) {
            atomic_store(&ctx->hw_broken, 1);
            invalidate_vulkan_device_cache();
            if (ctx->session && fref) {
                VTDecoderSessionEmitDecodedFrame(ctx->session, fref, kVTVideoDecoderMalfunctionErr,
                                                 kVTDecodeInfo_FrameDropped | base_info, NULL);
            }
            strix_fail_everything(ctx, kVTVideoDecoderMalfunctionErr, base_info);
            return kVTVideoDecoderMalfunctionErr;
        }
        if (ctx->session && fref) {
            VTDecoderSessionEmitDecodedFrame(ctx->session, fref, kVTAllocationFailedErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
        }
        return noErr;
    }

    if (ctx->temporal_processing) {
        strix_held_insert(ctx, fref, pb, pts_key, seq, base_info);
        return noErr;
    }
    if (ctx->session && fref) {
        VTDecoderSessionEmitDecodedFrame(ctx->session, fref, noErr, base_info, pb);
    }
    CFRelease(pb);
    strix_stat_add(STRIX_STAT_DIRECT_EMITS, 1);
    return noErr;
}

static OSStatus strix_direct_finish_open(StrixDecoderCtx *ctx, VTDecodeInfoFlags base_info) {
    if (!ctx->open_valid) return noErr;
    uint8_t *pic_frame = ctx->open_frame;
    VTDecodeFrameRef fref = ctx->open_ref;
    ctx->open_frame = NULL;
    ctx->open_ref = NULL;
    ctx->open_valid = false;
    return strix_direct_finish_picture(ctx, pic_frame, fref, ctx->open_dnd, ctx->open_pts, ctx->open_seq, base_info);
}

static OSStatus strix_direct_drain(StrixDecoderCtx *ctx, VTDecodeInfoFlags base_info) {
    while (1) {
        pthread_mutex_lock(&g_vcn_lock);
        g_active_hw_reject = &ctx->hw_format_rejected;
        g_active_capture = ctx;
        int rc = avcodec_receive_frame(ctx->avctx, ctx->hw_frame);
        g_active_capture = NULL;
        g_active_hw_reject = NULL;
        pthread_mutex_unlock(&g_vcn_lock);

        if (rc != 0) {
            if (rc == STRIX_AVERROR_EXTERNAL || atomic_load(&ctx->hw_format_rejected) != 0) {
                atomic_store(&ctx->hw_broken, 1);
                invalidate_vulkan_device_cache();
                strix_fail_everything(ctx, kVTVideoDecoderMalfunctionErr, base_info);
                return kVTVideoDecoderMalfunctionErr;
            }
            break;
        }
        int ffmt = *(int *)(ctx->hw_frame + 0x74);
        int64_t out_pts = *(int64_t *)(ctx->hw_frame + 0x88);
        av_frame_unref(ctx->hw_frame);
        if (ffmt != g_fmt_vulkan) {
            atomic_store(&ctx->hw_broken, 1);
            invalidate_vulkan_device_cache();
            strix_fail_everything(ctx, kVTVideoDecoderMalfunctionErr, base_info);
            return kVTVideoDecoderMalfunctionErr;
        }
        if (out_pts != AV_NOPTS_VAL && (!ctx->out_seen || out_pts > ctx->out_max_pts)) {
            ctx->out_max_pts = out_pts;
            ctx->out_seen = true;
        }
    }
    return noErr;
}

static OSStatus drain_received_frames(StrixDecoderCtx *ctx, VTDecodeInfoFlags base_info) {
    if (ctx->direct_mode) {
        return strix_direct_drain(ctx, base_info);
    }
    while (1) {
        pthread_mutex_lock(&g_vcn_lock);
        g_active_hw_reject = &ctx->hw_format_rejected;
        int rc = avcodec_receive_frame(ctx->avctx, ctx->hw_frame);
        g_active_hw_reject = NULL;
        pthread_mutex_unlock(&g_vcn_lock);

        if (rc != 0) {
            if (rc == STRIX_AVERROR_EXTERNAL || atomic_load(&ctx->hw_format_rejected) != 0) {
                atomic_store(&ctx->hw_broken, 1);
                invalidate_vulkan_device_cache();
                fail_all_pending_locked(ctx, kVTVideoDecoderMalfunctionErr, base_info);
                return kVTVideoDecoderMalfunctionErr;
            }
            break;
        }

        int64_t out_pts = *(int64_t *)(ctx->hw_frame + 0x88);
        int ffmt = *(int *)(ctx->hw_frame + 0x74);
        VTDecodeFrameRef fref = NULL;
        int dnd = 0;

        if (ffmt != g_fmt_vulkan) {
            av_frame_unref(ctx->hw_frame);
            atomic_store(&ctx->hw_broken, 1);
            invalidate_vulkan_device_cache();
            if (pop_pending_frame(ctx, out_pts, &fref, &dnd) == 0 && ctx->session && fref) {
                VTDecoderSessionEmitDecodedFrame(ctx->session, fref, kVTVideoDecoderMalfunctionErr,
                                                 kVTDecodeInfo_FrameDropped | base_info, NULL);
            }
            fail_all_pending_locked(ctx, kVTVideoDecoderMalfunctionErr, base_info);
            return kVTVideoDecoderMalfunctionErr;
        }

        if (pop_pending_frame(ctx, out_pts, &fref, &dnd) == 0 && ctx->session && fref) {
            if (dnd) {
                ctx->consec_xfer_errors = 0;
                VTDecoderSessionEmitDecodedFrame(ctx->session, fref, noErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
            } else {
                CVPixelBufferRef pb = NULL;
                int trc = transfer_hwframe_reusable(ctx, ctx->hw_frame);
                if (trc == 0) {
                    ctx->consec_xfer_errors = 0;
                    pb = copy_avframe_to_pixelbuffer(ctx, ctx->sw_frame);
                }
                av_frame_unref(ctx->sw_frame);
                if (pb) {
                    VTDecoderSessionEmitDecodedFrame(ctx->session, fref, noErr, base_info, pb);
                    CFRelease(pb);
                } else {
                    Boolean fatal_xfer = (trc == STRIX_AVERROR_EXTERNAL) ||
                                         (trc < 0 && (!check_phx_vcn_up() || ++ctx->consec_xfer_errors >= 3));
                    if (fatal_xfer) {
                        av_frame_unref(ctx->hw_frame);
                        atomic_store(&ctx->hw_broken, 1);
                        invalidate_vulkan_device_cache();
                        VTDecoderSessionEmitDecodedFrame(ctx->session, fref, kVTVideoDecoderMalfunctionErr,
                                                         kVTDecodeInfo_FrameDropped | base_info, NULL);
                        fail_all_pending_locked(ctx, kVTVideoDecoderMalfunctionErr, base_info);
                        return kVTVideoDecoderMalfunctionErr;
                    }
                    VTDecoderSessionEmitDecodedFrame(ctx->session, fref, kVTAllocationFailedErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
                }
            }
        }
        av_frame_unref(ctx->hw_frame);
    }
    return noErr;
}

static OSStatus flush_decoder_locked(StrixDecoderCtx *ctx, VTDecodeInfoFlags base_info) {
    if (atomic_load(&ctx->hw_broken) != 0) {
        strix_fail_everything(ctx, kVTVideoDecoderMalfunctionErr, base_info);
        ctx->has_last_ts = false;
        ctx->has_last_pts = false;
        return kVTVideoDecoderMalfunctionErr;
    }
    if (ctx->direct_mode) {
        OSStatus direct_err = strix_direct_finish_open(ctx, base_info);
        if (direct_err == noErr && ctx->avctx) {
            pthread_mutex_lock(&g_vcn_lock);
            g_active_hw_reject = &ctx->hw_format_rejected;
            avcodec_send_packet(ctx->avctx, NULL);
            g_active_hw_reject = NULL;
            pthread_mutex_unlock(&g_vcn_lock);
            direct_err = strix_direct_drain(ctx, base_info);
        }
        if (direct_err == noErr) {
            strix_held_emit_all(ctx, base_info);
        }
        if (ctx->avctx) {
            pthread_mutex_lock(&g_vcn_lock);
            avcodec_flush_buffers(ctx->avctx);
            pthread_mutex_unlock(&g_vcn_lock);
        }
        if (direct_err != noErr) {
            strix_fail_everything(ctx, direct_err, base_info);
        } else {
            strix_capture_clear(ctx);
            drop_all_pending(ctx);
        }
        ctx->out_seen = false;
        ctx->has_last_ts = false;
        ctx->has_last_pts = false;
        return direct_err;
    }
    OSStatus err = noErr;
    if (ctx->avctx) {
        pthread_mutex_lock(&g_vcn_lock);
        g_active_hw_reject = &ctx->hw_format_rejected;
        avcodec_send_packet(ctx->avctx, NULL);
        g_active_hw_reject = NULL;
        pthread_mutex_unlock(&g_vcn_lock);
        err = drain_received_frames(ctx, base_info);
        pthread_mutex_lock(&g_vcn_lock);
        avcodec_flush_buffers(ctx->avctx);
        pthread_mutex_unlock(&g_vcn_lock);
    }
    if (err != noErr) {
        fail_all_pending_locked(ctx, err, base_info);
    } else {
        drop_all_pending(ctx);
    }
    ctx->has_last_ts = false;
    ctx->has_last_pts = false;
    return err;
}

typedef struct {
    const uint8_t *data;
    size_t total_bits;
    size_t bit_pos;
    int error;
} StrixBitReader;

typedef struct {
    uint8_t *data;
    size_t cap_bytes;
    size_t bit_pos;
    int error;
} StrixBitWriter;

static uint32_t strix_br_read_bits(StrixBitReader *reader, int bit_count) {
    if (bit_count < 0 || bit_count > 32 || reader->error ||
        (size_t)bit_count > reader->total_bits - reader->bit_pos) {
        reader->error = 1;
        return 0;
    }
    uint32_t result = 0;
    for (int step_idx = 0; step_idx < bit_count; step_idx++) {
        size_t byte_idx = reader->bit_pos >> 3;
        uint32_t shift_amt = 7u - (uint32_t)(reader->bit_pos & 7u);
        result = (result << 1) | ((uint32_t)(reader->data[byte_idx] >> shift_amt) & 1u);
        reader->bit_pos++;
    }
    return result;
}

static void strix_br_skip_bits(StrixBitReader *reader, size_t bit_count) {
    if (reader->error || bit_count > reader->total_bits - reader->bit_pos) {
        reader->error = 1;
        return;
    }
    reader->bit_pos += bit_count;
}

static uint32_t strix_br_read_ue(StrixBitReader *reader) {
    int zero_count = 0;
    while (!reader->error && zero_count < 32) {
        uint32_t bit_val = strix_br_read_bits(reader, 1);
        if (bit_val != 0) break;
        zero_count++;
    }
    if (reader->error || zero_count >= 32) {
        reader->error = 1;
        return 0;
    }
    if (zero_count == 0) return 0;
    uint32_t suffix = strix_br_read_bits(reader, zero_count);
    if (reader->error) return 0;
    return ((1u << zero_count) - 1u) + suffix;
}

static int32_t strix_br_read_se(StrixBitReader *reader) {
    uint32_t code = strix_br_read_ue(reader);
    if (reader->error) return 0;
    if (code & 1u) return (int32_t)((code + 1u) >> 1);
    return -(int32_t)(code >> 1);
}

static void strix_bw_write_bit(StrixBitWriter *writer, uint32_t bit_val) {
    size_t byte_idx = writer->bit_pos >> 3;
    if (writer->error || byte_idx >= writer->cap_bytes) {
        writer->error = 1;
        return;
    }
    if ((writer->bit_pos & 7u) == 0) {
        writer->data[byte_idx] = 0;
    }
    if (bit_val & 1u) {
        uint32_t shift_amt = 7u - (uint32_t)(writer->bit_pos & 7u);
        writer->data[byte_idx] |= (uint8_t)(1u << shift_amt);
    }
    writer->bit_pos++;
}

static void strix_bw_write_ue(StrixBitWriter *writer, uint32_t val) {
    uint64_t code = (uint64_t)val + 1ULL;
    int bit_len = 0;
    uint64_t temp = code;
    while (temp > 0) {
        bit_len++;
        temp >>= 1;
    }
    for (int zero_idx = 0; zero_idx < bit_len - 1; zero_idx++) {
        strix_bw_write_bit(writer, 0);
    }
    for (int shift_idx = bit_len - 1; shift_idx >= 0; shift_idx--) {
        strix_bw_write_bit(writer, (uint32_t)((code >> shift_idx) & 1ULL));
    }
}

static void strix_bw_copy_bits(StrixBitWriter *writer, const uint8_t *src_rbsp, size_t start_bit, size_t end_bit) {
    for (size_t bit_idx = start_bit; bit_idx < end_bit; bit_idx++) {
        uint32_t shift_amt = 7u - (uint32_t)(bit_idx & 7u);
        uint32_t bit_val = ((uint32_t)(src_rbsp[bit_idx >> 3] >> shift_amt)) & 1u;
        strix_bw_write_bit(writer, bit_val);
    }
}

static size_t strix_epb_unescape(const uint8_t *src, size_t src_len, uint8_t *dst) {
    size_t dst_pos = 0;
    int zero_run = 0;
    for (size_t src_idx = 0; src_idx < src_len; src_idx++) {
        uint8_t byte_val = src[src_idx];
        if (zero_run == 2 && byte_val == 0x03u) {
            zero_run = 0;
            continue;
        }
        dst[dst_pos++] = byte_val;
        zero_run = (byte_val == 0x00u) ? (zero_run + 1) : 0;
    }
    return dst_pos;
}

static size_t strix_epb_escape(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap) {
    size_t dst_pos = 0;
    int zero_run = 0;
    for (size_t src_idx = 0; src_idx < src_len; src_idx++) {
        uint8_t byte_val = src[src_idx];
        if (zero_run == 2 && byte_val <= 0x03u) {
            if (dst_pos >= dst_cap) return 0;
            dst[dst_pos++] = 0x03u;
            zero_run = 0;
        }
        if (dst_pos >= dst_cap) return 0;
        dst[dst_pos++] = byte_val;
        zero_run = (byte_val == 0x00u) ? (zero_run + 1) : 0;
    }
    return dst_pos;
}

static int strix_rewrite_hevc_sps_nal(const uint8_t *nal, size_t nal_len, uint8_t **out_buf, size_t *out_len) {
    if (!nal || nal_len < 4 || ((nal[0] >> 1) & 0x3Fu) != 33u) return 0;
    uint8_t *rbsp = (uint8_t *)malloc(nal_len);
    if (!rbsp) return 0;
    size_t rbsp_len = strix_epb_unescape(nal + 2, nal_len - 2, rbsp);
    if (rbsp_len < 4) {
        free(rbsp);
        return 0;
    }

    StrixBitReader reader = { rbsp, rbsp_len * 8u, 0, 0 };
    (void)strix_br_read_bits(&reader, 4);
    uint32_t max_sub_layers_minus1 = strix_br_read_bits(&reader, 3);
    (void)strix_br_read_bits(&reader, 1);
    if (reader.error || max_sub_layers_minus1 > 6u) {
        free(rbsp);
        return 0;
    }

    strix_br_skip_bits(&reader, 96u);
    uint32_t sub_profile_present[8] = { 0 };
    uint32_t sub_level_present[8] = { 0 };
    for (uint32_t sub_idx = 0; sub_idx < max_sub_layers_minus1; sub_idx++) {
        sub_profile_present[sub_idx] = strix_br_read_bits(&reader, 1);
        sub_level_present[sub_idx] = strix_br_read_bits(&reader, 1);
    }
    if (max_sub_layers_minus1 > 0u) {
        strix_br_skip_bits(&reader, (size_t)(8u - max_sub_layers_minus1) * 2u);
    }
    for (uint32_t sub_idx = 0; sub_idx < max_sub_layers_minus1; sub_idx++) {
        if (sub_profile_present[sub_idx]) strix_br_skip_bits(&reader, 88u);
        if (sub_level_present[sub_idx]) strix_br_skip_bits(&reader, 8u);
    }

    (void)strix_br_read_ue(&reader);
    uint32_t chroma_format_idc = strix_br_read_ue(&reader);
    if (chroma_format_idc == 3u) (void)strix_br_read_bits(&reader, 1);
    (void)strix_br_read_ue(&reader);
    (void)strix_br_read_ue(&reader);
    if (strix_br_read_bits(&reader, 1) != 0u) {
        (void)strix_br_read_ue(&reader);
        (void)strix_br_read_ue(&reader);
        (void)strix_br_read_ue(&reader);
        (void)strix_br_read_ue(&reader);
    }
    (void)strix_br_read_ue(&reader);
    (void)strix_br_read_ue(&reader);
    (void)strix_br_read_ue(&reader);
    uint32_t sub_ordering_present = strix_br_read_bits(&reader, 1);
    size_t order_start_bit = reader.bit_pos;

    uint32_t first_layer = sub_ordering_present ? 0u : max_sub_layers_minus1;
    uint32_t dec_buf_minus1[8] = { 0 };
    uint32_t layer_count = 0;
    int need_modify = 0;
    for (uint32_t layer_idx = first_layer; layer_idx <= max_sub_layers_minus1; layer_idx++) {
        dec_buf_minus1[layer_count++] = strix_br_read_ue(&reader);
        uint32_t orig_reorder = strix_br_read_ue(&reader);
        uint32_t orig_latency = strix_br_read_ue(&reader);
        if (orig_reorder != 0u || orig_latency != 0u) need_modify = 1;
    }
    size_t order_end_bit = reader.bit_pos;
    if (reader.error || !need_modify || order_end_bit >= reader.total_bits) {
        free(rbsp);
        return 0;
    }

    size_t last_one_bit = 0;
    int found_stop_bit = 0;
    for (size_t scan_pos = reader.total_bits; scan_pos > order_end_bit; scan_pos--) {
        size_t bit_idx = scan_pos - 1u;
        uint32_t shift_amt = 7u - (uint32_t)(bit_idx & 7u);
        if (((rbsp[bit_idx >> 3] >> shift_amt) & 1u) != 0u) {
            last_one_bit = bit_idx;
            found_stop_bit = 1;
            break;
        }
    }
    if (!found_stop_bit) {
        free(rbsp);
        return 0;
    }

    size_t new_rbsp_cap = rbsp_len + 64u;
    uint8_t *new_rbsp = (uint8_t *)calloc(1, new_rbsp_cap);
    if (!new_rbsp) {
        free(rbsp);
        return 0;
    }
    StrixBitWriter writer = { new_rbsp, new_rbsp_cap, 0, 0 };
    strix_bw_copy_bits(&writer, rbsp, 0u, order_start_bit);
    for (uint32_t layer_idx = 0; layer_idx < layer_count; layer_idx++) {
        strix_bw_write_ue(&writer, dec_buf_minus1[layer_idx]);
        strix_bw_write_ue(&writer, 0u);
        strix_bw_write_ue(&writer, 0u);
    }
    strix_bw_copy_bits(&writer, rbsp, order_end_bit, last_one_bit + 1u);
    while ((writer.bit_pos & 7u) != 0u) {
        strix_bw_write_bit(&writer, 0u);
    }
    free(rbsp);
    if (writer.error || writer.bit_pos == 0u) {
        free(new_rbsp);
        return 0;
    }
    size_t new_rbsp_len = writer.bit_pos >> 3;
    size_t escaped_cap = 2u + new_rbsp_len * 2u + 16u;
    uint8_t *escaped = (uint8_t *)malloc(escaped_cap);
    if (!escaped) {
        free(new_rbsp);
        return 0;
    }
    escaped[0] = nal[0];
    escaped[1] = nal[1];
    size_t esc_body_len = strix_epb_escape(new_rbsp, new_rbsp_len, escaped + 2, escaped_cap - 2u);
    free(new_rbsp);
    if (esc_body_len == 0u) {
        free(escaped);
        return 0;
    }
    *out_buf = escaped;
    *out_len = 2u + esc_body_len;
    return 1;
}

static void strix_h264_skip_hrd(StrixBitReader *reader) {
    uint32_t cpb_cnt_minus1 = strix_br_read_ue(reader);
    if (reader->error || cpb_cnt_minus1 > 31u) {
        reader->error = 1;
        return;
    }
    strix_br_skip_bits(reader, 8u);
    for (uint32_t cpb_idx = 0; cpb_idx <= cpb_cnt_minus1 && !reader->error; cpb_idx++) {
        (void)strix_br_read_ue(reader);
        (void)strix_br_read_ue(reader);
        strix_br_skip_bits(reader, 1u);
    }
    strix_br_skip_bits(reader, 20u);
}

static int strix_h264_sps_read_head(StrixBitReader *reader_ptr) {
    StrixBitReader reader = *reader_ptr;
    uint32_t profile_idc = strix_br_read_bits(&reader, 8);
    strix_br_skip_bits(&reader, 16u);
    (void)strix_br_read_ue(&reader);
    if (profile_idc == 100u || profile_idc == 110u || profile_idc == 122u || profile_idc == 244u ||
        profile_idc == 44u || profile_idc == 83u || profile_idc == 86u || profile_idc == 118u ||
        profile_idc == 128u || profile_idc == 138u || profile_idc == 139u || profile_idc == 134u ||
        profile_idc == 135u) {
        uint32_t chroma_format_idc = strix_br_read_ue(&reader);
        if (chroma_format_idc == 3u) strix_br_skip_bits(&reader, 1u);
        (void)strix_br_read_ue(&reader);
        (void)strix_br_read_ue(&reader);
        strix_br_skip_bits(&reader, 1u);
        if (strix_br_read_bits(&reader, 1) != 0u) {
            uint32_t list_count = (chroma_format_idc != 3u) ? 8u : 12u;
            for (uint32_t list_idx = 0; list_idx < list_count && !reader.error; list_idx++) {
                if (strix_br_read_bits(&reader, 1) != 0u) {
                    uint32_t list_size = (list_idx < 6u) ? 16u : 64u;
                    int32_t last_scale = 8;
                    int32_t next_scale = 8;
                    for (uint32_t elem_idx = 0; elem_idx < list_size && !reader.error; elem_idx++) {
                        if (next_scale != 0) {
                            int32_t delta_scale = strix_br_read_se(&reader);
                            next_scale = (last_scale + delta_scale + 256) % 256;
                        }
                        last_scale = (next_scale == 0) ? last_scale : next_scale;
                    }
                }
            }
        }
    }
    (void)strix_br_read_ue(&reader);
    uint32_t poc_type = strix_br_read_ue(&reader);
    if (poc_type == 0u) {
        (void)strix_br_read_ue(&reader);
    } else if (poc_type == 1u) {
        strix_br_skip_bits(&reader, 1u);
        (void)strix_br_read_se(&reader);
        (void)strix_br_read_se(&reader);
        uint32_t num_ref_cycle = strix_br_read_ue(&reader);
        if (num_ref_cycle > 256u) {
            *reader_ptr = reader;
            return -1;
        }
        for (uint32_t cycle_idx = 0; cycle_idx < num_ref_cycle && !reader.error; cycle_idx++) {
            (void)strix_br_read_se(&reader);
        }
    }
    (void)strix_br_read_ue(&reader);
    strix_br_skip_bits(&reader, 1u);
    (void)strix_br_read_ue(&reader);
    (void)strix_br_read_ue(&reader);
    uint32_t frame_mbs_only = strix_br_read_bits(&reader, 1);
    if (frame_mbs_only == 0u) {
        strix_br_skip_bits(&reader, 1u);
    }
    *reader_ptr = reader;
    if (reader.error) return -1;
    return frame_mbs_only ? 1 : 0;
}

static int strix_h264_sps_progressive(const uint8_t *nal, size_t nal_len) {
    if (!nal || nal_len < 4 || (nal[0] & 0x1Fu) != 7u) return -1;
    uint8_t *rbsp = (uint8_t *)malloc(nal_len);
    if (!rbsp) return -1;
    size_t rbsp_len = strix_epb_unescape(nal + 1, nal_len - 1, rbsp);
    int result = -1;
    if (rbsp_len >= 4) {
        StrixBitReader reader = { rbsp, rbsp_len * 8u, 0, 0 };
        result = strix_h264_sps_read_head(&reader);
    }
    free(rbsp);
    return result;
}

static int strix_h264_avcc_progressive(const uint8_t *avcc, size_t avcc_len) {
    if (!avcc || avcc_len < 8) return -1;
    int sps_total = avcc[5] & 0x1F;
    size_t pos = 6;
    int result = -1;
    for (int sps_idx = 0; sps_idx < sps_total; sps_idx++) {
        if (pos + 2 > avcc_len) break;
        size_t sps_len = ((size_t)avcc[pos] << 8) | (size_t)avcc[pos + 1];
        pos += 2;
        if (pos + sps_len > avcc_len) break;
        int sps_result = strix_h264_sps_progressive(avcc + pos, sps_len);
        if (sps_result == 0) return 0;
        if (sps_result == 1) result = 1;
        pos += sps_len;
    }
    return result;
}

static int strix_rewrite_h264_sps_nal(const uint8_t *nal, size_t nal_len, uint8_t **out_buf, size_t *out_len) {
    if (!nal || nal_len < 4 || (nal[0] & 0x1Fu) != 7u) return 0;
    uint8_t *rbsp = (uint8_t *)malloc(nal_len);
    if (!rbsp) return 0;
    size_t rbsp_len = strix_epb_unescape(nal + 1, nal_len - 1, rbsp);
    if (rbsp_len < 4) {
        free(rbsp);
        return 0;
    }

    StrixBitReader reader = { rbsp, rbsp_len * 8u, 0, 0 };
    if (strix_h264_sps_read_head(&reader) < 0) {
        free(rbsp);
        return 0;
    }
    strix_br_skip_bits(&reader, 1u);
    if (strix_br_read_bits(&reader, 1) != 0u) {
        (void)strix_br_read_ue(&reader);
        (void)strix_br_read_ue(&reader);
        (void)strix_br_read_ue(&reader);
        (void)strix_br_read_ue(&reader);
    }
    uint32_t vui_present = strix_br_read_bits(&reader, 1);
    if (reader.error || vui_present == 0u) {
        free(rbsp);
        return 0;
    }
    if (strix_br_read_bits(&reader, 1) != 0u) {
        uint32_t aspect_idc = strix_br_read_bits(&reader, 8);
        if (aspect_idc == 255u) strix_br_skip_bits(&reader, 32u);
    }
    if (strix_br_read_bits(&reader, 1) != 0u) strix_br_skip_bits(&reader, 1u);
    if (strix_br_read_bits(&reader, 1) != 0u) {
        strix_br_skip_bits(&reader, 4u);
        if (strix_br_read_bits(&reader, 1) != 0u) strix_br_skip_bits(&reader, 24u);
    }
    if (strix_br_read_bits(&reader, 1) != 0u) {
        (void)strix_br_read_ue(&reader);
        (void)strix_br_read_ue(&reader);
    }
    if (strix_br_read_bits(&reader, 1) != 0u) strix_br_skip_bits(&reader, 65u);
    uint32_t nal_hrd_present = strix_br_read_bits(&reader, 1);
    if (nal_hrd_present != 0u) strix_h264_skip_hrd(&reader);
    uint32_t vcl_hrd_present = strix_br_read_bits(&reader, 1);
    if (vcl_hrd_present != 0u) strix_h264_skip_hrd(&reader);
    if (nal_hrd_present != 0u || vcl_hrd_present != 0u) strix_br_skip_bits(&reader, 1u);
    strix_br_skip_bits(&reader, 1u);

    size_t bstr_bit_pos = reader.bit_pos;
    uint32_t bstr_flag = strix_br_read_bits(&reader, 1);
    if (reader.error || bstr_flag == 0u) {
        free(rbsp);
        return 0;
    }
    strix_br_skip_bits(&reader, 1u);
    (void)strix_br_read_ue(&reader);
    (void)strix_br_read_ue(&reader);
    (void)strix_br_read_ue(&reader);
    (void)strix_br_read_ue(&reader);
    uint32_t orig_reorder = strix_br_read_ue(&reader);
    (void)strix_br_read_ue(&reader);
    if (reader.error || orig_reorder == 0u) {
        free(rbsp);
        return 0;
    }

    size_t new_rbsp_cap = rbsp_len + 16u;
    uint8_t *new_rbsp = (uint8_t *)calloc(1, new_rbsp_cap);
    if (!new_rbsp) {
        free(rbsp);
        return 0;
    }
    StrixBitWriter writer = { new_rbsp, new_rbsp_cap, 0, 0 };
    strix_bw_copy_bits(&writer, rbsp, 0u, bstr_bit_pos);
    strix_bw_write_bit(&writer, 0u);
    strix_bw_write_bit(&writer, 1u);
    while ((writer.bit_pos & 7u) != 0u) {
        strix_bw_write_bit(&writer, 0u);
    }
    free(rbsp);
    if (writer.error || writer.bit_pos == 0u) {
        free(new_rbsp);
        return 0;
    }
    size_t new_rbsp_len = writer.bit_pos >> 3;
    size_t escaped_cap = 1u + new_rbsp_len * 2u + 16u;
    uint8_t *escaped = (uint8_t *)malloc(escaped_cap);
    if (!escaped) {
        free(new_rbsp);
        return 0;
    }
    escaped[0] = nal[0];
    size_t esc_body_len = strix_epb_escape(new_rbsp, new_rbsp_len, escaped + 1, escaped_cap - 1u);
    free(new_rbsp);
    if (esc_body_len == 0u) {
        free(escaped);
        return 0;
    }
    *out_buf = escaped;
    *out_len = 1u + esc_body_len;
    return 1;
}

static int strix_buf_append(uint8_t **buf_ptr, size_t *len_ptr, size_t *cap_ptr, const uint8_t *src, size_t add_len) {
    if (*len_ptr + add_len > *cap_ptr) {
        size_t next_cap = (*cap_ptr == 0u) ? 256u : *cap_ptr;
        while (next_cap < *len_ptr + add_len) next_cap *= 2u;
        uint8_t *grown = (uint8_t *)realloc(*buf_ptr, next_cap);
        if (!grown) return 0;
        *buf_ptr = grown;
        *cap_ptr = next_cap;
    }
    memcpy(*buf_ptr + *len_ptr, src, add_len);
    *len_ptr += add_len;
    return 1;
}

static int strix_rewrite_hvcc_extradata(const uint8_t *src, size_t src_len, uint8_t **out_buf, size_t *out_len) {
    if (!src || src_len < 23u) return 0;
    uint8_t num_arrays = src[22];
    uint8_t *dst = NULL;
    size_t dst_len = 0;
    size_t dst_cap = 0;
    if (!strix_buf_append(&dst, &dst_len, &dst_cap, src, 23u)) return 0;
    size_t pos = 23u;
    int any_modified = 0;
    for (uint32_t arr_idx = 0; arr_idx < num_arrays; arr_idx++) {
        if (pos + 3u > src_len) {
            free(dst);
            return 0;
        }
        uint8_t arr_hdr = src[pos];
        uint8_t nal_type = arr_hdr & 0x3Fu;
        uint16_t num_nalus = (uint16_t)(((uint16_t)src[pos + 1] << 8) | src[pos + 2]);
        if (!strix_buf_append(&dst, &dst_len, &dst_cap, src + pos, 3u)) {
            free(dst);
            return 0;
        }
        pos += 3u;
        for (uint32_t nal_idx = 0; nal_idx < num_nalus; nal_idx++) {
            if (pos + 2u > src_len) {
                free(dst);
                return 0;
            }
            uint16_t nal_len = (uint16_t)(((uint16_t)src[pos] << 8) | src[pos + 1]);
            pos += 2u;
            if (pos + nal_len > src_len) {
                free(dst);
                return 0;
            }
            const uint8_t *nal_ptr = src + pos;
            pos += nal_len;
            uint8_t *rewritten = NULL;
            size_t rewritten_len = 0;
            if (nal_type == 33u && strix_rewrite_hevc_sps_nal(nal_ptr, nal_len, &rewritten, &rewritten_len) &&
                rewritten_len <= 0xFFFFu) {
                uint8_t len_be[2] = { (uint8_t)(rewritten_len >> 8), (uint8_t)(rewritten_len & 0xFFu) };
                int ok_hdr = strix_buf_append(&dst, &dst_len, &dst_cap, len_be, 2u);
                int ok_body = ok_hdr && strix_buf_append(&dst, &dst_len, &dst_cap, rewritten, rewritten_len);
                free(rewritten);
                if (!ok_body) {
                    free(dst);
                    return 0;
                }
                any_modified = 1;
            } else {
                if (rewritten) free(rewritten);
                uint8_t len_be[2] = { (uint8_t)(nal_len >> 8), (uint8_t)(nal_len & 0xFFu) };
                if (!strix_buf_append(&dst, &dst_len, &dst_cap, len_be, 2u) ||
                    !strix_buf_append(&dst, &dst_len, &dst_cap, nal_ptr, nal_len)) {
                    free(dst);
                    return 0;
                }
            }
        }
    }
    if (!any_modified) {
        free(dst);
        return 0;
    }
    *out_buf = dst;
    *out_len = dst_len;
    return 1;
}

static int strix_rewrite_avcc_extradata(const uint8_t *src, size_t src_len, uint8_t **out_buf, size_t *out_len) {
    if (!src || src_len < 7u) return 0;
    uint8_t num_sps = src[5] & 0x1Fu;
    uint8_t *dst = NULL;
    size_t dst_len = 0;
    size_t dst_cap = 0;
    if (!strix_buf_append(&dst, &dst_len, &dst_cap, src, 6u)) return 0;
    size_t pos = 6u;
    int any_modified = 0;
    for (uint32_t sps_idx = 0; sps_idx < num_sps; sps_idx++) {
        if (pos + 2u > src_len) {
            free(dst);
            return 0;
        }
        uint16_t sps_len = (uint16_t)(((uint16_t)src[pos] << 8) | src[pos + 1]);
        pos += 2u;
        if (pos + sps_len > src_len) {
            free(dst);
            return 0;
        }
        const uint8_t *sps_ptr = src + pos;
        pos += sps_len;
        uint8_t *rewritten = NULL;
        size_t rewritten_len = 0;
        if (strix_rewrite_h264_sps_nal(sps_ptr, sps_len, &rewritten, &rewritten_len) &&
            rewritten_len <= 0xFFFFu) {
            uint8_t len_be[2] = { (uint8_t)(rewritten_len >> 8), (uint8_t)(rewritten_len & 0xFFu) };
            int ok_hdr = strix_buf_append(&dst, &dst_len, &dst_cap, len_be, 2u);
            int ok_body = ok_hdr && strix_buf_append(&dst, &dst_len, &dst_cap, rewritten, rewritten_len);
            free(rewritten);
            if (!ok_body) {
                free(dst);
                return 0;
            }
            any_modified = 1;
        } else {
            if (rewritten) free(rewritten);
            uint8_t len_be[2] = { (uint8_t)(sps_len >> 8), (uint8_t)(sps_len & 0xFFu) };
            if (!strix_buf_append(&dst, &dst_len, &dst_cap, len_be, 2u) ||
                !strix_buf_append(&dst, &dst_len, &dst_cap, sps_ptr, sps_len)) {
                free(dst);
                return 0;
            }
        }
    }
    if (pos < src_len) {
        if (!strix_buf_append(&dst, &dst_len, &dst_cap, src + pos, src_len - pos)) {
            free(dst);
            return 0;
        }
    }
    if (!any_modified) {
        free(dst);
        return 0;
    }
    *out_buf = dst;
    *out_len = dst_len;
    return 1;
}

static uint32_t strix_read_be_len(const uint8_t *src, int len_size) {
    if (len_size == 4) {
        return ((uint32_t)src[0] << 24) | ((uint32_t)src[1] << 16) | ((uint32_t)src[2] << 8) | src[3];
    }
    if (len_size == 2) {
        return ((uint32_t)src[0] << 8) | src[1];
    }
    return (uint32_t)src[0];
}

static void strix_write_be_len(uint8_t *dst, int len_size, uint32_t val) {
    if (len_size == 4) {
        dst[0] = (uint8_t)(val >> 24);
        dst[1] = (uint8_t)(val >> 16);
        dst[2] = (uint8_t)(val >> 8);
        dst[3] = (uint8_t)(val & 0xFFu);
    } else if (len_size == 2) {
        dst[0] = (uint8_t)(val >> 8);
        dst[1] = (uint8_t)(val & 0xFFu);
    } else {
        dst[0] = (uint8_t)(val & 0xFFu);
    }
}

static int strix_rewrite_inband_sps(CMVideoCodecType codec_type, int nal_len_size,
                                    const uint8_t *src, size_t src_len,
                                    uint8_t **out_buf, size_t *out_len) {
    if (nal_len_size != 1 && nal_len_size != 2 && nal_len_size != 4) return 0;
    int is_h264 = (codec_type == kCMVideoCodecType_H264);
    int is_hevc = (!is_h264 && codec_type != kStrixCodecType_AV1 && codec_type != kStrixCodecType_VP9);
    if (!is_h264 && !is_hevc) return 0;

    size_t scan_pos = 0;
    int found_sps = 0;
    while (scan_pos + (size_t)nal_len_size <= src_len) {
        uint32_t nal_len = strix_read_be_len(src + scan_pos, nal_len_size);
        if (nal_len == 0u || scan_pos + (size_t)nal_len_size + nal_len > src_len) return 0;
        const uint8_t *nal_ptr = src + scan_pos + nal_len_size;
        if (is_hevc && nal_len >= 4u && ((nal_ptr[0] >> 1) & 0x3Fu) == 33u) found_sps = 1;
        if (is_h264 && nal_len >= 4u && (nal_ptr[0] & 0x1Fu) == 7u) found_sps = 1;
        scan_pos += (size_t)nal_len_size + nal_len;
    }
    if (!found_sps || scan_pos != src_len) return 0;

    uint32_t max_len_val = (nal_len_size == 4) ? 0xFFFFFFFFu : ((nal_len_size == 2) ? 0xFFFFu : 0xFFu);
    uint8_t *dst = NULL;
    size_t dst_len = 0;
    size_t dst_cap = 0;
    size_t pos = 0;
    int any_modified = 0;
    while (pos + (size_t)nal_len_size <= src_len) {
        uint32_t nal_len = strix_read_be_len(src + pos, nal_len_size);
        const uint8_t *nal_ptr = src + pos + nal_len_size;
        uint8_t *rewritten = NULL;
        size_t rewritten_len = 0;
        int did_rewrite = 0;
        if (is_hevc && nal_len >= 4u && ((nal_ptr[0] >> 1) & 0x3Fu) == 33u) {
            did_rewrite = strix_rewrite_hevc_sps_nal(nal_ptr, nal_len, &rewritten, &rewritten_len);
        } else if (is_h264 && nal_len >= 4u && (nal_ptr[0] & 0x1Fu) == 7u) {
            did_rewrite = strix_rewrite_h264_sps_nal(nal_ptr, nal_len, &rewritten, &rewritten_len);
        }
        if (did_rewrite && rewritten && rewritten_len <= max_len_val) {
            uint8_t prefix_bytes[4];
            strix_write_be_len(prefix_bytes, nal_len_size, (uint32_t)rewritten_len);
            int ok_hdr = strix_buf_append(&dst, &dst_len, &dst_cap, prefix_bytes, (size_t)nal_len_size);
            int ok_body = ok_hdr && strix_buf_append(&dst, &dst_len, &dst_cap, rewritten, rewritten_len);
            free(rewritten);
            if (!ok_body) {
                free(dst);
                return 0;
            }
            any_modified = 1;
        } else {
            if (rewritten) free(rewritten);
            if (!strix_buf_append(&dst, &dst_len, &dst_cap, src + pos, (size_t)nal_len_size + nal_len)) {
                free(dst);
                return 0;
            }
        }
        pos += (size_t)nal_len_size + nal_len;
    }
    if (!any_modified) {
        free(dst);
        return 0;
    }
    *out_buf = dst;
    *out_len = dst_len;
    return 1;
}

static CFDataRef copy_codec_extradata(CMFormatDescriptionRef fmt, CMVideoCodecType codec_type) {
    if (!fmt) return NULL;
    CFDictionaryRef atoms = (CFDictionaryRef)CMFormatDescriptionGetExtension(
        fmt, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms
    );
    if (!atoms || CFGetTypeID(atoms) != CFDictionaryGetTypeID()) return NULL;
    CFStringRef key = (codec_type == kCMVideoCodecType_H264) ? CFSTR("avcC")
                    : (codec_type == kStrixCodecType_AV1)  ? CFSTR("av1C")
                    : (codec_type == kStrixCodecType_VP9)  ? CFSTR("vpcC")
                                                           : CFSTR("hvcC");
    CFDataRef data = (CFDataRef)CFDictionaryGetValue(atoms, key);
    if (!data || CFGetTypeID(data) != CFDataGetTypeID()) return NULL;
    return (CFDataRef)CFRetain(data);
}

static Boolean format_has_dolby_vision_atoms(CMFormatDescriptionRef format_desc) {
    if (!format_desc) {
        return false;
    }
    if (CMFormatDescriptionGetExtension(format_desc, CFSTR("dvcC")) != NULL ||
        CMFormatDescriptionGetExtension(format_desc, CFSTR("dvvC")) != NULL) {
        return true;
    }
    CFDictionaryRef ext_atoms = (CFDictionaryRef)CMFormatDescriptionGetExtension(
        format_desc, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms
    );
    if (ext_atoms && CFGetTypeID(ext_atoms) == CFDictionaryGetTypeID()) {
        if (CFDictionaryGetValue(ext_atoms, CFSTR("dvcC")) != NULL ||
            CFDictionaryGetValue(ext_atoms, CFSTR("dvvC")) != NULL) {
            return true;
        }
    }
    return false;
}

static OSStatus open_ffmpeg_vcn_locked(StrixDecoderCtx *ctx, CMVideoFormatDescriptionRef fmt) {
    CMVideoDimensions dim = CMVideoFormatDescriptionGetDimensions(fmt);
    int max_w = (ctx->codec_type == kCMVideoCodecType_H264) ? 4096 : 8192;
    int max_h = (ctx->codec_type == kCMVideoCodecType_H264) ? 4096 : 4352;
    if (dim.width < 64 || dim.height < 64 || dim.width > max_w || dim.height > max_h) {
        return kVTVideoDecoderUnsupportedDataFormatErr;
    }
    if (ctx->codec_type == kCMVideoCodecType_HEVC) {
        CMVideoCodecType media_subtype = CMFormatDescriptionGetMediaSubType(fmt);
        if (media_subtype != (CMVideoCodecType)'hev1' && format_has_dolby_vision_atoms(fmt)) {
            return kVTVideoDecoderUnsupportedDataFormatErr;
        }
    }

    CFDataRef extra = copy_codec_extradata(fmt, ctx->codec_type);
    Boolean vp9_is_10bit = false;

    // Reject H.264 >8-bit profiles (Hi10P / Hi422P / Hi444PP) so Apple SW handles them cleanly
    if (ctx->codec_type == kCMVideoCodecType_H264 && extra && CFDataGetLength(extra) >= 4) {
        const uint8_t *p = CFDataGetBytePtr(extra);
        uint8_t profile_idc = p[1];
        if (profile_idc == 110 || profile_idc == 122 || profile_idc == 244 || profile_idc == 44) {
            CFRelease(extra);
            return kVTVideoDecoderUnsupportedDataFormatErr;
        }
    }
    // AV1: VCN 4.0.5 decodes Main profile (seq_profile 0) 8/10-bit 4:2:0 only.
    if (ctx->codec_type == kStrixCodecType_AV1) {
        if (!extra || CFDataGetLength(extra) < 4) {
            if (extra) CFRelease(extra);
            return kVTVideoDecoderUnsupportedDataFormatErr;
        }
        const uint8_t *p = CFDataGetBytePtr(extra);
        uint8_t seq_profile = p[1] >> 5;
        uint8_t twelve_bit  = (p[2] >> 5) & 1;
        if ((p[0] & 0x80) == 0 || seq_profile != 0 || twelve_bit) {
            CFRelease(extra);
            return kVTVideoDecoderUnsupportedDataFormatErr;
        }
    }
    // VP9: VCN 4.0.5 decodes Profile 0 (8-bit 4:2:0) and Profile 2 (10-bit 4:2:0).
    // vpcC may be a 12-byte ISO FullBox (version=1, flags=0, profile at byte 4, bitDepth<<4 at byte 6)
    // or an 8-byte payload (profile at byte 0, bitDepth<<4 at byte 2).
    if (ctx->codec_type == kStrixCodecType_VP9 && extra) {
        CFIndex elen = CFDataGetLength(extra);
        const uint8_t *p = CFDataGetBytePtr(extra);
        int off = (elen >= 12 && p[0] == 1 && p[1] == 0 && p[2] == 0 && p[3] == 0) ? 4 : 0;
        if (elen >= off + 4) {
            uint8_t vp9_prof = p[off + 0];
            uint8_t vp9_bd   = p[off + 2] >> 4;
            uint8_t vp9_sub  = (p[off + 2] >> 1) & 0x7;
            if ((vp9_prof != 0 && vp9_prof != 2) || vp9_bd > 10 || vp9_sub > 1) {
                CFRelease(extra);
                return kVTVideoDecoderUnsupportedDataFormatErr;
            }
            vp9_is_10bit = (vp9_prof == 2 || vp9_bd == 10);
        }
    }
    if (ctx->codec_type == kStrixCodecType_VP9 && !vp9_is_10bit) {
        CFTypeRef bpc = CMFormatDescriptionGetExtension(fmt, CFSTR("BitsPerComponent"));
        int bpc_val = 8;
        if (bpc && CFGetTypeID(bpc) == CFNumberGetTypeID()) {
            CFNumberGetValue((CFNumberRef)bpc, kCFNumberIntType, &bpc_val);
            if (bpc_val > 10) {
                if (extra) CFRelease(extra);
                return kVTVideoDecoderUnsupportedDataFormatErr;
            }
            if (bpc_val == 10) vp9_is_10bit = true;
        }
    }

    AVBufferRef *vk_dev = acquire_vulkan_device(ctx->codec_type);
    if (!vk_dev) {
        if (extra) CFRelease(extra);
        return kVTVideoDecoderNotAvailableNowErr;
    }

    const char *cname = (ctx->codec_type == kCMVideoCodecType_H264) ? "h264"
                      : (ctx->codec_type == kStrixCodecType_AV1)  ? "av1"
                      : (ctx->codec_type == kStrixCodecType_VP9)  ? "vp9"
                                                                  : "hevc";
    const AVCodec *codec = avcodec_find_decoder_by_name(cname);
    if (!codec) {
        av_buffer_unref(&vk_dev);
        release_vulkan_device();
        if (extra) CFRelease(extra);
        return kVTVideoDecoderNotAvailableNowErr;
    }

    uint8_t *avctx = (uint8_t *)avcodec_alloc_context3(codec);
    if (!avctx) {
        av_buffer_unref(&vk_dev);
        release_vulkan_device();
        if (extra) CFRelease(extra);
        return kVTAllocationFailedErr;
    }

    *(int *)(avctx + 0x70) = dim.width;
    *(int *)(avctx + 0x74) = dim.height;
    Boolean direct_capable = false;
    Boolean sps_interlaced = false;
    if (ctx->codec_type == kCMVideoCodecType_H264 || ctx->codec_type == kCMVideoCodecType_HEVC) {
        void **get_buffer2_slot = (void **)(avctx + STRIX_AVCTX_GET_BUFFER2_OFF);
        if (*get_buffer2_slot == (void *)avcodec_default_get_buffer2) {
            *get_buffer2_slot = (void *)strix_capture_get_buffer2;
            direct_capable = true;
        }
    }
    // VP9 parses sequence headers directly from uncompressed frame headers; avcC/hvcC/av1C go to extradata.
    int parsed_nal_len_size = 4;
    if (extra && ctx->codec_type != kStrixCodecType_VP9) {
        CFIndex elen = CFDataGetLength(extra);
        const uint8_t *raw_extra = CFDataGetBytePtr(extra);
        if (ctx->codec_type == kCMVideoCodecType_H264 && elen >= 7) {
            int candidate_len = (raw_extra[4] & 0x03) + 1;
            if (candidate_len == 1 || candidate_len == 2 || candidate_len == 4) {
                parsed_nal_len_size = candidate_len;
            }
            sps_interlaced = (strix_h264_avcc_progressive(raw_extra, (size_t)elen) == 0);
        } else if (ctx->codec_type != kCMVideoCodecType_H264 && ctx->codec_type != kStrixCodecType_AV1 && elen >= 23) {
            int candidate_len = (raw_extra[21] & 0x03) + 1;
            if (candidate_len == 1 || candidate_len == 2 || candidate_len == 4) {
                parsed_nal_len_size = candidate_len;
            }
        }
        uint8_t *rewritten_ed = NULL;
        size_t rewritten_len = 0;
        if (!ctx->temporal_processing && !direct_capable) {
            if (ctx->codec_type == kCMVideoCodecType_H264) {
                (void)strix_rewrite_avcc_extradata(raw_extra, (size_t)elen, &rewritten_ed, &rewritten_len);
            } else if (ctx->codec_type != kStrixCodecType_AV1) {
                (void)strix_rewrite_hvcc_extradata(raw_extra, (size_t)elen, &rewritten_ed, &rewritten_len);
            }
        }
        const uint8_t *use_extra = rewritten_ed ? rewritten_ed : raw_extra;
        size_t use_elen = rewritten_ed ? rewritten_len : (size_t)elen;
        uint8_t *ed = (uint8_t *)av_mallocz(use_elen + 64);
        if (ed) {
            memcpy(ed, use_extra, use_elen);
            *(uint8_t **)(avctx + 0x48) = ed;
            *(int *)(avctx + 0x50) = (int)use_elen;
        }
        if (rewritten_ed) free(rewritten_ed);
    }
    *(AVBufferRef **)(avctx + 0x230) = vk_dev;
    *(void **)(avctx + 0xc0) = (ctx->codec_type == kStrixCodecType_VP9)
        ? (void *)strix_get_format_vp9
        : (void *)strix_get_format_hw_only;

    AVDictionary *c_opts = NULL;
    av_dict_set(&c_opts, "threads", "1", 0);
    // Keep 6 extra decode surfaces beyond the DPB minimum so 60fps AV1/VP9 pipelines never stall waiting on fences
    av_dict_set(&c_opts, "extra_hw_frames", "6", 0);
    atomic_store(&ctx->hw_format_rejected, 0);
    pthread_mutex_lock(&g_vcn_lock);
    g_active_hw_reject = &ctx->hw_format_rejected;
    int rc = avcodec_open2(avctx, codec, &c_opts);
    g_active_hw_reject = NULL;
    pthread_mutex_unlock(&g_vcn_lock);
    av_dict_free(&c_opts);
    if (rc < 0 || atomic_load(&ctx->hw_format_rejected) != 0) {
        pthread_mutex_lock(&g_vcn_lock);
        avcodec_free_context((void **)&avctx);
        pthread_mutex_unlock(&g_vcn_lock);
        release_vulkan_device();
        if (extra) CFRelease(extra);
        return atomic_load(&ctx->hw_format_rejected) != 0
            ? kVTVideoDecoderNotAvailableNowErr
            : kVTVideoDecoderUnsupportedDataFormatErr;
    }

    if (ctx->avctx) {
        pthread_mutex_lock(&g_vcn_lock);
        avcodec_free_context((void **)&ctx->avctx);
        pthread_mutex_unlock(&g_vcn_lock);
        if (ctx->has_vk_ref) {
            release_vulkan_device();
            ctx->has_vk_ref = false;
        }
    }
    ctx->has_vk_ref = true;
    if (ctx->format_desc) CFRelease(ctx->format_desc);
    if (ctx->extradata_cf) CFRelease(ctx->extradata_cf);

    ctx->format_desc = (CMVideoFormatDescriptionRef)CFRetain(fmt);
    ctx->extradata_cf = extra;
    ctx->nal_length_size = parsed_nal_len_size;
    ctx->avctx = avctx;
    ctx->width = dim.width;
    ctx->height = dim.height;
    ctx->direct_mode = direct_capable;
    const char *force_defer_env = getenv("STRIX_VCN_FIELD_DEFER");
    Boolean force_defer = force_defer_env != NULL && strcmp(force_defer_env, "1") == 0;
    ctx->field_defer = direct_capable && (sps_interlaced || force_defer);
    ctx->out_seen = false;
    strix_stat_add(direct_capable ? STRIX_STAT_DIRECT_SESSIONS : STRIX_STAT_LEGACY_SESSIONS, 1);
    atomic_store(&ctx->hw_broken, 0);
    atomic_store(&ctx->hw_format_rejected, 0);
    ctx->consec_xfer_errors = 0;
    ctx->is_10bit = false;
    if (ctx->codec_type == kStrixCodecType_AV1) {
        const uint8_t *ap = CFDataGetBytePtr(extra);
        ctx->is_10bit = ((ap[2] >> 6) & 1) != 0;   // high_bitdepth
    } else if (ctx->codec_type == kStrixCodecType_VP9) {
        ctx->is_10bit = vp9_is_10bit;
    } else if (ctx->codec_type != kCMVideoCodecType_H264 && extra && CFDataGetLength(extra) >= 19) {
        const uint8_t *hp = CFDataGetBytePtr(extra);
        uint8_t prof = hp[1] & 0x1f;
        uint8_t bd_minus8 = hp[17] & 0x07;
        if (prof == 2 || bd_minus8 >= 2) {
            ctx->is_10bit = true;
        }
    }

    CFTypeRef ym_ext = CMFormatDescriptionGetExtension(fmt, kCMFormatDescriptionExtension_YCbCrMatrix);
    CFTypeRef cp_ext = CMFormatDescriptionGetExtension(fmt, kCMFormatDescriptionExtension_ColorPrimaries);
    ctx->is_bt2020 = (ym_ext && CFEqual(ym_ext, kCMFormatDescriptionYCbCrMatrix_ITU_R_2020)) ||
                     (cp_ext && CFEqual(cp_ext, kCMFormatDescriptionColorPrimaries_ITU_R_2020));

    CFTypeRef full_ext = CMFormatDescriptionGetExtension(fmt, kCMFormatDescriptionExtension_FullRangeVideo);
    ctx->full_range = (full_ext && CFGetTypeID(full_ext) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)full_ext));

    if (!ctx->pkt) ctx->pkt = (uint8_t *)av_packet_alloc();
    if (!ctx->hw_frame) ctx->hw_frame = (uint8_t *)av_frame_alloc();
    if (!ctx->sw_frame) ctx->sw_frame = (uint8_t *)av_frame_alloc();

    return noErr;
}

// ============================================================================
// CMBaseObject & VTVideoDecoder VTable Implementations
// ============================================================================
static dispatch_queue_t strix_watchdog_queue(void) {
    static dispatch_queue_t watchdog_queue = NULL;
    static dispatch_once_t watchdog_once;
    dispatch_once(&watchdog_once, ^{
        watchdog_queue = dispatch_queue_create("org.strixarc.vcn.watchdog", DISPATCH_QUEUE_SERIAL);
    });
    return watchdog_queue;
}

static void strix_ctx_release(StrixDecoderCtx *ctx) {
    if (atomic_fetch_sub_explicit(&ctx->refcount, 1, memory_order_acq_rel) == 1) {
        pthread_mutex_destroy(&ctx->mutex);
        free(ctx);
    }
}

static Boolean strix_has_waiting_work(const StrixDecoderCtx *ctx) {
    if (ctx->open_valid || strix_held_count(ctx) > 0) return true;
    for (int pend_idx = 0; pend_idx < MAX_PENDING_FRAMES; pend_idx++) {
        if (ctx->pending[pend_idx].in_use) return true;
    }
    return false;
}

static void strix_watchdog_arm(StrixDecoderCtx *ctx) {
    if (!ctx->watchdog) return;
    if (strix_has_waiting_work(ctx)) {
        dispatch_source_set_timer(ctx->watchdog,
                                  dispatch_time(DISPATCH_TIME_NOW, (int64_t)STRIX_STALL_MS * (int64_t)NSEC_PER_MSEC),
                                  DISPATCH_TIME_FOREVER, 50ull * NSEC_PER_MSEC);
        ctx->watchdog_armed = true;
    } else if (ctx->watchdog_armed) {
        dispatch_source_set_timer(ctx->watchdog, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0);
        ctx->watchdog_armed = false;
    }
}

static void strix_watchdog_fire(StrixDecoderCtx *ctx) {
    pthread_mutex_lock(&ctx->mutex);
    ctx->watchdog_armed = false;
    if (ctx->dead || !ctx->session) {
        pthread_mutex_unlock(&ctx->mutex);
        return;
    }
    uint64_t idle_ns = strix_now_ns() - ctx->last_activity_ns;
    if (idle_ns + 20ull * NSEC_PER_MSEC < (uint64_t)STRIX_STALL_MS * NSEC_PER_MSEC) {
        strix_watchdog_arm(ctx);
        pthread_mutex_unlock(&ctx->mutex);
        return;
    }
    VTDecodeInfoFlags base_info = ctx->last_base_info;
    if (ctx->open_valid) {
        strix_stat_add(STRIX_STAT_TIMEOUT_EMITS, 1);
        (void)strix_direct_finish_open(ctx, base_info);
    }
    int held_total = strix_held_count(ctx);
    if (held_total > 0) {
        strix_stat_add(STRIX_STAT_TIMEOUT_EMITS, (uint64_t)held_total);
        strix_held_emit_all(ctx, base_info);
    }
    for (int pend_idx = 0; pend_idx < MAX_PENDING_FRAMES; pend_idx++) {
        if (!ctx->pending[pend_idx].in_use) continue;
        VTDecodeFrameRef fref = ctx->pending[pend_idx].frameRef;
        ctx->pending[pend_idx].in_use = 0;
        ctx->pending[pend_idx].frameRef = NULL;
        strix_stat_add(STRIX_STAT_TIMEOUT_DROPS, 1);
        if (fref) {
            VTDecoderSessionEmitDecodedFrame(ctx->session, fref, noErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
        }
    }
    os_log(OS_LOG_DEFAULT, "StrixVCNDecoder watchdog flushed stalled output (held=%d)", held_total);
    pthread_mutex_unlock(&ctx->mutex);
}

static void strix_watchdog_create(StrixDecoderCtx *ctx) {
    if (ctx->watchdog) return;
    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, strix_watchdog_queue());
    if (!timer) return;
    atomic_fetch_add_explicit(&ctx->refcount, 1, memory_order_acq_rel);
    dispatch_source_set_event_handler(timer, ^{
        strix_watchdog_fire(ctx);
    });
    dispatch_source_set_cancel_handler(timer, ^{
        strix_ctx_release(ctx);
    });
    dispatch_source_set_timer(timer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0);
    dispatch_resume(timer);
    ctx->watchdog = timer;
    ctx->watchdog_armed = false;
}

static void strix_legacy_window_check(StrixDecoderCtx *ctx, VTDecodeInfoFlags base_info) {
    for (int pend_idx = 0; pend_idx < MAX_PENDING_FRAMES; pend_idx++) {
        PendingFrame *entry = &ctx->pending[pend_idx];
        if (!entry->in_use || entry->seq + STRIX_LEGACY_WINDOW > ctx->next_seq) continue;
        VTDecodeFrameRef fref = entry->frameRef;
        entry->in_use = 0;
        entry->frameRef = NULL;
        strix_stat_add(STRIX_STAT_WINDOW_DROPS, 1);
        if (ctx->session && fref) {
            VTDecoderSessionEmitDecodedFrame(ctx->session, fref, noErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
        }
    }
}

static OSStatus strix_finalize(CMBaseObjectRef obj) {
    StrixDecoderCtx **storage = (StrixDecoderCtx **)CMBaseObjectGetDerivedStorage(obj);
    if (!storage || !*storage) return noErr;
    StrixDecoderCtx *ctx = *storage;
    *storage = NULL;

    pthread_mutex_lock(&ctx->mutex);
    ctx->dead = true;
    strix_capture_clear(ctx);
    strix_open_discard(ctx, noErr, 0);
    strix_held_fail_all(ctx, noErr, 0);
    drop_all_pending(ctx);
    clear_aligned_ring(ctx);
    if (ctx->sw_frame) av_frame_free((void **)&ctx->sw_frame);
    if (ctx->hw_frame) av_frame_free((void **)&ctx->hw_frame);
    if (ctx->pkt) av_packet_free((void **)&ctx->pkt);
    if (ctx->scratch_buf) {
        free(ctx->scratch_buf);
        ctx->scratch_buf = NULL;
        ctx->scratch_cap = 0;
    }
    if (ctx->avctx) {
        pthread_mutex_lock(&g_vcn_lock);
        avcodec_free_context((void **)&ctx->avctx);
        pthread_mutex_unlock(&g_vcn_lock);
    }
    if (ctx->has_vk_ref) {
        release_vulkan_device();
        ctx->has_vk_ref = false;
    }
    if (ctx->extradata_cf) CFRelease(ctx->extradata_cf);
    if (ctx->format_desc) CFRelease(ctx->format_desc);
    ctx->session = NULL;
    dispatch_source_t timer = ctx->watchdog;
    ctx->watchdog = NULL;
    pthread_mutex_unlock(&ctx->mutex);

    if (timer) {
        dispatch_source_cancel(timer);
        dispatch_release(timer);
    }
    strix_ctx_release(ctx);
    return noErr;
}

static OSStatus strix_invalidate(CMBaseObjectRef obj) {
    return strix_finalize(obj);
}

static CFStringRef strix_copy_debug_desc(CMBaseObjectRef obj) {
    return CFStringCreateWithFormat(kCFAllocatorDefault, NULL, CFSTR("<StrixVCNDecoder %p>"), obj);
}

static OSStatus strix_copy_property(CMBaseObjectRef obj, CFStringRef key, CFAllocatorRef alloc, void *valOut) {
    StrixDecoderCtx **storage = (StrixDecoderCtx **)CMBaseObjectGetDerivedStorage(obj);
    if (!storage || !*storage || !key || !valOut) return kVTInvalidSessionErr;
    StrixDecoderCtx *ctx = *storage;

    if (CFEqual(key, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder)) {
        Boolean using_hw = (atomic_load(&ctx->hw_broken) == 0) &&
                           (atomic_load(&ctx->hw_format_rejected) == 0) &&
                           check_phx_vcn_up();
        if (atomic_load(&ctx->hw_session_active) != 0 && (!ctx->avctx || !ctx->has_vk_ref)) {
            using_hw = false;
        }
        *(CFTypeRef *)valOut = CFRetain(using_hw ? kCFBooleanTrue : kCFBooleanFalse);
        return noErr;
    }
    if (CFEqual(key, kVTDecompressionPropertyKey_RealTime)) {
        *(CFTypeRef *)valOut = CFRetain(ctx->real_time ? kCFBooleanTrue : kCFBooleanFalse);
        return noErr;
    }
    if (CFEqual(key, kVTDecompressionPropertyKey_ThrottleForBackground)) {
        *(CFTypeRef *)valOut = CFRetain(ctx->throttle_bg ? kCFBooleanTrue : kCFBooleanFalse);
        return noErr;
    }
    if (CFEqual(key, kVTDecompressionPropertyKey_ThreadCount)) {
        *(CFTypeRef *)valOut = CFNumberCreate(alloc, kCFNumberSInt32Type, &ctx->thread_count);
        return noErr;
    }
    return kVTPropertyNotSupportedErr;
}

static OSStatus strix_set_property(CMBaseObjectRef obj, CFStringRef key, CFTypeRef val) {
    StrixDecoderCtx **storage = (StrixDecoderCtx **)CMBaseObjectGetDerivedStorage(obj);
    if (!storage || !*storage || !key) return kVTInvalidSessionErr;
    StrixDecoderCtx *ctx = *storage;

    if (CFEqual(key, kVTDecompressionPropertyKey_RealTime)) {
        if (val && CFGetTypeID(val) == CFBooleanGetTypeID())
            ctx->real_time = CFBooleanGetValue((CFBooleanRef)val);
        return noErr;
    }
    if (CFEqual(key, kVTDecompressionPropertyKey_ThrottleForBackground)) {
        if (val && CFGetTypeID(val) == CFBooleanGetTypeID())
            ctx->throttle_bg = CFBooleanGetValue((CFBooleanRef)val);
        return noErr;
    }
    if (CFEqual(key, kVTDecompressionPropertyKey_ThreadCount)) {
        if (val && CFGetTypeID(val) == CFNumberGetTypeID())
            CFNumberGetValue((CFNumberRef)val, kCFNumberSInt32Type, &ctx->thread_count);
        return noErr;
    }
    return kVTPropertyNotSupportedErr;
}

static OSStatus strix_start_session(VTVideoDecoderRef dec, VTDecoderSessionRef session, CMVideoFormatDescriptionRef fmt) {
    CMBaseObjectRef base = VTVideoDecoderGetCMBaseObject(dec);
    StrixDecoderCtx **storage = (StrixDecoderCtx **)CMBaseObjectGetDerivedStorage(base);
    if (!storage || !*storage || !session || !fmt) return kVTInvalidSessionErr;
    StrixDecoderCtx *ctx = *storage;

    pthread_mutex_lock(&ctx->mutex);
    ctx->session = session;
    ctx->req_fmt_loaded = false;
    strix_watchdog_create(ctx);
    OSStatus err = open_ffmpeg_vcn_locked(ctx, fmt);
    if (err == noErr) {
        atomic_store(&ctx->hw_session_active, 1);
    }
    if (err == noErr && !g_in_process_client) {
        OSType init_fmt = select_preferred_pool_format(ctx->is_10bit, ctx->full_range);
        int out_w = ctx->width, out_h = ctx->height;
        Boolean hs = false;
        get_target_bgra_dims(ctx->width, ctx->height, &out_w, &out_h, &hs);
        ensure_pixel_buffer_pool(ctx, out_w, out_h, init_fmt);
    }
    pthread_mutex_unlock(&ctx->mutex);
    return err;
}

static OSStatus strix_decode_frame(
    VTVideoDecoderRef dec,
    VTDecodeFrameRef frameRef,
    CMSampleBufferRef sbuf,
    VTDecodeFrameFlags frameFlags,
    VTDecodeInfoFlags *infoOut
) {
    if (infoOut) *infoOut = 0;
    CMBaseObjectRef base = VTVideoDecoderGetCMBaseObject(dec);
    StrixDecoderCtx **storage = (StrixDecoderCtx **)CMBaseObjectGetDerivedStorage(base);
    if (!storage || !*storage) return kVTInvalidSessionErr;
    StrixDecoderCtx *ctx = *storage;

    pthread_mutex_lock(&ctx->mutex);
    if (!ctx->session || !ctx->avctx) {
        pthread_mutex_unlock(&ctx->mutex);
        return kVTInvalidSessionErr;
    }

    VTDecodeInfoFlags base_info = (frameFlags & kVTDecodeFrame_EnableAsynchronousDecompression)
        ? kVTDecodeInfo_Asynchronous : 0;
    if (infoOut) *infoOut = base_info;
    ctx->last_activity_ns = strix_now_ns();
    ctx->last_base_info = base_info;

    if (atomic_load(&ctx->hw_broken) != 0) {
        VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, kVTVideoDecoderMalfunctionErr,
                                         kVTDecodeInfo_FrameDropped | base_info, NULL);
        pthread_mutex_unlock(&ctx->mutex);
        return kVTVideoDecoderMalfunctionErr;
    }

    // Reset before decoding if requested
    CFTypeRef reset_att = CMGetAttachment(sbuf, CFSTR("ResetDecoderBeforeDecoding"), NULL);
    if (reset_att && CFGetTypeID(reset_att) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)reset_att)) {
        if (flush_decoder_locked(ctx, base_info) != noErr) {
            VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, kVTVideoDecoderMalfunctionErr,
                                             kVTDecodeInfo_FrameDropped | base_info, NULL);
            pthread_mutex_unlock(&ctx->mutex);
            return kVTVideoDecoderMalfunctionErr;
        }
    }

    Boolean need_mode_reopen = false;
    if (!ctx->first_frame_seen) {
        Boolean want_temporal = (frameFlags & kVTDecodeFrame_EnableTemporalProcessing) != 0;
        ctx->first_frame_seen = true;
        if (want_temporal != ctx->temporal_processing &&
            ctx->codec_type != kStrixCodecType_AV1 && ctx->codec_type != kStrixCodecType_VP9) {
            ctx->temporal_processing = want_temporal;
            need_mode_reopen = !ctx->direct_mode;
        }
    }

    // Check format description change mid-stream:
    // CRITICAL: Only tear down & recreate `avctx` if dimensions or codec actually changed (or H.264/HEVC SPS/PPS changed)!
    // Tearing down `avctx` on minor AV1/VP9 metadata/OBU updates wipes all 8 DPB reference frames mid-GOP,
    // causing P-frames to predict from all-zero (Y=0,Cb=0,Cr=0 = neon GREEN!) surfaces and stalling the pipeline!
    CMFormatDescriptionRef sfmt = CMSampleBufferGetFormatDescription(sbuf);
    if (sfmt && ctx->format_desc && sfmt != ctx->format_desc && !CMFormatDescriptionEqual(sfmt, ctx->format_desc)) {
        CMVideoDimensions nd = CMVideoFormatDescriptionGetDimensions(sfmt);
        Boolean need_reopen = (nd.width != ctx->width || nd.height != ctx->height ||
                               CMFormatDescriptionGetMediaSubType(sfmt) != CMFormatDescriptionGetMediaSubType(ctx->format_desc));
        if (!need_reopen && ctx->codec_type != kStrixCodecType_AV1 && ctx->codec_type != kStrixCodecType_VP9) {
            CFDataRef e2 = copy_codec_extradata(sfmt, ctx->codec_type);
            if ((ctx->extradata_cf && !e2) || (!ctx->extradata_cf && e2) ||
                (ctx->extradata_cf && e2 && !CFEqual(ctx->extradata_cf, e2))) {
                need_reopen = true;
            }
            if (e2) CFRelease(e2);
        }
        if (need_reopen) {
            if (flush_decoder_locked(ctx, base_info) != noErr) {
                VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, kVTVideoDecoderMalfunctionErr,
                                                 kVTDecodeInfo_FrameDropped | base_info, NULL);
                pthread_mutex_unlock(&ctx->mutex);
                return kVTVideoDecoderMalfunctionErr;
            }
            OSStatus reopen_err = open_ffmpeg_vcn_locked(ctx, sfmt);
            if (reopen_err != noErr) {
                atomic_store(&ctx->hw_broken, 1);
                VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, kVTVideoDecoderMalfunctionErr,
                                                 kVTDecodeInfo_FrameDropped | base_info, NULL);
                pthread_mutex_unlock(&ctx->mutex);
                return kVTVideoDecoderMalfunctionErr;
            }
            need_mode_reopen = false;
        } else {
            CFRetain(sfmt);
            CFRelease(ctx->format_desc);
            ctx->format_desc = sfmt;
        }
    }

    if (need_mode_reopen && ctx->format_desc) {
        OSStatus mode_err = open_ffmpeg_vcn_locked(ctx, ctx->format_desc);
        if (mode_err != noErr) {
            atomic_store(&ctx->hw_broken, 1);
            VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, kVTVideoDecoderMalfunctionErr,
                                             kVTDecodeInfo_FrameDropped | base_info, NULL);
            pthread_mutex_unlock(&ctx->mutex);
            return kVTVideoDecoderMalfunctionErr;
        }
    }

    CMBlockBufferRef bbuf = CMSampleBufferGetDataBuffer(sbuf);
    if (!bbuf) {
        VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, noErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
        pthread_mutex_unlock(&ctx->mutex);
        return noErr;
    }

    size_t total_len = CMBlockBufferGetDataLength(bbuf);
    if (total_len == 0) {
        VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, noErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
        pthread_mutex_unlock(&ctx->mutex);
        return noErr;
    }

    // Check DoNotDisplay sample attachment
    int do_not_display = 0;
    CFArrayRef s_atts = CMSampleBufferGetSampleAttachmentsArray(sbuf, false);
    if (s_atts && CFArrayGetCount(s_atts) > 0) {
        CFDictionaryRef d = (CFDictionaryRef)CFArrayGetValueAtIndex(s_atts, 0);
        if (d && CFDictionaryGetValue(d, kCMSampleAttachmentKey_DoNotDisplay) == kCFBooleanTrue) {
            do_not_display = 1;
        }
    }

    CMTime pts = CMSampleBufferGetPresentationTimeStamp(sbuf);
    int64_t pts_key;
    Boolean pts_valid = false;
    if ((pts.flags & kCMTimeFlags_Valid) && pts.timescale > 0) {
        pts_key = (int64_t)((__int128)pts.value * 1000000000LL / pts.timescale);
        pts_valid = true;
    } else {
        pts_key = (int64_t)(0x4000000000000000ULL + ctx->next_seq);
    }

    CMTime dts = CMSampleBufferGetDecodeTimeStamp(sbuf);
    int64_t dts_key = AV_NOPTS_VAL;
    if ((dts.flags & kCMTimeFlags_Valid) && dts.timescale > 0) {
        dts_key = (int64_t)((__int128)dts.value * 1000000000LL / dts.timescale);
    }

    if (dts_key != AV_NOPTS_VAL) {
        if (ctx->has_last_ts && dts_key < ctx->last_order_ts - 250000000LL) {
            if (flush_decoder_locked(ctx, base_info) != noErr) {
                VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, kVTVideoDecoderMalfunctionErr,
                                                 kVTDecodeInfo_FrameDropped | base_info, NULL);
                pthread_mutex_unlock(&ctx->mutex);
                return kVTVideoDecoderMalfunctionErr;
            }
        }
        ctx->last_order_ts = dts_key;
        ctx->has_last_ts = true;
    } else if (pts_valid) {
        if (ctx->has_last_pts && pts_key < ctx->max_seen_pts - 2000000000LL) {
            if (flush_decoder_locked(ctx, base_info) != noErr) {
                VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, kVTVideoDecoderMalfunctionErr,
                                                 kVTDecodeInfo_FrameDropped | base_info, NULL);
                pthread_mutex_unlock(&ctx->mutex);
                return kVTVideoDecoderMalfunctionErr;
            }
        }
        if (!ctx->has_last_pts || pts_key > ctx->max_seen_pts) {
            ctx->max_seen_pts = pts_key;
            ctx->has_last_pts = true;
        }
    }

    // Allocate ref-counted AVPacket buffer
    av_packet_unref(ctx->pkt);
    if (av_new_packet(ctx->pkt, (int)total_len) < 0) {
        VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, kVTAllocationFailedErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
        pthread_mutex_unlock(&ctx->mutex);
        return kVTAllocationFailedErr;
    }

    uint8_t *pkt_data = *(uint8_t **)(ctx->pkt + 0x18);
    if (CMBlockBufferCopyDataBytes(bbuf, 0, total_len, pkt_data) != kCMBlockBufferNoErr) {
        av_packet_unref(ctx->pkt);
        VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, kVTVideoDecoderBadDataErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
        pthread_mutex_unlock(&ctx->mutex);
        return noErr;
    }
    if (!ctx->temporal_processing && !ctx->direct_mode &&
        ctx->codec_type != kStrixCodecType_AV1 && ctx->codec_type != kStrixCodecType_VP9) {
        uint8_t *rewritten_pkt = NULL;
        size_t rewritten_pkt_len = 0;
        if (strix_rewrite_inband_sps(ctx->codec_type, ctx->nal_length_size,
                                     pkt_data, total_len,
                                     &rewritten_pkt, &rewritten_pkt_len)) {
            av_packet_unref(ctx->pkt);
            if (av_new_packet(ctx->pkt, (int)rewritten_pkt_len) < 0) {
                free(rewritten_pkt);
                VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, kVTAllocationFailedErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
                pthread_mutex_unlock(&ctx->mutex);
                return kVTAllocationFailedErr;
            }
            memcpy(*(uint8_t **)(ctx->pkt + 0x18), rewritten_pkt, rewritten_pkt_len);
            free(rewritten_pkt);
        }
    }
    *(int64_t *)(ctx->pkt + 0x08) = pts_key;
    *(int64_t *)(ctx->pkt + 0x10) = dts_key;

    if (ctx->direct_mode) {
        uint64_t direct_seq = ++ctx->next_seq;
        strix_capture_clear(ctx);
        ctx->out_seen = false;
        pthread_mutex_lock(&g_vcn_lock);
        g_active_hw_reject = &ctx->hw_format_rejected;
        g_active_capture = ctx;
        int direct_send_rc = avcodec_send_packet(ctx->avctx, ctx->pkt);
        g_active_capture = NULL;
        g_active_hw_reject = NULL;
        pthread_mutex_unlock(&g_vcn_lock);
        av_packet_unref(ctx->pkt);

        if (direct_send_rc < 0) {
            strix_capture_clear(ctx);
            Boolean fatal_hw = (atomic_load(&ctx->hw_format_rejected) != 0) ||
                               (direct_send_rc == STRIX_AVERROR_EXTERNAL) ||
                               !check_phx_vcn_up();
            if (fatal_hw) {
                atomic_store(&ctx->hw_broken, 1);
                invalidate_vulkan_device_cache();
                VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, kVTVideoDecoderMalfunctionErr,
                                                 kVTDecodeInfo_FrameDropped | base_info, NULL);
                strix_fail_everything(ctx, kVTVideoDecoderMalfunctionErr, base_info);
                strix_watchdog_arm(ctx);
                pthread_mutex_unlock(&ctx->mutex);
                return kVTVideoDecoderMalfunctionErr;
            }
            strix_stat_add(STRIX_STAT_NOPIC_DROPS, 1);
            VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, noErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
            strix_watchdog_arm(ctx);
            pthread_mutex_unlock(&ctx->mutex);
            return noErr;
        }

        OSStatus direct_err = strix_direct_drain(ctx, base_info);
        if (direct_err != noErr) {
            VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, direct_err,
                                             kVTDecodeInfo_FrameDropped | base_info, NULL);
            strix_watchdog_arm(ctx);
            pthread_mutex_unlock(&ctx->mutex);
            return direct_err;
        }

        uint8_t *pic_frame = strix_capture_take_current(ctx);
        if (ctx->field_defer) {
            if (ctx->open_valid) {
                direct_err = strix_direct_finish_open(ctx, base_info);
            }
            if (direct_err != noErr) {
                if (pic_frame) av_frame_free((void **)&pic_frame);
                VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, direct_err,
                                                 kVTDecodeInfo_FrameDropped | base_info, NULL);
            } else if (pic_frame) {
                ctx->open_valid = true;
                ctx->open_frame = pic_frame;
                ctx->open_ref = frameRef;
                ctx->open_dnd = do_not_display;
                ctx->open_pts = pts_key;
                ctx->open_seq = direct_seq;
                strix_stat_add(STRIX_STAT_FIELD_DEFER, 1);
            } else {
                strix_stat_add(STRIX_STAT_NOPIC_DROPS, 1);
                VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, noErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
            }
        } else if (pic_frame) {
            direct_err = strix_direct_finish_picture(ctx, pic_frame, frameRef, do_not_display, pts_key, direct_seq, base_info);
        } else {
            strix_stat_add(STRIX_STAT_NOPIC_DROPS, 1);
            VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, noErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
        }

        if (direct_err == noErr && ctx->temporal_processing) {
            if (ctx->out_seen) {
                strix_held_emit_upto(ctx, ctx->out_max_pts, base_info);
            }
            while (strix_held_count(ctx) > STRIX_TP_HOLD_CAP) {
                int min_idx = strix_held_min_index(ctx);
                if (min_idx < 0) break;
                strix_held_emit_index(ctx, min_idx, base_info);
                strix_stat_add(STRIX_STAT_TP_FORCED_EMITS, 1);
            }
        }
        ctx->out_seen = false;
        strix_watchdog_arm(ctx);
        pthread_mutex_unlock(&ctx->mutex);
        return direct_err;
    }

    // Record pending frameRef slot (evict oldest if full)
    int slot = -1;
    int oldest = 0;
    for (int i = 0; i < MAX_PENDING_FRAMES; i++) {
        if (!ctx->pending[i].in_use) { slot = i; break; }
        if (ctx->pending[i].seq < ctx->pending[oldest].seq) oldest = i;
    }
    if (slot < 0) {
        VTDecodeFrameRef old_ref = ctx->pending[oldest].frameRef;
        ctx->pending[oldest].in_use = 0;
        if (old_ref) {
            VTDecoderSessionEmitDecodedFrame(ctx->session, old_ref, noErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
        }
        slot = oldest;
    }
    ctx->pending[slot].in_use = 1;
    ctx->pending[slot].do_not_display = do_not_display;
    ctx->pending[slot].pts_key = pts_key;
    ctx->pending[slot].seq = ++ctx->next_seq;
    ctx->pending[slot].frameRef = frameRef;

    pthread_mutex_lock(&g_vcn_lock);
    g_active_hw_reject = &ctx->hw_format_rejected;
    int send_rc = avcodec_send_packet(ctx->avctx, ctx->pkt);
    g_active_hw_reject = NULL;
    pthread_mutex_unlock(&g_vcn_lock);
    av_packet_unref(ctx->pkt);

    if (send_rc < 0) {
        Boolean fatal_hw = (atomic_load(&ctx->hw_format_rejected) != 0) ||
                           (send_rc == STRIX_AVERROR_EXTERNAL) ||
                           !check_phx_vcn_up();
        ctx->pending[slot].in_use = 0;
        ctx->pending[slot].frameRef = NULL;
        if (fatal_hw) {
            atomic_store(&ctx->hw_broken, 1);
            invalidate_vulkan_device_cache();
            VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, kVTVideoDecoderMalfunctionErr,
                                             kVTDecodeInfo_FrameDropped | base_info, NULL);
            fail_all_pending_locked(ctx, kVTVideoDecoderMalfunctionErr, base_info);
            pthread_mutex_unlock(&ctx->mutex);
            return kVTVideoDecoderMalfunctionErr;
        }
        VTDecoderSessionEmitDecodedFrame(ctx->session, frameRef, noErr, kVTDecodeInfo_FrameDropped | base_info, NULL);
        pthread_mutex_unlock(&ctx->mutex);
        return noErr;
    }

    OSStatus drain_err = drain_received_frames(ctx, base_info);
    if (drain_err == noErr) {
        strix_legacy_window_check(ctx, base_info);
    }
    strix_watchdog_arm(ctx);

    pthread_mutex_unlock(&ctx->mutex);
    return drain_err;
}

static OSStatus strix_copy_supported_props(VTVideoDecoderRef dec, CFDictionaryRef *dictOut) {
    pthread_once(&g_static_once, init_static_once);
    if (!g_supported_props) return kVTAllocationFailedErr;
    if (dictOut) *dictOut = (CFDictionaryRef)CFRetain(g_supported_props);
    return noErr;
}

static Boolean strix_can_accept_fmt(VTVideoDecoderRef dec, CMFormatDescriptionRef newFmt) {
    CMBaseObjectRef base = VTVideoDecoderGetCMBaseObject(dec);
    StrixDecoderCtx **storage = (StrixDecoderCtx **)CMBaseObjectGetDerivedStorage(base);
    if (!storage || !*storage || !newFmt) return false;
    StrixDecoderCtx *ctx = *storage;
    if (!ctx->format_desc) return false;
    if (atomic_load(&ctx->hw_broken) != 0) return false;
    if (CMFormatDescriptionGetMediaSubType(newFmt) != CMFormatDescriptionGetMediaSubType(ctx->format_desc)) {
        return false;
    }
    CMVideoDimensions d1 = CMVideoFormatDescriptionGetDimensions(ctx->format_desc);
    CMVideoDimensions d2 = CMVideoFormatDescriptionGetDimensions(newFmt);
    if (d1.width != d2.width || d1.height != d2.height) return false;

    // AV1 & VP9 carry in-band sequence headers inside the bitstream; keep the hardware session & DPB alive
    // as long as coded dimensions and codec match!
    if (ctx->codec_type == kStrixCodecType_AV1 || ctx->codec_type == kStrixCodecType_VP9) {
        return true;
    }

    CFDataRef e2 = copy_codec_extradata(newFmt, ctx->codec_type);
    Boolean same = false;
    if (ctx->extradata_cf && e2) {
        same = CFEqual(ctx->extradata_cf, e2);
    } else if (!ctx->extradata_cf && !e2) {
        same = true;
    }
    if (e2) CFRelease(e2);
    return same;
}

static OSStatus strix_finish_delayed(VTVideoDecoderRef dec) {
    CMBaseObjectRef base = VTVideoDecoderGetCMBaseObject(dec);
    StrixDecoderCtx **storage = (StrixDecoderCtx **)CMBaseObjectGetDerivedStorage(base);
    if (!storage || !*storage) return kVTInvalidSessionErr;
    StrixDecoderCtx *ctx = *storage;

    pthread_mutex_lock(&ctx->mutex);
    OSStatus err = flush_decoder_locked(ctx, 0);
    strix_watchdog_arm(ctx);
    pthread_mutex_unlock(&ctx->mutex);
    return err;
}

static OSStatus strix_start_tile_session(VTVideoDecoderRef dec, void *tileSession, CMVideoFormatDescriptionRef fmt) {
    // Decline tiled image (HEIC) sessions so Apple's VCPHEVC handles still images
    return kVTVideoDecoderUnsupportedDataFormatErr;
}

static const StrixCMBaseVTable kStrixBaseVTable = {
    .version = 1,
    .derivedStorageSize = sizeof(StrixDecoderCtx *),
    .equal = NULL,
    .invalidate = strix_invalidate,
    .finalize = strix_finalize,
    .copyDebugDescription = strix_copy_debug_desc,
    .copyProperty = strix_copy_property,
    .setProperty = strix_set_property,
    .reserved = { NULL, NULL, NULL, NULL }
};

static const StrixVTDecoderVTable kStrixDecoderVTable = {
    .version = 3,
    .startSession = strix_start_session,
    .decodeFrame = strix_decode_frame,
    .copySupportedProperties = strix_copy_supported_props,
    .reserved0 = NULL,
    .reserved1 = NULL,
    .canAcceptFormatDescription = strix_can_accept_fmt,
    .finishDelayedFrames = strix_finish_delayed,
    .startTileSession = strix_start_tile_session,
    .decodeTile = NULL,
    .finishDelayedTiles = NULL,
    .reserved2 = NULL
};

static const StrixCMClass kStrixCMClass = {
    .version = 0,
    .baseClass = &kStrixBaseVTable,
    .derivedClass = &kStrixDecoderVTable
};

static OSStatus create_decoder_common(CFAllocatorRef allocator, VTVideoDecoderRef *decoderOut, CMVideoCodecType codec_type) {
    if (!decoderOut) return kVTParameterErr;
    *decoderOut = NULL;

    if (!check_phx_vcn_up()) {
        return kVTVideoDecoderNotAvailableNowErr;
    }
    pthread_once(&g_static_once, init_static_once);

    CMBaseObjectRef obj = NULL;
    OSStatus err = CMDerivedObjectCreate(allocator, &kStrixCMClass, VTVideoDecoderGetClassID(), &obj);
    if (err != noErr || !obj) {
        return err ? err : kVTAllocationFailedErr;
    }

    StrixDecoderCtx **storage = (StrixDecoderCtx **)CMBaseObjectGetDerivedStorage(obj);
    StrixDecoderCtx *ctx = (StrixDecoderCtx *)calloc(1, sizeof(StrixDecoderCtx));
    if (!ctx) {
        CFRelease(obj);
        return kVTAllocationFailedErr;
    }
    pthread_mutex_init(&ctx->mutex, NULL);
    atomic_init(&ctx->refcount, 1);
    ctx->codec_type = codec_type;
    ctx->real_time = true;
    ctx->thread_count = 1;
    ctx->nal_length_size = 4;
    *storage = ctx;

    *decoderOut = (VTVideoDecoderRef)obj;
    return noErr;
}

__attribute__((visibility("default")))
OSStatus StrixVCN_CreateH264Decoder(uint32_t flagsOrType, CFAllocatorRef allocator, VTVideoDecoderRef *decoderOut) {
    (void)flagsOrType;
    return create_decoder_common(allocator, decoderOut, kCMVideoCodecType_H264);
}

__attribute__((visibility("default")))
OSStatus StrixVCN_CreateHEVCDecoder(uint32_t flagsOrType, CFAllocatorRef allocator, VTVideoDecoderRef *decoderOut) {
    (void)flagsOrType;
    return create_decoder_common(allocator, decoderOut, kCMVideoCodecType_HEVC);
}

// AV1 needs the RADV build with VK_KHR_video_decode_av1 enabled (StrixArc patch, 2026-11-08).
// The installer drops a marker next to the patched RADV; without it we do NOT advertise AV1,
// otherwise Chrome/Safari would route AV1 to us and fail instead of using software decoders.
#define STRIX_AV1_MARKER "/Library/GPUBundles/nvmtl/radv_av1_decode.enabled"
#define STRIX_VP9_MARKER "/Library/GPUBundles/nvmtl/radv_vp9_decode.enabled"

static Boolean strix_av1_available(void) {
    const char *ovr = getenv("STRIXARC_RADV_AV1");      // test override: "1" forces on
    if (ovr && ovr[0] == '1') return true;
    return access(STRIX_AV1_MARKER, R_OK) == 0;
}

static Boolean strix_vp9_available(void) {
    const char *ovr = getenv("STRIXARC_RADV_VP9");      // test override: "1" forces on
    if (ovr && ovr[0] == '1') return true;
    return access(STRIX_VP9_MARKER, R_OK) == 0;
}

__attribute__((visibility("default")))
OSStatus StrixVCN_CreateAV1Decoder(uint32_t flagsOrType, CFAllocatorRef allocator, VTVideoDecoderRef *decoderOut) {
    (void)flagsOrType;
    if (!strix_av1_available()) {
        if (decoderOut) *decoderOut = NULL;
        return kVTCouldNotFindVideoDecoderErr;
    }
    return create_decoder_common(allocator, decoderOut, kStrixCodecType_AV1);
}

__attribute__((visibility("default")))
OSStatus StrixVCN_CreateVP9Decoder(uint32_t flagsOrType, CFAllocatorRef allocator, VTVideoDecoderRef *decoderOut) {
    (void)flagsOrType;
    if (!strix_vp9_available()) {
        if (decoderOut) *decoderOut = NULL;
        return kVTCouldNotFindVideoDecoderErr;
    }
    return create_decoder_common(allocator, decoderOut, kStrixCodecType_VP9);
}

__attribute__((visibility("default")))
void StrixVCN_RegisterWithMode(int in_xpc_service) {
    if (!check_phx_vcn_up()) {
        return;
    }
    if (in_xpc_service) {
        setenv("RADV_DARWIN_PROXY", "1", 0);
        g_in_process_client = 0;
    } else {
        g_in_process_client = 1;
    }
    int32_t rating_val = in_xpc_service ? 1000 : 1001;
    int32_t avc_rating_val = in_xpc_service ? 300 : 301;
    CFNumberRef rating = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &rating_val);
    CFNumberRef avc_rating = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &avc_rating_val);
    CFBooleanRef allow_sb = in_xpc_service ? kCFBooleanTrue : kCFBooleanFalse;
    CFStringRef id_h264 = in_xpc_service
        ? CFSTR("org.strixarc.videotoolbox.videodecoder.h264.vcn")
        : CFSTR("org.strixarc.videotoolbox.videodecoder.h264.inproc");
    CFStringRef id_hevc = in_xpc_service
        ? CFSTR("org.strixarc.videotoolbox.videodecoder.hevc.vcn")
        : CFSTR("org.strixarc.videotoolbox.videodecoder.hevc.inproc");
    CFStringRef id_hev1 = in_xpc_service
        ? CFSTR("org.strixarc.videotoolbox.videodecoder.hev1.vcn")
        : CFSTR("org.strixarc.videotoolbox.videodecoder.hev1.inproc");
    CFStringRef id_dvhe = in_xpc_service
        ? CFSTR("org.strixarc.videotoolbox.videodecoder.dvhe.vcn")
        : CFSTR("org.strixarc.videotoolbox.videodecoder.dvhe.inproc");
    const void *keys[4] = {
        kVTVideoDecoder_IsHardwareAccelerated,
        kVTVideoDecoder_AllowSandboxedDecode,
        CFSTR("CMClassImplementationID"),
        CFSTR("VTRating")
    };
    const void *vals_h264[4] = { kCFBooleanTrue, allow_sb, id_h264, avc_rating };
    const void *vals_hevc[4] = { kCFBooleanTrue, allow_sb, id_hevc, rating };
    const void *vals_hev1[4] = { kCFBooleanTrue, allow_sb, id_hev1, rating };
    const void *vals_dvhe[4] = { kCFBooleanTrue, allow_sb, id_dvhe, rating };

    CFDictionaryRef info_h264 = CFDictionaryCreate(kCFAllocatorDefault, keys, vals_h264, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionaryRef info_hevc = CFDictionaryCreate(kCFAllocatorDefault, keys, vals_hevc, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionaryRef info_hev1 = CFDictionaryCreate(kCFAllocatorDefault, keys, vals_hev1, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionaryRef info_dvhe = CFDictionaryCreate(kCFAllocatorDefault, keys, vals_dvhe, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

    VTRegisterVideoDecoderWithInfo(kCMVideoCodecType_H264, info_h264, (void *)StrixVCN_CreateH264Decoder);
    VTRegisterVideoDecoderWithInfo(kCMVideoCodecType_HEVC, info_hevc, (void *)StrixVCN_CreateHEVCDecoder);
    VTRegisterVideoDecoderWithInfo((CMVideoCodecType)'hev1', info_hev1, (void *)StrixVCN_CreateHEVCDecoder);
    VTRegisterVideoDecoderWithInfo((CMVideoCodecType)'dvhe', info_dvhe, (void *)StrixVCN_CreateHEVCDecoder);

    if (strix_av1_available()) {
        CFStringRef id_av1 = in_xpc_service
            ? CFSTR("org.strixarc.videotoolbox.videodecoder.av1.vcn")
            : CFSTR("org.strixarc.videotoolbox.videodecoder.av1.inproc");
        const void *vals_av1[4] = { kCFBooleanTrue, allow_sb, id_av1, rating };
        CFDictionaryRef info_av1 = CFDictionaryCreate(kCFAllocatorDefault, keys, vals_av1, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        VTRegisterVideoDecoderWithInfo(kStrixCodecType_AV1, info_av1, (void *)StrixVCN_CreateAV1Decoder);
        if (info_av1) CFRelease(info_av1);
    }

    if (strix_vp9_available()) {
        // Initialize VideoToolbox's supplemental VP9 table first so our registration takes priority
        VTRegisterSupplementalVideoDecoderIfAvailable(kStrixCodecType_VP9);
        CFStringRef id_vp9 = in_xpc_service
            ? CFSTR("org.strixarc.videotoolbox.videodecoder.vp9.vcn")
            : CFSTR("org.strixarc.videotoolbox.videodecoder.vp9.inproc");
        const void *vals_vp9[4] = { kCFBooleanTrue, allow_sb, id_vp9, rating };
        CFDictionaryRef info_vp9 = CFDictionaryCreate(kCFAllocatorDefault, keys, vals_vp9, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        VTRegisterVideoDecoderWithInfo(kStrixCodecType_VP9, info_vp9, (void *)StrixVCN_CreateVP9Decoder);
        if (info_vp9) CFRelease(info_vp9);
    }

    if (info_h264) CFRelease(info_h264);
    if (info_hevc) CFRelease(info_hevc);
    if (info_hev1) CFRelease(info_hev1);
    if (info_dvhe) CFRelease(info_dvhe);
    if (rating) CFRelease(rating);
    if (avc_rating) CFRelease(avc_rating);
}

__attribute__((visibility("default")))
void StrixVCN_RegisterInProcess(void) {
    StrixVCN_RegisterWithMode(0);
}
