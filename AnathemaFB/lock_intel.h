// hw_intel.cpp, the driver's own code, over a pretend chip of idisp_*_test.cpp: its registers, its clock, and the picture its plane is set to.
// Before this file: <vector>, <functional> and what the chip needs, and
//   static uint32_t chipRd(uint32_t), chipPeek(uint32_t) (the register itself, by no access);  static void chipWr(uint32_t, uint32_t);  static void chipWait(uint32_t us);  static uint64_t chipUs();
#pragma once
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wformat"
#define mach_absolute_time kitTime              // the chip's clock instead
#define IODelay kitDelay
#define IOSleep kitSleep
#define IOLog kitLog
#include "hw_kit.inc"
#undef mach_absolute_time
#undef IODelay
#undef IOSleep
#undef IOLog
static void IOLog(const char *f, ...) { if (!getenv("LOUD")) return; va_list a; va_start(a, f); vprintf(f, a); va_end(a); }
static void IODelay(unsigned us) { chipWait(us); }
static void IOSleep(unsigned ms) { chipWait(ms * 1000); }
static uint64_t mach_absolute_time() { chipWait(1); return chipUs() * 1000; }
#include "../shared/pci_back.h"
#include "../shared/intel_desk.h"
#include "hw.h"
static std::vector<uint32_t> gtt;               // the upper half of the registers: the page table
static const uint64_t kMmio = 0x400000;
static void lockWrote(uint32_t r);
static uint32_t lockRd(FBHW *, uint32_t r) { return r >= 0x200000 ? gtt[(r - 0x200000) / 4] : chipRd(r); }
static void lockWr(FBHW *, uint32_t r, uint32_t v) { if (r >= 0x200000) gtt[(r - 0x200000) / 4] = v; else { chipWr(r, v); lockWrote(r); } }
#define rd32 lockRd
#define wr32 lockWr
#include "hw_intel.cpp"
#undef rd32
#undef wr32
#include "edid.cpp"
#define LOCK_INTEL
#include "lock_watch.h"
static uint64_t lockNow() { return chipUs() * 1000; }
static void lockPass(uint64_t t) { chipWait((uint32_t)(t / 1000)); }
static void lockWrote(uint32_t r) { char at[40]; snprintf(at, sizeof at, "the write of register %05x", r); lockLook(at); }
bool fbMapBar(FBHW *, uint32_t, IOMemoryMap **, volatile uint8_t **va, IOPhysicalAddress *, uint64_t *len) { static uint8_t none[16]; *va = none; *len = kMmio; return true; }
uint32_t fbReadPhys(uint64_t) { return 0; }
void fbClearSurface(FBHW *, uint64_t) {}

static IOPCIDevice lockPci;
static uint32_t shownColour;                    // of the frame that came through the display pipe last
static std::vector<uint32_t> frame, screenMem;  // the chip's picture when the plane is set to that frame; the firmware's screen
static std::vector<uint32_t> startMem;          // the same where macOS has a screen of our own: what the start left there, never a desktop
static const uint32_t *planeScans()
{
	const uint32_t at = chipPeek(PLANE_SURF + pipeOff(fb.hw.pipe)) & ~0xfffu;
	if (at == (fb.hw.surfOffset & ~0xfffull)) return (const uint32_t *)fb.fFrameBuffer;
	return I(&fb.hw)->fb && at == (I(&fb.hw)->fwSurf & ~0xfffull) ? startMem.data() : frame.data();
}
static void intelUp(FBKind kind, uint16_t device, bool bdw, uint32_t flags)
{
	gtt.assign((kMmio - 0x200000) / 4, 0);
	for (uint32_t i = 0; i < 0x2000; i++) gtt[bdw ? i * 2 : i] = 0x40000001 + i * 4096;      // the firmware's picture: whole pages in a row
	const bool stays = fb.hw.staysLit;
	fb = AnathemaFB{};
	fb.hw.staysLit = stays;
	fb.hw.kind = kind; fb.hw.pci = &lockPci; fb.hw.deviceID = device; fb.hw.bdw = bdw; fb.hw.flags = kANFBEnable | flags;
	CHECK(intelProbe(&fb.hw));
	CHECK(intelStart(&fb.hw));
}
static IOMemoryDescriptor *flipMd;
static bool intelFlips(uint32_t c)
{
	const FBMode &m = fb.hw.modes[fb.hw.curMode];
	if (!flipMd) { flipMd = new IOMemoryDescriptor; flipMd->b.resize((size_t)m.srcW * 4 * m.srcH); }
	for (size_t i = 0; i < flipMd->b.size() / 4; i++) ((uint32_t *)flipMd->b.data())[i] = c;
	AnaScanoutFrame f = {};
	f.w = m.srcW; f.h = m.srcH; f.stride = m.srcW * 4; f.format = 'BGRA'; f.md = flipMd;
	if (intelFlipShow(&fb.hw, &f) != kIOReturnSuccess) return false;
	for (uint32_t &x : frame) x = c;
	return true;
}
static int intelRuns(const char *name, bool (*lit)(), LockPath p, uint64_t measured, LockGap gap)
{
	FBHW *h = &fb.hw;
	const FBMode &m = h->modes[h->curMode];
	Intel *in = I(h);
	if (in->fb) fb.fFrameBuffer = (volatile unsigned char *)in->fb->getBytesNoCopy();
	else { screenMem.assign((size_t)h->stride / 4 * m.srcH, 0); fb.fFrameBuffer = (volatile unsigned char *)screenMem.data(); }
	lock = LockScreen{};
	lock.name = name; lock.lit = lit; lock.scan = planeScans;
	lock.stride = h->stride / 4; lock.width = m.srcW; lock.rows = m.srcH;
	lock.card = (const uint8_t *)fb.fFrameBuffer; lock.cardLen = (uint64_t)h->stride * m.srcH;
	frame.assign((size_t)lock.stride * lock.rows, 0);
	startMem = frame;
	lockBad = 0;
	p.draw = [](uint32_t c) { lockFill(fb.fFrameBuffer, c); };
	if (p.flip) p.home = [] { intelFlipHome(&fb.hw, true); };
	p.frames = [] { chipWait(50000); if (intelSetsModes(&fb.hw)) intelFlipCheck(&fb.hw); };
	const int r = lockRun(p, measured, gap);
	intelStop(&fb.hw); intelFree(&fb.hw);
	return r;
}
