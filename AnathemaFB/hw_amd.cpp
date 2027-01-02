// SPDX-License-Identifier: MIT
// hw_amd.cpp: the picture the firmware left running on an AMD laptop's panel (DCN 2.1), and the display pipe's frames on it. The registers are
// in adisp.cpp, which frame goes where in apanel.h. No mode sets: a panel that is dark when this starts is left to IONDRV.
#include "hw.h"
#include "apanel.h"
#include "adisp_edid.h"
#include "flip.h"
#include "AnaScanout.h"
#include "../shared/radeon_desk.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>

enum : uint32_t { kDcnSeg2 = 0x34c0, kVramBase = 0x34c0 + 0x493, kVramTop = 0x34c0 + 0x494,
                  kVramBase32 = 0x34c0 + 0x475, kVramTop32 = 0x34c0 + 0x476 };       // DCN_VM_FB_LOCATION_BASE, _TOP: 16 MB units
static const uint32_t kLine = 8192 * 4;

static const uint32_t kSpots = 128;

struct Amd {
	APanel p;
	IOLock *lock;
	IOMemoryMap *homeMap, *scrMap;                  // write combined
	IOBufferMemoryDescriptor *wire;                 // the accelerator family wants pages it can wire, and copies frames there that we don't take (amdFlipPush)
	uint32_t *line;
	bool stopped, tried;                            // tried: there are no screens to be had, said once
	bool away;                                      // the card was given up, and amdLook has seen it
	uint64_t backNS;                                // when a card that was given up was asked last
	uint64_t said, softNS;                          // softNS: when WindowServer said that software draws now
	uint32_t row, from, to;                         // the copy into the screen shown (amdLook)
	IOService *engine;                              // AnathemaRadeon, whose copy engine takes the frames to the screens
	uint32_t scrBase;                               // start of the mapping, even after a screen is retired
	bool twinsOff;                                  // AnathemaRadeon was told that nothing is shown
	uint64_t engineNS;                              // not asked again before then
	struct { uint64_t frames, engine, waitNS, copyNS, worstNS, saidNS, said; } n;   // kFlipsKey
	bool dark, due;                                 // the screen is to be off; due: the chip gave no sense when it was to go off or on, amdLook does the rest
	uint64_t dueNS;
	// From the moment the display is to be on until it is lit: dark still, for what lies in the memory is from before (firstFrame)
	bool hold, fresh, copied;                       // fresh: a frame came since; copied: into the screen shown, by a chip that takes no flip
	uint64_t holdNS;
	bool slept;                                     // the PC slept, and nothing has been lit since
	uint32_t before[kSpots], last[kSpots];          // the firmware's screen in a few places: before the sleep, and at the last look
	// The processor may need a second for a whole screen. So that is done in steps while nobody waits, and what is black is remembered
	uint32_t known;                                 // so many of `before` were read: the rest says nothing
	uint64_t endNS;                                 // the PC's sleep paints until then. 0: no sleep under way
	uint64_t homeDone;                              // so much of the firmware's screen is black, from its start
	uint32_t black, blackNext;                      // a screen of ours that is black, and one that is being painted, blackDone of it. 0: none
	uint64_t blackDone;
};
static const uint64_t kDueNS = 500000000;        // the lamp is tried again this much later
static const uint64_t kFirstFrameNS = 2000000000;  // a wake without a new frame is lit all the same after this long: never dark for good
static const uint64_t kSleepPaintNS = 2000000000;  // the PC's sleep waits no longer than this for a black screen, reading included. Nobody sees it: the lamp is off
static const uint64_t kMonitorPaintNS = 6000000000;   // a monitor has no lamp of ours: 4K in slow memory, or the old picture stays lit
static const uint64_t kStepNS = 1000000;         // painting in steps: so long with the lock held, every 10 ms
static const uint64_t kLastPaintNS = 900000000;   // so much longer than kFirstFrameNS at most: 3 s with the last look and the lamp
static const uint64_t kOldHomeNS = 800000000;   // a display asked for so long ago without a new picture: what is left of the old one is painted over. Where
                                                 // that memory is slow this may take 1 s longer than kFirstFrameNS, no more
static Amd *A(FBHW *h) { return (Amd *)h->amd; }

#ifndef AMD_REG                                         // the test on the pretend chip has registers that are no memory
#define AMD_REG(h, r) (*(volatile uint32_t *)((h)->mmio + (uint64_t)(r) * 4))
#endif
static uint32_t rd(void *c, uint32_t r)
{
	FBHW *h = (FBHW *)c;
	return (uint64_t)r * 4 + 4 <= h->mmioLen ? (uint32_t)AMD_REG(h, r) : 0xffffffffu;
}
static void wr(void *c, uint32_t r, uint32_t v)
{
	FBHW *h = (FBHW *)c;
	if ((uint64_t)r * 4 + 4 <= h->mmioLen) AMD_REG(h, r) = v;
}
static void wait(void *, uint32_t us) { if (us >= 1000) IOSleep(us / 1000); else IODelay(us); }
static uint64_t nowNS() { uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns; }
static const uint64_t kLateFrameNS = 500000000, kLookNS = 5000000, kBackNS = 1000000000;
static const char kFlipsKey[] = "AnathemaRadeonFlips";  // how the frames got to the screens, for whoever asks why drawing is slow
static uint64_t nowUs(void *) { return nowNS() / 1000; }

static IOMemoryMap *window(FBHW *h, uint64_t off, uint64_t len)
{
	IOMemoryDescriptor *d = IOMemoryDescriptor::withAddressRange(h->apertureBase + off, len, kIODirectionInOut, TASK_NULL);
	IOMemoryMap *m = d ? d->map(kIOMapWriteCombineCache) : nullptr;
	OSSafeReleaseNULL(d);
	return m;
}

bool amdProbe(FBHW *h)
{
	IODeviceMemory *vram = h->pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
	h->mmioMap = h->pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress5);
	if (!vram || !h->mmioMap) { FB_LOG("radeon: no memory or register window"); return false; }
	h->mmio = (volatile uint8_t *)h->mmioMap->getVirtualAddress();
	h->mmioLen = h->mmioMap->getLength();
	h->apertureBase = vram->getPhysicalAddress();
	h->apertureLen = vram->getLength();
	if (!(h->amd = IONewZero(Amd, 1))) return false;
	Amd *a = A(h);
	ADisp &d = a->p.d;
	a->known = kSpots;
	if (!(a->lock = IOLockAlloc()) || !(a->line = (uint32_t *)IOMalloc(kLine))) return false;
	d.io = {h, rd, wr, wait};
	d.base = kDcnSeg2;
#if defined(KERNEL) && defined(ANATHEMA_C8_DESKTOP)
	d.dcn32 = radeonC8Display(0x1002, h->deviceID);
#endif
	d.dcn315 = radeonGraniteDisplay(0x1002, h->deviceID);
	ADResult r = adTakeOver(&d);
	for (int i = 0; i < 3 && r == kADOk && (r = adMeasure(&d, nowUs)) == kADStuck && i < 2; i++) r = kADOk;
	if (r != kADOk) { FB_LOG("radeon: no picture of the firmware's to take over (%d)", r); return false; }
	const uint32_t lb = d.external() ? kVramBase32 : kVramBase, ub = d.external() ? kVramTop32 : kVramTop;
	uint32_t lo = rd(h, lb), hi = rd(h, ub);
	for (int i = 0; i < 8 && (lo != rd(h, lb) || hi != rd(h, ub)); i++) lo = rd(h, lb), hi = rd(h, ub);
	const uint64_t base = (uint64_t)(lo & 0xffffff) << 24, bytes = (uint64_t)d.strideBytes * d.mode.srcH;
	const uint64_t end = ((uint64_t)(hi & 0xffffff) + 1) << 24;
	if (d.external() && (d.fwAddr < base || d.fwAddr >= end || bytes > end - d.fwAddr ||
	                d.fwAddr - base + bytes > 0xffffffffULL || rd(h, lb) != lo || rd(h, ub) != hi)) {
		FB_LOG("radeon: DCN 3 firmware surface 0x%llx outside the stable DCN range 0x%llx..0x%llx", d.fwAddr, base, end);
		return false;
	}
	if (lo == 0xffffffffu || hi == 0xffffffffu || !(hi & 0xffffff) || d.fwAddr - base > h->apertureLen ||
	    bytes > h->apertureLen - (d.fwAddr - base) || d.mode.srcW * 4 > kLine) {
		FB_LOG("radeon: the picture at 0x%llx is not in the window (memory 0x%x to 0x%x, window %llu)", d.fwAddr, lo, hi, h->apertureLen);
		return false;
	}
	h->surfOffset = d.fwAddr - base;
	h->surfMax = bytes;
	h->stride = d.strideBytes;
	h->pipe = d.pipe;
	h->native = d.mode;
	static_assert(sizeof h->edid == kADEdidMax, "the whole EDID has room");
	ADEdid e = {};
	// Use the live firmware timing on external DisplayPort. DCN 2.1 panel
	// AUX/DDC and backlight registers do not describe the external connectors.
	if (!d.external()) adEdid(&d, nowUs, h->modes, h->edid, &e);
	h->edidLen = e.len;
	apInit(&a->p, base);
	if (d.dcn315) FB_LOG("radeon: DCN 3.1.5 firmware output, address 0x%llx, memory 0x%llx", d.fwAddr, base);
	else if (d.dcn32) FB_LOG("radeon: DCN 3.2 firmware output, address 0x%llx, memory 0x%llx", d.fwAddr, base);
	else FB_LOG("radeon: EDID %u bytes (%d), transmitter %d, %s %d", e.len, e.why, e.port, e.aux ? "aux" : "ddc", e.line);
	const ADEdidTalk &l = e.talk;
	if (e.aux) FB_LOG("radeon: EDID in %u us: %u requests, later %u+%u (%u in a row), no %u, garbled %u, silent %u, empty %u, short %u, bits %x; last failure: step %d at %u, reply %d, try %u",
	                  e.us, l.asked, l.defers, l.i2cDefers, l.longest, l.nacks, l.garbled, l.silent, l.empty, l.cut, l.bits, l.step, l.at, l.reply, l.tries);
	FB_LOG("radeon: pipe %d, %ux%u, %u kHz (counted: %u), row %u, picture at 0x%llx of the window", d.pipe, d.mode.srcW, d.mode.srcH, d.mode.pclkKHz, d.measuredKHz, h->stride, h->surfOffset);
	return true;
}

bool amdStart(FBHW *h)
{
	h->modes[0] = h->native;
	h->modeCount = 1;
	h->curMode = 0;
	return true;
}

// lock held. The screens AnathemaRadeon set aside, as long as it says they are there
static bool screens(FBHW *h)
{
	Amd *a = A(h);
	OSData *o = OSDynamicCast(OSData, h->pci->getProperty(kRadeonScreensKey));
	if (a->stopped || !o || o->getLength() != sizeof(RadeonScreens)) return false;
	if (a->p.n) return true;
	if (a->tried) return false;
	a->tried = true;
	RadeonScreens s;
	memcpy(&s, o->getBytesNoCopy(), sizeof s);
	if (!a->homeMap) a->homeMap = window(h, h->surfOffset, h->surfMax);
	if (s.version != kRadeonScreensVersion || s.n != 3 || !a->homeMap || !apScreens(&a->p, s.off, s.room, h->surfMax, h->apertureLen)) {
		FB_LOG("radeon: no room for the display pipe's screens (%u of %llu at 0x%llx)", s.n, s.room, s.off);
		return false;
	}
	if (!(a->scrMap = window(h, s.off, 3 * s.room))) { a->p.n = 0; FB_LOG("radeon: the screens can't be mapped"); return false; }
	a->scrBase = a->p.scr[0];
	FB_LOG("radeon: 3 screens of %llu KB for the display pipe at 0x%llx", h->surfMax >> 10, s.off);
	return true;
}

static uint8_t *at(FBHW *h, uint32_t off)
{
	Amd *a = A(h);
	return off == a->p.home ? (uint8_t *)a->homeMap->getVirtualAddress() : (uint8_t *)a->scrMap->getVirtualAddress() + (off - a->scrBase);
}

struct Surface { IOMemoryDescriptor *md; uint64_t base; };
static bool readSurface(void *c, uint64_t from, void *to, uint32_t n) { Surface *s = (Surface *)c; return s->md->readBytes(s->base + from, to, n) == n; }

// Lock held. A surface's picture may be in the chip's memory instead of in its pages (AnathemaRadeon/twins.h)
static bool twinCall(Amd *a, uint32_t what, uint32_t sid)
{
	const OSSymbol *call = a->engine ? OSSymbol::withCString("AnathemaRadeonTwin") : nullptr;
	const IOReturn r = call ? a->engine->callPlatformFunction(call, true, (void *)(uintptr_t)what, (void *)(uintptr_t)sid, nullptr, nullptr) : kIOReturnNotReady;
	OSSafeReleaseNULL(call);
	return r == kIOReturnSuccess;
}

// Lock held. Ask the copy engine for a whole frame. The processor reads a surface that is write combined
// far slower than the engine does.
static IOReturn engineCopy(FBHW *h, const AnaScanoutFrame *f, uint32_t to)
{
	Amd *a = A(h);
	const FBMode *m = &h->modes[0];
	// Only a hidden spare can be retired if the device never signals.
	if (a->p.n != 3 || a->p.stuck || a->p.off || to == a->p.newest) return kIOReturnNotReady;
	if (f->mdOffset >> 32) return kIOReturnNotReady;
	if (to == a->p.home || f->stride != h->stride || f->w != m->srcW || f->h != m->srcH || nowNS() < a->engineNS) return kIOReturnNotReady;
	if (!a->engine) {
		OSIterator *it = h->pci->getClientIterator();
		while (OSObject *o = it ? it->getNextObject() : nullptr)
			if (o->metaCast("AnathemaRadeon")) { a->engine = (IOService *)o; o->retain(); break; }
		OSSafeReleaseNULL(it);
	}
	const OSSymbol *call = a->engine ? OSSymbol::withCString("AnathemaRadeonPresent") : nullptr;
	const IOReturn r = call ? a->engine->callPlatformFunction(call, true, f->md, (void *)((uint64_t)f->sid << 32 | f->mdOffset),
	                              (void *)((uint64_t)to << 32 | f->stride), (void *)((uint64_t)f->h << 32 | f->w)) : kIOReturnNotReady;
	OSSafeReleaseNULL(call);
	if (r != kIOReturnSuccess && r != kIOReturnAborted) a->engineNS = nowNS() + kBackNS;     // asking costs time too
	return r;
}

static APDone look(Amd *a)       // lock held
{
	const uint64_t frame = a->p.seq;
	const bool home = a->p.front < 0;
	const APDone d = apLook(&a->p, nowNS());
	if (d != kAPStuck) return d;
	ADState s;
	const bool known = adState(&a->p.d, &s) == kADOk;
	if (home) FB_LOG("radeon: the way back to the firmware's screen never came: software's picture is copied into the one shown");
	else FB_LOG("radeon: frame %llu never came on the screen (%d. time, %d count): frames are drawn into the picture shown (0x%llx, panel's frame %u)", frame,
	            a->p.gaveUps, a->p.gaveUp, known ? s.inUse : 0ull, known ? s.frame : 0u);
	return d;
}

// After a failed engine copy there may be just two screens. If one is requested and the other
// still in use, give the final CPU fallback one refresh at 48 Hz. No deferred access to the source.
static bool waitForSpare(FBHW *h, uint32_t *to)
{
	Amd *a = A(h);
	APanel &p = a->p;
	const uint64_t seq = p.seq, software = a->softNS, start = nowNS();
	const int front = p.front;
	if (front < 0 || front >= 2) return false;
	for (int waits = 0; ; waits++) {
		// Recheck after dropping the lock. A new frame, display sleep or
		// the return to software drawing supersedes this frame.
		if (a->stopped || a->dark || a->softNS != software || p.off || p.soft || p.stuck || p.going ||
		    p.d.dead || p.n != 2 || p.seq != seq || p.front != front || p.d.shown != p.vram + p.scr[front]) return false;
		if (nowNS() - start > 25000000) return false;
		if (adFlipDone(&p.d) && apTarget(&p, to)) return screens(h);
		if (waits == 21) return false;
		IOLockUnlock(a->lock);
		IOSleep(1);
		IOLockLock(a->lock);
	}
}

#ifndef AMD_SPOT                                        // the test makes this slow too
#define AMD_SPOT(p) (*(const volatile uint32_t *)(p))
#endif
static uint32_t spot(FBHW *h, const uint8_t *screen, uint32_t i)
{
	const uint32_t y = (2 * i + 1) * h->native.srcH / (2 * kSpots), x = i * 997 % h->native.srcW;
	return AMD_SPOT(screen + (uint64_t)y * h->stride + x * 4);
}
static bool spotsBlack(FBHW *h, const uint8_t *screen, uint64_t bytes, uint64_t end = ~0ull)       // the first so many; not known by `end`: no
{
	for (uint32_t i = 0; i < kSpots && ((2 * i + 1) * h->native.srcH / (2 * kSpots) + 1) * (uint64_t)h->stride <= bytes; i++) if (nowNS() >= end || (spot(h, screen, i) & 0xffffff)) return false;
	return true;
}

static bool homeThere(FBHW *h)   // lock held
{
	Amd *a = A(h);
	if (!a->homeMap) a->homeMap = window(h, h->surfOffset, h->surfMax);
	return a->homeMap;
}

static void remember(FBHW *h, uint64_t end = ~0ull)    // lock held, no longer than until `end`. Before any of it is made black: what was there stays the old one, whoever brings it back
{
	Amd *a = A(h);
	if (a->homeDone) return;
	a->known = 0;
	for (uint32_t i = 0; i < kSpots && homeThere(h) && nowNS() < end; i++, a->known = i) a->before[i] = a->last[i] = spot(h, at(h, a->p.home), i);
}

// Lock held. Software says nothing when it has drawn: is there something in the firmware's screen that is neither the picture from before
// nor the black that we or IOFramebuffer painted over it? still: has it stood still since the last look (not half a picture)
static bool changed(FBHW *h, bool *still = nullptr)
{
	Amd *a = A(h);
	bool other = false, same = true;
	if (!homeThere(h)) return false;
	for (uint32_t i = 0; i < a->known; i++) {
		const uint32_t v = spot(h, at(h, a->p.home), i);
		other = other || (v != a->before[i] && (v & 0xffffff));
		same = same && v == a->last[i];
		a->last[i] = v;
	}
	if (still) *still = same;
	return other;
}
static bool drawn(FBHW *h) { bool still; return changed(h, &still) && still; }

// Lock held. On with a screen's black, at least a little and for about `limit`
static void paintOn(FBHW *h, uint32_t screen, uint64_t *done, uint64_t limit)
{
	const uint64_t t0 = nowNS();
	while (*done < h->surfMax) {
		const uint64_t n = h->surfMax - *done < 4096 ? h->surfMax - *done : 4096;
		memset(at(h, screen) + *done, 0, (size_t)n);
		__asm__ volatile("sfence" ::: "memory");        // or the time is that of the write buffers
		*done += n;
		if (nowNS() - t0 >= limit) break;
	}
}

// Lock held. All of it until `end`, and no longer than the chip answers. false: it is gone
static bool paintUntil(FBHW *h, uint32_t screen, uint64_t *done, uint64_t end)
{
	while (*done < h->surfMax && nowNS() < end) {
		if (adGone(&A(h)->p.d)) return false;
		for (int i = 0; i < 16 && *done < h->surfMax && nowNS() < end; i++) paintOn(h, screen, done, 0);      // 4 KB
	}
	return true;
}

static uint64_t paintEnd(Amd *a) { return nowNS() + (a->p.d.fwLamp != ~0u ? kSleepPaintNS : kMonitorPaintNS); }

// Lock held. Is the firmware's screen black? It may have been drawn in since
static bool homeBlack(FBHW *h, uint64_t end = ~0ull)
{
	Amd *a = A(h);
	if (!homeThere(h)) return false;
	if (a->homeDone && !spotsBlack(h, at(h, a->p.home), a->homeDone, end)) a->homeDone = 0;
	return a->homeDone >= h->surfMax;
}

// Lock held, the lamp off. The chip's firmware lights its own screen on waking, before any of macOS runs: what it shows then is what is left there now.
// Until `end`, and no longer than the chip answers: the PC goes to sleep in any case
static void blackHome(FBHW *h, uint64_t end)
{
	Amd *a = A(h);
	if (homeBlack(h, end) || !homeThere(h)) return;
	const uint64_t t0 = nowNS(), was = a->homeDone;
	const bool gone = !paintUntil(h, a->p.home, &a->homeDone, end);
	FB_LOG("radeon: %llu of %llu KB of the firmware's screen black, %llu before, in %llu us%s", a->homeDone >> 10, h->surfMax >> 10, was >> 10, (nowNS() - t0) / 1000,
	       gone ? ": the chip is gone" : a->homeDone < h->surfMax ? ": out of time, asleep all the same" : "");
}

// Lock held: this screen is going to be drawn in
static void notBlack(Amd *a, uint32_t screen)
{
	if (a->black == screen) a->black = 0;
	if (a->blackNext == screen) a->blackNext = 0;
	if (a->p.home == screen) a->homeDone = 0;
}

// Lock held, never waits. The display is to be on: lit as soon as a new picture is on the screen, or after kFirstFrameNS with what there is
static void firstFrame(FBHW *h)
{
	Amd *a = A(h);
	uint32_t from, to;
	if (!a->hold || a->stopped || a->dark || a->due || a->p.d.dead) return;
	if (a->p.going && !a->p.stuck) return;          // the chip takes one flip at a time, the black one included; given up after kAPGiveUpNS
	const uint64_t now = nowNS();
	if (a->p.off) {
		if (!a->fresh && !(a->p.newest == a->p.home && drawn(h))) {
			// the old one may still be there in part (no time before the sleep), or have been put back
			if (a->p.newest == a->p.home && !h->textOnly && now + kFirstFrameNS - kOldHomeNS >= a->holdNS && !changed(h) && !homeBlack(h)) {
				if (homeThere(h)) paintOn(h, a->p.home, &a->homeDone, 6 * kLookNS);
				if (now < a->holdNS + kLastPaintNS) return;     // 3 s are the end, this look and the lamp included
				FB_LOG("radeon: 3 s without a new picture, %llu of %llu KB of the old one painted over: lit as it is", a->homeDone >> 10, h->surfMax >> 10);
			}
			if (now < a->holdNS) return;
			FB_LOG("radeon: no new picture since the display was asked for: lit without");
		}
		a->copied = false;
		apOn(&a->p, now);
		a->holdNS = now + kDueNS;
		if (a->p.going && !a->p.stuck) return;
	}
	if (a->p.stuck && now < a->holdNS && !a->copied && apBehind(&a->p, &from, &to)) return;
	a->hold = a->slept = false;
	if (a->p.newest == a->p.home) a->homeDone = 0;       // software may draw there from now on
	a->due = !adLamp(&a->p.d, true);
	a->dueNS = now;
}

// lock held, screens there. A frame on its way to the panel; false: no free target or the surface can't be read
static bool put(FBHW *h, const FlipSource *from, uint32_t stride, uint32_t w, uint32_t rows, int format, uint64_t *seq,
                const AnaScanoutFrame *f = nullptr)
{
	Amd *a = A(h);
	uint32_t to;
	const uint64_t t0 = nowNS();
	*seq = 0;
	// The frame before, or the way home, comes first. The others may have the lock meanwhile; it ends when that is given up
	while (look(a) == kAPWait && !a->p.stuck) {
		IOLockUnlock(a->lock);
		IOSleep(1);
		IOLockLock(a->lock);
	}
	// a last frame that comes after software took over would hide everything software draws from then on
	if (a->stopped || (a->softNS && nowNS() - a->softNS < kLateFrameNS)) return true;
	apAgain(&a->p, nowNS());
	const uint64_t t1 = nowNS();
	bool engine = false;
	// a card that is gone takes frames and shows none: nothing waits for it
	for (int i = 0; i < 2; i++) {
		if (!apTarget(&a->p, &to) && !apSpare(&a->p, &to)) {
			if (f || !waitForSpare(h, &to)) return a->p.d.dead;
		}
		bool busy;
		notBlack(a, to);
		const IOReturn r = f && format == 1 && !a->p.d.dead ? engineCopy(h, f, to) : kIOReturnNotReady;
		engine = r == kIOReturnSuccess;
		// AnathemaRadeon reports a timed-out fence as a general error.
		// Its last write may still arrive. Leave that screen mapped and
		// use the other two for this and all subsequent CPU copies.
		if (r == kIOReturnError || r == kIOReturnTimeout) {
			apRetire(&a->p, to);
			if (!apTarget(&a->p, &to) && !apSpare(&a->p, &to)) return false;
		}
		// Its picture is in a twin that can't be shown: the pages are older than what is on the screen, which stays
		if (!engine && f && twinCall(a, 'miss', f->sid)) return true;
		if (!engine && !flipCopy(at(h, to), h->stride, h->modes[0].srcW, h->modes[0].srcH, from, stride, w, rows, format, a->line)) return false;
		__asm__ volatile("sfence" ::: "memory");
		*seq = apShow(&a->p, to, nowNS(), &busy);
		if (!busy) break;
	}
	const uint64_t copy = nowNS() - t1;
	if (a->hold) {
		a->fresh = true;
		firstFrame(h);
		if (a->p.going && a->p.front >= 0) *seq = a->p.seq;     // it is on its way now
	}
	a->n.frames++;
	a->n.engine += engine;
	a->n.waitNS += t1 - t0;
	a->n.copyNS += copy;
	if (copy > a->n.worstNS) a->n.worstNS = copy;
	return true;
}

IOReturn amdFlipShow(FBHW *h, AnaScanoutFrame *f)
{
	Amd *a = A(h);
	const int format = flipFormat(f->format);
	const bool wired = format && !f->addressFormat && !f->compression && f->md && f->md->prepare(kIODirectionOut) == kIOReturnSuccess;
	IOReturn r = kIOReturnUnsupported;
	IOLockLock(a->lock);
	if (a->twinsOff && !a->dark && (!a->p.off || a->hold)) a->twinsOff = !twinCall(a, 'lit ', 0);
	if (wired && f->mdOffset < f->md->getLength() && screens(h)) {
		Surface src = {f->md, f->mdOffset};
		const FlipSource from = {&src, readSurface, f->md->getLength() - f->mdOffset};
		if (put(h, &from, f->stride, f->w, f->h, format, &f->seq, f)) r = kIOReturnSuccess;
	}
	// the display pipe would copy the pages itself
	if (r != kIOReturnSuccess && twinCall(a, 'miss', f->sid)) f->seq = 0, r = kIOReturnSuccess;
	IOLockUnlock(a->lock);
	if (wired) f->md->complete(kIODirectionOut);
	return r;
}

// The display pipe copied a frame we didn't take into amdFlipMemory's
void amdFlipPush(FBHW *h)
{
	Amd *a = A(h);
	uint64_t seq;
	IOLockLock(a->lock);
	if (screens(h) && a->wire) {
		Surface src = {a->wire, 0};
		const FlipSource from = {&src, readSurface, a->wire->getLength()};
		put(h, &from, h->stride, h->modes[0].srcW, h->modes[0].srcH, 1, &seq);
	}
	IOLockUnlock(a->lock);
}

bool amdFlipDone(FBHW *h, uint64_t seq)
{
	Amd *a = A(h);
	if (!seq) return true;
	IOLockLock(a->lock);
	const bool wait = look(a) == kAPWait && seq == a->p.seq && a->p.front >= 0;
	firstFrame(h);
	const bool say = !wait && a->p.shown == seq && (seq == 1 || seq % 3600 == 0) && a->said != seq;
	if (say) a->said = seq;
	IOLockUnlock(a->lock);
	if (say) FB_LOG("radeon: %llu frames of the display pipe shown", seq);
	return !wait;
}

static void goHome(FBHW *h)
{
	Amd *a = A(h);
	IOLockLock(a->lock);
	if (!a->stopped) apHome(&a->p, nowNS());
	// asked for once the frame under way is there (or given up): after a stop nobody else would do it
	while (!a->stopped && a->p.homeNext && look(a) == kAPWait && a->p.homeNext) {
		IOLockUnlock(a->lock);
		IOSleep(1);
		IOLockLock(a->lock);
	}
	IOLockUnlock(a->lock);
}

void amdFlipHome(FBHW *h)        // for software, which draws there from now on
{
	Amd *a = A(h);
	if (!a || !a->lock) return;
	IOLockLock(a->lock);
	a->homeDone = 0;
	IOLockUnlock(a->lock);
	goHome(h);
}

// Panic context: without the lock, and without the wait for the frame under way. adHome leaves a chip alone that is gone or whose pipe is off
bool amdPanicHome(FBHW *h)
{
	Amd *a = A(h);
	if (!a || a->stopped || a->away || a->dark || a->hold || !a->p.d.taken) return false;       // hold: the lamp is still off after a wake
	adHome(&a->p.d);
	return !a->p.d.dead;
}

// WindowServer says who draws from now on
void amdFlipServer(FBHW *h, bool gpu)
{
	Amd *a = A(h);
	if (!a || !a->lock) return;
	IOLockLock(a->lock);
	a->softNS = gpu ? 0 : nowNS();
	IOLockUnlock(a->lock);
	if (!gpu) amdFlipHome(h);
}

static bool goDark(FBHW *h)      // lock held; then wait for the black picture
{
	Amd *a = A(h);
	uint32_t to;
	twinCall(a, 'dark', 0);                        // no picture from before is shown once it is lit again
	a->twinsOff = a->engine;
	screens(h);
	if (!apDark(&a->p, &to)) return false;
	const uint64_t end = a->endNS ? a->endNS : paintEnd(a);
	if (apBlack(&a->p, to)) {
		ADState s;
		if (a->black && a->black != a->p.newest && spotsBlack(h, at(h, a->black), h->surfMax, end)) to = a->black;
		else if ((a->slept || (a->endNS && a->p.d.fwLamp != ~0u)) && adState(&a->p.d, &s) == kADOk && s.inUse == a->p.vram + a->p.home && (a->p.d.fwLamp != ~0u || homeBlack(h, end)))
			to = a->p.home;                         // black, or dark by its lamp: enough for now, blackSteps does the rest, before the PC's sleep leaveBlack
		else {
			a->blackNext = a->black = 0;
			adLamp(&a->p.d, false);                 // not only after the painting
			uint64_t done = 0;
			paintUntil(h, to, &done, end);          // the rest is dark by the lamp, and not lit again: a wake starts from the firmware's screen
			if (done >= h->surfMax) a->black = to;
		}
	}
	__asm__ volatile("sfence" ::: "memory");
	return apOff(&a->p, to, nowNS());
}

// Lock held, every 10 ms while it says so: what has to be black at the next sleep or wake, while nobody waits. The firmware's screen as soon as the pipe shows
// another one. After a wake that one is shown, and software may draw there: for a monitor, which has no lamp of ours, another one
static bool blackSteps(FBHW *h)
{
	Amd *a = A(h);
	APanel &p = a->p;
	if (!p.n || p.d.dead || p.going || p.stuck || p.homeNext || a->due || !homeThere(h)) return false;
	if (!p.off) {
		if (p.front < 0 || p.newest == p.home || a->softNS || a->homeDone >= h->surfMax) return false;
		remember(h);
		paintOn(h, p.home, &a->homeDone, kStepNS);
		if (a->homeDone >= h->surfMax) FB_LOG("radeon: the firmware's screen is black");
		return true;
	}
	if (a->dark && a->slept && !h->textOnly && !homeBlack(h) && !changed(h)) {      // the rest of what the sleep had no time for
		paintOn(h, p.home, &a->homeDone, kLookNS);
		return true;
	}
	ADState s;
	if (a->black || adState(&p.d, &s) != kADOk || s.inUse != p.vram + p.home) return false;
	if (!a->blackNext) {
		if (!apDark(&p, &a->blackNext) || !apBlack(&p, a->blackNext)) { a->blackNext = 0; return false; }
		a->blackDone = 0;
	}
	paintOn(h, a->blackNext, &a->blackDone, kStepNS);
	if (a->blackDone < h->surfMax) return true;
	a->black = a->blackNext;
	a->blackNext = 0;
	p.off = false;
	a->due = !goDark(h);
	return false;
}

// Every so many ms (the answer): did the last flip come through, and if none does any more, the newest picture into the screen that is shown.
// 5 ms at a time: the processor reads that memory slowly
uint32_t amdLook(FBHW *h)
{
	Amd *a = A(h);
	uint32_t ms = 200, from, to;
	IOLockLock(a->lock);
	// first after as long as any flip gets: the one under way when the card fell silent may still be waiting in it
	if (a->p.d.dead && !a->away) a->backNS = nowNS() - kBackNS + kAPGiveUpNS;
	a->away = a->p.d.dead;
	if (!a->stopped && a->p.d.dead && nowNS() - a->backNS >= kBackNS) {
		a->backNS = nowNS();
		if (apBack(&a->p, a->backNS)) {
			FB_LOG("radeon: the card answers again: the picture goes on");
			a->due = true;                  // the screen went off or on meanwhile, or half of it was done when the card fell silent
		}
	}
	// a chip that takes no flip shows the last picture, dark only by its lamp: black as soon as it takes one (apAgain says when to try)
	const bool bright = a->dark && a->p.off && a->p.stuck && a->p.n;
	if (!a->stopped && (a->due || bright) && !a->p.d.dead && (!a->p.going || a->p.stuck) && nowNS() - a->dueNS >= kDueNS) {
		a->dueNS = nowNS();
		apAgain(&a->p, a->dueNS);
		const bool dark = a->dark || a->hold;
		if (dark && (a->due || !a->p.stuck)) a->p.off = false;       // from the beginning
		const bool done = dark ? goDark(h) : adLamp(&a->p.d, true);
		if (a->due && done) FB_LOG("radeon: the display is %s after all", a->dark ? "asleep" : dark ? "dark until the first picture" : "on");
		a->due = !done;
	}
	if (!a->stopped) {
		look(a);
		if (a->p.going) ms = 10;
		if (a->homeMap && a->scrMap && apBehind(&a->p, &from, &to)) {
			ms = 10;
			notBlack(a, to);
			if (from != a->from || to != a->to) { a->from = from; a->to = to; a->row = 0; }
			const uint32_t bytes = h->native.srcW * 4, rows = h->native.srcH;
			for (const uint64_t t0 = nowNS(); a->row < rows && nowNS() - t0 < kLookNS;)
				for (uint32_t i = 0; i < 16 && a->row < rows; i++, a->row++) {
					memcpy(a->line, at(h, from) + (uint64_t)a->row * h->stride, bytes);
					memcpy(at(h, to) + (uint64_t)a->row * h->stride, a->line, bytes);
				}
			__asm__ volatile("sfence" ::: "memory");
			if (a->row >= rows) { a->row = 0; a->copied = true; apCopied(&a->p, to); }
		} else a->row = 0;
		firstFrame(h);
		if (blackSteps(h) || a->hold) ms = 10;
	}
	char text[160] = "";
	if (a->n.frames != a->n.said && nowNS() - a->n.saidNS >= kBackNS) {
		a->n.said = a->n.frames;
		a->n.saidNS = nowNS();
		snprintf(text, sizeof text, "frames %llu, by the copy engine %llu, us waited %llu, us copied %llu, longest %llu", a->n.frames, a->n.engine,
		         a->n.waitNS / 1000, a->n.copyNS / 1000, a->n.worstNS / 1000);
		a->n.worstNS = 0;
	}
	IOLockUnlock(a->lock);
	if (text[0]) h->pci->setProperty(kFlipsKey, text);
	return ms;
}

IOMemoryDescriptor *amdFlipMemory(FBHW *h)
{
	Amd *a = A(h);
	IOLockLock(a->lock);
	if (screens(h) && !a->wire && (a->wire = IOBufferMemoryDescriptor::withOptions(kIODirectionInOut, round_page(h->surfMax), page_size)))
		memset(a->wire->getBytesNoCopy(), 0, a->wire->getLength());
	IOMemoryDescriptor *md = a->p.n ? a->wire : nullptr;
	IOLockUnlock(a->lock);
	return md;
}

static void settle(Amd *a)       // lock held, but not all the time: until the flip under way is there or given up
{
	while (!a->stopped && look(a) == kAPWait && !a->p.stuck) {
		IOLockUnlock(a->lock);
		IOSleep(1);
		IOLockLock(a->lock);
	}
}

// Display sleep and back. What the firmware set stays as it is: timing, clocks, link, brightness. On: not at once (firstFrame), for
// WindowServer draws only after this has returned
bool amdPower(FBHW *h, bool on)
{
	Amd *a = A(h);
	if (!a || !a->lock) return false;
	IOLockLock(a->lock);
	a->dark = !on;
	const bool held = !on && a->hold && a->p.off;    // dark still
	if (!on) a->hold = false;
	if (!a->stopped && !on && !a->p.off) settle(a);
	bool ok = !a->stopped && a->p.off == on;
	if (on) {
		if (!a->stopped && !a->hold && (ok || a->due)) {
			if (!a->slept) remember(h);
			a->hold = true;
			a->fresh = false;
			a->p.newest = a->p.home;                // not a frame from before, nor one drawn meanwhile: that may be a desktop that is locked by now
			a->holdNS = nowNS() + kFirstFrameNS;
		}
	} else if (ok) {
		a->due = !goDark(h);
		if ((ok = a->p.off)) settle(a);
	}
	if (!on) a->dueNS = nowNS();
	ok = (ok || (held && !a->stopped)) && !a->p.d.dead;
	IOLockUnlock(a->lock);
	return ok;
}

static void leaveBlack(FBHW *h)  // lock held, the lamp off, before the PC's sleep
{
	Amd *a = A(h);
	const uint64_t end = a->endNS ? a->endNS : nowNS() + kSleepPaintNS;
	if (a->stopped || adGone(&a->p.d)) return;      // a chip that is gone may take long for every answer
	if (!a->slept) remember(h, end);                // after a wake nobody saw it is black, or what IOFramebuffer put back
	a->slept = true;
	if (!h->textOnly) blackHome(h, end);
}

bool amdSleep(FBHW *h, bool dark)
{
	Amd *a = A(h);
	if (dark) {                                     // first, or the firmware's picture is seen on the way
		IOLockLock(a->lock);
		if (!a->stopped) adLamp(&a->p.d, false);
		leaveBlack(h);
		IOLockUnlock(a->lock);
	}
	goHome(h);
	IOLockLock(a->lock);
	if (!dark && !a->stopped && (a->p.off || a->hold)) {     // the lamp as the firmware had it, at once
		settle(a);
		apOn(&a->p, nowNS());
		settle(a);
		adLamp(&a->p.d, true);
	}
	a->hold = false;
	if (dark) {
		a->dark = a->due = false;
		if (!a->stopped && a->p.off) {
			settle(a);
			apOn(&a->p, nowNS());
			settle(a);
		}
		dark = !a->stopped && adLamp(&a->p.d, false);
	}
	a->stopped = true;
	IOLockUnlock(a->lock);
	return dark;
}

// The picture is back only if the firmware lit the same one again. Dark first in any case: what it lit is from before the sleep
bool amdWake(FBHW *h, bool lit)
{
	Amd *a = A(h);
	IOLockLock(a->lock);
	// the PC's sleep was called off and the chip never lost its power: nobody else lights the lamp, whatever becomes of the picture
	const bool left = adLampLeft(&a->p.d);
	ADisp d = {};
	d.io = a->p.d.io;
	d.base = a->p.d.base;
	const bool ok = adTakeOver(&d) == kADOk && d.pipe == a->p.d.pipe && d.fwAddr == a->p.d.fwAddr && d.strideBytes == h->stride && d.mode.srcW == h->native.srcW && d.mode.srcH == h->native.srcH;
	if (ok) {
		d.mode = a->p.d.mode;
		if (left) d.fwLamp = a->p.d.fwLamp;
		a->p.d = d;
		adLamp(&a->p.d, false);
		if (!a->slept) remember(h);
		a->slept = true;
		a->p.front = -1;
		a->p.stuck = a->p.homeNext = false;
		a->p.going = true;                      // the way home from before may still be under way: the chip takes one at a time
		apAsked(&a->p, nowNS());
		a->p.gaveUp = 0;                        // it starts afresh
		a->p.pauseNS = kAPRetryNS;
		a->p.newest = a->p.home;
	}
	else if (left) adLamp(&a->p.d, true);           // nobody would light it later: better lit now than dark for good
	a->stopped = !ok;
	IOLockUnlock(a->lock);
	if (ok) amdPower(h, false);                     // the firmware has lit it. What can't be done at once amdLook does
	if (ok && lit) amdPower(h, true);
	return ok;
}

bool amdShows(FBHW *h)
{
	Amd *a = A(h);
	if (!a || !a->lock) return false;
	IOLockLock(a->lock);
	const bool on = !a->stopped && adShows(&a->p.d) && !(a->p.d.fwLamp == ~0u && a->p.off);       // no backlight known: a black picture is dark
	IOLockUnlock(a->lock);
	return on;
}

// The PC sleeps, but the chip keeps its power and its mode, and nobody turns the picture off for us: dark as for display sleep, then
// no register is touched until amdRise. false: the panel may still be lit
bool amdRest(FBHW *h)
{
	Amd *a = A(h);
	IOLockLock(a->lock);
	a->endNS = paintEnd(a);                         // for both screens together
	IOLockUnlock(a->lock);
	amdPower(h, false);
	IOLockLock(a->lock);
	const bool dark = a->p.off && !a->p.d.dead && !a->due;
	leaveBlack(h);
	a->endNS = 0;
	a->stopped = true;
	IOLockUnlock(a->lock);
	return dark;
}

// The chip counts as gone until it shows the picture it was left with. One that is late, or away for good, is asked again by amdLook
bool amdRise(FBHW *h, bool lit)
{
	Amd *a = A(h);
	IOLockLock(a->lock);
	a->stopped = false;
	a->dark = true;
	a->p.newest = a->p.home;                        // black by now: a frame from before is not shown again
	a->p.d.dead = a->away = true;
	a->backNS = nowNS();
	const bool there = apBack(&a->p, a->backNS);
	a->away = !there;
	if (!there) a->due = true;
	else {                                          // a firmware that lights its picture on waking did so behind our back: what was off before the sleep proves nothing
		adLamp(&a->p.d, false);
		a->p.off = false;
	}
	IOLockUnlock(a->lock);
	if (there) amdPower(h, false);
	if (lit) amdPower(h, true);                     // also without the chip: amdLook goes on from there
	IOLockLock(a->lock);
	const bool ok = there && !a->p.d.dead && !a->due;
	IOLockUnlock(a->lock);
	return ok;
}

void amdStop(FBHW *h) { if (h->amd) amdSleep(h); }

void amdFree(FBHW *h)
{
	Amd *a = A(h);
	if (!a) return;
	OSSafeReleaseNULL(a->homeMap);
	OSSafeReleaseNULL(a->scrMap);
	OSSafeReleaseNULL(a->wire);
	OSSafeReleaseNULL(a->engine);
	if (a->line) IOFree(a->line, kLine);
	if (a->lock) IOLockFree(a->lock);
	IODelete(a, Amd, 1);
	h->amd = nullptr;
}
