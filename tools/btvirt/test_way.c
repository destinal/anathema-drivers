// SPDX-License-Identifier: MIT
// test_way.c: btway.h, no macOS needed. First the choice, then a PC with one adapter of each kind, second by second
#include "../../AnathemaBTFirmware/btway.h"
#include "btgone.h"
#include <stdio.h>
#include <string.h>
static unsigned checks;
#define OK(x) do { checks++; if (!(x)) { printf("test_way.c:%d: %s\n", __LINE__, #x); return 1; } } while (0)

// the PC: the real one of ours and a plain one. What macOS sees of them
struct pc {
	struct btway w;
	struct btgone gone;
	uint64_t t;
	bool intel, runs, shown;        // on the bus, its chip runs, macOS sees our device
	bool stick;                     // anbtstick=1
	bool aside;                     // the driver took its number away: macOS can't choose the plain one
	enum btway_see plain;
	bool stuck;                     // the service looked when a plain one was there, and ours was there already: it learns nothing until ours goes
	unsigned since;                 // ms macOS sees ours
	uint32_t both, none, shows, hides, maxBoth, maxNone;    // ms with two to choose from, with none although one works
};
static void step(struct pc *p)          // one second, as Middle::arm() and show()
{
	p->t += 1000;
	if (p->shown && !btgone_left(&p->gone, p->t))
		p->shown = false;
	p->since = p->shown ? p->since + 1000 : 0;
	if (p->intel) {
		bool taken = p->shown && !p->stuck && p->since > 12000; // launchd lets an ended service wait 10 s
		bool leads = btway_leads(&p->w, p->t, p->stick, p->runs, p->shown), was = p->aside && p->plain != BTWAY_NONE;
		p->aside = leads && p->plain >= BTWAY_DEAD && p->plain != BTWAY_COMING; // plain() in mid.cpp
		enum btway_next n = btway_next(&p->w, p->t, leads, p->runs, p->shown, taken, leads && was ? BTWAY_NONE : p->plain);
		if (n == BTWAY_SHOW) { p->shown = true; p->shows++; }
		if (n == BTWAY_HIDE) { p->shown = p->stuck = false; p->hides++; }
	}
	if (p->w.asleep)
		return;
	bool ours = p->shown && p->intel && p->runs, his = p->plain == BTWAY_READY && !p->aside;
	p->both = ours && his ? p->both + 1000 : 0;
	p->none = !ours && !his && (p->intel && p->runs) ? p->none + 1000 : 0;
	if (p->both > p->maxBoth) p->maxBoth = p->both;
	if (p->none > p->maxNone) p->maxNone = p->none;
}
static void go(struct pc *p, unsigned s) { while (s--) step(p); }
static void nap(struct pc *p, bool down) { btway_sleep(&p->w, down, p->t); btgone_sleep(&p->gone, down, p->t); }
static void intel(struct pc *p, bool in)
{
	p->intel = p->runs = in;
	if (in) { btgone_back(&p->gone); btway_new(&p->w); } else btgone_lost(&p->gone, p->t);
}
static struct pc start(bool ours, enum btway_see plain) { struct pc p = { .t = 5000, .plain = plain, .stick = true }; if (ours) intel(&p, true); return p; }

static int choice(void)
{
	static const uint32_t args[] = { 0, 1, 2, 3, 4, 10, 0x80000000u, 0xffffffffu };
	for (unsigned i = 0; i < sizeof args / sizeof *args; i++)
		OK(btway_mode(args[i]) == (args[i] == 1 ? BTWAY_ALL : args[i] == 2 ? BTWAY_AUTO : BTWAY_OFF));
	OK(btway_mode(BTWAY_DEFAULT) == BTWAY_OFF);    // without the argument
	for (unsigned f = 0; f < BTWAY_FAMILIES; f++) {
		const struct btway_line *l = &btway_lines[f];
		OK(l->why && strlen(l->why) > 20);
		OK(!l->virt || l->known != BTWAY_UNKNOWN);      // nothing known: plain
		OK(!btway_virtual(BTWAY_OFF, f) && btway_virtual(BTWAY_ALL, f) && btway_virtual(BTWAY_AUTO, f) == l->virt);
	}
	// vendor, and the marks of its row: untested, runs, qualcomm, mediatek
	OK(btway_virtual(BTWAY_AUTO, btway_family(0x8087, 0, 0, 0, 0)));        // AX200, AX201
	OK(!btway_virtual(BTWAY_AUTO, btway_family(0x8087, 1, 0, 0, 0)));       // the 6235's, by its class only
	OK(btway_virtual(BTWAY_AUTO, btway_family(0x0cf3, 0, 0, 1, 0)));        // AR3012
	OK(btway_virtual(BTWAY_AUTO, btway_family(0x0489, 0, 0, 1, 0)));        // the same under another maker's number
	OK(!btway_virtual(BTWAY_AUTO, btway_family(0x0cf3, 1, 0, 1, 0)));       // Qualcomm's later ones
	OK(!btway_virtual(BTWAY_AUTO, btway_family(0x2357, 0, 0, 0, 0)));       // UB500
	OK(!btway_virtual(BTWAY_AUTO, btway_family(0x0bda, 0, 0, 0, 0)));
	OK(!btway_virtual(BTWAY_AUTO, btway_family(0x0489, 0, 0, 0, 1)));       // MT7922
	OK(!btway_virtual(BTWAY_AUTO, btway_family(0x0e8d, 0, 0, 0, 0)));
	OK(!btway_virtual(BTWAY_AUTO, btway_family(0x05ac, 0, 1, 0, 0)));
	OK(!btway_virtual(BTWAY_AUTO, btway_family(0x0a12, 0, 0, 0, 0)) && !btway_virtual(BTWAY_AUTO, btway_family(0x0a5c, 0, 0, 0, 0)));
	OK(btway_family(0x0a12, 0, 0, 0, 0) == BTWAY_UNTOUCHED && btway_family(0x0a12, 1, 0, 0, 0) == BTWAY_UNTESTED);
	OK(btway_family(0x2357, 0, 0, 0, 0) == BTWAY_REALTEK && btway_family(0x05ac, 0, 1, 0, 0) == BTWAY_RUNS && btway_family(0x0e8d, 0, 0, 0, 0) == BTWAY_MEDIATEK);
	return 0;
}
// 0 and 1 as before `automatic` was there (280caf014): AnathemaBTFirmware left every adapter alone if the argument wasn't 0, and
// AnathemaBTVirt took all its rows then. Only values nobody was told of, 2 and above, mean something else now
static int before(void)
{
	OK(!btway_look(BTWAY_OFF) && !btway_look(BTWAY_ALL) && btway_look(BTWAY_AUTO) == 0x98);      // what `all` showed stays as it was
	for (uint32_t arg = 0; arg < 2; arg++)
		for (unsigned v = 0; v < 8; v++)
			for (unsigned m = 0; m < 16; m++) {
				static const uint32_t vs[] = { 0x8087, 0x0a12, 0x0a5c, 0x0cf3, 0x2357, 0x0bda, 0x0e8d, 0x05ac };
				OK(btway_virtual(btway_mode(arg), btway_family(vs[v], m & 1, m & 2, m & 4, m & 8)) == (arg != 0));
			}
	return 0;
}
static int judge(void)
{
	for (uint32_t n = 0; n < 40; n++) {
		OK(btway_judge(true, false, false, n) == BTWAY_COMING && btway_judge(true, true, false, n) == BTWAY_COMING);  // in our hands: the service can't have it
		OK(btway_judge(false, true, false, n) == BTWAY_READY);
		OK(btway_judge(false, btway_answers(true, false), false, n) == BTWAY_READY);
		OK(btway_judge(false, btway_answers(true, true), true, n) == BTWAY_DEAD && !btway_answers(false, false));  // told its name, then silent
		OK(btway_judge(true, false, true, n) == BTWAY_COMING);                                      // still in our hands: its number isn't ours to change
		OK(btway_judge(false, false, false, n) == (n < BTWAY_LOOKS ? BTWAY_COMING : BTWAY_DEAD));
	}
	return 0;
}
static int pairs(void)
{
	struct pc p = start(true, BTWAY_NONE);          // one adapter, ours: after the short wait for a stick, and not later
	go(&p, BTWAY_START_MS / 1000);
	OK(!p.shown);
	step(&p);
	OK(p.shown && p.shows == 1);
	go(&p, 1000);
	OK(p.shown && p.shows == 1 && !p.hides);
	nap(&p, true); go(&p, 5000); nap(&p, false); go(&p, 100);
	OK(p.shown && p.shows == 1 && !p.hides);

	p = start(true, BTWAY_NONE);                    // a start where the stick is found after the built-in one: no switch-over
	go(&p, BTWAY_START_MS / 1000 - 1); p.plain = BTWAY_COMING; go(&p, 6); p.plain = BTWAY_READY; go(&p, 600);
	OK(!p.shows && !p.hides);
	for (int i = 1; i <= 5; i++) {                  // pulled and plugged in five times: each time a working one, never two
		p.plain = BTWAY_NONE; go(&p, BTWAY_GONE_MS / 1000 + 2);
		OK(p.shown && p.shows == (uint32_t)i);
		p.plain = BTWAY_COMING; go(&p, 6); OK(p.shown);
		p.plain = BTWAY_READY; go(&p, 30);
		OK(!p.shown && p.hides == (uint32_t)i && !p.maxBoth);
	}
	for (int i = 0; i < 5; i++) { p.plain = BTWAY_NONE; go(&p, 3); p.plain = BTWAY_COMING; go(&p, 4); p.plain = BTWAY_READY; go(&p, 2); }
	OK(!p.shown && p.shows == 5);                   // quickly: ours stays out of it

	p = start(true, BTWAY_DEAD);                    // a dead stick beside ours: it costs the short wait, nothing more
	go(&p, BTWAY_START_MS / 1000);
	OK(!p.shown);
	step(&p);
	OK(p.shown && p.shows == 1);
	go(&p, 600); p.plain = BTWAY_NONE; go(&p, 20); p.plain = BTWAY_COMING; go(&p, BTWAY_LOOKS); p.plain = BTWAY_DEAD; go(&p, 600);
	OK(p.shown && p.shows == 1 && !p.hides);        // plugged in while ours is used: no change
	p = start(true, BTWAY_READY);                   // it worked, and comes back dead after a loose contact
	go(&p, 60); p.plain = BTWAY_COMING; go(&p, BTWAY_LOOKS); p.plain = BTWAY_DEAD; go(&p, 1);
	OK(p.shown && p.maxNone <= BTWAY_GONE_MS);

	p = start(true, BTWAY_COMING);                  // both from the start; the plain one leaves the bus once with its firmware
	go(&p, 3); p.plain = BTWAY_NONE; go(&p, 2); p.plain = BTWAY_COMING; go(&p, 4); p.plain = BTWAY_READY; go(&p, 3600);
	OK(!p.shows && !p.maxBoth);

	p.plain = BTWAY_NONE; go(&p, 4);                // the plain one pulled and back at once, in use or not: nothing of ours
	p.plain = BTWAY_COMING; go(&p, 6); p.plain = BTWAY_READY; go(&p, 100);
	OK(!p.shows);
	p.plain = BTWAY_NONE; go(&p, BTWAY_GONE_MS / 1000 - 1); // pulled for good
	OK(!p.shown);
	go(&p, 2);
	OK(p.shown && p.shows == 1 && p.maxNone <= BTWAY_GONE_MS + 1000);
	p.plain = BTWAY_COMING; go(&p, 6);              // and plugged in again: ours stays until it works
	OK(p.shown);
	p.plain = BTWAY_READY; step(&p);
	OK(!p.shown && p.hides == 1 && !p.maxBoth);
	go(&p, 1000);
	OK(!p.shown && p.shows == 1);
	p.plain = BTWAY_NONE; go(&p, 5);                // just after it took over, a loose contact
	OK(!p.shown);
	p.plain = BTWAY_READY; go(&p, 5);
	OK(p.shows == 1);

	p = start(true, BTWAY_NONE);                    // late: ours first, then the plain one
	go(&p, 60); p.plain = BTWAY_COMING; go(&p, 5); p.plain = BTWAY_READY; go(&p, 60);
	OK(!p.shown && p.shows == 1 && p.hides == 1 && !p.maxBoth);
	intel(&p, false); go(&p, 60);                   // ours pulled while the other one is used: macOS sees nothing of it
	OK(!p.shown && p.hides == 1);
	intel(&p, true); go(&p, 60);
	OK(!p.shown && p.shows == 1);

	p = start(true, BTWAY_COMING);                  // the plain one never gets ready: no file, or a broken chip
	go(&p, BTWAY_COMING_MS / 1000 - 1);
	OK(!p.shown);
	go(&p, 3);
	OK(p.shown && p.maxNone <= BTWAY_COMING_MS + 1000);
	go(&p, 1000);
	OK(p.shown && p.shows == 1 && !p.hides);
	p.plain = BTWAY_READY; go(&p, 2);               // its file came after all
	OK(!p.shown && p.hides == 1);

	p = start(true, BTWAY_NONE);                    // a chip that starts anew over and over doesn't hold ours back for ever
	p.plain = BTWAY_COMING;
	for (int i = 0; i < 60; i++) { p.plain = i % 4 != 3 ? BTWAY_COMING : BTWAY_NONE; step(&p); }
	OK(p.shown && p.maxNone <= BTWAY_COMING_MS + 3000);

	p = start(true, BTWAY_NONE);                    // works for one second only, then starts anew
	go(&p, 60); p.plain = BTWAY_READY; step(&p); p.plain = BTWAY_NONE; go(&p, 5);
	OK(!p.shown && p.hides == 1);
	p = start(true, BTWAY_COMING);                  // our own chip takes longer than the broken one may: shown as soon as it runs
	p.runs = false; go(&p, BTWAY_COMING_MS / 1000 + 10); p.runs = true; step(&p);
	OK(p.shown && p.shows == 1);

	p = start(true, BTWAY_COMING);                  // pulled during the decision: the plain one, then ours
	go(&p, 2); p.plain = BTWAY_NONE; go(&p, 12);
	OK(p.shown && p.shows == 1);
	p = start(true, BTWAY_COMING);
	go(&p, 2); intel(&p, false); go(&p, 5); p.plain = BTWAY_READY; go(&p, 60);
	OK(!p.shows);
	return 0;
}
static int sleeps(void)
{
	struct pc p = start(true, BTWAY_READY);         // the plain driver takes its adapter away before a sleep and gives it back after
	go(&p, 60); p.plain = BTWAY_NONE; go(&p, 2); nap(&p, true); go(&p, 30000); nap(&p, false);
	go(&p, 7); p.plain = BTWAY_COMING; go(&p, 6); p.plain = BTWAY_READY; go(&p, 600);
	OK(!p.shows && !p.maxBoth);
	p.plain = BTWAY_NONE; nap(&p, true); go(&p, 30000); nap(&p, false);     // pulled while asleep
	OK(!p.shown);
	go(&p, 12);
	OK(p.shown && p.shows == 1);
	nap(&p, true); go(&p, 100); p.plain = BTWAY_READY; go(&p, 100);         // the other came while asleep: nothing moves before the wake
	OK(p.shown && !p.hides);
	nap(&p, false); go(&p, 2);
	OK(!p.shown && p.hides == 1);

	p = start(true, BTWAY_COMING);                  // asleep in the middle of the decision
	go(&p, 20); nap(&p, true); go(&p, 1000); nap(&p, false); go(&p, 20);
	OK(!p.shown);
	p.plain = BTWAY_READY; go(&p, 60);
	OK(!p.shows);

	p = start(true, BTWAY_READY);                   // our chip is away while the plain one goes: counted from its own end, and not shown before the chip runs
	go(&p, 30); p.runs = false; go(&p, 300); p.plain = BTWAY_NONE; go(&p, 1); p.runs = true; go(&p, 5);
	OK(!p.shown);
	p.runs = false; go(&p, 30);
	OK(!p.shown);
	p.runs = true; go(&p, 1);
	OK(p.shown && p.shows == 1);
	intel(&p, false); go(&p, 12);                   // ours pulled for good: gone, and no trace of it when it comes again
	OK(!p.shown);
	intel(&p, true); go(&p, BTWAY_START_MS / 1000 + 1);
	OK(p.shown);
	return 0;
}
/* a service that looked too early has ours never: ours leaves once and comes again. Nobody else pays for that */
static int late(void)
{
	struct pc p = start(true, BTWAY_NONE);          // the built-in one alone, and a service that never comes: no business of ours
	p.stuck = true; go(&p, 600);
	OK(p.shown && p.shows == 1 && !p.hides);

	p = start(true, BTWAY_READY);                   // the stick of b3: dies, ours comes, it is back for a moment and the service takes that one
	go(&p, 30); p.plain = BTWAY_DEAD; go(&p, BTWAY_START_MS / 1000 + 1);
	OK(p.shown && p.shows == 1);
	p.plain = BTWAY_COMING; p.stuck = true; go(&p, 12);
	p.plain = BTWAY_DEAD; go(&p, BTWAY_LATE_MS / 1000 - 2);
	OK(p.shown && !p.hides);                        // not before launchd had its time
	go(&p, 3);
	OK(!p.shown && p.hides == 1);
	go(&p, BTWAY_START_MS / 1000 + 1);
	OK(p.shown && p.shows == 2);
	go(&p, 600);
	OK(p.hides == 1);
	p.stuck = true; go(&p, 600);                    // once is enough, whatever the service does
	OK(p.hides == 1);

	p = start(true, BTWAY_READY);                   // pulled, and the service has ours after its 12 s: left alone
	go(&p, 30); p.plain = BTWAY_NONE; go(&p, 600);
	OK(p.shown && p.shows == 1 && !p.hides);
	p.plain = BTWAY_COMING; go(&p, 20); p.plain = BTWAY_DEAD; go(&p, 600);  // a dead one beside ours in use, too
	OK(p.shown && p.shows == 1 && !p.hides);

	p.stuck = true; go(&p, 600);                    // it had ours, and lets it go later: that's its own business
	OK(p.shown && !p.hides);

	p = start(true, BTWAY_NONE);                    // ours from the start; a stick that never works comes in the moment the service starts again
	go(&p, 60); p.plain = BTWAY_COMING; p.stuck = true; go(&p, 8); p.plain = BTWAY_DEAD; go(&p, 600);
	OK(p.shown && p.shows == 2 && p.hides == 1);

	p = start(true, BTWAY_READY);                   // pulled, and nothing ended the service (a launcher of before)
	go(&p, 30); p.plain = BTWAY_NONE; p.stuck = true; go(&p, 600);
	OK(p.shown && p.shows == 2 && p.hides == 1);

	p = start(true, BTWAY_READY);                   // asleep meanwhile: the time counts from waking
	go(&p, 30); p.plain = BTWAY_NONE; go(&p, 12); p.stuck = true;
	OK(p.shown);
	nap(&p, true); go(&p, 1000); nap(&p, false); go(&p, BTWAY_LATE_MS / 1000 - 2);
	OK(p.shown && !p.hides);

	p = start(true, BTWAY_NONE);                    // comes for good while the service is stuck: makes room once, not twice
	go(&p, 20); p.plain = BTWAY_COMING; p.stuck = true; go(&p, 3); p.plain = BTWAY_READY; go(&p, 600);
	OK(!p.shown && p.hides == 1 && p.shows == 1);
	return 0;
}
// the built-in one leads: whatever a stick does, macOS keeps the adapter its pairings belong to
static int leads(void)
{
	static const enum btway_see all[] = { BTWAY_NONE, BTWAY_DEAD, BTWAY_COMING, BTWAY_READY };
	for (unsigned a = 0; a < 4; a++) for (unsigned b = 0; b < 4; b++) {
		struct pc p = { .t = 5000, .plain = all[a] }; intel(&p, true);
		step(&p);
		OK(p.shown && p.shows == 1);                            // at once, it waits for no stick
		go(&p, 60);
		for (int i = 0; i < 5; i++) { p.plain = all[b]; go(&p, 90); p.plain = all[a]; go(&p, 90); }
		OK(p.shown && p.shows == 1 && !p.hides && !p.maxBoth && !p.maxNone);
		nap(&p, true); go(&p, 5000); nap(&p, false); go(&p, 100);
		OK(p.shown && p.shows == 1 && !p.hides);
	}
	struct pc p = { .t = 5000, .plain = BTWAY_READY }; intel(&p, true); p.runs = false;    // firmware still coming: no stick in between
	go(&p, BTWAY_COMING_MS / 1000); OK(p.aside && !p.shown);
	p.runs = true; step(&p); OK(p.shown && p.aside);
	p.runs = false; go(&p, 20); p.runs = true; step(&p); OK(p.shown && p.shows == 1 && !p.hides);   // a chip that starts anew
	p.runs = false; go(&p, BTWAY_COMING_MS / 1000 + 2);     // dead for good: the stick's turn
	OK(!p.shown && !p.aside && p.hides == 1);
	p.runs = true; go(&p, 600); OK(!p.shown && !p.aside);   // it runs again, but the stick is in use
	p.plain = BTWAY_NONE; go(&p, BTWAY_GONE_MS / 1000 + 2); OK(p.shown);
	p.plain = BTWAY_READY; go(&p, 600); OK(p.shown && p.aside && p.hides == 1);     // and leads from there
	p.runs = false; go(&p, BTWAY_COMING_MS / 1000 + 2); OK(!p.aside);
	intel(&p, false); go(&p, 20); intel(&p, true); step(&p); OK(p.aside);          // a new one leads again

	p = (struct pc){ .t = 5000, .plain = BTWAY_NONE }; intel(&p, true); p.runs = false;    // no stick: ours is there whenever its chip is
	go(&p, 100); p.runs = true; go(&p, 10); OK(p.shown);
	p.runs = false; go(&p, 100); p.runs = true; go(&p, 1); OK(p.shown && !p.hides);
	p.plain = BTWAY_READY; go(&p, 5); OK(p.shown && p.aside);
	p.plain = BTWAY_NONE; p.runs = false; go(&p, 100); OK(p.shown);                         // macOS still has ours, its chip is dead: a stick may come, and stays
	p.plain = BTWAY_READY; step(&p); OK(!p.shown && !p.aside); go(&p, 1); OK(!p.aside);
	p.plain = BTWAY_NONE; p.runs = true; go(&p, 20); OK(p.shown); p.plain = BTWAY_READY; go(&p, 5); OK(p.shown && p.aside);
	nap(&p, true); p.runs = false; go(&p, 5000); nap(&p, false); go(&p, 10); OK(p.aside);   // the sleep doesn't count
	p = (struct pc){ .t = 5000, .plain = BTWAY_READY }; intel(&p, true); step(&p);          // the service had the stick a moment before: ours comes anew, once
	p.stuck = true; go(&p, 600); OK(p.shown && !p.stuck && p.hides == 1 && p.shows == 2);
	return 0;
}
static int numbers(void)
{
	for (int put = 0; put < 2; put++) for (int hid = 0; hid < 2; hid++) {
		for (int l = 0; l < 2; l++) OK(btway_number(l, put, hid, BTWAY_COMING) == BTWAY_LEAVE && btway_number(l, put, hid, BTWAY_DEAD) == (hid ? BTWAY_LEAVE : BTWAY_TAKE));
		OK(btway_number(true, put, hid, BTWAY_READY) == (hid ? BTWAY_LEAVE : BTWAY_TAKE));
		OK(btway_number(false, put, hid, BTWAY_READY) == (put ? BTWAY_RETURN : BTWAY_LEAVE));
	}
	return 0;
}
int main(void)
{
	if (choice() || before() || judge() || pairs() || sleeps() || late() || leads() || numbers())
		return 1;
	printf("way: %u checks\n", checks);
	return 0;
}
