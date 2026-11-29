#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <mach/mach_time.h>
#include <mach-o/dyld.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dlfcn.h>

#define STRIX_PLUGIN_DIR_CORETYPES \
    "/System/Library/CoreServices/CoreTypes.bundle/Contents/Library/PhxGPU/nvmtl"
#define STRIX_PLUGIN_DIR_LEGACY \
    "/Library/Video/Plug-Ins"
#define STRIX_DECODER_REL_PATH \
    "StrixVCNDecoder.bundle/Contents/MacOS/StrixVCNDecoder"
#define STRIX_ENCODER_REL_PATH \
    "StrixVCNEncoder.bundle/Contents/MacOS/StrixVCNEncoder"
#define STRIX_COREMEDIA_PATH \
    "/System/Library/Frameworks/CoreMedia.framework/CoreMedia"
#define STRIX_VIDEOTOOLBOX_PATH \
    "/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox"

static atomic_int g_cm_unlocked = 0;
static atomic_int g_cm_unlock_busy = 0;
static atomic_int g_codecs_registered = 0;
static atomic_int g_dyld_hook_installed = 0;
static int g_is_xpc_decode = 0;
static int g_is_apple_delegated = 0;

__attribute__((visibility("default"))) volatile int strix_vcnvt_reg_done = 0;
__attribute__((visibility("default"))) volatile int strix_vcnvt_cm_unlocked = 0;
__attribute__((visibility("default"))) volatile uint64_t strix_vcnvt_reg_us = 0;

static uint64_t strix_now_us(void) {
    static mach_timebase_info_data_t timebase_info;
    if (timebase_info.denom == 0) {
        mach_timebase_info(&timebase_info);
    }
    return (mach_absolute_time() * timebase_info.numer) / timebase_info.denom / 1000u;
}

static bool strix_is_sandboxed(void) {
    typedef int (*sandbox_check_fn)(pid_t, const char *, int, ...);
    static sandbox_check_fn check_fn = NULL;
    static dispatch_once_t once_token;
    dispatch_once(&once_token, ^{
        check_fn = (sandbox_check_fn)dlsym(RTLD_DEFAULT, "sandbox_check");
    });
    return check_fn ? (check_fn(getpid(), NULL, 0) != 0) : false;
}

static bool strix_is_ui_blacklisted(const char *proc_name) {
    if (!proc_name) {
        return true;
    }
    if (strcmp(proc_name, "WindowServer") == 0 ||
        strcmp(proc_name, "loginwindow") == 0 ||
        strcmp(proc_name, "Dock") == 0 ||
        strcmp(proc_name, "ControlCenter") == 0 ||
        strcmp(proc_name, "SystemUIServer") == 0 ||
        strncmp(proc_name, "Wallpaper", 9) == 0) {
        return true;
    }
    return false;
}

static bool strix_is_decode_xpc_service(const char *proc_name) {
    return proc_name != NULL && strncmp(proc_name, "VTDecoderXPCService", 19) == 0;
}

static bool strix_is_encode_xpc_service(const char *proc_name) {
    return proc_name != NULL && strncmp(proc_name, "VTEncoderXPCService", 19) == 0;
}

static bool strix_is_webkit_gpu(const char *proc_name) {
    return proc_name != NULL && strcmp(proc_name, "com.apple.WebKit.GPU") == 0;
}

static bool strix_is_apple_player_app(const char *proc_name) {
    if (getenv("STRIX_DELEGATE") != NULL) {
        return true;
    }
    if (!proc_name) {
        return false;
    }
    return strcmp(proc_name, "QuickTime Player") == 0 ||
           strcmp(proc_name, "Preview") == 0 ||
           strcmp(proc_name, "QuickLookUIService") == 0;
}

static bool strix_try_unlock_from_candidate(const uint8_t *candidate_ptr, void *cm_base) {
    Dl_info cand_info;
    if (!dladdr(candidate_ptr, &cand_info) || cand_info.dli_fbase != cm_base) {
        return false;
    }
    if (cand_info.dli_sname != NULL &&
        strstr(cand_info.dli_sname, "figRegistryAddResultItem") == NULL) {
        return false;
    }
    if (candidate_ptr[0] != 0x55 || candidate_ptr[1] != 0x48 ||
        candidate_ptr[2] != 0x89 || candidate_ptr[3] != 0xe5) {
        return false;
    }
    for (int scan_off = 192; scan_off <= 360; scan_off++) {
        if (candidate_ptr[scan_off] == 0xf6 && candidate_ptr[scan_off + 1] == 0x05 &&
            candidate_ptr[scan_off + 6] == 0x01 && candidate_ptr[scan_off + 7] == 0x0f &&
            candidate_ptr[scan_off + 8] == 0x84) {
            int32_t disp_flag = 0;
            memcpy(&disp_flag, candidate_ptr + scan_off + 2, sizeof(disp_flag));
            uint8_t *flag_ptr = (uint8_t *)(candidate_ptr + scan_off + 7 + disp_flag);
            Dl_info flag_info;
            if (dladdr(flag_ptr, &flag_info) && flag_info.dli_sname != NULL &&
                strstr(flag_info.dli_sname, "DisableRegistryCodesignValidation") == NULL) {
                continue;
            }
            *flag_ptr = 1;
            return true;
        }
    }
    return false;
}

static bool strix_unlock_coremedia_once(bool allow_load) {
    if (atomic_load_explicit(&g_cm_unlocked, memory_order_acquire) != 0) {
        return true;
    }
    if (atomic_exchange_explicit(&g_cm_unlock_busy, 1, memory_order_acq_rel) != 0) {
        return atomic_load_explicit(&g_cm_unlocked, memory_order_acquire) != 0;
    }
    int open_flags = allow_load ? RTLD_LAZY : (RTLD_LAZY | RTLD_NOLOAD);
    void *cm_handle = dlopen(STRIX_COREMEDIA_PATH, open_flags);
    bool unlocked = false;
    if (cm_handle) {
        uint8_t *fn_cfil = (uint8_t *)dlsym(cm_handle, "FigRegistryCopyFilteredItemList");
        Dl_info cm_info;
        if (fn_cfil && dladdr(fn_cfil, &cm_info) && cm_info.dli_fbase) {
            for (int scan_off = 128; scan_off <= 384; scan_off++) {
                if (fn_cfil[scan_off] == 0x48 && fn_cfil[scan_off + 1] == 0x8d &&
                    fn_cfil[scan_off + 2] == 0x35) {
                    int32_t rel_disp = 0;
                    memcpy(&rel_disp, fn_cfil + scan_off + 3, sizeof(rel_disp));
                    const uint8_t *cand_ptr = fn_cfil + scan_off + 7 + rel_disp;
                    if (strix_try_unlock_from_candidate(cand_ptr, cm_info.dli_fbase)) {
                        unlocked = true;
                        break;
                    }
                }
            }
        }
    }
    if (unlocked) {
        atomic_store_explicit(&g_cm_unlocked, 1, memory_order_release);
        strix_vcnvt_cm_unlocked = 1;
    }
    atomic_store_explicit(&g_cm_unlock_busy, 0, memory_order_release);
    return unlocked;
}

static void strix_dummy_decode_cb(
    void *refcon_ptr,
    void *frame_ref,
    int32_t status_code,
    uint32_t info_flags,
    void *image_buf,
    int64_t pts_val,
    int64_t pts_scale,
    int64_t pts_epoch,
    int64_t dur_val,
    int64_t dur_scale,
    int64_t dur_epoch
) {
    (void)refcon_ptr;
    (void)frame_ref;
    (void)status_code;
    (void)info_flags;
    (void)image_buf;
    (void)pts_val;
    (void)pts_scale;
    (void)pts_epoch;
    (void)dur_val;
    (void)dur_scale;
    (void)dur_epoch;
}

static void strix_prewarm_xpc_service_once_async(void) {
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        void *vt_handle = dlopen(STRIX_VIDEOTOOLBOX_PATH, RTLD_LAZY);
        void *cm_handle = dlopen(STRIX_COREMEDIA_PATH, RTLD_LAZY);
        if (!vt_handle || !cm_handle) {
            return;
        }
        typedef int32_t (*CMVideoFmtCreateFn)(CFAllocatorRef, uint32_t, int32_t, int32_t, CFDictionaryRef, CFTypeRef *);
        typedef int32_t (*VTSessCreateFn)(CFAllocatorRef, CFTypeRef, CFDictionaryRef, CFDictionaryRef, const void *, CFTypeRef *);
        typedef void (*VTSessInvFn)(CFTypeRef);

        CMVideoFmtCreateFn fmt_create_fn = (CMVideoFmtCreateFn)dlsym(cm_handle, "CMVideoFormatDescriptionCreate");
        VTSessCreateFn sess_create_fn = (VTSessCreateFn)dlsym(vt_handle, "VTDecompressionSessionCreate");
        VTSessInvFn sess_inv_fn = (VTSessInvFn)dlsym(vt_handle, "VTDecompressionSessionInvalidate");
        CFStringRef *atoms_key_ptr = (CFStringRef *)dlsym(cm_handle, "kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms");
        if (!fmt_create_fn || !sess_create_fn || !sess_inv_fn || !atoms_key_ptr || !*atoms_key_ptr) {
            return;
        }

        static const uint8_t avcc_bytes[] = {
            0x01, 0x42, 0xc0, 0x0a, 0xff, 0xe1, 0x00, 0x09,
            0x67, 0x42, 0xc0, 0x0a, 0xd9, 0x02, 0xc1, 0x2c, 0x80,
            0x01, 0x00, 0x04, 0x68, 0xce, 0x3c, 0x80
        };
        CFDataRef avcc_data = CFDataCreate(kCFAllocatorDefault, avcc_bytes, (CFIndex)sizeof(avcc_bytes));
        const void *atom_keys[1] = { CFSTR("avcC") };
        const void *atom_vals[1] = { avcc_data };
        CFDictionaryRef atoms_dict = CFDictionaryCreate(
            kCFAllocatorDefault, atom_keys, atom_vals, 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks
        );
        const void *ext_keys[1] = { *atoms_key_ptr };
        const void *ext_vals[1] = { atoms_dict };
        CFDictionaryRef ext_dict = CFDictionaryCreate(
            kCFAllocatorDefault, ext_keys, ext_vals, 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks
        );
        CFTypeRef fmt_desc = NULL;
        if (fmt_create_fn(kCFAllocatorDefault, 0x61766331u, 64, 64, ext_dict, &fmt_desc) == 0 && fmt_desc) {
            struct { void *cb_fn; void *refcon_ptr; } cb_record = { (void *)strix_dummy_decode_cb, NULL };
            CFTypeRef warm_sess = NULL;
            if (sess_create_fn(kCFAllocatorDefault, fmt_desc, NULL, NULL, &cb_record, &warm_sess) == 0 && warm_sess) {
                sess_inv_fn(warm_sess);
                CFRelease(warm_sess);
            }
            CFRelease(fmt_desc);
        }
        if (ext_dict) CFRelease(ext_dict);
        if (atoms_dict) CFRelease(atoms_dict);
        if (avcc_data) CFRelease(avcc_data);
    });
}

static void *strix_open_plugin_bundle(const char *rel_bundle_path, const char *legacy_override_env) {
    char path_buf[1024];
    const char *plugin_dir = getenv("STRIX_VCN_PLUGIN_DIR");
    if (plugin_dir && plugin_dir[0] == '/') {
        int written = snprintf(path_buf, sizeof(path_buf), "%s/%s", plugin_dir, rel_bundle_path);
        if (written > 0 && (size_t)written < sizeof(path_buf)) {
            void *override_handle = dlopen(path_buf, RTLD_LAZY | RTLD_LOCAL);
            if (override_handle) {
                return override_handle;
            }
        }
    }
    if (legacy_override_env) {
        const char *direct_path = getenv(legacy_override_env);
        if (direct_path && direct_path[0] == '/') {
            void *direct_handle = dlopen(direct_path, RTLD_LAZY | RTLD_LOCAL);
            if (direct_handle) {
                return direct_handle;
            }
        }
    }
    int primary_len = snprintf(path_buf, sizeof(path_buf), "%s/%s", STRIX_PLUGIN_DIR_CORETYPES, rel_bundle_path);
    if (primary_len > 0 && (size_t)primary_len < sizeof(path_buf)) {
        void *primary_handle = dlopen(path_buf, RTLD_LAZY | RTLD_LOCAL);
        if (primary_handle) {
            return primary_handle;
        }
    }
    int fallback_len = snprintf(path_buf, sizeof(path_buf), "%s/%s", STRIX_PLUGIN_DIR_LEGACY, rel_bundle_path);
    if (fallback_len > 0 && (size_t)fallback_len < sizeof(path_buf)) {
        return dlopen(path_buf, RTLD_LAZY | RTLD_LOCAL);
    }
    return NULL;
}

static void strix_register_codecs_once(void) {
    if (atomic_exchange_explicit(&g_codecs_registered, 1, memory_order_acq_rel) != 0) {
        return;
    }
    uint64_t start_us = strix_now_us();
    strix_unlock_coremedia_once(false);

    void *dec_handle = strix_open_plugin_bundle(STRIX_DECODER_REL_PATH, "STRIX_VCN_BUNDLE_PATH");
    if (dec_handle) {
        typedef void (*RegDecFn)(int);
        RegDecFn reg_dec_fn = (RegDecFn)dlsym(dec_handle, "StrixVCN_RegisterWithMode");
        if (reg_dec_fn) {
            reg_dec_fn(g_is_xpc_decode);
        }
    }

    void *enc_handle = strix_open_plugin_bundle(STRIX_ENCODER_REL_PATH, NULL);
    if (enc_handle) {
        typedef void (*RegEncFn)(int32_t, int32_t, int32_t);
        RegEncFn reg_enc_fn = (RegEncFn)dlsym(enc_handle, "StrixVCN_RegisterEncoders");
        if (reg_enc_fn) {
            reg_enc_fn(300, 0, 500);
        }
    }

    strix_vcnvt_reg_us = strix_now_us() - start_us;
    strix_vcnvt_reg_done = 1;
}

static void strix_on_dyld_add_image(const struct mach_header *header_ptr, intptr_t vmaddr_slide) {
    (void)vmaddr_slide;
    bool cm_done = atomic_load_explicit(&g_cm_unlocked, memory_order_acquire) != 0;
    bool reg_done = g_is_apple_delegated || (atomic_load_explicit(&g_codecs_registered, memory_order_acquire) != 0);
    if (cm_done && reg_done) {
        return;
    }
    Dl_info img_info;
    if (!dladdr(header_ptr, &img_info) || !img_info.dli_fname) {
        return;
    }
    if (!cm_done && strstr(img_info.dli_fname, "/CoreMedia.framework/") != NULL) {
        strix_unlock_coremedia_once(false);
    }
    if (!reg_done && strstr(img_info.dli_fname, "/VideoToolbox.framework/") != NULL) {
        if (dlopen(STRIX_VIDEOTOOLBOX_PATH, RTLD_LAZY | RTLD_NOLOAD) != NULL) {
            strix_register_codecs_once();
        }
    }
}

static void strix_install_dyld_hook_once(void) {
    if (atomic_exchange_explicit(&g_dyld_hook_installed, 1, memory_order_acq_rel) == 0) {
        _dyld_register_func_for_add_image(strix_on_dyld_add_image);
    }
}

__attribute__((constructor))
static void strix_vcn_vt_enable(void) {
    const char *proc_name = getprogname();
    if (strix_is_ui_blacklisted(proc_name)) {
        return;
    }

    if (strix_is_apple_player_app(proc_name)) {
        g_is_apple_delegated = 1;
        if (!strix_unlock_coremedia_once(true)) {
            strix_install_dyld_hook_once();
        }
        strix_prewarm_xpc_service_once_async();
        return;
    }

    if (strix_is_sandboxed()) {
        setenv("RADV_DARWIN_PROXY", "1", 0);
    }

    g_is_xpc_decode = strix_is_decode_xpc_service(proc_name) ? 1 : 0;
    const bool is_xpc_encode = strix_is_encode_xpc_service(proc_name);
    const bool is_wk_gpu = strix_is_webkit_gpu(proc_name);
    const bool force_load_vt = (g_is_xpc_decode != 0) || is_xpc_encode || is_wk_gpu;

    strix_unlock_coremedia_once(force_load_vt);

    int vt_flags = force_load_vt ? RTLD_LAZY : (RTLD_LAZY | RTLD_NOLOAD);
    if (dlopen(STRIX_VIDEOTOOLBOX_PATH, vt_flags) != NULL) {
        strix_register_codecs_once();
    }

    if (atomic_load_explicit(&g_cm_unlocked, memory_order_acquire) == 0 ||
        atomic_load_explicit(&g_codecs_registered, memory_order_acquire) == 0) {
        strix_install_dyld_hook_once();
    }
}
