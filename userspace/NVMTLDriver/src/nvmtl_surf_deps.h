#ifndef NVMTL_SURF_DEPS_H
#define NVMTL_SURF_DEPS_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/sysctl.h>
#include <os/lock.h>
#include <IOKit/IOKitLib.h>
#include <CoreFoundation/CoreFoundation.h>

#define NVMTL_SD_PHXN_UC_TYPE         0x4E34384Eu
#define NVMTL_SD_PHXN_SEL_HELLO       0u
#define NVMTL_SD_PHXN_ABI_VERSION     1u
#define NVMTL_SD_PHXN_MIN_BUILD       87ull
#define NVMTL_SD_PHXN_QUERY_BUILD     88ull

#ifndef PHXN_SEL_SUBMIT_SURF_DEPS
#define PHXN_SEL_SUBMIT_SURF_DEPS     26u
#define PHXN_SURF_DEPS_ABI_VER        1u
#define PHXN_SURF_DEPS_MAX_READ       32u
#define PHXN_SURF_DEPS_MAX_WRITE      8u
#define PHXN_SURF_DEP_F_READ_OVERFLOW   (1u << 0)
#define PHXN_SURF_DEP_F_WRITE_OVERFLOW  (1u << 1)
#define PHXN_SURF_DEP_F_CLEAR_ONLY      (1u << 2)

struct phxn_submit_surf_deps_in {
    uint32_t abi_version;
    uint32_t flags;
    uint64_t thread_tag;
    uint32_t read_count;
    uint32_t write_count;
    uint32_t read_sids[PHXN_SURF_DEPS_MAX_READ];
    uint32_t write_sids[PHXN_SURF_DEPS_MAX_WRITE];
};
#endif

_Static_assert(sizeof(struct phxn_submit_surf_deps_in) == 184u, "phxn_submit_surf_deps_in must be 184 B");
_Static_assert(offsetof(struct phxn_submit_surf_deps_in, thread_tag) == 8u, "thread_tag offset 8");
_Static_assert(offsetof(struct phxn_submit_surf_deps_in, read_count) == 16u, "read_count offset 16");
_Static_assert(offsetof(struct phxn_submit_surf_deps_in, write_count) == 20u, "write_count offset 20");
_Static_assert(offsetof(struct phxn_submit_surf_deps_in, read_sids) == 24u, "read_sids offset 24");
_Static_assert(offsetof(struct phxn_submit_surf_deps_in, write_sids) == 152u, "write_sids offset 152");

#define NVMTL_SURF_DEPS_KILL_FILE     "/Users/Shared/gpu/nvmtl-no-surf-deps"
#define NVMTL_SURF_DEPS_CACHE_NS      250000000ull

typedef struct nvmtl_surf_dep_set {
    uint32_t read_sids[PHXN_SURF_DEPS_MAX_READ];
    uint32_t write_sids[PHXN_SURF_DEPS_MAX_WRITE];
    uint8_t  read_count;
    uint8_t  write_count;
    uint8_t  flags;
    uint8_t  pad;
} nvmtl_surf_dep_set;

typedef struct nvmtl_surf_deps_ctx {
    os_unfair_lock lock;
    _Atomic int state;            /* 0=uninit, 1=ready, -1=unsupported/disabled */
    _Atomic int svc_state;        /* 0=uninit, 1=have svc, -1=no PhxBringup service */
    _Atomic int hiq_cached;       /* cached debug.phx_gfx_hiq (0/1/2) */
    _Atomic int kill_cached;      /* cached kill-switch file/env (0/1) */
    _Atomic int ior_denied;       /* latched 1 when IORegistry property read returns NULL (sandbox or build < 88) */
    _Atomic int sysctl_denied;    /* latched 1 on EPERM/EACCES (build 87 legacy fallback only) */
    _Atomic int kill_file_denied; /* latched 1 on EPERM/EACCES for access() */
    _Atomic uint64_t checked_ns;
    io_service_t svc;
    io_connect_t conn;
    uint64_t kext_build;
    _Atomic uint64_t sent_count;
    _Atomic uint64_t clear_count;
    _Atomic uint64_t fail_count;
} nvmtl_surf_deps_ctx;

static nvmtl_surf_deps_ctx g_nvmtl_surf_deps = {
    .lock = OS_UNFAIR_LOCK_INIT,
};
static _Thread_local const nvmtl_surf_dep_set *g_nvmtl_tls_surf_deps = NULL;

static inline void nvmtl_surf_dep_reset(nvmtl_surf_dep_set *set) {
    if (!set) return;
    set->read_count = 0u;
    set->write_count = 0u;
    set->flags = 0u;
}

static inline void nvmtl_surf_dep_add_read(nvmtl_surf_dep_set *set, uint32_t sid) {
    if (!set || sid == 0u) return;
    if ((set->flags & PHXN_SURF_DEP_F_READ_OVERFLOW) != 0u) return;
    const uint32_t cnt = set->read_count;
    for (uint32_t idx = 0u; idx < cnt; idx++) {
        if (set->read_sids[idx] == sid) return;
    }
    if (cnt < PHXN_SURF_DEPS_MAX_READ) {
        set->read_sids[cnt] = sid;
        set->read_count = (uint8_t)(cnt + 1u);
    } else {
        set->flags |= PHXN_SURF_DEP_F_READ_OVERFLOW;
    }
}

static inline void nvmtl_surf_dep_add_write(nvmtl_surf_dep_set *set, uint32_t sid) {
    if (!set || sid == 0u) return;
    if ((set->flags & PHXN_SURF_DEP_F_WRITE_OVERFLOW) != 0u) return;
    const uint32_t cnt = set->write_count;
    for (uint32_t idx = 0u; idx < cnt; idx++) {
        if (set->write_sids[idx] == sid) return;
    }
    if (cnt < PHXN_SURF_DEPS_MAX_WRITE) {
        set->write_sids[cnt] = sid;
        set->write_count = (uint8_t)(cnt + 1u);
    } else {
        set->flags |= PHXN_SURF_DEP_F_WRITE_OVERFLOW;
    }
}

static inline void nvmtl_surf_deps_bind_tls(const nvmtl_surf_dep_set *set) {
    g_nvmtl_tls_surf_deps = set;
}

static inline io_service_t nvmtl_surf_deps_ensure_service(void) {
    int sv = atomic_load_explicit(&g_nvmtl_surf_deps.svc_state, memory_order_acquire);
    if (sv == 1) return g_nvmtl_surf_deps.svc;
    if (sv < 0) return MACH_PORT_NULL;
    os_unfair_lock_lock(&g_nvmtl_surf_deps.lock);
    sv = atomic_load_explicit(&g_nvmtl_surf_deps.svc_state, memory_order_acquire);
    if (sv == 1) {
        io_service_t cached = g_nvmtl_surf_deps.svc;
        os_unfair_lock_unlock(&g_nvmtl_surf_deps.lock);
        return cached;
    }
    if (sv < 0) {
        os_unfair_lock_unlock(&g_nvmtl_surf_deps.lock);
        return MACH_PORT_NULL;
    }
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PhxBringup"));
    if (!svc) {
        atomic_store_explicit(&g_nvmtl_surf_deps.svc_state, -1, memory_order_release);
        os_unfair_lock_unlock(&g_nvmtl_surf_deps.lock);
        return MACH_PORT_NULL;
    }
    g_nvmtl_surf_deps.svc = svc;
    atomic_store_explicit(&g_nvmtl_surf_deps.svc_state, 1, memory_order_release);
    os_unfair_lock_unlock(&g_nvmtl_surf_deps.lock);
    return svc;
}

static inline int nvmtl_surf_deps_query_hiq_sandbox_safe(void) {
    /* Path A: already connected to PhxBringup build >= 88 -> lock-free IOConnect scalar query (0 sysctl, 0 CF alloc) */
    if (atomic_load_explicit(&g_nvmtl_surf_deps.state, memory_order_acquire) == 1 &&
        g_nvmtl_surf_deps.conn != MACH_PORT_NULL &&
        g_nvmtl_surf_deps.kext_build >= NVMTL_SD_PHXN_QUERY_BUILD) {
        uint64_t qout[2] = { 0ull, 0ull };
        uint32_t qn = 2u;
        if (IOConnectCallScalarMethod(g_nvmtl_surf_deps.conn, PHXN_SEL_SUBMIT_SURF_DEPS, NULL, 0u, qout, &qn) == KERN_SUCCESS &&
            qn >= 2u) {
            return (qout[0] != 0ull && qout[1] != 0ull) ? (int)qout[0] : 0;
        }
    }
    /* Path B: read IORegistry property "phx-gfx-hiq" from PhxBringup (0 sysctl, 0 IOUserClient alloc while hiq=0) */
    if (atomic_load_explicit(&g_nvmtl_surf_deps.ior_denied, memory_order_acquire) == 0) {
        io_service_t svc = nvmtl_surf_deps_ensure_service();
        if (svc != MACH_PORT_NULL) {
            CFTypeRef prop = IORegistryEntryCreateCFProperty(svc, CFSTR("phx-gfx-hiq"), kCFAllocatorDefault, 0);
            if (prop) {
                int hiq_val = 0;
                if (CFGetTypeID(prop) == CFNumberGetTypeID()) {
                    int32_t num_val = 0;
                    if (CFNumberGetValue((CFNumberRef)prop, kCFNumberSInt32Type, &num_val))
                        hiq_val = (int)num_val;
                }
                CFRelease(prop);
                return hiq_val;
            }
            atomic_store_explicit(&g_nvmtl_surf_deps.ior_denied, 1, memory_order_release);
        }
    }
    /* Path C (legacy build 87 only): fallback sysctlbyname with permanent EPERM/EACCES latch */
    if (atomic_load_explicit(&g_nvmtl_surf_deps.sysctl_denied, memory_order_acquire) != 0)
        return 0;
    int hiq_val = 0;
    size_t sz = sizeof(hiq_val);
    if (sysctlbyname("debug.phx_gfx_hiq", &hiq_val, &sz, NULL, 0) != 0) {
        if (errno == EPERM || errno == EACCES)
            atomic_store_explicit(&g_nvmtl_surf_deps.sysctl_denied, 1, memory_order_release);
        return 0;
    }
    return hiq_val;
}

static inline int nvmtl_surf_deps_active_cached(void) {
    if (atomic_load_explicit(&g_nvmtl_surf_deps.state, memory_order_acquire) < 0)
        return 0;
    const uint64_t now_ns = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    const uint64_t prev_ns = atomic_load_explicit(&g_nvmtl_surf_deps.checked_ns, memory_order_acquire);
    if (prev_ns != 0ull && now_ns >= prev_ns && (now_ns - prev_ns) < NVMTL_SURF_DEPS_CACHE_NS) {
        if (atomic_load_explicit(&g_nvmtl_surf_deps.kill_cached, memory_order_relaxed) != 0)
            return 0;
        return atomic_load_explicit(&g_nvmtl_surf_deps.hiq_cached, memory_order_relaxed) != 0;
    }
    const char *env_off = getenv("NVMTL_NO_SURF_DEPS");
    int killed = (env_off && env_off[0] != '\0' && env_off[0] != '0') ? 1 : 0;
    if (!killed && atomic_load_explicit(&g_nvmtl_surf_deps.kill_file_denied, memory_order_acquire) == 0) {
        errno = 0;
        if (access(NVMTL_SURF_DEPS_KILL_FILE, F_OK) == 0) {
            killed = 1;
        } else if (errno == EPERM || errno == EACCES) {
            atomic_store_explicit(&g_nvmtl_surf_deps.kill_file_denied, 1, memory_order_release);
        }
    }
    const int hiq_val = killed ? 0 : nvmtl_surf_deps_query_hiq_sandbox_safe();
    atomic_store_explicit(&g_nvmtl_surf_deps.kill_cached, killed, memory_order_relaxed);
    atomic_store_explicit(&g_nvmtl_surf_deps.hiq_cached, hiq_val, memory_order_relaxed);
    atomic_store_explicit(&g_nvmtl_surf_deps.checked_ns, now_ns ? now_ns : 1ull, memory_order_release);
    return (!killed && hiq_val != 0) ? 1 : 0;
}

static inline io_connect_t nvmtl_surf_deps_ensure_conn(void) {
    int st = atomic_load_explicit(&g_nvmtl_surf_deps.state, memory_order_acquire);
    if (st == 1) return g_nvmtl_surf_deps.conn;
    if (st < 0) return MACH_PORT_NULL;
    io_service_t svc = nvmtl_surf_deps_ensure_service();
    if (!svc) {
        atomic_store_explicit(&g_nvmtl_surf_deps.state, -1, memory_order_release);
        return MACH_PORT_NULL;
    }
    os_unfair_lock_lock(&g_nvmtl_surf_deps.lock);
    st = atomic_load_explicit(&g_nvmtl_surf_deps.state, memory_order_acquire);
    if (st == 1) {
        io_connect_t c = g_nvmtl_surf_deps.conn;
        os_unfair_lock_unlock(&g_nvmtl_surf_deps.lock);
        return c;
    }
    if (st < 0) {
        os_unfair_lock_unlock(&g_nvmtl_surf_deps.lock);
        return MACH_PORT_NULL;
    }
    io_connect_t conn = MACH_PORT_NULL;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), NVMTL_SD_PHXN_UC_TYPE, &conn);
    if (kr != KERN_SUCCESS || conn == MACH_PORT_NULL) {
        atomic_store_explicit(&g_nvmtl_surf_deps.state, -1, memory_order_release);
        os_unfair_lock_unlock(&g_nvmtl_surf_deps.lock);
        return MACH_PORT_NULL;
    }
    uint64_t hin[2] = { NVMTL_SD_PHXN_ABI_VERSION, 0ull };
    uint64_t hout[4] = { 0ull, 0ull, 0ull, 0ull };
    uint32_t hn = 4u;
    kr = IOConnectCallScalarMethod(conn, NVMTL_SD_PHXN_SEL_HELLO, hin, 2u, hout, &hn);
    if (kr != KERN_SUCCESS || hn < 2u || hout[1] < NVMTL_SD_PHXN_MIN_BUILD) {
        IOServiceClose(conn);
        atomic_store_explicit(&g_nvmtl_surf_deps.state, -1, memory_order_release);
        os_unfair_lock_unlock(&g_nvmtl_surf_deps.lock);
        return MACH_PORT_NULL;
    }
    g_nvmtl_surf_deps.conn = conn;
    g_nvmtl_surf_deps.kext_build = hout[1];
    atomic_store_explicit(&g_nvmtl_surf_deps.state, 1, memory_order_release);
    os_unfair_lock_unlock(&g_nvmtl_surf_deps.lock);
    return conn;
}

static inline int nvmtl_surf_deps_pre_submit_tls(void) {
    const nvmtl_surf_dep_set *set = g_nvmtl_tls_surf_deps;
    if (!set) return 0;
    const uint32_t rcnt = set->read_count;
    const uint32_t wcnt = set->write_count;
    const uint32_t flg = set->flags & (PHXN_SURF_DEP_F_READ_OVERFLOW | PHXN_SURF_DEP_F_WRITE_OVERFLOW);
    if (rcnt == 0u && wcnt == 0u && flg == 0u)
        return 0;
    if (!nvmtl_surf_deps_active_cached())
        return 0;
    io_connect_t conn = nvmtl_surf_deps_ensure_conn();
    if (conn == MACH_PORT_NULL)
        return 0;
    struct phxn_submit_surf_deps_in req;
    memset(&req, 0, sizeof(req));
    req.abi_version = PHXN_SURF_DEPS_ABI_VER;
    req.flags = flg;
    uint64_t tid = 0ull;
    (void)pthread_threadid_np(NULL, &tid);
    req.thread_tag = tid;
    req.read_count = (rcnt <= PHXN_SURF_DEPS_MAX_READ) ? rcnt : PHXN_SURF_DEPS_MAX_READ;
    req.write_count = (wcnt <= PHXN_SURF_DEPS_MAX_WRITE) ? wcnt : PHXN_SURF_DEPS_MAX_WRITE;
    if (req.read_count > 0u)
        memcpy(req.read_sids, set->read_sids, req.read_count * sizeof(uint32_t));
    if (req.write_count > 0u)
        memcpy(req.write_sids, set->write_sids, req.write_count * sizeof(uint32_t));
    kern_return_t kr = IOConnectCallStructMethod(conn, PHXN_SEL_SUBMIT_SURF_DEPS, &req, sizeof(req), NULL, NULL);
    if (kr == KERN_SUCCESS) {
        atomic_fetch_add_explicit(&g_nvmtl_surf_deps.sent_count, 1ull, memory_order_relaxed);
        return 1;
    }
    if (kr == kIOReturnUnsupported || kr == kIOReturnBadArgument) {
        atomic_store_explicit(&g_nvmtl_surf_deps.state, -1, memory_order_release);
    }
    atomic_fetch_add_explicit(&g_nvmtl_surf_deps.fail_count, 1ull, memory_order_relaxed);
    return 0;
}

static inline void nvmtl_surf_deps_clear_tls(void) {
    if (atomic_load_explicit(&g_nvmtl_surf_deps.state, memory_order_acquire) != 1)
        return;
    io_connect_t conn = g_nvmtl_surf_deps.conn;
    if (conn == MACH_PORT_NULL)
        return;
    struct phxn_submit_surf_deps_in req;
    memset(&req, 0, sizeof(req));
    req.abi_version = PHXN_SURF_DEPS_ABI_VER;
    req.flags = PHXN_SURF_DEP_F_CLEAR_ONLY;
    uint64_t tid = 0ull;
    (void)pthread_threadid_np(NULL, &tid);
    req.thread_tag = tid;
    (void)IOConnectCallStructMethod(conn, PHXN_SEL_SUBMIT_SURF_DEPS, &req, sizeof(req), NULL, NULL);
    atomic_fetch_add_explicit(&g_nvmtl_surf_deps.clear_count, 1ull, memory_order_relaxed);
}

#endif /* NVMTL_SURF_DEPS_H */
