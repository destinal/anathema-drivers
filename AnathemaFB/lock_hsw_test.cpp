// lock_watch.h for the HD 4600: hw_intel.cpp and idisp.cpp on idisp_test.cpp's pretend Haswell with a monitor on port B
#include "idisp.h"
#include "idisp_gen9.h"
#include <map>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#pragma GCC diagnostic ignored "-Wunused-function"
namespace sim {
#define main idisp_main
#include "idisp_test.cpp"
#undef main
#undef CHECK
}
static sim::Sim chip;
static uint32_t chipRd(uint32_t a) { return chip.rd(a); }
static uint32_t chipPeek(uint32_t a) { return chip.get(a); }
// DisplayPort carries the EDID in its AUX channel; idisp_test.cpp's monitor only knows the DPCD there
static uint32_t ddcAt;
static bool auxDdc()
{
	const uint32_t h = chip.get(0xE4114), cmd = h >> 28 & 3, n = h & 15;
	if (h >> 31 || (h >> 8 & 0x7f) != 0x50) return false;
	uint8_t out[20] = {};
	if (!cmd) { if (((chip.get(0xE4110) >> 20) & 31) > 4) ddcAt = chip.get(0xE4118) >> 24; }
	else for (uint32_t i = 0; i <= n; i++) out[1 + i] = sim::kEdid[ddcAt++ & 127];
	for (int i = 0; i < 20; i += 4) chip.r[0xE4114 + i] = (uint32_t)out[i] << 24 | out[i + 1] << 16 | out[i + 2] << 8 | out[i + 3];
	chip.r[0xE4110] = (chip.get(0xE4110) & ~(1u << 31 | 1u << 28 | 1u << 25 | 0x1fu << 20)) | 1u << 30 | (cmd ? n + 2 : 1) << 20;
	return true;
}
static void chipWr(uint32_t a, uint32_t v)
{
	if (a == 0xE4110 && v >> 31) { chip.r[a] = v; if (auxDdc()) return; }
	chip.wr(a, v);
}
static void chipWait(uint32_t us) { chip.us += us; if (chip.runs()) chip.frames += us * chip.hz() / 1e6; }
static uint64_t chipUs() { return (uint64_t)chip.us; }
#include "lock_intel.h"

static bool monitorLit() { return chip.runs() && chip.get(0x70180) >> 31; }

// a chip fresh from its reset, with its monitor on the same socket; the firmware lights it as at the start
static bool byDP;
static void firmwareAgain()
{
	sim::Sim c;
	c.us = chip.us; c.frames = chip.frames; c.edidPin = chip.edidPin; c.dpcd[0] = 0x11; c.dpcd[1] = 10; c.dpcd[2] = 0x82;
	sim::firmware(&c, byDP);
	chip = c;
}

int main()
{
	(void)sim::idisp_main;
	int r = 0;
	for (int dp = 0; dp < 2; dp++) {
		chip = sim::Sim{};
		sim::firmware(&chip, byDP = dp);
		chip.edidPin = 5;                              // port B's
		chip.dpcd[0] = 0x11; chip.dpcd[1] = 10; chip.dpcd[2] = 0x82;      // a monitor with two lanes of 2.7 GHz
		intelUp(kFBIntelHSW, 0x0412, false, kANFBModes);
		CHECK(intelSetsModes(&fb.hw) && intelSetMode(&fb.hw, 0));
		LockPath p = {};
		p.flip = intelFlips;
		p.slept = [] { };
		p.firmware = firmwareAgain;
		r |= intelRuns(dp ? "HD 4600, DisplayPort" : "HD 4600, HDMI", monitorLit, p, 55, kLockGapSlow);      // 8100 KB in 0.44 ms on the real chip
	}
	chip = sim::Sim{};
	sim::firmware(&chip, false);
	intelUp(kFBIntelHSW, 0x0412, false, 0);
	CHECK(!intelSetsModes(&fb.hw) && monitorLit());
	LockPath p = {};
	p.plain = true;                                        // the firmware's timing: nothing of ours switches the output off
	p.flip = intelFlips;
	byDP = false;
	p.slept = [] { };
	p.firmware = firmwareAgain;
	p.firmwareOnly = true;
	return r | intelRuns("HD 4600, the firmware's picture", monitorLit, p, 55, kLockGapSlow);
}
