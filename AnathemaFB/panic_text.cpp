// SPDX-License-Identifier: MIT
// xnu's IOPlatformActions: a service with the property IOPlatformPanicAction is called while the kernel panics. On a PC that is after the
// log is written (kPEPanicDiagnosticsInProgress, ...Done) and right before the restart (kPEPanicRestartCPU), never at the panic's begin.
// The kernel has saved the log by then (SavePanicInfo comes before ...Done).
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <pexpert/pexpert.h>
#include "panic_text.h"
#include "panic_show.h"

extern "C" {
extern const unsigned char iso_font[256 * 16];
extern char *debug_buf_base, *debug_buf_ptr;
}

#define kPanicAction "IOPlatformPanicAction"
// Behind the disk drivers' actions, which may hang, and behind NVClean's, which waits at the restart too: the time is counted from the first
// call of all, so that both together take no longer. Before NVClean's last one (0x7fffffff), which restarts
static const uint32_t kOrder = 0x7ffffffe;

static uint64_t nowNS(void *) { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns; }
static void pause() { __builtin_ia32_pause(); }
static const PanicClock theClock = {nullptr, nowNS, pause};
static volatile uint64_t holdUntil;      // of all our screens together. 0: nobody has been called yet
static volatile bool drawnAny;
static uint32_t holdS = 60;

class AnathemaPanicText : public IOService {
	OSDeclareDefaultStructors(AnathemaPanicText)
public:
	volatile bool open;
	bool inside;
	void *fb;
	PanicShow show;

	IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *a, void *b, void *c, void *d) override
	{
		if (!name || strcmp(name->getCStringNoCopy(), kPanicAction)) return IOService::callPlatformFunction(name, wait, a, b, c, d);
		const uint32_t type = (uint32_t)(uintptr_t)b;
		if (!open || inside) return kIOReturnSuccess;    // inside: the drawing itself has crashed
		inside = true;
		if (!holdUntil) holdUntil = nowNS(nullptr) + holdS * 1000000000ull;
		PanicScreen s = {};
		if (show(fb, &s)) {
			char head[160];
			if (holdS) snprintf(head, sizeof head, "macOS has stopped because of a serious error (kernel panic). This PC restarts by itself in about %s.",
			                    holdS == 60 ? "a minute" : "a while");
			else snprintf(head, sizeof head, "macOS has stopped because of a serious error (kernel panic). This PC restarts by itself now.");
			PanicText t(s, iso_font, theClock);
			if (t.all(head, debug_buf_base, debug_buf_ptr)) drawnAny = true;
		}
		if (type == kPEPanicRestartCPU && drawnAny && holdS) panicHold(holdUntil, theClock);
		inside = false;
		return kIOReturnSuccess;
	}
	using IOService::callPlatformFunction;
};
OSDefineMetaClassAndStructors(AnathemaPanicText, IOService)

AnathemaPanicText *panicTextStart(IOService *on, void *fb, PanicShow show)
{
	AnathemaPanicText *t = OSTypeAlloc(AnathemaPanicText);
	if (!t || !t->init()) { OSSafeReleaseNULL(t); return nullptr; }
	PE_parse_boot_argn("anfb_panicwait", &holdS, sizeof(holdS));
	if (holdS > kPanicMaxS) holdS = kPanicMaxS;
	t->fb = fb;
	t->show = show;
	t->setProperty(kPanicAction, kOrder, 32);
	if (!t->attach(on)) { t->release(); return nullptr; }
	t->open = true;
	t->registerService(kIOServiceSynchronous);
	return t;
}

void panicTextStop(AnathemaPanicText *&t)
{
	if (!t) return;
	t->open = false;
	t->terminate(kIOServiceRequired | kIOServiceSynchronous);
	OSSafeReleaseNULL(t);
}
