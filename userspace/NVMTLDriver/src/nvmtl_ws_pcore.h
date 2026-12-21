#ifndef NVMTL_WS_PCORE_H
#define NVMTL_WS_PCORE_H

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>
#include <mach/mach.h>
#include <mach/thread_policy.h>

#if defined(__x86_64__)
#include <cpuid.h>
#endif

#define NVMTL_WS_PCORE_DISABLE_FLAG "/Users/Shared/gpu/nvmtl-no-ws-pcore"
#define NVMTL_WS_PCORE_POLL_NS      2000000000ull
#define NVMTL_WS_PCORE_PROBE_N      6u
#define NVMTL_WS_PCORE_TIMEOUT_NS   25000000ull

#ifndef NVMTL_WS_PCORE_LOG
#define NVMTL_WS_PCORE_LOG(...) nvlog(__VA_ARGS__)
#endif

enum {
    NVMTL_WS_PCORE_IDLE        = 0,
    NVMTL_WS_PCORE_ACTIVE      = 1,
    NVMTL_WS_PCORE_DISABLED    = 2,
    NVMTL_WS_PCORE_UNSUPPORTED = 3
};

typedef struct {
    int state;
    int hw_checked;
    int hw_eligible;
    int active_tag;
    int flag_denied;
    uint32_t warmup_frames;
    uint32_t calib_gen;
    uint32_t max_l3_kb;
    uint32_t min_l3_kb;
    uint64_t last_check_ns;
    uint64_t total_samples;
    uint64_t zen5_samples;
    const char *flag_path_override;
} nvmtl_ws_pcore_ctx;

static nvmtl_ws_pcore_ctx g_nvmtl_ws_pcore = {
    .state = NVMTL_WS_PCORE_IDLE,
    .hw_checked = 0,
    .hw_eligible = 0,
    .active_tag = 0,
    .flag_denied = 0,
    .warmup_frames = 0u,
    .calib_gen = 0u,
    .max_l3_kb = 0u,
    .min_l3_kb = 0u,
    .last_check_ns = 0ull,
    .total_samples = 0ull,
    .zen5_samples = 0ull,
    .flag_path_override = NULL,
};

#if defined(__x86_64__)
static inline uint32_t nvmtl_ws_pcore_apic_id(void) {
    unsigned int eax = 0u, ebx = 0u, ecx = 0u, edx = 0u;
    __cpuid(1, eax, ebx, ecx, edx);
    return (ebx >> 24) & 0xffu;
}

static inline uint32_t nvmtl_ws_pcore_l3_kb(void) {
    unsigned int eax = 0u, ebx = 0u, ecx = 0u, edx = 0u;
    __cpuid(0x80000000u, eax, ebx, ecx, edx);
    if (eax < 0x8000001du) return 0u;
    for (unsigned int sub = 0u; sub < 8u; sub++) {
        __cpuid_count(0x8000001du, sub, eax, ebx, ecx, edx);
        const unsigned int ctype = eax & 0x1fu;
        if (ctype == 0u) break;
        const unsigned int level = (eax >> 5) & 0x7u;
        if (level == 3u) {
            const unsigned int ways = ((ebx >> 22) & 0x3ffu) + 1u;
            const unsigned int parts = ((ebx >> 12) & 0x3ffu) + 1u;
            const unsigned int linesz = (ebx & 0xfffu) + 1u;
            const unsigned int sets = ecx + 1u;
            return (uint32_t)(((uint64_t)ways * parts * linesz * sets) / 1024ull);
        }
    }
    return 0u;
}

static int nvmtl_ws_pcore_check_hw_gate(void) {
    unsigned int eax = 0u, ebx = 0u, ecx = 0u, edx = 0u;
    __cpuid(0, eax, ebx, ecx, edx);
    char vendor[13];
    memcpy(vendor + 0, &ebx, 4);
    memcpy(vendor + 4, &edx, 4);
    memcpy(vendor + 8, &ecx, 4);
    vendor[12] = '\0';
    if (strcmp(vendor, "AuthenticAMD") != 0) return 0;

    __cpuid(0x80000000u, eax, ebx, ecx, edx);
    if (eax < 0x8000001du) return 0;

    int nperf = 0;
    size_t sz = sizeof(nperf);
    if (sysctlbyname("hw.nperflevels", &nperf, &sz, NULL, 0) != 0 || nperf != 1) return 0;
    return 1;
}
#else
static inline uint32_t nvmtl_ws_pcore_apic_id(void) { return 0u; }
static inline uint32_t nvmtl_ws_pcore_l3_kb(void) { return 0u; }
static int nvmtl_ws_pcore_check_hw_gate(void) { return 0; }
#endif

static kern_return_t nvmtl_ws_pcore_apply_tag_self(int tag) {
    qos_class_t saved_q = QOS_CLASS_UNSPECIFIED;
    int saved_rp = 0;
    const int got_qos = (pthread_get_qos_class_np(pthread_self(), &saved_q, &saved_rp) == 0);
    thread_affinity_policy_data_t pol = { .affinity_tag = tag };
    const kern_return_t kr = thread_policy_set(mach_thread_self(), THREAD_AFFINITY_POLICY,
                                               (thread_policy_t)&pol, THREAD_AFFINITY_POLICY_COUNT);
    if (got_qos && saved_q != QOS_CLASS_UNSPECIFIED) {
        (void)pthread_set_qos_class_self_np(saved_q, saved_rp);
    }
    return kr;
}

typedef struct {
    int tag;
    _Atomic uint32_t *ready_cnt;
    _Atomic uint32_t *release_flag;
    uint32_t min_apic;
    uint32_t max_apic;
    uint32_t l3_kb;
    int consistent_l3;
    kern_return_t kr;
} nvmtl_ws_pcore_probe_arg;

static void *nvmtl_ws_pcore_probe_worker(void *arg_ptr) {
    nvmtl_ws_pcore_probe_arg *arg = (nvmtl_ws_pcore_probe_arg *)arg_ptr;
    thread_affinity_policy_data_t pol = { .affinity_tag = arg->tag };
    arg->kr = thread_policy_set(mach_thread_self(), THREAD_AFFINITY_POLICY,
                                (thread_policy_t)&pol, THREAD_AFFINITY_POLICY_COUNT);
    if (arg->kr == KERN_SUCCESS) {
        usleep(1000);
        uint32_t min_ap = 0xffffffffu;
        uint32_t max_ap = 0u;
        uint32_t first_l3 = 0u;
        int same_l3 = 1;
        for (int s = 0; s < 3; s++) {
            const uint32_t ap = nvmtl_ws_pcore_apic_id();
            const uint32_t l3 = nvmtl_ws_pcore_l3_kb();
            if (ap < min_ap) min_ap = ap;
            if (ap > max_ap) max_ap = ap;
            if (s == 0) first_l3 = l3;
            else if (l3 != first_l3) same_l3 = 0;
            if (s < 2) usleep(300);
        }
        arg->min_apic = min_ap;
        arg->max_apic = max_ap;
        arg->l3_kb = first_l3;
        arg->consistent_l3 = (same_l3 && first_l3 > 0u) ? 1 : 0;
    }
    atomic_fetch_add_explicit(arg->ready_cnt, 1u, memory_order_release);
    while (atomic_load_explicit(arg->release_flag, memory_order_acquire) == 0u) {
        usleep(200);
    }
    return NULL;
}

static int nvmtl_ws_pcore_flag_disabled(void) {
    const char *envVal = getenv("NVMTL_NO_WS_PCORE");
    if (envVal && envVal[0] && envVal[0] != '0') return 1;
    if (g_nvmtl_ws_pcore.flag_denied) return 0;
    const char *path = g_nvmtl_ws_pcore.flag_path_override
        ? g_nvmtl_ws_pcore.flag_path_override : NVMTL_WS_PCORE_DISABLE_FLAG;
    errno = 0;
    if (access(path, F_OK) == 0) return 1;
    if (errno == EPERM || errno == EACCES) {
        g_nvmtl_ws_pcore.flag_denied = 1;
    }
    return 0;
}

static int nvmtl_ws_pcore_calibrate_and_enable(void) {
    /* Respect any pre-existing affinity tag set by Apple/OS */
    thread_affinity_policy_data_t cur_pol = { .affinity_tag = 0 };
    mach_msg_type_number_t cnt = THREAD_AFFINITY_POLICY_COUNT;
    boolean_t get_default = FALSE;
    if (thread_policy_get(mach_thread_self(), THREAD_AFFINITY_POLICY,
                          (thread_policy_t)&cur_pol, &cnt, &get_default) == KERN_SUCCESS &&
        !get_default && cur_pol.affinity_tag != THREAD_AFFINITY_TAG_NULL) {
        NVMTL_WS_PCORE_LOG("ws_pcore: skipped (pre-existing affinity tag=0x%x)", cur_pol.affinity_tag);
        g_nvmtl_ws_pcore.state = NVMTL_WS_PCORE_UNSUPPORTED;
        return 0;
    }

    const uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    int ok = 0;
    int timed_out = 0;
    int win_tag = 0;
    uint32_t max_l3 = 0u;
    uint32_t min_l3 = 0xffffffffu;
    uint32_t win_apic = 0u;

    for (int attempt = 0; attempt < 2 && !ok && !timed_out; attempt++) {
        const uint64_t attempt_t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        const int base_tag = (int)(0x5A350000u + ((g_nvmtl_ws_pcore.calib_gen++ & 0xffu) << 4));

        pthread_t th[NVMTL_WS_PCORE_PROBE_N];
        int created[NVMTL_WS_PCORE_PROBE_N];
        nvmtl_ws_pcore_probe_arg args[NVMTL_WS_PCORE_PROBE_N];
        _Atomic uint32_t ready_cnt = 0u;
        _Atomic uint32_t release_flag = 0u;
        memset(created, 0, sizeof(created));
        memset(args, 0, sizeof(args));

        pthread_attr_t attr;
        int have_attr = (pthread_attr_init(&attr) == 0);
        if (have_attr) {
            (void)pthread_attr_setstacksize(&attr, 256u * 1024u);
            (void)pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
            (void)pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
        }

        uint32_t n_created = 0u;
        for (uint32_t i = 0u; i < NVMTL_WS_PCORE_PROBE_N; i++) {
            args[i].tag = base_tag + (int)i;
            args[i].ready_cnt = &ready_cnt;
            args[i].release_flag = &release_flag;
            args[i].kr = KERN_FAILURE;
            if (pthread_create(&th[i], have_attr ? &attr : NULL, nvmtl_ws_pcore_probe_worker, &args[i]) == 0) {
                created[i] = 1;
                n_created++;
            }
        }
        if (have_attr) (void)pthread_attr_destroy(&attr);

        if (n_created == NVMTL_WS_PCORE_PROBE_N) {
            while (atomic_load_explicit(&ready_cnt, memory_order_acquire) < n_created) {
                if (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - attempt_t0 >= NVMTL_WS_PCORE_TIMEOUT_NS) {
                    timed_out = 1;
                    break;
                }
                usleep(200);
            }
        } else {
            timed_out = 1;
        }

        win_tag = 0;
        max_l3 = 0u;
        min_l3 = 0xffffffffu;
        win_apic = 0u;
        if (!timed_out) {
            for (uint32_t i = 0u; i < NVMTL_WS_PCORE_PROBE_N; i++) {
                if (args[i].kr == KERN_SUCCESS && args[i].consistent_l3 && args[i].l3_kb > 0u) {
                    if (args[i].l3_kb > max_l3) max_l3 = args[i].l3_kb;
                    if (args[i].l3_kb < min_l3) min_l3 = args[i].l3_kb;
                }
            }
            if (max_l3 > 0u && min_l3 < 0xffffffffu && max_l3 > min_l3) {
                for (uint32_t i = 0u; i < NVMTL_WS_PCORE_PROBE_N; i++) {
                    if (args[i].kr == KERN_SUCCESS && args[i].consistent_l3 &&
                        args[i].l3_kb == max_l3 && args[i].max_apic < 8u) {
                        win_tag = args[i].tag;
                        win_apic = args[i].min_apic;
                        break;
                    }
                }
            }
        }

        /* Critical order: apply win_tag to ws_main_thread BEFORE releasing probe threads */
        if (win_tag != 0) {
            const kern_return_t kr = nvmtl_ws_pcore_apply_tag_self(win_tag);
            if (kr == KERN_SUCCESS) {
                ok = 1;
            } else {
                NVMTL_WS_PCORE_LOG("ws_pcore: thread_policy_set failed kr=0x%x (fail-open)", (unsigned)kr);
                timed_out = 1;
            }
        }

        atomic_store_explicit(&release_flag, 1u, memory_order_release);
        for (uint32_t i = 0u; i < NVMTL_WS_PCORE_PROBE_N; i++) {
            if (created[i]) (void)pthread_join(th[i], NULL);
        }
    }

    const uint64_t dt_us = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0) / 1000ull;
    if (ok) {
        g_nvmtl_ws_pcore.active_tag = win_tag;
        g_nvmtl_ws_pcore.max_l3_kb = max_l3;
        g_nvmtl_ws_pcore.min_l3_kb = min_l3;
        g_nvmtl_ws_pcore.state = NVMTL_WS_PCORE_ACTIVE;
        g_nvmtl_ws_pcore.total_samples = 0ull;
        g_nvmtl_ws_pcore.zen5_samples = 0ull;
        NVMTL_WS_PCORE_LOG("ws_pcore: enabled tag=0x%x L3=%uKB vs %uKB apic=%u (dt=%lluus)",
                           (unsigned)win_tag, max_l3, min_l3, win_apic, (unsigned long long)dt_us);
        return 1;
    }

    NVMTL_WS_PCORE_LOG("ws_pcore: unsupported (timed_out=%d L3=%u/%uKB dt=%lluus)",
                       timed_out, max_l3, min_l3 == 0xffffffffu ? 0u : min_l3, (unsigned long long)dt_us);
    g_nvmtl_ws_pcore.state = NVMTL_WS_PCORE_UNSUPPORTED;
    return 0;
}

static void nvmtl_ws_pcore_disable_self(void) {
    if (g_nvmtl_ws_pcore.active_tag != 0) {
        (void)nvmtl_ws_pcore_apply_tag_self(THREAD_AFFINITY_TAG_NULL);
        NVMTL_WS_PCORE_LOG("ws_pcore: disabled (was tag=0x%x zen5=%llu/%llu)",
                           (unsigned)g_nvmtl_ws_pcore.active_tag,
                           (unsigned long long)g_nvmtl_ws_pcore.zen5_samples,
                           (unsigned long long)g_nvmtl_ws_pcore.total_samples);
        g_nvmtl_ws_pcore.active_tag = 0;
    }
    g_nvmtl_ws_pcore.state = NVMTL_WS_PCORE_DISABLED;
}

static inline void nvmtl_ws_pcore_tick_impl(int is_ws_proc) {
    if (!is_ws_proc) return;
    if (pthread_main_np() != 1) return;
    if (g_nvmtl_ws_pcore.state == NVMTL_WS_PCORE_UNSUPPORTED) return;

    if (g_nvmtl_ws_pcore.warmup_frames < 2u) {
        g_nvmtl_ws_pcore.warmup_frames++;
        return;
    }

    const uint64_t now_ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (g_nvmtl_ws_pcore.last_check_ns != 0ull &&
        now_ns - g_nvmtl_ws_pcore.last_check_ns < NVMTL_WS_PCORE_POLL_NS) {
        return;
    }
    g_nvmtl_ws_pcore.last_check_ns = now_ns;

    if (!g_nvmtl_ws_pcore.hw_checked) {
        g_nvmtl_ws_pcore.hw_checked = 1;
        g_nvmtl_ws_pcore.hw_eligible = nvmtl_ws_pcore_check_hw_gate();
        if (!g_nvmtl_ws_pcore.hw_eligible) {
            g_nvmtl_ws_pcore.state = NVMTL_WS_PCORE_UNSUPPORTED;
            return;
        }
    }

    const int disabled = nvmtl_ws_pcore_flag_disabled();
    if (disabled) {
        if (g_nvmtl_ws_pcore.state == NVMTL_WS_PCORE_ACTIVE) {
            nvmtl_ws_pcore_disable_self();
        } else {
            g_nvmtl_ws_pcore.state = NVMTL_WS_PCORE_DISABLED;
        }
        return;
    }

    if (g_nvmtl_ws_pcore.state == NVMTL_WS_PCORE_IDLE ||
        g_nvmtl_ws_pcore.state == NVMTL_WS_PCORE_DISABLED) {
        (void)nvmtl_ws_pcore_calibrate_and_enable();
        return;
    }

    if (g_nvmtl_ws_pcore.state == NVMTL_WS_PCORE_ACTIVE) {
        const uint32_t ap = nvmtl_ws_pcore_apic_id();
        g_nvmtl_ws_pcore.total_samples++;
        if (ap < 8u) g_nvmtl_ws_pcore.zen5_samples++;
        if ((g_nvmtl_ws_pcore.total_samples % 300ull) == 0ull) {
            NVMTL_WS_PCORE_LOG("ws_pcore: residency zen5=%llu/%llu (%.1f%%) tag=0x%x",
                               (unsigned long long)g_nvmtl_ws_pcore.zen5_samples,
                               (unsigned long long)g_nvmtl_ws_pcore.total_samples,
                               100.0 * (double)g_nvmtl_ws_pcore.zen5_samples / (double)g_nvmtl_ws_pcore.total_samples,
                               (unsigned)g_nvmtl_ws_pcore.active_tag);
        }
    }
}

#ifndef NVMTL_WS_PCORE_STANDALONE
static inline void nvmtl_ws_pcore_tick(void) {
    nvmtl_ws_pcore_tick_impl(nvmtl_is_windowserver() ? 1 : 0);
}
#endif

#endif
