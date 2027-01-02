// SPDX-License-Identifier: MIT
// The picture memory goes black while the display is asleep, a step at a time: a slow chip has the whole sleep for it and nobody
// waits. The wake then paints only what is not black yet. No picture of macOS's is lost by that: WindowServer draws the whole
// screen anew after every wake, and only once the wake is through.
#pragma once
#include "paint_limit.h"

static const uint64_t kSleepNS = 200000000ull;     // the order to sleep paints this long itself; the rest is left to a timer

class AsleepPaint {
	uint64_t bytes = 0, at = 0, row = 0, quick = ~0ull;
	uint32_t pass = 0, passes = 0;                 // passes 0: nothing to do, or given up
	uint64_t size(uint64_t o) const { return bytes - o < kPaintStep ? bytes - o : kPaintStep; }
	template <class Now> void paint(volatile uint8_t *p, uint64_t o, Now now)
	{
		const uint64_t t0 = now();
		memset((void *)(p + o), 0, (size_t)size(o));
		__sync_synchronize();
		const uint64_t took = now() - t0;
		if (took < quick) quick = took;
	}
	// 32-bit pixels: the top byte says nothing about what is seen. A look at every 20th pixel of every 16th row
	bool black(volatile uint8_t *p, uint64_t o) const
	{
		const uint64_t end = o + size(o);
		for (uint64_t y = o / row / 16 * 16; y * row < end; y += 16)
			for (uint64_t x = y * row; x < (y + 1) * row && x < end; x += 80)
				if (x >= o && (*(volatile uint32_t *)(p + x) & 0xffffff)) return false;
		return true;
	}
public:
	void begin(uint64_t size, uint32_t rowBytes, uint32_t times) { bytes = size; row = rowBytes; at = 0; quick = ~0ull; pass = 0; passes = size && rowBytes ? times : 0; }
	void stop() { passes = 0; }
	bool active() const { return passes != 0; }
	bool more() const { return pass < passes; }
	bool all() const { return pass != 0; }         // everything was painted once
	uint64_t pictureNS() const { return quick == ~0ull ? 0 : quick * ((bytes + kPaintStep - 1) / kPaintStep); }     // by the quickest step
	// One step, true: this pass goes on. A second pass is for a frame that was still on its way during the first: later, not at once
	template <class Now> bool step(volatile uint8_t *p, Now now)
	{
		if (!more()) return false;
		paint(p, at, now);
		if ((at += size(at)) >= bytes) { at = 0; pass++; }
		return at != 0;
	}
	// As much as fits into turnNS. Returns after how many milliseconds to go on, 0: done
	template <class Now> uint32_t turn(volatile uint8_t *p, Now now, uint64_t turnNS)
	{
		static const uint32_t gap[] = { 60, 250, 1000 };      // between the passes
		const uint64_t t0 = now();
		const uint32_t was = pass;
		while (step(p, now) && now() - t0 < turnNS) { }
		return !more() ? 0 : pass == was ? 2 : gap[pass - 1 < 2 ? pass - 1 : 2];
	}
	// The display is about to be lit. First what was never painted, then everything if that takes at most fullNS (0: never), else what
	// does not look black. At most limitNS (and one step). Returns how many bytes may still hold the old picture
	template <class Now> uint64_t wake(volatile uint8_t *p, Now now, uint64_t limitNS, uint64_t fullNS)
	{
		if (!active()) return 0;
		const uint64_t t0 = now(), end = pass ? bytes : at;
		stop();
		uint64_t o;
		for (o = end; o < bytes; o += size(o)) {
			if (now() - t0 > limitNS) return bytes - o;
			paint(p, o, now);
		}
		const bool full = fullNS && pictureNS() <= fullNS;
		for (o = 0; o < end; o += size(o)) {
			if (now() - t0 > limitNS) return end - o;
			if (full || !black(p, o)) paint(p, o, now);
		}
		return 0;
	}
};
