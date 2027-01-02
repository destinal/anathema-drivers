// SPDX-License-Identifier: MIT
// hgt: the 3D engine of Intel's Haswell graphics. See hgt.h.
//
// Rewritten for Anathema from Linux's i915 driver as OpenBSD carries it (openbsd/src f7752989, sys/dev/pci/drm/i915/gt):
// ring start and stop, directory load and context switch (intel_ring_submission.c), page tables (gen6_ppgtt.c, intel_gtt.h),
// flushes and breadcrumbs (gen6_engine_cs.c), stopping an engine (intel_engine_cs.c), reset (intel_reset.c), workarounds
// (intel_workarounds.c, intel_clock_gating.c), forcewake (intel_uncore.c), clock (intel_rps.c). The order of a client change is Anathema's.
// Those files are under MIT:
//
// Copyright (c) 2003-2023 Intel Corporation
// Copyright 2003 Tungsten Graphics, Inc., Cedar Park, Texas (i915_reg.h)
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
// documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
// rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to
// permit persons to whom the Software is furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice (including the next paragraph) shall be included in all copies
// or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
// WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS
// OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
// OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
#include "hgt.h"
#include "hgt_regs.h"
#include "hgt_eu.h"
#include "hgt_kernels.h"
#include "hgt_parse.h"

#define LOG(h, ...) (h)->ops.log((h)->ops.ctx, __VA_ARGS__)

namespace {

enum : uint32_t {                       // our GGTT range, in pages above the border
	P_RING = HGT_GUARD + 16, P_HWS = P_RING + HGT_RING_PAGES + 16, P_SCRATCH = P_HWS + 1, P_EUBATCH = P_SCRATCH + 8,
	P_CTX = 1024,                       // 32 pages a client
	P_PD = 65536,                       // 512 entries a client: directory entries, not mappings
	P_COPY = 131072,
	RING_BYTES = HGT_RING_PAGES * 4096, PART_DW = 8192,
#if HGT_GEN == 8
	JOB_DW = 256 + 3 * HGT_JOB_BATCHES, DIR_DW = 2, NOT_YET = ~0u,       // DIR_DW: dwords that name a directory. NOT_YET: not said by the chip yet (the high half of an address may well be 0)
	PT_SHIFT = 9,
#else
	JOB_DW = 64 + 2 * HGT_JOB_BATCHES, DIR_DW = 1, NOT_YET = 0,
	PT_SHIFT = 10,
#endif
	PT_MASK = (1 << PT_SHIFT) - 1,
};

// A register of an engine that sleeps or is being reset must not be touched: at best it reads as 0, at worst the read never
// ends and takes the PC along. GDRST and FORCEWAKE_MT, which lead out of that state, go around this check.
bool unpark(Hgt *h);
bool asleep(Hgt *h, uint32_t r)
{
	if (r >= GT_DOMAIN_END || h->awake || (h->parked && unpark(h))) return false;
	if (!h->st.asleep++) LOG(h, "register %x left alone: the engine sleeps", r);
	return true;
}
uint32_t rd(Hgt *h, uint32_t r) { return asleep(h, r) ? 0 : h->ops.rd(h->ops.ctx, r); }
void wr(Hgt *h, uint32_t r, uint32_t v) { if (!asleep(h, r)) h->ops.wr(h->ops.ctx, r, v); }
// What a register says that doesn't change by itself: the same twice in a row. A single odd answer (18 of them in 6 s once ended the engine of a chip that was well) must neither be
// written back nor decide about anybody's work
uint32_t steady(Hgt *h, uint32_t r)
{
	uint32_t v = rd(h, r);
	for (int i = 0; i < 100; i++) { const uint32_t w = rd(h, r); if (w == v) break; v = w; }
	return v;
}
void rmw(Hgt *h, uint32_t r, uint32_t clr, uint32_t set) { wr(h, r, (steady(h, r) & ~clr) | set); }
#if HGT_GEN == 8
typedef uint64_t Dir;
void ggtt(Hgt *h, uint32_t page, uint64_t e) { wr(h, GSM + page * 8 + 4, (uint32_t)(e >> 32)); wr(h, GSM + page * 8, (uint32_t)e); }       // nobody uses the entry meanwhile
uint64_t ggttIs(Hgt *h, uint32_t page) { const uint32_t lo = rd(h, GSM + page * 8); return (uint64_t)rd(h, GSM + page * 8 + 4) << 32 | lo; }
Dir ppDir(const HgtSpace *s, uint32_t n = 0) { return s->pd.bus[n]; }
#else
typedef uint32_t Dir;
void ggtt(Hgt *h, uint32_t page, uint32_t e) { wr(h, GSM + page * 4, e); }
uint32_t ggttIs(Hgt *h, uint32_t page) { return rd(h, GSM + page * 4); }
Dir ppDir(const HgtSpace *s) { return s->pdPage * 4 << 10; }
#endif
// The last entry is always the same: if it isn't there, the chip is silent and hasn't got what was just written either
void ggttFlush(Hgt *h) { if (ggttIs(h, HGT_GGTT_END - 1) != pteOf(h->scratch.bus[0])) h->unbound = true; wr(h, GFX_FLSH_CNTL, 1); rd(h, GFX_FLSH_CNTL); }  // the chip forgets the entries it has read
void barrier() { __asm__ volatile("mfence" ::: "memory"); }

bool until(Hgt *h, uint32_t r, uint32_t mask, uint32_t want, uint32_t us)      // it has to say so twice in a row, see steady()
{
	uint64_t end = h->ops.now(h->ops.ctx) + us * 1000ull;
	int more = 16;                                          // looks after the time is up. A single one isn't enough: the time may have gone by in a few looks (the VM or the thread stood), and that one may be odd
	for (bool once = false;;) {
		bool late = h->ops.now(h->ops.ctx) > end;
		if ((rd(h, r) & mask) == want) { if (once) return true; once = true; continue; }
		if (late && !more--) return false;
		once = false;
		h->ops.delay(h->ops.ctx, 1);
	}
}

bool alloc(Hgt *h, uint32_t pages, HgtMem *m) { return m->cpu || h->ops.alloc(h->ops.ctx, pages, m); }
void drop(Hgt *h, HgtMem *m) { if (m->cpu && !h->stuck) h->ops.free(h->ops.ctx, m); *m = HgtMem{}; }
void copy(void *d, const void *s, size_t n) { uint64_t *a = (uint64_t *)d; const uint64_t *b = (const uint64_t *)s; for (n /= 8; n--;) *a++ = *b++; }
void bind(Hgt *h, uint32_t page, const HgtMem *m) { for (uint32_t i = 0; i < m->pages; i++) ggtt(h, page + i, pteOf(m->bus[i])); }

bool forcewake(Hgt *h, bool on)
{
	h->awake = h->parked = false;
	if (!on) { h->released = true; h->ops.wr(h->ops.ctx, FORCEWAKE_MT, mDis(1)); return true; }
	if (rd(h, FORCEWAKE_ACK) == ~0u) return false;          // nobody there (power state D3, memory decoding off)
	if ((!h->up || h->released) && !until(h, FORCEWAKE_ACK, 1, 0, 50000)) LOG(h, "forcewake: ack stuck on");      // the answer still there may be the one to the request before
	h->released = false;                                    // not sooner: a try that ended above has not waited for it
	h->ops.wr(h->ops.ctx, FORCEWAKE_MT, mEn(1));
	h->awake = until(h, FORCEWAKE_ACK, 1, 1, h->deafNs ? 1000 : 50000) &&       // asked again: the request has stood all the time, this only looks
	            until(h, THREAD_STATUS, 7, 0, 5000);
	return h->awake;
}

// The engine may sleep whenever it has nothing to do, as under every other driver: held awake it keeps its voltage and its clock, and with it the whole processor out of its
// sleep states (MacBook Air 2017: 21 W at rest, no package sleep at all, 2026-12-31). Registers and the loaded client survive it, the chip keeps them in memory of the firmware's.
// A failure here ends the parking for this start; hgtPump then asks for the engine until it answers
bool unpark(Hgt *h)
{
	const uint64_t t = h->ops.now(h->ops.ctx);
	const bool ok = forcewake(h, true);
	const uint64_t took = h->ops.now(h->ops.ctx) - t;
	h->st.unparkNs += took;
	h->wokeNs = t + took;
	if (took > h->st.unparkNsMax) h->st.unparkNsMax = took;
	if (!ok) { h->st.unparkFails++; h->noPark = true; LOG(h, "the engine doesn't wake (ack %x threads %x): it isn't let sleep any more", rd(h, FORCEWAKE_ACK), rd(h, THREAD_STATUS)); }
	// Its ring is off: the firmware keeps no memory for the engine's registers. A job put there now would never run, and its program would be stopped for it after 10 s: hgtPump starts the engine anew
	else if (h->ringOn && !(rd(h, RING_CTL) & RING_VALID) && !(rd(h, RING_CTL) & RING_VALID)) { h->st.unparkFails++; h->noPark = h->forgot = true; LOG(h, "the engine forgot its ring while it slept: it is started anew and isn't let sleep any more"); }
	return ok;
}
bool canWake(Hgt *h) { return h->awake || (h->parked && unpark(h)); }

// A reset still runs, or nobody answers: only GDRST may be asked until it is over
bool resetting(Hgt *h) { return (h->ops.rd(h->ops.ctx, GDRST) | h->ops.rd(h->ops.ctx, GDRST)) & GRDOM_RENDER; }

// Resets the render engine. Until forcewake is acknowledged again only GDRST is read. False: it doesn't answer
bool resetEngine(Hgt *h)
{
	bool ok = canWake(h);
#if HGT_GEN == 8                                            // it has to say that it may be reset: without that the reset can take the PC down (i915, gen8_reset_engines)
	if (ok) {
		wr(h, RESET_CTL, mEn(RESET_REQUEST));
		ok = until(h, RESET_CTL, RESET_READY, RESET_READY, 2000) && rd(h, RESET_CTL) != ~0u;
		if (!ok) { LOG(h, "the engine isn't ready for a reset (%x)", rd(h, RESET_CTL)); wr(h, RESET_CTL, mDis(RESET_REQUEST)); }
	}
#endif
	h->awake = false;
	for (int i = HGT_GEN == 8; ok && i < 2; i++) {                     // the second waits for the first to have settled (i915)
		h->ops.wr(h->ops.ctx, GDRST, GRDOM_RENDER);
		uint64_t end = h->ops.now(h->ops.ctx) + 5000000;
		while ((ok = !(h->ops.rd(h->ops.ctx, GDRST) & GRDOM_RENDER)) == false && h->ops.now(h->ops.ctx) < end) h->ops.delay(h->ops.ctx, 1);
	}
	h->ops.delay(h->ops.ctx, 50);
	return ok;
}

#if HGT_GEN == 8
// What each register image begins with, and what the clearing job runs with whatever the client before has set. All of it is part of the image (Broadwell PRM vol 7, table of the image; vol 6)
const uint32_t kState8[][2] = {
	{ROW_CHICKEN, mEn(PARTIAL_INSTRUCTION_SHOOTDOWN_DISABLE | STALL_DOP_GATING_DISABLE)},
	{ROW_CHICKEN2, mEn(DOP_CLOCK_GATING_DISABLE)},
	{HALF_SLICE_CHICKEN3, mEn(SAMPLER_POWER_BYPASS_DIS)},
	{HDC_CHICKEN0, mEn(HDC_DONOT_FETCH_MEM_WHEN_MASKED | HDC_FORCE_NON_COHERENT | HDC_FORCE_CONTEXT_SAVE_RESTORE_NON_COHERENT | HDC_FENCE_DEST_SLM_DISABLE)},
	{CACHE_MODE_0, mDis(HIZ_RAW_STALL_OPT_DISABLE)},
	{CACHE_MODE_1, mEn(STC_OPT_4x4_DISABLE) | mDis(NP_PMA_FIX_ENABLE | NP_EARLY_Z_FAILS_DISABLE)},   // the checker lets a client set these two
	{GT_MODE, WIZ_HASHING_MASK << 16 | WIZ_HASHING_16x4},
	{L3CNTLREG, L3CNTLREG_VALUE},                           // the only one without a mask in its high half
};
#endif

// Lost by a reset of the render domain, so written after each one
void workarounds(Hgt *h)
{
#if HGT_GEN == 8                                            // Linux v4.9: gen8_init_workarounds, bdw_init_workarounds with the part for GT3, bdw_setup_private_ppat
	wr(h, PAT_LO, (uint32_t)PAT_VALUE);
	wr(h, PAT_HI, (uint32_t)(PAT_VALUE >> 32));
	wr(h, RING_INSTPM, mEn(INSTPM_FORCE_ORDERING));
	for (const auto &r : kState8) wr(h, r[0], r[1]);        // the ring is disabled and the engine was just reset: nothing in the level 3 cache that its new split could lose
#else
	rmw(h, GAC_ECO_BITS, 0, ECOBITS_PPGTT_CACHE64B);
	rmw(h, GAM_ECOCHK, 0, ECOCHK_PPGTT_WB | ECOCHK_ARB_PRIO_SOL);
	wr(h, ARB_MODE, mDis(ARB_MODE_SWIZZLE));                // i915 may have left it on; programs that compute tiled addresses count on off
	rmw(h, SQ_CHICKEN_MBC, 0, SQ_CHICKEN_MBC_SQINTMOB);     // WaCatErrorRejectionIssue
	wr(h, PREDICATE_RESULT_2, 0);                           // GT2: no lower slice
	wr(h, SCRATCH1, SCRATCH1_L3_ATOMICS_DISABLE);           // off until the level 3 cache has a part for data: without one they can take the whole PC down
	wr(h, ROW_CHICKEN3, mEn(ROW3_L3_ATOMICS_DISABLE));
	wr(h, L3SQCREG1, L3SQCREG1_VALUE);
	wr(h, L3CNTLREG2, L3CNTLREG2_VALUE);
	wr(h, L3CNTLREG3, L3CNTLREG3_VALUE);
	// As Mesa's hasvk does on Linux for a split with such a part, which ours has. Without it every atomic goes to memory: t1_15_atomics took 1.9 s instead of 0.1
	// The split and this are written here only, the same for everybody: the parser lets no client load any of these registers. Once refused, they stay off until the driver starts anew
	h->noSplit = h->noSplit || steady(h, L3CNTLREG2) != L3CNTLREG2_VALUE || steady(h, L3CNTLREG3) != L3CNTLREG3_VALUE;
	if (!h->noSplit) { wr(h, SCRATCH1, 0); wr(h, ROW_CHICKEN3, mDis(ROW3_L3_ATOMICS_DISABLE)); }
	else LOG(h, "the level 3 cache keeps another split (%x %x): atomics stay slow", rd(h, L3CNTLREG2), rd(h, L3CNTLREG3));
	rmw(h, FF_THREAD_MODE, FF_VS_REF_CNT_FFME, 0);          // WaVSRefCountFullforceMissDisable
	wr(h, HALF_SLICE_CHICKEN3, mEn(SAMPLE_C_PERFORMANCE));
#endif
#if HGT_GEN != 8
	wr(h, CACHE_MODE_0, mDis(HIZ_RAW_STALL_OPT_DISABLE));
	wr(h, GFX_MODE, mEn(TLB_INVALIDATE_EXPLICIT | REPLAY_MODE));
	wr(h, GT_MODE, WIZ_HASHING_MASK << 16 | WIZ_HASHING_16x4);
#endif
	wr(h, RING_MI_MODE, mEn(ASYNC_FLIP_PERF_DISABLE));
	wr(h, RING_IMR, h->irq ? ~GT_RENDER_USER : ~0u);
}

// The other half of the swizzling, once at bring-up. This bit is ours, the rest of TILECTL is the display's (agreed 2026-12-23): it only
// shows linear surfaces (AnathemaFB refuses a tiled one of the firmware's). A framebuffer that a fence shows as linear would change under
// its owner, so with a fence in use the bit stays
void swizzleOff(Hgt *h)
{
	const uint32_t t = steady(h, TILECTL);
	if (!(t & TILECTL_SWZCTL)) return;
	for (uint32_t i = 0; i < FENCES; i++) if (rd(h, FENCE0 + i * 8) & FENCE_VALID) { LOG(h, "TILECTL (%x) swizzles tiled memory and fence %u is in use: left on", t, i); return; }
	h->swizzled = true;
	wr(h, TILECTL, t & ~TILECTL_SWZCTL);
	LOG(h, "TILECTL %x -> %x: tiled memory isn't swizzled", t, rd(h, TILECTL));
}

// Asks for a clock. Without RP_CONTROL the request is ignored: the engine then stays at the step the firmware left (measured: 200 MHz, with 1250 asked for)
void clock(Hgt *h, uint32_t step)
{
	wr(h, RP_DOWN_TIMEOUT, 50000);
	wr(h, RP_IDLE_HYSTERSIS, 10);
	wr(h, RP_UP_EI, 12500); wr(h, RP_UP_THRESHOLD, 11875);  // only for interrupts that stay off
	wr(h, RP_DOWN_EI, 25000); wr(h, RP_DOWN_THRESHOLD, 21250);
	wr(h, RP_CONTROL, RP_CONTROL_ON);
	wr(h, RPNSWREQ, step << 24);
	wr(h, RP_INTERRUPT_LIMITS, step << 24);
}

// The engine's own sleep. A firmware that has set it up knows its chip: left as it is. Otherwise as i915 does it (gen8_rc6_enable, gen6_rc6_enable), without the deeper states Haswell lacks
void sleepStates(Hgt *h)
{
	const uint32_t is = steady(h, RC_CONTROL);
	if (is & RC_HW_ENABLE && is & RC6_ENABLE) return;
	if (!h->rcSet) h->rcWas = is;
	h->rcSet = true;
	wr(h, RC_CONTROL, 0);
	wr(h, RC_STATE, 0);
#if HGT_GEN == 8
	wr(h, RC6_WAKE_RATE, 40 << 16);
#else
	wr(h, RC1_WAKE_RATE, 1000 << 16);
	wr(h, RC6_WAKE_RATE, 40 << 16 | 30);
	wr(h, RC6PP_WAKE_RATE, 30);
#endif
	wr(h, RC_INTERVAL, 125000);
	wr(h, RC_IDLE_HYSTERESIS, 25);
	wr(h, RING_MAX_IDLE, 10);
	wr(h, RC_SLEEP, 0);
#if HGT_GEN == 8
	wr(h, RC6_THRESHOLD, 625);
	wr(h, RC_CONTROL, RC_HW_ENABLE | RC_TO_MODE | RC6_ENABLE);
#else
	wr(h, RC1E_THRESHOLD, 1000);
	wr(h, RC6_THRESHOLD, 50000);
	wr(h, RC6P_THRESHOLD, 150000);
	wr(h, RC6PP_THRESHOLD, 64000);
	wr(h, RC_CONTROL, RC_HW_ENABLE | RC_EI_MODE | RC6_ENABLE);
#endif
	LOG(h, "the engine's sleep was off (%x): on (%x)", is, rd(h, RC_CONTROL));
}

bool ringOff(Hgt *h)                                    // the ring has to be empty before it is turned off. False: its head didn't go to 0
{
	wr(h, RING_HEAD, steady(h, RING_TAIL));
	rd(h, RING_HEAD);
	wr(h, RING_CTL, 0);
	rd(h, RING_CTL);
	wr(h, RING_HEAD, 0);
	wr(h, RING_TAIL, 0);
	return until(h, RING_HEAD, HEAD_ADDR, 0, 200);
}
bool stopEngine(Hgt *h)
{
	wr(h, RING_MI_MODE, mEn(STOP_RING));
	bool idle = until(h, RING_MI_MODE, MODE_IDLE, MODE_IDLE, 2000);
	return ringOff(h) && idle;
}

// The ring is disabled: loads s's directory and starts from an empty ring. Gen8 has its directories from the ring: `load` comes first there
bool startEngine(Hgt *h, HgtSpace *s)
{
	wr(h, RENDER_HWS_PGA, (h->border + P_HWS) << 12);
	wr(h, RING_HWSTAM, ~0u);
	rd(h, RENDER_HWS_PGA);
#if HGT_GEN != 8
	wr(h, RING_INSTPM, mEn(TLB_INVALIDATE | SYNC_FLUSH));
	if (!until(h, RING_INSTPM, SYNC_FLUSH, 0, 2000)) { LOG(h, "TLB invalidation didn't finish"); return false; }     // entries of the client before: leads to a reset
#else
	(void)s;
#endif
	wr(h, RING_START, (h->border + P_RING) << 12);
#if HGT_GEN != 8
	wr(h, PP_DIR_DCLV, ~0u);                                // all 512 entries
	wr(h, PP_DIR_BASE, ppDir(s));
	rd(h, PP_DIR_BASE);
#endif
	wr(h, GFX_MODE, mEn(PPGTT_ENABLE));
#if HGT_GEN == 8                                            // Broadwell still counts: not changed without a run on one
	for (int i = 0; i < 1000 && (wr(h, RING_HEAD, 0), rd(h, RING_HEAD)); i++) h->ops.delay(h->ops.ctx, 10);
#else
	const uint64_t end = h->ops.now(h->ops.ctx) + 10000000;   // by the clock: how long a look takes is the chip's affair
	for (int more = 16; wr(h, RING_HEAD, 0), rd(h, RING_HEAD); h->ops.delay(h->ops.ctx, 10)) if (h->ops.now(h->ops.ctx) > end && !more--) break;      // more: see until()
#endif
	wr(h, RING_TAIL, 0);
	h->tail = h->ringDone = 0;
	if (!until(h, RING_HEAD, ~0u, 0, 200) || !until(h, RING_TAIL, ~0u, 0, 200)) return false;
	wr(h, RING_CTL, (RING_BYTES - 4096) | RING_VALID);
	if (!until(h, RING_CTL, RING_VALID, RING_VALID, 5000)) { h->silences++; return false; }       // no client can do that: it wasn't heard
	wr(h, RING_MI_MODE, mDis(STOP_RING));
	rd(h, RING_MI_MODE);
	return true;
}

// ---- writing into the ring

struct Out { uint32_t *p, scratch, hws; };
void put(Out &o, uint32_t v) { *o.p++ = v; }

Out begin(Hgt *h, uint32_t dwords)                          // room was checked: jobs are few and the ring starts anew at a change
{
	uint32_t *base = (uint32_t *)h->ring.cpu;
	if (h->tail + dwords * 4 + 8 > RING_BYTES) {
		while (h->tail < RING_BYTES) { base[h->tail / 4] = 0; h->tail += 4; }
		h->tail = 0;
	}
	return Out{base + h->tail / 4, (h->border + P_SCRATCH) << 12, (h->border + P_HWS) << 12};
}
void end(Hgt *h, Out &o)
{
	uint32_t *base = (uint32_t *)h->ring.cpu;
	if ((o.p - base) & 1) put(o, 0);                        // the tail counts in 8 bytes
	h->tail = (uint32_t)(o.p - base) * 4 % RING_BYTES;
	barrier();
	wr(h, RING_TAIL, h->tail);
}

#if HGT_GEN == 8
void pipe(Out &o, uint32_t flags, uint32_t addr, uint32_t v) { put(o, PIPE_CONTROL); put(o, flags); put(o, addr); put(o, 0); put(o, v); put(o, 0); }
void srm(Out &o, uint32_t r, uint32_t gg) { put(o, MI(OP_SRM, 2) | MI_GLOBAL_GTT); put(o, r); put(o, gg); put(o, 0); }
__attribute__((always_inline)) inline void store(Out &o, uint32_t gg, uint32_t v) { put(o, MI(OP_STORE_DW, 2) | MI_GLOBAL_GTT); put(o, gg); put(o, 0); put(o, v); }
__attribute__((always_inline)) inline void batch(Out &o, uint32_t va) { put(o, MI(OP_BATCH_START, 1) | MI_BATCH_PPGTT); put(o, va); put(o, 0); }       // in the client's own space, which is what takes its privileges away
#else
void pipe(Out &o, uint32_t flags, uint32_t addr, uint32_t v) { put(o, PIPE_CONTROL); put(o, flags); put(o, addr); put(o, v); }
void srm(Out &o, uint32_t r, uint32_t gg) { put(o, MI(OP_SRM, 1) | MI_GLOBAL_GTT); put(o, r); put(o, gg); }
__attribute__((always_inline)) inline void store(Out &o, uint32_t gg, uint32_t v) { put(o, MI(OP_STORE_DW, 2) | MI_GLOBAL_GTT); put(o, 0); put(o, gg); put(o, v); }
__attribute__((always_inline)) inline void batch(Out &o, uint32_t va) { put(o, MI(OP_BATCH_START, 0) | MI_BATCH_PPGTT | MI_BATCH_NON_SECURE); put(o, va); }
#endif
const uint32_t FLUSH = PC_RT_FLUSH | PC_DEPTH_FLUSH | PC_DC_FLUSH | PC_FLUSH_ENABLE | PC_CS_STALL | PC_QW_WRITE | PC_GLOBAL_GTT;
void flush(Out &o) { pipe(o, FLUSH, o.scratch, 0); }
// keepMedia: a job goes on whose compute state was said before. PC_MEDIA_CLEAR keeps that state out of all register images until the program says it anew: it would be gone after the
// next change of client, and a dispatch without it hangs the engine (HD 4600, 2026-12-23; manual, PIPE_CONTROL bit 16)
void invalidate(Out &o, bool keepMedia = false)
{
	pipe(o, PC_CS_STALL | PC_SCOREBOARD, 0, 0);             // must come before one that invalidates the state cache
	pipe(o, PC_CS_STALL | PC_QW_WRITE | PC_GLOBAL_GTT | PC_TLB_INV | PC_INSN_INV | PC_TEX_INV | PC_VF_INV | PC_CONST_INV | PC_STATE_INV | (keepMedia ? 0 : PC_MEDIA_CLEAR),
	     o.scratch, 0);
}
// Which directory the chip uses, into the status page from dword dw on. Gen8: both halves, as two directories may differ above 4 GB only
__attribute__((always_inline)) inline void srmDir(Out &o, uint32_t dw) { for (uint32_t i = 0; i < DIR_DW; i++) srm(o, PP_DIR_BASE + i * 4, o.hws + (dw + i) * 4); }
#if HGT_GEN == 8
// The four directories of s. A change of context without its registers (MI_RESTORE_INHIBIT) forgets them, so they come before and after each (i915, needs_pd_load_post)
void load(Out &o, const HgtSpace *s)
{
	for (uint32_t n = 4; n--;) {
		put(o, MI(OP_LRI, 1)); put(o, PP_DIR_BASE + n * 8 + 4); put(o, (uint32_t)(ppDir(s, n) >> 32));
		put(o, MI(OP_LRI, 1)); put(o, PP_DIR_BASE + n * 8); put(o, (uint32_t)ppDir(s, n));
	}
}
// kState8, from the ring. The level 3 cache may get a split only while nothing is in it: a flush, the read-only parts emptied, and a second flush that waits for that (PRM vol 7, "L3 Allocation and Programming")
void state8(Out &o)
{
	flush(o);
	pipe(o, PC_STATE_INV | PC_CONST_INV | PC_TEX_INV | PC_INSN_INV | PC_CS_STALL | PC_SCOREBOARD, 0, 0);
	flush(o);
	const uint32_t n = sizeof kState8 / sizeof *kState8;
	put(o, MI(OP_LRI, 2 * n - 1));
	for (const auto &r : kState8) { put(o, r[0]); put(o, r[1]); }
}
#else
__attribute__((always_inline)) inline void load(Out &, const HgtSpace *) {}
#endif
void crumb(Out &o, uint32_t v)
{
	pipe(o, FLUSH, o.hws + HGT_HWS_CRUMB * 4, v);
	put(o, MI(OP_USER_INTERRUPT, 0));
	put(o, 0);
}
#if HGT_GEN == 8
void setContext(Out &o, uint32_t page, uint32_t flags)      // the other engines aren't in use, and nobody has semaphores
{
	put(o, MI(OP_ARB_ON_OFF, 0));
	put(o, 0);
	put(o, MI(OP_SET_CONTEXT, 0));
	put(o, page << 12 | MI_MM_SPACE_GTT | flags);
	put(o, 0);
	put(o, MI(OP_ARB_ON_OFF, 1));
}
#else
void setContext(Out &o, uint32_t page, uint32_t flags)
{
	static const uint32_t other[3] = {VCS, BCS, VECS};
	put(o, MI(OP_ARB_ON_OFF, 0));                           // WaProgramMiArbOnOffAroundMiSetContext
	put(o, MI(OP_LRI, 5));
	for (uint32_t e : other) { put(o, e + PSMI_CTL); put(o, mEn(SLEEP_MSG_DISABLE)); }
	put(o, 0);
	put(o, MI(OP_SET_CONTEXT, 0));
	put(o, page << 12 | MI_MM_SPACE_GTT | flags);
	put(o, 0);
	put(o, MI(OP_LRI, 5));
	for (uint32_t e : other) { put(o, e + PSMI_CTL); put(o, mDis(SLEEP_MSG_DISABLE)); }
	srm(o, VECS + PSMI_CTL, o.scratch);               // a delay before the next change
	put(o, 0);
	put(o, MI(OP_ARB_ON_OFF, 1));
}
#endif

uint32_t hws(Hgt *h, uint32_t dw) { return ((volatile uint32_t *)h->hws.cpu)[dw]; }
bool passed(Hgt *h, uint32_t c) { return (int32_t)(hws(h, HGT_HWS_CRUMB) - c) >= 0; }
bool waitCrumb(Hgt *h, uint32_t c, uint32_t us)
{
	uint64_t t = h->ops.now(h->ops.ctx) + us * 1000ull;
	while (!passed(h, c)) {
		if (h->ops.now(h->ops.ctx) > t) return passed(h, c);
		h->ops.delay(h->ops.ctx, 1);
	}
	return true;
}
// What the chip stores in a dword that was NOT_YET. Its breadcrumb goes another way and may be there first
uint32_t stored(Hgt *h, uint32_t dw)
{
	for (int i = 0; i < 1000 && hws(h, dw) == NOT_YET; i++) h->ops.delay(h->ops.ctx, 1);
	return hws(h, dw);
}
__attribute__((always_inline)) inline void askDir(Hgt *h, uint32_t dw) { for (uint32_t i = 0; i < DIR_DW; i++) ((volatile uint32_t *)h->hws.cpu)[dw + i] = NOT_YET; }     // an old value must not pass for the new one
#if HGT_GEN == 8
__attribute__((always_inline)) inline Dir storedDir(Hgt *h, uint32_t dw) { const uint32_t lo = stored(h, dw); return (Dir)stored(h, dw + 1) << 32 | lo; }
#else
__attribute__((always_inline)) inline Dir storedDir(Hgt *h, uint32_t dw) { return stored(h, dw); }
#endif
// Everything after a reset, up to an engine running in the kernel's own space
bool bringUp(Hgt *h)
{
	workarounds(h);
	bind(h, h->border + P_RING, &h->ring);
	bind(h, h->border + P_HWS, &h->hws);
	bind(h, h->border + P_SCRATCH, &h->scratch);
	bind(h, h->border + P_EUBATCH, &h->euBatch);
	ggttFlush(h);
	h->cur = nullptr;
	stopEngine(h);
	if (!startEngine(h, &h->space[0])) { LOG(h, "ring doesn't start: ctl %x head %x tail %x start %x", rd(h, RING_CTL), rd(h, RING_HEAD), rd(h, RING_TAIL), rd(h, RING_START)); return false; }
	Out o = begin(h, JOB_DW);
	load(o, &h->space[0]);
	invalidate(o);
	setContext(o, h->space[0].ctxGGTT, MI_RESTORE_INHIBIT);
	load(o, &h->space[0]);
	crumb(o, ++h->crumb);
	end(h, o);
	if (!waitCrumb(h, h->crumb, 100000)) return false;
	h->cur = &h->space[0];
	return true;
}

// Gives the engine up. One more reset, so that it no longer reaches any memory
bool lose(Hgt *h, bool down = false)                    // down: it has been reset and not started since
{
	h->lost = true;
	if (canWake(h)) { stopEngine(h); down = resetEngine(h); }
	if (!down) h->stuck = true;                             // it may still run: it keeps its memory and its addresses, see hgtStop
	h->cur = nullptr;
	return false;
}

// Everybody's work waits meanwhile and goes on afterwards, but for the client that had the engine. One that doesn't come back at once is asked again for HGT_BACK_MS: whoever gives it up
// here takes WindowServer's device away, and what was a hiccup costs the user the session. While the PC starts, goes to sleep or wakes nobody can wait so long: HGT_BACK_POWER_MS. rested: with the engine stopped again, in nobody's space
bool leave(Hgt *h, bool patient = true);
bool reset(Hgt *h, bool rested = false, bool planned = false)      // planned: nothing is wrong, see enter()
{
	static const uint32_t pauseMs[] = {1, 5, 20, 100, 400, 900, 1000};
	const uint32_t last = sizeof pauseMs / sizeof *pauseMs - 1;
	const uint64_t since = h->ops.now(h->ops.ctx), most = (h->power ? HGT_BACK_POWER_MS : HGT_BACK_MS) * 1000000ull;
	for (uint32_t i = 0;; i++) {
		bool answers = !i || !resetting(h), down = false;
		if (i) h->awake = false;                        // that it's awake may have been one of the odd answers
		if (!i || (answers && forcewake(h, true))) {
			if (planned && !i) h->st.between++; else h->st.resets++;
			h->resetNs = h->ops.now(h->ops.ctx);
			stopEngine(h);
			answers = down = resetEngine(h);
			if (answers) ((volatile uint32_t *)h->hws.cpu)[HGT_HWS_CRUMB] = h->crumb;
			if (answers && forcewake(h, true) && !(down = false) && bringUp(h) && (!rested || leave(h, false))) {
				if (i) LOG(h, "reset: the engine is back at try %u, after %llu ms", i + 1, (unsigned long long)((h->ops.now(h->ops.ctx) - since) / 1000000));
				if (rested) h->cur = nullptr;
				return true;
			}
		}
		const uint32_t pause = pauseMs[i < last ? i : last];
		if (h->ops.now(h->ops.ctx) - since + pause * 1000000ull > most) {
			if (!answers) { LOG(h, "reset: no answer for %llu ms", (unsigned long long)((h->ops.now(h->ops.ctx) - since) / 1000000)); h->lost = h->stuck = true; return false; }
			LOG(h, "reset: the engine doesn't come back");
			return lose(h, down);
		}
		h->ops.delay(h->ops.ctx, pause * 1000);
	}
}

// ---- a chip that doesn't answer for a while
// Every register then reads zeros or ones, and what is written is gone. The engine itself goes on with what it has, but the next job handed over never reaches it. That isn't the fault of
// whoever has the engine, on a desktop mostly WindowServer: stopped like a program whose job never ends, it took the session along (HD 4600, 8 s of silence during a drag, 2026-12-27)

bool silent(Hgt *h) { for (int i = 0; i < 2; i++) { const uint32_t c = rd(h, LCPLL_CTL); if (c != ~0u && c & LCPLL_LOCK) return false; } return true; }     // its main clock's register answers whatever the engine does

// Do the engine's own registers say anything at all, while the rest of the chip answers? Where the ring starts is written by this driver alone (0 after a reset), no client can change it. What was
// read next to another answer is no proof against anybody (HD 4600, 2027-01-01: WindowServer "left something running", and the session was over)
bool babbles(Hgt *h) { for (int i = 0; i < 32; i++) { const uint32_t v = rd(h, RING_START); if (v && v != (h->border + P_RING) << 12) return true; } return false; }

void rebind(Hgt *h);
void answers(Hgt *h, uint64_t since)                    // again
{
	LOG(h, "the chip answers again after %llu ms", (unsigned long long)((h->ops.now(h->ops.ctx) - since) / 1000000));
	forcewake(h, true);
}

bool tooLong(Hgt *h, uint64_t since)
{
	const uint64_t t = h->ops.now(h->ops.ctx) - since;
	if (t <= (h->power ? HGT_BACK_POWER_MS : HGT_BACK_MS) * 1000000ull) return false;
	LOG(h, "the chip hasn't answered for %llu ms: given up", (unsigned long long)(t / 1000000));
	return h->lost = h->stuck = true;
}

bool hear(Hgt *h)                                       // waits until it answers. False: given up
{
	if (h->lost) return false;
	if (!silent(h)) return true;
	const uint64_t since = h->ops.now(h->ops.ctx);
	h->silences++;
	LOG(h, "the chip doesn't answer");
	do { if (tooLong(h, since)) return false; h->ops.delay(h->ops.ctx, 1000); } while (silent(h));
	answers(h, since);
	return true;
}

void settle(Hgt *h) { if (h->unbound && hear(h)) { LOG(h, "entries of the address table got lost: written again"); rebind(h); } }        // entries that got lost are written again before anything uses them

// Is what was last put on the ring unknown to the chip? No client can write these two registers
bool unknown(Hgt *h) { return (steady(h, RING_TAIL) ^ h->tail) & HEAD_ADDR || steady(h, RING_MI_MODE) & STOP_RING; }
void sendAgain(Hgt *h) { h->silences++; wr(h, RING_MI_MODE, mDis(STOP_RING)); wr(h, RING_TAIL, h->tail); }

bool came(Hgt *h, uint32_t us, bool patient = true)     // the last crumb. patient: also over a silence
{
	for (int i = 0;; i++) {
		if (waitCrumb(h, h->crumb, us)) return true;
		if (!patient || i == 3) return false;
		const uint32_t n = h->silences;
		if (!hear(h) || (n == h->silences && !unknown(h))) return false;
		if (unknown(h)) sendAgain(h);
	}
}

// Everything on the ring has been handed over, `came`: its last number is there. Stops the engine with the ring off; true: it stands and may be started again without a reset.
// Two things of real chips are no hang. i915 knows both (intel_engine_stop_cs, reset_prepare), and a MacBookAir7,2 lost WindowServer over one of them (2027-01-01):
// - the idle bit stays away although the ring is empty. Behind the last number there are only an interrupt and a dword of nothing to read, far less than a microsecond: whoever has head == tail
//   and the number after 2 ms has nothing left to do, whatever the bit says;
// - the head doesn't go to 0 when that is written. The whole stop again, for up to 20 ms (i915's measured bound); then only a reset helps, and nothing is lost by it: all that the
//   ring was given has ended and been written to memory. In the kernel's own space it is done here. After a client the answer is false and enter() does the whole of it: the kernel's own register
//   image was last written with that client's directory in it, and only reset() makes it anew (Haswell).
// Everything that tells why, each time something wasn't as it should be: read before anything was written, for the writes change it
void stood(Hgt *h, const char *what)
{
	const HgtStand &l = h->stand;
	const HgtSpace *s = h->cur;
	const uint64_t t = h->ops.now(h->ops.ctx);
	auto ago = [t](uint64_t at) { return at ? (long long)((t - at) / 1000) : -1ll; };
	char name[32] = "?";
	if (h->ops.name && s && s->owner.pid) h->ops.name(h->ops.ctx, s->owner.pid, name, sizeof name);
	LOG(h, "client %u (program %u, %s): %s", s ? s->idx : 0, s ? s->owner.pid : 0, name, what);
	LOG(h, "  before the stop: crumb %s head %x tail %x (written %x) mode %x ctl %x ipehr %x acthd %x", l.came ? "there" : "missing", l.head, l.tail, l.want, l.mode, l.ctl, l.ipehr, l.acthd);
	LOG(h, "  stopped %u times, now head %x mode %x ipehr %x; us since it came %lld, a reset %lld, the engine woke %lld", l.tries, rd(h, RING_HEAD), rd(h, RING_MI_MODE), rd(h, RING_IPEHR), ago(h->sliceNs), ago(h->resetNs), ago(h->wokeNs));
}
bool atRest(Hgt *h, bool came, bool patient)
{
	HgtStand &l = h->stand;
	l = HgtStand{};
	l.came = came;
	l.want = h->tail;
	for (uint32_t i = 0, n = h->silences; came; i++) {
		l.empty = until(h, RING_HEAD, HEAD_ADDR, h->tail, 200);
		l.idle = l.empty && until(h, RING_MI_MODE, MODE_IDLE, MODE_IDLE, 2000);
		if (l.idle || i || !patient || !hear(h) || (l.empty && n == h->silences)) break;
	}
	l.head = rd(h, RING_HEAD); l.tail = rd(h, RING_TAIL); l.mode = rd(h, RING_MI_MODE);
	l.ctl = rd(h, RING_CTL); l.ipehr = rd(h, RING_IPEHR); l.acthd = rd(h, RING_ACTHD);
	wr(h, RING_MI_MODE, mEn(STOP_RING));
	const bool idle = (l.idle || !came) && until(h, RING_MI_MODE, MODE_IDLE, MODE_IDLE, 2000);
	const uint64_t end = h->ops.now(h->ops.ctx) + 20000000;
	while (l.tries++, !(l.zero = ringOff(h)) && came && h->ops.now(h->ops.ctx) < end) wr(h, RING_MI_MODE, mEn(STOP_RING));
	l.told = true;
	if (!l.zero || !idle) {                                 // not even told to: nobody heard it
		l.told = steady(h, RING_MI_MODE) & STOP_RING && !(steady(h, RING_CTL) & RING_VALID);
		if (!l.told) { h->silences++; if (patient && hear(h)) l.told = l.zero = stopEngine(h); }
	}
	enum { LINES = 20 };                                    // of each kind: the numbers are counted for good
	if (!came) h->st.noEnd++;
	if (!came || !l.empty || !l.told) return false;
	if (!l.idle && h->st.noIdle++ < LINES) stood(h, "the engine doesn't say that it's idle, but its ring is empty: goes on");
	if (l.zero && l.tries > 1 && h->st.headAgain++ < LINES) stood(h, "the head went to 0 only after more than one stop: goes on");
	if (!l.zero) {
		if (h->st.headStuck++ < LINES) stood(h, "the head doesn't go to 0: a reset, with nothing lost");
		if (h->cur && h->cur->idx) return false;
		l.zero = resetEngine(h) && forcewake(h, true);
		if (l.zero) { h->resetNs = h->ops.now(h->ops.ctx); ((volatile uint32_t *)h->hws.cpu)[HGT_HWS_CRUMB] = h->crumb; workarounds(h); }
	}
	return l.zero;
}

HgtJob &at(Hgt *h, uint32_t i) { return h->job[h->order[i % HGT_JOBS]]; }
HgtPart &partAt(Hgt *h, uint32_t i) { return h->part[i % HGT_RING_JOBS]; }
uint32_t onRing(const Hgt *h) { return h->partPut - h->partDone; }
HgtJob *begun(Hgt *h)                                   // the job of which a part is on the ring and the rest isn't
{
	if (h->issued == h->done) return nullptr;
	HgtJob &j = at(h, h->issued - 1);
	return j.progDone < j.progLen ? &j : nullptr;
}
// A reset was needed for s though no job of it hung: which one within HGT_ODD_NS is it, up to the third? That one is too many
uint32_t tooOften(HgtSpace *s, uint64_t t)
{
	const uint32_t n = 1 + (s->odd[1] && t - s->odd[1] < HGT_ODD_NS) + (s->odd[0] && t - s->odd[0] < HGT_ODD_NS);
	s->odd[0] = s->odd[1]; s->odd[1] = t;
	return n;
}

bool keepNow(HgtSpace *s, uint64_t t)                   // is its second image too old? The first time there is none
{
	if (s->keptNs && (s->keptJob == s->completed || (s->completed > HGT_KEPT_JOBS && t - s->keptNs < HGT_KEPT_NS))) return false;
	s->keptNs = t; s->keptJob = s->completed;
	return true;
}

bool halfDone(Hgt *h, const HgtSpace *s)                // a part of a job of s has run and the rest hasn't, on the ring or waiting again: it counts on the registers the part left
{
	for (uint32_t i = h->done; i != h->put; i++) { const HgtJob &j = at(h, i); if (j.s == s && j.progDone && j.progDone < j.progLen) return true; }
	return false;
}

bool othersWait(Hgt *h)
{
	if (h->toSleep) return true;                            // the whole machine. A client that waits for its own job isn't somebody else
	for (uint32_t i = h->issued; i != h->put; i++) { HgtSpace *s = at(h, i).s; if (s && s != h->cur && !s->dead) return true; }
	const uint64_t t = h->ops.now(h->ops.ctx);              // turned away because others hold what it needs
	for (const HgtSpace &s : h->space) if (s.open && s.wantedAt && &s != h->cur && t - s.wantedAt < 20000000) return true;
	return false;
}

// Has this program had long jobs lately, more than one now and then? Nobody knows of a new one: it goes at once, unless its user's last new one had
bool isLong(const Hgt *h, const HgtProgram *p, uint64_t t)
{
	if (p->ran && p->jobs && p->since < t) t = p->since;    // what is known of it isn't forgotten while it waits for its turn
	return p->ran ? p->longUntil > t + 10 * HGT_LONG_FEW_NS : t < h->strictUntil && (h->strictUser == p->who.uid || h->strictUser == HGT_ANY_USER);
}

// The chip can't be taken from a running job. So that programs with long ones, however many, get no more than half of its time while others
// have short ones to do: after a long job the engine is kept for the short ones for as long as it took, but only while they have some
void ranFor(Hgt *h, HgtSpace *s, uint64_t t, uint64_t took)
{
	if (!s || !s->prog) return;
	HgtProgram *p = s->prog;
	const bool first = !p->ran;
	p->used += took;
	p->user->used += took;
	p->endedAt = p->since = p->user->endedAt = t;
	p->ran = true;
	s->jobNs = took > s->jobNs ? took : (s->jobNs * 3 + took) / 4;
	h->keepBusy += took;
	if (!isLong(h, p, t)) h->keepShort += took;
	if (took <= HGT_PICTURE_NS) return;
	p->longUntil = (p->longUntil > t ? p->longUntil : t) + 10 * took;
	if (p->longUntil > t + HGT_LONG_FOR_NS) p->longUntil = t + HGT_LONG_FOR_NS;
	p->longNs = took > p->longNs ? took : (p->longNs * 3 + took) / 4;
	h->keepFrom = t; h->keepBusy = h->keepShort = 0;
	h->shortUntil = (h->shortUntil > t ? h->shortUntil : t) + took;
	if (h->shortUntil > t + HGT_KEEP_NS) h->shortUntil = t + HGT_KEEP_NS;
	if (first) { h->strictUser = t < h->strictUntil && h->strictUser != p->who.uid ? HGT_ANY_USER : p->who.uid; h->strictUntil = h->shortUntil < t + HGT_HOLD_NS ? h->shortUntil : t + HGT_HOLD_NS; }
}
// Kept for programs with short jobs: while they use it. What it stands idle meanwhile is counted, so tiny jobs now and then don't keep it
struct Kept { bool any, desk; const HgtUser *one; uint64_t least; };       // desk: WindowServer is one of them; one: the user of all of them, nullptr: of several; least: what the one of them used who had the least
Kept keptForShort(Hgt *h, uint64_t t)
{
	Kept k = {};
	if (t >= h->shortUntil) return k;
	const int64_t idle = (int64_t)(t - h->keepFrom - h->keepBusy - (h->done != h->issued ? t - h->startNs : 0));
	if (idle > (int64_t)(HGT_IDLE_NS + HGT_IDLE_PER_USE * h->keepShort)) return k;
	for (const HgtProgram &p : h->program) if (p.refs && !isLong(h, &p, t) && (p.jobs || (p.ran && t - p.endedAt < HGT_NEXT_NS))) {
		k.one = !k.any || k.one == p.user ? p.user : nullptr;
		if (!k.any || p.user->used < k.least) k.least = p.user->used;
		k.desk = k.desk || p.who.uid == HGT_DESKTOP;
		k.any = true;
	}
	return k;
}
// Is this program held back for them? For long only if they are of another user who has had less; counted from its own last job, not from anybody's
bool held(const Hgt *h, const Kept &k, const HgtProgram *p, uint64_t t)
{
	if (!k.any || p->who.uid == HGT_DESKTOP || !isLong(h, p, t)) return false;
	if (!p->ran) return true;                               // strictUntil is the limit
	const uint64_t own = HGT_KEEP_PER_JOB * p->longNs;
	// Another user's: counted from the last long job, whoever's it was, or several programs with long jobs would take turns while each one's own time runs
	if (k.desk || (k.one != p->user && k.least < p->user->used)) return t < (p->endedAt > h->keepFrom ? p->endedAt : h->keepFrom) + own;
	return t < p->endedAt + (own < HGT_HOLD_NS ? own : HGT_HOLD_NS);
}
bool before(const HgtProgram *a, const HgtProgram *b) { return a->user != b->user ? a->user->used < b->user->used : a->used < b->used; }

// A client's slice: sliceUs, but less as soon as WindowServer waits, which may send a picture's jobs one after the other, each when the last is done: every one of them would wait for a whole slice
uint64_t sliceOf(Hgt *h)
{
	const uint64_t slice = h->sliceUs * 1000ull;
	if (slice <= HGT_DESK_SLICE_NS || (h->cur && h->cur->owner.uid == HGT_DESKTOP)) return slice;
	for (uint32_t i = h->issued; i != h->put; i++) if (const HgtSpace *s = at(h, i).s) if (s->owner.uid == HGT_DESKTOP && !s->hold && !s->dead) return HGT_DESK_SLICE_NS;
	return slice;
}

// The job of which the next part goes on the ring, nullptr: nothing now. One that waited is then the first of those that wait. A client keeps the engine for sliceUs, because a change costs more than
// most jobs; then it is the turn of the one that has had the least time, not of the one that asked first: that could have asked 64 times.
// What is on the ring can't be taken back, so while others wait only as much goes there as fits into the slice, and also else not
// much more than two jobs or two slices: somebody may come. The same for the parts of a job
HgtJob *choose(Hgt *h)
{
	const uint32_t n = onRing(h);
	const bool empty = !n;
	HgtJob *more = begun(h);                                // comes before all other jobs of its client
	if (more && more->bound) return n < HGT_RING_JOBS && !more->s->leaving ? more : nullptr;
	while (empty && h->issued != h->put && !at(h, h->issued).s) h->issued++, h->done++;       // dropped
	const uint64_t t = h->ops.now(h->ops.ctx), slice = sliceOf(h), spent = t - h->sliceNs;
	const Kept kept = keptForShort(h, t);
	uint32_t best = h->put, mine = h->put;
	bool others = false;
	for (uint32_t i = h->issued; i != h->put; i++) {
		HgtSpace *s = at(h, i).s;
		if (!s || (!s->dead && held(h, kept, s->prog, t))) continue;
		if (s == h->cur) { if (mine == h->put) mine = i; } else others = true;
		if (!s->hold && (best == h->put || before(s->prog, at(h, best).s->prog))) best = i;
	}
	if (h->cur && h->cur->hold) mine = h->put;
	if (n >= HGT_RING_JOBS) return nullptr;                 // some may be long, whatever those before were
	const bool full = !empty && ((others ? spent + (n + 1) * h->cur->jobNs > slice : n * h->cur->jobNs > 2 * slice + (t - h->startNs)) || h->cur->jobNs > HGT_LONG_NS || !h->cur->prog->ran);
	if (more) return full || h->everyCut || h->onePiece || more->s->hold || more->s->dead || more->s->leaving || held(h, kept, more->s->prog, t) ? nullptr : more;
	if (mine != h->put && (!others || spent <= slice)) best = mine;
	if (best == h->put || (!empty && (best != mine || full))) return nullptr;
	if (best != h->issued) h->st.kept++;
	uint8_t j = h->order[best % HGT_JOBS];
	for (uint32_t i = best; i != h->issued; i--) h->order[i % HGT_JOBS] = h->order[(i - 1) % HGT_JOBS];
	h->order[h->issued % HGT_JOBS] = j;
	{ HgtProgram *p = at(h, h->issued).s->prog; h->usedFloor = p->user->used; if (p->user->floor < p->used) p->user->floor = p->used; }       // never down: from there newcomers start, and one that waited long would let them all pass the others
	return &at(h, h->issued);
}

// Where the time of a change goes
void part(Hgt *h, int i) { uint64_t t = h->ops.now(h->ops.ctx); h->st.partNs[i] += t - h->partAt; h->partAt = t; }

// After a failure: where the engine was reading, whose directory it had, and what stands in memory for that address. The chip can go by an older entry: then the two don't fit together
void where(Hgt *h)
{
	const uint32_t at = rd(h, RING_ACTHD), lo = rd(h, PP_DIR_BASE), hi = HGT_GEN == 8 ? rd(h, PP_DIR_BASE + 4) : 0;
	const uint64_t dir = (uint64_t)hi << 32 | lo;
	const HgtSpace *s = nullptr;
	for (const HgtSpace &x : h->space) if (x.scratchPT.cpu && ppDir(&x) == dir) s = &x;
	const uint32_t d = at >> (PT_SHIFT + 12);
	const HgtMem *pt = s && d < HGT_PTS ? &s->pt[d] : nullptr;
#if HGT_GEN == 8
	if (s && d >= HGT_COPY_VA >> (PT_SHIFT + 12) && d - (HGT_COPY_VA >> (PT_SHIFT + 12)) < HGT_COPY_PTS) pt = &s->copyPT[d - (HGT_COPY_VA >> (PT_SHIFT + 12))];
#endif
	LOG(h, "  acthd %x head %x tail %x ipehr %x bbaddr %x instdone %x fault %x", at, rd(h, RING_HEAD), rd(h, RING_TAIL), rd(h, RING_IPEHR), rd(h, RING_BBADDR), rd(h, RING_INSTDONE), rd(h, RING_FAULT));
	LOG(h, "  directory loaded %llx, client %d's; for acthd memory has table %llx, entry %llx%s", (unsigned long long)dir, s ? (int)s->idx : -1, pt && pt->cpu ? (unsigned long long)pt->bus[0] : 0ull,
	    pt && pt->cpu ? (unsigned long long)((const volatile HgtPte *)pt->cpu)[at >> 12 & PT_MASK] : 0ull, s && s->stale ? ", changed since it was loaded" : "");
}

// Leaves the current client: its registers go into its image while its own directory is loaded (a register image can hold
// the directory's address: saved later it would hold the next client's), then the engine stops with the ring disabled.
bool leave(Hgt *h, bool patient)
{
	const uint32_t n = ++h->crumb;
	Out o = begin(h, JOB_DW);
	pipe(o, FLUSH, o.hws + HGT_HWS_QUIET * 4, n);           // nothing of the client is under way any more
	setContext(o, h->space[0].ctxGGTT, MI_RESTORE_INHIBIT);
	load(o, &h->space[0]);                                  // the client's tables are out of reach before anything of them can go back
	pipe(o, FLUSH, o.hws + HGT_HWS_SAVED * 4, n);           // its image is whole
	invalidate(o);
	crumb(o, n);
	end(h, o);
	const bool there = came(h, 50000, patient);
	part(h, 0);
	bool ended = atRest(h, there, patient);
	h->stand.saved = there || hws(h, HGT_HWS_SAVED) == n;
	h->stand.quiet = h->stand.saved || hws(h, HGT_HWS_QUIET) == n;
	if (h->cur) h->cur->torn = h->cur->idx && !h->stand.saved;      // enter() puts the one from before in its place
#if HGT_GEN != 8                                            // no manual of Broadwell's names this bit: enter() resets the engine instead
	// A shader may have asked for a thread that hasn't started: then no thread is there for the clearing to miss, and it would start in the next client's time. One bit tells: on the HD 4600
	// it said "busy" in all of 1.28 million readings between and during the links of a relay, half of them with no thread at all, and "at rest" in all of a resting engine (relaybits, 2026-12-23)
	if (!(rd(h, RING_INSTDONE) & INSTDONE_SPAWNER)) {
		h->st.spawnWaits++;
		if (!until(h, RING_INSTDONE, INSTDONE_SPAWNER, INSTDONE_SPAWNER, 2000)) { h->st.spawns++; LOG(h, "client %u: a thread it asked for hasn't started yet (instdone %x)", h->cur ? h->cur->idx : 0, rd(h, RING_INSTDONE)); h->stand.thread = true; ended = false; }
	}
#endif
	part(h, 1);
	return ended;
}

void dirEntry(Hgt *h, HgtSpace *s, uint32_t n, uint64_t bus)
{
#if HGT_GEN == 8
	(void)h;
	barrier();
	((volatile HgtPte *)s->pd.cpu)[n] = pdeOf(bus);
	barrier();
#else
	ggtt(h, s->pdPage + n, pdeOf(bus));
#endif
}

// Clears registers and shared local memory of the execution units and the URB, in the kernel's own space: no client can reach the
// job. Its commands lie in the GGTT, where no thread can write; what its threads read and write lies at another place each time, and so do
// the marks' value and table. Before: the ring is disabled and nobody's registers are live. After: the same.
// tries: 1 the first time. A hardware thread that isn't reached has something of the client on it that didn't end with its job (never seen
// on a real chip in 4 million clearings): the caller resets the engine, which ends it
// Broadwell (seen on a chip, HGT_CLEAR_PROVEN): a thread's stack pointer register isn't cleared: the chip writes it whenever it loads a thread (PRM vol 7, "Stack Pointer Register"), so a client reads its own.
// Scratch memory isn't either: it lies in the client's own space, and only its page tables keep it there.
bool clearEU(Hgt *h, uint32_t tries)
{
	enum { TABLE = PT_SHIFT + 12 };                         // what one page table covers
	uint64_t t = h->ops.now(h->ops.ctx);
	uint32_t seen = 0;
	for (uint32_t i = 0; i < tries && seen != EU_ALL; i++) {
		const uint64_t r = h->ops.random(h->ops.ctx);
		do h->mark = (uint32_t)h->ops.random(h->ops.ctx); while (!h->mark);
		if (h->euVa) hgtUnmap(h, &h->space[0], h->euVa, EU_PAGES);
		h->euVa = (uint32_t)(((r & 0x3ff) % (HGT_PTS - 1) + 1) << TABLE | ((r >> 10 & 0x3ff) % (PT_MASK + 1 - EU_PAGES + 1)) << 12);       // within one page table, which moves along
		HgtSpace *k = &h->space[0];
		HgtMem &pt = k->pt[h->euPde];
		if ((h->euVa >> TABLE) != h->euPde) {
			dirEntry(h, k, h->euPde, k->scratchPT.bus[0]);
			k->pt[h->euVa >> TABLE] = pt; pt = HgtMem{};
			h->euPde = h->euVa >> TABLE;
			dirEntry(h, k, h->euPde, k->pt[h->euPde].bus[0]);
			ggttFlush(h);
			settle(h);
		}
		hgtMap(h, k, h->euVa, h->eu.bus, EU_PAGES);
#if HGT_GEN == 8
		if (h->marksRO) for (uint32_t p = EU_MARKS / 4096; p < EU_PAGES; p++) ((volatile HgtPte *)k->pt[h->euPde].cpu)[((h->euVa >> 12) + p) & PT_MASK] = pteRO(h->eu.bus[p]);
#endif
		__builtin_memset(h->eu.cpu, 0, EU_PAGES * 4096);
		const uint32_t bytes = hgtClearJob((uint32_t *)h->euBatch.cpu, (uint32_t *)h->eu.cpu, h->euVa, h->mark, h->looks << i * 2, h->rest, (uint32_t)(r >> 20));
		h->clearOdd = false;
		if (bytes > 4096) return false;
		barrier();
		if (!startEngine(h, &h->space[0])) { h->clearOdd = true; return false; }
		part(h, 2);
		Out o = begin(h, JOB_DW);
#if HGT_GEN == 8
		invalidate(o);
		load(o, k);
		invalidate(o);
		state8(o);
		put(o, MI(OP_BATCH_START, 1)); put(o, (h->border + P_EUBATCH) << 12); put(o, 0);      // from the global table: the only batch that is
#else
		invalidate(o);
		put(o, MI(OP_LRI, 3));                              // the client may have changed these two
		put(o, CACHE_MODE_0); put(o, 0xffff0000);
		put(o, CACHE_MODE_1); put(o, 0xffff0000 | PIXEL_SUBSPAN_COLLECT_OPT_DISABLE);
		put(o, MI(OP_BATCH_START, 0) | MI_BATCH_NON_SECURE); put(o, (h->border + P_EUBATCH) << 12);
#endif
		flush(o);
		invalidate(o);
		crumb(o, ++h->crumb);
		end(h, o);
		const bool ended = came(h, 100000);
		part(h, 3);
		if (!atRest(h, ended, true)) {
			h->clearOdd = ended;                             // all of it was done, the engine only doesn't stop
			seen = hgtClearSeen((const volatile uint32_t *)h->eu.cpu, h->mark);
			LOG(h, "clearing the execution units: no end, %u threads and %u local memories seen%s (acthd %x ipehr %x instdone %x)", seen & 0xffff, seen >> 16 & 0x7fff, seen & EU_ODD ? ", and one at a place that this chip doesn't have" : "", rd(h, RING_ACTHD), rd(h, RING_IPEHR), rd(h, RING_INSTDONE));
			where(h);
			return false;
		}
		part(h, 4);
		seen = hgtClearSeen((const volatile uint32_t *)h->eu.cpu, h->mark);
		if (seen != EU_ALL) h->st.reclears++;
	}
	if (seen != EU_ALL) { LOG(h, "clearing the execution units: reached %u of %u threads and %u of %u local memories%s", seen & 0xffff, EU_THREADS, seen >> 16 & 0x7fff, EU_SLMS, seen & EU_ODD ? ", and one at a place that this chip doesn't have" : ""); return false; }
	h->residue = nullptr;
	h->st.clears++;
	h->st.clearNs += h->ops.now(h->ops.ctx) - t;
	return true;
}

// A change of client is paid by whoever it is made for: a tiny job costs the others far more than it runs, and whoever sends many from many connections would always have had the least
void charge(HgtProgram *p, uint64_t ns) { if (p) { p->used += ns; p->user->used += ns; } }

void blame(Hgt *h, HgtProgram *p, uint64_t ns);
void wrongDir(Hgt *h, const HgtSpace *s)                    // every time: what there is to know about it
{
	const uint64_t t = h->ops.now(h->ops.ctx);
	auto ago = [t](uint64_t at) { return at ? (long long)((t - at) / 1000) : -1ll; };
	LOG(h, "  the register now %x, dclv %x, crumb %s; us since the last change %lld, reset %lld, wake %lld (-1: none); change %llu, wrong before %llu; client's first try %s", rd(h, PP_DIR_BASE), rd(h, PP_DIR_DCLV),
	    passed(h, h->crumb) ? "there" : "missing", ago(h->sliceNs), ago(h->resetNs), ago(h->wakeNs), (unsigned long long)h->st.switches, (unsigned long long)h->st.badDir, h->twice == s ? "no" : "yes");
}
bool enter(Hgt *h, HgtSpace *s)
{
	uint64_t t = h->ops.now(h->ops.ctx);
	HgtProgram *pays = s->idx || !h->cur ? s->prog : h->cur->prog;       // to the kernel's own space: for the one who had it, which wants to unmap something
	settle(h);                                              // else its image and tables would be looked for in memory that may be somebody else's by now
	if (h->lost) return false;
	h->partAt = t;
	h->waitNs = 0;                                          // others have waited for the one who had it until now
	const uint32_t n = h->silences;
	auto quiet = [h, n] { return n != h->silences || silent(h) || babbles(h); };        // then nobody is to blame
	bool fresh = false;                                     // just reset
	if (h->cur && !leave(h)) {
		if (h->lost) return false;
		const HgtStand &l = h->stand;
		if (!l.came || !l.empty || !l.told || l.zero) stood(h, !l.came ? "the engine didn't come to rest: the way out of it has no end" : !l.told ? "the engine didn't come to rest: it didn't hear that it should" : !l.empty ? "the engine didn't come to rest: its ring isn't read to the end" :
		                                                              "the engine didn't come to rest: a thread hasn't started");       // the head has been told of
		if (h->cur->idx && !quiet()) {
			// Nothing was on the ring but its way out: every job that went there has ended. So it goes on behind the reset, except
			// - half of a long job is still to come: that counts on the registers it left (one whose saving was cut off);
			// - what it had under way didn't end, or its registers didn't go in, a third time within two minutes, see tooOften();
			// - a thread it asked for hasn't started
			HgtSpace *out = h->cur;
			const uint64_t now = h->ops.now(h->ops.ctx);
			const bool again = !l.quiet && tooOften(out, now) == 3;
			if (l.thread || again || (!l.saved && halfDone(h, out))) { h->st.endedFor++; out->dead = true; out->hangs++; blame(h, out->prog, now - t); }
			else if (!l.came) { if (h->st.outKept++ < 20) LOG(h, "client %u goes on behind a reset, its registers %s", out->idx, l.saved ? "are saved" : "are those it last came with"); }
			if (!l.came) { charge(out->prog, now - t); t = now; }        // not for whoever comes next
		}
		if (!reset(h, true)) return false;
		fresh = true;
	}
	h->cur = nullptr;
	bool other = s->idx && h->residue && h->residue != s && !h->keepResidue;
#ifdef HGT_MARKS_TEST_NEVER_SHIP
	other = other && !hgtMarksKept;
#endif
#if HGT_GEN == 8
	// A thread that a shader has asked for and that hasn't started yet is nowhere to be seen: the clearing finds no thread of it, and it would start in the next client's time. The PRM names no bit
	// that tells (INSTDONE isn't in volume 2c at all), and the clearing's own threads don't push it out: they hold every place, so it starts when the first of them ends. A reset of the render domain
	// empties the thread spawner's queue, so no other client comes in without one
	if (other && !fresh && !reset(h, true, true)) return false;
#else
	(void)fresh;
#endif
	if (other && !clearEU(h, 1)) {  // once more after a reset, then nobody gets the engine
		if (h->lost) return false;
		if (h->residue != HGT_NOBODY && !h->clearOdd && !quiet()) { LOG(h, "client %u (program %u) left something running", h->residue->idx, h->residue->owner.pid); h->residue->dead = true; h->residue->hangs++; blame(h, h->residue->prog, h->ops.now(h->ops.ctx) - t); }
		if (!reset(h, true)) return false;
		for (uint32_t m = h->silences, i = 0; !clearEU(h, 4); m = h->silences) {
			if (h->lost) return false;
			if ((m == h->silences && !h->clearOdd && !silent(h) && !babbles(h)) || i++ == 3) return lose(h);
			if (!reset(h, true)) return false;
		}
		h->cur = nullptr;
	}
	if (s->idx) h->residue = s;
	s->stale = false;
	if (s->torn) { copy(s->ctx.cpu, s->kept.cpu, HGT_CTX_PAGES * 4096); barrier(); s->torn = false; h->st.putBack++; }
	for (int i = 0; !startEngine(h, s); i++) {
		LOG(h, "client %u: ring doesn't start", s->idx);
		if (i == 3) return lose(h);
		if (!reset(h, true)) return false;
	}
	part(h, 5);
	askDir(h, HGT_HWS_DIR);
	barrier();
	Out o = begin(h, JOB_DW);
	flush(o);
	load(o, s);
	invalidate(o);
	setContext(o, s->ctxGGTT, MI_SAVE_EXT | MI_RESTORE_EXT);
	load(o, s);
	invalidate(o, true);                                    // its registers are back: a new job of it clears that itself
	srmDir(o, HGT_HWS_DIR);
	crumb(o, ++h->crumb);
	end(h, o);
	h->cur = s;
	if (s->idx && keepNow(s, h->ops.now(h->ops.ctx))) { copy(s->kept.cpu, s->ctx.cpu, HGT_CTX_PAGES * 4096); h->st.secondImages++; }      // while the engine reads it, too: nothing is written there before its way out
	// Nothing of the client runs before the chip has said that it uses the client's own directory
	const bool in = came(h, 50000);
	if (!in || storedDir(h, HGT_HWS_DIR) != ppDir(s)) {
		if (h->lost) return false;
		// The ring itself has read it, after the restore of the client's registers, on an engine that was stopped when the directory was written
		LOG(h, "client %u: directory %x instead of %x, head %x tail %x ipehr %x", s->idx, hws(h, HGT_HWS_DIR), (uint32_t)ppDir(s), rd(h, RING_HEAD), h->tail, rd(h, RING_IPEHR));
		wrongDir(h, s);
		h->st.badDir++;
		const bool nobody = quiet();
		bool out = false;
		if (nobody) ;
		else if (in) { out = h->twice == s; h->twice = s; }  // its image is as it was, and it has done nothing wrong: once more, from a reset
		else {
			// Its registers didn't get in. None of its jobs was there, so it may try again, twice
			h->st.loadAgain++;
			out = tooOften(s, h->ops.now(h->ops.ctx)) == 3;
			charge(pays, h->ops.now(h->ops.ctx) - t);
			if (out && s->idx) h->st.endedFor++;
		}
		if (out && s->idx) s->dead = true;
		if (reset(h) && !s->idx && (in ? !nobody : out)) lose(h);
		return false;
	}
	h->twice = nullptr;
	h->space[0].odd[0] = h->space[0].odd[1] = 0;            // whoever's registers went in, the engine works: only three failures of the kernel's own in a row end it
	part(h, 6);
	h->st.switches++;
	h->sliceNs = h->ops.now(h->ops.ctx);
	t = h->sliceNs - t;
	h->st.switchNs += t;
	charge(pays, t);
	if (t > h->st.switchNsMax) h->st.switchNsMax = t;
	return true;
}

// The next part of a job goes on the ring: up to the last mark that its client's `pieces` and the ring allow, or to its end
void issue(Hgt *h, HgtJob &j)
{
	const bool tests = h->everyCut || h->onePiece;
	const uint32_t most = tests ? 1 : j.s->pieces;
	auto prog = [&](uint32_t i) { i += j.progAt; return ((uint32_t *)h->chunk[i / HP_CHUNK].cpu)[i % HP_CHUNK]; };
	auto length = [](uint32_t c) { return HGT_GEN != 8 && c >> 23 == OP_BATCH_START ? 2 : (c & 0xff) + 2; };
	uint32_t to = j.progDone, marks = 0, marked = 0, kind = 0;
	for (uint32_t n; to < j.progLen && marks < most; to += n) {       // whole commands
		if (prog(to) == HP_MARK || prog(to) == HP_MARK_WALK) { n = 1; marks++; kind = prog(to); marked = to + 1; continue; }
		n = length(prog(to));
		if (to + n - j.progDone > PART_DW) break;
	}
	const bool last = to == j.progLen;
	if (!last && marks) to = marked;
	j.bound = !last && !marks;
	// Between two parts of dispatches the ring doesn't wait: else the units stand empty until the last group of the one part has ended, 7 % of the time with groups of 3 ms (measured). It only says that
	// all groups have been started. Before the job stops for others, `shut` waits for them
	const bool goesOn = j.open;
	j.open = !last && kind == HP_MARK_WALK && marks && !tests;
	Out o = begin(h, JOB_DW + to - j.progDone);
	if (!goesOn) invalidate(o, j.progDone);
	HgtPart &p = partAt(h, h->partPut);
	p.j = &j; p.crumb = ++h->crumb; p.last = last; p.pieces = j.progLen ? marks + last : 0;
	p.dirs = HGT_HWS_JOBS + p.crumb % (2 * HGT_RING_JOBS) * 2 * DIR_DW;
	askDir(h, p.dirs); askDir(h, p.dirs + DIR_DW);
	srmDir(o, p.dirs);
	while (j.progDone < to) {
		if (prog(j.progDone) == HP_MARK || prog(j.progDone) == HP_MARK_WALK) { j.progDone++; continue; }
		for (uint32_t n = length(prog(j.progDone)); n--; j.progDone++) put(o, prog(j.progDone));       // whole commands: an operand may look like a mark
	}
	for (uint32_t i = 0; h->unchecked && i < j.n; i++) batch(o, j.b[i].va);
	if (!j.open) flush(o);                                  // all of its threads have ended before the register is read again. An open one is looked at once more in `shut`
	srmDir(o, p.dirs + DIR_DW);
	if (!j.open) crumb(o, p.crumb);
	else { store(o, o.hws + HGT_HWS_CRUMB * 4, p.crumb); put(o, MI(OP_USER_INTERRUPT, 0)); put(o, 0); }
	end(h, o);
	p.ringEnd = h->tail;
	h->partPut++;
	h->st.parts++;
	h->issueNs = h->ops.now(h->ops.ctx);
}

// The end of a job's part that didn't wait for its groups: waits, looks at the directory again, and then others may come
void shut(Hgt *h, HgtJob &j)
{
	Out o = begin(h, JOB_DW);
	HgtPart &p = partAt(h, h->partPut);
	p.j = &j; p.crumb = ++h->crumb; p.last = false; p.pieces = 0;
	p.dirs = HGT_HWS_JOBS + p.crumb % (2 * HGT_RING_JOBS) * 2 * DIR_DW;
	askDir(h, p.dirs); askDir(h, p.dirs + DIR_DW);
	srmDir(o, p.dirs);
	flush(o);
	srmDir(o, p.dirs + DIR_DW);
	crumb(o, p.crumb);
	end(h, o);
	p.ringEnd = h->tail;
	h->partPut++;
	h->issueNs = h->ops.now(h->ops.ctx);
	j.open = false;
}

// Is there room on the ring for it, with what is lost when it doesn't fit before the end?
bool room(Hgt *h, const HgtJob &j)
{
	uint32_t part = j.progLen - j.progDone, want = (JOB_DW + (part < PART_DW ? part : PART_DW)) * 4 + 16, left = RING_BYTES - h->tail;
	if (!onRing(h)) h->ringDone = h->tail;
	return (want > left ? want + left : want) < RING_BYTES - ((h->tail - h->ringDone) & (RING_BYTES - 1));
}

bool fetch(void *c, uint32_t va, uint32_t *to)              // through the kernel's own copy of the client's page tables
{
	struct Both { Hgt *h; HgtSpace *s; } *b = (Both *)c;
#if HGT_GEN == 8
	if (va >= HGT_VA_SIZE) return false;
#endif
	const HgtMem &pt = b->s->pt[va >> (12 + PT_SHIFT)];
	HgtPte e = pt.cpu ? ((volatile HgtPte *)pt.cpu)[va >> 12 & PT_MASK] : 0;
#if HGT_GEN == 8
	uint64_t bus = e & PTE_ADDR;
#else
	uint64_t bus = (e & 0xfffff000u) | (uint64_t)(e & 0x7f0) << 28;
#endif
	return e && bus != b->s->scratch.bus[0] && b->h->ops.read(b->h->ops.ctx, bus, to);
}
uint32_t *chunk(void *c, uint32_t n) { Hgt *h = *(Hgt **)c; return n < HGT_COPY_PAGES / 256 ? (uint32_t *)h->chunk[n].cpu : nullptr; }    // hgtCheckBegin took those it needs

void copyBack(Hgt *h, HgtProgram *p, uint32_t at, uint32_t pages) { for (uint32_t i = 0; i < pages; i++) h->copyUsed[at + i] = 0; p->copy -= pages; }
#if HGT_GEN == 8
// The pages of a copy, read-only, in its own client's space and nowhere else; or out of it again. What the chip remembers of them after that leads to pages that only this client's copies ever use
// while its directory is loaded (chunkOf), and each job begins with forgetting it
void show(Hgt *h, HgtSpace *s, uint32_t at, uint32_t pages, bool on)
{
	for (uint32_t p = at; p < at + pages; p++) ((volatile HgtPte *)s->copyPT[p >> PT_SHIFT].cpu)[p & PT_MASK] = on ? pteRO(h->chunk[p / 256].bus[p % 256]) : pteOf(s->scratch.bus[0]);
	barrier();
}
bool copyTables(Hgt *h, HgtSpace *s, uint32_t at, uint32_t pages)
{
	for (uint32_t i = at >> PT_SHIFT; pages && i <= (at + pages - 1) >> PT_SHIFT; i++) if (!s->copyPT[i].cpu) {
		if (!alloc(h, 1, &s->copyPT[i])) return false;
		copy(s->copyPT[i].cpu, s->scratchPT.cpu, 4096);
		barrier();
		((volatile HgtPte *)s->pd.cpu)[2 * 512 + i] = pdeOf(s->copyPT[i].bus[0]);
		barrier();
		if (h->cur == s) s->stale = true;
	}
	return true;
}
// Room for a copy in pieces of memory that are this client's already, or nobody's
bool copyRoom(Hgt *h, const HgtSpace *s, uint32_t pages, uint32_t *at)
{
	for (int fresh = 0; fresh < 2; fresh++) for (uint32_t i = 0, k = 0; i < HGT_COPY_PAGES; i++) {
		const HgtSpace *o = h->chunkOf[i / 256];
		k = h->copyUsed[i] || (o != s && !(fresh && !o)) ? 0 : k + 1;
		if (k >= pages) { *at = i + 1 - k; return true; }
	}
	return false;
}
// Pieces without a job go back, but not those of the client that the chip has loaded
void copyFree(Hgt *h, const HgtSpace *of)                   // of: nullptr: everybody's
{
	for (uint32_t i = 0; i < HGT_COPY_PAGES / 256; i++) {
		HgtSpace *o = h->chunkOf[i];
		if (!o || o == h->cur || (of && o != of)) continue;
		uint32_t k = 0;
		while (k < 256 && !h->copyUsed[i * 256 + k]) k++;
		if (k == 256) h->chunkOf[i] = nullptr;
	}
}
#endif
void finish(Hgt *h, HgtJob &j)
{
	if (!j.s) return;
#if HGT_GEN == 8
	show(h, j.s, j.copyPage, j.shown, false);
	j.shown = 0;
#endif
	copyBack(h, j.s->prog, j.copyPage, j.copyPages);
	j.copyPages = 0;
	j.s->prog->jobs--;
	j.s->prog->user->jobs--;
	if (j.seq > j.s->completed) j.s->completed = j.seq;
	j.s = nullptr;
}

// What is on an account, of a program or a user, by now (hgt.h, HGT_LOST_*)
template <class Account> uint64_t lost(Account *u, uint64_t t)
{
	const uint64_t n = (t - u->lostAt) / HGT_LOST_WEARS;
	u->lost = n < u->lost ? u->lost - n : 0;
	u->lostAt = u->lost ? u->lostAt + n * HGT_LOST_WEARS : t;
	return u->lost;
}
bool owes(HgtProgram *p, uint64_t t)
{
	const bool a = lost(p->account, t) > HGT_LOST_FREE, u = lost(p->user, t) > 2 * HGT_LOST_FREE;
	if (!a) p->account->spent = 0;
	if (!u) p->user->spent = 0;
	return a || u;
}
void blame(Hgt *h, HgtProgram *p, uint64_t ns)
{
	if (!p || p->who.uid == HGT_DESKTOP) return;
	HgtAccount *a = p->account;
	const uint64_t t = h->ops.now(h->ops.ctx), had = lost(a, t);
	const bool was = owes(p, t);
	a->lost = had + ns < HGT_LOST_FREE + HGT_LOST_OVER ? had + ns : HGT_LOST_FREE + HGT_LOST_OVER;
	p->user->lost += a->lost - had;                         // what one program runs up in all never counts against the others
	if (p->user->lost > 2 * HGT_LOST_FREE + HGT_LOST_OVER) p->user->lost = 2 * HGT_LOST_FREE + HGT_LOST_OVER;
	if (!was && owes(p, t)) LOG(h, "program %u of user %u: others lost %llu ms to its jobs, %llu to all of the user's: until some of it has worn off they are stopped sooner while others wait", p->who.pid, p->who.uid, (unsigned long long)(a->lost / 1000000), (unsigned long long)(p->user->lost / 1000000));
}
// The longest that a job of this program is expected to take
uint64_t expected(const HgtProgram *p, uint64_t t)
{
	if (p->jobs && p->since < t) t = p->since;              // not forgotten while it waits for its turn
	return p->account->knownUntil > t && 2 * p->account->knownNs > HGT_USUAL_NS ? 2 * p->account->knownNs : HGT_USUAL_NS;
}
// Only from a job's end: one that had to be stopped says nothing about how long the program's jobs take
void endedBy(HgtProgram *p, uint64_t t, uint64_t took)
{
	if (took <= HGT_PICTURE_NS) return;
	HgtAccount *a = p->account;
	a->knownNs = took > a->knownNs || a->knownUntil <= t ? took : (a->knownNs * 3 + took) / 4;
	a->knownUntil = t + HGT_LONG_FOR_NS;
}
// How long the job that runs may take while others wait
uint64_t limit(Hgt *h, uint64_t t)
{
	const uint64_t most = h->jobMs * 1000000ull;
	if (!h->cur || !h->cur->prog) return most;
	if (!owes(h->cur->prog, t)) return most;
	const uint64_t e = h->cur->prog->account->spent >= HGT_SPENT_MOST || h->cur->prog->user->spent >= HGT_SPENT_MOST ? HGT_USUAL_NS : expected(h->cur->prog, t);
	return e < most ? e : most;
}

// Nothing more of s runs, its results can't be trusted. Nobody else was on the ring
void putOut(Hgt *h, HgtSpace *s)
{
	s->dead = true;
	for (uint32_t i = h->done; i != h->put; i++) if (at(h, i).s == s) finish(h, at(h, i));
	h->done = h->issued;
	h->partDone = h->partPut;
	h->silentNs = 0; h->again = 0;
	reset(h);
}

void hang(Hgt *h, const char *why, bool sooner = false)       // sooner: because of what it owes
{
	HgtSpace *s = h->cur;
	const uint64_t t = h->ops.now(h->ops.ctx), waited = h->waitNs ? t - h->waitNs : 0;
	if (h->st.hangs++ < 200 || !(h->st.hangs & 63)) {
		LOG(h, "client %u (program %u of user %u) stopped after %llu ms, others waited %llu: %s", s->idx, s->owner.pid, s->owner.uid, (unsigned long long)((t - h->startNs) / 1000000), (unsigned long long)(waited / 1000000), why);
		where(h);
	}
	ranFor(h, s, t, t - h->startNs);
	s->hangs++;
	if (s->prog && waited > HGT_USUAL_NS * 3 / 2 && owes(s->prog, t)) {
		s->prog->account->spent += s->prog->account->lost > HGT_LOST_FREE;
		s->prog->user->spent += s->prog->user->lost > 2 * HGT_LOST_FREE;
	}
	if (!sooner || (s->prog && lost(s->prog->account, t) <= HGT_LOST_FREE)) blame(h, s->prog, waited);      // or whoever takes a new program each time pays nothing
	if (waited && s->prog && s->owner.uid != HGT_DESKTOP) { // whoever starts it anew at once waits until those with short jobs have had half a second
		if (h->shortUntil < t + HGT_HOLD_NS) h->shortUntil = t + HGT_HOLD_NS;
		h->strictUser = s->owner.uid; h->strictUntil = t + HGT_HOLD_NS;
	}
	putOut(h, s);
}

// Did the chip use the client's directory before the job and after it? If not, what the job wrote may be in another client's memory. That can't be undone: the job has failed, its
// client is out, and so is the one whose directory it was, whose memory nobody can trust any more. False: that was so
bool ranAtHome(Hgt *h, const HgtPart &j)
{
	const Dir want = ppDir(h->cur), before = storedDir(h, j.dirs), after = storedDir(h, j.dirs + DIR_DW);
	if (before == want && after == want) return true;
#if HGT_GEN != 8                                            // nothing of the kind is known of Broadwell
	// Read while it changes: the right address, but bit 0 set, and the register right when asked a moment later. 970 times in 19 million readings around jobs, no wrong word or sum (2026-12-23, README).
	// The address names the space: such a job was at home
	if (!(((before ^ want) | (after ^ want)) & 0xffff0000) && until(h, PP_DIR_BASE, ~0u, want, 100)) {
		if (h->st.oddDir++ < 50) LOG(h, "client %u: directory read as %x before its job and %x after it, %x is right, and what the register says now", h->cur->idx, before, after, want);
		return true;
	}
#endif
	h->st.badDir++; h->st.wrongRuns++;
	LOG(h, "client %u RAN with directory %x, afterwards %x, not %x: its job has failed", h->cur->idx, (uint32_t)before, (uint32_t)after, (uint32_t)want);
	wrongDir(h, h->cur);
	for (uint32_t i = h->partDone; i != h->partPut; i++) for (uint32_t k = 0; k < 2; k++) {       // also those behind it on the ring
#if HGT_GEN == 8
		const uint32_t d = partAt(h, i).dirs + k * DIR_DW;
		const Dir dir = (Dir)hws(h, d + 1) << 32 | (hws(h, d) & ~4095u);
#else
		const uint32_t dir = hws(h, partAt(h, i).dirs + k) & ~(512 * 4096u - 1);
#endif
		for (HgtSpace &x : h->space) if (x.open && x.idx && &x != h->cur && ppDir(&x) == dir) { if (!x.dead) LOG(h, "  that is client %u's (program %u): it is out, too", x.idx, x.owner.pid); x.dead = true; }
	}
	putOut(h, h->cur);
	return false;
}

void dropSpace(Hgt *h, HgtSpace *s)
{
	if (s->prog && !--s->prog->refs) {                      // what it used counts for whoever comes after it, or one new program after the other would always have had the least
		s->prog->user->floor += s->prog->used - s->prog->given;
		s->prog->user->refs--;
		s->prog->account->refs--;
		*s->prog = HgtProgram{};
	}
	for (uint32_t i = 0; i < HGT_PTS; i++) drop(h, &s->pt[i]);
#if HGT_GEN == 8
	copyFree(h, s);
	for (HgtMem &m : s->copyPT) drop(h, &m);
	drop(h, &s->pd);
#endif
	drop(h, &s->scratchPT);
	drop(h, &s->scratch);
	drop(h, &s->ctx);
	drop(h, &s->kept);
	__builtin_memset((void *)s, 0, sizeof *s);              // 16 KB: a temporary would be the whole of a kernel stack
}

// What entry p of ours holds while it leads nowhere. In the directories that is a table, `empty`: an engine that never answered its reset may still have the directory of a client that is gone.
// The scratch page in the place of a table wouldn't do: what lies in it aren't entries
HgtPte nowhere(const Hgt *h, uint32_t p)
{
#if HGT_GEN != 8
	if (p - h->border - P_PD < HGT_SPACES * 512) return pdeOf(h->empty.bus[0]);
#endif
	(void)p;
	return pteOf(h->scratch.bus[0]);
}

void unbindSpace(Hgt *h, uint32_t i)
{
	for (uint32_t k = h->border + P_PD + i * 512, n = 512; HGT_GEN != 8 && n--; k++) ggtt(h, k, nowhere(h, k));
	for (uint32_t k = h->border + P_CTX + i * 32, n = HGT_CTX_PAGES; n--; k++) ggtt(h, k, nowhere(h, k));
}

void bindSpace(Hgt *h, HgtSpace *s)                         // its register image and directory
{
	bind(h, s->ctxGGTT, &s->ctx);
#if HGT_GEN != 8
	for (uint32_t k = 0; k < 512; k++) ggtt(h, s->pdPage + k, pdeOf(s->pt[k].cpu ? s->pt[k].bus[0] : s->scratchPT.bus[0]));
#endif
}

void rebind(Hgt *h)                                         // all that changes while the driver runs
{
#if HGT_GEN != 8                                            // the copies aren't in the global table there
	for (uint32_t i = 0; i < HGT_COPY_PAGES / 256; i++) if (h->chunk[i].cpu) bind(h, h->border + P_COPY + i * 256, &h->chunk[i]);
#endif
	for (uint32_t i = 0; i < HGT_SPACES; i++) {
		HgtSpace &s = h->space[i];
		if (s.ctx.cpu && s.scratchPT.cpu) { bindSpace(h, &s); continue; }       // also one that is just being opened
		unbindSpace(h, i);
	}
	h->unbound = false;
	ggttFlush(h);
}

// The engine stopped and reset, without an address of ours and at its lowest clock
void off(Hgt *h)
{
	stopEngine(h);
	if (!resetEngine(h)) { h->stuck = h->lost = true; return; }     // it forgets every address it had
	if (!forcewake(h, true)) return;
	wr(h, RENDER_HWS_PGA, 0);
	if (uint32_t c = steady(h, RP_STATE_CAP) >> 16 & 0xff) wr(h, RPNSWREQ, c << 24);
	wr(h, RP_CONTROL, 0);
	if (h->rcSet) wr(h, RC_CONTROL, h->rcWas);
	h->rcSet = h->rcKnown = h->slow = false; h->deafNs = 0;
}

int newSpace(Hgt *h, uint32_t i)
{
	HgtSpace *s = &h->space[i];
	s->idx = i;
	s->pdPage = h->border + P_PD + i * 512;
	s->ctxGGTT = h->border + P_CTX + i * 32;
	if (!alloc(h, HGT_CTX_PAGES, &s->ctx) || (i && !alloc(h, HGT_CTX_PAGES, &s->kept)) || !alloc(h, 1, &s->scratch) || !alloc(h, 1, &s->scratchPT)
#if HGT_GEN == 8
	    || !alloc(h, 4, &s->pd)
#endif
	    ) { dropSpace(h, s); return HGT_ENOMEM; }
	if (i && h->golden.cpu) {                               // the image carries its owner's directory along: this client's instead
		copy(s->ctx.cpu, h->golden.cpu, HGT_CTX_PAGES * 4096);
		uint32_t *d = (uint32_t *)s->ctx.cpu;
		for (uint32_t k = 0; k < h->goldenDirs; k++) {
#if HGT_GEN == 8
			d[h->goldenDir[k]] = (uint32_t)(ppDir(s, k / 2) >> (k & 1 ? 32 : 0));
#else
			d[h->goldenDir[k]] = ppDir(s);
#endif
		}
	}
	for (uint32_t k = 0; k <= PT_MASK; k++) ((HgtPte *)s->scratchPT.cpu)[k] = pteOf(s->scratch.bus[0]);
#if HGT_GEN == 8
	for (uint32_t k = 0; k < 4 * 512; k++) ((HgtPte *)s->pd.cpu)[k] = pdeOf(s->scratchPT.bus[0]);     // also where the parser lets no address through: a shader can form any
#endif
	barrier();
	bindSpace(h, s);
	ggttFlush(h);
	s->open = true;
	s->jobNs = h->sliceUs * 250;                            // a guess until its first job is done
	s->pieces = 1;
	return HGT_OK;
}

} // namespace

#if HGT_GEN == 8
bool hgtProbe(uint16_t d) { return d == 0x1626; }           // HD 6000, GT3
#else
bool hgtProbe(uint16_t d) { return d == 0x0412 || d == 0x0416 || d == 0x041a || d == 0x0a16 || d == 0x0d12; }  // GT2 only
#endif

#if HGT_GEN == 8
// Stages of a first start (HgtOps::step). 1 only reads, and only what answers without forcewake; 2 forcewake and the engine's own registers, read;
// 3 our part of the global table; 4 the engine's reset; 5 its set-up and ring; 6 the clock step; 7 is the caller's
static bool go(Hgt *h, uint32_t stage, const char *what) { return !h->ops.step || h->ops.step(h->ops.ctx, stage, what); }
static uint64_t entryIs(Hgt *h, uint32_t p) { return rd(h, GSM + p * 8) | (uint64_t)rd(h, GSM + p * 8 + 4) << 32; }
static void look(Hgt *h)
{
	uint32_t fences = 0;
	for (uint32_t i = 0; i < FENCES; i++) fences |= (rd(h, FENCE0 + i * 8) & FENCE_VALID) << i;
	LOG(h, "look: main clock %x, forcewake ack %x, threads %x, steps %x, tiling %x, fences %x", rd(h, LCPLL_CTL), rd(h, FORCEWAKE_ACK), rd(h, THREAD_STATUS), rd(h, RP_STATE_CAP), rd(h, TILECTL), fences);
	LOG(h, "look: interrupts: master %x, engine mask %x enable %x", rd(h, 0x44200), rd(h, 0x44304), rd(h, 0x4430c));
	const uint32_t at[] = {0, h->border - 1, h->border, h->border + HGT_GUARD, HGT_GGTT_END - 1};
	for (uint32_t p : at) LOG(h, "look: table entry %x = %llx", p, (unsigned long long)entryIs(h, p));
}
// Out of stages 2 and 3, where the engine was not touched: hgtStop would reset it
static int leaveStage(Hgt *h, bool filled)
{
	if (filled) { for (uint32_t p = h->border + HGT_GUARD; p < HGT_GGTT_END; p++) ggtt(h, p, 0); ggttFlush(h); }
	forcewake(h, false);
	h->up = false;
	hgtStop(h);
	return HGT_ESTAGE;
}
#endif

int hgtStart(Hgt *h, const HgtOps *ops, uint64_t aperture)
{
	h->ops = *ops;
	h->border = (uint32_t)(aperture >> 12);
	if (aperture & 0x1fffff || h->border < 512 || h->border > HGT_GGTT_END - P_COPY - HGT_COPY_PAGES - 512) return HGT_EINVAL;
	h->power = true;
	h->jobMs = HGT_JOB_MS; h->jobAloneMs = HGT_JOB_ALONE_MS; h->leaveMs = HGT_LEAVE_MS;
	h->looks = 500;
	h->rest = 8;
	h->sliceUs = 2000;
	for (uint32_t i = 0; i < HGT_JOBS; i++) h->order[i] = (uint8_t)i;
	if (!alloc(h, HGT_RING_PAGES, &h->ring) || !alloc(h, 1, &h->hws) || !alloc(h, 1, &h->scratch) || (HGT_GEN != 8 && !alloc(h, 1, &h->empty)) || !alloc(h, HGT_CTX_PAGES, &h->golden) || !alloc(h, EU_PAGES, &h->eu) || !alloc(h, 1, &h->euBatch)) { hgtStop(h); return HGT_ENOMEM; }
	uint32_t clk = rd(h, LCPLL_CTL);
	if (clk == ~0u || clk & LCPLL_OFF || !(clk & LCPLL_LOCK)) { LOG(h, "the chip's main clock is off (%x): nothing touched", clk); hgtStop(h); return HGT_ELOST; }
#if HGT_GEN == 8
	if (h->ops.step) look(h);
	if (!go(h, 2, "forcewake, then the engine's registers are read")) { hgtStop(h); return HGT_ESTAGE; }      // nothing was written yet
#endif
	if (!forcewake(h, true)) { LOG(h, "forcewake: no answer (ack %x threads %x)", rd(h, FORCEWAKE_ACK), rd(h, THREAD_STATUS)); hgtStop(h); return HGT_ELOST; }
	h->up = true;
#if HGT_GEN == 8
	// The clearing job counts on the 48 units of a GT3, 24 per slice, none switched off (fields: i915_reg.h of Linux v4.9:2034-2051): of any other chip it would miss some or never end
	const uint32_t f2 = steady(h, FUSE2), d0 = steady(h, EU_DISABLE0), d1 = steady(h, EU_DISABLE1);
	if ((f2 >> 25 & 7) != 3 || f2 >> 21 & 7 || d0 || d1 & 0xffff) { LOG(h, "not the 48 units this driver knows (fuses %x %x %x): the engine isn't started", f2, d0, d1); hgtStop(h); return HGT_EREFUSED; }
	h->patWas = steady(h, PAT_LO) | (uint64_t)steady(h, PAT_HI) << 32;
	if (h->ops.step) LOG(h, "fuses %x %x %x, memory types %llx, ring as found: ctl %x head %x tail %x mode %x, reset %x", f2, d0, d1, (unsigned long long)h->patWas, rd(h, RING_CTL), rd(h, RING_HEAD), rd(h, RING_TAIL), rd(h, RING_MI_MODE), rd(h, RESET_CTL));
	if (!go(h, 3, "our part of the global table")) return leaveStage(h, false);
#endif
	for (uint32_t k = 0; h->empty.cpu && k <= PT_MASK; k++) ((HgtPte *)h->empty.cpu)[k] = pteOf(h->scratch.bus[0]);
	barrier();
	for (uint32_t p = h->border + HGT_GUARD; p < HGT_GGTT_END; p++) ggtt(h, p, nowhere(h, p));     // an empty entry is a fault behind VT-d
#if HGT_GEN == 8
	if (h->ops.step) {
		ggttFlush(h);
		uint32_t bad = 0;
		for (uint32_t p = h->border + HGT_GUARD; p < HGT_GGTT_END; p += 509) bad += entryIs(h, p) != pteOf(h->scratch.bus[0]);
		LOG(h, "table: %u of the entries looked at hold something else", bad);
		if (bad) { leaveStage(h, true); return HGT_ELOST; }
	}
	if (!go(h, 4, "the engine is stopped and reset")) return leaveStage(h, true);
#endif
	swizzleOff(h);
	int e = newSpace(h, 0);
	h->euPde = 1;
	h->euVa = 1u << (PT_SHIFT + 12);
	if (!e) e = hgtMap(h, &h->space[0], h->euVa, h->eu.bus, EU_PAGES);
	h->residue = HGT_NOBODY;                                // whoever used the chip before us
	if (e) { hgtStop(h); return e; }
#if HGT_GEN == 8
	if (h->ops.step) {                                      // alone first, reset() below does it again
		const bool idle = stopEngine(h), did = resetEngine(h), awake = did && forcewake(h, true);
		LOG(h, "engine: %s, %s, %s", idle ? "stopped" : "did not say it is idle", did ? "reset" : "NOT reset", awake ? "answers again" : "no answer");
		if (!awake) { h->stuck = h->lost = !did; hgtStop(h); return HGT_ELOST; }
		if (!go(h, 5, "the engine's set-up, its ring and first jobs")) { hgtStop(h); return HGT_ESTAGE; }
	}
#endif
	if (!reset(h)) { hgtStop(h); return HGT_ELOST; }
	// Register state for new clients: what the chip has after a reset and our workarounds, never what another client left.
	// Client 1 is borrowed: enter saves nothing for it, leave writes its image.
	e = newSpace(h, 1);
	HgtSpace *g = &h->space[1];
	if (!e) {
		if (!leave(h) || !startEngine(h, g)) e = HGT_ELOST;
		else {
			Out o = begin(h, JOB_DW);
			load(o, g);
			setContext(o, g->ctxGGTT, MI_SAVE_EXT | MI_RESTORE_INHIBIT);
			load(o, g);
#if HGT_GEN == 8
			invalidate(o);
			state8(o);                                      // as i915 does behind its first MI_SET_CONTEXT
#endif
			end(h, o);
			h->cur = g;
			if (!enter(h, &h->space[0]) || !leave(h) || !startEngine(h, &h->space[0])) e = HGT_ELOST;
			copy(h->golden.cpu, g->ctx.cpu, HGT_CTX_PAGES * 4096);
			const uint32_t *d = (const uint32_t *)h->golden.cpu;
			uint32_t n = 0;
#if HGT_GEN == 8
			// Pairs of register and value. Each client's image must name its own directories in all of them: one that only looks similar isn't guessed at
			uint32_t odd = 0;
			for (uint32_t i = 0; i < 8; i++) {
				const uint32_t v = (uint32_t)(ppDir(g, i / 2) >> (i & 1 ? 32 : 0)), r = PP_DIR_BASE + i * 4;
				uint32_t found = 0;
				for (uint32_t k = 1; k < HGT_CTX_PAGES * 1024; k++) if (d[k] == v && d[k - 1] == r) { if (!found++) h->goldenDir[i] = k; }
				uint32_t all = 0;
				for (uint32_t k = 0; !(i & 1) && k < HGT_CTX_PAGES * 1024; k++) all += d[k] == v;
				n += found;
				odd += found > 1 || (!(i & 1) && all != found);
			}
			if (odd || (n && n != 8)) { LOG(h, "a register image holds directories in %u places, %u of them odd: not used", n, odd); e = HGT_ELOST; }
#else
			for (uint32_t k = 0; k < HGT_CTX_PAGES * 1024; k++) if (d[k] == ppDir(g)) { if (n < 4) h->goldenDir[n] = k; n++; }
#endif
			LOG(h, "a register image holds the directory in %u places (first: dword %x)", n, n ? h->goldenDir[0] : 0);
			h->goldenDirs = n;
			if (n > (HGT_GEN == 8 ? 8 : 4)) e = HGT_ELOST;
		}
	}
	if (!h->stuck) {                                        // or place 1 leads to memory given back until its first client
		unbindSpace(h, 1);
		ggttFlush(h);
	}
	dropSpace(h, g);
	if (e) { hgtStop(h); return e; }
	uint32_t cap = steady(h, RP_STATE_CAP);
#if HGT_GEN == 8
	h->noClock = !go(h, 6, "the fastest clock step");
#endif
	h->top = cap & 0xff;
	if (h->top && !h->noClock) clock(h, h->top);            // the fastest non-turbo step while there is work
	h->st = HgtStats{};
	h->ops.delay(h->ops.ctx, 1000);
	h->power = false;
	LOG(h, "engine up: ring head %x, directory %x, clock step %u of %u (50 MHz each)", rd(h, RING_HEAD), rd(h, PP_DIR_BASE), rd(h, RPSTAT1) >> 7 & 0x7f, cap & 0xff);
	return HGT_OK;
}

void hgtStop(Hgt *h)
{
	if (h->up) {
		if (h->stuck && !resetting(h) && forcewake(h, true)) h->stuck = false;   // given up without an answer, it may still run: asked once more, off() says what came of it
		if (canWake(h)) off(h);
		if (h->stuck) LOG(h, "the engine doesn't answer: its memory stays taken");
		if (h->swizzled) rmw(h, TILECTL, 0, TILECTL_SWZCTL);
		h->swizzled = false;
#if HGT_GEN == 8
		if (h->awake) { wr(h, PAT_LO, (uint32_t)h->patWas); wr(h, PAT_HI, (uint32_t)(h->patWas >> 32)); }
#endif
		if (!h->stuck) {                                        // an engine that still runs writes through an empty entry into the firmware's memory (seen on the chip)
			for (uint32_t p = h->border + HGT_GUARD; p < HGT_GGTT_END; p++) ggtt(h, p, 0);
			ggttFlush(h);
		}
		forcewake(h, false);
	}
	for (HgtSpace &s : h->space) dropSpace(h, &s);
	drop(h, &h->ring);
	drop(h, &h->hws);
	drop(h, &h->scratch);
	drop(h, &h->empty);
	drop(h, &h->golden);
	drop(h, &h->eu);
	drop(h, &h->euBatch);
	for (HgtCheck &c : h->check) { drop(h, &c.prog); drop(h, &c.page); }
	for (HgtMem &m : h->chunk) drop(h, &m);
	h->up = false;
	h->cur = nullptr;
	h->partDone = h->partPut;
}

static void retire(Hgt *h);
static bool rest(Hgt *h, HgtSpace *s);
void hgtSleep(Hgt *h)
{
	if (!h->up || h->slept) return;
	h->toSleep = h->power = true;
	if (!h->lost) {
		if (h->cur && h->cur->idx) while (!rest(h, h->cur)) h->ops.delay(h->ops.ctx, 5);      // its registers are in its image, the kernel's space is loaded
		while (!h->lost && h->issued != h->done) { retire(h); h->ops.delay(h->ops.ctx, 5); }
	}
	if (!h->lost && h->cur) { h->partAt = h->ops.now(h->ops.ctx); leave(h); h->cur = nullptr; }
	if (canWake(h)) off(h);
	forcewake(h, false);
	h->awake = h->toSleep = false;
	h->slept = true;
}

int hgtWake(Hgt *h)
{
	if (!h->slept) return HGT_OK;
	h->slept = false;
	if (h->lost) return HGT_ELOST;
	const uint32_t clk = rd(h, LCPLL_CTL);
	bool ok = clk != ~0u && !(clk & LCPLL_OFF) && clk & LCPLL_LOCK;
	h->up = false;                                          // as at the start: nobody holds forcewake
	ok = ok && forcewake(h, true);
	h->up = true;
	if (!ok) { LOG(h, "after the sleep: no answer (clock %x)", clk); h->lost = true; hgtPump(h); return HGT_ELOST; }
	for (uint32_t p = h->border + HGT_GUARD; p < HGT_GGTT_END; p++) ggtt(h, p, nowhere(h, p));
	rebind(h);
	swizzleOff(h);
	if (!h->residue) h->residue = HGT_NOBODY;               // what the units hold after it is anybody's guess
	if (!reset(h)) { hgtPump(h); return HGT_ELOST; }
	if (uint32_t cap = steady(h, RP_STATE_CAP) & 0xff) if (!h->noClock) clock(h, cap);
	h->startNs = h->issueNs = h->wakeNs = h->ops.now(h->ops.ctx);
	h->waitNs = 0;
	h->power = false;
	hgtPump(h);
	return HGT_OK;
}

void hgtIrq(Hgt *h, bool on) { h->irq = on; if (h->up && !h->lost) { wr(h, RING_IMR, on ? ~GT_RENDER_USER : ~0u); rd(h, RING_IMR); } }

bool hgtIdle(const Hgt *h) { return h->done == h->put; }

// How many pieces of this client's make a part, from one of `n` that took so long
static void learn(HgtSpace *s, uint32_t n, uint64_t t, uint64_t took)
{
	if (!n) return;
	uint64_t fit = took ? n * HGT_PART_NS / took : ~0ull;
	if (fit > 4 * n) fit = 4 * n;
	if (!fit) fit = 1;
	if (n >= s->pieces || fit < s->pieces) s->pieces = (uint32_t)fit;        // one that ended with its job says nothing about longer ones
	if (n == 1 && took > HGT_PART_NS) s->fineUntil = t + HGT_FINE_NS;
}
// With interrupts the engine says when it's done. Without: often while jobs wait for the engine, and for the first ms after something went there, since most jobs are short: the worker sends
// those that need a change of client, and with 1 ms between its looks each took 1 ms longer than its work (measured: 1.4 to 1.6 ms for an empty job, 0.3 to 0.5 when the program's call sent it)
uint32_t hgtNextLook(const Hgt *h, uint64_t now, bool irqs)
{
	if (hgtIdle(h)) return 100000;
	if (h->deafNs) return 20000;                            // each question holds the lock for 1 ms: others get their turn in between
	if (irqs) return 4000;
	return h->issued != h->put || now - h->issueNs < 1000000 ? 100 : 1000;
}

// Something has been on the ring for a while. True: it isn't the client's fault that nothing comes of it. The chip is silent, or it never got to know of it and has now been told again. A job that ran on
// meanwhile doesn't pay for the silence
static bool unheard(Hgt *h)
{
	const uint64_t t = h->ops.now(h->ops.ctx);
	if (!h->silentNs && t - (h->startNs > h->issueNs ? h->startNs : h->issueNs) < HGT_ASK_NS) return false;
	if (silent(h)) {
		if (!h->silentNs) { h->silentNs = t; h->silences++; LOG(h, "client %u: the chip doesn't answer", h->cur ? h->cur->idx : 0); }
		tooLong(h, h->silentNs);
		return true;
	}
	if (h->silentNs) {
		const uint64_t lasted = t - h->silentNs;
		answers(h, h->silentNs);
		h->startNs += lasted; h->issueNs += lasted;
		if (h->waitNs) h->waitNs += lasted;
		if (h->startNs > t) h->startNs = t;
		if (h->issueNs > t) h->issueNs = t;
		if (h->waitNs > t) h->waitNs = t;
		h->silentNs = 0;
	}
	// As long as a silence may last, not a number of times: while writes get lost the repeats do too, and three were over after 0.3 s. Then WindowServer was stopped for a job that the idle
	// engine never had (HD 4600, 2027-01-01). No client can write what `unknown` reads, so none gets more time by it
	if (!unknown(h)) { if (h->again > 3) LOG(h, "the chip knows of its job after %u times", h->again); h->again = 0; return false; }
	if (!h->again) h->againNs = t;
	if (t - h->againNs > HGT_BACK_MS * 1000000ull) return false;
	if (++h->again <= 3) LOG(h, "client %u: the chip doesn't know of its job (tail %x, not %x): told again", h->cur ? h->cur->idx : 0, rd(h, RING_TAIL), h->tail);
	sendAgain(h);
	h->startNs = h->issueNs = t;
	if (h->waitNs) h->waitNs = t;
	return true;
}

static void retire(Hgt *h)
{
	while (onRing(h) && passed(h, partAt(h, h->partDone).crumb)) {
		const HgtPart p = partAt(h, h->partDone);
		if (h->cur && !ranAtHome(h, p)) break;              // before anything of it counts
		HgtJob &j = *p.j;
		h->ringDone = p.ringEnd;
		h->partDone++;
		h->silentNs = 0; h->again = 0;
		const uint64_t t = h->ops.now(h->ops.ctx), took = t - h->startNs;
		// longer than anybody could know, and others lost time to it
		if (h->waitNs && j.s && j.s->prog && took > expected(j.s->prog, t)) { const uint64_t from = h->startNs > h->waitNs ? h->startNs : h->waitNs; if (t - from > HGT_USUAL_NS) blame(h, j.s->prog, t - from); }
		const uint64_t usual = j.s ? j.s->jobNs : 0;
		ranFor(h, j.s, t, took);
		if (j.s && j.s->prog) endedBy(j.s->prog, t, took);
		if (j.s && j.progLen && !p.pieces) j.s->jobNs = usual;     // from `shut`: says nothing about its parts
		if (j.s) learn(j.s, p.pieces, t, took);
		h->startNs = t;
		if (p.last) {
			h->done++;
			if (j.s && j.seq > j.s->good) j.s->good = j.seq;
			finish(h, j);
			h->st.jobs++;
		}
	}
	// A job with a rest: nothing else is behind it. Does somebody want the engine, or is it to stop?
	if (HgtJob *j = begun(h)) {
		if (j->open) { if (onRing(h) < 2 && (j->s->leaving || j->s->hold || j->s->stale || othersWait(h))) { if (!onRing(h)) h->startNs = h->ops.now(h->ops.ctx); shut(h, *j); } }
		else if (onRing(h)) {}
		else if (j->s->leaving) { finish(h, *j); h->done++; }
		else if (j->bound) issue(h, *j);
		else h->issued--;                                   // waits again
	}
	if (h->done != h->issued) {
		if (onRing(h) && unheard(h)) return;
		const uint64_t t = h->ops.now(h->ops.ctx);
		if (!othersWait(h)) h->waitNs = 0; else if (!h->waitNs) h->waitNs = t;
		const bool gone = h->cur && h->cur->leaving;
		auto waited = [&](uint64_t from) { return h->waitNs ? t - (from > h->waitNs ? from : h->waitNs) : 0; };
		if (waited(h->startNs) > limit(h, t)) { const bool sooner = limit(h, t) < h->jobMs * 1000000ull; h->st.reined += sooner && !gone; hang(h, gone ? "its program is gone" : "it ran too long", sooner); }
		else if (waited(h->issueNs) > HGT_RING_MS * 1000000ull) hang(h, "what it had on the ring took too long");       // however many jobs that is: nobody waits for one after the other
		else if (t - h->startNs > h->jobAloneMs * 1000000ull || (gone && t - (h->startNs > h->cur->leftNs ? h->startNs : h->cur->leftNs) > h->leaveMs * 1000000ull)) hang(h, gone ? "its program is gone" : "it ran too long");
	} else h->waitNs = 0;
}

static void park(Hgt *h);
bool hgtLook(Hgt *h, HgtLook *l)
{
	*l = HgtLook{};
	if (!h->up || h->slept || h->lost || h->stuck) return false;
	l->rc6 = h->ops.rd(h->ops.ctx, RC6_TIME);
	l->slept = h->parked;
	if (!canWake(h)) return false;
	l->mode = rd(h, RING_MI_MODE); l->instdone = rd(h, RING_INSTDONE); l->acthd = rd(h, RING_ACTHD); l->head = rd(h, RING_HEAD); l->tail = rd(h, RING_TAIL); l->ipehr = rd(h, RING_IPEHR);
	l->rpstat = rd(h, RPSTAT1); l->asked = rd(h, RPNSWREQ); l->rc = rd(h, RC_CONTROL);
	h->ops.delay(h->ops.ctx, 50);
	l->acthd2 = rd(h, RING_ACTHD);
	park(h);
	return true;
}

void hgtRest(Hgt *h, bool may)
{
	h->noPark = !may;
	if (!h->up || h->slept || h->lost || h->stuck) return;
	if (may) { park(h); return; }
	if (canWake(h) && h->slow) { h->slow = false; wr(h, RPNSWREQ, h->top << 24); }
}

void hgtLose(Hgt *h) { if (h->up && !h->lost) { LOG(h, "TEST: the engine is given up"); lose(h); } }

// Nothing to do: it may sleep. Asked for again at each access (asleep), so that costs a few register reads per burst of jobs and no timer
static void park(Hgt *h)
{
	if (h->noPark || h->noClock || h->power || h->lost || h->stuck || h->unbound || h->silentNs || !hgtIdle(h) || onRing(h)) return;
	if (!h->rcKnown && !h->awake) return;
	if (!h->rcKnown) { sleepStates(h); h->rcKnown = true; }
	const bool slow = !h->slow && h->top && h->ops.now(h->ops.ctx) - h->startNs > HGT_SLOW_NS;
	if (slow) if (const uint32_t low = h->ops.rd(h->ops.ctx, RP_STATE_CAP) >> 16 & 0xff; low && low < h->top) wr(h, RPNSWREQ, low << 24);
	h->slow |= slow;
	if (!h->awake) return;
	h->ringOn = rd(h, RING_CTL) & RING_VALID;
	forcewake(h, false);
	h->parked = true;
	h->st.parks++;
}

// It didn't wake when it was needed. What it holds may still be there: asked at each look, as long as after a reset, before anybody loses anything. The jobs wait meanwhile, and the
// lock isn't kept: a chip silent for a second must not stop who only wants to hand in work
static bool wakeUp(Hgt *h)
{
	if (!h->deafNs) h->deafNs = h->ops.now(h->ops.ctx);
	if (!forcewake(h, true)) { tooLong(h, h->deafNs); return h->lost; }
	LOG(h, "the engine is awake after %llu ms", (unsigned long long)((h->ops.now(h->ops.ctx) - h->deafNs) / 1000000));
	h->deafNs = 0;
	return true;
}

void hgtPump(Hgt *h)
{
	if (!h->up || h->slept) return;
	if (!h->lost && !h->awake && !h->parked && !wakeUp(h)) return;
	if (!h->lost && h->put != h->issued && !canWake(h)) return;       // before anything of a job is touched
	if (h->forgot && !h->lost && h->awake) { h->forgot = false; reset(h); }      // it had nothing to do when it went to sleep. Who had it goes on with its registers as last saved
	retire(h);
	bool deaf = false;
	if (h->unbound && h->put != h->issued) {
		deaf = onRing(h) && silent(h);                      // `retire` waits for it
		if (!deaf) settle(h);
	}
	while (!h->lost && !deaf) {
		HgtJob *next = choose(h);
		if (!next) break;
		HgtJob &j = *next;
		if (h->slow) { h->slow = false; wr(h, RPNSWREQ, h->top << 24); }
		const bool busy = onRing(h), more = next == begun(h);
		if (j.s->dead) {                                    // its client hung: nothing of it runs any more
			if (busy) break;                                // keeps the order simple
			finish(h, j);
			h->issued++, h->done++;
			continue;
		}
		if (h->everyCut && j.progDone && j.s == h->cur && !j.bound) {        // somebody else in between, and what its threads left is cleared
			if (busy) break;
			if (!enter(h, &h->space[0])) continue;
			h->residue = HGT_NOBODY;
		}
		if (j.s != h->cur || j.s->stale) {
			if (busy) break;
			if (j.s == h->cur && !enter(h, &h->space[0])) continue;
			if (!enter(h, j.s)) continue;                   // its client is dead or the chip is lost: seen above
		}
		if (!room(h, j)) break;
		if (!busy) h->startNs = h->ops.now(h->ops.ctx);
		if (j.progDone && h->sliceNs > j.partNs) h->st.cuts++;
		issue(h, j);
		j.partNs = h->issueNs;
		if (!more) h->issued++;
	}
	if (h->lost) {
		for (HgtSpace &s : h->space) s.dead = s.open;
		while (h->done != h->put) finish(h, at(h, h->done++));
		h->issued = h->done;
		h->partDone = h->partPut;
	}
	park(h);
}

static HgtUser *userOf(Hgt *h, const HgtOwner &o)          // nobody's programs (pid 0) are each a user of their own
{
	HgtUser *u = nullptr;
	for (HgtUser &x : h->user) if (o.pid && x.uid == o.uid && (x.refs || x.used || x.lost)) return &x;
	const uint64_t t = h->ops.now(h->ops.ctx);
	for (HgtUser &x : h->user) if (const uint64_t n = lost(&x, t); !x.refs && (!u || n < u->lost || (n == u->lost && x.used < u->used))) u = &x;     // there is one: no more users than connections
	*u = HgtUser{};
	u->uid = o.pid ? o.uid : HGT_ANY_USER;
	u->lostAt = t;
	return u;
}

static HgtAccount *accountOf(Hgt *h, const HgtOwner &o)
{
	HgtAccount *a = nullptr;
	const uint64_t t = h->ops.now(h->ops.ctx);
	for (HgtAccount &x : h->account) {
		const uint64_t n = lost(&x, t);
		if (o.pid && (x.refs || n) && x.who.pid && x.who.uid == o.uid && !__builtin_memcmp(x.who.code, o.code, sizeof o.code)) return &x;
		if (!x.refs && (!a || n < a->lost)) a = &x;         // there is one: HGT_GONE more than programs
	}
	*a = HgtAccount{};
	a->who = o;
	a->lostAt = t;
	return a;
}

int hgtMayOpen(Hgt *h, const HgtOwner &owner)
{
	if (h->lost || !h->up) return HGT_ELOST;
#if HGT_GEN == 8
	if (!h->roGood) {                                       // the checked copies of its commands would be a client's to change
		if (h->st.refused++ < 50) LOG(h, "program %u refused: read-only pages aren't shown to hold on this chip", owner.pid);
		return HGT_EREFUSED;
	}
#endif
#if HGT_GEN == 8 && !HGT_CLEAR_PROVEN && !defined(HGT_MARKS_TEST_NEVER_SHIP)
	// Nobody has seen yet that the clearing job reaches everything on a real chip: whoever comes second might read what the first left in registers and local memory. So the engine belongs to the first
	// program until the driver starts anew, also when that one has gone. "The same" is number, user and code: a later run of
	// the same program by the same user that happens to get the same number gets in too. And a new start of the driver, which only root can cause, forgets the first: what was left on the chip then isn't cleared either
	if (h->taken && (!owner.pid || h->only.pid != owner.pid || h->only.uid != owner.uid || __builtin_memcmp(h->only.code, owner.code, sizeof owner.code))) {
		if (h->st.refused++ < 50) LOG(h, "program %u refused: the engine is program %u's until the driver starts anew (what clears it between two hasn't been proven on this chip)", owner.pid, h->only.pid);
		return HGT_EREFUSED;
	}
#endif
	return HGT_OK;
}

HgtSpace *hgtOpen(Hgt *h, int *err, const HgtOwner &owner)
{
	if ((*err = hgtMayOpen(h, owner))) return nullptr;
	*err = HGT_EFULL;
	uint32_t mine = 0, users = 0;
	HgtProgram *p = nullptr, *none = nullptr;
	for (HgtProgram &x : h->program) {
		if (!x.refs) { if (!none) none = &x; continue; }
		if (!owner.pid || x.who.uid != owner.uid || !x.who.pid) continue;
		users += x.refs;
		if (x.who.pid == owner.pid && !__builtin_memcmp(x.who.code, owner.code, sizeof owner.code)) { p = &x; mine = x.refs; }
	}
	if (mine >= HGT_OWN_SPACES || users >= (mine ? HGT_USER_SPACES * 3 / 4 : HGT_USER_SPACES)) return nullptr;        // the last quarter is for processes that have none
	if (!p) p = none;
	if (!p) return nullptr;
	for (uint32_t i = 1; i < HGT_SPACES; i++) if (!h->space[i].open) {
		if ((*err = newSpace(h, i))) return nullptr;
		h->space[i].owner = p->who = owner;
#if HGT_GEN == 8
		h->taken = true;
		h->only = owner;
#endif
		if (!p->refs) { p->user = userOf(h, owner); p->user->refs++; p->account = accountOf(h, owner); p->account->refs++; }
		h->space[i].prog = p;
		p->refs++;
		return &h->space[i];
	}
	return nullptr;
}

bool hgtQuiesce(Hgt *h, HgtSpace *s)
{
	while (!hgtTryQuiesce(h, s)) h->ops.delay(h->ops.ctx, 5);
	return !h->stuck;
}

// Only the client whose directory is loaded reaches anything, and only with what is on the ring: jobs that still wait begin
// with a TLB invalidation of their own
bool hgtTryQuiesce(Hgt *h, HgtSpace *s)
{
	if (s->checking) { s->hold = true; return false; }      // the parser reads its pages. Never at hgtClose: a call of the client still runs
	return rest(h, s);
}
static bool rest(Hgt *h, HgtSpace *s)
{
	if (h->up && !h->lost && h->cur == s) {
		retire(h);
		if (h->cur == s && h->issued != h->done) { s->hold = true; return false; }
		if (h->cur == s) enter(h, &h->space[0]);            // its directory and TLB entries are gone from the chip
	}
	s->hold = false;
	return true;
}

void hgtLeave(Hgt *h, HgtSpace *s)
{
	for (uint32_t i = h->issued; i != h->put; i++) if (at(h, i).s == s) finish(h, at(h, i));
	if (!s->leaving) s->leftNs = h->ops.now(h->ops.ctx);
	s->leaving = true;
}

uint32_t hgtLeftovers(Hgt *h)
{
	uint32_t n = 0;
	const HgtPte e = pteOf(h->scratch.bus[0]);
	if (!h->up || h->lost) return 0;
	for (uint32_t i = 1; i < HGT_SPACES; i++) {
		if (h->space[i].open) continue;
		for (uint32_t k = 0; k < HGT_CTX_PAGES; k++) n += ggttIs(h, h->border + P_CTX + i * 32 + k) != e;
		for (uint32_t k = 0; k < 512; k++) n += ggttIs(h, h->border + P_PD + i * 512 + k) != nowhere(h, h->border + P_PD + i * 512 + k);
	}
	for (uint32_t i = 0; h->done == h->put && i < HGT_COPY_PAGES; i++) n += h->copyUsed[i];
#if HGT_GEN == 8
	for (const HgtSpace &s : h->space) for (const HgtMem &m : s.copyPT) for (uint32_t k = 0; h->done == h->put && m.cpu && k < 512; k++) n += ((const HgtPte *)m.cpu)[k] != pteOf(s.scratch.bus[0]);
	for (const HgtSpace *o : h->chunkOf) n += o && !o->open;
#endif
	return n;
}

bool hgtClose(Hgt *h, HgtSpace *s)
{
	hgtLeave(h, s);
	hgtQuiesce(h, s);
	unbindSpace(h, s->idx);
	ggttFlush(h);
	if (h->residue == s) h->residue = HGT_NOBODY;           // the next client may get the same place
	dropSpace(h, s);
	return !h->stuck;
}

int hgtMap(Hgt *h, HgtSpace *s, uint64_t va, const uint64_t *bus, uint32_t pages)
{
	if (va & 0xfff || !pages || va >= HGT_VA_SIZE || pages > (HGT_VA_SIZE - va) >> 12) return HGT_EINVAL;
	for (uint32_t i = 0; i < pages; i++) if (bus[i] >> 39 || bus[i] & 0xfff) return HGT_EINVAL;
	uint32_t first = (uint32_t)(va >> 12), last = first + pages - 1;
	bool fresh = false;
	for (uint32_t d = first >> PT_SHIFT; d <= last >> PT_SHIFT; d++) {
		if (s->pt[d].cpu) continue;
		if (!alloc(h, 1, &s->pt[d])) { if (fresh) { ggttFlush(h); if (h->cur == s) s->stale = true; } return HGT_ENOMEM; }
		copy(s->pt[d].cpu, s->scratchPT.cpu, 4096);
		barrier();
#if HGT_GEN == 8
		((volatile HgtPte *)s->pd.cpu)[d] = pdeOf(s->pt[d].bus[0]);
		barrier();
#else
		ggtt(h, s->pdPage + d, pdeOf(s->pt[d].bus[0]));
#endif
		fresh = true;
	}
	for (uint32_t p = first; p <= last; p++) ((volatile HgtPte *)s->pt[p >> PT_SHIFT].cpu)[p & PT_MASK] = pteOf(bus[p - first]);
	barrier();
	if (fresh) {
		ggttFlush(h);
		if (h->cur == s) s->stale = true;                   // the chip read the directory when it was loaded
	}
	return HGT_OK;
}

int hgtUnmap(Hgt *h, HgtSpace *s, uint64_t va, uint32_t pages)
{
	(void)h;
	if (va & 0xfff || va >= HGT_VA_SIZE || pages > (HGT_VA_SIZE - va) >> 12) return HGT_EINVAL;
	HgtPte e = pteOf(s->scratch.bus[0]);
	for (uint32_t p = (uint32_t)(va >> 12), n = pages; n--; p++) if (s->pt[p >> PT_SHIFT].cpu) ((volatile HgtPte *)s->pt[p >> PT_SHIFT].cpu)[p & PT_MASK] = e;
	barrier();
	return HGT_OK;
}

int hgtCheckBegin(Hgt *h, HgtSpace *s, const HgtBatch *b, uint32_t n, HgtCheck **out)
{
	if (h->lost || !h->up || h->closing) return HGT_ELOST;
	if (s->dead || s->leaving) return HGT_EDEAD;
	if (n > HGT_JOB_BATCHES) return HGT_EINVAL;
	uint64_t bytes = 0;
	for (uint32_t i = 0; i < n; i++) {
		if (b[i].va & 7 || !b[i].bytes || b[i].va >= HGT_VA_SIZE || b[i].bytes > HGT_VA_SIZE - b[i].va) return HGT_EINVAL;
		bytes += b[i].bytes;
	}
	HgtProgram *p = s->prog, users = {};
	for (const HgtProgram &x : h->program) if (x.refs && (&x == p || (p->who.pid && x.who.pid && x.who.uid == p->who.uid))) { users.jobs += x.jobs; users.copy += x.copy; users.checks += x.checks; }
	const uint64_t t = h->ops.now(h->ops.ctx);
	if (s->checking || s->hold || p->checks || p->jobs >= HGT_OWN_JOBS) return HGT_EFULL;
	// Room for the copy and what the ring does: first as much as the batches themselves have, and four times as much each time that isn't enough
	uint32_t pages = s->room ? s->room : bytes / 4096 + 8 < HGT_OWN_COPY ? (uint32_t)(bytes / 4096) + 8 : (uint32_t)HGT_OWN_COPY;
	if (h->unchecked) pages = 0;
	if (pages > HGT_OWN_COPY - p->copy) return HGT_EFULL;   // its own jobs have it
	s->wantedAt = t;                                        // what it lacks from here on, others have
	HgtCheck *c = nullptr;
	for (HgtCheck &x : h->check) if (!x.s) c = &x;
	if (!c || h->put - h->done + h->checks >= HGT_JOBS) return HGT_EFULL;
	if (p->who.pid && (users.jobs >= (p->jobs ? HGT_USER_JOBS * 3 / 4 : HGT_USER_JOBS) || users.checks >= HGT_USER_CHECKS || users.copy + pages > (p->copy ? HGT_USER_COPY * 3 / 4 : HGT_USER_COPY))) return HGT_EFULL;
	uint32_t at = 0;
#if HGT_GEN == 8
	if (pages && !copyRoom(h, s, pages, &at)) {
		copyFree(h, nullptr);
		if (!copyRoom(h, s, pages, &at)) return HGT_EFULL;
	}
	if (!copyTables(h, s, at, pages)) return HGT_ENOMEM;
#else
	for (uint32_t i = 0, k = 0; k < pages; i++) { if (i == HGT_COPY_PAGES) return HGT_EFULL; k = h->copyUsed[i] ? 0 : k + 1; at = i + 1 - k; }
#endif
	if (!alloc(h, HP_PROG_MAX / 1024, &c->prog) || !alloc(h, 1, &c->page)) return HGT_ENOMEM;
	for (uint32_t i = at / 256; pages && i <= (at + pages - 1) / 256; i++) if (!h->chunk[i].cpu) {
		if (!alloc(h, 256, &h->chunk[i])) return HGT_ENOMEM;
#if HGT_GEN != 8
		bind(h, h->border + P_COPY + i * 256, &h->chunk[i]);
		ggttFlush(h);
#endif
	}
#if HGT_GEN == 8
	for (uint32_t i = at / 256; pages && i <= (at + pages - 1) / 256; i++) if (h->chunkOf[i] != s) { __builtin_memset(h->chunk[i].cpu, 0, 256 * 4096); h->chunkOf[i] = s; }     // its new client can read it: nothing of the one before
#endif
	for (uint32_t i = 0; i < pages; i++) h->copyUsed[at + i] = 1;
	s->wantedAt = 0;
	s->checking = true;
	p->copy += pages; p->checks++; h->checks++;
	c->s = s; c->n = n; c->at = at; c->pages = pages; c->fine = s->fineUntil > t; c->coarse = s->pieces >= HGT_COARSE;
	for (uint32_t i = 0; i < n; i++) c->b[i] = b[i];
	*out = c;
	return HGT_OK;
}

void hgtCheck(Hgt *h, HgtCheck *c)
{
	c->e = HGT_OK; c->why = nullptr; c->end = c->progAt = c->at * 1024; c->progLen = 0; c->ns = 0;
	if (!c->pages) return;
	struct { Hgt *h; HgtSpace *s; } both = {h, c->s};
	const uint32_t room = c->pages * 1024;
	HgtParse p;
	p.ctx = &both; p.fetch = fetch; p.chunk = chunk;
	p.first = c->at * 1024; p.limit = p.first + (room < HP_COPY_MAX ? room : (uint32_t)HP_COPY_MAX);
#if HGT_GEN == 8
	p.base = HGT_COPY_VA;
#else
	p.base = (h->border + P_COPY) << 12;
#endif
	p.prog = (uint32_t *)c->prog.cpu; p.page = (uint32_t *)c->page.cpu;
	const uint64_t t = h->ops.now(h->ops.ctx);
	p.compute = c->s->compute;
	p.every = h->everyCut; p.fine = c->fine; p.coarse = c->coarse;
	hgtParseBegin(&p);
	int e = HP_OK;
	for (uint32_t i = 0; !e && i < c->n; i++) e = hgtParseBatch(&p, c->b[i].va, c->b[i].bytes);
	if (!e) e = hgtParseEnd(&p);
	c->end = p.at;
	c->compute = p.compute;
	c->progAt = (p.at + 1023) & ~1023u; c->progLen = p.progLen;
	const bool most = c->pages == HGT_OWN_COPY;
	if (!e && c->progAt + c->progLen > (c->at + c->pages) * 1024) e = HP_LONG;
	for (uint32_t i = 0; !e && i < p.progLen; i++) { const uint32_t d = c->progAt + i; chunk(&both, d / HP_CHUNK)[d % HP_CHUNK] = p.prog[i]; }
#if HGT_GEN == 8
	// The second line of defence, whatever the parser did: a batch runs in the client's own space, which takes its privileges away, and only from this job's copy
	for (uint32_t i = 0; !e && i < p.progLen;) {
		const uint32_t cmd = p.prog[i], n = cmd == HP_MARK || cmd == HP_MARK_WALK ? 1 : (cmd & 0xff) + 2;
		if (cmd >> 23 == OP_BATCH_START && (i + 3 > p.progLen || cmd != (MI(OP_BATCH_START, 1) | MI_BATCH_PPGTT) || p.prog[i + 2] || p.prog[i + 1] < HGT_COPY_VA + c->at * 4096 || p.prog[i + 1] >= HGT_COPY_VA + c->end * 4)) { e = HP_REFUSED; p.why = "a batch outside of the job's copy"; p.badCmd = cmd; }
		i += n;
	}
#endif
	if (e == HP_NOMEM || (e == HP_LONG && !most)) c->e = HGT_EAGAIN;           // over the end of its room
	else if (e) { c->e = HGT_EREFUSED; c->why = p.why ? p.why : "copy too long"; c->badVa = p.badVa; c->badCmd = p.badCmd; }
	c->ns = h->ops.now(h->ops.ctx) - t;
}

int hgtCheckEnd(Hgt *h, HgtCheck *c, uint64_t *seq)
{
	HgtSpace *s = c->s;
	HgtProgram *p = s->prog;
	c->s = nullptr;
	s->checking = false;
	p->checks--; h->checks--;
	HgtUser *u = p->user;
	const uint64_t t = h->ops.now(h->ops.ctx), rest = t - u->endedAt;
	if (!u->jobs) {                                         // nobody saves up time while idle, and a debt wears off
		u->used = u->used > rest ? u->used - rest : 0;
		if (u->used < h->usedFloor) u->used = h->usedFloor;
		u->endedAt = t;
	}
	if (!p->jobs && p->used < u->floor) { p->given += u->floor - p->used; p->used = u->floor; }
	p->used += c->ns;
	u->used += c->ns;
	h->st.parseNs += c->ns;
	int e = c->e;
	if (h->lost || h->closing) e = HGT_ELOST; else if (s->dead || s->leaving) e = HGT_EDEAD;
	const uint32_t keep = e ? 0 : c->pages ? (c->progAt + c->progLen + 1023) / 1024 - c->at : 0;
	copyBack(h, p, c->at + keep, c->pages - keep);
	s->room = 0;
	if (e == HGT_EAGAIN) s->room = c->pages * 4 < HGT_OWN_COPY ? c->pages * 4 : (uint32_t)HGT_OWN_COPY;
	if (e == HGT_EREFUSED && h->st.refused++ < 50) LOG(h, "client %u: batch refused at %x: %s (command %x)", s->idx, c->badVa, c->why, c->badCmd);
	if (e) return e;
	h->st.copied += (c->end - c->at * 1024) * 4;
	HgtJob &j = at(h, h->put);
	j.s = s;
	j.n = c->n;
	for (uint32_t i = 0; i < c->n; i++) j.b[i] = c->b[i];
	j.copyPage = c->at; j.copyPages = keep;
#if HGT_GEN == 8
	j.shown = c->pages ? c->progAt / 1024 - c->at : 0;      // not the ring's part behind it
	show(h, s, j.copyPage, j.shown, true);
#endif
	if (c->pages) s->compute = c->compute;
	j.progAt = c->progAt; j.progLen = c->progLen; j.progDone = 0; j.bound = j.open = false;
	*seq = j.seq = ++s->submitted;
	if (p->who.uid == HGT_DESKTOP) { const uint64_t gap = t - p->endedAt; h->st.desk[p->jobs ? 5 : gap < 100000 ? 0 : gap < 300000 ? 1 : gap < 1000000 ? 2 : gap < 4000000 ? 3 : 4]++; }      // seen up to 1 ms late without interrupts, so gaps look shorter then
	if (!p->jobs) p->since = t;
	p->jobs++;
	p->user->jobs++;
	h->put++;
	// Straight to the ring if that is all there is to do. Else it's the worker's (hgtPump): a change of client takes 0.1 ms with the caller's lock held, and if each program's call made
	// one, the calls of all others would stand in line for it
	// Not while a job's rest waits for its turn on the ring: that comes first, and may let others in
	if (s == h->cur && !s->stale && h->put - h->issued == 1 && !begun(h)) hgtPump(h);
	return HGT_OK;
}

int hgtSubmit(Hgt *h, HgtSpace *s, const HgtBatch *b, uint32_t n, uint64_t *seq)
{
	HgtCheck *c;
	for (;;) {
		int e = hgtCheckBegin(h, s, b, n, &c);
		if (e) return e;
		hgtCheck(h, c);
		if ((e = hgtCheckEnd(h, c, seq)) != HGT_EAGAIN) { if (!e && h->issued != h->put) hgtPump(h); return e; }
	}
}

bool hgtReset(Hgt *h) { return hgtIdle(h) && reset(h); }

int hgtRunRing(Hgt *h, const uint32_t *dw, uint32_t n)
{
	if (n > 48 || !hgtIdle(h) || (h->cur != &h->space[0] && !enter(h, &h->space[0]))) return HGT_EINVAL;
	Out o = begin(h, JOB_DW);
	while (n--) put(o, *dw++);
	crumb(o, ++h->crumb);
	end(h, o);
	if (waitCrumb(h, h->crumb, 1000000)) return HGT_OK;
	LOG(h, "ring test: no answer");
	where(h);
	reset(h);
	return HGT_ELOST;
}
#if HGT_GEN == 8
// Which threads the last clearing job had, in three or four lines whatever came: if a chip numbers its units otherwise than we think, one start tells how. A digit pair for each unit from 0 to 15, a bit for each thread
static void sayPlaces(Hgt *h)
{
	const volatile uint32_t *m = (const volatile uint32_t *)h->eu.cpu + EU_MARKS / 4;
	uint32_t odd = 0, at[6] = {}, slms = 0;
	for (uint32_t slice = 0; slice < 2; slice++) {
		uint32_t u[12] = {};
		for (uint32_t i = 0; i < 384; i++) if (m[slice << 9 | i] == h->mark) u[i >> 5] |= 1u << (24 - (i >> 3 & 3) * 8 + (i & 7));
		LOG(h, "threads of slice %u, units 0 to 15 of each subslice: %08x %08x %08x %08x, %08x %08x %08x %08x, %08x %08x %08x %08x", slice, u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11]);
	}
	for (uint32_t i = 0; i < EU_PLACES; i++) if (m[i] == h->mark) {
		if (euPlace(i) == EU_NONE && odd++ < 6) at[odd - 1] = i >= EU_SLM_AT && i < EU_SLM_AT + 16 ? 0x10000 | (i & 15) << 12 : euSr0(i);
		if (i >= EU_SLM_AT && i < EU_SLM_AT + 16) slms |= 1u << (i & 15);
	}
	LOG(h, "local memories %x, last thread %s", slms, m[EU_FLAG] == h->mark ? "started" : "NOT seen");
	if (odd) LOG(h, "marks at places that this chip doesn't have: %u, sr0 of the first (10000: a local memory's): %x %x %x %x %x %x", odd, at[0], at[1], at[2], at[3], at[4], at[5]);
}
// Does the chip keep a client from writing to read-only pages? The checked copies of its commands lie in such (hgt_parse.h), and i915 and the manual don't say the same. In the kernel's own space, with nobody else in the engine.
// HGT_RO_*: what was seen. Only all four are good: a store that arrives nowhere proves nothing. silent: nothing at all was seen, and the engine is back
static uint32_t readOnlyOnce(Hgt *h, bool *silent)
{
	enum { TABLE = PT_SHIFT + 12 };
	uint32_t got = 0;
	*silent = false;
	HgtSpace *k = &h->space[0];
	const bool left = !h->cur || leave(h);
	if (left) h->cur = nullptr;                             // or enter() would leave it a second time, on a ring that is off: it takes that for an engine that doesn't come to rest
	else LOG(h, "read-only pages: not asked, the engine isn't free");
	const bool cleared = left && clearEU(h, 1);             // first: what the units hold is still somebody's
	if (left && h->eu.cpu) sayPlaces(h);
	if (left && !cleared) LOG(h, "read-only pages: not asked, the clearing before it failed");
	HgtMem m = {}, table = {};
	if (!cleared || !alloc(h, 3, &m)) {
		h->residue = HGT_NOBODY;
		*silent = !cleared && !h->lost && reset(h);
		return 0;
	}
	const uint32_t va = (h->euVa >> TABLE == 5 ? 7u : 5u) << TABLE;
	volatile uint32_t *d = (volatile uint32_t *)m.cpu;
	uint32_t *p = (uint32_t *)m.cpu;
	for (uint32_t i = 0; i < 1024; i += 341) { p = putStore(p, 0, va + 4096 + i * 4, 0xbad); p = putStore(p, 0, va + 8192 + i * 4, 0x600d + i); }
	*p++ = MI(OP_BATCH_END, 0); *p = 0;
	// The pages get a table of their own, so they come before the directory is loaded. The other way round a MacBookAir7,2 went by the old entry once (12-30, start C): it ran through the empty page
	// that stands for nothing until it met the clearing job's data, ipehr 87fd4000, and gave no answer
	if (!hgtMap(h, k, va, m.bus, 3)) {
		for (uint32_t i = 0; i < 2; i++) ((volatile HgtPte *)k->pt[va >> TABLE].cpu)[i] = pteRO(m.bus[i]);          // the commands, the page that must stay as it is; the third may change
		barrier();
		const bool in = enter(h, k);
		if (in) {
			Out o = begin(h, JOB_DW);
			invalidate(o); batch(o, va); flush(o); invalidate(o);
			crumb(o, ++h->crumb);
			end(h, o);
		}
		const bool answer = in && waitCrumb(h, h->crumb, 1000000);
		if (answer) got = HGT_RO_COMMAND | HGT_RO_COMMAND_RW;
		else { LOG(h, "read-only pages: no answer%s; asked at %x, the clearing's data at %x", in ? "" : ", the engine didn't take the directory", va, h->euVa); where(h); }
		bool through = false;
		for (uint32_t i = 0; i < 1024; i++) { if (d[1024 + i]) { got &= ~HGT_RO_COMMAND; through = true; } if (d[2048 + i] != (i % 341 ? 0 : 0x600d + i)) got &= ~HGT_RO_COMMAND_RW; }
		*silent = !answer && !through;                      // a store that went through is an answer, too
		if (through) LOG(h, "read-only pages: a command wrote to one");
		if (answer && !h->lost && h->cur == k && got && leave(h)) {              // the same from the execution units: the clearing job's marks
			h->cur = nullptr;
			// out of the directory before the clearing job's table moves, which may come to the same place
			dirEntry(h, k, va >> TABLE, k->scratchPT.bus[0]);
			table = k->pt[va >> TABLE]; k->pt[va >> TABLE] = HgtMem{};
			if (clearEU(h, 1)) {
				got |= HGT_RO_UNITS_RW;
				LOG(h, "read-only pages: now a clearing whose marks can't be written, it has to fail");
				h->marksRO = true;
				const bool all = clearEU(h, 1);
				h->marksRO = false;
				if (!all && !h->lost && !hgtClearSeen((const volatile uint32_t *)h->eu.cpu, h->mark)) got |= HGT_RO_UNITS;
			}
		}
	}
	if (!table.cpu && k->pt[va >> TABLE].cpu) {
		dirEntry(h, k, va >> TABLE, k->scratchPT.bus[0]);
		table = k->pt[va >> TABLE]; k->pt[va >> TABLE] = HgtMem{};
	}
	if (!h->lost && !reset(h, true)) lose(h);               // whatever that has left behind; no translation of the three pages lives on
	h->residue = HGT_NOBODY;                                // the first client gets cleared units: here a clearing was made to fail
	drop(h, &m); drop(h, &table);
	*silent = *silent && !h->lost;
	return got;
}
uint32_t hgtReadOnly(Hgt *h)
{
	h->roGood = false;
	if (!hgtIdle(h) || h->lost) return 0;
	bool silent;
	uint32_t got = readOnlyOnce(h, &silent);
	if (silent) {                                           // nothing was shown either way: once more, on an engine that has been reset. What was shown stands
		LOG(h, "read-only pages: nothing seen, the engine is reset: second and last try");
		got = readOnlyOnce(h, &silent);
	}
	LOG(h, "read-only pages: a command's store %s, a shader's %s (%x)", ~got & HGT_RO_COMMAND_RW ? "arrives nowhere, nothing shown" : got & HGT_RO_COMMAND ? "is stopped" : "GOES THROUGH",
	    ~got & HGT_RO_UNITS_RW ? "arrives nowhere, nothing shown" : got & HGT_RO_UNITS ? "is stopped" : "GOES THROUGH", got);
	h->roGood = got == HGT_RO_GOOD && !h->lost;
	return got;
}
#endif
uint32_t hgtHwsRead(Hgt *h, uint32_t dw) { return hws(h, dw); }
uint32_t hgtHwsGGTT(const Hgt *h) { return (h->border + P_HWS) << 12; }
