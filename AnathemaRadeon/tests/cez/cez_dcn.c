/* SPDX-License-Identifier: MIT */
/* The pretend Cezanne's display, DCN 2.1: the one pipe the firmware left lit, its flips, checksums, backlight, and the faults.
 * Rules and their sources, file and line, are in MODEL.md; the short names here are files of amdgpu/ and display/dc/, all MIT-licensed.
 * No timers: at each access the state is worked out from the time. */
#include "cez_int.h"

/* the test breaks one rule at a time here, to see that it notices (cez_dcn_test.c) */
#ifdef CEZ_MUTANTS
#include "cez_dcn_mutants.h"
int cez_mutant;
#define M(x) (cez_mutant == MUT_##x)
#else
#define M(x) 0
#endif

#define NEVER (~0ull)
#define BLANK_EN 1u
#define UF_STATUS 0x70000000u
#define UF_CLEAR 0x80000000u

static const char *const names[P_N] = { "noflip", "nocount", "gone", "goneflip", "gonehalf", "underflow", "nobl", "inuse", "s3", "s3bl", "wake", "screens",
	"odd", "oddreg", "oddn", "irqlost", "irqlate", "irqtwice", "irqflood", "irqunasked", "irqkind", "clk", "clkreg", "clkpct", "clkdrop",
	"hpd0", "hpd1", "hpd2", "hpd3", "hpd4", "hpdbounce", "hpdbouncems", "hpddeaf", "hpdones", "hpdstart",
	"edid", "edidfile", "edidsum", "scdc", "i2cnone", "i2cstuck", "i2cnack", "i2cslow", "i2cpull", "i2ctimes", "plllock", "digstuck", "lanedeaf", "hdmipull", "hdmicut", "pixclk", "dark",
	"hz", "vstartup", "fbbase", "count", "immediate", "blframe", "blaux", "blus", "pitch", "two", "panel" };

/* 0: a real laptop's, read from its chip on 2026-12-27; what else it held is in cez_dcn_real.h. All others are invented, so that nobody gets used to the
 * first; 2 to 4 have the times of VESA's DMT list (0x4c, 0x51, 0x50), read in the MIT-licensed drm_edid.c, and rows that are not all as wide as the picture */
static const struct mode { uint32_t w, h, pitch, ht, vt, hbs, hbe, vbs, vbe, hsync, vsync, hz, vstartup, phase; } modes[] = {
	{ 1920, 1200, 1920, 2080, 1271, 2032, 112, 1268, 68, 0, 0, 120, 13, 317250000 },
	{ 1920, 1200, 1920, 2200, 1245, 2112, 192, 1241, 41, 44, 5, 60, 30, 0 },
	{ 2560, 1600, 2560, 2720, 1646, 2672, 112, 1643, 43, 32, 6, 60, 20, 268500000 },
	{ 1366, 768, 1408, 1792, 798, 1722, 356, 795, 27, 143, 3, 60, 15, 85500000 },
	{ 2560, 1600, 2560, 2720, 1694, 2672, 112, 1691, 91, 32, 6, 120, 40, 552750000 } };
enum { NMODE = sizeof(modes) / sizeof(modes[0]) };
static const struct { uint32_t reg, v; } real[] = {
#define R(n, v) { DCN_##n, v },
#include "cez_dcn_real.h"
#undef R
};

struct timing { uint64_t frame, vst, upd0, upd; uint32_t ht, vt, hbs, hbe, vbs, vbe; };

static struct timing
timing(struct cez *c)
{
	struct timing t;
	uint32_t up = c->r[DCN_OTG0_OTG_VUPDATE_PARAM];
	int line;

	t.ht = c->r[DCN_OTG0_OTG_H_TOTAL] + 1;
	t.vt = c->r[DCN_OTG0_OTG_V_TOTAL] + 1;
	t.hbs = c->r[DCN_OTG0_OTG_H_BLANK_START_END] & 0x7fff;
	t.hbe = c->r[DCN_OTG0_OTG_H_BLANK_START_END] >> 16 & 0x7fff;
	t.vbs = c->r[DCN_OTG0_OTG_V_BLANK_START_END] & 0x7fff;
	t.vbe = c->r[DCN_OTG0_OTG_V_BLANK_START_END] >> 16 & 0x7fff;
	t.frame = (uint64_t)t.ht * t.vt;
	line = (int)t.vbe - (int)(c->r[DCN_OTG0_OTG_VSTARTUP_PARAM] & 0x3ff) + 1;	/* dcn10_hwseq.c: before vsync if negative */
	if (line < 0)
		line += (int)t.vt;
	if (M(LATCH_AT_VBLANK))
		line = (int)t.vbs;
	t.vst = (uint64_t)(M(VSTARTUP_AT_VBLANK) ? (int)t.vbs : line) * t.ht;
	t.upd0 = (uint64_t)line * t.ht + (up & 0xffff);
	t.upd = t.upd0 + (up >> 16 & 0x3ff);
	return (t);
}

/* The pixel clock is reference * PHASE / MODULO. AMD's nominal reference is 600 MHz (rn_clk_mgr.c), and the real chip has 598.875 in MODULO: with the
 * reference spread by that little on average, PHASE is the clock in Hz, which fits the measured rate; with 600 MHz it would be 120.23 Hz. Deduced. */
static uint64_t
clock_hz(struct cez *c)
{
	if (c->main != NULL)
		return (c->two.hz);
	return (M(CLOCK_600) ? 600000000ull * c->r[DCN_DP_DTO0_PHASE] / c->r[DCN_DP_DTO0_MODULO] : c->r[DCN_DP_DTO0_PHASE]);
}

static int running(struct cez *c) { return (c->main != NULL ? c->two.on : c->r[DCN_OTG0_OTG_CONTROL] & 1); }

static uint64_t
pixels(struct cez *c)
{
	struct dcn *d = &c->dcn;

	if (!running(c))
		return (0);
	if (d->set[P_NOCOUNT] == 2)
		return (d->froze);
	return ((uint64_t)((unsigned __int128)(c->op.now_ns(c->ctx) - d->t0) * clock_hz(c) / 1000000000));
}

static uint64_t
pixel_ns(struct cez *c, uint64_t p)
{
	return (c->dcn.t0 + (uint64_t)((unsigned __int128)p * 1000000000 / clock_hz(c)) + 1);
}

enum { MODULO_REAL = 598875000, MODULO_OLD = 600000000 };

enum { DET = 164 * 1024 };	/* bytes the pipe reads ahead at most: det_buffer_size_kbytes, dcn20_fpu.c */

/* The bytes from one row to the next. dcn10_hubp.c writes the pixels minus 1; the firmware of a real 1002:1638 leaves 1920 for a picture 1920 pixels
 * wide with rows of 7680 bytes, and it is shown straight. Both are true if the chip counts in steps of 64 pixels: deduced, no source. */
static uint32_t
row(struct cez *c)
{
	uint32_t px = (c->r[DCN_HUBPREQ0_DCSURF_SURFACE_PITCH] & 0x3fff) + 1;

	return ((M(PITCH_EXACT) ? px : px & ~63u) * 4);
}

static uint32_t
picture_size(struct cez *c)
{
	return (row(c) * (c->r[DCN_HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION] >> 16 & 0x3fff));
}

static int
dark(struct cez *c)
{
	if (M(BLANK_SHOWS))
		return (0);
	if (c->main != NULL)
		return (cez_two_missing(c->main) != NULL);
	return (!running(c) || (c->r[DCN_HUBP0_DCHUBP_CNTL] & 5) || (c->r[DCN_OTG0_OTG_BLANK_CONTROL] & 0x100));
}

/* ---- interrupts: irq_service_dcn21.c, dcn_2_1_0_sh_mask.h, irqsrcs_dcn_1_0.h ---- */

enum { EV_VSTARTUP, EV_FLIP, EV_VUPDATE, EV_N, UNASKED = 0x100 };
static const struct event { uint32_t reg, on, hit, status, clear; int src, src1; } events[EV_N] = {
	{ DCN_OTG0_OTG_GLOBAL_SYNC_STATUS, 1 << 0, 1 << 2, 1 << 3, 1 << 4, 0x3c, 0x3d },
	{ DCN_HUBPREQ0_DCSURF_SURFACE_FLIP_INTERRUPT, 1 << 0, 1 << 16, 1 << 17, 1 << 8, 0x4f, 0x50 },
	{ DCN_OTG0_OTG_GLOBAL_SYNC_STATUS, 1 << 12, 1 << 14, 1 << 15, 1 << 16, 0x57, 0x58 } };

static int asked(struct cez *c, int k) { return ((c->r[events[k].reg] & events[k].on) != 0); }
static int ours(struct cez *c, int k) { return (c->dcn.set[P_IRQKIND] == 0 || (c->dcn.set[P_IRQKIND] >> k & 1)); }	/* the fault switches mean this one */
static int unasked(struct cez *c, int k) { return (c->dcn.set[P_IRQUNASKED] && ours(c, k) && !asked(c, k)); }

/* a message is on its way; ns: when its cause was */
static void
send(struct cez *c, int k, uint64_t ns)
{
	struct dcn *d = &c->dcn;
	int fault = ours(c, k);

	if (fault && d->set[P_IRQLOST] != 0) {
		d->set[P_IRQLOST] -= d->set[P_IRQLOST] > 0;
		d->irq_lost++;
		return;
	}
	if (d->nq == QUEUE) {
		d->irq_lost++;
		return;
	}
	d->q[d->nq].due = ns + (fault ? 1000 * (uint64_t)d->set[P_IRQLATE] : 0);
	d->q[d->nq].kind = (uint32_t)k | (asked(c, k) ? 0 : UNASKED);
	d->q[d->nq++].n = fault && d->set[P_IRQTWICE] ? 2 : 1;
}

/* It has happened. The mark stands until the driver clears it, and a message goes out only when mark and permission come together: assumed */
static void
happened(struct cez *c, int k, uint64_t ns)
{
	const struct event *e = &events[k];
	uint32_t stood = c->r[e->reg] & e->hit;

	c->r[e->reg] |= e->hit;
	if (asked(c, k) ? !stood || M(IRQ_UNCLEARED) : unasked(c, k) || M(IRQ_ALWAYS))
		send(c, k, ns);
}

static int
irq_write(struct cez *c, uint32_t reg, uint32_t v)
{
	uint32_t old = c->r[reg], ok = 0;
	const struct event *e;
	int k, stood;

	for (k = 0; k < EV_N; k++)
		if ((e = &events[k])->reg == reg)
			ok |= e->on | e->hit | e->status | e->clear;
	if (((v ^ old) & ~ok) != 0 && !M(IRQ_ANY_BIT))
		return (-1);
	for (k = 0; k < EV_N; k++) {
		if ((e = &events[k])->reg != reg)
			continue;
		stood = asked(c, k) && (c->r[reg] & e->hit);
		if ((v & e->clear) && !M(IRQ_CLEARS_NOT))
			c->r[reg] &= ~e->hit;
		c->r[reg] = (c->r[reg] & ~e->on) | (v & e->on);
		if (!stood && asked(c, k) && (c->r[reg] & e->hit) && !M(IRQ_OLD_MARK))
			send(c, k, c->op.now_ns(c->ctx));
	}
	return (1);
}

/* bring the pipe up to now; the time in pixels */
static uint64_t
advance(struct cez *c)
{
	struct dcn *d = &c->dcn;
	struct timing t = timing(c);
	uint64_t p = pixels(c), ns = c->op.now_ns(c->ctx);
	int k;

	if (d->pending && !d->stuck && d->latch != NEVER && p >= d->latch) {
		struct shown *s = &d->shown[d->nshown++ % SHOWN];
		uint64_t f = d->latch / t.frame, first = (uint64_t)t.vbe * t.ht, at = d->latch % t.frame;

		s->addr = d->armed;
		s->from = d->latch;
		if (d->armed_now && !M(IMM_LETS_GO_LATE))	/* what was read ahead of the old one is still drawn */
			s->settle = d->latch + (M(IMM_LETS_GO_EARLY) ? 0 : (uint64_t)((DET + row(c) - 1) / row(c)) * t.ht);
		else		/* the old picture's last requests are out at the latest when the new one is drawn */
			s->settle = at < first ? f * t.frame + first : (f + 1) * t.frame + first;
		if (d->armed != d->inuse && ((at > first && at < (uint64_t)t.vbs * t.ht) || M(TEAR_IN_BLANK)) && f != d->torn_frame && !dark(c) && !M(TEAR_UNCOUNTED)) {
			d->torn_frame = f;
			d->torn++;
		}
		d->inuse = d->armed;
		d->pending = 0;
		d->latched++;
		happened(c, EV_FLIP, pixel_ns(c, d->latch));
	}
	for (k = 0; k < EV_N && running(c); k++) {
		uint64_t at = k == EV_VSTARTUP ? t.vst : t.upd0, n = p >= at ? (p - at) / t.frame + 1 : 0;

		if (k == EV_FLIP || n <= d->nev[k])
			continue;
		d->nev[k] = n;
		happened(c, k, pixel_ns(c, at + (n - 1) * t.frame));
	}
	while (d->nsettled < d->nshown && (p >= d->shown[(M(LETS_GO_NEWEST) ? d->nshown - 1 : d->nsettled) % SHOWN].settle || M(EARLIEST_AT_ONCE)))
		d->earliest = d->shown[d->nsettled++ % SHOWN].addr;
	if ((d->set[P_UNDERFLOW] & 8) && p / t.frame != d->uf_frame) {
		d->uf_frame = p / t.frame;
		c->r[DCN_HUBP0_DCHUBP_CNTL] |= (uint32_t)(d->set[P_UNDERFLOW] & 7) << 28;
	}
	if (d->bl_due != 0 && d->bl_due != NEVER && ns >= d->bl_due) {
		d->bl_due = 0;
		d->bl_cntl = c->r[DCN_BL_PWM_CNTL];
		d->bl_period = c->r[DCN_BL_PWM_PERIOD_CNTL];
	}
	return (p);
}

/* the faults may not fill the ring: what does not fit in is the driver's mistake only if the chip itself sent it */
static int
room(struct cez *c)
{
	uint32_t size = 4u << (c->r[OSSSYS_IH_RB_CNTL] >> 1 & 31);

	return ((c->ih_wptr - c->r[OSSSYS_IH_RB_RPTR]) % size < size / 2 || M(IRQ_FILLS_RING));
}

static void
deliver(struct cez *c, uint32_t kind, int fault)
{
	struct cez *h = c->main != NULL ? c->main : c;
	const struct event *e = &events[M(IRQ_WRONG_SOURCE) ? (kind + 1) % EV_N : kind];

	if (!(h->r[OSSSYS_IH_RB_CNTL] & 1) || (fault && !room(h))) {
		c->dcn.irq_lost++;
		return;
	}
	c->dcn.irq_sent++;
	cez_iv(h, 4, c->main != NULL && !M(TWO_SOURCES) ? e->src1 : e->src, 0, 0, NULL);	/* client 4: the display, soc15_ih_clientid.h */
}

static int
flood_of(struct cez *c)
{
	int k;

	for (k = 0; k < EV_N; k++)
		if (c->dcn.set[P_IRQFLOOD] && ours(c, k) && (asked(c, k) || unasked(c, k) || M(FLOOD_UNASKED)))
			return (k);
	return (-1);
}

static void
pipe_tick(struct cez *c)
{
	struct dcn *d = &c->dcn;
	uint64_t now = c->op.now_ns(c->ctx);
	uint32_t i, k, left = 0;
	int f;

	if (c->gone && !M(IRQ_FROM_GONE)) {
		d->nq = 0;
		return;
	}
	advance(c);
	for (i = 0; i < d->nq; i++) {
		if (d->q[i].due > now) {
			d->q[left++] = d->q[i];
			continue;
		}
		for (k = 0; k < d->q[i].n && !(M(LATE_TAKEN_BACK) && !asked(c, d->q[i].kind & 0xff)); k++)
			deliver(c, d->q[i].kind & 0xff, k > 0 || (d->q[i].kind & UNASKED));
	}
	d->nq = left;
	if ((f = flood_of(c)) < 0) {
		d->flood_at = 0;
		return;
	}
	if (d->flood_at == 0)
		d->flood_at = now;
	for (i = 0; i < 64 && d->flood_at <= now; i++, d->flood_at += 1000000000 / (uint64_t)d->set[P_IRQFLOOD])
		deliver(c, (uint32_t)f, 1);
	if (d->flood_at <= now)		/* nobody asked for so long: the rest is not made up for */
		d->flood_at = now + 1000000000 / (uint64_t)d->set[P_IRQFLOOD];
}

void
cez_panel_tick(struct cez *c)
{
	struct cez *k = cez_second(c);

	cez_dig_now(c);
	pipe_tick(c);
	if (k != NULL) {
		k->gone = c->gone;
		pipe_tick(k);
	}
}

static uint64_t
pipe_next(struct cez *c)
{
	struct dcn *d = &c->dcn;
	uint64_t next = NEVER, at;
	struct timing t = timing(c);
	uint32_t i;
	int k;

	if (c->gone)
		return (NEVER);
	advance(c);
	for (i = 0; i < d->nq; i++)
		next = d->q[i].due < next ? d->q[i].due : next;
	if (flood_of(c) >= 0 && d->flood_at < next)
		next = d->flood_at;
	for (k = 0; k < EV_N && running(c) && d->set[P_NOCOUNT] != 2; k++) {
		if (asked(c, k) ? (c->r[events[k].reg] & events[k].hit) != 0 : !unasked(c, k))
			continue;
		if (k == EV_FLIP && (!d->pending || d->stuck || d->latch == NEVER))
			continue;
		at = pixel_ns(c, k == EV_FLIP ? d->latch : (k == EV_VSTARTUP ? t.vst : t.upd0) + d->nev[k] * t.frame);
		if (at < next && !(k == EV_FLIP && M(NEXT_WITHOUT_FLIP)))
			next = at;
	}
	return (next);
}

uint64_t
cez_panel_next(struct cez *c)
{
	struct cez *k = cez_second(c);
	uint64_t a = pipe_next(c), b = NEVER;

	if (k != NULL) {
		k->gone = c->gone;
		b = pipe_next(k);
	}
	b = b < a && !M(TWO_NOT_WAITED) ? b : a;
	a = cez_dig_next(c);
	return (a < b && !M(DIG_NOT_WAITED) ? a : b);
}

/* whoever runs the model has a new time to wait for */
static void
wake_up(struct cez *c)
{
	if (cez_panel_next(c) != NEVER && !M(NO_KICK))
		c->op.kick(c->ctx);
}

/* ---- where a flip may go ---- */

static int
place_ok(struct cez *c, uint32_t off)
{
	struct dcn *d = &c->dcn;
	const struct range *g;
	uint32_t size = picture_size(c), i, k;

	if (off == (uint32_t)(d->fw - d->base) || M(ANYWHERE))
		return (1);
	for (i = 0; i < d->nrange; i++)
		for (g = &d->range[i], k = 0; k < g->n; k++)
			if (off >= g->first + k * g->each && (M(HALF_OUTSIDE) ? off < g->first + (k + 1) * g->each : (uint64_t)off + size <= g->first + (uint64_t)(k + 1) * g->each))
				return (1);
	return (0);
}

static uint32_t
places(const struct dcn *d)
{
	uint32_t i, n = 0;

	for (i = 0; i < d->nrange; i++)
		n += d->range[i].n;
	return (n);
}

static void
check_place(struct cez *c, uint64_t a)
{
	struct dcn *d = &c->dcn;
	uint32_t off, i;

	if (a & 0xfff && !M(UNALIGNED))
		cez_err(c, "flip to %#llx, which is not at a page", (unsigned long long)a);
	if (a < d->base || a + picture_size(c) > d->base + CEZ_VRAM) {
		if (!M(OUTSIDE_CARD))
			cez_err(c, "flip to %#llx: the picture does not lie in the card's memory, %#llx to %#llx", (unsigned long long)a,
			    (unsigned long long)d->base, (unsigned long long)d->base + CEZ_VRAM - 1);
		return;
	}
	off = (uint32_t)(a - d->base);
	if (place_ok(c, off))
		return;
	if (d->nrange != 0) {
		cez_err(c, "flip to VRAM %#x: neither the firmware's picture nor one of the driver's %u screens", off, places(d));
		return;
	}
	if (M(UNCHECKED_ERRORS))
		cez_err(c, "flip to VRAM %#x, and nobody has said where the driver's screens are", off);
	d->unchecked++;
	if (!d->said && c->op.note != NULL) {
		char s[120];

		snprintf(s, sizeof(s), "not checked yet: nobody has said where the screens are (flip to VRAM %#x)", off);
		c->op.note(c->ctx, s);
	}
	d->said = 1;
	for (i = 0; i < d->ndoubt && d->doubt[i].off != off; i++)
		;
	if (i == DOUBTS) {
		d->lost += !M(UNCHECKED_LOST);
		return;
	}
	d->ndoubt += i == d->ndoubt;
	d->doubt[i].off = off;
	d->doubt[i].n++;
}

/* somebody has said where the screens are: the flips that waited for it */
static void
check_earlier(struct cez *c)
{
	struct dcn *d = &c->dcn;
	uint32_t i;

	if (d->nrange == 0)
		return;
	for (i = 0; i < d->ndoubt; i++)
		if (!place_ok(c, d->doubt[i].off) && !M(LATE_NOT_CHECKED))
			cez_err(c, "an earlier flip went to VRAM %#x, %u times: neither the firmware's picture nor one of the driver's screens", d->doubt[i].off, d->doubt[i].n);
	memset(d->doubt, 0, sizeof(d->doubt));
	d->ndoubt = 0;
	d->unchecked = d->lost;
	d->said = 0;
}

/* 0: they do not lie in the card's memory, are too small, or there are too many ranges. The same range again changes nothing */
static int
add_range(struct cez *c, struct range *r, uint32_t *n, uint64_t first, uint64_t each, uint64_t count)
{
	uint32_t i;

	if (count == 0 || each < picture_size(c) || first >= CEZ_VRAM || each > CEZ_VRAM || count > (CEZ_VRAM - first) / each)
		return (0);
	for (i = 0; i < *n; i++)
		if (r[i].first == first && r[i].each == each && r[i].n == count)
			return (1);
	if (M(ONE_RANGE))
		*n = 0;
	if (*n == RANGES)
		return (0);
	r[(*n)++] = (struct range){ (uint32_t)first, (uint32_t)each, (uint32_t)count };
	return (1);
}

void
cez_panel_surfaces(struct cez *c, uint32_t first, uint32_t each, unsigned int n)
{
	struct dcn *d = &c->dcn;
	struct range r[1];
	uint32_t one = 0;

	if (!add_range(c, r, &one, first, each, n)) {
		cez_err(c, "the driver's %u screens of %#x bytes at VRAM %#x: do not lie in the card's memory or are too small", n, each, first);
		return;
	}
	d->range[0] = r[0];
	d->nrange = 1;
	check_earlier(c);
}

/* the value of screens=: 0, or FIRST:EACH[:COUNT]. The text behind it, or NULL */
static const char *
screens_value(struct cez *c, const char *s, struct range *r, uint32_t *n)
{
	unsigned long long v[3] = { 0, 0, 1 };
	char *e;
	int i;

	for (i = 0; i < 3; i++, s = e + 1) {
		if (*s < '0' || *s > '9')
			return (NULL);
		v[i] = strtoull(s, &e, 0);
		if (*e != ':')
			break;
	}
	if (i == 3 || (*e != 0 && strchr(", \n", *e) == NULL))
		return (NULL);
	if (i == 0) {
		if (v[0] != 0)
			return (NULL);
		if (!M(NOT_FORGOTTEN))
			*n = 0;
	} else if (!add_range(c, r, n, v[0], v[1], v[2]))
		return (NULL);
	return (e);
}

int
cez_panel_screens(struct cez *c, const char *line)
{
	const char *p = strstr(line, "guard: ");
	unsigned long long each, first;
	unsigned int n;

	if (p == NULL || sscanf(p, "guard: %u screens of %llx bytes for flips at VRAM %llx", &n, &each, &first) != 3)
		return (0);
	cez_panel_surfaces(c, first > UINT32_MAX ? UINT32_MAX : (uint32_t)first, each > UINT32_MAX ? UINT32_MAX : (uint32_t)each, n);
	return (1);
}

void
cez_panel_end(struct cez *c)
{
	struct dcn *d = &c->dcn;

	if (d->unchecked != 0)
		cez_err(c, "%u flips were never checked: nobody has said where the driver's screens are%s", d->unchecked,
		    d->lost ? ", or they went to more places than the model remembers" : "");
	if (cez_second(c) != NULL)
		cez_panel_end(cez_second(c));
	if (!c->gone && (c->r[DCN_BL_PWM_GRP1_REG_LOCK] & 1))
		cez_err(c, "the backlight's registers were left locked");
}

/* one that has not been taken over for two whole frames may be given up */
static int
given_up(struct cez *c)
{
	return (running(c) && c->op.now_ns(c->ctx) - c->dcn.armed_at >= 2000000000ull * timing(c).frame / clock_hz(c));
}

/* dcn21_hubp.c: the type of the flip, high half, then the low one, which takes the rest along */
static void
flip(struct cez *c, uint32_t low)
{
	struct dcn *d = &c->dcn;
	struct timing t = timing(c);
	int now_type = c->r[DCN_HUBPREQ0_DCSURF_FLIP_CONTROL] >> 1 & 1;
	uint64_t p = advance(c), now = c->op.now_ns(c->ctx), a = (uint64_t)(c->r[DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH] & 0xffff) << 32 | low;

	c->r[DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS] = low;
	d->flips++;
	if (!d->high_fresh && !M(LOW_ALONE))
		cez_err(c, "flip to %#llx: the low half was written without the high one before it", (unsigned long long)a);
	d->high_fresh = 0;
	if (d->pending && !given_up(c) && !M(OVERWRITE))
		cez_err(c, "flip to %#llx while the one to %#llx is still pending", (unsigned long long)a, (unsigned long long)d->armed);
	if (!running(c) && c->main == NULL && !M(FLIP_WHILE_OFF))	/* pipe 1 starts without a picture: its first address waits for the timing */
		cez_err(c, "flip to %#llx on a pipe without timing: it will never be taken over", (unsigned long long)a);
	/* dcn20_hwseq.c: that would be an "immediate enable", which the chip does not have */
	if (now_type && (c->r[DCN_HUBP0_DCHUBP_CNTL] & 5) && !M(IMM_WHILE_BLANK))
		cez_err(c, "immediate flip to %#llx on a blanked pipe", (unsigned long long)a);
	check_place(c, a);
	d->pending = 1;
	d->armed_now = now_type;
	d->armed = a;
	d->armed_at = now;
	if (M(FLIP_IRQ_AT_WRITE))
		happened(c, EV_FLIP, now);
	d->stuck = d->set[P_NOFLIP] != 0;
	if (d->set[P_NOFLIP] > 0)
		d->set[P_NOFLIP]--;
	if (!running(c) || (c->two.locked && !now_type))
		d->latch = NEVER;
	else if (now_type && !M(IMM_AT_VUPDATE))
		d->latch = M(IMM_AT_ONCE) ? p : (p / t.ht + 1) * t.ht;	/* at the next line, wherever the picture is */
	else {
		d->latch = p / t.frame * t.frame + t.upd;
		if (d->latch <= p)
			d->latch += t.frame;
	}
	if (d->set[P_GONEFLIP] > 0 && --d->set[P_GONEFLIP] == 0)
		c->gone = 1;
}

/* ---- the checksum of the picture ---- */

static uint32_t
window(uint32_t w, uint32_t max)	/* start and end, cut to the picture */
{
	uint32_t a = w & 0x7fff, b = w >> 16 & 0x7fff;

	return ((a > max ? max : a) | (b > max ? max : b) << 16);
}

/* the address the pipe read from at a time */
static uint64_t
shown_at(struct cez *c, uint64_t p)
{
	struct dcn *d = &c->dcn;
	uint32_t i = d->nshown - 1;

	while (i > 0 && d->nshown - i < SHOWN && d->shown[i % SHOWN].from > p)
		i--;
	return (d->shown[i % SHOWN].addr);
}

/* one frame as it went to the panel: each row from the address in use when it was drawn */
static void
crc_picture(struct cez *c, uint64_t frame, uint32_t *out)
{
	struct dcn *d = &c->dcn;
	struct timing t = timing(c);
	uint32_t w = c->r[DCN_HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION] & 0x3fff, h = c->r[DCN_HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION] >> 16 & 0x3fff;
	uint32_t stride = row(c), x, y, px, wx[2], wy[2];
	uint64_t s[3] = { 1, 1, 1 };
	const uint8_t *q;
	uint64_t addr;
	int i, black;

	wx[0] = window(c->r[DCN_OTG0_OTG_CRC0_WINDOWA_X_CONTROL], w), wy[0] = window(c->r[DCN_OTG0_OTG_CRC0_WINDOWA_Y_CONTROL], h);
	wx[1] = window(c->r[DCN_OTG0_OTG_CRC0_WINDOWB_X_CONTROL], w), wy[1] = window(c->r[DCN_OTG0_OTG_CRC0_WINDOWB_Y_CONTROL], h);
	if (M(CRC_NO_WINDOW))
		wx[0] = w << 16, wy[0] = h << 16;
	if (M(CRC_ONE_WAY) && wx[0] != 0 && wy[0] == 0)
		wy[0] = h << 16;
	for (y = 0; y < h; y++) {
		uint32_t lo[2] = { 0, 0 }, hi[2] = { 0, 0 };

		addr = M(CRC_OF_ARMED) && d->pending ? d->armed : shown_at(c, frame * t.frame + (uint64_t)(t.vbe + (M(NO_TEAR) ? 0 : y)) * t.ht);
		black = dark(c) || addr < d->base || addr + picture_size(c) > d->base + CEZ_VRAM;
		q = c->vram + (uint32_t)(addr - d->base) + (uint64_t)y * stride;
		for (i = 0; i < 2; i++)
			if (y >= (wy[i] & 0xffff) && y < wy[i] >> 16)
				lo[i] = wx[i] & 0xffff, hi[i] = wx[i] >> 16;
		for (x = lo[0] < lo[1] || hi[1] <= lo[1] ? lo[0] : lo[1]; x < (hi[0] > hi[1] ? hi[0] : hi[1]); x++) {
			if (!(x >= lo[0] && x < hi[0]) && !(x >= lo[1] && x < hi[1]))
				continue;
			px = 0;
			if (!black)
				memcpy(&px, q + 4 * x, 4);
			s[0] = s[0] * 0x9e3779b97f4a7c15ull + (px >> 16 & 255) + 1;
			s[1] = s[1] * 0x9e3779b97f4a7c15ull + (px >> 8 & 255) + 1;
			s[2] = s[2] * 0x9e3779b97f4a7c15ull + (px & 255) + 1;
		}
	}
	for (i = 0; i < 3; i++)
		s[i] = (s[i] ^ s[i] >> 16 ^ s[i] >> 32 ^ s[i] >> 48) & 0xffff;
	out[0] = (uint32_t)(s[0] | s[1] << 16);
	out[1] = (uint32_t)s[2];
}

static uint32_t
crc_read(struct cez *c, int which)
{
	struct dcn *d = &c->dcn;
	struct timing t = timing(c);
	uint64_t p = advance(c), last;

	if (!(c->r[DCN_OTG0_OTG_CRC_CNTL] & 1) || !running(c) || p < (uint64_t)t.vbs * t.ht)
		return (d->crc[which]);
	last = (p - (uint64_t)t.vbs * t.ht) / t.frame;	/* the last frame drawn to its end */
	if (last < d->crc_from)
		return (d->crc[which]);
	if (last != d->crc_frame) {
		d->crc_frame = last;
		if (last < d->crc_from + 2 && !M(CRC_FROM_START))	/* amdgpu_dm_crc.c throws the first two away */
			d->crc[0] = 0xbad0bad1u * (uint32_t)(last + 1), d->crc[1] = 0xbad2 ^ (uint32_t)last;
		else
			crc_picture(c, last, d->crc);
	}
	return (d->crc[which]);
}

/* ---- the backlight: dce_panel_cntl.c ---- */

static int
lamp(struct cez *c)
{
	uint32_t s = c->r[DCN_LVTMA_PWRSEQ_CNTL];

	return (s & 1u << 25 && !M(LAMP_NO_OVERRIDE) ? s >> 24 & 1 : s >> 4 & 1);
}

static uint32_t
level(struct cez *c)
{
	struct dcn *d = &c->dcn;
	uint32_t bits = d->bl_period >> 16 & 15, period = d->bl_period & 0xffff, pwm = d->bl_cntl & 0xffff, mask;
	uint64_t l;

	if (bits == 0)
		bits = 16;
	mask = (1u << bits) - 1;
	period &= mask;
	if (!(d->bl_cntl & 1u << 30))
		pwm &= mask << (16 - bits);
	if (period == 0)
		period = 0xffff;
	l = (((uint64_t)pwm << (1 + bits)) / period + 1) >> 1;
	return (l > 65536 ? 65536 : (uint32_t)l);
}

static void
bl_take(struct cez *c)
{
	struct dcn *d = &c->dcn;
	struct timing t = timing(c);
	uint32_t lock = c->r[DCN_BL_PWM_GRP1_REG_LOCK];

	if (d->set[P_NOBL])
		d->bl_due = NEVER;
	else if (lock & 1u << 16)	/* at the start of a frame */
		d->bl_due = running(c) ? pixel_ns(c, (pixels(c) / t.frame + 1) * t.frame) : NEVER;
	else
		d->bl_due = c->op.now_ns(c->ctx) + 1000 * (uint64_t)d->set[P_BLUS];
}

static int
bl_write(struct cez *c, uint32_t reg, uint32_t v)
{
	struct dcn *d = &c->dcn;
	uint32_t old = c->r[reg], ok;
	int boot = -1;

	switch (reg) {
	case DCN_BL_PWM_CNTL: ok = 0x8000ffff; boot = 0; break;
	case DCN_BL_PWM_CNTL2: ok = 0; boot = 1; break;
	case DCN_BL_PWM_PERIOD_CNTL: ok = 0; boot = 2; break;
	case DCN_LVTMA_PWRSEQ_REF_DIV: ok = 0; boot = 3; break;
	case DCN_BL_PWM_GRP1_REG_LOCK: ok = 0x80000101; break;	/* a read-modify-write brings the pending bit along */
	default: ok = 3u << 24; break;			/* PWRSEQ_CNTL: the lamp only; the panel's power needs its waits and the link anew */
	}
	if (((v ^ old) & ~ok) != 0 && !(boot >= 0 && v == d->bl_boot[boot]) && !M(BL_ANY_BIT)) {
		cez_err(c, "%s = %#x, was %#x: may only change in the bits %#x%s", cez_reg_name(reg), v, old, ok, boot >= 0 ? " or go back to the firmware's value" : "");
		return (0);
	}
	if (reg == DCN_BL_PWM_GRP1_REG_LOCK) {
		c->r[reg] = v & ~0x100u;
		if ((old & 1) && !(v & 1))
			bl_take(c);
		return (1);
	}
	c->r[reg] = v;
	if ((reg == DCN_BL_PWM_CNTL || reg == DCN_BL_PWM_PERIOD_CNTL) && (!(c->r[DCN_BL_PWM_GRP1_REG_LOCK] & 1) || M(BL_NO_LOCK)))
		bl_take(c);
	return (1);
}

/* ---- the registers ---- */

static uint32_t
dcn_read(struct cez *c, uint32_t reg)
{
	struct dcn *d = &c->dcn;
	struct timing t = (cez_dig_now(c), timing(c));
	uint64_t p = advance(c);
	uint32_t v = c->r[reg], line = (uint32_t)(p % t.frame / t.ht), x = (uint32_t)(p % t.ht), sync;
	int vblank = line >= t.vbs || line < t.vbe, hblank = x >= t.hbs || x < t.hbe, quiet, k;

	if (cez_dig_read(c, reg, &v) || cez_two_read(c, reg, &v) || cez_i2c_read(c, reg, &v) || cez_out_read(c, reg, &v))
		return (v);
	switch (reg) {
	case DCN_OTG0_OTG_STATUS_FRAME_COUNT:	/* one more at each vsync: amdgpu_kms.c */
		if (d->set[P_NOCOUNT])
			return (d->froze_count);
		if (M(COUNT_AT_VBLANK))
			p += (uint64_t)(t.vt - t.vbs) * t.ht;
		return ((d->count0 + (uint32_t)(p / t.frame)) & (M(COUNT_32_BITS) ? 0xffffffff : 0xffffff));
	case DCN_OTG0_OTG_CONTROL:
		return ((v & ~0x10000u) | (v & 1) << 16);
	case DCN_OTG0_OTG_STATUS:
		if (!running(c))
			return (0);
		sync = c->r[DCN_OTG0_OTG_V_SYNC_A] >> 16 & 0x7fff;
		return ((vblank ? 0x21 : 2) | (line < sync ? 4 : 0) | (p % t.frame >= t.upd0 && p % t.frame < t.upd ? 8 : 0) | (hblank ? 0x10000 : 0x20000));
	case DCN_OTG0_OTG_STATUS_POSITION:
		return (running(c) ? line | x << 16 : 0);
	case DCN_OTG0_OTG_STATUS_HV_COUNT:	/* the places of the numbers: deduced from four values of the real chip */
		return (running(c) ? line | x << 16 : 0);
	case DCN_OTG0_OTG_STATUS_VF_COUNT:
		return (running(c) ? (dcn_read(c, DCN_OTG0_OTG_STATUS_FRAME_COUNT) & 0xffff) | line << 16 : 0);
	case DCN_OTG0_OTG_NOM_VERT_POSITION:
		cez_err(c, "read of %s: the model does not know what it holds", cez_reg_name(reg));
		return (0);
	case DCN_OTG0_OTG_BLANK_CONTROL:
		return ((v & ~1u) | (v >> 8 & 1));
	case DCN_HUBP0_DCHUBP_CNTL:
		/* The real chip: 0xf0002 and 0xe0000 while it draws, 0xf000a in the blank, pipes switched off 0xf001b. When requests are under way is assumed. */
		quiet = (v & 5) || vblank || x % 512 >= 96 || M(BITS_STAND);
		return ((v & ~0x1000au) | 0xe0000 | (quiet ? 0x10002 : 0) | ((v & 5) || (vblank && !M(BITS_STAND)) ? 8 : 0));
	/* these move on the real chip too; how, beyond the values seen, is assumed */
	case DCN_HUBPRET0_HUBPRET_READ_LINE_VALUE:
		return (dark(c) || vblank ? 0x3818 : line - t.vbe);
	case DCN_DSCL0_LB_V_COUNTER:
		return (dark(c) || vblank ? 0 : (line - t.vbe) * 0x10001);
	case DCN_HUBPRET0_HUBPRET_MEM_PWR_STATUS:
		return (dark(c) || vblank ? 0x11 : 0);
	case DCN_DSCL0_OBUF_MEM_PWR_CTRL:
		return (x % 256 >= 192 ? 0x10000 : 0);
	case DCN_DCCG_CAC_STATUS:
		return (0x01018100 | (x % 256 >= 64));
	case DCN_DP0_DP_VID_M:
		return (0x4b56 + (uint32_t)(p / t.ht / 97 % 3));
	case DCN_HUBPREQ0_DCSURF_FLIP_CONTROL:
		return ((v & ~0x100u) | (d->pending && !M(NEVER_PENDING) ? 0x100 : 0));
	case DCN_HUBPREQ0_DCSURF_SURFACE_INUSE:
		/* 0 on the real chip while the firmware's picture was shown; what a flip changes in that is not known: the switch */
		if (!d->set[P_INUSE] || (d->nshown == 1 && !M(INUSE_FROM_START)))
			return (d->hi[0] = 0);
		d->hi[0] = (uint16_t)(d->inuse >> 32);
		return ((uint32_t)d->inuse);
	case DCN_HUBPREQ0_DCSURF_SURFACE_INUSE_HIGH:
		return (M(HIGH_NOT_KEPT) ? (uint32_t)(d->inuse >> 32) : d->hi[0]);
	case DCN_HUBPREQ0_DCSURF_SURFACE_EARLIEST_INUSE:
		d->hi[1] = (uint16_t)(d->earliest >> 32);
		return ((uint32_t)d->earliest);
	case DCN_HUBPREQ0_DCSURF_SURFACE_EARLIEST_INUSE_HIGH:
		return (d->hi[1]);
	case DCN_OTG0_OTG_CRC0_DATA_RG:
		return (crc_read(c, 0));
	case DCN_OTG0_OTG_CRC0_DATA_B:
		return (crc_read(c, 1));
	case DCN_OTG0_OTG_GLOBAL_SYNC_STATUS:
	case DCN_HUBPREQ0_DCSURF_SURFACE_FLIP_INTERRUPT:
		for (k = 0; k < EV_N; k++)
			if (events[k].reg == reg && asked(c, k) && (v & events[k].hit))
				v |= events[k].status;
		return (v);
	case DCN_BL_PWM_GRP1_REG_LOCK:
		return ((v & ~0x100u) | (d->bl_due != 0 && !M(BL_NEVER_PENDING) ? 0x100 : 0));
	case DCN_LVTMA_PWRSEQ_STATE:
		return (c->r[DCN_LVTMA_PWRSEQ_CNTL] & 0x10 ? 0x417u | (uint32_t)lamp(c) << 3 : 0x10);
	}
	return (v);
}

/* the bit of oddreg= a register belongs to; 0: none, it always answers right */
static uint32_t
odd_group(uint32_t reg)
{
	switch (reg) {
	case DCN_OTG0_OTG_STATUS_FRAME_COUNT:
	case DCN_OTG0_OTG_STATUS_VF_COUNT:
		return (1);
	case DCN_HUBPREQ0_DCSURF_FLIP_CONTROL:
		return (2);
	case DCN_HUBPREQ0_DCSURF_SURFACE_INUSE:
	case DCN_HUBPREQ0_DCSURF_SURFACE_INUSE_HIGH:
	case DCN_HUBPREQ0_DCSURF_SURFACE_EARLIEST_INUSE:
	case DCN_HUBPREQ0_DCSURF_SURFACE_EARLIEST_INUSE_HIGH:
		return (4);
	case DCN_HUBP0_DCHUBP_CNTL:
		return (8);
	case DCN_LVTMA_PWRSEQ_STATE:
		return (16);
	case DCN_OTG0_OTG_STATUS:
	case DCN_OTG0_OTG_STATUS_POSITION:
	case DCN_OTG0_OTG_STATUS_HV_COUNT:
		return (32);
	case DCN_BL_PWM_GRP1_REG_LOCK:
		return (64);
	case DCN_OTG0_OTG_GLOBAL_SYNC_STATUS:
	case DCN_HUBPREQ0_DCSURF_SURFACE_FLIP_INTERRUPT:
		return (128);
	}
	return (0);
}

/* The switch odd=: the answer is nonsense, the chip goes on as if the register had been read. Only the answer: writes still count, and one made from
 * a wrong answer is judged like any other */
uint32_t
cez_dcn_read(struct cez *c, uint32_t reg)
{
	struct dcn *d = &c->dcn;
	uint32_t v = dcn_read(c, reg), group = odd_group(reg), n;
	int64_t kind = d->set[P_ODD];

	if (M(ODD_COUNTS_ALL) && d->set[P_ODDN] > 0)
		d->set[P_ODDN]--;
	if (kind == 0 || d->set[P_ODDN] == 0 || group == 0 || (d->set[P_ODDREG] != 0 && !(d->set[P_ODDREG] & group)) || (kind >= 4 && group != 1))
		return (v);
	d->set[P_ODDN] -= d->set[P_ODDN] > 0;
	if (M(ODD_TOUCHES))
		d->pending = 0;
	switch (kind) {
	case 1:
		return (0);
	case 2:
		return (M(ODD_ONES_24) ? 0xffffff : 0xffffffff);
	case 3:
		d->rnd = M(ODD_NOT_RANDOM) ? d->rnd : d->rnd * 6364136223846793005ull + 1;
		return ((uint32_t)(d->rnd >> 32));
	}
	n = dcn_read(c, DCN_OTG0_OTG_STATUS_FRAME_COUNT);
	if (kind == 4 && !M(ODD_NOT_BACK))
		n = n > 1000 ? n - 1000 : 0;
	else
		n = (n + 0x407000) & 0xffffff;
	return (reg == DCN_OTG0_OTG_STATUS_VF_COUNT ? (v & 0xffff0000) | (n & 0xffff) : n);
}

/* The four running clocks: CLK0 display, CLK1 pixel processing, CLK2 reference, CLK3 the display's controller, in units of 100 kHz (rn_clk_mgr.c divides
 * by 10 for MHz). The values are what the real chip showed after its firmware, with one panel lit; that they move with the time is made up. */
uint32_t
cez_clk_read(struct cez *c, uint32_t reg)
{
	static const uint16_t seen[4][4] = { { 0xf93, 0xf98, 0xf9c, 0xf9d }, { 0xf9d, 0xf9e, 0xf9b, 0xf9d }, { 0x1768, 0x176c, 0x176b, 0x1762 }, { 0xf94, 0xf93, 0xf9d, 0xf93 } };
	struct dcn *d = &c->dcn;
	uint32_t k = reg - CLK_CLK1_CLK0_CURRENT_CNT, v;
	uint64_t now = c->op.now_ns(c->ctx);

	if (k > 3)
		return (c->r[reg]);
	d->clk_reads++;
	v = seen[k][now / 1000000 & 3];
	if (d->set[P_CLK] == 0 || (d->set[P_CLKREG] != 0 && !(d->set[P_CLKREG] >> k & 1)))
		return (v);
	if (d->set[P_CLKDROP] != 0 && ((!running(c) && !M(CLK_DROPS_DARK)) || now - d->clk_t < (uint64_t)d->set[P_CLKDROP] * 1000000000))
		return (v);
	d->clk_bad++;
	return (d->set[P_CLK] == 2 ? 0xffffffff : v * (uint32_t)d->set[P_CLKPCT] / 100);
}

/* dcn21_hubp.c writes these too before every address: for a plain RGB picture all 0, and nothing starts by it. 1: taken, 0: refused, -1: none of these */
static int
flip_rest(struct cez *c, uint32_t reg, uint32_t v)
{
	uint32_t diff = v ^ c->r[reg];
	const char *what = NULL;

	switch (reg) {
	case DCN_HUBPREQ0_VMID_SETTINGS_0:
		if (diff & ~0xfu)
			return (-1);
		if (v & 0xf && !M(VMID_ANY))	/* dcn21_hubbub.c sets up the tables of VMID 0 only */
			what = "the display has page tables for VMID 0 only";
		break;
	case DCN_HUBPREQ0_DCSURF_SURFACE_CONTROL:
		if (diff & ~0xf3737u)
			return (-1);
		if (v & 0x2626 && !M(DCC_ANY))
			what = "DCC for a picture that is not compressed";
		else if (v & 0xf1111 && !M(TMZ_ANY))
			what = "protected memory (TMZ) for a picture that is not in it";
		break;
	case DCN_HUBPREQ0_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH_C:
	case DCN_HUBPREQ0_DCSURF_PRIMARY_META_SURFACE_ADDRESS_C:
	case DCN_HUBPREQ0_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH:
	case DCN_HUBPREQ0_DCSURF_PRIMARY_META_SURFACE_ADDRESS:
	case DCN_HUBPREQ0_DCSURF_SECONDARY_META_SURFACE_ADDRESS_HIGH:
	case DCN_HUBPREQ0_DCSURF_SECONDARY_META_SURFACE_ADDRESS:
		if (v != 0 && !M(META_ANY))
			what = "a meta address without DCC";
		break;
	case DCN_HUBPREQ0_DCSURF_SECONDARY_SURFACE_ADDRESS_HIGH:
	case DCN_HUBPREQ0_DCSURF_SECONDARY_SURFACE_ADDRESS:
		/* AMD writes 0; the firmware's own value may be put back */
		if (v != 0 && !(reg == DCN_HUBPREQ0_DCSURF_SECONDARY_SURFACE_ADDRESS_HIGH && v == c->dcn.second && !M(SECOND_NOT_BACK)) && !M(SECOND_ANY))
			what = "a secondary address without stereo";
		break;
	case DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH_C:
	case DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_C:
		if (v != 0 && !M(CHROMA_ANY))
			what = "a chroma address for an RGB picture";
		break;
	default:
		return (-1);
	}
	if (M(REST_REFUSED))
		return (-1);
	if (what != NULL) {
		cez_err(c, "%s = %#x: %s", cez_reg_name(reg), v, what);
		return (0);
	}
	if (M(REST_IS_HIGH))
		c->dcn.high_fresh = 1;
	if (M(REST_ARMS))
		c->dcn.pending = 1;
	c->r[reg] = v;
	return (1);
}

static int
dcn_write(struct cez *c, uint32_t reg, uint32_t v)
{
	struct dcn *d = &c->dcn;
	uint64_t p = (cez_dig_now(c), advance(c));
	uint32_t old = c->r[reg];
	int rest = flip_rest(c, reg, v);

	if (rest >= 0 || (rest = cez_dig_write(c, reg, v)) >= 0 || (rest = cez_two_write(c, reg, v)) >= 0 || (rest = cez_i2c_write(c, reg, v)) >= 0 || (rest = cez_out_write(c, reg, v)) >= 0)
		return (rest);
	if (M(ODD_WRITES_LOST) && d->set[P_ODD])
		return (1);
	switch (reg) {
	case DCN_OTG0_OTG_GLOBAL_SYNC_STATUS:
	case DCN_HUBPREQ0_DCSURF_SURFACE_FLIP_INTERRUPT:
		if (irq_write(c, reg, v) < 0)
			break;
		return (1);
	case DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH:
		c->r[reg] = v & 0xffff;
		d->high_fresh = 1;
		if (d->set[P_GONEHALF]) {
			d->set[P_GONEHALF] = 0;
			c->gone = 1;
		}
		return (1);
	case DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS:
		flip(c, v);
		return (1);
	case DCN_HUBPREQ0_DCSURF_FLIP_CONTROL:	/* dcn21_hubp.c writes the type before every flip; the status bits come along with its read-modify-write */
		if ((((v ^ old) & ~0x302u) != 0 && !M(TYPE_ANY_BIT)) || M(TYPE_REFUSED))
			break;
		if (((v ^ old) & 2) && d->pending && !given_up(c) && !M(TYPE_WHILE_PENDING)) {
			cez_err(c, "%s = %#x: another flip type while the flip to %#llx is still pending", cez_reg_name(reg), v, (unsigned long long)d->armed);
			return (0);
		}
		if (!M(TYPE_DROPPED))
			c->r[reg] = v & ~0x300u;
		return (1);
	case DCN_HUBP0_DCHUBP_CNTL:	/* the clear bit; status bits a read-modify-write brings along do nothing */
		if (((v ^ old) & ~(UF_CLEAR | UF_STATUS | (M(BITS_REFUSED) ? 0 : 0xf000au))) != 0)
			break;
		if ((v & UF_CLEAR) && !M(UNDERFLOW_STAYS)) {
			c->r[reg] &= ~UF_STATUS;
			d->uf_frame = p / timing(c).frame;
		}
		return (1);
	case DCN_OTG0_OTG_CRC_CNTL:
		if (((v ^ old) & ~0x11u) != 0)
			break;
		if (v & 1 && !running(c) && !M(CRC_WHILE_OFF)) {	/* dcn10_optc.c refuses it */
			cez_err(c, "checksum on a pipe without timing");
			return (0);
		}
		if ((v & 0x11) == 1) {
			cez_err(c, "a single checksum (CRC_EN without CRC_CONT_EN): the model does not know how the chip ends it");
			return (0);
		}
		if (v & 1 && !(old & 1)) {
			d->crc_from = p / timing(c).frame + 1;
			d->crc_frame = NEVER;
		}
		c->r[reg] = v;
		return (1);
	case DCN_OTG0_OTG_CRC0_WINDOWA_X_CONTROL:	/* dcn10_optc.c sets them before it switches the checksum on */
	case DCN_OTG0_OTG_CRC0_WINDOWA_Y_CONTROL:
	case DCN_OTG0_OTG_CRC0_WINDOWB_X_CONTROL:
	case DCN_OTG0_OTG_CRC0_WINDOWB_Y_CONTROL:
		if (c->r[DCN_OTG0_OTG_CRC_CNTL] & 1) {
			cez_err(c, "%s = %#x while the checksum runs", cez_reg_name(reg), v);
			return (0);
		}
		c->r[reg] = v & 0x7fff7fff;
		return (1);
	case DCN_BL_PWM_CNTL:
	case DCN_BL_PWM_CNTL2:
	case DCN_BL_PWM_PERIOD_CNTL:
	case DCN_BL_PWM_GRP1_REG_LOCK:
	case DCN_LVTMA_PWRSEQ_REF_DIV:
	case DCN_LVTMA_PWRSEQ_CNTL:
		return (bl_write(c, reg, v));
	}
	if (!M(ANY_WRITE))
		cez_err(c, "write to the display: %s = %#x, was %#x", cez_reg_name(reg), v, old);
	return (0);
}

int
cez_dcn_write(struct cez *c, uint32_t reg, uint32_t v)
{
	int ok = dcn_write(c, reg, v);

	wake_up(c);
	return (ok);
}

/* ---- pipe 1's chip (cez_two.c) ---- */

uint64_t cez_pipe_advance(struct cez *k) { return (advance(k)); }
int cez_pipe_write(struct cez *k, uint32_t reg, uint32_t v) { return (dcn_write(k, reg, v)); }
uint32_t cez_pipe_row(struct cez *k) { return (row(k)); }

void
cez_pipe_forget(struct cez *k)
{
	struct timing t = timing(k);
	uint64_t p = pixels(k);

	k->dcn.nev[EV_VSTARTUP] = p >= t.vst ? (p - t.vst) / t.frame + 1 : 0;
	k->dcn.nev[EV_VUPDATE] = p >= t.upd0 ? (p - t.upd0) / t.frame + 1 : 0;
	if (k->dcn.pending && !k->dcn.armed_now && k->dcn.latch != NEVER) {
		k->dcn.latch = NEVER;
		cez_pipe_rearm(k);
	}
}

void
cez_pipe_rearm(struct cez *k)
{
	struct dcn *d = &k->dcn;
	struct timing t = timing(k);
	uint64_t p = pixels(k);

	if (!d->pending || !running(k) || d->armed_now)
		return;
	if (k->two.locked)
		d->latch = NEVER;
	else if (d->latch == NEVER) {
		d->latch = p / t.frame * t.frame + t.upd;
		if (d->latch <= p)
			d->latch += t.frame;
	}
}

/* the timing generator starts, stops or gets another clock: times count from now on, the frame count goes on (assumed) */
void
cez_pipe_clock(struct cez *k, int on, uint64_t hz)
{
	struct dcn *d = &k->dcn;

	if (running(k))
		d->count0 = (d->count0 + (uint32_t)(pixels(k) / timing(k).frame)) & 0xffffff;
	k->two.on = on;
	k->two.hz = hz;
	d->t0 = d->armed_at = k->op.now_ns(k->ctx);
	d->froze = 0;
	d->froze_count = d->count0;
	d->shown[0] = (struct shown){ d->inuse, 0, 0 };
	d->nshown = d->nsettled = 1;
	d->earliest = d->inuse;
	d->torn_frame = d->uf_frame = d->crc_frame = NEVER;
	d->crc_from = 1;
	d->nev[EV_VSTARTUP] = d->nev[EV_VUPDATE] = 0;
	if (d->pending) {
		d->latch = NEVER;
		if (on && d->armed_now)
			d->latch = timing(k).ht;
		cez_pipe_rearm(k);
	}
}

/* pipe 1 after a start: off, no picture. Its switches and what was said of its screens stay */
void
cez_pipe_new(struct cez *k, uint64_t base)
{
	struct dcn *d = &k->dcn;

	if (d->set[P_ODD] == 0)
		d->set[P_ODDN] = -1;
	d->base = d->fw = base;
	d->second = k->r[DCN_HUBPREQ0_DCSURF_SECONDARY_SURFACE_ADDRESS_HIGH];
	d->inuse = d->armed = d->latch = 0;
	d->count0 = 0;
	d->pending = d->stuck = d->high_fresh = d->armed_now = 0;
	d->hi[0] = d->hi[1] = 0;
	d->crc[0] = d->crc[1] = 0;
	d->bl_due = d->flood_at = 0;
	d->nq = 0;
	cez_pipe_clock(k, 0, 0);
}

/* ---- how the firmware leaves it ---- */

void
cez_dcn_start(struct cez *c, int darkness)
{
	struct dcn *d = &c->dcn;
	uint32_t *r = c->r;
	int64_t *s = d->set;
	const struct mode *m = &modes[s[P_PANEL]];
	uint32_t i;

	if (s[P_PITCH] == 0) {
		s[P_FBBASE] = 0xf400;
		s[P_COUNT] = 600;
		s[P_BLUS] = 2000;
		s[P_PITCH] = m->pitch;
	}
	for (i = 0; i < NREG; i++)
		if (c->blk[i] == B_DCN + 1)
			r[i] = 0;
	d->bl_boot[1] = 0;
	r[DCN_LVTMA_PWRSEQ_CNTL] = 0x11;
	if (s[P_PANEL] == 0) {
		for (i = 0; i < sizeof(real) / sizeof(real[0]) && !M(NOT_REAL); i++)
			r[real[i].reg] = real[i].v;
		r[DCN_DCN_VM_LOCAL_HBM_ADDRESS_START] = (uint32_t)(c->fb_pa >> 24);
		r[DCN_DCN_VM_LOCAL_HBM_ADDRESS_END] = (uint32_t)((c->fb_pa + CEZ_VRAM - 1) >> 24);
		r[DCN_DP_DTO0_MODULO] = MODULO_REAL;
	} else {	/* invented; panel 1 has the real one's size and pitch */
		r[DCN_OTG0_OTG_H_SYNC_A] = m->hsync << 16;
		r[DCN_OTG0_OTG_V_SYNC_A] = m->vsync << 16;
		r[DCN_OTG0_OTG_VUPDATE_PARAM] = 200 << 16 | 100;
		r[DCN_OTG0_PIXEL_RATE_CNTL] = 1 << 4;
		r[DCN_DP_DTO0_MODULO] = s[P_PANEL] == 1 ? MODULO_OLD : MODULO_REAL;
		r[DCN_OTG0_OTG_CONTROL] = 1 << 12 | 1;
		r[DCN_HUBP1_DCHUBP_CNTL] = r[DCN_HUBP2_DCHUBP_CNTL] = r[DCN_HUBP3_DCHUBP_CNTL] = BLANK_EN;
		/* the backlight at 80 percent of a period of 0xfa0 in 12 bits, the period dce_panel_cntl.c falls back to */
		r[DCN_BL_PWM_CNTL] = 0xc000c800;
		r[DCN_BL_PWM_PERIOD_CNTL] = 0x000c0fa0;
		r[DCN_LVTMA_PWRSEQ_REF_DIV] = 1 << 16 | 0x5db;
	}
	/* line and pixel 0 are the start of the sync pulses (dcn10_optc.c) */
	r[DCN_OTG0_OTG_H_TOTAL] = m->ht - 1;
	r[DCN_OTG0_OTG_V_TOTAL] = m->vt - 1;
	r[DCN_OTG0_OTG_H_BLANK_START_END] = m->hbe << 16 | m->hbs;
	r[DCN_OTG0_OTG_V_BLANK_START_END] = m->vbe << 16 | m->vbs;
	r[DCN_OTG0_OTG_VSTARTUP_PARAM] = s[P_VSTARTUP] ? (uint32_t)s[P_VSTARTUP] : m->vstartup;
	r[DCN_DP_DTO0_PHASE] = s[P_HZ] == 0 && m->phase ? m->phase : (s[P_HZ] ? (uint32_t)s[P_HZ] : m->hz) * m->ht * m->vt;
	if (darkness == 1)
		r[DCN_OTG0_OTG_CONTROL] = s[P_PANEL] ? 0 : r[DCN_OTG1_OTG_CONTROL];
	r[DCN_OTG0_OTG_BLANK_CONTROL] = darkness == 3 ? 0x100 : 0;
	r[DCN_HUBP0_DCHUBP_CNTL] = darkness == 2 ? BLANK_EN : 0;
	r[DCN_HUBP0_DCSURF_SURFACE_CONFIG] = 8;
	r[DCN_HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION] = M(SIZE_FIXED) ? 1200 << 16 | 1920 : m->h << 16 | m->w;
	r[DCN_HUBPREQ0_DCSURF_SURFACE_PITCH] = (uint32_t)s[P_PITCH];
	r[DCN_HUBPREQ0_DCSURF_FLIP_CONTROL] |= s[P_IMMEDIATE] ? 2 : 0;
	/* the memory in 16 MiB steps, dcn21_hubbub.c */
	r[DCN_DCN_VM_FB_LOCATION_BASE] = (uint32_t)s[P_FBBASE];
	r[DCN_DCN_VM_FB_LOCATION_TOP] = (uint32_t)s[P_FBBASE] + (CEZ_VRAM >> 24) - (M(FB_TOP) ? 0 : 1);
	r[DCN_DCN_VM_FB_OFFSET] = (uint32_t)(c->fb_pa >> 24);
	d->base = d->fw = (uint64_t)s[P_FBBASE] << 24;
	r[DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH] = (uint32_t)(d->fw >> 32);
	r[DCN_HUBPREQ0_DCSURF_PRIMARY_SURFACE_ADDRESS] = (uint32_t)d->fw;
	d->second = r[DCN_HUBPREQ0_DCSURF_SECONDARY_SURFACE_ADDRESS_HIGH] = s[P_PANEL] || M(NOT_REAL) ? 0 : (uint32_t)(d->fw >> 32);
	d->bl_boot[0] = r[DCN_BL_PWM_CNTL];
	d->bl_boot[2] = r[DCN_BL_PWM_PERIOD_CNTL];
	d->bl_boot[3] = r[DCN_LVTMA_PWRSEQ_REF_DIV];
	r[DCN_BL_PWM_GRP1_REG_LOCK] = s[P_BLFRAME] ? 1 << 16 : 0;
	d->bl_cntl = r[DCN_BL_PWM_CNTL];
	d->bl_period = r[DCN_BL_PWM_PERIOD_CNTL];
	d->bl_due = 0;
	d->t0 = d->clk_t = c->op.now_ns(c->ctx);
	d->froze = 0;
	d->count0 = d->froze_count = (uint32_t)s[P_COUNT] & 0xffffff;
	d->inuse = d->earliest = d->armed = d->fw;
	d->armed_at = d->latch = 0;
	d->pending = d->stuck = d->high_fresh = d->armed_now = 0;
	d->shown[0] = (struct shown){ d->fw, 0, 0 };
	d->nshown = d->nsettled = 1;
	d->torn_frame = NEVER;
	d->hi[0] = 0;
	d->hi[1] = (uint16_t)(d->fw >> 32);
	d->crc_from = 0;
	d->crc_frame = NEVER;
	d->crc[0] = d->crc[1] = 0;
	d->uf_frame = NEVER;
	d->dark = darkness;
	d->nev[EV_VSTARTUP] = d->nev[EV_VUPDATE] = d->flood_at = 0;
	d->nq = 0;
	cez_out_start(c);
	cez_i2c_start(c);
	if (c->main == NULL)
		cez_dig_start(c);
	if (cez_second(c) != NULL)
		cez_two_start(c);
}

void
cez_dcn_woke(struct cez *c)
{
	if (c->dcn.set[P_S3BL]) {	/* dce_panel_cntl.c: "Bios bug w/a - period resets to zero" */
		c->r[DCN_BL_PWM_CNTL] = c->r[DCN_BL_PWM_PERIOD_CNTL] = 0;
		c->dcn.bl_cntl = c->dcn.bl_period = 0;
	}
}

int
cez_panel_set(struct cez *c, const char *text)
{
	struct dcn *d = &c->dcn;
	const struct mode *m;
	const char *s = text;
	char *e;
	int64_t v;
	size_t n;
	struct range r[RANGES];
	uint32_t nr = d->nrange;
	int i, light = 0, named = 0;

	memcpy(r, d->range, sizeof(r));
	if (c->main == NULL) {
		cez_dig_now(c);
		cez_i2c_now(c);
	}

	while (*s) {
		n = strcspn(s, "=, \n");
		if (c->main == NULL && n == 4 && strncmp(s, "pipe=1", 6) == 0 && (s[6] == 0 || strchr(", \n", s[6]) != NULL)) {	/* the rest of the text is pipe 1's */
			if (cez_second(c) == NULL)
				return (-1);
			if (light)
				cez_dcn_start(c, d->dark);
			light = 0;
			cez_second(c)->gone = c->gone;
			if (cez_panel_set(cez_second(c), s + 6 + strspn(s + 6, ", \n")) != 0)
				return (-1);
			break;
		}
		for (i = 0; i < P_N && !(strlen(names[i]) == n && memcmp(names[i], s, n) == 0); i++)
			;
		if (i == P_N || s[n] != '=')
			return (-1);
		if (c->main != NULL ? !(i <= P_NOCOUNT || i == P_UNDERFLOW || i == P_INUSE || (i >= P_SCREENS && i <= P_IRQKIND) || i == P_PIXCLK) : i == P_PIXCLK)
			return (-1);
		if (i == P_SCREENS) {	/* all of one text count together, at its end */
			if ((s = screens_value(c, s + n + 1, r, &nr)) == NULL)
				return (-1);
			s += strspn(s, ", \n");
#ifdef CEZ_MUTANTS
			if (cez_mutant == MUT_FAULTS + i)
				continue;
#endif
			named = 1;
			light |= M(SCREENS_RELIGHT);
			continue;
		}
		if (i == P_EDIDFILE) {
			int take = 1;
#ifdef CEZ_MUTANTS
			take = cez_mutant != MUT_FAULTS + i;
#endif
			if ((s = cez_i2c_file(c, s + n + 1, take)) == NULL)
				return (-1);
			s += strspn(s, ", \n");
			continue;
		}
		v = strtoll(s + n + 1, &e, 0);
		if (e == s + n + 1 || (*e != 0 && strchr(", \n", *e) == NULL))
			return (-1);
		s = e + strspn(e, ", \n");
		m = &modes[d->set[P_PANEL]];
		if ((i == P_HZ && (v < 1 || v > (M(HZ_ANY) ? 1000 : MODULO_REAL / (m->ht * m->vt)))) || (i == P_VSTARTUP && (v < 1 || v > m->vt - m->vbs + m->vbe)) ||
		    ((i == P_IRQTWICE || i == P_IRQUNASKED || i == P_INUSE) && (v < 0 || v > 1)) || (i == P_PANEL && (v < 0 || v >= NMODE)) || (i == P_TWO && (v < 0 || v > 1)) || (i == P_PLLLOCK && (v < -1 || v > 10000000)) || (i == P_DIGSTUCK && (v < 0 || v > 1)) || (i == P_LANEDEAF && (v < 0 || v > 15)) ||
		    ((i == P_HDMIPULL || i == P_HDMICUT) && (v < 0 || v > 100000)) || (i == P_PIXCLK && (v < 0 || v > 600000000)) ||
		    (i == P_PITCH && (v < 0 || ((v + 1) & ~63) < (M(PITCH_TOO_SMALL) ? 1280 : (int64_t)m->w) || v > 0x3fff)) || (i == P_ODD && (v < 0 || v > 5)) || (i == P_ODDREG && (v < 0 || v > 255)) ||
		    ((i == P_ODDN || i == P_IRQLOST) && v < -1) || (i == P_IRQLATE && (v < 0 || v > 5000000)) || (i == P_IRQFLOOD && (v < 0 || v > 100000)) || (i == P_IRQKIND && (v < 0 || v > 7)) || (i == P_CLK && (v < 0 || v > 2)) || (i == P_CLKREG && (v < 0 || v > 15)) ||
		    (i == P_CLKPCT && (v < 0 || v > 99)) || (i == P_CLKDROP && (v < 0 || v > 86400)) || (i >= P_HPD0 && i <= P_HPD4 && (v < 0 || v > 1)) || ((i == P_HPDDEAF || i == P_HPDONES) && (v < 0 || v >= 1 << NPLUG)) || (i == P_HPDBOUNCE && (v < 0 || v > 1000)) ||
		    (i == P_HPDBOUNCEMS && (v < 0 || v > 10000)) || (i == P_HPDSTART && (v < 0 || v > 2)) ||
		    ((i == P_EDID || i == P_I2CNONE) && (v < 0 || v > 1)) || (i == P_EDIDSUM && (v < 0 || v > 3)) || ((i == P_SCDC || i == P_I2CSTUCK) && (v < 0 || v > 2)) ||
		    ((i == P_I2CNACK || i == P_I2CPULL) && (v < 0 || v > CEZ_I2C_BUFFER)) || (i == P_I2CSLOW && (v < 0 || v > 1000000)) || (i == P_I2CTIMES && (v < 0 || v > 1000)) || (i == P_FBBASE && (v < 0 || v > 0xffffff - (CEZ_VRAM >> 24))))
			return (-1);
		advance(c);
#ifdef CEZ_MUTANTS
		if (cez_mutant == MUT_FAULTS + i)
			continue;
#endif
		if (i == P_NOCOUNT) {
			uint64_t p = pixels(c);

			if (d->set[i] == 2 && running(c))	/* goes on where it stood */
				d->t0 = c->op.now_ns(c->ctx) - (uint64_t)((unsigned __int128)d->froze * 1000000000 / clock_hz(c));
			if (v == 1 || v == 2) {
				d->froze_count = (d->count0 + (uint32_t)(p / timing(c).frame)) & 0xffffff;
				d->froze = p;
			}
		}
		d->set[i] = v;
		if (i == P_PANEL) {	/* each has its own */
			d->set[P_HZ] = d->set[P_VSTARTUP] = 0;
			if (modes[v].w != m->w && !M(PITCH_KEPT))
				d->set[P_PITCH] = modes[v].pitch;
		}
		if (i == P_ODD) {	/* begins anew: all of them, for good */
			d->set[P_ODDREG] = 0;
			d->set[P_ODDN] = -1;
			d->rnd = 1227;
		}
		if (i == P_CLK) {	/* begins anew: all four, a quarter of the speed, at once */
			d->set[P_CLKREG] = d->set[P_CLKDROP] = 0;
			d->set[P_CLKPCT] = 25;
			d->clk_reads = d->clk_bad = 0;
		}
		if (i == P_CLK || i == P_CLKDROP)
			d->clk_t = c->op.now_ns(c->ctx);
		if (i >= P_HPD0 && i <= P_HPD4)
			cez_hpd_hand(c, i - P_HPD0);
		if (i >= P_EDID && i <= P_I2CTIMES)
			cez_i2c_set(c, i);
		if (i >= P_PLLLOCK && i <= P_HDMICUT)
			cez_dig_set(c, i);
		if (i == P_GONE)
			c->gone = v != 0;
		else if (i == P_UNDERFLOW)
			c->r[DCN_HUBP0_DCHUBP_CNTL] = (c->r[DCN_HUBP0_DCHUBP_CNTL] & ~UF_STATUS) | (uint32_t)(v & 7) << 28;
		else if (i == P_WAKE)
			cez_reset(c, 1);
		else if (i == P_DARK)
			cez_dcn_start(c, (int)v);
		if (i == P_PIXCLK)	/* cez_two.c */
			cez_two_settle(c->main);
		light |= i > P_DARK;
	}
	if (light)
		cez_dcn_start(c, d->dark);
	if (named) {
		memcpy(d->range, r, sizeof(r));
		d->nrange = nr;
		check_earlier(c);
	}
	wake_up(c);
	return (0);
}

/* every switch as it stands, NAME=VALUE with a space behind each, pipe 1's after "pipe=1" */
void
cez_panel_switches(struct cez *c, char *text, size_t size)
{
	const struct cez *k = c;
	uint32_t i, sum;
	size_t n = 0;

	for (; k != NULL; k = k == c ? cez_second(c) : NULL) {
		if (k != c)
			n += snprintf(text + n, size - n, "pipe=1 ");
		for (i = 0; i < P_N && n < size; i++)
			if (i != P_SCREENS && i != P_EDIDFILE)
				n += snprintf(text + n, size - n, "%s=%lld ", names[i], (long long)k->dcn.set[i]);
		for (i = 0; i < k->dcn.nrange && n < size; i++)
			n += snprintf(text + n, size - n, "screens=%#x:%#x:%u ", k->dcn.range[i].first, k->dcn.range[i].each, k->dcn.range[i].n);
		for (i = 0, sum = 2166136261u; i < sizeof(k->dcn.i2c.edid); i++)
			sum = (sum ^ k->dcn.i2c.edid[i]) * 16777619;
		if (k == c && n < size)
			n += snprintf(text + n, size - n, "monitor=%08x ", sum);
	}
}

/* ---- what somebody in front of the panel sees ---- */

int cez_gone(struct cez *c) { return (c->gone); }

void
cez_firmware_picture(struct cez *c)
{
	static const uint32_t bar[8] = { 0xffffff, 0xffff00, 0x00ffff, 0x00ff00, 0xff00ff, 0xff0000, 0x0000ff, 0x202020 };
	uint32_t x, y, *p = (uint32_t *)(void *)(c->vram + (uint32_t)(c->dcn.fw - c->dcn.base));
	const struct mode *m = &modes[c->dcn.set[P_PANEL]];

	for (y = 0; y < m->h; y++, p += M(BARS_PACKED) ? m->w : row(c) / 4)
		for (x = 0; x < m->w; x++)
			p[x] = 0xff000000 | bar[x * 8 / m->w];
}

void
cez_panel(struct cez *c, struct cez_panel *o)
{
	struct dcn *d = &c->dcn;
	uint64_t p = advance(c);

	memset(o, 0, sizeof(*o));
	o->width = c->r[DCN_HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION] & 0x3fff;
	o->height = c->r[DCN_HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION] >> 16 & 0x3fff;
	o->stride = row(c);
	o->format = c->r[DCN_HUBP0_DCSURF_SURFACE_CONFIG] & 0x7f;
	o->lit = !dark(c) && d->inuse >= d->base && d->inuse + picture_size(c) <= d->base + CEZ_VRAM;
	o->offset = o->lit ? (uint32_t)(d->inuse - d->base) : 0;
	o->lamp = lamp(c);
	o->level = !o->lamp ? 0 : d->set[P_BLAUX] ? 65536 : d->bl_cntl & 1u << 31 ? level(c) : 0;
	o->frames = (uint32_t)(p / timing(c).frame);
	o->flips = d->flips;
	o->latched = d->latched;
	o->pending = d->pending;
	o->gone = c->gone;
	o->torn = d->torn;
	o->unchecked = M(UNCHECKED_HIDDEN) ? 0 : d->unchecked;
}

void
cez_panel_text(struct cez *c, char *buf, unsigned int len)
{
	const struct plug *p = c->dcn.plug;
	const struct i2c *i = &c->dcn.i2c;
	struct cez_panel o;

	cez_dig_now(c);
	cez_i2c_now(c);

	cez_panel(c, &o);
	snprintf(buf, len, "lit=%d vram=%#x frames=%u flips=%u latched=%u pending=%d level=%u.%u%% lamp=%d screens=%u gone=%d torn=%u unchecked=%u errors=%u kinds=%u irqs=%u noirq=%u clkreads=%u clkbad=%u plugs=%#x hpdreads=%u/%u/%u/%u/%u i2c=%u/%u/%u edid=%u scdc=%#x", o.lit, o.offset, o.frames,
	    o.flips, o.latched, o.pending, o.level * 100 / 65536, o.level * 1000 / 65536 % 10, o.lamp, places(&c->dcn), o.gone, o.torn, o.unchecked, c->st.errors, c->st.kinds, c->dcn.irq_sent, c->dcn.irq_lost,
	    c->dcn.clk_reads, c->dcn.clk_bad, (unsigned int)(p[0].in | p[1].in << 1 | p[2].in << 2 | p[3].in << 3 | p[4].in << 4), p[0].reads, p[1].reads, p[2].reads, p[3].reads, p[4].reads,
	    i->gos, i->bad, i->bytes, i->nedid, i->mon.scdc[0x20]);
	if (cez_second(c) != NULL && strlen(buf) < len)
		cez_two_text(c, buf + strlen(buf), len - (unsigned int)strlen(buf));
	if (cez_second(c) != NULL && strlen(buf) < len)
		cez_dig_text(c, buf + strlen(buf), len - (unsigned int)strlen(buf));
}

int
cez_panel2(struct cez *c, struct cez_panel *o)
{
	if (cez_second(c) == NULL)
		return (0);
	cez_dig_now(c);
	cez_second(c)->gone = c->gone;
	cez_panel(cez_second(c), o);
	/* the monitor's picture; with pixclk= instead of PHY B's clock there is no monitor, it is what the pipe sends out */
	if (cez_second(c)->dcn.set[P_PIXCLK] == 0 && cez_dig_missing(c) != NULL && !M(DIG_LIT_ANYWAY))
		o->lit = 0;
	return (1);
}
