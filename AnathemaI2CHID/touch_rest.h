/* A palm or a thumb that lies still on a pad that doesn't tell how large a contact is. macOS takes it for a finger: with a finger moving
 * beside it that is a pinch and no pointer, with two fingers scrolling it is a third finger and no scroll. What other drivers go by:
 *   - libinput 1.28.1, src/evdev-mt-touchpad-gestures.c and -thumb.c: of several contacts one has moved, another hasn't and lies
 *     lower: it is a thumb, unless both came within 100 ms or lie close to a level line (two fingers of one hand);
 *   - OpenBSD wstpad(4), sys/dev/wscons/wstpad.c: contacts that rest in the lower part are left out while others move.
 * So a contact is left out from the moment another one that came more than 100 ms later has moved 4 mm while it did not move 1.5 mm
 * itself. It stays out until it is lifted, or is alone and moves 4 mm, or moves 1.5 mm against the only other one: that is a pinch whose
 * lower finger gives way slowly, and macOS zooms with it. Never while a button is held: a thumb that holds the button
 * belongs to the drag. anx_off=resting leaves the rule out. Written from these descriptions, no code taken. No kernel dependencies: test_touchpad.cpp. */
#pragma once
#include "touchpad.h"

struct RestGuard {
    enum : int32_t { kTogether = 1000 };                                       // 100 us
    enum { kMoved = 400, kStill = 150, kBeside = 4000, kLevel = 700 };          // 0.01 mm
    struct Seen { uint32_t id, since; int32_t x, y; bool out; } seen[Touchpad::kSlots];      // x, y: where it was when a contact last came or went
    unsigned count;
    bool off;

    void take(const Touchpad &p, TouchFrame &f) {
        const int64_t w = (int64_t)p.maxX - p.minX, h = (int64_t)p.maxY - p.minY;
        if (off || w <= 0 || h <= 0) return;
        Seen now[Touchpad::kSlots];
        unsigned at[Touchpad::kSlots], n = 0, old = 0;
        for (unsigned i = 0; i < f.count && i < Touchpad::kSlots; i++) {
            const auto &t = f.finger[i];
            if (t.touch) return;                // a pad that tells sizes: macOS judges by them
            if (!t.tip || t.palm) continue;
            unsigned k = 0;
            while (k < count && seen[k].id != t.id) k++;
            old += k < count;
            now[n] = k < count ? seen[k] : Seen{t.id, f.clock, t.x, t.y, false};
            at[n++] = i;
        }
        const bool others = old != count || old != n;
        int64_t way[Touchpad::kSlots], mx[Touchpad::kSlots], my[Touchpad::kSlots];
        for (unsigned i = 0; i < n; i++) {
            const auto &t = f.finger[at[i]];
            if (others) { now[i].x = t.x; now[i].y = t.y; }
            const int64_t dx = ((int64_t)t.x - now[i].x) * p.width / w, dy = ((int64_t)t.y - now[i].y) * p.height / h;
            mx[i] = dx;
            my[i] = dy;
            way[i] = dx * dx + dy * dy;
        }
        for (unsigned i = 0; i < n; i++) {
            if (now[i].out) {
                const bool against = n == 2 && mx[0] * mx[1] + my[0] * my[1] < 0;
                if ((n == 1 && way[i] >= (int64_t)kMoved * kMoved) || (against && way[i] >= (int64_t)kStill * kStill)) now[i].out = false;
                continue;
            }
            if (f.button || way[i] >= (int64_t)kStill * kStill) continue;
            for (unsigned k = 0; k < n && !now[i].out; k++) {
                if (k == i || way[k] < (int64_t)kMoved * kMoved || (int32_t)(now[k].since - now[i].since) <= kTogether) continue;
                const Seen &a = now[i], &b = now[k];        // where they lay before one moved
                int64_t dx = ((int64_t)a.x - b.x) * p.width / w;
                const int64_t lower = ((int64_t)a.y - b.y) * p.height / h;      // y counts from the back edge
                if (dx < 0) dx = -dx;
                now[i].out = lower > kLevel || (dx > kBeside && lower > -kLevel);
            }
        }
        for (count = 0; count < n; count++) {
            seen[count] = now[count];
            if (seen[count].out) f.finger[at[count]].palm = true;
        }
    }
    void reset() { count = 0; }
};
