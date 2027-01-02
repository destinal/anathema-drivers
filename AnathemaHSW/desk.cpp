// desk.cpp: may this start draw the desktop on the chip, and how did it go? The record is NVClean's (accelkeep.cpp, accelstate.h), in
// /private/var/db/anathema-hsw.accel: a start that hung or lost its power is followed by a plain one, two of them turn it off. What
// macOS outlived turns it off for some starts only (ACCEL_RETRY).
// The chip's engine is not touched before the record says "trying" on the disk, nor at all in a plain start.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/proc.h>
#include <sys/signal.h>
#include <sys/systm.h>
#include <sys/vnode.h>
#include "../NVClean/src/mk.h"
#include "../NVClean/src/kext/kext.h"
#include "../shared/intel_desk.h"
#include "desk.h"
#include "desk_watch.h"
#include "hgt.h"
#include "hsw_user.h"
#include "names.h"

static IOPCIDevice *pci;
static const volatile bool *stopAsked;          // the kext is going
static volatile bool kept, watching, watchEnd;

// ANA_DESK_FLAG=OFFSET: for the owner's one start on an installed 0.1.2 only, never in a release. That system's collection can't show
// what CoreDisplay hands to a display pipe, so its shared cache gets a CoreDisplay that asks this byte of the commpage whether to do so:
// it is 0 in every start but one of this build's, whatever happened to the start before.
#ifdef ANA_DESK_FLAG
extern "C" char *commPagePtr64;
static void pipeFlag(bool on) { if (commPagePtr64) commPagePtr64[ANA_DESK_FLAG] = on; }
#else
static void pipeFlag(bool) {}
#endif

static void nameAccelerator();
static int ask(IntelDesk *now, uint64_t *handed);
static void restWatch(void *);
static char restWhy[128];
static bool late() { return pci->getProperty(kIntelDeskLate) != nullptr; }

// Once the Data volume can be written. WindowServer waits for us meanwhile, and only so long (AnathemaFB); before it asks, nobody does
vfs_context_t persist_context(void)
{
	vfs_context_t c = vfs_context_create(nullptr);
	for (uint32_t ms = 0; c; ms += 250) {
		vnode_t v = nullptr;
		const int e = vnode_open("/private/var/db/" ACCEL_NAME ".accel", O_CREAT | FREAD | FWRITE, 0644, 0, &v, c);
		if (!e) { vnode_close(v, FREAD | FWRITE, c); mk_log("desktop: the disk can be written after %u ms", ms); return c; }
		const bool hopeless = e == ENOSPC || e == EDQUOT || e == EISDIR || e == EINVAL || e == ELOOP || e == EIO;
		if (hopeless || late() || *stopAsked) { mk_log("desktop: no record can be kept (%d after %u ms)", e, ms); break; }
		IOSleep(250);
	}
	if (c) vfs_context_rele(c);
	return nullptr;
}

bool hswDeskMay(IOPCIDevice *device, const volatile bool *stop)
{
	char why[128] = {}, id[32];
	int card = kCardStart;
	pci = device; stopAsked = stop;
	const bool force = mk_boot_arg(HSW_ARG "desk", 0) == HSW_DESK_FORCE;           // tries it whatever the record says, which is then forgotten
	snprintf(id, sizeof id, "8086:%04x/%04x:%04x", pci->configRead16(kIOPCIConfigDeviceID), pci->configRead16(kIOPCIConfigSubSystemVendorID), pci->configRead16(kIOPCIConfigSubSystemID));
	const int use = persist_accel_start(true, force, id, &card, why, sizeof why);
	kept = use == kAccelUse;
	if (late() || *stopAsked) {
		if (kept) persist_accel_server(false, false);           // not tried after all
		mk_log("desktop: decided too late, WindowServer is there already: software in this start");
		return kept = false;
	}
	if (use == kAccelUse || force) nameAccelerator(), pipeFlag(true);
	if (use == kAccelUse || force) { mk_log("desktop: tried on the chip%s", force ? " (" HSW_ARG "desk=1, no record)" : ""); return true; }
	if (use == kAccelNoRecord) mk_log("desktop: no record of it can be kept on the disk: software in this start");
	else if (use == kAccelPauses) {
		char next[160];
		persist_accel_next(next, sizeof next);
		mk_log("desktop: software in this start (%s): %s", why, next);
		strlcpy(restWhy, why, sizeof restWhy);
		watching = true;
		if (mk_thread_start(restWatch, nullptr)) watching = false;              // this start isn't counted then
	}
	else if (use == kAccelRests) mk_log("desktop: %s: software in this start, the next one tries once more", why);
	else if (kAccelRetry) mk_log("desktop: starts that did not end well (%s): off until the driver is updated or /private/var/db/" ACCEL_NAME ".accel is deleted", why);
	else mk_log("desktop: it failed twice (%s): off until the driver is updated or /private/var/db/" ACCEL_NAME ".accel is deleted", why);
	return false;
}

// slow: no picture in time, and nothing against the chip. offered: WindowServer could have it by then
static void failed(const char *why, bool slow = false, bool offered = true)
{
	nvc_accel_mark_off(pci, slow ? nullptr : why);
	pipeFlag(false);
	mk_log("desktop: %s: software from WindowServer's next start on", why);
	if (kept && slow) persist_accel_slow(why);
	else if (kept) persist_accel_result(false, why, offered);
	if (!kAccelRetry || !kept) return;
	char next[160];
	persist_accel_next(next, sizeof next);
	mk_log("desktop: %s", next);
}

// Counts this start towards the next try, if it is a good one
static void restWatch(void *)
{
	uint64_t seen = 0, from = 0;
	while (!watchEnd) {
		IOSleep(1000);
		IntelDesk now = {};
		uint64_t handed = 0;
		if (ask(&now, &handed) <= 0 || !accelRestedFor(&seen, &from, now.serverAt, mk_now_ns())) continue;
		char next[160];
		const bool counted = persist_accel_rested(restWhy);
		persist_accel_next(next, sizeof next);
		mk_log("desktop: a good start in software%s: %s", counted ? "" : ", NOT written down", next);
		break;
	}
	watching = false;
}

void hswDeskFailed(const char *why)             // before it was offered
{
	failed(why, false, false);
	kept = false;
	pci->setProperty(kIntelDeskWait, false);
}

uint32_t hswDeskScreens(IOService *fb[kHswScreens])
{
	uint32_t n = 0;
	if (!pci) return 0;
	OSIterator *it = pci->getChildIterator(gIOServicePlane);
	while (OSObject *o = it && n < kHswScreens ? it->getNextObject() : nullptr)
		if (o->metaCast("AnathemaFB")) { fb[n] = OSDynamicCast(IOService, o); fb[n++]->retain(); }
	OSSafeReleaseNULL(it);
	return n;
}

// The accelerator's name on the framebuffer before it is there, as NVClean does (fb.cpp nameAccelerator): WindowServer that finds the
// framebuffer without it takes the display for one without an accelerator, and draws in software for good
static void nameAccelerator()
{
	char path[512];
	int len = sizeof path - 12;
	IOService *fb[kHswScreens];
	const uint32_t n = hswDeskScreens(fb);
	const bool named = n && pci->getPath(path, &len, gIOServicePlane);
	if (named) strlcat(path, "/AnathemaGA", sizeof path);
	for (uint32_t i = 0; i < n; i++) {
		if (named) {
			fb[i]->setProperty("IOAccelTypes", path);
			if (n == 1 || !fb[i]->getProperty("IOAccelIndex")) fb[i]->setProperty("IOAccelIndex", 0ull, 32);       // several: AnathemaFB has numbered them
			fb[i]->setProperty("IOAccelRevision", 2ull, 32);
		}
		fb[i]->release();
	}
	if (n > 1) mk_log("desktop: %u screens on the chip", n);
}

// how many screens answered; 0: there is none yet, -1: they don't know the question
static int ask(IntelDesk *now, uint64_t *handed)
{
	IOService *fb[kHswScreens];
	const uint32_t n = hswDeskScreens(fb);
	int r = n ? -1 : 0;
	for (uint32_t i = 0; i < n; i++) {
		IntelDesk one = {};
		uint64_t given = 0;
		if (fb[i]->callPlatformFunction(kIntelDeskAsk, false, &one, &given, nullptr, nullptr) == kIOReturnSuccess) hswDeskAdd(now, one), *handed += given, r = r < 0 ? 1 : r + 1;
		fb[i]->release();
	}
#ifdef DESK_PLANT_NOPICTURE             // never-ship: for the rehearsal of the way back
	now->frames = 0;
#endif
	return r;
}

// What the chip had done at which time until WindowServer's first picture, on the driver's device where anybody can read it: "5 s 3/3" is
// 3 jobs handed in and 3 finished after 5 s. From this and nothing else can one tell a chip that stands still from a compiler at work
static void tellSteps(const HswDesk &d, const IntelDesk &now, uint64_t t, const AccelJobs &jobs)
{
	static uint64_t open, told;
	static char text[600];
	static bool done;
	if (!now.serverAt) return;
	if (now.serverAt != open) { open = now.serverAt; told = 0; done = false; text[0] = 0; }
	const uint64_t s = (t - open) / 1000000000;
	const size_t n = strlen(text);
	if (done || (s < told + 1 && !d.first) || n > sizeof text - 60) return;
	told = s < 10 ? s : s + 2;
	snprintf(text + n, sizeof text - n, d.first ? "%s%llu s %u/%u PICTURE" : "%s%llu s %u/%u", n ? ", " : "", s, jobs.submitted, jobs.finished);
	if (d.first) done = true;
	pci->setProperty("AnathemaDeskSteps", text);
	if (done) mk_log("desktop: %s", text);
}

// did WindowServer `pid` give up the display pipe itself before it was gone, on any of its screens?
static IntelEnd endOf(int pid)
{
	IOService *fb[kHswScreens] = {};
	IntelEnd end = kIntelEndUnknown;
	for (uint32_t i = 0, n = hswDeskScreens(fb); i < n; i++) {
		OSObject *p = fb[i]->copyProperty(kIntelDeskLeft);
		OSNumber *v = OSDynamicCast(OSNumber, p);
		end = intelDeskEnd(end, v, v ? v->unsigned32BitValue() : 0, pid);
		OSSafeReleaseNULL(p);
		fb[i]->release();
	}
	return end;
}

static void watch(void *)
{
	HswDesk d = {};
	// AnathemaAccel starts on the chip now; WindowServer is let through when it is there
	uint32_t ms = 0;
	bool opened = false;
	while (!pci->getProperty("AnathemaMetal") && ms < 15000 && !watchEnd) { IOSleep(50); ms += 50; }
	if (pci->getProperty("AnathemaMetal")) pci->waitQuiet(5000000000ull);
	else nvc_accel_mark_off(pci, nullptr);          // no accelerator of ours (no Metal wanted, another framebuffer): nothing against the chip
	mk_log("desktop: accelerator %s after %u ms", pci->getProperty("AnathemaMetal") == kOSBooleanTrue ? "there" : "NOT there", ms);
	pci->setProperty(kIntelDeskWait, false);
	while (!watchEnd) {
		IOSleep(d.good ? 1000 : 200);
		if (pci->getProperty("AnathemaMetalOff")) {     // the engine, AnathemaGA or the Metal layer gave it up; without a reason it was never tried
			char why[128] = {};
			OSObject *p = pci->copyProperty("AnathemaMetalOffWhy");
			if (OSString *t = OSDynamicCast(OSString, p)) strlcpy(why, t->getCStringNoCopy(), sizeof why);
			OSSafeReleaseNULL(p);
			if (why[0]) failed(why);
			else if (kept) persist_accel_server(false, false);
			break;
		}
		IntelDesk now = {};
		uint64_t handed = 0;
		const int asked = ask(&now, &handed);
		if (!asked) continue;
		if (asked < 0) break;
		hswDeskSame(&now, d, asked);
		const uint64_t t = mk_now_ns(), first = d.first;
		const AccelJobs jobs = accelJobsUnpack(nvc_server_jobs());
		const int was = d.openPid;
		if (now.serverAt && !opened) {
			opened = true;
			if (endOf(0) == kIntelEndUnknown) mk_log("desktop: AnathemaFB is from another build, it doesn't tell a log out from a crash (no " kIntelDeskLeft ")");
		}
		if (was && now.serverAt && now.pid != was) {
			const IntelEnd end = endOf(was);
			d.leftPid = hswDeskLeft(end, was);
			mk_log("desktop: WindowServer %d is gone%s", was, end == kIntelEndItself ? ", it had given up the display pipe itself" :
			       end == kIntelEndGone ? " without giving up the display pipe" : ", nobody can tell how");
		}
		const HswDeskSays s = hswDeskLook(&d, now, t, jobs, handed, HGT_JOB_ALONE_MS);     // no job may take longer, not even one that nobody waits for
		if (HGT_GEN == 8) tellSteps(d, now, t, jobs);
		if (!first && d.first) mk_log("desktop: first picture %llu ms after WindowServer's open", (d.first - d.seen) / 1000000);
		if (s == kDeskPlain) mk_log("desktop: WindowServer draws in software (the shared cache or com.apple.CoreDisplay.plist)");
		if (s == kDeskGood) mk_log("desktop: good");
		if (s == kDeskStuck || s == kDeskTooSlow || s == kDeskLoops || s == kDeskNotShown) {
			if (s != kDeskLoops) accel_no_picture_log(s == kDeskTooSlow ? kAccelTooSlow : kAccelStuck, t - d.from, accelPictureLimitNs(d.firstOpen, kDeskFirstPictureNs), d.firstOpen, jobs);
			if (s == kDeskLoops) failed("WindowServer ended twice within seconds");
			else if (s == kDeskStuck) failed("no picture came from the chip");
			else if (s == kDeskNotShown) failed("WindowServer's pictures did not get to the screen");
			else failed("no picture came in time, the PC is slow", true);
			proc_t p = proc_find(now.pid);
			if (!p) break;
			char name[MAXCOMLEN + 1] = {};
			proc_name(now.pid, name, sizeof name);
			proc_rele(p);
			if (!strcmp(name, "WindowServer")) proc_signal(now.pid, SIGKILL);       // macOS starts another, which finds a plain display
			break;
		}
		if (!kept) continue;
		if (s == kDeskThere) persist_accel_server(true, false);
		if (s == kDeskGone || s == kDeskPlain) persist_accel_server(false, false);
		if (s == kDeskGoneAfterSome) persist_accel_server(false, true);
		if (s == kDeskGood) persist_accel_result(true, "");
	}
	watching = false;
}

void hswDeskOffered()
{
	watching = true;
	if (mk_thread_start(watch, nullptr)) { watching = false; hswDeskFailed("no thread to watch over it"); }
}

void hswDeskEnd()
{
	watchEnd = true;
	while (watching) IOSleep(10);
	watchEnd = false;
}
