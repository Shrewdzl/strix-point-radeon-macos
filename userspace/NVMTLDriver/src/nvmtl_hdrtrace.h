// r85 HDR trace (WindowServer only, off unless /tmp/nvmtl-hdrtrace exists; re-checked every 250 ms).
// One line per event into /tmp/nvmtl-hdrt.log, times in CLOCK_UPTIME_RAW ns (the GPU interval is converted to it):
//   M t cb queue label kernel W=sid:fmt:w:h:host,... R=sid,...   commit (every part sealed, every read bound)
//   S t cb part seq                                             a part's vkQueueSubmit returned (seq = queue order)
//   D t cb gpuStart gpuEnd status                               completion
//   P t cb sid fmt v@center v@quarter v@3quarter                host-backed written surface, read after completion
// It answers, for a surface the compositor samples: was it read before its writer was submitted, did the two overlap
// on the GPU, and did the writer's GPU work actually change its pixels.
static int nvmtl_hdt_ws(void) {
    static int ws = -1;
    if (ws < 0) { const char *e = getenv("NVMTL_HDRTRACE_ANY");   // offline tests only: any process
        ws = (getprogname() && !strcmp(getprogname(), "WindowServer")) || (e && e[0] == '1'); }
    return ws;
}
static _Atomic int g_hdt_on;
static _Atomic uint64_t g_hdt_next;
static _Atomic unsigned long g_hdt_lines;
static _Atomic uint32_t g_hdt_tick;
static int nvmtl_hdt_on(void) {
    if (!nvmtl_hdt_ws()) return 0;
    int active = atomic_load_explicit(&g_hdt_on, memory_order_relaxed);
    if (active || (atomic_fetch_add_explicit(&g_hdt_tick, 1, memory_order_relaxed) & 255u) == 0) {
        const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (now >= atomic_load_explicit(&g_hdt_next, memory_order_relaxed)) {
            atomic_store_explicit(&g_hdt_next, now + 250000000ull, memory_order_relaxed);
            active = access("/tmp/nvmtl-hdrtrace", F_OK) == 0;
            atomic_store_explicit(&g_hdt_on, active, memory_order_relaxed);
        }
    }
    return active;
}
static void nvmtl_hdt_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void nvmtl_hdt_line(const char *fmt, ...) {
    static int fd = -2; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    if (atomic_fetch_add(&g_hdt_lines, 1) >= 600000ul) return;
    char buf[1536]; va_list ap; va_start(ap, fmt); int n = vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    if (n <= 0) return;
    if (n >= (int)sizeof buf) { n = (int)sizeof buf - 1; buf[n - 1] = '\n'; }
    pthread_mutex_lock(&mu);
    if (fd == -2) {
        fd = open("/tmp/nvmtl-hdrt.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (fd >= 0) {
            struct timeval tv; gettimeofday(&tv, NULL);
            char h[160]; const int hn = snprintf(h, sizeof h, "T0 pid %d wall %ld.%06d uptime %llu\n", (int)getpid(),
                (long)tv.tv_sec, (int)tv.tv_usec, (unsigned long long)clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
            (void)write(fd, h, (size_t)hn);
        }
        nvlog("r85 HDR trace: %s", fd >= 0 ? "writing /tmp/nvmtl-hdrt.log" : "cannot open /tmp/nvmtl-hdrt.log");
    }
    if (fd >= 0) (void)write(fd, buf, (size_t)n);
    pthread_mutex_unlock(&mu);
}
static void nvmtl_hdt_read(__unsafe_unretained NVMTLCommandBuffer *cb, __unsafe_unretained NVMTLTexture *r) {
    if (!cb || !r || !r->_surf || !nvmtl_hdt_on()) return;
    const uint32_t sid = (uint32_t)IOSurfaceGetID(r->_surf);
    for (unsigned i = 0; i < cb->_hdtNR; i++) if (cb->_hdtR[i] == sid) return;
    if (cb->_hdtNR < sizeof cb->_hdtR / sizeof cb->_hdtR[0]) cb->_hdtR[cb->_hdtNR++] = sid;
}
static void nvmtl_hdt_kernel(NVMTLCommandBuffer *cb, const char *name) {
    if (!cb || !name || cb->_hdtK[0] || !nvmtl_hdt_on()) return;
    snprintf(cb->_hdtK, sizeof cb->_hdtK, "%s", name);
}
static void nvmtl_hdt_fourcc(uint32_t f, char out[8]) {
    const char c[4] = { (char)(f >> 24), (char)(f >> 16), (char)(f >> 8), (char)f };
    int ok = 1; for (int i = 0; i < 4; i++) if (c[i] < 32 || c[i] > 126 || c[i] == ':' || c[i] == ',') ok = 0;
    if (ok) { memcpy(out, c, 4); out[4] = 0; } else snprintf(out, 8, "%x", f);
}
// at commit: every part is sealed, so part->surfaces is the whole write set
static void nvmtl_hdt_commit(NVMTLCommandBuffer *cb, NSArray *parts) {
    if (!cb || !nvmtl_hdt_on()) return;
    cb->_hdtOn = 1;
    char w[640] = "", r[320] = ""; size_t wl = 0, rl = 0;
    for (id p in parts) {
        if (![p isKindOfClass:[NVMTLSubmissionPart class]]) continue;
        for (NVMTLTexture *t in ((NVMTLSubmissionPart *)p)->surfaces) {
            NVMTLTexture *s = t->_parent ? t->_parent : t;
            if (!s->_surf) continue;
            const uint32_t sid = (uint32_t)IOSurfaceGetID(s->_surf);
            BOOL dup = NO; for (unsigned i = 0; i < cb->_hdtNW; i++) if (cb->_hdtW[i] == sid) dup = YES;
            if (dup) continue;
            if (cb->_hdtNW < sizeof cb->_hdtW / sizeof cb->_hdtW[0]) {
                cb->_hdtW[cb->_hdtNW] = sid; cb->_hdtWH[cb->_hdtNW] = s->_hostOn;
                cb->_hdtWS[cb->_hdtNW] = CFRetain(s->_surf); cb->_hdtNW++;
            }
            char fc[8]; nvmtl_hdt_fourcc((uint32_t)IOSurfaceGetPixelFormat(s->_surf), fc);
            if (wl < sizeof w - 64) wl += (size_t)snprintf(w + wl, sizeof w - wl, "%s%u:%s:%zux%zu:%d", wl ? "," : "", sid, fc,
                IOSurfaceGetWidth(s->_surf), IOSurfaceGetHeight(s->_surf), s->_hostOn ? 1 : 0);
        }
    }
    for (unsigned i = 0; i < cb->_hdtNR && rl < sizeof r - 16; i++) rl += (size_t)snprintf(r + rl, sizeof r - rl, "%s%u", rl ? "," : "", cb->_hdtR[i]);
    NSString *ql = cb->_queue ? cb->_queue->_label : nil;
    nvmtl_hdt_line("M %llu %p q=%s l=%s k=%s W=%s R=%s\n", (unsigned long long)clock_gettime_nsec_np(CLOCK_UPTIME_RAW), (__bridge void *)cb,
        ql.length ? [[ql stringByReplacingOccurrencesOfString:@" " withString:@"_"] UTF8String] : "-",
        cb->_label.length ? [[cb->_label stringByReplacingOccurrencesOfString:@" " withString:@"_"] UTF8String] : "-",
        cb->_hdtK[0] ? cb->_hdtK : "-", wl ? w : "-", rl ? r : "-");
}
static void nvmtl_hdt_submit(NVMTLCommandBuffer *cb, NSUInteger part, uint64_t seq, char how) {
    if (!cb || !cb->_hdtOn) return;
    nvmtl_hdt_line("S %llu %p %lu %llu %c\n", (unsigned long long)clock_gettime_nsec_np(CLOCK_UPTIME_RAW), (__bridge void *)cb,
        (unsigned long)part, (unsigned long long)seq, how);
}
static uint64_t nvmtl_hdt_px(const uint8_t *base, size_t row, size_t bpe, size_t x, size_t y) {
    const uint8_t *p = base + y * row + x * bpe; uint64_t v = 0;
    memcpy(&v, p, bpe > 8 ? 8 : bpe);
    return v;
}
static void nvmtl_hdt_release(NVMTLCommandBuffer *cb) {
    for (unsigned i = 0; i < cb->_hdtNW; i++) if (cb->_hdtWS[i]) { CFRelease(cb->_hdtWS[i]); cb->_hdtWS[i] = NULL; }
    cb->_hdtNW = 0;
}
static void nvmtl_hdt_done(NVMTLCommandBuffer *cb, double gs, double ge, BOOL error) {
    if (!cb || !cb->_hdtOn) return;
    const unsigned long long now = (unsigned long long)clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    nvmtl_hdt_line("D %llu %p %llu %llu %s\n", now, (__bridge void *)cb, (unsigned long long)(gs * 1e9),
        (unsigned long long)(ge * 1e9), error ? "err" : "ok");
    for (unsigned i = 0; i < cb->_hdtNW; i++) {
        IOSurfaceRef s = (IOSurfaceRef)cb->_hdtWS[i];
        if (!s || !cb->_hdtWH[i] || IOSurfaceGetPlaneCount(s) > 1) continue;   // a host-backed single-plane surface: its own pages
        const uint8_t *base = (const uint8_t *)IOSurfaceGetBaseAddress(s);
        const size_t bpe = IOSurfaceGetBytesPerElement(s), row = IOSurfaceGetBytesPerRow(s), w = IOSurfaceGetWidth(s), h = IOSurfaceGetHeight(s);
        if (!base || !w || !h || (bpe != 4 && bpe != 8)) continue;
        char fc[8]; nvmtl_hdt_fourcc((uint32_t)IOSurfaceGetPixelFormat(s), fc);
        nvmtl_hdt_line("P %llu %p %u %s %llx %llx %llx\n", now, (__bridge void *)cb, cb->_hdtW[i], fc,
            (unsigned long long)nvmtl_hdt_px(base, row, bpe, w / 2, h / 2), (unsigned long long)nvmtl_hdt_px(base, row, bpe, w / 4, h / 4),
            (unsigned long long)nvmtl_hdt_px(base, row, bpe, 3 * w / 4, 3 * h / 4));
    }
    nvmtl_hdt_release(cb);
}
