/* While somebody types, their palms brush the touchpad, and macOS makes a click of every short touch: the pointer jumps into another
 * line. macOS has nothing against it that we could find (2027-01-01: short touches all over the pad clicked with and without typing,
 * with Apple's own trackpad driver as with ours). The rule is libinput's "disable while typing" (1.28.1, src/evdev-mt-touchpad.c,
 * tp_keyboard_event and tp_palm_detect_dwt_triggered; its notice is below):
 *   - a touch that begins within 200 ms of a single key, or 500 ms of a key in a run of them, is left out. One that was down before goes on;
 *   - modifiers, Esc, F keys, arrows and the keypad are no typing, and a key pressed with Command, Control or Option is a shortcut;
 *   - a finger that came after the last key and is still there when the time is over counts from then on. Not in libinput: only once
 *     it moved a little or the pad is pressed, for Apple's driver would make a click of a palm that is just leaving.
 * Also not as libinput does it: a key held down counts once. A key whose end got lost would keep the pad dead for good.
 * Nothing here knows which key it was: only when the last one went down. No kernel dependencies: test_touchpad.cpp. */
/*
 * Copyright © 2014-2015 Red Hat, Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#pragma once
#include "touchpad.h"

struct Typing {
    enum : uint32_t { kOnce = 2000, kRun = 5000 };      // 100 us
    enum : uint8_t { kShift = 0x22 };                   // left and right, as bits of E0 to E7
    volatile uint32_t last, span;                       // span 0: nobody typed yet. Written by the keyboard's thread, read by the pad's
    uint8_t mods;

    // a letter, a digit, punctuation, Return, Backspace, Tab, space; 64 is the key beside an ISO keyboard's left shift
    static bool types(uint32_t usage) { return (usage >= 0x04 && usage <= 0x38 && usage != 0x29) || usage == 0x64; }
    void key(uint32_t page, uint32_t usage, bool down, uint32_t now) {
        if (page != 7) return;
        if (usage >= 0xe0 && usage <= 0xe7) {
            const uint8_t bit = (uint8_t)(1u << (usage - 0xe0));
            mods = down ? mods | bit : mods & ~bit;
            return;
        }
        if (!down || !types(usage)) return;
        const bool run = active(now);
        if (!run && mods & ~kShift) return;
        last = now;
        span = run ? kRun : kOnce;
    }
    // After a sleep: Command let go while the keyboard had no power was never told, and would count as held until it is pressed again
    void woke() { mods = 0; }
    // kLate: the pad's thread read its clock just before the key was noted
    enum : uint32_t { kLate = 100 };
    bool active(uint32_t now) const { return span && now - last + kLate < span + kLate; }
    bool before(uint32_t when) const { return (int32_t)(when - last) > 0; }
};

/* One for each pad: marks the fingers that are left out as palms, which TouchTrack doesn't tell */
struct TypingGuard {
    enum { kMoved = 100 };                              // 1 mm in 0.01 mm
    struct Seen { uint32_t id, since; int32_t x, y; bool out; } seen[Touchpad::kSlots];
    unsigned count;

    static bool moved(const Touchpad &p, const Seen &s, int32_t x, int32_t y, int most) {
        const int64_t w = (int64_t)p.maxX - p.minX, h = (int64_t)p.maxY - p.minY;
        if (w <= 0 || h <= 0) return true;
        const int64_t dx = ((int64_t)x - s.x) * p.width / w, dy = ((int64_t)y - s.y) * p.height / h;
        return dx * dx + dy * dy >= (int64_t)most * most;
    }
    void take(const Touchpad &pad, TouchFrame &f, const Typing &typing) {
        Seen now[Touchpad::kSlots];
        unsigned n = 0;
        for (unsigned i = 0; i < f.count && i < Touchpad::kSlots; i++) {
            auto &t = f.finger[i];
            if (!t.tip) continue;
            unsigned k = 0;
            while (k < count && seen[k].id != t.id) k++;
            Seen s = k < count ? seen[k] : Seen{t.id, f.clock, t.x, t.y, typing.active(f.clock)};
            if (s.out && typing.before(s.since) && (f.button || (!typing.active(f.clock) && moved(pad, s, t.x, t.y, kMoved)))) s.out = false;
            if (s.out) t.palm = true;
            now[n++] = s;
        }
        for (count = 0; count < n; count++) seen[count] = now[count];
    }
    bool out() const {
        for (unsigned i = 0; i < count; i++) if (seen[i].out) return true;
        return false;
    }
    void reset() { count = 0; }
};
