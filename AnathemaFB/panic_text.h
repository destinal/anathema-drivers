// SPDX-License-Identifier: MIT
// The kernel's panic log on our screen, and for how long it stays. Once WindowServer has opened the framebuffer the kernel has no console
// any more (IOFramebuffer gives it up, kPEReleaseScreen) and paints nothing: the last frame stood there for a fraction of a second, then
// the PC restarted. Runs with one processor left and interrupts off: no lock, no allocation, no log.
// Header-only and without IOKit: panic_text_test.cpp runs the same code.
#pragma once
#include <stdint.h>
#include <string.h>

struct PanicScreen {
	volatile uint8_t *at;
	uint32_t stride, w, h;      // pixels of 32 bits
	bool cached;                // others read this memory past the cache
};
struct PanicClock { void *ctx; uint64_t (*ns)(void *); void (*pause)(); };

static const uint64_t kPanicDrawNS = 2000000000;         // a card that takes its picture this slowly is as good as dead
static const uint32_t kPanicStill = 10000000;            // looks at a clock that stands still: some 10 ms to a second, never for ever
static const uint32_t kPanicMaxS = 600, kPanicLog = 0x100000;

struct PanicText {
	const PanicScreen &s;
	const unsigned char *font;  // xnu's: 16 bytes a character, bit 0 leftmost
	const PanicClock &c;
	uint32_t row = 0;
	uint64_t t0;
	bool slow = false;
	PanicText(const PanicScreen &s_, const unsigned char *f, const PanicClock &c_) : s(s_), font(f), c(c_), t0(c_.ns(c_.ctx)) {}

	// one row of text, blank to the screen's right edge
	void line(const char *t, uint32_t n, uint32_t fg)
	{
		if (slow || row >= s.h / 16) return;
		const uint32_t cols = s.w / 8;
		for (uint32_t y = 0; y < 16; y++) {
			volatile uint32_t *p = (volatile uint32_t *)(s.at + (uint64_t)(row * 16 + y) * s.stride);
			for (uint32_t x = 0; x < s.w; x++) {
				const uint32_t col = x / 8;
				unsigned char ch = col < n && col < cols ? (unsigned char)t[col] : ' ';
				if (ch < 0x20 || ch > 0x7e) ch = ' ';
				p[x] = font[ch * 16 + y] >> (x & 7) & 1 ? fg : 0;
			}
			for (uint32_t x = 0; s.cached && x < s.w * 4; x += 64) __builtin_ia32_clflush((const void *)((volatile uint8_t *)p + x));
		}
		row++;
		slow = c.ns(c.ctx) - t0 > kPanicDrawNS;
	}
	void text(const char *b, const char *e, uint32_t fg)
	{
		const uint32_t cols = s.w / 8;
		while (b < e && *b && row < s.h / 16 && !slow) {
			uint32_t n = 0;
			while (n < cols && b + n < e && b[n] && b[n] != '\n' && b[n] != '\r') n++;
			line(b, n, fg);
			b += n;
			if (b < e && *b == '\r') b++;
			if (b < e && *b == '\n') b++;
		}
	}
	// true: all of it is there, down to the last row
	bool all(const char *head, const char *b, const char *e)
	{
		if (!s.at || s.w < 8 || s.h < 16 || s.stride < s.w * 4) return false;
		line("", 0, 0);
		text(head, head + strlen(head), 0x00ffff00);
		line("", 0, 0);
		if (b && e > b && (uint64_t)(e - b) <= kPanicLog) text(b, e, 0x00ffffff);
		else text("(the kernel's panic log is empty)", (const char *)~0ull, 0x00ffffff);
		while (row < s.h / 16 && !slow) line("", 0, 0);
		__sync_synchronize();
		return !slow;
	}
};

// Until `until` on the clock. A clock that stands still or runs backwards ends it
static inline void panicHold(uint64_t until, const PanicClock &c)
{
	uint64_t last = c.ns(c.ctx);
	for (uint32_t still = 0; last < until && still < kPanicStill; c.pause()) {
		const uint64_t t = c.ns(c.ctx);
		if (t > last) { last = t; still = 0; }
		else still++;
	}
}
