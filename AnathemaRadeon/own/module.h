/* SPDX-License-Identifier: MIT */
#ifndef ANATHEMA_LINUX_MODULE_H
#define ANATHEMA_LINUX_MODULE_H

/* Make BSD module metadata available before the common LinuxKPI facade.
 * The build supplies its own sys/module.h through the shim directory. */
#include <sys/param.h>
#include <sys/module.h>
#include_next <linux/module.h>

/* Namespace annotations have no loader action in the single Anathema image. */
#ifndef MODULE_IMPORT_NS
#define MODULE_IMPORT_NS(ns)
#endif


/* The bridge runs FreeBSD SYSINIT/SYSUNINIT. Keep driver registration,
 * omit FreeBSD module-loader plug-and-play metadata in this single kext. */
#ifndef LKPI_DRIVER_MODULE
#define LKPI_DRIVER_MODULE(name, start, stop) module_init(start); module_exit(stop)
#define LKPI_PNP_INFO(bus, name, ids)
#endif
#endif
