// Sleep on a PC without S3: the boot CPU halts until something wakes it. Copyright Anathema.
//
// acpi_idle_kernel (osfmk/i386/acpi.c in Apple's published source) is the kernel's own way for this: it stops its timer,
// asks the power management for the halt, and lets the time of the sleep not count afterwards. The halt is asked for
// through the table a power management kext registers (pmKextRegister). Nobody else does so here, so this registers one
// whose entries are all empty: the kernel then does as it does without any. Only around a sleep has it a halt.
// What a halted CPU needs to be woken is set up there: a tick of the local APIC, an interrupt table whose entries only
// note that they were called, and of the I/O APIC's pins the SCI and the keyboard. No handler of macOS runs meanwhile,
// its drivers are asleep.
#include "anacpi.h"
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
extern "C" {
#include "acpi.h"
#include "accommon.h"
#include "acevents.h"
void kprintf(const char *, ...);
void acpi_idle_kernel(void (*func)(void *), void *refcon);
void pmKextRegister(uint32_t version, void *functions, void *callbacks);
extern const uint8_t ana_idle_stubs[];
extern volatile uint8_t ana_idle_seen[256];
}

enum { kFirst = 32, kTimer = 0xef, kSpurious = 0xff, kStub = 16 };

// Each entry notes its number and returns with interrupts off, so that the CPU goes on behind the hlt with nothing else let in.
__asm__(
"   .data\n"
"   .globl _ana_idle_seen\n"
"_ana_idle_seen: .space 256\n"
"   .text\n"
"   .p2align 4\n"
"   .globl _ana_idle_stubs\n"
"_ana_idle_stubs:\n"
"   .set Lv, 32\n"
"   .rept 224\n"
"   .p2align 4\n"
"   pushq $Lv\n"
"   jmp Lnote\n"
"   .set Lv, Lv + 1\n"
"   .endr\n"
"   .p2align 4\n"
"Lnote:\n"
"   pushq %rax\n"
"   pushq %rdx\n"
"   movq 16(%rsp), %rax\n"
"   leaq _ana_idle_seen(%rip), %rdx\n"
"   movb $1, (%rdx,%rax)\n"
"   popq %rdx\n"
"   popq %rax\n"
"   addq $8, %rsp\n"
"   andl $0xfffffdff, 16(%rsp)\n"
"   iretq\n");

struct __attribute__((packed)) TablePointer { uint16_t limit; uint64_t base; };
static uint64_t gTable[256][2];

static uint64_t rdmsr(uint32_t n) { uint32_t lo, hi; __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(n)); return (uint64_t)hi << 32 | lo; }
static void wrmsr(uint32_t n, uint64_t v) { __asm__ volatile("wrmsr" :: "a"((uint32_t)v), "d"((uint32_t)(v >> 32)), "c"(n) : "memory"); }
static uint8_t in8(uint16_t port) { uint8_t v; __asm__ volatile("inb %1, %0" : "=a"(v) : "d"(port)); return v; }

// The kernel leaves its local APIC on; what is changed here is put back.
struct LocalAPIC {
    enum { kEOI = 0xb0, kSVR = 0xf0, kTimerEntry = 0x320, kTimerStart = 0x380, kTimerNow = 0x390, kDivide = 0x3e0 };
    volatile uint32_t *regs;            // NULL in x2APIC mode
    uint32_t entry, start, divide;
    uint32_t get(uint32_t r) { return regs ? regs[r / 4] : (uint32_t)rdmsr(0x800 + (r >> 4)); }
    void set(uint32_t r, uint32_t v) { if (regs) regs[r / 4] = v; else wrmsr(0x800 + (r >> 4), v); }
    void save() { entry = get(kTimerEntry); start = get(kTimerStart); divide = get(kDivide); }
    void timer(uint32_t count) { set(kDivide, 3); set(kTimerEntry, 1u << 17 | kTimer); set(kTimerStart, count); }     // by 16, periodic
    void restore() { set(kTimerEntry, 1u << 16); set(kTimerStart, 0); set(kDivide, divide); set(kTimerEntry, entry); set(kTimerStart, start); }
};

static struct {
    bool ready, x2, alarmArmed, keyboard, hurried;      // hurried: the last halt ended for nothing; wait with the next look
    uint32_t sciVector, enabled;
    uint64_t alarmLeft, alarmAt;    // mach_absolute_time, should the RTC's own alarm not come through
    AnIdleEnd end;
    char device[5];
    uint32_t halts, ticks, pm1, strange;
    AnathemaIOAPIC *io;
    UInt32 pins[3];                 // the SCI last
    uint8_t flags[3];
    unsigned npins;
    uint64_t began, ended, back;
} gIdle;

static void closeSCI(void) { gIdle.io->onlyThese(gIdle.pins, gIdle.flags, --gIdle.npins); gIdle.sciVector = 0; }

struct Machine {
    LocalAPIC apic;
    bool prefix;
    uint32_t pm1;
    void read() { pm1 = 0; AcpiHwRegisterRead(ACPI_REGISTER_PM1_STATUS, &pm1); }
    bool powerButton() { read(); return pm1 & ACPI_BITMASK_POWER_BUTTON_STATUS; }
    bool sleepButton() { return pm1 & ACPI_BITMASK_SLEEP_BUTTON_STATUS; }
    bool alarm() { return gIdle.alarmArmed && ((pm1 & ACPI_BITMASK_RT_CLOCK_STATUS) || mach_absolute_time() >= gIdle.alarmAt); }
    bool keyDown() {        // reads everything: a byte left there keeps the controller from ever raising its interrupt again
        if (!gIdle.keyboard) return false;
        bool down = false;
        for (int i = 0; i < 32; i++) {
            uint8_t status = in8(0x64);
            if (status == 0xff || !(status & 1)) break;
            down |= anKeyDown(status, in8(0x60), &prefix);
        }
        return down;
    }
    bool device() {
        if (gIdle.hurried && gIdle.ticks < kAnIdleNewsAfter) return false;
        const char *name = anacpiWakeEvent();
        if (name) strlcpy(gIdle.device, name, sizeof(gIdle.device));
        return name;
    }
    bool look() { return gIdle.ticks >= kAnIdleLookEvery || (gIdle.ticks >= kAnIdleNewsAfter && anacpiControllerEvent()); }
    void halt() {
        gIdle.halts++;
        __asm__ volatile("sti; hlt; cli" ::: "memory", "cc");
        // Nothing nests here, so one end of interrupt each. Level pins: the SCI's cause is looked at next, and either ends
        // the sleep or is not ours, then its pin would call for ever and is closed; the timer looks at the registers too.
        for (unsigned v = kFirst; v < 256; v++) {
            if (!ana_idle_seen[v]) continue;
            ana_idle_seen[v] = 0;
            if (v == kTimer) gIdle.ticks++;
            else if (v == gIdle.sciVector && !powerButton() && !sleepButton() && !device() && !alarm()) { gIdle.strange++; closeSCI(); }
            if (v != kSpurious) apic.set(LocalAPIC::kEOI, 0);
        }
    }
};

static void halt(void) {
    Machine m = {};
    if (!gIdle.x2) m.apic.regs = anacpiLocalAPIC();
    m.apic.save();

    TablePointer kernels, ours = { sizeof(gTable) - 1, (uint64_t)gTable };
    __asm__ volatile("sidt %0" : "=m"(kernels));
    uint16_t cs;
    __asm__ volatile("mov %%cs, %0" : "=r"(cs));
    const uint64_t (*theirs)[2] = (const uint64_t (*)[2])kernels.base;
    for (unsigned v = 0; v < kFirst; v++) { gTable[v][0] = theirs[v][0]; gTable[v][1] = theirs[v][1]; }
    for (unsigned v = kFirst; v < 256; v++) {
        uint64_t a = (uint64_t)ana_idle_stubs + (v - kFirst) * kStub;
        gTable[v][0] = (a & 0xffff) | (uint64_t)cs << 16 | 0x8e00ull << 32 | (a >> 16 & 0xffff) << 48;
        gTable[v][1] = a >> 32;
    }
    bzero((void *)ana_idle_seen, sizeof(ana_idle_seen));
    __asm__ volatile("lidt %0" :: "m"(ours));

    // a look at the registers every second, whatever the SCI does. Its clock's rate is measured, nothing says it.
    uint64_t wait, from;
    nanoseconds_to_absolutetime(5000000, &wait);
    m.apic.timer(0xffffffff);
    from = mach_absolute_time();
    while (mach_absolute_time() - from < wait) __asm__ volatile("pause");
    uint64_t second = (uint64_t)(0xffffffff - m.apic.get(LocalAPIC::kTimerNow)) * 200;
    m.apic.timer(second > 0xffffffff ? 0xffffffff : second < 1000 ? 1000 : (uint32_t)second);

    gIdle.began = mach_absolute_time();
    gIdle.end = anIdleUntil(m);
    gIdle.ended = mach_absolute_time();
    gIdle.pm1 = m.pm1;

    m.apic.restore();
    __asm__ volatile("lidt %0" :: "m"(kernels));
}

// The kernel's pmDispatch_t (osfmk/i386/pmCPU.h, version 102) and the callbacks it hands out for it; more room than either needs.
enum { kPMVersion = 102, kPMHalt = 9, kPMInitComplete = 2 };
static void (*gPower[64])(void), (*gCallbacks[64])(void);

// Once, while macOS starts. The kernel panics if there is a table already, and there is no asking.
bool anacpiIdleReady(AnathemaPlatform *platform) {
    gIdle.x2 = rdmsr(0x1b) & 0x400;
    if (!platform->ioapic || (!gIdle.x2 && !anacpiLocalAPIC())) return false;       // nothing could end the halt
    pmKextRegister(kPMVersion, gPower, gCallbacks);
    if (!gCallbacks[kPMInitComplete]) return false;
    gCallbacks[kPMInitComplete]();
    return gIdle.ready = true;
}

static void nothing(void *) {}

// From here to anacpiIdleEnd only what may wake the PC reaches the CPU. `alarmIn`: seconds, or -1. Interrupts off.
void anacpiIdleBegin(AnathemaPlatform *platform, long alarmIn) {
    AnathemaIOAPIC *io = platform->ioapic;
    gIdle.hurried = false;
    gIdle.alarmArmed = alarmIn >= 0;
    if (gIdle.alarmArmed) nanoseconds_to_absolutetime((uint64_t)(alarmIn + 1) * 1000000000ull, &gIdle.alarmLeft);

    // What was pressed so far has been told to macOS where the events run. Where they don't, it may be from last week.
    if (!platform->getProperty("AnathemaACPIEvents")) AcpiHwRegisterWrite(ACPI_REGISTER_PM1_STATUS, ACPI_BITMASK_POWER_BUTTON_STATUS | ACPI_BITMASK_SLEEP_BUTTON_STATUS);
    AcpiHwDisableAllGpes();
    AcpiHwEnableAllWakeupGpes();
    gIdle.enabled = 0;
    AcpiHwRegisterRead(ACPI_REGISTER_PM1_ENABLE, &gIdle.enabled);
    AcpiWriteBitRegister(ACPI_BITREG_RT_CLOCK_STATUS, ACPI_CLEAR_STATUS);
    if (gIdle.alarmArmed) AcpiWriteBitRegister(ACPI_BITREG_RT_CLOCK_ENABLE, ACPI_ENABLE_EVENT);
    if (!(AcpiGbl_FADT.Flags & ACPI_FADT_POWER_BUTTON)) AcpiWriteBitRegister(ACPI_BITREG_POWER_BUTTON_ENABLE, ACPI_ENABLE_EVENT);

    io->save();
    UInt32 sci, key = platform->overrideGSI[1], pad = platform->overrideGSI[12];
    uint8_t how;
    unsigned n = 0;
    gIdle.io = io;
    // its driver has the controller, so there is one
    gIdle.keyboard = io->taken(key);
    if (gIdle.keyboard) {
        gIdle.pins[n] = key; gIdle.flags[n++] = io->flags[key];
        if (io->taken(pad)) { gIdle.pins[n] = pad; gIdle.flags[n++] = io->flags[pad]; }     // it shares the one byte
    }
    gIdle.sciVector = 0;
    if (anacpiSCI(platform, &sci, &how)) { gIdle.pins[n] = sci; gIdle.flags[n++] = how; gIdle.sciVector = kAnIOAPICBase + sci; }
    gIdle.npins = n;
}

// Halts until something is up, and says what. The kernel's clock stands still over it. Interrupts off.
AnIdleEnd anacpiIdle(const char **device) {
    gIdle.device[0] = 0; gIdle.halts = gIdle.ticks = gIdle.strange = 0;
    gIdle.end = kAnIdleOn; gIdle.began = gIdle.ended = 0;
    gIdle.alarmAt = mach_absolute_time() + gIdle.alarmLeft;
    gIdle.io->onlyThese(gIdle.pins, gIdle.flags, gIdle.npins);
    gPower[kPMHalt] = halt;
    acpi_idle_kernel(nothing, NULL);
    gIdle.back = mach_absolute_time();
    gPower[kPMHalt] = NULL;             // the other CPUs go off line the kernel's way
    gIdle.io->onlyThese(NULL, NULL, 0);     // the AML that is asked next runs with interrupts on
    uint64_t slept = gIdle.ended - gIdle.began, ns;
    gIdle.alarmLeft -= slept < gIdle.alarmLeft ? slept : gIdle.alarmLeft;
    absolutetime_to_nanoseconds(slept, &ns);
    kprintf("AnathemaACPI: idle for %llu ms, %u halts, %u of them the timer's, %u without a cause: end %d %s\n",
            ns / 1000000, gIdle.halts, gIdle.ticks, gIdle.strange, gIdle.end, gIdle.device);
    *device = gIdle.device;
    return gIdle.end;
}

uint64_t anacpiIdleLost(void) {         // ns the last halt put the kernel's clock back by
    uint64_t ns = 0;
    if (gIdle.ended > gIdle.back) absolutetime_to_nanoseconds(gIdle.ended - gIdle.back, &ns);
    return ns;
}

uint64_t anacpiIdleSeconds(void) {        // of the last halt
    uint64_t ns;
    absolutetime_to_nanoseconds(gIdle.ended - gIdle.began, &ns);
    return ns / 1000000000;
}

// The last halt was for nothing: its cause goes, and has to wait its turn should it stay.
void anacpiIdleAgain(void) {
    gIdle.hurried = true;
    anacpiClearWakeEvents();
}

// Interrupts off. Returns the PM1 status the sleep ended with.
uint32_t anacpiIdleEnd(AnathemaPlatform *platform) {
    AcpiWriteBitRegister(ACPI_BITREG_RT_CLOCK_ENABLE, ACPI_DISABLE_EVENT);
    AcpiHwRegisterWrite(ACPI_REGISTER_PM1_ENABLE, gIdle.enabled);
    // the press that woke it is not one to go back to sleep for
    AcpiHwRegisterWrite(ACPI_REGISTER_PM1_STATUS, ACPI_BITMASK_POWER_BUTTON_STATUS | ACPI_BITMASK_SLEEP_BUTTON_STATUS | ACPI_BITMASK_RT_CLOCK_STATUS);
    AcpiHwDisableAllGpes();
    AcpiHwEnableAllRuntimeGpes();           // a lid's own event is still there and reaches its driver now
    platform->ioapic->restore();
    return gIdle.pm1;
}
