// Host test of AnathemaFB.cpp's own functions: test.sh cuts them out of the file (fb_parts.inc: the bodies, fb_client.inc: who
// listens to interrupts, fb_sleep.inc: who lets the machine sleep) and they run here in a class with the same members and as much of IOKit as they touch.
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <atomic>
#include <thread>
static thread_local char threadMark;
static void *current_thread() { return &threadMark; }
#if __has_include("irq_client.h")
#include "irq_client.h"
#include "../shared/mirror_end.h"
#endif

#include "../shared/intel_desk.h"
#include "../shared/radeon_sleep.h"

#pragma GCC diagnostic ignored "-Wunused-function"      // of the kit below

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

typedef int IOReturn;
typedef uint32_t UInt32, IOSelect, IOOptionBits;
typedef int32_t SInt32, IOIndex;
typedef uint8_t UInt8;
typedef uint64_t IOByteCount;
enum : IOOptionBits { kSetTransform = 0x400, kRotateFlags = 0xf, kIOScaleRotateFlags = 0xf0 };
enum { kIOReturnSuccess = 0, kIOReturnBusy = 1, kIOReturnUnsupported = 2, kIOReturnBadArgument = 3, kIOReturnNoMemory = 4 };
enum { kIOFBVBLInterruptType = 1, kIOFBConnectInterruptType = 2, kIOFBMaxCursorWidth = 128, FB_CURSOR_DIM = 64 };
enum { kConnectionProbe = 0x70726f62 };
enum { kHardwareCursorDescriptorMajorVersion = 1, kHardwareCursorInfoMajorVersion = 1 };
enum { kIDEvVblank = 1, kIDEvHotplug = 2, kIDEvStorm = 8, kIDEvGTStorm = 16, kANFBNoCursor = 4, kANFBSleep = 16 };
// idisp.h
static uint32_t idEvVblank(uint32_t num) { return num ? 32u << (num - 1) : 1u; }
enum FBKind { kFBNone, kFBBochs, kFBIntelHSW, kFBIntelGen9, kFBVirtio, kFBSvga, kFBAmd, kFBIntelGen12 };
#include "paint_limit.h"
static uint64_t uptimeNS() { static uint64_t t; return t += 1000; }
#define FB_LOG(...) do { char b[256]; snprintf(b, sizeof b, __VA_ARGS__); } while (0)

static thread_local bool spinLock;       // IOFramebuffer holds one around the cursor calls
static bool noMemory;
static void *kitNew(size_t n)
{
	CHECK(!spinLock);                    // may block
	if (noMemory) return nullptr;
	return malloc(n);
}
#define IONew(T, n) ((T *)kitNew(sizeof(T) * (n)))
static void kitDelete(void *p) { CHECK(!spinLock); free(p); }
#define IODelete(p, T, n) kitDelete(p)
#define bzero(p, n) memset(p, 0, n)
enum { kIOFBUserRequestProbe = 1, kIOReturnNotFound = (int)0xe00002f0 };
#define OSSafeReleaseNULL(x) ((x) = nullptr)
static void IODelay(unsigned us) { usleep(us); }
static std::atomic<int> napped;
static void IOSleep(unsigned ms) { if (ms == 1) { napped++; usleep(1000); } }     // the wait for a listener's call; nothing else waits here
static uint64_t mach_absolute_time() { return 1; }

struct OSObject { int kept = 0; void retain() { kept++; } };
struct IOService : OSObject { virtual IOReturn requestProbe(IOOptionBits) { return kIOReturnUnsupported; } };
typedef void (*IOFBInterruptProc)(OSObject *, void *);
struct IOInterruptEventSource {};
struct IOFilterInterruptEventSource : IOInterruptEventSource {};
struct IOTimerEventSource { uint32_t ms = 0; void setTimeoutMS(uint32_t v) { ms = v; } void cancelTimeout() { ms = 0; } };
struct IOWorkLoop {
	bool held = false;
	template <typename F> IOReturn runAction(F f, OSObject *o, void *a = nullptr, void *b = nullptr)
	{
		held = true;
		const IOReturn r = f(o, a, b, nullptr, nullptr);
		held = false;
		return r;
	}
};
struct IOHardwareCursorDescriptor { int majorVersion, width, height, bitDepth; };
struct IOHardwareCursorInfo { int majorVersion; uint32_t cursorWidth, cursorHeight, cursorHotSpotX, cursorHotSpotY; UInt8 *hardwareCursorData; };

struct IOPCIDevice { uint64_t getRegistryEntryID() { return 1; } };
struct FBHW {
	uint8_t *picture = nullptr;      // hw.h
	FBKind kind;
	uint16_t deviceID;
	bool bdw, staysLit = false;
	IOPCIDevice *pci;
	uint32_t head;
	void *intel;
	uint32_t flags, modeCount, edidLen;
	bool hwCursor, powerStays, powerGoes, textOnly = false;
	uint8_t edid[256];
	struct { uint32_t srcW, srcH; } modes[1];
	uint32_t curMode, stride;
};
static bool radeonMay, radeonOff;
static int stops, replugs, replugSays = 3, shown;
static uint32_t plane[64 * 64];
static bool intelStart(FBHW *h) { h->hwCursor = !(h->flags & kANFBNoCursor); return true; }
static bool svgaStart(FBHW *) { return true; }
static bool bochsStart(FBHW *) { return true; }
static bool virtioStart(FBHW *) { return true; }
static uint32_t scanouts = 1;
static uint32_t virtioScanouts(FBHW *) { return scanouts; }
static void virtioCursorHide(FBHW *) {}
static bool flipped;                   // a flipped buffer is on the screen
static void virtioPipeRelease(FBHW *) { flipped = false; }
static void intelFlipHome(FBHW *, bool program) { if (program) flipped = false; }
static void gen12FlipRestore(FBHW *) { flipped = false; }
static const uint8_t *virtioEdidBlock(FBHW *, uint32_t) { return nullptr; }
// a laptop panel's light (panel_light.h): let go of before the chip is
struct PanelIO {};
struct AnathemaPanelPWM {} aLight;
static int lights, lightsLate;
static PanelIO intelPanelIO(FBHW *, bool = false) { return {}; }
static AnathemaPanelPWM *panelLightStart(void *, FBHW *, const PanelIO &, const PanelIO &) { lights++; return &aLight; }
static void panelLightStop(AnathemaPanelPWM *&l) { if (l) { lights--; if (stops) lightsLate++; } l = nullptr; }
// the panic text (panic_text.h) draws on the chip as well
struct AnathemaPanicText {} aPanic;
struct PanicScreen;
static int panics, panicsLate;
static AnathemaPanicText *panicTextStart(void *, void *, bool (*)(void *, PanicScreen *)) { panics++; return &aPanic; }
static void panicTextStop(AnathemaPanicText *&t) { if (t) { panics--; if (stops) panicsLate++; } t = nullptr; }
static void intelStop(FBHW *) { stops++; }
static void svgaStop(FBHW *) { stops += 100; }
static void bochsStop(FBHW *) {}
static bool amdStart(FBHW *) { return false; }
static void amdStop(FBHW *) {}
static bool gen12Up = true;
static bool gen12Start(FBHW *) { return gen12Up; }
static uint32_t irqSays = kIDEvVblank, outputsN = 1;
static uint32_t intelIrq(FBHW *) { return irqSays; }
static int probes;
struct IntelLook { int step; };
static IntelLook theLook;
static IOWorkLoop *gate;              // IOFramebuffer's, while a test watches it
static bool looking, askNone;         // askNone: nobody there to ask
static void (*whileAsked)();
static IntelLook *intelLookBegin(FBHW *, bool probe, int *r)
{
	CHECK(!gate || gate->held);
	replugs++; probes += probe;
	if (askNone) { *r = replugSays; return nullptr; }
	theLook.step = 1;
	return &theLook;
}
static void intelLookAsk(FBHW *, IntelLook *l)
{
	CHECK(!gate || !gate->held);       // seconds: macOS opens screens, moves the cursor and switches the power under that lock
	CHECK(l->step++ == 1);
	if (whileAsked) whileAsked();
}
static int intelLookEnd(FBHW *, IntelLook *l) { CHECK(!gate || gate->held); CHECK(l->step == 2); l->step = 0; return replugSays; }
static bool intelLooking(FBHW *) { return looking; }
static bool there = true;
static bool intelMonitorThere(FBHW *) { return there; }
static bool empty;
static bool intelNoMonitor(FBHW *) { return empty; }
static bool virtioNoMonitor(FBHW *) { return empty; }
static bool setsModes = true;
static bool chipUp, chipIrq, chipDark = true;
static uint8_t shownRows[64 * 256];     // what the screen shows while it is lit
static uint32_t oldRows()
{
	uint32_t n = 0;
	for (uint8_t b : shownRows) n += b != 0;
	return n;
}
static uint32_t litOld;                 // old bytes in the memory when the output was lit or put out
static bool intelPower(FBHW *, bool on) { litOld = oldRows(); return !(chipDark = !(on && chipUp)); }
static bool intelDark(FBHW *) { return chipDark; }
static bool intelShows(FBHW *) { return !chipDark; }
static bool switches;
static bool intelSwitches(FBHW *) { return switches; }
static bool wakeLights;            // the driver before the dark wake was known
static bool intelWake(FBHW *, bool lit) { return !(chipDark = !(chipUp && (lit || wakeLights))); }
static bool intelFenceBack(FBHW *) { return true; }
static int panelLit;
static bool intelFlipped(FBHW *) { return flipped; }
static void virtioSleep(FBHW *) {} static bool virtioWake(FBHW *) { return true; }
static void svgaSleep(FBHW *) {} static bool svgaWake(FBHW *) { return true; }
static void bochsSleep(FBHW *) {} static bool bochsWake(FBHW *) { return true; }
static int amdLitAt = -1;
static bool amdRest(FBHW *) { amdLitAt = 0; return true; } static bool amdRise(FBHW *, bool lit) { amdLitAt = lit; return true; }
static bool amdSleep(FBHW *, bool) { return true; } static bool amdWake(FBHW *, bool lit = true) { amdLitAt = lit; return true; } static bool amdShows(FBHW *) { return amdLitAt > 0; }
static bool amdPower(FBHW *, bool on) { amdLitAt = on; return true; }
static void intelIrqEnable(FBHW *, bool on) { chipIrq = on; }
static bool intelSetsModes(FBHW *) { return setsModes; }
static bool panelOurs;
static bool intelPanel(FBHW *h) { return h->bdw && panelOurs; }
static bool intelSeesUnplug(FBHW *) { return true; }
#define kReportsUnplug "AnathemaReportsUnplug"
static bool changed;
static uint32_t lookIn;
static bool intelSocketsChanged(FBHW *) { return changed; }
static uint32_t intelLookAgain(FBHW *) { return lookIn; }
static uint32_t intelNobody(FBHW *, uint32_t *, uint32_t *) { return 0; }
static uint32_t intelDry(FBHW *) { return 0; }
static void intelFlipCheck(FBHW *) {}
static bool intelIrqCheck(FBHW *) { return false; }
static const char *intelGoneNews(FBHW *) { return nullptr; }
static const uint32_t *intelIrqSaw(FBHW *) { static const uint32_t none[6] = {}; return none; }
static bool intelCursorImage(FBHW *, const uint32_t *p) { memcpy(plane, p, sizeof plane); shown++; return true; }

static int painted;
struct IOFramebuffer : IOService {
	volatile unsigned char *fFrameBuffer = nullptr;
	void close() { if (fFrameBuffer) painted++; }        // it paints the screen black
	IOReturn requestProbe(IOOptionBits options) { probes++; probeOptions = options; return kIOReturnSuccess; }
	int probes = 0;
	IOOptionBits probeOptions = 0;
	bool startsUp = true;
	bool start(IOService *) { return startsUp; }
	IOReturn setAttributeForConnection(IOIndex, IOSelect, uintptr_t) { return kIOReturnUnsupported; }
	bool convertCursorImage(void *, IOHardwareCursorDescriptor *d, IOHardwareCursorInfo *i)
	{
		CHECK(d->width == 64);
		i->cursorWidth = 2;
		i->cursorHeight = 2;
		for (uint32_t k = 0; k < 4; k++) ((uint32_t *)i->hardwareCursorData)[k] = k + 1;
		return true;
	}
	IOReturn registerForInterruptType(IOSelect, IOFBInterruptProc, OSObject *, void *, void **) { return kIOReturnUnsupported; }
	IOReturn unregisterInterrupt(void *) { return kIOReturnBadArgument; }
};
static const char *const kIOFBGammaWidthKey = "IOFBGammaWidth", *const kIOFBGammaCountKey = "IOFBGammaCount";
struct AnaRamp; static int intelColour(FBHW *, const AnaRamp *, bool) { return 2; }
struct AnathemaFBColourScreen { static inline bool chip; static AnathemaFBColourScreen *make(void *, const char *, bool c) { static AnathemaFBColourScreen one; chip = c; return noMemory ? nullptr : &one; }
	void hardware(int (*)(void *, const AnaRamp *, bool), void *) {} void again() {}
	int lit = -1; bool awake = true; void setLit(bool v) { lit = v; } void setAwake(bool v) { awake = v; if (v) lit = 1; } };
struct AnathemaFB : IOFramebuffer {
	FBHW hw = {};
	uint32_t *cursorTmp = nullptr, *cursorPlane = nullptr;
#include "fb_client.inc"
#include "fb_sleep.inc"
	bool radeonMaySleep() { return radeonMay; }
	bool radeonSleepsOff() { return radeonOff; }
	IOFilterInterruptEventSource *irqSource = nullptr;
	bool hasVblank() { return irqSource || (first && first->irqSource); }
	AnathemaFB *heads[2] = {}, *first = nullptr;
	uint32_t headCount = 0;
	uint32_t outputs() { return hw.kind == kFBVirtio ? scanouts : hw.intel ? outputsN : 1; }
	void blanked() { vblanks++; vblankAt = 1; irqClient[0].call(); }
	IOTimerEventSource *plugTimer = nullptr, *darkTimer = nullptr, *refreshTimer = nullptr;
	bool managed = false;
	static void stillDark(OSObject *owner, IOTimerEventSource *t);
	IOTimerEventSource *wakeLook = nullptr;
	bool darkWake = false, displayOn = false;
	uint64_t darkWakeAt = 0, saidLooks = ~0ull, saidLit = ~0ull;
	uint32_t darkLooks = 0, darkLit = 0;
	void hardwareSleep();
	void hardwareWake(bool lit = true);
	void displayPower(bool on);
	bool oldPicture = false;
	void dropPicture(const char *when);
	// the panel's light while there is no picture: console_wake_test.cpp
	bool flipsIn = false;
	void lightOff() {}
	void lightOn() { panelLit++; }
	void noPicture(const char *) { flipsIn = false; }
	void darkWakeOver(const char *how);
	static void darkWakeLook(OSObject *owner, IOTimerEventSource *t);
	uint32_t gtStormsSaid = 0, irqBack = 0, drySeen = 0, drySaid = 0, nobodySeen = 0, nobodySaid = 0;
	MirrorEnd mirrorEnd = {};
	MirrorEnd &mirror() { return first ? first->mirrorEnd : mirrorEnd; }
	uint64_t nowNS() { return ms * 1000000; }
	void mirrorLook();
	static void flipTick(OSObject *owner, IOTimerEventSource *t);
	bool plugAsked = true, probeAsked = false;
	void probeAsk();
	IOReturn setAttributeForConnection(IOIndex index, IOSelect attribute, uintptr_t value);
	uint32_t gtStorms = 0;
	IOWorkLoop loop;
	uint64_t vblanks = 0, vblankAt = 0;
	AnathemaPanelPWM *light = nullptr;
	AnathemaPanicText *panicText = nullptr;
	static bool panicScreen(void *, PanicScreen *) { return false; }
	bool poweredOff = false, monitorIn = false, seen = false;
	void monitorSeen(bool there) { seen = there; }
	uint64_t goneAt = 0, ms = 5000;
	uint64_t uptimeMS() { return ms; }
	uint64_t darkAt = 0, swapAt = 0;
	bool only = false;
	bool onlyScreen() { return only; }
	bool locked = true;
	bool sessionLocked() { return locked; }
	uint32_t pullLeft();
	void monitorBack();
	uint32_t swapLeft();
	bool noMonitor();
	IOWorkLoop *getWorkLoop() { return &loop; }
	int accelIndex = -1;
	void setLocation(const char *) {}
	AnathemaFBColourScreen *colours = nullptr;
	bool metal = false;
	unsigned gammaWidth = 0, gammaCount = 0;
	bool metalOn() const { return metal; }
	int shadows = 0;
	void gen12Shadow() { shadows++; }
	void setProperty(const char *key, unsigned long long v, int = 0)
	{
		if (!strcmp(key, "AnathemaFBDarkWakeLooks")) saidLooks = v;
		if (!strcmp(key, "AnathemaFBDarkWakeLit")) saidLit = v;
		if (!strcmp(key, "IOAccelIndex")) accelIndex = (int)v;
		if (key == kIOFBGammaWidthKey) gammaWidth = (unsigned)v;
		if (key == kIOFBGammaCountKey) gammaCount = (unsigned)v;
	}
	static bool virtioCursorImage(void *, IOHardwareCursorInfo *) { return false; }
	uint64_t deskAt = 1;
	void *deskTask = this;
	bool there = true;
	bool cardAnswers() { return there; }
	void close();
	IOReturn requestProbe(IOOptionBits options);
	bool start(IOService *provider);
	IOReturn setCursorImage(void *cursorImage);
	static bool irqFilter(OSObject *owner, IOFilterInterruptEventSource *);
	static void plugSettled(OSObject *owner, IOTimerEventSource *);
	IOReturn registerForInterruptType(IOSelect type, IOFBInterruptProc proc, OSObject *target, void *ref, void **interruptRef);
	IOReturn unregisterInterrupt(void *interruptRef);
	IOReturn getDDCBlock(IOIndex, UInt32 block, IOSelect, IOOptionBits, UInt8 *data, IOByteCount *length);
	struct CursorLog { uint32_t frame, w, h, hx, hy; bool ok; } curLog[8], curLogLast;      // virtio's
	uint32_t curLogN = 0, curLogDone = 0;
	struct Priv { struct { int width, height; } cursorSize[2]; struct { int x, y; } hotSpot[2]; } *priv = nullptr;
	bool grouped = true;
	bool getProperty(const char *key) { return !strcmp(key, "IOFBDependentID") && grouped; }
	IOFramebuffer *accel = nullptr;              // stands for the accelerator, which has requestProbe as well
	IOService *accelerator() { return accel; }
	void showToAccelerator();
	AnathemaFB() { memset((void *)irqClient, 0, sizeof irqClient); }
};
#include "fb_parts.inc"

static void testCursor()
{
	AnathemaFB fb;
	IOService pci;
	int chip;
	fb.hw.kind = kFBIntelHSW;
	fb.hw.intel = &chip;
	CHECK(fb.start(&pci) && fb.hw.hwCursor);
	for (int may = 0; may < 2; may++) for (int off = 0; off < 2; off++) {	// radeonsleep=: the chip rests with its power, or is started again; never both
		AnathemaFB r;
		radeonMay = may, radeonOff = off;
		CHECK(r.start(&pci) && r.hw.powerGoes == (may && off) && r.hw.powerStays == (may && !off));
	}
	radeonMay = radeonOff = false;
	spinLock = true;
	CHECK(fb.setCursorImage(nullptr) == kIOReturnSuccess);
	spinLock = false;
	CHECK(shown == 1 && plane[0] == 1 && plane[1] == 2 && plane[2] == 0 && plane[64] == 3 && plane[65] == 4 && plane[128] == 0);
	AnathemaFB none;                      // no memory: macOS draws the pointer itself
	none.hw = FBHW{};
	none.hw.kind = kFBIntelHSW;
	none.hw.intel = &chip;
	noMemory = true;
	CHECK(none.start(&pci) && none.setCursorImage(nullptr) == kIOReturnUnsupported);
	noMemory = false;
	free(fb.cursorPlane);
}

// colour tables: only where the card shows the very memory macOS draws into, and then macOS is told that they are taken
static void testColours()
{
	IOService pci;
	int chip;
	const struct { FBKind kind; bool intel, metal, memory, want; } cases[] = {
		{ kFBBochs, false, false, true, true }, { kFBBochs, false, false, false, false }, { kFBIntelHSW, true, false, true, true },
		{ kFBIntelHSW, true, true, true, false }, { kFBSvga, false, false, true, false }, { kFBSvga, false, true, true, false },
	};
	for (const auto &c : cases) {
		AnathemaFB fb;
		fb.hw.kind = c.kind;
		if (c.intel) fb.hw.intel = &chip;
		fb.metal = c.metal;
		noMemory = !c.memory;
		CHECK(fb.start(&pci) && !!fb.colours == c.want);
		CHECK(!c.want || AnathemaFBColourScreen::chip == !!c.intel);     // on by default only for a chip with a table of its own
		CHECK(fb.gammaWidth == (c.want ? 16u : 0u) && fb.gammaCount == (c.want ? 256u : 0u));
		noMemory = false;
		free(fb.cursorPlane);
	}
}

static void testStartRefused()
{
	IOService pci;
	int chip;
	AnathemaFB fb;
	fb.startsUp = false;
	fb.hw.kind = kFBIntelHSW;
	fb.hw.intel = &chip;
	stops = lights = lightsLate = panics = panicsLate = 0;
	CHECK(!fb.start(&pci) && stops == 1);
	CHECK(!lights && !lightsLate && !fb.light);
	CHECK(!panics && !panicsLate && !fb.panicText);
	free(fb.cursorPlane);
	AnathemaFB vm;
	vm.startsUp = false;
	vm.hw.kind = kFBSvga;
	stops = 0;
	CHECK(!vm.start(&pci) && stops == 100 && !lights && !panics);
}

// the memory for Metal's frames on Intel's Gen12: once, for a display that started, and for no other card
static void testShadow()
{
	IOService pci;
	for (int k = kFBNone; k <= kFBIntelGen12; k++) for (int up = 0; up < 2; up++) {
		AnathemaFB fb;
		fb.hw.kind = (FBKind)k;
		gen12Up = up;
		bool started = fb.start(&pci);
		CHECK(fb.shadows == (k == kFBIntelGen12 && up));
		if (k == kFBIntelGen12) CHECK(started == !!up);
		free(fb.cursorPlane);
	}
	gen12Up = true;
}

// Two outputs on one card: each says its number, else macOS takes both monitors for the same one (unit 0) and forgets how they were arranged.
static void testTwoOutputs()
{
	IOPCIDevice card;
	IOService pci;
	scanouts = 2;
	for (uint32_t head = 0; head < 2; head++) {
		AnathemaFB fb;
		fb.hw.kind = kFBVirtio;
		fb.hw.head = head;
		fb.hw.pci = &card;
		CHECK(fb.start(&pci) && fb.accelIndex == (int)head);
		free(fb.cursorPlane);
	}
	scanouts = 1;
}

struct Listener : OSObject { std::atomic<bool> alive{true}; std::atomic<int> calls{0}; };
static std::atomic<int> deadCalls;
static void vblank(OSObject *t, void *)
{
	Listener *l = (Listener *)t;
	l->calls++;
	usleep(50);
	if (!l->alive) deadCalls++;
}

// the one who listens goes away while interrupts keep coming on another CPU
static void testClient()
{
	AnathemaFB fb;
	IOFilterInterruptEventSource src;
	fb.irqSource = &src;
	std::atomic<bool> end{false};
	std::thread chip([&] { while (!end) AnathemaFB::irqFilter(&fb, nullptr); });
	static Listener who[200];
	for (Listener &l : who) {
		void *ref = nullptr;
		CHECK(fb.registerForInterruptType(kIOFBVBLInterruptType, vblank, &l, nullptr, &ref) == kIOReturnSuccess);
		while (!l.calls) {}
		CHECK(fb.unregisterInterrupt(ref) == kIOReturnSuccess);
		l.alive = false;
	}
	end = true;
	chip.join();
	CHECK(deadCalls == 0);
}

// a listener's call that hangs about until it is let go (its thread is off the CPU), or that takes itself off the list
struct Slow : OSObject {
	AnathemaFB *fb = nullptr;
	void *volatile ref = nullptr;
	std::atomic<int> in{0}, out{0}, back{0};
	std::atomic<bool> hold{false}, self{false};
};
static void slow(OSObject *t, void *)
{
	Slow *l = (Slow *)t;
	l->in++;
	if (l->self.exchange(false)) { CHECK(l->fb->unregisterInterrupt(l->ref) == kIOReturnSuccess); l->back++; }
	else while (l->hold) usleep(100);
	l->out++;
}

static void testSlowListener()
{
	// vblank from the chip, hot plug from a thread, each in the middle of a call when the driver ends; then the same with the
	// display off and the machine asleep before. Nobody may be in the listener once it is let go
	for (int asleep = 0; asleep < 2; asleep++) for (int type = 0; type < 2; type++) {
		AnathemaFB fb;
		Slow l;
		IOFilterInterruptEventSource src;
		fb.irqSource = &src;
		fb.hw.kind = type ? kFBSvga : kFBIntelHSW;
		void *ref = nullptr;
		CHECK(fb.registerForInterruptType(type ? kIOFBConnectInterruptType : kIOFBVBLInterruptType, slow, &l, nullptr, &ref) == kIOReturnSuccess);
		l.hold = true;
		std::atomic<bool> end{false};
		std::thread caller([&] { do if (type) fb.monitorBack(); else AnathemaFB::irqFilter(&fb, nullptr); while (!end); });
		while (!l.in) usleep(100);
		if (asleep) { fb.displayPower(false); fb.hardwareSleep(); }        // these don't wait for it
		CHECK(!l.out);
		std::thread late([&] { usleep(400000); l.hold = false; });
		CHECK(fb.unregisterInterrupt(ref) == kIOReturnSuccess);
		const int in = l.in, out = l.out;
		CHECK(in == out && !l.kept);
		usleep(2000);                                                      // the interrupt keeps coming, to nobody
		CHECK(l.in == in);
		if (asleep) fb.hardwareWake();
		end = true;
		caller.join();
		late.join();
		CHECK(l.in == in);
	}
	// off the list from inside its own call: back at once, and the place is free for the next one
	AnathemaFB fb;
	Slow l;
	fb.hw.kind = kFBSvga;
	l.fb = &fb;
	CHECK(fb.registerForInterruptType(kIOFBConnectInterruptType, slow, &l, nullptr, (void **)&l.ref) == kIOReturnSuccess);
	napped = 0;
	l.self = true;
	fb.monitorBack();
	CHECK(!napped && l.in == 1 && l.back == 1 && l.out == 1 && !l.kept && !fb.irqClient[1].kept);
	fb.monitorBack();
	CHECK(l.in == 1);
	// the same while another CPU is in a call too: waiting could be for ever, if that one wants the same. So the listener stays
	CHECK(fb.registerForInterruptType(kIOFBConnectInterruptType, slow, &l, nullptr, (void **)&l.ref) == kIOReturnSuccess);
	l.hold = true;
	std::thread other([&] { fb.monitorBack(); });
	while (l.in != 2) usleep(100);
	l.self = true;
	fb.monitorBack();
	CHECK(!napped && l.back == 2 && l.out == 2 && l.kept == 1);
	CHECK(fb.registerForInterruptType(kIOFBConnectInterruptType, slow, &l, nullptr, (void **)&l.ref) == kIOReturnBusy);
	l.hold = false;
	other.join();
	CHECK(l.out == 3);
	// a call that never ends: given up on, the listener stays and its place isn't used again
	FBIrqClient<IOFBInterruptProc, OSObject> c;
	memset((void *)&c, 0, sizeof c);
	Slow dead;
	dead.hold = true;
	CHECK(c.take(slow, &dead, nullptr));
	std::thread stuck([&] { c.call(); });
	while (!dead.in) usleep(100);
	uint32_t asked = 0;
	CHECK(!c.drop([&](uint32_t n) { asked = n; return n < 20; }, [](OSObject *o) { o->retain(); }));
	CHECK(asked == 20 && dead.kept == 1 && !c.take(slow, &l, nullptr));
	dead.hold = false;
	stuck.join();
	CHECK(!c.running);
}

// Intel, two outputs: numbers of their own, each hears only its own vblanks, through the one interrupt
static void testTwoIntel()
{
	AnathemaFB a, b;
	IOFilterInterruptEventSource src;
	IOService pci;
	int chip;
	a.hw.kind = b.hw.kind = kFBIntelGen9;
	a.hw.intel = b.hw.intel = &chip;
	IOPCIDevice dev;
	a.hw.pci = b.hw.pci = &dev;
	CHECK(a.start(&pci) && a.accelIndex == -1);      // one output: as ever
	outputsN = 2;
	b.hw.head = 1;
	b.first = &a;
	CHECK(a.start(&pci) && b.start(&pci) && a.accelIndex == 0 && b.accelIndex == 1);
	Listener la, lb;
	void *ra = nullptr, *rb = nullptr;
	CHECK(b.registerForInterruptType(kIOFBVBLInterruptType, vblank, &lb, nullptr, &rb) != kIOReturnSuccess);     // no interrupt, no vblanks
	a.irqSource = &src;
	a.heads[0] = &b;
	a.headCount = 1;
	CHECK(a.registerForInterruptType(kIOFBVBLInterruptType, vblank, &la, nullptr, &ra) == kIOReturnSuccess &&
	      b.registerForInterruptType(kIOFBVBLInterruptType, vblank, &lb, nullptr, &rb) == kIOReturnSuccess);
	irqSays = kIDEvVblank;
	CHECK(!AnathemaFB::irqFilter(&a, nullptr) && a.vblanks == 1 && !b.vblanks && la.calls == 1 && !lb.calls);
	irqSays = idEvVblank(1);
	CHECK(!AnathemaFB::irqFilter(&a, nullptr) && a.vblanks == 1 && b.vblanks == 1 && la.calls == 1 && lb.calls == 1);
	irqSays = kIDEvVblank | idEvVblank(1) | kIDEvHotplug;
	CHECK(AnathemaFB::irqFilter(&a, nullptr) && a.vblanks == 2 && b.vblanks == 2);
	CHECK(a.unregisterInterrupt(ra) == kIOReturnSuccess && b.unregisterInterrupt(rb) == kIOReturnSuccess);
	irqSays = kIDEvVblank;
	outputsN = 1;
	free(a.cursorPlane);
	free(b.cursorPlane);
}

// mirroring has ended on an Intel card: the output that kept its size asks macOS to draw it in full, once, by its own tick
static void testMirrorEnd()
{
	AnathemaFB a, b;
	IOFilterInterruptEventSource src;
	IOTimerEventSource t, plug;
	int chip;
	Listener la, lb;
	void *ra = nullptr, *rb = nullptr;
	AnathemaFB *const both[] = {&a, &b};
	for (AnathemaFB *fb : both) { fb->hw.kind = kFBIntelGen9; fb->hw.intel = &chip; fb->plugTimer = &plug; }
	a.irqSource = &src;
	b.hw.head = 1;
	b.first = &a;
	CHECK(a.registerForInterruptType(kIOFBConnectInterruptType, vblank, &la, nullptr, &ra) == kIOReturnSuccess &&
	      b.registerForInterruptType(kIOFBConnectInterruptType, vblank, &lb, nullptr, &rb) == kIOReturnSuccess);
	a.mirror().inMirror(0);
	b.mirror().inMirror(1);
	b.mirror().newMode(1, b.nowNS());
	auto ticks = [&] { AnathemaFB::flipTick(&b, &t); AnathemaFB::flipTick(&a, &t); CHECK(t.ms == 1000); };
	ticks();
	CHECK(!la.calls && !lb.calls);                  // not in the middle of the change
	a.ms = b.ms = 6000;
	a.poweredOff = true;
	ticks();
	CHECK(!la.calls && !lb.calls);                  // off: when it is on again
	a.poweredOff = false;
	ticks();
	ticks();
	CHECK(la.calls == 1 && !lb.calls);
	CHECK(a.unregisterInterrupt(ra) == kIOReturnSuccess && b.unregisterInterrupt(rb) == kIOReturnSuccess);
}

static void testPlugAsleep()
{
	AnathemaFB fb;
	IOTimerEventSource t;
	fb.plugTimer = &t;
	fb.poweredOff = true;
	replugs = 0;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(replugs == 0 && t.ms);         // not at a chip that is off, but later
	fb.poweredOff = false;
	t.ms = 0;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(replugs == 1 && !t.ms);
	// no interrupt: a look of our own every now and then, and work only when a socket has changed
	lookIn = 2000;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(replugs == 1 && t.ms == 2000);
	changed = true;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(replugs == 2 && t.ms == 2000);
	changed = false;
	lookIn = 0;
}

// A silent monitor is asked without IOFramebuffer's lock, and what happens meanwhile isn't lost
static void testSlowLook()
{
	static AnathemaFB fb;
	IOTimerEventSource t;
	fb.plugTimer = &t;
	gate = fb.getWorkLoop();
	CHECK(gate);
	replugs = probes = 0; replugSays = 4; lookIn = 2000;
	fb.plugAsked = true;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(replugs == 1 && !fb.plugAsked && t.ms == 2000 && !theLook.step);
	// a cable is moved while it is asked: looked at again, soon
	whileAsked = [] { fb.plugAsked = true; };
	fb.plugAsked = true;
	AnathemaFB::plugSettled(&fb, &t);
	whileAsked = nullptr;
	CHECK(replugs == 2 && fb.plugAsked && t.ms == 500);
	// cut off: the event or the question stays what it was
	replugSays = 0;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(replugs == 3 && fb.plugAsked && !fb.probeAsked && t.ms == 500);
	fb.plugAsked = false; fb.probeAsked = true;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(replugs == 4 && probes == 1 && !fb.plugAsked && fb.probeAsked && t.ms == 500);
	// another output is asking: not now, and nothing forgotten
	looking = true; t.ms = 0;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(replugs == 4 && fb.probeAsked && t.ms && t.ms <= 500);
	looking = false;
	replugSays = 4; askNone = true;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(replugs == 5 && !fb.probeAsked && t.ms == 2000);
	askNone = false; gate = nullptr; lookIn = 0; replugSays = 3;
}

// "Detect Displays": a look at every output, though no interrupt has told of anything
static void testProbe()
{
	AnathemaFB one, two;
	IOTimerEventSource t1, t2;
	one.plugTimer = &t1; two.plugTimer = &t2;
	one.heads[0] = &two; one.headCount = 1; two.first = &one;
	one.plugAsked = two.plugAsked = false;
	AnathemaFB *const both[] = {&one, &two};
	for (AnathemaFB *asked : both) {
		t1.ms = t2.ms = 0; replugs = probes = 0; replugSays = 2;
		CHECK(asked->setAttributeForConnection(0, kConnectionProbe, 1) == kIOReturnSuccess);
		CHECK(t1.ms && t2.ms && !replugs);                 // not on the caller's thread
		AnathemaFB::plugSettled(&one, &t1);
		AnathemaFB::plugSettled(&two, &t2);
		CHECK(replugs == 2 && probes == 2);
		AnathemaFB::plugSettled(&one, &t1);
		CHECK(replugs == 2);                               // once
	}
	// an event that settles is left its time, and stays an event
	one.plugAsked = true; t1.ms = 500; replugs = probes = 0;
	one.setAttributeForConnection(0, kConnectionProbe, 1);
	CHECK(t1.ms == 500);
	AnathemaFB::plugSettled(&one, &t1);
	CHECK(replugs == 1 && !probes);
	AnathemaFB::plugSettled(&two, &t2);
	// asleep: nothing, not even later; the wake looks for itself
	one.poweredOff = two.poweredOff = true; t1.ms = t2.ms = 0; replugs = 0;
	one.setAttributeForConnection(0, kConnectionProbe, 1);
	CHECK(!t1.ms && !t2.ms && !one.probeAsked && !two.probeAsked);
	// the firmware's output, and a framebuffer without a timer
	one.poweredOff = two.poweredOff = false; setsModes = false;
	one.setAttributeForConnection(0, kConnectionProbe, 1);
	CHECK(!t1.ms && !t2.ms);
	setsModes = true;
	one.plugTimer = nullptr;
	CHECK(one.setAttributeForConnection(0, kConnectionProbe, 1) == kIOReturnSuccess);
	replugSays = 3;
}

// macOS hears of a pulled monitor and of one that came, not of one that was back before anybody was told
static void testPlugTold()
{
	AnathemaFB fb;
	IOTimerEventSource t;
	Listener l;
	void *ref;
	fb.plugTimer = &t;
	fb.hw.kind = kFBIntelHSW;
	CHECK(fb.registerForInterruptType(kIOFBConnectInterruptType, vblank, &l, nullptr, &ref) == kIOReturnSuccess);
	const int says[5] = {4, 3, 2, 4, 5}, calls[5] = {0, 1, 1, 1, 1};
	for (int i = 0; i < 5; i++) {
		fb.plugAsked = true;
		replugSays = says[i];
		AnathemaFB::plugSettled(&fb, &t);
		CHECK(l.calls == calls[i]);
	}
	// pulled: the lid's rule hears of it at once, macOS four seconds later, once
	const int before = l.calls;
	replugSays = 1;
	lookIn = 9000;                                             // the next look is later than macOS has to hear
	fb.plugAsked = true;
	there = false;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(!fb.seen && l.calls == before && fb.pullLeft() == 4000 && t.ms == 4000);
	replugSays = 4;
	fb.ms += 3999;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(l.calls == before && fb.pullLeft() == 1);
	fb.ms += 1;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(l.calls == before + 1 && !fb.pullLeft());
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(l.calls == before + 1);
	// put back before macOS heard: told of a monitor, never that it was gone
	replugSays = 1;
	fb.plugAsked = true;
	AnathemaFB::plugSettled(&fb, &t);
	replugSays = 3;
	there = true;
	fb.plugAsked = true;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(l.calls == before + 2 && !fb.pullLeft());
	replugSays = 4;
	fb.ms += 9000;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(l.calls == before + 2);
	// the lid's rule: seen at this look, or not; asleep nobody looks
	CHECK(fb.seen);
	there = false;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(!fb.seen);
	there = true;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(fb.seen);
	fb.poweredOff = true;
	AnathemaFB::plugSettled(&fb, &t);
	CHECK(!fb.seen);
	fb.poweredOff = false;
	// the only screen: macOS keeps it until it was dark for three seconds, however long that takes
	fb.hw.intel = (decltype(fb.hw.intel))&fb;
	int calls1 = l.calls;
	auto look = [&](int says, uint64_t later) { replugSays = says; fb.ms += later; fb.plugAsked = true; AnathemaFB::plugSettled(&fb, &t); };
	fb.only = empty = true;
	there = false;
	lookIn = 0;
	look(1, 0);
	look(4, 4000);
	CHECK(l.calls == calls1 && !fb.noMonitor() && t.ms == 1000);
	look(4, 600000);
	CHECK(l.calls == calls1 && !fb.noMonitor() && t.ms == 1000);
	fb.darkAt = fb.ms;
	look(4, 2999);
	CHECK(l.calls == calls1 && !fb.noMonitor());
	fb.locked = false;                                         // a slow lock: macOS keeps the screen until it's there
	look(4, 60000);
	CHECK(l.calls == calls1 && !fb.noMonitor() && t.ms == 1000);
	fb.locked = true;
	look(4, 1);
	CHECK(l.calls == calls1 + 1 && fb.noMonitor());
	fb.darkAt = 0;                                             // lit by a key: it stays told
	look(4, 1000);
	CHECK(l.calls == calls1 + 1 && fb.noMonitor());
	empty = false;
	there = true;
	look(3, 1000);
	CHECK(l.calls == calls1 + 2 && !fb.noMonitor() && !fb.swapAt);
	// back while macOS still believed in it: gone for a moment, then there, since it may be another one
	empty = true;
	look(1, 1000);
	look(4, 9000);
	CHECK(l.calls == calls1 + 2);
	empty = false;
	look(3, 1000);
	CHECK(l.calls == calls1 + 3 && fb.noMonitor() && t.ms == 1500 && fb.seen);
	look(5, 1499);
	CHECK(l.calls == calls1 + 3 && fb.noMonitor() && t.ms == 1);
	look(5, 1);
	CHECK(l.calls == calls1 + 4 && !fb.noMonitor());
	// back between the dark and the lock: macOS hears of no pull; lit or locked it does
	for (int i = 0; i < 3; i++) {
		empty = true;
		fb.darkAt = i < 2 ? fb.ms : 0;
		fb.locked = i == 1;
		look(1, 0);
		fb.ms += 4000;
		if (i == 1) fb.darkAt = fb.ms;
		empty = false;
		look(3, 0);
		CHECK(!!fb.swapAt == (i > 0) && fb.noMonitor() == (i > 0));
		look(5, 1500);
		CHECK(!fb.swapAt && !fb.noMonitor());
	}
	// pulled again while macOS thinks it gone: it has its display back at once, for the lock
	fb.darkAt = 0;
	fb.locked = false;
	empty = true;
	look(1, 0);
	empty = false;
	look(3, 5000);
	CHECK(fb.swapAt && fb.noMonitor());
	empty = true;
	calls1 = l.calls;
	look(1, 100);
	CHECK(l.calls == calls1 + 1 && !fb.swapAt && !fb.noMonitor());
	empty = false;
	look(3, 1000);
	fb.locked = true;
	calls1 = l.calls - 4;
	// another screen, or dark already: as before
	fb.only = false;
	empty = true;
	look(1, 0);
	look(4, 4000);
	CHECK(l.calls == calls1 + 5 && fb.noMonitor());
	fb.hw.intel = nullptr;
	empty = false;
	replugSays = 3;
	fb.unregisterInterrupt(ref);
}

static void testEdidBlock()
{
	AnathemaFB fb;
	uint8_t d[128];
	IOByteCount n = 128;
	fb.hw.edidLen = 256;
	CHECK(fb.getDDCBlock(0, 2, 0, 0, d, &n) == kIOReturnSuccess && n == 128);
	CHECK(fb.getDDCBlock(0, 3, 0, 0, d, &n) == kIOReturnBadArgument);
	CHECK(fb.getDDCBlock(0, 0x2000000, 0, 0, d, &n) == kIOReturnBadArgument);       // * 128 is 0 in 32 bits
}

// closing the screen: a card that is gone gets no black picture, and the pointer is there again afterwards
static void testClose()
{
	static unsigned char vram[4];
	AnathemaFB fb;
	fb.fFrameBuffer = vram;
	painted = 0;
	fb.close();
	CHECK(painted == 1 && fb.fFrameBuffer == vram);
	fb.there = false;
	fb.close();
	CHECK(painted == 1 && fb.fFrameBuffer == vram && !fb.deskAt && !fb.deskTask);
	fb.fFrameBuffer = nullptr;
	fb.close();
	CHECK(painted == 1 && !fb.fFrameBuffer);
}

// the firmware's picture taken over: its vertical blank comes from the chip, a hot plug nobody would ever tell
static void testTakenOver()
{
	AnathemaFB fb;
	IOFilterInterruptEventSource src;
	IOTimerEventSource t;
	fb.irqSource = &src;
	fb.plugTimer = &t;
	Listener l;
	void *ref = nullptr;
	setsModes = false;
	CHECK(fb.registerForInterruptType(kIOFBConnectInterruptType, vblank, &l, nullptr, &ref) == kIOReturnUnsupported && !ref);
	CHECK(fb.registerForInterruptType(kIOFBVBLInterruptType, vblank, &l, nullptr, &ref) == kIOReturnSuccess);
	AnathemaFB::irqFilter(&fb, nullptr);
	CHECK(l.calls == 1 && fb.unregisterInterrupt(ref) == kIOReturnSuccess);
	setsModes = true;
	CHECK(fb.registerForInterruptType(kIOFBConnectInterruptType, vblank, &l, nullptr, &ref) == kIOReturnSuccess && fb.unregisterInterrupt(ref) == kIOReturnSuccess);
}

// a rotated picture is refused before IOFramebuffer notes it; the way back and "Detect Displays" are its own business
static void testTurn()
{
	AnathemaFB fb;
	static const IOOptionBits turns[] = { 0x30, 0x60, 0x50, 0x10, 0x20, 0x40, 3, 6, 5 };
	for (IOOptionBits turn : turns)
		CHECK(fb.requestProbe(0x400 | turn << 16) == kIOReturnUnsupported && !fb.probes);
	CHECK(fb.requestProbe(0x400) == kIOReturnSuccess && fb.probes == 1 && fb.probeOptions == 0x400);
	CHECK(fb.requestProbe(0) == kIOReturnSuccess && fb.probes == 2 && !fb.probeOptions);
	CHECK(fb.requestProbe(0x30u << 16) == kIOReturnSuccess && fb.probes == 3);        // no wish for a rotation without the bit
}

// an accelerator that came after IOGraphics' only attempt is shown the group in the first open, by its first output
static void testShown()
{
	AnathemaFB fb;
	fb.hw.head = 0;
	fb.showToAccelerator();                                 // none yet
	IOFramebuffer accel;
	fb.accel = &accel;
	fb.showToAccelerator();
	CHECK(accel.probes == 1 && accel.probeOptions == kIOFBUserRequestProbe);
	fb.hw.head = 1;
	fb.showToAccelerator();                                 // once for the group
	fb.hw.head = 0; fb.grouped = false;
	fb.showToAccelerator();                                 // alone: IOGraphics asks in open
	CHECK(accel.probes == 1);
}

// who lets the machine sleep: the HD 4600 of desktop processors with modes of our own, with anfbbdw=1 the HD 6000 whose panel is switched
// here (and the monitors beside it), and else exactly who did before
static void testSleep()
{
	static const struct { FBKind kind; uint16_t id; } cards[] = {
		{kFBNone, 0}, {kFBBochs, 0x1111}, {kFBVirtio, 0x1050}, {kFBSvga, 0x0405}, {kFBAmd, 0x1638},
		{kFBIntelHSW, 0x0412}, {kFBIntelHSW, 0x0402}, {kFBIntelHSW, 0x0416}, {kFBIntelHSW, 0x041a}, {kFBIntelHSW, 0x0a16}, {kFBIntelHSW, 0x0d12},
		{kFBIntelGen9, 0x1912}, {kFBIntelGen9, 0x3e92}, {kFBIntelGen9, 0x9bc5}, {kFBIntelGen9, 0x0412}, {kFBAmd, 0x0412},
	};
	uint32_t changed = 0, same = 0;
	for (auto &c : cards) for (uint32_t flags = 0; flags < 256; flags++) for (int own = 0; own < 2; own++) {
		AnathemaFB f, stays;
		f.hw.kind = c.kind;
		f.hw.deviceID = c.id;
		f.hw.flags = flags;
		setsModes = own;
		const bool before = c.kind == kFBBochs || c.kind == kFBVirtio || c.kind == kFBSvga || (flags & 16);
		const bool desk = c.kind == kFBIntelHSW && c.id == 0x0412 && own;
		CHECK(f.restoresPicture() == (before || desk));
		if (f.restoresPicture() != before) changed++; else same++;
		stays.hw = f.hw;
		stays.hw.powerStays = true;
		CHECK(stays.restoresPicture());
		stays.hw.powerStays = false;
		stays.hw.powerGoes = true;
		CHECK(stays.restoresPicture());
	}
	// radeonsleep=: only on the laptop chip, 1 only where the devices keep their power, anything unknown is no
	for (uint32_t arg = 0; arg < 9; arg++) for (int idle = 0; idle < 2; idle++) {
		CHECK(radeonSleeps(0x1002, 0x1638, arg, idle) == ((arg == 1 && idle) || arg == 2 || (arg == 3 && !idle)));
		CHECK(!radeonSleeps(0x1002, 0x1636, arg, idle) && !radeonSleeps(0x8086, 0x1638, arg, idle));
	}
	for (int m = 0; m < 32; m++) {
		AnathemaFB f;
		f.hw.kind = kFBIntelHSW;
		f.hw.deviceID = 0x1626;
		f.hw.flags = 1;
		f.hw.bdw = m & 1; panelOurs = m & 2; setsModes = m & 4; f.hw.head = m >> 3 & 1; f.hw.staysLit = m & 16;
		CHECK(f.restoresPicture() == ((m & 1) && (m & 6) && !(m & 16)));
	}
	panelOurs = false;
	setsModes = true;
	CHECK(changed == 128 && same == sizeof cards / sizeof cards[0] * 512 - 128);
}

// a dark wake (macOS looks for mail at night): everything is ready and nothing is lit, until the display is asked for
static void testDarkWake()
{
		for (int round = 0; round < 10; round++) {
			AnathemaFB fb;
			IOTimerEventSource look, plug, dark;
			AnathemaFBColourScreen colours;
			int chip = 0;
			fb.hw.kind = kFBIntelHSW;
			fb.hw.intel = &chip;
			fb.wakeLook = &look; fb.plugTimer = &plug; fb.darkTimer = &dark; fb.colours = &colours;
			setsModes = true; switches = false;
			chipUp = true; chipDark = false; panelLit = 0;
			fb.displayPower(false);
			CHECK(!fb.darkWake && chipDark == fb.displayOn);          // never asked on yet: left alone, as before
			fb.displayPower(true);
			CHECK(!chipDark && colours.lit == 1);
			panelLit = 0;
			fb.displayPower(false);
			fb.hardwareSleep();
			CHECK(chipDark && fb.poweredOff && !chipIrq);
			fb.hardwareWake(false);
			CHECK(!fb.poweredOff && chipDark && !panelLit && colours.lit == 0 && colours.awake && !plug.ms && !dark.ms && look.ms);
			CHECK(chipIrq);
			AnathemaFB::stillDark(&fb, &dark);
			CHECK(chipDark);
			for (int i = 0; i < 20; i++) { look.ms = 0; AnathemaFB::darkWakeLook(&fb, &look); CHECK(look.ms == 250); fb.ms += 250; }
			if (round % 3 == 1) {                                      // and asleep again
				fb.hardwareSleep();
				CHECK(!fb.darkWake && fb.saidLooks == 20 && fb.saidLit == 0 && !look.ms && fb.poweredOff);
				fb.hardwareWake();
			} else {
				fb.displayPower(true);                                 // a key
				CHECK(fb.saidLooks == 20 && fb.saidLit == 0 && !look.ms && !fb.darkAt);
			}
			CHECK(!fb.darkWake && !chipDark && chipIrq && panelLit && plug.ms == 2000 && colours.lit == 1);
			AnathemaFB::darkWakeLook(&fb, &look);
			CHECK(!look.ms);
			// a driver that lights it all the same is told on
			fb.hardwareSleep();
			wakeLights = true;
			chipDark = false;
			fb.hardwareWake(false);
			AnathemaFB::darkWakeLook(&fb, &look);
			wakeLights = false;
			fb.hardwareSleep();
			CHECK(fb.saidLooks == 1 && fb.saidLit == 1);
			fb.hardwareWake();
		}
	setsModes = true; switches = false; chipUp = false; chipDark = true;
	AnathemaFB amd;
	IOTimerEventSource refresh;                                // looks for the first new picture, which lights the display
	amd.refreshTimer = &refresh;
	amd.hw.kind = kFBAmd; amd.hw.powerStays = true;
	amd.hardwareSleep(); amd.hardwareWake(false);
	CHECK(amdLitAt == 0 && amd.darkWake && !refresh.ms);
	CHECK(amd.hw.textOnly);                                    // nobody has opened the screen: the kernel's text stays
	amd.displayPower(true);
	CHECK(amdLitAt == 1 && !amd.darkWake && refresh.ms == 1);
	amd.managed = true;
	amd.hw.powerStays = false; amd.hw.powerGoes = true;        // the chip's power goes: the firmware lights the panel, and amdWake has to know
	IOTimerEventSource look;
	amd.wakeLook = &look;
	for (int n = 0; n < 3; n++) {
		amd.hardwareSleep(); amd.hardwareWake(false);
		CHECK(amdLitAt == 0 && amd.darkWake && look.ms);
		AnathemaFB::darkWakeLook(&amd, &look);
		if (n == 1) continue;                                  // asleep again at once
		amd.displayPower(true);
		CHECK(amdLitAt == 1 && !amd.darkWake && amd.saidLooks == 1 && amd.saidLit == 0 && !look.ms);
	}
	refresh.ms = 0;
	amd.hardwareSleep(); amd.hardwareWake();
	CHECK(amdLitAt == 1 && !amd.darkWake && refresh.ms == 1 && !amd.hw.textOnly);
}

// the memory the screen shows is empty before the output goes off and before it is lit again, and only then
static void testPicture()
{
	static const int kinds[] = { kFBBochs, kFBVirtio, kFBSvga, kFBIntelHSW, kFBIntelGen12 };
	for (int kind : kinds) {
		const bool flips = kind == kFBVirtio || kind == kFBIntelHSW || kind == kFBIntelGen12;
		AnathemaFB fb;
		int chip = 0;
		fb.hw = FBHW{};
		fb.hw.kind = (FBKind)kind;
		if (kind == kFBIntelHSW) fb.hw.intel = &chip;
		fb.hw.stride = 256; fb.hw.modes[0].srcW = 64; fb.hw.modes[0].srcH = 63;         // the row below belongs to somebody else
		fb.fFrameBuffer = shownRows;
		chipUp = true;
		memset(shownRows, 7, sizeof shownRows);
		fb.displayPower(true);                       // the first start: the boot screen stands
		CHECK(oldRows() == sizeof shownRows);
		for (int i = 0; i < 3; i++) {
			memset(shownRows, 7, sizeof shownRows);
			flipped = flips;
			fb.displayPower(false);
			CHECK(!flipped);
			flipped = flips;
			CHECK(oldRows() == 256 && (!fb.hw.intel || litOld == 256));
			memset(shownRows, 9, 512);           // one more frame on the way
			fb.displayPower(true);
			CHECK(!flipped);
			CHECK(oldRows() == 256 && (!fb.hw.intel || litOld == 256));
			memset(shownRows, 7, sizeof shownRows);
			fb.displayPower(true);               // lit already: the picture is a new one
			CHECK(oldRows() == sizeof shownRows);
		}
		fb.there = false;                            // a card that doesn't answer isn't written to
		fb.displayPower(false); fb.displayPower(true);
		CHECK(oldRows() == sizeof shownRows);
		fb.there = true;
		fb.displayPower(true);
		memset(shownRows, 7, sizeof shownRows);
		fb.hardwareSleep();                          // the lid: no display sleep before it
		CHECK(oldRows() == 256);
		fb.hardwareWake();
		// main memory: painted through the driver's own mapping, the uncached one is not touched
		static uint8_t own[sizeof shownRows];
		fb.hw.picture = own;
		memset(own, 7, sizeof own); memset(shownRows, 7, sizeof shownRows);
		fb.displayPower(false);
		CHECK(oldRows() == sizeof shownRows && !own[0] && !own[63 * 256 - 1] && own[63 * 256] == 7);
		fb.hw.picture = nullptr;
		fb.displayPower(true);
		fb.fFrameBuffer = nullptr;  // not open yet
		fb.displayPower(false); fb.displayPower(true);
	}
	AnathemaFB amd;                                      // the Radeon's own part does it, in steps: nobody waits for a whole screen here
	amd.hw = FBHW{};
	amd.hw.kind = kFBAmd;
	amd.hw.stride = 256; amd.hw.modes[0].srcW = 64; amd.hw.modes[0].srcH = 63;
	amd.fFrameBuffer = shownRows;
	memset(shownRows, 7, sizeof shownRows);
	amd.displayPower(true); amd.displayPower(false); amd.displayPower(true);
	amd.hardwareSleep(); amd.hardwareWake();
	CHECK(oldRows() == sizeof shownRows);
	amd.fFrameBuffer = nullptr;
	chipUp = false; chipDark = true;
}

int main()
{
	testPicture();
	testDarkWake();
	testSleep();
	testShown();
	testTurn();
	testClose();
	testCursor();
	testColours();
	testClient();
	testSlowListener();
	testTakenOver();
	testStartRefused();
	testShadow();
	testTwoOutputs();
	testTwoIntel();
	testMirrorEnd();
	testPlugAsleep();
	testSlowLook();
	testProbe();
	testPlugTold();
	testEdidBlock();
	printf("glue: ok\n");
}
