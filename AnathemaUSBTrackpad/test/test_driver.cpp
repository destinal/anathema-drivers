// The driver itself on a made-up IOKit and a made-up USB pad with a made-up format (pad_format_fake.h): what macOS gets, and every
// fault. It proves the transport and the hand-over, nothing about a real pad's reports. Run it with test.sh.
#define TEST_NOMEM
#include "../../shared/test_iokit.h"
#include "../../shared/anx_off.h"
static const char *gOff = "";
static bool anxOff(const char *name) { return anxOffIn(gOff, name); }
#include <algorithm>
#include <chrono>
#include <functional>
#include <math.h>
typedef int32_t SInt32; typedef size_t vm_size_t;
enum { kIOReturnUnderrun = 100, kIOReturnAborted, kIOReturnOverrun, kStalled, kTimeout };
#define OSSwapLittleToHostInt16(x) ((uint16_t)(x))
#define bzero(p, n) memset(p, 0, n)
static int wrong, checks;
#define CHECK(c) do { checks++; if (!(c)) { printf("  line %d: %s\n", __LINE__, #c); wrong++; } } while (0)
#define NEVER(c) do { if (c) { printf("  line %d: never: %s\n", __LINE__, #c); ::abort(); } } while (0)

static bool OSCompareAndSwap(UInt32 a, UInt32 b, volatile UInt32 *p) { return __sync_bool_compare_and_swap(p, a, b); }
// ---- a thread for what may wait
typedef void *thread_call_param_t;
typedef struct Call { void (*f)(void *, void *); void *p; std::atomic<uint64_t> due{0}; std::mutex runs; int busy = 0; bool gone = false; } *thread_call_t;
enum { kMillisecondScale = 1000000 };
static std::vector<Call *> calls; static std::mutex callsLock; static std::atomic<int> inRun;
static thread_local bool inHeard;
// macOS holds the work loop of USB: who waits here for a thread that has a request to make waits for ever
static thread_local int onLoop;
struct Loop { Loop() { onLoop++; } ~Loop() { onLoop--; } };
static thread_call_t thread_call_allocate(void (*f)(void *, void *), void *p) { if (refused()) return nullptr; Call *c = new Call; c->f = f; c->p = p; std::lock_guard<std::mutex> g(callsLock); calls.push_back(c); return c; }
static void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *when) { *when = clockNs + (uint64_t)n * scale; }
static bool thread_call_enter_delayed(thread_call_t c, uint64_t when) { return c->due.exchange(when ? when : 1) != 0; }
static bool thread_call_enter(thread_call_t c) { return c->due.exchange(1) != 0; }
static bool thread_call_cancel(thread_call_t c) { return c->due.exchange(0) != 0; }
static bool thread_call_cancel_wait(thread_call_t c) { NEVER(inHeard); NEVER(onLoop); const bool w = c->due.exchange(0); std::lock_guard<std::mutex> g(c->runs); return w; }
static bool thread_call_free(thread_call_t c) { std::lock_guard<std::mutex> g(callsLock); NEVER(c->due != 0); calls.erase(std::find(calls.begin(), calls.end(), c)); if (c->busy) c->gone = true; else delete c; return true; }
static bool runCalls() {
    std::unique_lock<std::mutex> g(callsLock);
    for (Call *c : calls) {
        uint64_t d = c->due;
        if (!d || d > clockNs) continue;
        std::unique_lock<std::mutex> r(c->runs, std::try_to_lock);
        if (!r.owns_lock() || !c->due.compare_exchange_strong(d, 0)) continue;
        c->busy++;
        g.unlock();
        inRun++; c->f(c->p, nullptr); inRun--;
        r.unlock(); g.lock();
        if (!--c->busy && c->gone) delete c;
        return true;
    }
    return false;
}
// ---- news about sleep
enum { kIOMessageSystemWillSleep = 0x280, kIOMessageSystemHasPoweredOn = 0x300 };
struct IOPowerStateChangeNotification { void *ref; unsigned long returnValue; };
typedef IOReturn (*SleepHandler)(void *, void *, UInt32, IOService *, void *, vm_size_t);
static std::mutex newsLock;
struct IONotifier : OSObject { SleepHandler h; void *t; void remove(); };
static IONotifier *sleepNews;
void IONotifier::remove() { std::lock_guard<std::mutex> g(newsLock); sleepNews = nullptr; release(); }
static IONotifier *registerPrioritySleepWakeInterest(SleepHandler h, void *t) { if (refused()) return nullptr; auto *n = new IONotifier; n->h = h; n->t = t; return sleepNews = n; }
static void news(UInt32 what) { std::lock_guard<std::mutex> g(newsLock); IOPowerStateChangeNotification n = {nullptr, 99}; if (sleepNews) sleepNews->h(sleepNews->t, nullptr, what, nullptr, &n, sizeof n); }

// ---- USB
namespace StandardUSB {
    struct DeviceRequest { uint8_t bmRequestType, bRequest; uint16_t wValue, wIndex, wLength; };
    struct DeviceDescriptor { uint16_t idVendor, idProduct; };
    struct InterfaceDescriptor { uint8_t bInterfaceNumber, bInterfaceClass, bInterfaceSubClass, bInterfaceProtocol; };
    struct Descriptor {}; struct EndpointDescriptor : Descriptor { uint8_t bEndpointAddress, bmAttributes; uint16_t wMaxPacketSize; };
    struct ConfigurationDescriptor { std::vector<EndpointDescriptor> e; };
    static const EndpointDescriptor *getNextEndpointDescriptor(const ConfigurationDescriptor *c, const InterfaceDescriptor *, const Descriptor *d) {
        size_t i = d ? (size_t)((const EndpointDescriptor *)d - c->e.data()) + 1 : 0; return i < c->e.size() ? &c->e[i] : nullptr; }
}
struct IOUSBHostCompletion { void *owner; void (*action)(void *, void *, IOReturn, uint32_t); void *parameter; };
struct IOUSBHostIOSource : OSObject { enum { kAbortAsynchronous = 0, kAbortSynchronous = 1 }; };
struct IOUSBHostPipe : IOUSBHostIOSource {
    std::recursive_mutex gate; IOBufferMemoryDescriptor *into = nullptr; IOUSBHostCompletion *c = nullptr; uint32_t room = 0;
    std::function<void()> during;                   // called in the middle of what the driver's thread waits for
    bool deaf = false;                              // the read that is on its way never ends by itself: only an abort does
    bool stale = false;                             // left behind by who read here before: reads are taken, none is ever found (seen in macOS after unload and load)
    bool halted = false, refusesClear = false, dead = false; int reads = 0, cleared = 0, failIo = 0;
    IOReturn io(IOBufferMemoryDescriptor *b, uint32_t n, IOUSBHostCompletion *done, uint32_t ms) {
        std::lock_guard<std::recursive_mutex> g(gate);
        NEVER(c); NEVER(ms); NEVER(n > b->b.size()); NEVER(n % 64);
        reads++;
        if (dead || halted) return kIOReturnNotResponding;
        if (failIo) { failIo--; return kIOReturnIOError; }
        into = b; room = n; c = done; return 0;
    }
    void end(IOReturn s, uint32_t n) { IOUSBHostCompletion *d = c; if (!d) return; c = nullptr; inHeard = true; d->action(d->owner, d->parameter, s, n); inHeard = false; }
    IOReturn abort(IOOptionBits how, IOReturn with) { NEVER(inHeard); NEVER(how != kAbortSynchronous); std::lock_guard<std::recursive_mutex> g(gate); deaf = false; end(with, 0); return 0; }
    IOReturn clearStall(bool ask) { NEVER(inHeard); if (during) during(); std::lock_guard<std::recursive_mutex> g(gate); cleared++; if (ask && refusesClear) return kStalled; halted = stale = false; return 0; }
    bool say(const std::vector<uint8_t> &r, IOReturn s = 0) {
        std::lock_guard<std::recursive_mutex> g(gate);
        if (!c || deaf || stale) return false;
        const uint32_t n = (uint32_t)std::min<size_t>(r.size(), room);
        if (r.size() > room) s = kIOReturnOverrun;           // as on the wire: more came than was asked for, and the endpoint halts
        std::copy(r.begin(), r.begin() + n, into->b.begin());
        if (s && s != kIOReturnUnderrun) halted = true;
        end(s, n); return true;
    }
};
struct IOUSBHostDevice : OSObject { StandardUSB::DeviceDescriptor d{0x1234, 0x5678}; const StandardUSB::DeviceDescriptor *getDeviceDescriptor() { return &d; } };
struct IOUSBHostInterface : IOService {
    IOUSBHostDevice *dev = new IOUSBHostDevice; StandardUSB::InterfaceDescriptor i{1, 3, 0, 0}; StandardUSB::ConfigurationDescriptor cfg{{{{}, 0x02, 2, 64}, {{}, 0x83, 3, 64}}};
    IOUSBHostPipe *pipe = new IOUSBHostPipe; std::atomic<IOService *> by{nullptr}; int opened = 0, closed = 0;
    uint8_t setting[4] = {0x10, 0x22, 0x33, 0x77}; std::atomic<bool> silent{false}, garbage{false}, shortAnswer{false}, refuses{false}; std::atomic<int> requests{0}, switched{0}, failNext{0}; uint64_t waitedMs = 0;
    ~IOUSBHostInterface() { pipe->release(); dev->release(); }
    std::vector<uint8_t> word; int asked = 0, answered = 0; uint8_t about = 0; int cut = -1;      // word: its report DB, empty: it has none. cut: it stops after so many bytes
    IOReturn itself(const StandardUSB::DeviceRequest &q, uint8_t *b, uint32_t &got) {
        NEVER(q.wIndex != i.bInterfaceNumber || q.wValue >> 8 != 3); asked++; const uint8_t id = (uint8_t)q.wValue;
        if (word.empty()) return kStalled;
        if (q.bmRequestType == 0x21) { NEVER(q.bRequest != 9 || id != 1 || q.wLength != 2 || b[0] != 1); about = b[1]; got = 2; return 0; }
        NEVER(q.bmRequestType != 0xa1 || q.bRequest != 1);
        std::vector<uint8_t> a = word; const size_t n = word.size() - 1; if (id == 1) a = {1, about, 0, (uint8_t)n, (uint8_t)(n >> 8)}; else NEVER(id != 0xdb || about != 0xdb || q.wLength != a.size());
        if (id == 0xdb && cut >= 0 && a.size() > (size_t)cut) a.resize(cut);
        got = (uint32_t)std::min<size_t>(a.size(), q.wLength); memcpy(b, a.data(), got); answered++; return got < q.wLength ? kIOReturnUnderrun : 0;
    }
    bool isFingers() const { return setting[0] & 1; }
    IOUSBHostDevice *getDevice() { return dev; }
    const StandardUSB::InterfaceDescriptor *getInterfaceDescriptor() { return &i; } const StandardUSB::ConfigurationDescriptor *getConfigurationDescriptor() { return &cfg; }
    bool open(IOService *c) { if (refused() || by) return false; by = c; opened++; return true; }
    void close(IOService *c) { NEVER(by != c); NEVER(pipe->c); by = nullptr; closed++; }
    IOUSBHostPipe *copyPipe(uint8_t a) { NEVER(a != 0x83); if (refused()) return nullptr; pipe->retain(); return pipe; }
    IOReturn deviceRequest(const StandardUSB::DeviceRequest &q, void *b, uint32_t &got, uint32_t ms) {
        NEVER(inHeard); NEVER(!by); NEVER(!ms || ms > 1000); got = 0; const bool self = (q.bmRequestType & 0x60) == 0x20; if (!self) requests++; if (pipe->during) pipe->during();
        if (pipe->dead) return kIOReturnNotResponding;
        if (silent) { waitedMs += ms; clockNs += ms * 1000000ull; return kTimeout; }
        if (self) return itself(q, (uint8_t *)b, got);
        if (failNext) { failNext--; return kIOReturnIOError; }
        if (refuses) return kStalled;
        NEVER(q.wIndex != 1 || q.wLength != 4);
        if (q.bmRequestType == 0xc1 && q.bRequest == 7) { memcpy(b, setting, 4); if (garbage) memset(b, 0xee, 4); got = shortAnswer ? 2 : 4; return shortAnswer ? kIOReturnUnderrun : 0; }
        NEVER(q.bmRequestType != 0x41 || q.bRequest != 8);
        memcpy(setting, b, 4); switched++; got = 4; return 0;
    }
};

#ifdef RACES                // the one-byte flags are meant to be read without the lock: only what is wrong beyond them counts
#define volatile _Atomic
#endif
#include "driver.inc"
#undef volatile

struct F { int id, x, y; };
static std::vector<uint8_t> frame(std::vector<F> f, bool button = false) {
    const uint16_t t = (uint16_t)(clockNs / 100000);
    std::vector<uint8_t> r = {0x5a, (uint8_t)f.size(), button, (uint8_t)(t >> 8), (uint8_t)t};
    for (F &a : f) for (int v : {a.id, a.x, a.y}) { r.push_back((uint8_t)(v >> 8)); r.push_back((uint8_t)v); }
    uint8_t s = 0; for (uint8_t b : r) s = (uint8_t)(s + b);
    r.push_back(s); return r;
}
struct Rig {
    IOUSBHostInterface *u = new IOUSBHostInterface; AnathemaUSBTrackpad *d = new AnathemaUSBTrackpad; bool runs = false;
    bool begin() {
        SInt32 score = 0;
        if (!d->init() || !d->attach(u)) return false;
        if (!d->probe(u, &score)) { d->detach(u); return false; }
        runs = d->start(u);
        if (!runs) d->detach(u);
        return runs;
    }
    AnathemaUSBTrackpadDevice *t() { return d->device; }
    void multitouch(bool on) { IOBufferMemoryDescriptor *b = IOBufferMemoryDescriptor::withCapacity(2, 0); b->b = {2, on}; CHECK(!t()->setReport(b, kIOHIDReportTypeFeature, 2)); b->release(); }
    void pass(uint32_t ms) { const uint64_t end = clockNs + ms * 1000000ull; while (clockNs < end) { clockNs += 1000000; runCalls(); } }
    bool say(std::vector<uint8_t> r, IOReturn s = 0) { const bool ok = u->pipe->say(r, s); pass(8); return ok; }
    // what Apple's driver was told last: button, touches
    bool button() { return t()->last.size() > 1 && t()->last[1] & 1; }
    // Apple's driver makes the click from this alone and passes over the button (macOS 27.3 in a VM, both ways round)
    bool pressed() { const auto &o = t()->last; for (size_t i = 12; i + 9 <= o.size(); i += 9) if (o[i + 7] >= 100) return true; return false; }
    int fingers() { return t()->last.size() < 12 ? 0 : ((int)t()->last.size() - 12) / 9; }
    void finish(bool pulled, int stops = 1) {
        if (runs) {
            if (!pulled) { IOService::terminateMarks = true; d->terminate(); IOService::terminateMarks = false; }
            AnathemaUSBTrackpadDevice *dev = t(); dev->retain();
            bool defer = false;
            if (pulled) { u->pipe->dead = true; { Loop l; d->willTerminate(u, 0); } { std::lock_guard<std::recursive_mutex> g(u->pipe->gate); u->pipe->end(kIOReturnNotResponding, 0); } u->inactive = true; { Loop l; d->didTerminate(u, 0, &defer); } while (u->by && runCalls()) {} CHECK(!u->by); }
            dev->stop(d); dev->detach(d);
            const unsigned got = dev->got;
            CHECK(t()->getWorkLoop());         // its own, or macOS can stop it while its own note waits for the loop that is held
            for (int i = 0; i < stops; i++) { Loop l; d->stop(u); }
            CHECK(!u->by && u->opened == u->closed && !u->pipe->c && !sleepNews && calls.empty());
            const int before = u->requests + u->asked; pass(6000); CHECK(u->requests + u->asked == before && dev->got == got && !dev->late);
            dev->release();
            d->detach(u);
        }
        CHECK(!u->by && !u->pipe->c);
        d->release(); u->release(); d = nullptr;
    }
};
static void leaks(const char *what) { if (objects || locks || blocks || !calls.empty()) { printf("  %s: %d objects, %d locks, %d blocks, %zu calls left\n", what, (int)objects, (int)locks, (int)blocks, calls.size()); wrong++; } }
static void part(const char *s) { printf("%s\n", s); }

#ifdef REAL_FORMAT
/* The same with the format of 05ac:0291 (pad_format.h). An identity it uses again after a lift that got lost looks like the same
 * finger: macOS must be told of a lift in between, whatever the cause */
struct Finger { uint8_t id, state; int x, y, touch, across = 0; };
static std::vector<uint8_t> real(std::vector<Finger> f, bool button = false) {
    std::vector<uint8_t> r(38 + 28 * f.size());
    const uint32_t ms = (uint32_t)(clockNs / 1000000);
    r[0] = 2; r[1] = button; r[20] = (uint8_t)(28 * f.size()); r[21] = (uint8_t)(28 * f.size() >> 8); r[22] = (uint8_t)f.size(); r[23] = button;
    for (int i = 0; i < 4; i++) r[12 + i] = (uint8_t)(ms >> 8 * i);
    uint8_t *p = &r[36];
    for (Finger &a : f) { p[0] = a.id; p[1] = a.state; int k = 4; for (int v : {a.x, a.y}) { p[k] = (uint8_t)v; p[k + 1] = (uint8_t)(v >> 8); k += 2; } p[17] = 0x40; const int s = a.across ? a.across : a.touch; p[18] = (uint8_t)a.touch; p[19] = (uint8_t)(a.touch >> 8); p[20] = (uint8_t)s; p[21] = (uint8_t)(s >> 8); p += 28; }
    return r;
}
/* RECORDING=FILE: what a real pad said (a line "seconds ep 83 len N HEX" each), with its own pauses, and what Apple's driver is told at
 * each change of the button. No recording lies here: it is somebody's hand */
static int recording(const char *file) {
    FILE *f = fopen(file, "r"); if (!f) { perror(file); return 1; }
    Rig r; r.u->dev->d = {0x05ac, 0x0291}; r.u->i = {2, 3, 1, 2}; r.u->refuses = true; CHECK(r.begin()); r.multitouch(true);
    static char line[8192]; double was = 0; int n = 0, presses = 0, wrongly = 0, silent = 0, touches = 0, ghosts = 0; bool held = false, on = false, landed = false;
    while (fgets(line, sizeof line, f)) {
        double at; unsigned ep; int len, k; if (sscanf(line, "%lf ep %x len %d %n", &at, &ep, &len, &k) != 3 || ep != 0x83) continue;
        std::vector<uint8_t> v; unsigned b; for (const char *c = line + k; sscanf(c, "%2x", &b) == 1; c += 2) v.push_back((uint8_t)b);
        CHECK((int)v.size() == len && len > 23); if ((int)v.size() != len || len <= 23) break;
        if (was && at > was) r.pass((uint32_t)((at - was) * 1000)); was = at;
        const unsigned got = r.t()->got; CHECK(r.u->pipe->say(v, 0)); r.pass(1); n++;
        const auto &o = r.t()->last; const bool in = v[23] & 1; silent += r.t()->got == got; wrongly += r.button() != in || (r.fingers() && r.pressed() != in);
        const bool any = r.t()->touched();
        if (any && !on) { touches++; landed = false; }
        for (size_t at = 36; at + 28 <= v.size(); at += 28) landed |= v[at + 1] >= 3 && v[at + 1] <= 6;
        ghosts += !any && on && !landed; on = any;
        if (in != held) { held = in; presses += in; printf("  report %d, button %d in: report %d button byte %d state %d, %d touches", n, in, o[0], o[1], o[7], r.fingers());
            for (int i = 0; i < r.fingers(); i++) printf(", id %d state %d size %d %d %d pressure %d", (o[12 + 9 * i + 8] & 15), o[12 + 9 * i + 3] >> 4 & 15, o[12 + 9 * i + 4], o[12 + 9 * i + 5], o[12 + 9 * i + 6], o[12 + 9 * i + 7]); printf("\n"); }
    }
    fclose(f); printf("%d reports, %d presses; button told wrongly %d times, nothing told %d times, refused %d; %d touches told, %d of them by fingers that never landed\n", n, presses, wrongly, silent, (int)r.d->strange, touches, ghosts); CHECK(n && !wrongly && !ghosts); r.finish(false);
    return wrong != 0;
}
int main(int argc, char **argv) {
    loud = argc > 1 && !strcmp(argv[1], "-v");
    clockNs = 5000000000ull;
    if (const char *file = getenv("RECORDING")) return recording(file);
    part("05ac:0291: its fingers, no request at all");
    auto make = [](Rig &r) { r.u->dev->d = {0x05ac, 0x0291}; r.u->i = {2, 3, 1, 2}; r.u->refuses = true; return r.begin(); };
    { Rig r; r.u->dev->d = {0x05ac, 0x0291}; CHECK(!r.begin() && !r.u->opened); r.finish(false); }      // the keyboard's interface
    { Rig r; CHECK(make(r)); CHECK(r.d->size == 512); r.multitouch(true);
      for (int i = 0; i < 30; i++) CHECK(r.say(real({{3, 4, -1000, 3000 - 30 * i, 150}, {4, 4, 900, 3100 - 30 * i, 150}})));
      CHECK(r.fingers() == 2 && r.t()->track.mask == 3); r.say(real({{3, 7, -1000, 2100, 0}, {4, 4, 900, 2200, 150}})); CHECK(r.fingers() >= 1 && r.t()->track.mask == 2);
      r.say(real({{4, 4, 900, 2200, 200}}, true)); CHECK(r.button() && r.pressed()); r.say(real({{4, 0, 900, 2200, 0}})); CHECK(!r.button() && !r.pressed() && !r.t()->touched());
      std::vector<Finger> all; for (uint8_t i = 1; i <= 16; i++) all.push_back({i, 4, -4000 + 500 * i, 3000, 150});
      for (const size_t n : {10, 11, 15, 16}) { r.say(real(std::vector<Finger>(all.begin(), all.begin() + n))); CHECK(r.t()->track.down() && !r.d->strange && r.fingers() == (int)std::min<size_t>(n, 15)); }     // as many as macOS counts
      for (const size_t n : {15, 11, 10}) { r.say(real(std::vector<Finger>(all.begin(), all.begin() + n))); CHECK(__builtin_popcount(r.t()->track.mask) == (int)n); } r.say(real(all)); r.say({2, 0}); r.say({2, 1, 5, 5, 0, 0, 0, 0}); CHECK(r.t()->track.down()); r.say(real({})); CHECK(!r.t()->track.down());
      IOUSBHostInterface *u = r.u; u->retain(); r.finish(false); CHECK(!u->requests); u->release(); }
    part("a pad that says what it is: macOS hears its own numbers, and a finger is where it is");
    {   // made-up numbers, no real pad's: 104 x 75.5 mm, 10 rows of 18, one region
        const std::vector<uint8_t> word = {0xdb, 1, 2, 0, 0xd1, 0x55, 13, 0, 0xd3, 1, 10, 18, 1, 2, 3, 4, 5, 6, 7, 8, 9, 9, 0, 0xd0, 1, 1, 0, 10, 1, 0, 18, 0, 7, 0, 0xa1, 0, 0, 4, 0, 9, 1,
            17, 0, 0xd9, 0xa0, 0x28, 0, 0, 0x7e, 0x1d, 0, 0, 0x08, 0xee, 0x74, 0xff, 0x1e, 0x14, 0xbe, 0x19, 5, 0, 0x7f, 0, 0, 0, 0};
        struct Told { std::vector<uint8_t> db; int x, y, x2, y2, asked; uint64_t ms; bool learned; };
        auto told = [&](std::vector<uint8_t> w, int cut = -1, bool silent = false) { Rig r; r.u->word = w; r.u->cut = cut; r.u->silent = silent; CHECK(make(r)); Told t; t.ms = r.u->waitedMs; r.u->silent = false; r.multitouch(true);
            auto place = [&](int x, int y, int *to) { r.say(real({{3, 4, x, y, 150}})); const auto &o = r.t()->last; CHECK(o.size() == 21); const uint32_t v = o[12] | o[13] << 8 | o[14] << 16 | (uint32_t)o[15] << 24;
                to[0] = (int)(v << 19) >> 19; to[1] = (int)(v << 6) >> 19; };
            int a[2], b[2]; place(-1000, 1000, a); place(3000, 6000, b); uint8_t out[AppleTrackpad::kFeatureMax]; const size_t n = r.t()->mt.feature(0xdb, out); t.db.assign(out, out + n);
            t.x = a[0]; t.y = a[1]; t.x2 = b[0]; t.y2 = b[1]; t.asked = r.u->asked; t.learned = r.t()->mt.learned; r.finish(false); return t; };
        const Told good = told(word), none = told({});
        CHECK(good.learned && good.db == word && good.asked == 3);
        CHECK(good.x == -500 && good.y == 500 - 2500 && good.x2 == 1500 && good.y2 == 3000 - 2500);      // 0.02 mm; macOS adds 50 mm to y
        CHECK(!none.learned && none.asked == 1 && none.db.size() == 74);
        auto near = [](int u, int v) { return u - v <= 100 && v - u <= 100; };      // 2 mm
        printf("  without an answer: 10.0 and 60.0 mm from the front edge are told as %.1f and %.1f\n", none.y * .02 + 50, none.y2 * .02 + 50);
        CHECK(near(none.x, good.x) && near(none.y, good.y) && near(none.x2, good.x2) && near(none.y2, good.y2));
        auto usual = [&](const Told &t) { return !t.learned && t.db == none.db && t.x == none.x && t.y == none.y && t.x2 == none.x2 && t.y2 == none.y2; };
        for (int n = 0; n < (int)word.size(); n++) { CHECK(usual(told(word, n))); auto w = word; w.resize(n); if (n) CHECK(n == (int)word.size() - 7 ? told(w).learned : usual(told(w))); }     // cut off on the way, and short from the start (7F, the last, isn't needed)
        { const Told t = told(word, -1, true); CHECK(usual(t) && t.ms <= 500); }        // it never answers: macOS isn't kept waiting
        { std::vector<uint8_t> w(300, 0xff); CHECK(usual(told(w))); w.assign(300, 0); CHECK(usual(told(w))); }
        struct Odd { int at; std::vector<uint8_t> is; };
        for (const Odd &o : std::vector<Odd>{{0, {0}}, {2, {0, 0}}, {2, {0xff, 0xff}}, {5, {0}}, {10, {0}}, {10, {200}}, {11, {0}}, {11, {255}}, {24, {2}}, {24, {0}}, {26, {1}}, {27, {0}}, {27, {11}}, {30, {0}}, {30, {19}}, {44, {0, 0}}, {44, {0xff, 0xff}}, {44, {0xa0, 0x28, 1}}, {46, {0, 0x80}},
                 {48, {0, 0}}, {48, {0xff, 0x7f}}, {50, {0, 0x80}}, {52, {0, 0}}, {52, {0, 0x80}}, {52, {0xff, 0x7f}}, {54, {0, 0x80}}, {56, {0, 0}}, {56, {0xff, 0xff}}, {58, {0, 0}}, {58, {0xff, 0x7f}}, {43, {0xd3}}}) {
            auto w = word; for (size_t k = 0; k < o.is.size(); k++) w[o.at + k] = o.is[k]; CHECK(usual(told(w))); if (!usual(told(w))) printf("    odd value at %d\n", o.at); }
        { auto w = word; w[10] = w[27] = 3; CHECK(usual(told(w))); w = word; w[11] = w[30] = 3; CHECK(usual(told(w))); }      // a sensor of 3 rows, of 3 columns
        struct Part { int at, n; };     // each part taken out, and each a second time
        for (const Part &o : {Part{2, 4}, Part{6, 15}, Part{21, 11}, Part{32, 9}, Part{41, 19}}) {
            auto w = word; w.erase(w.begin() + o.at, w.begin() + o.at + o.n); CHECK(usual(told(w)));
            w = word; w.insert(w.end(), word.begin() + o.at, word.begin() + o.at + o.n); CHECK(usual(told(w)));
            w = word; w[o.at]++; w.insert(w.begin() + o.at + o.n, 0); CHECK(usual(told(w)));         // a byte too long, a byte too short
            w = word; w[o.at]--; w.erase(w.begin() + o.at + o.n - 1); CHECK(usual(told(w))); }
        srand(7); for (int n = 0; n < 3000; n++) { auto w = word; for (int k = rand() % 4; k >= 0; k--) w[rand() % w.size()] = (uint8_t)rand(); const Told t = told(w); CHECK(usual(t) || (t.learned && t.x == good.x && t.y == good.y && t.db.size() <= 75)); }
        { Rig r; r.u->word = word; int n = 0; r.u->pipe->during = [&] { if (++n == 3) { Loop l; r.d->willTerminate(r.u, 0); r.u->pipe->dead = true; } }; CHECK(!make(r)); r.u->pipe->during = nullptr; r.finish(false); }     // pulled while it speaks
    }
    leaks("its own word");
    part("a finger that only comes near is no touch until it lands, and one that is down stays down");
    for (uint8_t near : {1, 2}) { Rig r; CHECK(make(r)); r.multitouch(true); auto two = [&](uint8_t s, int touch) { return real({{3, s, -1400, 3100, touch}, {4, s, 1390, 3100, touch}}); };
        const unsigned g = r.t()->got;
        for (int i = 0; i < 7; i++) { r.say(two(near, 30)); CHECK(!r.t()->touched()); } r.say(two(7, 0)); r.say(two(0, 0)); CHECK(r.t()->got == g);        // grazed: macOS hears nothing
        r.say(two(near, 40)); r.say(two(3, 90)); CHECK(r.fingers() == 2); const unsigned bare = r.t()->bare;
        for (int i = 0; i < 5; i++) r.say(two(4, 280)); r.say(two(near, 40)); CHECK(r.fingers() == 2 && r.t()->track.mask == 3); r.say(two(4, 280)); CHECK(r.t()->bare == bare);
        r.say(real({{3, 4, -1400, 3100, 280}, {4, 4, 1390, 3100, 280}, {5, near, 0, 4000, 30}})); CHECK(r.fingers() == 2);      // a third one beside them
        r.say(two(5, 40)); r.say(two(6, 20)); CHECK(r.fingers() == 2); r.say(two(7, 0)); CHECK(!r.t()->touched() && r.t()->bare == bare + 1);
        r.say(two(near, 30)); CHECK(!r.t()->touched()); r.say(real({{3, near, -1400, 3100, 40}}, true)); CHECK(r.button() && r.pressed() && r.fingers() == 1); r.say(real({}));      // a press is a press
        r.say(two(4, 280)); r.pass(150); CHECK(!r.t()->touched()); r.say(two(near, 30)); CHECK(!r.t()->touched());     // silence was the lift: the old fingers are not "still down"
        r.finish(false); }
    leaks("near");
    part("macOS hears how much of a finger touches, and that it is leaving: the sizes shrink with it, each finger has its own");
    { Rig r; CHECK(make(r)); r.multitouch(true); auto byte = [&](int finger, int k) { return (int)r.t()->last[12 + 9 * finger + k]; };
      auto one = [&](uint8_t state, int touch, int across) { r.say(real({{3, state, 100, 3100, touch, across}})); };
      one(3, 254, 253); one(4, 246, 275); const int longer = byte(0, 4), shorter = byte(0, 5), size = byte(0, 6);
      CHECK(longer == 47 && shorter == 42 && size == 22 && byte(0, 3) >> 5 == 4);       // the larger axis first, whichever the pad sends first
      one(4, 104, 104); CHECK(byte(0, 4) < longer / 2 && byte(0, 6) < size / 2 && byte(0, 3) >> 5 == 4);
      one(5, 48, 40); CHECK(byte(0, 4) < 10 && byte(0, 6) < 5 && byte(0, 3) >> 5 == 5); one(6, 30, 28); CHECK(byte(0, 3) >> 5 == 6);
      one(5, 1, 1); CHECK(byte(0, 4) >= 1 && byte(0, 5) >= 1);       // never nothing while it touches
      one(4, 65535, 65535); CHECK(byte(0, 4) == 255 && byte(0, 5) == 255 && byte(0, 6) >= 127);     // no wrapping round to a small one
      one(7, 0, 0); CHECK(!r.t()->touched());
      r.say(real({{3, 3, -1400, 3100, 280}, {4, 3, 1390, 3100, 140}})); r.say(real({{3, 4, -1400, 3100, 280}, {4, 5, 1390, 3100, 60}}));
      CHECK(r.fingers() == 2 && byte(0, 4) > 2 * byte(1, 4) && byte(0, 3) >> 5 == 4 && byte(1, 3) >> 5 == 5); r.say(real({})); r.finish(false); }
    part("Command was let go while the machine slept: a letter after it is typing again");
    { Rig r; CHECK(make(r)); typing = {}; typing.key(7, 0xe3, true, nowTicks()); typing.key(7, 4, true, nowTicks()); CHECK(!typing.active(nowTicks()));
      news(kIOMessageSystemWillSleep); typing.key(7, 4, true, nowTicks()); CHECK(!typing.active(nowTicks())); news(kIOMessageSystemHasPoweredOn); r.pass(400);
      typing.key(7, 4, true, nowTicks()); CHECK(typing.active(nowTicks())); typing = {}; r.finish(false); }
    part("a palm while somebody types is no touch, a press is one, and a pad that starts anew forgets it");
    { Rig r; CHECK(make(r)); r.multitouch(true); auto palm = [&](bool b = false) { r.say(real({{5, 4, 100, 1000, 150}}, b)); }; auto key = [] { typing.key(7, 4, true, nowTicks()); typing.key(7, 4, false, nowTicks()); };
      palm(); CHECK(r.fingers() == 1); r.say(real({}));
      key(); r.pass(100); for (int i = 0; i < 9; i++) { palm(); CHECK(!r.t()->track.down()); } palm(true); CHECK(r.fingers() == 1 && r.pressed()); r.say(real({})); r.pass(1000);
      key(); r.pass(100); palm(); CHECK(!r.t()->track.down()); r.say(real({})); r.pass(1000); palm(); CHECK(r.fingers() == 1); key(); palm(); CHECK(r.fingers() == 1); r.say(real({}));
      r.pass(1000); key(); r.pass(100); palm(); CHECK(!r.t()->track.down()); r.pass(1000); palm(); CHECK(r.fingers() == 1);      // silence was the lift: another touch
      r.finish(false); typing = {}; }
    part("reports longer than expected: each read has room for 512 bytes, one too many is an overrun, and the pad goes on");
    for (uint16_t packet : {8, 16, 32, 64}) { Rig r; r.u->cfg.e[1].wMaxPacketSize = packet; CHECK(make(r)); r.multitouch(true); const uint32_t room = r.u->pipe->room;
        CHECK(room >= 512 && room % packet == 0);
        auto one = [&](size_t extra) { std::vector<uint8_t> v = real({{5, 4, 1000, 3000, 150}}); v.resize(v.size() + extra, 0xff); return v; };
        for (size_t extra : {(size_t)1, (size_t)5, (size_t)28, (size_t)512 - 66, (size_t)room - 66}) {
            CHECK(r.say(one(0)) && r.fingers() == 1); const int cleared = r.u->pipe->cleared; const uint32_t errors = r.d->errors;
            CHECK(r.say(one(extra))); CHECK(r.u->pipe->c && r.u->pipe->cleared == cleared && r.d->errors == errors);      // no error, the next read is on its way
            CHECK(r.say(one(0)) && r.fingers() == 1); }
        for (int i = 0; i < 40; i++) {      // again and again: always back by itself
            CHECK(r.say(one(room + 1 - 66 + 600 * (i & 1)))); CHECK(!r.fingers()); r.pass(300); CHECK(r.u->pipe->c && !r.u->pipe->halted); CHECK(r.say(one(0)) && r.fingers() == 1); }
        r.finish(false); } leaks("longer than expected");
    part("the same identity again after a lost lift: silence, late silence, halt, sleep, unplugged");
    for (int how = 0; how < 5; how++) {
        Rig r; CHECK(make(r)); r.multitouch(true); auto one = [&](int x) { return real({{5, 4, x, 3000, 150}}, true); };
        for (int i = 0; i < 10; i++) r.say(one(-3000)); CHECK(r.button() && r.fingers() == 1);
        const unsigned g = r.t()->bare;
        if (how == 0) { r.pass(150); CHECK(!r.button()); }
        if (how == 1) clockNs += 150000000;                 // our thread didn't get to run
        if (how == 2) { r.u->pipe->say({}, kIOReturnIOError); CHECK(!r.button()); r.pass(110); CHECK(r.u->pipe->c); }
        if (how == 3) { news(kIOMessageSystemWillSleep); CHECK(!r.button()); r.pass(3000); news(kIOMessageSystemHasPoweredOn); r.pass(400); CHECK(r.u->pipe->c); }
        if (how == 4) { r.d->willTerminate(r.u, 0); CHECK(!r.button() && !r.t()->touched() && r.t()->bare > g); r.finish(true); continue; }
        CHECK((r.t()->bare > g) == (how != 1)); r.u->pipe->say(one(3000)); CHECK(r.t()->bare > g && r.button() && r.fingers() == 1);
        r.finish(false); }
    leaks("05ac:0291");
    printf("%d checks, %s\n", checks, wrong ? "WRONG" : "ok");
    return wrong != 0;
}
#else
int main(int argc, char **argv) {
    loud = argc > 1 && !strcmp(argv[1], "-v");
    clockNs = 5000000000ull;
    part("anx_off=usbtrackpad leaves the pad to macOS");
    { Rig r; gOff = "ps2,usbtrackpad"; CHECK(!r.begin() && !r.u->opened && !r.d->device); gOff = "ps2"; CHECK(r.begin()); r.finish(false); gOff = ""; }
    part("start, fingers to Apple's driver, unload");
    for (int numbered = 0; numbered < 2; numbered++) {
        fakeNumbered = numbered; fakeTimed = numbered; Rig r; CHECK(r.begin()); CHECK(r.u->isFingers() && r.u->setting[0] == 0x11 && r.u->setting[3] == 0x77); CHECK(r.t()->product == 0x5678);
        r.multitouch(true); auto id = [&](int n) { return numbered ? n : 0; };
        for (int i = 0; i < 20; i++) CHECK(r.say(frame({{id(700), 3000 + i * 20, 3000}, {id(9), 6000 + i * 20, 3000}})));
        CHECK(r.fingers() == 2 && !r.button() && r.t()->track.mask == 3);
        r.say(frame({{id(700), 3400, 3000}, {id(9), 6400, 3000}}, true)); CHECK(r.button() && r.pressed());
        r.say(frame({{id(9), 6400, 3000}})); CHECK(!r.button() && !r.pressed() && r.t()->track.mask == 2);
        r.say(frame({})); CHECK(!r.t()->track.down());
        CHECK(r.u->requests == 2);
        r.finish(false); leaks("unload");
    }
    fakeNumbered = fakeTimed = true;
    part("unloaded by hand it is a mouse again, pulled out it is not asked");
    { Rig r; CHECK(r.begin()); IOUSBHostInterface *u = r.u; u->retain(); r.finish(false); CHECK(!u->isFingers() && u->switched == 2); u->release(); }
    { Rig r; CHECK(r.begin()); r.multitouch(true); r.say(frame({{1, 5000, 3000}}, true)); IOUSBHostInterface *u = r.u; u->retain(); r.finish(true); CHECK(u->requests == 2); u->release(); }
    { Rig r; CHECK(r.begin()); r.finish(true, 2); } leaks("pulled");
    part("loaded again: the reads are found, whatever the last one left behind");
    { Rig r; r.u->pipe->stale = r.u->pipe->halted = true; CHECK(r.begin()); r.multitouch(true); CHECK(r.say(frame({{1, 5000, 3000}}, true)) && r.fingers() == 1 && r.button()); r.finish(false); } leaks("loaded again");
    fakeNoSwitch = true;
    for (int how = 0; how < 3; how++) { Rig r; r.u->refuses = true; CHECK(r.begin()); r.multitouch(true); r.say(frame({{1, 5000, 3000}}, true)); CHECK(r.fingers() == 1 && r.button());
      if (how == 1) { r.u->pipe->say({}, kIOReturnIOError); r.pass(300); CHECK(!r.button() && r.u->pipe->cleared == 2); } if (how == 2) { news(kIOMessageSystemWillSleep); r.pass(500); news(kIOMessageSystemHasPoweredOn); r.pass(500); }
      r.say(frame({{1, 5000, 3000}}, true)); CHECK(r.button()); for (int i = 0; i < 40; i++) r.say({2, 0}); CHECK(!r.button()); r.pass(500); r.say(frame({{1, 5000, 3000}}, true)); CHECK(r.button());
      IOUSBHostInterface *u = r.u; u->retain(); r.finish(how == 1); CHECK(!u->requests); u->release(); }
    fakeNoSwitch = false; leaks("no switch");
    part("another device, another interface, no endpoint: left to Apple's driver");
    { Rig r; r.u->i.bInterfaceNumber = 0; CHECK(!r.begin() && !r.u->opened); r.finish(false); }
    { Rig r; r.u->dev->d.idProduct++; CHECK(!r.begin() && !r.u->opened); r.finish(false); }
    { Rig r; r.u->cfg.e.pop_back(); CHECK(!r.begin() && r.u->opened == 1 && !r.u->by); r.finish(false); leaks("no endpoint"); }
    part("a pad that refuses the switch: its fingers count all the same");
    for (int how = 0; how < 4; how++) {
        Rig r; (how == 0 ? r.u->refuses : how == 1 ? r.u->silent : how == 2 ? r.u->garbage : r.u->shortAnswer) = true;
        CHECK(r.begin() && r.u->waitedMs <= 500); r.multitouch(true); const int q = r.u->requests; r.pass(60000); CHECK(r.u->requests - q > 5 && r.u->requests - q < 40);
        CHECK(r.say(frame({{1, 5000, 3000}}, true)) && r.fingers() == 1 && r.button()); r.pass(100); const int now = r.u->requests; r.pass(20000); CHECK(r.u->requests == now); r.finish(false); leaks("refused");
    }
    { Rig r; r.u->failNext = 2; CHECK(r.begin()); r.pass(1000); CHECK(r.u->isFingers()); r.finish(false); }
    part("without Apple's trackpad driver: a mouse");
    { Rig r; CHECK(r.begin()); int x = 0, y = 0; auto add = [&](std::vector<uint8_t> f) { const unsigned g = r.t()->got; r.say(f); if (r.t()->got != g) { CHECK(r.t()->last.size() == 8 && r.t()->last[0] == 2); x += (int8_t)r.t()->last[2]; y += (int8_t)r.t()->last[3]; } };
      for (int i = 0; i <= 50; i++) add(frame({{1, 3000 + i * 40, 3000 + i * 20}}));
      CHECK(x > 250 && x < 550 && y > 100 && y < 300); const int was = x;
      add(frame({})); add(frame({{2, 9000, 100}})); CHECK(x == was);             // put down elsewhere: no jump
      add(frame({{2, 9000, 100}}, true)); CHECK(r.button()); add(frame({{2, 9000, 100}})); CHECK(!r.button());
      add(frame({{2, 9000, 100}}, true)); r.multitouch(true); r.say(frame({{2, 9000, 100}}, true)); CHECK(r.button() && r.fingers() == 1); r.say(frame({})); CHECK(!r.button());
      r.multitouch(false); add(frame({{3, 100, 100}})); add(frame({{3, 400, 100}})); CHECK(r.t()->last.size() == 8);
      add(frame({{3, 400, 100}}, true)); r.u->pipe->say({}, kIOReturnIOError); r.pass(300); CHECK(!r.button());
      r.finish(false); } leaks("mouse");
    part("a resting finger stays, silence lifts it");
    for (int on = 0; on < 2; on++) { Rig r; CHECK(r.begin()); r.multitouch(on); for (int i = 0; i < 400; i++) r.say(frame({{1, 5000, 3000}}, true)); CHECK(r.button() && r.t()->touched()); r.pass(60); CHECK(r.button());
      r.pass(90); CHECK(!r.button() && !r.t()->touched() && r.fingers() == 0); const unsigned g = r.t()->got; r.pass(5000); CHECK(r.t()->got == g); r.say(frame({{1, 5000, 3000}}, true)); CHECK(r.button());
      r.say(frame({}, true)); CHECK(r.button()); r.pass(200); CHECK(!r.button()); r.finish(false); }
    part("odd reports");
    { Rig r; CHECK(r.begin()); r.multitouch(true); r.say(frame({{1, 5000, 3000}}, true));
      for (int i = 0; i < 10; i++) { r.say({}); r.say({0x5a}); r.say(std::vector<uint8_t>(r.u->pipe->room, 0xff)); r.say(frame({{1, 5000, 3000}}, true), i & 1 ? kIOReturnUnderrun : 0); }
      CHECK(r.button() && r.u->requests == 2 && r.u->pipe->c);
      srand(7); for (int i = 0; i < 20000; i++) { std::vector<uint8_t> v = frame({{rand(), rand(), rand()}, {rand(), rand(), rand()}}, rand() & 1); if (rand() & 1) { v.resize(rand() % (v.size() + 1)); if (rand() & 1) for (uint8_t &b : v) b = (uint8_t)rand(); } r.u->pipe->say(v); if (!(i % 50)) r.pass(1); }
      r.pass(6000); CHECK(r.u->pipe->c && r.say(frame({})) && !r.t()->track.down()); r.finish(false); } leaks("odd");
    part("it resets by itself: switched again, more and more rarely if that doesn't help");
    { Rig r; CHECK(r.begin()); r.multitouch(true); r.say(frame({{1, 5000, 3000}}, true)); r.u->setting[0] &= ~1;
      for (int i = 0; i < 40 && !r.u->isFingers(); i++) r.say({0, 1, 2, 3});
      CHECK(r.u->isFingers() && !r.button() && !r.t()->track.down()); r.say(frame({{1, 5000, 3000}}, true)); CHECK(r.button());
      const int before = r.u->switched; for (int i = 0; i < 7500; i++) r.say({0, 1, 2, 3}); CHECK(r.u->switched - before >= 8 && r.u->switched - before < 25);      // 60 s
      r.say(frame({{1, 5000, 3000}})); CHECK(r.fingers() == 1); r.finish(false); }
    part("errors of the bus: cleared, switched, read on");
    for (int how = 0; how < 3; how++) {
        Rig r; CHECK(r.begin()); r.multitouch(true); r.say(frame({{1, 5000, 3000}}, true)); r.u->pipe->refusesClear = how == 1; if (how == 2) r.u->pipe->failIo = 3; else r.u->setting[0] &= ~1;
        r.u->pipe->say({}, kIOReturnIOError); CHECK(!r.button() && !r.t()->touched()); r.pass(3000); CHECK(!r.button() && !r.t()->track.down() && r.u->pipe->c && r.u->isFingers() && r.u->pipe->cleared);
        CHECK(r.say(frame({{1, 5000, 3000}}, true)) && r.button()); r.finish(false); leaks("errors"); }
    { Rig r; CHECK(r.begin()); r.multitouch(true); r.u->silent = true; r.u->pipe->say({}, kIOReturnIOError); const int q = r.u->requests; r.pass(60000); CHECK(r.u->requests - q > 5 && r.u->requests - q < 40);
      r.u->silent = false; r.pass(6000); CHECK(r.u->pipe->c && r.say(frame({{1, 5000, 3000}})) && r.fingers() == 1); r.u->silent = true; const uint64_t w = r.u->waitedMs; IOUSBHostInterface *u = r.u; u->retain(); r.finish(false); CHECK(u->waitedMs - w <= 200); u->release(); }
    { Rig r; CHECK(r.begin()); r.multitouch(true); r.u->pipe->failIo = 1 << 30; r.u->pipe->say({}, kIOReturnIOError); const int n = r.u->pipe->reads; r.pass(60000); CHECK(r.u->pipe->reads - n < 40); r.finish(true); } leaks("silent");
    part("sleep and waking");
    for (int how = 0; how < 4; how++) {
        Rig r; CHECK(r.begin()); r.multitouch(true); r.say(frame({{1, 5000, 3000}}, true)); news(kIOMessageSystemWillSleep); CHECK(!r.button() && !r.t()->track.down());
        const int q = r.u->requests, n = r.u->pipe->reads; r.u->pipe->deaf = !how; if (how) r.u->pipe->say({}, how == 1 ? kIOReturnAborted : kIOReturnNotResponding); r.pass(20000); CHECK(r.u->requests == q && r.u->pipe->reads == n);
        r.u->setting[0] &= ~1; if (how == 3) { r.u->silent = true; } news(kIOMessageSystemHasPoweredOn); r.pass(4000); r.u->silent = false; r.pass(5500);
        CHECK(r.u->isFingers() && r.u->pipe->c && r.say(frame({{1, 5000, 3000}}, true)) && r.button()); news(0x270); CHECK(r.button());
        news(kIOMessageSystemWillSleep); if (how & 1) news(kIOMessageSystemHasPoweredOn); r.finish(how & 2); leaks("sleep"); }
    for (int at = 1; at < 4; at++) {        // it comes while the driver's thread clears, asks or sets
        Rig r; CHECK(r.begin()); r.multitouch(true); r.u->pipe->say({}, kIOReturnIOError); int n = 0; r.u->pipe->during = [&] { if (++n == at) news(kIOMessageSystemWillSleep); };
        r.pass(150); r.u->pipe->during = nullptr; CHECK(n == at && !r.u->pipe->c); const int q = r.u->requests; r.pass(9000); CHECK(r.u->requests == q && !r.u->pipe->c);
        news(kIOMessageSystemHasPoweredOn); r.pass(1000); CHECK(r.say(frame({{1, 5000, 3000}})) && r.fingers() == 1); r.finish(at & 1); leaks("sleep in the middle"); }
    part("pulled out while it is still being set up");
    for (int at = 1; at < 6; at++) for (int odd = 0; odd < 2; odd++) {
        Rig r; r.u->pipe->refusesClear = odd; r.u->setting[0] &= ~1; int n = 0; std::thread end;
        r.u->pipe->during = [&] { if (++n != at) return; std::thread([&] { bool defer = false; Loop l; r.d->willTerminate(r.u, 0); r.u->inactive = true; r.d->didTerminate(r.u, 0, &defer); }).join();
            end = std::thread([&] { while (runCalls()) {} }); std::this_thread::sleep_for(std::chrono::milliseconds(20)); };
        const bool ran = r.begin(); if (end.joinable()) end.join(); r.u->pipe->during = nullptr;
        if (n >= at) { CHECK(!ran); while (r.u->by && runCalls()) {} CHECK(!r.u->by && !r.u->pipe->c && !sleepNews); }
        if (ran && n >= at) { AnathemaUSBTrackpadDevice *dev = r.t(); dev->stop(r.d); dev->detach(r.d); { Loop l; r.d->stop(r.u); } r.d->detach(r.u); r.runs = false; }
        r.finish(false); leaks("pulled in the start"); }
    part("everything that can be refused at the start");
    { int n = 0; for (int on = 0; on < 2; on++) for (int k = 1; k < 40; k++) { failOn = on; asked = 0; failAt = k; Rig r; const bool ok = r.begin(); failAt = 0; if (ok) { r.multitouch(true); r.say(frame({{1, 5000, 3000}})); CHECK(r.fingers() == 1); } else n++; r.finish(k & 1); leaks("refused"); } CHECK(n > 15); failOn = false; }
    part("all at once: reports, errors, sleep, switching on and off, and the end in the middle");
    { std::atomic<int> said{0}; for (int round = 0; round < 60; round++) {
        Rig r; CHECK(r.begin()); std::atomic<bool> stop{false}; IOUSBHostInterface *u = r.u; AnathemaUSBTrackpadDevice *dev = r.t();
        std::thread a([&] { unsigned s = (unsigned)round; while (!stop) { const int k = rand_r(&s) % 40; { std::lock_guard<std::recursive_mutex> g(u->pipe->gate); said += u->pipe->say(k == 1 ? std::vector<uint8_t>{1, 2} : frame({{k % 3, 5000, 3000}}, k & 1), k ? 0 : kIOReturnIOError); } clockNs += 3000000; } });
        std::thread b([&] { while (!stop) if (!runCalls()) std::this_thread::yield(); });
        std::thread c([&] { while (!stop) { news(kIOMessageSystemWillSleep); std::this_thread::yield(); news(kIOMessageSystemHasPoweredOn); std::this_thread::sleep_for(std::chrono::microseconds(300)); } });
        std::thread e([&] { IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::withCapacity(2, 0); bool on = false; while (!stop) { on = !on; m->b = {2, on}; dev->setReport(m, kIOHIDReportTypeFeature, 2); std::this_thread::sleep_for(std::chrono::microseconds(100)); } m->release(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(8)); bool defer; dev->retain();
        if (round & 1) { u->inactive = true; { Loop l; r.d->didTerminate(u, 0, &defer); } while (u->by) std::this_thread::yield(); }
        else { IOService::terminateMarks = true; r.d->terminate(); IOService::terminateMarks = false; }
        { Loop l; r.d->stop(u); } CHECK(!u->by && !u->pipe->c); stop = true; a.join(); b.join(); c.join(); e.join();
        dev->stop(r.d); dev->release(); r.runs = false; r.finish(false); }
      CHECK(said > 1000); printf("  %d reports\n", (int)said); } leaks("all at once");
    printf("%d checks, %s\n", checks, wrong ? "WRONG" : "ok");
    return wrong != 0;
}
#endif
