// A Broadwell render engine for hgt's host tests: global table with 8-byte entries, ring, register images, and the three levels of a client's page tables, which it walks itself and
// remembers (tlb) until it is told to forget. What must not happen counts as a violation. Written against 3D-STATE's register facts, not against a real chip. SPDX-License-Identifier: MIT
#pragma once
#include "bdw_eu.h"
#include "../hgt.h"
#include "../hgt_regs.h"
#include "../hgt_eu.h"
#include "../hgt_kernels8.h"
#include "bdw_skip.h"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <unistd.h>
#include <vector>

enum : uint32_t { BORDER = 65536, GPR = 0x2600, OP_SPIN = 0x7e, OP_WORK = 0x7d, OP_LOOK = 0x7c, IMAGE_AT = 0x90 };       // OP_SPIN: never ends. OP_WORK: us in the next dword. OP_LOOK: GPR = what is at that address
struct Sim {
	Eus eus; bool runs = false;                              // the units' registers and local memories. runs: a client had a shader run, from then on the clearing's own programs run, too (slow)
	struct Work { uint64_t base[5] = {}; uint32_t curbe = 0, desc = 0; bool vfe = false, compute = false; std::vector<Eus::Thread> threads; } work;      // a client's commands
	std::map<uint32_t, uint32_t> reg;
	std::vector<uint64_t> own = std::vector<uint64_t>(HGT_GGTT_END, 0);
	uint64_t *gtt = own.data();
	std::map<uint64_t, uint32_t *> mem;             // bus page -> memory
	std::map<void *, uint64_t *> kept;              // what the driver has right now; what it keeps on purpose after a dead reset goes with the chip
	std::map<uint32_t, uint64_t> tlb;               // va page -> entry
	// The directories as they were when their registers were last written. A MacBookAir7,2 (start C, 12-30) went on through an entry that memory no longer held, past a TLB invalidation: only loading them
	// again helps. It doesn't always hold them (starts A, B and 7b), so what a driver may count on is neither the old entry nor the new one: here it always gets the old one. fresh: always the new one
	uint64_t dirs[4][512] = {}; bool fresh = false;
	uint32_t gpr = 0, ctx = 0;
	uint64_t latest = 0;                                    // a driver that is still trying then never comes back
	uint64_t t = 0, busyUntil = 0, nextBus = 0xfff00000ull, nextDir = 0;
	bool roIgnored = false;                                  // the chip lets clients write to read-only pages
	bool skip = false;                                       // clients' drawing and dispatches are passed over (bdw_skip.h), for programs in tests/qemu; off, they are refused as ever
	std::map<std::string, uint32_t> skipped; std::set<uint32_t> computed; uint32_t batches = 0, written = 0;       // by name; registers whose value would come from what was passed over; client batches that reached their end; stores done
	int violations = 0, allocs = 0, live = 0, roWrites = 0, faults = 0, irqs = 0, resets = 0, staleDirs = 0;
	static inline bool thin = false;                         // a reset clears nothing beyond the engine and the waiting threads: modes and TLB stay, as far as anybody has promised
	uint64_t asked = 0;                                      // whose shader has asked for a thread that hasn't started: every client's does, always. Only a reset forgets it
	bool hung = false, verbose = false, irq = false;
	// planted
	bool up = false; uint64_t upAt = 0, clearAt = 0;         // really awake; when the chip says so; when it has taken note of the release
	uint32_t wakeUs = 20, clearUs = 1; bool wakeNever = false, forgets = false; uint32_t naps = 0; bool lied = false; int lost = 0;      // lied: an odd answer said "awake" before it was: what the driver does until it is gets lost, as on a chip, and is no mistake of its own. forgets: its sleep loses the ring's registers
	bool never = false, ones = false, loseIrq = false, gdrstStuck = false, frozen = false, hangs = false;
	int lazyThread = -1, lazySlm = -1, lazyTimes = 1 << 30; uint32_t alsoAt = 0; int hole = -1;       // a thread, a local memory that the clearing job doesn't reach; a mark more, at that dword; an instruction of the clearing that does nothing, though it reads as if it were there
	std::vector<uint32_t> places; uint32_t asks = 0;       // the clearing job's next page tables, instead of any: it asks once for the place and once for the mark
	// An engine with an empty ring that still isn't as the books have it (a MacBookAir7,2, 2027-01-01): so many stops of the ring without the idle bit; so many writes of 0 to the head that don't stick
	int noIdle = 0, headStays = 0; bool idleMissed = false;
	int behind = 0; bool left = false;                       // so many times it stops for good behind the last number of a client's way out
	int behindClear = 0; bool cleared = false;              // the same behind the clearing's
	int flushStuck = 0;                                     // so many times what a client still has under way never ends: the first flush of its way out
	int saveStuck = 0, loadStuck = 0, kernelStuck = 0;      // so many times it hangs while a client's registers are written to memory (half of the image is), read from there, or the kernel's read
	uint32_t cantTake = 0;                                  // registers that no engine can take: each loading of them hangs
	bool kernels(uint32_t c1) const { return drv && (c1 & ~0xfffu) == drv->space[0].ctxGGTT << 12; }
	bool clients() const { return drv && ctx && ctx != drv->space[0].ctxGGTT << 12; }
	int mute = 0; bool muteLate = false;            // so many batches from now on get no answer (the clearing jobs aren't batches); late: when all of their commands are done
	int failAt = -1; uint32_t oddIn = 0; uint32_t oddReg = 0, oddValue = 0; int oddTimes = 0; uint64_t seed = 1;
	uint32_t writeCount = 0, loseWriteAt = 0;       // that one write to the global table gets lost
	const char *last = "";

	void bad(const char *why, uint64_t a = 0) { violations++; last = why; if (tell) tell(why, a); if (verbose) printf("  VIOLATION %s %llx\n", why, (unsigned long long)a); }
	uint32_t rnd() { seed = seed * 6364136223846793005ull + 1442695040888963407ull; return (uint32_t)(seed >> 33); }
	uint32_t *(*ram)(void *, uint64_t) = nullptr; void *ramOf = nullptr;     // tests/qemu: the pages are a virtual machine's
	uint64_t (*gttOf)(void *, uint32_t) = nullptr;                           // tests/qemu: the global table is another device's
	unsigned acted = 0;                                      // how often the driver met the planted fault
	void (*tell)(const char *, uint64_t) = nullptr;
	uint32_t *page(uint64_t bus) { if (ram) return ram(ramOf, bus & PTE_ADDR); auto i = mem.find(bus & PTE_ADDR); return i == mem.end() ? nullptr : i->second; }
	uint32_t *gg(uint32_t a)
	{
		const uint64_t e = a >> 12 < HGT_GGTT_END ? gttOf ? gttOf(ramOf, a >> 12) : gtt[a >> 12] : 0;
		uint32_t *p = e & 1 ? page(e) : nullptr;
		if (!p) { bad(e & 1 ? "global address whose entry names no memory" : "global address without an entry", e & 1 ? e : a); hung = true; static uint32_t none; return &none; }
		return p + (a >> 2 & 1023);
	}
	uint64_t pdp(uint32_t n) { return (uint64_t)reg[0x2274 + n * 8] << 32 | reg[0x2270 + n * 8]; }
	void holdDirs(uint32_t r) { if (r >= 0x2270 && r < 0x2290) { const uint32_t n = (r - 0x2270) / 8; if (const uint32_t *d = page(pdp(n))) memcpy(dirs[n], d, 4096); else memset(dirs[n], 0, 4096); } }
	uint32_t *walk(uint64_t va, bool write)
	{
		if (va >> 32) { bad("address above 4 GB", va); return nullptr; }
		if (!(reg[GFX_MODE] & PPGTT_ENABLE)) { bad("client's address without its paging"); return nullptr; }
		const uint32_t v = (uint32_t)(va >> 12);
		auto i = tlb.find(v);
		if (i == tlb.end()) {
			const uint32_t *d = page(pdp(v >> 18));
			if (!d) { bad("directory isn't memory of ours", pdp(v >> 18)); hung = true; return nullptr; }
			const uint64_t now = ((const uint64_t *)d)[v >> 9 & 511], pde = fresh ? now : dirs[v >> 18][v >> 9 & 511];
			if (pde != now) { if (!staleDirs++ && verbose) printf("  the chip still has the old directory entry of %x000\n", v); }
			const uint32_t *pt = pde & 1 ? page(pde) : nullptr;
			if (!pt) { faults++; hung = true; return nullptr; }
			i = tlb.emplace(v, ((const uint64_t *)pt)[v & 511]).first;
		}
		const uint64_t e = i->second;
		if (!(e & 1)) { faults++; hung = true; return nullptr; }
		uint32_t *p = page(e);
		if (!p) { bad("page was given back and is still used", va); hung = true; return nullptr; }
		if (write && !(e & 2) && !roIgnored) { roWrites++; return nullptr; }
		return p + (va >> 2 & 1023);
	}
	void pte(uint32_t r, uint32_t v) { if (++writeCount == loseWriteAt) return; uint64_t &e = gtt[(r - GSM) / 8]; e = r & 4 ? (e & 0xffffffff) | (uint64_t)v << 32 : (e & ~0xffffffffull) | v; }

	static uint32_t len(uint32_t c)
	{
		const uint32_t op = c >> 23;
		if (c >> 29 == 3) return (c & 0xff) + 2;
		return op == OP_WORK || op == OP_LOOK ? 2 : op < 0x10 || op == OP_SPIN ? 1 : (c & 0xff) + 2;
	}
	// lengths that this generation has: the engine reads on in the middle of a command otherwise
	void size(uint32_t c, uint32_t n) { if (len(c) != n) { bad("command of a wrong length", c); hung = true; } }
	// The units: whose data they hold (the low directory of that client), and what the clearing job has done
	uint64_t units = 0; int jobs = 0, slms = 0, l3 = 0;     // l3: flushed, emptied, flushed again: then its split may change
	bool secondClient = false;                              // a client's batch ran on units that hold another's data
	const Hgt *drv = nullptr;
	// The clearing job's commands, read from the global table. No unit's code runs here: the simulator knows both programs by their words and does what they are meant to do, so that they do it is
	// for a real chip to show (except after `runs`: bdw_eu.h). What it does check is everything around them: lengths, addresses, sizes, which units and memories the job asks for
	static bool ofUnits(uint32_t c) { const uint32_t k = c & 0xffff0000; return c >> 16 == PIPELINE_SELECT >> 16 || k == (PIPE_CONTROL & 0xffff0000) || k == MEDIA_STATE_FLUSH || k == (STATE_BASE_ADDRESS & 0xffff0000) || k == (MEDIA_VFE_STATE & 0xffff0000)
		|| k == (MEDIA_CURBE_LOAD & 0xffff0000) || k == (MEDIA_INTERFACE_DESCRIPTOR_LOAD & 0xffff0000) || k == (GPGPU_WALKER & 0xffff0000); }
	// One dispatch's groups to the places: with local memory each to a subslice of its own, else to whatever places are left
	void threads(Work &w, uint64_t code, uint64_t k, uint64_t out, uint32_t bytes, uint32_t groups, bool slm, bool client)
	{
		std::vector<bool> used(Eus::PLACES); for (const Eus::Thread &t : w.threads) used[t.place] = true;
		std::vector<uint32_t> words; uint32_t con[8] = {};
		for (uint32_t i = 0; i < 512; i++) { const uint32_t *p = walk(code + i * 4, false); if (!p) { bad("a program where nothing is", code); return; } words.push_back(*p); }
		if (!client && !slm && hole >= 0) words[hole * 4] = 126;
		for (uint32_t i = 0; i < 8; i++) if (const uint32_t *p = walk(k + i * 4, false)) con[i] = *p;
		for (uint32_t g = 0, place = 0; g < groups; g++) {
			if (slm) place = g * Eus::PER; else while (place < Eus::PLACES && used[place]) place++;
			if (place >= Eus::PLACES) { bad("more groups at once than places", groups); return; }
			used[place] = true;
			if ((int)place == lazyThread && lazyTimes) continue;
			Eus::Thread t; t.place = (int)place; t.code = words; t.bytes = bytes; t.slm = slm; t.mem = [this, out](uint64_t a, bool wr) { return walk(out + a, wr); };
			eus.start(t, g, con); w.threads.push_back(t);
		}
	}
	void clearing(uint32_t a)
	{
		Work w;
		slms = 0;
		for (int n = 0; !hung; n++) {
			uint32_t c[16] = {*gg(a)};
			const bool select = c[0] >> 16 == PIPELINE_SELECT >> 16;
			const uint32_t l = select ? 1 : c[0] >> 23 == OP_BATCH_END ? 1 : c[0] >> 29 == 3 ? (c[0] & 0xff) + 2 : c[0] ? 99 : 1;
			if (l > 16 || n > 60) { bad("the clearing job goes astray", c[0]); hung = true; return; }
			for (uint32_t i = 1; i < l; i++) c[i] = *gg(a + i * 4);
			a += l * 4;
			if (c[0] >> 23 == OP_BATCH_END) return;
			unit(c, l, w, false);
		}
	}
	// One command of the clearing job, or of a client's job of the same form (tests/marksjob.h)
	void unit(const uint32_t *c, uint32_t l, Work &w, bool client)
	{
		uint64_t (&base)[5] = w.base; uint32_t &curbe = w.curbe, &desc = w.desc; bool &vfe = w.vfe, &compute = w.compute;
		const bool select = c[0] >> 16 == PIPELINE_SELECT >> 16;
		auto want = [&](uint32_t n) { if (l != n) { bad("a clearing command of a wrong length", c[0]); hung = true; } return l == n; };
		auto at = [&](uint64_t va) { const uint32_t *p = walk(va, false); if (!p) { bad("the clearing job reads where nothing is", va); static const uint32_t none = 0; return none; } return *p; };
		auto is = [&](uint64_t va, const uint32_t *k, uint32_t n) { for (uint32_t i = 0; i < n; i++) if (at(va + i * 4) != k[i]) return false; return true; };			if (select) compute = (c[0] & 3) == 2;
			else switch (c[0] & 0xffff0000) {
			case 0: break;
			case PIPE_CONTROL & 0xffff0000: want(6); break;
			case MEDIA_STATE_FLUSH: want(2); if (!w.threads.empty()) { eus.run(w.threads); w.threads.clear(); if (eus.wrong) { bad(eus.wrong); eus.wrong = nullptr; hung = true; } } break;
			case STATE_BASE_ADDRESS & 0xffff0000:
				if (!want(16)) break;
				for (int i = 0; i < 5; i++) { const int d = i ? 2 + i * 2 : 1; if (!(c[d] & 1)) bad("a base that isn't set", i); base[i] = (uint64_t)c[d + 1] << 32 | (c[d] & ~0xfffu); }      // general, surface, dynamic, indirect, instructions
				for (int i = 12; i < 16; i++) if (c[i] != 0xfffff001) bad("a base with bounds", i);
				break;
			case MEDIA_VFE_STATE & 0xffff0000:
				if (!want(9)) break;
				if (c[3] >> 16 != 335) bad("not all threads", c[3] >> 16);
				if (c[4] & 3) bad("a slice left out");
				if (c[1] || c[2]) bad("scratch memory nobody asked for");
				if (!(c[3] >> 8 & 0xff) || !(c[5] >> 16) || (c[5] & 0xffff) < 2) bad("no room in the URB");
				vfe = true; break;
			case MEDIA_CURBE_LOAD & 0xffff0000: want(4); if (c[2] != 64 || c[3] & 63) bad("constants"); curbe = c[3]; break;
			case MEDIA_INTERFACE_DESCRIPTOR_LOAD & 0xffff0000: want(4); if (c[2] != 64 || c[3] & 63) bad("descriptors"); desc = c[3]; break;
			case GPGPU_WALKER & 0xffff0000: {
				if (!want(15)) break;
				if (!vfe || !compute) { bad("a dispatch without its state"); hung = true; break; }
				if (c[4] != 1u << 30 || c[2] || c[3] || c[5] || c[6] || c[8] || c[9] || c[11] || c[10] != 1 || c[12] != 1 || c[13] != 0xffff || c[14] != ~0u) bad("a dispatch of an odd form");
				const uint64_t d = base[2] + desc + (c[1] & 63) * 32, code = base[4] + at(d), k = base[2] + curbe;
				if (at(d + 4) || (at(d + 20) != 1 << 16) || (at(d + 24) & 0x3ff) != 1) bad("a descriptor of an odd form");
				const uint64_t s = base[1] + at(base[1] + (at(d + 16) & 0xffe0));
				if (s & 63) bad("a surface that isn't aligned");
				if (at(s) >> 29 != 4 || (at(s) >> 18 & 0x1ff) != 0x1ff || at(s + 36)) bad("a surface of an odd form");
				const uint64_t out = at(s + 32), bytes = ((at(s + 8) & 0x7f) | (at(s + 8) >> 16 & 0x3fff) << 7 | (uint64_t)(at(s + 12) >> 21) << 21) + 1;
				if (bytes < 0x1080) bad("the marks don't fit", bytes);
				if (reg[L3CNTLREG] != (1 | 16 << 1 | 32 << 11 | 16 << 18)) { bad("no local memory in the level 3 cache"); break; }
				if ((reg[CACHE_MODE_1] & 0x2840) != 0x40 || reg[CACHE_MODE_0] & HIZ_RAW_STALL_OPT_DISABLE) bad("a client's mode is still set");
				const uint32_t mark = at(k + 4);
				const int ro = roWrites;
				auto leave = [&](uint32_t dw) { if (uint32_t *p = walk(out + dw * 4, true)) { if (!runs) *p = mark; } else if (roWrites == ro) bad("a mark that can't be written"); };
				const uint32_t rest = 336 - 6;
				if (client) { runs = true; threads(w, code, k, out, (uint32_t)bytes, c[7], at(d + 24) >> 16 & 31, true); break; }
				if (runs) threads(w, code, k, out, (uint32_t)bytes, c[7], at(d + 24) >> 16 & 31, false);
				if (at(k + 12) != rest - 1 || at(k) || !mark) bad("constants of the clearing job");
				if (is(code, kClearSlm, sizeof kClearSlm / 4)) {
					if ((at(d + 24) >> 16 & 31) != 16) bad("not all of a local memory");
					if (c[7] != 6 || slms) bad("not every local memory", c[7]);
					slms = 1;
				} else if (is(code, kClear, sizeof kClear / 4)) {
					if (at(d + 24) >> 16 & 31) bad("local memory for a thread that has none");
					if (c[7] != rest || !slms) { bad("not every thread", c[7]); break; }
					// all run at once now: each says its place as the program makes it from sr0 (slice 14-15, subslice 12-13, unit 8-11, thread 0-2; bdw_eu.h)
					int no = 0, sl = 0; bool all = true;
					for (uint32_t slice = 0; slice < 2; slice++) for (uint32_t ss = 0; ss < 3; ss++) {
						const uint32_t sr = slice << 14 | ss << 12;
						if (sl++ == lazySlm && lazyTimes) all = false; else leave(0x410 + (sr >> 12 & 15));
						for (uint32_t t = 0; t < 56; t++) if (no++ == lazyThread && lazyTimes) all = false; else { const uint32_t x = Eus::sr((int)((slice * 3 + ss) * Eus::PER + t)); leave((x >> 5 & 0x7f8) | (x & 7)); }
					}
					leave(0x400);                                          // the last thread has started
					if (alsoAt) leave(alsoAt);
					if (!all) lazyTimes--; else { units = 0; jobs++; }
				} else bad("not the clearing programs");
				break; }
			default: bad("an unknown clearing command", c[0]); hung = true;
			}
	}
	void masked(uint32_t r, uint32_t v) { reg[r] = (reg[r] & ~(v >> 16)) | (v & v >> 16 & 0xffff); }
	void image(uint32_t a, bool save)
	{
		uint32_t at = a + IMAGE_AT;                      // no page before it, and the first directory's low half at dword 0x33: so said the MacBookAir7,2 (12-30). The order of the other seven is assumed
		for (uint32_t i = 0; i < 11; i++, at += 8) {
			const uint32_t r = i == 10 ? (uint32_t)L3CNTLREG : i == 9 ? (uint32_t)CACHE_MODE_1 : i == 8 ? (uint32_t)GPR : 0x2270 + (7 - i) * 4;
			if (save) { *gg(at) = r; *gg(at + 4) = i == 8 ? gpr : reg[r]; }
			else if (*gg(at) != r) { bad("register image without its form", a); }
			else if (i == 8) { gpr = *gg(at + 4); if (gpr == 0xdeadbeef) bad("half of a register image is loaded", a); if (cantTake && gpr == cantTake) { hung = true; acted++; return; } } else { reg[r] = *gg(at + 4); holdDirs(r); }
		}
	}
	void lri(const uint32_t *c, bool priv) { for (uint32_t i = 1; i + 1 < len(c[0]); i += 2) if (c[i] == GPR) gpr = c[i + 1]; else if (!priv) { if (c[i] == CACHE_MODE_1) masked(c[i], c[i + 1]); } else if (c[i] == L3CNTLREG) { if (l3 != 3) bad("the level 3 cache's split changes while it holds something"); reg[c[i]] = c[i + 1]; } else if (c[i] >= 0x2270 && c[i] < 0x2290) { reg[c[i]] = c[i + 1]; holdDirs(c[i]); } else masked(c[i], c[i + 1]); }
	// One command of a client while `skip` is on; how many dwords it had, 0: stop. State, drawing and dispatches are counted by name and nothing else. What the command streamer itself does with
	// memory is done, in its order: stores, copies, registers, the write behind a flush. A value that only a unit could know (time, samples, a counter, arithmetic) is never made up: nothing is
	// written, and that is counted under its own name
	uint32_t pass(uint32_t va, const uint32_t *c)
	{
		const uint32_t h = c[0], op = h >> 23;
		auto no = [&](const char *w) { bad(w, h); hung = true; return 0u; };
		auto put = [&](uint64_t a, uint32_t v) { if (uint32_t *q = walk(a, true)) { *q = v; written++; } };
		if (h >> 29 == 3) {
			const SkipCmd *s = nullptr;
			const uint32_t n = skipLen(h, &s);
			if (!n) return no(s ? "command of a wrong length" : "command that the test doesn't know");
			for (uint32_t i = 0; i < n; i++) if (!walk(va + i * 4, false)) return 0;
			if (s->cmd != PIPE_CONTROL >> 16) { skipped[s->name]++; return n; }
			if (c[1] & PC_TLB_INV) tlb.clear();
			switch (c[1] >> 14 & 3) {
			case 0: skipped["PIPE_CONTROL (nothing to wait for)"]++; break;
			case 1: skipped["PIPE_CONTROL (its number written, nothing was waited for)"]++; put(c[2], c[4]); put(c[2] + 4, c[5]); break;
			default: skipped[(c[1] >> 14 & 3) == 2 ? "PIPE_CONTROL (samples, NOT written)" : "PIPE_CONTROL (time, NOT written)"]++;
			}
			return n;
		}
		// lengths and flags: hgt_parse.cpp, hgtParseBatch for Gen8; genxml/gen80.xml MI_*
		const uint32_t n = op == OP_NOOP ? 1 : op == 0xc ? 1 : op == 0x1a ? (h & 0x3f) + 2 : (h & 0xff) + 2;
		auto is = [&](uint32_t want) { return n == want || no("command of a wrong length"); };
		for (uint32_t i = 0; i < n; i++) if (!walk(va + i * 4, false)) return 0;
		if (op != OP_NOOP && op != 0xc && op != 0x1a && op != 0x1c && h & MI_GLOBAL_GTT) return no("a client's command for the kernel's memory");
		auto dw = [&](uint32_t i) { const uint32_t *p = walk(va + i * 4, false); return p ? *p : 0; };
		auto load = [&](uint32_t r, uint32_t v) {
			computed.erase(r);
			if (r == GPR) gpr = v; else if (r == CACHE_MODE_1) masked(r, v);
			else if (r > GPR && r < GPR + 0x80) reg[r] = v;
			else skipped["register load (of a unit, not kept)"]++;
		};
		auto known = [&](uint32_t r) { return !computed.count(r) && r >= GPR && r < GPR + 0x80; };
		auto value = [&](uint32_t r) { return r == GPR ? gpr : reg[r]; };
		switch (op) {
		case OP_NOOP: break;
		case 0xc: skipped["MI_PREDICATE"]++; break;
		case 0x1a: skipped["MI_MATH"]++; for (uint32_t r = GPR; r < GPR + 0x80; r += 4) computed.insert(r); break;
		case OP_STORE_DW: if (!is(h & 1 << 21 ? 5 : n == 5 ? 5 : 4)) return 0; for (uint32_t i = 3; i < n; i++) put(c[1] + (i - 3) * 4, c[i]); break;
		case OP_LRI: if (n < 3 || !(n & 1)) return no("command of a wrong length"); for (uint32_t i = 1; i < n; i += 2) load(dw(i), dw(i + 1)); break;
		case OP_LRM: if (!is(4)) return 0; if (const uint32_t *q = walk(c[2], false)) load(c[1], *q); break;
		case 0x2a: if (!is(3)) return 0; if (known(c[1])) load(c[2], value(c[1])); else { computed.insert(c[2]); skipped["MI_LOAD_REGISTER_REG (of a value nobody computed)"]++; } break;
		case OP_SRM:
			if (!is(4)) return 0;
			if (h & 1 << 21) skipped["MI_STORE_REGISTER_MEM (under a condition nobody computed, NOT written)"]++;
			else if (!known(c[1])) skipped["MI_STORE_REGISTER_MEM (of a value nobody computed, NOT written)"]++;
			else put(c[2], value(c[1]));
			break;
		case 0x2e: if (!is(5)) return 0; if (const uint32_t *q = walk(c[3], false)) put(c[1], *q); break;
		case 0x1c: {
			if (!is(4)) return 0;
			const uint32_t *q = walk(c[2], false), k = h >> 12 & 7, b = c[1];
			if (!q) return 0;
			const uint32_t a = *q;
			if (!(k == 0 ? a > b : k == 1 ? a >= b : k == 2 ? a < b : k == 3 ? a <= b : k == 4 ? a == b : a != b)) return no("a wait that nothing here ends");
			break; }
		default: return no("command that the test doesn't know");
		}
		return n;
	}
	// what was passed over since power on, one line for each name
	template <class F> void account(F line) { char b[160]; for (auto &s : skipped) { snprintf(b, sizeof b, "SKIPPED %u %s", s.second, s.first.c_str()); line(b); } snprintf(b, sizeof b, "client batches that reached their end %u, dwords written by them %u, violations %d, faults %d, read-only %d", batches, written, violations, faults, roWrites); line(b); }
	void batch(uint32_t va)
	{
		const uint32_t *zeros = nullptr;
		if (mute && !muteLate) { mute--; acted++; hung = true; return; }
		if (units && units != pdp(0)) { secondClient = true; bad("a client finds another's data in the units"); }
		if (asked && asked != pdp(0)) { secondClient = true; bad("a thread that another client asked for starts in this one's time"); }
		units = asked = pdp(0);
		for (uint32_t n = 0; !hung; n++) {
			uint32_t c[16] = {};
			const uint32_t *p = walk(va, false);
			if (!p || n > 1000000) { hung = true; return; }
			if (!(va & 4095) && (p == zeros || !memcmp(p, p + 1, 4092)) && !*p) { zeros = p; va += 4096; if (!va) { hung = true; return; } continue; }        // a page of nothing is walked through
			c[0] = *p;
			for (uint32_t i = 1; i < len(c[0]) && i < 16; i++) { p = walk(va + i * 4, false); if (!p) return; c[i] = *p; }
			reg[RING_ACTHD] = va; reg[RING_IPEHR] = c[0];
			if (skip && c[0] >> 23 != OP_BATCH_END) { const uint32_t l = pass(va, c); if (!l) { hung = true; return; } va += l * 4; continue; }
			if (ofUnits(c[0])) { const uint32_t l = c[0] >> 16 == PIPELINE_SELECT >> 16 ? 1 : len(c[0]); if (l <= 16) unit(c, l, work, true); va += l * 4; continue; }
			switch (c[0] >> 23) {
			case OP_NOOP: break;
			case OP_BATCH_END: if (mute) { mute--; acted++; hung = true; return; } batches++; return;
			case OP_SPIN: hung = true; return;
			case OP_WORK: busyUntil = (busyUntil > t ? busyUntil : t) + c[1] * 1000ull; break;
			case OP_STORE_DW: if (c[0] & MI_GLOBAL_GTT) break; if (uint32_t *q = walk((uint64_t)c[2] << 32 | c[1], true)) *q = c[3]; break;
			case 0x2e: if (len(c[0]) != 5 || c[0] & 3 << 21 || c[2] || c[4]) bad("a copy of an odd form", c[0]); else if (const uint32_t *f = walk(c[3], false)) if (uint32_t *q = walk(c[1], true)) *q = *f; break;
			case OP_SRM: if (c[0] & MI_GLOBAL_GTT) break; if (uint32_t *q = walk(c[2], true)) *q = c[1] == GPR ? gpr : reg[c[1]]; break;
			case OP_LRI: lri(c, false); break;
			case OP_LOOK: if (uint32_t *q = walk(c[1], false)) gpr = *q; break;
			default: bad("command that the test doesn't know", c[0]); hung = true;
			}
			va += len(c[0]) * 4;
		}
	}
	void run()
	{
		while (!hung && !frozen && t >= busyUntil && reg[RING_CTL] & 1 && !(reg[RING_MI_MODE] & STOP_RING) && reg[RING_HEAD] != reg[RING_TAIL]) {
			if (hangs) { hung = true; acted++; return; }     // every job hangs, also behind a reset
			uint32_t c[32] = {}, h = reg[RING_HEAD], bytes = HGT_RING_PAGES * 4096;
			auto dw = [&](uint32_t i) { return *gg(reg[RING_START] + (h + i * 4) % bytes); };
			c[0] = dw(0);
			const uint32_t n = len(c[0]);
			if (n > 32) { bad("a command too long for the test", c[0]); hung = true; return; }
			for (uint32_t i = 1; i < n; i++) c[i] = dw(i);
			reg[RING_IPEHR] = c[0];
			if (c[0] >> 27 == PIPE_CONTROL >> 27) {
				size(c[0], 6);
				if (flushStuck && clients()) for (uint32_t i = n, k = 0; k < 8; k++) { const uint32_t x = dw(i); if (x >> 23 == OP_SET_CONTEXT && kernels(dw(i + 1))) { flushStuck--; hung = true; acted++; return; } if (x >> 23 != OP_STORE_DW && x >> 23 != OP_ARB_ON_OFF && x) break; i += len(x); }
				if (c[1] & PC_CS_STALL && c[1] & PC_DC_FLUSH) l3 = l3 == 2 ? 3 : 1; else if ((c[1] & (PC_STATE_INV | PC_CONST_INV | PC_TEX_INV | PC_INSN_INV)) == (PC_STATE_INV | PC_CONST_INV | PC_TEX_INV | PC_INSN_INV) && l3) l3 = 2; else l3 = 0;
				if (c[1] & PC_TLB_INV) { if (!(c[1] & PC_CS_STALL)) bad("TLB invalidation without a stall"); tlb.clear(); }
				if (c[1] & PC_QW_WRITE) { if (!(c[1] & PC_GLOBAL_GTT)) bad("write of the ring into a client's space"); uint32_t *q = gg(c[2]); q[0] = c[4]; q[1] = c[5]; }
			} else switch (c[0] >> 23) {
			case OP_NOOP: case OP_ARB_ON_OFF: break;
			case OP_USER_INTERRUPT: if (left && behind) { behind--; left = false; hung = true; acted++; return; } if (cleared && behindClear) { behindClear--; cleared = false; hung = true; acted++; return; } left = cleared = false; irqs++; if (!(reg[RING_IMR] & 1) && !loseIrq) irq = true; break;
			case OP_STORE_DW: size(c[0], 4); *gg(c[1]) = c[3]; break;
			case OP_SRM: size(c[0], 4); *gg(c[2]) = c[1] == GPR ? gpr : reg[c[1]]; break;
			case OP_LRI: lri(c, true); break;
			case OP_SET_CONTEXT: {
				size(c[0], 2);
				left = clients();
				if (saveStuck && clients() && kernels(c[1])) { saveStuck--; acted++; hung = true; const uint32_t keep = gpr; gpr = 0xdeadbeef; image(ctx, true); gpr = keep; return; }
				if (ctx) image(ctx, true);
				ctx = c[1] & ~0xfffu;
				if (int &n = clients() ? loadStuck : kernelStuck; n && !(c[1] & MI_RESTORE_INHIBIT)) { n--; acted++; hung = true; return; }
				if (!(c[1] & MI_RESTORE_INHIBIT)) image(ctx, false); else for (uint32_t i = 0; i < 8; i++) reg[0x2270 + i * 4] = 0;       // forgotten
				break;
			}
			case OP_BATCH_START:
				size(c[0], 3);
				if (!(c[0] & MI_BATCH_PPGTT) && !c[2] && (ram || (drv && drv->euBatch.cpu && gg(c[1]) == drv->euBatch.cpu))) { clearing(c[1]); cleared = true; break; }
				if (!(c[0] & MI_BATCH_PPGTT)) { bad("a privileged batch", c[1]); hung = true; break; }
				if (c[2]) bad("batch above 4 GB");
				batch(c[1]);
				break;
			default: bad("unknown command on the ring", c[0]); hung = true;
			}
			if (c[0] >> 27 != PIPE_CONTROL >> 27) l3 = 0;
			reg[RING_HEAD] = (h + n * 4) % bytes;
		}
	}
	void reset() { const uint32_t keep = reg[RESET_CTL]; for (uint32_t r : {RING_CTL, RING_HEAD, RING_TAIL, RING_START, GFX_MODE, RENDER_HWS_PGA}) found(r); for (uint32_t i = 0; i < 8; i++) reg[0x2270 + i * 4] = 0;
		if (!thin) for (uint32_t r : {CACHE_MODE_0, CACHE_MODE_1, L3CNTLREG, HDC_CHICKEN0, ROW_CHICKEN, GT_MODE}) found(r);       // the units keep what they hold: nobody promises that a reset clears it
		reg[RESET_CTL] = keep & ~3u; asked = 0; if (!thin) tlb.clear(); gpr = rnd(); ctx = 0; hung = false; busyUntil = 0; resets++; }
	bool awake(uint32_t r) { return r >= GT_DOMAIN_END || r == GDRST || r == FORCEWAKE_MT || up; }
	void wakes() { if (upAt && t >= upAt) { upAt = 0; up = true; lied = false; reg[FORCEWAKE_ACK] = 1; } if (clearAt && t >= clearAt) { clearAt = 0; if (!up) reg[FORCEWAKE_ACK] = 0; } }
	uint32_t rd(uint32_t r)
	{
		t += 50;
		wakes();
		if (ones) { acted++; return ~0u; }
		if (!awake(r)) { if (lied) { lost++; return 0; } bad("register of a sleeping engine", r); }
		run();
		if (oddTimes && (!oddReg || oddReg == r)) { oddTimes--; return oddReg ? oddValue : rnd(); }
		if (oddIn && !(rnd() % oddIn)) { const uint32_t v = rnd() & 1 ? rnd() : rnd() & 1 ? 0 : ~0u; lied |= r == FORCEWAKE_ACK && v & 1 && !up && upAt; return v; }
		if (r >= GSM) { const uint64_t e = gtt[(r - GSM) / 8]; return r & 4 ? e >> 32 : (uint32_t)e; }
		if (r == RING_MI_MODE && (hung || frozen)) acted++;
		if (r == RING_MI_MODE) {
			bool is = !hung && !frozen && t >= busyUntil && ((reg[r] & STOP_RING) || !(reg[RING_CTL] & 1) || reg[RING_HEAD] == reg[RING_TAIL]);
			if (is && noIdle) { is = false; idleMissed = true; acted++; }
			return (reg[r] & ~MODE_IDLE) | (is ? MODE_IDLE : 0);
		}
		return reg[r];
	}
	void wr(uint32_t r, uint32_t v)
	{
		t += 50;
		wakes();
		if (ones) return;
		if (!awake(r)) { if (lied) { lost++; return; } bad("register of a sleeping engine", r); }
		if (r >= GSM) return pte(r, v);
		switch (r) {
		case FORCEWAKE_MT: 
			masked(r, v);
			if (reg[r] & 1) { if (!up && !upAt) { if (wakeNever) acted++; else { upAt = t + wakeUs * 1000ull; if (wakeUs > 20) acted++; } } return; }
			if (reg[RING_CTL] & 1 && (reg[RING_HEAD] & HEAD_ADDR) != reg[RING_TAIL]) bad("let sleep with work on the ring");
			if (up && reg[0xa090] & RC6_ENABLE && reg[0xa090] & RC_HW_ENABLE) { naps++; acted += forgets; if (forgets) for (uint32_t x : {RING_CTL, RING_HEAD, RING_TAIL, RING_START}) reg[x] = 0; }
			up = false; upAt = 0; clearAt = t + clearUs * 1000ull;
			return;
		case RESET_CTL: masked(r, v & ~(RESET_READY << 16)); if (v == mEn(RESET_REQUEST)) { if (never) acted++; else reg[r] |= RESET_READY; } if (v == mDis(RESET_REQUEST)) reg[r] &= ~RESET_READY; return;
		case GDRST: if (!(v & GRDOM_RENDER)) return; if (!(reg[RESET_CTL] & RESET_READY)) bad("reset of an engine that isn't ready"); if (gdrstStuck) { reg[r] = v; return; } reset(); return;
		case RING_MI_MODE: case GFX_MODE: case RING_INSTPM: case CACHE_MODE_0: case CACHE_MODE_1: case GT_MODE: case HDC_CHICKEN0: case ROW_CHICKEN: case ROW_CHICKEN2: case HALF_SLICE_CHICKEN3: masked(r, v); break;
		case 0x4080: case 0x2220: case 0x2228: bad("a register of Haswell's", r); break;
		case L3CNTLREG: if (reg[RING_CTL] & 1) bad("the level 3 cache's split changes while the ring runs"); reg[r] = v; break;
		case RING_CTL: reg[r] = v; if (!(v & 1)) { ctx = 0; if (idleMissed) { idleMissed = false; noIdle--; } } break;
		case RING_HEAD: if (!v && reg[r] && headStays) { headStays--; acted++; } else reg[r] = v; break;
		default: reg[r] = v;
		}
		run();
	}
	bool alloc(uint32_t pages, HgtMem *m)
	{
		if (failAt >= 0 && allocs++ == failAt) return false;
		m->cpu = aligned_alloc(4096, pages * 4096ull); memset(m->cpu, 0, pages * 4096ull);
		m->bus = new uint64_t[pages]; m->pages = pages; m->handle = this;
		// directories of all clients differ above 4 GB only: whoever compares the low half takes one for the other. Far above all other pages
		uint64_t b = pages == 4 ? 0x7000 + ((++nextDir % 100 + 20) << 32) : 0;
		while (pages == 4 && mem.count(b)) b = 0x7000 + ((++nextDir % 100 + 20) << 32);
		for (uint32_t i = 0; i < pages; i++) { m->bus[i] = pages == 4 ? b + i * 4096 : (nextBus += 8192); mem[m->bus[i]] = (uint32_t *)((char *)m->cpu + i * 4096ull); }
		kept[m->cpu] = m->bus;
		live++;
		return true;
	}
	void free(HgtMem *m) { for (uint32_t i = 0; i < m->pages; i++) mem.erase(m->bus[i]); kept.erase(m->cpu); ::free(m->cpu); delete[] m->bus; live--; }
	~Sim() { for (auto &k : kept) { ::free(k.first); delete[] k.second; } }
	Sim(const Sim &) = delete;
	// What a MacBook Air 2017 (8086:1626 rev 09) holds behind its firmware, before any driver: read there with bdw-look on 2026-12-29. A reset going back to the same values is a guess
	static constexpr uint32_t asFound[][2] = {
		{LCPLL_CTL, 0x4c000000}, {THREAD_STATUS, 0x40030000}, {RP_STATE_CAP, 0x060614}, {FUSE2, 0x46000280}, {EU_DISABLE1, 0xffff0000}, {0x913c, 0xff}, {PAT_LO, 0x03030303}, {PAT_HI, 0x03030303},
		{GFX_MODE, 0x2800}, {RING_MI_MODE, MODE_IDLE}, {RING_IMR, ~0u}, {RING_INSTPM, 0x6080}, {RING_INSTDONE, 0xfffffffe}, {0x7100, ~0u}, {0xe160, ~0u}, {0xe164, ~0u},
		{CACHE_MODE_0, 4}, {CACHE_MODE_1, 0x180}, {L3CNTLREG, 0x60000060}, {HDC_CHICKEN0, 0x10}, {ROW_CHICKEN, 0xffff0302}, {ROW_CHICKEN2, 0xffff0001},
		{RPNSWREQ, 6u << 24}, {RPSTAT1, 0x48308}, {RP_CONTROL, 0xb92}, {0xa090, 0x90040000}, {0xa094, 0x40000}, {FORCEWAKE_MT, 0x10000}};
	static constexpr uint64_t foundEntry = 0x8c001001;     // the global table is full from the start: its last entry there
	void found(uint32_t r) { for (const auto &f : asFound) if (f[0] == r) { reg[r] = f[1]; return; } reg[r] = 0; }
	Sim() { for (const auto &f : asFound) reg[f[0]] = f[1]; units = 0xdead; }
	std::string said;                                       // the driver's lines, a line end after each
	static void say(void *c, const char *f, ...) { char b[256]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); ((Sim *)c)->said += b; ((Sim *)c)->said += '\n'; if (((Sim *)c)->verbose) printf("  hgt: %s\n", b); }
	HgtOps ops()
	{
		HgtOps o = {};
		o.ctx = this;
		o.rd = [](void *c, uint32_t r) { return ((Sim *)c)->rd(r); };
		o.wr = [](void *c, uint32_t r, uint32_t v) { ((Sim *)c)->wr(r, v); };
		o.now = [](void *c) { return ((Sim *)c)->t += 20; };
		o.delay = [](void *c, uint32_t us) { Sim *s = (Sim *)c; s->t += us * 1000ull; if (s->latest && s->t > s->latest) { printf("FAIL: the driver tries for ever\n"); fflush(stdout); _exit(1); } if (!s->ones) s->run(); };
		o.alloc = [](void *c, uint32_t n, HgtMem *m) { return ((Sim *)c)->alloc(n, m); };
		o.free = [](void *c, HgtMem *m) { ((Sim *)c)->free(m); };
		o.read = [](void *c, uint64_t b, void *to) { uint32_t *p = ((Sim *)c)->page(b); if (p) memcpy(to, p, 4096); return p != nullptr; };
		o.random = [](void *c) { Sim *s = (Sim *)c; const uint64_t r = (uint64_t)s->rnd() << 32 | s->rnd(); if (s->asks / 2 >= s->places.size()) return r; const uint32_t n = s->asks++; return n & 1 ? r : r / 1024 * 1024 + s->places[n / 2] - 1; };
		o.log = say;
		return o;
	}
};
