//
//  kmod_info.c — XNU kmod glue for PhxBringup.kext (self-contained, matches libkmod.a).
//
#include <mach/mach_types.h>
#include <libkern/OSKextLib.h>

__private_extern__ kmod_start_func_t *_realmain = 0;
__private_extern__ kmod_stop_func_t  *_antimain = 0;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;

__private_extern__ kern_return_t _start(kmod_info_t *ki, void *data) {
    return _realmain ? _realmain(ki, data) : KERN_SUCCESS;
}

__private_extern__ kern_return_t _stop(kmod_info_t *ki, void *data) {
    return _antimain ? _antimain(ki, data) : KERN_SUCCESS;
}

__attribute__((visibility("default")))
KMOD_EXPLICIT_DECL(org.drip.PhxBringup, "1.0.83", _start, _stop)

__private_extern__ const char *OSKextGetCurrentIdentifier(void) { return kmod_info.name; }
__private_extern__ const char *OSKextGetCurrentVersionString(void) { return kmod_info.version; }
__private_extern__ OSKextLoadTag OSKextGetCurrentLoadTag(void) { return kmod_info.id; }
