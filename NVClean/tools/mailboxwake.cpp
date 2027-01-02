// mailboxwake.cpp, part of mailboxcheck: one sleep and its wake through src/kext/cardsleep.h, as fb.cpp drives it. SPDX-License-Identifier: MIT
#include "../src/kext/cardsleep.h"
extern "C" { void mc_stop(void); int mc_answers(void); int mc_start(void); void mc_away(void); void mc_ms(unsigned); int mc_sleep_wake(void); }
struct Io {
    bool lit() { return true; }
    bool keeps() { return false; }
    void hold() {}
    void release() {}
    void displayOff() {}
    static void drop() {}
    void cardStop() { mc_stop(); }
    bool answers() { return mc_answers(); }
    bool cardStart() { return mc_start(); }
    bool displayOn() { return true; }
    bool mayRetry() { return true; }
    void redraw() {}
    void away() { mc_away(); }
    void failed() {}
    void lost() {}
    void ms(unsigned n) { mc_ms(n); }
    void rest() {}
    bool again(bool) { return false; }
};
int mc_sleep_wake(void)
{
    CardSleep<Io> s;
    Io io;
    if (!s.down(io)) return 0;
    s.up(io);
    for (unsigned n = 0, p = s.pause(); p && n < 100; n++) { mc_ms(p); p = s.later(io, false); }
    return s.state == kCardAwake;
}
