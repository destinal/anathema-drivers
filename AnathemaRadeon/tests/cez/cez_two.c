/* SPDX-License-Identifier: MIT */
/*
 * Display pipe 1: OTG1, HUBP1, DPP1, MPCC1, OPP1 (switch two=1). It is a second, private chip behind the first (cez_second) that runs pipe 0's code in
 * cez_dcn.c on pipe 0's register numbers; this file turns the numbers round and adds what pipe 1 has beyond a pipe the firmware has already lit: power,
 * clocks, timing, and the way from the memory to the timing generator. What comes after that (DIG1, its PHY, the cable) is in cez_dig.c: a picture of
 * pipe 1 is what the timing generator sends out. Its clock is PHY B's; the switch pixclk= replaces it.
 * Names and bits: dcn_2_1_0_offset.h, dcn_2_1_0_sh_mask.h; order: dcn20_hwseq.c. Assumptions are marked [A].
 */
#include "cez_int.h"
#ifdef CEZ_MUTANTS
#include "cez_dcn_mutants.h"
#define M(x) (cez_mutant == MUT_##x)
#else
#define M(x) 0
#endif

enum { D_OTG = DCN_OTG1_OTG_H_TOTAL - DCN_OTG0_OTG_H_TOTAL, D_HUBP = DCN_HUBP1_DCSURF_SURFACE_CONFIG - DCN_HUBP0_DCSURF_SURFACE_CONFIG,
	D_DPP = DCN_DSCL1_LB_V_COUNTER - DCN_DSCL0_LB_V_COUNTER, D_RATE = DCN_DP_DTO1_PHASE - DCN_DP_DTO0_PHASE };
enum { GATE = 1 << 8, PG_ON = 1 << 28, PG_OFF = 2u << 30 };
enum { UF_STATUS = 7 << 28, HUBP_STATUS = 0xf000a };

static int in(uint32_t reg, uint32_t a, uint32_t b) { return (reg >= a && reg <= b); }
static int is_hubp(uint32_t reg) { return (in(reg, DCN_HUBP1_DCSURF_SURFACE_CONFIG, DCN_HUBP1_DCSURF_SURFACE_CONFIG + D_HUBP - 1)); }
static int is_otg(uint32_t reg) { return (in(reg, DCN_OTG1_OTG_H_TOTAL, DCN_OTG1_OTG_GLOBAL_CONTROL1)); }
static int is_dpp(uint32_t reg) { return (in(reg, DCN_DPP_TOP1_DPP_CONTROL, DCN_DPP_TOP1_DPP_CONTROL + D_DPP - 1)); }

/* pipe 0's register in the same place, 0: pipe 0's code has nothing to do with it */
static uint32_t
twin(uint32_t reg)
{
	if (in(reg, DCN_OTG1_PIXEL_RATE_CNTL, DCN_DP_DTO1_MODULO))
		return (reg - D_RATE);
	if (is_otg(reg))
		return (reg - D_OTG);
	if (is_hubp(reg))
		return (reg - D_HUBP);
	if (reg == DCN_DSCL1_LB_V_COUNTER || reg == DCN_DSCL1_OBUF_MEM_PWR_CTRL)
		return (reg - D_DPP);
	return (0);
}

/* the stored value, wherever it lies */
static uint32_t *
at(struct cez *c, uint32_t reg)
{
	uint32_t t = twin(reg);

	return (t ? &cez_second(c)->r[t] : &c->r[reg]);
}
#define R(n) (*at(c, DCN_##n))
uint32_t cez_two_reg(struct cez *c, uint32_t reg) { return (*at(c, reg)); }

static int off(struct cez *c, uint32_t domain) { return ((c->r[domain] & (GATE | 1)) == GATE); }	/* FORCEON wins [A] */

static int
timing_ok(struct cez *c)
{
	uint32_t ht = R(OTG1_OTG_H_TOTAL) + 1, vt = R(OTG1_OTG_V_TOTAL) + 1, h = R(OTG1_OTG_H_BLANK_START_END), v = R(OTG1_OTG_V_BLANK_START_END);

	return ((h & 0x7fff) > (h >> 16 & 0x7fff) && (h & 0x7fff) <= ht && (v & 0x7fff) > (v >> 16 & 0x7fff) && (v & 0x7fff) <= vt);
}

/* the clock pipe 1 gets now, Hz */
static uint64_t
clock_now(struct cez *c)
{
	if (R(OTG1_PIXEL_RATE_CNTL) & 1 << 4)	/* DP_DTO1_ENABLE: as pipe 0's, see clock_hz in cez_dcn.c */
		return (R(DP_DTO1_MODULO) ? R(DP_DTO1_PHASE) : 0);
	return (cez_second(c)->dcn.set[P_PIXCLK] ? (uint64_t)cez_second(c)->dcn.set[P_PIXCLK] : cez_dig_clock(c));
}

/* why the timing generator does not send out the plane's picture: the first missing link from the timing back to the memory; NULL: it does */
const char *
cez_two_missing(struct cez *c)
{
	struct cez *k = cez_second(c);
	uint32_t h, v, view;

	if (!(R(OTG1_OTG_CLOCK_CONTROL) & 1) && !M(TWO_NO_OTG_CLOCK))
		return ("otg-clock");
	if (clock_now(c) == 0)
		return ("pixel-clock");
	if (!(R(OTG1_OTG_CONTROL) & 1))
		return ("otg-off");
	if (!timing_ok(c))
		return ("timing");
	if ((R(OTG1_OTG_BLANK_CONTROL) & 0x100))
		return ("otg-blank");
	if ((R(ODM1_OPTC_DATA_SOURCE_SELECT) >> 8 & 15) != 1 && !M(TWO_ANY_OPP))
		return ("optc-source");
	if (!(R(ODM1_OPTC_INPUT_CLOCK_CONTROL) & 2) && !M(TWO_NO_OPTC_CLOCK))
		return ("optc-clock");
	if (!(R(OPP_PIPE1_OPP_PIPE_CONTROL) & 1) && !M(TWO_NO_OPP_CLOCK))
		return ("opp-clock");
	if ((R(MPC_OUT1_MUX) & 15) != 1 && !M(TWO_ANY_MUX))
		return ("mpc-out");
	if ((R(MPCC1_MPCC_OPP_ID) & 15) != 1 && !M(TWO_ANY_MPCC))
		return ("mpcc-opp");
	if ((R(MPCC1_MPCC_TOP_SEL) & 15) != 1 && !M(TWO_ANY_TOP))
		return ("mpcc-top");
	if (off(c, DCN_DOMAIN3_PG_CONFIG))
		return ("dpp-power");
	if (!(R(DPP_TOP1_DPP_CONTROL) & 1 << 4) && !M(TWO_NO_DPP_CLOCK))
		return ("dpp-clock");
	if (off(c, DCN_DOMAIN2_PG_CONFIG))
		return ("hubp-power");
	if (!(R(HUBP1_HUBP_CLK_CNTL) & 1) && !M(TWO_NO_HUBP_CLOCK))
		return ("hubp-clock");
	if (!(R(VTG1_CONTROL) & 1u << 31) && !M(TWO_NO_VTG))
		return ("vtg-off");
	if ((R(HUBP1_DCHUBP_CNTL) >> 4 & 15) != 1 && !M(TWO_ANY_VTG))
		return ("hubp-vtg");
	if (R(HUBP1_DCHUBP_CNTL) & 5)
		return ("hubp-blank");
	view = R(HUBP1_DCSURF_PRI_VIEWPORT_DIMENSION);
	h = R(OTG1_OTG_H_BLANK_START_END), v = R(OTG1_OTG_V_BLANK_START_END);
	if ((((h & 0x7fff) - (h >> 16 & 0x7fff)) != (view & 0x3fff) || ((v & 0x7fff) - (v >> 16 & 0x7fff)) != (view >> 16 & 0x3fff)) && !M(TWO_ANY_SIZE))
		return ("size");	/* no scaling in the model */
	if (cez_pipe_row(k) < 4 * (view & 0x3fff))
		return ("pitch");
	if ((R(HUBP1_DCSURF_SURFACE_CONFIG) & 0x7f) != 8)
		return ("format");
	if (k->dcn.inuse < k->dcn.base)
		return ("no-address");
	if (k->dcn.inuse - k->dcn.base + (uint64_t)cez_pipe_row(k) * (view >> 16 & 0x3fff) > CEZ_VRAM && !M(TWO_BEYOND))
		return ("beyond-memory");	/* made larger after the address */
	return (NULL);
}

/* clock and timing generator after a change: whoever changed something has brought the pipe up to now before */
void
cez_two_settle(struct cez *c)
{
	struct cez *k = cez_second(c);
	uint64_t hz = clock_now(c);
	int on = (R(OTG1_OTG_CONTROL) & 1) && ((R(OTG1_OTG_CLOCK_CONTROL) & 1) || M(TWO_NO_OTG_CLOCK)) && hz != 0 && timing_ok(c);

	if (on != k->two.on || (on && hz != k->two.hz))
		cez_pipe_clock(k, on, hz);
}

void
cez_two_start(struct cez *c)
{
	struct cez *k = cez_second(c);
	uint32_t reg;

	k->op = c->op;
	k->ctx = c->ctx;
	k->vram = c->vram;
	k->fb_pa = c->fb_pa;
	k->main = c;
	k->gone = c->gone;
	if (c->dcn.set[P_PANEL] != 0)	/* the real chip's firmware leaves them with power */
		c->r[DCN_DOMAIN2_PG_CONFIG] = c->r[DCN_DOMAIN3_PG_CONFIG] = GATE;
	for (reg = 0; reg < NREG; reg++)
		if (twin(reg))
			k->r[twin(reg)] = c->r[reg];
	k->two.on = k->two.locked = 0;
	k->two.hz = 0;
	cez_pipe_new(k, c->dcn.base);
}

int
cez_two_read(struct cez *c, uint32_t reg, uint32_t *v)
{
	struct cez *k = cez_second(c);
	uint32_t t = twin(reg);

	if (k == NULL)
		return (0);
	k->gone = c->gone;
	switch (reg) {
	case DCN_DOMAIN2_PG_STATUS:
	case DCN_DOMAIN3_PG_STATUS:	/* 0x10000000 is what the real chip shows with power; without: the DESIRED bit off [A] */
		*v = off(c, reg - 1) ? PG_OFF : PG_ON;
		return (1);
	case DCN_OPP_PIPE1_OPP_PIPE_CONTROL:
		*v = (c->r[reg] & ~2u) | (c->r[reg] & 1) << 1;
		return (1);
	case DCN_ODM1_OPTC_INPUT_CLOCK_CONTROL:
		*v = (c->r[reg] & ~4u) | (c->r[reg] & 2) << 1;
		return (1);
	case DCN_MPCC1_MPCC_STATUS:
		*v = (R(MPCC1_MPCC_TOP_SEL) & 15) == 1 && (R(MPCC1_MPCC_OPP_ID) & 15) == 1 ? 2 : (R(MPCC1_MPCC_OPP_ID) & 15) == 15 ? 5 : 1;
		return (1);
	case DCN_OTG1_OTG_CLOCK_CONTROL:
		*v = (k->r[t] & ~0x10100u) | (k->r[t] & 1) << 8 | (uint32_t)k->two.on << 16;
		return (1);
	case DCN_OTG1_OTG_MASTER_UPDATE_LOCK:
		*v = (k->r[t] & ~0x100u) | (k->r[t] & 1) << 8;
		return (1);
	}
	if ((is_hubp(reg) && off(c, DCN_DOMAIN2_PG_CONFIG)) || (is_dpp(reg) && off(c, DCN_DOMAIN3_PG_CONFIG))) {
		*v = 0;		/* [A] */
		return (1);
	}
	if (t == 0)
		return (0);
	*v = cez_dcn_read(k, t);
	return (1);
}

static int
refuse(struct cez *c, uint32_t reg, uint32_t v, const char *why)
{
	cez_err(c, "%s = %#x: %s", cez_reg_name(reg), v, why);
	return (0);
}

static int
power(struct cez *c, uint32_t reg, uint32_t v)
{
	struct cez *k = cez_second(c);
	int had = !off(c, reg), hubp = reg == DCN_DOMAIN2_PG_CONFIG;
	uint32_t i;

	if (v & ~(GATE | 1u))
		return (refuse(c, reg, v, "bits the register does not have"));
	if (!(R(DC_IP_REQUEST_CNTL) & 1) && !M(TWO_NO_REQUEST))
		return (refuse(c, reg, v, "power switched without DC_IP_REQUEST_CNTL"));
	if (had && (v & (GATE | 1)) == GATE && cez_two_missing(c) == NULL && !M(TWO_CUT_WHILE_LIT))
		return (refuse(c, reg, v, "power taken from a pipe that is drawing"));
	c->r[reg] = v;
	if (had == !off(c, reg) || M(TWO_KEEPS))
		return (1);
	/* what was written before is gone [A] */
	for (i = 0; i < NREG; i++)
		if (hubp ? is_hubp(i) : is_dpp(i))
			*at(c, i) = 0;
	if (hubp) {
		k->r[DCN_HUBP0_DCHUBP_CNTL] = 1;
		k->dcn.inuse = k->dcn.earliest = 0;
		k->dcn.pending = k->dcn.high_fresh = 0;
		cez_pipe_forget(k);
	}
	return (1);
}

static int
hubp_write(struct cez *c, uint32_t reg, uint32_t v)
{
	struct cez *k = cez_second(c);
	uint32_t t = twin(reg);

	if (off(c, DCN_DOMAIN2_PG_CONFIG) && !M(TWO_UNPOWERED))
		return (refuse(c, reg, v, "pipe 1's HUBP has no power"));
	switch (reg) {
	case DCN_HUBP1_DCHUBP_CNTL:
		if (v & 1u << 31)
			k->r[t] &= ~(uint32_t)UF_STATUS;
		k->r[t] = (k->r[t] & UF_STATUS) | (v & ~(1u << 31 | UF_STATUS | HUBP_STATUS));
		return (1);
	case DCN_HUBPREQ1_DCSURF_SURFACE_PITCH:
		if ((v & 0x3fff) < 63)
			return (refuse(c, reg, v, "rows of less than 64 pixels"));
		break;
	case DCN_HUBPREQ1_DCSURF_PRIMARY_SURFACE_ADDRESS:
		if (cez_pipe_row(k) == 0 || (R(HUBP1_DCSURF_PRI_VIEWPORT_DIMENSION) >> 16 & 0x3fff) == 0)
			return (refuse(c, reg, v, "an address before the pitch and the size of the picture"));
		return (cez_pipe_write(k, t, v));
	case DCN_HUBPREQ1_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH:
	case DCN_HUBPREQ1_DCSURF_FLIP_CONTROL:
	case DCN_HUBPREQ1_DCSURF_SURFACE_FLIP_INTERRUPT:
	case DCN_HUBPREQ1_DCSURF_SURFACE_CONTROL:
	case DCN_HUBPREQ1_VMID_SETTINGS_0:
	case DCN_HUBPREQ1_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH_C:
	case DCN_HUBPREQ1_DCSURF_PRIMARY_META_SURFACE_ADDRESS_C:
	case DCN_HUBPREQ1_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH:
	case DCN_HUBPREQ1_DCSURF_PRIMARY_META_SURFACE_ADDRESS:
	case DCN_HUBPREQ1_DCSURF_SECONDARY_META_SURFACE_ADDRESS_HIGH:
	case DCN_HUBPREQ1_DCSURF_SECONDARY_META_SURFACE_ADDRESS:
	case DCN_HUBPREQ1_DCSURF_SECONDARY_SURFACE_ADDRESS_HIGH:
	case DCN_HUBPREQ1_DCSURF_SECONDARY_SURFACE_ADDRESS:
	case DCN_HUBPREQ1_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH_C:
	case DCN_HUBPREQ1_DCSURF_PRIMARY_SURFACE_ADDRESS_C:
		return (cez_pipe_write(k, t, v));
	case DCN_HUBPREQ1_DCSURF_SURFACE_INUSE:
	case DCN_HUBPREQ1_DCSURF_SURFACE_INUSE_HIGH:
	case DCN_HUBPREQ1_DCSURF_SURFACE_EARLIEST_INUSE:
	case DCN_HUBPREQ1_DCSURF_SURFACE_EARLIEST_INUSE_HIGH:
	case DCN_HUBPRET1_HUBPRET_READ_LINE_VALUE:
		return (refuse(c, reg, v, "the register can only be read"));
	case DCN_CURSOR0_1_CURSOR_CONTROL:
		if (v & 1)
			return (refuse(c, reg, v, "the model has no cursor"));
		break;
	}
	k->r[t] = v;
	return (1);
}

static int
otg_write(struct cez *c, uint32_t reg, uint32_t v)
{
	struct cez *k = cez_second(c);
	uint32_t t = twin(reg);

	switch (reg) {
	case DCN_OTG1_OTG_GLOBAL_SYNC_STATUS:
	case DCN_OTG1_OTG_CRC_CNTL:
	case DCN_OTG1_OTG_CRC0_WINDOWA_X_CONTROL:
	case DCN_OTG1_OTG_CRC0_WINDOWA_Y_CONTROL:
	case DCN_OTG1_OTG_CRC0_WINDOWB_X_CONTROL:
	case DCN_OTG1_OTG_CRC0_WINDOWB_Y_CONTROL:
		return (cez_pipe_write(k, t, v));
	case DCN_OTG1_OTG_STATUS:
	case DCN_OTG1_OTG_STATUS_POSITION:
	case DCN_OTG1_OTG_STATUS_HV_COUNT:
	case DCN_OTG1_OTG_STATUS_VF_COUNT:
	case DCN_OTG1_OTG_STATUS_FRAME_COUNT:
	case DCN_OTG1_OTG_NOM_VERT_POSITION:
	case DCN_OTG1_OTG_CRC0_DATA_RG:
	case DCN_OTG1_OTG_CRC0_DATA_B:
		return (refuse(c, reg, v, "the register can only be read"));
	case DCN_OTG1_OTG_H_TOTAL:
	case DCN_OTG1_OTG_V_TOTAL:
	case DCN_OTG1_OTG_H_BLANK_START_END:
	case DCN_OTG1_OTG_V_BLANK_START_END:
	case DCN_OTG1_OTG_H_SYNC_A:
	case DCN_OTG1_OTG_V_SYNC_A:
		if (k->two.on && v != k->r[t] && !M(TWO_TIMING_LIVE))
			return (refuse(c, reg, v, "another timing while the timing generator runs"));
		break;
	case DCN_OTG1_OTG_MASTER_UPDATE_LOCK:
		k->r[t] = v & 1;
		k->two.locked = (v & 1) && !M(TWO_NO_LOCK);
		cez_pipe_rearm(k);
		return (1);
	case DCN_OTG1_OTG_BLANK_CONTROL:
		v &= ~1u;	/* the state */
		break;
	case DCN_OTG1_OTG_CONTROL:
		v &= ~0x10000u;
		break;
	}
	k->r[t] = v;
	if (reg == DCN_OTG1_OTG_VSTARTUP_PARAM || reg == DCN_OTG1_OTG_VUPDATE_PARAM)
		cez_pipe_forget(k);
	return (1);
}

/* 1 taken, 0 refused (complained about), -1 not pipe 1's */
int
cez_two_write(struct cez *c, uint32_t reg, uint32_t v)
{
	struct cez *k = cez_second(c);
	int ok = 1;

	if (k == NULL)
		return (-1);
	cez_pipe_advance(k);
	if (is_hubp(reg))
		ok = hubp_write(c, reg, v);
	else if (is_otg(reg))
		ok = otg_write(c, reg, v);
	else if (is_dpp(reg)) {
		if (off(c, DCN_DOMAIN3_PG_CONFIG) && !M(TWO_UNPOWERED))
			return (refuse(c, reg, v, "pipe 1's DPP has no power"));
		*at(c, reg) = v;
	} else if (reg == DCN_DOMAIN2_PG_CONFIG || reg == DCN_DOMAIN3_PG_CONFIG)
		ok = power(c, reg, v);
	else if (reg == DCN_DC_IP_REQUEST_CNTL) {
		if (v & ~1u)
			return (refuse(c, reg, v, "bits the register does not have"));
		c->r[reg] = v;
	} else if (reg == DCN_DPPCLK_DTO_CTRL) {
		if ((v ^ c->r[reg]) & ~0x30u)
			return (refuse(c, reg, v, "changes the clock of another pipe"));
		c->r[reg] = v;
	} else if (reg == DCN_MPCC1_MPCC_STATUS)
		return (refuse(c, reg, v, "the register can only be read"));
	else if (in(reg, DCN_OTG1_PIXEL_RATE_CNTL, DCN_OTG1_PHYPLL_PIXEL_RATE_CNTL) || in(reg, DCN_MPCC1_MPCC_TOP_SEL, DCN_MPCC1_MPCC_TOP_SEL + DCN_MPCC1_MPCC_TOP_SEL - DCN_MPCC0_MPCC_TOP_SEL - 1) ||
	    in(reg, DCN_MPC_OUT1_MUX, DCN_MPC_OUT1_MUX + DCN_MPC_OUT1_MUX - DCN_MPC_OUT0_MUX - 1) || in(reg, DCN_FMT1_FMT_CLAMP_COMPONENT_R, DCN_DPG1_DPG_OFFSET_SEGMENT) || in(reg, DCN_ODM1_OPTC_INPUT_GLOBAL_CONTROL, DCN_ODM1_OPTC_INPUT_SPARE_REGISTER) || in(reg, DCN_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A, DCN_DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_D) ||
	    reg == DCN_DPPCLK1_DTO_PARAM || reg == DCN_VTG1_CONTROL || reg == DCN_OPPBUF1_OPPBUF_CONTROL || reg == DCN_OPP_PIPE1_OPP_PIPE_CONTROL || reg == DCN_CUR_VUPDATE_LOCK_SET1)
		*at(c, reg) = v;
	else
		return (-1);
	cez_two_settle(c);
	return (ok);
}

void
cez_two_text(struct cez *c, char *buf, unsigned int len)
{
	struct cez *k = cez_second(c);
	const char *why = cez_two_missing(c);
	struct cez_panel o;

	k->gone = c->gone;
	cez_panel(k, &o);
	why = cez_two_missing(c);
	snprintf(buf, len, " pipe1=%s%s vram1=%#x size1=%ux%u frames1=%u flips1=%u latched1=%u pending1=%d torn1=%u unchecked1=%u irqs1=%u noirq1=%u", why ? "dark:" : "lit", why ? why : "", o.offset, o.width, o.height,
	    o.frames, o.flips, o.latched, o.pending, o.torn, o.unchecked, k->dcn.irq_sent, k->dcn.irq_lost);
}
