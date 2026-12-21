/*
 * phx_scanout_direct_abi.h — Architecture 1 (lut=1 Direct VRAM Scanout / Zero-SDMA / Zero-RADV-diff)
 *
 * Shared ABI contract across:
 *   1. PhxBringup.kext   (IOAccelPhxNativeClient selectors 22..25 + callPlatformFunction)
 *   2. PhxAccel.kext     (NVDisplayPipe / PhxAccel-SDMA0 direct-flip fast path)
 *   3. NVMTLDriver.bundle (WindowServer ws-shadow direct carve-out copy-out)
 *
 * Compatibility: C11 / Objective-C (userspace) and C++17 (-mkernel -nostdinc XNU kext).
 * RADV (libvulkan_radeon.dylib) and StrixAMDFB.kext require 0 lines of modification.
 */
#ifndef PHX_SCANOUT_DIRECT_ABI_H
#define PHX_SCANOUT_DIRECT_ABI_H

#ifdef KERNEL
#include <stdint.h>
#else
#include <stdint.h>
#include <stddef.h>
#endif

#if defined(__cplusplus)
#define PHX_SD_STATIC_ASSERT(cond, msg) static_assert((cond), msg)
#else
#define PHX_SD_STATIC_ASSERT(cond, msg) _Static_assert((cond), msg)
#endif

/* --------------------------------------------------------------------------
 * ABI version, magic, and Pipe 0 carve-out slot geometry constants
 * -------------------------------------------------------------------------- */
#define PHX_SCANOUT_DIRECT_ABI_VER       1u
#define PHX_SCANOUT_DIRECT_MAGIC         0x31445350u /* 'PSD1' */

#define PHX_SCANOUT_DIRECT_PIPE          0u
#define PHX_SCANOUT_DIRECT_SLOT_COUNT    3u
#define PHX_SCANOUT_DIRECT_SLOT_STRIDE   0x02000000ull /* 32 MiB per carve-out slot (kScanBufMax) */
#define PHX_SCANOUT_DIRECT_VA_ALIGN      0x00200000ull /* 2 MiB alignment (satisfies 4 KiB & 2 MiB) */
#define PHX_SCANOUT_DIRECT_SLOT_INVALID  0xFFFFFFFFu

/* Pipe 0 carve-out byte offsets from fbPhys / fbMcBase (matches PhxBringup.cpp kScanBufOff[0]) */
#define PHX_SCANOUT_P0_SLOT0_OFF         0x08000000ull /* 128 MiB (inside 256 MiB BAR0) */
#define PHX_SCANOUT_P0_SLOT1_OFF         0x0A000000ull /* 160 MiB (inside 256 MiB BAR0) */
#define PHX_SCANOUT_P0_SLOT2_OFF         0x0C000000ull /* 192 MiB (inside 256 MiB BAR0) */

/* Stale WRITING lease timeout (250 ms) to reclaim abandoned command buffers */
#define PHX_SCANOUT_LEASE_TIMEOUT_NS     250000000ull

/* --------------------------------------------------------------------------
 * IOAccelPhxNativeClient (PHXN_UC_TYPE = 'N48N') externalMethod selectors
 * Placed immediately after PHXN_SEL_BOIMPORTHOST (21); do NOT require phxdebug=1.
 * -------------------------------------------------------------------------- */
enum {
    /* Register / unregister 3 aligned dummy host-VA ranges for RADV VK_EXT_external_memory_host
     * interception into PhxBringup::vmMapLocal().
     * structIn:  struct phxn_scanout_bind_in  (48 B)
     * structOut: struct phxn_scanout_bind_out (48 B) */
    PHXN_SEL_SCANOUT_BIND_SLOTS = 22,

    /* Lease 1 hardware-free Pipe 0 carve-out slot before recording nvmtl_surfout_shadow.
     * Atomically invalidates any older unflipped READY slot for the same surface_id.
     * structIn:  struct phxn_scanout_acquire_in  (32 B)
     * structOut: struct phxn_scanout_acquire_out (32 B) */
    PHXN_SEL_SCANOUT_ACQUIRE    = 23,

    /* Commit a leased slot immediately after vkQueueSubmit returns.
     * Passing gfx_seq == 0 instructs PhxBringup to stamp callerPid's latest submitted GFX seq.
     * structIn:  struct phxn_scanout_commit_in  (32 B)
     * structOut: struct phxn_scanout_commit_out (16 B) */
    PHXN_SEL_SCANOUT_COMMIT     = 24,

    /* Release an unsubmitted WRITING lease and/or invalidate any stale READY slot for surface_id
     * when NVMTLDriver aborts or falls back to System RAM locally.
     * structIn:  struct phxn_scanout_abort_in   (24 B)
     * structOut: none */
    PHXN_SEL_SCANOUT_ABORT      = 25
};

/* --------------------------------------------------------------------------
 * Per-slot ownership state machine (Pipe 0, slots 0..2)
 * Managed strictly under PhxBringup::pipe[0].lock with HW register reconciliation.
 * -------------------------------------------------------------------------- */
enum phx_scanout_slot_state {
    PHX_SLOT_FREE         = 0, /* Not HW inUse, not HW pending, not leased */
    PHX_SLOT_WRITING      = 1, /* Leased by WindowServer via ACQUIRE; GFX detile pending/in-flight */
    PHX_SLOT_READY        = 2, /* Submitted via COMMIT with gfx_seq; awaiting PhxAccel direct flip */
    PHX_SLOT_PENDING_FLIP = 3, /* HUBP0 surfAddr programmed after gfx_seq retired; awaiting VBLANK */
    PHX_SLOT_SCANNING     = 4  /* HUBP0 surfInUse == slotMc; actively scanned to OLED panel */
};

/* --------------------------------------------------------------------------
 * Flags
 * -------------------------------------------------------------------------- */

/* phxn_scanout_bind_in.flags */
#define PHX_SD_BIND_F_UNBIND         (1u << 0) /* Clear current task's VA binding table */

/* phxn_scanout_bind_out.flags */
#define PHX_SD_BINDOUT_F_ENABLED     (1u << 0) /* debug.phxscanout_direct != 0 right now */
#define PHX_SD_BINDOUT_F_PIPE0_READY (1u << 1) /* pipe[0].scanFront >= 0 (gopMcBase valid) */
#define PHX_SD_BINDOUT_F_PIPE1_ON    (1u << 2) /* pipe[1] (HDMI) currently active */

/* phxn_scanout_acquire_in.flags */
#define PHX_SD_ACQ_F_10BIT           (1u << 0) /* Surface is BGR10A2 / l10r (required for lut=1 direct) */
#define PHX_SD_ACQ_F_FULL_FRAME      (1u << 1) /* Caller guarantees full-frame (0,0,w,h) detile copy */
#ifndef PHX_SD_ACQ_F_RETURN_EXT_GEN
#define PHX_SD_ACQ_F_RETURN_EXT_GEN  (1u << 2) /* build 89 (P3-K1): pack ext_gen=(copies+reclaims) into out.reserved */

/* build 89 (P3-K1): phxn_scanout_acquire_out.reserved bit layout when PHX_SD_ACQ_F_RETURN_EXT_GEN is set.
 * Bit 31 is always 1 on kext >= 89 (and 0 on kext <= 88), allowing clients to auto-fallback to sysctl
 * safely without a separate version check. */
#define PHX_SD_ACQ_EXT_GEN_VALID     (1u << 31)
#define PHX_SD_ACQ_EXT_GEN_MASK      0x7FFFFFFFu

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

/* phxn_scanout_acquire_out.status (returned even when IOReturn == kIOReturnSuccess for fast inspect) */
enum phx_scanout_acquire_status {
    PHX_SD_ACQ_OK                = 0, /* Slot leased; slot_idx in 0..2, lease_id > 0 */
    PHX_SD_ACQ_DISABLED          = 1, /* debug.phxscanout_direct == 0 */
    PHX_SD_ACQ_NOT_READY         = 2, /* suspended / pipe[0] broken / scanFront < 0 / not bound */
    PHX_SD_ACQ_GEOM_MISMATCH     = 3, /* (w,h,pitch,bytes) != pipe[0] active scanout or not 10-bit */
    PHX_SD_ACQ_SURFACE_NOT_PIPE0 = 4, /* HDMI active and surface_id not recognized on Pipe 0 */
    PHX_SD_ACQ_NO_FREE_SLOT      = 5  /* All 3 slots pinned/busy (fallback 1 frame to SysRAM) */
};

/* phxn_scanout_commit_in.flags */
#define PHX_SD_COMMIT_F_AUTO_SEQ     (1u << 0) /* gfx_seq == 0 -> capture callerPid latest GFX seq */

/* phxn_scanout_abort_in.flags */
#define PHX_SD_ABORT_F_DROP_LEASE    (1u << 0) /* Release WRITING slot matching lease_id */
#define PHX_SD_ABORT_F_INVALIDATE_SID (1u << 1) /* Invalidate any READY slot matching surface_id */

/* --------------------------------------------------------------------------
 * User <-> Kernel (NVMTLDriver <-> PhxBringup) ABI structures
 * -------------------------------------------------------------------------- */

struct phxn_scanout_bind_in {
    uint32_t abi_version;   /* PHX_SCANOUT_DIRECT_ABI_VER */
    uint32_t flags;         /* PHX_SD_BIND_F_* */
    uint64_t slot_va[PHX_SCANOUT_DIRECT_SLOT_COUNT]; /* 3 non-overlapping 2 MiB-aligned host VAs */
    uint64_t slot_size;     /* Must be == PHX_SCANOUT_DIRECT_SLOT_STRIDE (32 MiB) */
    uint64_t reserved;      /* Must be 0 */
};

struct phxn_scanout_bind_out {
    uint32_t abi_version;   /* PHX_SCANOUT_DIRECT_ABI_VER */
    uint32_t flags;         /* PHX_SD_BINDOUT_F_* */
    uint32_t slot_count;    /* 3 */
    uint32_t active_width;  /* Pipe 0 active width (e.g. 2880), 0 if not yet initialized */
    uint32_t active_height; /* Pipe 0 active height (e.g. 1800) */
    uint32_t active_pitch;  /* Pipe 0 active row pitch in bytes (e.g. 11520) */
    uint64_t slot_max_bytes;/* 32 MiB */
    uint64_t active_bytes;  /* Pipe 0 active frame bytes (e.g. 20736000) */
    uint64_t epoch;         /* Current Pipe 0 direct-scanout epoch */
};

struct phxn_scanout_acquire_in {
    uint32_t abi_version;   /* PHX_SCANOUT_DIRECT_ABI_VER */
    uint32_t surface_id;    /* IOSurfaceGetID(surf) */
    uint32_t width;         /* Surface width in pixels */
    uint32_t height;        /* Surface height in pixels */
    uint32_t pitch;         /* Surface bytes per row */
    uint32_t flags;         /* PHX_SD_ACQ_F_10BIT | PHX_SD_ACQ_F_FULL_FRAME */
    uint64_t bytes;         /* (uint64_t)height * pitch */
};

struct phxn_scanout_acquire_out {
    uint32_t status;        /* enum phx_scanout_acquire_status */
    uint32_t slot_idx;      /* 0..2 on PHX_SD_ACQ_OK, else PHX_SCANOUT_DIRECT_SLOT_INVALID */
    uint64_t lease_id;      /* Monotonic lease token for COMMIT / ABORT */
    uint64_t epoch;         /* Pipe 0 direct epoch at acquire time */
    uint32_t sysram_sync_ms;/* Mirror of debug.phxscanout_direct_sync_ms (0 = off) */
    uint32_t reserved;
};

struct phxn_scanout_commit_in {
    uint32_t abi_version;   /* PHX_SCANOUT_DIRECT_ABI_VER */
    uint32_t surface_id;    /* Must match lease's surface_id */
    uint32_t slot_idx;      /* Must match lease's slot_idx (0..2) */
    uint32_t flags;         /* PHX_SD_COMMIT_F_* */
    uint64_t lease_id;      /* Must match active WRITING lease_id */
    uint64_t gfx_seq;       /* Explicit GFX seq, or 0 with PHX_SD_COMMIT_F_AUTO_SEQ */
};

struct phxn_scanout_commit_out {
    uint64_t stamped_seq;   /* Actual GFX seq recorded on the READY slot */
    uint64_t epoch;         /* Current Pipe 0 direct epoch */
};

struct phxn_scanout_abort_in {
    uint32_t abi_version;   /* PHX_SCANOUT_DIRECT_ABI_VER */
    uint32_t surface_id;    /* Surface ID to invalidate if PHX_SD_ABORT_F_INVALIDATE_SID */
    uint32_t slot_idx;      /* Slot index (or PHX_SCANOUT_DIRECT_SLOT_INVALID) */
    uint32_t flags;         /* PHX_SD_ABORT_F_* */
    uint64_t lease_id;      /* Lease ID to release if PHX_SD_ABORT_F_DROP_LEASE */
};

/* --------------------------------------------------------------------------
 * Kernel <-> Kernel (PhxAccel <-> PhxBringup) callPlatformFunction ABI
 * Invoked directly on gPhxBringupSvc (from nvAccelFindBringup); 0 lines in StrixAMDFB.
 * -------------------------------------------------------------------------- */
#define PHX_PF_SCANOUT_FLIP_DIRECT "phxScanoutFlipDirect"

/* PhxScanFlipDirectArgs.flags (input) */
#define PHX_FLIPDIR_F_10BIT        (1u << 0) /* Active display format is 10-bit ARGB2101010 */
#define PHX_FLIPDIR_F_HAS_SEQ      (1u << 1) /* target_seq is valid fallback floor */
#define PHX_FLIPDIR_F_NOTE_SID     (1u << 2) /* Record surface_id as an authorized Pipe 0 surface */

/* PhxScanFlipDirectArgs.result_flags (output) */
#define PHX_FLIPDIR_R_FLIPPED      (1u << 0) /* HUBP0 surfAddr updated to direct carve-out slot */
#define PHX_FLIPDIR_R_TRIPLE_HIT   (1u << 1) /* Flipped without waiting for prior VBLANK */
#define PHX_FLIPDIR_R_WAITED_WRITE (1u << 2) /* Waited briefly for WRITING -> READY transition */
#define PHX_FLIPDIR_R_FALLBACK_SYS (1u << 3) /* Caller must fall back to phxGpuCopy (SDMA) */

struct PhxScanFlipDirectArgs {
    uint32_t magic;         /* PHX_SCANOUT_DIRECT_MAGIC ('PSD1') */
    uint32_t abi_version;   /* PHX_SCANOUT_DIRECT_ABI_VER */
    uint32_t pipe_idx;      /* Must be PHX_SCANOUT_DIRECT_PIPE (0) */
    uint32_t surface_id;    /* IOSurface::getSurfaceID() from transaction */
    uint32_t width;         /* Frame width in pixels */
    uint32_t height;        /* Frame height in pixels */
    uint32_t pitch;         /* Frame row bytes */
    uint32_t flags;         /* PHX_FLIPDIR_F_* */
    int32_t  caller_pid;    /* WindowServer PID (gIopClientPid) */
    uint32_t flipped_slot;  /* [out] 0..2 on success, PHX_SCANOUT_DIRECT_SLOT_INVALID otherwise */
    uint64_t bytes;         /* (uint64_t)height * pitch */
    uint64_t target_seq;    /* [in] optional floor seq; [out] actual waited gfx_seq */
    uint64_t us;            /* [out] total elapsed microseconds (wait + HUBP write) */
    uint64_t wait_gpu_us;   /* [out] microseconds spent waiting for GFX fence retirement */
    uint32_t result_flags;  /* [out] PHX_FLIPDIR_R_* */
    uint32_t reserved;
};

/* --------------------------------------------------------------------------
 * Sysctl control & observability names (owned by PhxBringup.kext)
 * -------------------------------------------------------------------------- */
#define PHX_SYSCTL_SCANOUT_DIRECT            "debug.phxscanout_direct"
#define PHX_SYSCTL_SCANOUT_DIRECT_SYNC_MS    "debug.phxscanout_direct_sync_ms"
#define PHX_SYSCTL_SCANOUT_DIRECT_FLIPS      "debug.phxscanout_direct_flips"
#define PHX_SYSCTL_SCANOUT_DIRECT_FALLBACKS  "debug.phxscanout_direct_fallbacks"
#define PHX_SYSCTL_SCANOUT_DIRECT_BUSY       "debug.phxscanout_direct_busy"
#define PHX_SYSCTL_SCANOUT_DIRECT_STALE      "debug.phxscanout_direct_stale"
#define PHX_SYSCTL_SCANOUT_DIRECT_RECLAIMS   "debug.phxscanout_direct_reclaims"
#define PHX_SYSCTL_SCANOUT_DIRECT_GPUWAIT_US "debug.phxscanout_direct_gpuwait_us"
#define PHX_SYSCTL_SCANOUT_DIRECT_PIGGYBACK  "debug.phxscanout_direct_piggyback_commits"
#define PHX_SYSCTL_SCANOUT_DIRECT_MMIO_SKIP  "debug.phxscanout_direct_mmio_skipped"

/* --------------------------------------------------------------------------
 * Compile-time layout assertions
 * -------------------------------------------------------------------------- */
PHX_SD_STATIC_ASSERT(sizeof(struct phxn_scanout_bind_in) == 48, "phxn_scanout_bind_in must be 48 B");
PHX_SD_STATIC_ASSERT(sizeof(struct phxn_scanout_bind_out) == 48, "phxn_scanout_bind_out must be 48 B");
PHX_SD_STATIC_ASSERT(sizeof(struct phxn_scanout_acquire_in) == 32, "phxn_scanout_acquire_in must be 32 B");
PHX_SD_STATIC_ASSERT(sizeof(struct phxn_scanout_acquire_out) == 32, "phxn_scanout_acquire_out must be 32 B");
#ifdef __cplusplus
PHX_SD_STATIC_ASSERT(__builtin_offsetof(struct phxn_scanout_acquire_out, reserved) == 28,
                     "phxn_scanout_acquire_out.reserved must stay at offset 28");
#else
PHX_SD_STATIC_ASSERT(offsetof(struct phxn_scanout_acquire_out, reserved) == 28,
                     "phxn_scanout_acquire_out.reserved must stay at offset 28");
#endif
PHX_SD_STATIC_ASSERT(sizeof(struct phxn_scanout_commit_in) == 32, "phxn_scanout_commit_in must be 32 B");
PHX_SD_STATIC_ASSERT(sizeof(struct phxn_scanout_commit_out) == 16, "phxn_scanout_commit_out must be 16 B");
PHX_SD_STATIC_ASSERT(sizeof(struct phxn_scanout_abort_in) == 24, "phxn_scanout_abort_in must be 24 B");
PHX_SD_STATIC_ASSERT(sizeof(struct PhxScanFlipDirectArgs) == 80, "PhxScanFlipDirectArgs must be 80 B");

#endif /* PHX_SCANOUT_DIRECT_ABI_H */
