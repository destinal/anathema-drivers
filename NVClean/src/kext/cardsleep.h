// cardsleep.h: the card over a system sleep. The order only, no IOKit, so that tools/sleepcheck.cpp can run it on the host.
// Never run on a real card. SPDX-License-Identifier: MIT
//
// nvc_sleep=1: stopped before, started as at boot afterwards. Everything in video memory and every channel is gone then. That is
// enough for a picture the processor draws and for nothing else, so whoever draws on the card must not be there (sleepAllowed).
// nvc_sleep=2: NVIDIA's own way, which keeps them (keeps(); src/nvos/pm.c has its order).
#pragma once
#include <stdint.h>

struct SleepFacts {
    bool asked;             // nvc_sleep=1 or 2
    bool drawsOnCard;       // the desktop is offered to the card, or was asked for by hand
    bool tests;             // nvc_gputest, nvc_gsponly: their own work on the card
    bool keeps = false;     // nvc_sleep=2
};
static inline bool sleepAllowed(const SleepFacts &f) { return f.asked && (f.keeps || !f.drawsOnCard) && !f.tests; }

// What macOS's power value asks of one framebuffer: 0 the system sleeps, 2 the display is on, 1 everything between. 1 after a sleep is a wake in the
// background (powerd's dark wake), in which no screen may be lit; 2 follows when somebody is there.
// resting: this framebuffer was told to sleep; dark: the card is in such a wake.
struct PowerWord { bool sleeps, wakes, dark, lights; };
static inline PowerWord powerWord(uintptr_t value, bool resting, bool dark)
{
    PowerWord w = { !value && !resting, value && resting, false, false };
    w.dark = w.wakes && value == 1;
    w.lights = value > 1 && (w.wakes || dark);
    return w;
}
// Without RM's memory nobody waits for the card: it stays stopped through a background wake and is started once, for the display.
static inline bool startsCard(const PowerWord &w, bool keeps) { return w.lights || (w.dark && keeps); }

// kCardFailed: it answers but did not start. Nothing runs on it, so it is tried again, by later() and at every further wake.
enum CardState { kCardAwake, kCardResting, kCardAway, kCardFailed, kCardLost };
enum { kWakeTries = 2, kWakeAnswerMs = 2000, kWakeKeptMs = 5000, kLaterTries = 10, kLaterMs = 5000, kLaterMaxMs = 60000 };

// Io:
//   bool keeps()           nvc_sleep=2: rest() and again() take the place of the next four and of displayOn
//   void rest()            whatever fails, nothing reaches the card afterwards
//   bool again(bool there) false: the card is lost, and everybody who waits for it has been told
//   bool lit()             the card is started and, unless keeps(), its display lit (waits for a start that is under way)
//   void hold(), release() nobody of the kernel's draws on the screen in between
//   void displayOff()      the head and the surface; needs the running card
//   void cardStop()        resource manager and GSP, then the interrupt; also after a failed displayOn
//   bool answers()         the card is on the bus and is the one it was
//   bool cardStart()       as at boot; false: undone by itself
//   bool displayOn()       a new surface, lit; false: undone by itself
//   bool mayRetry()        false once the start's time limit has passed: the thread's work may still be on the card
//   void redraw()          the family reads mode and surface again and WindowServer draws anew
//   void away()            said once: the card does not answer; up() may be called again when it does
//   void failed()          said at every failure: the card did not start; somebody calls later() from now on
//   void lost()            said once, when the screen stays dark for good
//   void ms(unsigned)      waits
template <class Io> struct CardSleep {
    CardState state = kCardAwake;
    unsigned tried = 0;             // by later(), since the last wake

    // true: the card was stopped
    bool down(Io &io)
    {
        if (state != kCardAwake || !io.lit()) return false;
        io.hold();
        if (io.keeps()) io.rest();
        else {
            io.displayOff();
            io.cardStop();
        }
        state = kCardResting;
        return true;
    }

    // Somebody else's question to the card (plugWatch: is there a monitor?). One that is stopped, away or lost is not asked: false.
    template <class Ask> bool asks(Ask ask) const { return state == kCardAwake && ask(); }

    // plugWatch's round. Lighting a monitor and telling macOS of it are one, with the gate held that a sleep holds from one end to the
    // other: a sleep takes the surface away, and a wake shows a new one, which tell() must not undo. true: one was lit.
    // Watch: bool look(), bool gated(what), bool leaving(), bool light(), void tell()
    template <class Watch> bool monitors(Watch &w) const
    {
        if (!asks([&w] { return w.look(); })) return false;
        return w.gated([this, &w] {
            if (w.leaving() || !asks([&w] { return w.light(); })) return false;
            w.tell();
            return true;
        });
    }

    // Programs wait inside the driver for this one, some perhaps with the gate that a later try would need: it is decided now.
    bool upKept(Io &io)
    {
        unsigned waited = 0;
        bool there;
        while (!(there = io.answers()) && waited < kWakeKeptMs) { io.ms(50); waited += 50; }
        const bool ok = io.again(there);
        state = ok ? kCardAwake : kCardLost;
        if (ok) io.release();
        else io.lost();
        return ok;
    }

    // true: the display is lit again. again: a try of later(), not a wake
    bool up(Io &io, bool again = false)
    {
        if (state != kCardResting && state != kCardAway && state != kCardFailed) return false;
        if (io.keeps()) return upKept(io);
        if (!again) tried = 0;
        for (unsigned i = 0; i < kWakeTries; i++) {
            unsigned waited = 0;
            while (!io.answers() && waited < kWakeAnswerMs) { io.ms(50); waited += 50; }
            if (waited >= kWakeAnswerMs) {          // nothing is written to a card that is not there
                if (i) break;                       // it went away under a start: not at once again
                const bool said = state == kCardAway;
                state = kCardAway;                  // nothing runs on it, so it can be started whenever it comes back
                if (!said) io.away();
                return false;
            }
            if (io.cardStart()) {
                if (io.displayOn()) {
                    state = kCardAwake;
                    io.redraw();                    // before the release: the console goes to the new surface with it
                    io.release();
                    return true;
                }
                if (!io.mayRetry()) break;
                io.cardStop();
            } else if (!io.mayRetry()) break;
        }
        // no release: nothing may draw where no surface is
        if (io.mayRetry()) { state = kCardFailed; io.failed(); return false; }
        state = kCardLost;      // for good: later sleeps do nothing with the card, and the machine still sleeps and wakes
        Io::drop();
        io.lost();
        return false;
    }

    // The driver is stopped, perhaps while the machine sleeps or after a wake that failed: no start comes that takes what was kept for it,
    // and a sleep or a wake that macOS still announces does nothing with the card
    void end() { state = kCardLost; Io::drop(); }

    // ms until later() is to be called again; 0: not any more
    unsigned pause() const
    {
        if (state == kCardAway) return 1000;
        if (state != kCardFailed || tried >= kLaterTries) return 0;
        const unsigned ms = (unsigned)kLaterMs << tried;
        return ms < (unsigned)kLaterMaxMs ? ms : (unsigned)kLaterMaxMs;
    }

    // A dark screen is not left alone: the card that was away is started when it answers, the one that failed after a while, 10 times in
    // 7 minutes. After that a sleep and a wake (the power button) begin anew. Not while the machine sleeps. Returns pause().
    unsigned later(Io &io, bool asleep)
    {
        if (!asleep && (state == kCardFailed ? tried < kLaterTries : state == kCardAway && io.answers())) {
            tried++;
            up(io, true);
        }
        return pause();
    }
};
