/* SPDX-License-Identifier: MIT */
/* The interface between AnathemaRadeon.kext and user space (radeonapps=1): amdgpu's own DRM ioctls, carried by an IOUserClient of
 * the service class "AnathemaRadeon" instead of a /dev/dri node. One connection is one open of the render node: its own GEM
 * handles, contexts, sync objects and GPU address space. user/andrm.c is the client side. */
#ifndef ANATHEMA_RADEON_USER_H
#define ANATHEMA_RADEON_USER_H
#if defined(_KERNEL) && !defined(KERNEL)
#include <sys/types.h>	/* the FreeBSD side of the kext: the types are here */
#else
#include <stdint.h>
#endif

#define ANRADEON_SERVICE "AnathemaRadeon"
#define ANRADEON_ABI 1

enum {
	/* out: struct anradeon_info (structure output) */
	ANRADEON_INFO = 0,
	/* in: command (BSD encoding, as FreeBSD's and Darwin's <sys/ioccom.h>), address of the argument; out: 0 or a positive errno
	 * in FreeBSD's numbers. The waiting commands return after ANRADEON_WAIT_NS at the latest, as timed out: the caller asks
	 * again until its own deadline has passed, so a process waiting for a hung GPU can still be killed */
	ANRADEON_IOCTL = 1,
	/* in: offset from AMDGPU_GEM_MMAP, size, wanted address (0: anywhere); out: errno as above, address */
	ANRADEON_MMAP = 2,
	/* in: address of a mapping made by ANRADEON_MMAP, whole mappings only; out: errno */
	ANRADEON_MUNMAP = 3,
	/* WindowServer only. in: struct anradeon_surface_twin; out: ANRADEON_TWIN_* bits. kIOReturnUnsupported: this driver has none */
	ANRADEON_SURFACE_TWIN = 4,
	ANRADEON_SELECTORS
};

#define ANRADEON_WAIT_NS 250000000ull

/* A surface the display shows may have its picture in a linear buffer of the chip's memory instead of in its pages (the same layout and
 * values as NVClean's agpu_surface_twin). SET once the chip has finished a picture in it; later ones are waited for. From then on the
 * pages are not looked at, until CLEAR. When IS_SET is gone without a CLEAR the driver gave the twin up: write the pages, then CLEAR. */
#define ANRADEON_TWIN_QUERY 0u
#define ANRADEON_TWIN_SET 1u
#define ANRADEON_TWIN_CLEAR 2u
#define ANRADEON_TWIN_SHOWN 1u		/* out: shown lately, and can have a twin */
#define ANRADEON_TWIN_IS_SET 2u
#define ANRADEON_TWIN_ROW 256u		/* rows are whole multiples of this many bytes */
struct anradeon_surface_twin {
	uint32_t surface_id, op;
	uint64_t va, size;		/* SET: GPU address, on a page; bytes */
	uint32_t pitch, pad;
};

struct anradeon_info {
	uint32_t abi;
	uint16_t vendor, device, subvendor, subdevice;
	uint8_t revision, bus, slot, func;
};
#endif
