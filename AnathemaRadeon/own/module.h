/* SPDX-License-Identifier: MIT */
/*
 * Stands where drm-kmod has a header of this name (it carries no licence). FreeBSD's own linux/module.h does nearly
 * all of it; the rest is written from the two lines at the end of amdgpu_drv.c (MIT), not from that file.
 */
#pragma once
#include_next <linux/module.h>

/* a driver's init after every other module's (drm_core_init and friends are not later than SI_ORDER_ANY), its exit
 * before theirs, and only if the init went well: a driver that failed has undone itself */
#define LKPI_DRIVER_MODULE(name, init, exit)						\
	static bool name##_module_up;							\
	static void name##_module_load(void)						\
	{										\
		int error = init();							\
											\
		name##_module_up = error == 0;						\
		if (error != 0)								\
			printf(#name ": the driver did not start, error %d\n", error);	\
	}										\
	static void name##_module_unload(void)						\
	{										\
		if (name##_module_up)							\
			exit();								\
		name##_module_up = false;						\
	}										\
	module_init_order(name##_module_load, SI_ORDER_ANY);				\
	module_exit_order(name##_module_unload, SI_ORDER_ANY)

/* a hint for FreeBSD's boot loader which card wants which module; here Info.plist says that */
#define LKPI_PNP_INFO(bus, name, table) _Static_assert(1, "")
