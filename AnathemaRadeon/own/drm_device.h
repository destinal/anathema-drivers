/* SPDX-License-Identifier: MIT */
/*
 * Stands where drm-kmod has a header of this name (no licence on it, like its .c and the other files of this list
 * in build.py). Written from its users, all MIT: the drm core (drm_drv.c, drm_file.c, drm_vblank.c, drm_gem.c,
 * drm_managed.c, drm_client*.c, drm_sysctl_freebsd.c ...) and amdgpu, not from that file. A member is here because
 * one of them uses it, with the type that use asks for; the order is ours. Nothing outside this build shares it.
 */
#pragma once

#include <linux/atomic.h>
#include <linux/bits.h>
#include <linux/idr.h>
#include <linux/kref.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/types.h>

#include <drm/drm_mode_config.h>

struct dentry;
struct device;
struct drm_driver;
struct drm_fb_helper;
struct drm_master;
struct drm_minor;
struct drm_sysctl_info;
struct drm_vblank_crtc;
struct drm_vma_offset_manager;
struct inode;

/* drm_open() turns everybody away unless the card is ON, and a fresh device is zeroed memory: ON is 0 */
enum switch_power_state {
	DRM_SWITCH_POWER_ON = 0,
	DRM_SWITCH_POWER_OFF,
	DRM_SWITCH_POWER_CHANGING,
	DRM_SWITCH_POWER_DYNAMIC_OFF,
};

struct drm_device {
	struct device *dev;
	const struct drm_driver *driver;
	void *dev_private;
	struct kref ref;
	char *unique;
	int if_version;
	u32 driver_features;		/* masks driver->driver_features for this one device */
	bool registered;
	bool unplugged;
	enum switch_power_state switch_power_state;

	/* drmm_*: what goes away with the device; final_kfree is the allocation the device itself sits in */
	struct {
		struct list_head resources;
		void *final_kfree;
		spinlock_t lock;
	} managed;

	/* one node per kind, and who has them open */
	struct drm_minor *primary;
	struct drm_minor *render;
	struct drm_minor *accel;
	struct inode *anon_inode;	/* stays NULL: its users are Linux only */
	struct drm_master *master;	/* changed under master_mutex */
	struct mutex master_mutex;
	struct mutex struct_mutex;
	atomic_t open_count;
	struct mutex filelist_mutex;
	struct list_head filelist;
	struct list_head filelist_internal;
	struct mutex clientlist_mutex;
	struct list_head clientlist;

	/* vertical blank: one drm_vblank_crtc per crtc */
	struct drm_vblank_crtc *vblank;
	unsigned int num_crtcs;
	u32 max_vblank_count;		/* 0: the hardware has no counter */
	bool vblank_disable_immediate;
	spinlock_t vbl_lock;
	spinlock_t vblank_time_lock;	/* taken inside vbl_lock */
	spinlock_t event_lock;
	struct list_head vblank_event_list;

	struct drm_mode_config mode_config;
	struct drm_fb_helper *fb_helper;

	/* GEM: global names, and the offsets objects are mapped at */
	struct mutex object_name_lock;
	struct idr object_name_idr;
	struct drm_vma_offset_manager *vma_offset_manager;

	struct dentry *debugfs_root;

	/* drm_sysctl_freebsd.c */
	struct drm_sysctl_info *sysctl;
	char busid_str[32];		/* "pci:%04x:%02x:%02x.%d" */
	int modesetting;
};
