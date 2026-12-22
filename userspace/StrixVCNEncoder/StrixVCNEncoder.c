#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <IOSurface/IOSurface.h>
#include <VideoToolbox/VideoToolbox.h>
#include <IOKit/IOKitLib.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

typedef CFTypeRef CMBaseObjectRef;
typedef uint64_t CMBaseClassID;
typedef CFTypeRef VTVideoEncoderRef;
typedef CFTypeRef VTEncoderSessionRef;
typedef void *VTVideoEncoderFrameRef;

#define kStrixCodecType_AV1 ((CMVideoCodecType)0x61763031u)
#define kStrixPixelFormat_420v ((OSType)0x34323076u)
#define kStrixPixelFormat_420f ((OSType)0x34323066u)
#define kStrixPixelFormat_x420 ((OSType)0x78343230u)
#define kStrixPixelFormat_xf20 ((OSType)0x78663230u)
#define kStrixPixelFormat_y420 ((OSType)0x79343230u)
#define kStrixPixelFormat_f420 ((OSType)0x66343230u)
#define kStrixPixelFormat_BGRA ((OSType)0x42475241u)

extern CMBaseClassID VTVideoEncoderGetClassID(void);
extern CMBaseObjectRef VTVideoEncoderGetCMBaseObject(VTVideoEncoderRef encoder);
extern OSStatus CMDerivedObjectCreate(
    CFAllocatorRef allocator,
    const void *vtable,
    CMBaseClassID base_class_id,
    CMBaseObjectRef *object_out
);
extern void *CMBaseObjectGetDerivedStorage(CMBaseObjectRef base_obj);
extern OSStatus VTRegisterVideoEncoderWithInfo(
    CMVideoCodecType codec_type,
    CFDictionaryRef info_dict,
    void *create_instance_fn
);
extern OSStatus VTEncoderSessionSetPixelBufferAttributes(
    VTEncoderSessionRef session,
    CFDictionaryRef attributes
);
extern OSStatus VTEncoderSessionCreateVideoFormatDescription(
    VTEncoderSessionRef session,
    CMVideoCodecType codec_type,
    int32_t width,
    int32_t height,
    CFDictionaryRef extensions,
    CMVideoFormatDescriptionRef *format_desc_out
);
extern OSStatus VTEncoderSessionCreateVideoFormatDescriptionFromHEVCParameterSets(
    VTEncoderSessionRef session,
    size_t param_set_count,
    const uint8_t *const *param_set_ptrs,
    const size_t *param_set_sizes,
    int nal_unit_header_len,
    CFDictionaryRef extensions,
    CMFormatDescriptionRef *format_desc_out
);
extern OSStatus VTEncoderSessionCreateCMBlockBuffer(
    VTEncoderSessionRef session,
    size_t byte_length,
    CMBlockBufferRef *block_buffer_out
);
extern OSStatus VTEncoderSessionEnqueuePresentationTimeStamp(
    VTEncoderSessionRef session,
    CMTime pts_val
);
extern OSStatus VTEncoderSessionDequeueDecodeTimeStamp(
    VTEncoderSessionRef session,
    CMTime *dts_out
);
extern OSStatus VTEncoderSessionEmitEncodedFrame(
    VTEncoderSessionRef session,
    VTVideoEncoderFrameRef source_frame,
    OSStatus status_code,
    VTEncodeInfoFlags info_flags,
    CMSampleBufferRef sample_buffer
);
extern const CFStringRef kVTVideoEncoder_IsHardwareAccelerated;

#pragma pack(push, 4)
typedef struct {
    uint32_t version;
    size_t derived_storage_size;
    Boolean (*equal)(CMBaseObjectRef obj_a, CMBaseObjectRef obj_b);
    OSStatus (*invalidate)(CMBaseObjectRef base_obj);
    OSStatus (*finalize)(CMBaseObjectRef base_obj);
    CFStringRef (*copy_debug_description)(CMBaseObjectRef base_obj);
    OSStatus (*copy_property)(CMBaseObjectRef base_obj, CFStringRef prop_key, CFAllocatorRef alloc, void *val_out);
    OSStatus (*set_property)(CMBaseObjectRef base_obj, CFStringRef prop_key, CFTypeRef prop_val);
    void *reserved[4];
} StrixCMBaseVTable;

typedef struct {
    uint32_t version;
    OSStatus (*begin_session)(VTVideoEncoderRef encoder, VTEncoderSessionRef session, CMVideoDimensions dims, CFDictionaryRef spec);
    OSStatus (*encode_frame)(VTVideoEncoderRef encoder, VTVideoEncoderFrameRef frame_ref, CVImageBufferRef image_buf, CFDictionaryRef frame_props, VTEncodeInfoFlags *info_out, CMTime pts_val, CMTime dur_val);
    OSStatus (*complete_frames)(VTVideoEncoderRef encoder, CMTime complete_until_pts);
    OSStatus (*copy_supported_properties)(VTVideoEncoderRef encoder, CFDictionaryRef *dict_out);
    void *set_properties;
    void *copy_serializable_properties;
    OSStatus (*prepare_to_encode_frames)(VTVideoEncoderRef encoder);
    void *reserved[9];
} StrixVTEncoderVTable;
#pragma pack(pop)

_Static_assert(sizeof(StrixCMBaseVTable) == 0x5c, "StrixCMBaseVTable size mismatch");
_Static_assert(sizeof(StrixVTEncoderVTable) == 0x84, "StrixVTEncoderVTable size mismatch");

typedef struct {
    uint64_t version;
    const StrixCMBaseVTable *base_class;
    const StrixVTEncoderVTable *derived_class;
} StrixCMClass;

typedef struct AVBufferRef AVBufferRef;
typedef struct AVDictionary AVDictionary;
typedef struct AVCodec AVCodec;

extern const AVCodec *avcodec_find_encoder_by_name(const char *codec_name);
extern void *avcodec_alloc_context3(const AVCodec *codec);
extern int avcodec_open2(void *avctx, const AVCodec *codec, AVDictionary **options);
extern void avcodec_free_context(void **avctx);
extern void avcodec_flush_buffers(void *avctx);
extern int avcodec_send_frame(void *avctx, const void *frame);
extern int avcodec_receive_packet(void *avctx, void *avpkt);
extern void *av_packet_alloc(void);
extern void av_packet_free(void **avpkt);
extern void av_packet_unref(void *avpkt);
extern void *av_frame_alloc(void);
extern void av_frame_free(void **frame);
extern void av_frame_unref(void *frame);
extern int av_frame_get_buffer(void *frame, int align_bytes);
extern AVBufferRef *av_buffer_ref(const AVBufferRef *buf_ref);
extern void av_buffer_unref(AVBufferRef **buf_ref);
extern int av_dict_set(AVDictionary **dict_ptr, const char *dict_key, const char *dict_val, int dict_flags);
extern void av_dict_free(AVDictionary **dict_ptr);
extern int av_hwdevice_find_type_by_name(const char *dev_name);
extern int av_hwdevice_ctx_create(AVBufferRef **device_ctx, int dev_type, const char *device_str, AVDictionary *opts, int dev_flags);
extern AVBufferRef *av_hwframe_ctx_alloc(AVBufferRef *device_ctx);
extern int av_hwframe_ctx_init(AVBufferRef *frames_ref);
extern int av_hwframe_get_buffer(AVBufferRef *hwframe_ctx, void *frame, int buf_flags);
extern int av_hwframe_transfer_data(void *dst_frame, const void *src_frame, int xfer_flags);
extern int av_get_pix_fmt(const char *fmt_name);
extern int av_opt_set(void *opt_obj, const char *opt_name, const char *opt_val, int search_flags);
extern int av_opt_set_int(void *opt_obj, const char *opt_name, int64_t opt_val, int search_flags);
extern void av_log_set_level(int log_level);

#define STRIX_AV_NOPTS_VALUE ((int64_t)0x8000000000000000ULL)
#define STRIX_AV_CODEC_FLAG_GLOBAL_HEADER (1 << 22)
#define STRIX_AV_PKT_FLAG_KEY 0x0001
#define STRIX_AV_OPT_SEARCH_CHILDREN 1
#define STRIX_AVERROR_EAGAIN (-35)
#define STRIX_AVERROR_EOF (-(int)((uint32_t)'E' | ((uint32_t)'O' << 8) | ((uint32_t)'F' << 16) | ((uint32_t)' ' << 24)))
#define STRIX_VK_QUEUE_VIDEO_ENCODE_BIT_KHR 0x00000040u
#define STRIX_VKENC_CAP_QUEUE (1u << 0)
#define STRIX_VKENC_CAP_H264  (1u << 1)
#define STRIX_VKENC_CAP_H265  (1u << 2)
#define STRIX_VKENC_CAP_AV1   (1u << 3)
#define STRIX_MAX_PENDING_ENC 128

typedef void *(*StrixVkGetInstanceProcAddrFn)(void *instance, const char *proc_name);
typedef struct {
    uint32_t queue_flags;
    uint32_t queue_count;
    uint32_t timestamp_valid_bits;
    uint32_t min_image_transfer_granularity[3];
} StrixVkQueueFamilyProperties;
typedef struct {
    char extension_name[256];
    uint32_t spec_version;
} StrixVkExtensionProperties;
typedef void (*StrixVkGetPhysDevQFPropsFn)(void *phys_dev, uint32_t *count_ptr, StrixVkQueueFamilyProperties *props_ptr);
typedef int32_t (*StrixVkEnumDevExtPropsFn)(void *phys_dev, const char *layer_name, uint32_t *count_ptr, StrixVkExtensionProperties *props_ptr);

static pthread_once_t g_enc_static_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_enc_vcn_lock = PTHREAD_MUTEX_INITIALIZER;
static AVBufferRef *g_enc_vk_dev = NULL;
static int g_enc_vk_refcount = 0;
static uint32_t g_enc_vk_caps = 0;
static _Atomic int g_enc_saw_gvax_on = 0;
static int g_enc_fmt_vulkan = -1;
static int g_enc_fmt_nv12 = -1;
static int g_enc_fmt_p010le = -1;
static CFDictionaryRef g_enc_supported_props = NULL;

typedef struct {
    int in_use;
    int64_t seq_id;
    VTVideoEncoderFrameRef source_frame;
    CMTime orig_pts;
    CMTime orig_duration;
    Boolean enqueued_pts;
} StrixPendingEncFrame;

typedef struct {
    pthread_mutex_t mutex;
    CMVideoCodecType codec_type;
    VTEncoderSessionRef session;
    CMVideoFormatDescriptionRef format_desc;

    AVBufferRef *vk_dev;
    AVBufferRef *hw_frames_ref;
    uint8_t *avctx;
    uint8_t *pkt;
    uint8_t *sw_frame;
    uint8_t *hw_frame;
    Boolean has_vk_ref;
    Boolean encoder_opened;
    Boolean drained_eof;
    Boolean opened_10bit;
    Boolean opened_full_range;
    Boolean invalidated;

    int32_t opened_rc_mode;
    int64_t opened_target_bps;
    int64_t opened_max_bps;
    int32_t opened_buf_bits;
    int64_t opened_qp_val;
    int32_t opened_fps_num;
    int32_t opened_fps_den;
    int32_t opened_gop_frames;
    uint64_t last_reopen_ms;

    int32_t width;
    int32_t height;
    int64_t average_bitrate;
    int64_t constant_bitrate;
    int64_t data_rate_limit_bps;
    int64_t data_rate_limit_buf_bits;
    int32_t max_keyframe_interval;
    double max_keyframe_duration;
    double expected_frame_rate;
    float quality_value;
    Boolean has_quality;
    Boolean allow_frame_reordering;
    Boolean allow_temporal_compression;
    Boolean real_time;
    Boolean prioritize_speed;
    Boolean want_10bit;

    CFStringRef profile_level;
    CFStringRef h264_entropy_mode;
    CFStringRef color_primaries;
    CFStringRef transfer_function;
    CFStringRef ycbcr_matrix;
    CFNumberRef gamma_level;
    CFDictionaryRef pixel_aspect_ratio;
    CFArrayRef data_rate_limits_cf;

    uint8_t *payload_buf;
    size_t payload_cap;

    int64_t next_seq_id;
    uint64_t frames_submitted;
    int32_t pending_count;
    StrixPendingEncFrame pending[STRIX_MAX_PENDING_ENC];
} StrixEncoderCtx;

static int query_nmx_gvax_hw(void) {
    io_service_t nmx_svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("NMXAccel"));
    if (!nmx_svc) {
        return -1;
    }
    CFTypeRef prop_ref = IORegistryEntryCreateCFProperty(nmx_svc, CFSTR("IOGVAXDecode"), kCFAllocatorDefault, 0);
    IOObjectRelease(nmx_svc);
    if (!prop_ref) {
        return 0;
    }
    int prop_val = 0;
    if (CFGetTypeID(prop_ref) == CFNumberGetTypeID()) {
        CFNumberGetValue((CFNumberRef)prop_ref, kCFNumberIntType, &prop_val);
    }
    CFRelease(prop_ref);
    if (prop_val != 0) {
        atomic_store(&g_enc_saw_gvax_on, 1);
        return 1;
    }
    return 0;
}

static Boolean strix_vcn_hw_available(void) {
    io_service_t bringup_svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PhxBringup"));
    if (bringup_svc) {
        CFTypeRef hung_prop = IORegistryEntryCreateCFProperty(bringup_svc, CFSTR("phx-vcn-hung"), kCFAllocatorDefault, 0);
        if (hung_prop) {
            int hung_val = 0;
            if (CFGetTypeID(hung_prop) == CFNumberGetTypeID()) {
                CFNumberGetValue((CFNumberRef)hung_prop, kCFNumberIntType, &hung_val);
            }
            CFRelease(hung_prop);
            if (hung_val != 0) {
                IOObjectRelease(bringup_svc);
                return false;
            }
        }
        CFTypeRef vcn_prop = IORegistryEntryCreateCFProperty(bringup_svc, CFSTR("phx-vcn"), kCFAllocatorDefault, 0);
        IOObjectRelease(bringup_svc);
        if (vcn_prop) {
            int vcn_val = 0;
            if (CFGetTypeID(vcn_prop) == CFNumberGetTypeID()) {
                CFNumberGetValue((CFNumberRef)vcn_prop, kCFNumberIntType, &vcn_val);
            }
            CFRelease(vcn_prop);
            return (vcn_val == 1);
        }
    }

    int gvax_state = query_nmx_gvax_hw();
    if (gvax_state == 1) {
        return true;
    }
    if (gvax_state == 0 && atomic_load(&g_enc_saw_gvax_on) != 0) {
        return false;
    }
    return (!bringup_svc || getenv("RADV_DARWIN_PROXY") != NULL);
}

static uint32_t codec_required_vk_enc_caps(CMVideoCodecType codec_type) {
    if (codec_type == kCMVideoCodecType_H264) {
        return STRIX_VKENC_CAP_QUEUE | STRIX_VKENC_CAP_H264;
    }
    if (codec_type == kStrixCodecType_AV1) {
        return STRIX_VKENC_CAP_QUEUE | STRIX_VKENC_CAP_AV1;
    }
    return STRIX_VKENC_CAP_QUEUE | STRIX_VKENC_CAP_H265;
}

static const char *codec_ffmpeg_encoder_name(CMVideoCodecType codec_type) {
    if (codec_type == kCMVideoCodecType_H264) {
        return "h264_vulkan";
    }
    if (codec_type == kStrixCodecType_AV1) {
        return "av1_vulkan";
    }
    return "hevc_vulkan";
}

static CFStringRef codec_encoder_id_string(CMVideoCodecType codec_type) {
    if (codec_type == kCMVideoCodecType_H264) {
        return CFSTR("com.0strixarc.vcn.encoder.h264");
    }
    if (codec_type == kStrixCodecType_AV1) {
        return CFSTR("com.0strixarc.vcn.encoder.av1");
    }
    return CFSTR("com.0strixarc.vcn.encoder.hevc");
}

static uint32_t probe_vulkan_encode_caps(AVBufferRef *vk_dev, int vk_type) {
    if (!vk_dev) {
        return 0;
    }
    uint8_t *dev_ctx = *(uint8_t **)((uint8_t *)vk_dev + 8);
    if (!dev_ctx) {
        return 0;
    }
    int dev_dtype = *(int *)(dev_ctx + 0x08);
    if (dev_dtype != vk_type) {
        return 0;
    }
    uint8_t *vk_ctx = *(uint8_t **)(dev_ctx + 0x10);
    if (!vk_ctx) {
        return 0;
    }

    StrixVkGetInstanceProcAddrFn get_proc_addr = *(StrixVkGetInstanceProcAddrFn *)(vk_ctx + 0x08);
    void *vk_inst = *(void **)(vk_ctx + 0x10);
    void *vk_phys = *(void **)(vk_ctx + 0x18);
    if (!get_proc_addr || !vk_inst || !vk_phys) {
        return 0;
    }

    StrixVkGetPhysDevQFPropsFn get_qf_props =
        (StrixVkGetPhysDevQFPropsFn)get_proc_addr(vk_inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    StrixVkEnumDevExtPropsFn enum_dev_exts =
        (StrixVkEnumDevExtPropsFn)get_proc_addr(vk_inst, "vkEnumerateDeviceExtensionProperties");
    if (!get_qf_props || !enum_dev_exts) {
        return 0;
    }

    uint32_t qf_count = 0;
    get_qf_props(vk_phys, &qf_count, NULL);
    if (qf_count == 0 || qf_count > 64) {
        return 0;
    }
    StrixVkQueueFamilyProperties *qf_props =
        (StrixVkQueueFamilyProperties *)calloc(qf_count, sizeof(*qf_props));
    if (!qf_props) {
        return 0;
    }
    get_qf_props(vk_phys, &qf_count, qf_props);
    Boolean has_encode_queue = false;
    for (uint32_t idx = 0; idx < qf_count; idx++) {
        if (qf_props[idx].queue_count > 0 &&
            (qf_props[idx].queue_flags & STRIX_VK_QUEUE_VIDEO_ENCODE_BIT_KHR) != 0) {
            has_encode_queue = true;
            break;
        }
    }
    free(qf_props);
    if (!has_encode_queue) {
        return 0;
    }

    uint32_t ext_count = 0;
    if (enum_dev_exts(vk_phys, NULL, &ext_count, NULL) != 0 || ext_count == 0 || ext_count > 2048) {
        return 0;
    }
    StrixVkExtensionProperties *ext_props =
        (StrixVkExtensionProperties *)calloc(ext_count, sizeof(*ext_props));
    if (!ext_props) {
        return 0;
    }
    uint32_t cap_bits = 0;
    Boolean has_encode_ext = false;
    if (enum_dev_exts(vk_phys, NULL, &ext_count, ext_props) == 0) {
        for (uint32_t idx = 0; idx < ext_count; idx++) {
            const char *ext_name = ext_props[idx].extension_name;
            if (strcmp(ext_name, "VK_KHR_video_encode_queue") == 0) {
                has_encode_ext = true;
            } else if (strcmp(ext_name, "VK_KHR_video_encode_h264") == 0) {
                cap_bits |= STRIX_VKENC_CAP_H264;
            } else if (strcmp(ext_name, "VK_KHR_video_encode_h265") == 0) {
                cap_bits |= STRIX_VKENC_CAP_H265;
            } else if (strcmp(ext_name, "VK_KHR_video_encode_av1") == 0) {
                cap_bits |= STRIX_VKENC_CAP_AV1;
            }
        }
    }
    free(ext_props);
    if (!has_encode_ext) {
        return 0;
    }
    return cap_bits | STRIX_VKENC_CAP_QUEUE;
}

static void enc_init_static_once(void) {
    av_log_set_level(16);
    g_enc_fmt_vulkan = av_get_pix_fmt("vulkan");
    g_enc_fmt_nv12 = av_get_pix_fmt("nv12");
    g_enc_fmt_p010le = av_get_pix_fmt("p010le");

    CFDictionaryRef empty_dict = CFDictionaryCreate(
        kCFAllocatorDefault, NULL, NULL, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks
    );
    if (empty_dict) {
        const void *prop_keys[] = {
            kVTCompressionPropertyKey_AverageBitRate,
            kVTCompressionPropertyKey_ConstantBitRate,
            kVTCompressionPropertyKey_DataRateLimits,
            kVTCompressionPropertyKey_MaxKeyFrameInterval,
            kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration,
            kVTCompressionPropertyKey_AllowFrameReordering,
            kVTCompressionPropertyKey_AllowTemporalCompression,
            kVTCompressionPropertyKey_PixelAspectRatio,
            kVTCompressionPropertyKey_ProfileLevel,
            kVTCompressionPropertyKey_ColorPrimaries,
            kVTCompressionPropertyKey_TransferFunction,
            kVTCompressionPropertyKey_YCbCrMatrix,
            kVTCompressionPropertyKey_GammaLevel,
            kVTCompressionPropertyKey_ExpectedFrameRate,
            kVTCompressionPropertyKey_RealTime,
            kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality,
            kVTCompressionPropertyKey_H264EntropyMode,
            kVTCompressionPropertyKey_Quality,
            kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder,
            kVTCompressionPropertyKey_EncoderID,
            kVTCompressionPropertyKey_NumberOfPendingFrames,
            kVTCompressionPropertyKey_MoreFramesBeforeStart,
            kVTCompressionPropertyKey_MoreFramesAfterEnd,
            kVTCompressionPropertyKey_CleanAperture,
            kVTCompressionPropertyKey_MaximizePowerEfficiency,
            kVTCompressionPropertyKey_PreserveDynamicHDRMetadata,
            kVTCompressionPropertyKey_MaxFrameDelayCount,
            kVTCompressionPropertyKey_FieldCount
        };
        CFIndex key_count = (CFIndex)(sizeof(prop_keys) / sizeof(prop_keys[0]));
        const void *prop_vals[32];
        for (CFIndex idx = 0; idx < key_count; idx++) {
            prop_vals[idx] = empty_dict;
        }
        g_enc_supported_props = CFDictionaryCreate(
            kCFAllocatorDefault, prop_keys, prop_vals, key_count,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks
        );
        CFRelease(empty_dict);
    }
}

static AVBufferRef *acquire_vulkan_encode_device(CMVideoCodecType codec_type) {
    if (!strix_vcn_hw_available()) {
        return NULL;
    }
    pthread_once(&g_enc_static_once, enc_init_static_once);

    uint32_t need_caps = codec_required_vk_enc_caps(codec_type);
    pthread_mutex_lock(&g_enc_vcn_lock);
    if (!g_enc_vk_dev) {
        int vk_type = av_hwdevice_find_type_by_name("vulkan");
        if (vk_type > 0) {
            AVDictionary *dev_opts = NULL;
            av_dict_set(&dev_opts, "avoid_host_import", "1", 0);
            if (av_hwdevice_ctx_create(&g_enc_vk_dev, vk_type, "0", dev_opts, 0) < 0) {
                g_enc_vk_dev = NULL;
                g_enc_vk_caps = 0;
            } else {
                g_enc_vk_caps = probe_vulkan_encode_caps(g_enc_vk_dev, vk_type);
                if ((g_enc_vk_caps & STRIX_VKENC_CAP_QUEUE) == 0) {
                    av_buffer_unref(&g_enc_vk_dev);
                    g_enc_vk_dev = NULL;
                    g_enc_vk_caps = 0;
                }
            }
            av_dict_free(&dev_opts);
        }
    }
    AVBufferRef *ret_ref = NULL;
    if (g_enc_vk_dev && (g_enc_vk_caps & need_caps) == need_caps) {
        ret_ref = av_buffer_ref(g_enc_vk_dev);
        if (ret_ref) {
            g_enc_vk_refcount++;
        }
    }
    pthread_mutex_unlock(&g_enc_vcn_lock);
    return ret_ref;
}

static void release_vulkan_encode_device(void) {
    pthread_mutex_lock(&g_enc_vcn_lock);
    if (g_enc_vk_refcount > 0) {
        g_enc_vk_refcount--;
        if (g_enc_vk_refcount == 0 && g_enc_vk_dev) {
            av_buffer_unref(&g_enc_vk_dev);
            g_enc_vk_dev = NULL;
            g_enc_vk_caps = 0;
        }
    }
    pthread_mutex_unlock(&g_enc_vcn_lock);
}

static Boolean cf_string_contains(CFStringRef haystack, CFStringRef needle) {
    if (!haystack || !needle) {
        return false;
    }
    CFRange found = CFStringFind(haystack, needle, 0);
    return (found.location != kCFNotFound);
}

static Boolean cf_get_int64(CFTypeRef cf_val, int64_t *out_val) {
    if (!cf_val || CFGetTypeID(cf_val) != CFNumberGetTypeID()) {
        return false;
    }
    return CFNumberGetValue((CFNumberRef)cf_val, kCFNumberSInt64Type, out_val) != 0;
}

static Boolean cf_get_double(CFTypeRef cf_val, double *out_val) {
    if (!cf_val || CFGetTypeID(cf_val) != CFNumberGetTypeID()) {
        return false;
    }
    return CFNumberGetValue((CFNumberRef)cf_val, kCFNumberDoubleType, out_val) != 0;
}

static Boolean cf_get_bool(CFTypeRef cf_val, Boolean *out_val) {
    if (!cf_val) {
        return false;
    }
    if (CFGetTypeID(cf_val) == CFBooleanGetTypeID()) {
        *out_val = CFBooleanGetValue((CFBooleanRef)cf_val);
        return true;
    }
    if (CFGetTypeID(cf_val) == CFNumberGetTypeID()) {
        int32_t num_val = 0;
        if (CFNumberGetValue((CFNumberRef)cf_val, kCFNumberSInt32Type, &num_val)) {
            *out_val = (num_val != 0);
            return true;
        }
    }
    return false;
}

static int map_color_primaries_to_av(CFStringRef primaries) {
    if (!primaries) {
        return 2;
    }
    if (CFEqual(primaries, kCVImageBufferColorPrimaries_ITU_R_709_2)) {
        return 1;
    }
    if (CFEqual(primaries, kCVImageBufferColorPrimaries_SMPTE_C)) {
        return 6;
    }
    if (CFEqual(primaries, kCVImageBufferColorPrimaries_EBU_3213)) {
        return 5;
    }
    if (CFEqual(primaries, kCVImageBufferColorPrimaries_ITU_R_2020)) {
        return 9;
    }
    if (CFEqual(primaries, kCVImageBufferColorPrimaries_P3_D65)) {
        return 12;
    }
    if (CFEqual(primaries, kCVImageBufferColorPrimaries_DCI_P3)) {
        return 11;
    }
    return 2;
}

static int map_transfer_function_to_av(CFStringRef transfer_fn) {
    if (!transfer_fn) {
        return 2;
    }
    if (CFEqual(transfer_fn, kCVImageBufferTransferFunction_ITU_R_709_2)) {
        return 1;
    }
    if (CFEqual(transfer_fn, kCVImageBufferTransferFunction_SMPTE_240M_1995)) {
        return 7;
    }
    if (CFEqual(transfer_fn, kCVImageBufferTransferFunction_Linear)) {
        return 8;
    }
    if (CFEqual(transfer_fn, kCVImageBufferTransferFunction_sRGB)) {
        return 13;
    }
    if (CFEqual(transfer_fn, kCVImageBufferTransferFunction_ITU_R_2020)) {
        return 14;
    }
    if (CFEqual(transfer_fn, kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ)) {
        return 16;
    }
    if (CFEqual(transfer_fn, kCVImageBufferTransferFunction_ITU_R_2100_HLG)) {
        return 18;
    }
    return 2;
}

static int map_ycbcr_matrix_to_av(CFStringRef matrix_str) {
    if (!matrix_str) {
        return 2;
    }
    if (CFEqual(matrix_str, kCVImageBufferYCbCrMatrix_ITU_R_709_2)) {
        return 1;
    }
    if (CFEqual(matrix_str, kCVImageBufferYCbCrMatrix_ITU_R_601_4)) {
        return 6;
    }
    if (CFEqual(matrix_str, kCVImageBufferYCbCrMatrix_SMPTE_240M_1995)) {
        return 7;
    }
    if (CFEqual(matrix_str, kCVImageBufferYCbCrMatrix_ITU_R_2020)) {
        return 9;
    }
    return 2;
}

static Boolean check_dimensions_valid(CMVideoCodecType codec_type, int32_t width, int32_t height) {
    if (codec_type == kCMVideoCodecType_H264) {
        return (width >= 128 && width <= 4096 && height >= 128 && height <= 4096);
    }
    return (width >= 130 && width <= 8192 && height >= 128 && height <= 4352);
}

static Boolean ensure_payload_capacity(StrixEncoderCtx *ctx, size_t needed) {
    if (needed <= ctx->payload_cap && ctx->payload_buf) {
        return true;
    }
    size_t next_cap = ctx->payload_cap ? ctx->payload_cap : 65536;
    while (next_cap < needed) {
        next_cap *= 2;
    }
    uint8_t *new_buf = (uint8_t *)realloc(ctx->payload_buf, next_cap);
    if (!new_buf) {
        return false;
    }
    ctx->payload_buf = new_buf;
    ctx->payload_cap = next_cap;
    return true;
}

static const uint8_t *find_annexb_start_code(const uint8_t *buf_start, const uint8_t *buf_end, size_t *code_len_out) {
    const uint8_t *scan_ptr = buf_start;
    while (scan_ptr + 3 <= buf_end) {
        if (scan_ptr[0] == 0 && scan_ptr[1] == 0) {
            if (scan_ptr[2] == 1) {
                if (code_len_out) {
                    *code_len_out = 3;
                }
                return scan_ptr;
            }
            if (scan_ptr + 4 <= buf_end && scan_ptr[2] == 0 && scan_ptr[3] == 1) {
                if (code_len_out) {
                    *code_len_out = 4;
                }
                return scan_ptr;
            }
        }
        scan_ptr++;
    }
    return NULL;
}

static CFDictionaryRef build_format_extensions(StrixEncoderCtx *ctx, CFDictionaryRef atoms_dict) {
    CFMutableDictionaryRef ext_dict = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 12,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks
    );
    if (!ext_dict) {
        return NULL;
    }
    if (atoms_dict) {
        CFDictionarySetValue(ext_dict, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms, atoms_dict);
    }
    if (ctx->color_primaries) {
        CFDictionarySetValue(ext_dict, kCMFormatDescriptionExtension_ColorPrimaries, ctx->color_primaries);
    }
    if (ctx->transfer_function) {
        CFDictionarySetValue(ext_dict, kCMFormatDescriptionExtension_TransferFunction, ctx->transfer_function);
    }
    if (ctx->ycbcr_matrix) {
        CFDictionarySetValue(ext_dict, kCMFormatDescriptionExtension_YCbCrMatrix, ctx->ycbcr_matrix);
    }
    if (ctx->gamma_level) {
        CFDictionarySetValue(ext_dict, kCMFormatDescriptionExtension_GammaLevel, ctx->gamma_level);
    }
    if (ctx->pixel_aspect_ratio) {
        CFDictionarySetValue(ext_dict, kCMFormatDescriptionExtension_PixelAspectRatio, ctx->pixel_aspect_ratio);
    }
    if (ctx->opened_full_range) {
        CFDictionarySetValue(ext_dict, kCMFormatDescriptionExtension_FullRangeVideo, kCFBooleanTrue);
    }
    return ext_dict;
}

static uint32_t read_bits_be(const uint8_t *buf_ptr, size_t buf_len, size_t *bit_pos, size_t bit_count) {
    uint32_t acc = 0;
    for (size_t idx = 0; idx < bit_count; idx++) {
        size_t byte_idx = (*bit_pos) >> 3;
        size_t bit_shift = 7 - ((*bit_pos) & 7);
        uint32_t bit_val = 0;
        if (byte_idx < buf_len) {
            bit_val = (uint32_t)((buf_ptr[byte_idx] >> bit_shift) & 1u);
        }
        acc = (acc << 1) | bit_val;
        (*bit_pos)++;
    }
    return acc;
}

static Boolean extract_av1_seq_header_obu(const uint8_t *src_data, size_t src_len, const uint8_t **obu_ptr_out, size_t *obu_len_out) {
    size_t offset = 0;
    while (offset < src_len) {
        uint8_t hdr_byte = src_data[offset];
        uint8_t obu_type = (hdr_byte >> 3) & 0x0Fu;
        Boolean has_ext = ((hdr_byte & 0x04u) != 0);
        Boolean has_size = ((hdr_byte & 0x02u) != 0);
        size_t hdr_size = 1 + (has_ext ? 1 : 0);
        if (offset + hdr_size > src_len) {
            break;
        }
        size_t payload_len = 0;
        size_t leb_bytes = 0;
        if (has_size) {
            for (size_t idx = 0; idx < 8; idx++) {
                if (offset + hdr_size + idx >= src_len) {
                    return false;
                }
                uint8_t leb_byte = src_data[offset + hdr_size + idx];
                payload_len |= ((size_t)(leb_byte & 0x7Fu)) << (idx * 7);
                leb_bytes++;
                if ((leb_byte & 0x80u) == 0) {
                    break;
                }
            }
        } else {
            payload_len = src_len - (offset + hdr_size);
        }
        size_t total_obu_len = hdr_size + leb_bytes + payload_len;
        if (offset + total_obu_len > src_len) {
            break;
        }
        if (obu_type == 1) {
            *obu_ptr_out = src_data + offset;
            *obu_len_out = total_obu_len;
            return true;
        }
        offset += total_obu_len;
    }
    return false;
}

static OSStatus create_h264_format_desc(StrixEncoderCtx *ctx, const uint8_t *annexb_data, size_t annexb_len) {
    const uint8_t *sps_ptr = NULL;
    size_t sps_len = 0;
    const uint8_t *pps_ptr = NULL;
    size_t pps_len = 0;

    const uint8_t *buf_end = annexb_data + annexb_len;
    size_t start_len = 0;
    const uint8_t *cur_pos = find_annexb_start_code(annexb_data, buf_end, &start_len);
    while (cur_pos) {
        const uint8_t *nal_start = cur_pos + start_len;
        size_t next_start_len = 0;
        const uint8_t *next_pos = find_annexb_start_code(nal_start, buf_end, &next_start_len);
        const uint8_t *nal_end = next_pos ? next_pos : buf_end;
        while (nal_end > nal_start && nal_end[-1] == 0) {
            nal_end--;
        }
        size_t nal_len = (size_t)(nal_end - nal_start);
        if (nal_len > 0) {
            uint8_t nal_type = nal_start[0] & 0x1Fu;
            if (nal_type == 7 && !sps_ptr) {
                sps_ptr = nal_start;
                sps_len = nal_len;
            } else if (nal_type == 8 && !pps_ptr) {
                pps_ptr = nal_start;
                pps_len = nal_len;
            }
        }
        cur_pos = next_pos;
        start_len = next_start_len;
    }

    if (!sps_ptr || !pps_ptr || sps_len < 4) {
        return kVTVideoEncoderMalfunctionErr;
    }

    const uint8_t *param_ptrs[2] = { sps_ptr, pps_ptr };
    size_t param_sizes[2] = { sps_len, pps_len };
    CMVideoFormatDescriptionRef temp_desc = NULL;
    OSStatus err = CMVideoFormatDescriptionCreateFromH264ParameterSets(
        kCFAllocatorDefault, 2, param_ptrs, param_sizes, 4, &temp_desc
    );
    if (err != noErr || !temp_desc) {
        return err ? err : kVTVideoEncoderMalfunctionErr;
    }

    CFDictionaryRef atoms_dict = (CFDictionaryRef)CMFormatDescriptionGetExtension(
        temp_desc, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms
    );
    CFDictionaryRef ext_dict = build_format_extensions(ctx, atoms_dict);
    CMVideoFormatDescriptionRef final_desc = NULL;
    err = VTEncoderSessionCreateVideoFormatDescription(
        ctx->session, kCMVideoCodecType_H264, ctx->width, ctx->height, ext_dict, &final_desc
    );
    if (ext_dict) {
        CFRelease(ext_dict);
    }
    CFRelease(temp_desc);
    if (err != noErr || !final_desc) {
        return err ? err : kVTVideoEncoderMalfunctionErr;
    }
    if (ctx->format_desc && CMFormatDescriptionEqual(ctx->format_desc, final_desc)) {
        CFRelease(final_desc);
        return noErr;
    }
    if (ctx->format_desc) {
        CFRelease(ctx->format_desc);
    }
    ctx->format_desc = final_desc;
    return noErr;
}

static OSStatus create_hevc_format_desc(StrixEncoderCtx *ctx, const uint8_t *annexb_data, size_t annexb_len) {
    const uint8_t *vps_ptr = NULL;
    size_t vps_len = 0;
    const uint8_t *sps_ptr = NULL;
    size_t sps_len = 0;
    const uint8_t *pps_ptr = NULL;
    size_t pps_len = 0;

    const uint8_t *buf_end = annexb_data + annexb_len;
    size_t start_len = 0;
    const uint8_t *cur_pos = find_annexb_start_code(annexb_data, buf_end, &start_len);
    while (cur_pos) {
        const uint8_t *nal_start = cur_pos + start_len;
        size_t next_start_len = 0;
        const uint8_t *next_pos = find_annexb_start_code(nal_start, buf_end, &next_start_len);
        const uint8_t *nal_end = next_pos ? next_pos : buf_end;
        while (nal_end > nal_start && nal_end[-1] == 0) {
            nal_end--;
        }
        size_t nal_len = (size_t)(nal_end - nal_start);
        if (nal_len >= 2) {
            uint8_t nal_type = (nal_start[0] >> 1) & 0x3Fu;
            if (nal_type == 32 && !vps_ptr) {
                vps_ptr = nal_start;
                vps_len = nal_len;
            } else if (nal_type == 33 && !sps_ptr) {
                sps_ptr = nal_start;
                sps_len = nal_len;
            } else if (nal_type == 34 && !pps_ptr) {
                pps_ptr = nal_start;
                pps_len = nal_len;
            }
        }
        cur_pos = next_pos;
        start_len = next_start_len;
    }

    if (!vps_ptr || !sps_ptr || !pps_ptr) {
        return kVTVideoEncoderMalfunctionErr;
    }

    const uint8_t *param_ptrs[3] = { vps_ptr, sps_ptr, pps_ptr };
    size_t param_sizes[3] = { vps_len, sps_len, pps_len };
    CFDictionaryRef ext_dict = build_format_extensions(ctx, NULL);
    CMFormatDescriptionRef final_desc = NULL;
    OSStatus err = VTEncoderSessionCreateVideoFormatDescriptionFromHEVCParameterSets(
        ctx->session, 3, param_ptrs, param_sizes, 4, ext_dict, &final_desc
    );
    if (ext_dict) {
        CFRelease(ext_dict);
    }
    if (err != noErr || !final_desc) {
        return err ? err : kVTVideoEncoderMalfunctionErr;
    }
    if (ctx->format_desc && CMFormatDescriptionEqual(ctx->format_desc, final_desc)) {
        CFRelease(final_desc);
        return noErr;
    }
    if (ctx->format_desc) {
        CFRelease(ctx->format_desc);
    }
    ctx->format_desc = (CMVideoFormatDescriptionRef)final_desc;
    return noErr;
}

static OSStatus create_av1_format_desc(StrixEncoderCtx *ctx, const uint8_t *obu_stream, size_t obu_stream_len) {
    const uint8_t *seq_obu_ptr = NULL;
    size_t seq_obu_len = 0;
    if (!extract_av1_seq_header_obu(obu_stream, obu_stream_len, &seq_obu_ptr, &seq_obu_len)) {
        return kVTVideoEncoderMalfunctionErr;
    }

    uint8_t hdr_byte = seq_obu_ptr[0];
    Boolean has_ext = ((hdr_byte & 0x04u) != 0);
    Boolean has_size = ((hdr_byte & 0x02u) != 0);
    size_t payload_off = 1 + (has_ext ? 1 : 0);
    if (has_size) {
        while (payload_off < seq_obu_len) {
            uint8_t leb_byte = seq_obu_ptr[payload_off++];
            if ((leb_byte & 0x80u) == 0) {
                break;
            }
        }
    }
    const uint8_t *payload_ptr = seq_obu_ptr + payload_off;
    size_t payload_len = (seq_obu_len > payload_off) ? (seq_obu_len - payload_off) : 0;

    uint32_t seq_profile = 0;
    uint32_t seq_level_idx = 0;
    uint32_t seq_tier = 0;
    if (payload_len >= 4) {
        size_t bit_pos = 0;
        seq_profile = read_bits_be(payload_ptr, payload_len, &bit_pos, 3);
        (void)read_bits_be(payload_ptr, payload_len, &bit_pos, 1);
        uint32_t reduced_hdr = read_bits_be(payload_ptr, payload_len, &bit_pos, 1);
        if (reduced_hdr) {
            seq_level_idx = read_bits_be(payload_ptr, payload_len, &bit_pos, 5);
        } else {
            uint32_t timing_present = read_bits_be(payload_ptr, payload_len, &bit_pos, 1);
            if (timing_present) {
                bit_pos += 64;
                uint32_t equal_pic = read_bits_be(payload_ptr, payload_len, &bit_pos, 1);
                if (equal_pic) {
                    uint32_t leading_zeros = 0;
                    while (leading_zeros < 32 && read_bits_be(payload_ptr, payload_len, &bit_pos, 1) == 0) {
                        leading_zeros++;
                    }
                    bit_pos += leading_zeros;
                }
                uint32_t dec_model = read_bits_be(payload_ptr, payload_len, &bit_pos, 1);
                if (dec_model) {
                    bit_pos += 5 + 32 + 5 + 5;
                }
            }
            (void)read_bits_be(payload_ptr, payload_len, &bit_pos, 1);
            (void)read_bits_be(payload_ptr, payload_len, &bit_pos, 5);
            (void)read_bits_be(payload_ptr, payload_len, &bit_pos, 12);
            seq_level_idx = read_bits_be(payload_ptr, payload_len, &bit_pos, 5);
            if (seq_level_idx > 7) {
                seq_tier = read_bits_be(payload_ptr, payload_len, &bit_pos, 1);
            }
        }
    }

    size_t av1c_len = 4 + seq_obu_len;
    uint8_t *av1c_bytes = (uint8_t *)malloc(av1c_len);
    if (!av1c_bytes) {
        return kVTAllocationFailedErr;
    }
    uint8_t high_bitdepth = ctx->opened_10bit ? 1u : 0u;
    av1c_bytes[0] = 0x81u;
    av1c_bytes[1] = (uint8_t)(((seq_profile & 0x07u) << 5) | (seq_level_idx & 0x1Fu));
    av1c_bytes[2] = (uint8_t)(((seq_tier & 0x01u) << 7) | (high_bitdepth << 6) | 0x0Cu);
    av1c_bytes[3] = 0x00u;
    memcpy(av1c_bytes + 4, seq_obu_ptr, seq_obu_len);

    CFDataRef av1c_data = CFDataCreate(kCFAllocatorDefault, av1c_bytes, (CFIndex)av1c_len);
    free(av1c_bytes);
    if (!av1c_data) {
        return kVTAllocationFailedErr;
    }
    const void *atom_keys[1] = { CFSTR("av1C") };
    const void *atom_vals[1] = { av1c_data };
    CFDictionaryRef atoms_dict = CFDictionaryCreate(
        kCFAllocatorDefault, atom_keys, atom_vals, 1,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks
    );
    CFRelease(av1c_data);
    if (!atoms_dict) {
        return kVTAllocationFailedErr;
    }

    CFDictionaryRef ext_dict = build_format_extensions(ctx, atoms_dict);
    CFRelease(atoms_dict);
    CMVideoFormatDescriptionRef final_desc = NULL;
    OSStatus err = VTEncoderSessionCreateVideoFormatDescription(
        ctx->session, kStrixCodecType_AV1, ctx->width, ctx->height, ext_dict, &final_desc
    );
    if (ext_dict) {
        CFRelease(ext_dict);
    }
    if (err != noErr || !final_desc) {
        return err ? err : kVTVideoEncoderMalfunctionErr;
    }
    if (ctx->format_desc && CMFormatDescriptionEqual(ctx->format_desc, final_desc)) {
        CFRelease(final_desc);
        return noErr;
    }
    if (ctx->format_desc) {
        CFRelease(ctx->format_desc);
    }
    ctx->format_desc = final_desc;
    return noErr;
}

static void close_ffmpeg_encoder(StrixEncoderCtx *ctx) {
    if (ctx->avctx) {
        void *avctx_ptr = ctx->avctx;
        avcodec_free_context(&avctx_ptr);
        ctx->avctx = NULL;
    }
    if (ctx->hw_frames_ref) {
        av_buffer_unref(&ctx->hw_frames_ref);
        ctx->hw_frames_ref = NULL;
    }
    if (ctx->sw_frame) {
        void *sw_ptr = ctx->sw_frame;
        av_frame_free(&sw_ptr);
        ctx->sw_frame = NULL;
    }
    if (ctx->hw_frame) {
        void *hw_ptr = ctx->hw_frame;
        av_frame_free(&hw_ptr);
        ctx->hw_frame = NULL;
    }
    if (ctx->pkt) {
        void *pkt_ptr = ctx->pkt;
        av_packet_free(&pkt_ptr);
        ctx->pkt = NULL;
    }
    ctx->encoder_opened = false;
    ctx->drained_eof = false;
}

static void choose_fps_rational(double fps_val, int32_t *fps_num_out, int32_t *fps_den_out) {
    if (fps_val <= 0.1 || fps_val > 1000.0) {
        *fps_num_out = 30;
        *fps_den_out = 1;
        return;
    }
    if (fabs(fps_val - 23.976) < 0.02) {
        *fps_num_out = 24000;
        *fps_den_out = 1001;
        return;
    }
    if (fabs(fps_val - 29.97) < 0.02) {
        *fps_num_out = 30000;
        *fps_den_out = 1001;
        return;
    }
    if (fabs(fps_val - 59.94) < 0.02) {
        *fps_num_out = 60000;
        *fps_den_out = 1001;
        return;
    }
    int32_t rounded = (int32_t)llround(fps_val);
    if (rounded < 1) {
        rounded = 30;
    }
    *fps_num_out = rounded;
    *fps_den_out = 1;
}

typedef struct {
    int32_t rc_mode;
    int64_t target_bps;
    int64_t max_bps;
    int32_t buf_bits;
    int64_t qp_val;
    int32_t fps_num;
    int32_t fps_den;
    int32_t gop_frames;
} StrixRCConfig;

enum {
    STRIX_RC_DEFAULT_VBR = 0,
    STRIX_RC_CBR = 1,
    STRIX_RC_VBR = 2,
    STRIX_RC_CQP = 3
};

#define STRIX_MAX_GOP_FRAMES 1024

static uint64_t strix_monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void compute_rc_config(const StrixEncoderCtx *ctx, StrixRCConfig *out) {
    memset(out, 0, sizeof(*out));
    choose_fps_rational(ctx->expected_frame_rate, &out->fps_num, &out->fps_den);

    int32_t gop_frames = 60;
    if (!ctx->allow_temporal_compression) {
        gop_frames = 1;
    } else if (ctx->max_keyframe_interval > 0) {
        gop_frames = ctx->max_keyframe_interval;
    } else if (ctx->max_keyframe_duration > 0.0) {
        double fps_actual = (double)out->fps_num / (double)out->fps_den;
        double dur_frames = ctx->max_keyframe_duration * fps_actual;
        if (dur_frames >= (double)STRIX_MAX_GOP_FRAMES) {
            gop_frames = STRIX_MAX_GOP_FRAMES;
        } else if (dur_frames < 1.0) {
            gop_frames = 1;
        } else {
            gop_frames = (int32_t)llround(dur_frames);
        }
    }
    if (gop_frames < 1) {
        gop_frames = 1;
    }
    if (gop_frames > STRIX_MAX_GOP_FRAMES) {
        gop_frames = STRIX_MAX_GOP_FRAMES;
    }
    out->gop_frames = gop_frames;

    if (ctx->constant_bitrate > 0) {
        int64_t target_cbr = ctx->constant_bitrate;
        if (target_cbr < 100000) {
            target_cbr = 100000;
        }
        int64_t buf_sz = target_cbr;
        if (buf_sz > 2000000000LL) {
            buf_sz = 2000000000LL;
        }
        out->rc_mode = STRIX_RC_CBR;
        out->target_bps = target_cbr;
        out->max_bps = target_cbr;
        out->buf_bits = (int32_t)buf_sz;
    } else if (ctx->average_bitrate > 0 || ctx->data_rate_limit_bps > 0) {
        int64_t target_vbr = ctx->average_bitrate > 0 ? ctx->average_bitrate : ctx->data_rate_limit_bps;
        if (target_vbr < 100000) {
            target_vbr = 100000;
        }
        out->rc_mode = STRIX_RC_VBR;
        out->target_bps = target_vbr;
        if (ctx->data_rate_limit_bps > 0) {
            int64_t max_bps = ctx->data_rate_limit_bps > target_vbr ? ctx->data_rate_limit_bps : target_vbr;
            int64_t buf_bits = ctx->data_rate_limit_buf_bits > 0 ? ctx->data_rate_limit_buf_bits : max_bps;
            if (buf_bits > 2000000000LL) {
                buf_bits = 2000000000LL;
            }
            out->max_bps = max_bps;
            out->buf_bits = (int32_t)buf_bits;
        }
    } else if (ctx->has_quality) {
        double clamped_q = ctx->quality_value;
        if (clamped_q < 0.0) {
            clamped_q = 0.0;
        }
        if (clamped_q > 1.0) {
            clamped_q = 1.0;
        }
        int64_t qp_val = 24;
        if (ctx->codec_type == kStrixCodecType_AV1) {
            qp_val = llround(220.0 - clamped_q * 160.0);
            if (qp_val < 20) {
                qp_val = 20;
            }
            if (qp_val > 220) {
                qp_val = 220;
            }
        } else {
            qp_val = llround(51.0 - clamped_q * 39.0);
            if (qp_val < 12) {
                qp_val = 12;
            }
            if (qp_val > 51) {
                qp_val = 51;
            }
        }
        out->rc_mode = STRIX_RC_CQP;
        out->qp_val = qp_val;
    } else {
        int64_t pixel_count = (int64_t)ctx->width * (int64_t)ctx->height;
        int64_t default_bps = (pixel_count >= 3840LL * 2160LL) ? 20000000LL : ((pixel_count >= 1920LL * 1080LL) ? 8000000LL : 4000000LL);
        out->rc_mode = STRIX_RC_DEFAULT_VBR;
        out->target_bps = default_bps;
    }
}

static Boolean rc_bps_changed_sig(int64_t old_v, int64_t new_v, Boolean *is_big_jump) {
    if (old_v == new_v) {
        return false;
    }
    if (old_v <= 0 || new_v <= 0) {
        if (is_big_jump) {
            *is_big_jump = true;
        }
        return true;
    }
    int64_t diff = (new_v > old_v) ? (new_v - old_v) : (old_v - new_v);
    if (new_v >= old_v * 2 || old_v >= new_v * 2) {
        if (is_big_jump) {
            *is_big_jump = true;
        }
        return true;
    }
    return (diff * 100 >= old_v * 35);
}

static Boolean needs_dynamic_reopen(const StrixEncoderCtx *ctx, uint64_t now_ms) {
    if (!ctx->encoder_opened || ctx->drained_eof) {
        return false;
    }
    StrixRCConfig want;
    compute_rc_config(ctx, &want);
    if (want.rc_mode != ctx->opened_rc_mode) {
        return true;
    }
    if (want.rc_mode == STRIX_RC_CQP) {
        if (want.qp_val != ctx->opened_qp_val) {
            return (now_ms - ctx->last_reopen_ms >= 2000);
        }
        return false;
    }
    Boolean big_jump = false;
    Boolean bps_changed = rc_bps_changed_sig(ctx->opened_target_bps, want.target_bps, &big_jump);
    Boolean max_changed = rc_bps_changed_sig(ctx->opened_max_bps, want.max_bps, &big_jump);
    Boolean fps_changed = ((int64_t)want.fps_num * ctx->opened_fps_den != (int64_t)ctx->opened_fps_num * want.fps_den);
    if (!bps_changed && !max_changed && !fps_changed) {
        return false;
    }
    if (big_jump) {
        return true;
    }
    return (now_ms - ctx->last_reopen_ms >= 2000);
}

static OSStatus open_ffmpeg_encoder(StrixEncoderCtx *ctx, Boolean use_10bit, Boolean full_range) {
    if (!ctx->vk_dev) {
        return kVTCouldNotFindVideoEncoderErr;
    }
    if (ctx->codec_type == kCMVideoCodecType_H264) {
        use_10bit = false;
    }

    close_ffmpeg_encoder(ctx);

    const char *enc_name = codec_ffmpeg_encoder_name(ctx->codec_type);
    const AVCodec *codec = avcodec_find_encoder_by_name(enc_name);
    if (!codec) {
        return kVTCouldNotFindVideoEncoderErr;
    }

    int sw_pix_fmt = use_10bit ? g_enc_fmt_p010le : g_enc_fmt_nv12;
    if (g_enc_fmt_vulkan < 0 || sw_pix_fmt < 0) {
        return kVTCouldNotFindVideoEncoderErr;
    }

    AVBufferRef *hw_frames = av_hwframe_ctx_alloc(ctx->vk_dev);
    if (!hw_frames) {
        return kVTAllocationFailedErr;
    }
    uint8_t *hwf_data = *(uint8_t **)((uint8_t *)hw_frames + 8);
    *(int32_t *)(hwf_data + 0x38) = 0;
    *(int32_t *)(hwf_data + 0x3c) = g_enc_fmt_vulkan;
    *(int32_t *)(hwf_data + 0x40) = sw_pix_fmt;
    *(int32_t *)(hwf_data + 0x44) = ctx->width;
    *(int32_t *)(hwf_data + 0x48) = ctx->height;
    if (av_hwframe_ctx_init(hw_frames) < 0) {
        av_buffer_unref(&hw_frames);
        return kVTVideoEncoderNotAvailableNowErr;
    }

    uint8_t *avctx = (uint8_t *)avcodec_alloc_context3(codec);
    if (!avctx) {
        av_buffer_unref(&hw_frames);
        return kVTAllocationFailedErr;
    }

    StrixRCConfig rc_cfg;
    compute_rc_config(ctx, &rc_cfg);
    int32_t fps_num = rc_cfg.fps_num;
    int32_t fps_den = rc_cfg.fps_den;

    *(int32_t *)(avctx + 0x40) = STRIX_AV_CODEC_FLAG_GLOBAL_HEADER;
    *(int32_t *)(avctx + 0x54) = fps_den;
    *(int32_t *)(avctx + 0x58) = fps_num;
    *(int32_t *)(avctx + 0x64) = fps_num;
    *(int32_t *)(avctx + 0x68) = fps_den;
    *(int32_t *)(avctx + 0x70) = ctx->width;
    *(int32_t *)(avctx + 0x74) = ctx->height;
    *(int32_t *)(avctx + 0x88) = g_enc_fmt_vulkan;
    *(int32_t *)(avctx + 0x8c) = sw_pix_fmt;
    *(int32_t *)(avctx + 0x90) = map_color_primaries_to_av(ctx->color_primaries);
    *(int32_t *)(avctx + 0x94) = map_transfer_function_to_av(ctx->transfer_function);
    *(int32_t *)(avctx + 0x98) = map_ycbcr_matrix_to_av(ctx->ycbcr_matrix);
    *(int32_t *)(avctx + 0x9c) = full_range ? 2 : 1;
    *(int32_t *)(avctx + 0xc8) = 0;

    if (ctx->pixel_aspect_ratio) {
        CFTypeRef horiz_ref = CFDictionaryGetValue(ctx->pixel_aspect_ratio, kCVImageBufferPixelAspectRatioHorizontalSpacingKey);
        CFTypeRef vert_ref = CFDictionaryGetValue(ctx->pixel_aspect_ratio, kCVImageBufferPixelAspectRatioVerticalSpacingKey);
        int64_t sar_num = 0;
        int64_t sar_den = 0;
        if (cf_get_int64(horiz_ref, &sar_num) && cf_get_int64(vert_ref, &sar_den) && sar_num > 0 && sar_den > 0) {
            *(int32_t *)(avctx + 0x80) = (int32_t)sar_num;
            *(int32_t *)(avctx + 0x84) = (int32_t)sar_den;
        }
    }

    *(int32_t *)(avctx + 0x14c) = rc_cfg.gop_frames;

    if (rc_cfg.rc_mode == STRIX_RC_CBR) {
        *(int64_t *)(avctx + 0x38) = rc_cfg.target_bps;
        *(int64_t *)(avctx + 0x1d0) = rc_cfg.max_bps;
        *(int32_t *)(avctx + 0x1c0) = rc_cfg.buf_bits;
        av_opt_set(avctx, "rc_mode", "cbr", STRIX_AV_OPT_SEARCH_CHILDREN);
    } else if (rc_cfg.rc_mode == STRIX_RC_VBR) {
        *(int64_t *)(avctx + 0x38) = rc_cfg.target_bps;
        if (rc_cfg.max_bps > 0) {
            *(int64_t *)(avctx + 0x1d0) = rc_cfg.max_bps;
            *(int32_t *)(avctx + 0x1c0) = rc_cfg.buf_bits;
        }
        av_opt_set(avctx, "rc_mode", "vbr", STRIX_AV_OPT_SEARCH_CHILDREN);
    } else if (rc_cfg.rc_mode == STRIX_RC_CQP) {
        av_opt_set(avctx, "rc_mode", "cqp", STRIX_AV_OPT_SEARCH_CHILDREN);
        av_opt_set_int(avctx, "qp", rc_cfg.qp_val, STRIX_AV_OPT_SEARCH_CHILDREN);
    } else {
        *(int64_t *)(avctx + 0x38) = rc_cfg.target_bps;
        av_opt_set(avctx, "rc_mode", "vbr", STRIX_AV_OPT_SEARCH_CHILDREN);
    }

    if (ctx->real_time || ctx->prioritize_speed) {
        av_opt_set(avctx, "tune", "ll", STRIX_AV_OPT_SEARCH_CHILDREN);
        av_opt_set_int(avctx, "async_depth", 1, STRIX_AV_OPT_SEARCH_CHILDREN);
    } else {
        av_opt_set_int(avctx, "async_depth", 2, STRIX_AV_OPT_SEARCH_CHILDREN);
    }

    if (ctx->codec_type == kCMVideoCodecType_H264) {
        Boolean is_baseline = false;
        if (ctx->profile_level) {
            if (cf_string_contains(ctx->profile_level, CFSTR("Baseline"))) {
                av_opt_set(avctx, "profile", "constrained_baseline", STRIX_AV_OPT_SEARCH_CHILDREN);
                is_baseline = true;
            } else if (cf_string_contains(ctx->profile_level, CFSTR("Main"))) {
                av_opt_set(avctx, "profile", "main", STRIX_AV_OPT_SEARCH_CHILDREN);
            } else if (cf_string_contains(ctx->profile_level, CFSTR("High")) ||
                       cf_string_contains(ctx->profile_level, CFSTR("Extended"))) {
                av_opt_set(avctx, "profile", "high", STRIX_AV_OPT_SEARCH_CHILDREN);
            }
        } else {
            av_opt_set(avctx, "profile", "high", STRIX_AV_OPT_SEARCH_CHILDREN);
        }
        if (is_baseline) {
            av_opt_set(avctx, "coder", "vlc", STRIX_AV_OPT_SEARCH_CHILDREN);
        } else if (ctx->h264_entropy_mode && CFEqual(ctx->h264_entropy_mode, kVTH264EntropyMode_CAVLC)) {
            av_opt_set(avctx, "coder", "vlc", STRIX_AV_OPT_SEARCH_CHILDREN);
        } else {
            av_opt_set(avctx, "coder", "cabac", STRIX_AV_OPT_SEARCH_CHILDREN);
        }
    } else if (ctx->codec_type == kCMVideoCodecType_HEVC) {
        if (use_10bit) {
            av_opt_set(avctx, "profile", "main10", STRIX_AV_OPT_SEARCH_CHILDREN);
        } else {
            av_opt_set(avctx, "profile", "main", STRIX_AV_OPT_SEARCH_CHILDREN);
        }
    } else if (ctx->codec_type == kStrixCodecType_AV1) {
        av_opt_set(avctx, "profile", "main", STRIX_AV_OPT_SEARCH_CHILDREN);
    }

    *(AVBufferRef **)(avctx + 0x228) = av_buffer_ref(hw_frames);
    *(AVBufferRef **)(avctx + 0x230) = av_buffer_ref(ctx->vk_dev);

    int open_rc = avcodec_open2(avctx, codec, NULL);
    if (open_rc < 0) {
        void *avctx_free_ptr = avctx;
        avcodec_free_context(&avctx_free_ptr);
        av_buffer_unref(&hw_frames);
        return kVTVideoEncoderNotAvailableNowErr;
    }

    uint8_t *sw_frame = (uint8_t *)av_frame_alloc();
    uint8_t *hw_frame = (uint8_t *)av_frame_alloc();
    uint8_t *pkt = (uint8_t *)av_packet_alloc();
    if (!sw_frame || !hw_frame || !pkt) {
        if (sw_frame) {
            void *ptr_sw = sw_frame;
            av_frame_free(&ptr_sw);
        }
        if (hw_frame) {
            void *ptr_hw = hw_frame;
            av_frame_free(&ptr_hw);
        }
        if (pkt) {
            void *ptr_pkt = pkt;
            av_packet_free(&ptr_pkt);
        }
        void *avctx_free_ptr = avctx;
        avcodec_free_context(&avctx_free_ptr);
        av_buffer_unref(&hw_frames);
        return kVTAllocationFailedErr;
    }

    *(int32_t *)(sw_frame + 0x68) = ctx->width;
    *(int32_t *)(sw_frame + 0x6c) = ctx->height;
    *(int32_t *)(sw_frame + 0x74) = sw_pix_fmt;
    if (av_frame_get_buffer(sw_frame, 64) < 0) {
        void *ptr_sw = sw_frame;
        void *ptr_hw = hw_frame;
        void *ptr_pkt = pkt;
        void *avctx_free_ptr = avctx;
        av_frame_free(&ptr_sw);
        av_frame_free(&ptr_hw);
        av_packet_free(&ptr_pkt);
        avcodec_free_context(&avctx_free_ptr);
        av_buffer_unref(&hw_frames);
        return kVTAllocationFailedErr;
    }

    ctx->avctx = avctx;
    ctx->hw_frames_ref = hw_frames;
    ctx->sw_frame = sw_frame;
    ctx->hw_frame = hw_frame;
    ctx->pkt = pkt;
    ctx->opened_10bit = use_10bit;
    ctx->opened_full_range = full_range;
    ctx->opened_rc_mode = rc_cfg.rc_mode;
    ctx->opened_target_bps = rc_cfg.target_bps;
    ctx->opened_max_bps = rc_cfg.max_bps;
    ctx->opened_buf_bits = rc_cfg.buf_bits;
    ctx->opened_qp_val = rc_cfg.qp_val;
    ctx->opened_fps_num = rc_cfg.fps_num;
    ctx->opened_fps_den = rc_cfg.fps_den;
    ctx->opened_gop_frames = rc_cfg.gop_frames;
    ctx->last_reopen_ms = strix_monotonic_ms();
    ctx->encoder_opened = true;
    ctx->drained_eof = false;

    uint8_t *extradata_ptr = *(uint8_t **)(avctx + 0x48);
    int32_t extradata_size = *(int32_t *)(avctx + 0x50);
    if (extradata_ptr && extradata_size > 0) {
        if (ctx->codec_type == kCMVideoCodecType_H264) {
            (void)create_h264_format_desc(ctx, extradata_ptr, (size_t)extradata_size);
        } else if (ctx->codec_type == kCMVideoCodecType_HEVC) {
            (void)create_hevc_format_desc(ctx, extradata_ptr, (size_t)extradata_size);
        } else if (ctx->codec_type == kStrixCodecType_AV1) {
            (void)create_av1_format_desc(ctx, extradata_ptr, (size_t)extradata_size);
        }
    }

    return noErr;
}

static inline uint8_t clamp_u8(int32_t raw_val) {
    if (raw_val < 0) {
        return 0;
    }
    if (raw_val > 255) {
        return 255;
    }
    return (uint8_t)raw_val;
}

static OSStatus copy_cvpb_to_sw_frame(StrixEncoderCtx *ctx, CVPixelBufferRef pixel_buf) {
    OSType src_fmt = CVPixelBufferGetPixelFormatType(pixel_buf);
    size_t src_width = CVPixelBufferGetWidth(pixel_buf);
    size_t src_height = CVPixelBufferGetHeight(pixel_buf);
    int32_t dst_width = ctx->width;
    int32_t dst_height = ctx->height;
    int32_t copy_width = (int32_t)(src_width < (size_t)dst_width ? src_width : (size_t)dst_width);
    int32_t copy_height = (int32_t)(src_height < (size_t)dst_height ? src_height : (size_t)dst_height);
    int32_t chroma_height = (dst_height + 1) / 2;
    int32_t copy_chroma_w = (copy_width + 1) / 2;
    int32_t copy_chroma_h = (copy_height + 1) / 2;

    uint8_t *dst_y = *(uint8_t **)(ctx->sw_frame + 0x00);
    uint8_t *dst_uv = *(uint8_t **)(ctx->sw_frame + 0x08);
    int32_t dst_stride_y = *(int32_t *)(ctx->sw_frame + 0x40);
    int32_t dst_stride_uv = *(int32_t *)(ctx->sw_frame + 0x44);

    if (copy_width < dst_width || copy_height < dst_height) {
        for (int32_t row = 0; row < dst_height; row++) {
            memset(dst_y + (size_t)row * (size_t)dst_stride_y, 0, (size_t)dst_stride_y);
        }
        for (int32_t row = 0; row < chroma_height; row++) {
            memset(dst_uv + (size_t)row * (size_t)dst_stride_uv, 128, (size_t)dst_stride_uv);
        }
    }

    CVReturn lock_ret = CVPixelBufferLockBaseAddress(pixel_buf, kCVPixelBufferLock_ReadOnly);
    if (lock_ret != kCVReturnSuccess) {
        return kVTParameterErr;
    }

    Boolean dst_10bit = ctx->opened_10bit;
    OSStatus status_out = noErr;

    if (src_fmt == kStrixPixelFormat_420v || src_fmt == kStrixPixelFormat_420f) {
        const uint8_t *src_y = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pixel_buf, 0);
        const uint8_t *src_uv = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pixel_buf, 1);
        size_t src_stride_y = CVPixelBufferGetBytesPerRowOfPlane(pixel_buf, 0);
        size_t src_stride_uv = CVPixelBufferGetBytesPerRowOfPlane(pixel_buf, 1);
        if (!src_y || !src_uv) {
            status_out = kVTParameterErr;
        } else if (!dst_10bit) {
            for (int32_t row = 0; row < copy_height; row++) {
                memcpy(dst_y + (size_t)row * (size_t)dst_stride_y, src_y + (size_t)row * src_stride_y, (size_t)copy_width);
            }
            for (int32_t row = 0; row < copy_chroma_h; row++) {
                memcpy(dst_uv + (size_t)row * (size_t)dst_stride_uv, src_uv + (size_t)row * src_stride_uv, (size_t)copy_chroma_w * 2);
            }
        } else {
            for (int32_t row = 0; row < copy_height; row++) {
                const uint8_t *src_row = src_y + (size_t)row * src_stride_y;
                uint16_t *dst_row = (uint16_t *)(dst_y + (size_t)row * (size_t)dst_stride_y);
                for (int32_t col = 0; col < copy_width; col++) {
                    dst_row[col] = (uint16_t)((uint16_t)src_row[col] << 8);
                }
            }
            for (int32_t row = 0; row < copy_chroma_h; row++) {
                const uint8_t *src_row = src_uv + (size_t)row * src_stride_uv;
                uint16_t *dst_row = (uint16_t *)(dst_uv + (size_t)row * (size_t)dst_stride_uv);
                for (int32_t col = 0; col < copy_chroma_w * 2; col++) {
                    dst_row[col] = (uint16_t)((uint16_t)src_row[col] << 8);
                }
            }
        }
    } else if (src_fmt == kStrixPixelFormat_x420 || src_fmt == kStrixPixelFormat_xf20) {
        const uint8_t *src_y = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pixel_buf, 0);
        const uint8_t *src_uv = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pixel_buf, 1);
        size_t src_stride_y = CVPixelBufferGetBytesPerRowOfPlane(pixel_buf, 0);
        size_t src_stride_uv = CVPixelBufferGetBytesPerRowOfPlane(pixel_buf, 1);
        if (!src_y || !src_uv) {
            status_out = kVTParameterErr;
        } else if (dst_10bit) {
            for (int32_t row = 0; row < copy_height; row++) {
                memcpy(dst_y + (size_t)row * (size_t)dst_stride_y, src_y + (size_t)row * src_stride_y, (size_t)copy_width * 2);
            }
            for (int32_t row = 0; row < copy_chroma_h; row++) {
                memcpy(dst_uv + (size_t)row * (size_t)dst_stride_uv, src_uv + (size_t)row * src_stride_uv, (size_t)copy_chroma_w * 4);
            }
        } else {
            for (int32_t row = 0; row < copy_height; row++) {
                const uint16_t *src_row = (const uint16_t *)(src_y + (size_t)row * src_stride_y);
                uint8_t *dst_row = dst_y + (size_t)row * (size_t)dst_stride_y;
                for (int32_t col = 0; col < copy_width; col++) {
                    dst_row[col] = (uint8_t)(src_row[col] >> 8);
                }
            }
            for (int32_t row = 0; row < copy_chroma_h; row++) {
                const uint16_t *src_row = (const uint16_t *)(src_uv + (size_t)row * src_stride_uv);
                uint8_t *dst_row = dst_uv + (size_t)row * (size_t)dst_stride_uv;
                for (int32_t col = 0; col < copy_chroma_w * 2; col++) {
                    dst_row[col] = (uint8_t)(src_row[col] >> 8);
                }
            }
        }
    } else if (src_fmt == kStrixPixelFormat_y420 || src_fmt == kStrixPixelFormat_f420) {
        const uint8_t *src_y = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pixel_buf, 0);
        const uint8_t *src_u = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pixel_buf, 1);
        const uint8_t *src_v = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pixel_buf, 2);
        size_t src_stride_y = CVPixelBufferGetBytesPerRowOfPlane(pixel_buf, 0);
        size_t src_stride_u = CVPixelBufferGetBytesPerRowOfPlane(pixel_buf, 1);
        size_t src_stride_v = CVPixelBufferGetBytesPerRowOfPlane(pixel_buf, 2);
        if (!src_y || !src_u || !src_v) {
            status_out = kVTParameterErr;
        } else if (!dst_10bit) {
            for (int32_t row = 0; row < copy_height; row++) {
                memcpy(dst_y + (size_t)row * (size_t)dst_stride_y, src_y + (size_t)row * src_stride_y, (size_t)copy_width);
            }
            for (int32_t row = 0; row < copy_chroma_h; row++) {
                const uint8_t *src_u_row = src_u + (size_t)row * src_stride_u;
                const uint8_t *src_v_row = src_v + (size_t)row * src_stride_v;
                uint8_t *dst_uv_row = dst_uv + (size_t)row * (size_t)dst_stride_uv;
                for (int32_t col = 0; col < copy_chroma_w; col++) {
                    dst_uv_row[col * 2] = src_u_row[col];
                    dst_uv_row[col * 2 + 1] = src_v_row[col];
                }
            }
        } else {
            for (int32_t row = 0; row < copy_height; row++) {
                const uint8_t *src_row = src_y + (size_t)row * src_stride_y;
                uint16_t *dst_row = (uint16_t *)(dst_y + (size_t)row * (size_t)dst_stride_y);
                for (int32_t col = 0; col < copy_width; col++) {
                    dst_row[col] = (uint16_t)((uint16_t)src_row[col] << 8);
                }
            }
            for (int32_t row = 0; row < copy_chroma_h; row++) {
                const uint8_t *src_u_row = src_u + (size_t)row * src_stride_u;
                const uint8_t *src_v_row = src_v + (size_t)row * src_stride_v;
                uint16_t *dst_uv_row = (uint16_t *)(dst_uv + (size_t)row * (size_t)dst_stride_uv);
                for (int32_t col = 0; col < copy_chroma_w; col++) {
                    dst_uv_row[col * 2] = (uint16_t)((uint16_t)src_u_row[col] << 8);
                    dst_uv_row[col * 2 + 1] = (uint16_t)((uint16_t)src_v_row[col] << 8);
                }
            }
        }
    } else if (src_fmt == kStrixPixelFormat_BGRA) {
        const uint8_t *src_bgra = (const uint8_t *)CVPixelBufferGetBaseAddress(pixel_buf);
        size_t src_stride = CVPixelBufferGetBytesPerRow(pixel_buf);
        Boolean use_bt709 = (dst_width >= 1280 || dst_height >= 720);
        if (ctx->ycbcr_matrix && CFEqual(ctx->ycbcr_matrix, kCVImageBufferYCbCrMatrix_ITU_R_601_4)) {
            use_bt709 = false;
        }
        if (!src_bgra) {
            status_out = kVTParameterErr;
        } else {
            for (int32_t row = 0; row < copy_height; row++) {
                const uint8_t *src_row = src_bgra + (size_t)row * src_stride;
                uint8_t *dst_y_row8 = dst_y + (size_t)row * (size_t)dst_stride_y;
                uint16_t *dst_y_row16 = (uint16_t *)dst_y_row8;
                for (int32_t col = 0; col < copy_width; col++) {
                    int32_t blu = src_row[col * 4 + 0];
                    int32_t grn = src_row[col * 4 + 1];
                    int32_t red = src_row[col * 4 + 2];
                    int32_t luma = use_bt709
                        ? (((47 * red + 157 * grn + 16 * blu + 128) >> 8) + 16)
                        : (((66 * red + 129 * grn + 25 * blu + 128) >> 8) + 16);
                    uint8_t luma_u8 = clamp_u8(luma);
                    if (dst_10bit) {
                        dst_y_row16[col] = (uint16_t)((uint16_t)luma_u8 << 8);
                    } else {
                        dst_y_row8[col] = luma_u8;
                    }
                }
            }
            for (int32_t crow = 0; crow < copy_chroma_h; crow++) {
                int32_t row0 = crow * 2;
                int32_t row1 = (row0 + 1 < copy_height) ? (row0 + 1) : row0;
                const uint8_t *src_row0 = src_bgra + (size_t)row0 * src_stride;
                const uint8_t *src_row1 = src_bgra + (size_t)row1 * src_stride;
                uint8_t *dst_uv_row8 = dst_uv + (size_t)crow * (size_t)dst_stride_uv;
                uint16_t *dst_uv_row16 = (uint16_t *)dst_uv_row8;
                for (int32_t ccol = 0; ccol < copy_chroma_w; ccol++) {
                    int32_t col0 = ccol * 2;
                    int32_t col1 = (col0 + 1 < copy_width) ? (col0 + 1) : col0;
                    int32_t blu = (src_row0[col0 * 4 + 0] + src_row0[col1 * 4 + 0] + src_row1[col0 * 4 + 0] + src_row1[col1 * 4 + 0] + 2) >> 2;
                    int32_t grn = (src_row0[col0 * 4 + 1] + src_row0[col1 * 4 + 1] + src_row1[col0 * 4 + 1] + src_row1[col1 * 4 + 1] + 2) >> 2;
                    int32_t red = (src_row0[col0 * 4 + 2] + src_row0[col1 * 4 + 2] + src_row1[col0 * 4 + 2] + src_row1[col1 * 4 + 2] + 2) >> 2;
                    int32_t cb_val = use_bt709
                        ? (((-26 * red - 87 * grn + 112 * blu + 128) >> 8) + 128)
                        : (((-38 * red - 74 * grn + 112 * blu + 128) >> 8) + 128);
                    int32_t cr_val = use_bt709
                        ? (((112 * red - 102 * grn - 10 * blu + 128) >> 8) + 128)
                        : (((112 * red - 94 * grn - 18 * blu + 128) >> 8) + 128);
                    uint8_t cb_u8 = clamp_u8(cb_val);
                    uint8_t cr_u8 = clamp_u8(cr_val);
                    if (dst_10bit) {
                        dst_uv_row16[ccol * 2 + 0] = (uint16_t)((uint16_t)cb_u8 << 8);
                        dst_uv_row16[ccol * 2 + 1] = (uint16_t)((uint16_t)cr_u8 << 8);
                    } else {
                        dst_uv_row8[ccol * 2 + 0] = cb_u8;
                        dst_uv_row8[ccol * 2 + 1] = cr_u8;
                    }
                }
            }
        }
    } else {
        status_out = kVTPixelTransferNotSupportedErr;
    }

    CVPixelBufferUnlockBaseAddress(pixel_buf, kCVPixelBufferLock_ReadOnly);
    return status_out;
}

static size_t convert_annexb_to_length_prefixed(
    StrixEncoderCtx *ctx,
    const uint8_t *src_data,
    size_t src_len,
    Boolean is_hevc,
    Boolean *saw_idr_out
) {
    size_t out_len = 0;
    const uint8_t *buf_end = src_data + src_len;
    size_t start_len = 0;
    const uint8_t *cur_pos = find_annexb_start_code(src_data, buf_end, &start_len);
    if (!ensure_payload_capacity(ctx, src_len + 64)) {
        return 0;
    }

    while (cur_pos) {
        const uint8_t *nal_start = cur_pos + start_len;
        size_t next_start_len = 0;
        const uint8_t *next_pos = find_annexb_start_code(nal_start, buf_end, &next_start_len);
        const uint8_t *nal_end = next_pos ? next_pos : buf_end;
        while (nal_end > nal_start && nal_end[-1] == 0) {
            nal_end--;
        }
        size_t nal_len = (size_t)(nal_end - nal_start);
        if (nal_len > 0) {
            Boolean skip_nal = false;
            if (!is_hevc) {
                uint8_t nal_type = nal_start[0] & 0x1Fu;
                if (nal_type == 7 || nal_type == 8 || nal_type == 9) {
                    skip_nal = true;
                }
                if (nal_type == 5 && saw_idr_out) {
                    *saw_idr_out = true;
                }
            } else {
                uint8_t nal_type = (nal_start[0] >> 1) & 0x3Fu;
                if (nal_type == 32 || nal_type == 33 || nal_type == 34 || nal_type == 35) {
                    skip_nal = true;
                }
                if ((nal_type == 19 || nal_type == 20 || nal_type == 21) && saw_idr_out) {
                    *saw_idr_out = true;
                }
            }
            if (!skip_nal) {
                if (!ensure_payload_capacity(ctx, out_len + 4 + nal_len)) {
                    return 0;
                }
                uint32_t be_len = (uint32_t)nal_len;
                ctx->payload_buf[out_len + 0] = (uint8_t)((be_len >> 24) & 0xFFu);
                ctx->payload_buf[out_len + 1] = (uint8_t)((be_len >> 16) & 0xFFu);
                ctx->payload_buf[out_len + 2] = (uint8_t)((be_len >> 8) & 0xFFu);
                ctx->payload_buf[out_len + 3] = (uint8_t)(be_len & 0xFFu);
                memcpy(ctx->payload_buf + out_len + 4, nal_start, nal_len);
                out_len += 4 + nal_len;
            }
        }
        cur_pos = next_pos;
        start_len = next_start_len;
    }

    return out_len;
}

static Boolean pop_pending_frame(StrixEncoderCtx *ctx, int64_t pkt_pts, StrixPendingEncFrame *entry_out) {
    int match_idx = -1;
    int oldest_idx = -1;
    int64_t oldest_seq = INT64_MAX;
    for (int idx = 0; idx < STRIX_MAX_PENDING_ENC; idx++) {
        if (!ctx->pending[idx].in_use) {
            continue;
        }
        if (pkt_pts != STRIX_AV_NOPTS_VALUE && ctx->pending[idx].seq_id == pkt_pts) {
            match_idx = idx;
            break;
        }
        if (ctx->pending[idx].seq_id < oldest_seq) {
            oldest_seq = ctx->pending[idx].seq_id;
            oldest_idx = idx;
        }
    }
    int chosen_idx = (match_idx >= 0) ? match_idx : oldest_idx;
    if (chosen_idx < 0) {
        return false;
    }
    *entry_out = ctx->pending[chosen_idx];
    ctx->pending[chosen_idx].in_use = 0;
    if (ctx->pending_count > 0) {
        ctx->pending_count--;
    }
    return true;
}

static Boolean push_pending_frame(StrixEncoderCtx *ctx, const StrixPendingEncFrame *entry_in) {
    for (int idx = 0; idx < STRIX_MAX_PENDING_ENC; idx++) {
        if (!ctx->pending[idx].in_use) {
            ctx->pending[idx] = *entry_in;
            ctx->pending[idx].in_use = 1;
            ctx->pending_count++;
            return true;
        }
    }
    return false;
}

static OSStatus drain_encoded_packets(StrixEncoderCtx *ctx, int *emitted_count_out) {
    int emitted = 0;
    while (true) {
        int recv_rc = avcodec_receive_packet(ctx->avctx, ctx->pkt);
        if (recv_rc == STRIX_AVERROR_EAGAIN || recv_rc == STRIX_AVERROR_EOF) {
            break;
        }
        if (recv_rc < 0) {
            return kVTVideoEncoderMalfunctionErr;
        }

        int64_t pkt_pts = *(int64_t *)(ctx->pkt + 0x08);
        const uint8_t *pkt_data = *(const uint8_t **)(ctx->pkt + 0x18);
        int32_t pkt_size = *(int32_t *)(ctx->pkt + 0x20);
        int32_t pkt_flags = *(int32_t *)(ctx->pkt + 0x28);

        StrixPendingEncFrame pending_entry;
        memset(&pending_entry, 0, sizeof(pending_entry));
        Boolean has_entry = pop_pending_frame(ctx, pkt_pts, &pending_entry);

        if (!ctx->format_desc && pkt_data && pkt_size > 0) {
            if (ctx->codec_type == kCMVideoCodecType_H264) {
                (void)create_h264_format_desc(ctx, pkt_data, (size_t)pkt_size);
            } else if (ctx->codec_type == kCMVideoCodecType_HEVC) {
                (void)create_hevc_format_desc(ctx, pkt_data, (size_t)pkt_size);
            } else if (ctx->codec_type == kStrixCodecType_AV1) {
                (void)create_av1_format_desc(ctx, pkt_data, (size_t)pkt_size);
            }
        }

        const uint8_t *emit_ptr = NULL;
        size_t emit_len = 0;
        Boolean saw_idr = false;
        if (pkt_data && pkt_size > 0) {
            if (ctx->codec_type == kCMVideoCodecType_H264) {
                emit_len = convert_annexb_to_length_prefixed(ctx, pkt_data, (size_t)pkt_size, false, &saw_idr);
                emit_ptr = ctx->payload_buf;
            } else if (ctx->codec_type == kCMVideoCodecType_HEVC) {
                emit_len = convert_annexb_to_length_prefixed(ctx, pkt_data, (size_t)pkt_size, true, &saw_idr);
                emit_ptr = ctx->payload_buf;
            } else {
                emit_ptr = pkt_data;
                emit_len = (size_t)pkt_size;
            }
        }

        Boolean is_keyframe = ((pkt_flags & STRIX_AV_PKT_FLAG_KEY) != 0) || saw_idr;

        CMTime dts_val = kCMTimeInvalid;
        if (has_entry && pending_entry.enqueued_pts) {
            if (VTEncoderSessionDequeueDecodeTimeStamp(ctx->session, &dts_val) != noErr) {
                dts_val = pending_entry.orig_pts;
            }
        }

        if (!has_entry) {
            av_packet_unref(ctx->pkt);
            continue;
        }

        if (!ctx->format_desc || !emit_ptr || emit_len == 0) {
            VTEncoderSessionEmitEncodedFrame(
                ctx->session, pending_entry.source_frame, kVTVideoEncoderMalfunctionErr, 0, NULL
            );
            av_packet_unref(ctx->pkt);
            return kVTVideoEncoderMalfunctionErr;
        }

        CMBlockBufferRef block_buf = NULL;
        OSStatus blk_err = VTEncoderSessionCreateCMBlockBuffer(ctx->session, emit_len, &block_buf);
        if (blk_err != noErr || !block_buf) {
            VTEncoderSessionEmitEncodedFrame(
                ctx->session, pending_entry.source_frame, kVTAllocationFailedErr, 0, NULL
            );
            av_packet_unref(ctx->pkt);
            return kVTAllocationFailedErr;
        }

        OSStatus rep_err = CMBlockBufferReplaceDataBytes(emit_ptr, block_buf, 0, emit_len);
        if (rep_err != noErr) {
            CFRelease(block_buf);
            VTEncoderSessionEmitEncodedFrame(
                ctx->session, pending_entry.source_frame, rep_err, 0, NULL
            );
            av_packet_unref(ctx->pkt);
            return rep_err;
        }

        CMSampleTimingInfo timing_info;
        timing_info.duration = pending_entry.orig_duration;
        timing_info.presentationTimeStamp = pending_entry.orig_pts;
        timing_info.decodeTimeStamp = dts_val;

        size_t sample_size = emit_len;
        CMSampleBufferRef sample_buf = NULL;
        OSStatus sb_err = CMSampleBufferCreateReady(
            kCFAllocatorDefault,
            block_buf,
            ctx->format_desc,
            1,
            1,
            &timing_info,
            1,
            &sample_size,
            &sample_buf
        );
        CFRelease(block_buf);
        if (sb_err != noErr || !sample_buf) {
            VTEncoderSessionEmitEncodedFrame(
                ctx->session, pending_entry.source_frame, sb_err ? sb_err : kVTAllocationFailedErr, 0, NULL
            );
            av_packet_unref(ctx->pkt);
            return sb_err ? sb_err : kVTAllocationFailedErr;
        }

        CFArrayRef attach_arr = CMSampleBufferGetSampleAttachmentsArray(sample_buf, true);
        if (attach_arr && CFArrayGetCount(attach_arr) > 0) {
            CFMutableDictionaryRef attach_dict = (CFMutableDictionaryRef)CFArrayGetValueAtIndex(attach_arr, 0);
            if (attach_dict) {
                if (is_keyframe) {
                    CFDictionaryRemoveValue(attach_dict, kCMSampleAttachmentKey_NotSync);
                } else {
                    CFDictionarySetValue(attach_dict, kCMSampleAttachmentKey_NotSync, kCFBooleanTrue);
                }
                CFDictionarySetValue(attach_dict, kCMSampleAttachmentKey_DependsOnOthers, is_keyframe ? kCFBooleanFalse : kCFBooleanTrue);
            }
        }

        OSStatus emit_err = VTEncoderSessionEmitEncodedFrame(
            ctx->session, pending_entry.source_frame, noErr, 0, sample_buf
        );
        CFRelease(sample_buf);
        av_packet_unref(ctx->pkt);
        emitted++;
        if (emit_err != noErr) {
            return emit_err;
        }
    }
    if (emitted_count_out) {
        *emitted_count_out = emitted;
    }
    return noErr;
}

static StrixEncoderCtx *get_encoder_ctx_from_base(CMBaseObjectRef base_obj) {
    if (!base_obj) {
        return NULL;
    }
    StrixEncoderCtx **storage_ptr = (StrixEncoderCtx **)CMBaseObjectGetDerivedStorage(base_obj);
    return storage_ptr ? *storage_ptr : NULL;
}

static StrixEncoderCtx *get_encoder_ctx(VTVideoEncoderRef encoder) {
    if (!encoder) {
        return NULL;
    }
    return get_encoder_ctx_from_base(VTVideoEncoderGetCMBaseObject(encoder));
}

static Boolean enc_equal(CMBaseObjectRef obj_a, CMBaseObjectRef obj_b) {
    return (obj_a == obj_b);
}

static CFStringRef enc_copy_debug_description(CMBaseObjectRef base_obj) {
    StrixEncoderCtx *ctx = get_encoder_ctx_from_base(base_obj);
    if (!ctx) {
        return CFSTR("StrixVCNEncoder(null)");
    }
    return CFStringCreateWithFormat(
        kCFAllocatorDefault,
        NULL,
        CFSTR("StrixVCNEncoder(%@, %dx%d)"),
        codec_encoder_id_string(ctx->codec_type),
        ctx->width,
        ctx->height
    );
}

static void release_cf_slot(CFTypeRef *slot_ptr) {
    if (*slot_ptr) {
        CFRelease(*slot_ptr);
        *slot_ptr = NULL;
    }
}

static void assign_cf_slot(CFTypeRef *slot_ptr, CFTypeRef new_val) {
    if (*slot_ptr == new_val) {
        return;
    }
    if (*slot_ptr) {
        CFRelease(*slot_ptr);
    }
    *slot_ptr = new_val ? CFRetain(new_val) : NULL;
}

static OSStatus enc_invalidate(CMBaseObjectRef base_obj) {
    StrixEncoderCtx *ctx = get_encoder_ctx_from_base(base_obj);
    if (!ctx) {
        return noErr;
    }
    pthread_mutex_lock(&ctx->mutex);
    ctx->invalidated = true;
    close_ffmpeg_encoder(ctx);
    if (ctx->format_desc) {
        CFRelease(ctx->format_desc);
        ctx->format_desc = NULL;
    }
    if (ctx->vk_dev) {
        av_buffer_unref(&ctx->vk_dev);
        ctx->vk_dev = NULL;
    }
    if (ctx->has_vk_ref) {
        ctx->has_vk_ref = false;
        release_vulkan_encode_device();
    }
    if (ctx->payload_buf) {
        free(ctx->payload_buf);
        ctx->payload_buf = NULL;
        ctx->payload_cap = 0;
    }
    ctx->session = NULL;
    ctx->pending_count = 0;
    memset(ctx->pending, 0, sizeof(ctx->pending));
    pthread_mutex_unlock(&ctx->mutex);
    return noErr;
}

static OSStatus enc_finalize(CMBaseObjectRef base_obj) {
    StrixEncoderCtx **storage_ptr = (StrixEncoderCtx **)CMBaseObjectGetDerivedStorage(base_obj);
    if (!storage_ptr || !*storage_ptr) {
        return noErr;
    }
    StrixEncoderCtx *ctx = *storage_ptr;
    enc_invalidate(base_obj);
    release_cf_slot((CFTypeRef *)&ctx->profile_level);
    release_cf_slot((CFTypeRef *)&ctx->h264_entropy_mode);
    release_cf_slot((CFTypeRef *)&ctx->color_primaries);
    release_cf_slot((CFTypeRef *)&ctx->transfer_function);
    release_cf_slot((CFTypeRef *)&ctx->ycbcr_matrix);
    release_cf_slot((CFTypeRef *)&ctx->gamma_level);
    release_cf_slot((CFTypeRef *)&ctx->pixel_aspect_ratio);
    release_cf_slot((CFTypeRef *)&ctx->data_rate_limits_cf);
    pthread_mutex_destroy(&ctx->mutex);
    free(ctx);
    *storage_ptr = NULL;
    return noErr;
}

static OSStatus enc_copy_property(CMBaseObjectRef base_obj, CFStringRef prop_key, CFAllocatorRef alloc, void *val_out) {
    if (!val_out || !prop_key) {
        return kVTParameterErr;
    }
    *(CFTypeRef *)val_out = NULL;
    StrixEncoderCtx *ctx = get_encoder_ctx_from_base(base_obj);
    if (!ctx) {
        return kVTInvalidSessionErr;
    }
    CFAllocatorRef use_alloc = alloc ? alloc : kCFAllocatorDefault;

    pthread_mutex_lock(&ctx->mutex);
    OSStatus status_out = noErr;

    if (CFEqual(prop_key, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder)) {
        *(CFTypeRef *)val_out = CFRetain(kCFBooleanTrue);
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_EncoderID)) {
        *(CFTypeRef *)val_out = CFRetain(codec_encoder_id_string(ctx->codec_type));
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_NumberOfPendingFrames)) {
        int32_t pend_val = ctx->pending_count;
        *(CFTypeRef *)val_out = CFNumberCreate(use_alloc, kCFNumberSInt32Type, &pend_val);
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_AllowFrameReordering)) {
        *(CFTypeRef *)val_out = CFRetain(kCFBooleanFalse);
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_AllowTemporalCompression)) {
        *(CFTypeRef *)val_out = CFRetain(ctx->allow_temporal_compression ? kCFBooleanTrue : kCFBooleanFalse);
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_AverageBitRate)) {
        int32_t bps_val = (int32_t)(ctx->average_bitrate > INT32_MAX ? INT32_MAX : ctx->average_bitrate);
        *(CFTypeRef *)val_out = CFNumberCreate(use_alloc, kCFNumberSInt32Type, &bps_val);
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_ConstantBitRate)) {
        int32_t cbr_val = (int32_t)(ctx->constant_bitrate > INT32_MAX ? INT32_MAX : ctx->constant_bitrate);
        *(CFTypeRef *)val_out = CFNumberCreate(use_alloc, kCFNumberSInt32Type, &cbr_val);
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_DataRateLimits)) {
        if (ctx->data_rate_limits_cf) {
            *(CFTypeRef *)val_out = CFRetain(ctx->data_rate_limits_cf);
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_MaxKeyFrameInterval)) {
        int32_t gop_val = ctx->max_keyframe_interval;
        *(CFTypeRef *)val_out = CFNumberCreate(use_alloc, kCFNumberSInt32Type, &gop_val);
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration)) {
        double dur_val = ctx->max_keyframe_duration;
        *(CFTypeRef *)val_out = CFNumberCreate(use_alloc, kCFNumberDoubleType, &dur_val);
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_ExpectedFrameRate)) {
        double fps_val = ctx->expected_frame_rate;
        *(CFTypeRef *)val_out = CFNumberCreate(use_alloc, kCFNumberDoubleType, &fps_val);
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_RealTime)) {
        *(CFTypeRef *)val_out = CFRetain(ctx->real_time ? kCFBooleanTrue : kCFBooleanFalse);
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality)) {
        *(CFTypeRef *)val_out = CFRetain(ctx->prioritize_speed ? kCFBooleanTrue : kCFBooleanFalse);
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_Quality)) {
        float qual_val = ctx->quality_value;
        *(CFTypeRef *)val_out = CFNumberCreate(use_alloc, kCFNumberFloatType, &qual_val);
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_ProfileLevel)) {
        if (ctx->profile_level) {
            *(CFTypeRef *)val_out = CFRetain(ctx->profile_level);
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_H264EntropyMode)) {
        if (ctx->h264_entropy_mode) {
            *(CFTypeRef *)val_out = CFRetain(ctx->h264_entropy_mode);
        } else if (ctx->codec_type == kCMVideoCodecType_H264) {
            *(CFTypeRef *)val_out = CFRetain(kVTH264EntropyMode_CABAC);
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_ColorPrimaries)) {
        if (ctx->color_primaries) {
            *(CFTypeRef *)val_out = CFRetain(ctx->color_primaries);
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_TransferFunction)) {
        if (ctx->transfer_function) {
            *(CFTypeRef *)val_out = CFRetain(ctx->transfer_function);
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_YCbCrMatrix)) {
        if (ctx->ycbcr_matrix) {
            *(CFTypeRef *)val_out = CFRetain(ctx->ycbcr_matrix);
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_GammaLevel)) {
        if (ctx->gamma_level) {
            *(CFTypeRef *)val_out = CFRetain(ctx->gamma_level);
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_PixelAspectRatio)) {
        if (ctx->pixel_aspect_ratio) {
            *(CFTypeRef *)val_out = CFRetain(ctx->pixel_aspect_ratio);
        }
    } else {
        status_out = kVTPropertyNotSupportedErr;
    }

    pthread_mutex_unlock(&ctx->mutex);
    return status_out;
}

static OSStatus enc_set_property(CMBaseObjectRef base_obj, CFStringRef prop_key, CFTypeRef prop_val) {
    if (!prop_key) {
        return kVTParameterErr;
    }
    StrixEncoderCtx *ctx = get_encoder_ctx_from_base(base_obj);
    if (!ctx) {
        return kVTInvalidSessionErr;
    }

    pthread_mutex_lock(&ctx->mutex);
    OSStatus status_out = noErr;

    if (CFEqual(prop_key, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder) ||
        CFEqual(prop_key, kVTCompressionPropertyKey_EncoderID) ||
        CFEqual(prop_key, kVTCompressionPropertyKey_NumberOfPendingFrames)) {
        status_out = kVTPropertyReadOnlyErr;
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_AverageBitRate)) {
        int64_t bps_val = 0;
        if (!prop_val) {
            ctx->average_bitrate = 0;
        } else if (cf_get_int64(prop_val, &bps_val) && bps_val >= 0) {
            ctx->average_bitrate = bps_val;
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_ConstantBitRate)) {
        int64_t cbr_val = 0;
        if (!prop_val) {
            ctx->constant_bitrate = 0;
        } else if (cf_get_int64(prop_val, &cbr_val) && cbr_val >= 0) {
            ctx->constant_bitrate = cbr_val;
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_DataRateLimits)) {
        if (!prop_val) {
            release_cf_slot((CFTypeRef *)&ctx->data_rate_limits_cf);
            ctx->data_rate_limit_bps = 0;
            ctx->data_rate_limit_buf_bits = 0;
        } else if (CFGetTypeID(prop_val) == CFArrayGetTypeID()) {
            CFArrayRef limits_arr = (CFArrayRef)prop_val;
            CFIndex arr_count = CFArrayGetCount(limits_arr);
            int64_t best_bps = 0;
            int64_t best_buf = 0;
            for (CFIndex idx = 0; idx + 1 < arr_count; idx += 2) {
                double bytes_val = 0.0;
                double secs_val = 0.0;
                if (cf_get_double(CFArrayGetValueAtIndex(limits_arr, idx), &bytes_val) &&
                    cf_get_double(CFArrayGetValueAtIndex(limits_arr, idx + 1), &secs_val) &&
                    bytes_val > 0.0 && secs_val > 0.0) {
                    int64_t pair_bps = (int64_t)llround((bytes_val * 8.0) / secs_val);
                    int64_t pair_buf = (int64_t)llround(bytes_val * 8.0);
                    if (best_bps == 0 || pair_bps < best_bps) {
                        best_bps = pair_bps;
                        best_buf = pair_buf;
                    }
                }
            }
            ctx->data_rate_limit_bps = best_bps;
            ctx->data_rate_limit_buf_bits = best_buf;
            assign_cf_slot((CFTypeRef *)&ctx->data_rate_limits_cf, prop_val);
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_MaxKeyFrameInterval)) {
        int64_t gop_val = 0;
        if (!prop_val) {
            ctx->max_keyframe_interval = 0;
        } else if (cf_get_int64(prop_val, &gop_val) && gop_val >= 0) {
            ctx->max_keyframe_interval = (int32_t)gop_val;
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration)) {
        double dur_val = 0.0;
        if (!prop_val) {
            ctx->max_keyframe_duration = 0.0;
        } else if (cf_get_double(prop_val, &dur_val) && dur_val >= 0.0) {
            ctx->max_keyframe_duration = dur_val;
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_AllowFrameReordering)) {
        Boolean reorder_val = false;
        if (!prop_val || cf_get_bool(prop_val, &reorder_val)) {
            ctx->allow_frame_reordering = false;
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_AllowTemporalCompression)) {
        Boolean temp_val = true;
        if (!prop_val) {
            ctx->allow_temporal_compression = true;
        } else if (cf_get_bool(prop_val, &temp_val)) {
            ctx->allow_temporal_compression = temp_val;
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_ExpectedFrameRate)) {
        double fps_val = 0.0;
        if (!prop_val) {
            ctx->expected_frame_rate = 30.0;
        } else if (cf_get_double(prop_val, &fps_val) && fps_val > 0.0) {
            ctx->expected_frame_rate = fps_val;
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_RealTime)) {
        Boolean rt_val = false;
        if (!prop_val) {
            ctx->real_time = false;
        } else if (cf_get_bool(prop_val, &rt_val)) {
            ctx->real_time = rt_val;
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality)) {
        Boolean speed_val = false;
        if (!prop_val) {
            ctx->prioritize_speed = false;
        } else if (cf_get_bool(prop_val, &speed_val)) {
            ctx->prioritize_speed = speed_val;
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_Quality)) {
        double qual_val = 0.0;
        if (!prop_val) {
            ctx->has_quality = false;
            ctx->quality_value = 0.75f;
        } else if (cf_get_double(prop_val, &qual_val)) {
            ctx->has_quality = true;
            ctx->quality_value = (float)qual_val;
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_ProfileLevel)) {
        if (!prop_val) {
            release_cf_slot((CFTypeRef *)&ctx->profile_level);
            ctx->want_10bit = false;
        } else if (CFGetTypeID(prop_val) == CFStringGetTypeID()) {
            CFStringRef prof_str = (CFStringRef)prop_val;
            assign_cf_slot((CFTypeRef *)&ctx->profile_level, prof_str);
            if (cf_string_contains(prof_str, CFSTR("Main10")) || cf_string_contains(prof_str, CFSTR("10"))) {
                if (ctx->codec_type != kCMVideoCodecType_H264) {
                    ctx->want_10bit = true;
                }
            }
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_H264EntropyMode)) {
        if (!prop_val) {
            release_cf_slot((CFTypeRef *)&ctx->h264_entropy_mode);
        } else if (CFGetTypeID(prop_val) == CFStringGetTypeID()) {
            assign_cf_slot((CFTypeRef *)&ctx->h264_entropy_mode, prop_val);
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_ColorPrimaries)) {
        if (!prop_val || CFGetTypeID(prop_val) == CFStringGetTypeID()) {
            assign_cf_slot((CFTypeRef *)&ctx->color_primaries, prop_val);
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_TransferFunction)) {
        if (!prop_val || CFGetTypeID(prop_val) == CFStringGetTypeID()) {
            assign_cf_slot((CFTypeRef *)&ctx->transfer_function, prop_val);
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_YCbCrMatrix)) {
        if (!prop_val || CFGetTypeID(prop_val) == CFStringGetTypeID()) {
            assign_cf_slot((CFTypeRef *)&ctx->ycbcr_matrix, prop_val);
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_GammaLevel)) {
        if (!prop_val || CFGetTypeID(prop_val) == CFNumberGetTypeID()) {
            assign_cf_slot((CFTypeRef *)&ctx->gamma_level, prop_val);
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_PixelAspectRatio)) {
        if (!prop_val || CFGetTypeID(prop_val) == CFDictionaryGetTypeID()) {
            assign_cf_slot((CFTypeRef *)&ctx->pixel_aspect_ratio, prop_val);
        } else {
            status_out = kVTParameterErr;
        }
    } else if (CFEqual(prop_key, kVTCompressionPropertyKey_MoreFramesBeforeStart) ||
               CFEqual(prop_key, kVTCompressionPropertyKey_MoreFramesAfterEnd) ||
               CFEqual(prop_key, kVTCompressionPropertyKey_CleanAperture) ||
               CFEqual(prop_key, kVTCompressionPropertyKey_MaximizePowerEfficiency) ||
               CFEqual(prop_key, kVTCompressionPropertyKey_PreserveDynamicHDRMetadata) ||
               CFEqual(prop_key, kVTCompressionPropertyKey_MaxFrameDelayCount) ||
               CFEqual(prop_key, kVTCompressionPropertyKey_FieldCount)) {
        status_out = noErr;
    } else {
        status_out = kVTPropertyNotSupportedErr;
    }

    pthread_mutex_unlock(&ctx->mutex);
    return status_out;
}

static OSStatus enc_copy_supported_properties(VTVideoEncoderRef encoder, CFDictionaryRef *dict_out) {
    (void)encoder;
    if (!dict_out) {
        return kVTParameterErr;
    }
    pthread_once(&g_enc_static_once, enc_init_static_once);
    if (!g_enc_supported_props) {
        *dict_out = NULL;
        return kVTAllocationFailedErr;
    }
    *dict_out = (CFDictionaryRef)CFRetain(g_enc_supported_props);
    return noErr;
}

static void add_ostype_to_array(CFMutableArrayRef arr_ref, OSType pix_fmt) {
    int32_t fmt_val = (int32_t)pix_fmt;
    CFNumberRef num_ref = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &fmt_val);
    if (num_ref) {
        CFArrayAppendValue(arr_ref, num_ref);
        CFRelease(num_ref);
    }
}

static void add_int32_to_dict(CFMutableDictionaryRef dict_ref, CFStringRef key_ref, int32_t int_val) {
    CFNumberRef num_ref = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &int_val);
    if (num_ref) {
        CFDictionarySetValue(dict_ref, key_ref, num_ref);
        CFRelease(num_ref);
    }
}

static OSStatus enc_begin_session(
    VTVideoEncoderRef encoder,
    VTEncoderSessionRef session,
    CMVideoDimensions dims,
    CFDictionaryRef spec
) {
    (void)spec;
    StrixEncoderCtx *ctx = get_encoder_ctx(encoder);
    if (!ctx || !session) {
        return kVTParameterErr;
    }
    if (!check_dimensions_valid(ctx->codec_type, dims.width, dims.height)) {
        return kVTParameterErr;
    }
    if (!avcodec_find_encoder_by_name(codec_ffmpeg_encoder_name(ctx->codec_type))) {
        return kVTCouldNotFindVideoEncoderErr;
    }

    pthread_mutex_lock(&ctx->mutex);
    AVBufferRef *vk_dev = acquire_vulkan_encode_device(ctx->codec_type);
    if (!vk_dev) {
        pthread_mutex_unlock(&ctx->mutex);
        return kVTCouldNotFindVideoEncoderErr;
    }

    ctx->vk_dev = vk_dev;
    ctx->has_vk_ref = true;
    ctx->session = session;
    ctx->width = dims.width;
    ctx->height = dims.height;
    ctx->invalidated = false;

    CFMutableArrayRef pix_fmts = CFArrayCreateMutable(kCFAllocatorDefault, 7, &kCFTypeArrayCallBacks);
    CFMutableDictionaryRef pb_attrs = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 4,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks
    );
    if (!pix_fmts || !pb_attrs) {
        if (pix_fmts) {
            CFRelease(pix_fmts);
        }
        if (pb_attrs) {
            CFRelease(pb_attrs);
        }
        av_buffer_unref(&ctx->vk_dev);
        ctx->has_vk_ref = false;
        release_vulkan_encode_device();
        pthread_mutex_unlock(&ctx->mutex);
        return kVTAllocationFailedErr;
    }

    add_ostype_to_array(pix_fmts, kStrixPixelFormat_420v);
    add_ostype_to_array(pix_fmts, kStrixPixelFormat_420f);
    add_ostype_to_array(pix_fmts, kStrixPixelFormat_x420);
    add_ostype_to_array(pix_fmts, kStrixPixelFormat_xf20);
    add_ostype_to_array(pix_fmts, kStrixPixelFormat_y420);
    add_ostype_to_array(pix_fmts, kStrixPixelFormat_f420);
    add_ostype_to_array(pix_fmts, kStrixPixelFormat_BGRA);

    CFDictionarySetValue(pb_attrs, kCVPixelBufferPixelFormatTypeKey, pix_fmts);
    add_int32_to_dict(pb_attrs, kCVPixelBufferWidthKey, dims.width);
    add_int32_to_dict(pb_attrs, kCVPixelBufferHeightKey, dims.height);

    CFDictionaryRef io_surf_dict = CFDictionaryCreate(
        kCFAllocatorDefault, NULL, NULL, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks
    );
    if (io_surf_dict) {
        CFDictionarySetValue(pb_attrs, kCVPixelBufferIOSurfacePropertiesKey, io_surf_dict);
        CFRelease(io_surf_dict);
    }

    OSStatus attr_err = VTEncoderSessionSetPixelBufferAttributes(session, pb_attrs);
    CFRelease(pix_fmts);
    CFRelease(pb_attrs);
    pthread_mutex_unlock(&ctx->mutex);
    return attr_err;
}

static OSStatus enc_prepare_to_encode_frames(VTVideoEncoderRef encoder) {
    StrixEncoderCtx *ctx = get_encoder_ctx(encoder);
    if (!ctx) {
        return kVTInvalidSessionErr;
    }
    pthread_mutex_lock(&ctx->mutex);
    if (ctx->invalidated) {
        pthread_mutex_unlock(&ctx->mutex);
        return kVTInvalidSessionErr;
    }
    OSStatus err = noErr;
    if (!ctx->encoder_opened) {
        err = open_ffmpeg_encoder(ctx, ctx->want_10bit, false);
    }
    pthread_mutex_unlock(&ctx->mutex);
    return err;
}

static OSStatus enc_encode_frame(
    VTVideoEncoderRef encoder,
    VTVideoEncoderFrameRef frame_ref,
    CVImageBufferRef image_buf,
    CFDictionaryRef frame_props,
    VTEncodeInfoFlags *info_out,
    CMTime pts_val,
    CMTime dur_val
) {
    if (info_out) {
        *info_out = 0;
    }
    StrixEncoderCtx *ctx = get_encoder_ctx(encoder);
    if (!ctx || !image_buf) {
        return kVTParameterErr;
    }

    pthread_mutex_lock(&ctx->mutex);
    if (ctx->invalidated || !ctx->session) {
        pthread_mutex_unlock(&ctx->mutex);
        return kVTInvalidSessionErr;
    }

    OSType pix_fmt = CVPixelBufferGetPixelFormatType(image_buf);
    Boolean src_10bit = (pix_fmt == kStrixPixelFormat_x420 || pix_fmt == kStrixPixelFormat_xf20);
    Boolean src_full_range = (pix_fmt == kStrixPixelFormat_420f || pix_fmt == kStrixPixelFormat_xf20 || pix_fmt == kStrixPixelFormat_f420);
    Boolean need_10bit = (ctx->codec_type != kCMVideoCodecType_H264) && (src_10bit || ctx->want_10bit);

    Boolean force_reopen_kf = false;
    Boolean dyn_reopen = needs_dynamic_reopen(ctx, strix_monotonic_ms());
    if (!ctx->encoder_opened || ctx->drained_eof || dyn_reopen ||
        (ctx->frames_submitted == 0 && (need_10bit != ctx->opened_10bit || src_full_range != ctx->opened_full_range))) {
        if (dyn_reopen && ctx->avctx && ctx->pending_count > 0) {
            int flush_rc = avcodec_send_frame(ctx->avctx, NULL);
            if (flush_rc >= 0 || flush_rc == STRIX_AVERROR_EOF) {
                (void)drain_encoded_packets(ctx, NULL);
            }
        }
        OSStatus open_err = open_ffmpeg_encoder(ctx, need_10bit, src_full_range);
        if (open_err != noErr) {
            pthread_mutex_unlock(&ctx->mutex);
            return open_err;
        }
        if (dyn_reopen) {
            force_reopen_kf = true;
        }
    }

    OSStatus copy_err = copy_cvpb_to_sw_frame(ctx, image_buf);
    if (copy_err != noErr) {
        pthread_mutex_unlock(&ctx->mutex);
        return copy_err;
    }

    av_frame_unref(ctx->hw_frame);
    if (av_hwframe_get_buffer(ctx->hw_frames_ref, ctx->hw_frame, 0) < 0) {
        pthread_mutex_unlock(&ctx->mutex);
        return kVTVideoEncoderMalfunctionErr;
    }
    if (av_hwframe_transfer_data(ctx->hw_frame, ctx->sw_frame, 0) < 0) {
        av_frame_unref(ctx->hw_frame);
        pthread_mutex_unlock(&ctx->mutex);
        return kVTVideoEncoderMalfunctionErr;
    }

    Boolean force_keyframe = force_reopen_kf;
    if (frame_props) {
        Boolean req_kf = false;
        CFTypeRef kf_val = CFDictionaryGetValue(frame_props, kVTEncodeFrameOptionKey_ForceKeyFrame);
        if (cf_get_bool(kf_val, &req_kf) && req_kf) {
            force_keyframe = true;
        }
    }

    int64_t seq_id = ctx->next_seq_id++;
    *(int64_t *)(ctx->hw_frame + 0x88) = seq_id;
    *(int32_t *)(ctx->hw_frame + 0x78) = force_keyframe ? 1 : 0;

    Boolean enqueued_pts = false;
    if (CMTIME_IS_NUMERIC(pts_val)) {
        if (VTEncoderSessionEnqueuePresentationTimeStamp(ctx->session, pts_val) == noErr) {
            enqueued_pts = true;
        }
    }

    StrixPendingEncFrame entry;
    entry.in_use = 1;
    entry.seq_id = seq_id;
    entry.source_frame = frame_ref;
    entry.orig_pts = pts_val;
    entry.orig_duration = dur_val;
    entry.enqueued_pts = enqueued_pts;
    if (!push_pending_frame(ctx, &entry)) {
        av_frame_unref(ctx->hw_frame);
        pthread_mutex_unlock(&ctx->mutex);
        return kVTAllocationFailedErr;
    }

    int send_rc = avcodec_send_frame(ctx->avctx, ctx->hw_frame);
    av_frame_unref(ctx->hw_frame);
    if (send_rc < 0) {
        StrixPendingEncFrame discard_entry;
        (void)pop_pending_frame(ctx, seq_id, &discard_entry);
        if (enqueued_pts) {
            CMTime dummy_dts = kCMTimeInvalid;
            (void)VTEncoderSessionDequeueDecodeTimeStamp(ctx->session, &dummy_dts);
        }
        pthread_mutex_unlock(&ctx->mutex);
        return kVTVideoEncoderMalfunctionErr;
    }

    ctx->frames_submitted++;
    int emitted_now = 0;
    OSStatus drain_err = drain_encoded_packets(ctx, &emitted_now);
    if (info_out && emitted_now == 0) {
        *info_out = kVTEncodeInfo_Asynchronous;
    }
    pthread_mutex_unlock(&ctx->mutex);
    return drain_err;
}

static OSStatus enc_complete_frames(VTVideoEncoderRef encoder, CMTime complete_until_pts) {
    (void)complete_until_pts;
    StrixEncoderCtx *ctx = get_encoder_ctx(encoder);
    if (!ctx) {
        return kVTInvalidSessionErr;
    }

    pthread_mutex_lock(&ctx->mutex);
    if (ctx->invalidated || !ctx->encoder_opened || !ctx->avctx) {
        pthread_mutex_unlock(&ctx->mutex);
        return noErr;
    }
    if (ctx->pending_count == 0) {
        pthread_mutex_unlock(&ctx->mutex);
        return noErr;
    }

    int flush_rc = avcodec_send_frame(ctx->avctx, NULL);
    OSStatus drain_err = noErr;
    if (flush_rc >= 0 || flush_rc == STRIX_AVERROR_EOF) {
        drain_err = drain_encoded_packets(ctx, NULL);
    }
    avcodec_flush_buffers(ctx->avctx);
    ctx->drained_eof = true;

    pthread_mutex_unlock(&ctx->mutex);
    return drain_err;
}

static const StrixCMBaseVTable kStrixEncBaseVTable = {
    .version = 1,
    .derived_storage_size = sizeof(StrixEncoderCtx *),
    .equal = enc_equal,
    .invalidate = enc_invalidate,
    .finalize = enc_finalize,
    .copy_debug_description = enc_copy_debug_description,
    .copy_property = enc_copy_property,
    .set_property = enc_set_property,
    .reserved = { NULL, NULL, NULL, NULL }
};

static const StrixVTEncoderVTable kStrixEncDerivedVTable = {
    .version = 2,
    .begin_session = enc_begin_session,
    .encode_frame = enc_encode_frame,
    .complete_frames = enc_complete_frames,
    .copy_supported_properties = enc_copy_supported_properties,
    .set_properties = NULL,
    .copy_serializable_properties = NULL,
    .prepare_to_encode_frames = enc_prepare_to_encode_frames,
    .reserved = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL }
};

static const StrixCMClass kStrixEncCMClass = {
    .version = 0,
    .base_class = &kStrixEncBaseVTable,
    .derived_class = &kStrixEncDerivedVTable
};

static OSStatus create_encoder_common(
    CFAllocatorRef allocator,
    VTVideoEncoderRef *encoder_out,
    CMVideoCodecType codec_type
) {
    if (!encoder_out) {
        return kVTParameterErr;
    }
    *encoder_out = NULL;
    if (!strix_vcn_hw_available()) {
        return kVTCouldNotFindVideoEncoderErr;
    }

    CMBaseObjectRef base_obj = NULL;
    OSStatus err = CMDerivedObjectCreate(allocator, &kStrixEncCMClass, VTVideoEncoderGetClassID(), &base_obj);
    if (err != noErr || !base_obj) {
        return err ? err : kVTAllocationFailedErr;
    }

    StrixEncoderCtx **storage_ptr = (StrixEncoderCtx **)CMBaseObjectGetDerivedStorage(base_obj);
    StrixEncoderCtx *ctx = (StrixEncoderCtx *)calloc(1, sizeof(StrixEncoderCtx));
    if (!ctx) {
        CFRelease(base_obj);
        return kVTAllocationFailedErr;
    }

    pthread_mutexattr_t mutex_attr;
    pthread_mutexattr_init(&mutex_attr);
    pthread_mutexattr_settype(&mutex_attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&ctx->mutex, &mutex_attr);
    pthread_mutexattr_destroy(&mutex_attr);
    ctx->codec_type = codec_type;
    ctx->expected_frame_rate = 30.0;
    ctx->allow_temporal_compression = true;
    ctx->allow_frame_reordering = false;
    ctx->quality_value = 0.75f;
    *storage_ptr = ctx;

    *encoder_out = (VTVideoEncoderRef)base_obj;
    return noErr;
}

__attribute__((visibility("default")))
OSStatus StrixVCN_CreateH264Encoder(uint32_t flags_or_type, CFAllocatorRef allocator, VTVideoEncoderRef *encoder_out) {
    (void)flags_or_type;
    return create_encoder_common(allocator, encoder_out, kCMVideoCodecType_H264);
}

__attribute__((visibility("default")))
OSStatus StrixVCN_CreateHEVCEncoder(uint32_t flags_or_type, CFAllocatorRef allocator, VTVideoEncoderRef *encoder_out) {
    (void)flags_or_type;
    return create_encoder_common(allocator, encoder_out, kCMVideoCodecType_HEVC);
}

__attribute__((visibility("default")))
OSStatus StrixVCN_CreateAV1Encoder(uint32_t flags_or_type, CFAllocatorRef allocator, VTVideoEncoderRef *encoder_out) {
    (void)flags_or_type;
    return create_encoder_common(allocator, encoder_out, kStrixCodecType_AV1);
}

static void register_single_encoder(
    CMVideoCodecType codec_type,
    CFStringRef impl_id,
    CFStringRef display_name,
    int32_t rating_val,
    void *factory_fn
) {
    int32_t quality_rating_val = 90;
    CFNumberRef rating_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &rating_val);
    CFNumberRef quality_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &quality_rating_val);
    if (!rating_num || !quality_num) {
        if (rating_num) {
            CFRelease(rating_num);
        }
        if (quality_num) {
            CFRelease(quality_num);
        }
        return;
    }

    const void *info_keys[5] = {
        CFSTR("CMClassImplementationID"),
        kVTVideoEncoder_IsHardwareAccelerated,
        CFSTR("VTRating"),
        CFSTR("VTQualityRating"),
        CFSTR("VTDisplayName")
    };
    const void *info_vals[5] = {
        impl_id,
        kCFBooleanTrue,
        rating_num,
        quality_num,
        display_name
    };
    CFDictionaryRef info_dict = CFDictionaryCreate(
        kCFAllocatorDefault, info_keys, info_vals, 5,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks
    );
    if (info_dict) {
        (void)VTRegisterVideoEncoderWithInfo(codec_type, info_dict, factory_fn);
        CFRelease(info_dict);
    }
    CFRelease(rating_num);
    CFRelease(quality_num);
}

__attribute__((visibility("default")))
void StrixVCN_RegisterEncoders(int32_t h264_rating, int32_t hevc_rating, int32_t av1_rating) {
    if (!strix_vcn_hw_available()) {
        return;
    }
    const int32_t final_h264_rating = (h264_rating < 0) ? 300 : h264_rating;
    const int32_t final_hevc_rating = (hevc_rating < 0) ? 0 : hevc_rating;
    const int32_t final_av1_rating = (av1_rating < 0) ? 500 : av1_rating;
    register_single_encoder(
        kCMVideoCodecType_H264,
        CFSTR("com.0strixarc.vcn.encoder.h264"),
        CFSTR("Strix VCN H.264 Hardware Encoder"),
        final_h264_rating,
        (void *)StrixVCN_CreateH264Encoder
    );
    register_single_encoder(
        kCMVideoCodecType_HEVC,
        CFSTR("com.0strixarc.vcn.encoder.hevc"),
        CFSTR("Strix VCN HEVC Hardware Encoder"),
        final_hevc_rating,
        (void *)StrixVCN_CreateHEVCEncoder
    );
    register_single_encoder(
        kStrixCodecType_AV1,
        CFSTR("com.0strixarc.vcn.encoder.av1"),
        CFSTR("Strix VCN AV1 Hardware Encoder"),
        final_av1_rating,
        (void *)StrixVCN_CreateAV1Encoder
    );
}

__attribute__((visibility("default")))
void StrixVCN_RegisterDefaultEncoders(void) {
    StrixVCN_RegisterEncoders(300, 0, 500);
}
