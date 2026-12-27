// What AnathemaPlatform does by itself with a closed lid and an empty battery. No IOKit in here: test_policy.cpp runs it on the host.
#pragma once
#include <stdint.h>

// ---- lid: when a closed one sends the screen dark. Whether the PC sleeps as well is LidGlue's business (laptop_glue.h).
enum LidAction { kLidNothing, kLidDark, kLidLight };
struct LidPolicy {
    enum { kAskAgainAfter = 60, kMostAsks = 3, kSettles = 8 };
    int closed = -1;            // not read yet
    int asks = 0;               // times since the lid closed that the screen was, or could have been, sent dark; 0 = it was closed at the start
    uint64_t last = 0;          // when, in seconds
    uint64_t opened = 0;        // when, 0: long ago

    // Just opened: WindowServer may turn the display off once more half a second later, by a timer from before the sleep,
    // and whoever opened the lid would look at a black screen.
    bool settling(uint64_t seconds) const { return opened && seconds - opened <= kSettles; }

    // lit: the screen is on. external: there is another display than the laptop's own.
    LidAction step(bool nowClosed, bool lit, bool external, uint64_t seconds) {
        int before = closed;
        closed = nowClosed;
        if (!nowClosed) {
            if (before == 1) { opened = seconds; return kLidLight; }
            return settling(seconds) && !lit ? kLidLight : kLidNothing;
        }
        // Closed when the driver started: in a dock, or a switch that always says closed. Leave the screen alone.
        if (before == -1) return kLidNothing;
        if (before == 0) {
            asks = 1; last = seconds;
            return external ? kLidNothing : kLidDark;
        }
        // A key or the pad touched by the lid lights the screen, and nothing would darken it: the installation turns the
        // idle timer off; or the other display was unplugged. Not for ever, since somebody may be using a display that
        // macOS does not know of.
        if (!asks || asks >= kMostAsks || !lit || external || seconds - last < kAskAgainAfter) return kLidNothing;
        asks++; last = seconds;
        return kLidDark;
    }
    // The PC slept with the lid closed and is awake again: the screen may light for that, and is darkened anew.
    void woke(uint64_t seconds) { if (closed == 1 && asks) { asks = 1; last = seconds; } }
};

// ---- battery. macOS warns of a low one and leaves the rest to an Apple controller no PC has: it would run until the
// power fails. `empty` is the moment to shut down in order.
struct EmptyPolicy {
    enum { kEmptyPercent = 3, kCriticalPercent = 7, kJump = 15, kReadings = 3, kSeconds = 20, kSecondsAfterJump = 120 };
    int last = -1;              // percent at the last reading worth believing
    bool jumped = false;        // fell to that at once, or was the first: doubtful until a reading confirms it
    int low = 0;                // empty readings in a row
    uint64_t since = 0, need = 0;       // when they began, and how long they have to last
    bool empty = false;

    // critical: the firmware's own word for it, believed only of a battery that is low anyway.
    // otherCharge: the highest charge of any other battery, -1 without one: many laptops empty one after the other.
    bool step(bool discharging, bool online, bool critical, int percent, uint32_t millivolt, int otherCharge, uint64_t seconds) {
        if (!millivolt) { low = 0; return empty = false; }      // not a reading: `last` stays
        if (last < 0 || last - percent > kJump) jumped = true;
        else if (percent > kEmptyPercent) jumped = false;
        last = percent;
        bool now = discharging && !online && otherCharge <= kEmptyPercent
                && (percent <= kEmptyPercent || (critical && percent <= kCriticalPercent));
        if (!now) { low = 0; return empty = false; }
        // From much more to nothing within one reading, or empty at the first one: a controller that answers zeros looks
        // the same, and somebody who has just switched on needs time to connect the charger.
        if (!low) { since = seconds; need = jumped ? kSecondsAfterJump : kSeconds; }
        if (low < kReadings) low++;         // firmware events can bring many readings at once: they do not count as time
        return empty = low >= kReadings && seconds - since >= need;
    }
    void unknown() { *this = EmptyPolicy(); }     // no battery, no reading, or asleep since
};

// A lid macOS was told is closed and that puts nothing to sleep: a driver or a program holds it back. Said once a closing,
// where it has slept before too: macOS's own log names nobody.
struct StillAwakePolicy {
    enum { kAfter = 60 };       // s; programs and drivers have 30 to answer in
    bool closed = false, said = false;
    uint64_t since = 0;
    void told(bool isClosed, uint64_t seconds) { closed = isClosed; said = false; since = seconds; }
    bool step(uint64_t seconds) {
        if (!closed || said || seconds - since < kAfter) return false;
        return said = true;
    }
};

// The firmware's screen isn't a built-in one to IOGraphics, which therefore calls the laptop a desktop PC (IOFramebuffer.cpp,
// kIOPMSetDesktopMode). With the charger in, the root domain then doesn't sleep on a closed lid. While it is closed that word is
// taken back, again after each wake, where IOGraphics repeats it; the opened lid gives it back.
struct DesktopModePolicy {
    enum Say { kNothing, kLaptop, kDesktop };
    enum { kAgain = 10 };       // s; something else may hold the lid back for hours
    bool ours = false;
    uint64_t last = 0;
    // told: the root domain knows of a closed lid. sleeps: it says that this puts the PC to sleep.
    Say step(bool told, bool sleeps, bool firmwareOnly, uint64_t seconds) {
        if (!told) {
            if (!ours) return kNothing;
            ours = false;
            return kDesktop;
        }
        if (sleeps || !firmwareOnly || (ours && seconds - last < kAgain)) return kNothing;
        ours = true; last = seconds;
        return kLaptop;
    }
};
