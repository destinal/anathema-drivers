// Which USB controllers may end a sleep, and what their PCI power register says for it. No IOKit and no ACPICA in here:
// tests/usb_wake_test.cpp.
//
// On a Mac a USB key or mouse wakes the machine. macOS 27.3's driver prepares the device and its port for it (remote wake-up
// on, port in U3) and puts the controller into D3, but turns the controller's wake signal (PME) on only for a controller with
// the property "built-in" or "sleep-power-state", and it never calls setDeviceWakeEnable: the event is the platform's to turn
// on. So for the length of one sleep we do both, for controllers whose firmware declares a wake event for S3 (_PRW), and put
// everything back afterwards. The properties aren't set: what else macOS does with them nobody has looked at.
#pragma once
#include <stdint.h>

enum { kPMEStatus = 0x8000, kPMEEnable = 0x0100, kPMStateMask = 3 };     // PCI power management control and status register

// `Config`: unsigned read(unsigned reg, unsigned width), void write(unsigned reg, unsigned value, unsigned width)
// The register's place in the PCI function's space, 0: none.
template <class Config> unsigned pmRegister(Config &pci) {
    if (pci.read(0, 16) == 0xffff || !(pci.read(6, 16) & 0x10)) return 0;        // not there, or without a list
    unsigned at = pci.read(0x34, 8) & 0xfc;
    for (int n = 0; n < 48 && at >= 0x40; n++, at = pci.read(at + 1, 8) & 0xfc)
        if (pci.read(at, 8) == 1) return at + 4;
    return 0;
}

enum UsbWake { kWakeArmed, kWakeNoPower, kWakeNotFromHere, kWakeStuck, kWakeRefused };
inline const char *usbWakeText(UsbWake w) {
    switch (w) {
    case kWakeArmed: return "armed for this sleep";
    case kWakeNoPower: return "has no PCI power management";
    case kWakeNotFromHere: return "can't signal from the state its driver left it in";
    case kWakeStuck: return "reports a wake without an end";
    case kWakeRefused: return "doesn't take the order";
    }
    return "";
}

// One controller for one sleep. disarm() gives the enable bit back as arm() found it.
struct UsbWakeArm {
    unsigned reg = 0, before = 0;
    template <class Config> UsbWake arm(Config &pci) {
        reg = 0;
        unsigned at = pmRegister(pci);
        if (!at) return kWakeNoPower;
        unsigned now = pci.read(at, 16), keep = now & ~(unsigned)kPMEStatus, state = now & kPMStateMask;
        // bits 11 to 15 of the capabilities: PME from D0, D1, D2, D3 with power, D3 without. S3 takes the main power away
        // from some controllers in D3, and the board then needs the last one; which of the two it is, only firmware knows
        unsigned can = pci.read(at - 2, 16) >> 11 & 0x1f;
        if (!(can & (state == 3 ? 0x18 : 1u << state))) return kWakeNotFromHere;
        pci.write(at, keep | kPMEStatus, 16);           // an old report would end the sleep at once; writing 1 clears it
        if (pci.read(at, 16) & kPMEStatus) return kWakeStuck;
        pci.write(at, keep | kPMEEnable, 16);
        unsigned after = pci.read(at, 16);
        if (!(after & kPMEEnable) || (after & kPMStateMask) != state) { pci.write(at, keep, 16); return kWakeRefused; }
        reg = at; before = keep & kPMEEnable;
        return kWakeArmed;
    }
    template <class Config> bool reported(Config &pci) const {
        if (!reg) return false;
        unsigned v = pci.read(reg, 16);
        return v != 0xffff && (v & kPMEStatus);
    }
    // the state stays what it is now: firmware may have put the controller into D0 on the way up
    // false: it can't be reached yet (behind a bridge that isn't set up again), to be called once more
    template <class Config> bool disarm(Config &pci) {
        if (!reg) return true;
        unsigned v = pci.read(reg, 16);
        if (v == 0xffff) return false;
        pci.write(reg, (v & ~(unsigned)kPMEEnable) | before | kPMEStatus, 16);
        reg = 0;
        return true;
    }
};

// Another function on the same event, with its wake signal left on by firmware though nobody asked for it: once we turn the
// event on for a USB controller it would end sleeps it never ended before. Off for that sleep.
struct HushedWake {
    unsigned reg = 0;
    template <class Config> void hush(Config &pci) {
        unsigned at = pmRegister(pci), v = at ? pci.read(at, 16) : 0;
        if (!(v & kPMEEnable) || v == 0xffff) return;
        pci.write(at, v & ~(unsigned)(kPMEEnable | kPMEStatus), 16);
        reg = at;
    }
    template <class Config> void giveBack(Config &pci) {
        if (!reg) return;
        unsigned v = pci.read(reg, 16);
        if (v != 0xffff) pci.write(reg, (v & ~(unsigned)kPMEStatus) | kPMEEnable, 16);
        reg = 0;
    }
};

// Boards exist whose USB controllers report a wake as soon as the machine sleeps. Three sleeps in a row that such a report
// ended at once: that controller is left alone until the next start. The limit is short on purpose: with 5 s somebody trying
// the keyboard three times lost it (seen in the VM).
struct EarlyWakes {
    enum { kSoon = 2, kMost = 3 };
    int early = 0;
    bool given = false;         // given up
    // after a sleep for which it was armed; true: the moment to give up
    bool ended(bool byIt, long seconds) {
        if (!byIt || seconds < 0 || seconds > kSoon) { early = 0; return false; }
        if (given || ++early < kMost) return false;
        return given = true;
    }
};
