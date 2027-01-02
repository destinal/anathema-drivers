// host test of the record from start to start: accelkeep.cpp as it is in the kext, on a drive that outlives every start. Each start is a process
// of its own, so that nothing but the file gets from one to the next. -DACCEL_RETRY: as all three drivers are built
// SPDX-License-Identifier: MIT
#include "record_kern.h"
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
static char build[16] = "b1", card[32] = "8086:0412/1028:05a5";
#define NVC_BUILD_ID build
#define ACCEL_NAME "test"
#include "../../NVClean/src/kext/accelkeep.cpp"
#include "../desk_watch.h"
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n%.300s\n", __LINE__, #x, drive->file); exit(1); } } while (0)
Drive *drive;
struct Shared { Drive d; int use, left, failures; char next[200], why[160]; } *sh;
void mk_log(const char *, ...) {}
int mk_boot_died(void) { return 0; }
uint64_t mk_now_ns(void) { return 1; }
void mk_wall_time(uint32_t *, uint32_t *) { puts("FAIL: the clock was asked"); _exit(1); }            // a wrong one can then do no harm
int mk_thread_start(mk_thread_fn *fn, void *arg) { struct A { mk_thread_fn *f; void *a; }; pthread_t t; return pthread_create(&t, nullptr, [](void *p) -> void * { A a = *(A *)p; a.f(a.a); return nullptr; }, new A{fn, arg}); }
vfs_context_t persist_context(void) { return drive->fails ? nullptr : vfs_context_create(nullptr); }

// How a start goes if the chip is tried. Dies: hang, panic, reset. Silent: fails before anybody was offered it. Fault: after it worked
enum How { Good, Dies, Silent, Fault, GoodThenFault, Brief, Slow, LogOuts, Crashes };      // the last two: 20 WindowServers of 5 s each, that log out or crash
// One start. soft: what it is like in software, when the chip isn't tried: good, or over too soon
static int start(How how, bool soft = true)
{
	fflush(stdout);
	const pid_t p = fork();
	if (!p) {
		int c; char why[160];
		sh->use = persist_accel_start(true, false, card, &c, why, sizeof why);
		strcpy(sh->why, why);
		if (sh->use == kAccelUse) {
			if (how == Dies) _exit(0);
			if (how == Silent) persist_accel_result(false, "the chip's engine did not start", false);
			if (how == Good || how == GoodThenFault) persist_accel_result(true, "");
			if (how == Fault || how == GoodThenFault) persist_accel_result(false, "the chip's engine stopped working");
			if (how == Brief) persist_accel_server(false, false);
			if (how == Slow) persist_accel_slow("slow");
			uint32_t lives = 0;
			for (int i = 0; i < 20 && how >= LogOuts; i++) {
				if (accelServerGone(lives, i ? 5000000000ull : ~0ull, accelLoggedOut(how == LogOuts, true, true))) { persist_accel_result(false, "WindowServer ended twice within seconds"); break; }
				persist_accel_server(true, false); persist_accel_server(false, false);
			}
		} else if (soft && sh->use == kAccelPauses) persist_accel_rested(why);
		persist_accel_next(sh->next, sizeof sh->next);
		sh->left = accel.again ? accel.again - 1 : -1;
		sh->failures = accelFailures(accel);
		_exit(0);
	}
	int st; waitpid(p, &st, 0);
	if (!WIFEXITED(st) || (WEXITSTATUS(st) && WEXITSTATUS(st) != 99)) { printf("FAIL: a start ended with %x\n", st); exit(1); }
	return sh->use;
}
static void fresh() { memset(&sh->d, 0, sizeof sh->d); strcpy(build, "b1"); strcpy(card, "8086:0412/1028:05a5"); }
static bool has(const char *line) { return strstr(drive->file, line) != nullptr; }
// good starts in software until the chip is tried, which then goes `how`; -1: not in 200
static int until(How how) { for (int i = 0; i < 200; i++) if (start(how) == kAccelUse) return i; return -1; }

#ifndef ACCEL_RETRY
int main()              // as it always was, to the byte
{
	sh = (Shared *)mmap(nullptr, sizeof *sh, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0); drive = &sh->d;
	fresh(); CHECK(start(Fault) == kAccelUse); CHECK(drive->size == 512);
	const char *was = "test-accel 1\nbuild b1\ncard 8086:0412/1028:05a5\nstate failed\nbad 1\nhung 0\nlate 0\nlost 0\nlostoff 0\nwhy the chip's engine stopped working\n\n"; CHECK(!strncmp(drive->file, was, strlen(was)));
	CHECK(start(Silent) == kAccelUse && has("state off\nbad 2\n")); CHECK(until(Good) == -1);          // one fault over a restart: counted twice, and off for good
	puts("record: without trying again, as before"); return 0;
}
#else
int main()
{
	sh = (Shared *)mmap(nullptr, sizeof *sh, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0); drive = &sh->d;
	// one fault that lasts over a restart counts once, and the chip is back in the start in which it answers
	fresh(); start(Fault); CHECK(has("state failed\nbad 0\n") && has("step 1\nagain 0\n")); CHECK(start(Silent) == kAccelUse); CHECK(sh->failures == 1 && has("state failed\n"));
	CHECK(!strcmp(sh->next, "the next start tries it again")); CHECK(start(Good) == kAccelUse); CHECK(start(Fault) == kAccelUse && sh->failures == 1);           // a good one: all forgotten
	// one that stays: farther and farther apart, never given up, never nearer
	fresh(); start(Fault); start(Silent); start(Silent); CHECK(sh->failures == 2 && has("state off\n") && !strcmp(sh->next, "off after 2 failures, tried again after 3 good starts in software"));
	{ const int far[] = {3, 6, 12, 24, 24, 24}; for (int n : far) CHECK(until(Silent) == n); CHECK(until(Good) == 24); CHECK(start(Good) == kAccelUse && start(Silent) == kAccelUse && sh->failures == 1); }
	// two separate faults: in use, and one that was there at the start after the chip had worked in between
	fresh(); start(Fault); CHECK(start(Fault) == kAccelUse && sh->failures == 2 && sh->left == 3);
	fresh(); start(Fault); start(Brief); CHECK(start(Silent) == kAccelUse && sh->failures == 2 && sh->left == 3);
	fresh(); start(Fault); start(Slow); CHECK(start(Fault) == kAccelUse && sh->failures == 2);
	fresh(); start(GoodThenFault); CHECK(sh->failures == 1); start(GoodThenFault); CHECK(sh->failures == 2 && sh->left == 3); CHECK(until(GoodThenFault) == 3 && sh->left == 6);     // good for a while, start after start
	// quick log outs are no failure and start no pause, alone or after failures; a WindowServer that crashes again and again is one, and does
	fresh(); for (int i = 0; i < 12; i++) CHECK(start(LogOuts) == kAccelUse && !sh->failures && sh->left == -1 && has("state ended\nbad 0\n"));
	start(Fault); for (int i = 0; i < 12; i++) CHECK(start(LogOuts) == kAccelUse && sh->failures == 1 && sh->left == -1);
	CHECK(start(Crashes) == kAccelUse && sh->failures == 2 && sh->left == 3); CHECK(until(LogOuts) == 3 && start(LogOuts) == kAccelUse && sh->failures == 2); CHECK(start(Crashes) == kAccelUse && sh->left == 6);
	// the log's line: why, and when
	fresh(); start(Fault); start(Fault); CHECK(start(Good) == kAccelPauses && !strcmp(sh->why, "the chip's engine stopped working") && has("why the chip's engine stopped working\n") && has("again 3\n"));
	start(Good); start(Good); CHECK(!strcmp(sh->next, "off after 2 failures, the next start tries it again")); CHECK(start(Good) == kAccelUse);
	// starts in software that were over too soon don't count, and nothing is written in them
	fresh(); start(Fault); start(Fault); { const uint32_t w = drive->writes; for (int i = 0; i < 20; i++) CHECK(start(Good, false) == kAccelPauses); CHECK(drive->writes == w); } CHECK(until(Good) == 3);
	// a start that died: twice, or with a failure before or after it. Off for good, and it says so
	fresh(); start(Dies); CHECK(start(Good) == kAccelRests && start(Dies) == kAccelUse); CHECK(until(Good) == -1 && sh->use == kAccelStaysOff && !strncmp(sh->next, "off until the driver is updated", 31));
	fresh(); start(Fault); CHECK(start(Dies) == kAccelUse); CHECK(until(Good) == -1);
	fresh(); start(Fault); start(Silent); start(Dies); CHECK(until(Good) == -1);
	fresh(); start(Fault); start(Fault); CHECK(until(Dies) == 3); CHECK(until(Good) == -1 && sh->use == kAccelStaysOff);
	fresh(); start(Dies); start(Good); start(Fault); CHECK(sh->left == 3); CHECK(until(Dies) == 3); CHECK(until(Good) == -1);
	fresh(); start(Dies); start(Good); start(Good); CHECK(start(Dies) == kAccelUse && start(Good) == kAccelRests && start(Good) == kAccelUse);           // a good one between them
	// another driver or another card is a new beginning, whatever was before
	for (int k = 0; k < 2; k++) for (int d = 0; d < 2; d++) { fresh(); start(d ? Dies : Fault); if (d) start(Good); start(d ? Dies : Fault); CHECK(start(Good) != kAccelUse); strcpy(k ? build : card, "new"); CHECK(start(Fault) == kAccelUse && sh->failures == 1); }
	// no file, an empty one, none that can be opened
	fresh(); CHECK(start(Good) == kAccelUse); fresh(); drive->there = true; CHECK(start(Good) == kAccelUse); fresh(); start(Fault); start(Fault); memset(drive, 0, sizeof *drive); CHECK(start(Good) == kAccelUse);
	fresh(); drive->fails = EROFS; CHECK(start(Good) == kAccelNoRecord);
	// numbers nobody wrote
	struct { const char *a, *b; int most; } odd[] = {{"again 4", "again 9999999999999999999", 24}, {"again 4", "again -1", -1}, {"again 4", "again", -1}, {"again 4", "again x", -1}, {"again 4", "again 3x", -1}, {"step 3", "step 4294967299", 3}, {"step 3", "step 99", 3}, {"bad 0", "bad 7", -1}, {"state off", "state of", 0}};
	for (auto &o : odd) {
		fresh(); start(Fault); start(Fault); char *at = strstr(drive->file, o.a), rest[512]; CHECK(at); strcpy(rest, at + strlen(o.a)); strcpy(at, o.b); strcat(at, rest);
		CHECK(until(Good) == o.most && sh->failures <= 5 && (o.most >= 0 || sh->use == kAccelStaysOff));
	}
	fresh(); start(Fault); start(Dies); { char *at = strstr(drive->file, "again 0"); CHECK(at && has("state trying\n")); at[6] = '5'; CHECK(until(Good) == -1); }          // a start that died, and a rest with it
	// rubbish, a byte of it or a whole sector, in any state: every start ends, and there are never more than two dead ones
	srand(1);
	for (int run = 0; run < 200; run++) {
		fresh(); for (int i = rand() % 4; i--;) start((How)(rand() % 7));
		if (drive->size) { if (run % 3) drive->file[rand() % 200] = (char)rand(); else for (char &c : drive->file) c = (char)rand(); }
		int dead = 0; for (int i = 0; i < 9; i++) dead += start(Dies) == kAccelUse; CHECK(dead <= 2);
	}
	// the power goes at any write: what was there before stays, and the next start takes it from there
	for (int k = 0; k < 2; k++) { fresh(); start(Fault); start(Fault); if (k) start(Good), start(Good); drive->cut = true; start(Good); drive->cut = false; CHECK(until(Good) == (k ? 1 : 3)); }
	// any order of things, with the rules alone: between two good starts never more than two dead ones, one after a failure that macOS outlived
	// (the one before which nothing had failed yet, and one more), and the tries get no closer
	for (int run = 0; run < 300000; run++) {
		AccelRecord r; int dead = 0, soft = 0, gap = 0; bool failed = false;
		for (int i = 0; i < 60; i++) {
			r.after = false;
			if (!accelAtStart(r, true, false)) { if (rand() % 4) soft += accelRested(r); continue; }
			CHECK(!gap || soft == gap); gap = soft = 0;
			const int k = rand() % 6; const uint32_t was = r.step;
			if (k == 0) { dead++; CHECK(dead <= 2); if (failed) { AccelRecord x = r; for (int j = 0; j < 60; j++) { CHECK(!accelAtStart(x, true, false)); accelRested(x); } break; } }
			else if (k == 1) { accelGood(r); AccelRecord x = r; CHECK(accelAtStart(x, true, false) && !x.step && !x.bad); dead = 0; failed = false; r = {}; }
			else if (k < 4) { accelFailed(r, true, k == 2); failed = true; CHECK(r.step >= was && r.step <= kAccelStepMax && r.again <= kAccelAgainMax); gap = r.again ? (int)r.again - 1 : 0; }
			else if (k == 4) accelSlow(r);
			else accelServerThere(r, false, false);
		}
	}
	{ AccelRecord r; r.state = kAccelOff; r.step = 3; r.again = 1; CHECK(!accelRested(r) && r.again == 1); r.again = 0; CHECK(!accelRested(r) && !r.again); }         // counted once too often: still tried at the next start
	// the card is lost under the desktop (NVClean), which costs a restart: with any failure before it off for good, as without a pause
	{ AccelRecord r; accelAtStart(r, true, false); accelFailed(r, true); accelLost(r, 1000, true); CHECK(r.state == kAccelLost && !accelAtStart(r, true, false) && accelAtStart(r, true, false)); }       // failed and lost in one start: one
	for (int k = 0; k < 4; k++) {
		AccelRecord r; const int n = k < 2 ? 1 : 2; for (int i = 0; i < n; i++) { CHECK(accelAtStart(r, true, false)); accelFailed(r, true, k != 2); }        // 2: the same fault over a restart
		if (!(k & 1) || k == 3) accelAtStart(r, true, false); else { CHECK(accelAtStart(r, true, false)); accelGood(r); }
		accelLost(r, 1000, true); CHECK(r.state == kAccelOff && r.lostOff && !r.again); for (int i = 0; i < 60; i++) { CHECK(!accelAtStart(r, true, false)); accelRested(r); }
	}
	{ AccelRecord r; r.state = kAccelOff; r.step = 3; r.again = 4; r.hung = 1; CHECK(accelCardAtStart(r, true, false, true) == kCardLeave && !r.again); }              // left alone: nothing promises a try
	{	// what a good start in software is: one WindowServer for three minutes
		uint64_t seen = 0, from = 0; IntelDesk n = {}; const uint64_t s = 1000000000ull;
		for (uint64_t t = 1; t < 900; t++) CHECK(!accelRestedFor(&seen, &from, n.serverAt, t * s));
		for (uint64_t t = 900; t < 2000; t++) { n.serverAt = (900 + (t - 900) / 100 * 100) * s; CHECK(!accelRestedFor(&seen, &from, n.serverAt, t * s)); }        // one that dies every 100 s
		n.serverAt = 2000 * s; for (uint64_t t = 2000; t < 2180; t++) CHECK(!accelRestedFor(&seen, &from, n.serverAt, t * s)); CHECK(accelRestedFor(&seen, &from, n.serverAt, 2180 * s));
	}
	puts("record: ok"); return 0;
}
#endif
