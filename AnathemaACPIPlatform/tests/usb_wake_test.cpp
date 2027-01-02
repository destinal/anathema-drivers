// g++ -std=gnu++17 -Wall -o t usb_wake_test.cpp && ./t
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../usb_wake.h"

struct Chip {
    uint8_t space[256];
    bool there = true, stuck = false, fixed = false, d3loses = false;
    unsigned writes = 0;
    Chip(unsigned pmc = 0xc802, unsigned pmcsr = 0x000b) {
        memset(space, 0, sizeof(space));
        put(0, 0x8086); put(6, 0x10); space[0x34] = 0x70; space[0x70] = 5; space[0x71] = 0x50; space[0x50] = 1;
        put(0x52, pmc); put(0x54, pmcsr);
    }
    void put(unsigned at, unsigned v) { space[at] = v; space[at + 1] = v >> 8; }
    unsigned read(unsigned reg, unsigned width) {
        if (!there) return width == 8 ? 0xff : 0xffff;
        unsigned v = width == 8 ? space[reg] : space[reg] | space[reg + 1] << 8;
        return reg == 0x54 && stuck ? v | 0x8000 : v;
    }
    void write(unsigned reg, unsigned v, unsigned width) {
        assert(reg == 0x54 && width == 16); writes++;
        unsigned old = space[0x54] | space[0x55] << 8;
        if (fixed) v &= ~0x100u;
        if (d3loses && (v & 0x100)) v &= ~3u;
        put(0x54, (v & 0x0103) | (old & 8) | (old & ~v & 0x8000));
    }
    unsigned pm() { return read(0x54, 16); }
};

int main() {
    {   // the ordinary sleep: on, a key, off; the D state is the driver's all the time
        Chip c; UsbWakeArm a;
        assert(a.arm(c) == kWakeArmed && c.pm() == 0x010b && !a.reported(c));
        c.put(0x54, 0x810b); assert(a.reported(c));
        a.disarm(c); assert(c.pm() == 0x000b && !a.reg && !a.reported(c));
        unsigned n = c.writes; a.disarm(c); assert(c.writes == n);
    }
    { Chip c(0xc802, 0x800b); UsbWakeArm a; assert(a.arm(c) == kWakeArmed && c.pm() == 0x010b); }      // an old report goes
    {   // firmware took it to D0 on the way up: not back into D3
        Chip c; UsbWakeArm a; a.arm(c); c.put(0x54, 0x8108); a.disarm(c); assert(c.pm() == 0x0008);
    }
    { Chip c(0xc802, 0x010b); UsbWakeArm a; assert(a.arm(c) == kWakeArmed); a.disarm(c); assert(c.pm() == 0x010b); }   // its driver's own
    { Chip c; c.stuck = true; UsbWakeArm a; assert(a.arm(c) == kWakeStuck && !a.reg && !(c.pm() & 0x100) && !a.reported(c)); }
    { Chip c; c.fixed = true; UsbWakeArm a; assert(a.arm(c) == kWakeRefused && !a.reg); }
    { Chip c; c.d3loses = true; UsbWakeArm a; assert(a.arm(c) == kWakeRefused && !a.reg && !(c.pm() & 0x100)); }
    // which states it can report from
    { Chip c(0x0002); UsbWakeArm a; assert(a.arm(c) == kWakeNotFromHere && !c.writes); }
    { Chip c(0x0802); UsbWakeArm a; assert(a.arm(c) == kWakeNotFromHere && !c.writes); }                  // D0 only, it is in D3
    { Chip c(0x0802, 8); UsbWakeArm a; assert(a.arm(c) == kWakeArmed && c.pm() == 0x0108); }
    { Chip c(0x4002); UsbWakeArm a; assert(a.arm(c) == kWakeArmed); }
    { Chip c(0x8002); UsbWakeArm a; assert(a.arm(c) == kWakeArmed); }
    { Chip c(0xc002, 8); UsbWakeArm a; assert(a.arm(c) == kWakeNotFromHere); }
    // not there, no list, no entry, a list in a circle
    { Chip c; c.there = false; UsbWakeArm a; assert(a.arm(c) == kWakeNoPower && !c.writes); }
    { Chip c; c.put(6, 0); UsbWakeArm a; assert(a.arm(c) == kWakeNoPower); }
    { Chip c; c.space[0x50] = 9; UsbWakeArm a; assert(a.arm(c) == kWakeNoPower); }
    { Chip c; c.space[0x50] = 9; c.space[0x51] = 0x70; UsbWakeArm a; assert(a.arm(c) == kWakeNoPower); }
    { Chip c; UsbWakeArm a; a.arm(c); c.there = false; unsigned n = c.writes; assert(!a.reported(c)); assert(!a.disarm(c) && c.writes == n && a.reg);     // behind a bridge still down: once more later
      c.there = true; assert(a.disarm(c) && !a.reg && c.pm() == 0x000b && a.disarm(c)); }
    { Chip c; UsbWakeArm a; a.arm(c); c.put(6, 0); assert(a.arm(c) == kWakeNoPower && !a.reg); }

    { Chip c(0xc802, 0x8103); HushedWake h; h.hush(c); assert(h.reg && !(c.pm() & kPMEEnable) && (c.pm() & 3) == 3);
      h.giveBack(c); assert((c.pm() & 0x103) == 0x103 && !h.reg); }
    { Chip c(0xc802, 0x0003); HushedWake h; unsigned n = c.writes; h.hush(c); h.giveBack(c); assert(!h.reg && c.writes == n); }   // off: stays off
    { Chip c(0xc802, 0x0103); HushedWake h; h.hush(c); c.there = false; unsigned n = c.writes; h.giveBack(c); assert(c.writes == n && !h.reg); }

    { EarlyWakes e; assert(!e.ended(true, 1) && !e.ended(true, 2) && e.ended(true, 2) && e.given && !e.ended(true, 0) && e.given); }
    { EarlyWakes e; assert(!e.ended(true, 1) && !e.ended(true, 1) && !e.ended(true, 3) && !e.ended(true, 1) && !e.ended(true, 1) && !e.given); }
    { EarlyWakes e; assert(!e.ended(true, 1) && !e.ended(true, 1) && !e.ended(false, 1) && !e.ended(true, 1) && !e.given); }
    { EarlyWakes e; for (int i = 0; i < 9; i++) assert(!e.ended(true, -5)); assert(!e.given); }          // the clock was set
    for (int i = 0; i <= kWakeRefused; i++) assert(*usbWakeText((UsbWake)i));
    puts("usb_wake: ok");
}
