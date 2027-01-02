// The Gen8 engine on the simulated Broadwell. The command checker here only copies, so that jobs run; Broadwell's real one has its own tests. SPDX-License-Identifier: MIT
#include <unistd.h>
#include "bdw_sim.h"
#include "../hgt_parse.h"
#include <memory>
#include "marksjob.h"
#include "../hgt_turns.h"
#ifdef HGT_MARKS_TEST_NEVER_SHIP
#include "../hgt_marks.h"
#endif

static int checks, failed, evil;
static const char *part = "";
#define OK(x) do { checks++; if (!(x)) { failed++; printf("FAILED %s, line %d: %s\n", part, __LINE__, #x); if (getenv("FIRST")) { fflush(stdout); _exit(1); } } } while (0)       // FIRST: one is enough (planted defects)

#ifndef REAL_CHECKER
// evil 1: without the client's space (privileged), 2: outside of the copy, 3: high half set
void hgtParseBegin(HgtParse *p) { p->at = p->first; p->progLen = 0; p->why = nullptr; }
int hgtParseBatch(HgtParse *p, uint32_t va, uint32_t bytes)
{
	const uint32_t start = p->at;
	for (uint32_t i = 0; i < bytes / 4; i++) {
		if (!i || !((va / 4 + i) & 1023)) { if (!p->fetch(p->ctx, (va + i * 4) & ~4095u, p->page)) return HP_NOMAP; }
		if (p->at >= p->limit) return HP_LONG;
		p->chunk(p->ctx, p->at / HP_CHUNK)[p->at % HP_CHUNK] = p->page[(va / 4 + i) & 1023];
		p->at++;
	}
	p->at += p->at & 1;
	const uint32_t cmd[3] = {MI(OP_BATCH_START, 1) | (evil == 1 ? 0 : (uint32_t)MI_BATCH_PPGTT), evil == 2 ? va : p->base + start * 4, evil == 3};
	for (uint32_t c : cmd) p->prog[p->progLen++] = c;
	p->prog[p->progLen++] = HP_MARK;
	return HP_OK;
}
int hgtParseEnd(HgtParse *) { return HP_OK; }
#endif

struct Rig {
	Sim s;
	std::unique_ptr<Hgt> hp{new Hgt()};
	Hgt &h = *hp;
	HgtMem data[4] = {};
	HgtSpace *c[4] = {};
	int e;
	bool holes = false;             // the test itself broke a directory
	Rig(void (*plant)(Sim &) = nullptr) { memset((void *)&h, 0, sizeof h); s.verbose = getenv("V"); s.drv = &h; if (plant) plant(s); HgtOps o = s.ops(); e = hgtStart(&h, &o, 256ull << 20); if (!e) hgtIrq(&h, true); h.roGood = true; }       // readOnly() tests the probe itself
	bool open(int i) { int er; if (!s.alloc(8, &data[i])) return false; c[i] = hgtOpen(&h, &er, HgtOwner{(uint32_t)i + 10, 501, {}}); return c[i] && !hgtMap(&h, c[i], 0x40000000, data[i].bus, 8); }      // the second GB, too
	uint32_t *word(int i, uint32_t n) { return (uint32_t *)data[i].cpu + n; }
	int send(int i, std::vector<uint32_t> cmd, uint64_t *seq = nullptr) { uint64_t q; cmd.push_back(MI(OP_BATCH_END, 0)); if (cmd.size() & 1) cmd.push_back(0); memcpy(word(i, 4096), cmd.data(), cmd.size() * 4); HgtBatch b = {0x40004000, (uint32_t)cmd.size() * 4}; const int er = hgtSubmit(&h, c[i], &b, 1, seq ? seq : &q); audit(); return er; }
	// as the kext's worker: on an interrupt, or when hgtNextLook says so. False: not done in that time
	bool settle(uint32_t ms = 1000) { for (const uint64_t end = s.t + ms * 1000000ull; !hgtIdle(&h);) { if (s.t > end) return false; const uint64_t look = s.t + hgtNextLook(&h, s.t, h.irq) * 1000ull; while (s.t < look && !s.irq) { s.t += 2000; if (!s.ones) s.run(); } s.irq = false; hgtPump(&h); audit(); } return true; }
	// nobody can write a copy, only its own client sees it, nobody sees what the ring does behind it (it begins with a batch start), and nothing of it stays when no job is left
	void audit()
	{
		std::map<uint64_t, uint32_t> at;
		for (uint32_t i = 0; i < HGT_COPY_PAGES; i++) if (h.chunk[i / 256].cpu) at[h.chunk[i / 256].bus[i % 256]] = i;
		int wrong = 0;
		for (const HgtSpace &x : h.space) if (x.open && x.pd.cpu) for (uint32_t d = 0; d < 2048; d++) {
			const uint32_t *pt = s.page(((uint64_t *)x.pd.cpu)[d]);
			if (!pt) { wrong += !holes; continue; }
			if (pt == x.scratchPT.cpu) continue;
			for (uint32_t k = 0; k < 512; k++) { const uint64_t e = ((const uint64_t *)pt)[k]; auto m = at.find(e & PTE_ADDR); if (m != at.end()) wrong += hgtIdle(&h) || *s.page(e) == (MI(OP_BATCH_START, 1) | MI_BATCH_PPGTT) || e & 2 || d >> 9 != 2 || (d & 511) * 512 + k != m->second || h.chunkOf[m->second / 256] != &x; }
		}
		OK(!wrong);
	}
	void stop() { hgtStop(&h); for (HgtMem &m : data) if (m.cpu) s.free(&m); }
};
static std::vector<uint32_t> store(uint32_t va, uint32_t v) { return {MI(OP_STORE_DW, 2), va, 0, v}; }
static std::vector<uint32_t> operator+(std::vector<uint32_t> a, const std::vector<uint32_t> &b) { a.insert(a.end(), b.begin(), b.end()); return a; }
static void clean(Rig &r) { OK(!r.s.violations); if (r.s.violations) printf("  violations %d, last: %s\n", r.s.violations, r.s.last); }

static void works()
{
	part = "work";
	Rig r;
	OK(!r.e); if (r.e) return clean(r);
	OK(r.s.reg[PAT_LO] == 0x000a0907 && r.s.reg[PAT_HI] == 0x3b2b1b0b);
	OK(r.open(0) && r.open(1));
	for (int n = 0; n < 50; n++) for (int i = 0; i < 2; i++) {
		OK(!r.send(i, store(0x40000000 + n * 4, n * 2 + i + 1) + std::vector<uint32_t>{MI(OP_LRI, 1), GPR, 100u + i}));
		if (n % 3 == 0) OK(r.settle());
	}
	OK(r.settle());
	for (int n = 0; n < 50; n++) for (int i = 0; i < 2; i++) OK(*r.word(i, n) == (uint32_t)n * 2 + i + 1);
	for (int i = 0; i < 2; i++) { OK(!r.send(i, {MI(OP_SRM, 2), GPR, 0x40000400, 0})); OK(r.settle()); OK(*r.word(i, 256) == 100u + i); }       // each has its own registers back
	OK(r.h.st.switches > 4 && !r.h.st.badDir && !r.h.st.hangs);
	clean(r);
	part = "copies";
	// the client writes where the copies of its jobs are, from the first page on: nothing changes, and this job itself goes on behind it
	const uint32_t at = (uint32_t)(r.h.chunkOf[0] == r.c[0] ? 0 : 256);
	std::vector<uint32_t> w; for (int k = 0; k < 40; k++) w = w + store(HGT_COPY_VA + at * 4096 + k * 4, 0xffffffff);
	const int before = r.s.roWrites;
	OK(!r.send(0, w + store(0x40000800, 77))); OK(r.settle());
	OK(*r.word(0, 512) == 77 && r.s.roWrites == before + 40);
	// its ring part isn't to be seen, nor another client's copy
	OK(!r.send(1, store(HGT_COPY_VA + at * 4096, 5) + store(0xc0000000, 6) + store(0x7ffff000, 7))); OK(r.settle());
	for (evil = 1; evil <= 3; evil++) OK(r.send(0, store(0x40000800, 78)) == HGT_EREFUSED);
	evil = 0;
	OK(*r.word(0, 512) == 77);
	uint64_t high[1] = {HGT_COPY_VA};
	OK(hgtMap(&r.h, r.c[0], HGT_COPY_VA, high, 1) == HGT_EINVAL);
	// memory that goes back is out of the chip
	OK(hgtQuiesce(&r.h, r.c[0])); OK(!hgtUnmap(&r.h, r.c[0], 0x40000000, 8)); r.s.free(&r.data[0]); r.data[0] = HgtMem{};
	OK(!r.send(1, store(0x40000004, 9))); OK(r.settle());
	OK(hgtClose(&r.h, r.c[0]) && hgtClose(&r.h, r.c[1]));
	OK(!hgtLeftovers(&r.h));
	clean(r);
	part = "sleep";
	OK(r.open(2)); OK(!r.send(2, store(0x40000000, 1)));
	hgtSleep(&r.h); r.s.reset(); r.s.own.assign(HGT_GGTT_END, 0); r.s.reg[FORCEWAKE_ACK] = 0; OK(!hgtWake(&r.h));
	OK(!r.send(2, store(0x40000004, 2))); OK(r.settle()); OK(*r.word(2, 0) == 1 && *r.word(2, 1) == 2);
	r.stop();
	OK(!r.s.live && r.s.reg[PAT_LO] == 0x03030303 && r.s.reg[PAT_HI] == 0x03030303);
	clean(r);
}
// Copies of many clients: pieces go from one to the next, and nobody finds anything of the one before
static void pieces()
{
	part = "pieces";
	Rig r; OK(!r.e && r.open(0) && r.open(1)); if (failed) return;
	std::vector<uint32_t> big(20000, 0);                    // more than a table's worth of pages in a few jobs
	HgtMem m; r.s.alloc(256, &m); OK(!hgtMap(&r.h, r.c[0], 0x10000000, m.bus, 256)); ((uint32_t *)m.cpu)[256 * 1024 - 2] = MI(OP_BATCH_END, 0);
	const HgtBatch b = {0x10000000, 256 * 4096}; uint64_t q;
	for (int i = 0; i < 12; i++) { const int e = hgtSubmit(&r.h, r.c[0], &b, 1, &q); OK(!e || e == HGT_EFULL); if (e) OK(r.settle()); r.audit(); }
	OK(r.settle());
	OK(!r.send(1, store(0x40000000, 3))); OK(r.settle()); OK(*r.word(1, 0) == 3);
	uint32_t had = 0; for (HgtSpace *o : r.h.chunkOf) had += o == r.c[0];
	OK(had >= 2);
	OK(hgtClose(&r.h, r.c[0])); for (HgtSpace *o : r.h.chunkOf) OK(o != r.c[0]);
	OK(!hgtMap(&r.h, r.c[1], 0x10000000, m.bus, 256)); OK(!hgtSubmit(&r.h, r.c[1], &b, 1, &q)); OK(r.settle());
	OK(hgtClose(&r.h, r.c[1])); OK(!hgtLeftovers(&r.h)); r.s.free(&m); clean(r); r.stop(); OK(!r.s.live);
}
// The next client of a piece finds nothing of the one before behind its own copy
static void secrets()
{
	part = "secrets";
	Rig r; OK(!r.e && r.open(0));
	std::vector<uint32_t> w(3000, 0x1234); OK(!r.send(0, w)); OK(r.settle()); OK(hgtClose(&r.h, r.c[0]));
	OK(r.h.chunk[0].cpu && !r.h.chunkOf[0]);
	OK(r.open(1));
	for (uint32_t a = 1000; a < 1024; a += 7) { OK(!r.send(1, {MI(OP_LOOK, 0), HGT_COPY_VA + a * 4, MI(OP_SRM, 2), GPR, 0x40000000, 0})); OK(r.settle()); OK(!*r.word(1, 0)); }
	clean(r); r.stop();
}
// After a fault: never longer than 30 s, no violation, and either the other client goes on or the engine says that it is lost
static void after(Rig &r, bool lives, uint64_t from)
{
	OK(r.settle(30000)); OK(r.s.t - from < 45ull * 1000000000);
	OK(r.h.lost == !lives);
	const int e = r.send(1, store(0x40000010, 42));
	if (lives) { OK(!e); OK(r.settle(30000)); OK(*r.word(1, 4) == 42); } else OK(e == HGT_ELOST);
	clean(r);
	const bool stuck = r.h.stuck;
	r.stop();
	if (!stuck) OK(!r.s.live);
}
static void faults()
{
	struct Case { const char *name; void (*go)(Rig &); bool lives; } cases[] = {
		{"hang", [](Rig &r) { OK(!r.send(0, {MI(OP_SPIN, 0)})); }, true},
		{"wrong entry: a table entry of the client is empty", [](Rig &r) { ((uint64_t *)r.c[0]->pt[0x40000000 >> 21].cpu)[0] = 0; OK(!r.send(0, store(0x40000000, 1))); }, true},
		{"wrong entry: a directory leads nowhere", [](Rig &r) { r.holes = true; ((uint64_t *)r.c[0]->pd.cpu)[0x40000000 >> 21] = 0; OK(!r.send(0, store(0x40000000, 1))); }, true},
		{"wrong length", [](Rig &r) { const uint32_t dw[1] = {MI(OP_STORE_DW, 5)}; (void)hgtRunRing(&r.h, dw, 1); OK(r.s.violations == 1); r.s.violations = 0; }, true},
		{"lost interrupt", [](Rig &r) { r.s.loseIrq = true; OK(!r.send(0, store(0x40000000, 1))); }, true},
		{"reset never ready", [](Rig &r) { r.s.never = true; OK(!r.send(0, {MI(OP_SPIN, 0)})); }, false},
		{"reset never ends", [](Rig &r) { r.s.gdrstStuck = true; OK(!r.send(0, {MI(OP_SPIN, 0)})); }, false},
		{"all ones", [](Rig &r) { OK(!r.send(0, {MI(OP_WORK, 0), 5000})); r.s.ones = true; }, false},
		{"frozen", [](Rig &r) { r.s.frozen = true; OK(!r.send(0, store(0x40000000, 1))); }, false},
	};
	for (const Case &c : cases) {
		part = c.name;
		Rig r; OK(!r.e && r.open(0) && r.open(1)); if (r.e) return;
		OK(!r.send(1, store(0x40000000, 1))); OK(r.settle());
		const uint64_t from = r.s.t;
		c.go(r);
		after(r, c.lives, from);
	}
	part = "all ones for 2 s";
	{ Rig r; OK(r.open(0) && r.open(1)); OK(!r.send(0, {MI(OP_WORK, 0), 50000})); r.s.ones = true; for (int i = 0; i < 400; i++) { r.s.t += 5000000; hgtPump(&r.h); } r.s.ones = false; after(r, true, r.s.t); }
	part = "start with all ones, never ready, a lost entry";
	{ Rig r([](Sim &s) { s.ones = true; }); OK(r.e == HGT_ELOST && !r.s.live); }
	{ Rig r([](Sim &s) { s.never = true; }); OK(r.e == HGT_ELOST && !r.s.violations); }
	{ Rig r([](Sim &s) { s.gdrstStuck = true; }); OK(r.e == HGT_ELOST && !r.s.violations); }
	part = "no memory";
	for (int n = 0, e = 1; e; n++) { Rig r; r.stop(); Sim s; Hgt *h = &r.h; memset((void *)h, 0, sizeof *h); s.failAt = n; s.drv = h; HgtOps o = s.ops(); e = hgtStart(h, &o, 256ull << 20); OK(!e || e == HGT_ENOMEM); hgtStop(h); OK(!s.live && !s.violations); if (n > 40) { OK(!"never enough"); break; } }
	for (int n = 0; n < 24; n++) { Rig r; r.s.allocs = 0; r.s.failAt = n; HgtMem &d = r.data[1]; int er; r.s.failAt = -1; r.s.alloc(8, &d); r.s.allocs = 0; r.s.failAt = n; r.c[1] = hgtOpen(&r.h, &er, HgtOwner{11, 501, {}});
		if (r.c[1] && !hgtMap(&r.h, r.c[1], 0x40000000, d.bus, 8)) { const int e = r.send(1, store(0x40000000, 1)); OK(!e || e == HGT_ENOMEM); OK(r.settle()); }
		if (r.c[1]) OK(hgtClose(&r.h, r.c[1]));
		OK(!hgtLeftovers(&r.h)); clean(r); r.stop(); OK(!r.s.live); }
	part = "odd values, now and then"; int lost = 0;
	for (uint64_t seed = 1; seed <= 60 || (!lost && seed <= 960); seed++) {      // then every place, until it has happened: it takes an odd value just while the chip wakes up
		Rig r; r.s.seed = seed; if (!r.open(0) || !r.open(1)) { OK(false); continue; }
		r.s.oddIn = seed <= 60 ? 5 + seed * 7 : seed - 55;
		const uint64_t from = r.s.t;
		for (int n = 0; n < 40; n++) { (void)r.send(n & 1, store(0x40000000 + n * 4, n + 1)); if (n % 5 == 0) OK(r.settle(60000)); }
		OK(r.settle(60000)); OK(r.s.t - from < 300ull * 1000000000);
		clean(r); lost += r.s.lost; r.stop();
	}
	OK(lost > 0);                                              // it did happen that the driver was told "awake" too early
}
// Nothing of a client is left in the units, in local memory or in the modes it may set when the next one runs: the simulator says so at each batch. Here: the job runs, all of it is checked, and
// whatever isn't reached keeps the next client out
static void clearing()
{
	part = "clearing";
	const std::vector<uint32_t> mode = {MI(OP_LRI, 1), CACHE_MODE_1, 0x28002800}, look = {MI(OP_SRM, 2), CACHE_MODE_1, 0x40000020, 0, MI(OP_SRM, 2), L3CNTLREG, 0x40000024, 0};
	{
		Rig r; OK(!r.e && r.open(0) && r.open(1)); if (r.e) return;
		OK(!r.send(0, mode + look)); OK(r.settle()); OK((*r.word(0, 8) & 0x2840) == 0x2840);
		const int n = r.s.jobs;
		OK(!r.send(1, look)); OK(r.settle()); OK((*r.word(1, 8) & 0x2840) == 0x40 && *r.word(1, 9) == 0x00410021);
		OK(r.s.jobs == n + 1);
		OK(!r.send(0, look)); OK(r.settle()); OK((*r.word(0, 8) & 0x2840) == 0x2840);         // its own mode is back
		OK(r.h.st.between == (uint64_t)r.s.jobs && !r.h.st.resets);                                // a reset before each other client, none of them counted as a fault
		OK(r.s.jobs == n + 2 && r.h.st.clears == (uint64_t)r.s.jobs && !r.h.st.reclears);
		// always at another place
		std::map<uint32_t, int> at; uint32_t tables = 0; std::map<uint32_t, int> t;
		for (int i = 0; i < 40; i++) { OK(!r.send(i & 1, look)); OK(r.settle()); at[r.h.euVa]++; t[r.h.euPde]++; }
		tables = (uint32_t)t.size(); OK(at.size() > 38 && tables > 30);
		OK(hgtClose(&r.h, r.c[0]) && hgtClose(&r.h, r.c[1])); OK(!hgtLeftovers(&r.h));
		clean(r); r.stop(); OK(!r.s.live);
	}
	auto two = [&](const char *name, void (*plant)(Sim &), bool lives) {
		part = name;
		Rig r; OK(!r.e && r.open(0) && r.open(1)); if (r.e) return;
		OK(!r.send(0, look)); OK(r.settle());
		plant(r.s);
		(void)r.send(1, store(0x40000040, 9)); OK(r.settle(30000));
		OK(r.h.lost == !lives); OK((*r.word(1, 16) == 9) == lives); OK(!r.s.secondClient);
		clean(r); r.stop(); OK(!r.s.live);
	};
	two("one thread is missed once", [](Sim &s) { s.lazyThread = 335; s.lazyTimes = 1; }, true);
	two("the first thread is never reached", [](Sim &s) { s.lazyThread = 0; }, false);
	two("a thread of the second slice is never reached", [](Sim &s) { s.lazyThread = 200; }, false);
	two("a local memory is never reached", [](Sim &s) { s.lazySlm = 4; }, false);
	two("a thread at a place that a GT3 doesn't have", [](Sim &s) { s.alsoAt = 3 << 7; }, false);
	two("a fifth unit in the first row", [](Sim &s) { s.alsoAt = 4 << 3; }, false);
	two("a fifth unit in the second row", [](Sim &s) { s.alsoAt = 12 << 3; }, false);
	two("an eighth thread", [](Sim &s) { s.alsoAt = 8 << 3 | 7; }, false);
	two("a thread of a third slice", [](Sim &s) { s.alsoAt = 2 << 9 | 8 << 3; }, false);
	two("one missed and one too many", [](Sim &s) { s.lazyThread = 17; s.alsoAt = 7; }, false);
	part = "fuses";
	struct { uint32_t r, v; int e; } f[] = {{FUSE2, 1 << 25, HGT_EREFUSED}, {FUSE2, 7 << 25, HGT_EREFUSED}, {FUSE2, 3 << 25 | 1 << 21, HGT_EREFUSED}, {EU_DISABLE0, 1 << 23, HGT_EREFUSED}, {EU_DISABLE0, 1u << 31, HGT_EREFUSED}, {EU_DISABLE1, 0xffff8000, HGT_EREFUSED}, {EU_DISABLE1, 0x10000, 0}};
	static uint32_t reg, val;
	for (auto &x : f) { reg = x.r; val = x.v; Rig r([](Sim &s) { s.reg[reg] = val; }); OK(r.e == x.e); clean(r); r.stop(); OK(!r.s.live); }
}
#if !HGT_CLEAR_PROVEN
// As shipped: the engine is the first program's, until the driver starts anew
static void alone()
{
	part = "one program";
	Rig r; OK(!r.e); if (r.e) return;
	auto open = [&](uint32_t pid, uint32_t uid, uint8_t code, int *er) { HgtOwner o{pid, uid, {}}; o.code[19] = code; return hgtOpen(&r.h, er, o); };
	auto refused = [&](uint32_t pid, uint32_t uid, uint8_t code) { int er = 0; return !open(pid, uid, code, &er) && er == HGT_EREFUSED; };
	int er; HgtSpace *a = open(10, 501, 1, &er); OK(a); HgtSpace *b = open(10, 501, 1, &er); OK(b);          // the same one twice
	OK(refused(11, 501, 1)); OK(refused(10, 502, 1)); OK(refused(10, 501, 2)); OK(refused(0, 501, 1));
	OK(r.s.alloc(8, &r.data[0])); r.c[0] = a; OK(!hgtMap(&r.h, a, 0x40000000, r.data[0].bus, 8));
	OK(!r.send(0, store(0x40000000, 5))); OK(r.settle()); OK(*r.word(0, 0) == 5);
	OK(hgtClose(&r.h, a) && hgtClose(&r.h, b));
	OK(refused(11, 501, 1));                                // also when the first has gone
	hgtSleep(&r.h); r.s.reset(); r.s.own.assign(HGT_GGTT_END, 0); r.s.reg[FORCEWAKE_ACK] = 0; OK(!hgtWake(&r.h));
	OK(refused(11, 501, 1));
	a = open(10, 501, 1, &er); OK(a); OK(hgtClose(&r.h, a));
	r.c[0] = nullptr; clean(r); r.stop(); OK(!r.s.live);
	Rig n; OK(!n.e); HgtSpace *x = hgtOpen(&n.h, &er); OK(x); OK(!hgtOpen(&n.h, &er) && er == HGT_EREFUSED); clean(n); n.stop();         // nobody's: never the same
}
#endif
#ifdef REAL_CHECKER
// The engine with Broadwell's own checker: what it lets through runs, and what it writes on the ring is what the engine accepts
static void real()
{
	part = "real checker";
	Rig r; OK(!r.e && r.open(0) && r.open(1)); if (r.e) return;
	for (int i = 0; i < 20; i++) { uint64_t q = 0; const int e = r.send(i & 1, std::vector<uint32_t>(i * 50 + 1, 0), &q); OK(!e); OK(r.settle()); OK(r.c[i & 1]->completed >= q); }
	OK(r.h.st.switches && !r.h.st.hangs);
	OK(r.send(0, {MI(OP_SPIN, 0)}) == HGT_EREFUSED);
	OK(!r.send(0, store(0x40000000, 7))); OK(r.settle()); OK(*r.word(0, 0) == 7);
	OK(r.send(0, store(HGT_COPY_VA, 1)) == HGT_EREFUSED);
	OK(r.send(0, {MI(OP_BATCH_START, 1) | MI_BATCH_PPGTT, HGT_COPY_VA, 0}) == HGT_EREFUSED);
	OK(r.send(0, {MI(OP_BATCH_START, 1) | MI_BATCH_PPGTT, 0x40004000, 1}) == HGT_EREFUSED);
	OK(r.send(0, {MI(OP_LRI, 1), 0x2270, 0}) == HGT_EREFUSED);
	OK(!r.send(1, {0})); OK(r.settle());
	clean(r); r.stop(); OK(!r.s.live);
}
#endif
// the probe tells a chip that keeps to read-only pages from one that doesn't, and leaves the engine working
// Which places count as a GT3's: by the numbers a real HD 6000 gave on 2026-12-30, when units 0 to 7 were expected: 168 threads and an odd place
static void places()
{
	part = "places";
	const uint32_t mark = 0x1234567;
	std::vector<uint32_t> b(EU_PAGES * 1024); uint32_t *m = b.data() + EU_MARKS / 4;
	auto fill = [&](uint32_t (*unit)(uint32_t)) {
		std::fill(b.begin(), b.end(), 0); m[EU_FLAG] = mark;
		for (uint32_t s = 0; s < 6; s++) { const uint32_t sr = s / 3 << 14 | s % 3 << 12; m[EU_SLM_AT + (sr >> 12)] = mark; for (uint32_t t = 0; t < 56; t++) { const uint32_t x = sr | unit(t / 7) << 8 | t % 7, i = (x >> 5 & 0x7f8) | (x & 7); OK(euSr0(i) == x); m[i] = mark; } }
	};
	fill([](uint32_t u) { return (u & 3) | (u & 4) << 1; }); OK(hgtClearSeen(m - EU_MARKS / 4, mark) == EU_ALL);
	uint32_t n = 0; for (uint32_t i = 0; i < EU_PLACES; i++) n += m[i] == mark; OK(n == 336 + 6 + 1);
	for (uint32_t i = 0; i < EU_PLACES; i++) {              // one less or one more is never all, wherever it is
		const uint32_t was = m[i]; if (i == EU_FLAG) continue;
		m[i] = was ? 0 : mark; const uint32_t seen = hgtClearSeen(b.data(), mark); m[i] = was;
		if (seen == EU_ALL || !!(seen & EU_ODD) != !was) { printf("  place %x\n", i); OK(false); }
	}
	fill([](uint32_t u) { return u; }); OK(hgtClearSeen(b.data(), mark) == (EU_ODD | 6 << 16 | 168));        // a row of eight: not this chip
	part = "places in the log";
	auto line = [](Rig &r, const char *x) { const bool y = r.s.said.find(x) != std::string::npos; if (!y) printf("%s", r.s.said.c_str()); return y; };
	const char *whole = "slice 1, units 0 to 15 of each subslice: 7f7f7f7f 00000000 7f7f7f7f 00000000, 7f7f7f7f 00000000 7f7f7f7f 00000000, 7f7f7f7f 00000000 7f7f7f7f 00000000";
	{ Rig r; OK(hgtReadOnly(&r.h) == HGT_RO_GOOD); OK(line(r, whole)); OK(line(r, "local memories 77, last thread started")); OK(r.s.said.find("doesn't have") == std::string::npos); clean(r); r.stop(); }
	{ Rig r; r.s.alsoAt = 5 << 3 | 2; OK(hgtReadOnly(&r.h) != HGT_RO_GOOD); OK(line(r, whole)); OK(line(r, "doesn't have: 1, sr0 of the first (10000: a local memory's): 502 0")); r.stop(); }
	{ Rig r; r.s.lazyThread = 336 - 56; OK(hgtReadOnly(&r.h) != HGT_RO_GOOD); OK(line(r, "slice 1, units 0 to 15 of each subslice: 7f7f7f7f 00000000 7f7f7f7f 00000000, 7f7f7f7f 00000000 7f7f7f7f 00000000, 7e7f7f7f")); r.stop(); }
}
static void readOnly()
{
	part = "read-only pages";
	for (int bad = 0; bad < 2; bad++) {
		Rig r;
		OK(!r.e); if (r.e) return clean(r);
		r.s.roIgnored = bad;
		const uint32_t got = hgtReadOnly(&r.h);
		if (bad) OK(got == (HGT_RO_COMMAND_RW | HGT_RO_UNITS_RW)); else OK(got == HGT_RO_GOOD);
		if (got != (bad ? HGT_RO_COMMAND_RW | HGT_RO_UNITS_RW : HGT_RO_GOOD)) printf("  chip %d: %x\n", bad, got);
		OK(!r.h.lost && hgtIdle(&r.h) && !r.h.marksRO);
		r.s.roIgnored = false;
		OK(r.open(0) == !bad);                  // nobody gets the engine of a chip that fails
		if (!bad && r.c[0]) OK(!r.send(0, store(0x40000000, 5)) && r.settle() && *r.word(0, 0) == 5);
		clean(r);
		r.stop();
	}
	auto said = [](Rig &r, const char *x) { int n = 0; for (size_t at = 0; (at = r.s.said.find(x, at)) != std::string::npos; at++) n++; return n; };
	// The pages' own table comes before the directory is loaded, whether the chip keeps old entries or not and wherever the clearing job lies; nothing is left twice, one reset, no memory stays behind
	static const std::vector<uint32_t> at[] = {{5, 7, 5}, {9, 5, 7}, {7, 5, 1}, {1023, 7, 5}};
	for (int i = 0; i < 8; i++) {
		Rig r; r.s.fresh = i & 1; r.s.places = at[i / 2];
		const int live = r.s.live, resets = r.s.resets;
		OK(!r.e && hgtReadOnly(&r.h) == HGT_RO_GOOD && r.h.roGood);
		OK(r.s.live == live && r.s.resets == resets + 1 && !r.s.staleDirs);
		OK(!said(r, "come to rest") && !said(r, "no answer") && !said(r, "last try"));
		int tables = 0; for (const HgtMem &m : r.h.space[0].pt) tables += m.cpu != nullptr;
		OK(tables == 1);
		OK(r.open(0) && !r.send(0, store(0x40000000, 5)) && r.settle() && *r.word(0, 0) == 5);
		clean(r); r.stop();
	}
	// No answer once: a second try after a reset, which has to show all four itself. Twice: nobody gets the engine. A write that went through is an answer, and there is no second try
	for (int n = 1; n < 4; n++) {
		Rig r; r.s.mute = n;
		const int live = r.s.live;
		const uint32_t got = hgtReadOnly(&r.h);
		OK(got == (n == 1 ? HGT_RO_GOOD : 0) && r.h.roGood == (n == 1) && !r.h.lost && r.s.live == live);
		OK(said(r, "last try") == 1 && said(r, "no answer") == (n == 1 ? 1 : 2) && said(r, "directory loaded ") == said(r, "no answer") && said(r, "client 0's; for acthd memory has table") == said(r, "no answer"));
		r.s.mute = 0;
		OK(r.open(0) == (n == 1));
		if (r.c[0]) OK(!r.send(0, store(0x40000000, 5)) && r.settle() && *r.word(0, 0) == 5);
		clean(r); r.stop();
	}
	for (int bad = 0; bad < 2; bad++) {
		Rig r; r.s.mute = 1; r.s.muteLate = true; r.s.roIgnored = bad;
		const uint32_t got = hgtReadOnly(&r.h);
		OK(r.h.roGood == !bad && said(r, "last try") == !bad && said(r, "a command wrote to one") == bad);
		if (bad) OK(got != HGT_RO_GOOD && !r.open(0)); else OK(got == HGT_RO_GOOD);
		clean(r); r.stop();
	}
	{ Rig r; r.s.lazyThread = 100; r.s.lazyTimes = 1; OK(hgtReadOnly(&r.h) == HGT_RO_GOOD && said(r, "last try") == 1); clean(r); r.stop(); }        // a clearing that missed one thread once
	// Whoever has the engine gets more memory: new tables, which the chip sees only when the directory is loaded again. Before a job, while one runs, and for the copies' own window
	for (int runs = 0; runs < 2; runs++) {
		Rig r; OK(!r.e && r.open(0));
		HgtMem m[6] = {};
		for (uint32_t i = 0; i < 6; i++) {
			const uint32_t va = 0x50000000 + i * 0x200000;
			OK(!r.send(0, runs ? std::vector<uint32_t>{MI(OP_WORK, 0), 300} + store(0x40000000 + i * 4, i + 1) : store(0x40000000 + i * 4, i + 1)));
			if (!runs) OK(r.settle());
			OK(r.s.alloc(2, &m[i]) && !hgtMap(&r.h, r.c[0], va, m[i].bus, 2) && !r.send(0, store(va + 4096, i + 77)));
			if (!runs) OK(r.settle());
		}
		OK(r.settle());
		for (uint32_t i = 0; i < 6; i++) OK(*r.word(0, i) == i + 1 && ((uint32_t *)m[i].cpu)[1024] == i + 77);
		OK(!r.s.staleDirs && !r.h.st.hangs);
		clean(r); r.stop(); for (HgtMem &x : m) if (x.cpu) r.s.free(&x);
	}
	Rig r([](Sim &s) { (void)s; });         // a chip that answers nothing is no good chip
	r.s.frozen = true;
	OK(!r.e && hgtReadOnly(&r.h) != HGT_RO_GOOD && !r.open(0));
	Rig fresh;                              // nor of one that nobody has asked
	fresh.h.roGood = false;
	OK(!fresh.e && !fresh.open(0));
}
#if HGT_CLEAR_PROVEN && defined(REAL_CHECKER)
// One program leaves marks in every register and all local memory and goes, the next looks for them (marksjob.h). The programs of the units are run, also the clearing's own (bdw_eu.h).
// taken: the clearing taken out. hole: of the 330 big groups' clearing one instruction (g12 and g13) does nothing, and its marks say all is well. It has to find them both times
static void marks(bool taken, bool hole = false)
{
	Rig r; OK(!r.e); if (r.e) return;
	r.h.keepResidue = taken; r.s.runs = true; if (hole) r.s.hole = 2;
	enum : uint32_t { VA = 0x40000000, CMD = EU_PAGES * 4096, PATTERN = 0xb1a5f00d };
	MarksSeen seen[2] = {};
	for (int i = 0; i < 2; i++) {
		OK(r.open(i)); if (!r.c[i]) return;
		const uint32_t bytes = marksJob(r.word(i, CMD / 4), r.word(i, 0), VA, PATTERN, i == 1); OK(bytes);
		uint64_t q; const HgtBatch b = {VA + CMD, bytes}; const int e = hgtSubmit(&r.h, r.c[i], &b, 1, &q); OK(!e); if (e) { printf("  refused: %d\n", e); return; }
		OK(r.settle(20000)); OK(!r.c[i]->dead);
		seen[i] = marksSeen(r.word(i, 0));
		OK(hgtClose(&r.h, r.c[i]));
	}
	const MarksSeen &m = seen[1];
	printf("marks, %s: %u of 336 threads and %u of 6 local memories looked at; found in %u threads, %u registers, %u dwords\n", taken ? "clearing taken out" : hole ? "clearing with a hole" : "with the clearing", m.threads, m.slms, m.hit, m.regs, m.words);
	OK(m.threads == 336 && m.slms == 6);
	if (taken && r.s.violations != 3) printf("  complaints: %d\n", r.s.violations);
	if (taken) OK(m.hit == 336 && m.regs >= 336 * 110 && m.words == 6 * 16384 && r.s.violations == 3); else if (hole) OK(m.hit == 330 && m.regs == 660 && !m.words && !r.s.violations); else { OK(!m.hit && !m.regs && !m.words); clean(r); }
	r.stop();
}
#endif
#ifdef HGT_MARKS_TEST_NEVER_SHIP
// What the kext's test build does with a real chip, line for line (hgt_marks.h), after the same probe for read-only pages as there. HGT_CLEAR_PROVEN is 0, as in the build that ran on the chip
static int keeps;
static void driversMarks(void (*plant)(Sim &), int want, std::vector<const char *> says)
{
	part = "the driver's own marks";
	Rig r; OK(!r.e); if (r.e) return;
	OK(hgtReadOnly(&r.h) == HGT_RO_GOOD);
	OK(!r.s.violations);
	r.s.runs = true; if (plant) plant(r.s);
	keeps = 0; const bool ending = false; const size_t from = r.s.said.size();
	const int got = hgtMarksRun(&r.h, HgtOwner{~0u, 0, {}}, [] { keeps++; }, &ending);
	const std::string said = r.s.said.substr(from);
	if (getenv("V") || got != want) printf("%s", said.c_str());
	OK(got == want); if (want == MARKS_GOOD) OK(r.s.violations == 2);          // both by the second client, while the clearing is out
	OK(!hgtMarksKept); OK(keeps >= (want == MARKS_STOPPED ? 3 : 9));
	for (const char *l : says) { OK(said.find(l) != std::string::npos); if (said.find(l) == std::string::npos) printf("  not said: %s\n", l); }
	r.stop();
}
bool hgtMarksKept;
static void marksBuild()
{
	const char *out = "marks 2 of 4: clearing taken out: looked at 336 threads, 6 local memories, found ", *in = "marks 4 of 4: with the clearing: looked at 336 threads, 6 local memories, found 0 registers in 0 threads, 0 dwords";
	driversMarks(nullptr, MARKS_GOOD, {"marks 1 of 4: clearing taken out: left in 336 threads and 6 local memories, 0 clearings", out, " in 336 threads, 98304 dwords, 0 clearings", "marks 3 of 4: with the clearing: left in 336 threads and 6 local memories, 1 clearings", in, "marks: found without the clearing, none with it"});
	driversMarks([](Sim &s) { s.hole = 2; }, MARKS_WRONG, {"marks 4 of 4: WRONG, with the clearing: looked at 336 threads, 6 local memories, found 660 registers in 330 threads, 0 dwords", "marks: NOT AS EXPECTED"});
	driversMarks([](Sim &s) { s.lazyThread = 5; }, MARKS_STOPPED, {"marks: STOPPED"});        // the clearing misses a thread each time: nobody gets the engine
	driversMarks([](Sim &s) { s.hangs = true; }, MARKS_STOPPED, {"marks 1 of 4: NO ANSWER (dead 1", "marks: STOPPED"});       // a job that never ends: the test does, and sends nothing more
}
#endif
static uint32_t stageMax, stageNow; static std::map<uint32_t, uint32_t> stageWrote; static void (*stageWr)(void *, uint32_t, uint32_t);
// The kext's two clients in turn (selfTest), through the real parser: each finds its own word of the round before
[[maybe_unused]] static void turns()
{
	part = "two clients in turn";
	Rig r; OK(!r.e); if (r.e) return;
	OK(r.open(0) && r.open(1));
	uint32_t before[2] = {};
	for (uint32_t round = 1; round < 40; round++) {
		for (uint32_t k = 0; k < 2; k++) { const HgtBatch b{0x40000000 + 4 * 4096, hgtTurnJob(r.word((int)k, 4096), 0x40000000, 0x40001000, round * 2 + k)}; uint64_t q; OK(!hgtSubmit(&r.h, r.c[k], &b, 1, &q)); }
		OK(r.settle());
		for (uint32_t k = 0; k < 2; k++) { OK(*r.word((int)k, 0) == round * 2 + k); OK(*r.word((int)k, 1024) == before[k]); before[k] = round * 2 + k; }
	}
	OK(!r.h.st.hangs && !r.s.violations && r.h.st.clears >= 78);
	r.stop();
}
// Nothing to do: the engine may sleep, and whoever touches a register wakes it first
static void rested(Rig &r, uint32_t ms = 200) { for (const uint64_t end = r.s.t + ms * 1000000ull; r.s.t < end;) { r.s.t += hgtNextLook(&r.h, r.s.t, r.h.irq) * 1000ull; hgtPump(&r.h); } }
[[maybe_unused]] static void parking()
{
	const uint32_t low = 6u << 24, top = 0x14u << 24;
	part = "at rest";
	{
		Rig r; OK(!r.e && r.open(0) && r.open(1)); if (r.e) return;
		OK(!r.send(0, store(0x40000000, 1))); OK(r.settle());
		OK(r.h.parked && !r.s.up && r.s.naps && r.s.reg[RPNSWREQ] == top);       // at once; the clock only later
		rested(r); OK(r.h.parked && !r.s.up && r.s.reg[RPNSWREQ] == low);
		const uint64_t parks = r.h.st.parks; rested(r, 5000); OK(r.h.st.parks == parks);     // and nothing wakes it
		for (int i = 0; i < 40; i++) { OK(!r.send(i & 1, store(0x40000000 + 4 * i, 100 + i))); OK(r.s.reg[RPNSWREQ] == top || i); OK(r.settle()); OK(*r.word(i & 1, i) == 100u + i); if (i % 7 == 0) rested(r); }
		OK(!r.send(0, {MI(OP_WORK, 0), 300000})); hgtPump(&r.h); OK(r.s.up && !r.h.parked);       // awake as long as it works
		OK(r.settle(3000)); OK(!r.s.up);
		OK(r.s.reg[RC_CONTROL] == 0x90040000 && !r.h.rcSet);
		uint64_t bus = r.data[0].bus[0]; OK(!hgtMap(&r.h, r.c[0], 0x50000000, &bus, 1)); OK(hgtQuiesce(&r.h, r.c[0])); OK(!hgtUnmap(&r.h, r.c[0], 0x50000000, 1)); hgtPump(&r.h); OK(r.h.parked);
		hgtIrq(&r.h, false); hgtIrq(&r.h, true); hgtPump(&r.h); OK(r.h.parked && !(r.s.reg[RING_IMR] & GT_RENDER_USER));
		hgtSleep(&r.h); OK(!r.s.up && !r.h.parked); r.s.reg[RC_CONTROL] = 0; OK(hgtWake(&r.h) == HGT_OK); rested(r); OK(r.h.parked && r.s.reg[RC_CONTROL] == 0x90040000);
		after(r, true, r.s.t); OK(!r.h.st.asleep && !r.h.st.hangs && !r.h.st.unparkFails);
		OK(r.s.reg[RC_CONTROL] == 0 && !r.s.up);        // as found after that sleep
	}
	part = "sleep off in the firmware";
	{ Rig r([](Sim &s) { s.reg[RC_CONTROL] = 0; }); OK(r.open(0) && r.open(1)); rested(r); OK(r.h.parked && r.h.rcSet && r.s.reg[RC_CONTROL] == 0x90040000 && r.s.reg[RC6_THRESHOLD] == 625); after(r, true, r.s.t); OK(!r.s.reg[RC_CONTROL]); }
	part = "looked at and switched by hand";
	{
		Rig r; HgtLook l; OK(r.open(0) && r.open(1)); rested(r);
		OK(hgtLook(&r.h, &l) && l.slept && l.head == l.tail && l.asked == low && l.rc == 0x90040000); OK(r.h.parked && !r.s.up);
		hgtRest(&r.h, false); OK(r.s.up && r.s.reg[RPNSWREQ] == top); const uint32_t naps = r.s.naps; rested(r); OK(r.s.up && r.s.naps == naps && r.s.reg[RPNSWREQ] == top);
		OK(hgtLook(&r.h, &l) && !l.slept && r.s.up);
		hgtRest(&r.h, true); OK(!r.s.up); rested(r); OK(r.s.reg[RPNSWREQ] == low);
		OK(!r.send(0, {MI(OP_WORK, 0), 300000})); hgtPump(&r.h); OK(hgtLook(&r.h, &l) && !l.slept && r.s.up); hgtRest(&r.h, false); hgtRest(&r.h, true); OK(r.s.up); OK(r.settle(3000));
		hgtSleep(&r.h); OK(!hgtLook(&r.h, &l)); hgtRest(&r.h, false); OK(!r.s.up); OK(hgtWake(&r.h) == HGT_OK); rested(r); OK(r.s.up); hgtRest(&r.h, true);
		r.s.wakeNever = true; OK(!hgtLook(&r.h, &l)); r.s.wakeNever = false; after(r, true, r.s.t);
	}
	part = "an odd answer just before it is woken";           // it gives up before it has asked: the next try still has to wait for the old answer to go
	{
		Rig r; r.s.clearUs = 100; OK(r.open(0) && r.open(1)); OK(!r.send(0, store(0x40000000, 1))); OK(r.settle());
		for (int i = 0; i < 5000 && r.s.up; i++) { r.s.t += 10000; hgtPump(&r.h); } OK(!r.s.up && r.s.reg[FORCEWAKE_ACK] & 1);
		r.s.oddReg = FORCEWAKE_ACK; r.s.oddValue = ~0u; r.s.oddTimes = 1; OK(!r.send(0, store(0x40000000, 2))); OK(r.settle()); OK(*r.word(0, 0) == 2 && !r.s.violations && !r.h.st.hangs); after(r, true, r.s.t);
	}
	part = "sleeps with its ring off";                      // nobody's turn: the driver itself turned it off, nothing was forgotten
	{
		Rig r; hgtReadOnly(&r.h); hgtPump(&r.h); rested(r); const uint32_t naps = r.s.naps; OK(!(r.s.reg[RING_CTL] & 1) && !r.s.up && naps);
		OK(r.open(0) && r.open(1)); OK(!r.send(1, store(0x40000000, 1))); OK(r.settle()); rested(r);
		OK(!r.h.st.unparkFails && !r.h.noPark && !r.s.up && r.s.naps > naps); after(r, true, r.s.t);
	}
	part = "kept awake";
	{ Rig r; r.h.noPark = true; const uint32_t naps = r.s.naps; OK(r.open(0) && r.open(1)); OK(!r.send(0, store(0x40000000, 1))); OK(r.settle()); rested(r); OK(r.s.up && r.s.naps == naps && r.s.reg[RPNSWREQ] == top); after(r, true, r.s.t); }
	struct Case { const char *name; void (*go)(Rig &); bool lives, fails; } cases[] = {
		{"wakes after 30 ms", [](Rig &r) { r.s.wakeUs = 30000; }, true, false},
		{"wakes after 200 ms", [](Rig &r) { r.s.wakeUs = 200000; }, true, true},
		{"never wakes", [](Rig &r) { r.s.wakeNever = true; }, false, true},
		{"the old answer stays for 1 ms", [](Rig &r) { r.s.clearUs = 1000; }, true, false},
		{"sleep loses the ring", [](Rig &r) { r.s.forgets = true; }, true, true},
	};
	for (const Case &c : cases) for (int how = 0; how < 4; how++) {
		part = c.name;
		Rig r; OK(!r.e && r.open(0) && r.open(1)); if (r.e) return;
		OK(!r.send(1, store(0x40000000, 1))); OK(r.settle()); c.go(r); hgtPump(&r.h);
		OK(!r.send(0, store(0x40000000, 1))); for (int k = 0; k < 60 && !hgtIdle(&r.h); k++) rested(r, 500);
		OK(hgtIdle(&r.h));
		if (r.s.wakeUs == 200000) r.s.t += 1000000;
		OK((r.h.st.unparkFails != 0) == c.fails); OK(r.h.st.unparkFails <= 1);
		if (c.fails && c.lives) { const uint32_t naps = r.s.naps; OK(!r.send(0, store(0x40000000, 2))); rested(r, 500); OK(hgtIdle(&r.h) && r.s.up && r.s.naps == naps); }      // once is enough
		if (r.s.forgets) OK(r.h.st.resets == 1 && !r.h.st.hangs);      // started anew at once, nobody blamed
		const uint64_t from = r.s.t;
		if (how == 1) { hgtSleep(&r.h); OK((hgtWake(&r.h) == HGT_OK) == (c.lives && r.s.wakeUs < 50000)); }
		if (how == 2) hgtClose(&r.h, r.c[0]);
		if (how == 3) { r.stop(); OK(!r.s.violations); continue; }
		if (how == 1 && r.h.lost) { r.stop(); OK(!r.s.violations); continue; }
		after(r, c.lives, from);
	}
	part = "silent while it sleeps";
	{ Rig r; OK(r.open(0) && r.open(1)); rested(r); r.s.ones = true; OK(!r.send(0, store(0x40000000, 7))); for (int i = 0; i < 400; i++) { r.s.t += 5000000; hgtPump(&r.h); } r.s.ones = false; after(r, true, r.s.t); }
}
// The engine doesn't come to rest as the books have it, though its ring is empty: nobody did anything wrong, so nobody may lose anything, however often it happens. A client that hangs is found as soon as ever
enum { TURNS, PARKS, SLEEPS, WAYS };
static uint64_t hangNs(void (*plant)(Sim &))
{
	Rig r; OK(!r.e && r.open(0) && r.open(1)); OK(!r.send(1, store(0x40000000, 1))); OK(!r.send(0, store(0x40000000, 1))); OK(r.settle());
	if (plant) plant(r.s);
	const uint64_t from = r.s.t; OK(!r.send(0, {MI(OP_SPIN, 0)})); OK(!r.send(1, store(0x40000000, 2)));
	OK(r.settle(30000)); const uint64_t took = r.s.t - from;
	OK(r.c[0]->dead && !r.c[1]->dead && r.h.st.hangs == 1 && *r.word(1, 0) == 2);
	r.s.noIdle = r.s.headStays = 0; after(r, true, r.s.t);
	return took;
}
// The engine really stops for good somewhere on a client's way out, or behind it. Who is out of it then depends on what was still missing
[[maybe_unused]] static void wayOut()
{
	for (int times : {1, 3}) {
		part = "hangs behind its last number";              // all of the client's work and its registers are there: a reset, and nobody is out
		Rig r; OK(!r.e && r.open(0) && r.open(1)); if (r.e) return;
		for (int i = 0; i < 2; i++) { OK(!r.send(i, {MI(OP_LRI, 1), GPR, 100u + i})); OK(r.settle()); }
		r.s.behind = times; const uint64_t resets = r.h.st.resets;
		for (uint32_t n = 0; n < 4; n++) for (int i = 0; i < 2; i++) { OK(!r.send(i, store(0x40000000 + n * 4, n * 4 + i) + std::vector<uint32_t>{MI(OP_SRM, 2), GPR, 0x40000400 + n * 4, 0})); OK(r.settle(3000)); OK(*r.word(i, n) == n * 4 + i && *r.word(i, 256 + n) == 100u + i); }
		OK(!r.s.behind && r.h.st.resets == resets + times && !r.h.st.hangs && !r.h.st.endedFor && !r.c[0]->dead && !r.c[1]->dead); after(r, true, r.s.t);
	}
	for (int times : {1, 3}) {
		part = "hangs behind the clearing's last number";   // whoever was there before has nothing to do with it
		Rig r; OK(!r.e && r.open(0) && r.open(1)); if (r.e) return;
		for (int i = 0; i < 2; i++) { OK(!r.send(i, store(0x40000000, 1))); OK(r.settle()); }
		r.s.behindClear = times;
		for (uint32_t n = 0; n < 6; n++) for (int i = 0; i < 2; i++) { OK(!r.send(i, store(0x40000000 + n * 4, n * 4 + i))); OK(r.settle(3000)); OK(*r.word(i, n) == n * 4 + i); }
		OK(!r.s.behindClear && !r.h.st.hangs && !r.c[0]->dead && !r.c[1]->dead && !r.c[0]->hangs && !r.c[1]->hangs); after(r, true, r.s.t);
	}
}

// It hangs while registers go into memory or come from there. Whoever has no unfinished job keeps its device, and what it goes on with is an image of its own, never half of one
[[maybe_unused]] static void stuck()
{
	struct Case { const char *name; int Sim::*what; } cases[] = {{"the saving hangs", &Sim::saveStuck}, {"the loading hangs", &Sim::loadStuck}};
	for (const Case &c : cases) for (int times : {1, c.what == &Sim::saveStuck ? 3 : 2, 1 << 30}) for (int way = 0; way < WAYS; way++) for (int clients = 2; clients <= 3; clients++) {
		static char name[100]; snprintf(name, sizeof name, "%s, %d times, %s, %d clients", c.name, times, way == TURNS ? "turns" : way == PARKS ? "parked between" : "asleep between", clients); part = name;
		const bool saves = c.what == &Sim::saveStuck, all = !saves && times == 1 << 30;
		Rig r; OK(!r.e); if (r.e) return;
		for (int i = 0; i < clients; i++) { OK(r.open(i)); OK(!r.send(i, {MI(OP_LRI, 1), GPR, 100u + i})); OK(r.settle()); }
		OK(!r.send(0, store(0x40000000, 1))); OK(r.settle());       // all images saved once, and the last one's is, too
		if (way == PARKS) rested(r);
		const HgtStats was = r.h.st; const uint64_t from = r.s.t;
		r.s.*c.what = times; if (all) r.s.latest = from + 30000000000;
		for (uint32_t n = 0; n < 4; n++) for (int i = clients; i--;) {
			if (all) { r.send(i, store(0x40000000 + n * 4, n * 4 + i)); r.settle(5000); continue; }
			OK(!r.send(i, store(0x40000000 + n * 4, n * 4 + i) + std::vector<uint32_t>{MI(OP_SRM, 2), GPR, 0x40000400 + n * 4, 0})); OK(r.settle(3000));
			OK(*r.word(i, n) == n * 4 + i && *r.word(i, 256 + n) == 100u + i);
			if (way == PARKS) rested(r, 50);
			if (way == SLEEPS && n % 2 == 1) { hgtSleep(&r.h); r.s.reset(); r.s.own.assign(HGT_GGTT_END, 0); r.s.reg[FORCEWAKE_ACK] = 0; OK(hgtWake(&r.h) == HGT_OK); }
		}
		const unsigned n = times - r.s.*c.what;             // not acted: that counts every look at a hung engine, too
		OK(n && (times > 3 || n == (unsigned)times));
		const unsigned asleep = way == SLEEPS ? 2 : 0;       // those on the way to sleep: no reset follows and nobody is asked
		if (saves) { OK(r.h.st.outKept - was.outKept <= n && r.h.st.outKept - was.outKept + asleep >= n); OK(r.h.st.putBack - was.putBack <= n && r.h.st.putBack - was.putBack + clients >= n); OK(r.h.st.noEnd - was.noEnd <= n && r.h.st.noEnd - was.noEnd + asleep >= n); } else OK(r.h.st.loadAgain - was.loadAgain == n);
		if (!all) { OK(!r.h.st.hangs && !r.h.st.endedFor && !r.h.lost); for (int i = 0; i < clients; i++) OK(!r.c[i]->dead && !r.c[i]->hangs); }
		else for (int i = 0; i < clients; i++) OK(r.c[i]->dead || r.h.lost);       // no client can work with such an engine: it says so soon, and the machine goes on
		if (all) OK(r.s.t - from < 2000000000);
		r.s.*c.what = 0; r.s.latest = 0;
		if (!all) after(r, true, r.s.t);
	}
	for (uint64_t gap : {50, 61}) {                          // the third time within two minutes is one too many (i915's number), at any other pace nothing comes of it
		part = "the loading hangs now and then";
		Rig r; OK(!r.e && r.open(0) && r.open(1)); if (r.e) return;
		for (uint32_t k = 0; k < (gap < 60 ? 3 : 24); k++) { for (int i = 0; i < 2; i++) { if (i) r.s.loadStuck = 1; const bool out = gap < 60 && k == 2 && i; const int e = r.send(i, store(0x40000000, k)); OK(out || !e); (void)r.settle(3000); OK(out ? r.c[1]->dead : *r.word(i, 0) == k && !r.c[i]->dead); OK(!r.s.loadStuck); } r.s.t += gap * 1000000000ull; }
		OK(!r.c[0]->dead && r.c[1]->dead == (gap < 60) && r.h.st.endedFor == (gap < 60) && r.h.st.loadAgain == (gap < 60 ? 3 : 24) && !r.h.lost);
		if (gap < 60) { OK(!r.send(0, store(0x40000000, 99))); OK(r.settle()); OK(*r.word(0, 0) == 99); } else after(r, true, r.s.t);
	}
	{
		part = "the kernel's own loading hangs now and then";   // and goes in at the next try: only three in a row mean that the engine is gone
		Rig r; OK(!r.e && r.open(0)); if (r.e) return;
		for (uint32_t k = 1; k <= 6; k++) {
			OK(r.open(1)); OK(!r.send(1, store(0x40000000, k))); OK(r.settle()); OK(*r.word(1, 0) == k);
			r.s.kernelStuck = 1; OK(hgtClose(&r.h, r.c[1])); r.s.free(&r.data[1]);
			OK(!r.s.kernelStuck && !r.h.lost && r.h.st.loadAgain == k);
			OK(!r.send(0, store(0x40000000, k))); OK(r.settle()); OK(*r.word(0, 0) == k && !r.c[0]->dead);
		}
		OK(r.open(1)); after(r, true, r.s.t);
	}
	for (uint64_t ms : {0, 50}) {                            // the second copy: once a second is enough after the start, and then it's no older than that
		part = "how old the second copy is";
		Rig r; OK(!r.e && r.open(0) && r.open(1)); if (r.e) return;
		const uint64_t from = r.s.t, had = r.h.st.secondImages; const uint32_t n = ms ? 100 : 300;
		for (uint32_t k = 0; k < n; k++) for (int i = 0; i < 2; i++) { OK(!r.send(i, {MI(OP_LRI, 1), GPR, 1000 * (i + 1) + k})); OK(r.settle()); r.s.t += ms * 500000; }
		const uint64_t made = r.h.st.secondImages - had, secs = (r.s.t - from) / 1000000000;
		OK(made >= 32 && made <= 2 * (18 + secs + 1)); OK(ms || secs < 3);
		r.s.saveStuck = 1;                                  // the second is in the engine: its last registers are lost
		for (int i = 0; i < 2; i++) { OK(!r.send(i, {MI(OP_SRM, 2), GPR, 0x40000400, 0})); OK(r.settle(3000)); }
		const uint32_t first = *r.word(0, 256), second = *r.word(1, 256);
		OK(first == 1000 + n - 1 && second >= 2000 && second < 2000 + n && !r.c[1]->dead && r.h.st.putBack == 1);
		if (ms) OK(second + 1100 / ms + 2 >= 2000 + n); else OK(second >= 2000 + 14);
		after(r, true, r.s.t);
	}
	part = "who pays for a way out without an end";
	{
		Rig r; OK(!r.e && r.open(0) && r.open(1)); if (r.e) return;
		for (int k = 0; k < 2; k++) for (int i = 0; i < 2; i++) { OK(!r.send(i, store(0x40000000, 1))); OK(r.settle()); }
		const uint64_t first = r.c[1]->prog->used, second = r.c[0]->prog->used; r.s.saveStuck = 1;       // the second is in the engine
		OK(!r.send(0, store(0x40000000, 2))); OK(r.settle(3000)); OK(!r.s.saveStuck && *r.word(0, 0) == 2);
		OK(r.c[1]->prog->used - first >= 50000000 && r.c[0]->prog->used - second < 50000000); after(r, true, r.s.t);
	}
	part = "registers that can't be loaded";                // the client's own fault or not: it's out at the third try, and nobody else notices
	{
		Rig r; OK(!r.e && r.open(0) && r.open(1)); if (r.e) return;
		for (int i = 0; i < 2; i++) { OK(!r.send(i, {MI(OP_LRI, 1), GPR, 100u + i})); OK(r.settle()); }
		r.s.cantTake = 100; const uint64_t from = r.s.t;
		(void)r.send(0, store(0x40000000, 1)); (void)r.settle(3000); OK(!r.send(1, store(0x40000000, 2) + std::vector<uint32_t>{MI(OP_SRM, 2), GPR, 0x40000400, 0})); OK(r.settle(3000));
		OK(r.c[0]->dead && !r.c[1]->dead && *r.word(1, 0) == 2 && *r.word(1, 256) == 101 && r.h.st.loadAgain == 3 && r.h.st.endedFor == 1 && !r.h.lost && r.s.t - from < 1000000000); after(r, true, r.s.t);
	}
	for (int times : {1, 2}) {
		part = "the kernel's registers don't load";
		Rig r; OK(!r.e && r.open(0) && r.open(1)); if (r.e) return;
		for (int i = 0; i < 2; i++) { OK(!r.send(i, store(0x40000000, 1))); OK(r.settle()); }
		r.s.kernelStuck = times;
		for (int k = 0; k < 6; k++) { const int i = k & 1; OK(!r.send(i, store(0x40000000, 4))); OK(r.settle(3000)); r.c[i]->stale = true; OK(!r.send(i, store(0x40000000, 5))); OK(r.settle(3000)); OK(*r.word(i, 0) == 5); }   // stale: by way of the kernel's space and back
		OK(!r.s.kernelStuck && !r.h.lost && !r.c[0]->dead && !r.c[1]->dead); after(r, true, r.s.t);
	}
	for (int gap : {50, 61}) {
		part = "its own work never ends, three times";      // within two minutes: out. Once in a while: not
		Rig r; OK(!r.e && r.open(0) && r.open(1)); if (r.e) return;
		for (int k = 0; k < 3; k++) {
			OK(!r.send(0, store(0x40000000, 2 + k))); OK(r.settle()); r.s.flushStuck = 1;
			OK(!r.send(1, store(0x40000000, 3 + k))); OK(r.settle(3000)); OK(*r.word(0, 0) == 2u + k && *r.word(1, 0) == 3u + k && !r.s.flushStuck);
			OK(r.c[0]->dead == (k == 2 && gap < 60)); r.s.t += gap * 1000000000ull;
		}
		OK(!r.c[1]->dead && r.h.st.endedFor == (gap < 60) && r.h.st.noEnd == 3); after(r, true, r.s.t);
	}
}

[[maybe_unused]] static void stops()
{
	struct Case { const char *name; int Sim::*what; } cases[] = {{"no idle bit", &Sim::noIdle}, {"the head doesn't go to 0", &Sim::headStays}};
	for (const Case &c : cases) for (int times : {1, 3, 1 << 30}) for (int way = 0; way < WAYS; way++) for (int clients = 2; clients <= 3; clients++) {
		static char name[100]; snprintf(name, sizeof name, "%s, %d times, %s, %d clients", c.name, times, way == TURNS ? "turns" : way == PARKS ? "parked between" : "asleep between", clients); part = name;
		Rig r; OK(!r.e); if (r.e) return;
		for (int i = 0; i < clients; i++) { OK(r.open(i)); OK(!r.send(i, {MI(OP_LRI, 1), GPR, 100u + i})); OK(r.settle()); }
		if (way == PARKS) rested(r);
		const HgtStats was = r.h.st;
		r.s.*c.what = times;
		const unsigned met = r.s.acted;
		for (uint32_t n = 0; n < 8; n++) for (int i = 0; i < clients; i++) {
			OK(!r.send(i, store(0x40000000 + n * 4, n * 4 + i) + std::vector<uint32_t>{MI(OP_SRM, 2), GPR, 0x40000400 + n * 4, 0})); OK(r.settle(3000));
			OK(*r.word(i, n) == n * 4 + i && *r.word(i, 256 + n) == 100u + i);
			if (way == PARKS) rested(r, 50);
			if (way == SLEEPS && n % 4 == 1) { hgtSleep(&r.h); r.s.reset(); r.s.own.assign(HGT_GGTT_END, 0); r.s.reg[FORCEWAKE_ACK] = 0; OK(hgtWake(&r.h) == HGT_OK); }
		}
		OK(r.s.acted > met);                                // or it was no test
		const bool idle = c.what == &Sim::noIdle;
		const uint64_t quirks = idle ? r.h.st.noIdle - was.noIdle : r.h.st.headAgain + r.h.st.headStuck - was.headAgain - was.headStuck;
		if (times == 1 << 30) OK(quirks >= 8u * clients - 6); else OK(quirks >= 1 && quirks <= (uint32_t)times);
		if (times < 4) OK(!r.h.st.headStuck);
		if (!idle && times == 1 << 30) OK(r.h.st.headStuck && r.s.resets);
		OK(!r.h.st.hangs && !r.h.st.endedFor && !r.h.st.noEnd && !r.h.lost);
		for (int i = 0; i < clients; i++) OK(!r.c[i]->dead && !r.c[i]->hangs);
		r.s.*c.what = 0;
		after(r, true, r.s.t);
	}
	wayOut(); stuck();
	part = "from the start on";
	for (void (*plant)(Sim &) : {+[](Sim &s) { s.noIdle = 1 << 30; }, +[](Sim &s) { s.headStays = 1 << 30; }}) { Rig r(plant); OK(!r.e); if (r.e) continue; OK(r.open(0) && r.open(1)); OK(!r.send(0, store(0x40000000, 1))); OK(!r.send(1, store(0x40000000, 2))); OK(r.settle(3000)); OK(*r.word(0, 0) == 1 && *r.word(1, 0) == 2); OK(!r.h.st.hangs); after(r, true, r.s.t); }
	part = "a hang among them";
	const uint64_t plain = hangNs(nullptr), noIdle = hangNs([](Sim &s) { s.noIdle = 1 << 30; }), head = hangNs([](Sim &s) { s.headStays = 1 << 30; });
	OK(noIdle < plain + 20000000 && head < plain + 200000000);      // what the stops of a few changes take: 2 ms each without the bit, 20 ms and a reset with the head
	if (getenv("V") || getenv("TIMES")) printf("a hang is found and the other has gone on after %llu us; without the idle bit %llu, with a head that stays %llu\n", (unsigned long long)plain / 1000, (unsigned long long)noIdle / 1000, (unsigned long long)head / 1000);
}
// The stages of a first start: each writes only what it is there for, and a start that ends early leaves an engine nobody touched (1 to 3) or one that is off (4)
[[maybe_unused]] static void stages()
{
	part = "stages";
	for (const char *plant : {"", "dead", "frozen", "stuck"}) for (stageMax = 1; stageMax <= 6; stageMax++) {
		Sim s; std::unique_ptr<Hgt> hp{new Hgt()}; Hgt &h = *hp; memset((void *)&h, 0, sizeof h); s.verbose = getenv("V"); s.drv = &h;
		s.never = *plant == 'd'; s.frozen = *plant == 'f'; s.gdrstStuck = *plant == 's';
		HgtOps o = s.ops();
		stageWr = o.wr; stageNow = 1; stageWrote.clear();
		o.wr = [](void *c, uint32_t r, uint32_t v) { stageWrote[r >= GSM ? GSM : r] = stageNow; stageWr(c, r, v); };
		o.step = [](void *, uint32_t n, const char *) { if (n > stageMax) return false; stageNow = n; return true; };
		const int e = hgtStart(&h, &o, 256ull << 20);
		if (!*plant) OK(e == (stageMax < 5 ? HGT_ESTAGE : HGT_OK)); else OK(e == HGT_ESTAGE || e == HGT_ELOST || (e == HGT_OK && stageMax >= 5));
		if (stageMax == 1) OK(stageWrote.empty());
		if (stageMax == 2) OK(stageWrote.size() == 1 && stageWrote.count(FORCEWAKE_MT));
		if (stageMax == 3) for (auto &w : stageWrote) OK(w.first == FORCEWAKE_MT || w.first == GSM || w.first == GFX_FLSH_CNTL);
		if (stageMax == 4) for (uint32_t r : {(uint32_t)PAT_LO, (uint32_t)RING_START, (uint32_t)RP_UP_EI}) OK(!stageWrote.count(r) || (r == PAT_LO && s.reg[PAT_LO] == (uint32_t)h.patWas));
		if (stageMax == 5) OK(!stageWrote.count(RP_UP_EI));
		if (stageMax == 6 && e == HGT_OK) OK(stageWrote[RP_UP_EI] == 6);
		if (e == HGT_OK && stageMax == 5) { hgtSleep(&h); OK(hgtWake(&h) == HGT_OK); OK(!stageWrote.count(RP_UP_EI)); }
		OK(!s.violations);
		if (getenv("V")) printf("stage %u, %s: %d, %zu registers written\n", stageMax, plant, e, stageWrote.size());
		if (e == HGT_OK) hgtStop(&h);
	}
}
int main(int argc, char **argv)
{
	setvbuf(stdout, nullptr, _IOLBF, 0);
#ifdef HGT_MARKS_TEST_NEVER_SHIP
	marksBuild();
#elif defined(REAL_CHECKER)
	real(); turns(); marks(true); marks(false, true); marks(false);
#elif !HGT_CLEAR_PROVEN
	places(); alone(); readOnly(); stages();
#else
	places(); readOnly();
	if (argc > 1 && !strcmp(argv[1], "readonly")) { printf("bdw: %d checks, %d failed\n", checks, failed); return failed != 0; }
	if (argc > 1 && !strcmp(argv[1], "parking")) { parking(); printf("bdw: %d checks, %d failed\n", checks, failed); return failed != 0; }
	if (argc > 1 && !strcmp(argv[1], "stops")) { stops(); printf("bdw: %d checks, %d failed\n", checks, failed); return failed != 0; }
	if (argc > 1 && !strcmp(argv[1], "stuck")) { stuck(); printf("bdw: %d checks, %d failed\n", checks, failed); return failed != 0; }
	if (argc > 1 && !strcmp(argv[1], "wayout")) { wayOut(); printf("bdw: %d checks, %d failed\n", checks, failed); return failed != 0; }
	for (int i = 0; i < 2; i++) { Sim::thin = !i; works(); pieces(); secrets(); clearing(); }      // first with a reset that clears no more than it must: it comes before every other client and would hide what the switch itself forgets
	parking(); faults(); stops(); stages();
#endif
	printf("bdw: %d checks, %d failed\n", checks, failed);
	return failed != 0;
}
