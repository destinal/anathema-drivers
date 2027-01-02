// SPDX-License-Identifier: MIT
// virt.cpp: the Bluetooth adapter macOS sees (virt.h)
#include "virt.h"
#include <IOKit/IOUserClient.h>
#include <IOKit/IOKitKeys.h>
OSDefineMetaClassAndStructors(AnathemaBTVPipe, IOUSBHostPipe)
OSDefineMetaClassAndStructors(AnathemaBTVInterface, IOUSBHostInterface)
OSDefineMetaClassAndStructors(AnathemaBTVDevice, IOUSBHostDevice)
enum { kFifo = 64 * 1024, kSoundFifo = 8 * 1024, kLongest = 64 * 1024 };

/* ---- packets waiting for macOS ---- */
bool VirtFifo::put(const uint8_t *p, uint32_t len)
{
	if (!b || len > 0xffff || size - n < len + 2)
		return false;
	uint32_t w = (r + n) % size;
	b[w] = len & 255; w = (w + 1) % size;
	b[w] = len >> 8; w = (w + 1) % size;
	uint32_t a = len < size - w ? len : size - w;
	memcpy(b + w, p, a);
	memcpy(b, p + a, len - a);
	n += len + 2;
	packets++;
	return true;
}

uint32_t VirtFifo::get(uint8_t *p, uint32_t want, bool *more)
{
	*more = false;
	if (!packets)
		return 0;
	uint32_t len = b[r] | b[(r + 1) % size] << 8, left = len - off, take = want < left ? want : left, from = (r + 2 + off) % size;
	uint32_t a = take < size - from ? take : size - from;
	memcpy(p, b + from, a);
	memcpy(p + a, b, take - a);
	off += take;
	if (off < len) {
		*more = true;
		return take;
	}
	r = (r + 2 + len) % size;
	n -= len + 2;
	packets--;
	off = 0;
	return take;
}

/* ---- transfers ---- */
static VirtIo *newIo(IOMemoryDescriptor *md, uint32_t len, IOReturn *why)
{
	auto *io = (VirtIo *)IOMallocZero(sizeof(VirtIo));
	*why = kIOReturnNoMemory;
	if (!io)
		return nullptr;
	if (md && (*why = md->prepare()) != kIOReturnSuccess) {
		IOFree(io, sizeof *io);
		return nullptr;
	}
	if (md)
		md->retain();
	io->md = md;
	io->len = len;
	*why = kIOReturnSuccess;
	return io;
}

static void freeIo(VirtIo *io)
{
	if (io->md) {
		io->md->complete();
		io->md->release();
	}
	if (io->pipe)
		io->pipe->release();
	IOFree(io, sizeof *io);
}

/* tells the owner; no lock is held */
static void tell(VirtIo *io)
{
	/* the buffer is macOS' again before the owner hears of it */
	if (io->md) {
		io->md->complete();
		io->md->release();
		io->md = nullptr;
	}
	if (io->c.action)
		io->c.action(io->c.owner, io->c.parameter, io->status, io->done);
	if (io->fc.action)
		io->fc.action(io->fc.owner, io->fc.parameter, io->status, io->frames);
	if (io->tc.action)
		io->tc.action(io->tc.owner, io->tc.parameter, io->status, io->trans);
	freeIo(io);
}

/* one call with one transfer in it */
static void tellBundled(VirtIo *io)
{
	IOMemoryDescriptor *md = io->md;
	void *par = io->b.parameter;
	md->complete();
	io->md = nullptr;
	io->b.action(io->b.owner, 1, &md, &par, &io->status, &io->done);
	md->release();
	freeIo(io);
}
static void tellAny(VirtIo *io) { if (io->b.action && io->md) tellBundled(io); else tell(io); }

struct Waits { IOLock *l; bool over; IOReturn status; uint32_t n; };
static void wakes(void *o, void *, IOReturn s, uint32_t n)
{
	auto *w = (Waits *)o;
	IOLockLock(w->l);
	w->over = true;
	w->status = s;
	w->n = n;
	IOLockWakeup(w->l, w, true);
	IOLockUnlock(w->l);
}

/* ---- pipe ---- */
AnathemaBTVPipe *AnathemaBTVPipe::make(AnathemaBTVDevice *d, AnathemaBTVInterface *i, const uint8_t *ep)
{
	auto *p = new AnathemaBTVPipe;
	if (!p || !p->OSObject::init()) {
		OSSafeReleaseNULL(p);
		return nullptr;
	}
	d->retain();                    /* a client may keep a pipe longer than anything else lives */
	p->dev = d;
	p->ep = ep;
	p->tail = &p->head;
	p->_device = d;
	p->_interface = i;
	p->_descriptor = (const StandardUSB::EndpointDescriptor *)ep;
	return p;
}
void AnathemaBTVPipe::free() { OSSafeReleaseNULL(dev); OSObject::free(); }

IOReturn AnathemaBTVPipe::abort(IOOptionBits, IOReturn e, IOService *)
{
	IOLockLock(dev->lock);
	VirtIo *l = head;
	head = nullptr;
	tail = &head;
	nextFrame = 0;
	IOLockUnlock(dev->lock);
	/* here and not by our thread: whoever aborts may hold what the thread would wait for, and may count on it being over */
	while (VirtIo *io = l) {
		l = io->next;
		io->status = e;
		io->done = 0;
		tellAny(io);
	}
	return kIOReturnSuccess;
}
IOUSBHostIOSource::tState AnathemaBTVPipe::getState() { return gone ? kStateInactive : kStateReady; }
IOUSBHostDevice *AnathemaBTVPipe::getDevice() const { return dev; }
const StandardUSB::EndpointDescriptor *AnathemaBTVPipe::getEndpointDescriptor(tGetEndpointDescriptorOptions) { return (const StandardUSB::EndpointDescriptor *)ep; }
const StandardUSB::SuperSpeedEndpointCompanionDescriptor *AnathemaBTVPipe::getSuperSpeedEndpointCompanionDescriptor(tGetEndpointDescriptorOptions) { return nullptr; }
IOReturn AnathemaBTVPipe::adjustPipe(const StandardUSB::EndpointDescriptor *, const StandardUSB::SuperSpeedEndpointCompanionDescriptor *) { return kIOReturnSuccess; }
IOReturn AnathemaBTVPipe::adjustPipe(StandardUSBDescriptors *) { return kIOReturnSuccess; }
IOReturn AnathemaBTVPipe::getDescriptors(StandardUSBDescriptors *d, tGetEndpointDescriptorOptions)
{
	if (!d)
		return kIOReturnBadArgument;
	bzero(d, sizeof *d);
	d->bcdUSB = 0x200;
	d->descriptor = (const StandardUSB::EndpointDescriptor *)ep;
	return kIOReturnSuccess;
}
IOReturn AnathemaBTVPipe::setIdlePolicy(uint32_t) { return kIOReturnSuccess; }
uint32_t AnathemaBTVPipe::getIdlePolicy() { return 0; }
IOReturn AnathemaBTVPipe::clearStall(bool) { return abort(0, kIOReturnAborted, nullptr); }
IOReturn AnathemaBTVPipe::controlRequest(IOService *c, StandardUSB::DeviceRequest &r, void *b, IOUSBHostCompletion *d, uint32_t ms) { return dev->deviceRequest(c, r, b, d, ms); }
IOReturn AnathemaBTVPipe::controlRequest(IOService *c, StandardUSB::DeviceRequest &r, IOMemoryDescriptor *b, IOUSBHostCompletion *d, uint32_t ms) { return dev->deviceRequest(c, r, b, d, ms); }
IOReturn AnathemaBTVPipe::controlRequest(IOService *c, StandardUSB::DeviceRequest &r, void *b, uint32_t &n, uint32_t ms) { return dev->deviceRequest(c, r, b, n, ms); }
IOReturn AnathemaBTVPipe::controlRequest(IOService *c, StandardUSB::DeviceRequest &r, IOMemoryDescriptor *b, uint32_t &n, uint32_t ms) { return dev->deviceRequest(c, r, b, n, ms); }
IOReturn AnathemaBTVPipe::enableStreams() { return kIOReturnUnsupported; }
IOReturn AnathemaBTVPipe::disableStreams() { return kIOReturnUnsupported; }
IOUSBHostStream *AnathemaBTVPipe::copyStream(uint32_t) { return nullptr; }
uint8_t AnathemaBTVPipe::getSpeed() const { return kUSBHostConnectionSpeedFull; }
tUSBHostDeviceAddress AnathemaBTVPipe::getDeviceAddress() const { return dev->getAddress(); }

/* takes the transfer over in every case but an error */
IOReturn AnathemaBTVPipe::submit(VirtIo *io)
{
	retain();
	io->pipe = this;
	if (ep[2] == EP_AOUT) {
		auto *b = io->len && io->len <= kLongest ? (uint8_t *)IOMalloc(io->len) : nullptr;
		if (io->len && !b) {
			freeIo(io);
			return kIOReturnNoMemory;
		}
		bool ok = io->md && io->md->readBytes(0, b, io->len) == io->len;
		if (ok && io->len)
			dev->back->acl(b, io->len);
		if (b)
			IOFree(b, io->len);
		io->done = ok ? io->len : 0;
		io->status = ok ? kIOReturnSuccess : kIOReturnNoMemory;
		IOLockLock(dev->lock);
		dev->finish(io);
		IOLockUnlock(dev->lock);
		return kIOReturnSuccess;
	}
	IOLockLock(dev->lock);
	if (gone || dev->ending || dev->pulled) {
		IOLockUnlock(dev->lock);
		freeIo(io);
		return kIOReturnNotReady;
	}
	*tail = io;
	tail = &io->next;
	dev->feed(this);
	IOLockWakeup(dev->lock, &dev->ready, true);     /* its time limit may be the next thing due */
	IOLockUnlock(dev->lock);
	return kIOReturnSuccess;
}

IOReturn AnathemaBTVPipe::io(IOMemoryDescriptor *b, uint32_t len, IOUSBHostCompletion *c, uint32_t ms)
{
	if (!c)
		return kIOReturnBadArgument;
	IOReturn e;
	VirtIo *x = newIo(b, len, &e);
	if (!x)
		return e;
	x->c = *c;
	x->due = ms ? virtMs() + ms : 0;
	return submit(x);
}
IOReturn AnathemaBTVPipe::io(IOMemoryDescriptor *b, uint32_t len, IOUSBHostBundledCompletion *c, uint32_t ms)
{
	if (!c || !b)
		return kIOReturnBadArgument;
	IOReturn e;
	VirtIo *x = newIo(b, len, &e);
	if (!x)
		return e;
	x->b = *c;
	x->due = ms ? virtMs() + ms : 0;
	return submit(x);
}
IOReturn AnathemaBTVPipe::io(IOMemoryDescriptor *b, uint32_t len, uint32_t &n, uint32_t ms)
{
	Waits w = { IOLockAlloc() };
	if (!w.l)
		return kIOReturnNoMemory;
	IOUSBHostCompletion c = { &w, wakes, nullptr };
	IOReturn e = io(b, len, &c, ms);
	if (e == kIOReturnSuccess) {
		IOLockLock(w.l);
		while (!w.over)
			IOLockSleep(w.l, &w, THREAD_UNINT);
		IOLockUnlock(w.l);
		e = w.status;
		n = w.n;
	}
	IOLockFree(w.l);
	return e;
}

/* sound: a list of frames, one each millisecond. It is over when its last one is */
IOReturn AnathemaBTVPipe::sound(VirtIo *io, uint64_t first)
{
	uint64_t now = virtMs();
	retain();
	io->pipe = this;
	IOLockLock(dev->lock);
	if (gone || dev->ending || dev->pulled || !io->md || !io->count) {
		IOLockUnlock(dev->lock);
		freeIo(io);
		return kIOReturnNotReady;
	}
	if (!first)
		first = nextFrame > now ? nextFrame : now + 1;
	if (first + io->count <= now) {
		IOLockUnlock(dev->lock);
		freeIo(io);
		return kIOReturnIsoTooOld;
	}
	nextFrame = first + io->count;
	io->due = nextFrame;
	*tail = io;
	tail = &io->next;
	IOLockWakeup(dev->lock, &dev->ready, true);
	IOLockUnlock(dev->lock);
	return kIOReturnSuccess;
}
IOReturn AnathemaBTVPipe::io(IOMemoryDescriptor *b, IOUSBHostIsochronousFrame *f, uint32_t n, uint64_t first, IOUSBHostIsochronousCompletion *c)
{
	IOReturn e;
	if (!c || !f || (ep[3] & 3) != 1)
		return kIOReturnBadArgument;
	VirtIo *x = newIo(b, 0, &e);
	if (!x)
		return e;
	x->frames = f;
	x->fc = *c;
	x->count = n;
	return sound(x, first);
}
IOReturn AnathemaBTVPipe::io(IOMemoryDescriptor *b, IOUSBHostIsochronousTransaction *t, uint32_t n, uint64_t first, IOOptionBits, IOUSBHostIsochronousTransactionCompletion *c)
{
	IOReturn e;
	if (!c || !t || (ep[3] & 3) != 1)
		return kIOReturnBadArgument;
	VirtIo *x = newIo(b, 0, &e);
	if (!x)
		return e;
	x->trans = t;
	x->tc = *c;
	x->count = n;
	return sound(x, first);
}

/* ---- interface ---- */
static bool wanted(IOService *s, OSDictionary *t, const char *const *keys)
{
	if (t->getObject(kIOClassKey))          /* a driver of the kernel: nobody but the Bluetooth service has any business here */
		return false;
	for (; *keys; keys++)
		if (OSObject *v = t->getObject(*keys)) {
			OSObject *is = s->copyProperty(*keys);
			bool same = is && is->isEqualTo(v);
			OSSafeReleaseNULL(is);
			if (!same)
				return false;
		}
	return true;
}
static const char *const kDeviceKeys[] = { "idVendor", "idProduct", "bcdDevice", "bDeviceClass", "bDeviceSubClass", "bDeviceProtocol", "locationID", nullptr };
static const char *const kInterfaceKeys[] = { "idVendor", "idProduct", "bcdDevice", "bInterfaceClass", "bInterfaceSubClass", "bInterfaceProtocol",
	"bInterfaceNumber", "bConfigurationValue", "locationID", nullptr };
static void num(OSDictionary *d, const char *k, uint64_t v, unsigned bits)
{
	if (OSNumber *n = OSNumber::withNumber(v, bits)) {
		d->setObject(k, n);
		n->release();
	}
}
static void str(OSDictionary *d, const char *k, const char *v)
{
	if (OSString *s = OSString::withCString(v)) {
		d->setObject(k, s);
		s->release();
	}
}
const BtvLook *gLook = &btvLooks[0];    /* set once, before our device is made */
enum { kLocation = 0x7b000000 };        /* a bus number no real controller of a PC gets; the first one is 0x00, 0x01 ... */
static void common(OSDictionary *d)
{
	num(d, "idVendor", gLook->vendor, 16);
	num(d, "idProduct", gLook->product, 16);
	num(d, "bcdDevice", gLook->release, 16);
	num(d, "locationID", kLocation, 32);
	str(d, "USB Product Name", gLook->name);
	str(d, "USB Vendor Name", gLook->maker);
	str(d, "kUSBProductString", gLook->name);
	str(d, "kUSBVendorString", gLook->maker);
}
#include "names.h"

AnathemaBTVInterface *AnathemaBTVInterface::make(AnathemaBTVDevice *d, uint8_t number)
{
	auto *i = new AnathemaBTVInterface;
	OSDictionary *p = OSDictionary::withCapacity(24);
	const uint8_t *b = btvInterface(number, 0);
	if (p) {
		common(p);
		num(p, "bInterfaceNumber", number, 8);
		num(p, "bAlternateSetting", 0, 8);
		num(p, "bNumEndpoints", b[4], 8);
		num(p, "bInterfaceClass", b[5], 8);
		num(p, "bInterfaceSubClass", b[6], 8);
		num(p, "bInterfaceProtocol", b[7], 8);
		num(p, "iInterface", b[8], 8);
		num(p, "bConfigurationValue", 1, 8);
		dressInterface(p);
	}
	if (!i || !p || !i->IOService::init(p)) {
		OSSafeReleaseNULL(i);
		OSSafeReleaseNULL(p);
		return nullptr;
	}
	p->release();
	d->retain();
	i->dev = d;
	i->number = number;
	i->desc = b;
	i->_device = d;                 /* for abortDeviceRequests(), the one function that can't be overridden */
	i->_configurationDescriptor = (const StandardUSB::ConfigurationDescriptor *)btvConfig;
	i->_interfaceDescriptor = (const StandardUSB::InterfaceDescriptor *)b;
	i->_locationID = kLocation;
	i->_workLoop = d->loop;
	i->setName("IOUSBHostInterface");
	return i;
}
bool AnathemaBTVInterface::attach(IOService *p) { return IOService::attach(p); }
bool AnathemaBTVInterface::start(IOService *p) { return IOService::start(p); }
bool AnathemaBTVInterface::terminate(IOOptionBits o) { return IOService::terminate(o); }
void AnathemaBTVInterface::stop(IOService *p) { dropPipes(); IOService::stop(p); }
void AnathemaBTVInterface::free()
{
	_workLoop = nullptr;
	OSSafeReleaseNULL(dev);
	IOService::free();
}
bool AnathemaBTVInterface::compareProperty(OSDictionary *m, const char *k) { return IOService::compareProperty(m, k); }
bool AnathemaBTVInterface::compareProperty(OSDictionary *m, const OSString *k) { return IOService::compareProperty(m, k); }
bool AnathemaBTVInterface::matchPropertyTable(OSDictionary *t, SInt32 *) { return wanted(this, t, kInterfaceKeys); }
bool AnathemaBTVInterface::matchPropertyTable(OSDictionary *t) { return wanted(this, t, kInterfaceKeys); }
bool AnathemaBTVInterface::open(IOService *c, IOOptionBits o, void *a)
{
	bool ok = IOService::open(c, o, a);
	LOG("interface %u open by %s, options %x: %s", number, c->getName(), (unsigned)o, ok ? "yes" : "no");
	if (ok && (o & kOpenOptionsSelectAlternateInterface) && selectAlternateSetting((uint8_t)(uintptr_t)a) != kIOReturnSuccess) {
		IOService::close(c, o);
		return false;
	}
	return ok;
}
void AnathemaBTVInterface::close(IOService *c, IOOptionBits o)
{
	for (AnathemaBTVPipe *p : pipes)
		if (p)
			p->abort(IOUSBHostIOSource::kAbortSynchronous, kIOReturnAborted, c);
	IOService::close(c, o);
}
IOReturn AnathemaBTVInterface::newUserClient(task_t t, void *id, UInt32 type, IOUserClient **h) { return IOService::newUserClient(t, id, type, h); }
IOReturn AnathemaBTVInterface::message(UInt32 t, IOService *p, void *a) { return IOService::message(t, p, a); }
const char *AnathemaBTVInterface::stringFromReturn(IOReturn e) { return IOService::stringFromReturn(e); }
IOWorkLoop *AnathemaBTVInterface::getWorkLoop() const { return dev->loop; }
IOReturn AnathemaBTVInterface::setIdlePolicy(uint32_t) { return kIOReturnSuccess; }
uint32_t AnathemaBTVInterface::getIdlePolicy() { return 0; }
const StandardUSB::ConfigurationDescriptor *AnathemaBTVInterface::getConfigurationDescriptor() { return (const StandardUSB::ConfigurationDescriptor *)btvConfig; }
const StandardUSB::InterfaceDescriptor *AnathemaBTVInterface::getInterfaceDescriptor() { return (const StandardUSB::InterfaceDescriptor *)desc; }
const StandardUSB::StringDescriptor *AnathemaBTVInterface::getStringDescriptor(uint8_t i, uint16_t lang) { return dev->getStringDescriptor(i, lang); }

void AnathemaBTVInterface::dropPipes()
{
	AnathemaBTVPipe *old[3];
	IOLockLock(dev->lock);
	for (int i = 0; i < 3; i++) {
		if ((old[i] = pipes[i]))
			old[i]->gone = true;
		pipes[i] = nullptr;
	}
	IOLockUnlock(dev->lock);
	for (AnathemaBTVPipe *p : old)
		if (p) {
			p->abort(IOUSBHostIOSource::kAbortSynchronous, kIOReturnAborted, nullptr);
			p->release();
		}
}
IOReturn AnathemaBTVInterface::selectAlternateSetting(uint8_t alt)
{
	const uint8_t *b = btvInterface(number, alt);
	if (!b)
		return kIOReturnNotFound;
	dropPipes();
	IOLockLock(dev->lock);
	desc = b;
	_interfaceDescriptor = (const StandardUSB::InterfaceDescriptor *)b;
	if (number == 1) {
		if (dev->alt)
			dev->soundSum();
		dev->alt = alt;
		dev->sco.clear();
	}
	IOLockUnlock(dev->lock);
	setProperty("bAlternateSetting", alt, 8);
	setProperty("bNumEndpoints", b[4], 8);
	if (number == 1)
		dev->back->alt(alt);
	messageClients(kUSBHostMessageInterfaceAlternateSetting, (void *)(uintptr_t)alt);
	return kIOReturnSuccess;
}
IOUSBHostPipe *AnathemaBTVInterface::copyPipe(uint8_t address)
{
	AnathemaBTVPipe *p = nullptr, *made = nullptr;
	for (int round = 0; round < 2 && !p; round++) {
		IOLockLock(dev->lock);
		const uint8_t *e = btvEndpoint(desc, address);
		for (AnathemaBTVPipe *&x : pipes)
			if (e && x && x->ep == e)
				p = x;
		for (AnathemaBTVPipe *&x : pipes)
			if (e && !p && !x && made && made->ep == e) {
				p = x = made;
				made = nullptr;
			}
		if (p)
			p->retain();
		IOLockUnlock(dev->lock);
		if (!e)
			break;
		if (!p && !round)
			made = AnathemaBTVPipe::make(dev, this, e);
	}
	OSSafeReleaseNULL(made);
	return p;
}
IOReturn AnathemaBTVInterface::deviceRequest(StandardUSB::DeviceRequest &r, void *b, IOUSBHostCompletion *c, uint32_t ms) { return dev->deviceRequest(this, r, b, c, ms); }
IOReturn AnathemaBTVInterface::deviceRequest(StandardUSB::DeviceRequest &r, IOMemoryDescriptor *b, IOUSBHostCompletion *c, uint32_t ms) { return dev->deviceRequest(this, r, b, c, ms); }
IOReturn AnathemaBTVInterface::deviceRequest(StandardUSB::DeviceRequest &r, void *b, uint32_t &n, uint32_t ms) { return dev->deviceRequest(this, r, b, n, ms); }
IOReturn AnathemaBTVInterface::deviceRequest(StandardUSB::DeviceRequest &r, IOMemoryDescriptor *b, uint32_t &n, uint32_t ms) { return dev->deviceRequest(this, r, b, n, ms); }
IOUSBHostDevice *AnathemaBTVInterface::getDevice() const { return dev; }
uint64_t AnathemaBTVInterface::getFrameNumber(AbsoluteTime *t) const { return dev->getFrameNumber(t); }
uint32_t AnathemaBTVInterface::getPortStatus() const { return dev->getPortStatus(); }
IOBufferMemoryDescriptor *AnathemaBTVInterface::createIOBuffer(IOOptionBits o, mach_vm_size_t n) { return dev->createIOBuffer(o, n); }
IOReturn AnathemaBTVInterface::currentMicroframe(uint64_t &f, uint64_t &t) { return dev->currentMicroframe(f, t); }
IOReturn AnathemaBTVInterface::referenceMicroframe(uint64_t &f, uint64_t &t) { return dev->referenceMicroframe(f, t); }

/* ---- device ---- */
static OSData *stringDescriptor(const char *s)  /* nullptr: the list of languages */
{
	uint8_t b[2 + 2 * 64] = { 0, 3 };
	unsigned n = 2;
	if (!s) {
		b[2] = 0x09;
		b[3] = 0x04;
		n = 4;
	} else
		for (; *s && n + 2 <= sizeof b; n += 2)
			b[n] = *s++;
	b[0] = n;
	return OSData::withBytes(b, n);
}

AnathemaBTVDevice *AnathemaBTVDevice::make(VirtBack *back)
{
	auto *d = new AnathemaBTVDevice;
	OSDictionary *p = OSDictionary::withCapacity(40);
	if (p) {
		common(p);
		num(p, "bcdUSB", 0x200, 16);
		num(p, "bDeviceClass", gLook->device[4], 8);
		num(p, "bDeviceSubClass", gLook->device[5], 8);
		num(p, "bDeviceProtocol", gLook->device[6], 8);
		num(p, "bMaxPacketSize0", gLook->device[7], 8);
		num(p, "iManufacturer", 1, 8);
		num(p, "iProduct", 2, 8);
		num(p, "iSerialNumber", 0, 8);
		num(p, "bNumConfigurations", 1, 8);
		num(p, "USB Address", 1, 16);
		num(p, "Device Speed", kUSBHostConnectionSpeedFull, 8);
		num(p, "sessionID", virtMs() * 1000000, 64);
		dressDevice(p);
	}
	bool ok = d && p && d->IOService::init(p);
	OSSafeReleaseNULL(p);
	if (ok) {
		d->back = back;
		d->lock = IOLockAlloc();
		d->loop = IOWorkLoop::workLoop();
		d->sessions = OSSet::withCapacity(4);
		d->_workLoop = d->loop;
		d->_address = 1;
		d->_speed = kUSBHostConnectionSpeedFull;
		d->_locationID = kLocation;
		d->readyTail = &d->ready;
		d->evt.b = (uint8_t *)IOMalloc(d->evt.size = kFifo);
		d->acl.b = (uint8_t *)IOMalloc(d->acl.size = kFifo);
		d->sco.b = (uint8_t *)IOMalloc(d->sco.size = kSoundFifo);
		d->strings[0] = stringDescriptor(nullptr);
		d->strings[1] = stringDescriptor(gLook->maker);
		d->strings[2] = stringDescriptor(gLook->name);
		ok = d->lock && d->loop && d->sessions && d->evt.b && d->acl.b && d->sco.b && d->strings[0] && d->strings[1] && d->strings[2];
		d->setName(gLook->name);
	}
	if (!ok)
		OSSafeReleaseNULL(d);
	return d;
}
void AnathemaBTVDevice::free()
{
	VirtFifo *all[] = { &evt, &acl, &sco };
	for (VirtFifo *f : all)
		if (f->b)
			IOFree(f->b, f->size);
	for (OSData *&s : strings)
		OSSafeReleaseNULL(s);
	_workLoop = nullptr;
	OSSafeReleaseNULL(loop);
	OSSafeReleaseNULL(sessions);
	if (lock)
		IOLockFree(lock);
	IOService::free();
}
bool AnathemaBTVDevice::attach(IOService *p) { return IOService::attach(p); }
bool AnathemaBTVDevice::start(IOService *p)
{
	if (!IOService::start(p))
		return false;
	thread_t t;
	retain();
	threadUp = true;
	if (kernel_thread_start(threadEntry, this, &t) != KERN_SUCCESS) {
		threadUp = false;
		release();
		return false;
	}
	thread_deallocate(t);
	return true;
}
void AnathemaBTVDevice::registerService(IOOptionBits o) { IOService::registerService(o); }
bool AnathemaBTVDevice::terminate(IOOptionBits o) { return IOService::terminate(o); }
void AnathemaBTVDevice::stop(IOService *p)
{
	IOLockLock(lock);
	ending = true;
	IOLockWakeup(lock, &ready, false);
	while (threadUp)
		IOLockSleep(lock, &threadUp, THREAD_UNINT);
	IOLockUnlock(lock);
	for (AnathemaBTVInterface *&i : itf)
		OSSafeReleaseNULL(i);
	IOService::stop(p);
}
void AnathemaBTVDevice::unplug()
{
	IOLockLock(lock);
	pulled = true;
	IOLockWakeup(lock, &ready, true);
	IOLockUnlock(lock);
}
bool AnathemaBTVDevice::compareProperty(OSDictionary *m, const char *k) { return IOService::compareProperty(m, k); }
bool AnathemaBTVDevice::compareProperty(OSDictionary *m, const OSString *k) { return IOService::compareProperty(m, k); }
bool AnathemaBTVDevice::matchPropertyTable(OSDictionary *t, SInt32 *) { return wanted(this, t, kDeviceKeys); }
bool AnathemaBTVDevice::matchPropertyTable(OSDictionary *t) { return wanted(this, t, kDeviceKeys); }
IOReturn AnathemaBTVDevice::setProperties(OSObject *) { return kIOReturnUnsupported; }
/* IOUSBHostDevice.h: one service owns the device, its interfaces may have sessions beside it; a user client says first that it is there
 * (kUSBHostOpenOptionUserClientSession), which owns nothing, and asks for the device later. All three run under IOService's arbitration lock. */
bool AnathemaBTVDevice::handleOpen(IOService *c, IOOptionBits o, void *)
{
	bool beside = (o & kUSBHostOpenOptionUserClientSession) || OSDynamicCast(IOUSBHostInterface, c);
	if (beside)
		return sessions->setObject(c) || sessions->containsObject(c);
	if (owner && owner != c)
		return false;           /* with kIOServiceSeize IOService has asked the owner to go before it called us */
	owner = c;
	return true;
}
bool AnathemaBTVDevice::handleIsOpen(const IOService *c) const
{
	return c ? owner == c || sessions->containsObject(c) : owner || sessions->getCount();
}
void AnathemaBTVDevice::handleClose(IOService *c, IOOptionBits o)
{
	if (owner == c && !(o & kUSBHostOpenOptionUserClientSession))
		owner = nullptr;
	else
		sessions->removeObject(c);
}
bool AnathemaBTVDevice::open(IOService *c, IOOptionBits o, void *a)
{
	IOService *before = owner;
	bool ok = IOService::open(c, o, a);
	LOG("open by %s, options %x: %s", c->getName(), (unsigned)o, ok ? "yes" : "no");
	if (ok && owner == c && before != c) {
		IOLockLock(lock);
		evt.clear();
		acl.clear();
		sco.clear();
		IOLockUnlock(lock);
		back->open();
	}
	return ok;
}
void AnathemaBTVDevice::close(IOService *c, IOOptionBits o)
{
	bool had = owner == c;
	IOService::close(c, o);
	LOG("close by %s, options %x", c->getName(), (unsigned)o);
	if (had && owner != c)
		back->close();
}
IOReturn AnathemaBTVDevice::newUserClient(task_t t, void *id, UInt32 type, IOUserClient **h) { return IOService::newUserClient(t, id, type, h); }
IOReturn AnathemaBTVDevice::message(UInt32 t, IOService *p, void *a) { return IOService::message(t, p, a); }
const char *AnathemaBTVDevice::stringFromReturn(IOReturn e) { return IOService::stringFromReturn(e); }
bool AnathemaBTVDevice::setProperty(const OSSymbol *k, OSObject *o) { return IORegistryEntry::setProperty(k, o); }
bool AnathemaBTVDevice::setProperty(const OSString *k, OSObject *o) { return IORegistryEntry::setProperty(k, o); }
bool AnathemaBTVDevice::setProperty(const char *k, OSObject *o) { return IORegistryEntry::setProperty(k, o); }
bool AnathemaBTVDevice::setProperty(const char *k, const char *s) { return IORegistryEntry::setProperty(k, s); }
bool AnathemaBTVDevice::setProperty(const char *k, bool b) { return IORegistryEntry::setProperty(k, b); }
bool AnathemaBTVDevice::setProperty(const char *k, unsigned long long v, unsigned int bits) { return IORegistryEntry::setProperty(k, v, bits); }
bool AnathemaBTVDevice::setProperty(const char *k, void *b, unsigned int n) { return IORegistryEntry::setProperty(k, b, n); }
IOWorkLoop *AnathemaBTVDevice::getWorkLoop() const { return loop; }

void AnathemaBTVDevice::registerPowerService() {}
IOReturn AnathemaBTVDevice::addPowerChild(IOService *) { return kIOReturnUnsupported; }
IOReturn AnathemaBTVDevice::removePowerChild(IOPowerConnection *) { return kIOReturnUnsupported; }
IOReturn AnathemaBTVDevice::powerStateWillChangeTo(IOPMPowerFlags, unsigned long, IOService *) { return kIOPMAckImplied; }
IOReturn AnathemaBTVDevice::setPowerState(unsigned long, IOService *) { return kIOPMAckImplied; }
IOReturn AnathemaBTVDevice::powerStateDidChangeTo(IOPMPowerFlags, unsigned long, IOService *) { return kIOPMAckImplied; }
unsigned long AnathemaBTVDevice::initialPowerStateForDomainState(IOPMPowerFlags) { return kPowerStateOn; }
void AnathemaBTVDevice::PMstop() { IOService::PMstop(); }
IOReturn AnathemaBTVDevice::forcePower(tPowerState, bool, uint32_t) { return kIOReturnSuccess; }
IOReturn AnathemaBTVDevice::allocateDownstreamBusCurrent(uint32_t &, uint32_t &) { return kIOReturnUnsupported; }
IOReturn AnathemaBTVDevice::idleAssertion(IOService *, tIdleAssertion) { return kIOReturnSuccess; }

IOReturn AnathemaBTVDevice::cacheDescriptor(const StandardUSB::Descriptor *, uint16_t, uint8_t, uint16_t) { return kIOReturnUnsupported; }
const StandardUSB::Descriptor *AnathemaBTVDevice::getDescriptor(uint8_t type, uint16_t &len, uint8_t i, uint16_t, tDeviceRequestType t, tDeviceRequestRecipient)
{
	const uint8_t *b = nullptr;
	uint16_t n = 0;
	if (t == kRequestTypeStandard && type == 1 && !i)
		b = gLook->device, n = sizeof gLook->device;
	else if (t == kRequestTypeStandard && type == 2 && !i)
		b = btvConfig, n = sizeof btvConfig;
	else if (t == kRequestTypeStandard && type == 3 && i < 3)
		b = (const uint8_t *)strings[i]->getBytesNoCopy(), n = strings[i]->getLength();
	if (b)
		len = n;
	return (const StandardUSB::Descriptor *)b;
}
const StandardUSB::DeviceDescriptor *AnathemaBTVDevice::getDeviceDescriptor() { return (const StandardUSB::DeviceDescriptor *)gLook->device; }
const StandardUSB::ConfigurationDescriptor *AnathemaBTVDevice::getConfigurationDescriptor(uint8_t i) { return i ? nullptr : (const StandardUSB::ConfigurationDescriptor *)btvConfig; }
const StandardUSB::ConfigurationDescriptor *AnathemaBTVDevice::getConfigurationDescriptorWithValue(uint8_t v) { return v == 1 ? (const StandardUSB::ConfigurationDescriptor *)btvConfig : nullptr; }
const StandardUSB::ConfigurationDescriptor *AnathemaBTVDevice::getConfigurationDescriptor() { return config ? (const StandardUSB::ConfigurationDescriptor *)btvConfig : nullptr; }
const StandardUSB::BOSDescriptor *AnathemaBTVDevice::getCapabilityDescriptors() { return nullptr; }
const StandardUSB::StringDescriptor *AnathemaBTVDevice::getStringDescriptor(uint8_t i, uint16_t) { return i < 3 ? (const StandardUSB::StringDescriptor *)strings[i]->getBytesNoCopy() : nullptr; }

void AnathemaBTVDevice::dropInterfaces()
{
	for (AnathemaBTVInterface *&i : itf)
		if (AnathemaBTVInterface *x = i) {
			i = nullptr;
			x->terminate(0);
			x->release();
		}
}
IOReturn AnathemaBTVDevice::setConfiguration(uint8_t v, bool)
{
	if (v > 1)
		return kIOReturnNotFound;
	LOG("configuration %u", v);
	if (v == config && (!v || (itf[0] && itf[1] && !itf[0]->isInactive() && !itf[1]->isInactive())))
		return kIOReturnSuccess;
	dropInterfaces();
	config = v;
	setProperty("kUSBCurrentConfiguration", v, 8);
	for (uint8_t i = 0; v && i < 2; i++) {
		AnathemaBTVInterface *x = AnathemaBTVInterface::make(this, i);
		if (!x || !x->attach(this)) {
			OSSafeReleaseNULL(x);
			dropInterfaces();
			config = 0;
			return kIOReturnNoMemory;
		}
		if (!x->start(this)) {
			x->detach(this);
			x->release();
			dropInterfaces();
			config = 0;
			return kIOReturnNoResources;
		}
		itf[i] = x;
		x->registerService(kIOServiceSynchronous);
	}
	return kIOReturnSuccess;
}
IOUSBHostPipe *AnathemaBTVDevice::createPipe(const StandardUSB::EndpointDescriptor *, const StandardUSB::SuperSpeedEndpointCompanionDescriptor *, IOUSBHostInterface *) { return nullptr; }

/* control requests: the adapter's own, and the one that carries a Bluetooth command (Core specification, volume 4, part B, 2.2.2) */
IOReturn AnathemaBTVDevice::answer(StandardUSB::DeviceRequest &r, IOMemoryDescriptor *md, void *raw, uint32_t *n)
{
	uint8_t small[260];
	const uint8_t *b = nullptr;
	uint32_t len = 0;
	*n = 0;
	if (pulled)
		return kIOReturnNotResponding;
	switch (r.bmRequestType) {
	case 0x20:                                      /* class, device: HCI command */
	case 0x21:                                      /* the same to interface 0, for adapters with more functions */
		if (r.wLength < 3 || r.wLength > sizeof small)
			return kUSBHostReturnPipeStalled;
		if (raw)
			memcpy(small, raw, r.wLength);
		else if (!md || md->readBytes(0, small, r.wLength) != r.wLength)
			return kIOReturnNoMemory;
		back->command(small, r.wLength);
		*n = r.wLength;
		return kIOReturnSuccess;
	case 0x80:
		if (r.bRequest == 6) {
			uint16_t have = 0;
			b = (const uint8_t *)getDescriptor(r.wValue >> 8, have, r.wValue & 255, r.wIndex, kRequestTypeStandard, kRequestRecipientDevice);
			len = have;
		} else if (r.bRequest == 8)
			b = &config, len = 1;
		else if (r.bRequest == 0)
			bzero(small, 2), b = small, len = 2;
		break;
	case 0x81:
		if (r.bRequest == 10)
			small[0] = r.wIndex == 1 ? alt : 0, b = small, len = 1;
		else if (r.bRequest == 0)
			bzero(small, 2), b = small, len = 2;
		break;
	case 0x82:
		if (r.bRequest == 0)
			bzero(small, 2), b = small, len = 2;
		break;
	case 0x00:
		if (r.bRequest == 9)
			return setConfiguration(r.wValue & 255, true);
		if (r.bRequest == 1 || r.bRequest == 3)
			return kIOReturnSuccess;
		break;
	case 0x01:
		if (r.bRequest == 11 && r.wIndex < 2 && itf[r.wIndex])
			return itf[r.wIndex]->selectAlternateSetting(r.wValue & 255);
		break;
	case 0x02:
		if (r.bRequest == 1)
			return kIOReturnSuccess;
		break;
	}
	if (!b) {
		LOG("request %02x %02x value %04x index %04x length %u: refused", r.bmRequestType, r.bRequest, r.wValue, r.wIndex, r.wLength);
		return kUSBHostReturnPipeStalled;
	}
	if (len > r.wLength)
		len = r.wLength;
	if (raw)
		memcpy(raw, b, len);
	else if (len && (!md || md->writeBytes(0, b, len) != len))
		return kIOReturnNoMemory;
	*n = len;
	return kIOReturnSuccess;
}
IOReturn AnathemaBTVDevice::deviceRequest(IOService *, StandardUSB::DeviceRequest &r, void *b, uint32_t &n, uint32_t) { return answer(r, nullptr, b, &n); }
IOReturn AnathemaBTVDevice::deviceRequest(IOService *, StandardUSB::DeviceRequest &r, IOMemoryDescriptor *b, uint32_t &n, uint32_t)
{
	IOReturn e = b ? b->prepare() : kIOReturnSuccess;
	if (e != kIOReturnSuccess)
		return e;
	e = answer(r, b, nullptr, &n);
	if (b)
		b->complete();
	return e;
}
IOReturn AnathemaBTVDevice::deviceRequest(IOService *, StandardUSB::DeviceRequest &r, void *b, IOUSBHostCompletion *c, uint32_t)
{
	IOReturn e;
	VirtIo *io = c ? newIo(nullptr, 0, &e) : nullptr;
	if (!io)
		return c ? e : kIOReturnBadArgument;
	io->c = *c;
	io->status = answer(r, nullptr, b, &io->done);
	IOLockLock(lock);
	finish(io);
	IOLockUnlock(lock);
	return kIOReturnSuccess;
}
IOReturn AnathemaBTVDevice::deviceRequest(IOService *, StandardUSB::DeviceRequest &r, IOMemoryDescriptor *b, IOUSBHostCompletion *c, uint32_t)
{
	IOReturn e;
	VirtIo *io = c ? newIo(b, 0, &e) : nullptr;
	if (!io)
		return c ? e : kIOReturnBadArgument;
	io->c = *c;
	io->status = answer(r, b, nullptr, &io->done);
	IOLockLock(lock);
	finish(io);
	IOLockUnlock(lock);
	return kIOReturnSuccess;
}
IOReturn AnathemaBTVDevice::abortDeviceRequests(IOService *, IOOptionBits, IOReturn) { return kIOReturnSuccess; }
tUSBHostDeviceAddress AnathemaBTVDevice::getAddress() const { return 1; }
uint8_t AnathemaBTVDevice::getSpeed() const { return kUSBHostConnectionSpeedFull; }
uint64_t AnathemaBTVDevice::getFrameNumber(AbsoluteTime *t)
{
	uint64_t f = virtMs();
	if (t)
		nanoseconds_to_absolutetime(f * 1000000, t);
	return f;
}
IOReturn AnathemaBTVDevice::reset() { LOG("reset asked"); return kIOReturnSuccess; }
uint32_t AnathemaBTVDevice::getPortStatus() { return kUSBHostPortStatusConnectedSpeedFull | kUSBHostPortStatusPortTypeInternal; }
IOBufferMemoryDescriptor *AnathemaBTVDevice::createIOBuffer(IOOptionBits o, mach_vm_size_t n) { return IOBufferMemoryDescriptor::withOptions(o, n, page_size); }
IOReturn AnathemaBTVDevice::getLPMExitLatency(tUSBLinkState, tUSBLPMExitLatency, uint32_t &) { return kIOReturnUnsupported; }
IOReturn AnathemaBTVDevice::currentMicroframe(uint64_t &f, uint64_t &t)
{
	AbsoluteTime a;
	f = getFrameNumber(&a) * 8;
	t = a;
	return kIOReturnSuccess;
}
IOReturn AnathemaBTVDevice::referenceMicroframe(uint64_t &f, uint64_t &t) { return currentMicroframe(f, t); }

/* ---- what goes to macOS ---- */
void AnathemaBTVDevice::finish(VirtIo *io)
{
	io->next = nullptr;
	*readyTail = io;
	readyTail = &io->next;
	IOLockWakeup(lock, &ready, true);
}
void AnathemaBTVDevice::feed(AnathemaBTVPipe *p)
{
	VirtFifo *f = p->ep[2] == EP_EVT ? &evt : p->ep[2] == EP_AIN ? &acl : nullptr;
	while (f && f->packets && p->head) {
		VirtIo *io = p->head;
		uint8_t b[256];
		uint32_t at = 0;
		bool more = true, ok = true;
		while (more && at < io->len) {
			uint32_t want = io->len - at < sizeof b ? io->len - at : sizeof b, n = f->get(b, want, &more);
			ok = ok && io->md && io->md->writeBytes(at, b, n) == n;
			at += n;
		}
		io->done = at;
		io->status = ok ? kIOReturnSuccess : kIOReturnNoMemory;
		p->head = io->next;
		if (!p->head)
			p->tail = &p->head;
		finish(io);
	}
}
void AnathemaBTVDevice::toHost(uint8_t address, const uint8_t *p, uint32_t len)
{
	IOLockLock(lock);
	VirtFifo *f = address == EP_EVT ? &evt : address == EP_AIN ? &acl : &sco;
	bool took = f->put(p, len);
	if (f == &sco)
		btsound_put(&got, took, f->n);
	else if (!took)
		LOG("no room for a packet of %u bytes to macOS (endpoint %02x)", len, address);
	AnathemaBTVInterface *i = itf[0];
	for (int k = 0; i && f != &sco && k < 3; k++)
		if (i->pipes[k] && i->pipes[k]->ep[2] == address)
			feed(i->pipes[k]);
	IOLockUnlock(lock);
}

/* Under lock */
void AnathemaBTVDevice::soundSum()
{
	const struct btsound *s[] = { &got, &gave };
	for (int i = 0; i < 2; i++)
		if (s[i]->frames)
			LOG("sound setting %u, macOS %s: %u frames, %u empty, %u bytes; %u gaps, longest %u ms at %u, nothing for the last %u; not asked for %u, at most %u; %u packets lost, %u bytes waiting at most",
			    alt, i ? "gave" : "got", s[i]->frames, s[i]->empty, s[i]->bytes, s[i]->gaps, s[i]->longest, s[i]->at, s[i]->run, s[i]->unasked, s[i]->pause, s[i]->dropped, s[i]->peak);
	bzero(&got, sizeof got);
	bzero(&gave, sizeof gave);
}
/* a list of sound frames whose time is over. Under lock */
static void frames(AnathemaBTVDevice *d, VirtIo *io)
{
	uint32_t at = 0;
	bool in = io->pipe->ep[2] == EP_SIN;
	AbsoluteTime now;
	clock_get_uptime(&now);
	struct btsound *count = in ? &d->got : &d->gave;
	uint64_t first = io->due - io->count;
	for (uint32_t i = 0; i < io->count; i++) {
		uint32_t want = io->frames ? io->frames[i].requestCount : io->trans[i].requestCount, n = 0;
		uint8_t b[64];
		if (io->trans)
			at = io->trans[i].offset;
		for (bool more = true; in && more && n < want; ) {
			uint32_t k = d->sco.get(b, want - n < sizeof b ? want - n : sizeof b, &more);
			io->md->writeBytes(at + n, b, k);
			n += k;
		}
		if (!in)
			n = want;
		if (!d->pulled)
			btsound_frame(count, first + i, n);
		if (io->frames) {
			io->frames[i].status = kIOReturnSuccess;
			io->frames[i].completeCount = n;
			io->frames[i].timeStamp = now;
		} else {
			io->trans[i].status = kIOReturnSuccess;
			io->trans[i].completeCount = n;
			io->trans[i].timeStamp = now;
		}
		at += want;
	}
	io->status = kIOReturnSuccess;
}

/* the sound of a list that is over, on its way to the adapter. No lock is held: the other side answers into ours */
void AnathemaBTVDevice::soundOut(VirtIo *io)
{
	uint32_t at = 0;
	uint8_t b[64];
	for (uint32_t i = 0; i < io->count; i++) {
		uint32_t n = io->frames ? io->frames[i].completeCount : io->trans[i].completeCount;
		if (io->trans)
			at = io->trans[i].offset;
		for (uint32_t k = 0, m; k < n; k += m) {
			m = n - k < sizeof b ? n - k : (uint32_t)sizeof b;
			if (io->md->readBytes(at + k, b, m) != m)
				return;
			back->sco(b, m);
		}
		at += n;
	}
}

void AnathemaBTVDevice::threadEntry(void *me, wait_result_t)
{
	auto *d = (AnathemaBTVDevice *)me;
	d->thread();
	d->release();
	thread_terminate(current_thread());
}
void AnathemaBTVDevice::thread()
{
	IOLockLock(lock);
	for (;;) {
		uint64_t now = virtMs(), next = now + 1000;
		for (AnathemaBTVInterface *i : itf)
			for (int k = 0; i && k < 3; k++) {
				AnathemaBTVPipe *p = i->pipes[k];
				while (p && p->head && (pulled || (p->head->due && p->head->due <= now))) {
					VirtIo *io = p->head;
					p->head = io->next;
					if (!p->head)
						p->tail = &p->head;
					if (io->count)
						frames(this, io);
					else
						io->status = kIOReturnTimeout;
					if (pulled)
						io->status = kIOReturnAborted;
					finish(io);
				}
				if (p && p->head && p->head->due && p->head->due < next)
					next = p->head->due;
			}
		VirtIo *l = ready;
		ready = nullptr;
		readyTail = &ready;
		if (l) {
			IOLockUnlock(lock);
			while (VirtIo *io = l) {
				l = io->next;
				if (io->count && io->md && io->status == kIOReturnSuccess && io->pipe && io->pipe->ep[2] == EP_SOUT)
					soundOut(io);
				tellAny(io);
			}
			IOLockLock(lock);
			continue;
		}
		if (ending)
			break;
		AbsoluteTime until;
		clock_interval_to_deadline((uint32_t)(next - now), kMillisecondScale, &until);
		IOLockSleepDeadline(lock, &ready, until, THREAD_UNINT);
	}
	threadUp = false;
	IOLockWakeup(lock, &threadUp, false);
	IOLockUnlock(lock);
}
