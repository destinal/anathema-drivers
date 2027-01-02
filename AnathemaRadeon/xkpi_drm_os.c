/* SPDX-License-Identifier: MIT */
/*
 * What the DRM core of drm-kmod takes from its FreeBSD file drm_os_freebsd.c, which carries no licence and is not
 * built. Written from the callers, all MIT: drm_sysfs.c and drm_drv.c (the alias), drm_sysctl_freebsd.c (hw.dri and
 * the malloc type), amdgpu_device.c (the aperture).
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/malloc.h>
#include <sys/sysctl.h>
#include <vm/vm.h>
#include <vm/vm_phys.h>

#include <linux/cdev.h>
#undef cdev	/* the header renames Linux's; drm_file.h and we mean FreeBSD's */
#include <linux/device.h>

#include <drm/drm_device.h>
#include <drm/drm_file.h>
#include <drm/drm_os_freebsd.h>

MALLOC_DEFINE(DRM_MEM_DRIVER, "drm_driver", "DRM device data");

/* static, and here: drm_sysctl_init() hangs every device's own node under it */
SYSCTL_NODE(_hw, OID_AUTO, dri, CTLFLAG_RW | CTLFLAG_MPSAFE, NULL, "DRM");

/*
 * Finds the /dev node drm_core_init() made for this minor (register_chrdev_p("drm"), one per possible minor).
 * FreeBSD also gives it its short name here, dri/card0 (name_fmt) and a dev.drm.<index> for libdrm to find; on
 * macOS the nodes are not published and there is no sysctl tree, so there is nobody to name it for.
 */
int
drm_dev_alias(struct device *kdev, struct drm_minor *minor, const char *name_fmt)
{
	struct linux_cdev *node = linux_find_cdev("drm", MAJOR(kdev->devt), MINOR(kdev->devt));

	if (node == NULL)
		return (-ENODEV);
	minor->bsd_device = node->cdev;
	return (0);
}

/* also for a minor that never got as far as drm_dev_alias() */
void
drm_dev_alias_free(struct drm_minor *minor)
{
	minor->bsd_device = NULL;
}

/* the card's memory as the CPU sees it, so that a page fault on a buffer there finds a vm_page for it */
int
register_fictitious_range(struct drm_device *dev, vm_paddr_t start, vm_size_t size)
{
	return (-vm_phys_fictitious_reg_range(start, start + size, VM_MEMATTR_WRITE_COMBINING));
}

void
unregister_fictitious_range(struct drm_device *dev, vm_paddr_t start, vm_size_t size)
{
	vm_phys_fictitious_unreg_range(start, start + size);
}
