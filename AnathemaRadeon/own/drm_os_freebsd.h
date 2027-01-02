/* SPDX-License-Identifier: MIT */
/* To stand where drm-kmod has a header of this name (build.py OWN_HEADERS). Written from its users under free
 * licences (drm_sysfs.c, drm_drv.c, drm_sysctl_freebsd.c, amdgpu_device.c) and from the symbol tables of earlier objects, not
 * from that file. include/uapi/drm/drm.h pulls it in everywhere, so it stays small. The definitions are in drm_os_freebsd.c. */
#pragma once
#include <sys/param.h>
#include <sys/malloc.h>
#include <sys/sysctl.h>
#include <linux/types.h>	/* __u32, __kernel_size_t: drm.h's own typedefs are for Linux only, and it uses them right after */
#include <linux/errno.h>

/* smu_cmn.c's answer for an SMU that is busy or gone; neither FreeBSD nor its linuxkpi has the name. Linux's number, which is
 * above FreeBSD's and below linuxkpi's own (512 and up) */
#ifndef EREMOTEIO
#define EREMOTEIO 121
#endif

struct device;
struct drm_device;
struct drm_minor;

MALLOC_DECLARE(DRM_MEM_DRIVER);
SYSCTL_DECL(_hw_dri);

/* the /dev/dri name of a minor; fmt takes the minor's index. 0, or a negative errno */
int drm_dev_alias(struct device *kdev, struct drm_minor *minor, const char *fmt);
void drm_dev_alias_free(struct drm_minor *minor);

/* the card's memory aperture, for programs that map buffers */
void register_fictitious_range(struct drm_device *ddev, vm_paddr_t base, size_t size);
void unregister_fictitious_range(struct drm_device *ddev, vm_paddr_t base, size_t size);

/* No filesystem devices are created. Keep the unused node policy private. */
#define DRM_DEV_UID 0
#define DRM_DEV_GID 0
#define DRM_DEV_MODE 0600
