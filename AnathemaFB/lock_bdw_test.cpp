// lock_watch.h for the MacBook's HD 6000: hw_intel.cpp and idisp_panel.cpp on idisp_bdw_test.cpp's pretend panel, with its rules of order
#include "idisp.h"
#include "idisp_gen9.h"
#include "idisp_fence.h"
#include <map>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#pragma GCC diagnostic ignored "-Wunused-function"
#define main bdw_main
#include "idisp_bdw_test.cpp"
#undef main
#undef CHECK
static Chip chip;
static uint32_t chipRd(uint32_t a) { return chip.rd(a); }
static uint32_t chipPeek(uint32_t a) { return chip.get(a); }
static void chipWr(uint32_t a, uint32_t v) { chip.wr(a, v); }
static void chipWait(uint32_t us) { chip.now += us; }
static uint64_t chipUs() { return chip.now; }
#include "lock_intel.h"

static bool panelLit() { return chip.picture() && chip.lit(); }

int main()
{
	(void)bdw_main;
	int r = 0;
	for (int stays = 0; stays < 2; stays++) {
		chip = Chip{};
		laptop(&chip);
		fb.hw.staysLit = stays;
		intelUp(kFBIntelHSW, 0x1626, true, 0);
		CHECK(intelPanel(&fb.hw) && !intelSetsModes(&fb.hw) && panelLit());
		LockPath p = {};
		p.plain = stays;                               // anfbbdw=2, the default: the panel stays on, and this Mac doesn't go to sleep
		if (!stays) p.slept = [] { chip.sleepLoses(); };
		p.firmware = [] { const uint64_t now = chip.now; chip = Chip{}; laptop(&chip); chip.now += now; chip.powerAt = now; };
		r |= intelRuns(stays ? "HD 6000, the panel stays on" : "HD 6000, the panel goes off", panelLit, p, 55, kLockGapSlow);      // the HD 4600's time: none measured here
		if (chip.broke || chip.foul) { printf("FAILED: the chip's rules: %s, touched %05x\n", chip.broke ? chip.broke : "-", chip.foulAt); r = 1; }
	}
	return r;
}
