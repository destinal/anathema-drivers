// SPDX-License-Identifier: MIT
// up.h: a real adapter from "plugged in" to "speaks the standard": the transfers in the kernel for btv_up.h. Used by one thread;
// stop() may come from any other.
#pragma once
#include "virt.h"
#include "btv_up.h"

struct VirtUp {
	bool init();
	void free();
	/* blocks up to 20 s. The pipes stay the caller's; nothing is under way on them any more when it returns */
	enum btv_up go(IOUSBHostInterface *itf, IOUSBHostPipe *evt, IOUSBHostPipe *in, IOUSBHostPipe *out, uint16_t evtMax,
	    struct btv_past *past, enum btfw_maker maker, uint16_t product, uint16_t release);
	void stop();                            /* go() comes back soon, with whatever */
	bool files();                           /* those of the last BTV_UP_NO_FILES are in memory */
	void done(IOReturn status, uint32_t bytes);

	static const struct btfw_ops ops;
	struct btfw core;
	IOUSBHostInterface *itf; IOUSBHostPipe *evt, *in, *out;
	IOBufferMemoryDescriptor *evtBuf, *ioBuf;
	IOLock *lock;
	uint32_t evtLen;
	IOReturn evtStatus;
	uint16_t evtMax;
	bool posted, arrived, stopped;          /* under lock */
};
