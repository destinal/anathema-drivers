// SPDX-License-Identifier: MIT
// host test of idisp on a made-up Broadwell (HD 6000) whose panel the firmware lit. It is strict: Haswell's interrupt
// registers, the clock select the panel's transcoder doesn't have, and any write while only looking are failures.
//   c++ -std=gnu++17 idisp_bdw_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp idisp_panel.cpp; idisp_bdw_mutants.sh plants faults
#include "idisp.h"
#include "idisp_fence.h"
using idi::fenceBack;
#include <map>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c, ...) do { if (!(c)) { printf("FAILED %s:%d: %s: ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); puts(""); exit(1); } } while (0)

namespace {
const uint32_t FENCE_LO = 0x00000001, FENCE_HI = 0x021ff02f;             // the real one: 0 to 34 MB, 6144 bytes a row

struct Chip {
	std::map<uint32_t, uint32_t> r;
	uint32_t second[3] = {};               // IIR keeps one more event behind the one it shows
	int writes = 0, foul = 0;
	uint32_t foulAt = 0, loseWrite = 0;    // this register loses its next write that isn't 0
	bool gone = false;
	// the panel, its power sequencer and its AUX channel. Time passes only in delays
	bool strict = false, deaf = false, stuck = false;      // rules below; the panel doesn't answer; its power never comes
	uint64_t now = 0, powerAt = 0, offAt = 0, darkAt = 0, lostOn = 0, picAt = 0, lockAt = 0;
	bool power = false, everOff = false, idle = false, stuckLight = false, stuckPower = false, stuckFence = false;
	const char *broke = nullptr;
	uint32_t step = 0;                     // C2004 as the firmware left it: bit 5 is what the light's frequency counts in
	std::map<uint32_t, uint8_t> dpcd;
	uint64_t goneTime = 0;
	int goneAt = 0;                        // the chip is gone from the goneAt-th write from now on
	uint64_t silent = 0;                   // the panel hears nothing so long after its power is up
	bool told = false;                     // the panel knew it would lose its power
	uint64_t stopAt = 0;                   // the pipe was switched off then: it runs on to the end of its picture
	bool stops() { return strict && stopAt && now < stopAt + 16667; }
	bool loseStep = false;                 // the next write of C2004 is lost
	int order = 0, loseAt = 0;             // the loseAt-th write from now is lost
	void rule(bool ok, const char *what) { if (strict && !ok && !broke) broke = what; }
	uint32_t up() { return (r[0xC7208] >> 16 & 0x1fff) * 100; }
	uint32_t down() { return (r[0xC720C] >> 16 & 0x1fff) * 100; }
	uint32_t cycle() { return ((r[0xC7210] & 0x1f) - 1) * 100000; }
	bool clock() { return now >= lockAt && (get(0x130040) >> 30) == 1 && get(0x46100) >> 29 <= 2; }
	uint32_t ppStatus()
	{
		if (power) return stuck ? 1u << 28 : now < powerAt + up() ? 1u << 31 | 1u << 28 | 1 : 1u << 31 | 8;
		if (!everOff) return 0;
		return now < offAt + down() ? 1u << 31 | 2u << 28 | 2 : now < offAt + down() + cycle() ? 1u << 27 : 0;
	}
	// what the CPU draws through the aperture lands in this tiled picture as rows only with its fence
	bool fenced() { return !(get(0x70180) >> 10 & 1) || (get(0x100000) == FENCE_LO && get(0x100004) == FENCE_HI); }
	bool lit() { return get(0xC7204) & 4 && get(0xC8250) >> 31 && (get(0xC8250) >> 30 & 1 ? get(0xC8254) & 0xffff : get(0xC8254) >> 16 && get(0x48250) >> 31 && get(0x48254)); }
	bool picture() { return power && !stuck && now >= powerAt + up() && clock() && get(0x7F008) >> 31 && get(0x6F400) >> 31 && get(0x70180) >> 31 && get(0x64000) >> 31 && (get(0x64040) >> 8 & 7) == 3 && dpcd[0x202] == 0x77; }
	bool good() { return picture() && lit() && fenced(); }
	void aux(uint32_t ctl)
	{
		const uint32_t w0 = get(0x64014), cmd = w0 >> 28, addr = w0 >> 8 & 0xfffff, len = (w0 & 0xff) + 1;
		rule(power && now >= powerAt + up(), "AUX to a panel without power");
		rule(get(0xC2020) >> 12 & 1, "AUX while the PCH saves power");
		rule((ctl & 0x7ff) == 338, "AUX at the wrong speed");                          // 2 MHz out of 675
		r[0x64010] = ctl & ~(1u << 31 | 0x1fu << 20 | 1u << 30 | 1u << 28 | 1u << 25);     // done and errors go by writing them
		if (deaf || !power || now < powerAt + up() + silent || (cmd != 8 && cmd != 9) || len > 16) { r[0x64010] |= 1u << 28; return; }
		uint8_t out[20] = {};
		uint32_t n = 1;
		for (uint32_t i = 0; i < len; i++) {
			const uint32_t at = 0x64014 + ((4 + i) & ~3u), sh = 24 - 8 * ((4 + i) & 3);
			if (cmd == 8) dpcd[addr + i] = (uint8_t)(get(at) >> sh); else { out[1 + i] = dpcd[addr + i]; n++; }
		}
		if (cmd == 8 && addr == 0x102) { const uint8_t pat = dpcd[0x102] & 3; dpcd[0x202] = pat == 1 ? 0x11 : pat >= 2 && dpcd[0x202] ? 0x77 : dpcd[0x202]; dpcd[0x204] = 1; }
		for (int i = 0; i < 20; i += 4) r[0x64014 + i] = (uint32_t)out[i] << 24 | out[i + 1] << 16 | out[i + 2] << 8 | out[i + 3];
		r[0x64010] |= 1u << 30 | n << 20;
	}
	void ppControl(uint32_t v)
	{
		if (stuckLight) v |= get(0xC7204) & 4;
		if (stuckPower) v |= get(0xC7204) & 1;
		const uint32_t was = get(0xC7204);
		r[0xC7204] = v;
		if (!(v & 4) && was & 4) darkAt = now;
		if (v & 4 && !(was & 4)) { rule(picture(), "light on without a picture"); rule(now >= powerAt + up() + (r[0xC7208] & 0x1fff) * 100 && now >= picAt + (r[0xC7208] & 0x1fff) * 100, "light on too early"); }
		if (v & 1 && !power) {
			rule(now >= lockAt, "power on before the display clock runs");
			rule(!everOff || now >= offAt + down() + cycle(), "power on during the pause");
			rule(r[0xC7208] && r[0xC720C] && r[0xC7210], "power on without its times");
			rule(now >= lostOn, "power on right after a sleep");
			power = true; powerAt = now;
		}
		if (!(v & 1) && power) {
			rule(!(v & 0xe), "power off in pieces");
			rule(!(get(0x7F008) >> 31), "power off under a running pipe");
			told = dpcd[0x600] == 2;
			power = false; everOff = true; offAt = now; dpcd.erase(dpcd.lower_bound(0x100), dpcd.end());
		}
	}
	void panelRules(uint32_t a, uint32_t v)
	{
		if (a == 0xC8250 && v >> 31 && !(get(a) >> 31)) rule((get(0xC2004) & 0x20) == (step & 0x20), "the light counts in another step");
		if (a == 0xC2004) { rule((v ^ get(a)) == 0x20, "more than the light's step changed"); rule(!(get(0xC8250) >> 31), "the light's step changed while it runs"); }
		if (a == 0x7F008) stopAt = v >> 31 ? 0 : get(a) >> 31 ? now : stopAt;
		if ((a == 0x6F400 || a == 0x64000 || a == 0x64040) && !(v >> 31) && get(a) >> 31) rule(!stops(), "the link goes while the pipe still runs");
		if (a == 0x64000 && v >> 31) rule(!(v >> 24 & 15), "more voltage than the panel asks for");
		if (a == 0x7F008 && v >> 31 && !(get(a) >> 31)) rule((get(0x64040) >> 8 & 7) == 2, "the pipe starts without idle patterns");
		if ((a == 0x70180 || a == 0x7F008) && !(v >> 31) && get(a) >> 31) { rule(!(get(0xC7204) & 4), "the picture goes before the light"); rule(now >= darkAt + (r[0xC720C] & 0x1fff) * 100, "the picture goes too early after the light"); }
		if (a == 0x70180 && v >> 31 && v >> 10 & 1) rule(get(0x100000) == FENCE_LO && get(0x100004) == FENCE_HI, "a tiled picture without its fence");
		if (a >= 0x100000 && a < 0x100100 && a & 4) rule(!(get(a - 4) & 1), "a valid fence changed in halves");
		if (a == 0x64040 && (v >> 8 & 7) == 3 && (get(a) >> 8 & 7) != 3) picAt = now;
		if ((a == 0xC7208 || a == 0xC720C || a == 0xC7210) && v != get(a)) rule(!power, "times changed while the panel has power");
	}
	// S3: everything forgets, the panel had no power for a time nobody knows
	void sleepLoses()
	{
		const auto rom = r;
		r.clear();
		for (uint32_t a : {0x130040u, 0x145D10u, 0x145D14u, 0x42014u}) r[a] = rom.count(a) ? rom.at(a) : 0;
		for (int p = 0; p < 5; p++) r[0x46100 + 4 * p] = 7u << 29;
		power = everOff = false; dpcd.erase(dpcd.lower_bound(0x100), dpcd.end());
		lostOn = now + 400000;
		lockAt = now + 15000;                                                                    // the display clock comes later, within the 20 ms the driver waits
	}
	uint32_t get(uint32_t a) { auto i = r.find(a); return i == r.end() ? 0 : i->second; }
	void check(uint32_t a)
	{
		// DEISR..DEIER and ERR_INT are Haswell's; 0x4614C would be the eDP transcoder's clock select
		if ((a >= 0x44000 && a <= 0x4400C) || a == 0x44040 || a == 0x4614C || a == 0x6F02C) { foul++; foulAt = a; }
		// a pipe's own registers without its clock may never answer
		if (strict && !gone && !clock() && ((a >= 0x6F000 && a < 0x6F400) || (a >= 0x6001C && a < 0x60020) || (a >= 0x70040 && a < 0x70300))) { foul++; foulAt = a; }
		// transcoders A to C and pipes B and C have no power unless the well is on
		if (!gone && !(r[0x45404] >> 30 & 1) && ((a >= 0x60400 && a < 0x60500) || a == 0x70008 || (a >= 0x61000 && a < 0x63000) || (a >= 0x71000 && a < 0x73000))) { foul++; foulAt = a; }
	}
	uint32_t master()
	{
		uint32_t m = get(0x44200) & 1u << 31;
		for (int p = 0; p < 3; p++) if (get(0x44408 + 0x10 * p) & get(0x4440C + 0x10 * p)) m |= 1u << (16 + p);
		if (get(0x44308) & get(0x4430C)) m |= 1;
		return m;
	}
	bool irq() { const uint32_t m = master(); return m >> 31 && m << 1; }
	void event(int p, uint32_t bit)
	{
		bit &= ~get(0x44404 + 0x10 * p);
		if (get(0x44408 + 0x10 * p) & bit) second[p] |= bit;
		r[0x44408 + 0x10 * p] = get(0x44408 + 0x10 * p) | bit;
	}
	uint32_t rd(uint32_t a)
	{
		check(a);
		if (gone) return ~0u;
		if (a == 0xC7200 && strict) return ppStatus();
		if (a == 0x130040 && now < lockAt) return get(a) & ~(1u << 30);
		if (a == 0x7F008) return (get(a) & 0xBFFFFFFF) | (uint32_t)(get(a) >> 31 || stops()) << 30;
		if (a == 0x64000 && strict) return get(a) | (get(a) >> 31 ? 0 : 1u << 7);
		if (a == 0x45404 && strict) return get(a) | (get(a) >> 31) << 30;
		if (a == 0x70040 && strict) return get(0x7F008) >> 31 && clock() ? (uint32_t)(now / 16667) : 0;
		if (a == 0x70048 && strict) return (uint32_t)(now / 16667 * 16667);
		return a == 0x44200 ? master() : get(a);
	}
	void wr(uint32_t a, uint32_t v)
	{
		check(a);
		writes++;
		if (gone) return;
		if (goneAt && !--goneAt) { gone = true; goneTime = now; return; }
		if (loseAt && !--loseAt) return;
		if (loseStep && a == 0xC2004) { loseStep = false; return; }
		if (stuckFence && a >= 0x100000 && a < 0x100100) return;
		if (strict) panelRules(a, v);
		if (strict && a == 0xC7204) { ppControl(v); return; }
		if (strict && a == 0x64010 && v >> 31) { aux(v); return; }
		if (a == loseWrite && v) { loseWrite = 0; return; }
		for (int p = 0; p < 3; p++) if (a == 0x44408u + 0x10 * p) { r[a] = (get(a) & ~v) | (second[p] & v); second[p] &= ~v; return; }
		r[a] = v;
	}
};

uint32_t crd(void *c, uint32_t a) { return ((Chip *)c)->rd(a); }
void cwr(void *c, uint32_t a, uint32_t v) { ((Chip *)c)->wr(a, v); }
void nodelay(void *c, uint32_t us) { ((Chip *)c)->now += us; }
void quiet(void *, const char *f, ...)
{
	if (!getenv("LOUD")) return;
	va_list a;
	va_start(a, f);
	vprintf(f, a);
	va_end(a);
	puts("");
}

// 1440x900 at 60 Hz on pipe A, port A, 1 lane of 2.7 GHz, 6 bit colour: what bdw_look read on a MacBookAir7,2 as its firmware left it.
// Its picture is tiled, 1536 pixels a row, under a fence of 34 MB from address 0.
const uint32_t REAL_PLANE = 0x98000400;
void panel(Chip *c)
{
	auto &r = c->r;
	r[0x130040] = 0x4C000000; r[0x42014] = 0x20100042;                         // 675 MHz
	r[0x145D10] = 0x0825a32f; r[0x145D14] = 0x140000a0;
	r[0x45400] = 0xC0000000; r[0x45404] = 0x40000000;                          // the well is on because the firmware asks for it, not the driver
	r[0x46040] = r[0x46060] = 0x00202418;
	r[0x46100] = 1u << 29;                                                     // port A: LCPLL 1350
	for (int p = 1; p < 5; p++) r[0x46100 + 4 * p] = 7u << 29;
	r[0x6F000] = 0x063f059f; r[0x6F004] = 0x063f059f; r[0x6F008] = 0x05ef05cf;
	r[0x6F00C] = 0x039d0383; r[0x6F010] = 0x039d0383; r[0x6F014] = 0x038c0386;
	r[0x6F400] = 0x82200000; r[0x7F008] = 0xC0000000;
	for (uint32_t t : {0x60400u, 0x61400u, 0x62400u}) r[t] = 0x00030000;
	r[0x6001C] = 0x059f0383; r[0x70030] = 0x58;
	r[0x70180] = REAL_PLANE; r[0x70188] = 0x1800; r[0x45000] = 0x16661056;
	r[0x100000] = FENCE_LO; r[0x100004] = FENCE_HI;
	r[0x68074] = 0x05a00384; r[0x45100] = 0x00787838;
	r[0x64000] = 0x80000011; r[0x64040] = 0x80040340;
	r[0x6F800] = 0x00100001; r[0x6F840] = 0x04000000;
	r[0xC2020] = 0x1000; r[0xC2014] = 6; r[0xC4030] = 0x10000000;
	r[0x44444] = 9;
	for (int p = 0; p < 3; p++) r[0x44404 + 0x10 * p] = ~0u;
}

// the same with its power sequencer, light and link, from the same reading. The picture's place and the cursor are not: both were 0 there
const uint32_t PP_ON = 0x007d0834, PP_OFF = 0x02e409c4, PP_DIV = 0x0004af06, LIGHT = 0x0ad900ff;   // 12.5, 210, 74, 250 ms, pause 500 ms
void laptop(Chip *c)
{
	panel(c);
	auto &r = c->r;
	r[0xC7204] = 7; r[0xC7208] = PP_ON; r[0xC720C] = PP_OFF; r[0xC7210] = PP_DIV;
	r[0xC8250] = 3u << 30; r[0xC8254] = LIGHT; r[0xC2004] = c->step = 0x20;
	r[0x6F030] = 0x7e5ed0e5; r[0x6F034] = 0x00800000; r[0x6F040] = 0x0002a23f; r[0x6F044] = 0x00080000; r[0x6F410] = 1;
	static const uint32_t buf[20] = {
		0x00d75fff, 0x000e000a, 0x00beffff, 0x00140006, 0x80b2cfff, 0x001b0002, 0x80b2cfff, 0x001b0002, 0x00d75fff, 0x00180004,
		0x80c71fff, 0x001a0002, 0x80b2cfff, 0x001b0002, 0x80d75fff, 0x001b0002, 0x80c71fff, 0x001a0002, 0x00ffffff, 0x0006000e,
	};
	for (int i = 0; i < 20; i++) r[0x64E00 + 4 * i] = buf[i];
	r[0x70080] = 0x27; r[0x70084] = 0x700000; r[0x70088] = 0x100010;
	// what the panel says of itself wasn't read there: made up to fit the link
	c->dpcd = {{0, 0x11}, {1, 0x0A}, {2, 0x81}, {0x100, 0x0A}, {0x101, 0x81}, {0x10A, 1}, {0x202, 0x77}, {0x204, 1}};
	c->now = 10000000; c->power = true; c->strict = true;
}

void open(IDisp *d, Chip *c)
{
	*d = IDisp{};
	d->io = IDIO{c, crd, cwr, nodelay, quiet};
	d->gen = kIDHaswell;
	d->bdw = true;
}

void clocks()
{
	static const struct { uint32_t bits, fuse, kHz; } t[] = {
		{0, 0, 450000}, {1u << 26, 0, 540000}, {2u << 26, 0, 337500}, {3u << 26, 0, 675000}, {3u << 26, 1u << 24, 450000},
		{1u << 26 | 1u << 21, 0, 0},                                           // on the FCLK: not ours to use
	};
	for (auto &e : t) {
		Chip c;
		IDisp d;
		panel(&c);
		c.r[0x130040] = 1u << 30 | e.bits;
		c.r[0x42014] = e.fuse;
		open(&d, &c);
		const bool found = idProbe(&d);
		CHECK(found == (e.kHz != 0), "LCPLL %08x", c.r[0x130040]);
		if (e.kHz) CHECK(d.cdclkKHz == e.kHz, "%u for %u", d.cdclkKHz, e.kHz);
	}
}

void handsOff(bool well)
{
	Chip c;
	IDisp d;
	panel(&c);
	if (!well) { c.r[0x45400] = c.r[0x45404] = 0; for (uint32_t t : {0x60400u, 0x61400u, 0x62400u}) c.r[t] = 0; }      // not this firmware's way, but after a sleep
	open(&d, &c);
	CHECK(idProbe(&d), "the panel isn't found");
	CHECK(d.trans == 3 && d.pipe == 0 && d.ddi == 0 && d.fwMode.hActive == 1440 && d.fwMode.vActive == 900, "trans %d pipe %d %ux%u", d.trans, d.pipe, d.fwMode.hActive, d.fwMode.vActive);
	CHECK(!idCanSetModes(&d) && !idColdStart(&d) && idSetPower(&d, false) && idSetPower(&d, true) && !idFwOnly(&d, nullptr), "it would change something");
	// a monitor beside it isn't ours yet either
	d.trans = 0; d.ddi = 1; d.link = kIDDP; d.fw.clkSel = 0;
	CHECK(!idCanSetModes(&d), "no tables for its ports yet");
	CHECK(!c.writes, "%d writes while looking", c.writes);
	CHECK(!c.foul, "touched %05x", c.foulAt);
}

void interrupts()
{
	Chip c;
	IDisp d;
	panel(&c);
	open(&d, &c);
	CHECK(idProbe(&d), "no panel");
	idIrqEnable(&d, true, false);
	c.event(0, 1);
	c.event(1, 1);                                                             // another pipe's: not asked for
	CHECK(c.irq() && idIrq(&d, 1) == kIDEvVblank && !c.irq(), "vblank");
	c.event(0, 1); c.event(0, 1);
	CHECK(idIrq(&d, 2) == kIDEvVblank && c.irq() && idIrq(&d, 3) == kIDEvVblank && !c.irq(), "the second event behind the first");
	c.event(0, 1u << 31);
	CHECK(!c.irq(), "an underrun has no interrupt of its own");
	c.event(0, 1);
	CHECK(idIrq(&d, 4) == kIDEvVblank && d.dry == 1, "underruns %u", d.dry);
	CHECK(!idIrqCheck(&d), "nothing is wrong");
	c.r[0x4440C] = 0;                                                          // the enable is lost
	CHECK(idIrqCheck(&d), "not noticed");
	c.event(0, 1);
	CHECK(c.irq() && idIrq(&d, 5) == kIDEvVblank, "not back");
	c.loseWrite = 0x4440C;
	idIrqEnable(&d, true, false);
	CHECK(idIrqCheck(&d), "a lost write isn't noticed");
	idIrqDisable(&d);
	c.event(0, 1);
	CHECK(!c.irq() && !(c.get(0x44200) >> 31), "still on");
	// the 3D part, which the firmware or a driver switched on and nobody handles: off at the start, or at its first interrupt
	c.r[0x44308] = 1; c.r[0x4430C] = 1;
	idIrqEnable(&d, true, false);
	CHECK(!c.irq() && !c.get(0x4430C), "the firmware's 3D interrupt stays on");
	c.r[0x44308] = 1; c.r[0x4430C] = 1;
	CHECK(c.irq() && !idIrq(&d, 6) && !c.irq() && d.nobody == 1, "a 3D interrupt nobody handles comes again and again");
	idIrqGT(&d, [](void *) {}, nullptr);
	c.r[0x44308] = 1; c.r[0x4430C] = 1;
	idIrqGT(&d, nullptr, nullptr);
	CHECK(!c.irq() && !c.get(0x4430C), "on after the 3D driver went");
	c.event(0, 1);
	CHECK(c.irq() && idIrq(&d, 7) == kIDEvVblank && !c.irq(), "the frames go on");
	idIrqDisable(&d);
	// a cause that never clears ends with the interrupt off
	idIrqEnable(&d, true, false);
	uint32_t ev = 0;
	int n = 0;
	for (; n < 20000 && !(ev & kIDEvStorm); n++) { c.event(0, 1); ev = idIrq(&d, 10); }
	CHECK(ev & kIDEvStorm && !c.irq(), "a storm of %d", n);
	CHECK(!c.foul, "touched %05x", c.foulAt);
}

void gone()
{
	Chip c;
	IDisp d;
	panel(&c);
	open(&d, &c);
	CHECK(idProbe(&d), "no panel");
	idIrqEnable(&d, true, false);
	CHECK(!idGoneNews(&d), "it answers");
	c.gone = true;
	CHECK(!idGoneNews(&d), "one odd read is no news");
	c.gone = false;
	CHECK(!idGoneNews(&d), "nor its end");
	for (int n = 0, said = 0; n < 20; n++) {
		c.gone = true;
		for (int i = 0; i < 5; i++) said += idGoneNews(&d) != nullptr;
		CHECK(said == (n < 8 ? 2 * n + 1 : 15), "gone %d times: said %d", n + 1, said);
		c.gone = false;
		for (int i = 0; i < 5; i++) said += idGoneNews(&d) != nullptr;
		CHECK(said == (n < 7 ? 2 * n + 2 : 15), "back %d times: said %d", n + 1, said);
	}
	c.gone = true;
	for (int i = 0; i < 10; i++) CHECK(!idIrq(&d, (uint64_t)i), "an event from no chip");
	CHECK(!idIrqCheck(&d) && !d.dry, "a look at no chip");
	IDisp e;
	open(&e, &c);
	CHECK(!idProbe(&e), "found a panel on no chip");
	CHECK(!c.foul, "touched %05x", c.foulAt);
}

#define KEPT(c) CHECK(!(c).broke && !(c).foul, "%s, touched %05x", (c).broke ? (c).broke : "-", (c).foulAt)

void ready(Chip *c, IDisp *d)
{
	laptop(c);
	open(d, c);
	CHECK(idProbe(d) && c->good(), "no panel");
	CHECK(idPanelArm(d) && !c->writes, "not armed, or %d writes", c->writes);
}

void offOn(bool byCpu)
{
	Chip c;
	IDisp d;
	laptop(&c);
	if (byCpu) { c.r[0xC8250] = 1u << 31; c.r[0x48250] = 1u << 31; c.r[0x48254] = 600; }
	open(&d, &c);
	CHECK(idProbe(&d) && c.good() && idPanelArm(&d) && !c.writes, "not armed");
	const auto was = c.r;
	for (int i = 0; i < 3; i++) {
		CHECK(idSetPower(&d, false) && !d.on, "not off");
		CHECK(!c.power && !c.lit() && !(c.get(0x7F008) >> 31) && !(c.get(0x64000) >> 31) && c.get(0x46100) >> 29 == 7, "left something on");
		CHECK(c.told, "the panel lost its power without being told to sleep");
		KEPT(c);
		CHECK(idSetPower(&d, false), "off twice");
		if (byCpu) CHECK(!(c.get(0x48250) >> 31), "the light's clock runs on");
		if (byCpu && i) c.r[0x48250] = c.r[0x48254] = 0;                                          // a sleep forgets them
		CHECK(idSetPower(&d, true) && d.on && c.good(), "not on again");
		CHECK(c.dpcd[0x10A] == 1 && c.get(0x64040) & 1u << 6, "the panel's scrambler");
		KEPT(c);
		const int n = c.writes;
		CHECK(idSetPower(&d, true) && c.writes == n, "on twice writes");
	}
	for (auto &e : was) {
		if (e.first >= 0x64010 && e.first < 0x64028) continue;                                 // AUX
		if (e.first >= 0x44500 || e.first < 0x44000) if (e.first != 0x64000 && e.first != 0x7F008)
			CHECK(c.get(e.first) == e.second, "%05x is %08x, was %08x", e.first, c.get(e.first), e.second);
		if (e.first == 0x64000) CHECK((c.get(e.first) & 0x1e) == (e.second & 0x1e), "lanes %08x", c.get(e.first));
	}
}

// the sequencer says "on" after 12.5 ms, the panel listens later
void slowPanel()
{
	Chip c;
	IDisp d;
	ready(&c, &d);
	c.silent = 200000;
	for (int i = 0; i < 2; i++) {
		CHECK(idSetPower(&d, false), "not off");
		if (i) c.sleepLoses();
		CHECK(idSetPower(&d, true) && c.good(), "dark: the panel answers 200 ms after its power (%d)", i);
		KEPT(c);
	}
}

void sleeps()
{
	for (int lit = 0; lit < 2; lit++) {
		Chip c;
		IDisp d;
		ready(&c, &d);
		c.r[0x70180] |= 1u << 30; idProbe(&d); CHECK(idPanelArm(&d), "with a colour table");
		const auto was = c.r;
		if (!lit) CHECK(idSetPower(&d, false), "not off");                                      // lit: nobody switched it off before
		c.sleepLoses();
		CHECK(idSetPower(&d, true) && c.good(), "dark after a sleep (%d)", lit);
		for (uint32_t a : {0x70188u, 0x7019Cu, 0x701A4u, 0x6001Cu, 0x45100u, 0x45270u, 0x68074u, 0x68070u, 0x68080u, 0x6F030u, 0x6F034u, 0x6F040u, 0x6F044u, 0x6F410u, 0x46100u})
			CHECK(c.get(a) == (was.count(a) ? was.at(a) : 0), "after a sleep %05x is %08x, was %08x", a, c.get(a), was.count(a) ? was.at(a) : 0);
		CHECK((c.get(0x70180) | 1u << 30) == (REAL_PLANE | 1u << 30), "the picture's format after a sleep: %08x", c.get(0x70180));
		CHECK(c.get(0x41000) >> 31, "VGA is on after a sleep");
		CHECK(c.get(0x70030) == 0x58, "6 bits a colour without dither after a sleep: %08x", c.get(0x70030));
		CHECK(!(c.get(0x70180) & 1u << 30) && c.get(0xC8254) == LIGHT && c.get(0xC7210) == PP_DIV, "after a sleep: %08x", c.get(0x70180));
		KEPT(c);
	}
	// what the light counts in: a sleep loses it, or the firmware sets it although it wasn't. Its neighbours stay, and one lost write doesn't matter.
	// The firmware may have left its frequency running: it stands before the step changes
	for (int was = 0; was < 2; was++) for (int lose = 0; lose < 2; lose++) for (int runs = 0; runs < 2; runs++) {
		Chip c;
		IDisp d;
		laptop(&c);
		c.r[0xC2004] = c.step = was ? 0x20 : 0;
		open(&d, &c);
		CHECK(idProbe(&d) && idPanelArm(&d) && idSetPower(&d, false), "not off");
		c.sleepLoses();
		c.r[0xC2004] = was ? 0x1000 : 0x1020;
		if (runs) c.r[0xC8250] = 3u << 30;
		c.loseStep = lose;
		CHECK(idSetPower(&d, true) && c.good() && c.get(0xC2004) == (was ? 0x1020u : 0x1000u), "the light's step after a sleep (%d %d %d): %08x", was, lose, runs, c.get(0xC2004));
		KEPT(c);
	}
	// the firmware has given the panel power with times of its own, and no picture: down first, then our times
	{
		Chip c;
		IDisp d;
		ready(&c, &d);
		CHECK(idSetPower(&d, false), "not off");
		c.sleepLoses();
		c.now += 1000000;
		c.r[0xC7208] = 100u << 16 | 100; c.r[0xC720C] = 100u << 16 | 100; c.r[0xC7210] = 0x4AF00 | 3; c.r[0xC7204] = 1;
		c.power = true; c.powerAt = c.now; c.now += 500000;
		CHECK(idSetPower(&d, true) && c.good() && c.get(0xC7208) == PP_ON, "with the firmware's times");
		KEPT(c);
	}
	// the firmware has lit the panel itself: down in order, and up again
	Chip c;
	IDisp d;
	ready(&c, &d);
	CHECK(idSetPower(&d, false), "not off");
	const Chip fresh = [] { Chip f; laptop(&f); return f; }();
	const uint64_t now = c.now;
	c = fresh; c.now = now;
	CHECK(idSetPower(&d, true) && c.good(), "lit by the firmware");
	KEPT(c);
}

// after a sleep the display clock stays away: no power for the panel, no light, and the next wake with a clock is as any other
void noClock()
{
	Chip c; IDisp d;
	ready(&c, &d);
	CHECK(idSetPower(&d, false), "not off");
	c.sleepLoses();
	c.lockAt = ~0ull;
	CHECK(!idSetPower(&d, true), "on without a display clock");
	CHECK(!c.power && !(c.get(0xC7204) & 5) && !c.foul && !c.broke, "without a display clock: power %d, control %08x", c.power, c.get(0xC7204));
	c.sleepLoses();
	CHECK(idSetPower(&d, true) && c.power && c.good(), "dark although the display clock is back");
}

// a display clock that comes late is waited for: it costs what it is late, not a whole failed try with the panel's power
void lateClock()
{
	uint64_t took[2];
	for (int late = 0; late < 2; late++) {
		Chip c; IDisp d;
		ready(&c, &d);
		CHECK(idSetPower(&d, false), "not off");
		c.sleepLoses();
		c.lockAt = c.now + (late ? 15000 : 0);
		const uint64_t t = c.now;
		CHECK(idSetPower(&d, true) && c.good(), "dark after a sleep, clock late %d", late);
		took[late] = c.now - t;
	}
	CHECK(took[1] <= took[0] + 25000, "a clock 15 ms late costs %d us", (int)(took[1] - took[0]));
}

void refuses()
{
	static const struct { uint32_t reg, val; } t[] = {
		{0xC7208, 0}, {0xC7208, 2000u << 16 | 1}, {0xC7208, 700}, {0xC720C, 500u << 16 | 1}, {0xC720C, 900}, {0xC7210, 0x4AF00}, {0xC7210, 0x4AF01}, {0xC7210, 5},
		{0xC7204, 3}, {0xC8250, 0}, {0xC8250, ~0u}, {0xC8254, 600}, {0xC8254, 1000u << 16}, {0xC8250, 1u << 31}, {0x6F800, 1u << 31}, {0x43408, 1u << 31}, {0xC2004, ~0u},
		{0x64E00, 0}, {0x70180, 0x18000400}, {0x70180, 0x98000000}, {0x6F044, 0}, {0x46100, 7u << 29},
	};
	for (auto &e : t) {
		Chip c;
		IDisp d;
		laptop(&c);
		c.r[e.reg] = e.val;
		open(&d, &c);
		CHECK(!(idProbe(&d) && idPanelArm(&d)), "armed with %05x = %08x", e.reg, e.val);
		CHECK(idSetPower(&d, false) && idSetPower(&d, true) && !c.writes, "%d writes", c.writes);
		// the same later: it stays on as it is
		Chip c2;
		IDisp d2;
		ready(&c2, &d2);
		c2.r[e.reg] = e.val;
		if (e.reg == 0xC8254 && e.val == 1000u << 16) {                                        // the slider was at nothing: it comes back lit
			CHECK(idSetPower(&d2, false) && idSetPower(&d2, true) && c2.good(), "dark for good");
			continue;
		}
		const uint32_t light = c2.r[0xC7204];
		CHECK(!idSetPower(&d2, false) && d2.on && c2.r[0xC7204] == light && c2.get(0x7F008) >> 31, "went off with %05x = %08x", e.reg, e.val);
	}
	Chip c;
	IDisp d;
	ready(&c, &d);
	c.deaf = true;
	CHECK(!idSetPower(&d, false) && c.good(), "off though the panel says nothing");
	c.deaf = false; c.dpcd[0x101] = 0x82;
	CHECK(!idSetPower(&d, false) && c.good(), "off though its link is another");
	c.dpcd[0x101] = 0x81;
	const int asked = c.writes;
	CHECK(!idSetPower(&d, false) && c.good() && c.writes == asked, "asked again after two refusals");
	Chip c2;
	ready(&c2, &d);
	c2.r[0x6F000] = 1599u << 16 | 1435;
	CHECK(!idSetPower(&d, false) && c2.good() && !c2.writes, "somebody else's timing");
	Chip c3;
	laptop(&c3);
	c3.r[0x45404] = 3u << 30; c3.r[0x71008] = 0xC0000000; c3.r[0x61400] = 0x82120002; c3.r[0x61000] = 1599u << 16 | 1439;
	open(&d, &c3);
	CHECK(idProbe(&d) && !idPanelArm(&d) && !c3.writes, "armed beside another pipe");
}

// As the real one starts: tiled. NOT how it should end: the driver leaves the panel alone, and hw_intel.cpp the whole card
void tiled()
{
	// what the firmware left on the real machine is taken; everything that isn't surely the same is refused, without a write
	static const struct { const char *what; uint32_t reg, val, reg2, val2; bool ok; } t[] = {
		{"as it is", 0, 0, 0, 0, true},
		{"a linear picture without a fence", 0x70180, 0x98000000, 0x100000, 0, true},
		{"no fence", 0x100000, 0, 0, 0, false},
		{"a fence that isn't valid", 0x100000, 0, 0x100004, FENCE_HI, false},
		{"Y tiles", 0x100000, 3, 0, 0, false},
		{"other row bytes", 0x100004, 0x021ff02b, 0, 0, false},
		{"the plane's row bytes differ", 0x70188, 0x1600, 0, 0, false},
		{"rows that end inside a tile", 0x70188, 0x1880, 0x100004, 0x021ff030, false},
		{"exactly 113 rows of tiles", 0x100004, 0x0054b02f, 0, 0, true},
		{"a page short", 0x100004, 0x0054a02f, 0, 0, false},
		{"as long as a linear picture: 1350 pages", 0x100004, 0x0054502f, 0, 0, false},
		{"it begins behind the picture's start", 0x100000, 0x00001001, 0, 0, false},
		{"it lies elsewhere", 0x100000, 0x04000001, 0x100004, 0x061ff02f, false},
		{"a second fence over the end", 0x100008, 0x00547001, 0x10000C, 0x0060002f, false},
		{"a second fence behind the picture", 0x100008, 0x02200001, 0x10000C, 0x0230002f, true},
		{"the picture 8 lines down", 0x7019C, 0xC000, 0, 0, true},
		{"the picture 4 KB in", 0x7019C, 0x1000, 0, 0, false},
		{"the picture begins inside a tile", 0x701A4, 0x00040000, 0, 0, false},
		{"swizzled by the memory", 0x101000, 1, 0, 0, false},
		{"swizzled by the display", 0x45000, 0x16663056, 0, 0, false},
		{"fence reads all ones", 0x100000, ~0u, 0, 0, false},
		{"its end reads all ones", 0x100004, ~0u, 0, 0, false},
		{"the swizzle bits read all ones", 0x101000, ~0u, 0, 0, false},
	};
	for (auto &e : t) {
		Chip c;
		IDisp d;
		laptop(&c);
		if (e.reg) c.r[e.reg] = e.val;
		if (e.reg2) c.r[e.reg2] = e.val2;
		open(&d, &c);
		CHECK(idProbe(&d), "no panel (%s)", e.what);
		CHECK(idPanelArm(&d) == e.ok && !c.writes, "%s: %s, %d writes", e.what, e.ok ? "refused" : "taken", c.writes);
		if (!e.ok) CHECK(idSetPower(&d, false) && !c.writes && !d.fence.used, "%s: refused, and %d writes", e.what, c.writes);
		if (e.reg && e.val == ~0u) {                             // the log must not blame the firmware for a chip that is silent
			IDFence f = {};
			const char *why = idi::fenceFor(d.io, 0, 6144, 0, 900, &f);
			CHECK(why && !strcmp(why, "the chip doesn't answer"), "%s: %s", e.what, why ? why : "taken");
		}
		KEPT(c);
	}
	// any of the 32 will do
	for (uint32_t n = 1; n < 32; n++) {
		Chip c;
		IDisp d;
		laptop(&c);
		c.r[0x100000] = 0; c.r[0x100000 + 8 * n] = FENCE_LO; c.r[0x100004 + 8 * n] = FENCE_HI;
		open(&d, &c);
		CHECK(idProbe(&d) && idPanelArm(&d) && d.fence.num == n, "fence %u", n);
	}
}

// the fence goes in a sleep and in a reset of the 3D engine
void fenceComesBack()
{
	Chip c;
	IDisp d;
	ready(&c, &d);
	CHECK(d.fence.used && fenceBack(d.io, d.fence) && !c.writes, "%d writes to a fence that is right", c.writes);
	for (uint32_t a : {0x100000u, 0x100004u}) for (uint32_t v : {0u, 0x07fff003u}) {
		c.r[a] = v;
		CHECK(!c.good() && idSetPower(&d, true) && c.good(), "%05x = %08x stays under a running picture", a, v);
		KEPT(c);
	}
	// each of its writes lost, and one that is lost for ever
	for (int n = 1; n < 4; n++) {
		c.r[0x100000] = c.r[0x100004] = 0;
		c.loseAt = n;
		CHECK(fenceBack(d.io, d.fence) && c.good(), "write %d lost", n);
		c.loseAt = 0;
	}
	// the firmware sets one of its own after a sleep
	c.r[0x100000 + 8 * 5] = 0x08000001; c.r[0x100004 + 8 * 5] = 0x0a00002f;
	CHECK(fenceBack(d.io, d.fence) && !c.r[0x100000 + 8 * 5] && c.good(), "a new fence stays");
	// off and a sleep, then the first thing drawn needs it
	CHECK(idSetPower(&d, false), "not off");
	c.sleepLoses();
	CHECK(fenceBack(d.io, d.fence) && c.get(0x100000) == FENCE_LO && c.get(0x100004) == FENCE_HI, "not back before the picture");
	c.r[0x100000] = c.r[0x100004] = 0;
	CHECK(idSetPower(&d, true) && c.good(), "not on");
	KEPT(c);
	// a chip that goes in the middle, or doesn't take it: an end
	for (int n = 1; n < 4; n++) {
		Chip g;
		IDisp e;
		ready(&g, &e);
		g.r[0x100000] = 0;
		g.goneAt = n;
		CHECK(!fenceBack(e.io, e.fence) && g.writes == 3, "gone at write %d: %d writes", n, g.writes);
	}
	c.stuckFence = true; c.r[0x100000] = 0;
	const int w = c.writes;
	CHECK(!fenceBack(d.io, d.fence) && c.writes - w == 9, "a fence that doesn't hold: %d writes", c.writes - w);
	c.gone = true;
	CHECK(!fenceBack(d.io, d.fence) && c.writes - w == 9, "writes to no chip");
	// one that was there at the start and lies elsewhere stays
	Chip o;
	IDisp e;
	laptop(&o);
	o.r[0x100008] = 0x02200001; o.r[0x10000C] = 0x0230002f;
	open(&e, &o);
	CHECK(idProbe(&e) && idPanelArm(&e) && fenceBack(e.io, e.fence) && !o.writes, "the firmware's other fence is gone");
}

void trouble()
{
	// each single write lost, on the way off and on: never a broken rule, and a second try brings the picture
	int most = 0;
	for (int dir = 0; dir < 2; dir++) for (int n = 1; n <= (dir ? most : 400); n++) {
		Chip c;
		IDisp d;
		ready(&c, &d);
		if (dir) CHECK(idSetPower(&d, false), "not off");
		const int from = c.writes;
		c.loseAt = n;
		idSetPower(&d, dir);
		if (!dir && c.loseAt) break;
		if (!dir && !d.on) CHECK(!c.power, "write %d lost on the way off: the panel keeps its power", n);
		most = c.writes - from > most ? c.writes - from : most;
		c.loseAt = 0;
		if (dir) CHECK(c.good(), "write %d lost on the way on: no second try", n);
		for (int i = 0; i < 3 && !c.good(); i++) { idSetPower(&d, false); idSetPower(&d, true); }
		CHECK(c.good(), "write %d lost on the way %s: dark for good", n, dir ? "on" : "off");
		CHECK(!c.broke, "write %d lost on the way %s: %s", n, dir ? "on" : "off", c.broke);
	}
	// the light, or the power, doesn't go off: the picture stays under the light; and nothing says it's off when it isn't
	{
		Chip c;
		IDisp d;
		ready(&c, &d);
		c.stuckLight = true;
		CHECK(!idSetPower(&d, false) && d.on && c.good() && d.g9.offFails == 1, "light stuck");
		KEPT(c);
		c.stuckLight = false; c.stuckPower = true;
		CHECK(!idSetPower(&d, false) && c.power, "power stuck");
		c.stuckPower = false;
		CHECK(idSetPower(&d, true) && c.good(), "not back after a stuck power");
	}
	// the panel stays silent, or its power doesn't come: no light, no power, no pipe left on, and an end
	for (int how = 0; how < 3; how++) {
		Chip c;
		IDisp d;
		ready(&c, &d);
		CHECK(idSetPower(&d, false), "not off");
		if (how == 0) c.deaf = true; else if (how == 1) c.stuck = true; else c.r[0x130040] = 1u << 31;
		const uint64_t t = c.now;
		CHECK(!idSetPower(&d, true) && !d.on && d.g9.onFails == 1, "came on (%d)", how);
		CHECK(!c.power && !(c.get(0xC7204) & 0xf) && !(c.get(0x7F008) >> 31), "half on (%d): %x", how, c.get(0xC7204));
		CHECK(c.now - t < 8000000, "%llu us", (unsigned long long)(c.now - t));
		KEPT(c);
		c.deaf = c.stuck = false; c.r[0x130040] = 0x4C000000;
		CHECK(idSetPower(&d, true) && c.good(), "not back (%d)", how);
		KEPT(c);
	}
	// gone in the middle: an end, and soon
	uint64_t longest = 0;
	for (int dir = 0; dir < 2; dir++) for (int n = 1; n < 400; n++) {
		Chip c;
		IDisp d;
		ready(&c, &d);
		if (dir) CHECK(idSetPower(&d, false), "not off");
		c.goneAt = n;
		const bool ok = idSetPower(&d, dir);
		if (!c.gone) break;
		CHECK(!dir || !ok, "on without a chip (%d)", n);
		if (c.now - c.goneTime > longest) longest = c.now - c.goneTime;
		CHECK(!c.broke, "gone at write %d: %s", n, c.broke);
	}
	CHECK(longest < 400000, "%llu us with a chip that is gone", (unsigned long long)longest);
	Chip c;
	IDisp d;
	ready(&c, &d);
	c.gone = true;
	const uint64_t t = c.now;
	const int w = c.writes;
	CHECK(!idSetPower(&d, false) && c.writes == w && c.now - t < 1000000, "%d writes to no chip", c.writes - w);
}
}

int main()
{
	clocks();
	handsOff(true);
	handsOff(false);
	interrupts();
	gone();
	offOn(false);
	offOn(true);
	sleeps();
	slowPanel();
	noClock();
	lateClock();
	refuses();
	tiled();
	fenceComesBack();
	trouble();
	puts("idisp broadwell: ok");
	return 0;
}
