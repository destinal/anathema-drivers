/* SPDX-License-Identifier: MIT */
/*
 * A video BIOS with the tables HDMI needs, invented like the one of cez_vbios.c, which it extends: the command tables SetPixelClock 1.7,
 * DIG1TransmitterControl 1.6 and DIGxEncoderControl 1.5 for pipe 1, DIG1 and PHY B, and the list of connectors. Parameters: atomfirmware.h; the
 * instructions: atom.c. No vendor's table was looked at: what these ones do to the PHY is what cez_dig.c wants [A]. The panel's calls do nothing, it
 * is lit already. A parameter they have no case for goes to a register the model complains about.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "cez_regs.h"

enum { TABLE = 0x4c, IMAGE = TABLE + 28, SIZE = 4096, CMDS = 0x200, DATA = 0x300, CODE = 0x700, OBJECTS = 0xe00, PINS = 0xe80, LIST_PINS = 12, LIST_OBJECTS = 22 };
enum { REG = 0, PS = 1, WS = 2, IMM = 5 };				/* an operand */
enum { DWORD = 0, BYTE = 4 };						/* + n: byte n */
enum { MOVE = 1, SHIFT_LEFT = 19, MUL = 31, DIV = 37, ADD = 43, SUB = 49, COMPARE = 60, TEST = 74, MASK = 92, SHR = 115 };	/* + REG, PS or WS */
enum { ALWAYS = 67, EQUAL = 68, BELOW = 69, ABOVE = 70, NOT_ABOVE = 71, NOT_EQUAL = 73, DELAY_US = 81, END = 91 };
enum { QUOTIENT = 0x40, REMAINDER = 0x41 };
#define PHY(n) DPCS_RDPCSTX1_RDPCSTX_##n
#define REFCLK (1 << 19)

static uint8_t t[IMAGE + SIZE];
static unsigned int at, table, number;

static void b8(uint32_t v) { t[IMAGE + at++] = (uint8_t)v; }
static void b16(uint32_t v) { b8(v), b8(v >> 8); }
static void b32(uint32_t v) { b16(v), b16(v >> 16); }
static void set16(unsigned int o, uint32_t v) { t[IMAGE + o] = (uint8_t)v, t[IMAGE + o + 1] = (uint8_t)(v >> 8); }

static void
begin(unsigned int n, unsigned int rev, unsigned int params)
{
	table = at, number = n;
	set16(CMDS + 4 + 2 * n, at);
	b16(0), b8(1), b8(rev), b8(4), b8(params);	/* 4 numbers of its own */
}

static void
end(void)
{
	b8(END);
	set16(table, at - table);
}

/* registers */
static void set(uint32_t reg, uint32_t v) { b8(MOVE + REG), b8(IMM), b16(reg), b32(v); }
static void change(uint32_t reg, uint32_t keep, uint32_t v) { b8(MASK + REG), b8(IMM), b16(reg), b32(keep), b32(v); }
static void from(uint32_t reg, uint32_t ws) { b8(MOVE + REG), b8(WS), b16(reg), b8(ws); }
/* the table's own numbers */
static void op(int what, uint32_t ws, uint32_t v) { b8((uint32_t)what + WS), b8(IMM), b8(ws), b32(v); }
static void copy(uint32_t ws, int from_, uint32_t n) { b8(MOVE + WS), b8((uint32_t)from_), b8(ws), b8(n); }
static void left(uint32_t ws, uint32_t n) { b8(SHIFT_LEFT + WS), b8(DWORD), b8(ws), b8(n); }
static void right(uint32_t ws, uint32_t n) { b8(SHR + WS), b8(IMM), b8(ws), b32(n); }
static void plus(uint32_t ws, uint32_t other) { b8(ADD + WS), b8(WS), b8(ws), b8(other); }
/* parameter byte n against v */
static void byte_is(uint32_t n, uint32_t v) { b8(COMPARE + PS), b8(IMM | BYTE << 3 | (n & 3) << 6), b8(n / 4), b8(v); }
static unsigned int jump(int when) { b8((uint32_t)when), b16(0); return (at - 2); }	/* the place where the target goes */
static void here(unsigned int j) { set16(j, at - table); }
static void back(int when, unsigned int to) { b8((uint32_t)when), b16(to - table); }

static void
complain(uint32_t n)
{
	op(MOVE, 3, number << 24 | n << 16);
	b8(MOVE + WS), b8(PS | (BYTE + (n & 3)) << 3), b8(3), b8(n / 4);
	from(PHY(SPARE), 3);
	b8(END);
}

static void
must_be(uint32_t n, uint32_t v)
{
	unsigned int ok;

	byte_is(n, v);
	ok = jump(EQUAL);
	complain(n);
	here(ok);
}

static void
hdmi_or_dvi(uint32_t n)
{
	unsigned int dvi, ok;

	byte_is(n, 2);
	dvi = jump(EQUAL);
	byte_is(n, 3);
	ok = jump(EQUAL);
	complain(n);
	here(dvi), here(ok);
}

/* wait until the bits are there, a millisecond at most; what is missing then the driver has to notice */
static void
wait_for(uint32_t reg, uint32_t bits)
{
	unsigned int loop, ok;

	op(MOVE, 2, 100);
	loop = at;
	b8(TEST + REG), b8(IMM), b16(reg), b32(bits);
	ok = jump(NOT_EQUAL);
	b8(DELAY_US), b8(10);
	op(SUB, 2, 1);
	op(COMPARE, 2, 0);
	back(ABOVE, loop);
	here(ok);
}

/* set_pixel_clock_parameter_v1_7: clock in 100 Hz, PLL, encoder object, mode, -, pipe */
static void
pixel_clock(void)
{
	unsigned int panel, more, loop, fits, off;

	begin(12, 7, 16);
	byte_is(8, 0);
	panel = jump(NOT_EQUAL);
	byte_is(4, 21);
	more = jump(EQUAL);
	b8(END);			/* pipe 0 and not PHY B: the panel's */
	here(more);
	here(panel);
	must_be(8, 1);
	must_be(4, 21);			/* ATOM_COMBOPHY_PLL1 */
	hdmi_or_dvi(6);
	copy(0, PS, 0);
	set(PHY(PHY_CNTL6), REFCLK);
	op(COMPARE, 0, 0);
	off = jump(EQUAL);		/* no clock: the PLL stays off */
	op(COMPARE, 0, 6000000);
	fits = jump(NOT_ABOVE);
	complain(0);
	here(fits);
	/* 48 MHz x X / 10 / 2^d, X = multiplier / 2 + 16 + fraction: 65536 X = clock x 512 / 375 x 2^d; the smallest d that brings X to 16 */
	op(MOVE, 1, 0);
	left(0, 9);
	loop = at;
	op(COMPARE, 0, 375u << 20);
	fits = jump(ABOVE);
	left(0, 1);
	op(ADD, 1, 1 << 4);
	op(COMPARE, 1, 7 << 4);
	back(BELOW, loop);
	here(fits);
	from(PHY(PHY_CNTL12), 1);
	op(DIV, 0, 375);
	from(PHY(PHY_CNTL10), REMAINDER);
	copy(0, WS, QUOTIENT);
	op(SUB, 0, 1 << 20);
	copy(1, WS, 0);
	right(1, 15);
	left(1, 4);
	from(PHY(PHY_CNTL11), 1);
	left(0, 17);			/* the fraction below a half, in the upper word */
	right(0, 1);
	op(ADD, 0, 375);
	from(PHY(PHY_CNTL7), 0);
	set(PHY(CLOCK_CNTL), 1);
	set(PHY(PHY_CNTL0), 0x100);
	change(PHY(CNTL), 0x7fffffff, 0);
	set(PHY(PHY_CNTL6), REFCLK | 0x4444);
	wait_for(PHY(PHY_CNTL12), 0x80);
	change(DCN_PHYPLLB_PIXCLK_RESYNC_CNTL, ~0u, 0x100);
	set(DCN_OTG1_PIXEL_RATE_CNTL, 0);
	set(DCN_OTG1_PHYPLL_PIXEL_RATE_CNTL, 1);
	here(off);
	end();
}

/* dig_transmitter_control_parameters_v1_6: PHY, action, mode, lanes; clock in 10 kHz; pin, front ends */
static void
transmitter(void)
{
	unsigned int mine, on, on2, off, off2;

	begin(76, 6, 16);
	byte_is(0, 0);
	mine = jump(NOT_EQUAL);
	b8(END);			/* the panel's PHY */
	here(mine);
	must_be(0, 1);
	byte_is(1, 1);
	on = jump(EQUAL);
	byte_is(1, 9);
	on2 = jump(EQUAL);
	byte_is(1, 0);
	off = jump(EQUAL);
	byte_is(1, 8);
	off2 = jump(EQUAL);
	b8(END);			/* the other actions have nothing to do here */
	here(on), here(on2);
	hdmi_or_dvi(2);
	must_be(3, 4);
	must_be(8, 2);			/* HPD1 is the second pin */
	must_be(9, 2);			/* DIG1 */
	set(PHY(PHY_CNTL3), 0x0c0c0c0c);
	set(PHY(PHY_CNTL3), 0x1c1c1c1c);
	wait_for(PHY(PHY_CNTL3), 0x20);
	wait_for(PHY(PHY_CNTL3), 0x2000);
	wait_for(PHY(PHY_CNTL3), 0x200000);
	wait_for(PHY(PHY_CNTL3), 0x20000000);
	set(PHY(PHY_CNTL3), 0x0c0c0c0c);
	set(PHY(CNTL), 0x3f000);
	change(DCN_DIG1_DIG_BE_CNTL, 0x8fffffff, 1 << 28);
	set(DCN_DIG1_DIG_BE_EN_CNTL, 1);
	b8(END);
	here(off), here(off2);
	set(DCN_DIG1_DIG_BE_EN_CNTL, 0);
	set(PHY(CNTL), 0);
	set(PHY(PHY_CNTL3), 0x03030303);
	end();
}

/* dig_encoder_stream_setup_parameters_v1_5: encoder, action, mode, lanes */
static void
encoder(void)
{
	unsigned int mine, setup;

	begin(4, 5, 12);
	byte_is(0, 0);
	mine = jump(NOT_EQUAL);
	b8(END);
	here(mine);
	must_be(0, 1);
	byte_is(1, 15);
	setup = jump(EQUAL);
	b8(END);
	here(setup);
	hdmi_or_dvi(2);
	change(DCN_DIG1_DIG_FE_CNTL, ~(1u << 10), 0);	/* the driver writes the rest itself */
	end();
}

static void
path(uint32_t connector, uint32_t records, uint32_t enc, uint32_t tag)
{
	b16(connector), b16(records), b16(enc), b16(0), b16(0), b16(0), b16(tag), b16(0);
}

static void
records(uint32_t i2c, uint32_t pin)
{
	b8(1), b8(4), b8(i2c), b8(0);
	b8(2), b8(4), b8(pin), b8(1);
	b8(255), b8(2);
}

static void
pin(uint32_t reg, uint32_t shift, uint32_t id)
{
	b32(reg), b8(shift), b8(shift), b8(id), b8(0);
}

const void *cez_vfct(uint32_t *len);
const void *cez_vfct_hdmi(uint32_t *len);

const void *
cez_vfct_hdmi(uint32_t *len)
{
	const void *old = cez_vfct(len);
	uint8_t sum = 0;
	unsigned int i;

	memcpy(t, old, sizeof(t));
	at = CODE;
	pixel_clock();
	transmitter();
	encoder();
	if (at > OBJECTS)
		abort();

	/* the panel (eDP, UNIPHY A, pin 1) and the socket (HDMI, UNIPHY B, pin 2); a pin's place is data_a_reg_index, bit */
	at = OBJECTS;
	b16(8 + 2 * 16 + 2 * 10), b8(1), b8(4), b16(0x000a), b8(2), b8(0);
	path(0x3114, 40, 0x211e, 0x0002);
	path(0x310c, 50, 0x221e, 0x0008);
	records(0x90, 1);
	records(0x91, 2);
	at = PINS;
	b16(4 + 4 * 8), b8(2), b8(1);
	pin(DCN_DC_GPIO_HPD_A, 0, 1);
	pin(DCN_DC_GPIO_HPD_A, 8, 2);
	pin(DCN_DC_GPIO_DDC1_A, 0, 0x90);
	pin(DCN_DC_GPIO_DDC2_A, 0, 0x91);
	set16(DATA + 4 + 2 * LIST_PINS, PINS);
	set16(DATA + 4 + 2 * LIST_OBJECTS, OBJECTS);
	/* the image's own sum, for whoever checks it */
	t[IMAGE + SIZE - 1] = 0;
	for (i = 0; i < SIZE; i++)
		sum = (uint8_t)(sum + t[IMAGE + i]);
	t[IMAGE + SIZE - 1] = (uint8_t)-sum;
	return (t);
}
