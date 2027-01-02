// What is seen after the PC's sleep, and after the display's? The pretend Cezanne (cez_panel_test.cpp's fixture) as somebody in front of the panel sees it, looked
// at after every register write and every step of the clock. In three stretches: until the driver is called (none of its code runs then; the 300 ms are assumed),
// its wake until the display is to be on, and from there.
// RED: a picture from before, at any time; anything lit in a background wake; dark for more than 2.1 s after the display was asked for (3.0 s where the memory is slow and the old picture in it); or not the new picture at last.
// BLACK: nothing old, but the panel was lit with nothing to see: by the firmware before the driver runs, or because no new picture came. Counted for itself.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
static void (*onSet)(const void *, size_t);
static void *slowSet(void *p, int c, size_t n) { memset(p, c, n); if (onSet) onSet(p, n); return p; }
static uint32_t slowGet(const void *);
#define AMD_SPOT(p) slowGet(p)
#define main panelMain
#define memset slowSet
#include "cez_panel_test.cpp"
#undef memset
#undef main
// The processor writes this chip's memory slowly where it isn't write-combined: a Radeon laptop took 1.3 s for 8100 KB, 0.96 s on average. 0: in no time
static uint64_t perKB;
static void slow(const void *p, size_t n)
{
	if ((const uint8_t *)p < mem.data() || (const uint8_t *)p >= mem.data() + CEZ_VRAM) return;
	ns += n * perKB / 1024;
	if (onStep) onStep();
}
static uint64_t perRead;                                  // ns
static uint32_t slowGet(const void *p) { ns += perRead; if (perRead && onStep) onStep(); return *(const volatile uint32_t *)p; }
enum Look { kDark, kBlack, kOld, kNew };
static uint64_t last, span[3][4], asked, litAt;
static int part;
static const uint64_t kFirstWrite = 100000;               // the firmware's light until the driver's first write
static int parts, tooSlow, longest, slowest;                                // ms from the new picture to the light
static uint32_t newest;                                   // the new picture's colour, once there is one
static bool shows(const struct cez_panel &p, uint32_t c)
{
	uint32_t same = 0;
	for (uint32_t y = 0; y < H; y += 50) same += ((*(uint32_t *)(mem.data() + p.offset + (uint64_t)y * p.stride) ^ dot(c, 0, y)) & 0xffffff) == 0;
	return same > 2;
}
static Look look()
{
	const struct cez_panel p = panel();
	if (!p.lit || (!p.lamp && !external)) return kDark;
	for (uint32_t c : {77u, 1u}) if (shows(p, c)) return kOld;
	if (newest && shows(p, newest)) return kNew;
	return external && part == 1 ? kDark : kBlack;      // a monitor's only darkness is a black picture
}
static void watch()
{
	static Look was;
	span[part][was] += ns - last;
	was = look();
	if (!span[part][was]) span[part][was] = 1;               // seen, if only for a moment
	if (asked && !litAt && was != kDark && !(external && was == kBlack)) litAt = ns;
	last = ns;
}
struct Case {
	const char *name;
	bool goes, lit, asleep, firmware, software;           // the chip's power goes (radeonsleep=3); a full wake; the display slept before; who draws
	bool outside;                                         // an external screen
	int frame;                                            // the first new picture so many ms after the display was asked for; -1: never
	int family;                                           // IOFramebuffer after the driver's wake: 1 paints the firmware's screen black, 2 puts the old picture back
	int again;                                            // so many ms after "on" the PC sleeps once more, and wakes the same way
	bool lid;                                             // closed 500 ms after "on": dark from then on
	bool displayOnly;                                     // no sleep of the PC at all
	bool soon;                                            // asleep 300 ms after the first picture
};
static void rest(const Case &k)
{
	if (k.goes) OK(amdSleep(&h, true)); else OK(amdRest(&h));
	newest = 0; part = 0; last = ns; asked = litAt = 0; onStep = watch;
	if (k.firmware) cez_reset(chip, 1);
	onStep(); for (int i = 0; i < 300; i++) pass(1000);
	part = k.lit ? 2 : 1;
	const uint64_t called = ns;
	k.goes ? amdWake(&h, k.lit) : amdRise(&h, k.lit);
	if (k.lit) { asked = called; watch(); }          // the firmware's light until the driver's first write counts as what was seen, not as lit
	if (k.family == 1) for (uint32_t y = 0; y < H; y += H / 8) { memset(mem.p + HOME + (uint64_t)y * ROW, 0, (size_t)ROW * (H - y < H / 8 ? H - y : H / 8)); live(5); }
	if (k.family == 2) software(77);
	if (k.lit) return;
	live(1500);
	part = 2; asked = ns; amdPower(&h, true);
}
static int run(const Case &k, int *blacks)
{
	static char name[160];
	snprintf(name, sizeof name, "%s%s%s%s%s", k.name, k.displayOnly ? "" : k.goes ? ", power goes" : ", power stays", k.displayOnly ? "" : k.lit ? ", full wake" : ", background first",
	         k.asleep ? ", display slept before" : "", k.software ? ", software draws" : "");
	memset(span, 0, sizeof span); newest = 0; external = k.outside;
	const int was = bad;
	OK(up(name)); software(77); amdFlipServer(&h, !k.software);
	if (!k.software) OK(show(1));
	live(perKB && !k.soon ? 15000 : 300);                 // the firmware's screen goes black behind the desktop meanwhile
	if (k.asleep) { OK(amdPower(&h, false)); live(300); }
	if (k.displayOnly) {
		part = 2; last = ns; asked = litAt = 0; onStep = watch; watch(); memset(span, 0, sizeof span);
		asked = ns; OK(amdPower(&h, true));
	} else rest(k);
	if (k.again) { live(k.again); onStep = nullptr; rest(k); }
	if (k.lid) { live(500); OK(amdPower(&h, false)); live(3000); OK(look() == kDark || (external && black())); OK(!litAt); asked = ns; litAt = 0; OK(amdPower(&h, true)); }
	const uint64_t on = asked;
	uint64_t drawnAt = on;
	if (k.frame >= 0) {
		live(k.frame); newest = 9; drawnAt = ns;              // painting takes its own time on top of live()'s
		if (k.software) software(9); else OK(show(9));
		live(700);
	}
	live(3000);
	onStep = nullptr;
	const int late = litAt ? (int)((litAt - on) / 1000000) : -1, limit = k.frame < 0 ? (perKB && (k.software || k.family == 2) ? 3000 : 2100) : (int)((drawnAt - on) / 1000000) + (k.software ? 100 : 50);
	if (k.frame < 0 && late > longest) longest = late;
	if (k.frame >= 0 && late - (int)((drawnAt - on) / 1000000) > slowest) slowest = late - (int)((drawnAt - on) / 1000000);
	const bool end = k.frame < 0 || (seen(9) && (external || panel().lamp));
	// without a new picture the display's sleep alone leaves what software drew, and that is lit after the 2 s
	const bool old = span[0][kOld] || span[1][kOld] || span[2][kOld];
	const bool early = k.frame < 0 ? late < 2000 && !external : late >= 0 && late < k.frame, darkWake = span[1][kBlack] + span[1][kNew] > kFirstWrite;
	const bool black2 = span[2][kBlack] > kFirstWrite && !external && k.frame >= 0;
	// slow memory, and software draws where the firmware looks (or the pipe began only just now): painted before the sleep, 2 s at most: where that is not enough, what the firmware
	// lights before any driver runs is old in part. Counted for itself, as long as it is only that
	const bool part0 = perKB && (k.software || k.soon || k.again) && span[0][kOld] && (external || span[1][kOld] + span[2][kOld] < kFirstWrite);      // a monitor has no lamp: until the driver has a black picture
	if (part0) parts++, tooSlow += !k.soon;              // just after the first picture both screens are still to be painted: 2 s may not do
	const bool red = (old && !part0) || darkWake || !end || early || black2 || late > limit || (late < 0 && !(external && k.frame < 0)) || bad != was;
	const bool blk = !red && !part0 && (span[0][kBlack] || (k.frame < 0 && span[2][kBlack]));
	*blacks += blk;
	printf("%-5s %-100s before the driver: old %.1f black %.1f | dark wake: old %.1f lit %.1f | after on: old %.1f, black %.1f, lit after %d ms\n", red ? "RED" : part0 ? "PART" : blk ? "BLACK" : "ok", name,
	       span[0][kOld] / 1e6, span[0][kBlack] / 1e6, span[1][kOld] / 1e6, (span[1][kBlack] + span[1][kNew]) / 1e6, span[2][kOld] / 1e6, span[2][kBlack] / 1e6, late);
	down(); external = false;
	return red;
}
// The PC goes to sleep whatever the picture memory and the chip do: 2 s, and what one step takes that had begun
static int lost, painted;                                 // gone after so many 4 KB more
static void losing(const void *p, size_t n) { slow(p, n); painted++; if (lost && !--lost) sw("gone=1"); }
static int always()
{
	static const struct { const char *name; uint64_t kb, read; int gone, limit; } how[] = {
		{"memory that would take 45 s", 5000000, 0, 0, 2030}, {"every 4 KB takes 0.4 s", 100000000, 0, 0, 2410}, {"every answer takes 50 ms", 0, 50000000, 0, 2060}, {"both", 5000000, 50000000, 0, 2080},
		{"the chip gone before", 118000, 50000000, -1, 20}, {"gone at once", 118000, 0, 1, 40}, {"gone after half", 118000, 0, 1000, 530},
	};
	const uint64_t was = perKB; int red = 0;
	for (const auto &w : how) for (int i = 0; i < 8; i++) {
		static char name[120]; snprintf(name, sizeof name, "asleep all the same: %s%s%s%s", w.name, i & 4 ? ", the chip draws" : "", i & 1 ? ", power goes" : ", power stays", i & 2 ? ", display slept before" : "");
		const int b = bad;
		perKB = 0; OK(up(name)); software(77); amdFlipServer(&h, i & 4); if (i & 4) OK(show(1)); live(300);
		if (i & 2) OK(amdPower(&h, false));
		if (!(i & 4)) software(77);
		perKB = w.kb; perRead = w.read; painted = 0; lost = w.gone > 0 ? w.gone : 0; onSet = losing; if (w.gone < 0) sw("gone=1");
		const uint64_t t0 = ns; if (i & 1) amdSleep(&h, true); else amdRest(&h);
		const int took = (int)((ns - t0) / 1000000), steps = painted;
		OK(took <= w.limit); if (w.gone < 0) OK(!steps); if (w.gone > 0) OK(steps < w.gone + 17);
		// well again after the sleep: dark or lit, a new picture comes and the lamp with it
		perKB = perRead = 0; lost = 0; onSet = slow; if (w.gone) sw("gone=0");
		cez_reset(chip, 1); for (int k = 0; k < 300; k++) pass(1000);
		memset(span, 0, sizeof span); part = 2; newest = 0; last = ns; asked = 0; onStep = watch;
		i & 1 ? amdWake(&h, true) : amdRise(&h, true); live(400); if (i & 4) show(9); else software(9);
		newest = 9; live(4000); onStep = nullptr;
		OK(span[2][kOld] <= kFirstWrite);
		const bool end = seen(9) && panel().lamp, r = !end || bad != b; red += r;
		printf("%-5s %-100s asleep after %d ms, %d KB painted; a new picture afterwards: %s, lamp %u, old lit %.1f ms\n", r ? "RED" : "ok", name, took, steps * 4, end ? "lit" : "NO", panel().lamp, span[2][kOld] / 1e6);
		down();
	}
	perKB = was; return red;
}
int main()
{
	setvbuf(stdout, nullptr, _IOLBF, 0);
	if (const char *e = getenv("PERKB")) perKB = (uint64_t)atoll(e);
	onSet = slow;
	int red = 0, blacks = 0, n = 0;
	auto go = [&](Case k) { n++; red += run(k, &blacks); };
	for (int i = 0; i < 32; i++) {
		Case k = {};
		k.name = i & 8 ? "firmware lights nothing" : "firmware lights it"; k.goes = i & 1; k.lit = i & 2; k.asleep = i & 4; k.firmware = !(i & 8); k.software = i & 16; k.frame = 400;
		if (k.goes && !k.firmware) continue;             // the chip without a mode: amdWake gives up, cez_panel_test.cpp has it
		go(k);
	}
	for (int i = 0; i < 8; i++) {
		const bool goes = i & 1, lit = i & 2, soft = i & 4;
		go({"no new picture ever", goes, lit, false, true, soft, false, -1, 1, 0, false, false, false});
		go({"the old one put back, none new", goes, lit, false, true, soft, false, -1, 2, 0, false, false, false});
		go({"the old one put back, then a new one", goes, lit, false, true, soft, false, 900, 2, 0, false, false, false});
		go({"painted black by the family", goes, lit, true, true, soft, false, 300, 1, 0, false, false, false});
		go({"asleep again after 0.7 s", goes, lit, false, true, soft, false, 400, 1, 700, false, false, false});
		go({"lid closed after 0.5 s", goes, lit, false, true, soft, false, 400, 1, 0, true, false, false});
		go({"external screen", goes, lit, i & 1, true, soft, true, 400, 1, 0, false, false, false});
		go({"external screen, no new picture", goes, lit, false, true, soft, true, -1, 1, 0, false, false, false});
	}
	for (int i = 0; i < 4; i++) { Case k = {}; k.name = "asleep just after the first picture"; k.goes = i & 1; k.lit = i & 2; k.firmware = k.soon = true; k.frame = 400; go(k); }
	for (int i = 0; i < 4; i++) go({i & 1 ? "only the display slept" : "only the display slept, no new picture", false, false, true, false, bool(i & 2), false, i & 1 ? 150 : -1, 0, 0, false, true, false});
	const int stuck = always();
	// two screens lit: this driver takes none of them over, and writes nothing. Lit both by the firmware on waking: it doesn't know which is its own and leaves
	// them as they are; what they show is black at least
	twin = true; scene = "two screens from the start"; light(""); probing = true; { const bool took = amdProbe(&h); probing = false; OK(!took && !writes); }
	amdFree(&h); OSSafeReleaseNULL(h.mmioMap); cez_panel_end(chip); OK(clean()); free(chip); free(mem.p); twin = false;
	for (int goes = 0; goes < 2; goes++) for (int lit = 0; lit < 2; lit++) {
		OK(up(goes ? "a second screen after the sleep, power goes" : "a second screen after the sleep, power stays")); software(77); amdFlipServer(&h, true); OK(show(1)); live(perKB ? 15000 : 300);
		if (goes) OK(amdSleep(&h, true)); else OK(amdRest(&h));
		cez_reset(chip, 1); twin = true; newest = 0; part = 0; last = ns; asked = litAt = 0; memset(span, 0, sizeof span); onStep = watch; watch();
		OK(!(goes ? amdWake(&h, lit) : amdRise(&h, lit))); live(1500); if (!lit) amdPower(&h, true); live(3000);
		onStep = nullptr; twin = false; n++;
		const bool old = span[0][kOld]; red += old; blacks += !old && span[0][kBlack];
		printf("%-5s %s, %s: old %.1f, black %.1f, NOT taken over again\n", old ? "RED" : "BLACK", scene, lit ? "full wake" : "background first", span[0][kOld] / 1e6, span[0][kBlack] / 1e6);
		live(1500); down();
	}
	printf("%d wakes: %d red, %d old in part before the driver runs, %d lit black with nothing to show, %d good; %d other faults; lit at most %d ms after the new picture, %d ms after \"on\" without one\n", n, red, parts, blacks, n - red - parts - blacks, bad, slowest, longest);
	printf("asleep in any case: %d red\n", stuck);
	return red || stuck || bad || (tooSlow && perKB <= 160000);
}
