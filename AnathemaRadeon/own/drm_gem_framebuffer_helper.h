/* SPDX-License-Identifier: MIT
 * Declarations for the public-domain drm_gem_framebuffer_helper.c unit. */
#pragma once
struct drm_device;
struct drm_framebuffer;
struct drm_file;
struct drm_framebuffer_funcs;
struct drm_mode_fb_cmd2;
struct drm_gem_object;

int drm_gem_fb_create_handle(struct drm_framebuffer *, struct drm_file *, unsigned int *);
void drm_gem_fb_destroy(struct drm_framebuffer *);
struct drm_gem_object *drm_gem_fb_get_obj(struct drm_framebuffer *, unsigned int);
int drm_gem_fb_init_with_funcs(struct drm_device *, struct drm_framebuffer *, struct drm_file *,
    const struct drm_mode_fb_cmd2 *, const struct drm_framebuffer_funcs *);
