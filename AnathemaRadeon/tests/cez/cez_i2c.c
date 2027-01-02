/* SPDX-License-Identifier: MIT */
/* The pretend Cezanne's i2c engine, the pads of HDMI's line and the monitor behind them. Rules, their sources and what is guessed: MODEL.md, "The second
 * output, step 2". Only line 1 (AMD's names with "DDC2" and "AUX2") is there. No timers: a transfer is worked out when it begins, and again if somebody
 * pulls the plug while it runs. */
#include <stdio.h>
#include <string.h>
#include "cez_int.h"

#ifdef CEZ_MUTANTS
#include "cez_dcn_mutants.h"
#define M(x) (cez_mutant == MUT_##x)
#else
#define M(x) 0
#endif

#define LINE 1u
#define HDMI 1				/* its plug */
#define REF_KHZ 24000u			/* MICROSECOND_TIME_BASE_DIV: 48 MHz by 2 */
/* DC_I2C_CONTROL */
#define GO 1u
#define SOFT_RESET 2u
#define STATUS_RESET 8u
#define CONTROL_BITS 0x0030070bu	/* without SEND_RESET */
/* DC_I2C_ARBITRATION */
#define USE_REQ 0x100000u
#define DONE_USING 0x200000u
/* DC_I2C_SW_STATUS */
#define DONE 4u
#define TIMEOUT 0x20u
#define ON_NACK 0x100u
#define NACK0 0x1000u
/* DC_I2C_DDC2_SETUP */
#define ENABLE 0x40u
#define SETUP_BITS 0xff000044u		/* time limit, enable, length of a reset */
#define SPEED_BITS 0xffff0313u
/* DC_I2C_TRANSACTION */
#define RD 1u
#define TRANSACTION_BITS 0x03ff3101u
#define NEEDED 0x1100u			/* START, STOP_ON_NACK */
#define STOP 0x2000u
#define INDEX_WRITE 0x80000000u
/* pads */
#define PULLDOWNS 0x1010u
#define BY_HAND 0x0101u			/* the lines are a program's, not the engine's */
#define AUX_MODE 0x10000u
#define PAD_BITS 0xff511111u
#define PAD2_I2C 0x2000u
#define RXSEL2 0x3000u

static uint64_t now(struct cez *c) { return (c->op.now_ns(c->ctx)); }
static int busy(struct cez *c, uint64_t t) { return (c->dcn.i2c.running && t < c->dcn.i2c.until); }

/* ---- the monitor ---- */

static void
checksums(uint8_t *e, uint32_t n)
{
	uint32_t i, k, sum;

	for (k = 0; k < n; k += 128) {
		for (sum = 0, i = 0; i < 127; i++)
			sum += e[k + i];
		e[k + 127] = (uint8_t)-sum;
	}
}

/* invented: 0 is a 1920x1080 without extension, 1 a 3840x2160 at 60 Hz with HDMI and SCDC */
static void
built_in(struct i2c *i, int which)
{
	static const uint8_t head[54] = { 0, 255, 255, 255, 255, 255, 255, 0, 0x05, 0xc1, 0x01, 0xce, 0, 0, 0, 0, 1, 36, 1, 3, 0x80, 60, 34, 120, 0x0e,
		0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26, 0x0f, 0x50, 0x54, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
	static const uint8_t time[2][18] = {	/* CTA-861's 16 and 97 */
		{ 0x02, 0x3a, 0x80, 0x18, 0x71, 0x38, 0x2d, 0x40, 0x58, 0x2c, 0x45, 0x00, 0x58, 0x54, 0x21, 0, 0, 0x1e },
		{ 0x08, 0xe8, 0x00, 0x30, 0xf2, 0x70, 0x5a, 0x80, 0xb0, 0x58, 0x8a, 0x00, 0x58, 0x54, 0x21, 0, 0, 0x1e } };
	static const uint8_t rest[54] = { 0, 0, 0, 0xfc, 0, 'P', 'r', 'e', 't', 'e', 'n', 'd', ' ', 'A', '\n', ' ', ' ', ' ',
		0, 0, 0, 0xfd, 0, 48, 75, 30, 160, 60, 0, '\n', ' ', ' ', ' ', ' ', ' ', ' ', 0, 0, 0, 0x10, 0 };
	/* native formats 1, basic audio; video 97, 16, 1; full range can be chosen; HDMI's block, 340 MHz at most; the HDMI Forum's, 600 MHz, with SCDC */
	static const uint8_t cta[] = { 2, 3, 0, 0xc1, 0x43, 97, 16, 1, 0xe2, 0, 0x4a, 0x67, 0x03, 0x0c, 0, 0x10, 0, 0x38, 68, 0x67, 0xd8, 0x5d, 0xc4, 1, 120, 0x80, 0,
		0x23, 0x09, 0x07, 0x07 };

	memset(i->edid, 0, sizeof(i->edid));
	memcpy(i->edid, head, sizeof(head));
	memcpy(i->edid + 54, time[which], 18);
	memcpy(i->edid + 72, rest, sizeof(rest));
	if (which == 1) {
		i->edid[72 + 13] = 'B';
		i->edid[90 + 9] = 60;	/* 600 MHz */
		i->edid[126] = 1;
		memcpy(i->edid + 128, cta, sizeof(cta));
		i->edid[130] = sizeof(cta);
		memcpy(i->edid + 128 + sizeof(cta), time[0], 18);
	}
	i->nedid = which == 1 ? 256 : 128;
	checksums(i->edid, i->nedid);
}

/* the words up to the next comma name a file; NULL: it cannot be a monitor's */
const char *
cez_i2c_file(struct cez *c, const char *s, int take)
{
	struct i2c *i = &c->dcn.i2c;
	size_t n = strcspn(s, ", \n"), got;
	uint8_t e[257];
	char path[1024];
	FILE *f;

	if (n == 0 || n >= sizeof(path))
		return (NULL);
	memcpy(path, s, n);
	path[n] = 0;
	if ((f = fopen(path, "rb")) == NULL)
		return (NULL);
	got = fread(e, 1, sizeof(e), f);
	fclose(f);
	if (got != 128 && got != 256)
		return (NULL);
	if (take) {
		memset(i->edid, 0, sizeof(i->edid));
		memcpy(i->edid, e, got);
		i->nedid = (uint32_t)got;
	}
	return (s + n);
}

/* does its description promise SCDC (HDMI Forum's block, bit 7 of byte 6)? */
static int
promised(const struct i2c *i)
{
	const uint8_t *x = i->edid + 128;
	uint32_t k, n;

	if (i->nedid < 256 || x[0] != 2 || x[2] > 127)
		return (0);
	for (k = 4; k < x[2]; k += n + 1) {
		n = x[k] & 0x1f;
		if (x[k] >> 5 == 3 && n >= 6 && k + n < 127 && x[k + 1] == 0xd8 && x[k + 2] == 0x5d && x[k + 3] == 0xc4)
			return (x[k + 6] >> 7);
	}
	return (0);
}

static int
answers(struct cez *c, uint32_t address)
{
	int64_t s = c->dcn.set[P_SCDC];

	address &= ~1u;
	return (address == 0xa0 || (address == 0xa8 && (s == 1 || (s == 0 && (promised(&c->dcn.i2c) || M(SCDC_UNPROMISED))))));
}

static uint8_t
monitor_byte(struct cez *c, uint32_t address)
{
	struct i2c *i = &c->dcn.i2c;
	uint8_t o, v;

	if ((address & ~1u) == 0xa8) {
		o = i->mon.scdc_at++;
		return (i->mon.scdc[o]);
	}
	o = i->mon.edid_at++;
	v = o < i->nedid ? i->edid[o] : 0xff;
	if (o % 128 == 127 && (c->dcn.set[P_EDIDSUM] >> (o / 128) & 1))
		v++;
	return (v);
}

static void
monitor_takes(struct i2c *i, uint32_t address, uint32_t nth, uint8_t v)
{
	if (nth == 0 && (address & ~1u) == 0xa8)
		i->mon.scdc_at = v;
	else if (nth == 0)
		i->mon.edid_at = v;
	else if (i->mon.scdc_at == 0x10 || i->mon.scdc_at == 0x11)	/* update flags go when a 1 is written */
		i->mon.scdc[i->mon.scdc_at++] &= (uint8_t)~v;
	else
		i->mon.scdc[i->mon.scdc_at++] = v;
}

static void
monitor_off(struct i2c *i)
{
	memset(&i->mon, 0, sizeof(i->mon));
	i->mon.scdc[1] = 1;	/* sink version */
}

/* ---- a transfer ---- */

/* one byte over the wire; is the monitor still there at its end? */
static int
wire(struct cez *c, uint64_t *t)
{
	struct i2c *i = &c->dcn.i2c;

	*t += 9 * i->bit + (i->faulty ? (uint64_t)c->dcn.set[P_I2CSLOW] * 1000 : 0);
	return (i->plugged && *t <= i->gone_at && !(i->faulty && c->dcn.set[P_I2CNONE]));
}

/* from its first bit, on the monitor as it was then; what would come after `cut` does not happen */
static void
play(struct cez *c, uint64_t cut)
{
	struct i2c *i = &c->dcn.i2c;
	int64_t bad = i->faulty ? c->dcn.set[P_I2CNACK] : 0, pull = c->dcn.set[P_I2CPULL];
	uint64_t t = i->from;
	uint32_t k, n, nth, sent = 0, at = 0, address;
	int ok;

	i->mon = i->before;
	i->got = 0;
	i->result = DONE;
	if (i->faulty && c->dcn.set[P_I2CSTUCK]) {	/* the engine never gets the lines */
		i->result = TIMEOUT;
		i->until = c->dcn.set[P_I2CSTUCK] == 2 ? ~0ull : t + 10000000;
		return;
	}
	for (k = 0; k < i->ntrans; k++) {
		t += i->bit;
		address = i->buf[at];
		n = i->trans[k] >> 16 & 0x3ff;
		for (nth = 0; nth <= ((address & RD) ? 0 : n); nth++, at++) {
			ok = wire(c, &t) && answers(c, address) && ++sent != bad;
			if (t > cut)
				return;
			if (!ok) {
				i->result = DONE | ON_NACK | NACK0 << k;
				i->until = t + i->bit;
				return;
			}
			if (nth > 0)
				monitor_takes(i, address, nth - 1, i->buf[at]);
		}
		for (nth = 0; (address & RD) && nth < n; nth++) {
			ok = wire(c, &t);
			if (t > cut)
				return;
			i->rx[i->got++] = ok ? monitor_byte(c, address) : (M(I2C_PULLED_ZERO) ? 0 : 0xff);	/* nobody pulls the line down */
			if (ok && pull != 0 && (int64_t)i->got == pull)
				i->gone_at = i->pull_at = t;
		}
		if (i->trans[k] & STOP)
			t += i->bit;
	}
	i->until = t;
}

/* up to now: the plug that i2cpull= pulls, the end of a transfer */
void
cez_i2c_now(struct cez *c)
{
	struct i2c *i = &c->dcn.i2c;
	uint64_t t = now(c);

	if (i->pull_at != 0 && t >= i->pull_at) {
		i->pull_at = 0;
		c->dcn.set[P_HPD1] = c->dcn.set[P_I2CPULL] = 0;
		cez_hpd_hand(c, HDMI);
	}
	if (i->running && t >= i->until) {
		i->running = 0;
		memcpy(i->buf + i->fill, i->rx, i->got);
		i->have = i->fill + i->got;
		i->bytes += i->got;
		i->status = i->result;
		i->bad += (i->result & (ON_NACK | TIMEOUT)) != 0;
		c->r[DCN_DC_I2C_INTERRUPT_CONTROL] |= 1;
	}
}

/* somebody's hand was on HDMI's plug */
void
cez_i2c_hand(struct cez *c)
{
	struct i2c *i = &c->dcn.i2c;
	uint64_t t = now(c);

	if (c->dcn.plug[HDMI].in)
		return;
	if (busy(c, t) && i->gone_at > t && i->plugged) {
		i->gone_at = t;
		i->pull_at = 0;
		play(c, ~0ull);
	}
	if (!M(SCDC_KEPT))
		monitor_off(i);
}

void
cez_i2c_start(struct cez *c)
{
	struct i2c *i = &c->dcn.i2c;

	if (i->nedid == 0)
		built_in(i, 0);
	i->running = i->owned = i->rd = 0;
	i->fill = i->have = i->index = i->status = 0;
	i->pull_at = 0;
	monitor_off(i);
	c->r[DCN_MICROSECOND_TIME_BASE_DIV] = 0x00120230;	/* measured, and on every panel: the crystal is the board's, not the panel's */
	c->r[DCN_DC_GPIO_DDC2_MASK] = AUX_MODE;
}

/* a switch was moved */
void
cez_i2c_set(struct cez *c, int which)
{
	if (which == P_EDID)
		built_in(&c->dcn.i2c, (int)c->dcn.set[P_EDID]);
	c->dcn.i2c.left = c->dcn.set[P_I2CTIMES];
}

/* ---- the registers ---- */

static const char *
go(struct cez *c, uint32_t v)
{
	struct i2c *i = &c->dcn.i2c;
	uint32_t speed = c->r[DCN_DC_I2C_DDC2_SPEED], pad = c->r[DCN_DC_GPIO_DDC2_MASK], k, n, at = 0, reads = 0;

	if (v & (SOFT_RESET | STATUS_RESET))
		return ("GO together with a reset");
	if (i->status != 0 && !M(I2C_OLD_RESULT))
		return ("GO while the last result has not been cleared (SW_STATUS_RESET)");
	if ((v >> 8 & 7) != LINE && !M(I2C_ANY_LINE))
		return ("GO on a line that is not HDMI's: the model has only line 1");
	if (!(c->r[DCN_DC_I2C_DDC2_SETUP] & ENABLE) && !M(I2C_NOT_ENABLED))
		return ("GO while the line is not enabled in its SETUP");
	if ((speed & 3) != 2 || (speed >> 8 & 3) == 0 || (speed >> 8 & 3) == 3)
		return ("GO with a THRESHOLD or START_STOP_TIMING that AMD never sets");
	if (speed >> 16 < REF_KHZ / 100 && !M(I2C_ANY_SPEED))
		return ("GO faster than the 100 kHz a monitor's line allows");
	if (!M(I2C_ANY_PADS)) {
		if ((pad & PULLDOWNS) != PULLDOWNS || (pad & AUX_MODE) || !(c->r[DCN_DC_GPIO_AUX_CTRL_5] & PAD2_I2C) ||
		    (c->r[DCN_PHY_AUX_CNTL] & RXSEL2) != 0x1000)
			return ("GO while the pads are not set to i2c");
		if (pad & BY_HAND)
			return ("GO while a program holds the lines (MASK)");
	}
	i->ntrans = (v >> 20 & 3) + 1;
	for (k = 0; k < i->ntrans; k++) {
		i->trans[k] = c->r[DCN_DC_I2C_TRANSACTION0 + k];
		n = i->trans[k] >> 16 & 0x3ff;
		if ((i->trans[k] & NEEDED) != NEEDED)
			return ("GO with a transaction without START or STOP_ON_NACK");
		if (n == 0)
			return ("GO with a transaction without bytes");
		if (at >= i->fill)
			return ("GO with fewer bytes in the buffer than the transactions need");
		if ((i->trans[k] & RD) != (i->buf[at] & 1u) && !M(I2C_RW_ANY))
			return ("GO with an address whose lowest bit does not fit the transaction's direction");
		if (!(i->trans[k] & RD) && (i->buf[at] == 0xa0 || i->buf[at] == 0xa8) && n > 1 && at + 2 < i->fill) {
			uint32_t o = i->buf[at + 1], m;

			if (i->buf[at] == 0xa0 && !M(EDID_WRITES))
				return ("GO would write into the monitor's EDID");
			for (m = o; i->buf[at] == 0xa8 && m < o + n - 1 && !M(SCDC_ANY_WRITE); m++)
				if (m != 0x02 && m != 0x10 && m != 0x11 && m != 0x20 && m != 0x30)
					return ("GO would write a SCDC register that a source may not write");
		}
		at += 1 + ((i->trans[k] & RD) ? 0 : n);
		reads += (i->trans[k] & RD) ? n : 0;
	}
	if (!(i->trans[k - 1] & STOP) && !M(I2C_NO_STOP))
		return ("GO without STOP in the last transaction");
	if (at != i->fill && !M(I2C_COUNT_ANY))
		return (at > i->fill ? "GO with fewer bytes in the buffer than the transactions need" : "GO with more bytes in the buffer than the transactions need");
	if (at + reads > CEZ_I2C_BUFFER)
		return ("GO for more bytes than the buffer holds");
	return (NULL);
}

static void
begin(struct cez *c)
{
	struct i2c *i = &c->dcn.i2c;

	i->faulty = c->dcn.set[P_I2CTIMES] == 0 || i->left > 0;
	if (i->left > 0)
		i->left--;
	i->plugged = c->dcn.plug[HDMI].in || M(I2C_ANSWERS_UNPLUGGED);
	i->gone_at = ~0ull;
	i->pull_at = 0;
	i->bit = (uint64_t)(c->r[DCN_DC_I2C_DDC2_SPEED] >> 16) * 1000000 / REF_KHZ;
	i->before = i->mon;
	i->from = now(c);
	i->running = 1;
	i->rd = 0;
	i->gos++;
	play(c, ~0ull);
	if (M(I2C_AT_ONCE))
		i->until = i->from;
}

static int
control(struct cez *c, uint32_t v)
{
	struct i2c *i = &c->dcn.i2c;
	const char *what = NULL;
	uint64_t t = now(c);

	if (busy(c, t) && !(v & SOFT_RESET) && !M(I2C_WHILE_BUSY))
		what = "while a transfer runs";
	else if (v & GO)
		what = go(c, v);
	if (what != NULL) {
		cez_err(c, "DC_I2C_CONTROL = %#x: %s", v, what);
		return (0);
	}
	if ((v & SOFT_RESET) && i->running && !M(I2C_RESET_DEAD)) {
		play(c, t);	/* the monitor keeps what it got so far */
		i->running = 0;
		i->pull_at = 0;
		if (!c->dcn.plug[HDMI].in)
			monitor_off(i);
	}
	if (v & STATUS_RESET)
		i->status = 0;
	c->r[DCN_DC_I2C_CONTROL] = v & ~(GO | STATUS_RESET);
	if (v & GO)
		begin(c);
	return (1);
}

static int
data(struct cez *c, uint32_t v)
{
	struct i2c *i = &c->dcn.i2c;
	uint32_t at = (v & INDEX_WRITE) ? v >> 16 & 0x3ff : i->index;

	if (v & 1) {
		if (at >= i->have || !(v & INDEX_WRITE)) {
			cez_err(c, "DC_I2C_DATA = %#x: nothing has been received there", v);
			return (0);
		}
		i->rd = 1;
		i->index = at;
		return (1);
	}
	if ((i->rd && !(v & INDEX_WRITE)) || at > i->fill || at >= CEZ_I2C_BUFFER) {
		cez_err(c, "DC_I2C_DATA = %#x: %s", v, at >= CEZ_I2C_BUFFER ? "the buffer is full" : "a byte that does not follow the ones before it");
		return (0);
	}
	i->rd = 0;
	i->buf[at] = (uint8_t)(v >> 8);
	i->index = i->fill = i->have = at + 1;
	return (1);
}

/* bits of the register; 0: AMD's code never writes it, or it is another line's */
static uint32_t
writable(uint32_t reg)
{
	switch (reg) {
	case DCN_DC_I2C_CONTROL:
		return (CONTROL_BITS);
	case DCN_DC_I2C_ARBITRATION:
		return (USE_REQ | DONE_USING);
	case DCN_DC_I2C_INTERRUPT_CONTROL:
		return (2);
	case DCN_DC_I2C_DDC2_SPEED:
		return (SPEED_BITS);
	case DCN_DC_I2C_DDC2_SETUP:
		return (SETUP_BITS);
	case DCN_DC_I2C_TRANSACTION0:
	case DCN_DC_I2C_TRANSACTION1:
	case DCN_DC_I2C_TRANSACTION2:
	case DCN_DC_I2C_TRANSACTION3:
		return (TRANSACTION_BITS);
	case DCN_DC_I2C_DATA:
		return (0x83ffff01);
	case DCN_DC_GPIO_DDC2_MASK:
		return (PAD_BITS);
	case DCN_DC_GPIO_DDC2_A:
	case DCN_DC_GPIO_DDC2_EN:
		return (BY_HAND);
	case DCN_DC_GPIO_AUX_CTRL_5:
		return (PAD2_I2C);
	case DCN_PHY_AUX_CNTL:
		return (RXSEL2);
	}
	return (0);
}

int
cez_i2c_read(struct cez *c, uint32_t reg, uint32_t *v)
{
	struct i2c *i = &c->dcn.i2c;
	uint64_t t = now(c);

	cez_i2c_now(c);
	switch (reg) {
	case DCN_DC_I2C_SW_STATUS:
		*v = busy(c, t) ? 1 : i->status;
		return (1);
	case DCN_DC_I2C_ARBITRATION:
		*v = i->owned ? USE_REQ | 1u << 2 : 0;
		return (1);
	case DCN_DC_GPIO_DDC2_Y:	/* pulled up on the board */
		*v = c->dcn.set[P_I2CSTUCK] ? 1 : 0x101;
		return (1);
	case DCN_DC_I2C_DATA:
		*v = 0xffffffff;
		if (busy(c, t))
			cez_err(c, "read of DC_I2C_DATA while a transfer runs");
		else if (!i->rd || i->index >= i->have)
			cez_err(c, "read of DC_I2C_DATA: %s", i->rd ? "nothing more has been received" : "no place to read from was set");
		else {
			*v = 1 | (uint32_t)i->buf[i->index] << 8 | i->index << 16;
			i->index++;
		}
		return (1);
	}
	return (0);
}

int
cez_i2c_write(struct cez *c, uint32_t reg, uint32_t v)
{
	struct i2c *i = &c->dcn.i2c;
	uint32_t bits = writable(reg);
	int engine = reg >= DCN_DC_I2C_CONTROL && reg <= DCN_DC_I2C_DATA;
	const char *what = NULL;

	cez_i2c_now(c);
	if (bits == 0)
		return (-1);
	if ((v & ~bits) != 0 && (engine || bits == BY_HAND))
		what = M(I2C_ANY_BIT) ? NULL : "bits that are not there or that the model does not know";
	else if (!engine && ((v ^ c->r[reg]) & ~bits) != 0)
		what = M(I2C_ANY_BIT) ? NULL : "changes bits that are not this line's";
	else if (engine && reg != DCN_DC_I2C_ARBITRATION && !i->owned && !M(I2C_NOT_OWNED))
		what = "without having asked for the engine (SW_USE_I2C_REG_REQ)";
	else if (reg != DCN_DC_I2C_CONTROL && busy(c, now(c)) && !M(I2C_WHILE_BUSY))
		what = "while a transfer runs";
	else if (reg == DCN_DC_I2C_ARBITRATION && (v & USE_REQ) && (v & DONE_USING))
		what = "asks for the engine and gives it back at once";
	if (what != NULL) {
		cez_err(c, "%s = %#x: %s", cez_reg_name(reg), v, what);
		return (0);
	}
	switch (reg) {
	case DCN_DC_I2C_CONTROL:
		return (control(c, v));
	case DCN_DC_I2C_DATA:
		return (data(c, v));
	case DCN_DC_I2C_ARBITRATION:
		if (v & USE_REQ)
			i->owned = 1;
		else if (v & DONE_USING)
			i->owned = 0;
		return (1);
	case DCN_DC_I2C_INTERRUPT_CONTROL:
		if (v & 2)
			c->r[reg] &= ~1u;
		return (1);
	}
	c->r[reg] = v;
	return (1);
}
