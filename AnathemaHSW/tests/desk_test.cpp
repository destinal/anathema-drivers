// host test of desk_watch.h with the record's own rules (accelstate.h): whole starts, and what the next one does
#include <assert.h>
#include <initializer_list>
#include <stdio.h>
#include "../desk_watch.h"
static const uint64_t S = 1000000000ull;
static const bool g8 = HGT_GEN == 8;             // the rule only Broadwell has (desk_watch.h); run.sh builds this test for both
// Both try again after a failure that macOS outlived (ACCEL_RETRY in their build.sh), so they count those apart; what it then does: record_test.cpp
static uint32_t fails(const AccelRecord &r) { return r.bad + accelFailures(r); }
struct Start {
	AccelRecord &r; HswDesk d = {}; uint64_t t = 20 * S; IntelDesk now = {}; uint64_t handed = 0; bool use, off = false; AccelJobs jobs = accelJobsUnpack(accelJobsPack(false, 0, g8, g8));
	Start(AccelRecord &rec) : r(rec) { use = accelAtStart(r, true, false); }
	HswDeskSays look()
	{
		const HswDeskSays s = hswDeskLook(&d, now, t, jobs, handed, 10000);
		if (s == kDeskThere) accelServerThere(r, true, false);
		if (s == kDeskGone || s == kDeskPlain) accelServerThere(r, false, false);
		if (s == kDeskGoneAfterSome) accelServerThere(r, false, true);
		if (s == kDeskGood) accelGood(r);
		if (s == kDeskStuck || s == kDeskLoops || s == kDeskNotShown) { accelFailed(r, true); off = true; }
		if (s == kDeskTooSlow) { accelSlow(r); off = true; }
		return s;
	}
	void run(uint64_t sec, bool pictures) { for (uint64_t i = 0; i < sec * 5 && !off; i++) { t += S / 5; if (pictures) now.frames++; look(); } }
	void open(bool pipe) { now.serverAt = t; now.pipe = pipe; look(); }
	HswDeskSays other(int pid, bool pipe = true) { now.serverAt = t; now.pipe = pipe; now.pid = pid; return look(); }
	void close() { now.serverAt = 0; now.pipe = 0; look(); }
};
// up to three screens on one chip, and one WindowServer (pid 7 unless said) that has them all
struct Screens {
	Start &s; IntelDesk one[3] = {}; uint32_t n;
	Screens(Start &st, uint32_t count) : s(st), n(count) {}
	HswDeskSays look()
	{
		s.now = {};
		for (uint32_t i = 0; i < n; i++) hswDeskAdd(&s.now, one[i]);
		hswDeskSame(&s.now, s.d, n);
		return s.look();
	}
	void open(uint32_t i, bool pipe, bool dark = false, int pid = 7) { one[i].serverAt = s.t; one[i].pipe = pipe; one[i].dark = dark; one[i].pid = pid; s.t += S / 100; }
	void close(uint32_t i) { one[i].serverAt = 0; one[i].pipe = 0; }
	void run(uint64_t sec, uint32_t drawn) { for (uint64_t i = 0; i < sec * 5 && !s.off; i++) { s.t += S / 5; for (uint32_t k = 0; k < n; k++) one[k].frames += drawn >> k & 1; look(); } }
};
static void loops()
{
	{	// each one ends after 5 s without a picture: the third is not let through, and the record says so
		AccelRecord r; Start s(r);
		assert(s.other(1) == kDeskThere); s.run(5, false); s.close(); s.run(2, false);
		assert(s.other(2) == kDeskThere); s.run(5, false); s.close(); s.run(2, false);
		assert(s.other(3) == kDeskLoops && s.off && r.state == kAccelFailed && fails(r) == 1);
	}
	{	// the same with pictures, and with the next one there before anybody has seen the last one go
		AccelRecord r; Start s(r);
		for (int pid = 1; pid < 3; pid++) { assert(s.other(pid) != kDeskLoops); s.run(20, true); }
		assert(s.other(3) == kDeskLoops);
	}
	{	// one that has lived for long between two short ones; and one that closes and opens again itself
		AccelRecord r; Start s(r);
		s.other(1); s.run(5, true); s.close(); s.run(1, false);
		s.other(2); s.run(100, true); s.close(); s.run(1, false);
		assert(s.other(3) != kDeskLoops); s.run(5, true); s.close(); s.run(1, false);
		for (int i = 0; i < 5; i++) { assert(s.other(4) != kDeskLoops); s.run(2, true); s.close(); s.run(1, false); }
		assert(!s.off);
	}
	{	// after half an hour of good work, too: a black screen is a black screen
		AccelRecord r; Start s(r);
		s.other(1); s.run(1900, true); assert(r.state == kAccelGood); s.close(); s.run(1, false);
		s.other(2); s.run(5, true); s.close(); s.run(1, false);
		s.other(3); s.run(5, true); s.close(); s.run(1, false);
		assert(s.other(4) == kDeskLoops);
	}
	{	// the next one comes a minute late: the time without any is no part of a life
		AccelRecord r; Start s(r);
		for (int pid = 1; pid < 3; pid++) { assert(s.other(pid) != kDeskLoops); s.run(50, true); s.close(); s.run(60, false); }
		assert(s.other(3) == kDeskLoops);
	}
	{	// it opens its pipe only after the first look at it: still a black screen, though it gave up the display itself
		AccelRecord r; Start s(r);
		for (int pid = 1; pid < 3; pid++) { assert(s.other(pid, false) != kDeskLoops); s.run(1, false); s.now.pipe = 1; s.run(5, false); s.d.leftPid = pid; s.close(); s.run(2, false); }
		assert(s.other(3) == kDeskLoops);
	}
	{	// those that draw in software end for reasons of their own: nothing against the chip
		AccelRecord r; Start s(r);
		for (int pid = 1; pid < 6; pid++) { assert(s.other(pid, false) != kDeskLoops); s.run(70, false); assert(s.d.plain); s.close(); s.run(2, false); }
		assert(!s.off);
	}
	// log outs, however quick and however many, are not ends of that kind: each WindowServer gives up the display pipe itself (kIntelDeskLeft)
	for (int first : {1, 5, 30, 60, 89, 200}) for (int then : {1, 5, 30, 60, 89, 200}) for (int seen = 0; seen < 2; seen++) for (int pipe = 0; pipe < 2; pipe++) {
		AccelRecord r; Start s(r);
		for (int pid = 1; pid < 21; pid++) {
			assert(s.other(pid, pipe) != kDeskLoops); s.run(pid & 1 ? first : then, pipe); s.d.leftPid = pid;
			if (seen) { s.close(); s.run(2, false); }                                                       // or the next one is there before anybody looked
		}
		assert(!s.off && !s.d.shortLives && !fails(r));
	}
	{	// the word of an earlier one doesn't cover those that crash after it, and a log out between two crashes hides neither
		AccelRecord r; Start s(r);
		s.other(1); s.run(5, true); s.d.leftPid = 1; s.close(); s.run(2, false);
		s.other(2); s.run(5, true); s.close(); s.run(2, false);
		s.other(3); s.run(5, true); s.d.leftPid = 3; s.close(); s.run(2, false);
		assert(s.other(4) != kDeskLoops); s.run(5, true); s.close(); s.run(2, false);
		assert(s.other(5) == kDeskLoops && s.off && fails(r) == 1);
	}
	{	// one that has lived for long and was logged out is a long one between two short ones, too
		AccelRecord r; Start s(r);
		s.other(1); s.run(5, true); s.close(); s.run(2, false);
		s.other(2); s.run(200, true); s.d.leftPid = 2; s.close(); s.run(2, false);
		s.other(3); s.run(5, true); s.close(); s.run(2, false);
		assert(s.other(4) != kDeskLoops && !s.off); s.run(5, true); s.close(); s.run(2, false);
		assert(s.other(5) == kDeskLoops && s.off && fails(r) == 1);
	}
	{	// logged in from afar without a monitor: a pipe, and no picture on it
		AccelRecord r; Start s(r); s.now.dark = 1;
		for (int pid = 1; pid < 11; pid++) { assert(s.other(pid) != kDeskLoops); s.run(20, false); s.d.leftPid = pid; s.close(); s.run(2, false); }
		assert(!s.off && !fails(r));
	}
	{	// one that gives up a pipe on which nothing ever came: the screen was black
		AccelRecord r; Start s(r);
		for (int pid = 1; pid < 3; pid++) { assert(s.other(pid) != kDeskLoops); s.run(5, false); s.d.leftPid = pid; s.close(); s.run(2, false); }
		assert(s.other(3) == kDeskLoops);
	}
	puts("desk: a WindowServer that ends again and again gets a plain display");
}

// What WindowServer told the three screens of a real HD 4600 (serial log, 2027-01-01): F "from accelerated", u "unaccelerated", t "to accelerated",
// A "accelerated", and the screen's number. u is the family's: when a WindowServer's connection goes, and again when the next one opens. First a
// start and nine forced log outs, then six times kill -9. Looked at after every word, or late: only when the next one draws.
// word: AnathemaFB has kIntelDeskLeft; without it, it is from another build. Returns how many WindowServers had ended when the chip was given up, 0: never
#define OPENS "u0u1u2t0t1t2A0A1A2 "
#define LEAVES "F0F1F2u2u1u0"
static const char *const kLogOuts = OPENS LEAVES OPENS LEAVES OPENS LEAVES OPENS LEAVES OPENS LEAVES OPENS LEAVES OPENS LEAVES OPENS LEAVES OPENS LEAVES OPENS;
static const char *const kKills = "u1u2u0" OPENS "u0u1u2" OPENS "u0u2u1" OPENS "u1u2u0" OPENS "u1u0u2" OPENS "u0u2u1" OPENS;
static uint32_t play(std::initializer_list<const char *> logs, bool word, uint64_t lives, bool late = false)
{
	AccelRecord r; Start s(r); Screens c(s, 3);
	uint32_t left[3] = {}, ended = 0; int pid = 100;
	auto look = [&] {                                                                                       // as desk.cpp does
		IntelDesk now = {};
		for (const IntelDesk &o : c.one) hswDeskAdd(&now, o);
		const int was = s.d.openPid;
		if (was && now.serverAt && now.pid != was) {
			IntelEnd end = kIntelEndUnknown;
			for (uint32_t k = 0; k < 3; k++) end = intelDeskEnd(end, word, left[k], was);
			s.d.leftPid = hswDeskLeft(end, was);
		}
		return c.look() == kDeskLoops;
	};
	for (const char *log : logs) for (const char *p = log; *p; p++) {
		if (*p == ' ') { if (look()) return ended; c.run(lives, 7); continue; }
		const char says = *p++; const uint32_t i = (uint32_t)(*p - '0');
		if (says == 'u' && c.one[i].serverAt) {
			c.close(i);
			if (!c.one[0].serverAt && !c.one[1].serverAt && !c.one[2].serverAt) ended++, pid++;
		} else if (says == 'u') c.open(i, false, false, pid);
		if (says == 't') c.one[i].pipe = 1;
		left[i] = intelDeskLeft(left[i], says == 'A' ? 1 : says == 'F' ? 2 : says == 't' ? 3 : 0, c.one[i].pid);
		if (!late && look()) return ended;
		assert(!s.off);
	}
	return 0;
}
static void played()
{
	for (bool late : {false, true}) for (uint64_t lives : {2, 20, 80}) {
		auto after = [&](std::initializer_list<const char *> logs, bool word = true) { return play(logs, word, lives, late); };
		assert(!after({kLogOuts}) && !after({kLogOuts, kLogOuts + sizeof OPENS - 1}));
		assert(after({kLogOuts, kKills}) == 11);                                                // the second of them, in spite of nine log outs before
		assert(after({OPENS, kKills}) == 2);
		assert(after({OPENS LEAVES OPENS "u1u2u0" OPENS LEAVES OPENS, kKills}) == 4);
		assert(after({kLogOuts, kKills}, false) == (g8 ? 2u : 0u));                             // two kexts of two builds
		// not seen so far: it takes the pipe again after it gave it up, and crashes then; and only one screen had the word
		assert(after({OPENS "F0F1F2t0t1t2A0A1A2" "u1u2u0" OPENS "F0F1F2t0t1t2A0A1A2" "u1u2u0" OPENS}) == 2);
		for (const char *one : {OPENS "F0u2u1u0", OPENS "F1u2u1u0", OPENS "F2u2u1u0"}) assert(!after({one, one, one, OPENS}));
	}
	assert(!play({kLogOuts, kKills}, true, 200));
	puts("desk: the log outs and crashes of a real HD 4600");
}

// how long the screen may be black, by what the chip finished and what WindowServer gave to the screen. The counts are those of the HD 4600 (12-30)
static void black()
{
	auto jobs = [](Start &s, bool out, uint64_t age, uint32_t in, uint32_t done) { s.jobs = accelJobsUnpack(accelJobsPack(out, age, in, done)); };
	auto until = [](Start &s, uint32_t most) { const uint64_t a = s.t; s.run(most, false); return (s.t - a) / S; };
	{ AccelRecord r; Start s(r); s.open(true); s.run(25, false); jobs(s, false, 0, 14, 14); s.run(1, true); s.run(60, true); assert(!s.off); }        // an empty cache
	{ AccelRecord r; Start s(r); s.open(true); s.run(150, false); jobs(s, false, 0, 14, 14); s.run(10, false); assert(!s.off); s.run(60, true); assert(!s.off); }        // six times slower
	{ AccelRecord r; Start s(r); s.open(true); s.run(4, false); jobs(s, false, 0, 9, 9); s.run(26, false); assert(!s.off);                              // 12-31: 9 small jobs, then the compiler
	  jobs(s, false, 0, 14, 14); s.handed = 1; s.run(60, true); assert(!s.off && fails(r) == 0); }
	{ AccelRecord r; Start s(r); s.open(true); s.run(4, false); jobs(s, false, 0, 9, 9); const uint64_t n = until(s, 300); assert(s.off && n >= 170 && !fails(r)); }   // and never more: slow, nothing against the chip
	{ AccelRecord r; Start s(r); s.open(true); s.run(4, false); jobs(s, true, 11 * S, 9, 8); s.look(); assert(s.off && fails(r) == 1); }                     // one of them stands still
	{ AccelRecord r; Start s(r); s.handed = 7; s.open(true); s.run(2, false); jobs(s, false, 0, 22, 22); s.handed = 8;                               // a picture is given and not shown
	  const uint64_t n = until(s, 100); assert(s.off && n >= 11 && n <= 13 && r.state == kAccelFailed && fails(r) == 1); }
	{ AccelRecord r; Start s(r); s.open(true); s.run(2, false);                                                                                      // the same with a program that goes on giving
	  uint32_t k = 3; uint64_t a = s.t; while (!s.off && s.t - a < 100 * S) { jobs(s, false, 0, k, k), k++, s.handed++; s.run(1, false); } assert(s.off && s.t - a <= 13 * S); }
	{ AccelRecord r; Start s(r); jobs(s, false, 0, 0, 0); s.open(true); const uint64_t n = until(s, 100); assert(s.off && n <= 31 && !fails(r)); }          // the chip is asked for nothing
	{ AccelRecord r; Start s(r); s.t = 140 * S; jobs(s, false, 0, 9, 9); s.open(true); jobs(s, false, 0, 18, 18); s.handed = 1; s.run(33, false); assert(!s.off); s.run(5, false); assert(s.off); }   // a slow PC
	{ AccelRecord r; Start s(r); s.open(true); s.handed = 25; s.run(5, true); jobs(s, false, 0, 500, 500); s.close(); s.t += S; s.open(true); s.run(100, false); assert(!s.off);  // the count of before is not this one's
	  jobs(s, false, 0, 1, 1); s.run(60, false); assert(!s.off); }
	puts("desk: a black screen lasts as long as the chip has a reason for it");
}

static void screens()
{
	AccelRecord r;
	for (uint32_t n = 1; n <= 3; n++) for (uint32_t drawn = 1; drawn < 1u << n; drawn++) {                             // pictures on any of them are pictures
		r = {}; Start s(r); Screens m(s, n); for (uint32_t i = 0; i < n; i++) m.open(i, true);
		m.run(1810, drawn); assert(!s.off && r.state == kAccelGood);
	}
	for (uint32_t lit = 0; lit < 3; lit++) {                                                                        // one monitor, on any socket: the dark screens neither excuse nor accuse
		r = {}; Start s(r); Screens m(s, 3); for (uint32_t i = 0; i < 3; i++) m.open(i, true, i != lit);
		m.run(170, 0); assert(!s.off && r.state == kAccelTrying); m.run(15, 0); assert(s.off && !fails(r));
		r = {}; Start g(r); Screens k(g, 3); for (uint32_t i = 0; i < 3; i++) k.open(i, true, i != lit);
		k.run(1810, 1u << lit); assert(!g.off && r.state == kAccelGood);
	}
	for (uint32_t d = 0; d < 2; d++) {                                                                                     // only the dark one was asked for the pipe: software
		r = {}; Start s(r); Screens m(s, 2); m.open(0, d == 0, d == 0); m.open(1, d == 1, d == 1); m.run(300, 0); assert(!s.off && r.state == kAccelEnded);
	}
	for (uint32_t p = 0; p < 2; p++) {                                                                                     // one of two lit ones was: a picture has to come
		r = {}; Start s(r); Screens m(s, 2); m.open(0, p == 0); m.open(1, p == 1); m.run(170, 0); assert(!s.off && r.state == kAccelTrying); m.run(15, 0); assert(s.off);
	}
	{ r = {}; Start s(r); Screens m(s, 3); for (uint32_t i = 0; i < 3; i++) m.open(i, true, true); m.run(900, 0); assert(!s.off && r.state == kAccelEnded); // no monitor at all
	  m.one[2].dark = 0; m.run(170, 0); assert(!s.off && r.state == kAccelTrying); m.run(15, 0); assert(s.off && !fails(r)); }                           // the wait counts from the monitor
	{ r = {}; Start s(r); Screens m(s, 2); m.open(0, true); m.open(1, true); m.run(200, 3); const uint64_t first = s.d.first; assert(first);
	  m.close(0); m.run(1, 0); assert(s.d.here && s.d.first == first); m.close(1); m.look(); assert(r.state == kAccelGood); }
	{ r = {}; Start s(r); Screens m(s, 2); m.open(0, true); m.open(1, true); m.run(60, 3); const uint64_t seen = s.d.seen;                        // another WindowServer is one
	  m.close(0); m.close(1); m.open(0, true, false, 8); m.open(1, true, false, 8); m.look(); assert(s.d.seen != seen && !s.d.first); }
	// marks
	for (uint32_t n = 1; n <= 3; n++) for (uint32_t c = 0; c < 64; c++) {
		const int says[3] = {(int)(c & 3), (int)(c >> 2 & 3), (int)(c >> 4 & 3)};            // 0 has it, 1 table full, 2 not this task's, 3 doesn't know
		int held[3] = {};
		const int got = hswDeskMarkAll(n, true, 0, 1, 3, [&](uint32_t i, bool on) { if (!says[i]) held[i] += on ? 1 : -1; return says[i]; });
		bool full = false, ok = false;
		int kept = 0;
		for (uint32_t i = 0; i < n; i++) full |= says[i] == 1, ok |= !says[i], kept += held[i], assert(held[i] >= 0);
		assert(full ? got == 1 && !kept : ok ? !got && kept : got >= 2 && !kept);
		if (n == 1) assert(got == says[0]);
		uint32_t told = 0;
		(void)hswDeskMarkAll(n, false, 0, 1, 3, [&](uint32_t i, bool on) { assert(!on); told |= 1u << i; return says[i]; });
		assert(told == (1u << n) - 1);                                                         // an end reaches all, whatever one says
	}
}
int main()
{
	loops();
	played();
	if (g8) black();
	screens();
	AccelRecord r;
	{ Start s(r); assert(s.use); s.open(true); s.run(60, true); }                                                   // power cut a minute after the first picture
	{ Start s(r); assert(!s.use && r.state == kAccelRest); }                                                        // plain
	{ Start s(r); assert(s.use); s.open(true); s.run(60, true); s.close(); assert(r.state == kAccelEnded); }        // shut down at the login: no verdict
	{ Start s(r); assert(s.use && fails(r) == 1); s.open(true); s.run(200, true); s.close(); assert(r.state == kAccelGood); }
	{ Start s(r); assert(s.use && !fails(r)); }                                                                        // forgotten; and a hang before WindowServer
	{ Start s(r); assert(!s.use); }
	{ Start s(r); assert(s.use); s.open(true); s.run(5, true); }                                                    // the second in a row
	for (int i = 0; i < 3; i++) { Start s(r); assert(!s.use && r.state == kAccelOff); }
	r = {};
	for (int i = 0; i < 2; i++) {                                                                                   // a job of WindowServer's stands still: counted, off at the second
		Start s(r); assert(s.use); s.jobs = accelJobsUnpack(accelJobsPack(true, 11 * S, 9, 8));
		s.open(true); if (!g8) { s.run(170, false); assert(!s.off); s.run(15, false); } else s.run(1, false);
		assert(s.off && fails(r) == (uint32_t)i + 1 && r.state == (i ? kAccelOff : kAccelFailed));
	}
	r = {};
	for (int i = 0; i < 5; i++) {                                                                                   // no picture in time without one, or before the poller looked: never counted
		Start s(r); assert(s.use); s.jobs = i & 1 ? accelJobsUnpack(0) : accelJobsUnpack(accelJobsPack(false, 0, g8, g8));
		s.open(true); s.run(170, false); assert(!s.off); s.run(15, false); assert(s.off && !fails(r) && r.state == kAccelEnded);
	}
	{ Start s(r); s.t = 140 * S; s.open(true); s.run(270, false); assert(!s.off); s.run(20, false); assert(s.off && !fails(r)); }          // a slow PC: twice the time to the first open
	{ Start s(r); s.jobs = accelJobsUnpack(accelJobsPack(true, 9 * S, g8 ? 2 : 9, g8 ? 1 : 8)); s.open(true); s.run(179, false); assert(!s.off); s.run(5, true); assert(!s.off); }        // a long job that may take so long
	r = {};
	r = {};
	{ Start s(r); s.open(true); s.run(100, false); s.run(1810, true); assert(!s.off && r.state == kAccelGood); s.close(); s.t += S; s.open(true); s.run(300, false); assert(!s.off && r.state == kAccelGood); }
	r = {};
	{ Start s(r); s.open(false); s.run(59, false); assert(r.state == kAccelTrying); s.run(300, false); assert(!s.off && r.state == kAccelEnded); }     // draws in software
	{ Start s(r); assert(s.use && !fails(r)); s.open(true); s.run(1, true); s.close(); s.t += S; s.open(true); s.run(1, true); assert(r.state == kAccelTrying); }  // a new WindowServer is a try again
	r = {};
	for (int i = 0; i < 4; i++) {                                                                                   // the monitor is off, and the PC is switched off at its button: no verdict
		Start s(r); assert(s.use && !fails(r)); s.now.dark = 1; s.open(true); s.run(i * 200 + 1, false); assert(!s.off && r.state == kAccelEnded);
	}
	{ Start s(r); s.now.dark = 1; s.open(true); s.run(900, false); s.now.dark = 0; s.run(170, false); assert(!s.off && r.state == kAccelTrying);      // on after 15 minutes: the time counts from there
	  s.run(15, false); assert(s.off && !fails(r)); }
	{ Start s(r); s.now.dark = 1; s.open(true); s.run(900, false); s.now.dark = 0; s.run(100, false); s.run(200, true); s.close(); assert(r.state == kAccelGood); }
	r = {};
	{ Start s(r); s.open(true); s.run(10, false); s.now.dark = 1; s.run(400, false); assert(!s.off && r.state == kAccelEnded); }      // pulled before the first picture
	puts("desk: ok");
}
