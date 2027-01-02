/* SPDX-License-Identifier: MIT */
// twins.h as it stands, over a made-up amdgpu that counts its buffers and a PC that can sleep. run_twins.sh
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#ifndef ESTALE
#define ESTALE 116
#endif
static int bad;
#define CHECK(c) do { if (!(c)) { bad = 1; printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)
struct IOLock { int held = 0; };
static IOLock locks[2], *presentLock = &locks[0];
static int allocs, taken, gates;
static IOLock *IOLockAlloc() { allocs++; return &locks[1]; }
static void IOLockLock(IOLock *l) { CHECK(l != NULL); if (!l) return; CHECK(!l->held); l->held = 1; taken++; }
static void IOLockUnlock(IOLock *l) { CHECK(l != NULL); if (!l) return; CHECK(l->held); l->held = 0; }
static void IOLog(const char *, ...) {}
static int arg = -1;		// radeontwin, -1: not given
static bool PE_parse_boot_argn(const char *n, void *to, int size)
{
	CHECK(!strcmp(n, "radeontwin") && size == 4);
	if (arg >= 0) memcpy(to, &arg, 4);
	return arg >= 0;
}
static uint64_t now = 1000000000;
static void clock_get_uptime(uint64_t *t) { *t = now; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *n) { *n = t; }
static bool presentDead;
struct gate_call {
	enum { TWIN_GET, TWIN_PUT, TWIN_COPY } what;
	void *cookie, *data; uint64_t addr, size; uint32_t row, w, h; bool died;
};
static std::set<void *> alive;
static int getResult, copyResult, copies;
static char names[4096]; static int nnames;
static void *copied;
static int gate_enter(gate_call *c);
#include TWINS
static int gate_enter(gate_call *c)
{
	gates++;
	CHECK(!twinLock->held);					// never over a call into amdgpu
	switch (c->what) {
	case gate_call::TWIN_GET:
		if (getResult) return getResult;
		alive.insert(c->cookie = &names[nnames++]);
		return 0;
	case gate_call::TWIN_PUT:
		CHECK(alive.erase(c->cookie) == 1 && !presentLock->held);
		return 0;
	case gate_call::TWIN_COPY:
		CHECK(presentLock->held && alive.count(c->cookie));
		copied = c->cookie; copies++;
		return copyResult;
	}
	return EINVAL;
}
enum { ROW = 7680, W = 1920, H = 1200 };
static int ws, root;
// what AnathemaFB gets: 0 from the twin, -1 the engine takes the pages, else an errno
static int frame(uint32_t sid)
{
	int r = -2;
	IOLockLock(presentLock);
	const bool twin = twins_present(sid, ROW, W, H, 0x1000000, &r);
	IOLockUnlock(presentLock);
	return twin ? r : -1;
}
static uint32_t set(uint32_t sid) { return twins_set(&ws, &root, sid, 0x100000, (uint64_t)ROW * H, ROW); }

int main()
{
	// not asked for: the picture takes the way it took before there were twins. No lock, nothing asked of amdgpu, no answer that stops a copy
	for (int a : {-1, 0, 2}) {
		arg = a; twins_start(); CHECK(!twinsOn && twinLock == NULL && !allocs);
		for (uint32_t sid = 0; sid < 9; sid++) CHECK(frame(sid) == -1 && !twins_missed(sid));
		const int before = taken;
		for (int who : {(int)TWINS_SCREEN, (int)TWINS_SLEEP}) { twins_dark(who, true); CHECK(frame(5) == -1 && !twins_missed(5)); twins_dark(who, false); }
		twins_gone(&ws);
		CHECK(taken == before + 2 && !gates);		// frame()'s own presentLock
	}
	arg = 1; twins_start(); CHECK(twinsOn && twinLock != NULL);
	CHECK(set(5) == 0 && alive.empty());
	CHECK(frame(5) == -1 && twins_state(&ws, 5) == TWIN_SHOWN);
	getResult = ENOENT; CHECK(set(5) == TWIN_SHOWN && alive.empty() && frame(5) == -1);	// no such buffer, or not the program's
	getResult = ENOMEM; CHECK(set(5) == TWIN_SHOWN && frame(5) == -1);			// today's copy
	getResult = 0;
	CHECK(set(5) == 3 && alive.size() == 1 && frame(5) == 0 && copies == 1);
	void *first = copied;
	CHECK(set(5) == 3 && alive.size() == 1 && frame(5) == 0 && copied != first);		// a new size: the old buffer is let go of
	CHECK(twins_missed(5) && twins_state(&ws, 5) == 0 && twins_missed(5) && !twins_missed(6));	// the processor must not copy
	CHECK(frame(5) == ESTALE);
	twins_clear(&ws, 5); CHECK(alive.empty() && frame(5) == -1 && !twins_missed(5));
	for (int e : {EBUSY, ENOMEM, ENXIO, EINVAL, ESTALE}) {					// late, moved out, asleep, other size, reset
		twins_clear(&ws, 5); frame(5); CHECK(set(5) == 3);
		copyResult = e; CHECK(frame(5) == ESTALE); copyResult = 0;
		CHECK(frame(5) == ESTALE && twins_state(&ws, 5) == TWIN_SHOWN);			// and never again that picture
	}
	twins_clear(&ws, 5); frame(5); CHECK(set(5) == 3);
	copyResult = EIO; CHECK(frame(5) == EIO); copyResult = 0;				// the engine: the caller stops for good
	for (int who : {(int)TWINS_SCREEN, (int)TWINS_SLEEP}) {
		twins_clear(&ws, 5); frame(5); CHECK(set(5) == 3);
		const int n = copies;
		twins_dark(who, true); CHECK(frame(5) == ESTALE && set(5) == 0);
		twins_dark(3 - who, false); CHECK(set(5) == 0);
		twins_dark(who, false); CHECK(frame(5) == ESTALE && copies == n && set(5) == 3 && frame(5) == 0);
	}
	frame(6); set(6);
	CHECK(alive.size() == 2 && frame(6) == 0);
	twins_gone(&root); CHECK(alive.size() == 2);						// another program ends
	for (uint32_t i = 7; i < 9; i++) { frame(i); CHECK(set(i) == 3); }
	frame(9); CHECK(set(9) == TWIN_SHOWN && alive.size() == 4 && frame(9) == -1);		// all places taken: today's copy
	twins_gone(&ws); CHECK(alive.empty() && frame(5) == -1 && frame(6) == -1);		// WindowServer dies in the middle
	CHECK(twins_state(&ws, 5) == TWIN_SHOWN); presentDead = true; CHECK(twins_state(&ws, 5) == 0 && set(5) == 0); presentDead = false;
	twinsOn = false; CHECK(frame(50) == -1 && twins_state(&ws, 50) == 0);
	puts(bad ? "twins: FAILED" : "twins: ok");
	return bad;
}
