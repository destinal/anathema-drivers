/* SPDX-License-Identifier: MIT */
/* The pretend Cezanne's sockets. Rules and their sources are in MODEL.md, "The second output". No timers, as in cez_dcn.c.
 * AMD counts register blocks and i2c names differently: HPD0 to HPD4 belong to the pins "HPD1" to "HPD5" (hpd_regs.h, ONE_MORE_). HPD0 is the built-in
 * panel, HPD1 HDMI, HPD2 the first USB-C socket. */
#include "cez_int.h"

#ifdef CEZ_MUTANTS
#include "cez_dcn_mutants.h"
#define M(x) (cez_mutant == MUT_##x)
#else
#define M(x) 0
#endif

#define EN 0x10000000u			/* DC_HPD_EN */
#define CONTROL_BITS 0x13ff1fffu	/* connection timer, RX interrupt timer, enable */
#define FILTER_BITS 0x0ff000ffu		/* connect and disconnect delay */
#define ACK 1u
#define POLARITY 0x100u
#define INT_EN 0x01010000u		/* DC_HPD_INT_EN, DC_HPD_RX_INT_EN */
#define INT_BITS 0x01110101u
#define HIT 1u
#define SENSE 2u
#define DELAYED 0x10u
#define HPD(n, what) (DCN_HPD0_DC_HPD_##what + 8 * (uint32_t)(n))

static const uint32_t pin[NPLUG] = { 1u, 1u << 8, 1u << 16, 1u << 24, 1u << 26 };	/* DC_GPIO_HPD1_Y to HPD5_Y */

/* the pin at phase k after the last hand on the plug: each break is one phase as it will be and one the other way round, then it stays */
static int
level(const struct plug *p, uint64_t k)
{
	return (k >= p->phases || k % 2 == 0 ? p->in : !p->in);
}

static uint64_t
phase(const struct plug *p, uint64_t now)
{
	uint64_t k = p->phases ? (now - p->t) / p->len : 0;

	return (k < p->phases ? k : p->phases);
}

/* the filter behind sensor n, up to now: it follows a level that has stood long enough (link_hpd.c, hw_hpd.c: delays in steps of 10 ms) */
static void
advance(struct cez *c, int n, uint64_t now)
{
	struct plug *p = &c->dcn.plug[n];
	uint32_t f = c->r[HPD(n, TOGGLE_FILT_CNTL)];
	uint64_t last = phase(p, now), from, to, wait;
	int v;

	if (!(c->r[HPD(n, CONTROL)] & EN)) {
		p->done = last;
		return;
	}
	for (;; p->done++) {
		v = level(p, p->done);
		from = p->t + p->done * p->len;
		if (from < p->on)
			from = p->on;
		to = p->done < last ? p->t + (p->done + 1) * p->len : now;
		wait = (v ? f & 0xff : f >> 20 & 0xff) * 10000000ull;
		if (v != p->seen && to >= from && (to - from >= wait || M(HPD_NO_FILTER))) {
			p->seen = v;
			if (v == ((c->r[HPD(n, INT_CONTROL)] & POLARITY) != 0))
				c->r[HPD(n, INT_STATUS)] |= HIT;
		}
		if (p->done >= last)
			return;
	}
}

/* a hand on plug n; the pin's level belongs to the world outside and stays through a restart */
void
cez_hpd_hand(struct cez *c, int n)
{
	struct dcn *d = &c->dcn;
	struct plug *p = &d->plug[M(HPD_NEXT_SOCKET) ? (n + 1) % NPLUG : n];
	uint64_t now = c->op.now_ns(c->ctx);

	advance(c, (int)(p - d->plug), now);
	p->in = d->set[P_HPD0 + n] != 0;
	p->phases = 2 * (uint64_t)d->set[P_HPDBOUNCE];
	p->len = (uint64_t)(d->set[P_HPDBOUNCEMS] ? d->set[P_HPDBOUNCEMS] : 5) * 1000000;
	p->t = now;
	p->done = 0;
	if (n == 1)
		cez_i2c_hand(c);
}

/* a new machine: the built-in panel is always plugged, the sockets are empty */
void
cez_out_new(struct cez *c)
{
	c->dcn.set[P_HPD0] = c->dcn.plug[0].in = 1;
}

/* as the chip starts. Neither AMD's headers nor its driver say what the sensors' registers hold then, nor has anybody read them: hpdstart= */
void
cez_out_start(struct cez *c)
{
	static const uint32_t start[] = { 0, EN, EN | 0xfa << 16 | 0x9c4 };	/* the last: what AMD's older evergreen.c writes */
	uint64_t now = c->op.now_ns(c->ctx);
	int n;

	for (n = 0; n < NPLUG; n++) {
		struct plug *p = &c->dcn.plug[n];

		c->r[HPD(n, CONTROL)] = start[c->dcn.set[P_HPDSTART]];
		p->seen = 0;
		p->on = now;
		p->done = phase(p, now);
	}
}

/* 1: the register is this file's, *v is the answer */
int
cez_out_read(struct cez *c, uint32_t reg, uint32_t *v)
{
	struct dcn *d = &c->dcn;
	uint64_t now = c->op.now_ns(c->ctx);
	uint32_t k = reg - DCN_HPD0_DC_HPD_INT_STATUS, n = k / 8;
	struct plug *p;
	int in;

	if (reg == DCN_DC_GPIO_HPD_Y) {
		for (*v = 0, n = 0; n < NPLUG; n++)
			*v |= level(&d->plug[n], phase(&d->plug[n], now)) ? pin[n] : 0;
		return (1);
	}
	if (reg < DCN_HPD0_DC_HPD_INT_STATUS || n >= NPLUG || k % 8 > 4)
		return (0);
	p = &d->plug[n];
	in = level(p, phase(p, now));
	advance(c, (int)n, now);
	*v = c->r[reg];
	if (k % 8 == 0) {
		p->reads++;
		if ((c->r[HPD(n, CONTROL)] & EN) || M(HPD_ALWAYS_ON))
			*v |= (in ? SENSE : 0) | (p->seen ? DELAYED : 0);
	}
	if (d->set[P_HPDONES] >> n & 1)
		*v = 0xffffffff;
	return (1);
}

/* 1 taken, 0 refused (complained about), -1 not this file's */
int
cez_out_write(struct cez *c, uint32_t reg, uint32_t v)
{
	uint64_t now = c->op.now_ns(c->ctx);
	uint32_t k = reg - DCN_HPD0_DC_HPD_INT_STATUS, n = k / 8, old, bits;

	if (reg < DCN_HPD0_DC_HPD_INT_STATUS || n >= NPLUG)
		return (-1);
	switch (k % 8) {
	case DCN_HPD0_DC_HPD_CONTROL - DCN_HPD0_DC_HPD_INT_STATUS:
		bits = CONTROL_BITS;
		break;
	case DCN_HPD0_DC_HPD_TOGGLE_FILT_CNTL - DCN_HPD0_DC_HPD_INT_STATUS:
		bits = FILTER_BITS;
		break;
	case DCN_HPD0_DC_HPD_INT_CONTROL - DCN_HPD0_DC_HPD_INT_STATUS:
		bits = INT_BITS;
		break;
	default:
		return (-1);
	}
	if ((v & ~bits) != 0 && !M(HPD_ANY_BIT)) {
		cez_err(c, "%s = %#x: bits the register does not have", cez_reg_name(reg), v);
		return (0);
	}
	if (bits == INT_BITS && (v & INT_EN)) {
		cez_err(c, "%s = %#x: the model sends no interrupt for the plug", cez_reg_name(reg), v);
		return (0);
	}
	if (c->dcn.set[P_HPDDEAF] >> n & 1)
		return (1);
	advance(c, (int)n, now);
	old = c->r[reg];
	c->r[reg] = v;
	if (bits == INT_BITS) {
		c->r[reg] = v & POLARITY;	/* the acknowledge bits do their work once and read 0 */
		if ((v & ACK) && !M(HPD_ACK_DEAD))
			c->r[HPD(n, INT_STATUS)] &= ~HIT;
	} else if (bits == CONTROL_BITS && ((v ^ old) & EN)) {
		c->dcn.plug[n].seen = 0;
		c->dcn.plug[n].on = now;
	}
	return (1);
}
