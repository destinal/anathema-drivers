/* SPDX-License-Identifier: MIT */
/* What the rest of DRM links against from drm-kmod's file of this name, for a kext: no /dev/dri, no vt(4) console, no kld module.
 * Written from the callers named in drm_os_freebsd.h and the symbol tables of earlier objects, not from that file. */
#include "drm_os_freebsd.h"
#include <sys/systm.h>
#include <sys/kernel.h>
#include <vm/vm.h>
#include <vm/pmap.h>
#include <vm/vm_phys.h>

MALLOC_DEFINE(DRM_MEM_DRIVER, "drm_driver", "DRM driver data");
SYSCTL_NODE(_hw, OID_AUTO, dri, CTLFLAG_RD | CTLFLAG_MPSAFE, NULL, "DRM");

/* lkpi/lx_misc.c publishes no device nodes, so an alias would name nothing. drm_minor's bsd_alias stays NULL */
int
drm_dev_alias(struct device *kdev, struct drm_minor *minor, const char *fmt)
{
	return (0);
}

void
drm_dev_alias_free(struct drm_minor *minor)
{
}

/* The console's framebuffer isn't frozen: there is no vt(4) here (lkpi/lx_misc.c: main_vd has no driver) */
void
register_fictitious_range(struct drm_device *ddev, vm_paddr_t base, size_t size)
{
	int e = vm_phys_fictitious_reg_range(base, base + size, VM_MEMATTR_WRITE_COMBINING);

	if (e != 0)
		printf("drm: aperture %#jx+%#zx not registered: %d\n", (uintmax_t)base, size, e);
}

void
unregister_fictitious_range(struct drm_device *ddev, vm_paddr_t base, size_t size)
{
	vm_phys_fictitious_unreg_range(base, base + size);
}
