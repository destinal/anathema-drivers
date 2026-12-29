// clang++ -std=c++17 -Wall -Wextra -o /tmp/t idle_sleep_test.cpp && /tmp/t       sleep without S3: what ends it
#include "../idle_sleep.h"
#include <stdio.h>
#include <stdlib.h>
#include <initializer_list>

static int bad, checks;
#define CHECK(x) do { checks++; if (!(x)) { bad++; printf("line %d: %s\n", __LINE__, #x); } } while (0)

struct Fake {                       // what is up from which halt on
    int power = -1, key = -1, button = -1, dev = -1, rtc = -1, aml = -1, halts = 0, keysRead = 0;
    bool up(int at) { return at >= 0 && halts >= at; }
    bool powerButton() { return up(power); }
    bool keyDown() { keysRead++; return up(key); }
    bool sleepButton() { return up(button); }
    bool device() { return up(dev); }
    bool alarm() { return up(rtc); }
    bool look() { return up(aml); }
    void halt() { halts++; if (halts > 1000) { printf("never ends\n"); exit(1); } }
};
static bool keys(std::initializer_list<int> bytes, int status = 1) {
    bool prefix = false, down = false;
    for (int b : bytes) down |= anKeyDown((uint8_t)status, (uint8_t)b, &prefix);
    return down;
}

int main() {
    // S3 has the last word, always; nothing without the boot-arg
    for (uint32_t arg : {0u, 1u, 2u, 9u}) for (int reduced = 0; reduced < 2; reduced++) for (int ports = 0; ports < 2; ports++) for (int low = 0; low < 2; low++) {
        CHECK(anIdleSleeps(arg, true, reduced, ports, low) == (arg == 3 && !reduced && ports));
        CHECK(anIdleSleeps(arg, false, reduced, ports, low) == (arg != 0 && !reduced && ports && (low || arg >= 2)));
    }

    // the keyboard
    CHECK(keys({0x2a}));  CHECK(keys({0x01}));  CHECK(keys({0x39}));
    CHECK(!keys({0xaa}));  CHECK(!keys({0x9c}));  CHECK(!keys({}));            // Return let go: it began the sleep
    CHECK(keys({0xe0, 0x5b}));  CHECK(!keys({0xe0, 0xdb}));                     // Command
    CHECK(keys({0xe0, 0x2a, 0xe0, 0x48}));  CHECK(!keys({0xe0, 0xc8, 0xe0, 0xaa}));     // an arrow with its made-up shift, let go
    CHECK(!keys({0xe0, 0x2a}));  CHECK(!keys({0xe0, 0x36}));
    CHECK(!keys({0x00}));  CHECK(!keys({0xfa, 0xfe}));
    CHECK(!keys({0x08, 0x05, 0x03}, 0x21));                                     // the touchpad
    CHECK(keys({0xe0, 0x9d, 0x2a}));                                            // the prefix lasts one byte
    bool prefix = false;                                                        // the touchpad's byte between the two of a key
    CHECK(!anKeyDown(1, 0xe0, &prefix)); CHECK(!anKeyDown(0x21, 0x10, &prefix)); CHECK(!anKeyDown(1, 0xaa, &prefix)); CHECK(!prefix);

    // what is up already ends it before the first halt; one cause each
    struct { int Fake::*at; AnIdleEnd end; } causes[] = { {&Fake::power, kAnIdlePower}, {&Fake::key, kAnIdleKey}, {&Fake::button, kAnIdleSleepButton},
        {&Fake::dev, kAnIdleDevice}, {&Fake::rtc, kAnIdleAlarm}, {&Fake::aml, kAnIdleLook} };
    for (auto &c : causes) for (int at : {0, 1, 7}) {
        Fake f; f.*c.at = at;
        CHECK(anIdleUntil(f) == c.end); CHECK(f.halts == at);
    }
    // two at once: the person's before the machine's, and never just "ask the AML" when something woke it
    for (unsigned i = 0; i < 6; i++) for (unsigned j = i + 1; j < 6; j++) {
        Fake f; f.*causes[i].at = f.*causes[j].at = 2;
        CHECK(anIdleUntil(f) == causes[i].end);
    }

    // a controller that stops answering neither opens the lid nor closes it; one that answers is believed
    for (int before = 0; before < 2; before++) {
        CHECK(anIdleLidClosed(false, 0, before) == before); CHECK(anIdleLidClosed(false, 1, before) == before);
        CHECK(anIdleLidClosed(true, 0, before)); CHECK(!anIdleLidClosed(true, 1, before)); CHECK(!anIdleLidClosed(true, 0xffffffff, before));
        CHECK(anIdleVerdict(kAnIdleLook, false, before, anIdleLidClosed(false, 0, before), false) == kAnIdleStay);
    }

    // after it
    for (int was = 0; was < 2; was++) for (int now = 0; now < 2; now++) for (int lid = 0; lid < 2; lid++) {
        bool opened = was && !now;
        for (AnIdleEnd e : {kAnIdleKey, kAnIdlePower, kAnIdleSleepButton}) CHECK(anIdleVerdict(e, lid, was, now, false) == kAnIdleUser);
        CHECK(anIdleVerdict(kAnIdleAlarm, lid, was, now, false) == (opened ? kAnIdleUser : kAnIdleTimer));
        CHECK(anIdleVerdict(kAnIdleLook, lid, was, now, false) == (opened ? kAnIdleUser : kAnIdleStay));
        CHECK(anIdleVerdict(kAnIdleOn, lid, was, now, false) == (opened ? kAnIdleUser : kAnIdleStay));
        CHECK(anIdleVerdict(kAnIdleDevice, lid, was, now, false) == (opened || !lid ? kAnIdleUser : kAnIdleStay));
    }
    // a button the firmware tells of by one of the controller's events
    for (AnIdleEnd e : {kAnIdleOn, kAnIdleLook, kAnIdleDevice, kAnIdleAlarm}) for (bool lid : {false, true}) CHECK(anIdleVerdict(e, lid, true, true, true) == kAnIdleUser);
    CHECK(kAnIdleNewsAfter < kAnIdleLookEvery);
    {   // heat and battery once a minute, whether the controller calls every other second or never
        AnIdleCare calls, quiet;
        int n = 0;
        for (int i = 0; i < 300; i++) n += calls.due(2);
        CHECK(n == 10);
        for (int i = 0; i < 10; i++) CHECK(quiet.due(59));
        CHECK(!quiet.due(58) && quiet.due(1) && !quiet.due(1));
    }

    // too hot or nearly empty: two readings in a row, a minute apart
    auto last = [](AnIdleWatch w, std::initializer_list<int> c, std::initializer_list<int> p, bool closed = true, uint64_t from = 300) {
        AnIdleStop s = kAnIdleNoStop;
        auto b = p.begin();
        for (int t : c) { s = w.step(from, closed, t, *b++); from += 60; }
        return s;
    };
    AnIdleWatch w = {70, 10};
    CHECK(last(w, {70, 70}, {-1, -1}) == kAnIdleHot); CHECK(last(w, {69, 69, 69}, {-1, -1, -1}) == kAnIdleNoStop);
    CHECK(last(w, {90}, {-1}) == kAnIdleNoStop); CHECK(last(w, {90, 40, 90}, {-1, -1, -1}) == kAnIdleNoStop); CHECK(last(w, {90, -1, 90}, {-1, -1, -1}) == kAnIdleNoStop);
    CHECK(last(w, {125, 125}, {-1, -1}) == kAnIdleHot); CHECK(last(w, {126, 126}, {-1, -1}) == kAnIdleNoStop);
    CHECK(last(w, {90, 90, 90}, {-1, -1, -1}, false) == kAnIdleNoStop);                     // open: it can lose the heat, and somebody may be there
    CHECK(last(w, {90, 90}, {-1, -1}, true, 239) == kAnIdleNoStop); CHECK(last(w, {90, 90, 90}, {-1, -1, -1}, true, 240) == kAnIdleHot);
    CHECK(last({0, 10}, {90, 90}, {-1, -1}) == kAnIdleNoStop); CHECK(last({0, 10}, {-1, -1}, {-1, -1}) == kAnIdleNoStop);
    CHECK(last(w, {30, 30}, {10, 10}, false, 60) == kAnIdleEmpty); CHECK(last(w, {30, 30}, {11, 11}) == kAnIdleNoStop); CHECK(last(w, {30, 30}, {0, 0}) == kAnIdleEmpty);
    CHECK(last(w, {30, 30, 30}, {10, 11, 10}) == kAnIdleNoStop); CHECK(last(w, {30, 30}, {-1, -1}) == kAnIdleNoStop); CHECK(last({70, 0}, {30, 30}, {0, 0}) == kAnIdleNoStop);
    {   // the clock: exact over many halts, whatever part of a second the RTC cuts off
        const uint64_t S = 1000000000ull, day0 = 1800000000ull * S;
        uint64_t out = 0;
        AnIdleClock c = {};
        CHECK(!c.end(5 * S, 100, &out));                                    // no sleep yet
        c.begin(day0 + 900000000, 50 * S, 1799999999);                      // the RTC is behind by nearly two seconds
        for (int i = 0; i < 480; i++) c.halted(60 * S + 7, 0);              // 8 hours; the kernel's own clock ran for 3 s
        CHECK(c.end(53 * S, 1799999999 + 28803, &out)); CHECK(out == day0 + 900000000 + 28803 * S + 480 * 7);
        CHECK(!c.end(53 * S, 1799999999 + 28803, &out));                    // once
        for (long off : {-33L, -32L, -30L, 0L, 30L, 32L, 33L}) { c.begin(day0, 0, 1000); c.halted(30000 * S, 0); CHECK(c.end(0, 31000 + off, &out) == (off >= -32 && off <= 32)); }
        for (long off : {-3L, -2L, 2L, 3L}) { c.begin(day0, 0, 1000); c.halted(20 * S, 0); CHECK(c.end(0, 1020 + off, &out) == (off >= -2 && off <= 2)); CHECK(!c.good); }
        c.begin(day0, 0, 1000); c.halted(5 * S, 6 * S); CHECK(c.lost == 0);         // the kernel's clock was not put back
        c.begin(day0, 9 * S, 1000); CHECK(!c.end(8 * S, 1000, &out));
        c.begin(day0, 0, 1000); c.halted(S, 0); CHECK(!c.end(0, 999, &out));       // the RTC was set back
        c.begin(day0, 0, 1000); c.halted(S, 0); c.begin(day0, 0, 1000); CHECK(c.end(0, 1000, &out)); CHECK(out == day0);
    }
    printf("idle sleep: %d checks, %d bad\n", checks, bad);
    return bad != 0;
}
