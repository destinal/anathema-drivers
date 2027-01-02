/* SPDX-License-Identifier: MIT */
/*
 * Stands where drm-kmod has a header of this name (it carries no licence). Written from its users ttm_module.c
 * (makes hw.ttm) and ttm_pool.c (hangs a knob on it), both MIT, not from that file.
 */
#pragma once

#include <sys/param.h>
#include <sys/sysctl.h>

SYSCTL_DECL(_hw_ttm);
