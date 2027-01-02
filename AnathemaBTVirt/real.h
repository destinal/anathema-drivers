// SPDX-License-Identifier: MIT
// real.h: the client of the adapter that is really there. Five threads: one for each way in or out with one transfer at a time, one for sound;
// a sixth opens the adapter and gives it back when the others are through.
#pragma once
#include "up.h"

class AnathemaBTVReal : public IOService {
	OSDeclareDefaultStructors(AnathemaBTVReal)
public:
	IOService *probe(IOService *p, SInt32 *score) override;
	bool start(IOService *p) override;
	bool willTerminate(IOService *p, IOOptionBits o) override;
	void stop(IOService *p) override;
	void free() override;
	/* from Middle, under its lock: these only put things in a queue */
	void send(int kind, const uint8_t *p, uint32_t len);
	void restart();
	void sound(uint8_t alt);
	uint8_t wide(uint8_t *bytes);           /* the setting for a call in 16 kHz, see btv_voice_setting() */
	/* from the system, not under any lock of ours: ends all traffic before a sleep (waits for it, at most 2 s), starts it after one */
	void sleep(bool down);
private:
	bool open();
	enum btv_up up();                       /* brings its firmware in where it needs one, waits for the files */
	void hide(bool on);                     /* Apple's service takes any adapter it knows: ours must be the only one it sees */
	void end();
	bool round();
	void wait(void *what, uint32_t ms);     /* under lock */
	bool run(void (*f)(void *, wait_result_t));
	void left();
	void life();
	void reader(IOUSBHostPipe *p, int kind, uint32_t size);
	void writer(int kind);
	void bad(const char *what, IOReturn r);
	void speaker();
	void soundRun(IOUSBHostPipe *in, IOUSBHostPipe *out, uint8_t alt);
	IOUSBHostDevice *dev; IOUSBHostInterface *itf, *itfs;   /* itfs: sound, may be missing */
	IOUSBHostPipe *evt, *in, *out;
	IOLock *lock;
	VirtUp loader;
	VirtFifo cmds, acls, scos;
	unsigned threads;                       /* without the one of life() */
	bool alive, devOpen, itfOpen, itfsOpen;
	bool gone;                              /* the threads of this round end */
	bool over;                              /* the adapter left, or we are to go */
	bool reset, asleep, paused, resting;    /* paused: this round ended for a sleep; resting: no transfer is under way */
	uint8_t want;                           /* sound setting */
	bool hidden;
	int maker;                              /* enum btfw_maker, -1: needs nothing from us */
	uint16_t vendor, product, bcd, evtMax;
	uint32_t place;                         /* locationID */
};
