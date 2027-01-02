/* SPDX-License-Identifier: MIT */
/*
 * From display pipe 1 to the HDMI socket (switch two=1): stream encoder and back end DIG1, PHY B (RDPCSTX1) with the PLL that makes pipe 1's pixel clock,
 * the cable and the monitor. Names and bits: dcn_2_1_0_*.h, dpcs_2_1_0_*.h; what the driver writes itself: dio/dcn10/dcn10_link_encoder.c,
 * dio/dcn10/dcn10_stream_encoder.c. For HDMI AMD's driver leaves the PHY to the BIOS tables, so its order, its answers and its times are assumed [A];
 * so are the PLL's formula (it gives the four DisplayPort rates of dcn21_link_encoder.c's table) and every link not named by those files.
 */
#include "cez_int.h"
#ifdef CEZ_MUTANTS
#include "cez_dcn_mutants.h"
#define M(x) (cez_mutant == MUT_##x)
#else
#define M(x) 0
#endif

enum { HDMI = 1 };		/* the socket's number: HPD1, line 1, DIG1, PHY B */
enum { LOCK_NS = 50000, ACK_NS = 10000 };	/* [A] */
enum { L_RESET = 1, L_DISABLE = 2, L_CLK_RDY = 4, L_DATA_EN = 8, L_REQ = 16, L_ACK = 32 };
enum { MPLL_EN = 0x4444, REF_CLK_EN = 1 << 19 };
#define FAST 340000000ull	/* above it a quarter of the clock and scrambling: HDMI 2.0, dcn10_stream_encoder.c */
#define R(n) (c->r[DPCS_RDPCSTX1_RDPCSTX_##n])
#define D(n) (c->r[DCN_##n])

static int is_phy(uint32_t reg) { return (reg >= DPCS_DPCSTX1_DPCSTX_TX_CLOCK_CNTL && reg <= DPCS_RDPCSTX1_RDPCSTX_PHY_CNTL17); }
static int is_dig(uint32_t reg) { return (reg >= DCN_DIG1_DIG_FE_CNTL && reg < DCN_DIG1_DIG_FE_CNTL + DCN_DIG1_DIG_FE_CNTL - DCN_DIG0_DIG_FE_CNTL); }
int cez_dig_mine(uint32_t reg) { return (is_phy(reg)); }
static uint64_t now_ns(struct cez *c) { return (c->op.now_ns(c->ctx)); }

/* the clock of one TMDS character, Hz: 48 MHz x (multiplier / 2 + 16 + fraction) / 10 / 2^divider [A] */
static uint64_t
char_clock(struct cez *c)
{
	uint64_t den = R(PHY_CNTL7) & 0xffff, rem = den ? R(PHY_CNTL10) & 0xffff : 0, x = (uint64_t)(R(PHY_CNTL11) >> 4 & 0xfff) * 32768 + 16 * 65536 + (R(PHY_CNTL7) >> 16);
	unsigned __int128 n;

	den = den ? den : 1;
	n = (unsigned __int128)(x * den + rem) * 4800000;
	den = den * 65536 << (R(PHY_CNTL12) >> 4 & 7);
	return ((uint64_t)((n + den / 2) / den));
}

/* what of it is the pixel clock: deep colour takes more characters than pixels, 4:2:0 half as many */
static uint64_t
pixel_clock(struct cez *c)
{
	uint32_t v = D(PHYPLLB_PIXCLK_RESYNC_CNTL);
	uint64_t hz = char_clock(c) * 4 / (M(DIG_NO_DEPTH) ? 4 : (uint64_t[]){ 4, 5, 6, 8 }[v >> 4 & 3]);

	return (v & 1 << 9 ? hz * 2 : hz);
}

/* why the PLL is not even asked to run */
static const char *
pll_off(struct cez *c)
{
	if ((R(CNTL) & 1u << 31) || (R(PHY_CNTL0) & 1))
		return ("phy-reset");
	if (!(R(CLOCK_CNTL) & 1) || !(R(PHY_CNTL6) & REF_CLK_EN))
		return ("phy-refclk");
	if (!(R(PHY_CNTL6) & MPLL_EN))
		return ("pll-off");
	return ((char_clock(c) < 25000000 || char_clock(c) > 600000000) && !M(DIG_ANY_SPEED) ? "pll-range" : NULL);	/* what HDMI 2.0 allows; the PLL's own limits [A] */
}

/* why pipe 1 gets no clock from PHY B, from the PLL to the timing generator */
static const char *
no_clock(struct cez *c)
{
	const char *why = pll_off(c);

	if (why != NULL)
		return (why);
	if (!c->dig.locked)
		return ("pll-unlocked");
	if (!(D(PHYPLLB_PIXCLK_RESYNC_CNTL) & 1 << 8) && !M(DIG_NO_GATE))
		return ("phypllb-gate");
	if ((cez_two_reg(c, DCN_OTG1_PHYPLL_PIXEL_RATE_CNTL) & 7) != 1 && !M(DIG_ANY_PLL))
		return ("phypll-source");	/* 0 is PHY A, the panel's */
	return ((cez_two_reg(c, DCN_OTG1_PIXEL_RATE_CNTL) & 3) == 0 ? NULL : "pixel-source");
}

uint64_t cez_dig_clock(struct cez *c) { return (no_clock(c) == NULL ? pixel_clock(c) : 0); }

static int
lanes_on(struct cez *c)
{
	uint32_t n, v;
	int on = 0;

	for (n = 0; n < 4; n++) {
		v = R(PHY_CNTL3) >> 8 * n;
		on |= ((v & 15) == (L_CLK_RDY | L_DATA_EN) && c->dig.awake & 1 << n) << n;
	}
	return (on);
}

/* why the monitor shows nothing: the first missing link from the memory to the screen; NULL: it is lit */
const char *
cez_dig_missing(struct cez *c)
{
	const char *why = cez_two_missing(c);
	uint32_t h = D(DIG1_HDMI_CONTROL), mode = D(DIG1_DIG_BE_CNTL) >> 16 & 7;
	uint64_t hz = char_clock(c), pix = pixel_clock(c), otg = cez_second(c)->two.hz;
	int fast = hz > FAST;

	if (why != NULL && (strcmp(why, "pixel-clock") != 0 || no_clock(c) == NULL))
		return (why);
	if ((why = no_clock(c)) != NULL)
		return (why);
	if ((pix > otg ? pix - otg : otg - pix) > otg / 200 && !M(DIG_ANY_CLOCK))
		return ("clock-mismatch");	/* a DTO or pixclk= drives the pipe */
	if ((D(DIG1_DIG_FE_CNTL) & 7) != 1 && !M(DIG_ANY_SOURCE))
		return ("dig-source");
	if ((D(DIG1_DIG_FE_CNTL) & 1 << 10) && !M(DIG_IN_RESET))
		return ("dig-reset");
	if ((D(DIG1_DIG_BE_CNTL) >> 8 & 0x7f) != 1 << HDMI && !M(DIG_ANY_FRONTEND))
		return ("dig-frontend");
	if (mode != 3 && mode != 2 && !M(DIG_ANY_MODE))
		return ("dig-mode");
	if (!(D(DIG1_DIG_BE_EN_CNTL) & 1) && !M(DIG_NO_ENABLE))
		return ("dig-off");
	if (c->dcn.set[P_DIGSTUCK])
		return ("dig-stuck");
	if (D(DIG1_DIG_CLOCK_PATTERN) == 0 && !M(DIG_NO_PATTERN))
		return ("tmds-clock");
	if ((mode == 3 ? h >> 1 & 3 : 0) != (fast ? 3 : 0) && !M(DIG_ANY_RATE))
		return ("hdmi-rate");
	if (mode == 3 && (h & 1 << 24 ? h >> 28 & 3 : 0) != (D(PHYPLLB_PIXCLK_RESYNC_CNTL) >> 4 & 3) && !M(DIG_ANY_DEPTH))
		return ("deep-color");
	if (!(R(PHY_CNTL0) & 1 << 8) && !M(DIG_PHY_DP))
		return ("phy-mode");
	if ((R(CNTL) >> 12 & 0x3f) != 0x3f && !M(DIG_NO_FIFO))
		return ("phy-fifo");
	if (lanes_on(c) != 15 && !M(DIG_NO_LANES))
		return ("phy-lanes");
	if (!c->dcn.plug[HDMI].in && !M(DIG_UNPLUGGED))
		return ("unplugged");
	if ((c->dcn.i2c.mon.scdc[0x20] & 3) != (fast ? 3 : 0) && !M(DIG_ANY_MONITOR))
		return ("monitor-rate");
	return (NULL);
}

/* what was due since the last look, then the wish of the registers */
static void
settle(struct cez *c)
{
	struct dig *d = &c->dig;
	uint64_t t = now_ns(c);
	int was = d->locked, n;

	if (pll_off(c) != NULL || c->dcn.set[P_PLLLOCK] < 0)
		d->locked = 0, d->due = 0;
	else if (!d->locked && d->due == 0)
		d->due = t + (M(DIG_LOCKS_AT_ONCE) ? 0 : c->dcn.set[P_PLLLOCK] ? (uint64_t)c->dcn.set[P_PLLLOCK] * 1000 : LOCK_NS);
	if (d->due != 0 && t >= d->due)
		d->locked = 1, d->due = 0;
	for (n = 0; n < 4; n++)
		if (d->ack_due[n] != 0 && t >= d->ack_due[n]) {
			d->ack_due[n] = 0;
			d->ack |= 1 << n;
			d->awake = (d->awake & ~(1 << n)) | ((R(PHY_CNTL6) >> 4 * n & 3) == 0) << n;
		}
	if (!d->locked)
		d->awake = 0;	/* no clock, no lane; each has to be asked again [A] */
	if (was != d->locked || d->moved) {
		d->moved = 0;
		cez_pipe_advance(cez_second(c));
		cez_two_settle(c);
	}
}

void
cez_dig_now(struct cez *c)
{
	if (cez_second(c) != NULL)
		settle(c);
}

/* ns of the next thing that happens by itself */
uint64_t
cez_dig_next(struct cez *c)
{
	return (cez_second(c) != NULL && c->dig.due != 0 ? c->dig.due : ~0ull);
}

static void
start_values(struct cez *c)
{
	uint32_t reg;

	for (reg = 0; reg < NREG; reg++)
		if (is_phy(reg) || is_dig(reg))
			c->r[reg] = 0;
	R(CNTL) = 1u << 31;	/* [A], as all of these */
	R(PHY_CNTL0) = 1;
	R(PHY_CNTL3) = 0x03030303;
	c->dig.locked = c->dig.ack = c->dig.awake = 0;
	c->dig.due = 0;
	memset(c->dig.ack_due, 0, sizeof(c->dig.ack_due));
}

/* PHY B's registers exist only with two=1: without it the chip is the one of before */
void
cez_dig_start(struct cez *c)
{
	cez_phy_there(c, cez_second(c) != NULL);
	memset(&c->dig, 0, sizeof(c->dig));
	if (cez_second(c) != NULL)
		start_values(c);
}

void
cez_dig_set(struct cez *c, int which)
{
	if (which == P_HDMIPULL || which == P_HDMICUT) {
		c->dig.count = 0;
		c->dig.cut = 0;
	}
	if (which == P_PLLLOCK)
		c->dig.due = 0;
	cez_dig_now(c);
}

int
cez_dig_read(struct cez *c, uint32_t reg, uint32_t *v)
{
	struct dig *d = &c->dig;
	int alive = d->locked && !c->dcn.set[P_DIGSTUCK], n;

	if (cez_second(c) == NULL || !(is_phy(reg) || is_dig(reg)))
		return (0);
	*v = c->r[reg];
	if (d->cut)
		*v = 0;		/* [A], as HUBP and DPP without power */
	else if (reg == DCN_DIG1_DIG_FE_CNTL)
		*v |= (uint32_t)(alive && (D(DIG1_DIG_BE_CNTL) & 1 << (8 + HDMI))) << 24;
	else if (reg == DCN_DIG1_DIG_BE_EN_CNTL)
		*v |= (uint32_t)(alive && (*v & 1)) << 8;
	else if (reg == DPCS_RDPCSTX1_RDPCSTX_CLOCK_CNTL)
		*v |= (*v & 1 << 9) << 1;
	else if (reg == DPCS_RDPCSTX1_RDPCSTX_PHY_CNTL12)
		*v |= (uint32_t)(d->locked && !M(DIG_STATE_OFF)) << 7;
	else if (reg == DPCS_RDPCSTX1_RDPCSTX_PHY_CNTL3)
		for (n = 0; n < 4; n++)
			*v |= (uint32_t)(d->ack >> n & 1) * L_ACK << 8 * n;
	return (1);
}

static int
refuse(struct cez *c, uint32_t reg, uint32_t v, const char *why)
{
	cez_err(c, "%s = %#x: %s", cez_reg_name(reg), v, why);
	return (0);
}

static int
lanes(struct cez *c, uint32_t reg, uint32_t v)
{
	uint32_t old = c->r[reg], n, o, w;

	for (n = 0; n < 4; n++) {
		o = old >> 8 * n, w = v >> 8 * n;
		if ((w & ~o & L_REQ) && (w & L_RESET) && !M(DIG_ASKS_IN_RESET))
			return (refuse(c, reg, v, "a request to a lane in reset"));
	}
	for (n = 0; n < 4; n++) {
		o = old >> 8 * n, w = v >> 8 * n;
		if (!(w & L_REQ) || (w & L_RESET))
			c->dig.ack &= ~(1 << n), c->dig.ack_due[n] = 0;
		else if (!(o & L_REQ) && c->dig.locked && !(c->dcn.set[P_LANEDEAF] >> n & 1))
			c->dig.ack_due[n] = now_ns(c) + ACK_NS;
		if (w & (L_RESET | L_DISABLE))
			c->dig.awake &= ~(1 << n);
	}
	c->r[reg] = v & ~(L_ACK * 0x01010101u);
	return (1);
}

/* 1 taken, 0 refused (complained about), -1 not DIG1's or PHY B's */
int
cez_dig_write(struct cez *c, uint32_t reg, uint32_t v)
{
	struct dig *d = &c->dig;
	int ok = 1;

	if (cez_second(c) == NULL)
		return (-1);
	if (reg == DCN_PHYPLLB_PIXCLK_RESYNC_CNTL) {
		if (v & ~0x331u)
			return (refuse(c, reg, v, "bits the register does not have"));
		c->r[reg] = v;
		d->moved = 1;
		settle(c);
		return (1);
	}
	if (!is_phy(reg) && !is_dig(reg))
		return (-1);
	d->count++;
	if (d->count == c->dcn.set[P_HDMIPULL]) {
		c->dcn.set[P_HPD0 + HDMI] = 0;
		cez_hpd_hand(c, HDMI);
	}
	if (d->count == c->dcn.set[P_HDMICUT]) {
		start_values(c);
		settle(c);
		d->cut = 1;
	}
	if (d->cut)
		return (1);	/* nobody is there, and nobody says so */
	switch (reg) {
	case DPCS_RDPCSTX1_RDPCSTX_SPARE:	/* our own BIOS tables: a parameter they have no case for (cez_bios.c); no such use on a real chip */
		cez_err(c, "BIOS table %s: parameter byte %u is %#x, which is not HDMI on pipe 1", v >> 24 == 12 ? "setpixelclock" : v >> 24 == 76 ? "dig1transmittercontrol" : "digxencodercontrol", v >> 16 & 255, v & 0xffff);
		return (0);
	case DPCS_RDPCSTX1_RDPCSTX_PHY_CNTL3:
		ok = lanes(c, reg, v);
		break;
	case DPCS_RDPCSTX1_RDPCSTX_PHY_CNTL7:
	case DPCS_RDPCSTX1_RDPCSTX_PHY_CNTL10:
	case DPCS_RDPCSTX1_RDPCSTX_PHY_CNTL11:
	case DPCS_RDPCSTX1_RDPCSTX_PHY_CNTL12:
		if (reg == DPCS_RDPCSTX1_RDPCSTX_PHY_CNTL12)
			v &= ~0x80u;	/* the state */
		if (v != c->r[reg] && pll_off(c) == NULL && !M(DIG_PLL_LIVE))
			return (refuse(c, reg, v, "another clock while the PLL runs"));
		c->r[reg] = v;
		break;
	case DCN_DIG1_DIG_FE_CNTL:
		c->r[reg] = v & ~(1u << 24);
		break;
	case DCN_DIG1_DIG_BE_EN_CNTL:
		if (v & ~0x101u)
			return (refuse(c, reg, v, "bits the register does not have"));
		c->r[reg] = v & 1;
		break;
	default:
		c->r[reg] = v;
	}
	d->moved = 1;
	settle(c);
	return (ok);
}

void
cez_dig_text(struct cez *c, char *buf, unsigned int len)
{
	const char *why = c->gone ? "gone" : cez_dig_missing(c);

	snprintf(buf, len, " hdmi=%s%s hdmimode=%s hdmiclk=%llu hdmiwrites=%lld", why ? "dark:" : "lit", why ? why : "", (D(DIG1_DIG_BE_CNTL) >> 16 & 7) == 3 ? "hdmi" : (D(DIG1_DIG_BE_CNTL) >> 16 & 7) == 2 ? "dvi" : "none",
	    c->dig.locked ? (unsigned long long)char_clock(c) : 0ull, (long long)c->dig.count);
}
