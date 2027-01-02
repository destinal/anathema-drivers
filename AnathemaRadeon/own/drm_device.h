/* SPDX-License-Identifier: MIT
 * XNU bridge ABI for the pinned amd64 FreeBSD DRM consumers. Field names,
 * ordering, types and enum values checked against host object debug metadata.
 * No upstream driver implementation or inline routines in this header. */
#pragma once
#include <linux/types.h>
#include <linux/kref.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/idr.h>
#include <drm/drm_mode_config.h>

enum switch_power_state {
    DRM_SWITCH_POWER_ON = 0,
    DRM_SWITCH_POWER_OFF = 1,
    DRM_SWITCH_POWER_CHANGING = 2,
    DRM_SWITCH_POWER_DYNAMIC_OFF = 3
};

struct drm_device {
    int if_version;
    struct kref ref;
    struct device *dev;
    struct {
        struct list_head resources;
        void *final_kfree;
        spinlock_t lock;
    } managed;
    const struct drm_driver *driver;
    void *dev_private;
    struct drm_minor *primary, *render, *accel;
    bool registered;
    struct drm_master *master;
    u32 driver_features;
    bool unplugged;
    char *unique;

    struct mutex struct_mutex, master_mutex;
    atomic_t open_count;
    struct mutex filelist_mutex;
    struct list_head filelist, filelist_internal;
    struct mutex clientlist_mutex;
    struct list_head clientlist;

    bool vblank_disable_immediate;
    struct drm_vblank_crtc *vblank;
    spinlock_t vblank_time_lock, vbl_lock;
    u32 max_vblank_count;
    struct list_head vblank_event_list;
    spinlock_t event_lock;
    unsigned int num_crtcs;
    struct drm_mode_config mode_config;

    struct mutex object_name_lock;
    struct idr object_name_idr;
    struct drm_vma_offset_manager *vma_offset_manager;
    struct drm_vram_mm *vram_mm;
    enum switch_power_state switch_power_state;
    struct drm_sysctl_info *sysctl;
    char busid_str[128];
    int modesetting;
    bool fictitious_range_registered;
    struct drm_fb_helper *fb_helper;
    struct dentry *debugfs_root;
};
_Static_assert(sizeof(struct drm_device) == 2128, "review DRM consumer ABI");
