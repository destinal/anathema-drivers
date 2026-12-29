// Sleep on a PC without S3: what ends it, and what only interrupts it. No kernel dependencies: tests/idle_sleep_test.cpp.
#pragma once
#include <stdint.h>

/* Boot-arg anacpi_s0: 0 off (the default), 1 on for a PC whose firmware says it idles well (FADT, "low power S0 idle
 * capable"), 2 on for any without S3. Where there is an S3 neither has a say; 3 is for a PC whose
 * S3 does not work (one that wakes by itself at once): it sleeps this way in spite of it. */
static inline bool anIdleSleeps(uint32_t arg, bool hasS3, bool reduced, bool ports, bool lowPowerIdle) {
    return arg && (!hasS3 || arg == 3) && !reduced && ports && (lowPowerIdle || arg >= 2);
}

enum AnIdleEnd {
    kAnIdleOn,              // nothing for us
    kAnIdleKey, kAnIdlePower, kAnIdleSleepButton, kAnIdleAlarm,
    kAnIdleDevice,          // the GPE of a device that may wake the PC
    kAnIdleLook,            // time to ask the firmware's AML: the embedded controller has news, or it is a while ago
};

/* A byte of the PS/2 controller (scan code set 1). A key that goes down wakes; one let go doesn't, it may be the one
 * that began the sleep. `prefix` keeps an 0xE0 or 0xE1 for the next byte. */
static inline bool anKeyDown(uint8_t status, uint8_t byte, bool *prefix) {
    if (status & 0x20) return false;                                    // the touchpad's
    if (byte == 0xe0 || byte == 0xe1) { *prefix = true; return false; }
    bool extended = *prefix;
    *prefix = false;
    if (byte & 0x80) return false;                                      // let go, and the answers 0xFA, 0xFE, 0xAA
    if (extended && (byte == 0x2a || byte == 0x36)) return false;       // a shift the keyboard makes up around some keys
    return byte != 0;
}

/* One look at the machine, with interrupts off. HW: keyDown(), powerButton(), sleepButton(), device(), alarm(), look(). */
template <class HW> static AnIdleEnd anIdleLook(HW &hw) {
    if (hw.powerButton()) return kAnIdlePower;
    if (hw.keyDown()) return kAnIdleKey;
    if (hw.sleepButton()) return kAnIdleSleepButton;
    if (hw.device()) return kAnIdleDevice;
    if (hw.alarm()) return kAnIdleAlarm;
    if (hw.look()) return kAnIdleLook;
    return kAnIdleOn;
}

/* Look first and halt then: what came while macOS went to sleep raises no interrupt any more. */
template <class HW> static AnIdleEnd anIdleUntil(HW &hw) {
    for (;;) {
        AnIdleEnd end = anIdleLook(hw);
        if (end != kAnIdleOn) return end;
        hw.halt();
    }
}

/* Seconds in the halt before the AML is asked again. A controller's news stay where they are until its driver runs, so
 * they would end every halt at once; the same goes for a lid whose GPE does not clear. */
enum { kAnIdleNewsAfter = 2, kAnIdleLookEvery = 60 };

/* Heat and battery every so many seconds too, however often the controller calls: two readings of the same moment would
 * be one. Seconds of the last halt in, true when it is time. */
struct AnIdleCare {
    uint64_t since = 0;
    bool due(uint64_t seconds) {
        since += seconds;
        if (since < kAnIdleLookEvery - 1) return false;        // the tick isn't exact
        since = 0;
        return true;
    }
};

enum AnIdleVerdict { kAnIdleStay, kAnIdleUser, kAnIdleTimer };

/* What _LID says, or nothing: then the lid is as it was. On many laptops the lid is only in the embedded controller. One
 * that stopped answering while the PC slept in a bag looked like an opened lid, and the PC was awake in there. */
static inline bool anIdleLidClosed(bool says, uint64_t open, bool before) { return says ? !open : before; }

/* The lid: closed at the last look (or when the sleep began), closed now (anIdleLidClosed).
 * `button`: the firmware's method for one of the controller's events said that a power or sleep button was pressed. */
static inline AnIdleVerdict anIdleVerdict(AnIdleEnd end, bool isLid, bool wasClosed, bool closed, bool button) {
    if (button) return kAnIdleUser;
    if (wasClosed && !closed) return kAnIdleUser;                       // opened
    switch (end) {
    case kAnIdleLook: case kAnIdleOn: return kAnIdleStay;
    case kAnIdleDevice: return isLid ? kAnIdleStay : kAnIdleUser;       // closed, or closed once more
    case kAnIdleAlarm: return kAnIdleTimer;
    default: return kAnIdleUser;
    }
}

/* A PC asleep without S3 still makes heat, and a closed one in a bag can't lose it; nor does anybody see its battery run
 * out. At the limits it wakes with its screen off, and macOS shuts it down in order. */
enum AnIdleStop { kAnIdleNoStop, kAnIdleHot, kAnIdleEmpty };
struct AnIdleWatch {
    enum { kSettles = 300, kReadings = 2, kHottest = 125 };
    int hot, low;                   // the limits, degrees and percent; 0: not watched
    int hots = 0, lows = 0;         // readings beyond them in a row
    // celsius and percent: -1 without an answer. percent only while the battery empties. asleep: seconds.
    AnIdleStop step(uint64_t asleep, bool closed, int celsius, int percent) {
        // warm from the work before: that gets less by itself
        bool isHot = hot > 0 && closed && asleep >= kSettles && celsius >= hot && celsius <= kHottest;
        bool isLow = low > 0 && percent >= 0 && percent <= low;
        hots = isHot ? hots + 1 : 0;
        lows = isLow ? lows + 1 : 0;
        return hots >= kReadings ? kAnIdleHot : lows >= kReadings ? kAnIdleEmpty : kAnIdleNoStop;
    }
};

// The time of day through a sleep without S3. After any sleep the kernel sets its clock to what the RTC says, and that
// has whole seconds, as has what macOS writes there: every sleep lost up to a second or two (3 in 8 sleeps in a VM). Here
// the CPU's own clock ran on, so the time is known. The RTC only has to agree on how long it was.
struct AnIdleClock {
    uint64_t wall, start, lost;     // ns; lost: by how much the kernel put its clock back, all halts together
    long rtc;
    bool good;
    void begin(uint64_t w, uint64_t now, long r) { wall = w; start = now; rtc = r; lost = 0; good = true; }
    void halted(uint64_t ended, uint64_t back) { if (ended > back) lost += ended - back; }
    // once for each sleep: the next one to ask gets the RTC
    bool end(uint64_t now, long r, uint64_t *out) {
        if (!good) return false;
        good = false;
        uint64_t ran = now - start + lost, s = ran / 1000000000, said = (uint64_t)(r - rtc), off = s > said ? s - said : said - s;
        if (off > 2 + s / 1000) return false;
        *out = wall + ran;
        return true;
    }
};
