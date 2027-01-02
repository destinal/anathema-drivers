// SPDX-License-Identifier: MIT
// virt.h: the Bluetooth adapter macOS sees. Three classes of ours on the published headers of IOUSBHostFamily: device, interface and
// pipe answer everything themselves, there is no USB controller behind them. The parts of Apple's classes that would talk to one are
// never reached: every public function is overridden here, and init/start/free go to IOService and OSObject directly.
#pragma once
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/c++/OSSet.h>
/* RootDomain.h (pulled in by IOUSBHostDevice.h) uses these without declaring them in this SDK; as in AnathemaAXEN */
typedef uint64_t IOPMDriverAssertionID;
typedef uint64_t IOPMDriverAssertionType;
typedef uint32_t IOPMDriverAssertionLevel;
#include <IOKit/usb/IOUSBHostDevice.h>
#include <IOKit/usb/IOUSBHostInterface.h>
#include <IOKit/usb/IOUSBHostPipe.h>
#include "usbtypes.h"
#include "btsound.h"
#define LOG(f, a...) IOLog("AnathemaBTVirt: " f "\n", ##a)
extern const struct BtvLook *gLook;     /* what our device says it is */

class AnathemaBTVDevice; class AnathemaBTVInterface; class AnathemaBTVPipe;

static inline uint64_t virtMs() { uint64_t t; clock_get_uptime(&t); absolutetime_to_nanoseconds(t, &t); return t / 1000000; }

/* one transfer macOS waits for */
struct VirtIo {
	VirtIo *next;
	AnathemaBTVPipe *pipe;                  /* retained; nullptr: a control request */
	IOMemoryDescriptor *md;                 /* retained and prepared, may be nullptr */
	uint32_t len, done;
	IOReturn status;
	uint64_t due;                           /* ms: ends then (time limit; sound: when its last frame is over). 0: no limit */
	IOUSBHostCompletion c;
	IOUSBHostBundledCompletion b;
	IOUSBHostIsochronousFrame *frames; IOUSBHostIsochronousCompletion fc;
	IOUSBHostIsochronousTransaction *trans; IOUSBHostIsochronousTransactionCompletion tc;
	uint32_t count;                         /* frames or transactions, 0: not sound */
};

/* packets on their way to macOS: [length 2][bytes], in a ring */
struct VirtFifo {
	uint8_t *b; uint32_t size, r, n, packets, off;  /* off: how much of the first packet is read */
	bool put(const uint8_t *p, uint32_t len);
	uint32_t get(uint8_t *p, uint32_t len, bool *more);     /* of ONE packet; more: some of it is left */
	void clear() { r = n = packets = off = 0; }
};

/* what stands behind the device: pass-through or translation */
struct VirtBack {
	virtual void open() = 0;                /* the service has our device */
	virtual void close() = 0;
	virtual void command(const uint8_t *p, uint32_t len) = 0;
	virtual void acl(const uint8_t *p, uint32_t len) = 0;
	virtual void sco(const uint8_t *p, uint32_t len) = 0;
	virtual void alt(uint8_t alt) = 0;
};

class AnathemaBTVPipe : public IOUSBHostPipe {
	OSDeclareDefaultStructors(AnathemaBTVPipe)
public:
	static AnathemaBTVPipe *make(AnathemaBTVDevice *d, AnathemaBTVInterface *i, const uint8_t *ep);
	void free() override;
	IOReturn abort(IOOptionBits o, IOReturn e, IOService *c) override;
	tState getState() override;
	IOUSBHostDevice *getDevice() const override;
	const StandardUSB::EndpointDescriptor *getEndpointDescriptor(tGetEndpointDescriptorOptions t) override;
	const StandardUSB::SuperSpeedEndpointCompanionDescriptor *getSuperSpeedEndpointCompanionDescriptor(tGetEndpointDescriptorOptions t) override;
	IOReturn adjustPipe(const StandardUSB::EndpointDescriptor *e, const StandardUSB::SuperSpeedEndpointCompanionDescriptor *c) override;
	IOReturn adjustPipe(StandardUSBDescriptors *d) override;
	IOReturn getDescriptors(StandardUSBDescriptors *d, tGetEndpointDescriptorOptions t) override;
	IOReturn setIdlePolicy(uint32_t ms) override;
	uint32_t getIdlePolicy() override;
	IOReturn clearStall(bool withRequest) override;
	IOReturn controlRequest(IOService *c, StandardUSB::DeviceRequest &r, void *b, IOUSBHostCompletion *d, uint32_t ms) override;
	IOReturn controlRequest(IOService *c, StandardUSB::DeviceRequest &r, IOMemoryDescriptor *b, IOUSBHostCompletion *d, uint32_t ms) override;
	IOReturn controlRequest(IOService *c, StandardUSB::DeviceRequest &r, void *b, uint32_t &n, uint32_t ms) override;
	IOReturn controlRequest(IOService *c, StandardUSB::DeviceRequest &r, IOMemoryDescriptor *b, uint32_t &n, uint32_t ms) override;
	IOReturn io(IOMemoryDescriptor *b, uint32_t len, IOUSBHostCompletion *c, uint32_t ms) override;
	IOReturn io(IOMemoryDescriptor *b, uint32_t len, uint32_t &n, uint32_t ms) override;
	IOReturn io(IOMemoryDescriptor *b, uint32_t len, IOUSBHostBundledCompletion *c, uint32_t ms) override;
	IOReturn io(IOMemoryDescriptor *b, IOUSBHostIsochronousFrame *f, uint32_t n, uint64_t first, IOUSBHostIsochronousCompletion *c) override;
	IOReturn io(IOMemoryDescriptor *b, IOUSBHostIsochronousTransaction *t, uint32_t n, uint64_t first, IOOptionBits o, IOUSBHostIsochronousTransactionCompletion *c) override;
	IOReturn enableStreams() override;
	IOReturn disableStreams() override;
	IOUSBHostStream *copyStream(uint32_t id) override;
	uint8_t getSpeed() const override;
	tUSBHostDeviceAddress getDeviceAddress() const override;

	IOReturn submit(VirtIo *io);
	IOReturn sound(VirtIo *io, uint64_t first);

	AnathemaBTVDevice *dev;                 /* retained */
	const uint8_t *ep;
	bool gone;                              /* another setting was chosen: no transfer any more */
	uint64_t nextFrame;                     /* sound: the first frame not given away yet */
	VirtIo *head, **tail;                   /* waiting, under dev->lock */
};

class AnathemaBTVInterface : public IOUSBHostInterface {
	OSDeclareDefaultStructors(AnathemaBTVInterface)
public:
	static AnathemaBTVInterface *make(AnathemaBTVDevice *d, uint8_t number);
	bool attach(IOService *p) override;
	bool start(IOService *p) override;
	bool terminate(IOOptionBits o) override;
	void stop(IOService *p) override;
	void free() override;
	bool compareProperty(OSDictionary *m, const char *k) override;
	bool compareProperty(OSDictionary *m, const OSString *k) override;
	bool matchPropertyTable(OSDictionary *t, SInt32 *s) override;
	bool matchPropertyTable(OSDictionary *t) override;
	bool open(IOService *c, IOOptionBits o, void *a) override;
	void close(IOService *c, IOOptionBits o) override;
	IOReturn newUserClient(task_t t, void *id, UInt32 type, IOUserClient **h) override;
	IOReturn message(UInt32 t, IOService *p, void *a) override;
	const char *stringFromReturn(IOReturn e) override;
	IOWorkLoop *getWorkLoop() const override;
	IOReturn setIdlePolicy(uint32_t ms) override;
	uint32_t getIdlePolicy() override;
	const StandardUSB::ConfigurationDescriptor *getConfigurationDescriptor() override;
	const StandardUSB::InterfaceDescriptor *getInterfaceDescriptor() override;
	const StandardUSB::StringDescriptor *getStringDescriptor(uint8_t i, uint16_t lang) override;
	IOReturn selectAlternateSetting(uint8_t alt) override;
	IOUSBHostPipe *copyPipe(uint8_t address) override;
	IOReturn deviceRequest(StandardUSB::DeviceRequest &r, void *b, IOUSBHostCompletion *c, uint32_t ms) override;
	IOReturn deviceRequest(StandardUSB::DeviceRequest &r, IOMemoryDescriptor *b, IOUSBHostCompletion *c, uint32_t ms) override;
	IOReturn deviceRequest(StandardUSB::DeviceRequest &r, void *b, uint32_t &n, uint32_t ms) override;
	IOReturn deviceRequest(StandardUSB::DeviceRequest &r, IOMemoryDescriptor *b, uint32_t &n, uint32_t ms) override;
	IOUSBHostDevice *getDevice() const override;
	uint64_t getFrameNumber(AbsoluteTime *t) const override;
	uint32_t getPortStatus() const override;
	IOBufferMemoryDescriptor *createIOBuffer(IOOptionBits o, mach_vm_size_t n) override;
	IOReturn currentMicroframe(uint64_t &f, uint64_t &t) override;
	IOReturn referenceMicroframe(uint64_t &f, uint64_t &t) override;

	void dropPipes();

	AnathemaBTVDevice *dev;                 /* retained */
	uint8_t number;
	const uint8_t *desc;                    /* the setting chosen */
	AnathemaBTVPipe *pipes[3];
};

class AnathemaBTVDevice : public IOUSBHostDevice {
	OSDeclareDefaultStructors(AnathemaBTVDevice)
public:
	static AnathemaBTVDevice *make(VirtBack *back);
	bool attach(IOService *p) override;
	bool start(IOService *p) override;
	void registerService(IOOptionBits o) override;
	bool terminate(IOOptionBits o) override;
	void stop(IOService *p) override;
	void free() override;
	bool compareProperty(OSDictionary *m, const char *k) override;
	bool compareProperty(OSDictionary *m, const OSString *k) override;
	bool matchPropertyTable(OSDictionary *t, SInt32 *s) override;
	bool matchPropertyTable(OSDictionary *t) override;
	IOReturn setProperties(OSObject *p) override;
	bool open(IOService *c, IOOptionBits o, void *a) override;
	bool handleOpen(IOService *c, IOOptionBits o, void *a) override;
	bool handleIsOpen(const IOService *c) const override;
	void close(IOService *c, IOOptionBits o) override;
	void handleClose(IOService *c, IOOptionBits o) override;
	IOReturn newUserClient(task_t t, void *id, UInt32 type, IOUserClient **h) override;
	IOReturn message(UInt32 t, IOService *p, void *a) override;
	const char *stringFromReturn(IOReturn e) override;
	bool setProperty(const OSSymbol *k, OSObject *o) override;
	bool setProperty(const OSString *k, OSObject *o) override;
	bool setProperty(const char *k, OSObject *o) override;
	bool setProperty(const char *k, const char *s) override;
	bool setProperty(const char *k, bool b) override;
	bool setProperty(const char *k, unsigned long long v, unsigned int bits) override;
	bool setProperty(const char *k, void *b, unsigned int n) override;
	IOWorkLoop *getWorkLoop() const override;
	/* power: ours has none, the real adapter's is not macOS' business */
	void registerPowerService() override;
	IOReturn addPowerChild(IOService *c) override;
	IOReturn removePowerChild(IOPowerConnection *c) override;
	IOReturn powerStateWillChangeTo(IOPMPowerFlags f, unsigned long n, IOService *w) override;
	IOReturn setPowerState(unsigned long n, IOService *w) override;
	IOReturn powerStateDidChangeTo(IOPMPowerFlags f, unsigned long n, IOService *w) override;
	unsigned long initialPowerStateForDomainState(IOPMPowerFlags f) override;
	void PMstop() override;
	IOReturn forcePower(tPowerState s, bool clamp, uint32_t ms) override;
	IOReturn allocateDownstreamBusCurrent(uint32_t &w, uint32_t &s) override;
	IOReturn idleAssertion(IOService *c, tIdleAssertion a) override;
	/* descriptors */
	IOReturn cacheDescriptor(const StandardUSB::Descriptor *d, uint16_t len, uint8_t i, uint16_t lang) override;
	const StandardUSB::Descriptor *getDescriptor(uint8_t type, uint16_t &len, uint8_t i, uint16_t lang, tDeviceRequestType t, tDeviceRequestRecipient r) override;
	const StandardUSB::DeviceDescriptor *getDeviceDescriptor() override;
	const StandardUSB::ConfigurationDescriptor *getConfigurationDescriptor(uint8_t i) override;
	const StandardUSB::ConfigurationDescriptor *getConfigurationDescriptorWithValue(uint8_t v) override;
	const StandardUSB::ConfigurationDescriptor *getConfigurationDescriptor() override;
	const StandardUSB::BOSDescriptor *getCapabilityDescriptors() override;
	const StandardUSB::StringDescriptor *getStringDescriptor(uint8_t i, uint16_t lang) override;
	/* configuration, requests */
	IOReturn setConfiguration(uint8_t v, bool match) override;
	IOUSBHostPipe *createPipe(const StandardUSB::EndpointDescriptor *e, const StandardUSB::SuperSpeedEndpointCompanionDescriptor *c, IOUSBHostInterface *i) override;
	IOReturn deviceRequest(IOService *c, StandardUSB::DeviceRequest &r, void *b, IOUSBHostCompletion *d, uint32_t ms) override;
	IOReturn deviceRequest(IOService *c, StandardUSB::DeviceRequest &r, IOMemoryDescriptor *b, IOUSBHostCompletion *d, uint32_t ms) override;
	IOReturn deviceRequest(IOService *c, StandardUSB::DeviceRequest &r, void *b, uint32_t &n, uint32_t ms) override;
	IOReturn deviceRequest(IOService *c, StandardUSB::DeviceRequest &r, IOMemoryDescriptor *b, uint32_t &n, uint32_t ms) override;
	IOReturn abortDeviceRequests(IOService *c, IOOptionBits o, IOReturn e) override;
	tUSBHostDeviceAddress getAddress() const override;
	uint8_t getSpeed() const override;
	uint64_t getFrameNumber(AbsoluteTime *t) override;
	IOReturn reset() override;
	uint32_t getPortStatus() override;
	IOBufferMemoryDescriptor *createIOBuffer(IOOptionBits o, mach_vm_size_t n) override;
	IOReturn getLPMExitLatency(tUSBLinkState l, tUSBLPMExitLatency t, uint32_t &ns) override;
	IOReturn currentMicroframe(uint64_t &f, uint64_t &t) override;
	IOReturn referenceMicroframe(uint64_t &f, uint64_t &t) override;

	/* ours */
	IOReturn answer(StandardUSB::DeviceRequest &r, IOMemoryDescriptor *md, void *raw, uint32_t *n);
	void soundOut(VirtIo *io);
	void soundSum();
	void toHost(uint8_t ep, const uint8_t *p, uint32_t len);        /* a packet for macOS, any thread, never under lock */
	void finish(VirtIo *io);                                        /* at the end of the thread's list */
	void feed(AnathemaBTVPipe *p);                                  /* under lock: gives waiting packets to waiting reads */
	void dropInterfaces();
	void unplug();                          /* like a cable pulled out: every transfer ends now, none starts; terminate() comes after it */
	static void threadEntry(void *me, wait_result_t);
	void thread();

	VirtBack *back;
	IOLock *lock;                           /* pipes, fifos, lists. Nothing of macOS is called under it */
	VirtFifo evt, acl, sco;
	struct btsound got, gave;               /* under lock: what macOS got and gave in this sound setting */
	VirtIo *ready, **readyTail;             /* over, the thread tells their owners */
	bool ending, threadUp, pulled;
	OSSet *sessions; IOService *owner;      /* under IOService's arbitration lock */
	uint8_t config, alt;
	AnathemaBTVInterface *itf[2];
	IOWorkLoop *loop;
	OSData *strings[3];
};
