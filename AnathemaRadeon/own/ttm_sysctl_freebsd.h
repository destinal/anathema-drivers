/* SPDX-License-Identifier: MIT */
#ifndef ANATHEMA_TTM_SYSCTL_FREEBSD_H
#define ANATHEMA_TTM_SYSCTL_FREEBSD_H

#include <sys/sysctl.h>

/* ttm_module.c owns the node. The parameter definitions in ttm_pool.c
 * and ttm_tt.c need the same parent without registering it again. */
SYSCTL_DECL(_hw_ttm);

#endif
