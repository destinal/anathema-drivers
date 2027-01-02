// lock_watch.h for NVIDIA cards (NVClean): fb.cpp's own DisplayIo and setAttribute (lock_watch.sh cuts them out), with displaysleep.h and cardsleep.h, on a
// pretend card that does what src/nvos/restkms.h says: a head lit again shows the surface it had, one that rests is lit by the start unless told to stay dark.
// Not here: NVKMS itself, and the real display pipe's thread (tools/clientcheck/pipecheck.cpp asks for the same scan_forget and scan_resume)
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#pragma GCC diagnostic ignored "-Wunused-variable"
#define LOCK_OWN
#include "lock_watch.h"
#include "../NVClean/src/kext/displaysleep.h"
#include "../NVClean/src/kext/cardsleep.h"

static uint64_t clockNS;
static uint64_t lockNow() { return clockNS; }
static void lockPass(uint64_t ns) { clockNS += ns; }
static uint64_t mk_now_ns() { lockLook("a look at the clock"); return clockNS; }
static void mk_log(const char *f, ...) { (void)f; }

// ---- the card
static const uint32_t W = 1920, H = 1080;
static std::vector<uint32_t> surface[2];       // software's own, and the display pipe's second
static struct {
	bool lit, running, keeps, staysDark, second;
	bool rests, waits;                     // the pipe: no frame is shown; the newest waits
	uint32_t waiting;
} nv;
static void head(bool on) { nv.lit = on; lockLook(on ? "the heads are lit" : "the heads are dark"); }
static void frameShown(uint32_t c) { for (uint32_t &x : surface[1]) x = c; nv.second = true; nv.waits = false; lockLook("a frame of the display pipe"); }
struct ScanPipe {};
static bool scan_forget(ScanPipe *) { nv.rests = true; nv.second = nv.waits = false; return true; }
static void scan_resume(ScanPipe *) { nv.rests = false; if (nv.waits) frameShown(nv.waiting); }
static int nvc_display_dark(int dark)
{
	if (!nv.running) { nv.staysDark = dark; return 0; }
	head(!dark);
	return 0;
}
static void nvc_pm_keep(int) {}

// ---- as much of the driver as the two touch
typedef int IOReturn; typedef unsigned IOSelect; typedef int32_t IOIndex; typedef uint32_t UInt32;
enum { kIOReturnSuccess = 0, kIOReturnNoMemory = 1, kIOPowerAttribute = 1, kIOMirrorAttribute = 2, kIOWindowServerActiveAttribute = 3, kIOPCIConfigBaseAddress0 = 0x10, kBootMode = 1,
       kIOWSAA_Accelerated = 1, kIOWSAA_From_Accelerated = 2, kIOWSAA_To_Accelerated = 3, kIOWSAA_StateMask = 0xf,
       kIOFBNotifyWillSleep = 1, kIOFBNotifyDidSleep, kIOFBNotifyWillWake, kIOFBNotifyDidWake };
struct AnaPCIBack {};
static void anaPCIBackForget(AnaPCIBack *) {}
static bool anaPCIBack(AnaPCIBack *, void *, int, bool) { return true; }
static uint32_t nvc_card_look(const int *) { return nv.running ? 0x174000a1 : 0xffffffff; }
#define IOMallocZero(n) calloc(1, n)
#define IOFree(p, n) free(p)
struct IOFramebuffer { IOReturn setAttribute(IOSelect, uintptr_t) { return 0; } };
struct Mode { uint32_t pitch, h; uint64_t phys; };
struct SleepIo;
struct NVCleanFB : IOFramebuffer {
	struct Mirror { void inMirror(uint32_t) {} };
	struct Card {
		NVCleanFB *fbs[4]; int heads; Mirror mirror; UInt32 powered, resting; void *pci; int desc;
		bool sleeps, powerOff; volatile bool dark; uint32_t sleepBoot0; int serverPid; volatile int leftPid;
		CardSleep<SleepIo> sleep; DisplaySleep displays; AnaPCIBack back;
	} *card;
	struct Colours { void power(uintptr_t) {} };
	struct Head { int n; bool told; Mode boot, native; int cur; uint64_t sleptAt; Colours colours; ScanPipe *pipe; } *s;
	volatile unsigned char *fFrameBuffer;
	void darkBegin() { card->dark = true; }
	void darkOver(const char *) { card->dark = false; }
	void tellFamily(IOIndex e, bool) { handleEvent(e); }
	void handleEvent(IOIndex) { lockLook("the family is told"); }
	bool several() const { return false; }
	IOReturn setAttribute(IOSelect attribute, uintptr_t value);
};
struct SleepIo {
	NVCleanFB *fb; NVCleanFB::Card *card; NVCleanFB::Head *s; uint32_t boot0;
	bool lit() { return true; }
	bool keeps() { return nv.keeps; }
	void rest() { head(false); nv.running = false; }
	// NVKMS's resume shuts every head down first, those the card's own firmware has lit too (nvResumeDevEvo)
	bool again(bool) { nv.running = true; if (nv.lit) head(false); if (!nv.staysDark) head(true); return true; }
	void hold() {}
	void release() {}
	void displayOff() { head(false); }
	void cardStop() { nv.running = false; }
	bool answers() { return true; }
	bool cardStart() { nv.running = true; return true; }
	// kms.c: a start from nothing makes new surfaces and clears them before they are shown
	bool displayOn() { for (auto &m : surface) for (uint32_t &x : m) x = 0; nv.second = false; head(true); return true; }
	bool mayRetry() { return false; }
	void redraw() {}
	void away() { LOCK_BAD("the card is away"); }
	void failed() { LOCK_BAD("the card didn't start"); }
	void lost() { LOCK_BAD("the card is lost"); }
	// what was laid ready for the wake goes only with a card that is lost or a driver that is stopped: neither happens here
	static void drop() { LOCK_BAD("what was kept for the wake is given back"); }
	void ms(unsigned n) { clockNS += n * 1000000ull; }
};
#include "lock_nv.inc"

static NVCleanFB screen;
static void power(uintptr_t v) { screen.setAttribute(kIOPowerAttribute, v); }

static int run(const char *name, bool sleeps, bool keeps)
{
	static ScanPipe pipe;
	static NVCleanFB::Card card;
	static NVCleanFB::Head h;
	card = NVCleanFB::Card{}; h = NVCleanFB::Head{};
	card.fbs[0] = &screen; card.heads = 1; card.powered = 1; card.sleeps = sleeps;
	h.told = true; h.native = Mode{W * 4, H, 0x1000}; h.cur = 2; h.pipe = &pipe;
	for (auto &m : surface) m.assign((size_t)W * H, 0);
	screen.card = &card; screen.s = &h; screen.fFrameBuffer = (volatile unsigned char *)surface[0].data();
	nv = {}; nv.lit = nv.running = true; nv.keeps = keeps;
	lock = LockScreen{}; lockBad = 0;
	lock.name = name; lock.stride = lock.width = W; lock.rows = H;
	lock.lit = [] { return nv.lit; };
	lock.scan = [] { return (const uint32_t *)surface[nv.second].data(); };
	lock.card = (const uint8_t *)surface[0].data(); lock.cardLen = (uint64_t)W * 4 * H;
	LockPath p = {};
	p.draw = [](uint32_t c) { lockFill(surface[0].data(), c); };
	p.flip = [](uint32_t c) { if (nv.rests) { nv.waits = true; nv.waiting = c; } else frameShown(c); return true; };
	p.home = [] { nv.second = nv.waits = false; };
	p.soft = [] { return (const volatile void *)surface[0].data(); };
	p.off = [] { power(1); };
	p.on = [] { power(2); };
	p.sleep = [] { power(0); };
	p.wake = [](bool lit) { power(lit ? 2 : 1); };
	if (sleeps) p.slept = [] {};
	// the worst case: where its picture lies in the card's memory isn't known, here it is software's screen
	if (sleeps) p.firmware = [] { nv.second = nv.waits = false; nv.lit = true; };
	// nvc_sleep=1 leaves the card stopped in a wake in the dark, and only NVIDIA's own code could switch its heads off: no cure yet
	if (sleeps && !keeps) p.gaps = kLockGapLit;
	return lockRun(p, 2200, kLockGapSlow);         // 8100 KB in 18 ms, the slowest display sleep measured on a card
}

int main()
{
	return run("NVIDIA", false, false) | run("NVIDIA, nvc_sleep=1", true, false) | run("NVIDIA, nvc_sleep=2", true, true);
}
