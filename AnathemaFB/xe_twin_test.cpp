// Host test of the surface twins on Intel Xe: AnathemaFB.cpp's own table, show, release and calls (glue_parts.sh cuts them out) on hw_gen12.cpp's
// own flip, with the Metal layer's side of it (texture.mm, readbackSurfaceIn) in a few lines. A picture is a number that only grows. The rule:
// the screen never goes back to an older picture, and it has the newest one after at most three frames.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wreturn-type"
#define main gen12_main
#include "gen12_test.cpp"
#undef main
#pragma GCC diagnostic pop
#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>
#pragma GCC diagnostic ignored "-Wunused-variable"

struct IOLock { bool held; };
static void IOLockLock(IOLock *l) { CHECK(!l->held); l->held = true; }
static void IOLockUnlock(IOLock *l) { CHECK(l->held); l->held = false; }
static uint64_t clockNs = 1000000000000ull;
#define mach_absolute_time() clockNs
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
enum { kIOReturnBadArgument = 100, kIOReturnNotReady };
struct OSSymbol { std::string s; bool isEqualTo(const char *o) const { return s == o; } };
struct AnaScanoutFrame { uint32_t sid, w, h, stride; OSObject *surface; IOMemoryDescriptor *md; uint64_t mdOffset, seq; uint32_t addressFormat, compression; };
class IOService {};
#if __has_include("../shared/xe_twin.h")
#include "../shared/xe_twin.h"
#endif
#if __has_include("../shared/twin_room.h")
#include "../shared/twin_room.h"
#endif
[[maybe_unused]] static bool gMarksAsked;
#include "xe_table.inc"

struct AnathemaFB : IOService {
	FBHW hw; bool shadow = true, poweredOff = false;
	IOReturn show(AnaScanoutFrame *f) {
		AnathemaFB *fb = this;
#include "xe_show.inc"
		return kIOReturnUnsupported;
	}
	void release() {
		AnathemaFB *fb = this;
#include "xe_release.inc"
	}
	IOReturn call(const char *what, void *p1, void *p2) {
		const OSSymbol sym{what}, *name = &sym;
#include "xe_calls.inc"
		return kIOReturnUnsupported;
	}
};

static AnathemaFB fb;
static IOPCIDevice pci;
static const uint32_t kW = 1920, kH = 1080, kRow = 7680;
static const uint64_t kBytes = kRow * kH;
static uint64_t nextPA = 0x100000000ull;
static std::map<IOMemoryDescriptor *, int> picture;    // what each memory holds
static int screen, newest;                             // on the screen; the last one drawn
static bool switchedOff;                               // debug.anathema_xetwin=0, as AnathemaXe passes calls on then

static int memories, freed;
struct Counted : IOMemoryDescriptor { using IOMemoryDescriptor::IOMemoryDescriptor; ~Counted() { freed++; } };
static IOMemoryDescriptor *memory(uint64_t at = 0) { auto *m = new Counted(at ? at : nextPA, kBytes); nextPA += 0x1000000; picture[m] = 0; memories++; return m; }
static void gone(IOMemoryDescriptor *m) { picture.erase(m); m->release(); }

static int sets;                                       // SET calls so far
static uint32_t ask(uint32_t op, uint32_t sid, IOMemoryDescriptor *md = nullptr, uint64_t size = kBytes, uint32_t row = kRow)
{
	if (switchedOff && op != 2) return 0;
	AnaIntelTwinReq r = {};
	r.sid = sid; r.md = md; r.size = size; r.stride = row;
	sets += op == 1;
	return fb.call("AnathemaFBSurfaceTwin", (void *)(uintptr_t)op, &r) ? 0 : r.state;
}

// The layer keeps the images with a twin, at most four: after a SET that went well the one SET longest ago gives way, its picture goes
// into the pages and its twin is cleared. A kept image holds its IOSurface, so its number is not used again before that.
struct Surface;
static std::vector<Surface *> kept;
struct Surface {
	uint32_t sid, w, h; IOMemoryDescriptor *pages, *twin; bool layer, twinSet = false, lost = false;
	int copied = 0, evicted = 0;                       // frames that went into the pages; twins lost to another surface
	explicit Surface(uint32_t id, uint64_t twinAt = 0, bool gpu = true, uint32_t wide = kW, uint32_t high = kH)
		: sid(id), w(wide), h(high), pages(memory()), twin(memory(twinAt)), layer(gpu) {}
	~Surface() { kept.erase(std::remove(kept.begin(), kept.end(), this), kept.end()); gone(pages); gone(twin); }
	void untwin() {
		if (!twinSet) return;
		picture[pages] = picture[twin]; copied++;
		ask(2, sid); twinSet = false; evicted++;
	}
	void keep() {
		kept.erase(std::remove(kept.begin(), kept.end(), this), kept.end());
		kept.push_back(this);
		if (kept.size() <= 4) return;
		Surface *old = kept.front();
		kept.erase(kept.begin());
		old->untwin();
	}
	void draw() {
		const int n = ++newest;
		if (!layer) { picture[pages] = n; return; }       // drawn by the processor: nobody asks about a twin
		const uint32_t state = ask(0, sid);
		if (twinSet && !(state & 2)) twinSet = false, lost = true;
		if (state) { picture[twin] = n; if (twinSet) return; }
		picture[pages] = n; copied++;
		if (state && (twinSet = ask(1, sid, twin, (uint64_t)row() * h, row()) & 2)) keep();
		if (lost) { if (!twinSet) ask(2, sid); lost = false; }
	}
	uint32_t row() const { return (w * 4 + 63) & ~63u; }
	void show() {
		clockNs += 16000000;
		AnaScanoutFrame f = {sid, w, h, row(), nullptr, pages, 0, 0, 0, 0};
		const IOReturn r = fb.show(&f);
		int now = screen;
		if (r) now = picture[pages];                       // the accelerator copies the pages
		else if (f.seq) {
			const uint64_t e = reg(kEntries + (reg(0x7019c) - 0x40000000) / 4096 * 8) | (uint64_t)reg(kEntries + (reg(0x7019c) - 0x40000000) / 4096 * 8 + 4) << 32;
			now = -1;
			for (auto &p : picture) if (p.first->pa == (e & 0x7ffffff000ull)) now = p.second;
			reg(0x701ac) = reg(0x7019c);
			CHECK(now >= 0);                               // memory that is still somebody's
		}
		if (now < screen) printf("surface %u: picture %d on the screen after %d\n", sid, now, screen), exit(1);
		screen = now;
	}
	void frame() { draw(); show(); }
};
static void current(const char *what) { if (screen != newest) printf("%s: picture %d on the screen, %d was drawn\n", what, screen, newest), exit(1); }

static void begin()
{
	start(&fb.hw, &pci);
	gMarksLock = new IOLock();
	fb.poweredOff = switchedOff = false;
	for (uint32_t sid = 0; sid < 64; sid++) ask(2, sid);
	clockNs += 60000000000ull;
	newest = screen = sets = memories = freed = 0;
}
// every surface is a new one of this size (0: 1920x1080, 1: 1280x720), as WindowServer makes them after a change
typedef std::vector<std::unique_ptr<Surface>> Surfaces;
static Surfaces make(std::initializer_list<uint32_t> sids, int mode)
{
	Surfaces v;
	for (uint32_t sid : sids) v.emplace_back(new Surface(sid, 0, true, mode ? 1280 : kW, mode ? 720 : kH));
	return v;
}
static void change(int mode) { CHECK(gen12SetMode(&fb.hw, mode)); clockNs += 1500000000; }    // the screen is dark for longer than that
static void run(const Surfaces &v, int rounds) { for (int i = 0; i < rounds; i++) for (auto &s : v) s->frame(); current("in turn"); }
// after some rounds everything that is shown has a twin, and nothing is copied or set any more
static void settled(const Surfaces &v)
{
	run(v, 10);
	int before = sets;
	for (auto &s : v) { CHECK(s->twinSet); before += s->copied; }
	run(v, 20);
	int after = sets;
	for (auto &s : v) after += s->copied;
	CHECK(after == before);
}
static void finish() { fb.release(); fb.call("AnathemaFBSurfaceTwinDrop", nullptr, nullptr); delete gMarksLock; gMarksLock = nullptr; CHECK(!bound() && kept.empty() && freed == memories); }

static int only;
#define CASE(n, name) for (bool go = !only || only == (n); go && (printf("  %s\n", name), fflush(stdout), begin(), true); finish(), go = false)

int main(int argc, char **argv)
{
	only = argc > 1 ? atoi(argv[1]) : 0;
	CASE(1, "three surfaces in turn: shown from their twins, nothing in the pages any more") {
		Surface a(1), b(2), c(3);
		for (int i = 0; i < 30; i++) { a.frame(); b.frame(); c.frame(); current("in turn"); }
		CHECK(a.twinSet && b.twinSet && c.twinSet && picture[a.pages] < 10);
	}
	CASE(2, "switched off while twins are shown, and on again") {
		Surface a(1), b(2);
		for (int i = 0; i < 5; i++) a.frame(), b.frame();
		CHECK(a.twinSet);
		switchedOff = true;
		for (int i = 0; i < 3; i++) a.frame(), b.frame();
		current("switched off"); CHECK(!a.twinSet && picture[a.pages] > picture[a.twin]);
		switchedOff = false;
		for (int i = 0; i < 5; i++) a.frame(), b.frame();
		current("on again"); CHECK(a.twinSet);
	}
	CASE(3, "a twin that is set, then a frame of another size than the screen's") {
		Surface a(1);
		for (int i = 0; i < 5; i++) a.frame();
		CHECK(a.twinSet);
		CHECK(gen12SetMode(&fb.hw, 1));
		for (int i = 0; i < 3; i++) a.frame();
		current("another size");
		CHECK(gen12SetMode(&fb.hw, 0));
		for (int i = 0; i < 6; i++) a.frame();
		current("back again"); CHECK(a.twinSet);
	}
	CASE(4, "the pipe is closed and opened: the frame that was drawn before is shown again") {
		Surface a(1);
		for (int i = 0; i < 5; i++) a.frame();
		fb.release();
		a.show(); current("opened again");
		for (int i = 0; i < 3; i++) a.frame();
		current("opened again");
	}
	CASE(5, "the machine sleeps while twins are shown") {
		Surface a(1);
		for (int i = 0; i < 5; i++) a.frame();
		fb.poweredOff = true; a.draw(); fb.poweredOff = false;
		for (int i = 0; i < 3; i++) a.frame();
		current("awake");
	}
	CASE(6, "a twin's memory is given back while it is shown") {
		Surface a(1);
		for (int i = 0; i < 5; i++) a.frame();
		CHECK(!fb.call("AnathemaFBSurfaceTwinDrop", a.twin, nullptr));
		CHECK(a.twin->wired);                              // the display keeps it until it shows something else
		a.show();
		for (int i = 0; i < 3; i++) a.frame();
		current("given back");
	}
	CASE(7, "the display server dies with four twins; the next one gets the same numbers, and draws one of them without the GPU") {
		{ Surface a(1), b(2), c(3), d(4);
		  for (int i = 0; i < 5; i++) { a.frame(); b.frame(); c.frame(); d.frame(); }
		  CHECK(d.twinSet);
		  for (Surface *s : {&a, &b, &c, &d}) fb.call("AnathemaFBSurfaceTwinDrop", s->twin, nullptr);
		  fb.call("AnathemaFBSurfaceTwinDrop", nullptr, nullptr); }
		Surface a(1, 0, false), b(9);
		for (int i = 0; i < 5; i++) { a.frame(); current("the next server"); b.frame(); }
		current("the next server"); CHECK(b.twinSet);
	}
	CASE(8, "calls with values that do not fit") {
		Surface a(1); a.frame();
		auto set = [&](uint32_t sid, uint64_t off, uint64_t size, uint32_t stride, IOMemoryDescriptor *md) { AnaIntelTwinReq r = {}; r.sid = sid; r.off = off; r.size = size; r.stride = stride; r.md = md; return fb.call("AnathemaFBSurfaceTwin", (void *)1, &r); };
		CHECK(set(0, 0, kBytes, kRow, a.twin) && set(1, 0, kBytes, kRow, nullptr) && set(1, 1, kBytes - 4096, kRow, a.twin) && set(1, 4096, kBytes, kRow, a.twin) &&
		      set(1, ~4095ull, kBytes, kRow, a.twin) && set(1, 0, kBytes, 7681, a.twin) && set(1, 0, 4096, kRow, a.twin) && set(1, 0, 0, kRow, a.twin) && set(1, 0, kBytes, 0, a.twin));
		CHECK(set(77, 0, kBytes, kRow, a.twin));           // never on the screen
		CHECK(!set(1, 0, kRow, kRow, a.twin));             // too short for the screen: never shown
		const int was = screen; a.show(); CHECK(screen == was);
		CHECK(!fb.call("AnathemaFBSurfaceTwin", (void *)2, [] { static AnaIntelTwinReq r; r.sid = 1; return &r; }()));
	}
	CASE(9, "another size and back with new surfaces: they get twins, too") {
		Surfaces a = make({3, 19}, 0), b = make({14, 23}, 1), c = make({31, 32}, 0);
		settled(a);
		change(1); settled(b);
		change(0); settled(c);
	}
	CASE(10, "many changes of the size, always new surfaces") {
		std::vector<Surfaces> all;
		uint32_t sid = 1;
		for (int i = 0; i < 12; i++, sid += 3) {
			change(i & 1);
			all.push_back(make({sid, sid + 1, sid + 2}, i & 1));
			settled(all.back());
		}
	}
	CASE(11, "the same surfaces in both sizes, back and forth") {
		Surfaces a = make({1, 2, 3}, 0), b = make({4, 5, 6}, 1);
		for (int i = 0; i < 6; i++) { change(0); settled(a); change(1); settled(b); }
	}
	CASE(12, "a number again, in another size, after its surface is gone") {
		Surfaces a = make({1, 2}, 0), b = make({3, 4, 5, 6}, 1);
		settled(a);
		change(1); settled(b);                             // 1 and 2 had to give way, so they can go
		CHECK(!a[0]->twinSet && !a[1]->twinSet);
		a.clear();
		Surfaces c = make({1, 2}, 1);
		clockNs += 1500000000;
		settled(c);
	}
	CASE(13, "more surfaces in turn than there can be twins: the others are copied, and nobody takes a twin from one that is shown") {
		Surfaces v = make({1, 2, 3, 4, 5, 6}, 0);
		run(v, 10);
		int twins = 0;
		for (auto &s : v) { twins += s->twinSet; CHECK(!s->evicted); }
		CHECK(twins == 4);
		const int before = sets;
		run(v, 20);
		CHECK(sets == before);                             // and those without one do not ask for it at every frame
		for (auto &s : v) CHECK(!s->evicted);
		clockNs += 1500000000;                             // four of them are not shown any more
		Surfaces w; w.push_back(std::move(v[4])); w.push_back(std::move(v[5]));
		settled(w);
	}
	CASE(14, "the display server dies after a change of the size; the next one gets the same numbers") {
		for (int i = 0; i < 4; i++) {
			{ Surfaces a = make({1, 2, 3}, 0), b = make({4, 5, 6}, 1);
			  change(0); settled(a); change(1); settled(b);
			  for (auto *v : {&a, &b}) for (auto &s : *v) fb.call("AnathemaFBSurfaceTwinDrop", s->twin, nullptr);
			  fb.call("AnathemaFBSurfaceTwinDrop", nullptr, nullptr); }
			change(0);
		}
		Surfaces a = make({1, 2, 3}, 0);
		settled(a);
	}
	CASE(15, "memory the display engine cannot reach: the pages again, without an old picture in between") {
		Surface a(1, 1ull << 39), b(2);
		for (int i = 0; i < 4; i++) { a.frame(); b.frame(); }
		for (int i = 0; i < 4; i++) { a.frame(); current("refused"); b.frame(); current("refused"); }
		CHECK(!a.twinSet && !b.twinSet);                   // and no more of them on this boot, so this case is the last one
	}
	CHECK(picture.empty());
	printf("xe twins: ok\n");
}
