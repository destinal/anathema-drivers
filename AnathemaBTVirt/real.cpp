// SPDX-License-Identifier: MIT
#include "mid.h"
#include "real.h"
#include "fw_file.h"
#include "../AnathemaBTFirmware/btid.h"
#define super IOService
OSDefineMetaClassAndStructors(AnathemaBTVReal, IOService)
enum { kCmdRoom = 8 << 10, kAclRoom = 128 << 10, kRead = 4096, kScoRoom = 4 << 10,
	kIntel = 0x8087, kRealtek = 0x0bda, kMediaTek = 0x0e8d, kLeaveMs = 3000,
	kLists = 4, kFrames = 8 };              /* sound under way, each direction: 4 lists of 8 ms */

/* what the adapter sends goes into memory that is one piece for the controller, so a read is one entry in its list. A read of two
 * entries that ends in the first is never reported by QEMU's controller, and macOS waits for it for ever: no data from the adapter,
 * connections without encryption. A page is enough: macOS allows the adapter 1027 bytes a packet (0c33) */
static_assert(kRead <= PAGE_SIZE, "a read must stay within one page");
static IOBufferMemoryDescriptor *onePiece(uint32_t size)
{
	return IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionIn, size, PAGE_SIZE);
}
bool bluetoothFirst(IOUSBHostDevice *d)          /* the first interface is a Bluetooth controller's */
{
	auto *c = (const uint8_t *)d->getConfigurationDescriptor(0);
	uint32_t len = c ? c[2] | c[3] << 8 : 0;
	for (uint32_t i = 0; i + 9 <= len && c[i] >= 2; i += c[i])
		if (c[i + 1] == 4)
			return c[i] >= 9 && c[i + 5] == 0xe0 && c[i + 6] == 1 && c[i + 7] == 1;
	return false;
}
/* the personalities are those of AnathemaBTFirmware with a higher score, so that we come before it */
IOService *AnathemaBTVReal::probe(IOService *p, SInt32 *score)
{
	auto *d = OSDynamicCast(IOUSBHostDevice, p);
	const StandardUSB::DeviceDescriptor *dd = d ? d->getDeviceDescriptor() : nullptr;
	/* loaded into a running macOS all of the kext's drivers start at once, and an adapter turned down isn't offered again */
	for (int i = 0; i < 40 && dd && !gMid.on && virtMode() != BTWAY_OFF; i++)
		IOSleep(50);
	if (!gMid.on || !dd || OSDynamicCast(AnathemaBTVDevice, p) || !super::probe(p, score))
		return nullptr;
	/* rows nobody has seen work. The small way takes them with anx_btmore=1; btv_bring_up doesn't know them yet */
	if (getProperty("AnathemaUntested") || getProperty("AnathemaAsk"))
		return nullptr;
	uint16_t v = OSSwapLittleToHostInt16(dd->idVendor);
	bool mtk = v == kMediaTek;
	if (getProperty("AnathemaOwnIdsOnly") && v != kRealtek && !mtk && !btid_untouched(v))
		return nullptr;
	if (getProperty("AnathemaLookInside") && !(mtk && bluetoothFirst(d)))
		return nullptr;
	enum btway_family f = btway_family(v, false, getProperty("AnathemaRuns"), getProperty("AnathemaQualcomm"), getProperty("AnathemaMediaTek"));
	if (!btway_virtual(gMid.mode, f))
		return nullptr;         /* AnathemaBTFirmware's, which asks the same */
	maker = btid_untouched(v) ? -1 : v == kIntel ? BTFW_INTEL : getProperty("AnathemaRuns") ? BTFW_ANY : getProperty("AnathemaQualcomm") ? BTFW_QUALCOMM :
	    mtk || getProperty("AnathemaMediaTek") ? BTFW_MEDIATEK : BTFW_REALTEK;
	return this;
}
bool AnathemaBTVReal::start(IOService *p)
{
	if (!super::start(p))
		return false;
	dev = OSDynamicCast(IOUSBHostDevice, p);
	dev->retain();
	const StandardUSB::DeviceDescriptor *dd = dev->getDeviceDescriptor();
	lock = IOLockAlloc();
	cmds.b = (uint8_t *)IOMallocData(cmds.size = kCmdRoom);
	acls.b = (uint8_t *)IOMallocData(acls.size = kAclRoom);
	scos.b = (uint8_t *)IOMallocData(scos.size = kScoRoom);
	if (!dd || !lock || !cmds.b || !acls.b || !scos.b || !loader.init()) {
		super::stop(p);
		return false;
	}
	p->setProperty("AnathemaBTLater", kOSBooleanTrue);      /* before the question: ours may become free right after it */
	bool mine = gMid.take(this);
	if (mine)
		p->removeProperty("AnathemaBTLater");
	else {
		super::stop(p);
		return false;
	}
	vendor = OSSwapLittleToHostInt16(dd->idVendor);
	product = OSSwapLittleToHostInt16(dd->idProduct);
	bcd = OSSwapLittleToHostInt16(dd->bcdDevice);
	if (OSNumber *n = OSDynamicCast(OSNumber, p->getProperty("locationID")))
		place = n->unsigned32BitValue();
	virtBoard(dev);
	alive = true;
	retain();
	thread_t t;
	if (kernel_thread_start([](void *me, wait_result_t) { ((AnathemaBTVReal *)me)->life(); }, this, &t) != KERN_SUCCESS) {
		alive = false;
		release();
		gMid.drop(this);
		super::stop(p);
		return false;
	}
	thread_deallocate(t);
	return true;
}
bool AnathemaBTVReal::willTerminate(IOService *p, IOOptionBits o)
{
	end();
	return super::willTerminate(p, o);
}
void AnathemaBTVReal::end()
{
	IOLockLock(lock);
	gone = over = true;
	IOLockWakeup(lock, &gone, false);
	IOLockUnlock(lock);
	loader.stop();
}
void AnathemaBTVReal::wait(void *what, uint32_t ms)
{
	uint64_t at;
	clock_interval_to_deadline(ms, kMillisecondScale, &at);
	IOLockSleepDeadline(lock, what, at, THREAD_UNINT);
}
void AnathemaBTVReal::sleep(bool down)
{
	IOLockLock(lock);
	asleep = down;
	if (down) {
		gone = paused = true;
		loader.stop();          /* one that is loading starts from the beginning afterwards: a reset, then again */
	}
	IOLockWakeup(lock, &gone, false);
	for (int i = 0; down && alive && !resting && i < 100; i++)
		wait(&resting, 20);
	IOLockUnlock(lock);
}
void AnathemaBTVReal::stop(IOService *p)
{
	end();
	IOLockLock(lock);
	while (alive)
		IOLockSleep(lock, &alive, THREAD_UNINT);
	IOLockUnlock(lock);
	anxFwGone(this);                /* the thread that waits for our files holds us */
	super::stop(p);
}
void AnathemaBTVReal::free()
{
	OSSafeReleaseNULL(evt);
	OSSafeReleaseNULL(in);
	OSSafeReleaseNULL(out);
	OSSafeReleaseNULL(itf);
	OSSafeReleaseNULL(itfs);
	OSSafeReleaseNULL(dev);
	if (cmds.b) IOFreeData(cmds.b, kCmdRoom);
	if (acls.b) IOFreeData(acls.b, kAclRoom);
	if (scos.b) IOFreeData(scos.b, kScoRoom);
	loader.free();
	if (lock) IOLockFree(lock);
	super::free();
}
bool AnathemaBTVReal::open()
{
	if (!dev->open(this)) {
		LOG("the real adapter %04x:%04x is taken already", vendor, product);
		return false;
	}
	devOpen = true;
	const StandardUSB::ConfigurationDescriptor *cd = dev->getConfigurationDescriptor(0);
	if (!cd || dev->setConfiguration(cd->bConfigurationValue, false) != kIOReturnSuccess)
		return false;
	OSIterator *it = dev->getChildIterator(gIOServicePlane);
	while (OSObject *o = it ? it->getNextObject() : nullptr) {
		auto *i = OSDynamicCast(IOUSBHostInterface, o);
		const StandardUSB::InterfaceDescriptor *id = i ? i->getInterfaceDescriptor() : nullptr;
		if (id && id->bInterfaceNumber < 2 && !(id->bInterfaceNumber ? itfs : itf)) {
			i->retain();
			(id->bInterfaceNumber ? itfs : itf) = i;
		}
	}
	OSSafeReleaseNULL(it);
	if (!itf || !itf->open(this))
		return false;
	itfOpen = true;
	itfsOpen = itfs && itfs->open(this);
	evt = itf->copyPipe(0x81);
	in = itf->copyPipe(0x82);
	out = itf->copyPipe(0x02);
	const StandardUSB::EndpointDescriptor *ep = evt ? evt->getEndpointDescriptor() : nullptr;
	evtMax = ep ? OSSwapLittleToHostInt16(ep->wMaxPacketSize) & 0x7ff : 0;
	return evtMax && in && out;
}
void AnathemaBTVReal::hide(bool on)
{
	if (hidden == on)
		return;
	hidden = on;
	dev->setProperty("idVendor", on ? 0xffff : vendor, 16);         /* the node only, the descriptor keeps the truth */
	dev->setProperty("idProduct", on ? 0xffff : product, 16);
}
enum btv_up AnathemaBTVReal::up()
{
	if (maker < 0)
		return BTV_UP_READY;
	struct btv_past *past = gMid.past(place, (uint32_t)vendor << 16 | product);
	for (;;) {
		struct btv_past before = *past;
		uint64_t t = virtMs();
		enum btv_up r = loader.go(itf, evt, in, out, evtMax, past, (enum btfw_maker)maker, product, bcd);
		IOLockLock(lock);
		bool stopped = gone;
		IOLockUnlock(lock);
		if (stopped && r != BTV_UP_LEAVES)
			*past = before;         /* no fault of the adapter's */
		LOG("real adapter %04x:%04x: %s after %llu ms%s%s", vendor, product, r == BTV_UP_READY ? "ready" : r == BTV_UP_RESET ? "has its firmware, wants a reset" :
		    r == BTV_UP_LEAVES ? "has its firmware, starts anew by itself" : r == BTV_UP_NO_FILES ? "waits for files" : r == BTV_UP_NO_USE ? "no firmware for it" :
		    "does not answer as it should", virtMs() - t, r == BTV_UP_NO_FILES ? ": " : "", r == BTV_UP_NO_FILES ? loader.core.files[0] : "");
		if (r != BTV_UP_NO_FILES || stopped)
			return stopped && r != BTV_UP_LEAVES ? BTV_UP_FAILED : r;
		const char *names[BTFW_FILES_MAX];
		for (unsigned i = 0; i < BTFW_FILES_MAX; i++)
			names[i] = loader.core.files[i];
		if (!anx_fw_need(names, loader.core.nfiles))
			anxFwAwait(this, "AnathemaBTVirt");
		hide(false);            /* Anathema's app finds the adapters that need files by these numbers */
		IOLockLock(lock);
		while (!gone && !loader.files())
			wait(&gone, 500);
		IOLockUnlock(lock);
		hide(true);
	}
}
bool AnathemaBTVReal::run(void (*f)(void *, wait_result_t))
{
	thread_t t;
	IOLockLock(lock);
	threads++;
	IOLockUnlock(lock);
	if (kernel_thread_start(f, this, &t) != KERN_SUCCESS) {
		left();
		return false;
	}
	thread_deallocate(t);
	return true;
}
void AnathemaBTVReal::left()
{
	IOLockLock(lock);
	threads--;
	gone = true;
	IOLockWakeup(lock, &gone, false);
	IOLockUnlock(lock);
}
/* all traffic from its start until the adapter leaves, has to be reset, fails, or the PC goes to sleep. True: another round */
bool AnathemaBTVReal::round()
{
	/* one packet a read of events: one may end with a full packet, and nothing would tell the end */
	bool ok = run([](void *m, wait_result_t) { auto *me = (AnathemaBTVReal *)m; me->reader(me->evt, BTV_EVENT, me->evtMax); })
		&& run([](void *m, wait_result_t) { auto *me = (AnathemaBTVReal *)m; me->reader(me->in, BTV_ACL, kRead); })
		&& run([](void *m, wait_result_t) { ((AnathemaBTVReal *)m)->writer(BTV_COMMAND); })
		&& run([](void *m, wait_result_t) { ((AnathemaBTVReal *)m)->writer(BTV_ACL); })
		&& run([](void *m, wait_result_t) { ((AnathemaBTVReal *)m)->speaker(); });
	if (ok)
		gMid.ready(this, vendor, product);
	IOLockLock(lock);
	while (ok && !gone && !reset)
		IOLockSleep(lock, &gone, THREAD_UNINT);
	gone = true;
	IOLockWakeup(lock, &cmds, false);
	IOLockWakeup(lock, &acls, false);
	IOLockWakeup(lock, &scos, false);
	IOLockUnlock(lock);
	gMid.lost(this);
	IOLockLock(lock);
	while (threads) {
		IOLockUnlock(lock);
		if (evt) evt->abort(IOUSBHostIOSource::kAbortSynchronous);
		if (in) in->abort(IOUSBHostIOSource::kAbortSynchronous);
		if (out) out->abort(IOUSBHostIOSource::kAbortSynchronous);
		IOLockLock(lock);
		if (threads)
			wait(&gone, 50);
	}
	cmds.clear();
	acls.clear();
	scos.clear();
	resting = true;
	IOLockWakeup(lock, &resting, false);
	bool slept = paused;                    /* not `asleep`: the PC may be awake again already */
	paused = false;
	while (asleep && !over)
		IOLockSleep(lock, &gone, THREAD_UNINT);
	bool more = slept && !over && !reset;
	if (more)
		gone = resting = false;
	IOLockUnlock(lock);
	if (more)
		LOG("real adapter %04x:%04x again after a sleep", vendor, product);
	return more;
}
void AnathemaBTVReal::life()
{
	bool ok = open();
	enum btv_up r = BTV_UP_NO_USE;
	if (ok) {
		hide(true);
		LOG("real adapter %04x:%04x, events of %u", vendor, product, evtMax);
		r = up();
	} else
		LOG("real adapter %04x:%04x can't be used", vendor, product);
	while (r == BTV_UP_READY && round())
		;
	IOLockLock(lock);
	resting = true;
	IOLockWakeup(lock, &resting, false);
	while (r == BTV_UP_NO_USE && ok && !over)               /* ours all the same: nobody could do anything with it */
		IOLockSleep(lock, &gone, THREAD_UNINT);
	bool again = ok && !over;               /* it is still there: asked for, or it failed. Only a reset helps then */
	uint32_t rest = !again || r == BTV_UP_RESET ? 0 : r == BTV_UP_LEAVES ? kLeaveMs : gMid.pause();
	for (uint32_t i = 0; again && !over && i < rest; i += 100)
		wait(&gone, 100);
	while (again && asleep && !over)
		IOLockSleep(lock, &gone, THREAD_UNINT);
	again = again && !over;
	IOLockUnlock(lock);
	gMid.drop(this);                        /* the next one may come */
	if (again)
		LOG("reset of the real adapter: %x", dev->reset());     /* it comes back as a new device, and with it a new one of us */
	else {
		hide(false);
		if (r != BTV_UP_RESET && r != BTV_UP_LEAVES)    /* pulled out: the next one starts without a past */
			gMid.past(0, 0);
	}
	if (itfsOpen)
		itfs->close(this);
	if (itfOpen)
		itf->close(this);
	if (devOpen)
		dev->close(this);
	LOG("real adapter %04x:%04x given back", vendor, product);
	IOLockLock(lock);
	alive = false;
	IOLockWakeup(lock, &alive, false);
	IOLockUnlock(lock);
	release();
	thread_terminate(current_thread());
}
void AnathemaBTVReal::bad(const char *what, IOReturn r)
{
	if (!gone)
		LOG("real adapter: %s failed: %x", what, r);
}
void AnathemaBTVReal::reader(IOUSBHostPipe *p, int kind, uint32_t size)
{
	IOBufferMemoryDescriptor *b = onePiece(size);
	unsigned wrong = 0;
	while (b && !gone && wrong < 20) {
		uint32_t n = 0;
		IOReturn r = p->io(b, size, n, 0);
		if (r == kIOReturnSuccess) {
			wrong = 0;
			gMid.chip(this, kind, (const uint8_t *)b->getBytesNoCopy(), n < size ? n : size);
			continue;
		}
		bad(kind == BTV_EVENT ? "read of an event" : "read of data", r);
		if (r == kUSBHostReturnPipeStalled)
			p->clearStall(true);
		wrong++;
		if (!gone)
			IOSleep(20);
	}
	OSSafeReleaseNULL(b);
	left();
	thread_terminate(current_thread());
}
void AnathemaBTVReal::writer(int kind)
{
	VirtFifo *f = kind == BTV_COMMAND ? &cmds : &acls;
	uint32_t room = kind == BTV_COMMAND ? BTV_CMD : BTV_DATA;
	IOBufferMemoryDescriptor *b = dev->createIOBuffer(kIODirectionOut, room);
	unsigned wrong = 0;
	while (b && wrong < 5) {
		uint32_t n;
		bool more;
		IOLockLock(lock);
		while (!gone && !f->packets)
			IOLockSleep(lock, f, THREAD_UNINT);
		n = gone ? 0 : f->get((uint8_t *)b->getBytesNoCopy(), room, &more);
		bool over = gone;
		IOLockUnlock(lock);
		if (over)
			break;
		IOReturn r;
		uint32_t done = 0;
		if (kind == BTV_COMMAND) {
			StandardUSB::DeviceRequest q = {};
			q.bmRequestType = 0x20;         /* class request to the device: an HCI command */
			q.wLength = OSSwapHostToLittleInt16(n);
			r = itf->deviceRequest(q, b, done, 2000);
		} else
			r = out->io(b, n, done, 5000);
		if (r == kIOReturnSuccess) {
			wrong = 0;
			continue;
		}
		bad(kind == BTV_COMMAND ? "command" : "sending data", r);
		if (kind != BTV_COMMAND && r == kUSBHostReturnPipeStalled)
			out->clearStall(true);
		wrong++;
	}
	OSSafeReleaseNULL(b);
	left();
	thread_terminate(current_thread());
}
void AnathemaBTVReal::send(int kind, const uint8_t *p, uint32_t len)
{
	VirtFifo *f = kind == BTV_COMMAND ? &cmds : kind == BTV_ACL ? &acls : &scos;
	if (len > (kind == BTV_COMMAND ? BTV_CMD : BTV_DATA))
		return;
	IOLockLock(lock);
	if (!f->put(p, len) && kind != BTV_SCO) /* sound that comes too late is no loss */
		LOG("no room for %u bytes to the real adapter", len);
	IOLockWakeup(lock, f, true);
	IOLockUnlock(lock);
}
void AnathemaBTVReal::restart()
{
	IOLockLock(lock);
	reset = true;
	IOLockWakeup(lock, &gone, false);
	IOLockUnlock(lock);
}
uint8_t AnathemaBTVReal::wide(uint8_t *bytes)
{
	const StandardUSB::ConfigurationDescriptor *cd = dev->getConfigurationDescriptor(0);
	uint8_t s = btv_voice_setting((const uint8_t *)cd, cd ? OSSwapLittleToHostInt16(cd->wTotalLength) : 0, bytes);
	LOG("real adapter: 16 kHz calls over sound setting %u, %u bytes a packet", s, *bytes);
	return s;
}
void AnathemaBTVReal::sound(uint8_t alt)
{
	IOLockLock(lock);
	want = alt;
	IOLockWakeup(lock, &scos, false);
	IOLockUnlock(lock);
}

/* chooses the setting macOS chose at ours, and keeps the frames going while it has any bandwidth */
void AnathemaBTVReal::speaker()
{
	uint8_t alt = 0;
	IOLockLock(lock);
	while (!gone) {
		if (want == alt) {
			IOLockSleep(lock, &scos, THREAD_UNINT);
			continue;
		}
		uint8_t to = want;
		scos.clear();
		IOLockUnlock(lock);
		IOReturn r = itfsOpen ? itfs->selectAlternateSetting(to) : kIOReturnNoDevice;
		LOG("real adapter: sound setting %u: %x", to, r);
		if (r == kIOReturnSuccess && to) {
			IOUSBHostPipe *i = itfs->copyPipe(EP_SIN), *o = itfs->copyPipe(EP_SOUT);
			if (i && o)
				soundRun(i, o, to);     /* until another setting is wanted */
			OSSafeReleaseNULL(i);
			OSSafeReleaseNULL(o);
		}
		IOLockLock(lock);
		alt = to;
	}
	IOLockUnlock(lock);
	left();
	thread_terminate(current_thread());
}

struct SoundList {
	IOBufferMemoryDescriptor *b;
	IOUSBHostIsochronousTransaction t[kFrames];
	IOLock *lock;
	void *wake;
	bool busy;
};
static void soundDone(void *l, void *, IOReturn, IOUSBHostIsochronousTransaction *)
{
	auto *s = (SoundList *)l;
	IOLockLock(s->lock);
	s->busy = false;
	IOLockWakeup(s->lock, s->wake, false);
	IOLockUnlock(s->lock);
}
void AnathemaBTVReal::soundRun(IOUSBHostPipe *i, IOUSBHostPipe *o, uint8_t alt)
{
	const StandardUSB::EndpointDescriptor *d = o->getEndpointDescriptor();
	uint32_t size = d ? OSSwapLittleToHostInt16(d->wMaxPacketSize) & 0x7ff : 0, wrong = 0, frames = 0;
	auto *l = IONewZero(SoundList, 2 * kLists);
	bool ok = l && size;
	unsigned at[2] = { 0, 0 };
	for (int k = 0; ok && k < 2 * kLists; k++) {
		l[k].lock = lock;
		l[k].wake = &scos;
		ok = (l[k].b = k < kLists ? onePiece(size * kFrames) : dev->createIOBuffer(kIODirectionOut, size * kFrames));
	}
	IOLockLock(lock);
	while (ok && !gone && want == alt && wrong < 50) {
		bool did = false;
		for (int way = 0; way < 2; way++) {     /* 0: from the adapter, 1: to it. In turn, so each list ends before the next */
			SoundList *s = l + way * kLists + at[way];
			if (s->busy)
				continue;
			did = true;
			auto *b = (uint8_t *)s->b->getBytesNoCopy();
			for (uint32_t f = 0; f < kFrames; f++) {
				auto &t = s->t[f];
				if (!way && t.completeCount && t.completeCount <= size) {
					IOLockUnlock(lock);
					gMid.chip(this, BTV_SCO, b + f * size, t.completeCount);
					IOLockLock(lock);
				}
				bool more;
				t = {};
				t.offset = f * size;
				t.requestCount = way ? scos.get(b + f * size, size, &more) : size;
			}
			s->busy = true;
			at[way] = (at[way] + 1) % kLists;
			IOLockUnlock(lock);
			IOUSBHostIsochronousTransactionCompletion c = { s, soundDone, nullptr };
			IOReturn r = (way ? o : i)->io(s->b, s->t, kFrames, 0, kIsochronousTransferOptionsNone, &c);
			IOLockLock(lock);
			frames += kFrames;
			if (r != kIOReturnSuccess) {
				s->busy = false;
				if (!wrong++)
					LOG("real adapter: sound %s failed: %x", way ? "out" : "in", r);
				clock_interval_to_deadline(10, kMillisecondScale, &s->t[0].timeStamp);
				IOLockSleepDeadline(lock, &scos, s->t[0].timeStamp, THREAD_UNINT);
			}
		}
		if (!did)
			IOLockSleep(lock, &scos, THREAD_UNINT);
	}
	for (int k = 0; l && k < 2 * kLists; k++)
		while (l[k].busy) {
			uint64_t t;
			IOLockUnlock(lock);
			(k < kLists ? i : o)->abort(IOUSBHostIOSource::kAbortSynchronous);
			IOLockLock(lock);
			clock_interval_to_deadline(20, kMillisecondScale, &t);
			if (l[k].busy)
				IOLockSleepDeadline(lock, &scos, t, THREAD_UNINT);
		}
	IOLockUnlock(lock);
	LOG("real adapter: %u sound frames, %u failures", frames, wrong);
	for (int k = 0; l && k < 2 * kLists; k++)
		OSSafeReleaseNULL(l[k].b);
	if (l)
		IODelete(l, SoundList, 2 * kLists);
}
