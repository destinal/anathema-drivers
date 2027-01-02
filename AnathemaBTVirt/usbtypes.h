/* SPDX-License-Identifier: MIT */
/* usbtypes.h: what our Bluetooth adapter says it is. Fixed, never copied from the real one: a plain Bluetooth USB adapter as the
 * Bluetooth Core specification (volume 4, part B, 2.1) lays it out, with the six sizes of the sound interface. */
#pragma once
#include <stdint.h>
#include <stddef.h>
/* Not "Bluetooth USB Host Controller": Apple's service takes a device of that name for the module built into a Mac and starts it as a Broadcom chip. */
struct BtvLook { uint16_t vendor, product, release; const char *name, *maker; uint8_t device[18]; };
#define BTV_LOOK(vendor, product, release, name, maker) { vendor, product, release, name, maker, { \
	18, 1, 0x00, 0x02, 0xe0, 1, 1, 64, (vendor) & 255, (vendor) >> 8, (product) & 255, (product) >> 8, (release) & 255, (release) >> 8, 1, 2, 0, 1 } }
static const struct BtvLook btvLooks[2] = {
	BTV_LOOK(0x0a12, 0x0001, 0x0134, "Bluetooth Adapter", "Anathema"),
	/* the boot argument anbtlook=1: wanted here, for only then the service advertises. btv_maker() answers the commands that come with it */
	BTV_LOOK(0x0a5c, 0x21e8, 0x0066, "Bluetooth USB Host Controller", "Broadcom Corp."),
};
enum { EP_EVT = 0x81, EP_AIN = 0x82, EP_AOUT = 0x02, EP_SIN = 0x83, EP_SOUT = 0x03, BTV_ALTS = 6 };

#define BTV_ALT(n, size) \
	9, 4, 1, n, 2, 0xe0, 1, 1, 0, \
	7, 5, EP_SOUT, 1, size, 0, 1, \
	7, 5, EP_SIN, 1, size, 0, 1
static const uint8_t btvConfig[] = {
	9, 2, 177, 0, 2, 1, 0, 0xe0, 0,
	9, 4, 0, 0, 3, 0xe0, 1, 1, 0,
	7, 5, EP_EVT, 3, 16, 0, 1,
	7, 5, EP_AOUT, 2, 64, 0, 0,
	7, 5, EP_AIN, 2, 64, 0, 0,
	BTV_ALT(0, 0), BTV_ALT(1, 9), BTV_ALT(2, 17), BTV_ALT(3, 25), BTV_ALT(4, 33), BTV_ALT(5, 49)
};
static_assert(sizeof btvConfig == 177, "wTotalLength");

/* the descriptor of interface `itf` in setting `alt`, nullptr: there is none */
static inline const uint8_t *btvInterface(uint8_t itf, uint8_t alt)
{
	for (size_t i = 0; i + 2 <= sizeof btvConfig && btvConfig[i]; i += btvConfig[i])
		if (btvConfig[i + 1] == 4 && btvConfig[i + 2] == itf && btvConfig[i + 3] == alt)
			return btvConfig + i;
	return nullptr;
}

/* the endpoint `address` of that setting */
static inline const uint8_t *btvEndpoint(const uint8_t *itf, uint8_t address)
{
	const uint8_t *end = btvConfig + sizeof btvConfig;
	for (const uint8_t *p = itf ? itf + itf[0] : end; p + 2 <= end && p[0] && p[1] != 4; p += p[0])
		if (p[1] == 5 && p[2] == address)
			return p;
	return nullptr;
}
