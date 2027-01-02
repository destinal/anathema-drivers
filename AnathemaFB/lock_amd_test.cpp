// lock_watch.h for the Radeon panel: hw_amd.cpp on amd_test.cpp's pretend chip. radeonsleep=0..2: the chip keeps its power while the PC sleeps
#include <stdint.h>
static void lockWrote();
#define AMD_WROTE() lockWrote()
#define main amd_main
#include "amd_test.cpp"
#undef main
#define LOCK_AMD
static uint64_t lockNowNS() { return ns; }
#include "lock_watch.h"
static uint64_t lockNow() { return lockNowNS(); }
static void lockPass(uint64_t t) { pass(t / 1000); }
static void lockWrote() { lockLook("a register write"); }

static const uint32_t kLampReg = 0x34c0 + 0x2883, kLampOnBit = 1u << 24, kLampOursBit = 1u << 25;      // adisp.cpp
static bool lampLit() { return (regs[kLampReg] & (kLampOnBit | kLampOursBit)) != kLampOursBit; }
static const uint32_t *scanned() { return (const uint32_t *)(mem.data() + (((uint64_t)R(0x626) << 32 | R(0x625)) - VRAM)); }

int main()
{
	(void)amd_main;
	surf = IOBufferMemoryDescriptor::withOptions(0, W * 4 * H, 4096);
	up(true);
	CHECK(amdProbe(&h) && amdStart(&h));
	h.powerStays = true;
	fb.hw = h;
	fb.fFrameBuffer = mem.data() + HOME;
	fb.displayOn = true;
	lock.name = "Radeon panel"; lock.lit = lampLit; lock.scan = scanned;
	lock.stride = lock.width = W; lock.rows = H; lock.card = mem.data(); lock.cardLen = mem.size();
	LockPath p = {};
	p.draw = [](uint32_t c) { lockFill(mem.data() + HOME, c); };
	p.flip = [](uint32_t c) {
		for (uint32_t i = 0; i < W * H; i++) ((uint32_t *)surf->p)[i] = c;
		AnaScanoutFrame f = {};
		f.w = W; f.h = H; f.stride = W * 4; f.format = 'BGRA'; f.md = surf;
		return amdFlipShow(&fb.hw, &f) == 0;
	};
	p.home = [] { amdFlipServer(&fb.hw, false); };
	p.frames = [] { for (int i = 0; i < 60; i++) { amdLook(&fb.hw); IOSleep(1); } };
	p.slept = [] {};
	p.untilDrawn = 3100000000;                            // kFirstFrameNS, and 1 s more where the memory is slow
	const int r = lockRun(p, 118000, kLockNoGap);         // 8100 KB in 0.96 s: the laptop, 42 times
	return r || bad;
}
