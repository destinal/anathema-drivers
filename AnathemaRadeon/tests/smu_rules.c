/* SPDX-License-Identifier: MIT */
/* host test of xkpi_smu_rules.h: clang -o smu_rules smu_rules.c && ./smu_rules */
#include <stdio.h>
#include "../xkpi_smu_rules.h"

static int bad;
#define T(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); bad++; } } while (0)

/* a controller that answers everything with 1 and counts; the driver's side as smu_cmn.c does it */
static unsigned int MSG = 0x16282, ARG = 0x16292, RESP = 0x1629a;
static struct xkpi_smu_box box;
static const struct xkpi_smu_rule *rules;
static unsigned int resp = 1, arg, got[256], lines;

static void
wr(unsigned int reg, unsigned int v)
{
	int first;
	int ok = xkpi_smu_write(&box, rules, reg, v, &first);

	lines += first;
	if (!ok)
		return;
	if (reg == RESP) resp = v;
	if (reg == ARG) arg = v;
	if (reg == MSG) { got[v & 0xff]++; resp = 1; }
}
static unsigned int
rd(unsigned int reg)
{
	unsigned int v;

	return (xkpi_smu_read(&box, reg, &v) ? v : reg == RESP ? resp : arg);
}
static int
send(unsigned int msg)
{
	if (rd(RESP) == 0)	/* the one before is not finished */
		return (-1);
	wr(RESP, 0);
	wr(ARG, 7);
	wr(MSG, msg);
	return (rd(RESP) == 1 ? 0 : -1);
}

static void
check_messages(const unsigned char *permitted, unsigned int count)
{
	for (unsigned int i = 0; i < 256; i++) {
		unsigned n, allowed = 0;
		for (n = 0; n < count; ++n)
			allowed |= permitted[n] == i;
		got[i] = 0;
		T(send(i) == 0 && got[i] == allowed);
		T(!xkpi_smu_allowed(rules, i | 0x10000));
	}
	T(send(2) == 0 && got[2] == 2);
}

int
main(void)
{
	/* what must never arrive, on both generations: clocks, limits, voltage, profiles, tables in, resets, GFXOFF, clock gating */
	static const unsigned char no[] = { 0x07, 0x0f, 0x10, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x1d, 0x1e, 0x1f, 0x20, 0x21, 0x22,
	    0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x2e, 0x2f, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x3e, 0x3f };
	unsigned int g, i;

	T(xkpi_smu_allowed(0, 0x31));	/* no list: no filter */
	for (g = 0; g < 2; g++) {
		box = (struct xkpi_smu_box){ MSG, RESP };
		rules = g ? xkpi_smu10_rules : xkpi_smu12_rules;
		lines = 0;
		for (i = 0; i < 256; i++)
			got[i] = 0;
		for (i = 0; i < sizeof(no); i++) {
			T(send(no[i]) == 0);		/* the driver sees success */
			T(send(no[i]) == 0);
			T(got[no[i]] == 0);		/* the controller sees nothing */
			T(send(0x02) == 0 && got[2] == i + 1);	/* and the next real one goes through */
		}
		T(lines == sizeof(no));			/* logged once each */
		for (i = 0; rules[i].msg != 0; i++)
			T(send(rules[i].msg) == 0 && got[rules[i].msg] != 0 && rules[i].why[0]);
	}
	T(!xkpi_smu_allowed(xkpi_smu12_rules, 0x3d) && xkpi_smu_allowed(xkpi_smu10_rules, 0x3d));
	T(!xkpi_smu_allowed(xkpi_smu12_rules, 0x10031));	/* only the whole value counts */
	T(!xkpi_smu_allowed(xkpi_smu12_rules, 0));
	/* Check the whole command space, including upload, tuning and reset. */
	static const unsigned char navi[] = {1,2,3,12,13,14,15,18,29,30,31,39,41,51};
	box = (struct xkpi_smu_box){ MSG, RESP };
	rules = xkpi_navi31_rules;
	check_messages(navi, sizeof(navi));

	/* MP1 13.0.5 at a nonzero segment base, with a different mailbox and message ABI. */
	static const unsigned char granite[] = {1,2,4,11,12,13,15,16,23,25};
	box = (struct xkpi_smu_box){0};
	xkpi_granite_mailbox(&box, 0x1000);
	MSG = 0xeaf142;
	RESP = 0xeaf261;
	ARG = 0xeaf262;
	T(box.msg_reg == MSG && box.resp_reg == RESP && box.arg_reg == ARG);
	rules = xkpi_granite_rules;
	check_messages(granite, sizeof(granite));
	printf("smu rules: %s\n", bad ? "FAILED" : "ok");
	return (bad != 0);
}
