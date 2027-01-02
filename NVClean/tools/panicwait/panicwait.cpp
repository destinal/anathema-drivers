// panicwait.cpp: see run.sh. The card's registers and its video memory lie on protected pages: each access of the driver's code stops in a signal
// handler, which gives the card's answer and adds the time it took to a made-up clock.
// SPDX-License-Identifier: MIT
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <sys/mman.h>
#include <ucontext.h>
#include "mk.h"
typedef uint32_t NvU32;
typedef uint64_t NvU64;

// ---- the card ------------------------------------------------------------------------------------------------------
enum { ID = 0, VF = 4, BUS = 8, HIGH = 12, BIND = 16, WIN = 20 };
static const size_t kRegs = 0x1000, kPramin = 0x10000, kWide = 320, kTall = 256, kScreen = kWide * kTall * 4, kAll = kRegs + kPramin + kScreen;
static const uint64_t kBar1 = 0x4000000000ULL, kUs = 1000, kMs = 1000000, kS = 1000000000;
static uint8_t *mem;
static uint64_t now;
static unsigned reads, drawn, late;             // drawn: pixels written; late: written to a card that was dead by then
static int cf9;
struct Card { const char *name; uint64_t read, write; unsigned dies; uint32_t bind; unsigned busy; };
static Card card;
static uint32_t reg[6];

static bool dead() { return card.dies && reads >= card.dies; }
static size_t inHand;
static bool inWrite;

static uint32_t answer(size_t at)
{
    if (dead()) return ~0u;
    if (at >= kRegs + kPramin) return *(uint32_t *)(mem + at);
    if (at >= kRegs) {
        const uint64_t fb = ((uint64_t)(reg[WIN / 4] & 0xffffff) << 16) + (at - kRegs);
        return fb < kScreen ? *(uint32_t *)(mem + kRegs + kPramin + fb) : 0;
    }
    if (at == BIND) return card.busy ? card.busy--, 3u : card.bind;
    return at < sizeof(reg) ? reg[at / 4] : 0;
}

static void onTouch(int, siginfo_t *si, void *ctx)
{
    ucontext_t *u = (ucontext_t *)ctx;
    const size_t at = (uint8_t *)si->si_addr - mem;
    if (!mem || at >= kAll) { signal(SIGSEGV, SIG_DFL); return; }
    mprotect(mem, kAll, PROT_READ | PROT_WRITE);
    inHand = at & ~(size_t)3; inWrite = u->uc_mcontext.gregs[REG_ERR] & 2;
    if (inWrite) {
        now += card.write;
        if (at >= kRegs + kPramin) { drawn++; late += dead(); }
    } else {
        const uint32_t v = answer(inHand);
        now += dead() || !card.dies ? card.read : kUs;
        reads++;
        *(uint32_t *)(mem + inHand) = v;
    }
    u->uc_mcontext.gregs[REG_EFL] |= 0x100;     // one instruction, then onStep
}

static void onStep(int, siginfo_t *, void *ctx)
{
    if (inWrite && inHand < sizeof(reg) && !dead()) reg[inHand / 4] = *(uint32_t *)(mem + inHand);
    ((ucontext_t *)ctx)->uc_mcontext.gregs[REG_EFL] &= ~0x100LL;
    mprotect(mem, kAll, PROT_NONE);
}

// ---- the kernel ----------------------------------------------------------------------------------------------------
extern "C" {
uint64_t mk_now_ns(void) { return now += 30; }
uint64_t mk_load_ns(void) { return mk_now_ns(); }
void mk_delay_us(uint64_t us) { now += us * kUs; }
void mk_outb(uint16_t port, uint8_t v) { if (port == 0xcf9) cf9 = v; }
}
static void IODelay(unsigned us) { now += us * kUs; }
typedef int IOReturn;
struct OSSymbol {};
static const OSSymbol panicAction, *gIOPlatformPanicActionKey = &panicAction;
enum { kIOReturnSuccess = 0, kPEPanicBegin = 10, kPEPanicEnd, kPEPanicRestartCPU };
struct IOService { virtual ~IOService() {} virtual IOReturn callPlatformFunction(const OSSymbol *, bool, void *, void *, void *, void *) { return -1; } };
struct NVCleanPanic : IOService { IOReturn callPlatformFunction(const OSSymbol *, bool, void *, void *, void *, void *) override; };
static const unsigned char iso_font[256 * 16] = {};
static char panicLog[] = "panic(cpu 0 caller 0xffffff8000000000): a made-up one\n", *debug_buf_base = panicLog, *debug_buf_ptr = panicLog + sizeof(panicLog) - 1;
static void *surface;
extern "C" void *nvc_panic_surface(uint32_t *pitch, uint32_t *w, uint32_t *h) { *pitch = kWide * 4; *w = kWide; *h = kTall; return surface; }
static unsigned trace_panic_lines(char (*out)[200], unsigned) { strcpy(out[0], "nvclean stage: a made-up one"); return 1; }
static int quiet(const char *, ...) { return 0; }
#define printf quiet
#include "parts.inc"
#undef printf

// ---- the cases -----------------------------------------------------------------------------------------------------
enum { ON_CARD = 1, LIT = 2 };          // where the boot screen is; LIT: the desktop's surface is what the monitor shows
struct Seen { double s; unsigned reads, drawn, late; bool restart; char said[200]; };

static Seen panic(const Card &c, int where)
{
    static NVCleanPanic service;
    static uint32_t other[kWide * kTall];
    card = c; now = kS; reads = drawn = late = 0; cf9 = 0;
    const uint32_t start[] = { 0x164000a1, (where & LIT) ? 0x80000123u : 0x123u, 0x80000456, 0, 0, 0x01000077 };
    memcpy(reg, start, sizeof(reg));
    volatile NvU32 *r = (volatile NvU32 *)mem;
    guard_reg[0] = r + VF / 4; guard_reg[1] = r + BUS / 4; guard_high = r + HIGH / 4; panic_bind = r + BIND / 4; panic_win = r + WIN / 4;
#ifdef HAS_ID
    panic_id = r + ID / 4; panic_spent = 0; panic_mute = panic_gone = 0;
#endif
    panic_pramin = (volatile NvU32 *)(mem + kRegs);
    guard_mask = 0xc0000000; guard_keep = 0x3fffffff; guard_virt = 0x80000000;
    panic_win_base = 0x00ffffff; panic_win_clear = 0x03ffffff;          // family.c, Turing and Ampere
    panic_bar1 = kBar1; panic_bar1_size = 0x10000000;
    guard_state = (where & LIT) ? GUARD_DONE : GUARD_ARMED;
    surface = (where & LIT) ? mem + kRegs + kPramin : nullptr;
    boot.va = (where & ON_CARD) ? (volatile uint32_t *)(mem + kRegs + kPramin) : other;
    boot.pitch = kWide * 4; boot.cols = kWide / 8; boot.rows = kTall / 16;
    bootPhys = (where & ON_CARD) ? kBar1 : 0x80000000;
    other[0] = 0x55;
    begun = waited = false; active = true; waitSeconds = 60; nSteps = 0;
    memset(head, 0, sizeof(head));
    const uint64_t t = now;
    for (int type : { kPEPanicBegin, kPEPanicEnd, kPEPanicRestartCPU })
        for (uint32_t which : { kFirstSeen, kLast })
            service.callPlatformFunction(gIOPlatformPanicActionKey, false, (void *)(uintptr_t)which, (void *)(uintptr_t)type, nullptr, nullptr);
    Seen s = { (now - t) / 1e9, reads, drawn, late, cf9 == 0x0e, "" };
    if (!(where & ON_CARD) && other[0] != 0x55) s.drawn = 1;
    strcpy(s.said, head[1]);
    return s;
}

static int bad;
static void expect(const char *name, const Seen &s, double atMost, double atLeast, bool text)
{
    const char *why = !s.restart ? "no restart" : s.s > atMost ? "the restart comes too late" : s.s < atLeast ? "no time to photograph the text" :
                      text != (s.drawn != 0) ? (text ? "no text" : "text into a dead card's memory") : nullptr;
    printf("panicwait: %-66s restart after %8.3f s, %5u reads, %6u pixels: %s\n", name, s.s, s.reads, s.drawn, why ? why : "ok");
    if (why) { printf("panicwait: RED: %s\n", name); bad = 1; }
}

int main()
{
    mem = (uint8_t *)mmap(nullptr, kAll, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    struct sigaction a = {};
    a.sa_flags = SA_SIGINFO; a.sa_sigaction = onTouch; sigaction(SIGSEGV, &a, nullptr);
    a.sa_sigaction = onStep; sigaction(SIGTRAP, &a, nullptr);

    Seen s = panic({ "", kUs, 0, 0, 0, 3 }, ON_CARD);
    expect("a healthy card that is starting", s, 61, 60, true);
    if (!strstr(s.said, "video memory: yes") || reg[WIN / 4] != 0x01000077) { printf("panicwait: RED: healthy: \"%s\", window 0x%08x\n", s.said, reg[WIN / 4]); bad = 1; }
    expect("a healthy card with the desktop on it", panic({ "", kUs, 0, 0, 0, 3 }, ON_CARD | LIT), 61, 60, true);
    expect("silent, each read held 50 ms (the default's longest)", panic({ "", 50 * kMs, 0, 1, 0, 0 }, ON_CARD), 1, 0, false);
    expect("silent, 64 s a read (the longest there is)", panic({ "", 64 * kS, 0, 1, 0, 0 }, ON_CARD), 65, 0, false);
    expect("silent, all ones at once", panic({ "", 0, 0, 1, 0, 0 }, ON_CARD), 1, 0, false);
    expect("silent, with the desktop on it", panic({ "", 50 * kMs, 0, 1, 0, 0 }, ON_CARD | LIT), 1, 0, false);
    expect("silent, and the boot screen is another card's", panic({ "", 50 * kMs, 0, 1, 0, 0 }, 0), 61, 60, true);
    expect("the bind never ends", panic({ "", kUs, 0, 0, 3, 0 }, ON_CARD), 61, 60, true);
    expect("odd values in the bind status", panic({ "", kUs, 0, 0, 0xbadf5003, 0 }, ON_CARD), 61, 60, true);
    expect("answers, but takes 5 ms each time, and the bind never ends", panic({ "", 5 * kMs, 0, 0, 3, 0 }, ON_CARD), 61, 60, true);
    expect("takes 0.2 ms for each pixel", panic({ "", kUs, 200 * kUs, 0, 0, 0 }, ON_CARD), 70, 60, true);

    // it dies at any read of a healthy card's: the longest of them, and one that wrote much after the death was seen
    Seen most = {};
    unsigned at = 0, n = panic({ "", kUs, 0, 0, 0, 3 }, ON_CARD).reads;
    for (unsigned k = 1; k <= n; k++) {
        const Seen d = panic({ "", 50 * kMs, 0, k + 1, 0, 3 }, ON_CARD);
        if (!d.restart || d.s > most.s) { most = d; at = k; if (!d.restart) break; }
    }
    char name[80];
    snprintf(name, sizeof(name), "dies at one of the %u reads, 50 ms each from then on; worst: %u", n, at);
    expect(name, most, 61, 0, most.drawn != 0);
    printf(bad ? "panicwait: failed\n" : "panicwait: ok\n");
    return bad;
}
