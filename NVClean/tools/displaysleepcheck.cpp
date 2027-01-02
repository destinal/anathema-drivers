// displaysleepcheck: src/kext/displaysleep.h with simulated screens. No old picture is ever on a lit head after a display sleep.
// c++ -std=c++17 -Wall -Wextra -Werror tools/displaysleepcheck.cpp -o displaysleepcheck && ./displaysleepcheck      SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string>
#include "../src/kext/displaysleep.h"

static int bad;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); bad = 1; } } while (0)

struct Io {
    bool lit = true, old[2] = { true, true }, rests[2] = {}, silent = false;
    int lights = 0, darks = 0, shownOld = 0;
    std::string did;
    void look() { if (lit) for (bool o : old) shownOld += o; }
    void forget(int n) { old[n] = false; rests[n] = true; did += 'f'; did += char('0' + n); }
    void go(int n) { CHECK(rests[n]); rests[n] = false; did += 'g'; did += char('0' + n); }
    bool dark(bool d)
    {
        if (silent) return false;
        (d ? darks : lights)++;
        lit = !d;
        did += d ? 'D' : 'L';
        if (lit) look();
        return true;
    }
    void draws() { for (bool &o : old) o = true; }              // one more frame on the way, while it sleeps
};

int main()
{
    {
        DisplaySleep d; Io io;                                   // one screen
        io.old[1] = false;
        d.wake(io, 0);                                           // the start
        CHECK(io.did.empty());
        for (int i = 0; i < 3; i++) {
            io.old[0] = true;
            d.sleep(io, 0, 1);
            CHECK(!io.lit);
            io.old[0] = true;
            d.wake(io, 0);
            CHECK(io.lit && !io.shownOld && !io.rests[0] && !d.asleep && !d.dark);
        }
        io.did.clear();
        d.wake(io, 0);                                           // twice
        CHECK(io.did.empty() && io.lights == 3 && io.darks == 3);
        d.sleep(io, 0, 1); d.sleep(io, 0, 1); d.wake(io, 0);     // asked twice, put out once
        CHECK(io.darks == 4 && io.lights == 4);
    }
    {
        DisplaySleep d; Io io;                                   // two
        d.sleep(io, 0, 3);
        CHECK(io.lit && !io.old[0] && io.old[1]);                // the second is still in use
        d.sleep(io, 1, 3);
        CHECK(!io.lit);
        io.draws();
        d.wake(io, 1);
        CHECK(io.lit && !io.shownOld && !io.rests[0] && !io.rests[1]);
        io.old[0] = true;                                        // it is lit, its display still counts as asleep
        d.wake(io, 0);
        CHECK(!io.old[0] && io.lights == 1 && !d.asleep);
    }
    {
        DisplaySleep d; Io io;                                   // the card doesn't answer, or a head stays on
        io.silent = true;
        d.sleep(io, 0, 1);
        CHECK(!d.dark && !io.old[0]);
        io.old[0] = true;
        d.wake(io, 0);
        CHECK(!io.old[0] && !io.rests[0] && !d.asleep);
    }
    {
        DisplaySleep d; Io io;                                   // display sleep, then the machine sleeps
        d.sleep(io, 0, 1);
        d.over(0);
        io.did.clear();
        d.wake(io, 0);
        CHECK(io.did.empty() && !d.dark);
    }
    {
        DisplaySleep d; Io io;                                   // the display comes on in a wake in the background: two screens, both drawn on
        io.lit = false;
        d.lit(io, 3, [&] { io.dark(false); });
        CHECK(io.did == "f0f1Lg0g1" && io.lit && !io.shownOld);
        io.did.clear();
        d.lit(io, 0, [&] { io.dark(true); });                    // the wake in the background itself: nothing to forget
        CHECK(io.did == "D" && !io.lit);
    }
    printf("displaysleep: %s\n", bad ? "FAILED" : "ok");
    return bad;
}
