/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

#import <objc/runtime.h>

#import <os/lock.h>

#define NVMTL_RESID_SAMPLER (1ull << 63)
#define NVMTL_RESID_HEAP    (1ull << 62)

_Static_assert(sizeof(uintptr_t) == sizeof(uint64_t), "resource ID keys require 64-bit pointers");
// An argument buffer owned by a Managed buffer: its texture and sampler handles are read from the CPU copy and the
// embedded slots bound (default), or the slot is refused and cleared to the dummy as it was before the ray-tracing
// batch (NVMTL_EMBEDDED_MANAGED=0). One switch so a run can split the two.
static int nvmtl_embedded_managed_on(void)
{
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_EMBEDDED_MANAGED"); on = !(e && e[0] == '0');
        if (!on) nvlog("embedded: argument buffers owned by Managed buffers are REFUSED as before (NVMTL_EMBEDDED_MANAGED=0)"); }
    return on;
}
static NSMapTable *nvmtl_resid_map;
static os_unfair_lock nvmtl_resid_lock = OS_UNFAIR_LOCK_INIT;
static uint64_t nvmtl_resid_seq;

static uint64_t nvmtl_resid_assign(id resource, uint64_t tag, uint32_t heapSlot)
{
    if (!resource) return 0;
    os_unfair_lock_lock(&nvmtl_resid_lock);
    if (!nvmtl_resid_map) nvmtl_resid_map = [[NSMapTable alloc]
        initWithKeyOptions:NSPointerFunctionsOpaqueMemory | NSPointerFunctionsIntegerPersonality
        valueOptions:NSPointerFunctionsWeakMemory capacity:0];
    // A token without a slot keeps its low 17 bits zero: the translated shader masks a handle's low word to a heap slot
    // (BINDLESS_HEAP_SLOTS = 131072) with no way to tell the two apart, so a bare sequence number there made a kernel read
    // or write through another texture's slot, or a slot whose storage descriptor nobody had written. Slot 0 is the dummy.
    uint64_t token = heapSlot ? (NVMTL_RESID_HEAP | heapSlot) : (((++nvmtl_resid_seq) << 17) | tag);
    [nvmtl_resid_map setObject:resource forKey:(__bridge id)(void *)(uintptr_t)token];
    uint64_t censusIssued = 0; NSUInteger censusLive = 0; BOOL doCensus = ((nvmtl_resid_seq & 0xFFF) == 0);
    if (doCensus) { censusIssued = nvmtl_resid_seq & ~NVMTL_RESID_SAMPLER; censusLive = nvmtl_resid_map.count; }
    os_unfair_lock_unlock(&nvmtl_resid_lock);
    if (doCensus)
        nvlog("resid census: %llu handles issued, %lu still live in the table",
              (unsigned long long)censusIssued, (unsigned long)censusLive);
    return token;
}

static id nvmtl_resid_lookup(uint64_t token)
{
    if (!token) return nil;
    os_unfair_lock_lock(&nvmtl_resid_lock);
    id resource = [nvmtl_resid_map objectForKey:(__bridge id)(void *)(uintptr_t)token];
    os_unfair_lock_unlock(&nvmtl_resid_lock);
    return resource;
}

// The same slot carries the storage descriptor (heap binding 2) for a texture a kernel may write - a shader reaches a
// written texture only through this handle in memory.
// A texture that gets no slot is read by a shader as slot 0, the dummy (nvmtl_resid_assign): its reads come back black
// and its writes are lost. The first 8 are logged verbatim with the reason, then a census every 256, so a run shows
// the population instead of guessing it.
static void nvmtl_resid_no_slot(NVMTLTexture *x, const char *why)
{
    static _Atomic unsigned long long n; const unsigned long long k = atomic_fetch_add(&n, 1) + 1;
    if (k <= 8) nvlog("resid: NO SLOT #%llu for texture %p %ux%u type %lu pixelFormat %lu usage 0x%lx storage %lu mips %u stex %d - %s",
                     k, (__bridge void *)x, x->_i.w, x->_i.h, (unsigned long)x.textureType, (unsigned long)x->_fmt, (unsigned long)x->_usage,
                     (unsigned long)x.storageMode, x->_i.mips, x->_stex ? 1 : 0, why);
    else if ((k & 255) == 0) nvlog("resid: NO SLOT census - %llu textures so far read as the dummy (last: %s)", k, why);
}
uint64_t nvmtl_resid_for_texture(id t)
{
    NVMTLTexture *x = (NVMTLTexture *)t;
    // a texture buffer has no image view: its slot holds the buffer view in the texel bindings instead
    if (x->_tbView) {
        const uint32_t ts = nvmtl_vk_bindless_put_texel(x->_tbView, x->_tbStorage);
        if (!ts) nvmtl_resid_no_slot(x, "texture buffer: the heap has no texel bindings (NVMTL_NO_HEAP_STORAGE) or no buffer view");
        return nvmtl_resid_assign(t, 0, ts);
    }
    nvk_image *texImg = [x nvi];
    if (texImg && __builtin_expect(__atomic_load_n(&texImg->needs_zero_fill, __ATOMIC_ACQUIRE) != 0u, 0)) {
        nvmtl_vk_flush_zero_fill_deferred(texImg);
    }
    void *sample = [x nvsampleview];
    const uint32_t slot = nvmtl_vk_bindless_put(sample);
    if (slot) nvmtl_vk_bindless_put_storage(slot, x->_stex ? [x nvview] : NULL);
    else nvmtl_resid_no_slot(x, sample ? "heap full, or no heap in this process" : "the image has no sample view");
    return nvmtl_resid_assign(t, 0, slot);
}
// A sampler's gpuResourceID carries its bindless heap slot in the low 32 bits (what a shader reading an argument buffer
// indexes the sampler heap with) and a sequence number above them, so every sampler object keeps a unique token.
uint64_t nvmtl_resid_for_sampler(id s)
{
    const uint32_t slot = nvmtl_vk_bindless_sampler_slot(((NVMTLSamplerState *)s)->_s.s);
    if (!slot) return nvmtl_resid_assign(s, NVMTL_RESID_SAMPLER, 0);
    os_unfair_lock_lock(&nvmtl_resid_lock);
    if (!nvmtl_resid_map) nvmtl_resid_map = [[NSMapTable alloc]
        initWithKeyOptions:NSPointerFunctionsOpaqueMemory | NSPointerFunctionsIntegerPersonality
        valueOptions:NSPointerFunctionsWeakMemory capacity:0];
    const uint64_t token = NVMTL_RESID_SAMPLER | ((++nvmtl_resid_seq & 0x3fffffffull) << 32) | slot;
    [nvmtl_resid_map setObject:s forKey:(__bridge id)(void *)(uintptr_t)token];
    os_unfair_lock_unlock(&nvmtl_resid_lock);
    return token;
}
void nvmtl_resid_texture_gone(uint64_t token) { if (token & NVMTL_RESID_HEAP) nvmtl_vk_bindless_drop((uint32_t)(token & 0xffffffffu)); }
// For the fault report: the live texture object whose gpuResourceID carries this heap slot, or that none does.
int nvmtl_resid_describe_slot(uint32_t slot, char *out, size_t cap)
{
    id o = nvmtl_resid_lookup(NVMTL_RESID_HEAP | slot);
    if (!o) { snprintf(out, cap, "no live texture object holds slot %u", slot); return 0; }
    if ([o isKindOfClass:[NVMTLTexture class]]) {
        NVMTLTexture *t = o;
        if (t->_parent || t->_viewParent) {
            NVMTLTexture *p = t->_parent ? t->_parent : t->_viewParent; nvk_image *pi = [p nvi];
            snprintf(out, cap, "VIEW NVMTLTexture %p (mtl fmt %lu type %lu usage 0x%lx storage view %s own view %p swizzle view %p) of parent NVMTLTexture %p (%ux%u vkfmt %u image %p view %p \"%s\")",
                     (__bridge void *)t, (unsigned long)t->_fmt, (unsigned long)t.textureType, (unsigned long)t.usage, t->_stex ? "yes" : "no", t->_ownView, t->_swzView,
                     (__bridge void *)p, pi->w, pi->h, pi->fmt, pi->img, pi->view, p.label.UTF8String ?: "");
            return 1;
        }
        snprintf(out, cap, "NVMTLTexture %p %ux%u vkfmt %u mtl fmt %lu type %lu usage 0x%lx storage view %s image %p view %p \"%s\"", (__bridge void *)t, t->_i.w, t->_i.h, t->_i.fmt,
                 (unsigned long)t->_fmt, (unsigned long)t.textureType, (unsigned long)t.usage, t->_stex ? "yes" : "no", t->_i.img, t->_i.view, t.label.UTF8String ?: "");
        return 1;
    }
    snprintf(out, cap, "%s %p holds slot %u", object_getClassName(o), (__bridge void *)o, slot);
    return 1;
}

static NSUInteger nvmtl_ss_enum(NSDictionary *st, NSString *key, NSDictionary<NSString *, NSNumber *> *map, NSUInteger fallback, BOOL *bad)
{
    id v = st[key];
    if (![v isKindOfClass:[NSString class]]) return fallback;
    NSNumber *n = map[v];
    if (!n) { *bad = YES; nvlog("static sampler: %s = %s has no Metal equivalent here", key.UTF8String, [v UTF8String]); return fallback; }
    return n.unsignedIntegerValue;
}
typedef struct {
    uintptr_t devicePtr;
    uint8_t minFilter;
    uint8_t magFilter;
    uint8_t mipFilter;
    uint8_t addrS;
    uint8_t addrT;
    uint8_t addrR;
    uint8_t compareFn;
    uint8_t borderColor;
    uint8_t normalized;
    uint8_t maxAniso;
    uint8_t forceLinearOverride;
    uint8_t pad1;
    uint32_t lodMinBits;
    uint32_t lodMaxBits;
} nvmtl_static_sampler_pool_key;
static os_unfair_lock g_static_sampler_pool_lock = OS_UNFAIR_LOCK_INIT;
static NSMutableDictionary<NSData *, NVMTLSamplerState *> *g_static_sampler_pool;
#define NVMTL_STATIC_SAMPLER_POOL_MAX 512u
static id<MTLSamplerState> nvmtl_static_sampler_from(NSDictionary *st, id<MTLDevice> device, BOOL forceLinearOverride)
{
    NSDictionary *filt = @{ @"Nearest": @(MTLSamplerMinMagFilterNearest), @"Linear": @(MTLSamplerMinMagFilterLinear) };
    NSDictionary *mip = @{ @"None": @(MTLSamplerMipFilterNotMipmapped), @"Nearest": @(MTLSamplerMipFilterNearest),
                           @"Linear": @(MTLSamplerMipFilterLinear) };
    NSDictionary *addr = @{ @"ClampToEdge": @(MTLSamplerAddressModeClampToEdge), @"Repeat": @(MTLSamplerAddressModeRepeat),
                            @"MirroredRepeat": @(MTLSamplerAddressModeMirrorRepeat), @"MirrorRepeat": @(MTLSamplerAddressModeMirrorRepeat), @"ClampToZero": @(MTLSamplerAddressModeClampToZero),
                            @"ClampToBorder": @(MTLSamplerAddressModeClampToBorderColor),
                            @"MirrorClampToEdge": @(MTLSamplerAddressModeMirrorClampToEdge) };
    NSDictionary *cmp = @{ @"Never": @(MTLCompareFunctionNever), @"Less": @(MTLCompareFunctionLess), @"Equal": @(MTLCompareFunctionEqual),
                           @"LessEqual": @(MTLCompareFunctionLessEqual), @"Greater": @(MTLCompareFunctionGreater),
                           @"NotEqual": @(MTLCompareFunctionNotEqual), @"GreaterEqual": @(MTLCompareFunctionGreaterEqual),
                           @"Always": @(MTLCompareFunctionAlways), @"None": @(MTLCompareFunctionNever) };
    NSDictionary *border = @{ @"TransparentBlack": @(MTLSamplerBorderColorTransparentBlack), @"OpaqueBlack": @(MTLSamplerBorderColorOpaqueBlack),
                              @"OpaqueWhite": @(MTLSamplerBorderColorOpaqueWhite) };
    BOOL bad = NO;
    MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
    d.minFilter = (MTLSamplerMinMagFilter)nvmtl_ss_enum(st, @"min_filter", filt, MTLSamplerMinMagFilterNearest, &bad);
    d.magFilter = (MTLSamplerMinMagFilter)nvmtl_ss_enum(st, @"mag_filter", filt, MTLSamplerMinMagFilterNearest, &bad);
    d.mipFilter = (MTLSamplerMipFilter)nvmtl_ss_enum(st, @"mip_filter", mip, MTLSamplerMipFilterNotMipmapped, &bad);
    d.sAddressMode = (MTLSamplerAddressMode)nvmtl_ss_enum(st, @"address_mode_s", addr, MTLSamplerAddressModeClampToEdge, &bad);
    d.tAddressMode = (MTLSamplerAddressMode)nvmtl_ss_enum(st, @"address_mode_t", addr, MTLSamplerAddressModeClampToEdge, &bad);
    d.rAddressMode = (MTLSamplerAddressMode)nvmtl_ss_enum(st, @"address_mode_r", addr, MTLSamplerAddressModeClampToEdge, &bad);
    d.compareFunction = (MTLCompareFunction)nvmtl_ss_enum(st, @"compare_function", cmp, MTLCompareFunctionNever, &bad);
    const NSUInteger borderColor = nvmtl_ss_enum(st, @"border_color", border, MTLSamplerBorderColorTransparentBlack, &bad);
    if (@available(macOS 10.12, *)) d.borderColor = (MTLSamplerBorderColor)borderColor;   // samplers have no border colour before macOS 10.12
    d.normalizedCoordinates = ![st[@"coordinates"] isEqual:@"Pixel"];
    NSNumber *an = st[@"max_anisotropy"], *lo = st[@"lod_min_clamp"], *hi = st[@"lod_max_clamp"];
    if ([an isKindOfClass:[NSNumber class]]) d.maxAnisotropy = MAX(1u, an.unsignedIntegerValue);
    if ([lo isKindOfClass:[NSNumber class]]) d.lodMinClamp = lo.floatValue;
    if ([hi isKindOfClass:[NSNumber class]]) d.lodMaxClamp = hi.floatValue;
    if (bad || !device) return nil;
    nvmtl_static_sampler_pool_key poolKey;
    memset(&poolKey, 0, sizeof poolKey);
    poolKey.devicePtr = (uintptr_t)(__bridge void *)device;
    poolKey.minFilter = (uint8_t)d.minFilter;
    poolKey.magFilter = (uint8_t)d.magFilter;
    poolKey.mipFilter = (uint8_t)d.mipFilter;
    poolKey.addrS = (uint8_t)d.sAddressMode;
    poolKey.addrT = (uint8_t)d.tAddressMode;
    poolKey.addrR = (uint8_t)d.rAddressMode;
    poolKey.compareFn = (uint8_t)d.compareFunction;
    poolKey.borderColor = (uint8_t)borderColor;
    poolKey.normalized = d.normalizedCoordinates ? 1u : 0u;
    poolKey.maxAniso = (uint8_t)(d.maxAnisotropy > 255u ? 255u : d.maxAnisotropy);
    poolKey.forceLinearOverride = forceLinearOverride ? 1u : 0u;
    float lodMinNorm = d.lodMinClamp == 0.0f ? 0.0f : d.lodMinClamp;
    float lodMaxNorm = d.lodMaxClamp == 0.0f ? 0.0f : d.lodMaxClamp;
    memcpy(&poolKey.lodMinBits, &lodMinNorm, sizeof poolKey.lodMinBits);
    memcpy(&poolKey.lodMaxBits, &lodMaxNorm, sizeof poolKey.lodMaxBits);
    NSData *keyData = [NSData dataWithBytes:&poolKey length:sizeof poolKey];
    os_unfair_lock_lock(&g_static_sampler_pool_lock);
    NVMTLSamplerState *cachedSamp = g_static_sampler_pool[keyData];
    os_unfair_lock_unlock(&g_static_sampler_pool_lock);
    if (cachedSamp) return cachedSamp;
    id<MTLSamplerState> createdSamp = nil;
    if ([device isKindOfClass:[NVMTLDevice class]]) {
        createdSamp = [(NVMTLDevice *)device nvmtlNewSamplerStateWithDescriptor:d forceLinearOverride:forceLinearOverride];
    } else {
        createdSamp = [device newSamplerStateWithDescriptor:d];
    }
    if (createdSamp && [(id)createdSamp isKindOfClass:[NVMTLSamplerState class]]) {
        os_unfair_lock_lock(&g_static_sampler_pool_lock);
        if (!g_static_sampler_pool) g_static_sampler_pool = [NSMutableDictionary new];
        NVMTLSamplerState *existingSamp = g_static_sampler_pool[keyData];
        if (existingSamp) {
            os_unfair_lock_unlock(&g_static_sampler_pool_lock);
            return existingSamp;
        }
        if (g_static_sampler_pool.count < NVMTL_STATIC_SAMPLER_POOL_MAX) {
            NVMTLSamplerState *residentSamp = (NVMTLSamplerState *)createdSamp;
            g_static_sampler_pool[keyData] = residentSamp;
            __atomic_store_n(&residentSamp->_staticResident, YES, __ATOMIC_RELEASE);
        }
        os_unfair_lock_unlock(&g_static_sampler_pool_lock);
    }
    return createdSamp;
}
static const void *NVMTL_SSAMP_KEY = &NVMTL_SSAMP_KEY;
static const void *NVMTL_SSAMP_NEAREST_KEY = &NVMTL_SSAMP_NEAREST_KEY;
static BOOL nvmtl_fn_is_brim_nearest(NVMTLFunction *fn)
{
    if (!fn || nvmtl_ws_brim_linear_on()) return NO;
    NSString *funcName = fn->_fname;
    return funcName && [funcName hasPrefix:@"brim_"];
}
static NSArray<NSArray *> *nvmtl_static_samplers(NVMTLFunction *fn)
{
    NSArray *cached = objc_getAssociatedObject(fn, NVMTL_SSAMP_KEY);
    if (cached) return cached;
    NSMutableArray *out = [NSMutableArray new];
    @synchronized (fn) {
        cached = objc_getAssociatedObject(fn, NVMTL_SSAMP_KEY);
        if (cached) return cached;
        char e[512] = { 0 };
        // A function made from a library's cached SPIR-V can come without its AIR text; its library may still hold it.
        // Without reflection the constexpr samplers stay unbound and the draw samples with whatever sampler the slot
        // kept from an earlier draw (Liquid Glass read its blurred backdrop nearest-filtered, in 4-pixel blocks).
        NSString *air = fn->_air;
        if (!air.length && [fn->_lib isKindOfClass:[NVMTLLibrary class]] && fn->_fname)
            air = ((NVMTLLibrary *)fn->_lib)->_airs[fn->_fname];
        NSData *d = (air.length && fn->_stage.length && nvmtl_xlate_ready() && xlate_refl)
                  ? nvmtl_reflect_air_cached(fn, air, fn->_stage, e, sizeof e) : nil;
        if (!d) nvlog("static sampler: %s NOT reflected (AIR %lu B%s, stage '%s'%s%s) - its constexpr samplers stay unbound",
                      fn->_fname.UTF8String ?: "?", (unsigned long)air.length, fn->_air.length ? "" : air.length ? " from its library" : "",
                      fn->_stage.UTF8String ?: "", e[0] ? ": " : "", e);
        // r89: a reflection served from the cache is the same NSData for every function of that specialization (CMPhoto
        // makes one per wallpaper tile). Its samplers are made once and shared; the parse is shared through nvmtl_refl_parsed.
        id<MTLDevice> device = [fn device];
        const BOOL forceLinearOverride = nvmtl_fn_is_brim_nearest(fn) ? NO : YES;
        const void *sharedAssocKey = forceLinearOverride ? NVMTL_SSAMP_KEY : NVMTL_SSAMP_NEAREST_KEY;
        NSArray *shared = d ? objc_getAssociatedObject(d, sharedAssocKey) : nil;
        if (shared.count == 2 && shared[0] == (id)device) {
            objc_setAssociatedObject(fn, NVMTL_SSAMP_KEY, shared[1], OBJC_ASSOCIATION_RETAIN);
            return shared[1];
        }
        NSDictionary *refl = d ? nvmtl_refl_parsed(d) : nil;
        NSArray *all = [refl isKindOfClass:[NSDictionary class]] ? refl[@"bindings"] : nil;
        for (NSDictionary *b in [all isKindOfClass:[NSArray class]] ? all : @[]) {
            if (![b isKindOfClass:[NSDictionary class]] || ![b[@"kind"] isEqual:@"StaticSampler"]) continue;
            NSNumber *slot = b[@"metal_index"]; NSDictionary *st = b[@"static_sampler"];
            if (![slot isKindOfClass:[NSNumber class]] || ![st isKindOfClass:[NSDictionary class]]) continue;
            id<MTLSamplerState> sampState = nvmtl_static_sampler_from(st, device, forceLinearOverride);
            if (sampState) [out addObject:@[slot, sampState]];
            else nvlog("static sampler: %s slot %@ NOT created - it keeps the dummy sampler", fn->_fname.UTF8String, slot);
        }
        if (out.count && nvlog_verbose_on()) nvlog("static sampler: %s binds %lu constexpr sampler(s) with their own state", fn->_fname.UTF8String, (unsigned long)out.count);
        objc_setAssociatedObject(fn, NVMTL_SSAMP_KEY, out, OBJC_ASSOCIATION_RETAIN);
        if (d && device) objc_setAssociatedObject(d, sharedAssocKey, @[device, [out copy]], OBJC_ASSOCIATION_RETAIN);
    }
    return out;
}
static int nvmtl_static_samplers_on(void)
{
    static int on = -1;
    if (on < 0) { on = !getenv("NVMTL_NO_STATIC_SAMPLERS");
        if (nvlog_verbose_on()) nvlog("static sampler: constexpr samplers %s (NVMTL_NO_STATIC_SAMPLERS=%s)", on ? "bind their own state" : "keep the dummy sampler (OLD)",
              getenv("NVMTL_NO_STATIC_SAMPLERS") ?: "unset"); }
    return on;
}

@interface NVMTLEmbeddedPlan : NSObject {
@public
    BOOL wantSampler, storage;
    uint32_t slot;
    NSUInteger ownerIndex, fieldOffset;
    uint32_t dset, dbinding;
    NSString *bindingText;
}
@end
@implementation NVMTLEmbeddedPlan
@end
static char nvmtl_embedded_plan_key;
static BOOL nvmtl_spirv_declared(NSData *spv, uint64_t decl[2][8])
{
    memset(decl, 0, 2 * 8 * sizeof(uint64_t));
    const uint32_t *w = (const uint32_t *)spv.bytes; size_t n = spv.length / 4;
    if (!w || n < 5 || w[0] != 0x07230203u) return NO;
    uint32_t bound = w[3]; if (!bound || bound > (1u << 22)) return NO;
    int32_t *set = (int32_t *)malloc(bound * sizeof *set), *bind = (int32_t *)malloc(bound * sizeof *bind);
    if (!set || !bind) { free(set); free(bind); return NO; }
    for (uint32_t k = 0; k < bound; k++) { set[k] = -1; bind[k] = -1; }
    for (size_t i = 5; i < n; ) {
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffffu;
        if (!wc || i + wc > n) { free(set); free(bind); return NO; }
        if (op == 71 && wc >= 4 && w[i + 1] < bound) {
            if (w[i + 2] == 34) set[w[i + 1]] = (int32_t)w[i + 3]; else if (w[i + 2] == 33) bind[w[i + 1]] = (int32_t)w[i + 3];
        }
        i += wc;
    }
    for (uint32_t k = 0; k < bound; k++)
        if ((set[k] == 0 || set[k] == 1) && bind[k] >= 0 && bind[k] < 512) decl[set[k]][bind[k] >> 6] |= 1ull << (bind[k] & 63);
    free(set); free(bind); return YES;
}
static NSArray<NVMTLEmbeddedPlan *> *nvmtl_embedded_plan(NVMTLFunction *fn) {
    NSArray *cached = objc_getAssociatedObject(fn, &nvmtl_embedded_plan_key);
    if (cached) return cached;
    @synchronized(fn) {
        cached = objc_getAssociatedObject(fn, &nvmtl_embedded_plan_key);
        if (cached) return cached;
        NSMutableArray *plans = [NSMutableArray new];
        uint64_t decl[2][8]; const BOOL haveDecl = nvmtl_spirv_declared(fn->_spirv, decl); unsigned heapRouted = 0;
        for (NSDictionary *entry in nvmtl_embedded_bindings(fn)) {
            NSDictionary *src = entry[@"embedded_source"];
            NSNumber *slotNum = entry[@"metal_index"];
            if (![src isKindOfClass:[NSDictionary class]] || !slotNum) continue;
            NVMTLEmbeddedPlan *plan = [NVMTLEmbeddedPlan new];
            plan->wantSampler = [entry[@"kind"] isEqualToString:@"EmbeddedArgBufferSampler"];
            plan->storage = [entry[@"access"] isKindOfClass:[NSString class]] && [entry[@"access"] isEqualToString:@"Storage"];
            plan->slot = (uint32_t)slotNum.unsignedLongValue;
            plan->ownerIndex = [src[@"buffer_index"] unsignedLongValue];
            plan->fieldOffset = [src[@"field_offset"] unsignedLongValue];
            id binding = entry[@"descriptor"][@"binding"];
            plan->bindingText = binding ? [[binding description] copy] : @"(absent)";
            { id ds = entry[@"descriptor"][@"set"];
              plan->dset = [ds respondsToSelector:@selector(unsignedIntValue)] ? [ds unsignedIntValue] : 0;
              plan->dbinding = [binding respondsToSelector:@selector(unsignedIntValue)] ? [binding unsignedIntValue] : UINT32_MAX; }
            if (haveDecl && !plan->wantSampler && plan->dset < 2 && plan->dbinding < 512 &&
                !((decl[plan->dset][plan->dbinding >> 6] >> (plan->dbinding & 63)) & 1)) { heapRouted++; continue; }
            [plans addObject:plan];
        }
        { static _Atomic unsigned said; if (heapRouted && atomic_fetch_add(&said, 1) < 8)
            nvlog("tier2: %s reads %u argument-buffer texture(s) through the bindless heap; %lu field(s) still bound per draw",
                  fn->_fname.UTF8String, heapRouted, (unsigned long)plans.count); }
        cached = [plans copy];
        objc_setAssociatedObject(fn, &nvmtl_embedded_plan_key, cached, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        return cached;
    }
}

#define NVMTL_STATIC_SIG_EMPTY 1ull
#define NVMTL_STATIC_SIG_BUCKETS 256u
#define NVMTL_STATIC_SIG_MAX_ENTRIES 2048u
typedef struct nvmtl_static_sig_entry {
    uint64_t sigHash;
    uint32_t keepMask;
    uint32_t sampCount;
    uint32_t residentMask;
    uint32_t slotIndex[32];
    NVMTLSamplerState * __unsafe_unretained sampObj[32];
    void *vkSampler[32];
    struct nvmtl_static_sig_entry *next;
} nvmtl_static_sig_entry;
static const uint8_t g_static_empty_token = 1u;
static nvmtl_static_sig_entry *g_static_sig_buckets[NVMTL_STATIC_SIG_BUCKETS];
static uint32_t g_static_sig_entry_count;
static inline uint64_t nvmtl_static_hash_mix(uint64_t state, uint64_t value) {
    state ^= value + 0x9e3779b97f4a7c15ull + (state << 6) + (state >> 2);
    return state;
}
static const nvmtl_static_sig_entry *nvmtl_static_sig_intern_locked(const nvmtl_static_sig_entry *candidate, BOOL allResident, nvmtl_static_sig_entry *fallbackSlot) {
    if (!allResident) return fallbackSlot;
    const uint32_t bucketIdx = (uint32_t)(candidate->sigHash & (NVMTL_STATIC_SIG_BUCKETS - 1u));
    for (nvmtl_static_sig_entry *entry = g_static_sig_buckets[bucketIdx]; entry; entry = entry->next) {
        if (entry->sigHash == candidate->sigHash &&
            entry->keepMask == candidate->keepMask &&
            entry->sampCount == candidate->sampCount &&
            entry->residentMask == candidate->residentMask &&
            memcmp(entry->slotIndex, candidate->slotIndex, candidate->sampCount * sizeof(uint32_t)) == 0 &&
            memcmp(entry->vkSampler, candidate->vkSampler, candidate->sampCount * sizeof(void *)) == 0) {
            return entry;
        }
    }
    if (g_static_sig_entry_count >= NVMTL_STATIC_SIG_MAX_ENTRIES) return fallbackSlot;
    nvmtl_static_sig_entry *allocated = (nvmtl_static_sig_entry *)calloc(1, sizeof(*allocated));
    if (!allocated) return fallbackSlot;
    *allocated = *candidate;
    allocated->next = g_static_sig_buckets[bucketIdx];
    g_static_sig_buckets[bucketIdx] = allocated;
    g_static_sig_entry_count++;
    return allocated;
}
@interface NVMTLStaticBind : NSObject {
@public
    NSArray *_statics; NSArray<NVMTLEmbeddedPlan *> *_embedded;
    uint32_t _count, _keep, _embeddedCount, _residentMask, _slot[32];
    NVMTLSamplerState *__unsafe_unretained _samp[32];
    nvmtl_static_sig_entry _inlineSig;
}
@end
@implementation NVMTLStaticBind
@end
static os_unfair_lock g_static_bind_lock = OS_UNFAIR_LOCK_INIT;
__attribute__((noinline))
static void *nvmtl_static_bind_build(__unsafe_unretained NVMTLFunction *fn) {
    NVMTLStaticBind *built = [NVMTLStaticBind new];
    built->_statics = nvmtl_static_samplers_on() ? nvmtl_static_samplers(fn) : nil;
    NSArray<NVMTLEmbeddedPlan *> *embeddedPlan = nvmtl_embedded_plan(fn);
    built->_embeddedCount = (uint32_t)embeddedPlan.count;
    built->_embedded = built->_embeddedCount ? embeddedPlan : nil;
    for (NSArray *pair in built->_statics) {
        uint32_t slotIdx = [pair[0] unsignedIntValue];
        if (slotIdx < 32u) built->_keep |= 1u << slotIdx;
        if (built->_count < 32u) {
            NVMTLSamplerState * __unsafe_unretained sampState = pair[1];
            const uint32_t entryPos = built->_count;
            built->_slot[entryPos] = slotIdx;
            built->_samp[entryPos] = sampState;
            if (sampState && __atomic_load_n(&sampState->_staticResident, __ATOMIC_ACQUIRE)) {
                built->_residentMask |= 1u << entryPos;
            }
            built->_count++;
        }
    }
    for (uint32_t outerIdx = 1u; outerIdx < built->_count; outerIdx++) {
        const uint32_t curSlot = built->_slot[outerIdx];
        NVMTLSamplerState * __unsafe_unretained curSamp = built->_samp[outerIdx];
        const BOOL curResident = ((built->_residentMask >> outerIdx) & 1u) != 0u;
        uint32_t innerIdx = outerIdx;
        while (innerIdx > 0u && built->_slot[innerIdx - 1u] > curSlot) {
            built->_slot[innerIdx] = built->_slot[innerIdx - 1u];
            built->_samp[innerIdx] = built->_samp[innerIdx - 1u];
            if ((built->_residentMask >> (innerIdx - 1u)) & 1u) built->_residentMask |= (1u << innerIdx);
            else built->_residentMask &= ~(1u << innerIdx);
            innerIdx--;
        }
        built->_slot[innerIdx] = curSlot;
        built->_samp[innerIdx] = curSamp;
        if (curResident) built->_residentMask |= (1u << innerIdx);
        else built->_residentMask &= ~(1u << innerIdx);
    }
    for (NVMTLEmbeddedPlan *plan in built->_embedded) {
        if (plan->wantSampler && plan->slot < 32u) built->_keep |= 1u << plan->slot;
    }
    uint64_t computedSig = 0ull;
    BOOL allResident = NO;
    if (built->_embeddedCount == 0u) {
        if (built->_count == 0u) {
            computedSig = NVMTL_STATIC_SIG_EMPTY;
        } else {
            const uint32_t fullMask = (built->_count == 32u) ? ~0u : ((1u << built->_count) - 1u);
            allResident = (built->_residentMask == fullMask);
            built->_inlineSig.keepMask = built->_keep;
            built->_inlineSig.sampCount = built->_count;
            built->_inlineSig.residentMask = built->_residentMask;
            uint64_t hashVal = 0xcbf29ce484222325ull;
            hashVal = nvmtl_static_hash_mix(hashVal, ((uint64_t)built->_keep << 32) | (uint64_t)built->_count);
            for (uint32_t idx = 0u; idx < built->_count; idx++) {
                built->_inlineSig.slotIndex[idx] = built->_slot[idx];
                built->_inlineSig.sampObj[idx] = built->_samp[idx];
                built->_inlineSig.vkSampler[idx] = built->_samp[idx] ? built->_samp[idx]->_s.s : NULL;
                hashVal = nvmtl_static_hash_mix(hashVal, ((uint64_t)built->_slot[idx] << 32) ^ (uint64_t)(uintptr_t)built->_inlineSig.vkSampler[idx]);
                if (!((built->_residentMask >> idx) & 1u)) {
                    hashVal = nvmtl_static_hash_mix(hashVal, (uint64_t)(uintptr_t)(__bridge void *)built->_samp[idx]);
                }
            }
            if (hashVal == 0ull || hashVal == NVMTL_STATIC_SIG_EMPTY) hashVal = 0x517cc1b727220a95ull;
            built->_inlineSig.sigHash = hashVal;
            computedSig = hashVal;
        }
    }
    os_unfair_lock_lock(&g_static_bind_lock);
    void *cached = fn->_staticBindPtr;
    if (!cached) {
        const void *resolvedToken = NULL;
        if (built->_embeddedCount == 0u) {
            if (built->_count == 0u) {
                resolvedToken = &g_static_empty_token;
            } else {
                resolvedToken = nvmtl_static_sig_intern_locked(&built->_inlineSig, allResident, &built->_inlineSig);
            }
        }
        fn->_staticBind = built;
        fn->_hasEmbedded = built->_embeddedCount ? 1u : 0u;
        fn->_staticCount = (uint16_t)built->_count;
        fn->_staticKeep = built->_keep;
        fn->_staticSig = computedSig;
        fn->_staticToken = resolvedToken;
        cached = (__bridge void *)built;
        __atomic_store_n(&fn->_staticBindPtr, cached, __ATOMIC_RELEASE);
        __atomic_store_n(&fn->_staticReady, 1u, __ATOMIC_RELEASE);
    }
    os_unfair_lock_unlock(&g_static_bind_lock);
    return cached;
}
static inline void *nvmtl_static_bind(__unsafe_unretained NVMTLFunction *fn) {
    void *cached = __atomic_load_n(&fn->_staticBindPtr, __ATOMIC_ACQUIRE);
    if (__builtin_expect(cached != NULL && __atomic_load_n(&fn->_staticReady, __ATOMIC_ACQUIRE) != 0u, 1)) return cached;
    return nvmtl_static_bind_build(fn);
}

static BOOL nvmtl_embedded_info_due(_Atomic uint64_t *counter) {
    uint64_t n = atomic_fetch_add_explicit(counter, 1, memory_order_relaxed) + 1;
    return n <= 8 || (n && !(n & (n - 1)));
}
static _Atomic uint64_t nvmtl_embedded_empty_count, nvmtl_embedded_bound_count;
static void nvmtl_clear_embedded_slot(NVMTLCommandBuffer *cb, uint32_t set, uint32_t slot, BOOL sampler) {
    if (sampler) nvmtl_vk_bind_parked_sampler(&cb->_c, set, slot, NULL);
    else {
        nvmtl_vk_bind_texture_view(&cb->_c, set, slot, NULL);
        if (set <= 1u && slot < 128u) {
            const uint32_t wordIdx = slot >> 6;
            const uint64_t slotBit = 1ull << (slot & 63u);
            if (cb->_stageStorageMask[set][wordIdx] & slotBit) {
                cb->_stageStorageMask[set][wordIdx] &= ~slotBit;
                nvmtl_vk_bind_storage_view(&cb->_c, set, slot, NULL);
            }
        } else {
            nvmtl_vk_bind_storage_view(&cb->_c, set, slot, NULL);
        }
    }
}
__attribute__((noinline))
static void nvmtl_bind_embedded_slow(__unsafe_unretained NVMTLCommandBuffer *cb, uint32_t set, __unsafe_unretained NVMTLFunction *fn, void *bindPtr, NVMTLBuffer *__strong const *bufAt, const NSUInteger *offAt)
{
    NVMTLStaticBind * __unsafe_unretained staticBind = (__bridge __unsafe_unretained NVMTLStaticBind *)bindPtr;
    NSArray<NVMTLEmbeddedPlan *> * __unsafe_unretained embedded = staticBind->_embedded;
    extern int nvmtl_vk_emb_same(nvk_cmdbuf *, uint32_t, const void *, const uint64_t *, uint32_t);
    extern void nvmtl_vk_emb_note(nvk_cmdbuf *, uint32_t, const void *, const uint64_t *, uint32_t);
    nvmtl_vk_parked_samplers_keep(&cb->_c, set, staticBind->_keep);
    for (uint32_t idx = 0; idx < staticBind->_count; idx++) {
        NVMTLSamplerState * __unsafe_unretained samp = staticBind->_samp[idx];
        if (!((staticBind->_residentMask >> idx) & 1u)) {
            nvmtl_retain_resource(cb, samp);
        }
        if (nvmtl_vk_bind_parked_sampler(&cb->_c, set, staticBind->_slot[idx], &samp->_s))
            nvlog("static sampler slot %u: bind FAILED", staticBind->_slot[idx]);
    }
    nvmtl_vk_static_note(&cb->_c, set, NULL);
    if (set <= 1u) {
        cb->_staticTokenBound[set] = NULL;
        cb->_staticParkedMask[set] = staticBind->_keep;
    }
    uint64_t embKey[480];
    uint32_t embCount = 0;
    BOOL embKeyed = (staticBind->_embeddedCount * 3u <= 480u) && bufAt && offAt;
    BOOL embSurf = NO;
    if (embKeyed) {
        for (NVMTLEmbeddedPlan *plan in embedded) {
            NVMTLBuffer *owner = plan->ownerIndex < NVMTL_NBUFAT ? bufAt[plan->ownerIndex] : nil;
            if (!owner) { embKeyed = NO; break; }
            NSUInteger base = offAt[plan->ownerIndex];
            size_t mapSize = owner->_b.size;
            const uint8_t *ownerCpu = (const uint8_t *)(nvmtl_embedded_managed_on() ? nvmtl_buf_cpu(owner) : owner->_b.map);
            if (!ownerCpu || base > mapSize || plan->fieldOffset > mapSize - base || sizeof(uint64_t) > mapSize - base - plan->fieldOffset) { embKeyed = NO; break; }
            uint64_t handleVal = 0;
            memcpy(&handleVal, ownerCpu + base + plan->fieldOffset, sizeof handleVal);
            embKey[embCount++] = (uint64_t)(uintptr_t)(__bridge void *)owner;
            embKey[embCount++] = base;
            embKey[embCount++] = handleVal;
        }
        if (embKeyed && nvmtl_vk_emb_same(&cb->_c, set, (__bridge void *)fn, embKey, embCount)) return;
    }

    for (NVMTLEmbeddedPlan *plan in embedded) {
        BOOL wantSampler = plan->wantSampler;
        const char *what = wantSampler ? "sampler" : "texture";
        uint32_t slot = plan->slot;
        NSUInteger ownerIndex = plan->ownerIndex;
        NSUInteger fieldOffset = plan->fieldOffset;

        NVMTLBuffer *owner = (bufAt && ownerIndex < NVMTL_NBUFAT) ? bufAt[ownerIndex] : nil;
        if (!owner) {
            nvlog("embedded %s slot %u: buffer(%lu) is not bound on this encoder — NOT BOUND",
                  what, slot, (unsigned long)ownerIndex);
            nvmtl_clear_embedded_slot(cb, set, slot, wantSampler); continue;
        }
        NSUInteger base = offAt ? offAt[ownerIndex] : 0;
        size_t mapSize = owner->_b.size;
        const uint8_t *ownerCpu = (const uint8_t *)(nvmtl_embedded_managed_on() ? nvmtl_buf_cpu(owner) : owner->_b.map);
        if (!ownerCpu || base > mapSize || fieldOffset > mapSize - base ||
            sizeof(uint64_t) > mapSize - base - fieldOffset) {
            nvlog("embedded %s slot %u: buffer(%lu) offset %lu+%lu does not fit its %zu-byte mapping — REFUSED",
                  what, slot, (unsigned long)ownerIndex, (unsigned long)base,
                  (unsigned long)fieldOffset, owner->_b.size);
            nvmtl_clear_embedded_slot(cb, set, slot, wantSampler); continue;
        }
        uint64_t handle = 0;
        memcpy(&handle, ownerCpu + base + fieldOffset, sizeof handle);
        if (!handle) {
            if (nvlog_verbose_on() && nvmtl_embedded_info_due(&nvmtl_embedded_empty_count))
                nvlog("embedded %s slot %u: buffer(%lu)+%lu holds a zero handle — binding cleared",
                      what, slot, (unsigned long)ownerIndex, (unsigned long)fieldOffset);
            nvmtl_clear_embedded_slot(cb, set, slot, wantSampler); continue;
        }
        id resource = nvmtl_resid_lookup(handle);
        if (!resource) {
            nvlog("embedded %s slot %u: handle 0x%llx resolves to nothing — released, or never ours; REFUSED",
                  what, slot, (unsigned long long)handle);
            nvmtl_clear_embedded_slot(cb, set, slot, wantSampler); continue;
        }
        if (wantSampler != ((handle & NVMTL_RESID_SAMPLER) != 0)) {
            nvlog("embedded slot %u: the field wants a %s but handle 0x%llx is the other kind — REFUSED",
                  slot, what, (unsigned long long)handle);
            nvmtl_clear_embedded_slot(cb, set, slot, wantSampler); continue;
        }
        if (nvlog_verbose_on() && nvmtl_embedded_info_due(&nvmtl_embedded_bound_count)) {
            const char *bindStr = plan->bindingText.UTF8String;
            nvlog("embedded %s slot %u -> module binding %s (buffer(%lu)+%lu, handle 0x%llx) BOUND",
                  what, slot, bindStr,
                  (unsigned long)ownerIndex, (unsigned long)fieldOffset, (unsigned long long)handle);
        }
        if (wantSampler) {
            NVMTLSamplerState *sampState = resource;
            nvmtl_retain_resource(cb, sampState);
            if (nvmtl_vk_bind_parked_sampler(&cb->_c, set, slot, &sampState->_s))
                nvlog("embedded sampler slot %u: bind FAILED", slot);
        } else {
            NVMTLTexture *texObj = resource;
            nvmtl_retain_resource(cb, texObj);
            nvmtl_surface_in_for_cb(cb, texObj);
            if (!texObj->_tbView) {
                nvk_image *texImg = [texObj nvi];
                if (texImg && __builtin_expect(__atomic_load_n(&texImg->needs_zero_fill, __ATOMIC_ACQUIRE) != 0u, 0)) {
                    nvmtl_vk_flush_zero_fill_cb(&cb->_c, texImg);
                }
            }
            NVMTLTexture *surfRoot = texObj->_parent ? texObj->_parent : texObj;
            if (surfRoot->_surf) embSurf = YES;
            if (nvmtl_vk_bind_texture_view(&cb->_c, set, slot, [texObj nvsampleview]))
                nvlog("embedded texture slot %u: bind FAILED", slot);
            void *storageView = nvmtl_storage_view_for(cb, texObj, plan->storage);
            if (storageView && !texObj->_stex) embSurf = YES;
            if (set <= 1u && slot < 128u) {
                const uint32_t wordIdx = slot >> 6;
                const uint64_t slotBit = 1ull << (slot & 63u);
                if (storageView) {
                    cb->_stageStorageMask[set][wordIdx] |= slotBit;
                    nvmtl_vk_bind_storage_view(&cb->_c, set, slot, storageView);
                } else if (cb->_stageStorageMask[set][wordIdx] & slotBit) {
                    cb->_stageStorageMask[set][wordIdx] &= ~slotBit;
                    nvmtl_vk_bind_storage_view(&cb->_c, set, slot, NULL);
                }
            } else if (storageView) {
                nvmtl_vk_bind_storage_view(&cb->_c, set, slot, storageView);
            }
        }
    }
    nvmtl_vk_emb_note(&cb->_c, set, (embKeyed && !embSurf) ? (__bridge void *)fn : NULL, embKey, embCount);
}
static void nvmtl_bind_static_apply(__unsafe_unretained NVMTLCommandBuffer *cb, uint32_t stageSet, const void *staticToken)
{
    if (!staticToken || staticToken == &g_static_empty_token) {
        if (cb->_staticParkedMask[stageSet] != 0u) {
            nvmtl_vk_parked_samplers_keep(&cb->_c, stageSet, 0u);
            nvmtl_vk_static_note(&cb->_c, stageSet, &g_static_empty_token);
            cb->_staticParkedMask[stageSet] = 0u;
        }
        cb->_staticTokenBound[stageSet] = &g_static_empty_token;
        return;
    }
    const nvmtl_static_sig_entry *sigEntry = (const nvmtl_static_sig_entry *)staticToken;
    if (__builtin_expect(nvmtl_vk_static_same(&cb->_c, stageSet, staticToken), 1)) {
        cb->_staticTokenBound[stageSet] = staticToken;
        cb->_staticParkedMask[stageSet] = sigEntry->keepMask;
        return;
    }
    nvmtl_vk_parked_samplers_keep(&cb->_c, stageSet, sigEntry->keepMask);
    BOOL bindFailed = NO;
    for (uint32_t idx = 0u; idx < sigEntry->sampCount; idx++) {
        NVMTLSamplerState * __unsafe_unretained samp = sigEntry->sampObj[idx];
        if (!((sigEntry->residentMask >> idx) & 1u)) {
            nvmtl_retain_resource(cb, samp);
        }
        if (nvmtl_vk_bind_parked_sampler(&cb->_c, stageSet, sigEntry->slotIndex[idx], &samp->_s)) {
            nvlog("static sampler slot %u: bind FAILED", sigEntry->slotIndex[idx]);
            bindFailed = YES;
        }
    }
    if (!bindFailed) {
        nvmtl_vk_static_note(&cb->_c, stageSet, staticToken);
        cb->_staticTokenBound[stageSet] = staticToken;
        cb->_staticParkedMask[stageSet] = sigEntry->keepMask;
    } else {
        nvmtl_vk_static_note(&cb->_c, stageSet, NULL);
        cb->_staticTokenBound[stageSet] = NULL;
        cb->_staticParkedMask[stageSet] |= sigEntry->keepMask;
    }
}
void nvmtl_pso_emb_prepare(__unsafe_unretained NVMTLRenderPipelineState *pipeState)
{
    if (!pipeState) return;
    if (__atomic_load_n(&pipeState->_embFlatReady, __ATOMIC_ACQUIRE)) return;
    NVMTLFunction * __unsafe_unretained vertFn = pipeState->_vfn;
    NVMTLFunction * __unsafe_unretained fragFn = pipeState->_ffn;
    if (!vertFn && pipeState->_descriptor) vertFn = (NVMTLFunction *)pipeState->_descriptor.vertexFunction;
    if (!fragFn && pipeState->_descriptor) fragFn = (NVMTLFunction *)pipeState->_descriptor.fragmentFunction;
    if (vertFn && !__atomic_load_n(&vertFn->_staticReady, __ATOMIC_ACQUIRE)) (void)nvmtl_static_bind(vertFn);
    if (fragFn && !__atomic_load_n(&fragFn->_staticReady, __ATOMIC_ACQUIRE)) (void)nvmtl_static_bind(fragFn);
    uint8_t flags = 0u;
    uint16_t counts[2] = { 0u, 0u };
    uint32_t keeps[2] = { 0u, 0u };
    uint64_t sigs[2] = { NVMTL_STATIC_SIG_EMPTY, NVMTL_STATIC_SIG_EMPTY };
    const void *tokens[2] = { &g_static_empty_token, &g_static_empty_token };
    if (vertFn) {
        if (vertFn->_hasEmbedded) flags |= NVMTL_EMB_FLAG_VERT_EMBED;
        else if (vertFn->_staticCount) flags |= NVMTL_EMB_FLAG_VERT_STATIC;
        counts[0] = vertFn->_staticCount;
        keeps[0] = vertFn->_staticKeep;
        sigs[0] = vertFn->_staticSig;
        tokens[0] = vertFn->_staticToken;
    }
    if (fragFn) {
        if (fragFn->_hasEmbedded) flags |= NVMTL_EMB_FLAG_FRAG_EMBED;
        else if (fragFn->_staticCount) flags |= NVMTL_EMB_FLAG_FRAG_STATIC;
        counts[1] = fragFn->_staticCount;
        keeps[1] = fragFn->_staticKeep;
        sigs[1] = fragFn->_staticSig;
        tokens[1] = fragFn->_staticToken;
    }
    os_unfair_lock_lock(&g_static_bind_lock);
    if (!pipeState->_embFlatReady) {
        pipeState->_embStageFlags = flags;
        pipeState->_embStaticCount[0] = counts[0];
        pipeState->_embStaticCount[1] = counts[1];
        pipeState->_embStaticKeep[0] = keeps[0];
        pipeState->_embStaticKeep[1] = keeps[1];
        pipeState->_embStaticSig[0] = sigs[0];
        pipeState->_embStaticSig[1] = sigs[1];
        pipeState->_embStaticToken[0] = tokens[0];
        pipeState->_embStaticToken[1] = tokens[1];
        __atomic_store_n(&pipeState->_embFlatReady, 1u, __ATOMIC_RELEASE);
    }
    os_unfair_lock_unlock(&g_static_bind_lock);
}
void nvmtl_bind_embedded_render(__unsafe_unretained NVMTLCommandBuffer *cb,
                                __unsafe_unretained NVMTLRenderPipelineState *pipeState,
                                NVMTLBuffer * __unsafe_unretained const *vbufAt,
                                const NSUInteger *vbufOff,
                                NVMTLBuffer * __unsafe_unretained const *fbufAt,
                                const NSUInteger *fbufOff)
{
    if (!cb || !pipeState) return;
    if (__builtin_expect(!__atomic_load_n(&pipeState->_embFlatReady, __ATOMIC_ACQUIRE), 0)) {
        nvmtl_pso_emb_prepare(pipeState);
    }
    const uint8_t stageFlags = pipeState->_embStageFlags;
    if (__builtin_expect((stageFlags & NVMTL_EMB_FLAG_VERT_EMBED) != 0u, 0)) {
        NVMTLFunction * __unsafe_unretained vertFn = pipeState->_vfn;
        if (!vertFn && pipeState->_descriptor) vertFn = (NVMTLFunction *)pipeState->_descriptor.vertexFunction;
        if (vertFn) {
            nvmtl_bind_embedded_slow(cb, 0u, vertFn, vertFn->_staticBindPtr,
                                     (NVMTLBuffer * __strong const *)(const void *)vbufAt, vbufOff);
        }
    } else if (stageFlags & NVMTL_EMB_FLAG_VERT_STATIC) {
        const void *vertToken = pipeState->_embStaticToken[0];
        if (cb->_staticTokenBound[0] != vertToken) {
            nvmtl_bind_static_apply(cb, 0u, vertToken);
        }
    } else if (cb->_staticParkedMask[0] != 0u) {
        nvmtl_bind_static_apply(cb, 0u, &g_static_empty_token);
    }
    if (__builtin_expect((stageFlags & NVMTL_EMB_FLAG_FRAG_EMBED) != 0u, 0)) {
        NVMTLFunction * __unsafe_unretained fragFn = pipeState->_ffn;
        if (!fragFn && pipeState->_descriptor) fragFn = (NVMTLFunction *)pipeState->_descriptor.fragmentFunction;
        if (fragFn) {
            nvmtl_bind_embedded_slow(cb, 1u, fragFn, fragFn->_staticBindPtr,
                                     (NVMTLBuffer * __strong const *)(const void *)fbufAt, fbufOff);
        }
    } else if (stageFlags & NVMTL_EMB_FLAG_FRAG_STATIC) {
        const void *fragToken = pipeState->_embStaticToken[1];
        if (cb->_staticTokenBound[1] != fragToken) {
            nvmtl_bind_static_apply(cb, 1u, fragToken);
        }
    } else if (cb->_staticParkedMask[1] != 0u) {
        nvmtl_bind_static_apply(cb, 1u, &g_static_empty_token);
    }
}
static BOOL nvmtl_embedded_fn_aliases_pass_col(__unsafe_unretained NVMTLFunction *fn,
                                               const nvk_pass *pass,
                                               NVMTLBuffer * __unsafe_unretained const *bufAt,
                                               const NSUInteger *offAt)
{
    if (!fn || !pass) return NO;
    if (!fn->_staticBindPtr) return NO;
    NVMTLStaticBind * __unsafe_unretained staticBind = (__bridge __unsafe_unretained NVMTLStaticBind *)fn->_staticBindPtr;
    NSArray<NVMTLEmbeddedPlan *> * __unsafe_unretained embedded = staticBind ? staticBind->_embedded : nil;
    if (!embedded || !embedded.count) return NO;
    for (NVMTLEmbeddedPlan *plan in embedded) {
        if (plan->wantSampler) continue;
        if (plan->storage) return YES;
        const NSUInteger ownerIndex = plan->ownerIndex;
        const NSUInteger fieldOffset = plan->fieldOffset;
        NVMTLBuffer * __unsafe_unretained owner = (bufAt && ownerIndex < NVMTL_NBUFAT) ? bufAt[ownerIndex] : nil;
        if (!owner) return YES;
        const NSUInteger base = offAt ? offAt[ownerIndex] : 0;
        const size_t mapSize = owner->_b.size;
        const uint8_t *ownerCpu = (const uint8_t *)(nvmtl_embedded_managed_on() ? nvmtl_buf_cpu(owner) : owner->_b.map);
        if (!ownerCpu || base > mapSize || fieldOffset > mapSize - base || sizeof(uint64_t) > mapSize - base - fieldOffset) {
            return YES;
        }
        uint64_t handle = 0;
        memcpy(&handle, ownerCpu + base + fieldOffset, sizeof handle);
        if (!handle) continue;
        if ((handle & NVMTL_RESID_SAMPLER) != 0) continue;
        id resource = nvmtl_resid_lookup(handle);
        if (!resource) return YES;
        NVMTLTexture * __unsafe_unretained texObj = (NVMTLTexture *)resource;
        nvk_image *texImg = [texObj nvi];
        if (!texImg || !texImg->img) continue;
        for (uint32_t colIdx = 0u; colIdx < NVMTL_NCOL; colIdx++) {
            const nvk_image *colImg = pass->col[colIdx];
            if (colImg && (colImg == texImg || colImg->img == texImg->img)) return YES;
        }
    }
    return NO;
}
BOOL nvmtl_embedded_aliases_pass_col(__unsafe_unretained NVMTLRenderPipelineState *pipeState,
                                     const nvk_pass *pass,
                                     NVMTLBuffer * __unsafe_unretained const *vbufAt,
                                     const NSUInteger *vbufOff,
                                     NVMTLBuffer * __unsafe_unretained const *fbufAt,
                                     const NSUInteger *fbufOff)
{
    if (!pipeState || !pass) return NO;
    if (__builtin_expect(!__atomic_load_n(&pipeState->_embFlatReady, __ATOMIC_ACQUIRE), 0)) {
        nvmtl_pso_emb_prepare(pipeState);
    }
    const uint8_t stageFlags = pipeState->_embStageFlags;
    if (__builtin_expect((stageFlags & (NVMTL_EMB_FLAG_VERT_EMBED | NVMTL_EMB_FLAG_FRAG_EMBED)) == 0u, 1)) {
        return NO;
    }
    if (stageFlags & NVMTL_EMB_FLAG_VERT_EMBED) {
        NVMTLFunction * __unsafe_unretained vertFn = pipeState->_vfn;
        if (!vertFn && pipeState->_descriptor) vertFn = (NVMTLFunction *)pipeState->_descriptor.vertexFunction;
        if (nvmtl_embedded_fn_aliases_pass_col(vertFn, pass, vbufAt, vbufOff)) return YES;
    }
    if (stageFlags & NVMTL_EMB_FLAG_FRAG_EMBED) {
        NVMTLFunction * __unsafe_unretained fragFn = pipeState->_ffn;
        if (!fragFn && pipeState->_descriptor) fragFn = (NVMTLFunction *)pipeState->_descriptor.fragmentFunction;
        if (nvmtl_embedded_fn_aliases_pass_col(fragFn, pass, fbufAt, fbufOff)) return YES;
    }
    return NO;
}
void nvmtl_bind_embedded(__unsafe_unretained NVMTLCommandBuffer *cb, uint32_t set, __unsafe_unretained NVMTLFunction *fn, NVMTLBuffer *__strong const *bufAt, const NSUInteger *offAt)
{
    if (!cb || !fn || set > 1u) return;
    if (__builtin_expect(!__atomic_load_n(&fn->_staticReady, __ATOMIC_ACQUIRE), 0)) {
        (void)nvmtl_static_bind(fn);
    }
    if (__builtin_expect(fn->_hasEmbedded != 0u, 0)) {
        nvmtl_bind_embedded_slow(cb, set, fn, fn->_staticBindPtr, bufAt, offAt);
        return;
    }
    const void *staticToken = fn->_staticToken;
    if (fn->_staticCount == 0u) {
        if (__builtin_expect(cb->_staticParkedMask[set] == 0u, 1)) return;
        nvmtl_bind_static_apply(cb, set, staticToken);
        return;
    }
    if (__builtin_expect(cb->_staticTokenBound[set] == staticToken, 1)) return;
    nvmtl_bind_static_apply(cb, set, staticToken);
}
__attribute__((noinline))
static void nvmtl_bind_embedded_enc_slow(__unsafe_unretained NVMTLCommandBuffer *cb, uint32_t set, __unsafe_unretained NVMTLFunction *fn, void *bindPtr, __unsafe_unretained NVMTLComputeCommandEncoder *enc)
{
    NVMTLBuffer *bufs[NVMTL_NBUFAT] = { nil };
    NSUInteger offs[NVMTL_NBUFAT] = { 0 };
    if (enc) {
        for (NSUInteger idx = 0; idx < NVMTL_NBUFAT; idx++) {
            if (enc->_baN[idx] && enc->_baObj[idx]) {
                bufs[idx] = enc->_baObj[idx];
                offs[idx] = enc->_baOff[idx];
            }
        }
    }
    nvmtl_bind_embedded_slow(cb, set, fn, bindPtr, bufs, offs);
}
void nvmtl_bind_embedded_enc(__unsafe_unretained NVMTLCommandBuffer *cb, uint32_t set, __unsafe_unretained NVMTLFunction *fn, __unsafe_unretained NVMTLComputeCommandEncoder *enc)
{
    if (!cb || !fn || set > 1u) return;
    if (__builtin_expect(!__atomic_load_n(&fn->_staticReady, __ATOMIC_ACQUIRE), 0)) {
        (void)nvmtl_static_bind(fn);
    }
    if (__builtin_expect(fn->_hasEmbedded != 0u, 0)) {
        nvmtl_bind_embedded_enc_slow(cb, set, fn, fn->_staticBindPtr, enc);
        return;
    }
    const void *staticToken = fn->_staticToken;
    if (fn->_staticCount == 0u) {
        if (__builtin_expect(cb->_staticParkedMask[set] == 0u, 1)) return;
        nvmtl_bind_static_apply(cb, set, staticToken);
        return;
    }
    if (__builtin_expect(cb->_staticTokenBound[set] == staticToken, 1)) return;
    nvmtl_bind_static_apply(cb, set, staticToken);
}
