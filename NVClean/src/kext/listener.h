// listener.h: macOS's handler for a changed monitor, which our threads call while another may take it off (IOFramebuffer::stop). No
// IOKit but two types, so that tools/listencheck can run it on the host. SPDX-License-Identifier: MIT
//
// The call is made with the lock held: once off() is back nobody is in the handler or gets into it, however long the calling thread is
// off its processor, and no time limit guesses at it. For threads only, never from an interrupt: the lock sleeps.
// Lock order: the graphics family's gates, then this one. The handler may be meant for interrupts too, so it can't wait for a gate itself.
#pragma once
#include <stdint.h>
#include "../mk.h"

struct Listener {
private:
    mk_mutex *lock;
    uint64_t holder;                    // the thread that has the lock: the handler may come back to us, to take itself off
    IOFBInterruptProc proc;
    OSObject *target;
    void *ref;
    bool on;
    // Read without the lock: only this thread writes its own number there, so it can't be wrong about itself
    bool mine(uint64_t me) { return __atomic_load_n(&holder, __ATOMIC_RELAXED) == me; }
    void hold(uint64_t me) { __atomic_store_n(&holder, me, __ATOMIC_RELAXED); }
    template <class Do> void locked(Do go)
    {
        const uint64_t me = mk_thread_id();
        if (mine(me)) { go(); return; }
        mk_mutex_lock(lock);
        hold(me);
        go();
        hold(0);
        mk_mutex_unlock(lock);
    }

public:
    bool init() { lock = mk_mutex_alloc(); return lock != nullptr; }
    void destroy() { mk_mutex_free(lock); lock = nullptr; }
    void set(IOFBInterruptProc p, OSObject *t, void *r) { locked([&] { proc = p; target = t; ref = r; on = true; }); }
    void state(bool s) { locked([&] { on = s; }); }
    // The target may be freed after this, unless it is the handler itself that asks: then once it has returned
    void off() { locked([&] { proc = nullptr; target = nullptr; on = false; }); }
    void call() { locked([&] { if (proc && on) proc(target, ref); }); }
};
