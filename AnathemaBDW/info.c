/* the kext's identity (kmod_info), as the SDK's KMOD_EXPLICIT_DECL makes it. SPDX-License-Identifier: MIT */
#include <mach/mach_types.h>
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
__attribute__((visibility("default"))) 
#ifdef HGT_MARKS_TEST_NEVER_SHIP
KMOD_EXPLICIT_DECL(net.summyt.anathema.bdw.marks-test-never-ship, "0.1.5", _start, _stop)
#else
KMOD_EXPLICIT_DECL(net.summyt.anathema.bdw, "0.1.5", _start, _stop)
#endif
__private_extern__ kmod_start_func_t *_realmain = 0;
extern kern_return_t hswModuleStop(kmod_info_t *, void *);
__private_extern__ kmod_stop_func_t *_antimain = hswModuleStop;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
