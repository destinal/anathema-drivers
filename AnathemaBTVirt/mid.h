// SPDX-License-Identifier: MIT
// mid.h: the one lock of btv.h and everything that hangs on it. Order of the locks: this one, then the device's or the real adapter's.
#pragma once
#include "virt.h"
#include "btv.h"
#include "btgone.h"
#include "../AnathemaBTFirmware/btway.h"
struct btv_past;
class AnathemaBTVReal;

struct Middle : VirtBack {
	bool up(IOService *owner);              /* AnathemaBTVirt starts */
	void down();
	/* from macOS */
	void open() override;
	void close() override;
	void command(const uint8_t *p, uint32_t len) override { host(BTV_COMMAND, p, len); }
	void acl(const uint8_t *p, uint32_t len) override { host(BTV_ACL, p, len); }
	void sco(const uint8_t *p, uint32_t len) override { host(BTV_SCO, p, len); }
	void alt(uint8_t alt) override;
	/* from the real adapter: one at a time */
	bool take(AnathemaBTVReal *r);          /* false: there is one already, or we are off */
	void ready(AnathemaBTVReal *r, uint16_t vendor, uint16_t product);
	void chip(AnathemaBTVReal *r, int kind, const uint8_t *p, uint32_t len);
	void lost(AnathemaBTVReal *r);
	void drop(AnathemaBTVReal *r);
	uint32_t pause();                       /* ms to wait before the next reset of an adapter: longer each time, 0 again after a quiet minute */
	void sleep(bool down);
	struct btv_past *past(uint32_t place, uint32_t ids);    /* of the adapter there; only the one that take() let in asks */
	void host(int kind, const uint8_t *p, uint32_t len);
	void tick();
	void speak();                           /* under lock */
	void arm();                             /* under lock */
	void show();
	bool hide(bool room);                   /* on `shower`: true: our device is on its way out. room: for a plain adapter */
	enum btway_next way();                  /* on `shower` */
	void nameBack(uint64_t ms);
	IOLock *lock;
	struct btv *v;
	thread_call_t ticker, shower;
	IOService *owner;
	AnathemaBTVDevice *dev;
	AnathemaBTVReal *real;
	uint8_t look;                           /* of our device, as virtMaker() */
	bool on, there, named;                  /* named: our device carries another name for now */
	bool held;                              /* by the service, now */
	uint64_t openedAt;                      /* by the service, the first time */
	struct btgone gone;
	struct btway ways;                      /* `automatic`: ours or a plain one */
	enum btway_mode mode;
	bool stick;                             /* the boot argument anbtstick=1: one that works without us comes first */
	uint64_t lookAt;                        /* not with every packet */
	bool waits;                             /* an adapter that take() turned away, or a dead one put aside. `automatic` only */
	IONotifier *power;
	uint64_t lastReset;
	uint32_t resets;
	uint32_t pastPlace, pastIds; uint8_t pastRoom[2];
	uint8_t setting;                        /* of the sound interface, as macOS wants it */
	bool wide;                              /* such a call is going on */
	uint64_t wideTime;                      /* processor time of its sound, everything up to USB included */
	uint8_t wideSetting, said;              /* what the real adapter wants for a call in 16 kHz (0: it can't); what it was told last */
};
extern Middle gMid;
enum btway_mode virtMode();             /* the boot argument anbtvirt */
uint8_t virtMaker();                    /* anbtlook: the look with which the service advertises, see btvLooks; the chip's revision, 0: the plain look */
void virtBoard(IOUSBHostDevice *d);     /* as soon as a real adapter is there: the service asks once, when it starts */
bool bluetoothFirst(IOUSBHostDevice *d); /* its first interface is a Bluetooth controller's */
