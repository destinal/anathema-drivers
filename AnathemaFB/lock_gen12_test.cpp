// lock_watch.h for Gen12 and Xe: hw_gen12.cpp itself, its registers and page table plain memory (gen12_test.cpp's IOKit). A display sleep only: this driver
// takes the firmware's running output, never switches it off, and has no way to light it again after a system sleep
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#pragma GCC diagnostic ignored "-Wunused-function"
#include "gen12_kit.inc"
#include "hw_gen12.cpp"
#define LOCK_GEN12
#include "lock_watch.h"

static uint64_t clockNS;
static uint64_t lockNow() { return clockNS; }
static void lockPass(uint64_t ns) { clockNS += ns; }

static std::vector<uint32_t> regs((16 << 20) / 4);
static uint32_t &reg(uint32_t o) { return regs[o / 4]; }
void fbClearSurface(FBHW *, uint64_t) {}
bool edidValid(const uint8_t *) { return false; }
bool fbMapBar(FBHW *, uint32_t, IOMemoryMap **, volatile uint8_t **va, IOPhysicalAddress *, uint64_t *len) { *va = (uint8_t *)regs.data(); *len = regs.size() * 4; return true; }
uint32_t edidModes(const uint8_t *, uint32_t, FBMode *, uint32_t, FBMode *) { return 0; }
void addStdModes(FBHW *, const FBMode &, bool, uint32_t, uint32_t, uint64_t) {}

static const uint32_t W = 1920, H = 1080, kSurf = 0x700000;
static std::vector<uint32_t> home(W * H), frame[2];
static IOMemoryDescriptor *frameMD[2];
static int shown;

static int run(const char *name, bool flipped)
{
	lock = LockScreen{}; lockBad = 0;
	fb.displayOn = fb.oldPicture = false;
	lock.name = name; lock.stride = lock.width = W; lock.rows = H;
	lock.lit = [] { return (reg(0x70180) & reg(0x70008) & 1u << 31) != 0; };
	// the plane's own address decides, whoever wrote it
	lock.scan = [] {
		const uint32_t at = reg(0x7019c) & ~0xfffu;
		if (at == kSurf) return (const uint32_t *)home.data();
		return (const uint32_t *)frame[gFlip[(at - 0x40000000) / (4096 * 4096)].md == frameMD[1]].data();
	};
	lock.card = (const uint8_t *)home.data(); lock.cardLen = home.size() * 4;
	LockPath p = {};
	p.plain = true;
	p.draw = [](uint32_t c) { lockFill(home.data(), c); };
	p.home = [] { gen12FlipRestore(&fb.hw); };          // the end of a display pipe's transaction, AnathemaFB.cpp
	if (flipped) p.flip = [](uint32_t c) {
		uint64_t seq;
		shown ^= 1;
		frame[shown].assign(W * H, c);
		return gen12Flip(&fb.hw, frameMD[shown], nullptr, 0, W, H, W * 4, &seq) == kIOReturnSuccess;
	};
	p.onlyFlipped = flipped;
	return lockRun(p, 55, kLockGapSlow);           // not measured on a Gen12: the HD 4600's
}

int main()
{
	static IOPCIDevice pci;
	FBHW *h = &fb.hw;
	h->pci = &pci; h->deviceID = 0xa7ad; h->kind = kFBIntelGen12;
	reg(0x60400) = 1u << 31 | 1u << 27; reg(0x70008) = 1u << 31; reg(0x70180) = 1u << 31 | 4u << 24;
	reg(0x60000) = 2199u << 16 | 1919; reg(0x60008) = 2051u << 16 | 2007; reg(0x6000c) = 1124u << 16 | 1079; reg(0x60014) = 1088u << 16 | 1083;
	reg(0x6001c) = 1919u << 16 | 1079; reg(0x70188) = 7680 / 64; reg(0x7019c) = kSurf;
	CHECK(gen12Probe(h) && gen12Start(h) && h->stride == W * 4);
	fb.fFrameBuffer = (volatile unsigned char *)home.data();
	for (int i = 0; i < 2; i++) { frame[i].resize(W * H); frameMD[i] = new IOMemoryDescriptor(0x100000000ull + i * 0x1000000ull, W * 4 * H); }
	const int bad = run("Gen12", false) | run("Gen12, flipped screen", true);
	gen12FlipRelease(h);
	for (auto *m : frameMD) m->release();
	return bad;
}
