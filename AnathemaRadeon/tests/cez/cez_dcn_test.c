/* SPDX-License-Identifier: MIT */
/* The display's rules one by one, without a driver: only the model and a clock that the test moves. Then every rule and every fault switch is
 * broken on purpose, one at a time, and at least one check has to notice. */
#include <unistd.h>
#include "cez_int.h"
#include "cez_dcn_mutants.h"

/* the two panels, by numbers of their own: the real one, and the invented one. All checks run on both */
static const struct { const char *how; uint64_t ht, vt, clock; unsigned int vbs, vbe, latch, hz, longest, bl, bl_level, otg, flip; } panels[2] = {
	{ NULL, 2080, 1271, 317250000, 1268, 68, 56, 120, 71, 0xc00056ea, 22784, 0x80011301, 0x04100000 },
	{ "panel=1,inuse=1", 2200, 1245, 164340000, 1241, 41, 12, 60, 45, 0xc000c800, 52429, 0x11001, 0 } }, *pan = panels;
#define HTOTAL pan->ht
#define VTOTAL pan->vt
#define VBS pan->vbs		/* the first line of the vertical blank */
#define VBE pan->vbe		/* the first line drawn */
#define LINE_AFTER_VSYNC pan->latch	/* V_BLANK_END - VSTARTUP + 1 */
#define SCREEN 0x8d0000u
#define UF 0x80000000u		/* clears the underflow bits */
#define LINES "AnathemaRadeon: guard: 3 screens of 0x8d0000 bytes for flips at VRAM 0x8d0000\n"

static struct cez *chip;
static uint8_t *vram;
static uint64_t now;
static unsigned int errs, bad, checks;
static int loud = 1;
static char last[300], note[300];
static unsigned int notes;

/* the machine has only the interrupt ring */
#define RING 0x100000u
#define RINGSIZE 4096u
static uint32_t ring[RINGSIZE / 4];
static unsigned int irqs, kicks;

static int
t_dma(void *x, uint64_t pa, void *b, unsigned int n, int w)
{
	if (!w || pa < RING || pa + n > RING + RINGSIZE)
		return (-1);
	memcpy((char *)ring + (pa - RING), b, n);
	return (0);
}

static void t_irq(void *x) { irqs++; }
static void t_kick(void *x) { kicks++; }
static void t_error(void *x, const char *s) { errs++; snprintf(last, sizeof(last), "%s", s); }
static uint64_t t_now(void *x) { return (now); }
static void t_note(void *x, const char *s) { notes++; snprintf(note, sizeof(note), "%s", s); }

static void saved(void);
static uint32_t rd(uint32_t reg) { saved(); return (cez_mmio_read(chip, reg * 4)); }
static void wr(uint32_t reg, uint32_t v) { saved(); cez_mmio_write(chip, reg * 4, v); }

static void
check_(int ok, const char *what, int line)
{
	checks++;
	if (ok)
		return;
	bad++;
	if (loud)
		printf("  WRONG, line %d: %s (last error of the chip: %s)\n", line, what, last);
}
#define CHECK(x) check_(!!(x), #x, __LINE__)
/* what the chip must refuse, with a word of the reason */
#define REFUSED(word, ...) do { unsigned int e_ = errs; last[0] = 0; __VA_ARGS__; check_(errs == e_ + 1 && strstr(last, word), "refused: " #__VA_ARGS__, __LINE__); } while (0)

static const struct cez_ops ops = { t_dma, t_irq, t_error, t_kick, t_now, t_note };

/* ---- the chip saved, thrown away and loaded into another one before every `every`th register access ---- */

static unsigned int every, turn, turns;	/* every 0: not at all */
static size_t hole, hole_len;		/* planted: these bytes of both chips are left out of what was saved */

static void
save(const struct cez *c, uint8_t *b)
{
	const size_t head = cez_state_size() - 2 * sizeof(*c);

	cez_save(c, b);
	memset(b + head + hole, 0, hole_len);
	memset(b + head + sizeof(*c) + hole, 0, hole_len);
}

static void
saved(void)
{
	static uint8_t *b;

	if (every == 0 || ++turn % every != 0)
		return;
	turns++;
	if (b == NULL)
		b = malloc(cez_state_size());
	save(chip, b);
	memset(chip, 0xa5, 2 * sizeof(*chip));	/* nobody may still look at it */
	free(chip);
	chip = cez_new(&ops, NULL, vram, 0x80000000ull);
	if (cez_load(chip, b) != NULL)
		abort();
}

/* every byte of the state comes back, except the pointers, and those point into the new chip; and nothing in the file is an address */
static void
t_save(void)
{
	struct cez *a, *b, *x;
	uint8_t *f = malloc(cez_state_size()), *p;
	uint64_t r = 1227, w;
	size_t i, n;
	const char *why;
	int k;

	a = cez_new(&ops, NULL, vram, 0x80000000ull);
	b = cez_new(&ops, NULL, vram, 0x80000000ull);
	for (p = (uint8_t *)a, i = 0; i < 2 * sizeof(*a); i++) {
		r = r * 6364136223846793005ull + 1442695040888963407ull;
		p[i] = (uint8_t)(r >> 56) | 1;	/* never 0, so that whatever is left out shows */
	}
	for (k = 0; k < 2; k++) {
		a[k].op = ops;
		a[k].ctx = NULL;
		a[k].vram = vram;
		a[k].fb_pa = 0x80000000ull;
		a[k].main = k ? a : NULL;
		for (i = 0; i < NRING; i++)
			a[k].ring[i].name = NULL, a[k].ring[i].hq = NULL;
	}
	for (i = 0; i < NRING; i++) {
		struct ring *g = &a->ring[i];

		g->type = i == 0 ? R_GFX : i == NRING - 1 ? R_SDMA : R_COMPUTE;
		g->me = i == 3 ? 2 : 1, g->pipe = 3, g->q = 7, g->depth = 1;
		if (i != 4)
			g->name = i == 0 ? "graphics" : i == NRING - 1 ? "copy" : i == 3 ? "kernel queue" : "compute";
		if (i != 4 && g->type == R_COMPUTE)
			g->hq = &a->hq[g->me][3][7];
	}
	save(a, f);
	for (n = 0, i = 0; i + 8 <= cez_state_size(); i += 4) {
		memcpy(&w, f + i, 8);
		n += (w >= (uintptr_t)a && w < (uintptr_t)(a + 2)) || (w >= (uintptr_t)vram && w < (uintptr_t)vram + CEZ_VRAM) || w == (uintptr_t)a->ring[0].name || w == (uintptr_t)t_now;
	}
	CHECK(n == 0);
	CHECK(cez_load(b, f) == NULL);
	CHECK(b[1].main == b && b->main == NULL && b->vram == vram && b[1].vram == vram && b->op.now_ns == t_now && b[1].op.irq == t_irq);
	for (i = 0; i < NRING; i++) {
		CHECK((a->ring[i].name == NULL) == (b->ring[i].name == NULL) && (a->ring[i].name == NULL || strcmp(a->ring[i].name, b->ring[i].name) == 0));
		CHECK((uint8_t *)b->ring[i].hq - (uint8_t *)b == (uint8_t *)a->ring[i].hq - (uint8_t *)a || (a->ring[i].hq == NULL && b->ring[i].hq == NULL));
		b->ring[i].name = a->ring[i].name;
		b->ring[i].hq = a->ring[i].hq;
	}
	b[1].main = a;
	CHECK(memcmp(a, b, 2 * sizeof(*a)) == 0);
	/* what does not fit is said */
	x = cez_new(&ops, NULL, vram, 0x90000000ull);
	why = cez_load(x, f);
	CHECK(why != NULL && strstr(why, "another address") != NULL);
	a->ring[2].pipe = 4;
	save(a, f);
	CHECK(cez_load(x = (free(x), cez_new(&ops, NULL, vram, 0x80000000ull)), f) != NULL);
	f[4] ^= 8;
	CHECK(strcmp(cez_load(x, f), "the state of another model") == 0);
	free(a), free(b), free(x), free(f);
}

/* a new chip, just lit: frame 0, line 0 */
static void
lit(const char *how)
{
	free(chip);
	now = 5000000000ull;
	errs = notes = irqs = kicks = 0;
	chip = cez_new(&ops, NULL, vram, 0x80000000ull);
	if (pan->how != NULL)
		CHECK(cez_panel_set(chip, pan->how) == 0);
	if (how != NULL)
		CHECK(cez_panel_set(chip, how) == 0);
}

/* to a line of a frame, at the panel's own rate, counted from the lighting */
static void
to(uint64_t frame, uint64_t line)
{
	now = 5000000000ull + (unsigned __int128)((frame * VTOTAL + line) * HTOTAL + 1100) * 1000000000 / pan->clock;
}

static void
flip(uint64_t addr)
{
	wr(DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH, (uint32_t)(addr >> 32));
	wr(DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS, (uint32_t)addr);
}

static int pending(void) { return (rd(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL) >> 8 & 1); }
static uint32_t count(void) { return (rd(DCN_OTG0_OTG_STATUS_FRAME_COUNT)); }

/* dcn21_hubp.c's order: the type (read, change, write), high half, low half */
static void
flip_as(int immediate, uint64_t addr)
{
	wr(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL, (rd(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL) & ~2u) | (uint32_t)immediate << 1);
	flip(addr);
}

static struct cez_panel seen(void) { struct cez_panel p; cez_panel(chip, &p); return (p); }

/* the picture being shown, as the display addresses it; and the register must say so, or 0 where it says nothing */
static uint64_t
inuse(void)
{
	uint64_t a = ((uint64_t)rd(DCN_DCN_VM_FB_LOCATION_BASE) << 24) + seen().offset;
	uint32_t lo = rd(DCN_HUBPREQ0_DCSURF_SURFACE_INUSE);
	uint64_t v = (uint64_t)rd(DCN_HUBPREQ0_DCSURF_SURFACE_INUSE_HIGH) << 32 | lo;

	CHECK(v == (pan->how != NULL && seen().latched ? a : 0));
	return (a);
}

static uint64_t
earliest(void)
{
	uint32_t lo = rd(DCN_HUBPREQ0_DCSURF_SURFACE_EARLIEST_INUSE);

	return ((uint64_t)rd(DCN_HUBPREQ0_DCSURF_SURFACE_EARLIEST_INUSE_HIGH) << 32 | lo);
}

#define BASE 0xf400000000ull
#define AT(k) (BASE + (uint64_t)SCREEN * (k))

static void
t_count(void)
{
	uint64_t k;

	lit(NULL);
	to(0, 1);
	CHECK(count() == 600);
	to(0, VBS + 2);	/* the vertical blank has begun, the sync has not */
	CHECK((rd(DCN_OTG0_OTG_STATUS) & 7) == 1 && count() == 600);
	to(1, 0);
	CHECK((rd(DCN_OTG0_OTG_STATUS) & 7) == 5 && count() == 601);
	for (k = 2; k < 300; k++) {
		to(k, 500);
		CHECK(count() == 600 + k);
	}
	CHECK((rd(DCN_OTG0_OTG_STATUS) & 3) == 2 && (rd(DCN_OTG0_OTG_STATUS_POSITION) & 0x7fff) == 500);
	lit("count=0xfffffe");
	to(1, 5);
	CHECK(count() == 0xffffff);
	to(2, 5);
	CHECK(count() == 0);
	lit("hz=144");
	now += 1000000000ull + 1000;
	CHECK(count() == 744);
	CHECK(errs == 0);
	REFUSED("does not know", rd(DCN_OTG0_OTG_NOM_VERT_POSITION));
}

static void
t_flip(void)
{
	char text[32];

	lit(NULL);
	CHECK(cez_panel_screens(chip, LINES) == 1);
	to(3, 200);
	CHECK(inuse() == BASE && !pending() && seen().offset == 0 && seen().lit);
	flip(AT(1));
	CHECK(pending() && inuse() == BASE && seen().offset == 0);
	to(3, VBS + 2);			/* in the vertical blank, and still the old one */
	CHECK(pending() && inuse() == BASE);
	to(4, 2);			/* counted, and still the old one */
	CHECK(count() == 604 && pending());
	to(4, LINE_AFTER_VSYNC - 1);
	CHECK(pending());
	to(4, LINE_AFTER_VSYNC + 1);
	CHECK(!pending() && inuse() == AT(1) && seen().offset == SCREEN && seen().latched == 1);
	CHECK(earliest() == BASE);	/* AMD's driver waits for this one too */
	to(4, VBE + 1);
	CHECK(earliest() == AT(1));
	/* one written after the point of this frame waits for the next */
	to(5, LINE_AFTER_VSYNC + 1);
	flip(AT(2));
	to(5, 1000);
	CHECK(pending());
	to(6, LINE_AFTER_VSYNC + 1);
	CHECK(!pending() && inuse() == AT(2));
	/* taken over before the sync: the count follows later */
	snprintf(text, sizeof(text), "vstartup=%u", pan->longest - (pan->how ? 1 : 0));
	lit(text);
	cez_panel_screens(chip, LINES);
	to(3, 200);
	flip(AT(3));
	to(3, VBS);
	CHECK(pending());
	to(3, VBS + 2);
	CHECK(!pending() && count() == 603 && inuse() == AT(3));
	/* immediate */
	lit("immediate=1");
	cez_panel_screens(chip, LINES);
	to(3, 200);
	flip(AT(1));
	CHECK(pending());
	to(3, 202);
	CHECK(!pending() && inuse() == AT(1));
	CHECK(errs == 0);
}

#define BUFFER 22	/* lines of 7680 bytes in 164 KB */

static void
t_immediate(void)
{
	int k;

	/* the type is written before each flip, and written again unchanged */
	lit(NULL);
	cez_panel_screens(chip, LINES);
	to(3, 200);
	flip_as(0, AT(1));
	CHECK(pending());
	to(4, 100);
	CHECK(!pending() && inuse() == AT(1));
	/* in the middle of a picture: the next line, no wait for VUPDATE, no new count */
	to(4, 500);
	flip_as(1, AT(2));
	CHECK((rd(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL) & 2) && pending() && inuse() == AT(1));
	to(4, 501);
	CHECK(!pending() && inuse() == AT(2) && count() == 604 && seen().torn == 1);
	/* the old picture is let go of only when nothing read ahead of it is left */
	CHECK(earliest() == AT(1));
	to(4, 500 + BUFFER);
	CHECK(earliest() == AT(1));
	to(4, 501 + BUFFER);
	CHECK(earliest() == AT(2));
	/* the type stays until it is written again; in the blank nothing tears, and it does not wait there either */
	to(4, VBS + 1);
	flip(AT(1));
	to(4, VBS + 2);
	CHECK(!pending() && inuse() == AT(1) && count() == 604 && seen().torn == 1);
	to(5, LINE_AFTER_VSYNC + 5);
	flip(AT(3));
	to(5, LINE_AFTER_VSYNC + 6);
	CHECK(!pending() && inuse() == AT(3) && seen().torn == 1);
	/* the same picture again is no tear; two in one frame are one torn frame */
	to(5, 300);
	flip(AT(3));
	to(5, 400);
	CHECK(!pending() && seen().torn == 1);
	flip(AT(1));
	to(5, 600);
	flip(AT(2));
	to(5, 700);
	CHECK(inuse() == AT(2) && seen().torn == 2);
	/* back to flips with the frame */
	flip_as(0, AT(1));
	to(5, 1000);
	CHECK(pending() && inuse() == AT(2));
	to(6, 100);
	CHECK(!pending() && inuse() == AT(1) && seen().torn == 2);
	/* one after the other: each old one is let go of in its turn, though the newest never rests */
	to(7, 100);
	for (k = 0; k < 40; k++) {
		flip_as(1, AT(1 + k % 3));
		to(7, 102 + 2 * (uint64_t)k);
		CHECK(!pending() && inuse() == AT(1 + k % 3));
	}
	CHECK(earliest() == AT(1 + (39 - BUFFER / 2) % 3));
	CHECK(errs == 0);
	/* what stays forbidden */
	flip(AT(1));
	REFUSED("still pending", flip(AT(2)));
	to(9, 100);
	flip_as(0, AT(1));
	REFUSED("another flip type", wr(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL, pan->flip | 2));
	CHECK(!(rd(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL) & 2) && pending());
	wr(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL, rd(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL));
	to(11, 100);
	wr(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL, pan->flip | 2);
	REFUSED("not at a page", flip(AT(1) + 0x200));
	to(13, 100);
	REFUSED("neither", flip(BASE + 0x10000000));
	/* one that never lands may be given up, with its type */
	lit("noflip=1");
	cez_panel_screens(chip, LINES);
	to(1, 100);
	flip_as(1, AT(1));
	to(4, 100);
	CHECK(pending() && inuse() == BASE && earliest() == BASE);
	flip_as(0, AT(2));
	to(6, 100);
	CHECK(!pending() && inuse() == AT(2) && errs == 0);
	/* blank or without timing */
	lit("dark=2");
	cez_panel_screens(chip, LINES);
	to(1, 100);
	REFUSED("blanked pipe", flip_as(1, AT(1)));
	lit("dark=1");
	cez_panel_screens(chip, LINES);
	REFUSED("without timing", flip_as(1, AT(1)));
	now += 1000000000;
	CHECK(pending());
	/* a torn frame's checksum is that of neither picture; the frame after it is whole again */
	memset(vram + SCREEN, 0x20, SCREEN);
	memset(vram + 2 * SCREEN, 0x30, SCREEN);
	memcpy(vram + 3 * SCREEN, vram + SCREEN, 460 * 7680);		/* by hand what a tear above row 460 shows */
	memset(vram + 3 * SCREEN + 460 * 7680, 0x30, SCREEN - 460 * 7680);
	{
		uint32_t one, two, both;

		lit(NULL);
		cez_panel_screens(chip, LINES);
		wr(DCN_OTG0_OTG_CRC0_WINDOWA_X_CONTROL, 1920 << 16);
		wr(DCN_OTG0_OTG_CRC0_WINDOWA_Y_CONTROL, 1200 << 16);
		wr(DCN_OTG0_OTG_CRC_CNTL, 0x11);
		flip(AT(1));
		to(6, VBS + 1);
		one = rd(DCN_OTG0_OTG_CRC0_DATA_RG);
		flip(AT(3));
		to(8, VBS + 1);
		both = rd(DCN_OTG0_OTG_CRC0_DATA_RG);
		flip(AT(1));
		to(10, VBE + 459);	/* row 459 is drawn, 460 comes from the new address */
		flip_as(1, AT(2));
		to(10, VBS - 1);
		CHECK(rd(DCN_OTG0_OTG_CRC0_DATA_RG) == one);
		to(10, VBS + 1);
		CHECK(rd(DCN_OTG0_OTG_CRC0_DATA_RG) == both);
		to(11, VBS + 1);
		two = rd(DCN_OTG0_OTG_CRC0_DATA_RG);
		CHECK(one != two && one != both && two != both && seen().torn == 1 && errs == 0);
	}
}

/* all that dcn21_hubp.c writes before the picture's own address, in its order; amdgpu_dm_plane.c leaves all of it 0 for a plain RGB picture */
static const uint32_t rest[] = {
	DCN_HUBPREQ0_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH_C, DCN_HUBPREQ0_DCSURF_PRIMARY_META_SURFACE_ADDRESS_C,
	DCN_HUBPREQ0_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH, DCN_HUBPREQ0_DCSURF_PRIMARY_META_SURFACE_ADDRESS,
	DCN_HUBPREQ0_DCSURF_SECONDARY_META_SURFACE_ADDRESS_HIGH, DCN_HUBPREQ0_DCSURF_SECONDARY_META_SURFACE_ADDRESS,
	DCN_HUBPREQ0_DCSURF_SECONDARY_SURFACE_ADDRESS_HIGH, DCN_HUBPREQ0_DCSURF_SECONDARY_SURFACE_ADDRESS,
	DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH_C, DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_C };

static void
before_flip(int immediate)
{
	unsigned int i;

	wr(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL, (rd(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL) & ~0x30002u) | (uint32_t)immediate << 1);
	wr(DCN_HUBPREQ0_VMID_SETTINGS_0, rd(DCN_HUBPREQ0_VMID_SETTINGS_0) & ~0xfu);
	wr(DCN_HUBPREQ0_DCSURF_SURFACE_CONTROL, rd(DCN_HUBPREQ0_DCSURF_SURFACE_CONTROL) & ~0xf1111u);
	for (i = 0; i < sizeof(rest) / sizeof(rest[0]); i++)
		wr(rest[i], 0);
}

static void
t_whole_flip(void)
{
	static const uint32_t tmz[] = { 1, 0x10, 0x100, 0x1000, 0x10000, 0x20000, 0x40000, 0x80000, 0xf1111 };
	static const uint32_t dcc[] = { 2, 4, 0x20, 0x200, 0x400, 0x2000, 0x606 };
	unsigned int i;

	lit(NULL);
	cez_panel_screens(chip, LINES);
	to(3, 200);
	before_flip(0);
	CHECK(!pending() && inuse() == BASE && seen().flips == 0);	/* nothing starts by it */
	flip(AT(1));
	CHECK(pending());
	to(4, 100);
	CHECK(!pending() && inuse() == AT(1));
	to(4, 500);
	before_flip(1);
	flip(AT(2));
	to(4, 501);
	CHECK(!pending() && inuse() == AT(2) && seen().torn == 1);
	to(5, 100);
	before_flip(0);
	flip(AT(3));
	to(6, 100);
	CHECK(!pending() && inuse() == AT(3) && seen().flips == 3 && seen().latched == 3 && errs == 0);
	/* it does not stand in for the picture's own high half */
	before_flip(0);
	REFUSED("without the high", wr(DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS, (uint32_t)AT(1)));
	to(8, 100);
	/* anything but a plain picture, each with its own words, and not kept */
	for (i = 1; i < 16; i++)
		REFUSED("VMID 0 only", wr(DCN_HUBPREQ0_VMID_SETTINGS_0, i));
	REFUSED("write to the display", wr(DCN_HUBPREQ0_VMID_SETTINGS_0, 0x10));
	for (i = 0; i < sizeof(tmz) / sizeof(tmz[0]); i++)
		REFUSED("protected memory", wr(DCN_HUBPREQ0_DCSURF_SURFACE_CONTROL, tmz[i]));
	for (i = 0; i < sizeof(dcc) / sizeof(dcc[0]); i++)
		REFUSED("DCC for a picture", wr(DCN_HUBPREQ0_DCSURF_SURFACE_CONTROL, dcc[i]));
	REFUSED("write to the display", wr(DCN_HUBPREQ0_DCSURF_SURFACE_CONTROL, 8));
	for (i = 0; i < sizeof(rest) / sizeof(rest[0]); i++) {
		REFUSED(i < 6 ? "meta address without DCC" : i < 8 ? "without stereo" : "chroma address", wr(rest[i], i & 1 ? 0x1000 : 0xf5));
		CHECK(rd(rest[i]) == 0);
	}
	CHECK(rd(DCN_HUBPREQ0_VMID_SETTINGS_0) == 0 && rd(DCN_HUBPREQ0_DCSURF_SURFACE_CONTROL) == 0);
	/* AMD's function does not write these two pairs */
	REFUSED("write to the display", wr(DCN_HUBPREQ0_DCSURF_SECONDARY_SURFACE_ADDRESS_C, 0x1000));
	REFUSED("write to the display", wr(DCN_HUBPREQ0_DCSURF_SECONDARY_META_SURFACE_ADDRESS_C, 0x1000));
	CHECK(!pending() && inuse() == AT(1));
}

static void
t_refusals(void)
{
	lit(NULL);
	cez_panel_screens(chip, LINES);
	to(1, 100);
	REFUSED("not at a page", flip(AT(1) + 0x200));
	to(3, 100);
	REFUSED("card's memory", flip(0x80000000ull));
	to(5, 100);
	REFUSED("card's memory", flip(BASE + CEZ_VRAM - 0x1000));
	to(7, 100);
	REFUSED("neither", flip(BASE + 0x10000000));
	to(9, 100);
	REFUSED("neither", flip(AT(3) + 0x100000));	/* begins in the last screen, ends behind it */
	to(11, 100);
	flip(AT(1));
	REFUSED("still pending", flip(AT(2)));
	to(13, 100);
	CHECK(inuse() == AT(2));
	wr(DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH, 0xf4);
	wr(DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS, SCREEN);
	to(15, 100);
	REFUSED("without the high", wr(DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS, 2 * SCREEN));
	to(17, 100);
	REFUSED("write to the display", wr(DCN_OTG0_OTG_CONTROL, 0));
	REFUSED("write to the display", wr(DCN_HUBP0_DCHUBP_CNTL, 1));
	REFUSED("write to the display", wr(DCN_OTG0_OTG_CRC_CNTL, 0x100011));
	REFUSED("write to the display", wr(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL, pan->flip | 1));		/* the lock: AMD's driver has no use for it */
	REFUSED("write to the display", wr(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL, pan->flip | 0x12));
	REFUSED("write to the display", wr(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL, pan->flip ^ 0x04100000));	/* the firmware's delay stays */
	CHECK((rd(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL) & 0xff) == 0);
	REFUSED("write to the display", wr(DCN_OTG1_OTG_CONTROL, 1));
	CHECK(rd(DCN_OTG0_OTG_CONTROL) == pan->otg && seen().lit);
	/* the screens are named after the flip */
	lit(NULL);
	to(1, 100);
	flip(AT(1));
	to(3, 100);
	flip(BASE + 0x10000000);
	CHECK(errs == 0);
	REFUSED("an earlier flip", cez_panel_screens(chip, LINES));
	cez_panel_end(chip);
	CHECK(errs == 1);
	lit(NULL);
	to(1, 100);
	flip(AT(1));
	REFUSED("nobody has said", cez_panel_end(chip));
	CHECK(seen().unchecked == 1);	/* and it still says so afterwards */
	CHECK(cez_panel_screens(chip, "AnathemaRadeon: something else\n") == 0);
	REFUSED("too small", cez_panel_screens(chip, "guard: 3 screens of 0x1000 bytes for flips at VRAM 0x7f0000"));
}

/* where the screens are, said while it runs; until then the flips are counted, not complained about */
static void
t_screens(void)
{
	const uint32_t far = 0x4000000, small = 1920 * 1200 * 4;
	uint32_t frames, i;
	char text[400];

	lit(NULL);
	for (i = 0; i < 300; i++) {
		to(1 + 2 * i, 100);
		flip(AT(1 + i % 3));
	}
	CHECK(errs == 0 && notes == 1 && strstr(note, "not checked yet: nobody has said where the screens are") && seen().unchecked == 300 && seen().flips == 300);
	cez_panel_text(chip, text, sizeof(text));
	CHECK(strstr(text, "screens=0 ") && strstr(text, " unchecked=300 errors=0 kinds=0"));
	/* named late: all of them were right; and the picture goes on as it was */
	to(601, 100);
	frames = seen().frames;
	CHECK(cez_panel_set(chip, "screens=0x8d0000:9240576:3") == 0);
	CHECK(errs == 0 && seen().unchecked == 0 && seen().frames == frames && seen().offset == 3 * SCREEN && seen().flips == 300);
	flip(AT(2));
	to(603, 100);
	CHECK(errs == 0 && seen().unchecked == 0 && inuse() == AT(2));
	/* back to the firmware's own picture, as a driver does when a flip is stuck: always allowed */
	flip(BASE);
	to(604, 100);
	CHECK(errs == 0 && seen().offset == 0 && seen().unchecked == 0);
	/* outside, and half outside at either end */
	REFUSED("neither", flip(BASE + far));
	to(605, 100);
	REFUSED("neither", flip(AT(3) + 0x7000));
	to(607, 100);
	REFUSED("neither", flip(AT(1) - 0x1000));
	to(609, 100);
	CHECK(seen().unchecked == 0 && notes == 1);
	/* a second range beside the first, and the same one again */
	CHECK(cez_panel_set(chip, "screens=0x4000000:0x8ca000") == 0 && cez_panel_set(chip, "screens=0x4000000:0x8ca000:1") == 0);
	cez_panel_text(chip, text, sizeof(text));
	CHECK(strstr(text, "screens=4 "));
	flip(BASE + far);
	to(611, 100);
	flip(AT(1));
	to(613, 100);
	CHECK(errs == 3);
	REFUSED("neither", flip(BASE + far + small));
	to(615, 100);
	/* forgotten: a place that was right counts as not checked again, with a line of its own */
	CHECK(cez_panel_set(chip, "screens=0") == 0);
	flip(AT(1));
	to(617, 100);
	flip(BASE + far + small);
	to(619, 100);
	flip(BASE + far + small);
	to(621, 100);
	CHECK(errs == 4 && seen().unchecked == 3 && notes == 2);
	/* named late, and two of them were wrong: one error for the place */
	REFUSED("2 times", cez_panel_set(chip, "screens=0x8d0000:0x8d0000:3"));
	CHECK(seen().unchecked == 0);
	/* others in their place, in one go */
	CHECK(cez_panel_set(chip, "screens=0 screens=0x4000000:0x8ca000:2, screens=0x8000000:0x8ca000") == 0);
	flip(BASE + 2 * far);
	to(623, 100);
	REFUSED("neither", flip(AT(1)));
	to(625, 100);
	/* what is refused changes nothing */
	i = errs;
	CHECK(cez_panel_set(chip, "screens=0x8d0000") == -1 && cez_panel_set(chip, "screens=") == -1 && cez_panel_set(chip, "screens=0x8d0000:0x8c9fff:1") == -1);
	CHECK(cez_panel_set(chip, "screens=0x8d0000:0x8d0000:0") == -1 && cez_panel_set(chip, "screens=0x8d0000:0x8d0000:3:4") == -1 && cez_panel_set(chip, "screens=-1:0x8d0000") == -1);
	CHECK(cez_panel_set(chip, "screens=0x1f800000:0x8d0000") == -1 && cez_panel_set(chip, "screens=0x8d0000:0x8d0000:0xffffffffffffffff") == -1);
	CHECK(cez_panel_set(chip, "screens=0 screens=0x8d0000:1:1") == -1 && errs == i);
	cez_panel_text(chip, text, sizeof(text));
	CHECK(strstr(text, "screens=3 "));
	/* a sleep changes nothing about them */
	CHECK(cez_panel_set(chip, "wake=1") == 0);
	flip(BASE + far);
	CHECK(errs == i && seen().unchecked == 0);
	cez_panel_end(chip);
	CHECK(errs == i);
	/* more places than it can remember: the rest stays unchecked for good */
	lit(NULL);
	for (i = 0; i < DOUBTS + 5; i++) {
		to(1 + 2 * i, 100);
		flip(AT(1) + 0x1000 * i);
	}
	CHECK(errs == 0 && seen().unchecked == DOUBTS + 5);
	CHECK(cez_panel_set(chip, "screens=0x8d0000:0x1000000") == 0 && errs == 0 && seen().unchecked == 5);
	REFUSED("5 flips were never checked", cez_panel_end(chip));
}

/* a flood of one complaint does not hide another */
static void
t_kinds(void)
{
	const char *s = "";
	unsigned int i;

	lit("screens=0x8d0000:0x8d0000:3");
	CHECK(cez_complaint(chip, 0, &s) == 0 && cez_stats(chip)->kinds == 0);
	for (i = 0; i < 500; i++) {
		to(1 + 2 * i, 100);
		flip(BASE + 0x4000000 + 0x1000 * i);
		CHECK(cez_stats(chip)->same == i + 1);
	}
	wr(DCN_OTG0_OTG_CONTROL, 0);
	CHECK(cez_stats(chip)->same == 1);
	wr(DCN_OTG1_OTG_CONTROL, 1);	/* another register is another kind */
	CHECK(cez_stats(chip)->same == 1);
	wr(DCN_OTG1_OTG_CONTROL, 5);
	CHECK(cez_stats(chip)->same == 2 && cez_stats(chip)->kinds == 3 && cez_stats(chip)->errors == 503 && errs == 503);
	CHECK(cez_complaint(chip, 0, &s) == 500 && strstr(s, "flip to VRAM 0x4000000: neither"));
	CHECK(cez_complaint(chip, 1, &s) == 1 && strstr(s, "OTG0_OTG_CONTROL"));
	CHECK(cez_complaint(chip, 2, &s) == 2 && strstr(s, "OTG1_OTG_CONTROL"));
	CHECK(cez_complaint(chip, 3, &s) == 0);
}

static void
t_window(void)
{
	lit(NULL);
	/* what the real chip's firmware leaves: 1920 in the pitch, and rows of 7680 bytes all the same */
	CHECK(rd(DCN_HUBPREQ0_DCSURF_SURFACE_PITCH) == 1920 && seen().stride == 7680 && seen().width == 1920 && seen().height == 1200);
	lit("pitch=1919");		/* what AMD's driver would write */
	CHECK(rd(DCN_HUBPREQ0_DCSURF_SURFACE_PITCH) == 1919 && seen().stride == 7680);
	lit("pitch=2047");
	CHECK(seen().stride == 8192);
	CHECK(cez_panel_set(chip, "pitch=1000") == -1);
	lit(NULL);
	cez_panel_surfaces(chip, 0x2000000, SCREEN, 2);
	to(1, 100);
	flip(BASE + 0x2000000 + SCREEN);
	to(3, 100);
	CHECK(errs == 0 && seen().offset == 0x2000000 + SCREEN);
	REFUSED("neither", flip(BASE + 0x2000000 + 2 * SCREEN));
	lit(NULL);
	CHECK(rd(DCN_DCN_VM_FB_LOCATION_BASE) == 0xf400 && rd(DCN_DCN_VM_FB_LOCATION_TOP) == 0xf41f && rd(DCN_DCN_VM_FB_OFFSET) == 0x80);
	/* the display's own window: the screens on both sides of a 4 GB line */
	lit("fbbase=0xf3ff,inuse=1");
	cez_panel_screens(chip, LINES);
	to(1, 100);
	flip(0xf3ff000000ull + 1 * SCREEN);
	to(3, 100);
	CHECK(rd(DCN_HUBPREQ0_DCSURF_SURFACE_INUSE) == (uint32_t)(0xf3ff000000ull + 1 * SCREEN) && errs == 0);
	flip(0xf3ff000000ull + 2 * SCREEN);
	(void)rd(DCN_HUBPREQ0_DCSURF_SURFACE_INUSE);
	to(5, 100);
	CHECK(rd(DCN_HUBPREQ0_DCSURF_SURFACE_INUSE_HIGH) == 0xf3);	/* kept since the low half was read */
	CHECK(rd(DCN_HUBPREQ0_DCSURF_SURFACE_INUSE) == (uint32_t)(0xf3ff000000ull + 2 * SCREEN) && rd(DCN_HUBPREQ0_DCSURF_SURFACE_INUSE_HIGH) == 0xf4 && seen().offset == 2 * SCREEN && errs == 0);
	REFUSED("card's memory", flip(AT(0) + 0x20000000));
}

static void
t_crc(void)
{
	uint32_t a, b, e;
	int k;

	memset(vram, 0x20, SCREEN);
	memset(vram + SCREEN, 0x20, SCREEN);
	memset(vram + 2 * SCREEN, 0x20, SCREEN);
	vram[2 * SCREEN + 500 * 7680 + 4000] ^= 1;	/* blue */
	lit(NULL);
	cez_panel_screens(chip, LINES);
	to(1, 100);
	wr(DCN_OTG0_OTG_CRC_CNTL, 0x11);	/* no window: says nothing of the picture */
	to(6, 100);
	a = rd(DCN_OTG0_OTG_CRC0_DATA_B);
	flip(AT(2));
	to(9, 100);
	CHECK(rd(DCN_OTG0_OTG_CRC0_DATA_B) == a);
	/* nor does a window with a width and no height */
	wr(DCN_OTG0_OTG_CRC_CNTL, 0);
	wr(DCN_OTG0_OTG_CRC0_WINDOWA_X_CONTROL, 1920 << 16);
	wr(DCN_OTG0_OTG_CRC_CNTL, 0x11);
	to(9, 200);
	flip(BASE);
	to(13, 100);
	CHECK(rd(DCN_OTG0_OTG_CRC0_DATA_B) == a);
	flip(AT(2));
	to(16, 100);
	CHECK(rd(DCN_OTG0_OTG_CRC0_DATA_B) == a);
	flip(AT(1));
	REFUSED("checksum runs", wr(DCN_OTG0_OTG_CRC0_WINDOWA_X_CONTROL, 1920 << 16));
	wr(DCN_OTG0_OTG_CRC_CNTL, 0);
	for (k = 0; k < 2; k++) {
		wr(k ? DCN_OTG0_OTG_CRC0_WINDOWB_X_CONTROL : DCN_OTG0_OTG_CRC0_WINDOWA_X_CONTROL, 1920 << 16);
		wr(k ? DCN_OTG0_OTG_CRC0_WINDOWB_Y_CONTROL : DCN_OTG0_OTG_CRC0_WINDOWA_Y_CONTROL, 1200 << 16);
	}
	to(20, 100);
	wr(DCN_OTG0_OTG_CRC_CNTL, 0x11);
	to(22, 100);
	e = rd(DCN_OTG0_OTG_CRC0_DATA_B);		/* the first two are none */
	to(28, 100);
	a = rd(DCN_OTG0_OTG_CRC0_DATA_RG), b = rd(DCN_OTG0_OTG_CRC0_DATA_B);
	CHECK(e != b);
	flip(AT(2));
	to(28, VBS + 1);					/* armed, not shown */
	CHECK(rd(DCN_OTG0_OTG_CRC0_DATA_B) == b);
	to(29, 1000);					/* being drawn */
	CHECK(rd(DCN_OTG0_OTG_CRC0_DATA_B) == b);
	to(29, VBS + 1);
	CHECK(rd(DCN_OTG0_OTG_CRC0_DATA_B) != b && rd(DCN_OTG0_OTG_CRC0_DATA_RG) == a);
	flip(BASE);
	to(31, VBS + 1);
	CHECK(rd(DCN_OTG0_OTG_CRC0_DATA_B) == b && rd(DCN_OTG0_OTG_CRC0_DATA_RG) == a);
	CHECK(errs == 1);
	lit("dark=1");
	REFUSED("without timing", wr(DCN_OTG0_OTG_CRC_CNTL, 0x11));
	lit(NULL);
	REFUSED("single checksum", wr(DCN_OTG0_OTG_CRC_CNTL, 1));
}

static void
t_faults(void)
{
	int k;

	/* N flips are never taken over; the driver gives up after some frames and writes the next */
	lit("noflip=1");
	cez_panel_screens(chip, LINES);
	to(1, 100);
	flip(AT(1));
	to(8, 100);
	CHECK(pending() && inuse() == BASE && count() == 608);
	flip(AT(2));
	to(10, 100);
	CHECK(!pending() && inuse() == AT(2) && errs == 0);
	cez_panel_set(chip, "noflip=-1");
	for (k = 0; k < 5; k++) {
		flip(AT(1));
		to(20 + 5 * (uint64_t)k, 100);
		CHECK(pending() && inuse() == AT(2));
	}
	/* the register stands, the pipe runs */
	lit(NULL);
	cez_panel_screens(chip, LINES);
	to(5, 100);
	cez_panel_set(chip, "nocount=1");
	flip(AT(1));
	to(9, 100);
	CHECK(count() == 605 && !pending());
	cez_panel_set(chip, "nocount=0");
	CHECK(count() == 609);
	/* the whole pipe stands */
	cez_panel_set(chip, "nocount=2");
	flip(AT(2));
	to(15, 100);
	CHECK(count() == 609 && pending());
	cez_panel_set(chip, "nocount=0");
	CHECK(count() == 609 && pending());
	to(17, 100);
	CHECK(count() == 611 && !pending());
	/* the card is gone */
	cez_panel_set(chip, "gone=1");
	flip(BASE + 5);
	CHECK(count() == 0xffffffff && rd(GC_GRBM_STATUS) == 0xffffffff && errs == 0);
	cez_panel_set(chip, "gone=0");
	CHECK(rd(DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS) == 2 * SCREEN);
	cez_panel_set(chip, "goneflip=2");
	flip(AT(1));
	CHECK(count() != 0xffffffff);
	to(20, 100);
	flip(AT(2));
	CHECK(count() == 0xffffffff);
	cez_panel_set(chip, "gone=0,gonehalf=1");
	to(23, 100);
	flip(AT(1));
	CHECK(count() == 0xffffffff);
	cez_panel_set(chip, "gone=0");
	CHECK(rd(DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS) == 2 * SCREEN && !pending());
	CHECK(errs == 0);
	/* underflow */
	cez_panel_set(chip, "underflow=5");
	CHECK((rd(DCN_HUBP0_DCHUBP_CNTL) >> 28 & 7) == 5);
	wr(DCN_HUBP0_DCHUBP_CNTL, rd(DCN_HUBP0_DCHUBP_CNTL) | 1u << 31);
	CHECK(rd(DCN_HUBP0_DCHUBP_CNTL) >> 28 == 0);
	cez_panel_set(chip, "underflow=9");
	wr(DCN_HUBP0_DCHUBP_CNTL, rd(DCN_HUBP0_DCHUBP_CNTL) | 1u << 31);
	CHECK(rd(DCN_HUBP0_DCHUBP_CNTL) >> 28 == 0);
	to(24, 100);
	CHECK(rd(DCN_HUBP0_DCHUBP_CNTL) >> 28 == 1);
	CHECK(errs == 0);
	/* dark, in the three ways */
	for (k = 1; k <= 3; k++) {
		char s[16];

		snprintf(s, sizeof(s), "dark=%d", k);
		lit(s);
		now += 100000000;
		CHECK(!seen().lit && (rd(DCN_OTG0_OTG_CONTROL) & 1) == (k != 1) && (count() == 600 + pan->hz / 10) == (k != 1));
		CHECK((rd(DCN_HUBP0_DCHUBP_CNTL) & 1) == (k == 2) && (rd(DCN_OTG0_OTG_BLANK_CONTROL) & 1) == (k == 3));
		cez_panel_screens(chip, LINES);
		if (k == 1) {
			REFUSED("without timing", flip(AT(1)));
			now += 1000000000;
			CHECK(pending());
		}
	}
	/* a sleep */
	lit("s3=0");
	cez_panel_screens(chip, LINES);
	to(1, 100);
	flip(AT(1));
	to(3, 100);
	wr(NBIO_BIOS_SCRATCH_2, 0x55);
	cez_panel_set(chip, "wake=1");
	CHECK(seen().lit && seen().offset == 0 && !pending() && rd(NBIO_BIOS_SCRATCH_2) == 0 && (rd(DCN_BL_PWM_PERIOD_CNTL) & 0xffff) == 0xfa0);
	cez_panel_set(chip, "s3=1,s3bl=1,wake=1");
	CHECK(!seen().lit && rd(DCN_BL_PWM_PERIOD_CNTL) == 0 && seen().level == 0);
	CHECK(errs == 0);
	CHECK(cez_panel_set(chip, "nofilp=1") == -1 && cez_panel_set(chip, "gone") == -1 && cez_panel_set(chip, "hz=0") == -1);
}

/* dce_driver_set_backlight's steps */
static void
bl_set(uint32_t active)
{
	wr(DCN_BL_PWM_GRP1_REG_LOCK, rd(DCN_BL_PWM_GRP1_REG_LOCK) | 1u << 31 | 1);
	wr(DCN_BL_PWM_CNTL, (rd(DCN_BL_PWM_CNTL) & ~0xffffu) | active);
	wr(DCN_BL_PWM_GRP1_REG_LOCK, rd(DCN_BL_PWM_GRP1_REG_LOCK) & ~1u);
}

static void
t_backlight(void)
{
	lit(NULL);
	CHECK(seen().lamp && seen().level == pan->bl_level);	/* 80 % on the invented one, 34.8 % on the real one */
	wr(DCN_BL_PWM_GRP1_REG_LOCK, 1);
	wr(DCN_BL_PWM_CNTL, 0xc0006400);
	now += 100000000;
	CHECK(seen().level == pan->bl_level);			/* locked */
	REFUSED("left locked", cez_panel_end(chip));
	wr(DCN_BL_PWM_GRP1_REG_LOCK, 0);
	CHECK((rd(DCN_BL_PWM_GRP1_REG_LOCK) >> 8 & 1) == 1 && seen().level == pan->bl_level);
	now += 2000001;
	CHECK((rd(DCN_BL_PWM_GRP1_REG_LOCK) >> 8 & 1) == 0 && seen().level == 26214);
	bl_set(0xfa00);
	now += 2000001;
	CHECK(seen().level == 65536);
	wr(DCN_BL_PWM_CNTL, rd(DCN_BL_PWM_CNTL) & ~(1u << 31));
	now += 2000001;
	CHECK(seen().level == 0);
	wr(DCN_BL_PWM_CNTL, rd(DCN_BL_PWM_CNTL) | 1u << 31);
	now += 2000001;
	CHECK(seen().level == 65536);
	wr(DCN_LVTMA_PWRSEQ_CNTL, rd(DCN_LVTMA_PWRSEQ_CNTL) | 1u << 25);	/* the lamp by hand: off */
	CHECK(!seen().lamp && seen().level == 0 && !(rd(DCN_LVTMA_PWRSEQ_STATE) & 8));
	wr(DCN_LVTMA_PWRSEQ_CNTL, rd(DCN_LVTMA_PWRSEQ_CNTL) | 1u << 24);
	CHECK(seen().lamp && seen().level == 65536);
	CHECK(errs == 1);
	REFUSED("may only change", wr(DCN_LVTMA_PWRSEQ_CNTL, rd(DCN_LVTMA_PWRSEQ_CNTL) & ~0x10u));	/* the panel's power */
	REFUSED("may only change", wr(DCN_BL_PWM_PERIOD_CNTL, 0xc0100));
	REFUSED("may only change", wr(DCN_BL_PWM_CNTL, rd(DCN_BL_PWM_CNTL) & ~(1u << 30)));
	/* at the start of a frame; at 60 Hz that can be longer than the 10 ms AMD's driver waits */
	lit("blframe=1");
	to(1, 100);
	bl_set(0x6400);
	now += 600000000 / pan->hz;
	CHECK((rd(DCN_BL_PWM_GRP1_REG_LOCK) >> 8 & 1) == 1 && seen().level == pan->bl_level);
	to(2, 1);
	CHECK((rd(DCN_BL_PWM_GRP1_REG_LOCK) >> 8 & 1) == 0 && seen().level == 26214);
	lit("blus=9000");
	bl_set(0x6400);
	now += 8999000;
	CHECK((rd(DCN_BL_PWM_GRP1_REG_LOCK) >> 8 & 1) == 1);
	now += 2000;
	CHECK((rd(DCN_BL_PWM_GRP1_REG_LOCK) >> 8 & 1) == 0);
	lit("nobl=1");
	bl_set(0x6400);
	now += 10000000000ull;
	CHECK((rd(DCN_BL_PWM_GRP1_REG_LOCK) >> 8 & 1) == 1 && seen().level == pan->bl_level);
	lit("blaux=1");
	bl_set(0x6400);
	now += 10000000;
	CHECK(seen().level == 65536);
	/* the values lost in a sleep may be put back */
	lit("s3bl=1,wake=1");
	wr(DCN_BL_PWM_CNTL, pan->bl);
	wr(DCN_BL_PWM_PERIOD_CNTL, 0x000c0fa0);
	now += 10000000;
	CHECK(seen().level == pan->bl_level && errs == 0);
}

/* what REAL-VALUES.md says, only on the real panel; the switches between the panels on both */
static void
t_start(void)
{
	static const struct { uint32_t reg, v; } is[] = {
		{ DCN_OTG0_OTG_H_TOTAL, 0x81f }, { DCN_OTG0_OTG_H_BLANK_START_END, 0x007007f0 }, { DCN_OTG0_OTG_V_TOTAL, 0x4f6 }, { DCN_OTG0_OTG_V_BLANK_START_END, 0x004404f4 },
		{ DCN_OTG0_OTG_H_SYNC_A, 0x00200000 }, { DCN_OTG0_OTG_V_SYNC_A, 0x00060000 }, { DCN_OTG0_OTG_VSTARTUP_PARAM, 13 }, { DCN_OTG0_OTG_VUPDATE_PARAM, 0x01400208 },
		{ DCN_DP_DTO0_PHASE, 0x12e8d9d0 }, { DCN_DP_DTO0_MODULO, 0x23b21b78 }, { DCN_HUBPREQ0_DCSURF_FLIP_CONTROL, 0x04100000 }, { DCN_HUBPREQ0_DCSURF_FLIP_CONTROL2, 0x40 },
		{ DCN_HUBPREQ0_DCSURF_SECONDARY_SURFACE_ADDRESS_HIGH, 0xf4 }, { DCN_HUBPREQ0_DCSURF_SECONDARY_SURFACE_ADDRESS, 0 }, { DCN_HUBPREQ0_DCSURF_SURFACE_INUSE, 0 },
		{ DCN_HUBPREQ0_DCSURF_SURFACE_INUSE_HIGH, 0 }, { DCN_HUBPREQ0_DCSURF_SURFACE_EARLIEST_INUSE, 0 }, { DCN_HUBPREQ0_DCSURF_SURFACE_EARLIEST_INUSE_HIGH, 0xf4 },
		{ DCN_OTG0_OTG_CRC_CNTL, 0 }, { DCN_OTG0_OTG_CRC0_WINDOWA_X_CONTROL, 0 }, { DCN_OTG0_OTG_CRC0_WINDOWA_Y_CONTROL, 0 }, { DCN_OTG0_OTG_CRC0_WINDOWB_X_CONTROL, 0 },
		{ DCN_OTG0_OTG_CRC0_WINDOWB_Y_CONTROL, 0 }, { DCN_BL_PWM_CNTL, 0xc00056ea }, { DCN_BL_PWM_CNTL2, 0 }, { DCN_BL_PWM_PERIOD_CNTL, 0x000c0fa0 },
		{ DCN_BL_PWM_GRP1_REG_LOCK, 0 }, { DCN_LVTMA_PWRSEQ_CNTL, 0x00030011 }, { DCN_LVTMA_PWRSEQ_STATE, 0x41f }, { DCN_LVTMA_PWRSEQ_REF_DIV, 0x001e0f9f },
		{ DCN_LVTMA_PWRSEQ_DELAY2, 0x0100007d }, { DCN_OTG0_OTG_CONTROL, 0x80011301 }, { DCN_OTG1_OTG_CONTROL, 0x80000300 }, { DCN_HUBP1_DCHUBP_CNTL, 0xf001b },
		{ DCN_HUBP3_DCHUBP_CNTL, 0xf003b }, { DCN_DP0_DP_VID_N, 0x8000 }, { DCN_DCN_VM_LOCAL_HBM_ADDRESS_START, 0x80 }, { DCN_DCN_VM_LOCAL_HBM_ADDRESS_END, 0x9f } };
	unsigned int i, line, draws = 0, rests = 0, blank = 0, other = 0, moved = 0;
	uint32_t v, w;

	lit(NULL);
	to(1, 600);
	for (i = 0; i < sizeof(is) / sizeof(is[0]) && pan->how == NULL; i++)
		CHECK(rd(is[i].reg) == is[i].v);
	/* the frames of ten seconds: 120.003 a second */
	now += 10000000000ull;
	CHECK(pan->how != NULL || count() == 601 + 1200);
	/* bits that move by themselves */
	lit(NULL);
	to(1, 600);
	w = rd(DCN_DSCL0_LB_V_COUNTER);
	for (line = 0; line < VTOTAL; line += 5)
		for (i = 0; i < 8; i++) {
			to(3, line);
			now += 1000 * i;
			v = rd(DCN_HUBP0_DCHUBP_CNTL);
			draws += v == 0xe0000, rests += v == 0xf0002, blank += v == 0xf000a;
			other += v != 0xe0000 && v != 0xf0002 && v != 0xf000a;
			moved += rd(DCN_DSCL0_LB_V_COUNTER) != w;
		}
	CHECK(draws > 100 && rests > 100 && blank > 50 && blank < draws && other == 0 && moved > 1000);
	to(3, 500);
	CHECK(rd(DCN_OTG0_OTG_STATUS_VF_COUNT) == (500u << 16 | 603));
	CHECK((rd(DCN_OTG0_OTG_STATUS_HV_COUNT) & 0xffff) == 500 && (rd(DCN_OTG0_OTG_STATUS_HV_COUNT) >> 16) - 1099 < 4);
	/* they may come along in a write, in any state */
	for (i = 0; i < 16; i++)
		wr(DCN_HUBP0_DCHUBP_CNTL, (i & 1 ? 0xe0000 : 0xf0000) | (i & 2) | (i & 4) << 1 | (i & 8 ? UF : 0));
	CHECK(errs == 0 && seen().lit);
	/* the firmware's own second address: 0 as AMD writes it, and back */
	v = rd(DCN_HUBPREQ0_DCSURF_SECONDARY_SURFACE_ADDRESS_HIGH);
	wr(DCN_HUBPREQ0_DCSURF_SECONDARY_SURFACE_ADDRESS_HIGH, 0);
	wr(DCN_HUBPREQ0_DCSURF_SECONDARY_SURFACE_ADDRESS_HIGH, v);
	CHECK(errs == 0 && rd(DCN_HUBPREQ0_DCSURF_SECONDARY_SURFACE_ADDRESS_HIGH) == v);
	REFUSED("without stereo", wr(DCN_HUBPREQ0_DCSURF_SECONDARY_SURFACE_ADDRESS_HIGH, 0xf6));
	/* a switch to a panel brings its own rate and VSTARTUP */
	CHECK(cez_panel_set(chip, "panel=0,hz=60,vstartup=71") == 0 && rd(DCN_OTG0_OTG_VSTARTUP_PARAM) == 71 && cez_panel_set(chip, "vstartup=72") == -1);
	CHECK(cez_panel_set(chip, "panel=1") == 0 && rd(DCN_OTG0_OTG_VSTARTUP_PARAM) == 30 && rd(DCN_OTG0_OTG_H_TOTAL) == 2199 && rd(DCN_DP_DTO0_PHASE) == 164340000);
	CHECK(cez_panel_set(chip, "vstartup=46") == -1 && cez_panel_set(chip, "inuse=2") == -1);
	CHECK(cez_panel_set(chip, "panel=0") == 0 && rd(DCN_OTG0_OTG_VSTARTUP_PARAM) == 13 && rd(DCN_DP_DTO0_PHASE) == 317250000);
}

/* ---- odd answers ---- */

#define ODD_REGS 13
static const struct { uint32_t reg, group; } odd[ODD_REGS] = {
	{ DCN_OTG0_OTG_STATUS_FRAME_COUNT, 1 }, { DCN_OTG0_OTG_STATUS_VF_COUNT, 1 }, { DCN_HUBPREQ0_DCSURF_FLIP_CONTROL, 2 }, { DCN_HUBPREQ0_DCSURF_SURFACE_INUSE, 4 },
	{ DCN_HUBPREQ0_DCSURF_SURFACE_INUSE_HIGH, 4 }, { DCN_HUBPREQ0_DCSURF_SURFACE_EARLIEST_INUSE, 4 }, { DCN_HUBPREQ0_DCSURF_SURFACE_EARLIEST_INUSE_HIGH, 4 },
	{ DCN_HUBP0_DCHUBP_CNTL, 8 }, { DCN_LVTMA_PWRSEQ_STATE, 16 }, { DCN_OTG0_OTG_STATUS, 32 }, { DCN_BL_PWM_GRP1_REG_LOCK, 64 },
	{ DCN_OTG0_OTG_GLOBAL_SYNC_STATUS, 128 }, { DCN_HUBPREQ0_DCSURF_SURFACE_FLIP_INTERRUPT, 128 } };

static void
t_odd(void)
{
	uint32_t right[ODD_REGS], v, w, same = 0;
	unsigned int i, g;
	char s[60];

	lit(NULL);
	wr(DCN_BL_PWM_GRP1_REG_LOCK, 1);
	flip(AT(1));
	to(1, 500);
	flip(AT(2));
	for (i = 0; i < ODD_REGS; i++)
		right[i] = rd(odd[i].reg);
	/* all of them, then one group at a time: the others answer right */
	for (g = 0; g <= 128; g = g ? g * 2 : 1) {
		snprintf(s, sizeof(s), "odd=2,oddreg=%u", g);
		CHECK(cez_panel_set(chip, s) == 0);
		for (i = 0; i < ODD_REGS; i++)
			CHECK(rd(odd[i].reg) == (g == 0 || g == odd[i].group ? 0xffffffff : right[i]));
		CHECK(cez_panel_set(chip, "odd=1") == 0);
		for (i = 0; i < ODD_REGS; i++)	/* odd= begins anew: all */
			CHECK(rd(odd[i].reg) == 0);
	}
	CHECK(rd(DCN_OTG0_OTG_V_TOTAL) == VTOTAL - 1);	/* a setting, no state */
	CHECK(cez_panel_set(chip, "odd=3") == 0);
	for (i = 0, w = 0; i < 100; i++, w = v)
		same += (v = rd(DCN_HUBPREQ0_DCSURF_SURFACE_INUSE)) == w;
	CHECK(same == 0);
	CHECK(cez_panel_set(chip, "odd=0") == 0);
	for (i = 0; i < ODD_REGS; i++)		/* and all that reading changed nothing */
		CHECK(rd(odd[i].reg) == right[i]);
	CHECK(errs == 0 && seen().pending && seen().offset == SCREEN);
	/* the count: back, far ahead; nothing else is odd then */
	lit("count=5000,odd=4");
	to(3, 500);
	CHECK(count() == 4003 && (rd(DCN_OTG0_OTG_STATUS_VF_COUNT) == (500u << 16 | 4003)) && rd(DCN_LVTMA_PWRSEQ_STATE) == 0x41f);
	cez_panel_set(chip, "odd=5");
	CHECK(count() == 5003 + 0x407000 && rd(DCN_OTG0_OTG_STATUS_VF_COUNT) == (500u << 16 | ((5003 + 0x407000) & 0xffff)));
	/* three reads of the count, others in between do not use them up */
	cez_panel_set(chip, "odd=1,oddreg=1,oddn=3");
	for (i = 0; i < 6; i++) {
		CHECK(count() == (i < 3 ? 0 : 5003));
		CHECK(pending() == 0 && rd(DCN_LVTMA_PWRSEQ_STATE) != 0);
	}
	/* writes count, and flips land */
	lit("odd=2");
	flip(AT(1));
	to(1, 500);
	CHECK(seen().offset == SCREEN && seen().latched == 1 && errs == 0);
	/* one made from a wrong answer is judged like any other */
	REFUSED("FLIP_CONTROL", wr(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL, rd(DCN_HUBPREQ0_DCSURF_FLIP_CONTROL)));
	cez_panel_set(chip, "gone=1,odd=1");
	CHECK(count() == 0xffffffff);
	CHECK(cez_panel_set(chip, "odd=6") == -1 && cez_panel_set(chip, "oddreg=256") == -1 && cez_panel_set(chip, "oddn=-2") == -1);
}

/* ---- the four running clocks ---- */

static void
t_clocks(void)
{
	static const uint32_t healthy[4] = { 3990, 3990, 5990, 3990 };	/* 100 kHz, give or take 1 MHz: the real chip's */
	uint32_t v[4], w;
	int i, k, moved = 0;

#define CLK(k) rd(CLK_CLK1_CLK0_CURRENT_CNT + (k))
#define GOOD(x, k) ((x) > healthy[k] - 10 && (x) < healthy[k] + 15)
	lit(NULL);
	for (i = 0, w = 0; i < 20; i++, w = v[0])
		for (k = 0, now += 1000000; k < 4; k++) {
			v[k] = CLK(k);
			CHECK(GOOD(v[k], k));
			moved += k == 0 && v[0] != w;
		}
	CHECK(moved > 5);
	CHECK(rd(CLK_CLK1_CLK0_BYPASS_CNTL) == 3 && rd(CLK_CLK1_CLK2_BYPASS_CNTL) == 4 && rd(CLK_CLK1_CLK3_DS_CNTL) == 4);
	REFUSED("write to a clock", wr(CLK_CLK1_CLK0_CURRENT_CNT, 1));
	CHECK(GOOD(CLK(0), 0));
	/* too slow: all at a quarter, then one alone, then another speed; others stay right */
	cez_panel_set(chip, "clk=1");
	for (k = 0; k < 4; k++)
		CHECK(GOOD(CLK(k) * 4, k));
	for (i = 0; i < 4; i++) {
		char s[40];

		snprintf(s, sizeof(s), "clk=1,clkreg=%d,clkpct=50", 1 << i);
		CHECK(cez_panel_set(chip, s) == 0);
		for (k = 0; k < 4; k++)
			CHECK(GOOD(CLK(k) * (k == i ? 2 : 1), k));
	}
	cez_panel_set(chip, "clkpct=0");
	CHECK(CLK(3) == 0 && GOOD(CLK(0), 0));
	cez_panel_set(chip, "clk=2");	/* begins anew: all of them */
	for (k = 0; k < 4; k++)
		CHECK(CLK(k) == 0xffffffff);
	CHECK(rd(DCN_OTG0_OTG_V_TOTAL) == VTOTAL - 1);
	/* it drops only after three seconds of light, counted from the switch or from the lighting, whichever came last */
	cez_panel_set(chip, "clk=1,clkdrop=3");
	now += 2900000000ull;
	CHECK(GOOD(CLK(0), 0));
	now += 200000000ull;
	CHECK(GOOD(CLK(0) * 4, 0) && GOOD(CLK(3) * 4, 3));
	cez_panel_set(chip, "dark=1");
	now += 4000000000ull;
	CHECK(GOOD(CLK(0), 0));
	cez_panel_set(chip, "dark=0");
	now += 2900000000ull;
	CHECK(GOOD(CLK(0), 0));
	now += 200000000ull;
	CHECK(GOOD(CLK(0) * 4, 0));
	cez_panel_set(chip, "clk=0");
	CHECK(GOOD(CLK(0), 0));
	lit("clk=2,clkdrop=1");		/* also from the start, and after a sleep */
	CHECK(GOOD(CLK(1), 1));
	now += 1100000000ull;
	CHECK(CLK(1) == 0xffffffff);
	cez_panel_set(chip, "wake=1");
	CHECK(GOOD(CLK(1), 1));
	now += 1100000000ull;
	CHECK(CLK(1) == 0xffffffff && errs == 0);
	CHECK(cez_panel_set(chip, "clk=3") == -1 && cez_panel_set(chip, "clkreg=16") == -1 && cez_panel_set(chip, "clkpct=100") == -1 && cez_panel_set(chip, "clkdrop=-1") == -1);
}

/* ---- interrupts ---- */

#define SYNC DCN_OTG0_OTG_GLOBAL_SYNC_STATUS
#define FLIPPED DCN_HUBPREQ0_DCSURF_SURFACE_FLIP_INTERRUPT
#define S_VSTARTUP 0x3c
#define S_FLIP 0x4f
#define S_VUPDATE 0x57

static uint32_t rptr;

static void
ring_only(void)
{
	memset(ring, 0, sizeof(ring));
	rptr = 0;
	wr(OSSSYS_IH_RB_BASE, RING >> 8);
	wr(OSSSYS_IH_RB_BASE_HI, 0);
	wr(OSSSYS_IH_RB_CNTL, 1u << 28 | 1 << 17 | 10 << 1 | 1);
}
static void ring_on(const char *how) { lit(how); ring_only(); }

/* let the time go to a moment as a machine with a timer does; what came in the ring since the last look */
static unsigned int
until(uint64_t end)
{
	uint64_t next;
	unsigned int n = 0;

	while ((next = cez_panel_next(chip)) <= end && n++ < 100000) {
		if (next > now)
			now = next;
		cez_panel_tick(chip);
	}
	CHECK(n < 100000);
	if (now < end)
		now = end;
	return ((rd(OSSSYS_IH_RB_WPTR) - rptr) % RINGSIZE / 32);
}

static uint64_t
when(uint64_t frame, uint64_t line)
{
	return (5000000000ull + (unsigned __int128)((frame * VTOTAL + line) * HTOTAL) * 1000000000 / pan->clock);
}

/* the driver takes one entry: its source, or 0; at: its time, to 10 ns */
static unsigned int
take(uint64_t *at)
{
	uint32_t *e = &ring[rptr / 4], src;

	if (rptr == rd(OSSSYS_IH_RB_WPTR))
		return (0);
	src = (e[0] >> 8 & 0xff) * ((e[0] & 0xff) == 4);
	if (at != NULL)
		*at = (e[1] | (uint64_t)e[2] << 32) * 10;
	rptr = (rptr + 32) % RINGSIZE;
	wr(OSSSYS_IH_RB_RPTR, rptr);
	return (src);
}

/* irq_service.c: read, clear, write; then the permission the same way */
static void clear(uint32_t reg, uint32_t bit) { wr(reg, rd(reg) | bit); }
static void
allow(uint32_t reg, uint32_t bit, uint32_t clears, int on)
{
	clear(reg, clears);
	wr(reg, on ? rd(reg) | bit : rd(reg) & ~bit);
}
static void vstartup_on(void) { allow(SYNC, 1, 1 << 4, 1); }

static int near(uint64_t a, uint64_t b) { return (a + 10 > b && a < b + 3000);	/* the entry counts in 10 ns */ }

static void
t_irqs(void)
{
	uint64_t t = 0;
	unsigned int k, n;
	uint32_t v;

	/* nobody asked: none, ever, and no timer is wanted */
	ring_on(NULL);
	flip(AT(1));
	CHECK(until(when(5, 0)) == 0 && irqs == 0 && cez_panel_next(chip) == ~0ull && kicks == 0);
	CHECK((rd(SYNC) & 0x400c) == 0x4004 && (rd(FLIPPED) & 0x30000) == 0x10000);	/* the marks stand all the same */
	/* once a frame at VSTARTUP, if each is cleared */
	vstartup_on();
	CHECK(kicks > 0 && (rd(SYNC) & 0xf) == 1);
	for (k = 5; k < 10; k++) {
		CHECK(until(when(k, LINE_AFTER_VSYNC + 5)) == 1 && irqs == k - 4);
		CHECK(take(&t) == S_VSTARTUP && near(t, when(k, LINE_AFTER_VSYNC)) && (rd(SYNC) & 0xf) == 0xd);
		clear(SYNC, 1 << 4);
		CHECK((rd(SYNC) & 0xf) == 1);
	}
	/* not cleared: one more, then none */
	CHECK(until(when(14, 0)) == 1 && take(NULL) == S_VSTARTUP && until(when(18, 0)) == 0);
	/* the permission given while an old mark stands: at once. AMD clears first */
	wr(SYNC, rd(SYNC) & ~1u);
	wr(SYNC, rd(SYNC) | 1u);
	CHECK(until(now) == 1 && take(NULL) == S_VSTARTUP);
	allow(SYNC, 1, 1 << 4, 0);
	CHECK(until(when(22, 0)) == 0 && cez_panel_next(chip) == ~0ull);
	/* a flip: when it lands, not when it is written; at the next line if immediate */
	allow(FLIPPED, 1, 1 << 8, 1);
	to(22, 400);
	flip(AT(2));
	CHECK(until(when(22, VBS)) == 0 && until(when(23, LINE_AFTER_VSYNC + 5)) == 1 && take(&t) == S_FLIP && near(t, when(23, LINE_AFTER_VSYNC)));
	CHECK((rd(FLIPPED) & 0x30001) == 0x30001 && !pending());
	clear(FLIPPED, 1 << 8);
	to(23, 400);
	flip_as(1, AT(1));
	CHECK(until(when(23, 404)) == 1 && take(&t) == S_FLIP && near(t, when(23, 401)));
	allow(FLIPPED, 1, 1 << 8, 0);
	/* VUPDATE */
	allow(SYNC, 1 << 12, 1 << 16, 1);
	v = rd(DCN_OTG0_OTG_VUPDATE_PARAM) & 0xffff;
	CHECK(until(when(24, LINE_AFTER_VSYNC + 5)) == 1 && take(&t) == S_VUPDATE && near(t, when(24, LINE_AFTER_VSYNC) + v * 1000000000ull / pan->clock));
	CHECK(errs == 0);
	REFUSED("write to the display", wr(SYNC, rd(SYNC) | 2));	/* the kind of the interrupt */
	REFUSED("write to the display", wr(FLIPPED, rd(FLIPPED) | 4));	/* flipped away */
	/* a pipe that hangs sends none */
	ring_on(NULL);
	vstartup_on();
	cez_panel_set(chip, "nocount=2");
	CHECK(until(when(9, 0)) == 0);
	ring_on("noflip=1");
	allow(FLIPPED, 1, 1 << 8, 1);
	flip(AT(1));
	CHECK(until(when(9, 0)) == 0);

	/* lost: the mark stands, and without clearing no other comes */
	ring_on("irqlost=2");
	vstartup_on();
	CHECK(until(when(4, 0)) == 0 && (rd(SYNC) & 0xf) == 0xd);
	for (k = 4, n = 0; k < 9; k++) {
		clear(SYNC, 1 << 4);
		until(when(k + 1, 0));
		n += take(NULL) == S_VSTARTUP;
	}
	CHECK(n == 4);
	cez_panel_set(chip, "irqlost=-1,irqkind=2");	/* only flips */
	allow(FLIPPED, 1, 1 << 8, 1);
	flip(AT(1));
	clear(SYNC, 1 << 4);
	CHECK(until(when(11, 0)) == 1 && take(NULL) == S_VSTARTUP && !pending());
	/* late: after the driver has forbidden it, too */
	ring_on("irqlate=20000");
	vstartup_on();
	t = when(0, LINE_AFTER_VSYNC) + 20000000;
	CHECK(until(t - 5000) == 0);
	allow(SYNC, 1, 1 << 4, 0);
	CHECK(until(t + 5000) == 1 && take(&t) == S_VSTARTUP && near(t, when(0, LINE_AFTER_VSYNC) + 20000000) && until(when(9, 0)) == 0);
	/* twice */
	ring_on("irqtwice=1");
	vstartup_on();
	CHECK(until(when(1, 0)) == 2 && irqs == 2 && take(NULL) == S_VSTARTUP && take(NULL) == S_VSTARTUP);
	/* nobody asked: every frame, no clearing needed */
	ring_on("irqunasked=1,irqkind=3");
	flip(AT(1));
	CHECK(kicks > 0 && until(when(4, 0)) == 5);
	for (n = 0; (k = take(NULL)) != 0;)
		n += k == S_FLIP ? 100 : k == S_VSTARTUP;
	CHECK(n == 104 && errs == 0);
	/* a flood: only of what is allowed, and forbidding it ends it */
	ring_on("irqflood=10000");
	CHECK(until(now + 5000000) == 0);
	vstartup_on();
	n = until(now + 5000000);
	CHECK(n >= 50 && n <= 52);
	n = until(now + 20000000);	/* nobody takes them: half of the ring stays free, and no error of the driver's */
	CHECK(n >= RINGSIZE / 32 / 2 && n <= RINGSIZE / 32 / 2 + 1 && errs == 0);
	while (take(NULL) != 0)
		;
	allow(SYNC, 1, 1 << 4, 0);
	CHECK(until(now + 20000000) == 0);
	/* with irqunasked it cannot be ended; a card that is gone is silent */
	cez_panel_set(chip, "irqunasked=1");
	CHECK(until(now + 5000000) >= 50);
	while (take(NULL) != 0)
		;
	cez_panel_set(chip, "gone=1");
	n = irqs;
	now += 5000000;
	cez_panel_tick(chip);
	CHECK(irqs == n && cez_panel_next(chip) == ~0ull);
	/* a restart forbids them */
	ring_on(NULL);
	vstartup_on();
	cez_reset(chip, 1);
	CHECK((rd(SYNC) & 1) == 0 && cez_panel_next(chip) == ~0ull);
	CHECK(cez_panel_set(chip, "irqkind=8") == -1 && cez_panel_set(chip, "irqlate=-1") == -1 && cez_panel_set(chip, "irqflood=100001") == -1 && cez_panel_set(chip, "irqlost=-2") == -1);
	CHECK(cez_panel_set(chip, "irqtwice=2") == -1 && cez_panel_set(chip, "irqunasked=2") == -1);
}

/* ---- other sizes: numbers of the DMT list, by hand ---- */

static void
t_sizes(void)
{
	static const struct { const char *how; uint32_t w, h, stride, ht, vt, vbs, vbe, latch, maxhz; uint64_t clock; } z[] = {
		{ "panel=2", 2560, 1600, 10240, 2720, 1646, 1643, 43, 24, 133, 268500000 }, { "panel=2,hz=120", 2560, 1600, 10240, 2720, 1646, 1643, 43, 24, 133, 537254400 },
		{ "panel=3", 1366, 768, 5632, 1792, 798, 795, 27, 13, 418, 85500000 }, { "panel=3,hz=120", 1366, 768, 5632, 1792, 798, 795, 27, 13, 418, 171601920 },
		{ "panel=4", 2560, 1600, 10240, 2720, 1694, 1691, 91, 52, 129, 552750000 } };
	uint32_t i, y, size, a[2], *p;
	char s[60];

	for (i = 0; i < sizeof(z) / sizeof(z[0]); i++) {
#define GO(f, l) (now = 5000000000ull + (unsigned __int128)(((uint64_t)(f) * z[i].vt + (l)) * z[i].ht + 1100) * 1000000000 / z[i].clock)
		lit(z[i].how);
		size = z[i].stride * z[i].h;
		CHECK(seen().width == z[i].w && seen().height == z[i].h && seen().stride == z[i].stride && seen().lit && seen().format == 8);
		CHECK(rd(DCN_OTG0_OTG_H_TOTAL) == z[i].ht - 1 && rd(DCN_OTG0_OTG_V_TOTAL) == z[i].vt - 1 && rd(DCN_DP_DTO0_PHASE) == z[i].clock);
		CHECK(rd(DCN_OTG0_OTG_V_BLANK_START_END) == (z[i].vbe << 16 | z[i].vbs) && z[i].vbs - z[i].vbe == z[i].h);
		CHECK((rd(DCN_OTG0_OTG_H_BLANK_START_END) & 0x7fff) - (rd(DCN_OTG0_OTG_H_BLANK_START_END) >> 16) == z[i].w);
		/* the bars reach the last pixel and leave the rest of a row alone */
		p = (uint32_t *)(void *)vram;
		memset(vram, 0x77, size + 4096);
		cez_firmware_picture(chip);
		for (y = 0; y < z[i].h; y += z[i].h - 1)
			CHECK(p[y * z[i].stride / 4] == 0xffffffff && p[y * z[i].stride / 4 + z[i].w - 1] == 0xff202020 && (z[i].stride / 4 == z[i].w || p[y * z[i].stride / 4 + z[i].w] == 0x77777777));
		CHECK(p[size / 4] == 0x77777777);
		/* rate, flip */
		GO(100, 5);
		CHECK(count() == 700);
		cez_panel_surfaces(chip, 0x1000000, 0x1000000, 2);
		memset(vram + 0x1000000, 0x31, size);
		flip(BASE + 0x1000000);
		GO(100, z[i].latch - 1);
		CHECK(pending());
		GO(100, z[i].latch + 1);
		CHECK(!pending() && seen().offset == 0x1000000 && errs == 0);
		/* the checksum sees the last pixel of the last row, and not what lies behind a row */
		wr(DCN_OTG0_OTG_CRC0_WINDOWA_X_CONTROL, z[i].w << 16);
		wr(DCN_OTG0_OTG_CRC0_WINDOWA_Y_CONTROL, z[i].h << 16);
		wr(DCN_OTG0_OTG_CRC_CNTL, 0x11);
		GO(104, z[i].vbs + 1);
		a[0] = rd(DCN_OTG0_OTG_CRC0_DATA_B);
		if (z[i].stride > z[i].w * 4)
			vram[0x1000000 + z[i].w * 4] ^= 1;
		GO(105, z[i].vbs + 1);
		CHECK(rd(DCN_OTG0_OTG_CRC0_DATA_B) == a[0]);
		vram[0x1000000 + (z[i].h - 1) * z[i].stride + (z[i].w - 1) * 4] ^= 1;
		GO(106, z[i].vbs + 1);
		CHECK(rd(DCN_OTG0_OTG_CRC0_DATA_B) != a[0]);
		/* a place a row too small for this panel */
		cez_panel_surfaces(chip, 0x1000000, size - z[i].stride, 2);
		CHECK(errs == 1);
		snprintf(s, sizeof(s), "hz=%u", z[i].maxhz + 1);
		CHECK(cez_panel_set(chip, s) == -1);
		snprintf(s, sizeof(s), "hz=%u", z[i].maxhz);
		CHECK(cez_panel_set(chip, s) == 0);
		snprintf(s, sizeof(s), "pitch=%u", z[i].stride / 4 - 1);
		CHECK(cez_panel_set(chip, s) == 0 && seen().stride == z[i].stride);
		snprintf(s, sizeof(s), "pitch=%u", z[i].stride / 4 - 2);
		CHECK(cez_panel_set(chip, s) == -1);
		CHECK(cez_panel_set(chip, "panel=0") == 0 && seen().width == 1920 && seen().stride == 7680 && rd(DCN_DP_DTO0_PHASE) == 317250000);
	}
	CHECK(cez_panel_set(chip, "panel=5") == -1 && cez_panel_set(chip, "panel=-1") == -1);
}

/* the socket of the second output: the sensor HPD2 */
#define SENSOR rd(DCN_HPD1_DC_HPD_INT_STATUS)
#define MS(n) (now += (n) * 1000000ull)

static void
t_plug(void)
{
	uint32_t v, seen_[2] = { 0, 0 };
	int i;

	/* an empty socket; the sensor is off after the start, and then it says nothing even with a plug in */
	lit(NULL);
	CHECK(SENSOR == 0 && rd(DCN_HPD1_DC_HPD_CONTROL) == 0 && !(rd(DCN_DC_GPIO_HPD_Y) & 0x100));
	wr(DCN_HPD1_DC_HPD_CONTROL, 0x10000000);
	CHECK(rd(DCN_HPD1_DC_HPD_CONTROL) == 0x10000000 && errs == 0);
	for (i = 0; i < 20; i++, MS(1000))
		CHECK(SENSOR == 0);
	wr(DCN_HPD1_DC_HPD_CONTROL, 0);
	CHECK(cez_panel_set(chip, "hpd1=1") == 0 && SENSOR == 0 && (rd(DCN_DC_GPIO_HPD_Y) & 0x100));
	wr(DCN_HPD1_DC_HPD_CONTROL, 0x10000000);
	CHECK(SENSOR == 0x12);
	CHECK(cez_panel_set(chip, "hpd1=0") == 0 && (SENSOR & 0x12) == 0);

	/* the mark of a change: set by the level the polarity names, stands until it is acknowledged */
	CHECK(SENSOR == 1);
	wr(DCN_HPD1_DC_HPD_INT_CONTROL, 1);
	CHECK(SENSOR == 0 && rd(DCN_HPD1_DC_HPD_INT_CONTROL) == 0);
	wr(DCN_HPD1_DC_HPD_INT_CONTROL, 0x100);
	CHECK(SENSOR == 0 && cez_panel_set(chip, "hpd1=1") == 0 && SENSOR == 0x13);

	/* the filter: 500 ms in, 100 ms out, as link_hpd.c sets it */
	wr(DCN_HPD1_DC_HPD_TOGGLE_FILT_CNTL, 10 << 20 | 50);
	CHECK(cez_panel_set(chip, "hpd1=0") == 0 && (SENSOR & 0x12) == 0x10);
	MS(99);
	CHECK((SENSOR & 0x12) == 0x10);
	MS(1);
	CHECK((SENSOR & 0x12) == 0);
	CHECK(cez_panel_set(chip, "hpdbounce=3,hpdbouncems=20,hpd1=1") == 0);
	for (i = 0; i < 60; i++, MS(2)) {	/* 6 phases of 20 ms, not one long enough */
		v = SENSOR;
		seen_[v >> 1 & 1]++;
		CHECK((v & 0x10) == 0);
	}
	CHECK(seen_[0] == 30 && seen_[1] == 30);
	MS(499);
	CHECK((SENSOR & 0x12) == 2);
	MS(1);
	CHECK((SENSOR & 0x12) == 0x12);
	/* without a filter the bounce comes through; looked at only afterwards, it is over */
	wr(DCN_HPD1_DC_HPD_TOGGLE_FILT_CNTL, 0);
	CHECK(cez_panel_set(chip, "hpd1=0") == 0 && (SENSOR & 0x12) == 0);
	MS(20);
	CHECK((SENSOR & 0x12) == 0x12);
	MS(20);
	CHECK((SENSOR & 0x12) == 0);
	MS(1000);
	CHECK((SENSOR & 0x12) == 0);

	/* refusals */
	REFUSED("bits the register does not have", wr(DCN_HPD1_DC_HPD_CONTROL, 0xffffffff));
	REFUSED("bits the register does not have", wr(DCN_HPD1_DC_HPD_TOGGLE_FILT_CNTL, 0x100));
	REFUSED("sends no interrupt", wr(DCN_HPD1_DC_HPD_INT_CONTROL, 0x10000));
	REFUSED("write to the display", wr(DCN_HPD1_DC_HPD_INT_STATUS, 0));
	REFUSED("write to the display", wr(DCN_HPD1_DC_HPD_INT_CONTROL + 2, 0));
	CHECK(rd(DCN_HPD1_DC_HPD_CONTROL) == 0x10000000);

	/* a sensor that takes no writes; one that answers ones; the plug stays through a restart, the registers do not */
	lit("hpddeaf=2,hpd1=1");
	wr(DCN_HPD1_DC_HPD_CONTROL, 0x10000000);
	CHECK(rd(DCN_HPD1_DC_HPD_CONTROL) == 0 && SENSOR == 0 && errs == 0);
	lit("hpdones=2");
	CHECK(SENSOR == 0xffffffff && rd(DCN_HPD1_DC_HPD_CONTROL) == 0xffffffff && rd(DCN_HPD0_DC_HPD_CONTROL) == 0 && rd(DCN_HPD2_DC_HPD_CONTROL) == 0);
	lit("hpd1=1");
	wr(DCN_HPD1_DC_HPD_CONTROL, 0x10000000);
	CHECK(SENSOR == 0x12 && cez_panel_set(chip, "wake=1") == 0 && rd(DCN_HPD1_DC_HPD_CONTROL) == 0 && SENSOR == 0);
	wr(DCN_HPD1_DC_HPD_CONTROL, 0x10000000);
	CHECK(SENSOR == 0x12);
	lit("hpdstart=1 dark=0");
	CHECK(rd(DCN_HPD1_DC_HPD_CONTROL) == 0x10000000 && SENSOR == 0);
	lit("hpdstart=2 dark=0");
	CHECK(rd(DCN_HPD1_DC_HPD_CONTROL) == 0x10fa09c4);
	CHECK(cez_panel_set(chip, "hpd1=2") == -1 && cez_panel_set(chip, "hpdstart=3") == -1 && cez_panel_set(chip, "hpdbounce=-1") == -1 && cez_panel_set(chip, "hpdbouncems=-1") == -1);
	CHECK(errs == 0);

	/* five sockets, each with its own sensor, pin and switch: the panel is plugged from the start, the others are empty, and a hand on one moves no other */
	for (i = 0; i < 5; i++) {
		static const uint32_t pins[5] = { 1, 0x100, 0x10000, 0x1000000, 0x4000000 };
		char on[32];
		uint32_t n;

		lit("hpdstart=1 dark=0");
		snprintf(on, sizeof(on), "hpd0=%d", i == 0);
		CHECK(rd(DCN_DC_GPIO_HPD_Y) == 1 && cez_panel_set(chip, on) == 0);
		snprintf(on, sizeof(on), "hpd%d=1", i);
		CHECK(cez_panel_set(chip, on) == 0 && rd(DCN_DC_GPIO_HPD_Y) == pins[i]);
		for (n = 0; n < 5; n++)
			CHECK((rd(DCN_HPD0_DC_HPD_INT_STATUS + 8 * n) & 0x12) == (n == (uint32_t)i ? 0x12 : 0));
		wr(DCN_HPD0_DC_HPD_CONTROL + 8 * (uint32_t)i, 0);
		for (n = 0; n < 5; n++)
			CHECK(rd(DCN_HPD0_DC_HPD_CONTROL + 8 * n) == (n == (uint32_t)i ? 0 : 0x10000000));
	}
	CHECK(cez_panel_set(chip, "hpd5=1") == -1 && cez_panel_set(chip, "hpddeaf=32") == -1 && errs == 0);
}

/* ---- HDMI's i2c line, in AMD's order: hw_ddc.c, dce_i2c_hw.c ---- */

#define ST rd(DCN_DC_I2C_SW_STATUS)
#define SPEED_100 (240u << 16 | 2 << 8 | 2)
#define US(n) (now += (uint64_t)(n) * 1000)

static void
i2c_pads(void)
{
	wr(DCN_DC_GPIO_DDC2_MASK, rd(DCN_DC_GPIO_DDC2_MASK) | 0x1010);
	wr(DCN_DC_GPIO_DDC2_MASK, rd(DCN_DC_GPIO_DDC2_MASK) & ~0x10000u);
	wr(DCN_DC_GPIO_AUX_CTRL_5, rd(DCN_DC_GPIO_AUX_CTRL_5) | 0x2000);
	wr(DCN_PHY_AUX_CNTL, (rd(DCN_PHY_AUX_CNTL) & ~0x3000u) | 0x1000);
}

static void
i2c_open(void)
{
	i2c_pads();
	wr(DCN_DC_I2C_ARBITRATION, 0x100000);
	wr(DCN_DC_I2C_CONTROL, 0x108);
	wr(DCN_DC_I2C_DDC2_SETUP, 3u << 24 | 0x44);
	wr(DCN_DC_I2C_DDC2_SPEED, SPEED_100);
}

static void
i2c_bytes(uint32_t n, const uint8_t *b, int first)
{
	uint32_t k;

	for (k = 0; k < n; k++)
		wr(DCN_DC_I2C_DATA, (uint32_t)b[k] << 8 | (first && k == 0 ? 0x80000000u : 0));
}

/* sets up: offset o of address a, then n bytes read */
static void
i2c_ask(uint8_t a, uint8_t o, uint32_t n)
{
	uint8_t b[3] = { a, o, a | 1 };

	wr(DCN_DC_I2C_TRANSACTION0, 1 << 16 | 0x1100);
	wr(DCN_DC_I2C_TRANSACTION1, n << 16 | 0x3101);
	i2c_bytes(3, b, 1);
	wr(DCN_DC_I2C_CONTROL, 0x108);
	wr(DCN_DC_I2C_CONTROL, 0x100100);
}

static uint32_t
i2c_run(uint32_t limit_ms)
{
	uint32_t k;

	wr(DCN_DC_I2C_CONTROL, rd(DCN_DC_I2C_CONTROL) | 1);
	for (k = 0; k < limit_ms * 10 && (ST & 3) == 1; k++)
		US(100);
	return (ST);
}

static void
i2c_fetch(uint32_t from, uint32_t n, uint8_t *to_)
{
	uint32_t k;

	wr(DCN_DC_I2C_DATA, 0x80000001u | from << 16);
	for (k = 0; k < n; k++)
		to_[k] = (uint8_t)(rd(DCN_DC_I2C_DATA) >> 8);
}

static uint32_t
i2c_get(uint8_t a, uint8_t o, uint32_t n, uint8_t *to_)
{
	uint32_t s;

	memset(to_, 0x55, n);
	i2c_ask(a, o, n);
	s = i2c_run(1000);
	if (s == 4)
		i2c_fetch(3, n, to_);
	return (s);
}

static uint32_t
i2c_put(uint8_t a, uint8_t o, uint8_t v)
{
	uint8_t b[3] = { a, o, v };

	wr(DCN_DC_I2C_TRANSACTION0, 2 << 16 | 0x3100);
	i2c_bytes(3, b, 1);
	wr(DCN_DC_I2C_CONTROL, 0x108);
	wr(DCN_DC_I2C_CONTROL, 0x100);
	return (i2c_run(1000));
}

static int
sum_ok(const uint8_t *e)
{
	uint32_t k, s = 0;

	for (k = 0; k < 128; k++)
		s += e[k];
	return ((s & 0xff) == 0);
}

#define GO_ (wr(DCN_DC_I2C_CONTROL, rd(DCN_DC_I2C_CONTROL) | 1))

static void
t_i2c(void)
{
	char name[400], set[440];
	int fd;
	static const uint8_t head[8] = { 0, 255, 255, 255, 255, 255, 255, 0 };
	uint8_t e[600], f[600], b[4] = { 0xa0, 0, 0xa1, 0 };
	uint64_t t0;
	uint32_t k, n;
	FILE *o;

	/* a monitor without extension; the time: 1 + 9 + 9 + 1 + 9 + 128 * 9 + 1 bits of 10 us */
	lit("hpd1=1");
	CHECK(rd(DCN_MICROSECOND_TIME_BASE_DIV) == 0x120230 && rd(DCN_DC_GPIO_DDC2_Y) == 0x101 && ST == 0);
	i2c_open();
	CHECK(rd(DCN_DC_I2C_ARBITRATION) == 0x100004);
	i2c_ask(0xa0, 0, 128);
	t0 = now;
	GO_;
	CHECK(ST == 1);
	now = t0 + 11819999;
	CHECK(ST == 1 && rd(DCN_DC_I2C_DDC2_HW_STATUS) == 0);
	now = t0 + 11820000;
	CHECK(ST == 4 && (rd(DCN_DC_I2C_INTERRUPT_CONTROL) & 1));
	wr(DCN_DC_I2C_INTERRUPT_CONTROL, 2);
	CHECK(rd(DCN_DC_I2C_INTERRUPT_CONTROL) == 0 && ST == 4);
	i2c_fetch(3, 128, e);
	CHECK(errs == 0 && memcmp(e, head, 8) == 0 && sum_ok(e) && e[126] == 0);
	REFUSED("nothing more", rd(DCN_DC_I2C_DATA));
	CHECK(i2c_get(0xa0, 120, 16, f) == 4 && memcmp(f, e + 120, 8) == 0 && f[8] == 0xff);
	CHECK(i2c_get(0xa8, 1, 1, f) == 0x1104);	/* it promises no SCDC: address not taken */
	CHECK(cez_panel_set(chip, "scdc=1") == 0 && i2c_get(0xa8, 1, 1, f) == 4 && f[0] == 1);

	/* one with HDMI 2.0, in one piece and in two; the pointer goes on by itself */
	CHECK(cez_panel_set(chip, "scdc=0 edid=1") == 0 && i2c_get(0xa0, 0, 256, e) == 4 && sum_ok(e) && sum_ok(e + 128) && e[126] == 1 && e[128] == 2);
	CHECK(i2c_get(0xa0, 0, 128, f) == 4);
	b[0] = 0xa1;
	wr(DCN_DC_I2C_TRANSACTION0, 128 << 16 | 0x3101);
	i2c_bytes(1, b, 1);
	wr(DCN_DC_I2C_CONTROL, 0x108);
	CHECK(rd(DCN_DC_I2C_CONTROL) == 0x100 && i2c_run(100) == 4);
	i2c_fetch(1, 128, f + 128);
	CHECK(memcmp(e, f, 256) == 0);

	/* SCDC */
	CHECK(i2c_get(0xa8, 1, 1, f) == 4 && f[0] == 1 && i2c_put(0xa8, 2, 1) == 4 && i2c_put(0xa8, 0x20, 3) == 4);
	CHECK(i2c_get(0xa8, 0x20, 2, f) == 4 && f[0] == 3 && f[1] == 0);
	CHECK(cez_panel_set(chip, "hpd1=0") == 0 && i2c_get(0xa0, 0, 128, f) == 0x1104);
	CHECK(cez_panel_set(chip, "hpd1=1") == 0 && i2c_get(0xa8, 0x20, 1, f) == 4 && f[0] == 0);
	CHECK(cez_panel_set(chip, "scdc=2") == 0 && i2c_get(0xa8, 0x20, 1, f) == 0x1104 && cez_panel_set(chip, "scdc=0") == 0);
	REFUSED("may not write", i2c_put(0xa8, 0x21, 1));
	REFUSED("monitor's EDID", i2c_put(0xa0, 5, 1));
	CHECK(errs == 3);

	/* another's content, by file */
	for (k = 0; k < 257; k++)
		f[k] = (uint8_t)(k * 7);
	snprintf(name, sizeof(name), "%s/cezedidXXXXXX", getenv("TMPDIR") != NULL ? getenv("TMPDIR") : "/tmp");
	if ((fd = mkstemp(name)) < 0)
		exit(2);
	close(fd);
	snprintf(set, sizeof(set), "edidfile=%s edidsum=0", name);
	for (n = 128; n <= 257; n += n == 256 ? 1 : 128) {
		if ((o = fopen(name, "wb")) == NULL || fwrite(f, 1, n, o) != n || fclose(o) != 0)
			exit(2);
		CHECK(cez_panel_set(chip, set) == (n == 257 ? -1 : 0));
		CHECK(i2c_get(0xa0, 0, 256, e) == 4 && memcmp(e, f, n == 257 ? 256 : n) == 0 && (n != 128 || e[128] == 0xff));
	}
	unlink(name);
	CHECK(cez_panel_set(chip, "edidfile=/nowhere") == -1 && cez_panel_set(chip, "edid=2") == -1);

	/* faults */
	CHECK(cez_panel_set(chip, "edid=1 edidsum=2") == 0 && i2c_get(0xa0, 0, 256, e) == 4 && sum_ok(e) && !sum_ok(e + 128));
	CHECK(cez_panel_set(chip, "edidsum=0 i2cnone=1 i2ctimes=2") == 0 && i2c_get(0xa0, 0, 8, e) == 0x1104 && i2c_get(0xa0, 0, 8, e) == 0x1104 && i2c_get(0xa0, 0, 8, e) == 4);
	CHECK(cez_panel_set(chip, "i2cnone=0 i2ctimes=0 i2cnack=2") == 0 && i2c_get(0xa0, 0, 8, e) == 0x1104);
	CHECK(cez_panel_set(chip, "i2cnack=3") == 0 && i2c_get(0xa0, 0, 8, e) == 0x2104 && i2c_put(0xa8, 0x20, 1) == 0x1104);
	CHECK(cez_panel_set(chip, "i2cnack=0") == 0 && i2c_get(0xa8, 0x20, 1, e) == 4 && e[0] == 0);
	CHECK(cez_panel_set(chip, "i2cslow=1000") == 0);
	t0 = now;
	CHECK(i2c_get(0xa0, 0, 128, e) == 4 && now - t0 > 142000000 && now - t0 < 144000000 && sum_ok(e));
	CHECK(cez_panel_set(chip, "i2cslow=0 i2cstuck=1") == 0 && rd(DCN_DC_GPIO_DDC2_Y) == 1 && i2c_get(0xa0, 0, 128, e) == 0x20);
	CHECK(cez_panel_set(chip, "i2cstuck=2") == 0 && i2c_get(0xa0, 0, 128, e) == 1);
	REFUSED("while a transfer runs", wr(DCN_DC_I2C_DDC2_SPEED, SPEED_100));
	REFUSED("while a transfer runs", wr(DCN_DC_I2C_CONTROL, 0x108));
	REFUSED("while a transfer runs", rd(DCN_DC_I2C_DATA));
	wr(DCN_DC_I2C_CONTROL, 0x10a);	/* AMD's way out */
	CHECK(ST == 0 && cez_panel_set(chip, "i2cstuck=0") == 0);
	wr(DCN_DC_I2C_CONTROL, 0x108);
	CHECK(i2c_get(0xa0, 0, 128, e) == 4 && sum_ok(e));

	/* pulled while it is read: the engine is content, the rest is ones, and the sensor says so */
	wr(DCN_HPD1_DC_HPD_CONTROL, 0x10000000);
	CHECK((SENSOR & 2) && cez_panel_set(chip, "i2cpull=40") == 0 && i2c_get(0xa0, 0, 128, f) == 4 && memcmp(e, f, 40) == 0);
	for (k = 40; k < 128 && f[k] == 0xff; k++)
		;
	CHECK(k == 128 && (SENSOR & 2) == 0 && i2c_get(0xa0, 0, 8, f) == 0x1104);
	CHECK(cez_panel_set(chip, "hpd1=1") == 0 && i2c_get(0xa0, 0, 128, f) == 4 && memcmp(e, f, 128) == 0);
	i2c_ask(0xa0, 0, 128);	/* by hand, 3 ms after the beginning: (300 - 30) / 9 bytes */
	GO_;
	US(3000);
	CHECK(ST == 1 && cez_panel_set(chip, "hpd1=0") == 0 && ST == 1);
	US(20000);
	CHECK(ST == 4);
	i2c_fetch(3, 128, f);
	CHECK(memcmp(e, f, 30) == 0 && f[30] == 0xff && f[31] == 0xff && f[127] == 0xff);

	/* refusals */
	lit("hpd1=1");
	REFUSED("asked for the engine", wr(DCN_DC_I2C_DDC2_SPEED, SPEED_100));
	wr(DCN_DC_I2C_ARBITRATION, 0x100000);
	wr(DCN_DC_I2C_DDC2_SPEED, SPEED_100);
	i2c_ask(0xa0, 0, 8);
	REFUSED("not enabled", GO_);
	wr(DCN_DC_I2C_DDC2_SETUP, 3u << 24 | 0x44);
	REFUSED("pads", GO_);
	i2c_pads();
	wr(DCN_DC_GPIO_DDC2_MASK, rd(DCN_DC_GPIO_DDC2_MASK) | 0x101);
	REFUSED("holds the lines", GO_);
	wr(DCN_DC_GPIO_DDC2_MASK, rd(DCN_DC_GPIO_DDC2_MASK) & ~0x101u);
	wr(DCN_DC_I2C_DDC2_SPEED, 239u << 16 | 0x202);
	REFUSED("100 kHz", GO_);
	wr(DCN_DC_I2C_DDC2_SPEED, 240u << 16 | 0x201);
	REFUSED("THRESHOLD", GO_);
	wr(DCN_DC_I2C_DDC2_SPEED, SPEED_100);
	REFUSED("only line 1", wr(DCN_DC_I2C_CONTROL, 0x100001));
	REFUSED("with a reset", wr(DCN_DC_I2C_CONTROL, 0x100109));
	REFUSED("without STOP", wr(DCN_DC_I2C_CONTROL, 0x101));
	CHECK(ST == 0);
	GO_;
	MS(5);
	CHECK(ST == 4);
	REFUSED("last result", GO_);
	i2c_ask(0xa0, 0, 8);
	wr(DCN_DC_I2C_TRANSACTION1, 8 << 16 | 0x1101);
	REFUSED("without STOP", GO_);
	wr(DCN_DC_I2C_TRANSACTION1, 8 << 16 | 0x2101);
	REFUSED("without START", GO_);
	wr(DCN_DC_I2C_TRANSACTION1, 0x3101);
	REFUSED("without bytes", GO_);
	wr(DCN_DC_I2C_TRANSACTION1, 536 << 16 | 0x3101);
	REFUSED("buffer holds", GO_);
	wr(DCN_DC_I2C_TRANSACTION1, 8 << 16 | 0x3101);
	b[0] = 0xa0;
	b[2] = 0xa0;
	i2c_bytes(3, b, 1);
	REFUSED("lowest bit", GO_);
	b[2] = 0xa1;
	i2c_bytes(4, b, 1);
	REFUSED("more bytes in the buffer", GO_);
	i2c_bytes(2, b, 1);
	REFUSED("fewer bytes", GO_);
	REFUSED("does not follow", wr(DCN_DC_I2C_DATA, 0x80050000));
	REFUSED("nothing has been received", wr(DCN_DC_I2C_DATA, 0x80050001));
	REFUSED("no place to read", rd(DCN_DC_I2C_DATA));
	REFUSED("does not know", wr(DCN_DC_I2C_CONTROL, 0x104));
	REFUSED("does not know", wr(DCN_DC_I2C_DDC2_SETUP, 0x50));
	REFUSED("does not know", wr(DCN_DC_I2C_ARBITRATION, 0x1000));
	REFUSED("gives it back at once", wr(DCN_DC_I2C_ARBITRATION, 0x300000));
	REFUSED("not this line's", wr(DCN_DC_GPIO_AUX_CTRL_5, 0x3000));
	REFUSED("write to the display", wr(DCN_DC_I2C_DDC1_SPEED, SPEED_100));
	REFUSED("write to the display", wr(DCN_DC_GPIO_DDC1_MASK, 0x1010));
	REFUSED("write to the display", wr(DCN_DC_I2C_SW_STATUS, 0));
	wr(DCN_DC_I2C_ARBITRATION, 0x200000);
	CHECK(rd(DCN_DC_I2C_ARBITRATION) == 0);
	REFUSED("asked for the engine", wr(DCN_DC_I2C_CONTROL, 0x108));

	/* a restart takes everything away but the monitor's description */
	lit("hpd1=1 edid=1");
	i2c_open();
	CHECK(i2c_put(0xa8, 0x20, 1) == 4 && cez_panel_set(chip, "wake=1") == 0 && rd(DCN_DC_I2C_ARBITRATION) == 0 && rd(DCN_DC_GPIO_DDC2_MASK) == 0x10000);
	i2c_open();
	CHECK(i2c_get(0xa8, 0x20, 1, f) == 4 && f[0] == 0 && i2c_get(0xa0, 126, 1, f) == 4 && f[0] == 1);
	CHECK(errs == 0);
}

/* ---- display pipe 1 (cez_two.c): dcn20_hwseq.c's order, 1920x1080 at 60 Hz, 148.5 MHz ---- */
static const struct { uint32_t reg, v; const char *why; } up[] = {
	{ DCN_DC_IP_REQUEST_CNTL, 1, NULL }, { DCN_DOMAIN3_PG_CONFIG, 0, "dpp-power" }, { DCN_DOMAIN2_PG_CONFIG, 0, "hubp-power" }, { DCN_DC_IP_REQUEST_CNTL, 0, NULL },
	{ DCN_OPP_PIPE1_OPP_PIPE_CONTROL, 1, "opp-clock" }, { DCN_ODM1_OPTC_DATA_SOURCE_SELECT, 0x100, "optc-source" }, { DCN_ODM1_OPTC_INPUT_CLOCK_CONTROL, 3, "optc-clock" },
	{ DCN_OTG1_OTG_CLOCK_CONTROL, 3, "otg-clock" }, { DCN_OTG1_OTG_H_TOTAL, 2199, NULL }, { DCN_OTG1_OTG_V_TOTAL, 1124, NULL },
	{ DCN_OTG1_OTG_H_BLANK_START_END, 192 << 16 | 2112, "timing" }, { DCN_OTG1_OTG_V_BLANK_START_END, 41 << 16 | 1121, "timing" },
	{ DCN_OTG1_OTG_V_SYNC_A, 5 << 16, NULL }, { DCN_OTG1_OTG_VSTARTUP_PARAM, 30, NULL }, { DCN_OTG1_OTG_VUPDATE_PARAM, 200 << 16 | 100, NULL },
	{ DCN_VTG1_CONTROL, 1u << 31, "vtg-off" }, { DCN_OTG1_OTG_CONTROL, 1, "otg-off" },
	{ DCN_HUBP1_HUBP_CLK_CNTL, 1, "hubp-clock" }, { DCN_DPP_TOP1_DPP_CONTROL, 0x10, "dpp-clock" },
	{ DCN_MPCC1_MPCC_BOT_SEL, 15, NULL }, { DCN_MPCC1_MPCC_TOP_SEL, 1, "mpcc-top" }, { DCN_MPCC1_MPCC_OPP_ID, 1, "mpcc-opp" }, { DCN_MPC_OUT1_MUX, 1, "mpc-out" },
	{ DCN_HUBP1_DCSURF_SURFACE_CONFIG, 8, "format" }, { DCN_HUBP1_DCSURF_PRI_VIEWPORT_DIMENSION, 1080 << 16 | 1920, NULL }, { DCN_HUBPREQ1_DCSURF_SURFACE_PITCH, 1919, NULL },
	{ DCN_HUBPREQ1_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH, 0xf4, NULL }, { DCN_HUBPREQ1_DCSURF_PRIMARY_SURFACE_ADDRESS, 0x4000000, "no-address" },
	{ DCN_HUBP1_DCHUBP_CNTL, 1 << 4, "hubp-blank" } };
enum { NUP = sizeof(up) / sizeof(up[0]) };
#define FRAME1 (2200ull * 1125)
static uint64_t since;		/* when pipe 1's timing began */

static struct cez_panel seen2(void) { struct cez_panel p; memset(&p, 0, sizeof(p)); cez_panel2(chip, &p); return (p); }
static uint32_t count2(void) { return (rd(DCN_OTG1_OTG_STATUS_FRAME_COUNT)); }
static int pending2(void) { return (rd(DCN_HUBPREQ1_DCSURF_FLIP_CONTROL) >> 8 & 1); }
static void to2(uint64_t frame, uint64_t line) { now = since + ((frame * 1125 + line) * 2200 + 1100) * 1000 / 148500 * 1000 + 1000; }

static int
says(const char *what)
{
	char t[1600];

	cez_panel_text(chip, t, sizeof(t));
	return (strstr(t, what) != NULL);
}

static void
flip2(uint64_t a)
{
	wr(DCN_HUBPREQ1_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH, (uint32_t)(a >> 32));
	wr(DCN_HUBPREQ1_DCSURF_PRIMARY_SURFACE_ADDRESS, (uint32_t)a);
}

/* all steps but one */
static void
bring_up(const char *how, int without)
{
	char t[300];
	int i;

	snprintf(t, sizeof(t), "two=1,screens=0 pipe=1 pixclk=148500000 screens=0x4000000:0x800000:3 %s", how ? how : "");
	lit(NULL);
	CHECK(cez_panel_set(chip, t) == 0);
	since = now;
	for (i = 0; i < NUP; i++)
		if (i != without)
			wr(up[i].reg, up[i].v);
	to2(2, 500);
}

static void
t_two(void)
{
	uint32_t a, b, c1, *v = (uint32_t *)(void *)(vram + 0x4000000);
	unsigned int i, e, n;
	uint64_t was;

	/* without the switch nothing of it is there */
	lit(NULL);
	CHECK(!says("pipe1") && cez_panel2(chip, &(struct cez_panel){ 0 }) == 0);
	CHECK(cez_panel_set(chip, "pipe=1 noflip=1") == -1 && cez_panel_set(chip, "pixclk=5") == -1 && cez_panel_set(chip, "two=2") == -1);
	for (i = 0; i < NUP; i++)
		REFUSED("write to the display", wr(up[i].reg, up[i].v));

	bring_up(NULL, -1);
	CHECK(errs == 0 && says("pipe1=lit vram1=0x4000000 size1=1920x1080"));
	CHECK(seen2().lit && seen2().offset == 0x4000000 && seen2().stride == 7680 && seen().lit && seen().offset == 0 && seen().flips == 0);
	CHECK(rd(DCN_DOMAIN2_PG_STATUS) == 0x10000000 && (rd(DCN_OPP_PIPE1_OPP_PIPE_CONTROL) & 2) && (rd(DCN_ODM1_OPTC_INPUT_CLOCK_CONTROL) & 4) && rd(DCN_MPCC1_MPCC_STATUS) == 2 && (rd(DCN_OTG1_OTG_CLOCK_CONTROL) & 0x100));
	CHECK((rd(DCN_OTG1_OTG_STATUS_POSITION) & 0x7fff) == 500 && count2() == 2);
	/* each pipe at its own rate */
	a = count(), b = count2();
	now += 1000000000;
	CHECK(count2() - b == 60 && count() - a >= pan->hz - 1 && count() - a <= pan->hz + 1);

	/* every link of the chain */
	for (i = 0; i < NUP; i++) {
		char w[60];

		if (up[i].why == NULL || (pan == panels && strstr(up[i].why, "-power")))	/* the real chip's firmware leaves the power on */
			continue;
		bring_up(NULL, (int)i);
		/* what firmware left without power has forgotten the link to the timing too */
		snprintf(w, sizeof(w), "pipe1=dark:%s ", pan != panels && i == NUP - 1 ? "hubp-vtg" : up[i].why);
		CHECK(says(w) && !seen2().lit && seen().lit);
	}
	bring_up("pixclk=0", -1);
	CHECK(says("pipe1=dark:pixel-clock ") && count2() == 0);
	wr(DCN_DP_DTO1_MODULO, 598875000), wr(DCN_DP_DTO1_PHASE, 148500000), wr(DCN_OTG1_PIXEL_RATE_CNTL, 0x10);
	was = now;
	now += 1000000000;
	CHECK(says("pipe1=lit") && count2() == 60 && now > was);
	bring_up(NULL, -1);
	wr(DCN_HUBP1_DCSURF_PRI_VIEWPORT_DIMENSION, 1080 << 16 | 1280);
	CHECK(says("pipe1=dark:size "));
	bring_up(NULL, -1);
	wr(DCN_HUBP1_DCHUBP_CNTL, 0);
	CHECK(says("pipe1=dark:hubp-vtg "));

	bring_up("screens=0x1f000000:0x1000000:1", -1);
	flip2(BASE + 0x1f800000);
	to2(3, 500);
	CHECK(says("pipe1=lit vram1=0x1f800000 "));
	wr(DCN_HUBPREQ1_DCSURF_SURFACE_PITCH, 0x3fff);
	CHECK(says("pipe1=dark:beyond-memory ") && !seen2().lit);

	/* power */
	bring_up(NULL, -1);
	REFUSED("without DC_IP_REQUEST_CNTL", wr(DCN_DOMAIN2_PG_CONFIG, 0x100));
	wr(DCN_DC_IP_REQUEST_CNTL, 1);
	REFUSED("that is drawing", wr(DCN_DOMAIN2_PG_CONFIG, 0x100));
	wr(DCN_HUBP1_DCHUBP_CNTL, 0x11);
	e = errs;
	wr(DCN_DOMAIN2_PG_CONFIG, 0x100), wr(DCN_DOMAIN3_PG_CONFIG, 0x100);
	CHECK(errs == e && rd(DCN_DOMAIN2_PG_STATUS) >> 30 == 2 && rd(DCN_HUBPREQ1_DCSURF_SURFACE_PITCH) == 0);
	REFUSED("HUBP has no power", wr(DCN_HUBPREQ1_DCSURF_SURFACE_PITCH, 1919));
	REFUSED("DPP has no power", wr(DCN_DPP_TOP1_DPP_CONTROL, 0x10));
	wr(DCN_DOMAIN2_PG_CONFIG, 0);
	CHECK(rd(DCN_HUBPREQ1_DCSURF_SURFACE_PITCH) == 0 && (rd(DCN_HUBP1_DCHUBP_CNTL) & 1) && !seen2().lit);

	/* refusals */
	bring_up(NULL, -1);
	REFUSED("another timing", wr(DCN_OTG1_OTG_V_TOTAL, 1200));
	REFUSED("clock of another pipe", wr(DCN_DPPCLK_DTO_CTRL, rd(DCN_DPPCLK_DTO_CTRL) ^ 1));
	REFUSED("only be read", wr(DCN_OTG1_OTG_STATUS, 0));
	REFUSED("pipe 1: flip to", flip2(BASE + 0x6000000));
	CHECK(strstr(last, "VRAM 0x6000000") != NULL);
	REFUSED("pipe 1: HUBPREQ1_VMID_SETTINGS_0", wr(DCN_HUBPREQ1_VMID_SETTINGS_0, 1));

	/* flips: only this pipe's, at its own VUPDATE; none while the lock is held */
	bring_up(NULL, -1);
	flip2(BASE + 0x4800000);
	CHECK(pending2() && !pending() && seen2().offset == 0x4000000);
	to2(3, 100);
	CHECK(!pending2() && seen2().offset == 0x4800000 && seen().offset == 0 && errs == 0);
	wr(DCN_OTG1_OTG_MASTER_UPDATE_LOCK, 1);
	CHECK(rd(DCN_OTG1_OTG_MASTER_UPDATE_LOCK) == 0x101);
	flip2(BASE + 0x4000000);
	to2(4, 500);
	CHECK(pending2() && seen2().offset == 0x4800000);
	wr(DCN_OTG1_OTG_MASTER_UPDATE_LOCK, 0);
	CHECK(pending2());
	to2(5, 100);
	CHECK(!pending2() && seen2().offset == 0x4000000 && errs == 0);

	/* two pictures, two checksums */
	bring_up(NULL, -1);
	memset(v, 0, 0x800000);
	wr(DCN_OTG1_OTG_CRC0_WINDOWA_X_CONTROL, 1920 << 16), wr(DCN_OTG1_OTG_CRC0_WINDOWA_Y_CONTROL, 8 << 16);
	wr(DCN_OTG1_OTG_CRC_CNTL, 0x11);
	to2(8, 500);
	a = rd(DCN_OTG1_OTG_CRC0_DATA_RG);
	v[5] = 0x123456;
	to2(9, 500);
	b = rd(DCN_OTG1_OTG_CRC0_DATA_RG);
	to2(10, 500);
	CHECK(a != b && b == rd(DCN_OTG1_OTG_CRC0_DATA_RG) && rd(DCN_OTG0_OTG_CRC0_DATA_RG) == 0);
	v[5] = 0;

	/* the faults, one pipe at a time */
	bring_up("nocount=1", -1);
	a = count2(), c1 = count();
	to2(9, 500);
	CHECK(count2() == a && count() != c1 && seen2().lit);
	bring_up("noflip=1 inuse=1", -1);	/* spoils the first address */
	CHECK(says("dark:no-address") && pending2());
	bring_up(NULL, -1);
	CHECK(cez_panel_set(chip, "noflip=-1") == 0);
	flip2(BASE + 0x4800000);
	to2(4, 500);
	CHECK(!pending2() && seen2().latched == 2);
	CHECK(cez_panel_set(chip, "noflip=0 pipe=1 noflip=-1,odd=2,oddreg=1") == 0);
	flip2(BASE + 0x4000000);
	to2(6, 500);
	CHECK(pending2() && count2() == 0xffffffff && count() < 0xffffff);
	CHECK(cez_panel_set(chip, "pipe=1 odd=0 underflow=3") == 0 && rd(DCN_HUBP1_DCHUBP_CNTL) >> 28 == 3 && rd(DCN_HUBP0_DCHUBP_CNTL) >> 28 == 0);
	wr(DCN_HUBP1_DCHUBP_CNTL, rd(DCN_HUBP1_DCHUBP_CNTL) | 1u << 31);
	CHECK(rd(DCN_HUBP1_DCHUBP_CNTL) >> 28 == 0 && cez_panel_set(chip, "pipe=1 panel=1") == -1 && cez_panel_set(chip, "pipe=1 hz=60") == -1);

	/* messages have the pipe's own number, and whoever runs the model is told when */
	bring_up(NULL, -1);
	ring_only();
	allow(DCN_OTG1_OTG_GLOBAL_SYNC_STATUS, 1, 1 << 4, 1);
	was = cez_panel_next(chip);
	CHECK(was > now && was < now + 17000000);
	now = was;
	cez_panel_tick(chip);
	CHECK((ring[0] & 0xffff) == (0x3d << 8 | 4) && says("irqs1=1 noirq1=0"));
	bring_up("irqlost=1", -1);
	ring_only();
	allow(DCN_OTG1_OTG_GLOBAL_SYNC_STATUS, 1, 1 << 4, 1);
	now = cez_panel_next(chip);
	cez_panel_tick(chip);
	CHECK(ring[0] == 0 && says("irqs1=0 noirq1=1"));

	/* gone, off and on again, a restart */
	CHECK(cez_panel_set(chip, "gone=1") == 0 && rd(DCN_OTG1_OTG_CONTROL) == 0xffffffff && cez_panel_set(chip, "gone=0") == 0);
	bring_up(NULL, -1);
	a = count2();
	wr(DCN_OTG1_OTG_CONTROL, 0);
	now += 1000000000;
	CHECK(count2() == a && says("dark:otg-off") && seen().lit);
	wr(DCN_OTG1_OTG_CONTROL, 1);
	now += 1000000000;
	CHECK(count2() == a + 60 && seen2().lit && errs == 0);
	cez_reset(chip, 0);
	n = says("pipe1=dark:otg-clock ");
	CHECK(n && seen().lit && errs == 0);
	free(chip), chip = NULL;
}

/* ---- from pipe 1 to the HDMI socket (cez_dig.c): 148.5 MHz from PHY B, then DIG1; the wait for the PLL stands before the lanes ---- */
#define PHY(n) DPCS_RDPCSTX1_RDPCSTX_##n
enum { WAIT = 0xffffffff };
static const struct { uint32_t reg, v; const char *why; } way[] = {
	{ DCN_OTG1_PHYPLL_PIXEL_RATE_CNTL, 1, "phypll-source" }, { DCN_PHYPLLB_PIXCLK_RESYNC_CNTL, 0x100, "phypllb-gate" },
	{ PHY(PHY_CNTL7), 61440u << 16, NULL }, { PHY(PHY_CNTL11), 28 << 4, NULL }, { PHY(PHY_CNTL0), 0x101, NULL }, { PHY(CLOCK_CNTL), 1, "phy-refclk" },
	{ PHY(PHY_CNTL6), 1 << 19, NULL }, { PHY(PHY_CNTL0), 0x100, "phy-reset" }, { PHY(CNTL), 0, NULL }, { PHY(PHY_CNTL6), 1 << 19 | 0x4444, "pll-off" }, { WAIT, 60000, "pll-unlocked" },
	{ DCN_DIG1_DIG_CLOCK_PATTERN, 0x1f, "tmds-clock" }, { DCN_DIG1_DIG_FE_CNTL, 1, "dig-source" }, { DCN_DIG1_DIG_BE_CNTL, 3 << 16, NULL }, { DCN_DIG1_DIG_BE_CNTL, 1 << 28 | 3 << 16 | 2 << 8, "dig-frontend" },
	{ DCN_DIG1_DIG_BE_EN_CNTL, 1, "dig-off" }, { PHY(PHY_CNTL3), 0x0c0c0c0c, NULL }, { PHY(PHY_CNTL3), 0x1c1c1c1c, "phy-lanes" }, { WAIT, 20000, "phy-lanes" }, { PHY(PHY_CNTL3), 0x0c0c0c0c, NULL },
	{ PHY(CNTL), 0x3f000, "phy-fifo" } };
enum { NWAY = sizeof(way) / sizeof(way[0]), UNLOCKED = 10 };

static void
connect_to(const char *how, int without)
{
	char t[300];
	int i;

	bring_up("pixclk=0", -1);
	snprintf(t, sizeof(t), "hpd1=1 edid=1 %s", how ? how : "");
	CHECK(cez_panel_set(chip, t) == 0);
	for (i = 0; i < NWAY; i++)
		if (i != without) {
			if (way[i].reg == WAIT)
				now += way[i].v;
			else
				wr(way[i].reg, way[i].v);
		}
	if (without != UNLOCKED)
		now += 40000000;	/* the first picture is taken at a VUPDATE */
}

/* the same way at another speed: PLL off, dividers, on, the lanes once more */
static void
speed(uint32_t half, uint32_t frac, uint32_t rem, uint32_t den, uint32_t div)
{
	wr(PHY(PHY_CNTL6), 1 << 19);
	wr(PHY(PHY_CNTL7), frac << 16 | den), wr(PHY(PHY_CNTL10), rem), wr(PHY(PHY_CNTL11), half << 4), wr(PHY(PHY_CNTL12), div << 4);
	wr(PHY(PHY_CNTL6), 1 << 19 | 0x4444);
	now += 60000;
	wr(PHY(PHY_CNTL3), 0x1c1c1c1c);
	now += 20000;
	wr(PHY(PHY_CNTL3), 0x0c0c0c0c);
}

static void
t_dig(void)
{
	char w[80];
	uint32_t i, a;
	uint64_t due;

	/* one pipe: no PHY B, and DIG1 as before */
	lit(NULL);
	REFUSED("there is none", wr(PHY(CNTL), 0));
	REFUSED("write to the display: DIG1", wr(DCN_DIG1_DIG_FE_CNTL, 1));
	REFUSED("there is none", rd(PHY(PHY_CNTL12)));
	CHECK(!says("hdmi=") && cez_panel_set(chip, "plllock=5") == 0 && !says("hdmi="));

	connect_to(NULL, -1);
	CHECK(errs == 0 && says("pipe1=lit") && says("hdmi=lit hdmimode=hdmi hdmiclk=148500000 ") && seen2().lit && seen().lit);
	CHECK((rd(PHY(PHY_CNTL12)) & 0x80) && rd(DCN_DIG1_DIG_BE_EN_CNTL) == 0x101 && (rd(DCN_DIG1_DIG_FE_CNTL) >> 24 & 1));
	a = count2();
	now += 1000000000;
	CHECK(count2() - a == 60);
	REFUSED("there is none", rd(PHY(CNTL) - 0xd8));	/* PHY A is not modelled */

	/* each link left out is the one the text names; the panel stays as it is */
	for (i = 0; i < NWAY; i++) {
		if (way[i].why == NULL)
			continue;
		connect_to(NULL, (int)i);
		snprintf(w, sizeof(w), "hdmi=dark:%s ", way[i].why);
		if (loud && !says(w)) {
			char t[1600];

			cez_panel_text(chip, t, sizeof(t));
			printf("link %u: not %s but %s\n", i, w, strstr(t, " pipe1"));
		}
		CHECK(says(w) && seen().lit && !seen2().lit);
		CHECK(says("pipe1=lit") == (i > UNLOCKED));	/* without the PLL's clock the pipe stands still as well */
	}
	/* links nobody leaves out by forgetting one write */
	connect_to(NULL, -1);
	wr(DCN_DIG1_DIG_FE_CNTL, 0x401);
	CHECK(says("hdmi=dark:dig-reset "));
	wr(DCN_DIG1_DIG_FE_CNTL, 1), wr(DCN_DIG1_DIG_BE_CNTL, 2 << 8);
	CHECK(says("hdmi=dark:dig-mode "));
	wr(DCN_DIG1_DIG_BE_CNTL, 2 << 16 | 2 << 8);
	CHECK(says("hdmi=lit hdmimode=dvi "));
	wr(DCN_DIG1_DIG_BE_CNTL, 3 << 16 | 2 << 8), wr(PHY(PHY_CNTL0), 0);
	CHECK(says("hdmi=dark:phy-mode "));
	wr(PHY(PHY_CNTL0), 0x100), wr(DCN_OTG1_PIXEL_RATE_CNTL, 1);
	CHECK(says("hdmi=dark:pixel-source ") && says("pipe1=dark:pixel-clock "));
	wr(DCN_OTG1_PIXEL_RATE_CNTL, 0);
	CHECK(says("hdmi=lit") && errs == 0);
	CHECK(cez_panel_set(chip, "hpd1=0") == 0 && says("hdmi=dark:unplugged ") && says("pipe1=lit") && cez_panel_set(chip, "hpd1=1") == 0 && says("hdmi=lit"));
	CHECK(cez_panel_set(chip, "pipe=1 pixclk=100000000") == 0 && says("hdmi=dark:clock-mismatch ") && cez_panel_set(chip, "pipe=1 pixclk=0") == 0 && says("hdmi=lit"));

	/* deep colour: 12 bits need 1.5 times the clock, and both ends have to know */
	wr(DCN_PHYPLLB_PIXCLK_RESYNC_CNTL, 0x120);
	CHECK(says("hdmi=dark:deep-color ") && says("hdmiclk=148500000 "));
	wr(DCN_DIG1_HDMI_CONTROL, 2u << 28 | 1 << 24);
	speed(60, 26624, 0, 0, 0);	/* 222.75 MHz */
	a = count2();
	now += 1000000000;
	CHECK(says("hdmi=lit hdmimode=hdmi hdmiclk=222750000 ") && count2() - a == 60);
	wr(DCN_DIG1_HDMI_CONTROL, 0), wr(DCN_PHYPLLB_PIXCLK_RESYNC_CNTL, 0x100);

	/* the divider and the fraction's remainder: 25.2 MHz = 148.5's formula / 8 with 2/5 of the last bit... to the hertz */
	speed(52, 0, 0, 0, 3);
	CHECK(says("hdmi=lit hdmimode=hdmi hdmiclk=25200000 "));
	speed(35, 24576, 0, 5, 0);
	CHECK(says("hdmiclk=162600000 "));
	speed(35, 24576, 4, 5, 6);
	CHECK(says("hdmi=dark:pll-range ") && says("pipe1=dark:pixel-clock "));
	speed(230, 0, 0, 0, 0);		/* 628.8 MHz */
	CHECK(says("hdmi=dark:pll-range "));

	/* 594 MHz: a quarter of the clock and scrambling, at both ends */
	speed(215, 16384, 0, 0, 0);
	CHECK(says("hdmi=dark:hdmi-rate ") && says("hdmiclk=594000000 "));
	wr(DCN_DIG1_HDMI_CONTROL, 4);
	CHECK(says("hdmi=dark:hdmi-rate "));
	wr(DCN_DIG1_HDMI_CONTROL, 6);
	CHECK(says("hdmi=dark:monitor-rate "));
	i2c_open();
	CHECK(i2c_put(0xa8, 0x20, 3) == 4 && says("hdmi=lit"));
	/* a monitor pulled out forgets it */
	CHECK(cez_panel_set(chip, "hpd1=0") == 0 && cez_panel_set(chip, "hpd1=1") == 0 && says("hdmi=dark:monitor-rate "));

	/* the PLL: its time, its state, no other clock while it runs */
	connect_to(NULL, UNLOCKED);
	CHECK(!(rd(PHY(PHY_CNTL12)) & 0x80));
	connect_to(NULL, -1);
	REFUSED("while the PLL runs", wr(PHY(PHY_CNTL11), 30 << 4));
	CHECK(rd(PHY(PHY_CNTL11)) == 28 << 4 && says("hdmi=lit"));
	wr(PHY(PHY_CNTL11), 28 << 4);
	wr(PHY(PHY_CNTL6), 1 << 19), wr(PHY(PHY_CNTL6), 1 << 19 | 0x4444);
	due = now + 50000;
	CHECK(cez_panel_next(chip) == due && !(rd(PHY(PHY_CNTL12)) & 0x80) && says("hdmi=dark:pll-unlocked "));
	now = due;
	cez_panel_tick(chip);
	CHECK((rd(PHY(PHY_CNTL12)) & 0x80) && says("hdmi=dark:phy-lanes ") && says("pipe1=lit"));	/* the lanes want to be asked again */

	/* lanes: the answer comes, goes with the question, and there is none in reset */
	wr(PHY(PHY_CNTL3), 0x1c1c1c1c);
	CHECK(rd(PHY(PHY_CNTL3)) == 0x1c1c1c1c);
	now += 10000;
	CHECK(rd(PHY(PHY_CNTL3)) == 0x3c3c3c3c);
	wr(PHY(PHY_CNTL3), 0x0c0c0c0c);
	CHECK(rd(PHY(PHY_CNTL3)) == 0x0c0c0c0c && says("hdmi=lit"));
	wr(PHY(PHY_CNTL3), 0x0c0c0c0d);
	CHECK(says("hdmi=dark:phy-lanes "));
	REFUSED("lane in reset", wr(PHY(PHY_CNTL3), 0x0c0c0c1d));
	REFUSED("does not have", wr(DCN_DIG1_DIG_BE_EN_CNTL, 2));
	REFUSED("does not have", wr(DCN_PHYPLLB_PIXCLK_RESYNC_CNTL, 0x1000));

	/* faults */
	connect_to("plllock=-1", -1);
	now += 1000000000;
	CHECK(!(rd(PHY(PHY_CNTL12)) & 0x80) && says("hdmi=dark:pll-unlocked ") && says("pipe1=dark:pixel-clock ") && count2() == 0 && seen().lit);
	CHECK(cez_panel_set(chip, "plllock=0") == 0 && (now += 60000) && (rd(PHY(PHY_CNTL12)) & 0x80));
	connect_to("plllock=100000", -1);
	CHECK(says("hdmi=dark:pll-unlocked ") && (now += 100000000) && (rd(PHY(PHY_CNTL12)) & 0x80));
	connect_to("digstuck=1", -1);
	CHECK(says("hdmi=dark:dig-stuck ") && says("pipe1=lit") && rd(DCN_DIG1_DIG_BE_EN_CNTL) == 1 && !(rd(DCN_DIG1_DIG_FE_CNTL) >> 24));
	connect_to("lanedeaf=4", -1);
	CHECK(says("hdmi=dark:phy-lanes "));
	wr(PHY(PHY_CNTL3), 0x1c1c1c1c);
	now += 1000000000;
	CHECK(rd(PHY(PHY_CNTL3)) == 0x3c1c3c3c);
	connect_to("hdmipull=9", -1);
	CHECK(says("hdmi=dark:unplugged ") && says("pipe1=lit") && !(rd(DCN_HPD1_DC_HPD_INT_STATUS) & 2) && seen().lit);
	connect_to("hdmicut=9", -1);
	CHECK(says("pipe1=dark:pixel-clock ") && says("hdmi=dark:phy-reset ") && rd(PHY(PHY_CNTL11)) == 0 && rd(DCN_DIG1_DIG_BE_CNTL) == 0 && seen().lit);
	wr(DCN_DIG1_DIG_BE_CNTL, 3 << 16);
	CHECK(rd(DCN_DIG1_DIG_BE_CNTL) == 0);
	CHECK(cez_panel_set(chip, "hdmicut=0") == 0 && (rd(PHY(CNTL)) >> 31) == 1);
	CHECK(cez_panel_set(chip, "plllock=-2") == -1 && cez_panel_set(chip, "digstuck=2") == -1 && cez_panel_set(chip, "lanedeaf=16") == -1 && cez_panel_set(chip, "hdmipull=-1") == -1);
	/* our own BIOS tables complain through a register */
	connect_to(NULL, -1);
	REFUSED("setpixelclock: parameter byte 4 is 0x14", wr(PHY(SPARE), 12u << 24 | 4 << 16 | 0x14));
	/* the whole chip away */
	CHECK(cez_panel_set(chip, "gone=1") == 0 && says("hdmi=dark:gone ") && rd(PHY(CNTL)) == 0xffffffff);
	errs = 0;
}

static void
all(void)
{
	bad = 0;
	pan = panels;
again:
	t_start();
	t_count();
	t_flip();
	t_immediate();
	t_clocks();
	t_whole_flip();
	t_refusals();
	t_screens();
	t_kinds();
	t_window();
	t_crc();
	t_faults();
	t_backlight();
	t_odd();
	t_irqs();
	t_plug();
	t_i2c();
	t_two();
	t_dig();
	if (pan++ == panels)
		goto again;
	pan = panels;
	t_sizes();
}

int
main(void)
{
#define MUT_NAME(x) #x,
	static const char *const names[] = { "", MUTANTS(MUT_NAME) };
	int i, missed = 0, n = 0;

	vram = calloc(1, CEZ_VRAM);
	if (getenv("CEZ_SAVE_EVERY") != NULL)	/* 1: the whole test on a chip that is another one at each access */
		every = (unsigned)atoi(getenv("CEZ_SAVE_EVERY"));
	if (getenv("CEZ_HOLES") != NULL) {	/* a file of "OFFSET SIZE NAME" lines, struct cez's members: is each missed when it is left out? */
		FILE *f = fopen(getenv("CEZ_HOLES"), "r");
		unsigned int by_use = 0;
		char name[80];

		loud = 0;
		while (f != NULL && fscanf(f, "%zu %zu %79s", &hole, &hole_len, name) == 3) {
			n++;
			bad = 0;
			t_save();
			if (bad == 0 && ++missed)
				printf("  LEFT OUT, NOT NOTICED: %s\n", name);
			if (every != 0) {
				all();
				by_use += bad != 0;
				printf("  %s: %s\n", name, bad ? "the display's checks notice it too" : "only the comparison notices it");
			}
		}
		printf("saving: %d members left out one by one, %d not noticed, %u noticed by the display's checks\n", n, missed, by_use);
		return (n == 0 || missed != 0);
	}
	all();
	printf("display: %u checks, %u wrong\n", checks, bad);
	if (every != 0)
		printf("saved and loaded %u times\n", turns);
	if (bad)
		return (1);
	checks = 0;
	t_save();
	printf("saving: %u checks, %u wrong\n", checks, bad);
	if (bad || every != 0)
		return (bad != 0);
	loud = 0;
	for (i = 1; i < MUT_FAULTS + P_N; i++) {
		if (i == MUT_END)
			i = MUT_FAULTS;
		cez_mutant = i;
		all();
		n++;
		if (bad == 0) {
			missed++;
			if (i < MUT_END)
				printf("  NOT NOTICED: %s\n", names[i]);
			else
				printf("  NOT NOTICED: switch %d without effect\n", i - MUT_FAULTS);
		}
	}
	printf("display: %d wrong rules and dead switches, %d not noticed\n", n, missed);
	return (missed != 0);
}
