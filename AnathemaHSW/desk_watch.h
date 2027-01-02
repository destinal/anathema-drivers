// desk_watch.h: what happens to the desktop on the chip, seen from outside: WindowServer has the framebuffer or not, and pictures came
// through the display pipe or not. The verdicts go into the record (NVClean/src/kext/accelstate.h, whose times these are).
// Header-only, for tests/desk_test.cpp. SPDX-License-Identifier: MIT
#pragma once
#include "hgt.h"                        // HGT_GEN
#include "../shared/intel_desk.h"
#include "../NVClean/src/kext/accelstate.h"

enum HswDeskSays { kDeskNothing, kDeskThere, kDeskGone, kDeskGoneAfterSome, kDeskGood, kDeskPlain, kDeskStuck, kDeskTooSlow, kDeskLoops, kDeskNotShown };
struct HswDesk {
	uint64_t seen, base, first, firstOpen;
	uint64_t from;                  // the wait for the first picture counts from here: the open, or when a monitor came
	bool here, good, plain, dark;
	int pid;
	uint64_t openAt, goneAt;        // the last WindowServer's own time, with a monitor or without
	int openPid;
	uint32_t shortLives;
	int leftPid;                    // the WindowServer that took its picture off the display pipe itself (kIntelDeskLeft), set before each look
	bool piped;                     // the last one opened a display pipe and had a monitor,
	uint64_t frames;                // and the pictures that had come through by its open
	uint64_t handedBefore;          // pictures given to the screens when this wait began
	uint64_t handedAt;              // when the first of this wait was
};
// The first picture needs the Metal layer's shaders translated and compiled once, which takes this chip's compiler up to 88 s. A PC that is
// slow to the first WindowServer gets longer (accelPictureLimitNs)
static const uint64_t kDeskFirstPictureNs = 180000000000ull;
// But most of that is the compiler, and the chip has nothing to do then. Finished jobs say nothing about the picture: seen on the HD 4600 with an
// empty cache are one job, 25 s of silence and the picture, and also 9 small jobs in 4 s and then the silence. (12 s from the third job on were
// a verdict once, and took the chip away from a PC on which nothing was wrong.) So the long wait ends early only for what is a fault: a job that
// stands still, at the card's own limit; and a picture that WindowServer gave to the screen and that isn't shown after kDeskShowNs. A chip that
// was given no job at all gets kDeskAskNs. Both longer on a PC that was slow to the first WindowServer
static const uint64_t kDeskShowNs = 12000000000ull, kDeskAskNs = 30000000000ull;
static inline uint64_t hswDeskAtLeast(uint64_t least, uint64_t firstOpen)
{
	const uint64_t part = firstOpen / 4;
	return part < least ? least : part < kAccelFirstPictureNs ? part : kAccelFirstPictureNs;
}
static inline HswDeskSays hswDeskNoPicture(HswDesk *d, uint64_t t, const AccelJobs &jobs, uint64_t handed, uint32_t jobLimitMs)
{
	if (jobs.known) {
		if (jobs.out && jobs.ageMs > jobLimitMs) return kDeskStuck;
		if (!jobs.submitted && t - d->from >= hswDeskAtLeast(kDeskAskNs, d->firstOpen)) return kDeskTooSlow;
	}
	if (!d->handedAt && handed > d->handedBefore) d->handedAt = t;
	if (d->handedAt && t - d->handedAt >= hswDeskAtLeast(kDeskShowNs, d->firstOpen)) return kDeskNotShown;
	return t - d->from < accelPictureLimitNs(d->firstOpen, kDeskFirstPictureNs) ? kDeskNothing : kDeskTooSlow;
}

// One chip, up to three screens, and one WindowServer that has them all: what hswDeskLook() is told. A screen without a monitor says
// nothing while another has one
static inline void hswDeskAdd(IntelDesk *all, const IntelDesk &one)
{
	all->frames += one.frames;
	if (!one.serverAt) return;
	const bool first = !all->serverAt;
	if (first || (all->dark && !one.dark)) all->pipe = one.pipe, all->dark = one.dark;
	else if (!one.dark) all->pipe |= one.pipe;
	if (first || one.serverAt < all->serverAt) all->serverAt = one.serverAt, all->pid = one.pid;
}

// It closes them one after the other, and the first opened may go first: still the same WindowServer, not another try
static inline void hswDeskSame(IntelDesk *all, const HswDesk &d, uint32_t screens)
{
	if (screens > 1 && d.here && all->serverAt && all->pid == d.pid) all->serverAt = d.seen;
}

// A command buffer's mark goes to every screen: which of them will show the surface isn't known. tell(i, start) hands it to one.
// ok: a screen has it. A full table anywhere: none keeps it, as with one screen
template <class F> static inline int hswDeskMarkAll(uint32_t n, bool start, int ok, int full, int none, F tell)
{
	int r = none;
	for (uint32_t i = 0; i < n; i++) {
		const int one = tell(i, start);
		if (one == full && start) {
			while (i--) (void)tell(i, false);
			return full;
		}
		if (one == ok || r == none) r = one;
	}
	return r;
}

// What the end of WindowServer `pid` counts as when AnathemaFB can't tell (it is from another build): as before the two had a word for it. On Broadwell
// every one that lived briefly counts, on Haswell none that had shown a picture: counted, two log outs took the desktop off an HD 4600
static inline int hswDeskLeft(IntelEnd end, int pid) { return end == kIntelEndItself || (end == kIntelEndUnknown && HGT_GEN != 8) ? pid : 0; }

// WindowServer that ends again and again within seconds never comes to the limit for its first picture, as each one's wait begins anew: the
// person would see a black screen for good. The rule is NVClean's (accelServerGone). It is asked when another one opens: the same one may
// close and open, and the last one of a shutdown has no next. One that draws in software doesn't end because of the chip, and a log out
// (accelLoggedOut) isn't the chip's fault either
static inline bool hswDeskAgain(HswDesk *d, const IntelDesk &now, uint64_t t)
{
	if (!now.serverAt) {
		if (d->openAt && !d->goneAt) d->goneAt = t;
		return false;
	}
	if (d->openAt && now.pid == d->openPid) { d->goneAt = 0; d->piped |= now.pipe && !now.dark; return false; }
	const uint64_t end = d->goneAt ? d->goneAt : now.serverAt;
	const bool loops = d->openAt && !d->plain && accelServerGone(d->shortLives, end - d->openAt, accelLoggedOut(d->leftPid == d->openPid, d->piped, now.frames != d->frames));
	d->openAt = now.serverAt, d->openPid = now.pid, d->goneAt = 0, d->piped = now.pipe && !now.dark, d->frames = now.frames;
	return loops;
}

// Broadwell has one rule more: a black screen that lasts no longer than the chip has a reason for. Haswell keeps the times its desktop was tested with
static inline HswDeskSays hswDeskLook(HswDesk *d, const IntelDesk &now, uint64_t t, const AccelJobs &jobs, uint64_t handed, uint32_t jobLimitMs)
{
	// Without a monitor WindowServer draws nothing: as good as not there. Else a PC whose monitor is switched on after some minutes, or
	// that is switched off at its button because the screen is black, would lose the chip for that
	if (hswDeskAgain(d, now, t)) return kDeskLoops;
	const bool dark = now.serverAt && now.dark;
	if (!now.serverAt || dark) {
		const bool was = (d->here || (dark && !d->dark)) && !d->good && !d->plain;
		d->here = false, d->dark = dark;
		return !was ? kDeskNothing : d->first && t - d->first >= kAccelSomeNs ? kDeskGoneAfterSome : kDeskGone;
	}
	if (!d->firstOpen) d->firstOpen = now.serverAt;
	if (!d->here || now.serverAt != d->seen) {
		d->from = d->dark ? t : now.serverAt;
		d->here = true, d->plain = d->dark = false;
		d->seen = now.serverAt, d->pid = now.pid, d->base = now.frames, d->first = 0;
		d->handedBefore = handed, d->handedAt = 0;
		return d->good ? kDeskNothing : kDeskThere;
	}
	if (now.frames != d->base) {
		if (!d->first) d->first = t;
		if (d->good || t - d->first < kAccelGoodNs) return kDeskNothing;
		d->good = true;
		return kDeskGood;
	}
	if (d->good || d->plain) return kDeskNothing;
	if (now.pipe && HGT_GEN == 8) return hswDeskNoPicture(d, t, jobs, handed, jobLimitMs);
	if (now.pipe) {
		const AccelWait w = accelNoPicture(t - d->from, kDeskFirstPictureNs, accelPictureLimitNs(d->firstOpen, kDeskFirstPictureNs), jobs, jobLimitMs);
		return w == kAccelStuck ? kDeskStuck : w == kAccelTooSlow ? kDeskTooSlow : kDeskNothing;
	}
	if (t - d->from < kAccelNoPipeNs) return kDeskNothing;
	d->plain = true;                                // the shared cache or com.apple.CoreDisplay.plist make it draw in software: nothing against the chip
	return kDeskPlain;
}

