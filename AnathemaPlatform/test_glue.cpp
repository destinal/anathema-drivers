// host test of laptop_glue.h on a pretended laptop; test_policy.sh builds and breaks it
#undef NDEBUG
#include <atomic>
#include <functional>
#include <map>
#include <thread>
#include <vector>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "laptop_glue.h"

struct Laptop {
    uint64_t t = 1000, sta = 0x1f, online = 0, bif[5] = {1, 5000, 4500, 1, 11400}, bst[4] = {1, 1500, 2000, 11300};
    bool bad = false, badInfo = false, noAdapter = false;       // the controller doesn't answer
    int up = 0, ups = 0, removals = 0, shown = -1, in = -1, told = 0; unsigned ms = 0; uint32_t arg = 1;
    bool value(const char *m, uint64_t *v) { if (bad || strcmp(m, "_STA")) return false; *v = sta; return true; }
    size_t package(const char *m, uint64_t *n, size_t) {
        if (bad) return 0;
        if (!strcmp(m, "_BST")) { memcpy(n, bst, sizeof bst); return 4; }
        if (strcmp(m, "_BIF") || badInfo) return 0;
        memcpy(n, bif, sizeof bif); return 5;
    }
    bool adapter(uint64_t *o) { if (noAdapter) return false; *o = online; return true; }
    uint64_t seconds() { return t; }
    void publish(const BatteryInfo &, const BatteryState &s, bool) { shown = (int)s.percent; }
    void removed(bool) { removals++; shown = -1; }
    void notice(bool u) { assert(u != (bool)up); up = u; ups += u; }
    void pace(unsigned m) { ms = m; }
    void charger(bool i) { in = i; told++; }
    void bootArg(const char *name, uint32_t *v) { if (!strcmp(name, "anbat_empty")) *v = arg; }
    void percent(int p) { bst[2] = (uint64_t)(4500 * p / 100); }
    // polls as the driver does for so long; seconds until the notice, -1: none
    int run(BatteryGlue &g, Charges &c, int secs) {
        for (uint64_t s = t; t - s < (uint64_t)secs; t += (ms ? ms : 10000) / 1000) { g.poll(*this, c); if (up) return (int)(t - s); }
        return -1;
    }
};
static void battery() {
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); assert(h.run(g, c, 100) == -1 && h.shown == 44);
      for (int p = 40; p > 3; p--) { h.percent(p); assert(h.run(g, c, 20) == -1); }
      h.percent(3); int s = h.run(g, c, 600); assert(s >= 20 && s <= 40 && h.ms == 2000);
      h.online = 1; g.poll(h, c); assert(!h.up && h.ms != 2000); }                          // the charger calls it off at the next look
    // the root domain hears of the charger once for every change, also where only the battery knows of it
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.run(g, c, 50); assert(h.in == 0 && h.told == 1);
      h.online = 1; h.run(g, c, 50); assert(h.in == 1 && h.told == 2); h.online = 0; g.poll(h, c); assert(h.in == 0 && h.told == 3);
      h.online = 1; h.sta = 0x0f; g.poll(h, c); assert(h.in == 1 && h.told == 4); }
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.noAdapter = true; g.poll(h, c); assert(h.in == 0); h.bst[0] = 2; g.poll(h, c); assert(h.in == 1); }
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.noAdapter = true; g.poll(h, c); h.sta = 0x0f; g.poll(h, c); assert(h.in == 1); }   // it runs: on something
    // a full charge of 0xFFFF, right after unplugging
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.online = 1; h.bst[0] = 2; h.run(g, c, 50); h.online = 0; h.bst[0] = 1; h.bif[2] = 0xffff;
      assert(h.run(g, c, 2000) == -1 && h.shown == 44); }
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.bif[2] = 0xffff; assert(h.run(g, c, 600) == -1 && h.shown == 40);     // from the start: by design
      h.online = 1; h.bif[2] = 4500; h.run(g, c, 30); assert(h.shown == 44); }
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.bif[2] = 0; assert(h.run(g, c, 600) == -1 && h.shown == 40);
      h.bif[2] = ACPI_UNKNOWN; h.sta = 0; g.poll(h, c); h.sta = 0x1f; assert(h.run(g, c, 600) == -1 && h.shown == 40); }
    // a wrong full charge that the bound lets pass is read again before it counts
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.bif[1] = 100000; h.bif[2] = 100000; g.poll(h, c); assert(h.shown == 2);
      h.bif[1] = 5000; h.bif[2] = 4500; assert(h.run(g, c, 600) == -1 && h.shown == 44); }
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.percent(2); assert(h.run(g, c, 900) >= 120);        // removed during the minute
      h.sta = 0x0f; g.poll(h, c); assert(!h.up && h.removals == 1); g.poll(h, c); assert(h.removals == 1); }
    // the controller falls silent: one missed answer is none, three take the notice back, the charger at once
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.percent(2); h.run(g, c, 900); assert(h.up);
      h.bad = true; g.poll(h, c); assert(h.up); g.poll(h, c); assert(h.up); g.poll(h, c); assert(!h.up);
      h.bad = false; assert(h.run(g, c, 900) >= 120);
      h.bad = true; h.online = 1; g.poll(h, c); assert(!h.up); }
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.percent(2); h.run(g, c, 900);                        // misses now and then
      h.noAdapter = true; for (int i = 0; i < 99; i++) { h.bad = i % 3; g.poll(h, c); assert(h.up); } }
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.badInfo = true; assert(h.run(g, c, 900) == -1 && h.shown == -1); }
    // no voltage, no reading; and zeros after it are as doubtful as before
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.run(g, c, 30); h.percent(0); h.bst[3] = ACPI_UNKNOWN; assert(h.run(g, c, 900) == -1);
      h.bst[3] = 0; assert(h.run(g, c, 900) == -1); h.bst[3] = 11000; assert(h.run(g, c, 900) >= 120); }
    // asleep with the notice up, or at 10 % and awake at 2 %: two minutes to find the charger
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.percent(10); h.run(g, c, 60); g.sleeps(h); h.percent(2); assert(h.run(g, c, 900) >= 120);
      g.sleeps(h); assert(!h.up); assert(h.run(g, c, 900) >= 120 && h.ups == 2); }
    { Laptop h; Charges c; BatteryGlue g; h.arg = 0; g.begin(h, 0); h.percent(0); assert(h.run(g, c, 9000) == -1); }
    { Laptop h; Charges c; BatteryGlue g; g.begin(h, 0); h.percent(8); h.run(g, c, 30); h.percent(6); h.bst[0] |= 4;     // critical: its own charge is no other's
      int s = h.run(g, c, 600); assert(s >= 20 && s <= 40); }
    { Charges c; c.read(0, 1, 5); c.read(1, 80, 5); c.read(2, 5, 5); assert(c.other(0, 5) == 80 && c.other(1, 5) == 5 && c.other(1, 200) == -1); }
    // two batteries, by every pair of slots
    for (int a = 0; a < Charges::kSlots; a++) for (int b = 0; b < Charges::kSlots; b++) if (a != b) {
        Laptop h, k; Charges c; BatteryGlue g, f; g.begin(h, a); f.begin(k, b); k.percent(50); h.percent(2);
        for (int i = 0; i < 60; i++) { f.poll(k, c); g.poll(h, c); h.t = k.t += 10; assert(!h.up); }        // the other is half full
        k.percent(1); for (int i = 0; i < 30; i++) { f.poll(k, c); g.poll(h, c); h.t = k.t += 10; }
        assert(h.up && k.up);
    }
    { Laptop h, k; Charges c; BatteryGlue g, f; g.begin(h, 0); f.begin(k, 1); h.percent(2); k.bad = true;      // the other never answers:
      int first = -1; for (int i = 0; i < 60; i++) { f.poll(k, c); g.poll(h, c); if (h.up && first < 0) first = i * 10; h.t = k.t += 10; }
      assert(first > 120 && first <= 260); }                                                                    // waited for, not for ever
    { Laptop h, k; Charges c; BatteryGlue g, f; g.begin(h, 0); f.begin(k, 1); f.poll(k, c); h.percent(2); g.poll(h, c); k.sta = 0; f.poll(k, c);
      h.t += 10; assert(h.run(g, c, 900) <= 140 && h.up); }                                                     // taken out: no longer counts
}

struct Lid {
    uint64_t t = 1000, open = 1; bool ok = true, ext = false, empty = false, dark = false; unsigned long power = 4; uint32_t arg = 1;
    char log[4000] = "";                 // D dark, L light, o open, O opened by somebody, C closed, c/n closed/open but not told
    bool events = false; uint64_t seen = 2; unsigned ms = 0; uint64_t due = 0; int polls = 0;      // events: no embedded controller, it is only polled when the switch moved, or when asked to
    void pace(unsigned m) { ms = m; due = t + m / 1000; }
    void add(char c) { size_t n = strlen(log); assert(n < sizeof log - 1); log[n] = c; log[n + 1] = 0; }
    bool lid(uint64_t *o) { *o = open; return ok; }
    uint64_t seconds() { return t; }
    uint64_t clock() { return t * 1000; }
    unsigned long screenPower() { return power; }
    bool external() { return ext; }
    bool batteryEmpty() { return empty; }
    void later(unsigned) {} bool acknowledge(void *) { return true; }
    void bootArg(const char *name, uint32_t *v) { if (!strcmp(name, "anlid_sleep")) *v = arg; }
    size_t wiped = 0; int wipes = 0;
    void wipe() { wipes++; wiped = strlen(log); }
    void darken(bool d) { dark = d; power = d ? 1 : 4; add(d ? 'D' : 'L'); }
    void root(RootWord w, bool closed) { add(w == kRootOpen ? 'o' : w == kRootOpened ? 'O' : w == kRootClosed ? 'C' : closed ? 'c' : 'n'); }
    const char *run(LidGlue &g, uint64_t o, int secs) { open = o; for (int i = 0; i < secs; i++, t++) if (!events || (ms && t >= due) || o != seen) { seen = o; polls++; g.poll(*this); } return log; }
};
#define IS(l, s) (strcmp((l).log, s) ? (printf("line %d: %s, not %s\n", __LINE__, (l).log, s), assert(0)) : (void)0, (l).log[0] = 0)
static void lid() {
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); IS(l, "o"); l.run(g, 0, 300); IS(l, "DC"); l.run(g, 1, 5); IS(l, "OL"); l.run(g, 0, 6); IS(l, "DC"); }
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.run(g, 0, 6); assert(!l.wipes); l.run(g, 1, 5); assert(l.wipes == 1 && l.wiped == 3); IS(l, "oDCOL"); }     // the old picture: gone before anybody hears of the opening
    { Lid l; LidGlue g; l.arg = 0; g.begin(l); l.run(g, 1, 5); IS(l, "n"); l.run(g, 0, 300); IS(l, "Dc"); l.run(g, 1, 5); IS(l, "nL"); }
    { Lid l; LidGlue g; g.begin(l); l.run(g, 0, 300); IS(l, "c"); l.run(g, 1, 5); IS(l, "OL"); l.run(g, 0, 6); IS(l, "DC"); }       // closed at the start
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.ext = true; l.run(g, 0, 300); IS(l, "oC");                                    // another screen
      l.ext = false; l.run(g, 0, 5); IS(l, "D"); }                                                                                 // unplugged
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.run(g, 0, 6); IS(l, "oDC"); l.power = 4; l.run(g, 0, 50); IS(l, "");          // lit by a key
      l.run(g, 0, 9); IS(l, "D"); for (int i = 0; i < 5; i++) { l.power = 4; l.run(g, 0, 70); } IS(l, "D");
      g.woke(); l.power = 4; l.run(g, 0, 50); IS(l, "C"); l.run(g, 0, 20); IS(l, "D"); }                                            // slept since, still closed
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.run(g, 0, 6); g.woke(); l.run(g, 1, 5); IS(l, "oDCOL"); }                      // woken by the lid
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.run(g, 0, 6); l.run(g, 1, 1); IS(l, "oDCOL"); l.power = 1; l.run(g, 1, 5); IS(l, "L");   // dark just after opening
      l.run(g, 1, 9); l.power = 1; l.run(g, 1, 50); IS(l, ""); }                                                                  // and later: as wanted
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); g.woke(); l.run(g, 1, 5); IS(l, "oo"); }                                       // slept and woke open
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.empty = true; l.run(g, 0, 50); IS(l, "oDc"); l.empty = false; l.run(g, 0, 5); IS(l, "C"); }
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.run(g, 0, 6); l.empty = true; l.run(g, 0, 50); IS(l, "oDC"); }
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); IS(l, "o"); l.ok = false; l.run(g, 0, 50); IS(l, ""); }                         // no answer
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.ext = true; l.run(g, 0, 5); IS(l, "oC"); l.ok = false; l.run(g, 1, 5); IS(l, "");   // closed, then no answer
      l.ext = false; l.run(g, 1, 1); IS(l, "D"); }
    { Lid l; LidGlue g; g.begin(l); l.ext = true; l.run(g, 0, 50); IS(l, "c"); l.ext = false; l.run(g, 0, 1); IS(l, "D"); }          // on since the start with the lid closed
}
// Dark and told in the same second, whatever was before, and then left alone where nothing but the switch makes it look.
static void atOnce() {
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); IS(l, "o"); l.run(g, 0, 1); IS(l, "DC"); l.run(g, 0, 50); IS(l, ""); }
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.run(g, 0, 1); l.run(g, 1, 1); l.run(g, 0, 1); IS(l, "oDCOLDC"); }              // closed twice quickly
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); g.woke(); l.run(g, 0, 1); IS(l, "oDC"); }                                        // just awake
    { Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.empty = true; l.run(g, 0, 1); IS(l, "oDc"); }                                 // empty: dark, and the shutdown goes on
    { Lid l; LidGlue g; l.events = true; g.begin(l); l.run(g, 1, 50); IS(l, "o"); l.run(g, 0, 1); IS(l, "DC"); l.polls = 0; l.run(g, 0, 600); assert(!l.polls && !l.ms);
      l.run(g, 1, 2); IS(l, "OL"); assert(l.ms == 1000); l.power = 1; l.run(g, 1, 5); IS(l, "L"); l.run(g, 1, 60); l.power = 1; l.run(g, 1, 60); IS(l, ""); assert(!l.ms && l.polls < 30); }   // dark just after opening
    { Lid l; LidGlue g; l.events = true; g.begin(l); l.run(g, 1, 5); l.ok = false; l.run(g, 0, 2); IS(l, "o"); assert(l.ms == 1000); l.ok = true; l.run(g, 0, 1); IS(l, "DC"); }   // an error as it closed
}

// A laptop second by second, from the switch to the root domain. With an embedded controller the lid is asked every second,
// without one only when a notification comes (or when LidGlue asks for it), and both can be late or double, and the answer
// late or an error. Whatever was before, the root domain has to know as soon as the lid's answer is there.
struct Bag : Lid {
    bool ec; int late, twice, fails = 0, slow = 0; uint64_t now = 1000, next = 1001, note[2] = {1000}, lidAt = 0; LidGlue g;     // (asked once at the start)
    Bag(bool e, int l, int w) : ec(e), late(l), twice(w) { g.begin(*this); }
    bool lid(uint64_t *o) { t += (uint64_t)slow; *o = open; if (fails > 0) { fails--; return false; } return true; }
    void move(uint64_t o) { if (open == o) return; open = o; lidAt = now; if (late >= 0) { note[0] = now + (uint64_t)late; note[1] = twice ? note[0] + (uint64_t)twice : 0; } }
    void wait(int secs) {
        for (uint64_t end = now + (uint64_t)secs; now < end; now++) {
            bool look = (ec && now >= next) || (ms && now >= due);
            for (uint64_t &n : note) if (n && now >= n) { n = 0; look = true; }
            if (!look || t > now) continue;         // still at the answer before
            t = now; g.poll(*this); next = t + 1;
        }
    }
    void wake() { g.woke(); note[0] = now; }
};
static void bag() {
    int n = 0;
    for (int ec = 0; ec < 2; ec++) for (int late = -ec; late < 4; late++) for (int twice = 0; twice < 5; twice++) for (int slow = 0; slow < 4; slow++) for (int fails = 0; fails < 5; fails++) for (int before = 0; before < 7; before++) {
        if ((late < 0 ? 1 : late) + slow + fails > 4) continue;
        Bag b(ec, late, twice); b.wait(5); b.log[0] = 0;
        if (before == 1) { b.move(0); b.wait(3); b.move(1); b.wait(1); }                // closed, opened again, closed
        if (before == 2) for (int i = 0; i < 9; i++) { b.move(i & 1); b.wait(1); }      // flutters
        if (before == 3) b.power = 1;                                                   // the display is off already
        if (before == 4) { b.move(0); b.wait(30); b.now += 5000; b.move(1); b.wake(); b.wait(1); }      // just woken by the lid
        if (before == 5) { b.move(0); b.wait(30); b.now += 5000; b.wake(); b.wait(1); b.move(1); b.wait(2); }   // and opened after the wake
        if (before == 6) { b.move(0); b.note[0] = b.note[1] = 0; b.now += 5000; b.lidAt = b.now; b.wake(); }    // closed while it slept, then woken
        b.slow = slow; b.fails = fails; if (b.open) b.move(0);
        uint64_t closed = b.lidAt; uint64_t most = closed + (uint64_t)((late < 0 ? 1 : late) + slow + fails * (slow + 1) + 2); while (b.now < most && b.g.told != kRootClosed) b.wait(1);
        if (b.g.told != kRootClosed) { printf("ec %d late %d twice %d slow %d fails %d before %d: never told (%s)\n", ec, late, twice, slow, fails, before, b.log); fflush(stdout); assert(0); }
        b.slow = b.fails = 0; b.wait(30); assert(b.g.told == kRootClosed && (ec || !b.ms)); n++;
    }
    assert(n > 1000);
}

// The sleep that waits for the lock window. macOS's side, ms by ms, from Apple's published source (IOServicePM.cpp): it asks with
// a number, goes on once the driver and every program have answered, and ignores an answer to an earlier number. At each answer
// of a program it waits from then on only as long as the slowest DRIVER asked for, and drops the programs that are not done.
struct Mac : Lid {
    LidGlue g; uint64_t now = 1, due = 0, began = 0, went = 0, until = 0, limit = 0; uintptr_t ref = 0x10000; int refuse = 0, dropped = 0; uint32_t wait = ~0u;
    bool mine = false; std::vector<uint64_t> programs; std::map<uintptr_t, int> answers; std::function<void()> meanwhile;
    Mac() {}
    void start(bool timer = true) { g.begin(*this); g.late.begin(*this, timer); g.poll(*this); }
    void bootArg(const char *name, uint32_t *v) { if (!strcmp(name, "anlid_wait")) { if (wait != ~0u) *v = wait; } else Lid::bootArg(name, v); }
    void later(unsigned m) { due = now + m; if (meanwhile) { auto f = meanwhile; meanwhile = nullptr; f(); } }
    bool acknowledge(void *r) { if (refuse) { refuse--; return false; } answers[(uintptr_t)r]++; add('A'); if ((uintptr_t)r == ref) mine = true; return true; }
    uint64_t clock() { return now; }
    void move(uint64_t o) { open = o; t = 1000 + now / 1000; g.poll(*this); }
    void look() { move(open); }
    void wakes() { g.woke(); look(); }
    void asks(std::vector<uint64_t> after = {}) {       // "will sleep"; the programs answer after so many ms
        ref++; began = now; went = 0; mine = false; programs = after; log[0] = 0;
        unsigned long us = g.late.asked(*this, (void *)ref); if (!us) mine = true;
        limit = now + us / 1000; until = now + 30000;
    }
    void pass(unsigned ms) {
        for (; ms--; now++) {
            if (due && now >= due) { due = 0; g.late.answer(*this); }
            if (!began && !ref) continue;
            bool all = mine;
            for (uint64_t &p : programs) if (p) { if (now >= began + p) { p = 0; if (!mine) until = limit; } else all = false; }
            if (!went && (all || now >= until)) { went = now; for (uint64_t &p : programs) if (p) { dropped++; p = 0; } }
        }
    }
    int waited() { pass(40000); assert(went); return (int)(went - began); }        // ms, and what it answered is in `answers`
    bool once() { return answers[ref] == 1; }
};
static void waits() {
#define T(ms) do { int is = m.waited(); if (is != (ms)) { printf("line %d: waited %d ms, not %d\n", __LINE__, is, (int)(ms)); fflush(stdout); assert(0); } } while (0)
    { Mac m; m.start(); m.move(0); m.asks(); T(3500); assert(m.once()); m.wakes(); m.asks(); T(3500); assert(m.once()); }             // closed; and asleep again after a wake under the lid
    { Mac m; m.start(); m.asks(); T(0); assert(m.answers.empty() && !m.due); }                                                        // from the menu, open
    { Mac m; m.start(); m.move(0); m.move(1); m.asks(); T(0); assert(m.answers.empty()); }                                            // open again
    { Mac m; m.open = 0; m.start(); m.asks(); T(0); }                                                                                 // a switch that always says closed
    { Mac m; m.start(); m.ext = true; m.move(0); m.asks(); T(0); m.ext = false; m.asks(); T(3500); }                                  // another screen in use, and unplugged
    { Mac m; m.start(); m.ext = true; m.move(0); m.asks(); m.ext = false; T(0); }                                                     // unplugged just after: nothing waits any more
    { Mac m; m.start(); m.move(0); m.asks(); m.pass(1000); m.ext = true; T(3500); assert(m.once()); }                                 // plugged in meanwhile: not sooner, it would show the desktop
    // macOS asks later, as it does for some 16 s after a wake: the display is dark since the closing, only the rest of the time is waited
    for (unsigned n : {1u, 1000u, 3400u, 3499u}) { Mac m; m.start(); m.move(0); m.pass(n); m.look(); m.asks(); T(3500 - (int)n); assert(m.once()); }
    for (unsigned n : {3500u, 3501u, 16000u}) { Mac m; m.start(); m.move(0); for (unsigned i = 0; i < n / 500; i++) { m.pass(500); m.look(); } m.pass(n % 500); m.asks(); T(0); assert(m.answers.empty() && !m.due); }
    // but not where the display was lit under the lid, by a key or since another screen was in use, nor what was before a wake
    { Mac m; m.start(); m.move(0); m.pass(16000); m.power = 4; m.look(); m.asks(); T(3500); }
    { Mac m; m.start(); m.move(0); m.pass(16000); m.power = 4; m.look(); m.pass(5000); m.power = 1; m.look(); m.pass(500); m.asks(); T(3000); }
    { Mac m; m.start(); m.move(0); m.pass(70000); m.look(); m.power = 4; m.log[0] = 0; m.look(); assert(!strcmp(m.log, "D")); m.asks(); T(3500); }        // lit and sent dark again between two looks
    { Mac m; m.start(); m.ext = true; m.move(0); m.pass(16000); m.look(); m.ext = false; m.asks(); T(3500); }                                              // unplugged, and asked before anybody looked
    { Mac m; m.start(); m.ext = true; m.power = 1; m.move(0); m.pass(16000); m.look(); m.ext = false; m.asks(); T(3500); }
    { Mac m; m.start(); m.move(0); m.pass(16000); m.wakes(); m.pass(1000); m.look(); m.asks(); T(2500); }
    { Mac m; m.start(); m.move(0); m.pass(16000); m.move(1); m.pass(200); m.move(0); m.asks(); T(3500); }
    // opened meanwhile: answered then, after the root domain knows of the user, and the timer doesn't answer again
    { Mac m; m.start(); m.move(0); m.asks(); m.pass(1000); m.move(1); assert(!strcmp(m.log, "OAL")); T(1000); assert(m.once()); }
    // closed twice: the second question has all its time, though the first one's timer is still to come
    { Mac m; m.start(); m.move(0); m.asks(); m.pass(1000); m.move(1); m.pass(500); m.move(0); m.asks(); T(3500); assert(m.once() && m.answers[m.ref - 1] == 1); }
    { Mac m; m.start(); m.move(0); m.asks(); m.pass(1000); m.move(1); m.move(0); T(1000); assert(m.once()); }
    // opened between the question and the timer, on another thread, which found nothing to answer yet
    { Mac m; m.start(); m.move(0); m.meanwhile = [&] { m.move(1); }; m.asks(); T(0); assert(m.once()); }
    // the root domain doesn't take the answer (no memory): again and again until it does, also the one of the opened lid
    for (int n = 1; n < 20; n++) { Mac m; m.start(); m.move(0); m.asks(); m.refuse = n; T(3500 + 100 * n); assert(m.once()); }
    { Mac m; m.start(); m.move(0); m.asks(); m.pass(1000); m.refuse = 2; m.move(1); T(1200); assert(m.once()); }
    // the next question while one is open, taken or not: the new one counts
    for (int n = 0; n < 2; n++) { Mac m; m.start(); m.move(0); m.asks(); m.pass(1000); m.refuse = n; m.asks(); T(2500); assert(m.once() && m.answers[m.ref - 1] == 1 - n); }
    { Mac m; m.start(false); m.move(0); m.asks(); T(0); assert(m.answers.empty() && !m.due); }                                                                             // no timer: never
    { Mac m; m.wait = 0; m.start(); m.move(0); m.asks(); T(0); assert(m.answers.empty() && !m.due); } { Mac m; m.wait = 1200; m.start(); m.move(0); m.asks(); T(1200); }    // anlid_wait
    { Mac m; m.wait = 4000000000u; m.start(); m.move(0); m.asks(); T(15000); assert(m.once()); }
    // empty: a sleep the root domain orders itself waits under the lid, not with it open
    { Mac m; m.start(); m.empty = true; m.asks(); T(0); m.move(0); m.asks(); T(3500); }
    { Mac m; m.arg = 0; m.start(); m.move(0); m.asks(); T(3500); }                                                                    // doesn't sleep by its lid, but by the clock
    { Mac m; m.start(); m.g.late.lid(true); assert(!m.g.late.asked(m, nullptr)); }                                                    // no number to answer with
    // the programs: side by side with them, and none is dropped for our sake
    { Mac m; m.start(); m.move(0); m.asks({200, 2400}); T(3500); assert(!m.dropped); }
    { Mac m; m.start(); m.move(0); m.asks({200, 2400, 8000}); T(8000); assert(!m.dropped && m.once()); }
    { Mac m; m.start(); m.move(0); m.asks({200, 29000}); T(29000); assert(!m.dropped); }
#undef T
}
// The same with real threads: the lid flutters, the timer comes when it likes, the root domain refuses now and then. Each question
// that was not let go at once is answered, once.
static void threads() {
    struct H {
        LateAnswer late; std::atomic<int> got[2001] = {}; std::atomic<unsigned> n{0}; std::atomic<uint64_t> ms{1}; uint64_t clock() { return ms++; } std::atomic<bool> end{false};
        bool external() { return false; } void bootArg(const char *, uint32_t *) {} void later(unsigned) {}
        bool acknowledge(void *r) { if (++n % 7 == 0) return false; got[(uintptr_t)r]++; return true; }
    } h; h.late.begin(h, true); h.late.lid(true);
    std::thread lid([&] { for (bool c = false; !h.end; c = !c) { h.late.dark(h, c, false); h.late.lid(c); if (!c) h.late.answer(h); } });
    std::thread timer([&] { while (!h.end) { std::this_thread::yield(); h.late.answer(h); } });
    for (uintptr_t i = 1; i <= 2000;) { if (!h.late.asked(h, (void *)i)) { assert(!h.got[i]); continue; } while (!h.got[i]) std::this_thread::yield(); i++; }
    h.end = true; lid.join(); timer.join();
    for (int i = 1; i <= 2000; i++) assert(h.got[i] == 1);
}

struct Edid {
    uint8_t b[256] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0}; size_t length = 128;
    void sum() { for (int k = 0; k < 256; k += 128) { b[k + 127] = 0; for (int i = 0; i < 127; i++) b[k + 127] -= b[k + i]; } }
    Edid(int w, int h) { b[18] = 1; b[19] = 4; b[20] = 0xa5; b[21] = (uint8_t)w; b[22] = (uint8_t)h; sum(); }
    // an extension with these data blocks after a sound block that has HDMI's number inside, at a place where it says nothing
    Edid &cta(std::initializer_list<int> blocks) {
        uint8_t *x = b + 128; int n = 4; length = 256; b[126] = 1; x[0] = 2; x[1] = 3;
        for (int v : {0x25, 0x63, 0x03, 0x0c, 0x00, 0x07}) x[n++] = (uint8_t)v;
        for (int v : blocks) x[n++] = (uint8_t)v;
        x[2] = (uint8_t)n; sum(); return *this;
    }
    bool external() const { return edid_external(b, length); }
};
// a laptop with these screens, its lid closed for ten minutes: is its panel dark, and its session locked?
static bool dark(std::initializer_list<Screen> s) {
    Lid l; LidGlue g; g.begin(l); l.run(g, 1, 5); l.ext = other_screen(s.begin(), (int)s.size()); l.run(g, 0, 600); return l.dark;
}
static void screens() {
    Edid panel(34, 19), big(41, 23), monitor(60, 34), portable(34, 19), projector(0, 0), shape(79, 0), limit(30, 40), below(30, 39);
    assert(!panel.external() && !big.external() && !below.external() && limit.external() && monitor.external());
    assert(!projector.external() && !shape.external() && !Edid(0, 90).external());
    assert(!edid_external(nullptr, 0) && !edid_external(monitor.b, 127));
    { Edid e = monitor; e.b[30]++; assert(!e.external()); }                                 // misread
    { Edid e = monitor; e.b[0] = 1; e.sum(); assert(!e.external()); }
    assert(Edid(0, 0).cta({0x65, 0x03, 0x0c, 0x00, 0x10, 0x00}).external());                // a small or sizeless screen over HDMI
    assert(!Edid(34, 19).cta({0xe3, 0x05, 0x80, 0x00}).external());                         // a panel with colours and HDR in its extension
    assert(!Edid(34, 19).cta({0x65, 0x1a, 0x00, 0x00, 0x03, 0x0c}).external());             // another maker's block
    for (int k = 0; k < 3; k++) { int n[3] = {0x03, 0x0c, 0x00}; n[k]++; assert(!Edid(34, 19).cta({0x65, n[0], n[1], n[2], 0x10, 0x00}).external()); }
    assert(!Edid(34, 19).cta({0x23, 0x03, 0x0c, 0x00}).external());                         // sound formats, no maker's block
    assert(!Edid(34, 19).cta({0x62, 0x03, 0x0c}).external());                               // too short for the number
    { Edid e = Edid(0, 0).cta({0x65, 0x03, 0x0c, 0x00, 0x10, 0x00}); e.b[200]++; assert(!e.external()); e.b[200]--; e.length = 128; assert(!e.external()); }
    { Edid e = Edid(0, 0).cta({0x65, 0x03, 0x0c, 0x00, 0x10, 0x00}); e.b[128] = 0x70; e.sum(); assert(!e.external()); }
    { Edid e = Edid(0, 0).cta({0x65, 0x03, 0x0c, 0x00}); assert(!e.external()); }           // cut off by the end of the blocks
    { Edid e = Edid(0, 0).cta({0x65, 0x03, 0x0c, 0x00, 0x10, 0x00}); e.b[130] = 200; e.sum(); assert(!e.external()); }

    // builtIn, firmware, external, unplug: these drivers all report a pulled monitor (none does yet, see below). NVClean calls no screen built in; AnathemaFB all on the panel's chip; the firmware's has no EDID.
    Screen intelPanel = {true, false, panel.external(), true}, intelMonitor = {true, false, monitor.external(), true};
    Screen nvPanel = {false, false, panel.external(), true}, nvMonitor = {false, false, monitor.external(), true}, nvUnknown = {false, false, false, true};
    Screen firmware = {false, true, false, true}, firmwareMonitor = {false, true, monitor.external(), true};
    assert(dark({}) && dark({intelPanel}) && dark({firmware}));
    assert(dark({nvPanel}));                            // the panel on the NVIDIA chip, alone or switched there beside an Intel one
    assert(dark({nvUnknown}));                          // the same without an EDID
    assert(!dark({nvMonitor}));                         // only the monitor in use, whichever chip the panel hangs on
    assert(!dark({nvPanel, nvMonitor}) && !dark({nvMonitor, nvPanel}) && !dark({intelPanel, nvMonitor}));
    assert(!dark({intelPanel, intelMonitor}) && !dark({firmware, nvMonitor}));
    assert(dark({nvPanel, nvPanel}) && dark({intelPanel, nvPanel}));    // two panels, or two chips that show the same one
    assert(dark({nvPanel, {false, false, portable.external(), true}}));       // could be a second panel
    assert(dark({intelMonitor}) && dark({firmwareMonitor}) && dark({nvPanel, firmwareMonitor}));    // may be on the panel too
    // A driver that says nothing of a pulled monitor: it would count as in use for ever, so the lid counts, as if there were none.
    Screen mute = {false, false, monitor.external(), false};
    assert(monitor_seen(100, 100) && monitor_seen(100, 108) && !monitor_seen(100, 109));        // the driver stopped looking
    assert(!monitor_seen(0, 3) && !monitor_seen(101, 100) && !monitor_seen(~0ull, 100));
    assert(!dark({{false, false, monitor.external(), true}}));      // AnathemaFB with the panel's pipe off: the monitor alone
    assert(dark({mute}) && dark({nvPanel, mute}) && dark({intelPanel, mute}) && !dark({mute, nvMonitor}));
}
int main() { battery(); lid(); atOnce(); waits(); threads(); bag(); screens(); puts("laptop_glue: ok"); }
