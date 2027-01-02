// lock_watch.h for Gen9 (HD 530, UHD 630): hw_intel.cpp and idisp_gen9.cpp on idisp_gen9_test.cpp's pretend chip. No frame of the display pipe
// is ever shown here (intelFlipShow is Haswell's): software's screen is the only one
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
#pragma GCC diagnostic ignored "-Wreturn-type"     // its main has no return
namespace sim {
#define main gen9_main
#include "idisp_gen9_test.cpp"
#undef main
#undef CHECK
}
static sim::Chip chip;
static uint32_t chipRd(uint32_t a) { return chip.rd(a); }
static uint32_t chipPeek(uint32_t a) { return chip.at(a); }
static void chipWr(uint32_t a, uint32_t v) { chip.wr(a, v); }
static void chipWait(uint32_t us) { chip.tick(us); }
static uint64_t chipUs() { return (uint64_t)chip.us; }
#include "lock_intel.h"

static bool monitorLit() { return chip.shows(); }

int main()
{
	(void)sim::gen9_main;
	int r = 0;
	static const struct { const char *name; uint32_t flags; bool dark; } kWays[] = {
		{"Gen9, started from nothing", kANFBModes, true}, {"Gen9, taken from the firmware", kANFBModes | kANFBGen9Take, false},
		{"Gen9, the output goes off (64)", kANFBGen9Off, false}, {"Gen9, the firmware's picture", 0, false}};
	for (auto &w : kWays) {
		chip = w.dark ? sim::nothing(sim::kReset, 2, false) : sim::shown(2, (sim::Kind)-1);
		intelUp(kFBIntelGen9, 0x1912, false, w.flags);
		if (intelSetsModes(&fb.hw)) CHECK(intelSetMode(&fb.hw, 0));
		CHECK(intelSetsModes(&fb.hw) == ((w.flags & kANFBModes) != 0));
		CHECK(w.flags & kANFBModes || intelSwitches(&fb.hw) == (w.flags != 0));
		CHECK(monitorLit());
		LockPath p = {};
		p.plain = !w.flags;                            // nothing of ours switches it off
		p.slept = [] { const double us = chip.us; chip = sim::nothing(sim::kReset, 2, false); chip.us = us; };
		p.firmware = [] { const double us = chip.us; chip = sim::shown(2, (sim::Kind)-1); chip.us = us; };
		// with 64 alone, or nothing, a chip that lost its clocks in a system sleep isn't started again: no picture, no test
		p.firmwareOnly = !(w.flags & kANFBModes);
		r |= intelRuns(w.name, monitorLit, p, 55, kLockGapSlow);      // the HD 4600's time: none measured here
	}
	return r;
}
