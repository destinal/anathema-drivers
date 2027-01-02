/* SPDX-License-Identifier: MIT */
// The display's twins (twin_table.h has the rules) between WindowServer's connection, AnathemaFB's frames and amdgpu. Included by
// AnathemaRadeon.cpp after gate_enter; tests/twins_test.cpp runs these very lines on the host.
//
// Two locks. twinLock: the table alone, never held over a call into amdgpu, so WindowServer's question for each picture waits for no
// copy. presentLock is held over every copy: a buffer leaves the table's dead list only under both, so none goes while it is copied.
// Order: a connection's gate, presentLock, twinLock.
#include "twin_table.h"

static struct twin_table twinTable;
static IOLock *twinLock;
static bool twinsOn;

enum { TWINS_SCREEN = 1, TWINS_SLEEP = 2 };	// twin_forget, twin_lit: who says there is nothing to see

static uint64_t
twins_now()
{
	uint64_t t, ns;

	clock_get_uptime(&t);
	absolutetime_to_nanoseconds(t, &ns);
	return ns;
}

// before anybody can ask. Off unless radeontwin=1: there is no lock then, and every call from outside ends before it touches the table
static void
twins_start()
{
	uint32_t on = 0;

	PE_parse_boot_argn("radeontwin", &on, sizeof(on));
	if (on != 1)
		return;
	twinLock = IOLockAlloc();
	twinsOn = twinLock != NULL;
}

// a program's thread only: it may wait for the PC to wake, AnathemaFB's may not
static void
twins_drain()
{
	for (;;) {
		gate_call c = {};

		IOLockLock(presentLock);
		IOLockLock(twinLock);
		c.cookie = twin_dead(&twinTable);
		IOLockUnlock(twinLock);
		IOLockUnlock(presentLock);
		if (c.cookie == NULL)
			return;
		c.what = gate_call::TWIN_PUT;
		gate_enter(&c);		// fails only when the gate is dead: then nothing is let go of any more
	}
}

static uint32_t
twins_state(const void *owner, uint32_t sid)
{
	IOLockLock(twinLock);
	const uint32_t r = presentDead ? 0 : twin_state(&twinTable, owner, sid, twins_now());
	IOLockUnlock(twinLock);
	return r;
}

// client: the connection's cookie. The address is looked for in this program's connections alone
static uint32_t
twins_set(const void *owner, void *client, uint32_t sid, uint64_t va, uint64_t size, uint32_t row)
{
	gate_call c = {};
	int r;

	twins_drain();
	if (!(twins_state(owner, sid) & TWIN_SHOWN))
		return 0;
	c.what = gate_call::TWIN_GET;
	c.data = client;
	c.addr = va;
	c.size = size;
	c.row = row;
	r = gate_enter(&c);
	static unsigned said;
	if (r != 0) {
		if (said++ < 8)
			IOLog("AnathemaRadeon: twin: surface %u: a buffer of %llu bytes, %u a row, is not taken: %d\n", sid, size, row, r);
		return twins_state(owner, sid);
	}
	void *const twin = c.cookie;
	IOLockLock(twinLock);
	r = twin_set(&twinTable, owner, sid, size, row, twin, twins_now());
	IOLockUnlock(twinLock);
	if (r != TWIN_OK) {
		c = {};
		c.what = gate_call::TWIN_PUT;
		c.cookie = twin;
		gate_enter(&c);
	} else if (said++ < 8)
		IOLog("AnathemaRadeon: twin: surface %u is shown from the chip's own memory\n", sid);
	twins_drain();
	return twins_state(owner, sid);
}

static void
twins_clear(const void *owner, uint32_t sid)
{
	IOLockLock(twinLock);
	twin_clear(&twinTable, owner, sid);
	IOLockUnlock(twinLock);
	twins_drain();
}

// before the connection closes, which may be because its program died
static void
twins_gone(const void *owner)
{
	if (twinLock == NULL || presentLock == NULL)
		return;
	IOLockLock(twinLock);
	twin_gone(&twinTable, owner);
	IOLockUnlock(twinLock);
	twins_drain();
}

static void
twins_dark(int who, bool dark)
{
	if (twinLock == NULL)
		return;
	IOLockLock(twinLock);
	if (dark)
		twin_forget(&twinTable, who);
	else
		twin_lit(&twinTable, who);
	IOLockUnlock(twinLock);
}

// The processor is about to copy this surface's pages. True: they are old, don't
static bool
twins_missed(uint32_t sid)
{
	if (twinLock == NULL)
		return false;
	IOLockLock(twinLock);
	const bool r = twin_missed(&twinTable, sid);
	IOLockUnlock(twinLock);
	return r;
}

// presentLock held. A frame of a surface: true when it has a twin, *out says what became of it. ESTALE: nothing to show this time
static bool
twins_present(uint32_t sid, uint32_t row, uint32_t w, uint32_t h, uint64_t to, int *out)
{
	gate_call c = {};

	if (!twinsOn)
		return false;
	IOLockLock(twinLock);
	const int have = twin_frame(&twinTable, sid, row, h, 1, twins_now(), &c.cookie);
	IOLockUnlock(twinLock);
	if (have == TWIN_NONE)
		return false;
	*out = ESTALE;
	if (have == TWIN_STALE)
		return true;
	c.what = gate_call::TWIN_COPY;
	c.row = row;
	c.w = w;
	c.h = h;
	c.addr = to;
	*out = gate_enter(&c);
	if (*out != 0) {
		IOLockLock(twinLock);
		twin_failed(&twinTable, sid);
		IOLockUnlock(twinLock);
		static unsigned said;
		if (said++ < 32)
			IOLog("AnathemaRadeon: twin: surface %u: not copied: %d\n", sid, *out);
		// this picture can't be had; the copy engine itself is fine
		if (*out == EBUSY || *out == ENOMEM || *out == ENXIO || *out == EINVAL)
			*out = ESTALE;
	}
	return true;
}
