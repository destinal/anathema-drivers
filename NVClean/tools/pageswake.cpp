// pageswake.cpp, part of pagescheck: the wake of src/kext/cardsleep.h over pagescheck.c's starts, in fb.cpp's order, so that a start without memory is
// seen to its end: tried again a counted number of times, then given up with the card stopped. SPDX-License-Identifier: MIT
#include "../src/kext/cardsleep.h"
extern "C" { int pc_start(void); void pc_stop(void); void nvc_pages_keep(int on); void nvc_pages_hold(int on); void pc_bad(const char *what); int pc_wake(void (*pause)(unsigned tried), unsigned *ms, int *starts); int pc_part(char what); void pc_anew(void); }
#define CHECK(c) do { if (!(c)) pc_bad(#c); } while (0)

struct Io {
    bool started = true, shown = true, held = false, forGood = false;
    int starts = 0, failedSaid = 0;
    bool lit() { return started && shown; }
    void hold() { CHECK(!held); held = true; }
    void release() { CHECK(held && shown); held = false; }
    void displayOff() { nvc_pages_keep(1); shown = false; }
    static void drop() { nvc_pages_keep(0); nvc_pages_hold(0); }
    void cardStop() { CHECK(started && !shown); pc_stop(); started = false; }
    bool answers() { return true; }
    bool cardStart() { CHECK(held && !started); starts++; return started = pc_start(); }
    bool displayOn() { CHECK(started); nvc_pages_keep(0); return shown = true; }
    bool mayRetry() { return !forGood; }
    void redraw() {}
    void away() { CHECK(false); }
    void failed() { CHECK(held && !started && !shown); failedSaid++; }
    void lost() { CHECK(forGood); }
    void ms(unsigned) {}
    bool keeps() { return false; }
    void rest() {}
    bool again(bool) { return false; }
};
static CardSleep<Io> s;
static Io io;

// Parts of it: 'd' going to sleep, 'u' the wake with its two tries, 'e' the driver is stopped, 'l' a wake whose start hangs for good
int pc_part(char what)
{
    if (what == 'd') return s.down(io);
    if (what == 'e') { s.end(); return 1; }
    io.forGood = what == 'l';
    const bool ok = s.up(io);
    io.forGood = false;
    return ok;
}
void pc_anew(void) { s = CardSleep<Io>(); io = Io(); }

// One sleep and its wake with every later try (fb.cpp comeBack); pause() runs before each. 1: lit; 0: given up, the card stopped and the screen held
int pc_wake(void (*pause)(unsigned tried), unsigned *ms, int *starts)
{
    *ms = 0; io.starts = io.failedSaid = 0;
    if (s.state == kCardAwake) CHECK(s.down(io)); else CHECK(!s.down(io));
    bool ok = s.up(io);
    for (unsigned p = s.pause(), n = 0; p; p = s.later(io, false)) {
        if (++n > 1000) { CHECK(!"it never ends"); break; }
        *ms += p; if (pause) pause(s.tried);
    }
    ok = s.state == kCardAwake;
    CHECK(ok ? io.started && io.shown && !io.held : s.state == kCardFailed && !io.started && io.held && io.failedSaid);
    *starts = io.starts;
    return ok;
}
