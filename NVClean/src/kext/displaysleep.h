// displaysleep.h: a display that sleeps while the card is awake. The order only, no IOKit, so that tools/displaysleepcheck.cpp can
// run it on the host. SPDX-License-Identifier: MIT
//
// The card's memory keeps the last picture, and a head that is lit again shows it until WindowServer has drawn, which it does in
// one go after every wake. So no head is lit on a picture from before. The heads go off together, once all displays sleep.
#pragma once
#include <stdint.h>

// Io:
//   void forget(int n)     screen n: the first surface is the shown one and black, no older frame waits for it
//   void go(int n)         its frames are shown again
//   bool dark(bool)        every head off, or lit again; false: not done
struct DisplaySleep {
    uint32_t asleep = 0;        // bit n: screen n's display sleeps
    bool dark = false;

    // all: the screens macOS has opened
    template <class Io> void sleep(Io &io, int n, uint32_t all)
    {
        asleep |= 1u << n;
        io.forget(n);           // first: it may stay lit, for another screen or because the card didn't do it
        io.go(n);
        if (!dark && (asleep & all) == all) dark = io.dark(true);
    }
    // 2 comes at every start and may come twice: then nothing is old
    template <class Io> void wake(Io &io, int n)
    {
        if (!(asleep & 1u << n)) return;
        // dark heads are lit together, so what the others hold goes as well
        const uint32_t those = dark ? asleep : 1u << n;
        for (int i = 0; i < 32; i++) if (those & 1u << i) io.forget(i);
        if (dark) io.dark(false);
        dark = false;
        for (int i = 0; i < 32; i++) if (those & 1u << i) io.go(i);
        asleep &= ~(1u << n);
    }
    // The display comes on in a wake in the background, in which the heads stayed dark: light() lights them all. What was drawn in it is old
    template <class Io, class Light> void lit(Io &io, uint32_t those, Light light)
    {
        for (int i = 0; i < 32; i++) if (those & 1u << i) io.forget(i);
        light();
        for (int i = 0; i < 32; i++) if (those & 1u << i) io.go(i);
    }
    // the machine slept in between: the wake lights the heads itself
    void over(int n) { asleep &= ~(1u << n); dark = false; }
};
