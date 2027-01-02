/* When was the last key of the built-in keyboard pressed? macOS hands every key event to whoever has the keyboard's event service
 * open (IOHIDEventService::open with an action, as in Apple's published IOHIDFamily). This sits on that service as one more driver,
 * beside hidd, and keeps the time of the last press: no key is stored, counted by name or logged. Each kext names its class:
 *   #define TYPING_CLASS AnathemaTypingWatch...
 * after trackpad_device.h, and has a personality for it: IOProviderClass IOHIDEventService and an IOMatchCategory of its own, or it would take the keyboard away.
 * anx_off=typing leaves it out, and with it the whole guard (touch_typing.h). */
#pragma once
#include <IOKit/IOService.h>
#include <kern/thread_call.h>
#include "touch_typing.h"
#include "../shared/anx_off.h"

// the SDK has no IOHIDEventService.h; all three are exported by com.apple.iokit.IOHIDFamily
typedef void (*KeyAction)(OSObject *target, OSObject *sender, void *context, OSObject *event, IOOptionBits options);
bool hid_service_open(IOService *service, IOService *client, IOOptionBits options, void *context, KeyAction action) __asm("__ZN17IOHIDEventService4openEP9IOServicejPvPFvP8OSObjectS4_S2_S4_jE");
uint32_t hid_event_type(OSObject *event) __asm("__ZN10IOHIDEvent7getTypeEv");
int32_t hid_event_value(OSObject *event, uint32_t field, IOOptionBits options) __asm("__ZN10IOHIDEvent15getIntegerValueEjj");

class TYPING_CLASS : public IOService {
    OSDeclareDefaultStructors(TYPING_CLASS)
    enum : uint32_t { kKeyboard = 3, kPage = 3 << 16, kUsage, kDown };      // IOHIDEventTypes.h, IOHIDEventFieldDefs.h
    enum : uint32_t { kFirstMs = 1000, kMostMs = 30000 };
    thread_call_t look = nullptr;
    IOLock *lock = nullptr;
    IOService *keys = nullptr;
    bool opened = false, over = false;
    uint32_t pause = kFirstMs;

    static void event(OSObject *, OSObject *, void *, OSObject *e, IOOptionBits) {
        if (!e || hid_event_type(e) != kKeyboard) return;
        typing.key((uint32_t)hid_event_value(e, kPage, 0), (uint32_t)hid_event_value(e, kUsage, 0), hid_event_value(e, kDown, 0) != 0, nowTicks());
    }
    /* Never the first: whoever opens the service takes the keyboard from the console of a single user start, where no hidd ever comes */
    static void tryOpen(thread_call_param_t owner, thread_call_param_t) {
        TYPING_CLASS *me = (TYPING_CLASS *)owner;
        IOLockLock(me->lock);
        if (!me->over && !me->opened) {
            if (me->keys->isOpen() && hid_service_open(me->keys, me, 0, nullptr, event)) me->opened = true;
            else {
                me->later(me->pause);
                me->pause = me->pause * 2 < kMostMs ? me->pause * 2 : (uint32_t)kMostMs;
            }
        }
        IOLockUnlock(me->lock);
    }
    void later(uint32_t ms) {
        AbsoluteTime at;
        clock_interval_to_deadline(ms, kMillisecondScale, &at);
        thread_call_enter_delayed(look, at);
    }
    // the service can't go while somebody has it open
    void quit() {
        if (!lock) return;
        IOLockLock(lock);
        const bool was = opened;
        over = true;
        opened = false;
        IOLockUnlock(lock);
        if (look) thread_call_cancel_wait(look);
        if (was) keys->close(this);
        typing.woke();                  // the release of a key that is down may never come
    }
    static bool builtIn(IOService *s) {
        OSObject *b = s->copyProperty("Built-In"), *t = s->copyProperty("Transport"), *p = s->copyProperty("PrimaryUsagePage"), *u = s->copyProperty("PrimaryUsage");
        OSString *bus = OSDynamicCast(OSString, t);
        OSNumber *page = OSDynamicCast(OSNumber, p), *usage = OSDynamicCast(OSNumber, u);
        const bool keyboard = page && usage && page->unsigned32BitValue() == 1 && usage->unsigned32BitValue() == 6;
        // a laptop's own keyboard hangs on one of these and nobody says so of it
        const bool inside = b == kOSBooleanTrue || (bus && (bus->isEqualTo("PS2") || bus->isEqualTo("I2C") || bus->isEqualTo("SPI")));
        OSSafeReleaseNULL(b); OSSafeReleaseNULL(t); OSSafeReleaseNULL(p); OSSafeReleaseNULL(u);
        return keyboard && inside;
    }

public:
    IOService *probe(IOService *provider, SInt32 *score) override {
        return builtIn(provider) && !anxOff("typing") && IOService::probe(provider, score) ? this : nullptr;
    }
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        keys = provider;
        lock = IOLockAlloc();
        look = thread_call_allocate(tryOpen, this);
        if (!lock || !look) { IOService::stop(provider); return false; }    // free() takes the rest
        later(kFirstMs);
        return true;
    }
    bool willTerminate(IOService *provider, IOOptionBits options) override {
        quit();
        return IOService::willTerminate(provider, options);
    }
    void stop(IOService *provider) override {
        quit();
        IOService::stop(provider);
    }
    void free() override {
        if (look) { thread_call_cancel_wait(look); thread_call_free(look); look = nullptr; }
        if (lock) { IOLockFree(lock); lock = nullptr; }
        IOService::free();
    }
};
OSDefineMetaClassAndStructors(TYPING_CLASS, IOService)
