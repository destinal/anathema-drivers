/* SPDX-License-Identifier: MIT */
/*
 * Stands where drm-kmod has a header of this name (it carries no licence). The two functions are in drm-kmod's
 * drm_gem_framebuffer_helper.c ("Public domain."), written from there and from their user amdgpu_display.c.
 */
#pragma once

struct drm_file;
struct drm_framebuffer;

void drm_gem_fb_destroy(struct drm_framebuffer *fb);
int drm_gem_fb_create_handle(struct drm_framebuffer *fb, struct drm_file *file, unsigned int *handle);
