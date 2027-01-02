// SPDX-License-Identifier: MIT
// A graphics card without a driver of ours shows macOS through Apple's IONDRVFramebuffer, on the picture the firmware left. That
// one switches nothing off in display sleep, and a wake begins with what was on the screen before. This service is told by the
// power management when such a screen goes to sleep and wakes, and makes its memory black in between. Only the memory of the
// picture is written, no register of the card. Screens of any other class, ours and Apple's own, are left alone. anfbdark=0: off.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <pexpert/pexpert.h>
#include "paint_asleep.h"

static uint64_t darkNS()
{
	uint64_t ns;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns;
}

class AnathemaFirmwareDark : public IOService
{
	OSDeclareDefaultStructors(AnathemaFirmwareDark)
	IOWorkLoop *loop;
	IOTimerEventSource *timer;
	IONotifier *come, *gone;
	IOFramebuffer *fb;              // the firmware has one picture, so there is one
	IOMemoryMap *map;
	AsleepPaint paint;
	static const uint32_t kTurnMS = 20;
	static const uint64_t kWakeNS = 500000000ull, kDownNS = 2000000000ull, kFullNS = 50000000ull;

	volatile uint8_t *mem() { return (volatile uint8_t *)map->getVirtualAddress(); }
	static bool found(void *me, void *, IOService *s, IONotifier *);
	static bool lost(void *me, void *, IOService *s, IONotifier *);
	static IOReturn drop(OSObject *me, void *s, void *, void *, void *);
	static IOReturn state(OSObject *me, void *st, void *, void *, void *);
	static void tick(OSObject *me, IOTimerEventSource *t);
	uint64_t picture(uint32_t *row);
public:
	bool start(IOService *provider) override;
	void free() override;
	IOReturn powerStateWillChangeTo(IOPMPowerFlags, unsigned long st, IOService *from) override;
};
OSDefineMetaClassAndStructors(AnathemaFirmwareDark, IOService)

bool AnathemaFirmwareDark::start(IOService *provider)
{
	uint32_t want = 1;
	if (PE_parse_boot_argn("anfbdark", &want, sizeof want) && !want) return false;
	if (!IOService::start(provider)) return false;
	OSDictionary *a = serviceMatching("IOFramebuffer"), *b = serviceMatching("IOFramebuffer");
	if (a && b && (loop = IOWorkLoop::workLoop()) && (timer = IOTimerEventSource::timerEventSource(this, tick)) &&
	    loop->addEventSource(timer) == kIOReturnSuccess) {
		gone = addMatchingNotification(gIOTerminatedNotification, b, lost, this);
		if (gone) come = addMatchingNotification(gIOFirstPublishNotification, a, found, this);
	}
	OSSafeReleaseNULL(a);
	OSSafeReleaseNULL(b);
	if (!come) IOLog("AnathemaFirmwareDark: not started\n");
	return true;                    // stays for good, as the kext does
}

void AnathemaFirmwareDark::free()
{
	if (come) come->remove();
	if (gone) gone->remove();
	if (timer) { timer->cancelTimeout(); if (loop) loop->removeEventSource(timer); }
	OSSafeReleaseNULL(timer);
	OSSafeReleaseNULL(loop);
	OSSafeReleaseNULL(map);
	OSSafeReleaseNULL(fb);
	IOService::free();
}

bool AnathemaFirmwareDark::found(void *me, void *, IOService *s, IONotifier *)
{
	AnathemaFirmwareDark *d = (AnathemaFirmwareDark *)me;
	IOFramebuffer *f = OSDynamicCast(IOFramebuffer, s);
	const char *c = s->getMetaClass()->getClassName();
	if (!f || d->fb || (strcmp(c, "IONDRVFramebuffer") && strcmp(c, "AnathemaBootScreen"))) return true;
	f->retain();
	d->fb = f;
	f->registerInterestedDriver(d);
	IOLog("AnathemaFirmwareDark: %s: its memory goes black in display sleep\n", c);
	return true;
}

bool AnathemaFirmwareDark::lost(void *me, void *, IOService *s, IONotifier *)
{
	((AnathemaFirmwareDark *)me)->loop->runAction(drop, (AnathemaFirmwareDark *)me, s);
	return true;
}

IOReturn AnathemaFirmwareDark::drop(OSObject *me, void *s, void *, void *, void *)
{
	AnathemaFirmwareDark *d = (AnathemaFirmwareDark *)me;
	if (s != d->fb) return kIOReturnSuccess;
	d->paint.stop();
	d->timer->cancelTimeout();
	OSSafeReleaseNULL(d->map);
	OSSafeReleaseNULL(d->fb);
	return kIOReturnSuccess;
}

// The bytes of the picture, 0: not one we know how to make black. Asked at every sleep, mapped once
uint64_t AnathemaFirmwareDark::picture(uint32_t *row)
{
	IODisplayModeID mode;
	IOIndex depth;
	IOPixelInformation p;
	if (fb->getCurrentDisplayMode(&mode, &depth) != kIOReturnSuccess ||
	    fb->getPixelInformation(mode, depth, kIOFBSystemAperture, &p) != kIOReturnSuccess || p.bitsPerPixel != 32) return 0;
	*row = p.bytesPerRow;
	const uint64_t n = (uint64_t)p.bytesPerRow * p.activeHeight;
	if (!map) {
		IODeviceMemory *m = fb->getApertureRange(kIOFBSystemAperture);
		if (m) map = m->map(kIOMapWriteCombineCache);
		OSSafeReleaseNULL(m);
	}
	return map && n <= map->getLength() ? n : 0;
}

void AnathemaFirmwareDark::tick(OSObject *me, IOTimerEventSource *t)
{
	AnathemaFirmwareDark *d = (AnathemaFirmwareDark *)me;
	if (!d->map || !d->paint.more()) return;
	const bool first = !d->paint.all();
	const uint32_t ms = d->paint.turn(d->mem(), darkNS, kTurnMS * 1000000ull);
	if (first && d->paint.all()) IOLog("AnathemaFirmwareDark: black, %llu us by the quickest step\n", d->paint.pictureNS() / 1000);
	// the next pass later: what WindowServer had begun is drawn by then
	if (ms) t->setTimeoutMS(ms);
}

IOReturn AnathemaFirmwareDark::state(OSObject *me, void *to, void *, void *, void *)
{
	AnathemaFirmwareDark *d = (AnathemaFirmwareDark *)me;
	const unsigned long st = (unsigned long)(uintptr_t)to;
	if (!d->fb) return kIOReturnSuccess;
	if (st == 1) {
		if (d->paint.active()) return kIOReturnSuccess;
		uint32_t row = 0;
		const uint64_t bytes = d->picture(&row);
		d->paint.begin(bytes, row, 4);
		if (d->paint.active()) d->timer->setTimeoutMS(1);
		return kIOReturnSuccess;
	}
	// lit again, or the PC goes to sleep and the card with it: nothing is written later than this
	d->timer->cancelTimeout();
	if (!st && !d->paint.active()) {               // straight to sleep, the display was on: a wake would show what stands there now
		uint32_t row = 0;
		const uint64_t bytes = d->picture(&row);
		d->paint.begin(bytes, row, 1);
	}
	if (!d->paint.active() || !d->map) return kIOReturnSuccess;     // also the first start: the start picture stands
	const uint64_t t0 = darkNS(), old = d->paint.wake(d->mem(), darkNS, st ? kWakeNS : kDownNS, kFullNS);
	IOLog("AnathemaFirmwareDark: state %lu, %llu KB not black, %llu us\n", st, old >> 10, (darkNS() - t0) / 1000);
	return kIOReturnSuccess;
}

// Before the change, and it waits for the return: a sleep is only noted here, a wake finds black
IOReturn AnathemaFirmwareDark::powerStateWillChangeTo(IOPMPowerFlags, unsigned long st, IOService *from)
{
	if (from == fb && loop) loop->runAction(state, this, (void *)(uintptr_t)st);
	return IOPMAckImplied;
}
