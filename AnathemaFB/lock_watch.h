// After a wake the old desktop must not be seen before the lock window. lock_*_test.cpp show that for one driver each: AnathemaFB.cpp's own
// dropPicture, displayPower, hardwareSleep and hardwareWake (lock_watch.sh cuts them out) run with the real driver on its pretend chip, and the
// screen is looked at after every register write, every painted step and every look at the clock.
//
// Before this file: hw.h and the driver under test (LOCK_INTEL, LOCK_AMD, LOCK_VIRTIO, LOCK_BOCHS, LOCK_GEN12), and a clock:
//   static uint64_t lockNow();  static void lockPass(uint64_t ns);
// LOCK_OWN: a driver that isn't under AnathemaFB.cpp. It says itself what off, on, sleep and wake are (LockPath).
// The time is the pretend clock's; only memory on the card costs any (lock.nsPerKB), by the byte.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

[[maybe_unused]] static uint64_t lockNow();
static void lockPass(uint64_t ns);

static const uint32_t kOld = 0x00c0ffee, kNew = 0x00123456;       // no driver writes these by itself
static const uint64_t kLockPaintMax = 100000000;                  // ns "on" may paint

struct LockScreen {
	const char *name = "?";
	bool (*lit)() = nullptr;                   // somebody before the screen sees what the chip scans
	const uint32_t *(*scan)() = nullptr;       // ... which is this
	uint32_t stride = 0, rows = 0, width = 0;  // pixels
	const uint8_t *card = nullptr;             // the slow memory
	uint64_t cardLen = 0, nsPerKB = 0;
	// what was seen
	bool watch = false;
	const char *during = "";
	uint64_t looks = 0, litLooks = 0, seenOld = 0, paintNS = 0, fwLit = 0;
	uint32_t gaps = 0;                         // LockPath::gaps that were met
	char first[260] = "";
};
static LockScreen lock;
static int lockBad;
#define LOCK_BAD(...) do { lockBad++; printf("LOCK %s: ", lock.name); printf(__VA_ARGS__); printf("\n"); } while (0)

static uint32_t lockRowsAt(const uint32_t *p, uint32_t colour)        // rows with it. The ends and the middle: pictures are filled by whole rows
{
	uint32_t n = 0;
	for (uint32_t y = 0; p && y < lock.rows; y++) {
		const uint32_t *r = p + (uint64_t)y * lock.stride;
		n += (r[0] & 0xffffff) == colour || (r[lock.width / 2] & 0xffffff) == colour || (r[lock.width - 1] & 0xffffff) == colour;
	}
	return n;
}

static uint32_t lockRows(uint32_t colour) { return lockRowsAt(lock.scan(), colour); }        // in what the chip scans

static void lockLook(const char *at)
{
	if (!lock.watch) return;
	lock.looks++;
	if (!lock.lit()) return;
	lock.litLooks++;
	const uint32_t n = lockRows(kOld);
	if (n && !lock.seenOld++) snprintf(lock.first, sizeof lock.first, "%u of %u old rows on a lit screen during \"%s\", seen at: %s", n, lock.rows, lock.during, at);
}

static void lockFill(volatile void *to, uint32_t colour)
{
	for (uint32_t y = 0; y < lock.rows; y++) for (uint32_t x = 0; x < lock.width; x++) ((volatile uint32_t *)to)[(uint64_t)y * lock.stride + x] = colour;
}

// the painter's memset: takes its time, and is looked at on the way
static void *lockSet(void *p, int v, size_t n)
{
	const bool card = (uint8_t *)p >= lock.card && (uint8_t *)p < lock.card + lock.cardLen;
	lockLook("before a painted step");
	(memset)(p, v, n);
	const uint64_t t = card ? n * lock.nsPerKB / 1024 : n / 10;      // 10 GB/s through a cache
	lock.paintNS += t;
	lockPass(t);
	lockLook("after a painted step");
	return p;
}
#define memset lockSet
#include "paint_limit.h"
#include "paint_asleep.h"
#undef memset

#ifndef LOCK_OWN
// ---- as much of AnathemaFB as the four functions touch, and the drivers that aren't under test
#ifndef FB_LOG
#define FB_LOG(...) do { char lb[300]; snprintf(lb, sizeof lb, __VA_ARGS__); } while (0)
#endif
#ifndef LOCK_INTEL
bool intelPower(FBHW *, bool) { return true; }
bool intelWake(FBHW *, bool) { return true; }
bool intelFenceBack(FBHW *) { return true; }
bool intelSetsModes(FBHW *) { return false; }
bool intelSwitches(FBHW *) { return false; }
bool intelPanel(FBHW *) { return false; }
bool intelDark(FBHW *) { return false; }
void intelIrqEnable(FBHW *, bool) {}
void intelFlipHome(FBHW *, bool) {}
#endif
#ifndef LOCK_AMD
bool amdPower(FBHW *, bool) { return true; }
bool amdRest(FBHW *) { return true; }
bool amdRise(FBHW *, bool) { return true; }
bool amdSleep(FBHW *, bool) { return true; }
bool amdWake(FBHW *, bool) { return true; }
#endif
#ifndef LOCK_GEN12
void gen12FlipRestore(FBHW *) {}
#endif
#ifndef LOCK_VIRTIO
void virtioPipeRelease(FBHW *) {}
void virtioSleep(FBHW *) {}
bool virtioWake(FBHW *) { return true; }
#endif
#ifndef LOCK_BOCHS
void bochsSleep(FBHW *) {}
bool bochsWake(FBHW *) { return true; }
#endif
void svgaSleep(FBHW *) {}
bool svgaWake(FBHW *) { return true; }

struct LockTimer { void setTimeoutMS(uint32_t) {} void cancelTimeout() {} };
struct LockColours { void setAwake(bool) {} void setLit(bool) {} };
static uint64_t uptimeNS() { lockLook("a look at the clock"); return lockNow(); }
static uint64_t uptimeMS() { return lockNow() / 1000000; }
struct AnathemaFB {
	FBHW hw = {};
	volatile unsigned char *fFrameBuffer = nullptr;
	bool poweredOff = false, oldPicture = false, darkWake = false, displayOn = false, managed = true;
	uint64_t darkAt = 0, darkWakeAt = 0;
	uint32_t darkLooks = 0, darkLit = 0;
	void *light = nullptr;
	LockTimer *plugTimer = nullptr, *darkTimer = nullptr, *wakeLook = nullptr, *refreshTimer = nullptr;
	LockColours *colours = nullptr;
	bool cardAnswers() { return true; }
	void monitorSeen(bool) {}
	void darkWakeOver(const char *) { darkWake = false; }
	void lightOff() {} void lightOn() {}       // the light held until a new picture would hide a mistake: what is behind it counts
	void hardwareSleep();
	void hardwareWake(bool lit = true);
	void dropPicture(const char *when);
	void displayPower(bool on);
};
#include "lock_parts.inc"
static AnathemaFB fb;
#endif

// ---- the story: a desktop is up, the screen goes off, the key is pressed. `flip` (may be null) brings a picture through the display pipe
struct LockPath {
	void (*draw)(uint32_t colour);             // software's own screen
	bool (*flip)(uint32_t colour) = nullptr;   // false: not taken (while the screen is off)
	bool onlyFlipped = false;                  // software's own screen has a run of its own
	void (*home)() = nullptr;                  // the pipe is given back: software draws again
	void (*frames)() = nullptr;                // a few refreshes go by
	bool firmwareOnly = false;                 // without that light there is no picture after a system sleep, and nothing to test
	bool plain = false;                        // the output is never dark (a VM's window): a late frame is on show until "on" has painted
	// a driver that lights the screen only with the first new picture, or after so many ns without one. Dark till then: what is left in software's screen
	// after "off" isn't seen, and it's looked at again once that time is over
	uint64_t untilDrawn = 0;
	void (*slept)() = nullptr;                 // what a system sleep does to the chip; null: no system sleep on this path
	void (*firmware)() = nullptr;              // after slept: the PC's firmware lights the screen by itself, with the picture memory it had at the start, before macOS runs
#ifdef LOCK_OWN
	const volatile void *(*soft)();            // software's screen
	void (*off)();
	void (*on)();
	void (*sleep)();
	void (*wake)(bool lit);
#else
	// as AnathemaFB::setAttribute calls them
	const volatile void *(*soft)() = [] { return (const volatile void *)fb.fFrameBuffer; };
	void (*off)() = [] { fb.displayPower(false); };
	void (*on)() = [] { fb.displayPower(true); };
	void (*sleep)() = [] { fb.hardwareSleep(); };
	void (*wake)(bool lit) = [](bool lit) { fb.hardwareWake(lit); };
#endif
	// known gaps without a cure yet, where the old picture is seen: LOCK_LATE(sleep) for a late frame, LOCK_ANY(sleep) also without one, LOCK_SLOW(sleep)
	// for a late frame with slow memory only
	uint32_t gaps = 0;
};

enum LockSleep { kLockDisplay, kLockSystem, kLockSystemDark, kLockStraightDark };      // straight: the PC sleeps without a display sleep before
static const char *const kLockSleeps[] = {"display sleep", "system sleep", "system sleep and a wake in the dark", "straight to system sleep and a wake in the dark"};

// the slowest card memory seen, for 1 KB
static const uint64_t kLockSlow = 160000;                           // ns: a Radeon laptop, 8100 KB in 1.3 s
#define LOCK_LATE(s) (1u << (s))
#define LOCK_ANY(s) (1u << ((s) + 4) | LOCK_LATE(s))
#define LOCK_SLOW(s) (1u << ((s) + 8))
// what the firmware has lit stays lit in a wake in the dark, and what macOS draws in it is seen
static const uint32_t kLockGapLit = 1u << 12;

static void lockRound(const LockPath &p, LockSleep how, bool flipped, bool late, bool firmware, uint64_t *paint)
{
	char what[170];
	snprintf(what, sizeof what, "%s%s%s%s", kLockSleeps[how], flipped ? ", flipped screen" : "", late ? ", late frame" : "", firmware ? ", lit by the firmware" : "");
	lock.during = what;
	lock.watch = false;
	lock.seenOld = 0;
	if (!flipped && p.home) p.home();
	p.draw(kOld);
	if (flipped && !p.flip(kOld)) { LOCK_BAD("%s: the picture of before isn't taken", what); return; }
	if (p.frames) p.frames();
	if (!lock.lit() || lockRows(kOld) != lock.rows) { LOCK_BAD("%s: the desktop isn't shown before the sleep (%slit, %u of %u rows), nothing is tested", what, lock.lit() ? "" : "not ", lockRows(kOld), lock.rows); return; }
	if (how != kLockStraightDark) p.off();
	if (p.frames) p.frames();
	if (firmware && late && how != kLockStraightDark) {       // one more frame on the way into the sleep: the firmware would show it
		p.draw(kOld);
		if (flipped) p.flip(kOld);
		if (p.frames) p.frames();
	}
	if (how != kLockDisplay) { p.sleep(); p.slept(); }
	if (firmware) {
		p.firmware();
		if (!lock.lit()) { LOCK_BAD("%s: the firmware doesn't light the screen, nothing is tested", what); return; }
		lock.fwLit++;
	}
	// gone when the screen goes off already, in software's screen and in what the chip has: whatever lights it behind our back doesn't show it
	const uint32_t lateBit = LOCK_LATE(how), anyBit = 1u << (how + 4), slowBit = LOCK_SLOW(how);
	// the frame after "off" and memory too slow for all of it on the way into the sleep: as listed
	if (firmware && late && p.gaps & slowBit && lock.nsPerKB == kLockSlow && lockRowsAt((const uint32_t *)p.soft(), kOld)) {
		if (!(lock.gaps & slowBit)) printf("%s: KNOWN GAP: %s: a frame drawn after \"off\" is left in the memory\n", lock.name, what);
		lock.gaps |= slowBit;
	} else if (!(p.gaps & anyBit)) {
		if (const uint32_t n = p.untilDrawn ? 0 : lockRowsAt((const uint32_t *)p.soft(), kOld)) LOCK_BAD("%s: %u of %u old rows are in the memory after \"off\"", what, n, lock.rows);
		if (const uint32_t n = lockRows(kOld)) LOCK_BAD("%s: the chip has %u of %u old rows after \"off\"", what, n, lock.rows);
		if (lock.lit() && lockRows(0) != lock.rows) LOCK_BAD("%s: lit and not black after \"off\"", what);
	}
	lock.watch = true;
	lockLook(firmware ? "the firmware has lit the screen" : "off");
	if (how != kLockDisplay) {
		const uint64_t t0 = lock.paintNS;
		p.wake(how == kLockSystem);
		*paint = lock.paintNS - t0;
		lockLook("the system is awake");
		// macOS draws in a wake in the dark: whoever lit the screen, the driver has made it dark by now
		if (how != kLockSystem && !p.plain && lock.lit()) {
			if (firmware && p.gaps & kLockGapLit) { if (!(lock.gaps & kLockGapLit)) printf("%s: KNOWN GAP: %s: the screen stays lit\n", lock.name, what); lock.gaps |= kLockGapLit; }
			else LOCK_BAD("%s: the screen stays lit in a wake in the dark", what);
		}
	}
	if (late) {
		if (p.plain) lock.watch = false;
		// drawn when the screen is off already: into the screen, and through the pipe if it takes one
		p.draw(kOld);
		if (flipped) p.flip(kOld);
		if (p.frames) p.frames();
		lockLook("a late frame");
	}
	if (how != kLockSystem) {
		const uint64_t t0 = lock.paintNS;
		p.on();
		*paint = lock.paintNS - t0;
	}
	if (p.plain && late && p.frames) p.frames();
	lock.watch = true;
	lockLook("on");
	if (p.frames) p.frames();
	lockLook("on, nothing new drawn yet");
	if (p.untilDrawn) {
		if (lock.lit()) LOCK_BAD("%s: lit before anything new was drawn", what);
		for (const uint64_t end = lockNow() + p.untilDrawn; lockNow() < end;) { lockPass(10000000); p.frames(); }
		lockLook("on, and nothing new for long");
		if (!lock.lit()) LOCK_BAD("%s: still dark long after \"on\"", what);
	}
	lock.watch = false;
	const uint32_t is = firmware && p.gaps & kLockGapLit ? kLockGapLit : !late ? anyBit : p.gaps & lateBit || lock.nsPerKB != kLockSlow ? lateBit : slowBit;
	if (lock.seenOld && p.gaps & is) {
		if (!(lock.gaps & is)) printf("%s: KNOWN GAP: %s\n", lock.name, lock.first);
		lock.gaps |= is;
	} else if (lock.seenOld) LOCK_BAD("%s", lock.first);
	p.draw(kNew);
	if (flipped && !p.flip(kNew)) LOCK_BAD("%s: no new frame is taken after the wake", what);
	if (p.frames) p.frames();
	if (!lock.lit()) LOCK_BAD("%s: the screen stays dark after the wake", what);
	else if (lockRows(kNew) != lock.rows) LOCK_BAD("%s: %u of %u rows of the new picture are shown", what, lockRows(kNew), lock.rows);
	// "on" may come twice (displaysleep.h); nothing is old then. Asked of software's screen: a pipe may have to send its frame again
	if (flipped) return;
	p.on();
	if (p.frames) p.frames();
	const uint32_t left = lockRows(kNew);
	if (left == lock.rows && lock.lit()) return;
	LOCK_BAD("%s: \"on\" once more leaves %u of %u rows of the new picture", what, left, lock.rows);
}

// What a driver is known not to keep (STATE, no cure yet). Said aloud each time, and a listed gap that is gone is an error too
enum LockGap { kLockNoGap, kLockGapSlow, kLockGapAlways };          // "on" paints more than 100 ms: never; with slow memory; at the speed measured on the chip already

// measured: how long the card's memory takes for 1 KB on the real chip
static int lockRun(const LockPath &p, uint64_t measured, LockGap gap)
{
	uint64_t worst[2] = {};
	for (int i = 0; i < 2; i++) {
		lock.nsPerKB = i ? kLockSlow : measured;
		for (int f = p.onlyFlipped; f <= (p.flip ? 1 : 0); f++) for (int late = 0; late < 2; late++) for (int s = 0; s <= (p.slept ? 3 : 0); s++) {
			if (s == kLockSystem && late) continue;          // nobody draws while the PC sleeps
			for (int fw = p.firmwareOnly && s != kLockDisplay; fw <= (p.firmware && s != kLockDisplay ? 1 : 0); fw++) {
				uint64_t t = 0;
				lockRound(p, (LockSleep)s, f, late, fw, &t);
				if (t > worst[i]) worst[i] = t;
			}
		}
	}
	printf("%s: %llu looks, %llu of them at a lit screen; \"on\" paints %.1f ms as measured, %.1f ms with slow memory (pretend clock)\n", lock.name,
	       (unsigned long long)lock.looks, (unsigned long long)lock.litLooks, (double)worst[0] / 1e6, (double)worst[1] / 1e6);
	if (!lock.litLooks) LOCK_BAD("never looked at a lit screen");
	if (p.slept) printf("%s: lit by the firmware before the driver wakes: %llu rounds\n", lock.name, (unsigned long long)lock.fwLit);
	const LockGap is = worst[0] > kLockPaintMax ? kLockGapAlways : worst[1] > kLockPaintMax ? kLockGapSlow : kLockNoGap;
	if (is > gap) LOCK_BAD("\"on\" paints more than 100 ms%s", is == kLockGapSlow ? " when the memory is slow" : "");
	else if (is < gap) LOCK_BAD("a known gap (time to paint) is closed: take it off the list");
	else if (is) printf("%s: KNOWN GAP: \"on\" paints more than 100 ms%s\n", lock.name, is == kLockGapSlow ? " when the memory is slow" : "");
	const uint32_t want = p.gaps & (p.slept ? 0x1fff : 0x111);
	if (lock.gaps != want) LOCK_BAD("a known gap (the old picture, %x) is closed: take it off the list", want & ~lock.gaps);
	printf("%s: %s\n", lock.name, lockBad ? "FAILED" : "ok");
	return lockBad != 0;
}
