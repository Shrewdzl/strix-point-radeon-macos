#include <mach/mach_types.h>
#include <libkern/libkern.h>

extern "C" {

static void (*gAtexitFn[32])(void *);
static void *gAtexitArg[32];
static uint32_t gAtexitCount = 0;

void *__dso_handle = (void *)&__dso_handle;

int __cxa_atexit(void (*fn)(void *), void *arg, void * /*dso*/)
{
    if (gAtexitCount >= 32) return -1;
    gAtexitFn[gAtexitCount]  = fn;
    gAtexitArg[gAtexitCount] = arg;
    gAtexitCount++;
    return 0;
}

kern_return_t _start(kmod_info_t * /*ki*/, void * /*data*/)
{
    return KERN_SUCCESS;
}

kern_return_t _stop(kmod_info_t * /*ki*/, void * /*data*/)
{
    while (gAtexitCount > 0) {
        gAtexitCount--;
        if (gAtexitFn[gAtexitCount]) {
            gAtexitFn[gAtexitCount](gAtexitArg[gAtexitCount]);
        }
    }
    return KERN_SUCCESS;
}

KMOD_EXPLICIT_DECL(org.strixarc.StrixAMDFB, "1.9.0", _start, _stop)

} // extern "C"
