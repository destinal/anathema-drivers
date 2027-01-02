// SPDX-License-Identifier: MIT
#include "mid.h"
#include "real.h"
#include "../AnathemaBTFirmware/btname.h"
#include "../AnathemaBTFirmware/btid.h"
#include "anx_off.h"
#include <IOKit/pwr_mgt/RootDomain.h>
#include <IOKit/IODeviceTreeSupport.h>
extern "C" { void read_random(void *, u_int); }

/* the board's name for the service (btboard.h): the small way's code, under class names of our own */
#define AnathemaBTBoard AnathemaBTVBoard
#define AnathemaBTBoardOver AnathemaBTVBoardOver
#include "../AnathemaBTFirmware/btboard_root.h"
/* without the mark on it: for Anathema's Bluetooth job (btstub.c) the mark says "ready for the service", and that is only our own device */
void virtBoard(IOUSBHostDevice *d)
{
	if (boardOn(d))
		d->removeProperty(kBoard);
}

Middle gMid;

static const char kLater[] = "AnathemaBTLater", kLooks[] = "AnathemaBTLooks", kAside[] = BTWAY_ASIDE;
static void numberOf(IOUSBHostDevice *d, uint32_t to)
{
	d->setProperty("idVendor", to >> 16, 16);
	d->setProperty("idProduct", to & 0xffff, 16);
}
static uint32_t number(IOUSBHostDevice *d, const char *name)
{
	OSNumber *n = OSDynamicCast(OSNumber, d->getProperty(name));
	return n ? n->unsigned32BitValue() : 0;
}
/* the best of the Bluetooth adapters that aren't ours (btway.h). *aside: one was put aside just now: it answers nobody, and with a
 * number nobody drives the service can't choose it instead of ours. `leads`: ours comes first (btway.h), so that goes for one that works, too.
 * Not while AnathemaBTFirmware has it, which lends numbers of its own; after a sleep that may have put the old one back */
static enum btway_see plain(bool *aside, bool leads)
{
	enum btway_see best = BTWAY_NONE;
	OSDictionary *m = IOService::serviceMatching("IOUSBHostDevice");
	OSIterator *it = m ? IOService::getMatchingServices(m) : nullptr;
	while (OSObject *o = it && (leads || best != BTWAY_READY) ? it->getNextObject() : nullptr) {
		auto *d = OSDynamicCast(IOUSBHostDevice, o);
		const StandardUSB::DeviceDescriptor *dd = d && !d->isInactive() && !OSDynamicCast(AnathemaBTVDevice, d) ? d->getDeviceDescriptor() : nullptr;
		if (!dd || d->getProperty(kLater) || OSSwapLittleToHostInt16(dd->idVendor) == 0x8087)
			continue;
		OSIterator *c = d->getClientIterator();
		bool busy = false, ours = false;
		while (OSObject *x = c ? c->getNextObject() : nullptr) {
			busy = busy || !strcmp(x->getMetaClass()->getClassName(), "AnathemaBTFirmware");
			ours = ours || OSDynamicCast(AnathemaBTVReal, x);
		}
		OSSafeReleaseNULL(c);
		bool answers = d->getProperty("AnathemaBTAnswers");
		if (ours || (!busy && !answers && !bluetoothFirst(d)))
			continue;
		bool put = d->getProperty(kAside), hidden = number(d, "idVendor") == 0xffff;
		*aside = *aside || put;
		if (leads && put && !busy && hidden)
			continue;
		uint32_t looks = busy || answers ? 0 : number(d, kLooks);
		enum btway_see is = btway_judge(busy, answers, d->getProperty("AnathemaBTSilent"), looks);
		if (is == BTWAY_COMING && !busy)
			d->setProperty(kLooks, looks + 1, 32);
		enum btway_number to = btway_number(leads, put, hidden, is);
		if (to == BTWAY_TAKE) {
			if (!put)
				d->setProperty(kAside, number(d, "idVendor") << 16 | (number(d, "idProduct") & 0xffff), 32);
			numberOf(d, 0xffffffff);
			LOG("%04x:%04x %s: put aside", OSSwapLittleToHostInt16(dd->idVendor), OSSwapLittleToHostInt16(dd->idProduct),
			    is == BTWAY_DEAD ? "answers nobody" : "works, but the built-in one leads (anbtstick=1 changes that)");
			*aside = true;
		} else if (to == BTWAY_RETURN) {        /* put aside by AnathemaBTFirmware just when ours stopped leading */
			numberOf(d, number(d, kAside));
			d->removeProperty(kAside);
			d->registerService();
		}
		best = is > best ? is : best;
	}
	OSSafeReleaseNULL(it);
	OSSafeReleaseNULL(m);
	return best;
}
/* AnathemaBTFirmware asks before it hands one over (btway.h): our looks are a second apart. May be called under our lock: only a property */
static void tellLeads(bool leads)
{
	if (IOService *r = IOService::getResourceService(); r && !!r->getProperty(BTWAY_LEADS) != leads) {
		if (leads)
			r->setProperty(BTWAY_LEADS, kOSBooleanTrue);
		else
			r->removeProperty(BTWAY_LEADS);
	}
}
/* ours is free: whoever was turned away or put aside may try again */
static void offer(bool again, IOUSBHostDevice *at = nullptr)    /* at: only the one in its port that take() turned away */
{
	OSDictionary *m = IOService::serviceMatching("IOUSBHostDevice");
	OSIterator *it = m ? IOService::getMatchingServices(m) : nullptr;
	while (OSObject *o = it ? it->getNextObject() : nullptr) {
		auto *d = OSDynamicCast(IOUSBHostDevice, o);
		bool aside = d && d->getProperty(kAside);
		if (!d || d->isInactive() || (!aside && !d->getProperty(kLater)))
			continue;
		if (at && (d == at || aside || number(d, "locationID") != number(at, "locationID")))
			continue;
		if (aside) {
			numberOf(d, number(d, kAside));
			d->removeProperty(kAside);
			d->removeProperty(kLooks);
		}
		if (!again)
			continue;       /* an unload: only its number back */
		d->removeProperty(kLater);
		LOG("%s", at ? "it is back already, as a new device: its turn" : "the other adapter's turn");
		d->registerService();
	}
	OSSafeReleaseNULL(it);
	OSSafeReleaseNULL(m);
}

/* btname.h says why. Ours to give and to take back: the name is only a property of our own node */
static const char *const kNames[2] = { "USB Product Name", "kUSBProductString" };
static bool stored(unsigned i)          /* only whether it is there */
{
	IORegistryEntry *o = IORegistryEntry::fromPath("/options", gIODTPlane);
	OSObject *v = o ? o->copyProperty(btname_values[i]) : nullptr;
	bool is = v != nullptr;
	OSSafeReleaseNULL(v);
	OSSafeReleaseNULL(o);
	return is;
}

/* test builds: the first commands of every start with the answer's status, never what they carry */
#ifdef VIRT_ALWAYS
static uint32_t told;
static void tell(const char *w, int kind, const uint8_t *p, size_t len)
{
	if (told > 160)
		return;
	if (kind == BTV_COMMAND && len >= 3)
		LOG("%s %02x%02x", w, p[1], p[0]);
	else if (kind == BTV_EVENT && len >= 6 && (p[0] == 0x0e || p[0] == 0x0f))
		LOG("%s %02x%02x = %02x", w, p[0] == 0x0e ? p[4] : p[5], p[0] == 0x0e ? p[3] : p[4], p[0] == 0x0e ? p[5] : p[2]);
	else
		return;
	told++;
}
#else
[[maybe_unused]] static uint32_t told;
static void tell(const char *, int, const uint8_t *, size_t) {}
#endif

static void toHost(void *c, int kind, const uint8_t *p, size_t len)
{
	auto *m = (Middle *)c;
	tell("answer", kind, p, len);
	if (m->dev)
		m->dev->toHost(kind == BTV_EVENT ? EP_EVT : kind == BTV_ACL ? EP_AIN : EP_SIN, p, (uint32_t)len);
}
static void toChip(void *c, int kind, const uint8_t *p, size_t len)
{
	auto *m = (Middle *)c;
	if (m->real && m->there)
		m->real->send(kind, p, (uint32_t)len);
}
static void restart(void *c)
{
	auto *m = (Middle *)c;
	if (m->real)
		m->real->restart();
}
static void randomBytes(void *, uint8_t *b, size_t len) { read_random(b, (u_int)len); }
static void note(void *, int code, uint32_t value)
{
	LOG("note %d: %x", code, value);
}
/* numbers only. "up": what macOS was handed, "down": what it gave; a pause is the longest time without a packet */
static void over(void *, const struct btv_voice *o)
{
	static const char *const by[] = { "?", "macOS", "the other end or the adapter", "the adapter's loss", "the service, which let us go" };
	LOG("call over after %u ms, by %s, reason %02x%s%s", o->ms, by[o->by < 5 ? o->by : 0], o->reason, o->coded ? ", coded here" : "", o->asked && o->by != BTV_BY_SERVICE ? ", macOS had asked too" : "");
	LOG("call up %u packets %u bytes, pause %u ms at %u, last at %u; down %u packets %u bytes, pause %u ms at %u, last at %u; from the adapter %u, %u marked wrong",
	    o->up.packets, o->up.bytes, o->up.pause, o->up.at, o->up.last, o->down.packets, o->down.bytes, o->down.pause, o->down.at, o->down.last, o->got, o->bad);
}
static const struct btv_ops kOps = { toHost, toChip, restart, randomBytes, note, over };

bool Middle::up(IOService *o)
{
	lock = IOLockAlloc();
	if (!gBoardLock)
		gBoardLock = IOLockAlloc();
	v = (struct btv *)IOMalloc(sizeof *v);
	ticker = thread_call_allocate([](void *m, void *) { ((Middle *)m)->tick(); }, this);
	shower = thread_call_allocate([](void *m, void *) { ((Middle *)m)->show(); }, this);
	owner = o;
	if (!lock || !v || !ticker || !shower) {
		down();
		return false;
	}
	btv_init(v, &kOps, this);
	mode = virtMode();
	uint32_t first = 0;
	stick = PE_parse_boot_argn("anbtstick", &first, sizeof first) && first == 1;
	look = virtMaker();
	btv_maker(v, look);
	gLook = &btvLooks[!!look];
	on = true;
	/* with the priority clients: by then programs and the service had their turn, and the sleep can't be called off */
	power = registerPrioritySleepWakeInterest([](void *m, void *, UInt32 type, IOService *, void *arg, vm_size_t) -> IOReturn {
		if (type != kIOMessageSystemWillSleep && type != kIOMessageSystemHasPoweredOn && type != kIOMessageSystemWillNotSleep)
			return kIOReturnUnsupported;
		((Middle *)m)->sleep(type == kIOMessageSystemWillSleep);
		if (type == kIOMessageSystemWillSleep && arg)
			((IOPowerStateChangeNotification *)arg)->returnValue = 0;       /* done already */
		return kIOReturnSuccess;
	}, this);
	return true;
}
void Middle::down()
{
	if (lock) {
		IOLockLock(lock);
		on = false;
		IOLockUnlock(lock);
	}
	if (power) { power->remove(); power = nullptr; }
	if (ticker) { thread_call_cancel_wait(ticker); thread_call_free(ticker); ticker = nullptr; }
	if (shower) { thread_call_cancel_wait(shower); thread_call_free(shower); shower = nullptr; }
	boardStays(true);
	if (mode == BTWAY_AUTO) {
		tellLeads(false);
		offer(false);
	}
	OSSafeReleaseNULL(dev);
	if (v) { IOFree(v, sizeof *v); v = nullptr; }
	/* the lock stays with a real adapter that is not gone yet; on is false, nobody goes further */
}
void Middle::arm()
{
	uint32_t ms = btv_tick(v, virtMs()), left = dev || waits ? btgone_left(&gone, virtMs()) : BTGONE_NEVER;
	if (!left || (mode == BTWAY_AUTO && real && virtMs() >= lookAt)) {
		lookAt = virtMs() + 900;
		thread_call_enter(shower);
	}
	if (left && left < ms)
		ms = left;
	uint64_t at;
	speak();                                /* a call in 16 kHz may have begun or ended */
	clock_interval_to_deadline(ms < 5 ? 5 : ms > 1000 ? 1000 : ms, kMillisecondScale, &at);
	thread_call_enter_delayed(ticker, at);
}
void Middle::tick()
{
	IOLockLock(lock);
	if (on)
		arm();
	IOLockUnlock(lock);
}
void Middle::open()
{
	LOG("the service has the adapter");
	told = 0;
	IOLockLock(lock);
	if (!openedAt)
		openedAt = virtMs();
	held = true;
	if (on) { btv_host_open(v, virtMs()); arm(); }
	IOLockUnlock(lock);
}
void Middle::close()
{
	LOG("the service let the adapter go");
	IOLockLock(lock);
	held = false;
	if (on) { btv_host_close(v, virtMs()); arm(); }
	IOLockUnlock(lock);
}
void Middle::host(int kind, const uint8_t *p, uint32_t len)
{
	tell("asked", kind, p, len);
	IOLockLock(lock);
	if (on) {
		uint64_t t = mach_absolute_time();
		btv_host(v, kind, p, len, virtMs());
		if (kind == BTV_SCO)
			wideTime += mach_absolute_time() - t;
		arm();
	}
	IOLockUnlock(lock);
}
/* the real adapter's sound setting: the one macOS chose at ours; for a call in 16 kHz its own, for macOS's is the one for raw samples */
void Middle::speak()
{
	bool w = btv_wide(v);
	uint8_t to = !setting || !w ? setting : wideSetting;
	if (w != wide) {
		wide = w;
		uint64_t ns;
		absolutetime_to_nanoseconds(wideTime, &ns);
		if (w)
			LOG("a call in 16 kHz, coded here, over sound setting %u", wideSetting);
		else
			LOG("the call in 16 kHz is over: %u frames out, %u in, %u of them filled in, %u with a wrong number, %u left out, %u ms of processor time",
			    v->call.n_down, v->call.n_up, v->call.n_filled, v->call.n_odd, v->call.n_thin, (uint32_t)(ns / 1000000));
		wideTime = 0;
	}
	if (!real || !there || to == said)
		return;
	said = to;
	real->sound(to);
}
void Middle::alt(uint8_t a)
{
	IOLockLock(lock);
	setting = a;
	speak();
	IOLockUnlock(lock);
}
bool Middle::take(AnathemaBTVReal *r)
{
	if (!lock)
		return false;
	IOLockLock(lock);
	bool ok = on && !real;
	if (on && !ok && mode == BTWAY_AUTO)
		waits = true;
	if (ok) {
		real = r;
		btway_new(&ways);
		if (gone.away)
			LOG("an adapter again after %llu ms", virtMs() - gone.since);
		btgone_back(&gone);
	}
	IOLockUnlock(lock);
	return ok;
}
void Middle::ready(AnathemaBTVReal *r, uint16_t vendor, uint16_t product)
{
	IOLockLock(lock);
	if (on && real == r) {
		there = true;
		wideSetting = r->wide(&said);
		btv_piece(v, said);
		btv_no_wide(v, !wideSetting);
		btv_chip_ready(v, vendor, product, virtMs());
		said = 0xff;
		if (!dev && btv_known(v))
			thread_call_enter(shower);
		arm();
	}
	IOLockUnlock(lock);
}
void Middle::chip(AnathemaBTVReal *r, int kind, const uint8_t *p, uint32_t len)
{
	IOLockLock(lock);
	if (on && real == r && there) {
		uint64_t t = mach_absolute_time();
		btv_chip(v, kind, p, len, virtMs());
		if (kind == BTV_SCO)
			wideTime += mach_absolute_time() - t;
		if (!dev && btv_known(v))
			thread_call_enter(shower);
		arm();
	}
	IOLockUnlock(lock);
}
void Middle::lost(AnathemaBTVReal *r)
{
	IOLockLock(lock);
	if (on && real == r && there) {
		there = false;
		btv_chip_lost(v, virtMs());
		arm();
	}
	IOLockUnlock(lock);
}
uint32_t Middle::pause()
{
	uint64_t now = virtMs();
	if (now - lastReset > 60000)
		resets = 0;
	lastReset = now;
	uint32_t n = resets++;
	return n < 2 ? 0 : n < 8 ? 250u << n : 60000;
}
struct btv_past *Middle::past(uint32_t place, uint32_t ids)
{
	static_assert(sizeof(struct btv_past) == sizeof pastRoom, "room for it");
	if (place != pastPlace || ids != pastIds)
		bzero(pastRoom, sizeof pastRoom);
	pastPlace = place;
	pastIds = ids;
	return (struct btv_past *)pastRoom;
}
void Middle::sleep(bool down)
{
	IOLockLock(lock);
	btgone_sleep(&gone, down, virtMs());
	btway_sleep(&ways, down, virtMs());
	AnathemaBTVReal *r = on ? real : nullptr;
	if (r)
		r->retain();
	IOLockUnlock(lock);
	if (r) {
		r->sleep(down);
		r->release();
	}
}
void Middle::drop(AnathemaBTVReal *r)
{
	lost(r);
	IOLockLock(lock);
	bool was = on && real == r;
	if (real == r) {
		real = nullptr;
		btgone_lost(&gone, virtMs());
		if (mode == BTWAY_AUTO) {
			tellLeads(false);       /* under the lock, as in way(): nobody asks there any more */
			waits = true;           /* one may have been put aside since our last look */
		}
		if (on)
			arm();
	}
	IOLockUnlock(lock);
	/* after a sleep macOS may have made the new device of the same adapter before the old one let go. take() turned that one away, and
	 * nobody came back to it for BTGONE_MS: ours went, and the service started anew (real AX201, 1 wake of 5, 2027-01-01) */
	auto *d = was ? OSDynamicCast(IOUSBHostDevice, r->getProvider()) : nullptr;
	if (d && number(d, "locationID"))
		offer(true, d);
}
/* what a device that is on its way out still says */
static struct : VirtBack {
	void open() override {}
	void close() override {}
	void command(const uint8_t *, uint32_t) override {}
	void acl(const uint8_t *, uint32_t) override {}
	void sco(const uint8_t *, uint32_t) override {}
	void alt(uint8_t) override {}
} gNobody;
/* the real one was pulled out and nothing came in its place (btgone.h): macOS sees an adapter pulled out, and Bluetooth goes off as on any PC */
bool Middle::hide(bool room)
{
	IOLockLock(lock);
	bool over = on && !btgone_left(&gone, virtMs()), next = over && waits;
	AnathemaBTVDevice *d = over || (on && room) ? dev : nullptr;
	bool early = !ways.had;                 /* btway_next(): not for a plain one */
	if (next)
		waits = false;
	if (d) {
		dev = nullptr;
		d->back = &gNobody;             /* its last close may come when there is a new one */
		named = false;
		openedAt = 0;
		held = false;
		setting = 0;
		btv_host_close(v, virtMs());
	}
	IOLockUnlock(lock);
	if (!d) {
		if (next)
			offer(true);
		return next;
	}
	if (over)
		LOG("no adapter for %u s: ours goes too", BTGONE_MS / 1000);
	else
		LOG("%s", early ? "the service never took ours, it looked too early: ours comes anew" : "an adapter that works without us is ready: ours makes room");
	d->unplug();
	d->terminate(kIOServiceRequired);
	boardStays(false);
	d->release();
	if (next)
		offer(true);
	return true;
}
/* `automatic`: macOS sees one adapter, ours while its chip runs, else a plain one that works (btway.h). Not under our lock */
enum btway_next Middle::way()
{
	if (mode != BTWAY_AUTO)
		return BTWAY_SHOW;
	bool aside = false;
	IOLockLock(lock);
	bool had = ways.begun && !ways.lost, leads = on && real && btway_leads(&ways, virtMs(), stick, there && btv_known(v), dev != nullptr), free = had && !leads && on && real;
	waits = waits && !free;
	tellLeads(leads);
	IOLockUnlock(lock);
	if (free) {
		LOG("the built-in adapter doesn't run: a stick may come");
		offer(true);
	}
	enum btway_see see = plain(&aside, leads);
	IOLockLock(lock);
	waits = waits || aside;
	enum btway_next n = on && real ? btway_next(&ways, virtMs(), leads, there && btv_known(v), dev != nullptr, held, see) : BTWAY_STAY;
	IOLockUnlock(lock);
	if (n == BTWAY_SHOW)
		LOG("ours is shown: %s", leads ? "the built-in one leads" : see == BTWAY_COMING ? "the other adapter doesn't get ready" : "no other adapter that works without us");
	return n;
}
/* from then on the adapter stays for macOS, whatever the real one does, until that is gone for good. Not under our lock: IOKit takes its own */
void Middle::show()
{
	AnathemaBTVDevice *d;
	enum btway_next w = way();
	if (hide(w == BTWAY_HIDE))
		return;
	IOLockLock(lock);
	bool go = w == BTWAY_SHOW && on && !dev && there && btv_known(v), again = on && dev && named;
	uint64_t seen = openedAt;
	IOLockUnlock(lock);
	if (again)
		nameBack(seen ? virtMs() - seen : 0);
	if (!go || !(d = AnathemaBTVDevice::make(this)))
		return;
	if (!d->attach(owner)) {
		d->release();
		return;
	}
	if (!d->start(owner)) {
		d->detach(owner);
		d->release();
		return;
	}
	bool shown = !look && btname_wanted(false, stored(0), stored(1));
	for (unsigned i = 0; shown && i < 2; i++)
		d->setProperty(kNames[i], BTNAME_SHOWN);
	IOLockLock(lock);
	dev = d;
	named = shown;
	arm();
	IOLockUnlock(lock);
	boardOn(d);
	d->registerService(kIOServiceAsynchronous);
	if (shown) {
		LOG("the service's stored values are missing: named \"%s\" until it has written them", BTNAME_SHOWN);
		nameBack(0);
	}
}
/* on `shower`, which is the only one that uses the name after the start; `ms`: since the service first opened us */
void Middle::nameBack(uint64_t ms)
{
	enum btname_next n = btname_next(false, stored(0), stored(1), ms);
	if (n == BTNAME_WAIT) {
		uint64_t at;
		clock_interval_to_deadline(500, kMillisecondScale, &at);
		IOLockLock(lock);
		if (on)
			thread_call_enter_delayed(shower, at);
		IOLockUnlock(lock);
		return;
	}
	for (unsigned i = 0; i < 2; i++)
		dev->setProperty(kNames[i], gLook->name);
	named = false;
	LOG("own name again: the values are %s", n == BTNAME_BACK_WRITTEN ? "there" : "still missing");
}
