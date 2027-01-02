// AnathemaHSW: the 3D engine of Intel's Haswell graphics in macOS. This file is the IOKit side of hgt (hgt.h): registers,
// memory, time and one worker thread. The display part of the same PCI device is AnathemaFB's; who owns which registers
// and GGTT entries is agreed in README.md. Off without the boot argument.
//   anhsw=1        start the engine, check that it writes memory, keep it running
//   anhswtest=N    then N seconds of two clients in turn, each checking its own memory (result in the log)
//   anhswclient=1  then the AnathemaGPU user client, for our own tests as root only (gpu.cpp)
// The device's one interrupt is AnathemaFB's when that sets modes (anfb=33): it calls us from its filter. Without it the worker looks
// every millisecond while there is work. A system sleep stops the engine; jobs that wait run afterwards.
// SPDX-License-Identifier: MIT
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <pexpert/pexpert.h>
#include <sys/proc.h>
#include <sys/kauth.h>
#include <sys/vnode.h>
#include <sys/vnode_if.h>
#include <sys/fcntl.h>
#include <sys/uio.h>
#include <sys/random.h>
#include <sys/signal.h>
#include <sys/sysctl.h>
#include "hgt.h"
#include "hgt_regs.h"
#include "names.h"
#include "accel_hsw.h"
#include "gpu.h"
#include "desk.h"
#include "hsw_user.h"
#include "../shared/intel_desk.h"
#include "../shared/anx_off.h"
#include "../NVClean/src/kext/kext.h"
#define HGT_TESTS                       // the self test copies with the execution units
#include "tests/copyjob.h"
#include "hgt_turns.h"
#ifdef HGT_MARKS_TEST_NEVER_SHIP
#include "hgt_marks.h"
#endif

#define HLOG(f, ...) IOLog(HSW_NAME ": " f "\n", ##__VA_ARGS__)

class AnathemaHSW : public IOService {
	OSDeclareDefaultStructors(AnathemaHSW)
public:
	IOService *probe(IOService *provider, SInt32 *score) override;
	bool start(IOService *provider) override;
	bool startOn(IOService *provider);
	void stop(IOService *provider) override;
	void systemWillShutdown(IOOptionBits what) override;
	IOReturn setPowerState(unsigned long state, IOService *) override;
private:
	IOPCIDevice *pci;
	IOMemoryMap *bar;
	volatile uint8_t *mmio;
	Hgt *h;                         // 1 MB: never on a stack
	IOLock *lock;                   // around every call into hgt
	bool ending, running, managed;
	uint32_t rearm;                 // so many times more, once a second, AnathemaFB is asked to open the interrupt's mask: a sleep closes it, and it may wake after us
	IOService *gpu;
	IOService *display;             // AnathemaFB, once it calls us on interrupts
	thread_call_t wake;
	volatile SInt32 irqs;
	void hook(bool on);
	static void onInterrupt(void *self);
	HgtOps ops();
	bool startEngine();
	bool desktop;                   // it is to draw the desktop, not only our tests
	bool selfTest(uint32_t seconds);     // the engine does what it is told
	void halt();
	static void worker(void *self, wait_result_t);
};
OSDefineMetaClassAndStructors(AnathemaHSW, IOService)

// the one engine there is, for accel_hsw.cpp
static IOLock *gLock;
static bool *gWake;
static bool gSlept;                                 // the machine sleeps or is about to: programs' calls wait here until the engine is back
void hswLock() { IOLockLock(gLock); while (gSlept) IOLockSleep(gLock, &gSlept, THREAD_UNINT); }
void hswUnlock() { IOLockUnlock(gLock); }
void hswWork() { IOLockWakeup(gLock, gWake, false); }
void hswSleepMs(uint32_t ms) { IOSleep(ms); }
// A signal is taken when the call returns, not before. Once the exit has begun (exit(), a crash, a signal another thread took) xnu tells of none
int hswLeaving()
{
	proc_t p = proc_self();
	if (!p) return HSW_GOES;                                // xnu gives none any more once another thread has begun the exit, and releasing none is a panic (leave, 2026-12-23)
	const bool exits = proc_exiting(p);
	proc_rele(p);
	if (exits || proc_issignal(proc_selfpid(), sigmask(SIGKILL))) return HSW_GOES;
	return proc_issignal(proc_selfpid(), sigmask(SIGTERM) | sigmask(SIGINT) | sigmask(SIGHUP) | sigmask(SIGQUIT) | sigmask(SIGABRT)) ? HSW_CALLED : HSW_STAYS;
}
static SInt64 heldBytes, heldPages;                 // to see that nothing stays when the last client is gone
void *hswAlloc(size_t n) { void *p = IOMallocZero(n); if (p) OSAddAtomic64((SInt64)n, &heldBytes); return p; }
void hswFree(void *p, size_t n) { OSAddAtomic64(-(SInt64)n, &heldBytes); IOFree(p, n); }

// Public xnu, bsd/sys/codesign.h, sys/proc_private.h (com.apple.kpi.private): not in the SDK's headers
extern "C" { uint8_t *cs_get_cdhash(struct proc *); vnode_t proc_getexecutablevnode(proc_t); }
uint32_t hswUserOf(kauth_cred_t c) { return hswUserId(kauth_cred_getuid(c), kauth_cred_getruid(c), kauth_cred_getsvuid(c)); }        // also for gpulimit.cpp: AGPU_USER_ID in build.sh
HgtOwner hswSelf()
{
	HgtOwner o = {(uint32_t)proc_selfpid(), hswUserOf(kauth_cred_get()), {}};
	proc_t p = proc_self();
	if (!p) return o;                                       // it exits already, see hswLeaving()
	if (const uint8_t *hash = cs_get_cdhash(p)) memcpy(o.code, hash, sizeof o.code);
	else if (vnode_t v = proc_getexecutablevnode(p)) {      // not signed: its file, by number
		struct vnode_attr a;
		VATTR_INIT(&a); VATTR_WANTED(&a, va_fsid); VATTR_WANTED(&a, va_fileid);
		if (!vnode_getattr(v, &a, vfs_context_current())) { memcpy(o.code, &a.va_fileid, 8); memcpy(o.code + 8, &a.va_fsid, 4); }
		vnode_put(v);
	}
	proc_rele(p);
	return o;
}

static uint64_t nowNs(void *) { uint64_t t; absolutetime_to_nanoseconds(mach_absolute_time(), &t); return t; }
static void logLine(void *, const char *f, ...) __attribute__((format(printf, 2, 3)));
#if HGT_GEN == 8
// The first starts on a real chip, anbdw3dstage=1 to 7: each start goes one stage further than the last (hgt.cpp: look). What is about to
// happen is told before it is done, in the property "AnathemaBDW start", and there is a pause for someone to read it over the network:
// if the Mac then hangs, the last line read names the step. The kernel's own log forgets these lines within a minute
static uint32_t gStage;
static IOService *gTell;
static char gSaid[7000];
static uint32_t gSaidLen;
static void tell(const char *line)
{
	if (!gTell || gSaidLen + strlen(line) + 16 >= sizeof gSaid) return;
	gSaidLen += snprintf(gSaid + gSaidLen, sizeof gSaid - gSaidLen, "%llu %s | ", nowNs(nullptr) / 1000000, line);
	gTell->setProperty("AnathemaBDW start", gSaid);
}
// The same lines in a file, on the drive before the step is done: a Mac that hangs answers nobody over the network, and the next macOS, also
// one without this driver, still finds the step's name there. The last start's file goes when the next one begins. A start that can't write goes on
#define START_FILE "/private/var/db/anathema-bdw.start"
static const volatile bool *gEnding;                    // the Mac shuts down: its volumes may be gone, nothing is opened any more
static uint32_t gKept;
// Only open(2) looks at O_TRUNC, vnode_open() in a kext doesn't: the end of a longer record stayed behind the new one. On 12-31 the MacBook's file showed two refused
// batches of the start before, and after a hang the last line would not have been the step it hung in
static int emptied(vnode_t v, vfs_context_t c)
{
	struct vnode_attr a;
	VATTR_INIT(&a);
	VATTR_SET(&a, va_data_size, 0);
	return vnode_setattr(v, &a, c);
}
static void keep()
{
	static bool told;
	if (!gStage || (gEnding && *gEnding) || gKept >= gSaidLen) return;
	vfs_context_t c = vfs_context_create(nullptr);
	vnode_t v = nullptr;
	if (!c) return;
	int e = vnode_open(START_FILE, FREAD | FWRITE | O_CREAT | O_NOFOLLOW, 0644, 0, &v, c);
	if (!e) {
		const int old = gKept || !vnode_isreg(v) ? 0 : emptied(v, c);
		if (old) HLOG(START_FILE ": %d, lines of an older start may follow this one's", old);
		uio_t u = vnode_isreg(v) ? uio_create(1, gKept, UIO_SYSSPACE, UIO_WRITE) : nullptr;
		e = u ? 0 : EINVAL;
		if (u) {
			uio_addiov(u, CAST_USER_ADDR_T(gSaid + gKept), gSaidLen - gKept);
			e = VNOP_WRITE(v, u, IO_SYNC, c);
			if (!e && uio_resid(u)) e = ENOSPC;
			uio_free(u);
		}
		if (!e) gKept = gSaidLen, e = VNOP_IOCTL(v, F_FULLFSYNC, nullptr, 0, c);
		vnode_close(v, FREAD | FWRITE, c);
	}
	vfs_context_rele(c);
	if (e && !told) told = true, HLOG(START_FILE ": %d, the steps are only in the registry", e);
}
static bool step(void *, uint32_t stage, const char *what)
{
	char b[160];
	const bool may = stage <= gStage;
	snprintf(b, sizeof b, may ? "stage %u of %u begins: %s" : "stage %u is not for this start (%u): %s", stage, gStage, what);
	HLOG("%s", b);
	tell(b);
	keep();
	if (may && hswStagePauseMs(hswDesktopWanted())) IOSleep(hswStagePauseMs(hswDesktopWanted()));
	return may;
}
// Our table entries are physical addresses. Behind VT-d the chip would take them for others, and its status unit sits where GFXVTBAR says (Intel's datasheet, MCHBAR 5400h; only read)
static bool translated(IOPCIDevice *d, volatile uint8_t *mmio)
{
	if (d->getProperty("iommu-parent")) return true;
	const uint32_t lo = *(volatile uint32_t *)(mmio + 0x145400), hi = *(volatile uint32_t *)(mmio + 0x145404);
	if (lo == ~0u || !(lo & 1) || hi || lo >> 20 != 0xFED) return false;
	uint32_t st = 0;
	IOMemoryDescriptor *m = IOMemoryDescriptor::withAddressRange((lo & ~4095u) + 0x1C, 4, kIODirectionIn | kIOMemoryMapperNone, nullptr);
	IOMemoryMap *map = m ? m->map(kIOMapInhibitCache) : nullptr;
	if (map) st = *(volatile uint32_t *)map->getVirtualAddress();
	OSSafeReleaseNULL(map); OSSafeReleaseNULL(m);
	return st != ~0u && st >> 31;
}
#else
static void tell(const char *) {}
static void keep() {}
#endif
static void logLine(void *, const char *f, ...) { char b[256]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); HLOG("%s", b); tell(b); }

static bool dmaAlloc(void *, uint32_t pages, HgtMem *m)
{
	// 39 bits: what a page table entry of this chip can name
	IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionInOut, pages * 4096ull, 0x7ffffff000ull);
	if (!d) return false;
	uint64_t *bus = (uint64_t *)IOMalloc(pages * sizeof(uint64_t));
	bool ok = bus && d->prepare() == kIOReturnSuccess;
	if (!ok) { if (bus) IOFree(bus, pages * sizeof(uint64_t)); d->release(); return false; }
	for (uint32_t i = 0; i < pages; i++) { IOByteCount n; bus[i] = d->getPhysicalSegment(i * 4096ull, &n, kIOMemoryMapperNone); }
	bzero(d->getBytesNoCopy(), pages * 4096ull);
	OSAddAtomic64(pages, &heldPages);
	m->cpu = d->getBytesNoCopy(); m->bus = bus; m->pages = pages; m->handle = d;
	return true;
}
static void dmaFree(void *, HgtMem *m)
{
	IOBufferMemoryDescriptor *d = (IOBufferMemoryDescriptor *)m->handle;
	d->complete();
	d->release();
	OSAddAtomic64(-(SInt64)m->pages, &heldPages);
	IOFree(m->bus, m->pages * sizeof(uint64_t));
}

HgtOps AnathemaHSW::ops()
{
	HgtOps o;
	o.ctx = (void *)mmio;
	o.rd = [](void *c, uint32_t r) { return *(volatile uint32_t *)((volatile uint8_t *)c + r); };
	o.wr = [](void *c, uint32_t r, uint32_t v) { *(volatile uint32_t *)((volatile uint8_t *)c + r) = v; };
	o.now = nowNs;
	o.delay = [](void *, uint32_t us) { if (us < 1000) IODelay(us); else IOSleep(us / 1000); };        // the long ones: between two tries to get the engine back
	o.alloc = dmaAlloc;
	o.free = dmaFree;
	o.read = [](void *, uint64_t bus, void *to) {       // no mapping of the page is needed for this
		IOMemoryDescriptor *d = IOMemoryDescriptor::withAddressRange(bus, 4096, kIODirectionOut | kIOMemoryMapperNone, nullptr);
		if (!d) return false;
		bool ok = d->prepare() == kIOReturnSuccess;
		if (ok) { ok = d->readBytes(0, to, 4096) == 4096; d->complete(); }
		d->release();
		return ok;
	};
	o.random = [](void *) { uint64_t v; read_random(&v, sizeof v); return v; };
	o.log = logLine;
	o.name = [](void *, uint32_t pid, char *to, uint32_t n) { proc_name((int)pid, to, (int)n); };
#if HGT_GEN == 8
	if (gStage) o.step = step;
#endif
	return o;
}

#ifdef HGT_MARKS_TEST_NEVER_SHIP
extern bool hswMarksMay(void);
#endif
IOService *AnathemaHSW::probe(IOService *provider, SInt32 *score)
{
#ifdef HGT_MARKS_TEST_NEVER_SHIP
	if (!hswMarksMay()) return nullptr;
#endif
	IOPCIDevice *d = OSDynamicCast(IOPCIDevice, provider);
	const uint16_t device = d ? d->configRead16(kIOPCIConfigDeviceID) : 0;
	uint32_t on = intelDeskDefault(device);
	PE_parse_boot_argn(HSW_ARG, &on, sizeof on);
	if (!d || !on || !hgtProbe(device) || HSW_LEFT_OUT || !IOService::probe(provider, score)) return nullptr;
	hswByDefault = intelDeskDefault(device);
	if (hswDesktopWanted()) d->setProperty(kIntelDeskWait, true);       // until the worker knows more; this early: intel_desk.h
	return this;
}

// For measurements by hand, root only: what the engine does at rest, and whether it may sleep then. Both only while a driver runs
//   sysctl debug.anathema_gpu        sysctl -w debug.anathema_gpurest=0 (stays awake at its top clock) or 1
static Hgt *gLook;                                      // under gLock
static int lookSysctl SYSCTL_HANDLER_ARGS
{
	if (int e = proc_suser(current_proc())) return e;
	HgtLook l; char t[320]; uint32_t rests = 0; uint64_t jobs = 0, parks = 0, fails = 0;
	IOLockLock(gLock);
	const bool ok = gLook && !gSlept && hgtLook(gLook, &l);
	if (ok) rests = !gLook->noPark, jobs = gLook->st.jobs, parks = gLook->st.parks, fails = gLook->st.unparkFails;
	IOLockUnlock(gLock);
	if (!ok) return EBUSY;
	snprintf(t, sizeof t, "ns=%llu slept=%d mode=%x instdone=%x acthd=%x,%x head=%x tail=%x ipehr=%x rpstat=%x asked=%x rc=%x rc6=%u may=%u jobs=%llu parks=%llu fails=%llu", nowNs(nullptr), (int)l.slept, l.mode, l.instdone,
	         l.acthd, l.acthd2, l.head, l.tail, l.ipehr, l.rpstat, l.asked, l.rc, l.rc6, rests, jobs, parks, fails);
	return SYSCTL_OUT(req, t, strlen(t) + 1);
}
static int restSysctl SYSCTL_HANDLER_ARGS
{
	if (int e = proc_suser(current_proc())) return e;
	int may = 0;
	IOLockLock(gLock);
	const bool there = gLook != nullptr;
	if (there) may = !gLook->noPark;
	IOLockUnlock(gLock);
	if (!there) return EBUSY;
	int e = sysctl_handle_int(oidp, &may, 0, req);
	if (e || !req->newptr) return e;
	if (may != 0 && may != 1) return EINVAL;
	IOLockLock(gLock);
	if (!gLook || gSlept) e = EBUSY; else { hgtRest(gLook, may); HLOG("by hand: the engine %s", may ? "may sleep" : "stays awake"); IOLockWakeup(gLock, gWake, false); }
	IOLockUnlock(gLock);
	return e;
}
SYSCTL_PROC(_debug, OID_AUTO, anathema_gpu, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0, lookSysctl, "A", "the 3D engine right now");
SYSCTL_PROC(_debug, OID_AUTO, anathema_gpurest, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0, restSysctl, "I", "the 3D engine may sleep");
static void byHand(Hgt *h)                              // null: off. Never with the lock held: unregistering waits for a running call
{
	if (h) { IOLockLock(gLock); gLook = h; IOLockUnlock(gLock); sysctl_register_oid(&sysctl__debug_anathema_gpu); sysctl_register_oid(&sysctl__debug_anathema_gpurest); return; }
	if (!gLook) return;
	sysctl_unregister_oid(&sysctl__debug_anathema_gpurest); sysctl_unregister_oid(&sysctl__debug_anathema_gpu);
	IOLockLock(gLock); gLook = nullptr; IOLockUnlock(gLock);
}

bool AnathemaHSW::start(IOService *provider)
{
	if (startOn(provider)) return true;
	provider->setProperty(kIntelDeskWait, false);           // nobody will decide it any more
	return false;
}

bool AnathemaHSW::startOn(IOService *provider)
{
	if (!IOService::start(provider)) return false;
	pci = OSDynamicCast(IOPCIDevice, provider);
	IODeviceMemory *aperture = pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
	if (HGT_GEN != 8 || !(pci->configRead16(kIOPCIConfigCommand) & kIOPCICommandMemorySpace)) pci->setMemoryEnable(true);     // AnathemaFB has it on
	bar = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0, kIOMapInhibitCache);
	lock = gLock ? gLock : IOLockAlloc();             // never freed: a program may still hold a connection
	gLock = lock;
	gWake = &ending;
	h = (Hgt *)IOMallocZero(sizeof(Hgt));             // halt() reads it, also when something else is missing
	if (!aperture || !bar || bar->getLength() < (HGT_GEN == 8 ? 0x1000000u : 0x400000u) || !lock || !h) { HLOG("BARs or memory missing"); halt(); IOService::stop(provider); return false; }
	mmio = (volatile uint8_t *)bar->getVirtualAddress();
#if HGT_GEN == 8
	gTell = this; gEnding = &ending;
	PE_parse_boot_argn(HSW_ARG "stage", &gStage, sizeof gStage);
	if (gStage && gStage < 4) HLOG("stage %u: the chip may not reach memory for us yet", gStage); else
#endif
	pci->setBusMasterEnable(true);
	desktop = hswDesktopWanted();
	thread_t t;
	running = true;
	if (kernel_thread_start(worker, this, &t) != KERN_SUCCESS) { running = false; halt(); IOService::stop(provider); return false; }
	thread_deallocate(t);
	// Above the PCI device in the power tree: we stop before it loses its power and start when it is back
	static IOPMPowerState states[2] = {{kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, {kIOPMPowerStateVersion1, kIOPMDeviceUsable, IOPMPowerOn, IOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}};
	PMinit();
	provider->joinPMtree(this);
	registerPowerDriver(this, states, 2);
	managed = true;
	makeUsable();
	byHand(h);
	return true;
}

IOReturn AnathemaHSW::setPowerState(unsigned long state, IOService *)
{
	if (!lock) return kIOPMAckImplied;
	IOLockLock(lock);
	if (h && h->up && !ending && !state && !gSlept) {
		gSlept = true;
		const uint64_t t = nowNs(nullptr);
		hgtSleep(h);
		HLOG("the machine sleeps: engine off after %llu ms, %u jobs wait", (nowNs(nullptr) - t) / 1000000, h->put - h->done);
	} else if (h && state && gSlept) {
		const uint64_t t = nowNs(nullptr);
		const int e = hgtWake(h);
		HLOG("awake again: %s after %llu ms", e ? "the engine does NOT come back" : "engine on", (nowNs(nullptr) - t) / 1000000);
		rearm = 10;
		gSlept = false;
		IOLockWakeup(lock, &gSlept, false);
		IOLockWakeup(lock, &ending, false);
	}
	IOLockUnlock(lock);
	return kIOPMAckImplied;
}

// Called by AnathemaFB in its interrupt filter, with the master bit off and its register lock held: no lock here, nothing slow
void AnathemaHSW::onInterrupt(void *self)
{
	AnathemaHSW *me = (AnathemaHSW *)self;
	auto r = [me](uint32_t a) { return (volatile uint32_t *)(me->mmio + a); };
#if HGT_GEN == 8
	const uint32_t gt = *r(GT0_IIR);                        // the render engine's half; the other groups stay masked
	if (gt) *r(GT0_IIR) = gt;
#else
	uint32_t gt = *r(GTIIR), pm = *r(PMIIR);
	if (gt) *r(GTIIR) = gt;
	if (pm) *r(PMIIR) = pm;
#endif
	if (gt & GT_RENDER_USER) { me->irqs++; thread_call_enter(me->wake); }
}

// Without our lock: AnathemaFB takes its own
void AnathemaHSW::hook(bool on)
{
	if (on && !display) {
		OSDictionary *d = IOService::serviceMatching("AnathemaFB");
		OSIterator *all = d ? IOService::getMatchingServices(d) : nullptr;     // one for each display: ours is on the same PCI device
		OSSafeReleaseNULL(d);
		IOService *fb = nullptr;
		while (all && (fb = OSDynamicCast(IOService, all->getNextObject())) && fb->getProvider() != pci) {}
		if (fb) fb->retain();
		OSSafeReleaseNULL(all);
		if (!fb) return;
		if (!wake && !(wake = thread_call_allocate([](thread_call_param_t, thread_call_param_t) { hswWork(); }, nullptr))) { fb->release(); return; }
		if (fb->callPlatformFunction("AnathemaIntelGTInterrupt", false, (void *)&onInterrupt, this, nullptr, nullptr) != kIOReturnSuccess) { fb->release(); return; }
		display = fb;
		IOLockLock(lock);
		if (h && h->up) hgtIrq(h, true);
		IOLockUnlock(lock);
		HLOG("interrupts come through AnathemaFB");
	} else if (!on) {
		if (display) display->callPlatformFunction("AnathemaIntelGTInterrupt", false, nullptr, nullptr, nullptr, nullptr);
		OSSafeReleaseNULL(display);                     // from here on nobody calls us
		if (wake) { thread_call_cancel_wait(wake); thread_call_free(wake); wake = nullptr; }
	}
}

// Engine stopped and reset, our GGTT entries empty, forcewake released. Bus mastering stays: the display part needs it
void AnathemaHSW::halt()
{
	byHand(nullptr);
	if (gpu) { hswGpuGone(gpu); gpu = nullptr; }
	if (lock) {
		IOLockLock(lock);
		ending = true;
		gSlept = false;                                 // calls that waited for the end of a sleep go on, and see that it is over
		IOLockWakeup(lock, &gSlept, false);
		if (h) h->closing = true;
		while (h && h->checks) {
			uint64_t until;
			clock_interval_to_deadline(1, kMillisecondScale, &until);
			IOLockSleepDeadline(lock, &ending, *(AbsoluteTime *)&until, THREAD_UNINT);
		}
		while (running) { IOLockWakeup(lock, &ending, false); IOLockSleep(lock, &running, THREAD_UNINT); }
		if (gpu) { IOLockUnlock(lock); hswGpuGone(gpu); gpu = nullptr; IOLockLock(lock); }       // the worker published it after the look above
		if (h && h->up) hgtStop(h);
		hswAccelUse(nullptr, 0);                        // only now, in the same breath: from here on programs' pages are given back without asking the chip
		IOLockUnlock(lock);
		hook(false);
		hswDeskEnd();
	}
	lock = nullptr;
	if (h) IOFree(h, sizeof(Hgt));
	h = nullptr;
	OSSafeReleaseNULL(bar);
}
void AnathemaHSW::stop(IOService *provider) { if (managed) PMstop(); managed = false; halt(); IOService::stop(provider); }
void AnathemaHSW::systemWillShutdown(IOOptionBits what) { halt(); IOService::systemWillShutdown(what); }

// On the worker's thread, so that a desktop's start has its record on the disk before the engine is touched
bool AnathemaHSW::startEngine()
{
	if (desktop && !hswDeskMay(pci, &ending)) { pci->setProperty(kIntelDeskWait, false); return false; }
	IODeviceMemory *aperture = pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2);
	HgtOps o = ops();
	int e = HGT_ELOST;
	uint32_t cut = 0;
#if HGT_GEN == 8
	if (gStage) {                                           // the desktop, the network and whoever watches come first
		uint32_t wait = hswFirstWaitS(desktop);
		PE_parse_boot_argn(HSW_ARG "wait", &wait, sizeof wait);
		clock_sec_t now; clock_usec_t us;
		clock_get_calendar_microtime(&now, &us);
		logLine(nullptr, "a first start up to stage %u, in %u s (clock %lu)", gStage, wait, (unsigned long)now);
		keep();
		for (uint32_t i = 0; i < wait * 10 && !ending; i++) IOSleep(100);
	}
	if (translated(pci, mmio)) { logLine(nullptr, "VT-d translates this chip's memory accesses: nothing touched"); keep(); return false; }
	if (gStage && !ending) step(nullptr, 1, "registers are read, nothing is written");
#endif
	IOLockLock(lock);
	if (!ending) {
		e = hgtStart(h, &o, aperture->getLength());
		if (!e && PE_parse_boot_argn(HSW_ARG "cut", &cut, sizeof cut) && cut) { h->everyCut = true; HLOG("TEST: jobs stop at every dispatch and draw, with a whole change of program there"); }
		uint32_t may = 1;                       // 0: the engine is kept awake and at its highest clock, as before 2026-12-31
		if (!e && PE_parse_boot_argn(HSW_ARG "park", &may, sizeof may) && !may) { h->noPark = true; HLOG("the engine stays awake (" HSW_ARG "park=0)"); }
		if (!e) hswAccelUse(h, pci->configRead16(kIOPCIConfigDeviceID));
	}
	IOLockUnlock(lock);
	if (e == HGT_ESTAGE) logLine(nullptr, "done: this start ends here as asked, the engine is left alone");
	else if (e && !ending) logLine(nullptr, "the engine doesn't start (%d); left alone", e);
	keep();
	if (e && desktop) hswDeskFailed("the chip's engine did not start");
	return !e;
}

void AnathemaHSW::worker(void *arg, wait_result_t)
{
	AnathemaHSW *me = (AnathemaHSW *)arg;
	if (!me->startEngine()) {
		IOLockLock(me->lock);
		me->running = false;
		IOLockWakeup(me->lock, &me->running, false);
		IOLockUnlock(me->lock);
		return;
	}
	uint32_t seconds = 0;
	PE_parse_boot_argn(HSW_ARG "test", &seconds, sizeof seconds);
	uint32_t loseAt = 0;                    // a test's: the engine is lost after so many jobs of WindowServer
	PE_parse_boot_argn(HSW_ARG "lose", &loseAt, sizeof loseAt);
	const bool works = me->selfTest(seconds);
	me->gpu = hswGpuPublish(me, works);
	if (me->desktop && !(works && me->gpu)) hswDeskFailed("the chip did not pass its own test");
	else if (me->desktop) hswDeskOffered();
	bool toldLost = false;
	IOLockLock(me->lock);
	uint64_t said = 0, asked = 0, rested = 0, restFrom = 0, sleptFor = 0;
	uint32_t restWas = 0;
	uint32_t before = 0, tries = 0;
	bool told = false;
	const bool held = hswClientLevel() >= HSW_CLIENT_DESKTOP && !hswDesktopWanted();
	SInt32 seen = 0;
	while (!me->ending) {
		if (gSlept) {
			uint64_t until;
			clock_interval_to_deadline(100, kMillisecondScale, &until);
			IOLockSleepDeadline(me->lock, &me->ending, *(AbsoluteTime *)&until, THREAD_UNINT);
			continue;
		}
		keep();                         // in a first start a reset or a hang that a program caused is on the drive, too. Never while asleep: the drive is, too
		uint64_t jobs = me->h->st.jobs + me->h->st.hangs;
		const uint64_t *desk = me->h->st.desk;
		if (loseAt && desk[0] + desk[1] + desk[2] + desk[3] + desk[4] + desk[5] >= loseAt) loseAt = 0, hgtLose(me->h);
		hgtPump(me->h);
		if (jobs != me->h->st.jobs + me->h->st.hangs || (me->h->lost && !toldLost)) hswAccelDone();
		if (me->h->lost && !toldLost) {
			// AnathemaAccel offers no Metal from here on, so the next WindowServer draws in software on the firmware's screen
			toldLost = true;
			if (me->desktop) {
				IOLockUnlock(me->lock);
				nvc_accel_mark_off(me->pci, "the chip's engine stopped working");        // desk.cpp writes it down
				HLOG("the engine no longer works: the desktop is drawn in software from WindowServer's next start");
				IOLockLock(me->lock);
				if (me->ending) break;
			}
		}
		if (nowNs(nullptr) - said > 60000000000ull && me->h->st.jobs) {
			said = nowNs(nullptr);
			HLOG("%llu jobs in %llu parts, %llu interrupted by others, %llu switches, clearing %llu us each, wrong directory %llu, hangs %llu, resets %llu, resets before another program %llu, interrupts %d", me->h->st.jobs, me->h->st.parts, me->h->st.cuts, me->h->st.switches, me->h->st.clears ? me->h->st.clearNs / me->h->st.clears / 1000 : 0,
			     me->h->st.badDir, me->h->st.hangs, me->h->st.resets, me->h->st.between, (int)me->irqs);
			const uint64_t *d = me->h->st.desk;
			if (d[4] + d[5]) HLOG("WindowServer's jobs since the start by the time after its last one's end: %llu below 0.1 ms, %llu below 0.3, %llu below 1, %llu below 4, %llu later; %llu while it had others", d[0], d[1], d[2], d[3], d[4], d[5]);
		}
		if (!me->display && tries < 300 && nowNs(nullptr) - asked > 1000000000) {       // it may come up long after us
			asked = nowNs(nullptr), tries++;
			IOLockUnlock(me->lock);
			me->hook(true);
			IOLockLock(me->lock);
			if (me->ending) break;
		}
		if (me->display && me->rearm && nowNs(nullptr) - asked > 1000000000) {
			asked = nowNs(nullptr), me->rearm--;
			IOLockUnlock(me->lock);
			me->display->callPlatformFunction("AnathemaIntelGTInterrupt", false, (void *)&onInterrupt, me, nullptr, nullptr);
			IOLockLock(me->lock);
			if (me->ending) break;
		}
		// how much the engine sleeps, for anybody to read: a PC that gets hot at rest shows it here
		if (nowNs(nullptr) - rested > 10000000000ull) {
			rested = nowNs(nullptr);
			const uint32_t is = *(volatile uint32_t *)(me->mmio + RC6_TIME);       // beside the sleeping part: wakes nothing
			if (restFrom) sleptFor += (uint32_t)(is - restWas); else restFrom = rested;
			restWas = is;
			char t[200];
			const HgtStats &s = me->h->st;
			snprintf(t, sizeof t, "asleep %llu ms of %llu, parked %llu times, waking %llu us in all, %llu at most, failed %llu, %s clock, allowed %d", sleptFor * 128 / 100000, (rested - restFrom) / 1000000,
			         s.parks, s.unparkNs / 1000, s.unparkNsMax / 1000, s.unparkFails, me->h->slow ? "lowest" : "highest", (int)!me->h->noPark);
			me->setProperty("AnathemaGPURest", t);
			// how often the engine didn't stop as the books have it, without anybody noticing
			char o[400];
			snprintf(o, sizeof o, "of %llu changes: %llu without the idle bit, %llu with more than one stop, %llu that needed a reset, %llu without an end, %llu clients ended for it; %llu went on behind a reset, %llu with their last registers; registers didn't go in %llu times; copied %llu times", s.switches, s.noIdle, s.headAgain, s.headStuck, s.noEnd, s.endedFor, s.outKept, s.putBack, s.loadAgain, s.secondImages);
			me->setProperty("AnathemaGPUStops", o);
		}
		if (gSlept) continue;
		uint32_t clients = 0;
		for (uint32_t i = 1; i < HGT_SPACES; i++) clients += me->h->space[i].open;
		if (before && !clients && me->gpu) HLOG("no client left: %lld pages and %lld bytes held, %u entries or pages left over; %llu jobs, hangs %llu, resets %llu, stopped sooner %llu, in a wrong directory %llu (bit 0 read as set %llu), threads still to start %llu (asked again %llu), refused %llu", heldPages, heldBytes, hgtLeftovers(me->h),
		                                        me->h->st.jobs, me->h->st.hangs, me->h->st.resets, me->h->st.reined, me->h->st.wrongRuns, me->h->st.oddDir, me->h->st.spawns, me->h->st.spawnWaits, me->h->st.refused);
		// in a start for the first tests with programs (anhswdesk=2) anybody can read after each one what the chip did, without root and without the log
		if (held && !clients && me->gpu && (!told || before)) {
			char t[160];
			told = true;
			snprintf(t, sizeof t, "jobs %llu hangs %llu resets %llu refused %llu lost %d", me->h->st.jobs, me->h->st.hangs, me->h->st.resets, me->h->st.refused, (int)me->h->lost);
			me->setProperty("AnathemaGPUCounts", t);              // on the driver itself: halt() lets go of gpu while this thread still runs
		}
		before = clients;
		uint64_t until;
		const uint32_t us = hgtNextLook(me->h, nowNs(nullptr), me->irqs != seen);
		clock_interval_to_deadline(us, kMicrosecondScale, &until);
		seen = me->irqs;
		IOLockSleepDeadline(me->lock, &me->ending, *(AbsoluteTime *)&until, THREAD_UNINT);
	}
	me->running = false;
	IOLockWakeup(me->lock, &me->running, false);
	IOLockUnlock(me->lock);
}

bool AnathemaHSW::selfTest(uint32_t seconds)
{
	IOLockLock(lock);
	uint32_t dw[4]; putStore(dw, MI_GLOBAL_GTT, hgtHwsGGTT(h) + HGT_HWS_TEST * 4, 0x600df00d);
	int e = hgtRunRing(h, dw, 4);
	logLine(nullptr, "store from the ring: %d, memory says %x (%s)", e, hgtHwsRead(h, HGT_HWS_TEST), hgtHwsRead(h, HGT_HWS_TEST) == 0x600df00d ? "right" : "WRONG");
	bool stored = !e && hgtHwsRead(h, HGT_HWS_TEST) == 0x600df00d;
#if HGT_GEN == 8
	if (gStage && gStage < 7) { step(nullptr, 7, "read-only pages, the clearing job, programs may use it"); logLine(nullptr, "done: the engine stays up, nobody gets it"); keep(); IOLockUnlock(lock); return false; }
	if (gStage) step(nullptr, 7, "read-only pages, the clearing job, programs may use it");
	const int ro = stored ? hgtReadOnly(h) : HGT_RO_GOOD;
	if (stored) logLine(nullptr, "read-only pages: %d (%s)", ro, ro == HGT_RO_GOOD ? "they hold" : "NOT shown to hold: nobody gets the engine");
	if (ro != HGT_RO_GOOD) stored = false;
	if (gStage) logLine(nullptr, "done: %s", stored ? "all stages" : "nobody gets the engine"), keep();
#endif
	HgtSpace *s[2] = {};
	HgtMem code[2] = {}, data[2] = {}, tool[2] = {};
	bool ok = stored && seconds;
	const HgtOwner self = {~0u, 0, {}};                     // both are ours. Broadwell's engine then stays ours until the next start (hgtOpen): a start with this test is for nothing else
	for (int k = 0; ok && k < 2; k++)
		ok = (s[k] = hgtOpen(h, &e, self)) && dmaAlloc(nullptr, 1, &code[k]) && dmaAlloc(nullptr, 2, &data[k]) && dmaAlloc(nullptr, 1, &tool[k]) && !hgtMap(h, s[k], 0x20000, tool[k].bus, 1) && !hgtMap(h, s[k], 0x10000, code[k].bus, 1) && !hgtMap(h, s[k], 0x400000, data[k].bus, 2);
	for (int k = 0; ok && k < 2; k++) copyPair((uint32_t *)tool[k].cpu, 0, 0x400000, 0x401000);
	if (ok) logLine(nullptr, "two clients of the driver's own begin, %u s", seconds), keep();
	uint64_t end = nowNs(nullptr) + seconds * 1000000000ull, rounds = 0, wrong = 0, seq;
	uint32_t before[2] = {};
	const uint64_t hangs = h->st.hangs, resets = h->st.resets;          // those of the stages before are no fault of the two
	while (ok && !ending && !wrong && !h->lost && nowNs(nullptr) < end) {
		rounds++;
		for (uint32_t k = 0; k < 2; k++) {              // the word from last time to the second page, then a new one
			uint32_t *b = (uint32_t *)code[k].cpu;
#if HGT_GEN == 8
			HgtBatch batch{0x10000, hgtTurnJob(b, 0x400000, 0x401000, (uint32_t)rounds * 2 + k)};
#else
			uint32_t *p = copyPages(b, 0x20000, 0, 1);
			p = putStore(p, 0, 0x400000, (uint32_t)rounds * 2 + k); p[0] = MI(OP_BATCH_END, 0); p[1] = 0;
			HgtBatch batch{0x10000, (uint32_t)((char *)(p + 2) - (char *)b)};
#endif
			if (hgtSubmit(h, s[k], &batch, 1, &seq)) wrong++;
		}
		while (!hgtIdle(h)) hgtPump(h);
		for (uint32_t k = 0; k < 2; k++) {
			volatile uint32_t *d = (volatile uint32_t *)data[k].cpu;
			if (d[0] != (uint32_t)rounds * 2 + k || d[1024] != before[k]) { wrong++; logLine(nullptr, "round %llu client %u: %x and %x", rounds, k, d[0], d[1024]); }
			before[k] = (uint32_t)rounds * 2 + k;
		}
		if (!(rounds & 63)) { IOLockUnlock(lock); IOSleep(1); IOLockLock(lock); }
	}
	if (seconds) logLine(nullptr, "two clients in turn: %llu rounds, %llu switches, worst %llu us, wrong %llu, wrong directory %llu, hangs %llu, resets %llu%s", rounds, h->st.switches, h->st.switchNsMax / 1000, wrong, h->st.badDir,
	                  h->st.hangs - hangs, h->st.resets - resets, ok ? "" : " (not set up)"), keep();
	for (int k = 0; k < 2; k++) { if (s[k]) hgtClose(h, s[k]); if (code[k].cpu) dmaFree(nullptr, &code[k]); if (data[k].cpu) dmaFree(nullptr, &data[k]); if (tool[k].cpu) dmaFree(nullptr, &tool[k]); }
	const bool good = stored && !wrong && !h->lost;
#ifdef HGT_MARKS_TEST_NEVER_SHIP
	if (ok && good) hgtMarksRun(h, self, keep, &ending);
#endif
	IOLockUnlock(lock);
	return good;
}
