/*
 * nvmtl_p3k_client.h — Drop-in userspace ABI & helper header for PhxBringup.kext build 89 (P3-K1 / P3-K2).
 *
 * Designed for NVMTLDriver v1.2+ (and optional RADV acd_kext_submit piggyback integration).
 * 100% backward-compatible with PhxBringup.kext <= build 88 (auto-detects support per call with
 * zero hard version dependency and independent env kill-switches).
 *
 * Compatibility: C11 / Objective-C / C++17 (userspace).
 */
#ifndef NVMTL_P3K_CLIENT_H
#define NVMTL_P3K_CLIENT_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#if defined(__cplusplus)
#define NVMTL_P3K_STATIC_ASSERT(cond, msg) static_assert((cond), msg)
#define NVMTL_P3K_THREAD_LOCAL thread_local
#else
#define NVMTL_P3K_STATIC_ASSERT(cond, msg) _Static_assert((cond), msg)
#define NVMTL_P3K_THREAD_LOCAL _Thread_local
#endif

/* ==========================================================================
 * P3-K1: Inline ext_gen = (copies + reclaims) in PHXN_SEL_SCANOUT_ACQUIRE
 * ========================================================================== */
#ifndef PHX_SD_ACQ_F_RETURN_EXT_GEN
#define PHX_SD_ACQ_F_RETURN_EXT_GEN   (1u << 2)
#define PHX_SD_ACQ_EXT_GEN_VALID      (1u << 31)
#define PHX_SD_ACQ_EXT_GEN_MASK       0x7FFFFFFFu

static inline uint32_t phx_sd_pack_ext_gen(uint64_t copies, uint64_t reclaims) {
    return PHX_SD_ACQ_EXT_GEN_VALID | ((uint32_t)(copies + reclaims) & PHX_SD_ACQ_EXT_GEN_MASK);
}

static inline int phx_sd_unpack_ext_gen(uint32_t reserved, uint32_t *out_ext_gen) {
    if ((reserved & PHX_SD_ACQ_EXT_GEN_VALID) == 0u)
        return 0;
    if (out_ext_gen)
        *out_ext_gen = reserved & PHX_SD_ACQ_EXT_GEN_MASK;
    return 1;
}
#endif

/* Runtime kill-switch: NVMTL_NO_P3K_EXT_GEN=1 restores legacy 2x sysctl path */
static inline int nvmtl_p3k_ext_gen_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *env = getenv("NVMTL_NO_P3K_EXT_GEN");
        cached = (env && env[0] == '1') ? 0 : 1;
    }
    return cached;
}

/* Returns additional acquire_in.flags bit when P3-K1 is enabled */
static inline uint32_t nvmtl_p3k_acquire_extra_flags(void) {
    return nvmtl_p3k_ext_gen_enabled() ? PHX_SD_ACQ_F_RETURN_EXT_GEN : 0u;
}

/*
 * Extracts inline ext_gen from phxn_scanout_acquire_out.reserved.
 * Returns 1 if kext >= 89 populated a valid ext_gen (caller skips both sysctl calls).
 * Returns 0 on kext <= 88 or when kill-switch is active (caller falls back to sysctl).
 */
static inline int nvmtl_p3k_try_get_ext_gen(uint32_t acq_out_reserved, uint32_t *out_ext_gen) {
    if (!nvmtl_p3k_ext_gen_enabled())
        return 0;
    return phx_sd_unpack_ext_gen(acq_out_reserved, out_ext_gen);
}

/* ==========================================================================
 * P3-K2: Piggyback SCANOUT_COMMIT inside PHXN_SEL_SUBMIT
 * ========================================================================== */
#ifndef PHXN_SEL_SUBMIT
#define PHXN_SEL_SUBMIT                  7u
#endif
#ifndef PHXN_ABI_VERSION
#define PHXN_ABI_VERSION                 1u
#endif
#ifndef PHXN_MAX_IBS
#define PHXN_MAX_IBS                     64u
#endif
#ifndef PHXN_CS_HAS_FENCE
#define PHXN_CS_HAS_FENCE                (1u << 0)
#endif
#ifndef PHX_AMDGPU_HW_IP_GFX
#define PHX_AMDGPU_HW_IP_GFX             0u
#endif
#ifndef PHX_AMDGPU_HW_IP_COMPUTE
#define PHX_AMDGPU_HW_IP_COMPUTE         1u
#endif
#ifndef PHX_AMDGPU_HW_IP_VCN_ENC
#define PHX_AMDGPU_HW_IP_VCN_ENC         7u
#endif

typedef struct nvmtl_p3k_cs_in {
    uint32_t abi;
    uint32_t ctx_id;
    uint32_t num_ibs;
    uint32_t flags;
    uint32_t fence_handle;
    uint32_t fence_offset;
    uint64_t reserved;
} nvmtl_p3k_cs_in;

typedef struct nvmtl_p3k_cs_ib {
    uint32_t pad;
    uint32_t flags;
    uint64_t va_start;
    uint32_t ib_bytes;
    uint32_t ip_type;
    uint32_t ip_instance;
    uint32_t ring;
} nvmtl_p3k_cs_ib;

NVMTL_P3K_STATIC_ASSERT(sizeof(nvmtl_p3k_cs_in) == 32u, "nvmtl_p3k_cs_in must be 32 B");
NVMTL_P3K_STATIC_ASSERT(sizeof(nvmtl_p3k_cs_ib) == 32u, "nvmtl_p3k_cs_ib must be 32 B");
NVMTL_P3K_STATIC_ASSERT(offsetof(nvmtl_p3k_cs_ib, ip_type) == 20u, "nvmtl_p3k_cs_ib.ip_type offset 20");

#ifndef PHXN_CS_HAS_DIRECT_COMMIT
#define PHXN_CS_HAS_DIRECT_COMMIT        (1u << 1)
#define PHXN_DIRECT_COMMIT_PIGGYBACK_VER 1u
#define PHXN_CS_DC_OUT_COMMITTED         (1ull << 0)
#define PHXN_CS_DC_OUT_ERR_SHIFT         32u

struct phxn_direct_commit_piggyback {
    uint32_t abi_version;   /* PHXN_DIRECT_COMMIT_PIGGYBACK_VER (1) */
    uint32_t flags;         /* Must be 0 */
    uint32_t surface_id;    /* Active WRITING lease surface_id */
    uint32_t slot_idx;      /* Active WRITING lease slot_idx (0..2) */
    uint64_t lease_id;      /* Active WRITING lease_id */
};
#endif

NVMTL_P3K_STATIC_ASSERT(sizeof(struct phxn_direct_commit_piggyback) == 24u,
                        "phxn_direct_commit_piggyback must be 24 B");
NVMTL_P3K_STATIC_ASSERT(offsetof(struct phxn_direct_commit_piggyback, surface_id) == 8u,
                        "phxn_direct_commit_piggyback.surface_id offset 8");
NVMTL_P3K_STATIC_ASSERT(offsetof(struct phxn_direct_commit_piggyback, slot_idx) == 12u,
                        "phxn_direct_commit_piggyback.slot_idx offset 12");
NVMTL_P3K_STATIC_ASSERT(offsetof(struct phxn_direct_commit_piggyback, lease_id) == 16u,
                        "phxn_direct_commit_piggyback.lease_id offset 16");

/* Runtime kill-switch: NVMTL_NO_P3K_PIGGYBACK=1 forces standalone PHXN_SEL_SCANOUT_COMMIT */
static inline int nvmtl_p3k_piggyback_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *env = getenv("NVMTL_NO_P3K_PIGGYBACK");
        cached = (env && env[0] && env[0] != '0') ? 0 : 1;
    }
    return cached;
}

/*
 * Thread-local handoff slot matching nvmtl_surf_deps_bind_tls() in NVMTLEventSync.m.
 * Usage around nvmtl_vk_submit_begin():
 *   1. Before submit: nvmtl_p3k_bind_commit_tls(&tlsLease, ...) if part has a direct lease and kext_build >= 89.
 *   2. Inside acd_kext_submit (or IOConnectCallMethod hook for PHXN_SEL_SUBMIT):
 *      call nvmtl_p3k_consume_commit_tls(&trailer) to append trailer + set PHXN_CS_HAS_DIRECT_COMMIT,
 *      pass scalarOutputCount = 2, and call nvmtl_p3k_report_commit_result_tls(scalarOut[1]).
 *   3. After submit: nvmtl_p3k_unbind_commit_tls(); if tlsLease.committed == 1, skip standalone
 *      PHXN_SEL_SCANOUT_COMMIT; otherwise fall back to standalone PHXN_SEL_SCANOUT_COMMIT.
 */
typedef struct nvmtl_p3k_commit_tls {
    uint32_t surface_id;
    uint32_t slot_idx;
    uint64_t lease_id;
    uint8_t  armed;      /* 1 = waiting to be attached to next PHXN_SEL_SUBMIT on this thread */
    uint8_t  consumed;   /* 1 = attached to PHXN_SEL_SUBMIT */
    uint8_t  committed;  /* 1 = kernel confirmed PHXN_CS_DC_OUT_COMMITTED */
    uint8_t  abi_version;/* PHXN_DIRECT_COMMIT_PIGGYBACK_VER (1); matches byte 19 pad */
    uint32_t commit_err; /* kernel IOReturn if consumed && !committed */
} nvmtl_p3k_commit_tls;

NVMTL_P3K_STATIC_ASSERT(sizeof(nvmtl_p3k_commit_tls) == 24u, "nvmtl_p3k_commit_tls must be 24 B");
NVMTL_P3K_STATIC_ASSERT(offsetof(nvmtl_p3k_commit_tls, surface_id) == 0u, "surface_id offset 0");
NVMTL_P3K_STATIC_ASSERT(offsetof(nvmtl_p3k_commit_tls, slot_idx) == 4u, "slot_idx offset 4");
NVMTL_P3K_STATIC_ASSERT(offsetof(nvmtl_p3k_commit_tls, lease_id) == 8u, "lease_id offset 8");
NVMTL_P3K_STATIC_ASSERT(offsetof(nvmtl_p3k_commit_tls, armed) == 16u, "armed offset 16");
NVMTL_P3K_STATIC_ASSERT(offsetof(nvmtl_p3k_commit_tls, consumed) == 17u, "consumed offset 17");
NVMTL_P3K_STATIC_ASSERT(offsetof(nvmtl_p3k_commit_tls, committed) == 18u, "committed offset 18");
NVMTL_P3K_STATIC_ASSERT(offsetof(nvmtl_p3k_commit_tls, abi_version) == 19u, "abi_version offset 19");
NVMTL_P3K_STATIC_ASSERT(offsetof(nvmtl_p3k_commit_tls, commit_err) == 20u, "commit_err offset 20");

#if defined(NVMTL_P3K_SHARED_TLS)
extern NVMTL_P3K_THREAD_LOCAL nvmtl_p3k_commit_tls *g_nvmtl_p3k_commit_tls;
#else
static NVMTL_P3K_THREAD_LOCAL nvmtl_p3k_commit_tls *g_nvmtl_p3k_commit_tls = NULL;
#endif

static inline void nvmtl_p3k_bind_commit_tls(nvmtl_p3k_commit_tls *slot,
                                             uint32_t surface_id, uint32_t slot_idx, uint64_t lease_id) {
    if (!slot || !nvmtl_p3k_piggyback_enabled() || surface_id == 0u || lease_id == 0ull || slot_idx >= 3u) {
        g_nvmtl_p3k_commit_tls = NULL;
        return;
    }
    memset(slot, 0, sizeof(*slot));
    slot->surface_id = surface_id;
    slot->slot_idx = slot_idx;
    slot->lease_id = lease_id;
    slot->armed = 1u;
    slot->abi_version = (uint8_t)PHXN_DIRECT_COMMIT_PIGGYBACK_VER;
    g_nvmtl_p3k_commit_tls = slot;
}

static inline void nvmtl_p3k_unbind_commit_tls(void) {
    if (g_nvmtl_p3k_commit_tls) {
        g_nvmtl_p3k_commit_tls->armed = 0u;
    }
    g_nvmtl_p3k_commit_tls = NULL;
}

static inline int nvmtl_p3k_consume_commit_tls(struct phxn_direct_commit_piggyback *out_trailer) {
    nvmtl_p3k_commit_tls *slot = g_nvmtl_p3k_commit_tls;
    if (!slot || !slot->armed || !out_trailer)
        return 0;
    slot->armed = 0u;
    slot->consumed = 1u;
    out_trailer->abi_version = PHXN_DIRECT_COMMIT_PIGGYBACK_VER;
    out_trailer->flags = 0u;
    out_trailer->surface_id = slot->surface_id;
    out_trailer->slot_idx = slot->slot_idx;
    out_trailer->lease_id = slot->lease_id;
    return 1;
}

static inline void nvmtl_p3k_report_commit_result_tls(uint64_t scalar_out1) {
    nvmtl_p3k_commit_tls *slot = g_nvmtl_p3k_commit_tls;
    if (!slot || !slot->consumed)
        return;
    if ((scalar_out1 & PHXN_CS_DC_OUT_COMMITTED) != 0ull) {
        slot->committed = 1u;
        slot->commit_err = 0u;
    } else {
        slot->committed = 0u;
        slot->commit_err = (uint32_t)(scalar_out1 >> PHXN_CS_DC_OUT_ERR_SHIFT);
    }
}

typedef enum nvmtl_p3k_piggyback_mode {
    NVMTL_P3K_PIGGYBACK_OFF    = 0,
    NVMTL_P3K_PIGGYBACK_REBIND = 1, /* Scheme A: _IOConnectCallMethod Mach-O import rebind */
    NVMTL_P3K_PIGGYBACK_NATIVE = 2  /* Scheme B: dlsym("radv_darwin_set_direct_commit_tls") */
} nvmtl_p3k_piggyback_mode;

typedef void (*nvmtl_radv_set_direct_commit_tls_fn)(void *slot);
typedef int (*nvmtl_p3k_rebind_fn)(void *ctx);
typedef int (*nvmtl_p3k_ioconnect_call_fn)(
    uint32_t connection,
    uint32_t selector,
    const uint64_t *input,
    uint32_t inputCnt,
    const void *inputStruct,
    size_t inputStructCnt,
    uint64_t *output,
    uint32_t *outputCnt,
    void *outputStruct,
    size_t *outputStructCnt);

static inline const char *nvmtl_p3k_piggyback_mode_name(nvmtl_p3k_piggyback_mode mode) {
    switch (mode) {
        case NVMTL_P3K_PIGGYBACK_NATIVE: return "native";
        case NVMTL_P3K_PIGGYBACK_REBIND: return "rebind";
        default:                         return "off";
    }
}

static inline nvmtl_p3k_piggyback_mode nvmtl_p3k_negotiate_piggyback(
    int env_disabled,
    nvmtl_radv_set_direct_commit_tls_fn native_setter,
    nvmtl_p3k_rebind_fn rebind_fn,
    void *rebind_ctx,
    int *out_rebind_slots)
{
    if (out_rebind_slots) *out_rebind_slots = 0;
    if (env_disabled) return NVMTL_P3K_PIGGYBACK_OFF;
    if (native_setter != NULL) return NVMTL_P3K_PIGGYBACK_NATIVE;
    if (rebind_fn != NULL) {
        const int slots = rebind_fn(rebind_ctx);
        if (out_rebind_slots) *out_rebind_slots = slots;
        if (slots > 0) return NVMTL_P3K_PIGGYBACK_REBIND;
    }
    return NVMTL_P3K_PIGGYBACK_OFF;
}

static inline int nvmtl_p3k_ioconnect_submit_hook(
    nvmtl_p3k_ioconnect_call_fn real_fn,
    uint32_t connection,
    uint32_t selector,
    const uint64_t *input,
    uint32_t inputCnt,
    const void *inputStruct,
    size_t inputStructCnt,
    uint64_t *output,
    uint32_t *outputCnt,
    void *outputStruct,
    size_t *outputStructCnt)
{
    nvmtl_p3k_commit_tls *slot = g_nvmtl_p3k_commit_tls;
    if (__builtin_expect(selector != PHXN_SEL_SUBMIT || !slot || !slot->armed, 1)) {
        return real_fn(connection, selector, input, inputCnt, inputStruct, inputStructCnt,
                       output, outputCnt, outputStruct, outputStructCnt);
    }

    if (inputCnt != 0u ||
        !inputStruct ||
        inputStructCnt < sizeof(nvmtl_p3k_cs_in) + sizeof(nvmtl_p3k_cs_ib) ||
        inputStructCnt > sizeof(nvmtl_p3k_cs_in) + (size_t)PHXN_MAX_IBS * sizeof(nvmtl_p3k_cs_ib) ||
        !output || !outputCnt || *outputCnt != 1u ||
        outputStruct != NULL || (outputStructCnt != NULL && *outputStructCnt != 0u)) {
        return real_fn(connection, selector, input, inputCnt, inputStruct, inputStructCnt,
                       output, outputCnt, outputStruct, outputStructCnt);
    }

    nvmtl_p3k_cs_in hdr;
    nvmtl_p3k_cs_ib ib0;
    memcpy(&hdr, inputStruct, sizeof(hdr));
    memcpy(&ib0, (const uint8_t *)inputStruct + sizeof(hdr), sizeof(ib0));

    if (hdr.abi != PHXN_ABI_VERSION ||
        hdr.num_ibs < 1u || hdr.num_ibs > PHXN_MAX_IBS ||
        inputStructCnt != sizeof(hdr) + (size_t)hdr.num_ibs * sizeof(nvmtl_p3k_cs_ib) ||
        hdr.reserved != 0ull ||
        (hdr.flags & PHXN_CS_HAS_FENCE) == 0u ||
        (hdr.flags & ~PHXN_CS_HAS_FENCE) != 0u ||
        (ib0.ip_type != PHX_AMDGPU_HW_IP_GFX && ib0.ip_type != PHX_AMDGPU_HW_IP_COMPUTE)) {
        return real_fn(connection, selector, input, inputCnt, inputStruct, inputStructCnt,
                       output, outputCnt, outputStruct, outputStructCnt);
    }

    struct phxn_direct_commit_piggyback trailer;
    if (!nvmtl_p3k_consume_commit_tls(&trailer)) {
        return real_fn(connection, selector, input, inputCnt, inputStruct, inputStructCnt,
                       output, outputCnt, outputStruct, outputStructCnt);
    }

    uint8_t patched[sizeof(nvmtl_p3k_cs_in) + (size_t)PHXN_MAX_IBS * sizeof(nvmtl_p3k_cs_ib) +
                    sizeof(struct phxn_direct_commit_piggyback)];
    hdr.flags |= PHXN_CS_HAS_DIRECT_COMMIT;
    memcpy(patched, &hdr, sizeof(hdr));
    memcpy(patched + sizeof(hdr), (const uint8_t *)inputStruct + sizeof(hdr),
           inputStructCnt - sizeof(hdr));
    memcpy(patched + inputStructCnt, &trailer, sizeof(trailer));

    uint64_t tmpOut[2] = {0ull, 0ull};
    uint32_t tmpOutCnt = 2u;
    const int kr = real_fn(connection, selector, input, inputCnt,
                           patched, inputStructCnt + sizeof(trailer),
                           tmpOut, &tmpOutCnt,
                           outputStruct, outputStructCnt);
    if (kr == 0) {
        output[0] = tmpOut[0];
        *outputCnt = 1u;
        if (tmpOutCnt == 2u) {
            nvmtl_p3k_report_commit_result_tls(tmpOut[1]);
        } else {
            slot->committed = 0u;
            slot->commit_err = 0xFFFFFFFFu;
        }
    } else {
        slot->committed = 0u;
        slot->commit_err = (uint32_t)kr;
    }
    return kr;
}

#endif /* NVMTL_P3K_CLIENT_H */
