/*
 * nvmtl_chrome_hdr_sync.h - Transaction-synchronous HDR video presentation for Chromium on macOS.
 *
 * Root cause (verified in optimization87/ca_113314 and static disassembly of Google Chrome Framework):
 *   On macOS 26 Tahoe, UseCALayerContentsHeadroom bypasses Chrome's HDRCopierLayer, while 10-bit PQ/HLG
 *   biplanar video ('x420'/'xf20') sets video_type_can_downgrade_ = false and stays on AVSampleBufferDisplayLayer.
 *   When hovering the YouTube scrub bar, Chrome alternates between:
 *     (a) Graphite sub-RenderPass self-composition (RGhA CALayer, 203-nit ITU-R BT.2408 linear scale, no EDRMetadata),
 *     (b) AVSampleBufferDisplayLayer -> async CAImageQueue + WindowServer HDRProcessing (DolbyVisionComposer).
 *   Destroying/recreating AVSampleBufferDisplayLayer (~85 times in 23 s) causes:
 *     1. ~11.6% physical nit jumps on every switch between the two tone-mapping engines, and
 *     2. Single-frame white/dark flashes when WindowServer's VSync lands in the 5-11 ms gap between the main
 *        CATransaction removing the RGhA layer and the async CAImageQueue receiving its first video frame.
 *
 * Fix:
 *   In Chromium GPU processes only (NVMTL_CHROME_HDR_SYNC=0 disables, NVMTL_CHROME_HDR_SYNC=1 forces),
 *   intercept 10-bit PQ/HLG biplanar IOSurface frames enqueued onto AVSampleBufferDisplayLayer / its
 *   sampleBufferRenderer and render them synchronously into a child CAMetalLayer configured with:
 *     - presentsWithTransaction = YES  (atomic first-frame and per-frame commit with Chrome's CATransaction)
 *     - MTLPixelFormatRGBA16Float + kCGColorSpaceExtendedLinearITUR_2020 + wantsExtendedDynamicRangeContent = YES
 *     - EDRMetadata = nil + contentsHeadroom = 16.0 + preferredDynamicRange = CADynamicRangeHigh
 *   using one process-wide MTLCommandQueue and MTLRenderPipelineState. 8-bit SDR ('420v') and non-HDR frames
 *   pass straight through to Apple's native enqueueSampleBuffer: path untouched.
 */

#ifndef NVMTL_CHROME_HDR_SYNC_H
#define NVMTL_CHROME_HDR_SYNC_H

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CALayer.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>
#import <IOSurface/IOSurface.h>
#import <objc/runtime.h>
#import <objc/message.h>
#include <dlfcn.h>
#include <pthread.h>
#include <math.h>

typedef struct __CMSampleBuffer *NVMTLCMSampleBufferRef;
typedef struct __CVBuffer *NVMTLCVBufferRef;

@interface NSObject (NVMTLHDRSyncOptional)
- (NSString *)videoGravity;
- (void)setContentsHeadroom:(CGFloat)hr;
- (void)setPreferredDynamicRange:(NSString *)dr;
- (void)setDisplaySyncEnabled:(BOOL)yn;
- (double)maximumExtendedDynamicRangeColorComponentValue;
+ (id)mainScreen;
@end

typedef struct {
    float yuvRow0[4];
    float yuvRow1[4];
    float yuvRow2[4];
    float primRow0[4];
    float primRow1[4];
    float primRow2[4];
    uint32_t trfnId;    // 2 = PQ, 3 = HLG
    float headroom;     // display EDR headroom for HLG OOTF weight
    float pad[2];
} nvmtl_hdr_sync_uniforms;

static const char *const kNVMTLHDRSyncShaderSrc =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct VOut {\n"
    "    float4 pos [[position]];\n"
    "    float2 uv;\n"
    "};\n"
    "struct HUni {\n"
    "    float4 yuv0;\n"
    "    float4 yuv1;\n"
    "    float4 yuv2;\n"
    "    float4 prim0;\n"
    "    float4 prim1;\n"
    "    float4 prim2;\n"
    "    uint trfnId;\n"
    "    float headroom;\n"
    "    float2 pad;\n"
    "};\n"
    "static inline float toLinearPQ(float v) {\n"
    "    v = max(0.0f, v);\n"
    "    constexpr float m1 = (2610.0f / 4096.0f) / 4.0f;\n"
    "    constexpr float m2 = (2523.0f / 4096.0f) * 128.0f;\n"
    "    constexpr float c1 = 3424.0f / 4096.0f;\n"
    "    constexpr float c2 = (2413.0f / 4096.0f) * 32.0f;\n"
    "    constexpr float c3 = (2392.0f / 4096.0f) * 32.0f;\n"
    "    float p = pow(v, 1.0f / m2);\n"
    "    return pow(max(p - c1, 0.0f) / (c2 - c3 * p), 1.0f / m1);\n"
    "}\n"
    "static inline float toLinearHLG(float v) {\n"
    "    constexpr float a = 0.17883277f;\n"
    "    constexpr float b = 0.28466892f;\n"
    "    constexpr float c = 0.55991073f;\n"
    "    v = max(0.0f, v);\n"
    "    if (v <= 0.5f) return (v * v) / 3.0f;\n"
    "    return (exp((v - c) / a) + b) / 12.0f;\n"
    "}\n"
    "vertex VOut nvmtl_hdr_vs(uint vid [[vertex_id]]) {\n"
    "    const float2 p[6] = {\n"
    "        float2(0.0f, 0.0f), float2(1.0f, 0.0f), float2(0.0f, 1.0f),\n"
    "        float2(0.0f, 1.0f), float2(1.0f, 0.0f), float2(1.0f, 1.0f)\n"
    "    };\n"
    "    VOut o;\n"
    "    o.pos = float4(2.0f * p[vid].x - 1.0f, -2.0f * p[vid].y + 1.0f, 0.0f, 1.0f);\n"
    "    o.uv = p[vid];\n"
    "    return o;\n"
    "}\n"
    "fragment float4 nvmtl_hdr_fs(VOut in [[stage_in]],\n"
    "                             texture2d<float> plane0 [[texture(0)]],\n"
    "                             texture2d<float> plane1 [[texture(1)]],\n"
    "                             constant HUni &u [[buffer(0)]]) {\n"
    "    constexpr sampler s(mag_filter::linear, min_filter::linear, address::clamp_to_edge);\n"
    "    float y = plane0.sample(s, in.uv).r;\n"
    "    float2 cbcr = plane1.sample(s, in.uv).rg;\n"
    "    float4 yuv1 = float4(y, cbcr.x, cbcr.y, 1.0f);\n"
    "    float3 rgb = float3(dot(u.yuv0, yuv1), dot(u.yuv1, yuv1), dot(u.yuv2, yuv1));\n"
    "    if (u.trfnId == 2u) {\n"
    "        rgb = float3(toLinearPQ(rgb.x), toLinearPQ(rgb.y), toLinearPQ(rgb.z));\n"
    "    } else if (u.trfnId == 3u) {\n"
    "        rgb = float3(toLinearHLG(rgb.x), toLinearHLG(rgb.y), toLinearHLG(rgb.z));\n"
    "    }\n"
    "    rgb = float3(dot(u.prim0.xyz, rgb), dot(u.prim1.xyz, rgb), dot(u.prim2.xyz, rgb));\n"
    "    if (u.trfnId == 2u) {\n"
    "        rgb *= (10000.0f / 203.0f);\n"
    "    } else if (u.trfnId == 3u) {\n"
    "        const float3 lumaW = float3(0.2627f, 0.6780f, 0.0593f);\n"
    "        float gain = max(pow(max(dot(lumaW, rgb), 0.0f), 0.2f), 1.0f) * (1000.0f / 203.0f);\n"
    "        const float contentHR = 1000.0f / 203.0f;\n"
    "        float w = clamp(log2(max(u.headroom, 1.0f)) / log2(contentHR), 0.0f, 1.0f);\n"
    "        rgb *= exp2(w * log2(gain));\n"
    "    }\n"
    "    return float4(rgb, 1.0f);\n"
    "}\n";

@interface NVMTLHDRWeakLayerBox : NSObject
@property (nonatomic, weak) CALayer *layer;
@end

@implementation NVMTLHDRWeakLayerBox
@end

@interface NVMTLHDRLayerState : NSObject {
@public
    CAMetalLayer *_metalLayer;
    BOOL _hdrActive;
    uint32_t _lastSid;
    uint32_t _lastSeed;
    uint32_t _lastTrfn;
    size_t _lastW;
    size_t _lastH;
}
@end

static void nvmtl_hdr_pool_put(CAMetalLayer *ml);

@implementation NVMTLHDRLayerState
- (void)dealloc {
    CAMetalLayer *ml = _metalLayer;
    _metalLayer = nil;
    if (ml && ml.superlayer == nil) {
        nvmtl_hdr_pool_put(ml);
    }
}
@end

#define NVMTL_HDR_LAYER_POOL_CAP 2
#define NVMTL_HDR_POOL_IDLE_NS   (15ull * 1000000000ull)

typedef struct {
    int symsResolved;
    int symsOK;
    NVMTLCVBufferRef (*CMSampleBufferGetImageBuffer)(NVMTLCMSampleBufferRef);
    IOSurfaceRef (*CVPixelBufferGetIOSurface)(NVMTLCVBufferRef);
    CFTypeRef (*CVBufferCopyAttachment)(NVMTLCVBufferRef, CFStringRef, uint32_t *);
    CFTypeRef (*CVBufferGetAttachment)(NVMTLCVBufferRef, CFStringRef, uint32_t *);
    CGColorSpaceRef (*CGColorSpaceCreateWithName)(CFStringRef);
    void (*CGColorSpaceRelease)(CGColorSpaceRef);

    CFStringRef kTransferKey;
    CFStringRef kTransferPQ;
    CFStringRef kTransferHLG;
    CFStringRef kPrimariesKey;
    CFStringRef kPrimariesBT2020;
    CFStringRef kPrimariesP3D65;
    CFStringRef kPrimariesBT709;
    CFStringRef kMatrixKey;
    CFStringRef kMatrixBT2020;
    CFStringRef kMatrixBT709;
    CFStringRef kMatrixBT601;
    CFStringRef kCSExtendedLinearBT2020;
    NSString *kCADynamicRangeHighObj;
    NSString *kCAGravityResizeObj;
    NSString *kCAGravityResizeAspectObj;
    NSString *kCAGravityResizeAspectFillObj;
    NSString *kAVGravityResizeAxis;
    NSString *kAVGravityResizeAspect;
    NSString *kAVGravityResizeAspectFill;

    Class clsCAMetalLayer;
    Class clsCATransaction;
    Class clsNSScreen;

    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    id<MTLRenderPipelineState> pso;
    CGColorSpaceRef bt2020LinCS;
    int gpuFailed;

    uint64_t hdrFrames;
    uint64_t hdrLayers;
    uint64_t poolHits;
    uint64_t sdrPassthrough;
    uint64_t totalRenderNs;

    NSMutableArray<CAMetalLayer *> *layerPool;
    uint64_t lastPoolPutNs;
    int trimScheduled;

    uint64_t lastHeadroomNs;
    float cachedHeadroom;
} nvmtl_hdr_sync_globals;

static nvmtl_hdr_sync_globals g_hdr_sync;
static pthread_mutex_t g_hdr_sync_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_hdr_owner_box_key;
static char g_hdr_layer_state_key;

static CAMetalLayer *nvmtl_hdr_pool_take_locked(void) {
    if (!g_hdr_sync.layerPool || g_hdr_sync.layerPool.count == 0) return nil;
    CAMetalLayer *ml = [g_hdr_sync.layerPool lastObject];
    [g_hdr_sync.layerPool removeLastObject];
    g_hdr_sync.poolHits++;
    return ml;
}

static void nvmtl_hdr_schedule_pool_trim_locked(void) {
    if (g_hdr_sync.trimScheduled) return;
    g_hdr_sync.trimScheduled = 1;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(NVMTL_HDR_POOL_IDLE_NS + 500000000ull)),
                   dispatch_get_main_queue(), ^{
        NSArray<CAMetalLayer *> *toDrop = nil;
        pthread_mutex_lock(&g_hdr_sync_lock);
        g_hdr_sync.trimScheduled = 0;
        uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (g_hdr_sync.layerPool && g_hdr_sync.layerPool.count > 0) {
            if (now - g_hdr_sync.lastPoolPutNs >= NVMTL_HDR_POOL_IDLE_NS) {
                toDrop = [g_hdr_sync.layerPool copy];
                [g_hdr_sync.layerPool removeAllObjects];
            } else {
                nvmtl_hdr_schedule_pool_trim_locked();
            }
        }
        pthread_mutex_unlock(&g_hdr_sync_lock);
        (void)toDrop;
    });
}

static void nvmtl_hdr_pool_put(CAMetalLayer *ml) {
    if (!ml) return;
    pthread_mutex_lock(&g_hdr_sync_lock);
    if (!g_hdr_sync.layerPool) g_hdr_sync.layerPool = [[NSMutableArray alloc] initWithCapacity:NVMTL_HDR_LAYER_POOL_CAP];
    if (g_hdr_sync.layerPool.count < NVMTL_HDR_LAYER_POOL_CAP) {
        [g_hdr_sync.layerPool addObject:ml];
        g_hdr_sync.lastPoolPutNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        nvmtl_hdr_schedule_pool_trim_locked();
    }
    pthread_mutex_unlock(&g_hdr_sync_lock);
}

static inline CFStringRef nvmtl_dlsym_cfstr(const char *sym) {
    CFStringRef *p = (CFStringRef *)dlsym(RTLD_DEFAULT, sym);
    return p ? *p : NULL;
}

static inline NSString *nvmtl_dlsym_nsstr(const char *sym) {
    void **p = (void **)dlsym(RTLD_DEFAULT, sym);
    return (p && *p) ? (__bridge NSString *)(*p) : nil;
}

static BOOL nvmtl_hdr_resolve_syms_locked(void) {
    if (g_hdr_sync.symsResolved) return g_hdr_sync.symsOK != 0;
    g_hdr_sync.symsResolved = 1;

    g_hdr_sync.CMSampleBufferGetImageBuffer = dlsym(RTLD_DEFAULT, "CMSampleBufferGetImageBuffer");
    g_hdr_sync.CVPixelBufferGetIOSurface = dlsym(RTLD_DEFAULT, "CVPixelBufferGetIOSurface");
    g_hdr_sync.CVBufferCopyAttachment = dlsym(RTLD_DEFAULT, "CVBufferCopyAttachment");
    g_hdr_sync.CVBufferGetAttachment = dlsym(RTLD_DEFAULT, "CVBufferGetAttachment");
    g_hdr_sync.CGColorSpaceCreateWithName = dlsym(RTLD_DEFAULT, "CGColorSpaceCreateWithName");
    g_hdr_sync.CGColorSpaceRelease = dlsym(RTLD_DEFAULT, "CGColorSpaceRelease");

    g_hdr_sync.kTransferKey = nvmtl_dlsym_cfstr("kCVImageBufferTransferFunctionKey");
    g_hdr_sync.kTransferPQ = nvmtl_dlsym_cfstr("kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ");
    g_hdr_sync.kTransferHLG = nvmtl_dlsym_cfstr("kCVImageBufferTransferFunction_ITU_R_2100_HLG");
    g_hdr_sync.kPrimariesKey = nvmtl_dlsym_cfstr("kCVImageBufferColorPrimariesKey");
    g_hdr_sync.kPrimariesBT2020 = nvmtl_dlsym_cfstr("kCVImageBufferColorPrimaries_ITU_R_2020");
    g_hdr_sync.kPrimariesP3D65 = nvmtl_dlsym_cfstr("kCVImageBufferColorPrimaries_P3_D65");
    g_hdr_sync.kPrimariesBT709 = nvmtl_dlsym_cfstr("kCVImageBufferColorPrimaries_ITU_R_709_2");
    g_hdr_sync.kMatrixKey = nvmtl_dlsym_cfstr("kCVImageBufferYCbCrMatrixKey");
    g_hdr_sync.kMatrixBT2020 = nvmtl_dlsym_cfstr("kCVImageBufferYCbCrMatrix_ITU_R_2020");
    g_hdr_sync.kMatrixBT709 = nvmtl_dlsym_cfstr("kCVImageBufferYCbCrMatrix_ITU_R_709_2");
    g_hdr_sync.kMatrixBT601 = nvmtl_dlsym_cfstr("kCVImageBufferYCbCrMatrix_ITU_R_601_4");
    g_hdr_sync.kCSExtendedLinearBT2020 = nvmtl_dlsym_cfstr("kCGColorSpaceExtendedLinearITUR_2020");

    g_hdr_sync.kCADynamicRangeHighObj = nvmtl_dlsym_nsstr("CADynamicRangeHigh");
    g_hdr_sync.kCAGravityResizeObj = nvmtl_dlsym_nsstr("kCAGravityResize");
    g_hdr_sync.kCAGravityResizeAspectObj = nvmtl_dlsym_nsstr("kCAGravityResizeAspect");
    g_hdr_sync.kCAGravityResizeAspectFillObj = nvmtl_dlsym_nsstr("kCAGravityResizeAspectFill");
    g_hdr_sync.kAVGravityResizeAxis = nvmtl_dlsym_nsstr("AVLayerVideoGravityResize");
    g_hdr_sync.kAVGravityResizeAspect = nvmtl_dlsym_nsstr("AVLayerVideoGravityResizeAspect");
    g_hdr_sync.kAVGravityResizeAspectFill = nvmtl_dlsym_nsstr("AVLayerVideoGravityResizeAspectFill");

    g_hdr_sync.clsCAMetalLayer = objc_getClass("CAMetalLayer");
    g_hdr_sync.clsCATransaction = objc_getClass("CATransaction");
    g_hdr_sync.clsNSScreen = objc_getClass("NSScreen");
    g_hdr_sync.cachedHeadroom = 5.0f;

    if (!g_hdr_sync.CMSampleBufferGetImageBuffer ||
        !g_hdr_sync.CVPixelBufferGetIOSurface ||
        (!g_hdr_sync.CVBufferCopyAttachment && !g_hdr_sync.CVBufferGetAttachment) ||
        !g_hdr_sync.CGColorSpaceCreateWithName ||
        !g_hdr_sync.kTransferKey ||
        !g_hdr_sync.kCSExtendedLinearBT2020 ||
        !g_hdr_sync.clsCAMetalLayer ||
        !g_hdr_sync.clsCATransaction) {
        return NO;
    }
    g_hdr_sync.symsOK = 1;
    return YES;
}

static BOOL nvmtl_hdr_ensure_gpu_locked(void) {
    if (g_hdr_sync.pso && g_hdr_sync.queue && g_hdr_sync.device) return YES;
    if (g_hdr_sync.gpuFailed) return NO;
    if (!nvmtl_hdr_resolve_syms_locked()) { g_hdr_sync.gpuFailed = 1; return NO; }

    id<MTLDevice> dev = (id<MTLDevice>)gNVMTLMainDevice;
    if (!dev) dev = MTLCreateSystemDefaultDevice();
    if (!dev) { g_hdr_sync.gpuFailed = 1; return NO; }

    id<MTLCommandQueue> q = [dev newCommandQueue];
    if (!q) { g_hdr_sync.gpuFailed = 1; return NO; }

    NSError *err = nil;
    NSString *src = [NSString stringWithUTF8String:kNVMTLHDRSyncShaderSrc];
    id<MTLLibrary> lib = [dev newLibraryWithSource:src options:nil error:&err];
    if (!lib) {
        nvlog("chrome-hdr-sync: shader compile failed: %s", err ? err.localizedDescription.UTF8String : "?");
        g_hdr_sync.gpuFailed = 1;
        return NO;
    }
    id<MTLFunction> vf = [lib newFunctionWithName:@"nvmtl_hdr_vs"];
    id<MTLFunction> ff = [lib newFunctionWithName:@"nvmtl_hdr_fs"];
    if (!vf || !ff) { g_hdr_sync.gpuFailed = 1; return NO; }

    MTLRenderPipelineDescriptor *rpd = [MTLRenderPipelineDescriptor new];
    rpd.label = @"nvmtl.chrome.hdr.sync";
    rpd.vertexFunction = vf;
    rpd.fragmentFunction = ff;
    rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
    id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:rpd error:&err];
    if (!pso) {
        nvlog("chrome-hdr-sync: pipeline state failed: %s", err ? err.localizedDescription.UTF8String : "?");
        g_hdr_sync.gpuFailed = 1;
        return NO;
    }

    CGColorSpaceRef cs = g_hdr_sync.CGColorSpaceCreateWithName(g_hdr_sync.kCSExtendedLinearBT2020);
    if (!cs) { g_hdr_sync.gpuFailed = 1; return NO; }

    g_hdr_sync.device = dev;
    g_hdr_sync.queue = q;
    g_hdr_sync.pso = pso;
    g_hdr_sync.bt2020LinCS = cs;
    nvlog("chrome-hdr-sync: GPU pipeline ready on %s", dev.name.UTF8String);
    return YES;
}

static CFTypeRef nvmtl_hdr_copy_attachment(NVMTLCVBufferRef pb, IOSurfaceRef surf, CFStringRef key) {
    if (!key) return NULL;
    if (pb && g_hdr_sync.CVBufferCopyAttachment) {
        CFTypeRef v = g_hdr_sync.CVBufferCopyAttachment(pb, key, NULL);
        if (v) return v;
    } else if (pb && g_hdr_sync.CVBufferGetAttachment) {
        CFTypeRef v = g_hdr_sync.CVBufferGetAttachment(pb, key, NULL);
        if (v) return CFRetain(v);
    }
    if (surf) return IOSurfaceCopyValue(surf, key);
    return NULL;
}

static BOOL nvmtl_cfstr_eq(CFTypeRef a, CFStringRef b, const char *litFallback) {
    if (!a || CFGetTypeID(a) != CFStringGetTypeID()) return NO;
    if (b && CFEqual(a, b)) return YES;
    if (litFallback) {
        CFStringRef lit = CFStringCreateWithCStringNoCopy(NULL, litFallback, kCFStringEncodingASCII, kCFAllocatorNull);
        BOOL eq = lit ? CFEqual(a, lit) : NO;
        if (lit) CFRelease(lit);
        return eq;
    }
    return NO;
}

static float nvmtl_hdr_query_headroom_locked(void) {
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (g_hdr_sync.lastHeadroomNs && (now - g_hdr_sync.lastHeadroomNs) < 2000000000ull)
        return g_hdr_sync.cachedHeadroom;
    g_hdr_sync.lastHeadroomNs = now;
    if (g_hdr_sync.clsNSScreen && [g_hdr_sync.clsNSScreen respondsToSelector:@selector(mainScreen)]) {
        id scr = [g_hdr_sync.clsNSScreen mainScreen];
        if (scr && [scr respondsToSelector:@selector(maximumExtendedDynamicRangeColorComponentValue)]) {
            double hr = [scr maximumExtendedDynamicRangeColorComponentValue];
            if (hr >= 1.0 && hr < 64.0) g_hdr_sync.cachedHeadroom = (float)hr;
        }
    }
    return g_hdr_sync.cachedHeadroom;
}

static void nvmtl_hdr_fill_uniforms(nvmtl_hdr_sync_uniforms *u, uint32_t trfnId, BOOL fullRange,
                                    CFTypeRef matrixAtt, CFTypeRef primAtt, float headroom) {
    memset(u, 0, sizeof(*u));
    u->trfnId = trfnId;
    u->headroom = headroom;

    // 1. YCbCr -> non-linear R'G'B' (matches Chromium gfx::ColorSpace::GetTransferMatrix(10)^-1 * GetRangeAdjustMatrix(10))
    float kr = 0.2627f, kb = 0.0593f;   // ITU-R BT.2020 NCL default for HDR
    if (nvmtl_cfstr_eq(matrixAtt, g_hdr_sync.kMatrixBT709, "ITU_R_709_2")) {
        kr = 0.2126f; kb = 0.0722f;
    } else if (nvmtl_cfstr_eq(matrixAtt, g_hdr_sync.kMatrixBT601, "ITU_R_601_4")) {
        kr = 0.2990f; kb = 0.1140f;
    }
    const float kg = 1.0f - kr - kb;
    const float c_rv = 2.0f * (1.0f - kr);
    const float c_bu = 2.0f * (1.0f - kb);
    const float c_gu = -2.0f * kb * (1.0f - kb) / kg;
    const float c_gv = -2.0f * kr * (1.0f - kr) / kg;

    const float sy  = fullRange ? 1.0f : (1023.0f / 876.0f);
    const float by  = fullRange ? 0.0f : (-64.0f / 876.0f);
    const float suv = fullRange ? 1.0f : (1023.0f / 896.0f);
    const float buv = fullRange ? (-512.0f / 1023.0f) : (-512.0f / 896.0f);

    u->yuvRow0[0] = sy; u->yuvRow0[1] = 0.0f;       u->yuvRow0[2] = suv * c_rv; u->yuvRow0[3] = by + buv * c_rv;
    u->yuvRow1[0] = sy; u->yuvRow1[1] = suv * c_gu; u->yuvRow1[2] = suv * c_gv; u->yuvRow1[3] = by + buv * (c_gu + c_gv);
    u->yuvRow2[0] = sy; u->yuvRow2[1] = suv * c_bu; u->yuvRow2[2] = 0.0f;       u->yuvRow2[3] = by + buv * c_bu;

    // 2. Linear source primaries -> Linear ITU-R BT.2020 (D65)
    if (nvmtl_cfstr_eq(primAtt, g_hdr_sync.kPrimariesP3D65, "P3_D65")) {
        u->primRow0[0] = 0.753833f; u->primRow0[1] = 0.198597f; u->primRow0[2] = 0.047570f;
        u->primRow1[0] = 0.045744f; u->primRow1[1] = 0.941777f; u->primRow1[2] = 0.012479f;
        u->primRow2[0] = -0.001210f; u->primRow2[1] = 0.017602f; u->primRow2[2] = 0.983608f;
    } else if (nvmtl_cfstr_eq(primAtt, g_hdr_sync.kPrimariesBT709, "ITU_R_709_2")) {
        u->primRow0[0] = 0.627404f; u->primRow0[1] = 0.329283f; u->primRow0[2] = 0.043313f;
        u->primRow1[0] = 0.069097f; u->primRow1[1] = 0.919540f; u->primRow1[2] = 0.011362f;
        u->primRow2[0] = 0.016391f; u->primRow2[1] = 0.088013f; u->primRow2[2] = 0.895595f;
    } else {
        u->primRow0[0] = 1.0f;
        u->primRow1[1] = 1.0f;
        u->primRow2[2] = 1.0f;
    }
}

static inline void nvmtl_catx_begin_no_anim(void) {
    if (!g_hdr_sync.clsCATransaction) return;
    [(Class)g_hdr_sync.clsCATransaction begin];
    [(Class)g_hdr_sync.clsCATransaction setDisableActions:YES];
}

static inline void nvmtl_catx_commit(void) {
    if (!g_hdr_sync.clsCATransaction) return;
    [(Class)g_hdr_sync.clsCATransaction commit];
}

static void nvmtl_hdr_sync_sublayer_geometry(CALayer *avLayer, CAMetalLayer *metalLayer) {
    if (!avLayer || !metalLayer) return;
    CGRect b = avLayer.bounds;
    CGFloat sc = avLayer.contentsScale;
    metalLayer.position = CGPointMake(0.0, 0.0);
    metalLayer.bounds = CGRectMake(0, 0, b.size.width, b.size.height);
    if (sc > 0.0) metalLayer.contentsScale = sc;

    if ([avLayer respondsToSelector:@selector(videoGravity)]) {
        NSString *vg = [avLayer videoGravity];
        NSString *cg = g_hdr_sync.kCAGravityResizeObj;
        if (vg && g_hdr_sync.kAVGravityResizeAspect && [vg isEqualToString:g_hdr_sync.kAVGravityResizeAspect])
            cg = g_hdr_sync.kCAGravityResizeAspectObj;
        else if (vg && g_hdr_sync.kAVGravityResizeAspectFill && [vg isEqualToString:g_hdr_sync.kAVGravityResizeAspectFill])
            cg = g_hdr_sync.kCAGravityResizeAspectFillObj;
        if (cg) metalLayer.contentsGravity = cg;
    }
}

static void nvmtl_hdr_set_native_content_hidden(CALayer *avLayer, CALayer *keepLayer, BOOL hideNative) {
    NSArray<CALayer *> *subs = avLayer.sublayers;
    for (CALayer *sub in subs) {
        if (sub == keepLayer) continue;
        sub.hidden = hideNative;
    }
}

static void nvmtl_hdr_deactivate_layer(CALayer *avLayer) {
    if (!avLayer) return;
    NVMTLHDRLayerState *st = objc_getAssociatedObject(avLayer, &g_hdr_layer_state_key);
    if (!st || !st->_hdrActive) return;
    st->_hdrActive = NO;
    st->_lastSid = 0;
    if (st->_metalLayer) {
        nvmtl_catx_begin_no_anim();
        st->_metalLayer.hidden = YES;
        st->_metalLayer.contents = nil;
        nvmtl_hdr_set_native_content_hidden(avLayer, st->_metalLayer, NO);
        nvmtl_catx_commit();
    }
}

static void nvmtl_hdr_recycle_detached_layer(CALayer *avLayer) {
    if (!avLayer || avLayer.superlayer != nil) return;
    NVMTLHDRLayerState *st = objc_getAssociatedObject(avLayer, &g_hdr_layer_state_key);
    if (!st || !st->_metalLayer) return;
    CAMetalLayer *ml = st->_metalLayer;
    st->_metalLayer = nil;
    st->_hdrActive = NO;
    st->_lastSid = 0;
    st->_lastW = 0;
    st->_lastH = 0;
    nvmtl_catx_begin_no_anim();
    [ml removeFromSuperlayer];
    nvmtl_hdr_set_native_content_hidden(avLayer, nil, NO);
    nvmtl_catx_commit();
    nvmtl_hdr_pool_put(ml);
}

static BOOL nvmtl_hdr_try_present(CALayer *avLayer, NVMTLCMSampleBufferRef sb) {
    if (!avLayer || !sb) return NO;

    pthread_mutex_lock(&g_hdr_sync_lock);
    BOOL symsOK = nvmtl_hdr_resolve_syms_locked();
    pthread_mutex_unlock(&g_hdr_sync_lock);
    if (!symsOK) return NO;

    NVMTLCVBufferRef pb = g_hdr_sync.CMSampleBufferGetImageBuffer(sb);
    if (!pb) return NO;
    IOSurfaceRef surf = g_hdr_sync.CVPixelBufferGetIOSurface(pb);
    if (!surf) return NO;

    const uint32_t fcc = (uint32_t)IOSurfaceGetPixelFormat(surf);
    const size_t planes = IOSurfaceGetPlaneCount(surf);
    // Biplanar 10-bit 4:2:0 / 4:2:2 Video & Full Range: 'x420', 'xf20', 'x422', 'xf22'
    BOOL is10BitBiplanar = (planes == 2) &&
        (fcc == 0x78343230u || fcc == 0x78663230u || fcc == 0x78343232u || fcc == 0x78663232u);
    if (!is10BitBiplanar) {
        pthread_mutex_lock(&g_hdr_sync_lock);
        g_hdr_sync.sdrPassthrough++;
        pthread_mutex_unlock(&g_hdr_sync_lock);
        return NO;
    }
    const BOOL fullRange = (fcc == 0x78663230u || fcc == 0x78663232u);

    CFTypeRef tfAtt = nvmtl_hdr_copy_attachment(pb, surf, g_hdr_sync.kTransferKey);
    uint32_t trfnId = 0;
    if (nvmtl_cfstr_eq(tfAtt, g_hdr_sync.kTransferPQ, "SMPTE_ST_2084_PQ")) trfnId = 2;
    else if (nvmtl_cfstr_eq(tfAtt, g_hdr_sync.kTransferHLG, "ITU_R_2100_HLG")) trfnId = 3;
    if (tfAtt) CFRelease(tfAtt);

    if (trfnId == 0) {
        pthread_mutex_lock(&g_hdr_sync_lock);
        g_hdr_sync.sdrPassthrough++;
        pthread_mutex_unlock(&g_hdr_sync_lock);
        return NO;
    }

    const uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    id<MTLDevice> dev = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLRenderPipelineState> pso = nil;
    CGColorSpaceRef cs = NULL;
    float headroom = 5.0f;

    pthread_mutex_lock(&g_hdr_sync_lock);
    BOOL gpuOK = nvmtl_hdr_ensure_gpu_locked();
    if (gpuOK) {
        dev = g_hdr_sync.device;
        queue = g_hdr_sync.queue;
        pso = g_hdr_sync.pso;
        cs = g_hdr_sync.bt2020LinCS;
        if (trfnId == 3) headroom = nvmtl_hdr_query_headroom_locked();
    }
    pthread_mutex_unlock(&g_hdr_sync_lock);
    if (!gpuOK) return NO;

    const size_t w = IOSurfaceGetWidth(surf);
    const size_t h = IOSurfaceGetHeight(surf);
    const size_t w0 = IOSurfaceGetWidthOfPlane(surf, 0), h0 = IOSurfaceGetHeightOfPlane(surf, 0);
    const size_t w1 = IOSurfaceGetWidthOfPlane(surf, 1), h1 = IOSurfaceGetHeightOfPlane(surf, 1);
    if (!w || !h || !w0 || !h0 || !w1 || !h1) return NO;

    NVMTLHDRLayerState *st = objc_getAssociatedObject(avLayer, &g_hdr_layer_state_key);
    BOOL createdLayer = NO;
    if (!st) {
        st = [NVMTLHDRLayerState new];
        objc_setAssociatedObject(avLayer, &g_hdr_layer_state_key, st, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    }

    nvmtl_catx_begin_no_anim();
    if (!st->_metalLayer) {
        pthread_mutex_lock(&g_hdr_sync_lock);
        CAMetalLayer *ml = nvmtl_hdr_pool_take_locked();
        pthread_mutex_unlock(&g_hdr_sync_lock);
        if (ml) {
            CGSize ds = ml.drawableSize;
            st->_lastW = (size_t)ds.width;
            st->_lastH = (size_t)ds.height;
        } else {
            ml = (CAMetalLayer *)[[g_hdr_sync.clsCAMetalLayer alloc] init];
            if (!ml) { nvmtl_catx_commit(); return NO; }
            ml.device = dev;
            ml.pixelFormat = MTLPixelFormatRGBA16Float;
            ml.colorspace = cs;
            ml.wantsExtendedDynamicRangeContent = YES;
            if ([ml respondsToSelector:@selector(setEDRMetadata:)]) ml.EDRMetadata = nil;
            ml.presentsWithTransaction = YES;
            if ([ml respondsToSelector:@selector(setDisplaySyncEnabled:)]) ml.displaySyncEnabled = NO;
            ml.framebufferOnly = YES;
            ml.opaque = NO;
            ml.anchorPoint = CGPointMake(0.0, 0.0);
            ml.autoresizingMask = kCALayerWidthSizable | kCALayerHeightSizable;
            if ([ml respondsToSelector:@selector(setContentsHeadroom:)]) [ml setContentsHeadroom:16.0];
            if (g_hdr_sync.kCADynamicRangeHighObj && [ml respondsToSelector:@selector(setPreferredDynamicRange:)])
                [ml setPreferredDynamicRange:g_hdr_sync.kCADynamicRangeHighObj];
        }

        [avLayer addSublayer:ml];
        st->_metalLayer = ml;
        createdLayer = YES;
    }

    CAMetalLayer *ml = st->_metalLayer;
    nvmtl_hdr_sync_sublayer_geometry(avLayer, ml);
    if (st->_lastW != w || st->_lastH != h) {
        ml.drawableSize = CGSizeMake((CGFloat)w, (CGFloat)h);
        st->_lastW = w;
        st->_lastH = h;
    }
    if (!st->_hdrActive) {
        ml.hidden = NO;
        nvmtl_hdr_set_native_content_hidden(avLayer, ml, YES);
        st->_hdrActive = YES;
    }
    nvmtl_catx_commit();

    const uint32_t sid = (uint32_t)IOSurfaceGetID(surf);
    const uint32_t seed = IOSurfaceGetSeed(surf);
    if (!createdLayer && st->_lastSid == sid && st->_lastSeed == seed && st->_lastTrfn == trfnId) {
        return YES;
    }

    MTLTextureDescriptor *td0 = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR16Unorm width:w0 height:h0 mipmapped:NO];
    td0.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> tex0 = [dev newTextureWithDescriptor:td0 iosurface:surf plane:0];

    MTLTextureDescriptor *td1 = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRG16Unorm width:w1 height:h1 mipmapped:NO];
    td1.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> tex1 = tex0 ? [dev newTextureWithDescriptor:td1 iosurface:surf plane:1] : nil;
    if (!tex0 || !tex1) {
        nvmtl_hdr_deactivate_layer(avLayer);
        return NO;
    }

    id<CAMetalDrawable> drawable = [ml nextDrawable];
    if (!drawable) {
        nvmtl_hdr_deactivate_layer(avLayer);
        return NO;
    }
    id<MTLTexture> dstTex = drawable.texture;
    if (!dstTex) {
        nvmtl_hdr_deactivate_layer(avLayer);
        return NO;
    }

    CFTypeRef matAtt = nvmtl_hdr_copy_attachment(pb, surf, g_hdr_sync.kMatrixKey);
    CFTypeRef priAtt = nvmtl_hdr_copy_attachment(pb, surf, g_hdr_sync.kPrimariesKey);
    nvmtl_hdr_sync_uniforms uni;
    nvmtl_hdr_fill_uniforms(&uni, trfnId, fullRange, matAtt, priAtt, headroom);
    if (matAtt) CFRelease(matAtt);
    if (priAtt) CFRelease(priAtt);

    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = dstTex;
    rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;

    id<MTLCommandBuffer> cb = [queue commandBuffer];
    cb.label = @"nvmtl.chrome.hdr.sync";
    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
    [enc setRenderPipelineState:pso];
    [enc setFragmentTexture:tex0 atIndex:0];
    [enc setFragmentTexture:tex1 atIndex:1];
    [enc setFragmentBytes:&uni length:sizeof(uni) atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
    [enc endEncoding];

    [cb commit];
    [cb waitUntilScheduled];
    [drawable present];

    st->_lastSid = sid;
    st->_lastSeed = seed;
    st->_lastTrfn = trfnId;

    const uint64_t dt = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0;
    pthread_mutex_lock(&g_hdr_sync_lock);
    if (createdLayer) g_hdr_sync.hdrLayers++;
    uint64_t n = ++g_hdr_sync.hdrFrames;
    g_hdr_sync.totalRenderNs += dt;
    uint64_t nl = g_hdr_sync.hdrLayers, npool = g_hdr_sync.poolHits, nsdr = g_hdr_sync.sdrPassthrough, totNs = g_hdr_sync.totalRenderNs;
    pthread_mutex_unlock(&g_hdr_sync_lock);

    if (n == 1 || (n % 300) == 0) {
        nvlog_census("chrome-hdr-sync: %llu HDR frames synced (%llu layers, %llu pool hits, %llu SDR passthrough, avg %.0f us, %zux%zu trfn=%u)",
                     (unsigned long long)n, (unsigned long long)nl, (unsigned long long)npool, (unsigned long long)nsdr,
                     (double)totNs / (double)n / 1e3, w, h, trfnId);
    }
    return YES;
}

static NSMutableSet<NSString *> *g_hdr_hooked_renderer_classes;

static void nvmtl_hdr_hook_renderer_class(Class rcls) {
    if (!rcls) return;
    pthread_mutex_lock(&g_hdr_sync_lock);
    if (!g_hdr_hooked_renderer_classes) g_hdr_hooked_renderer_classes = [NSMutableSet new];
    NSString *cname = NSStringFromClass(rcls);
    if (!cname || [g_hdr_hooked_renderer_classes containsObject:cname]) {
        pthread_mutex_unlock(&g_hdr_sync_lock);
        return;
    }
    [g_hdr_hooked_renderer_classes addObject:cname];
    pthread_mutex_unlock(&g_hdr_sync_lock);

    SEL sEnq = sel_registerName("enqueueSampleBuffer:");
    Method mEnq = class_getInstanceMethod(rcls, sEnq);
    if (mEnq) {
        void (*origEnq)(id, SEL, NVMTLCMSampleBufferRef) = (void (*)(id, SEL, NVMTLCMSampleBufferRef))method_getImplementation(mEnq);
        IMP newEnq = imp_implementationWithBlock(^(id selfObj, NVMTLCMSampleBufferRef sb) {
            NVMTLHDRWeakLayerBox *box = objc_getAssociatedObject(selfObj, &g_hdr_owner_box_key);
            CALayer *avLayer = box ? box.layer : nil;
            if (avLayer && nvmtl_hdr_try_present(avLayer, sb)) return;
            if (avLayer) nvmtl_hdr_deactivate_layer(avLayer);
            origEnq(selfObj, sEnq, sb);
        });
        class_replaceMethod(rcls, sEnq, newEnq, method_getTypeEncoding(mEnq));
    }

    SEL sStatus = sel_registerName("status");
    Method mStatus = class_getInstanceMethod(rcls, sStatus);
    if (mStatus) {
        NSInteger (*origStatus)(id, SEL) = (NSInteger (*)(id, SEL))method_getImplementation(mStatus);
        IMP newStatus = imp_implementationWithBlock(^NSInteger(id selfObj) {
            NVMTLHDRWeakLayerBox *box = objc_getAssociatedObject(selfObj, &g_hdr_owner_box_key);
            CALayer *avLayer = box ? box.layer : nil;
            if (avLayer) {
                NVMTLHDRLayerState *st = objc_getAssociatedObject(avLayer, &g_hdr_layer_state_key);
                if (st && st->_hdrActive) return 1; // AVQueuedSampleBufferRenderingStatusRendering
            }
            return origStatus(selfObj, sStatus);
        });
        class_replaceMethod(rcls, sStatus, newStatus, method_getTypeEncoding(mStatus));
    }

    SEL sErr = sel_registerName("error");
    Method mErr = class_getInstanceMethod(rcls, sErr);
    if (mErr) {
        id (*origErr)(id, SEL) = (id (*)(id, SEL))method_getImplementation(mErr);
        IMP newErr = imp_implementationWithBlock(^id(id selfObj) {
            NVMTLHDRWeakLayerBox *box = objc_getAssociatedObject(selfObj, &g_hdr_owner_box_key);
            CALayer *avLayer = box ? box.layer : nil;
            if (avLayer) {
                NVMTLHDRLayerState *st = objc_getAssociatedObject(avLayer, &g_hdr_layer_state_key);
                if (st && st->_hdrActive) return nil;
            }
            return origErr(selfObj, sErr);
        });
        class_replaceMethod(rcls, sErr, newErr, method_getTypeEncoding(mErr));
    }

    SEL sFlushRm = sel_registerName("flushAndRemoveImage");
    Method mFlushRm = class_getInstanceMethod(rcls, sFlushRm);
    if (mFlushRm) {
        void (*origFlushRm)(id, SEL) = (void (*)(id, SEL))method_getImplementation(mFlushRm);
        IMP newFlushRm = imp_implementationWithBlock(^(id selfObj) {
            NVMTLHDRWeakLayerBox *box = objc_getAssociatedObject(selfObj, &g_hdr_owner_box_key);
            CALayer *avLayer = box ? box.layer : nil;
            if (avLayer) nvmtl_hdr_deactivate_layer(avLayer);
            origFlushRm(selfObj, sFlushRm);
        });
        class_replaceMethod(rcls, sFlushRm, newFlushRm, method_getTypeEncoding(mFlushRm));
    }

    SEL sFlushComp = sel_registerName("flushWithRemovalOfDisplayedImage:completionHandler:");
    Method mFlushComp = class_getInstanceMethod(rcls, sFlushComp);
    if (mFlushComp) {
        void (*origFlushComp)(id, SEL, BOOL, void (^)(void)) = (void (*)(id, SEL, BOOL, void (^)(void)))method_getImplementation(mFlushComp);
        IMP newFlushComp = imp_implementationWithBlock(^(id selfObj, BOOL rem, void (^handler)(void)) {
            if (rem) {
                NVMTLHDRWeakLayerBox *box = objc_getAssociatedObject(selfObj, &g_hdr_owner_box_key);
                CALayer *avLayer = box ? box.layer : nil;
                if (avLayer) nvmtl_hdr_deactivate_layer(avLayer);
            }
            origFlushComp(selfObj, sFlushComp, rem, handler);
        });
        class_replaceMethod(rcls, sFlushComp, newFlushComp, method_getTypeEncoding(mFlushComp));
    }
}

static void nvmtl_chrome_hdr_sync_install(void) {
    const char *opt = getenv("NVMTL_CHROME_HDR_SYNC");
    if (opt && !strcmp(opt, "0")) {
        static dispatch_once_t offOnce;
        dispatch_once(&offOnce, ^{
            syslog(LOG_NOTICE, "NullMoth: chrome-hdr-sync: disabled by NVMTL_CHROME_HDR_SYNC=0 in %s", getprogname() ?: "?");
        });
        return;
    }
    const BOOL forced = (opt && !strcmp(opt, "1"));
    if (!forced && !nvmtl_angle_chrome_family()) return;

    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        Class lcls = objc_getClass("AVSampleBufferDisplayLayer");
        if (!lcls) {
            dlopen("/System/Library/Frameworks/AVFoundation.framework/AVFoundation", RTLD_LAZY | RTLD_LOCAL);
            lcls = objc_getClass("AVSampleBufferDisplayLayer");
        }
        if (!lcls) return;

        // 1. -[AVSampleBufferDisplayLayer sampleBufferRenderer] -> link renderer back to owning layer via weak box
        SEL sSBR = sel_registerName("sampleBufferRenderer");
        Method mSBR = class_getInstanceMethod(lcls, sSBR);
        if (mSBR) {
            id (*origSBR)(id, SEL) = (id (*)(id, SEL))method_getImplementation(mSBR);
            IMP newSBR = imp_implementationWithBlock(^id(CALayer *selfLayer) {
                id ren = origSBR(selfLayer, sSBR);
                if (ren) {
                    NVMTLHDRWeakLayerBox *box = objc_getAssociatedObject(ren, &g_hdr_owner_box_key);
                    if (!box || box.layer != selfLayer) {
                        box = [NVMTLHDRWeakLayerBox new];
                        box.layer = selfLayer;
                        objc_setAssociatedObject(ren, &g_hdr_owner_box_key, box, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
                    }
                    if (ren != (id)selfLayer) nvmtl_hdr_hook_renderer_class(object_getClass(ren));
                }
                return ren;
            });
            class_replaceMethod(lcls, sSBR, newSBR, method_getTypeEncoding(mSBR));
        }

        // 2. Direct -[AVSampleBufferDisplayLayer enqueueSampleBuffer:], status, error, flushAndRemoveImage
        SEL sEnq = sel_registerName("enqueueSampleBuffer:");
        Method mEnq = class_getInstanceMethod(lcls, sEnq);
        if (mEnq) {
            void (*origEnq)(id, SEL, NVMTLCMSampleBufferRef) = (void (*)(id, SEL, NVMTLCMSampleBufferRef))method_getImplementation(mEnq);
            IMP newEnq = imp_implementationWithBlock(^(CALayer *selfLayer, NVMTLCMSampleBufferRef sb) {
                if (nvmtl_hdr_try_present(selfLayer, sb)) return;
                nvmtl_hdr_deactivate_layer(selfLayer);
                origEnq(selfLayer, sEnq, sb);
            });
            class_replaceMethod(lcls, sEnq, newEnq, method_getTypeEncoding(mEnq));
        }

        SEL sStatus = sel_registerName("status");
        Method mStatus = class_getInstanceMethod(lcls, sStatus);
        if (mStatus) {
            NSInteger (*origStatus)(id, SEL) = (NSInteger (*)(id, SEL))method_getImplementation(mStatus);
            IMP newStatus = imp_implementationWithBlock(^NSInteger(CALayer *selfLayer) {
                NVMTLHDRLayerState *st = objc_getAssociatedObject(selfLayer, &g_hdr_layer_state_key);
                if (st && st->_hdrActive) return 1;
                return origStatus(selfLayer, sStatus);
            });
            class_replaceMethod(lcls, sStatus, newStatus, method_getTypeEncoding(mStatus));
        }

        SEL sErr = sel_registerName("error");
        Method mErr = class_getInstanceMethod(lcls, sErr);
        if (mErr) {
            id (*origErr)(id, SEL) = (id (*)(id, SEL))method_getImplementation(mErr);
            IMP newErr = imp_implementationWithBlock(^id(CALayer *selfLayer) {
                NVMTLHDRLayerState *st = objc_getAssociatedObject(selfLayer, &g_hdr_layer_state_key);
                if (st && st->_hdrActive) return nil;
                return origErr(selfLayer, sErr);
            });
            class_replaceMethod(lcls, sErr, newErr, method_getTypeEncoding(mErr));
        }

        SEL sFlushRm = sel_registerName("flushAndRemoveImage");
        Method mFlushRm = class_getInstanceMethod(lcls, sFlushRm);
        if (mFlushRm) {
            void (*origFlushRm)(id, SEL) = (void (*)(id, SEL))method_getImplementation(mFlushRm);
            IMP newFlushRm = imp_implementationWithBlock(^(CALayer *selfLayer) {
                nvmtl_hdr_deactivate_layer(selfLayer);
                origFlushRm(selfLayer, sFlushRm);
            });
            class_replaceMethod(lcls, sFlushRm, newFlushRm, method_getTypeEncoding(mFlushRm));
        }

        // 3. Keep child CAMetalLayer bounds synced immediately when Chrome updates avLayer.bounds AFTER enqueueSampleBuffer:
        SEL sSetBounds = sel_registerName("setBounds:");
        Method mSetBounds = class_getInstanceMethod(lcls, sSetBounds);
        if (mSetBounds) {
            void (*origSetBounds)(id, SEL, CGRect) = (void (*)(id, SEL, CGRect))method_getImplementation(mSetBounds);
            IMP newSetBounds = imp_implementationWithBlock(^(CALayer *selfLayer, CGRect b) {
                origSetBounds(selfLayer, sSetBounds, b);
                NVMTLHDRLayerState *st = objc_getAssociatedObject(selfLayer, &g_hdr_layer_state_key);
                if (st && st->_metalLayer) {
                    nvmtl_catx_begin_no_anim();
                    nvmtl_hdr_sync_sublayer_geometry(selfLayer, st->_metalLayer);
                    nvmtl_catx_commit();
                }
            });
            class_replaceMethod(lcls, sSetBounds, newSetBounds, method_getTypeEncoding(mSetBounds));
        }

        SEL sLayout = sel_registerName("layoutSublayers");
        Method mLayout = class_getInstanceMethod(lcls, sLayout);
        if (mLayout) {
            void (*origLayout)(id, SEL) = (void (*)(id, SEL))method_getImplementation(mLayout);
            IMP newLayout = imp_implementationWithBlock(^(CALayer *selfLayer) {
                origLayout(selfLayer, sLayout);
                NVMTLHDRLayerState *st = objc_getAssociatedObject(selfLayer, &g_hdr_layer_state_key);
                if (st && st->_metalLayer) {
                    nvmtl_catx_begin_no_anim();
                    nvmtl_hdr_sync_sublayer_geometry(selfLayer, st->_metalLayer);
                    if (st->_hdrActive) nvmtl_hdr_set_native_content_hidden(selfLayer, st->_metalLayer, YES);
                    nvmtl_catx_commit();
                }
            });
            class_replaceMethod(lcls, sLayout, newLayout, method_getTypeEncoding(mLayout));
        }

        SEL sRmSuper = sel_registerName("removeFromSuperlayer");
        Method mRmSuper = class_getInstanceMethod(lcls, sRmSuper);
        if (mRmSuper) {
            void (*origRmSuper)(id, SEL) = (void (*)(id, SEL))method_getImplementation(mRmSuper);
            IMP newRmSuper = imp_implementationWithBlock(^(CALayer *selfLayer) {
                BOOL hadSuper = (selfLayer.superlayer != nil);
                origRmSuper(selfLayer, sRmSuper);
                if (hadSuper && selfLayer.superlayer == nil) {
                    nvmtl_hdr_recycle_detached_layer(selfLayer);
                }
            });
            class_replaceMethod(lcls, sRmSuper, newRmSuper, method_getTypeEncoding(mRmSuper));
        }

        syslog(LOG_NOTICE, "NullMoth: chrome-hdr-sync: armed in %s (%s; NVMTL_CHROME_HDR_SYNC=0 disables)",
               getprogname() ?: "?", forced ? "NVMTL_CHROME_HDR_SYNC=1" : "Chrome family");
        nvlog("chrome-hdr-sync: armed in %s", getprogname() ?: "?");
    });
}

#endif /* NVMTL_CHROME_HDR_SYNC_H */
