// SPDX-License-Identifier: MIT
#include "up.h"
#include "fw_file.h"
enum { kSmall = 1024, kIo = 4096, kIn = 512 };

static bool timedOut(IOReturn r) { return r == kIOReturnTimeout || r == (IOReturn)0xe0004051; }
static void at(uint64_t *end, uint32_t ms) { clock_interval_to_deadline(ms, kMillisecondScale, end); }

/* through the interface: the device keeps a reference to whoever asks it directly until it is unplugged */
static int request(VirtUp *me, uint8_t type, uint8_t ask, uint16_t value, uint16_t index, uint8_t *buf, uint32_t n, uint32_t ms)
{
	StandardUSB::DeviceRequest q = {};
	q.bmRequestType = type;
	q.bRequest = ask;
	q.wValue = OSSwapHostToLittleInt16(value);
	q.wIndex = OSSwapHostToLittleInt16(index);
	q.wLength = OSSwapHostToLittleInt16((uint16_t)n);
	uint32_t done = 0;
	if (n > kSmall || me->stopped)
		return -1;
	if (n && !(type & 0x80))
		memcpy(me->ioBuf->getBytesNoCopy(), buf, n);
	IOReturn r = me->itf->deviceRequest(q, n ? me->ioBuf : (IOMemoryDescriptor *)nullptr, done, ms);
	if (r != kIOReturnSuccess || done > n)
		return timedOut(r) ? BTFW_TIMEOUT : -1;
	if (type & 0x80)
		memcpy(buf, me->ioBuf->getBytesNoCopy(), done);
	return (int)done;
}
static int setup(void *c, uint8_t type, uint8_t ask, uint16_t value, uint16_t index, uint8_t *buf, uint32_t n, uint32_t ms)
{
	int r = request((VirtUp *)c, type, ask, value, index, buf, n, ms);
	if (r < 0 && !((VirtUp *)c)->stopped)
		LOG("request %02x %02x %04x %04x: %d", type, ask, value, index, r);
	return r;
}
/* a command: class, device, out (Core specification, part B, 2.2.2) */
static int control(void *c, const uint8_t *d, uint32_t n, uint32_t ms)
{
	int r = request((VirtUp *)c, 0x20, 0, 0, 0, (uint8_t *)d, n, ms);
	return r < 0 || r == (int)n ? r : -1;
}
static void eventDone(void *me, void *, IOReturn status, uint32_t bytes) { ((VirtUp *)me)->done(status, bytes); }
void VirtUp::done(IOReturn status, uint32_t bytes)
{
	IOLockLock(lock);
	evtStatus = status;
	evtLen = bytes;
	posted = false;
	arrived = true;
	IOLockWakeup(lock, &arrived, false);
	IOLockUnlock(lock);
}
/* the read stays posted over a timeout: one that is taken back may take an event with it */
static int event(void *c, uint8_t *buf, uint32_t size, uint32_t ms)
{
	auto *me = (VirtUp *)c;
	uint64_t end;
	at(&end, ms);
	IOLockLock(me->lock);
	if (!me->posted && !me->arrived && !me->stopped) {
		IOUSBHostCompletion done = { me, eventDone, nullptr };
		me->posted = true;
		IOLockUnlock(me->lock);         /* the completion may come before io() is back */
		IOReturn r = me->evt->io(me->evtBuf, me->evtMax, &done, 0);
		IOLockLock(me->lock);
		if (r != kIOReturnSuccess) {
			me->posted = false;
			IOLockUnlock(me->lock);
			return -1;
		}
	}
	while (!me->arrived && !me->stopped)
		if (IOLockSleepDeadline(me->lock, &me->arrived, end, THREAD_UNINT) == THREAD_TIMED_OUT)
			break;
	int n = me->stopped ? -1 : BTFW_TIMEOUT;
	if (me->arrived) {
		me->arrived = false;
		n = me->evtStatus != kIOReturnSuccess || me->evtLen > size || me->evtLen > me->evtMax ? -1 : (int)me->evtLen;
		if (n > 0)
			memcpy(buf, me->evtBuf->getBytesNoCopy(), (size_t)n);
	}
	IOLockUnlock(me->lock);
	return n;
}
static int bulkOut(void *c, const uint8_t *d, uint32_t n, uint32_t ms)
{
	auto *me = (VirtUp *)c;
	uint32_t done = 0;
	if (n > kIo || me->stopped)
		return -1;
	memcpy(me->ioBuf->getBytesNoCopy(), d, n);
	return me->out->io(me->ioBuf, n, done, ms) == kIOReturnSuccess ? (int)done : -1;
}
static int bulkIn(void *c, uint8_t *buf, uint32_t size, uint32_t ms)
{
	auto *me = (VirtUp *)c;
	uint32_t done = 0;
	if (me->stopped)
		return -1;
	/* whole packets, or an answer longer than asked for would be an error on the bus */
	IOReturn r = me->in->io(me->ioBuf, kIn, done, ms);
	if (r != kIOReturnSuccess || done > size || done > kIn)
		return timedOut(r) ? BTFW_TIMEOUT : -1;
	memcpy(buf, me->ioBuf->getBytesNoCopy(), done);
	return (int)done;
}
const struct btfw_ops VirtUp::ops = { control, event, bulkOut, bulkIn, setup, [](void *) -> uint64_t { return virtMs(); },
	[](void *, uint32_t ms) { IOSleep(ms); }, [](void *, const char *n) { return anx_fw_pin_index(n) >= 0; },
	[](void *, const char *n, const uint8_t **d, size_t *l) { return anx_fw_get(n, d, l); },
	[](size_t n) -> void * { return IOMallocData(n); }, [](void *p, size_t n) { IOFreeData(p, n); },
	[](void *, const char *t) { LOG("%s", t); } };

bool VirtUp::init()
{
	lock = IOLockAlloc();
	evtBuf = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut, kSmall, PAGE_SIZE);
	ioBuf = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut, kIo, PAGE_SIZE);
	return lock && evtBuf && ioBuf;
}
void VirtUp::free()
{
	OSSafeReleaseNULL(evtBuf);
	OSSafeReleaseNULL(ioBuf);
	if (lock) { IOLockFree(lock); lock = nullptr; }
}
void VirtUp::stop()
{
	IOLockLock(lock);
	stopped = true;
	IOLockWakeup(lock, &arrived, false);
	IOLockUnlock(lock);
}
bool VirtUp::files()
{
	return btfw_files_there(&core);
}
enum btv_up VirtUp::go(IOUSBHostInterface *i, IOUSBHostPipe *e, IOUSBHostPipe *ip, IOUSBHostPipe *o, uint16_t max,
    struct btv_past *past, enum btfw_maker maker, uint16_t product, uint16_t release)
{
	itf = i; evt = e; in = ip; out = o; evtMax = max;
	enum btv_up r = max > kSmall ? BTV_UP_FAILED : btv_bring_up(&core, past, &ops, this, maker, product, release);
	IOLockLock(lock);
	while (posted) {
		uint64_t end;
		IOLockUnlock(lock);
		evt->abort(IOUSBHostIOSource::kAbortSynchronous);
		IOLockLock(lock);
		at(&end, 100);
		if (posted)
			IOLockSleepDeadline(lock, &arrived, end, THREAD_UNINT);
	}
	arrived = false;
	IOLockUnlock(lock);
	return r;
}
