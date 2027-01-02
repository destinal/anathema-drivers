// typing_watch.h itself on a made-up keyboard service: when it listens, when it must not, and every way the service can go.
// Run it with test_typing_watch.sh [CASE]; MUTANTS=1 takes its rules out one at a time.
#define TEST_NOMEM
#include "../shared/test_iokit.h"
typedef int32_t SInt32; typedef uint64_t AbsoluteTime;
enum { kMillisecondScale = 1000000 };
static const char *gOff = "";
#include "../shared/anx_off.h"
static bool anxOff(const char *name) { return anxOffIn(gOff, name); }
static int wrong, checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("  line %d: %s\n", __LINE__, #c); wrong++; } } while (0)
#define NEVER(c) do { if (c) { printf("  line %d: never: %s\n", __LINE__, #c); fflush(stdout); _exit(3); } } while (0)

// ---- a call that runs later. Who cancels and waits while it holds a lock the call wants stands still: the alarm says so
typedef void *thread_call_param_t;
struct Call { void (*f)(void *, void *); void *p; std::atomic<uint64_t> due; std::mutex runs; };
typedef Call *thread_call_t;
static std::vector<Call *> calls;
static thread_call_t thread_call_allocate(void (*f)(void *, void *), void *p) { if (refused()) return nullptr; Call *c = new Call{f, p}; calls.push_back(c); return c; }
static void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *when) { *when = clockNs + (uint64_t)n * scale; }
static bool thread_call_enter_delayed(thread_call_t c, uint64_t when) { return c->due.exchange(when) != 0; }
static bool thread_call_cancel_wait(thread_call_t c) { const bool w = c->due.exchange(0); std::lock_guard<std::mutex> g(c->runs); return w; }
static bool thread_call_free(thread_call_t c) { NEVER(c->due); for (size_t i = 0; i < calls.size(); i++) if (calls[i] == c) { calls.erase(calls.begin() + i); delete c; return true; } NEVER(true); return false; }
static int ran;
static void runCalls() { for (size_t i = 0; i < calls.size(); i++) { Call *c = calls[i]; std::lock_guard<std::mutex> g(c->runs); uint64_t d = c->due; if (d && d <= clockNs && c->due.compare_exchange_strong(d, 0)) { ran++; c->f(c->p, nullptr); } } }
static void pass(uint32_t ms) { for (uint32_t i = 0; i < ms; i += 50) { clockNs += 50000000ull; runCalls(); } }

// ---- the keyboard's service: who has it open hears every key. The watcher's base too (IOService below), for the calls only this test needs
typedef void (*KeyAction)(OSObject *, OSObject *, void *, OSObject *, IOOptionBits);
struct Event : OSObject { uint32_t type; int32_t page, usage, down; };
struct KeyService : IOService {
    struct Client { IOService *who; KeyAction action; void *context; };
    std::vector<Client> clients; mutable std::recursive_mutex m;
    bool hears = true; int opens = 0, refusals = 0, badCloses = 0; std::function<void()> inOpen;
    bool isOpen(const IOService *by = nullptr) const { std::lock_guard<std::recursive_mutex> g(m); for (auto &c : clients) if (!by || c.who == by) return true; return false; }
    void close(IOService *who, IOOptionBits = 0) { std::lock_guard<std::recursive_mutex> g(m); for (size_t i = 0; i < clients.size(); i++) if (clients[i].who == who) { clients.erase(clients.begin() + i); return; } badCloses++; }
    bool openFor(IOService *who, void *context, KeyAction a) { if (inOpen) inOpen(); if (!hears) { refusals++; return false; } std::lock_guard<std::recursive_mutex> g(m); NEVER(isOpen(who)); NEVER(inactive); opens++; clients.push_back({who, a, context}); return true; }
    virtual KeyService *probe(KeyService *p, SInt32 *) { return p; }
    virtual bool start(KeyService *p) { return IOService::start(p); }
    virtual void stop(KeyService *p) { IOService::stop(p); }
    virtual bool willTerminate(KeyService *p, IOOptionBits o) { return IOService::willTerminate(p, o); }
    void say(uint32_t type, int32_t page, int32_t usage, int32_t down) { auto *e = new Event; e->type = type; e->page = page; e->usage = usage; e->down = down; std::lock_guard<std::recursive_mutex> g(m); for (auto c : clients) if (c.action) c.action(c.who, this, c.context, e, 0); e->release(); }
    void key(int32_t usage, bool down) { say(3, 7, usage, down); }
    void tap(int32_t usage) { key(usage, true); key(usage, false); }
};
bool hid_service_open(IOService *service, IOService *client, IOOptionBits options, void *context, KeyAction action) __asm("__ZN17IOHIDEventService4openEP9IOServicejPvPFvP8OSObjectS4_S2_S4_jE");
bool hid_service_open(IOService *service, IOService *client, IOOptionBits, void *context, KeyAction action) { return static_cast<KeyService *>(service)->openFor(client, context, action); }
uint32_t hid_event_type(OSObject *event) __asm("__ZN10IOHIDEvent7getTypeEv");
uint32_t hid_event_type(OSObject *event) { return static_cast<Event *>(event)->type; }
int32_t hid_event_value(OSObject *event, uint32_t field, IOOptionBits options) __asm("__ZN10IOHIDEvent15getIntegerValueEjj");
int32_t hid_event_value(OSObject *event, uint32_t field, IOOptionBits) { auto *e = static_cast<Event *>(event); return field == 3 << 16 ? e->page : field == (3 << 16) + 1 ? e->usage : field == (3 << 16) + 2 ? e->down : (abort(), 0); }

static OSNumber *const yes = [] { auto *n = new OSNumber; n->v = 1; return n; }();
#define kOSBooleanTrue yes
static uint32_t nowTicks() { return (uint32_t)(mach_absolute_time() / 100000); }
#include "touch_typing.h"
static Typing typing;
#define IOService KeyService
#define TYPING_CLASS Watch
#include WATCH
#undef IOService

static KeyService *keyboard(const char *bus = "PS2", bool builtin = false, unsigned page = 1, unsigned usage = 6) {
    auto *k = new KeyService; if (bus) k->setProperty("Transport", bus); if (builtin) k->setProperty("Built-In", (OSObject *)yes);
    k->setProperty("PrimaryUsagePage", (unsigned long long)page, 32); k->setProperty("PrimaryUsage", (unsigned long long)usage, 32); return k;
}
struct Rig {
    KeyService *k; Watch *w; KeyService hidd; bool up = false, ended = false;
    Rig(KeyService *kb = nullptr) : k(kb ? kb : keyboard()), w(new Watch) { typing = {}; clockNs += 1000000000ull; }
    bool begin() { SInt32 s = 0; return up = w->init() && w->attach(k) && w->probe(k, &s) && w->start(k); }
    void hear(bool on = true) { if (on) { k->openFor(&hidd, nullptr, nullptr); k->opens--; } else k->close(&hidd); }
    bool listens() { return k->isOpen(w); }
    // pulled out: IOKit tells its clients first. Unloaded: only stop comes, and maybe twice
    void end(int how = 0) {
        if (ended) return;
        ended = true;
        if (how == 0) { k->inactive = true; w->willTerminate(k, 0); CHECK(!listens()); }
        if (up) w->stop(k);
        if (how == 2) w->stop(k);
        CHECK(!listens() && !k->badCloses && (!w->look || !w->look->due));
        k->tap(4); pass(40000);
        CHECK(!listens());
        w->detach(k);
    }
    ~Rig() { end(); const int had = ran; w->release(); pass(1000); CHECK(ran == had); k->release(); }
};
static bool types(Rig &r) { typing.span = 0; r.k->tap(4); return typing.active(nowTicks()); }
static void leaks(const char *what, int had) { if (objects != had || locks || calls.size()) { printf("  %s: %d objects, %d locks, %d calls left\n", what, objects - had, (int)locks, (int)calls.size()); wrong++; } }

int main(int argc, char **argv) {
    alarm(60);
    const int had = objects;
    { Rig r; CHECK(r.begin()); pass(5000); CHECK(!r.listens() && !r.k->opens && !types(r));   // no hidd yet: never the first
      r.hear(); pass(11100); CHECK(r.listens() && r.k->opens == 1 && types(r)); pass(100000); CHECK(r.k->opens == 1); } leaks("listening", had);
    { Rig r; r.begin(); pass(4 * 3600 * 1000); const int n = ran; pass(600000); CHECK(ran - n >= 18 && ran - n <= 21); r.hear(); pass(30100); CHECK(r.listens()); } leaks("a hidd that comes late", had);
    { Rig r; r.hear(); r.k->hears = false; r.begin(); pass(60000); CHECK(!r.listens() && r.k->refusals >= 4 && r.k->refusals <= 8); r.k->hears = true; pass(31000); CHECK(r.listens() && types(r)); } leaks("a refused open", had);
    for (int how = 0; how < 3; how++) for (int when = 0; when < 3; when++) {
        Rig r; r.begin(); if (when) r.hear(); if (when == 2) { pass(3100); CHECK(r.listens()); r.k->key(0xe3, true); CHECK(typing.mods); }
        r.end(how); CHECK(!typing.mods); }
    leaks("its end", had);
    // pulled out with Command down, and in again: a new service, a new watcher
    for (int n = 0; n < 50; n++) { Rig r; r.hear(); CHECK(r.begin()); pass(1100); CHECK(r.listens() && types(r)); r.k->key(0xe3, true); CHECK(!types(r)); } leaks("50 times in and out", had);
    // the service goes in the very moment it is opened
    for (int n = 0; n < 200; n++) {
        Rig r; r.hear(); r.begin(); std::atomic<bool> in{false}; r.k->inOpen = [&] { in = true; std::this_thread::sleep_for(std::chrono::microseconds(n)); };
        std::thread t([&] { clockNs += 1000000000ull; runCalls(); }); while (!in) std::this_thread::yield();
        r.w->willTerminate(r.k, 0); CHECK(!r.listens()); t.join(); CHECK(!r.listens()); } leaks("gone while it is opened", had);
    // and just before it looks
    { Rig r; r.hear(); r.begin(); std::atomic<bool> in{false}; std::thread t([&] { beforeLock = [&] { in = true; while (!r.w->over) std::this_thread::yield(); }; clockNs += 1000000000ull; runCalls(); });
      while (!in) std::this_thread::yield(); r.w->willTerminate(r.k, 0); t.join(); CHECK(!r.listens() && !r.k->opens); } leaks("gone just before it is opened", had);
    { Rig r; r.hear(); r.begin(); pass(1100); std::atomic<bool> stop{false};                  // keys on another processor while it ends
      std::thread t([&] { uint32_t x = 1; while (!stop) { x = x * 1664525 + 1013904223; r.k->say(x >> 30, x >> 29 & 7, x >> 8 & 0xff, x & 1); } });
      std::this_thread::sleep_for(std::chrono::milliseconds(20)); r.end(0); stop = true; t.join(); } leaks("ended under keys", had);
    { Rig r; r.hear(); r.begin(); pass(1100); uint32_t x = 7;                                 // odd values
      for (int n = 0; n < 200000; n++) { x = x * 1664525 + 1013904223; const uint32_t v[] = {x >> 9, 0, 0xffffffffu, 0x80000000u, 7, 0xe3, 0x104, 3}; r.k->say(v[x >> 29], (int32_t)v[x >> 26 & 7], (int32_t)v[x >> 23 & 7], (int32_t)v[x >> 20 & 7]); clockNs += x & 0xffff; }
      r.k->say(3, 7, 0xe3, 0); pass(600); CHECK(!typing.active(nowTicks()));
      r.k->say(2, 7, 4, 1); r.k->say(3, 1, 4, 1); r.k->say(3, 7, 0x104, 1); r.k->say(3, 7, -252, 1); r.k->say(3, 7, 0, 1); r.k->say(3, 7, 4, 0); CHECK(!typing.active(nowTicks()));
      for (auto &c : r.k->clients) if (c.action) c.action(c.who, r.k, nullptr, nullptr, 0);
      CHECK(types(r)); } leaks("odd values", had);
    // whose keys count
    struct { const char *bus; bool builtin; unsigned page, usage; bool take; } const who[] = {{"PS2", 0, 1, 6, 1}, {"I2C", 0, 1, 6, 1}, {"SPI", 0, 1, 6, 1}, {"USB", 0, 1, 6, 0}, {"USB", 1, 1, 6, 1},
        {"Bluetooth", 0, 1, 6, 0}, {nullptr, 0, 1, 6, 0}, {nullptr, 1, 1, 6, 1}, {"I2C", 0, 13, 5, 0}, {"PS2", 1, 1, 2, 0}, {"SPI", 0, 12, 1, 0}};
    for (auto &w : who) { Rig r(keyboard(w.bus, w.builtin, w.page, w.usage)); CHECK(r.begin() == w.take); }
    { auto *k = new KeyService; k->setProperty("Transport", (OSObject *)yes); k->setProperty("Built-In", "yes"); k->setProperty("PrimaryUsage", "6"); Rig r(k); CHECK(!r.begin()); }
    gOff = "typing"; { Rig r; CHECK(!r.begin()); } gOff = ""; leaks("whose keys", had);
    // no memory, at every single thing it asks for
    for (int at = 1, n = 0; ; at++) { auto *k = keyboard(); Rig r(k); r.hear(); asked = 0; failAt = at; const bool ok = r.begin(); failAt = 0; n = asked; if (ok) { pass(1100); CHECK(r.listens()); } else CHECK(!r.listens()); r.end(1); if (at > n) { CHECK(ok && at > 3); break; } } leaks("no memory", had);
    printf("typing watch: %d checks, %d wrong\n", checks, wrong);
    return wrong != 0;
}
