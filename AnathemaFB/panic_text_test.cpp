// SPDX-License-Identifier: MIT
// The kernel panics while WindowServer's frames are on the screen. Runs the driver's own panic_text.cpp, AnathemaFB::panicScreen and the
// chips' way home (panic_text_parts.sh cuts them out) against registers, with every lock held by a processor that is stopped for good.
// The chips are models: what they prove is which registers are touched and when, not that a real one obeys.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <string>
#include <sys/mman.h>
#include <vector>
#define CHECK(c) do { if (!(c)) { printf("panic_text_test.cpp:%d: %s\n", __LINE__, #c); exit(1); } } while (0)

typedef int IOReturn; typedef bool IOInterruptState; typedef void *thread_t;
enum { kIOReturnSuccess = 0, kIOReturnUnsupported = 1, kIOServiceSynchronous = 0, kIOServiceRequired = 0 };
enum { kPERestartCPU = 1, kPEPanicRestartCPU = 5, kPEPanicDiagnosticsDone = 9, kPEPanicDiagnosticsInProgress = 10 };
enum FBKind { kFBNone, kFBBochs, kFBIntelHSW, kFBIntelGen9, kFBVirtio, kFBSvga, kFBAmd, kFBIntelGen12 };
#define OSDeclareDefaultStructors(x)
#define OSDefineMetaClassAndStructors(x, y)
#define OSSafeReleaseNULL(x) ((x) = nullptr)
#define OSTypeAlloc(T) (new T())
static uint64_t now, step = 20000; static uint64_t reads;    // step: ns a look at the clock takes. 0: it stands still
static uint32_t coarse = 1;     // the clock moves at every so manieth look only
static uint64_t mach_absolute_time() { reads++; CHECK(reads < 50000000); return reads % coarse ? now : now += step; }
static void absolutetime_to_nanoseconds(uint64_t a, uint64_t *n) { *n = a; }
static uint32_t bootArg = ~0u;
static bool PE_parse_boot_argn(const char *n, void *v, int) { CHECK(!strcmp(n, "anfb_panicwait")); if (bootArg == ~0u) return false; *(uint32_t *)v = bootArg; return true; }
struct OSSymbol { const char *s; const char *getCStringNoCopy() const { return s; } };
class IOService {
public:
	virtual ~IOService() {}
	bool init() { return true; }
	void release() {}
	bool attach(IOService *) { return true; }
	void registerService(int) {}
	void terminate(int) {}
	std::map<std::string, uint64_t> props;
	void setProperty(const char *n, uint64_t v, int) { props[n] = v; }
	virtual IOReturn callPlatformFunction(const OSSymbol *, bool, void *, void *, void *, void *) { return kIOReturnUnsupported; }
	virtual IOReturn callPlatformFunction(const char *, bool, void *, void *, void *, void *) { return kIOReturnUnsupported; }
};
extern "C" { extern const unsigned char iso_font[256 * 16]; unsigned char fontMem[256 * 16]; char *debug_buf_base, *debug_buf_ptr; }
__asm__(".globl iso_font\n.set iso_font, fontMem\n");

struct IOSimpleLock {};
static thread_t current_thread() { return (thread_t)1; }
static IOInterruptState IOSimpleLockLockDisableInterrupt(IOSimpleLock *) { CHECK(!"a lock is taken that nobody will ever give back"); return false; }
static void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *, IOInterruptState) {}

struct Mode { uint32_t srcW, srcH; };
struct Map { void *at; uint64_t getVirtualAddress() { return (uint64_t)at; } };
struct FBHW { FBKind kind; void *intel, *amd; uint32_t pipe, stride, curMode; uint64_t surfOffset, surfMax; uint8_t *picture; Mode modes[1]; Map *apertureMap; };

// ---- registers
enum : uint32_t { PLANE_CTL = 0x70180, PLANE_LINOFF = 0x70184, PLANE_STRIDE = 0x70188, PLANE_SURF = 0x7019c };
namespace idi { const uint32_t TILED = 1u << 10; }
static std::map<uint32_t, uint32_t> regs; static std::vector<std::pair<uint32_t, uint32_t>> wrote; static bool clockOn, gone, deaf; static uint64_t touched;
static uint32_t pipeOff(uint32_t p) { return p * 0x1000; }
static uint32_t rd32(FBHW *, uint32_t r) { CHECK(clockOn); touched++; return gone ? 0xffffffffu : regs[r]; }   // without a clock the real register may never answer
static void wr32(FBHW *, uint32_t r, uint32_t v) { CHECK(clockOn); touched++; wrote.push_back({r, v}); if (!deaf) regs[r] = v; }

struct IDisp { bool on; struct { bool used; } fence; };
static bool idClockOn(IDisp *) { return clockOn; }
struct Flip { int n; uint32_t home; int front; };
struct Intel { Intel *lead; IOSimpleLock *lock; thread_t owner; IDisp d; bool setsModes; uint32_t fwLinOff; Flip flip; };
static Intel *I(FBHW *h) { return (Intel *)h->intel; }
#include <intel.inc>

static bool gFlipped; static uint32_t gFwStride, gFwSurf;
#include <gen12.inc>

struct ADisp { bool taken, dead; int homed; bool dies; };
struct Amd { struct { ADisp d; } p; bool stopped, away, dark, hold; };
static Amd *A(FBHW *h) { return (Amd *)h->amd; }
static void adHome(ADisp *d) { CHECK(d->taken); if (d->dies) { d->dead = true; return; } d->homed++; }
#include <amd.inc>

#include <panic_text.cpp>
struct AnathemaFB { FBHW hw; bool poweredOff; uint64_t darkAt; volatile unsigned char *fFrameBuffer; void *shadow; static bool panicScreen(void *, PanicScreen *); };
#include <fb.inc>

// ---- one PC: 320x160, so 40 columns and 10 rows
static const uint32_t W = 320, H = 160, ROW = W * 4 + 64, kHome = 0x1000000, kOwn = 0x2000000;
static uint32_t screen[ROW / 4 * (H + 1)];
static char logText[2000];
static IOSimpleLock held;
struct PC {
	AnathemaFB fb{}; Intel in{}; Amd amd{}; AnathemaPanicText *t = nullptr; OSSymbol fn{"IOPlatformPanicAction"};
	PC(FBKind k, uint32_t wait = ~0u)
	{
		now = 1000000; step = 20000; coarse = 1; reads = touched = 0; gPanic = false; holdUntil = 0; drawnAny = false; holdS = 60; bootArg = wait;
		for (int c = 0; c < 256; c++) memset(fontMem + c * 16, c == ' ' ? 0 : c, 16);      // a letter's rows are its own number
		for (auto &p : screen) p = 0x55555555;
		strcpy(logText, "panic(cpu 1): Kernel trap\nsecond line that is longer than forty columns are\n\nlast");
		debug_buf_base = logText; debug_buf_ptr = logText + strlen(logText);
		regs.clear(); wrote.clear(); clockOn = true; gone = deaf = false;
		fb.hw = FBHW{k, nullptr, nullptr, 0, ROW, 0, kHome, sizeof screen, nullptr, {{W, H}}, nullptr};
		fb.fFrameBuffer = (volatile unsigned char *)screen;
		in.lead = &in; in.lock = &held; in.owner = (thread_t)2; in.d.on = true; in.setsModes = true; in.flip = {3, kHome, 1};
		amd.p.d.taken = true;
		if (k == kFBIntelHSW) fb.hw.intel = &in;
		if (k == kFBAmd) fb.hw.amd = &amd;
		gFlipped = k == kFBIntelGen12; gFwStride = 20; gFwSurf = kHome;
		regs[PLANE_SURF] = kOwn; regs[PLANE_CTL] = 1u << 31; regs[PLANE_STRIDE] = 99;
		CHECK((t = panicTextStart(nullptr, &fb, AnathemaFB::panicScreen)));
	}
	~PC() { AnathemaPanicText *x = t; panicTextStop(t); delete x; }
	void call(uint32_t type) { CHECK(!t->callPlatformFunction(&fn, false, nullptr, (void *)(uintptr_t)type, nullptr, nullptr)); }
	// the kernel's order on a PC; the answer: how long the restart was held, in s
	double panic() { call(kPEPanicDiagnosticsInProgress); call(kPEPanicDiagnosticsDone); const uint64_t t0 = now; call(kPEPanicRestartCPU); return (now - t0) / 1e9; }
};
static std::string row(uint32_t r)
{
	std::string s;
	for (uint32_t c = 0; c < W / 8; c++) {
		unsigned v = 0;
		for (uint32_t x = 0; x < 8; x++) v |= (screen[(r * 16 + 5) * (ROW / 4) + c * 8 + x] != 0) << x;
		s += v ? (char)v : ' ';
	}
	while (!s.empty() && s.back() == ' ') s.pop_back();
	return s;
}
static bool untouched() { for (auto p : screen) if (p != 0x55555555) return false; return true; }
static bool text()
{
	// 3 rows of the headline between two empty ones, then the log
	for (uint32_t y = 0; y < H; y++) for (uint32_t x = W; x < ROW / 4; x++) CHECK(screen[y * (ROW / 4) + x] == 0x55555555);   // beside the picture
	for (uint32_t x = 0; x < ROW / 4; x++) CHECK(screen[H * (ROW / 4) + x] == 0x55555555);                                        // and below it
	return row(0) == "" && row(1).find("macOS has stopped") == 0 && row(5) == "panic(cpu 1): Kernel trap" && row(6) == "second line that is longer than forty co" && row(7) == "lumns are" && row(8) == "" && row(9) == "last";
}

int main()
{
	double s;
	{ PC p(kFBIntelHSW); s = p.panic(); CHECK(text()); CHECK(regs[PLANE_SURF] == kHome); CHECK(wrote.size() == 1); CHECK(s > 58 && s <= 60.001); CHECK(p.t->props["IOPlatformPanicAction"] == 0x7ffffffe);
	  CHECK((row(1) + row(2) + row(3)).find("about a minute") != std::string::npos); }
	// software's screen is shown already: no write, the text all the same
	{ PC p(kFBIntelHSW); regs[PLANE_SURF] = kHome; s = p.panic(); CHECK(text() && wrote.empty() && s > 58); }
	{ PC p(kFBIntelHSW); p.in.flip = {0, 0, -1}; regs[PLANE_SURF] = kHome; s = p.panic(); CHECK(text() && wrote.empty() && s > 58); }
	// nobody sees a picture: no register of a pipe without a clock, no text, no wait
	{ PC p(kFBIntelHSW); clockOn = false; s = p.panic(); CHECK(untouched() && !touched && s < .01); }
	{ PC p(kFBIntelHSW); p.in.d.on = false; s = p.panic(); CHECK(untouched() && !touched && s < .01); }
	{ PC p(kFBIntelHSW); gone = true; s = p.panic(); CHECK(untouched() && wrote.empty() && s < .01); }
	{ PC p(kFBIntelHSW); deaf = true; s = p.panic(); CHECK(untouched() && s < .01); }
	for (FBKind k : {kFBBochs, kFBIntelHSW, kFBIntelGen12, kFBAmd}) {
		{ PC p(k); p.fb.poweredOff = true; s = p.panic(); CHECK(untouched() && !touched && s < .01); }
		{ PC p(k); p.fb.darkAt = 5; s = p.panic(); CHECK(untouched() && !touched && s < .01); }
		{ PC p(k); p.fb.fFrameBuffer = nullptr; s = p.panic(); CHECK(!touched && s < .01); }
		{ PC p(k); p.fb.hw.surfMax = ROW * H - 1; s = p.panic(); CHECK(untouched() && s < .01); }
		{ PC p(k); s = p.panic(); CHECK(text() && s > 58); }
	}
	for (FBKind k : {kFBVirtio, kFBSvga, kFBIntelGen9, kFBNone}) { PC p(k); s = p.panic(); CHECK(untouched() && !touched && s < .01); }
	// Broadwell's tiled firmware picture: the plane takes tiling and offset back with the address
	{ PC p(kFBIntelHSW); p.in.setsModes = false; p.in.d.fence.used = true; p.in.fwLinOff = 0x40; clockOn = true; p.panic();
	  CHECK(text() && regs[PLANE_SURF] == kHome && (regs[PLANE_CTL] & idi::TILED) && regs[PLANE_LINOFF] == 0x40 && wrote.back().first == PLANE_SURF); }
	{ PC p(kFBIntelGen12); p.panic(); CHECK(regs[PLANE_SURF] == kHome && regs[PLANE_STRIDE] == 20 && !gFlipped); }
	{ PC p(kFBIntelGen12); static uint8_t copy[sizeof screen]; Map m{screen}; p.fb.shadow = copy; p.fb.fFrameBuffer = copy; p.fb.hw.apertureMap = &m; p.panic(); CHECK(text()); }
	// a picture of our own in normal memory
	{ PC p(kFBIntelHSW); static uint8_t other[64]; p.fb.hw.picture = (uint8_t *)screen; p.fb.fFrameBuffer = other; p.panic(); CHECK(text()); }
	{ PC p(kFBIntelGen12); gone = true; s = p.panic(); CHECK(untouched() && wrote.empty() && s < .01); }
	{ PC p(kFBIntelGen12); deaf = true; p.call(kPEPanicDiagnosticsDone); CHECK(untouched()); }
	{ PC p(kFBAmd); p.panic(); CHECK(p.amd.p.d.homed); }
	{ PC p(kFBAmd); p.amd.p.d.dies = true; s = p.panic(); CHECK(untouched() && s < .01); }
	for (int i = 0; i < 5; i++) { PC p(kFBAmd); (i == 0 ? p.amd.stopped : i == 1 ? p.amd.away : i == 2 ? p.amd.dark : p.amd.hold) = i < 4; p.amd.p.d.taken = i != 4; s = p.panic(); CHECK(untouched() && !p.amd.p.d.homed && s < .01); }
	// the hold: in all, not for each. Another driver has waited before us, and two screens of ours
	{ PC p(kFBBochs); p.call(kPEPanicDiagnosticsDone); now += 60000000000ull; const uint64_t t0 = now; p.call(kPEPanicRestartCPU); CHECK(now - t0 < 50000000 && text()); }
	{ PC p(kFBBochs); AnathemaPanicText *b = panicTextStart(nullptr, &p.fb, AnathemaFB::panicScreen); const uint64_t t0 = now; p.panic(); CHECK(!b->callPlatformFunction(&p.fn, false, nullptr, (void *)(uintptr_t)kPEPanicRestartCPU, nullptr, nullptr)); CHECK(now - t0 < 60100000000ull); AnathemaPanicText *x = b; panicTextStop(b); delete x; }
	{ PC p(kFBBochs, 0); s = p.panic(); CHECK(s < .01); CHECK((row(1) + row(2) + row(3)).find("by itself now") != std::string::npos); }
	{ PC p(kFBBochs, 7); s = p.panic(); CHECK(s > 6 && s <= 7.001); }
	{ PC p(kFBBochs, 100000); step = 200000; s = p.panic(); CHECK(s > 590 && s <= 600.001); }
	// the clock stands still, or stops while it waits
	{ PC p(kFBBochs); step = 0; p.panic(); CHECK(text() && reads < 30000000); }
	{ PC p(kFBBochs); coarse = 10; s = p.panic(); CHECK(s > 58 && s <= 60.001 && reads > 3 * kPanicStill / 2); }
	// the kernel calls it for a panic only, and after stop() not at all
	{ PC p(kFBBochs); OSSymbol o{"IOPlatformHaltRestartAction"}; CHECK(p.t->callPlatformFunction(&o, false, nullptr, (void *)(uintptr_t)kPERestartCPU, nullptr, nullptr) == kIOReturnUnsupported); CHECK(untouched() && now < 1100000); }
	{ PC p(kFBIntelHSW); AnathemaPanicText *x = p.t; panicTextStop(p.t); p.t = x; s = p.panic(); CHECK(untouched() && !touched && s < .01); }
	// the drawing has crashed: not once more
	{ PC p(kFBBochs); p.t->inside = true; s = p.panic(); CHECK(untouched() && s < .01); }
	// a log that is none, too long a log, a card that takes the picture too slowly
	{ PC p(kFBBochs); debug_buf_ptr = debug_buf_base; p.panic(); CHECK(row(5).find("(the kernel's panic log is empty)") == 0); }
	{ PC p(kFBBochs); debug_buf_ptr = debug_buf_base + kPanicLog + 1; p.panic(); CHECK(row(5).find("(the kernel's panic log is empty)") == 0); }
	{ PC p(kFBBochs); debug_buf_base = nullptr; p.panic(); CHECK(row(5).find("(the kernel's panic log is empty)") == 0); }
	{ PC p(kFBBochs); debug_buf_ptr = logText + 5; p.panic(); CHECK(row(5) == "panic"); for (uint32_t y = 6 * 16; y < H; y++) for (uint32_t x = 0; x < W; x++) CHECK(!screen[y * (ROW / 4) + x]); }
	// a log that fills its memory to the last byte: what lies behind it belongs to nobody
	{ PC p(kFBBochs); char *m = (char *)mmap(nullptr, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); CHECK(m != MAP_FAILED && !mprotect(m + 4096, 4096, PROT_NONE));
	  memset(m, 'x', 4096); debug_buf_base = m + 4096 - 45; debug_buf_ptr = m + 4096; p.panic(); CHECK(row(5) == std::string(40, 'x') && row(6) == "xxxxx"); munmap(m, 8192); }
	// a screen with fewer rows than the headline needs
	{ PC p(kFBBochs); p.fb.hw.modes[0].srcH = 16; p.panic(); CHECK(screen[0] == 0); for (uint32_t y = 16; y < H; y++) CHECK(screen[y * (ROW / 4)] == 0x55555555); }
	{ PC p(kFBBochs); memset(logText, 'x', sizeof logText); debug_buf_ptr = logText + sizeof logText; p.panic(); CHECK(row(9) == std::string(40, 'x')); }
	{ PC p(kFBBochs); step = 1500000000; p.call(kPEPanicDiagnosticsDone); CHECK(!drawnAny); step = 20000; const uint64_t t0 = now; p.t->show = [](void *, PanicScreen *) { return false; }; p.call(kPEPanicRestartCPU); CHECK(now - t0 < 50000000); }
	puts("panic_text_test: all ok");
}
