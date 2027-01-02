// SPDX-License-Identifier: MIT
// What does a laptop's owner see while the display goes off and comes on again? Runs the driver's own setAttribute, displayPower,
// dropPicture, close, flip.h and panel_light.cpp (console_wake_parts.sh cuts them out, of any version) against a plane that takes a new
// address at the next blank, a light with registers, and WindowServer's and AnathemaPlatform's calls in every order.
// The boot's text lies in the firmware's screen, as the kernel leaves it there with -v.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <string>
#define CHECK(c) do { if (!(c)) { printf("console_wake_test.cpp:%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#include <has.inc>
#include <flip.h>
#include <paint_limit.h>

typedef int IOReturn; typedef uint32_t UInt32, IOSelect, IOOptionBits; typedef void *task_t;
enum { kIOReturnSuccess = 0, kIOReturnUnsupported = 1, kIOReturnNotAttached, kIOReturnBadArgument, kIOReturnNotResponding };
enum { kIOWSAA_Unaccelerated, kIOWSAA_Accelerated, kIOWSAA_From_Accelerated, kIOWSAA_To_Accelerated, kIOWSAA_Sleep, kIOWSAA_Transactional = 0x10, kIOWSAA_StateMask = 0xf };
enum { kIOPowerAttribute = 'powr', kIOMirrorAttribute = 'mirr', kIOWindowServerActiveAttribute = 'wsrv' };
enum { kIOFBNotifyWillSleep, kIOFBNotifyDidSleep, kIOFBNotifyWillWake, kIOFBNotifyDidWake, kIOServiceSynchronous = 0, kIOServiceRequired = 0 };
enum FBKind { kFBNone, kFBBochs, kFBIntelHSW, kFBIntelGen9, kFBVirtio, kFBSvga, kFBAmd, kFBIntelGen12 };
#define OSDeclareDefaultStructors(x)
#define OSDefineMetaClassAndStructors(x, y)
#define OSSafeReleaseNULL(x) ((x) = nullptr)
#define OSTypeAlloc(T) (new T())
#define OSDynamicCast(T, x) ((T *)(x))
static uint64_t now = 1000000;                         // ns
static uint64_t uptimeNS() { return now; }
static uint64_t mach_absolute_time() { return now; }
static void absolutetime_to_nanoseconds(uint64_t a, uint64_t *n) { *n = a; }
static void IOSleep(unsigned) {}
static bool verbose;
static void said(const char *s) { if (verbose) printf("    %s\n", s); }
#define FB_LOG(...) do { char b_[256]; snprintf(b_, sizeof b_, __VA_ARGS__); said(b_); } while (0)
#define IOLog(...) FB_LOG(__VA_ARGS__)
static bool PE_parse_boot_argn(const char *, void *, int) { return false; }
struct IOLock { bool held = false; };
static bool stopped;                                   // a panic: whoever takes a lock now waits for ever
static IOLock *IOLockAlloc() { return new IOLock; }
static void IOLockFree(IOLock *l) { delete l; }
static void IOLockLock(IOLock *l) { CHECK(!stopped && !l->held); l->held = true; }
static void IOLockUnlock(IOLock *l) { l->held = false; }
struct OSSymbol { const char *s; const char *getCStringNoCopy() const { return s; } };
struct OSObject {};
class IOTimerEventSource { public: uint64_t at = 0; void setTimeoutMS(uint32_t v) { at = now + v * 1000000ull; } void cancelTimeout() { at = 0; } };
class IOService : public OSObject {
public:
	virtual ~IOService() {}
	virtual void free() {}
	bool init() { return true; }
	void release() {}
	bool attach(IOService *) { return true; }
	void registerService(int) {}
	void terminate(int) {}
	std::map<std::string, uint64_t> props;
	void setProperty(const char *n, uint64_t v, int) { props[n] = v; }
	IOService *getProvider() { return this; }
	virtual IOReturn callPlatformFunction(const OSSymbol *, bool, void *, void *, void *, void *) { return kIOReturnUnsupported; }
	virtual IOReturn callPlatformFunction(const char *, bool, void *, void *, void *, void *) { return kIOReturnUnsupported; }
};
struct IOPCIAddressSpace { uint32_t bits; };
struct IOPCIBridge : IOService { uint32_t configRead32(IOPCIAddressSpace, int) { return 0x9cc38086; } };
struct IOPCIDevice : IOPCIBridge { int getBusNumber() { return 0; } int getDeviceNumber() { return 2; } int getFunctionNumber() { return 0; } };
struct FBHW {
	uint8_t *picture = nullptr;
	FBKind kind = kFBIntelHSW;
	bool bdw = true, staysLit = true, textOnly = false;
	IOPCIDevice *pci = nullptr;
	uint32_t head = 0, trans = 3;
	void *intel = this;
	bool powerStays = false, powerGoes = false;
	struct { uint32_t srcW, srcH; } modes[1] = {{64, 64}};
	uint32_t curMode = 0, stride = 256;
};
#include <panel_light.cpp>

// ---- the chip: home, and three screens of the pipe's own
enum Seen { dark = -1, black, text, old, fresh };        // black is what the driver paints: 0

static uint8_t screens[4][64 * 256];
static const uint32_t kHome = 0x1000, kOwn = 0x100000, kRoom = 0x10000;
static uint32_t wantAddr = kHome, liveAddr = kHome;
static Flip flip;
static uint32_t pLive(void *) { return liveAddr; }
static void pSet(void *, uint32_t a) { wantAddr = a; }
static FlipPlane pl{nullptr, pLive, pSet};
static std::map<uint32_t, uint32_t> regs;
static uint32_t rd(void *, uint32_t r) { return regs[r]; }
static void wr(void *, uint32_t r, uint32_t v) { CHECK(!stopped); regs[r] = v; }          // with the driver's lock
static uint32_t rawRd(void *, uint32_t r) { return regs[r]; }
static void rawWr(void *, uint32_t r, uint32_t v) { regs[r] = v; }
static bool lightOnNow() { return (regs[PanelPWM::CTL1] & PanelPWM::ON) && (regs[PanelPWM::CTL2] & 0xffff); }
static uint8_t *shownMem() { return liveAddr == kHome ? screens[0] : screens[1 + (liveAddr - kOwn) / kRoom]; }
static Seen seen() { return !lightOnNow() ? dark : (Seen)shownMem()[0]; }

static void intelFlipHome(FBHW *, bool program) { flipHome(&flip, &pl, program); }
static bool intelSetsModes(FBHW *) { return false; }
static bool intelSwitches(FBHW *) { return true; }
static bool intelPanel(FBHW *) { return true; }
static bool intelDark(FBHW *) { return false; }
static bool intelPower(FBHW *h, bool on) { if (!on && h->staysLit) return false; if (!on) intelFlipHome(h, true); return true; }
static bool intelWake(FBHW *, bool = true) { return true; }
static void intelIrqEnable(FBHW *, bool) {}
static bool intelFenceBack(FBHW *) { return true; }
#ifdef HAS_lightOn
static bool intelFlipped(FBHW *) { return flip.front >= 0; }
static uint64_t intelFlipFrames(FBHW *) { return flip.seq; }
#endif
#define NOTHING(n) static bool n(FBHW *, int = 0) { return true; }
NOTHING(virtioSleep) NOTHING(virtioWake) NOTHING(svgaSleep) NOTHING(svgaWake) NOTHING(bochsSleep) NOTHING(bochsWake) NOTHING(amdRest)
NOTHING(amdRise) NOTHING(amdSleep) NOTHING(amdWake) NOTHING(amdPower) NOTHING(virtioPipeRelease) NOTHING(amdFlipServer)

static bool gen12FlipRestore(FBHW *) { return true; }

struct Colours { void setLit(bool) {} void setAwake(bool) {} void setFrames(bool) {} };
struct Mirror { void inMirror(uint32_t) {} } noMirror;
struct IOFramebuffer : IOService {
	volatile unsigned char *fFrameBuffer = screens[0];
	IOReturn setAttribute(IOSelect, uintptr_t) { return kIOReturnSuccess; }
	void close() {}
	void handleEvent(int, void * = nullptr) {}
	void setProperty(const char *, unsigned long long, int) {}
	OSObject *getProperty(const char *) { return nullptr; }
	void removeProperty(const char *) {}
};
struct OSNumber : OSObject { uint32_t unsigned32BitValue() { return 0; } };
#include "../shared/intel_desk.h"
struct AnathemaFB : IOFramebuffer {
	FBHW hw;
	Colours *colours = nullptr;
	AnathemaPanelPWM *light = nullptr;
	IOTimerEventSource *lightTimer = nullptr, *plugTimer = nullptr, *darkTimer = nullptr, *wakeLook = nullptr, *refreshTimer = nullptr;
	bool poweredOff = false, displayOn = false, oldPicture = false, darkWake = false, flipsIn = false;
	uint64_t darkAt = 0, deskAt = 0, darkWakeAt = 0;
	uint32_t darkLooks = 0, darkLit = 0, wsaa = 0, deskLeft = 0;
	task_t deskTask = nullptr;
	int deskPid = 0;
	bool managed = true;
	bool metalOn() { return true; }
	bool cardAnswers() { return true; }
	void monitorSeen(bool) {}
	void darkWakeOver(const char *) { darkWake = false; }
	uint64_t uptimeMS() { return now / 1000000; }
	Mirror &mirror() { return noMirror; }
	void dropPicture(const char *);
	void displayPower(bool);
	void hardwareSleep();
	void hardwareWake(bool lit = true);
	void close();
	IOReturn setAttribute(IOSelect, uintptr_t);
	void lightOff(); void lightOn(); void noPicture(const char *);
	static void lightTick(OSObject *, IOTimerEventSource *);
};
#include <fb_parts.inc>

// ---- one MacBook
struct Mac {
	AnathemaFB fb;
	IOTimerEventSource timer;
	IOPCIDevice dev;
	uint64_t textMS = 0, blackMS = 0, oldMS = 0;      // for how long each was to be seen since clear()
	Mac()
	{
		now = 1000000; stopped = false;
		regs = {{PanelPWM::PP_STATUS, PanelPWM::ON}, {PanelPWM::CTL1, PanelPWM::ON | PanelPWM::OVERRIDE}, {PanelPWM::CTL2, 1000u << 16 | 600}};
		wantAddr = liveAddr = kHome;
		memset(screens, black, sizeof screens);
		memset(screens[0], text, sizeof screens[0]);
		flipInit(&flip, 3, kOwn, kRoom);
		fb.hw.pci = &dev;
#ifdef HAS_lightOn
		fb.light = panelLightStart(&fb, &fb.hw, PanelIO{nullptr, rd, wr}, PanelIO{nullptr, rawRd, rawWr});
		fb.lightTimer = &timer;
		panelLightTimer(fb.light, &timer);
#else
		fb.light = panelLightStart(&fb, &fb.hw, PanelIO{nullptr, rd, wr});
#endif
		CHECK(fb.light);
		platform(kPanelLightTake, 0);
		fb.setAttribute(kIOPowerAttribute, 2);
	}
	~Mac() { AnathemaPanelPWM *l = fb.light; stopped = l->lock->held = false; panelLightStop(fb.light); l->free(); delete l; }
	void platform(unsigned what, unsigned level) { CHECK(!fb.light->callPlatformFunction(kPanelLightCall, false, (void *)(uintptr_t)what, (void *)(uintptr_t)level, nullptr, nullptr)); }
	void clear() { textMS = blackMS = oldMS = 0; }
	void wait(unsigned ms)
	{
		while (ms--) {
			const Seen s = seen();
			textMS += s == text; blackMS += s == black; oldMS += s == old;
			now += 1000000;
			if (now / 1000000 % 16 == 0) liveAddr = wantAddr;      // the vertical blank
#ifdef HAS_lightOn
			if (timer.at && timer.at <= now) { timer.at = 0; AnathemaFB::lightTick(&fb, &timer); }
#endif
		}
	}
	void frame()                                                  // the accelerator brings one
	{
		for (auto &s : screens) if (&s != &screens[0]) for (uint8_t &b : s) if (b == fresh) b = old;
		const int i = flipBack(&flip, &pl);
		CHECK(i >= 0 && i < 3);
		memset(screens[1 + i], fresh, sizeof screens[0]);
		flipTo(&flip, &pl, i, kHome, now);
		wait(20);
	}
	void server(uint32_t st) { fb.setAttribute(kIOWindowServerActiveAttribute, st | kIOWSAA_Transactional); }
	void desktop() { server(kIOWSAA_Accelerated); for (int i = 0; i < 5; i++) frame(); CHECK(seen() == fresh); }
	// the three calls in the order given, 30 ms apart: more than a blank
	void calls(const char *order, bool on)
	{
		for (const char *c = order; *c; c++) {
			if (*c == 'w') server(on ? kIOWSAA_Accelerated : kIOWSAA_Sleep);
			if (*c == 'p') fb.setAttribute(kIOPowerAttribute, on ? 2 : 1);
			if (*c == 'l') platform(kPanelLightSet, on ? 80u : (unsigned)kPanelLightOff);
			wait(30);
		}
	}
};

static const char *const kOrders[] = {"wpl", "pwl", "wlp", "plw", "lwp", "lpw"};
struct Row { uint64_t offText, onText, onBlack, longest; };
static Row row(const char *off, const char *on)
{
	Mac m;
	m.desktop();
	Row r{};
	for (int n = 0; n < 3; n++) {
		m.clear();
		m.calls(off, false);
		CHECK(seen() == dark);
		m.wait(5000);
		CHECK(seen() == dark);
		r.offText += m.textMS;
		m.clear();
		m.calls(on, true);
		m.wait(900);                                         // WindowServer draws
		m.frame();
		CHECK(seen() == fresh && m.oldMS == 0);
		r.onText += m.textMS; r.onBlack += m.blackMS;
		if (m.blackMS > r.longest) r.longest = m.blackMS;
		m.desktop();
	}
	return r;
}

int main(int argc, char **argv)
{
	verbose = argc > 1 && !strcmp(argv[1], "-v");
	uint64_t offText = 0, onText = 0, onBlack = 0, longest = 0;
	for (const char *off : kOrders) for (const char *on : kOrders) {
		const Row r = row(off, on);
		offText += r.offText; onText += r.onText; onBlack += r.onBlack;
		if (r.longest > longest) longest = r.longest;
		if (verbose || !strcmp(off, on)) printf("  off %s, on %s: text %llu ms at switch-off, %llu ms at switch-on, lit but black %llu ms (3 rounds)\n", off, on,
		       (unsigned long long)r.offText, (unsigned long long)r.onText, (unsigned long long)r.onBlack);
	}
	printf("all orders: text %llu ms at switch-off, %llu ms at switch-on, black %llu ms\n", (unsigned long long)offText, (unsigned long long)onText, (unsigned long long)onBlack);
#ifndef HAS_lightOn
	return offText || onText ? 3 : 0;                     // an older version: only its row
#else
	CHECK(!offText && !onText && longest <= 16);          // lit with the frame, which the plane takes at the next blank

	for (const char *on : kOrders) {                      // nothing is drawn: lit after 2 s, though it is black
		Mac m; m.desktop(); m.calls("wpl", false); m.wait(60000);
		m.calls(on, true); m.wait(1800); CHECK(seen() == dark);
		m.wait(300); CHECK(seen() == black);
		m.frame(); CHECK(seen() == fresh);
	}
	{	// the brightness key while it is held: remembered, and used
		Mac m; m.desktop(); m.calls("wpl", false); m.calls("wpl", true); m.platform(kPanelLightSet, 30); CHECK(seen() == dark);
		m.frame(); CHECK(seen() == fresh && (regs[PanelPWM::CTL2] & 0xffff) == PanelPWM::duty(30, 1000));
		m.platform(kPanelLightSet, 60); CHECK((regs[PanelPWM::CTL2] & 0xffff) == PanelPWM::duty(60, 1000));      // and afterwards at once
	}
	{	// macOS dims on the way off, after the display went: the next wake is held all the same
		Mac m; m.desktop(); m.calls("wp", false); m.platform(kPanelLightSet, 10); m.platform(kPanelLightSet, kPanelLightOff); m.wait(9000); CHECK(seen() == dark);
		m.clear(); m.calls("wpl", true); m.wait(500); CHECK(seen() == dark); m.frame(); CHECK(seen() == fresh);
	}
	{	// put out again while held: stays out
		Mac m; m.desktop(); m.calls("wpl", false); m.calls("wpl", true); m.calls("lwp", false); m.wait(5000); CHECK(seen() == dark);
	}
	{	// only the light, by AnathemaPlatform
		Mac m; m.desktop(); m.calls("wpl", false); m.calls("wpl", true); m.calls("l", false); m.frame(); m.wait(5000); CHECK(seen() == dark);
	}
	{	// light asked for, and the display never comes: not dark for good
		Mac m; m.desktop(); m.calls("wpl", false); m.calls("l", true); m.wait(2100); CHECK(seen() == black);
	}
	for (int asleep = 0; asleep < 2; asleep++) {          // a panic while it is held, or asleep: lit at once, no lock taken, and the text is to be seen
		Mac m; m.desktop(); m.calls("wpl", false); if (!asleep) m.calls("wpl", true);
		CHECK(seen() == dark && m.fb.light->props.count("IOPlatformPanicAction"));
		m.fb.light->lock->held = stopped = true;
		const OSSymbol s{"IOPlatformPanicAction"};
		m.fb.light->callPlatformFunction(&s, false, nullptr, nullptr, nullptr, nullptr);
		memset(screens[0], text, sizeof screens[0]);
		CHECK(seen() == text);
	}
	{	// shutdown while it is held: WindowServer goes, its text is to be seen at once
		Mac m; m.desktop(); m.calls("wpl", false); m.calls("wpl", true); CHECK(seen() == dark);
		m.fb.close(); memset(screens[0], text, sizeof screens[0]); CHECK(seen() == text);
		m.calls("pl", false); m.calls("pl", true); CHECK(seen() == black);      // nobody draws any more: not held
	}
	{	// WindowServer falls back to drawing in software while it is held
		Mac m; m.desktop(); m.calls("wpl", false); m.calls("wpl", true); m.server(kIOWSAA_Unaccelerated); CHECK(seen() == black);
		memset(screens[0], fresh, sizeof screens[0]); CHECK(seen() == fresh);
		m.server(kIOWSAA_Unaccelerated); CHECK(seen() == fresh);                 // what software has drawn is not painted over
	}
	{	// boot: no WindowServer yet, the text stands, also over a display sleep's light
		Mac m; m.wait(100); CHECK(seen() == text);
		m.calls("l", false); m.calls("l", true); CHECK(seen() == text);
	}
	{	// the lid: system sleep and back
		Mac m; m.desktop(); m.clear(); m.server(kIOWSAA_Sleep); m.fb.setAttribute(kIOPowerAttribute, 0); m.platform(kPanelLightSet, kPanelLightOff);
		m.wait(3000); m.fb.setAttribute(kIOPowerAttribute, 2); m.platform(kPanelLightSet, 80); m.server(kIOWSAA_Accelerated); m.wait(700);
		CHECK(seen() == dark && !m.textMS); m.frame(); CHECK(seen() == fresh);
	}
	printf("console wake: ok\n");
	return 0;
#endif
}
