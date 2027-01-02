// The lid opened again while the PC was already going to sleep because of it. No IOKit in here: tests/lid_opened_test.cpp.
#pragma once

// From the kernel's "tasks suspend" to S3 it takes a second or more in which the root domain no longer turns back. A lid
// opened in there has used up its event, so nothing would end the sleep: an open laptop, dark until a key is pressed.
struct LidOpened {
    bool refused = false;           // the try before this one; a real sleep clears it
    // Asked last, after _PTS. true: stay awake. Mac: byLid() whether the lid is why it sleeps, lids(), and
    // open(i): 1 open, 0 closed, -1 no usable answer.
    // All lids have to be open: some boards list one that isn't there. And never twice in a row: an embedded controller that
    // is off by now reads as all ones = open, and a closed laptop has to sleep, at the latest at the second try.
    template <class Mac> bool stay(Mac &mac) {
        if (refused || !mac.byLid()) return false;
        const unsigned n = mac.lids();
        for (unsigned i = 0; i < n; i++)
            if (mac.open(i) != 1) return false;
        return refused = n != 0;
    }
    void slept() { refused = false; }
};
