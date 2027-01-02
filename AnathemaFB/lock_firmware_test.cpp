// lock_watch.h for a card without a driver of ours: firmware_dark.cpp as it is, told by a pretend power management, with its timer on the pretend clock.
// Apple's IONDRVFramebuffer switches nothing off in display sleep, so the screen is lit all the time
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#pragma GCC diagnostic ignored "-Wunused-function"
#define LOCK_OWN
#include "lock_watch.h"

// ---- as much of IOKit as it touches (its headers are empty here)
static uint64_t clockNS = 1000000000;
static uint64_t lockNow() { return clockNS; }
static void lockPass(uint64_t ns) { clockNS += ns; }
static uint64_t mach_absolute_time() { lockLook("a look at the clock"); clockNS += 1000; return clockNS; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static void IOLog(const char *f, ...) { if (!getenv("LOUD")) return; va_list a; va_start(a, f); vprintf(f, a); va_end(a); }
typedef int IOReturn; typedef unsigned long IOPMPowerFlags; typedef int32_t IODisplayModeID, IOIndex;
enum { kIOReturnSuccess = 0, IOPMAckImplied = 0, kIOFBSystemAperture = 0, kIOMapWriteCombineCache = 0 };
#define OSDeclareDefaultStructors(c)
#define OSDefineMetaClassAndStructors(c, s)
#define OSSafeReleaseNULL(p) ((p) = nullptr)
#define OSDynamicCast(t, p) ((t *)(p))
struct IOPixelInformation { uint32_t bitsPerPixel, bytesPerRow, activeHeight; };
struct OSObject {};
struct OSDictionary {};
struct IONotifier { void remove() {} };
struct Meta { const char *getClassName() const { return "IONDRVFramebuffer"; } };
struct IOMemoryMap { uintptr_t at; uint64_t len; uintptr_t getVirtualAddress() { return at; } uint64_t getLength() { return len; } };
static const uint32_t W = 1920, H = 1080;
static std::vector<uint32_t> mem(W * H);
static IOMemoryMap memMap;
struct IODeviceMemory { IOMemoryMap *map(int) { memMap = {(uintptr_t)mem.data(), mem.size() * 4}; return &memMap; } };
struct IOService : OSObject {
	typedef bool (*Seen)(void *, void *, IOService *, IONotifier *);
	virtual ~IOService() {}
	virtual bool start(IOService *) { return true; }
	virtual void free() {}
	virtual IOReturn powerStateWillChangeTo(IOPMPowerFlags, unsigned long, IOService *) { return 0; }
	const Meta *getMetaClass() { static Meta m; return &m; }
	void retain() {}
	IONotifier *addMatchingNotification(int, OSDictionary *, Seen, void *);
};
static const int gIOTerminatedNotification = 0, gIOFirstPublishNotification = 1;
struct IOFramebuffer : IOService {
	IOReturn getCurrentDisplayMode(IODisplayModeID *m, IOIndex *d) { *m = 1; *d = 0; return 0; }
	IOReturn getPixelInformation(IODisplayModeID, IOIndex, int, IOPixelInformation *p) { *p = {32, W * 4, H}; return 0; }
	IODeviceMemory *getApertureRange(int) { static IODeviceMemory m; return &m; }
	void registerInterestedDriver(IOService *) {}
};
static IOFramebuffer theFB;
static IOFramebuffer *theFBp = &theFB;
IONotifier *IOService::addMatchingNotification(int what, OSDictionary *, Seen f, void *me) { static IONotifier n; if (what == gIOFirstPublishNotification) f(me, nullptr, theFBp, &n); return &n; }
static OSDictionary *serviceMatching(const char *) { static OSDictionary d; return &d; }
static bool PE_parse_boot_argn(const char *, void *, size_t) { return false; }
struct IOTimerEventSource {
	typedef void (*Tick)(OSObject *, IOTimerEventSource *);
	OSObject *me; Tick f; uint64_t due;
	static IOTimerEventSource *timerEventSource(OSObject *o, Tick f) { return new IOTimerEventSource{o, f, 0}; }
	void setTimeoutMS(uint32_t ms) { due = clockNS + ms * 1000000ull; }
	void cancelTimeout() { due = 0; }
};
static IOTimerEventSource *theTimer;
struct IOWorkLoop {
	static IOWorkLoop *workLoop() { static IOWorkLoop l; return &l; }
	int addEventSource(IOTimerEventSource *t) { theTimer = t; return 0; }
	void removeEventSource(IOTimerEventSource *) {}
	template <class F> int runAction(F f, OSObject *o, void *a) { return f(o, a, nullptr, nullptr, nullptr); }
};
#include "firmware_dark.cpp"

static AnathemaFirmwareDark dark;
static void power(unsigned long st) { dark.powerStateWillChangeTo(0, st, &theFB); }
static void waitMS(uint32_t ms)
{
	const uint64_t end = clockNS + ms * 1000000ull;
	while (theTimer->due && theTimer->due <= end) { if (theTimer->due > clockNS) clockNS = theTimer->due; theTimer->due = 0; theTimer->f(theTimer->me, theTimer); }
	if (clockNS < end) clockNS = end;
}

static int run(const char *name, uint64_t perKB, LockGap gap)
{
	lock = LockScreen{}; lockBad = 0;
	lock.name = name; lock.stride = lock.width = W; lock.rows = H;
	lock.lit = [] { return true; };
	lock.scan = [] { return (const uint32_t *)mem.data(); };
	lock.card = (const uint8_t *)mem.data(); lock.cardLen = mem.size() * 4;
	LockPath p = {};
	p.plain = true;
	p.draw = [](uint32_t c) { lockFill(mem.data(), c); };
	p.soft = [] { return (const volatile void *)mem.data(); };
	p.off = [] { power(1); waitMS(10000); };           // the timer's four passes are over: what is drawn now stays until the wake
	p.on = [] { power(2); };
	p.frames = [] { waitMS(50); };
	p.slept = [] {};
	p.firmware = [] {};                                // lit all the time here; it shows the same memory again
	p.sleep = [] { power(0); };
	p.wake = [](bool lit) { power(lit ? 2 : 1); };
	// a wake leaves what it can't paint in its time
	p.gaps = LOCK_SLOW(kLockDisplay) | LOCK_SLOW(kLockSystemDark) | LOCK_SLOW(kLockStraightDark);
	return lockRun(p, perKB, gap);
}

int main()
{
	dark.start(nullptr);
	const int bad = run("the firmware's picture", 5000, kLockGapSlow);          // no measured speed is known: 8100 KB in 40 ms, a common PC's

	// woken before the timer's passes are over
	lockBad = 0;
	lock.nsPerKB = 5000;
	for (uint32_t ms : {0u, 10u, 100u, 400u}) {
		lock.watch = false;
		lock.seenOld = 0;
		lock.during = "woken early";
		lockFill(mem.data(), kOld);
		power(1);
		waitMS(ms);
		power(2);
		lock.watch = true;
		lockLook("on");
		if (lock.seenOld) LOCK_BAD("%s", lock.first);
		lock.watch = false;
		lockFill(mem.data(), kNew);
		waitMS(5000);
		if (lockRows(kNew) != H) LOCK_BAD("woken after %u ms: the new picture is painted over", ms);
	}
	printf("the firmware's picture, woken early: %s\n", lockBad ? "FAILED" : "ok");
	return bad | (lockBad != 0);
}
