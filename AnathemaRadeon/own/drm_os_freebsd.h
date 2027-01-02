/* SPDX-License-Identifier: MIT */
/*
 * Stands where drm-kmod has a header of this name (it carries no licence). Written from what its users miss without
 * it, all MIT: drm_drv.c, drm_file.h, drm_sysfs.c, drm_sysctl_freebsd.c, amdgpu_device.c, smu_cmn.c; not from that
 * file. The functions are in xkpi_drm_os.c.
 */
#pragma once

#include <sys/param.h>
#include <sys/malloc.h>

#include <linux/types.h>

struct device;
struct drm_device;
struct drm_minor;

MALLOC_DECLARE(DRM_MEM_DRIVER);

/* owner and mode of the /dev nodes drm_core_init() registers: root and the video group, as on FreeBSD */
#define DRM_DEV_UID	0
#define DRM_DEV_GID	44
#define DRM_DEV_MODE	0660

/* smu_cmn.c's "the SMU answered, and it was no": only has to differ from the other errors there */
#ifndef EREMOTEIO
#define EREMOTEIO	121
#endif

int drm_dev_alias(struct device *kdev, struct drm_minor *minor, const char *name_fmt);
void drm_dev_alias_free(struct drm_minor *minor);

int register_fictitious_range(struct drm_device *dev, vm_paddr_t start, vm_size_t size);
void unregister_fictitious_range(struct drm_device *dev, vm_paddr_t start, vm_size_t size);
