// SPDX-License-Identifier: MIT
// AnathemaBTVirt.cpp: matches once on the PC itself and publishes our Bluetooth adapter. anbtvirt=0 switches it off, 1 takes every adapter,
// 2 (what it does without the argument) only those that need it, btway.h
// (a test build with the file always_on beside build.sh is always on). anbtlook=1 chooses the look with which macOS advertises, 0 the plain one; automatic has 0x98 without it (file: maker_on).
#include "mid.h"
#include <pexpert/pexpert.h>
#include "../shared/anx_off.h"

class AnathemaBTVirt : public IOService {
	OSDeclareDefaultStructors(AnathemaBTVirt)
public:
	IOService *probe(IOService *p, SInt32 *score) override;
	bool start(IOService *p) override;
	void stop(IOService *p) override;
};
OSDefineMetaClassAndStructors(AnathemaBTVirt, IOService)

enum btway_mode virtMode()
{
	if (anxOff("btvirt"))           /* AnathemaBTFirmware asks that, too, and takes every adapter itself */
		return BTWAY_OFF;
	uint32_t on = BTWAY_DEFAULT;
#ifdef VIRT_ALWAYS
	on = 1;
#endif
	PE_parse_boot_argn("anbtvirt", &on, sizeof on);
	return btway_mode(on);
}
uint8_t virtMaker()
{
	uint32_t look = btway_look(virtMode());
#ifdef VIRT_MAKER
	look = 1;
#endif
	PE_parse_boot_argn("anbtlook", &look, sizeof look);
	/* 1: the kind that is known to come On. The others are for tests: the revision itself, e.g. 0xb8 */
	return look == 1 ? 0x66 : look >= 0x60 && look <= 0xff ? (uint8_t)look : 0;
}
IOService *AnathemaBTVirt::probe(IOService *p, SInt32 *score) { return virtMode() != BTWAY_OFF ? IOService::probe(p, score) : nullptr; }
bool AnathemaBTVirt::start(IOService *p)
{
	if (!IOService::start(p))
		return false;
	LOG("started, built " __DATE__ " " __TIME__ "%s%s", virtMode() == BTWAY_AUTO ? ", only for adapters that need it" : "", virtMaker() ? ", in the look that advertises" : "");
	if (!gMid.up(this)) {
		IOService::stop(p);
		return false;
	}
	registerService();
	return true;
}
void AnathemaBTVirt::stop(IOService *p)
{
	gMid.down();            /* the device macOS saw has ended before us, as our client */
	IOService::stop(p);
}
