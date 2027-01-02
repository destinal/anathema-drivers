// listencheck.cpp: macOS's handler for a changed monitor is called by one thread while another takes it off. run.sh takes the functions out
// of fb.cpp. SPDX-License-Identifier: MIT
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <thread>
#include "mk.h"

static std::atomic<int> bad;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("listencheck: FAILED: " __VA_ARGS__); printf("\n"); } } while (0)

// ---- the kernel --------------------------------------------------------------------------------------------------
typedef int IOReturn;
typedef uint32_t UInt32, IOSelect;
enum { kIOReturnSuccess = 0, kIOReturnUnsupported = 1, kIOFBConnectInterruptType = 1, kIOFBVBLInterruptType = 2 };
struct OSObject { virtual ~OSObject() {} };
typedef void (*IOFBInterruptProc)(OSObject *, void *);
struct IOFramebuffer : OSObject {
    int family = 0;             // what was passed on
    virtual IOReturn registerForInterruptType(IOSelect, IOFBInterruptProc, OSObject *, void *, void **) { family++; return kIOReturnUnsupported; }
    virtual IOReturn unregisterInterrupt(void *) { family++; return kIOReturnUnsupported; }
    virtual IOReturn setInterruptState(void *, UInt32) { family++; return kIOReturnUnsupported; }
};
static std::function<void()> gotLock;      // a thread has just got the lock and loses its processor right there
extern "C" {
mk_mutex *mk_mutex_alloc(void) { return (mk_mutex *)new std::mutex; }
void mk_mutex_free(mk_mutex *m) { delete (std::mutex *)m; }
void mk_mutex_lock(mk_mutex *m) { ((std::mutex *)m)->lock(); if (gotLock) gotLock(); }
int mk_mutex_trylock(mk_mutex *m) { return ((std::mutex *)m)->try_lock(); }
void mk_mutex_unlock(mk_mutex *m) { ((std::mutex *)m)->unlock(); }
uint64_t mk_thread_id(void) { static std::atomic<uint64_t> last; static thread_local uint64_t id = ++last; return id; }
void mk_sleep_ms(uint32_t ms) { usleep(ms * 1000); }
}

// ---- the driver ----------------------------------------------------------------------------------------------------
#if __has_include("listener.h")
#include "listener.h"
#define AFTER 1
#endif
struct NVCleanFB : IOFramebuffer {
#ifdef AFTER
    Listener connect {};
    NVCleanFB() { CHECK(connect.init(), "no lock"); }
    ~NVCleanFB() { connect.destroy(); }
#else                   // the driver before the lock
    IOFBInterruptProc connectProc = nullptr;
    OSObject *connectTarget = nullptr;
    void *connectRef = nullptr;
    bool connectOn = false;
#endif
    void displayChanged();
    IOReturn registerForInterruptType(IOSelect type, IOFBInterruptProc proc, OSObject *target, void *ref, void **interruptRef) override;
    IOReturn unregisterInterrupt(void *interruptRef) override;
    IOReturn setInterruptState(void *interruptRef, UInt32 state) override;
};
#include "parts.inc"

// ---- the handler ---------------------------------------------------------------------------------------------------
static std::atomic<int> deadCalls;
struct Target : OSObject {
    std::atomic<int> in{0}, out{0};
    std::atomic<bool> hold{false};          // the calling thread is off its processor in the middle of the call
    std::atomic<bool> dead{false};          // its owner has freed it
    std::function<void()> inside;
};
static void handler(OSObject *o, void *ref)
{
    Target *t = (Target *)o;
    if (!t || t != ref) { CHECK(false, "the handler got another one's target"); return; }
    t->in++;
    if (t->inside) t->inside();
    while (t->hold) usleep(50);
    if (t->dead) deadCalls++;
    t->out++;
}
static void *put(NVCleanFB &fb, Target &t)
{
    void *ref = nullptr;
    CHECK(fb.registerForInterruptType(kIOFBConnectInterruptType, handler, &t, &t, &ref) == kIOReturnSuccess && ref, "not registered");
    return ref;
}
static void until(std::function<bool()> ready) { while (!ready()) usleep(50); }

// One thread of ours is held up in the handler for as long as the other one doesn't come back, 200 ms at most
static void starved()
{
    enum { kRounds = 8 };
    int late = 0;
    for (int i = 0; i < kRounds; i++) {
        NVCleanFB fb;
        Target t;
        void *ref = put(fb, t);
        t.hold = true;
        std::thread caller([&] { fb.displayChanged(); });
        until([&] { return t.in == 1; });
        std::atomic<bool> back{false};
        int in = 0, out = 0;
        std::thread stop([&] {
            CHECK(fb.unregisterInterrupt(ref) == kIOReturnSuccess, "not taken off");
            in = t.in; out = t.out;
            t.dead = true;                  // what stop() does next
            back = true;
        });
        for (int ms = 0; !back && ms < 200; ms++) usleep(1000);
        t.hold = false;
        stop.join();
        caller.join();
        late += in != out;
        fb.displayChanged();
        CHECK(t.in == 1, "called after it was taken off");
    }
    CHECK(!late, "%d of %d times the handler still ran when it had been taken off", late, (int)kRounds);
}

// From inside its own call, alone and while another thread waits to call it; what it registers instead is called next
static void itself()
{
    NVCleanFB fb;
    Target t, next;
    void *ref = put(fb, t);
    t.inside = [&] { CHECK(fb.unregisterInterrupt(ref) == kIOReturnSuccess, "not taken off from inside"); };
    fb.displayChanged();
    fb.displayChanged();
    CHECK(t.in == 1 && t.out == 1, "taken off from inside its call: called %d times", (int)t.in);

    t.in = t.out = 0;
    ref = put(fb, t);
    t.hold = true;
    t.inside = [&] { until([&] { return !t.hold; }); fb.unregisterInterrupt(ref); put(fb, next); };
    std::thread first([&] { fb.displayChanged(); });
    until([&] { return t.in == 1; });
    std::thread second([&] { fb.displayChanged(); });
    usleep(20000);
    t.hold = false;
    first.join();
    second.join();
    CHECK(t.in == 1 && next.in == 1, "two calls at once, the first takes the handler off: %d and %d calls", (int)t.in, (int)next.in);
    // a handler that makes us call it again, and is itself again afterwards
    Target deep;
    ref = put(fb, deep);
    deep.inside = [&] { if (deep.in < 3) fb.displayChanged(); };
    fb.displayChanged();
    std::thread([&] { fb.displayChanged(); fb.unregisterInterrupt(ref); }).join();
    CHECK(deep.in == 4 && deep.out == 4, "nested calls: %d in, %d out", (int)deep.in, (int)deep.out);
}

// Whoever had the lock last has no right to it any more, not even before the next one has put its number there
static void last()
{
    NVCleanFB fb;
    Target t;
    void *ref = put(fb, t);
    fb.displayChanged();                    // this thread had it last
    std::atomic<bool> has{false}, back{false};
    bool early = false;
    const pthread_t here = pthread_self();
    gotLock = [&] {
        if (pthread_equal(pthread_self(), here)) return;
        has = true;
        for (int ms = 0; !back && ms < 1000; ms++) usleep(1000);
        early = back;
    };
    std::thread caller([&] { fb.displayChanged(); });
#ifdef AFTER
    until([&] { return has.load(); });
#endif
    fb.unregisterInterrupt(ref);
    back = true;
    caller.join();
    gotLock = nullptr;
    CHECK(!early, "taken off while another thread had the lock");
}

static void switched()
{
    NVCleanFB fb;
    Target t;
    void *ref = put(fb, t), *other = nullptr;
    fb.displayChanged();
    CHECK(t.in == 1, "not called once it was registered");
    fb.setInterruptState(ref, 0);
    fb.displayChanged();
    CHECK(t.in == 1, "called while switched off");
    fb.setInterruptState(ref, 1);
    fb.displayChanged();
    CHECK(t.in == 2, "not called after it was switched on again");
    // what isn't this handler is the family's
    CHECK(fb.registerForInterruptType(kIOFBVBLInterruptType, handler, &t, &t, &other) == kIOReturnUnsupported, "vertical blanks");
    CHECK(fb.unregisterInterrupt(&t) == kIOReturnUnsupported && fb.setInterruptState(&t, 1) == kIOReturnUnsupported && fb.family == 3, "another reference");
    fb.displayChanged();
    CHECK(t.in == 3, "the handler is gone, and nobody took it off");
    fb.unregisterInterrupt(ref);
}

// Callers with the family's gate (the watch over the monitors, a wake) and without it (the start, the end of mirroring); whoever takes the
// handler off has it, as IOFramebuffer::stop. A new target every time, and the old one freed at once
static void storm()
{
    NVCleanFB fb;
    std::recursive_mutex gate;
    std::atomic<bool> over{false};
    std::atomic<uint64_t> calls{0};
    std::thread callers[3];
    for (int i = 0; i < 3; i++)
        callers[i] = std::thread([&, i] {
            while (!over) {
                if (i) fb.displayChanged();
                else { std::lock_guard<std::recursive_mutex> g(gate); fb.displayChanged(); }
                if (!(++calls % 64)) usleep(1);
            }
        });
    for (int i = 0; i < 3000; i++) {
        Target *t = new Target;
        std::lock_guard<std::recursive_mutex> g(gate);
        void *ref = put(fb, *t);
        if (i % 8 == 0) usleep(20);
        fb.unregisterInterrupt(ref);
        CHECK(t->in == t->out, "a call still runs");
        delete t;
    }
    over = true;
    for (auto &c : callers) c.join();
}

static void stuck(int)
{
    static const char m[] = "listencheck: FAILED: two threads wait for each other, or one for itself\n";
    (void)!write(1, m, sizeof(m) - 1);
    _exit(1);
}

int main()
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    signal(SIGALRM, stuck);
    alarm(getenv("LISTEN_LIMIT") ? atoi(getenv("LISTEN_LIMIT")) : 60);
    switched();
    if (bad) return 1;          // the others wait for its calls
    starved();
    CHECK(!deadCalls, "%d of 8 times the handler was in memory that had been freed", (int)deadCalls);
    itself();
    last();
    if (!bad) storm();          // it would end in the freed memory
    if (bad) return 1;
    printf("listencheck: ok\n");
    return 0;
}
