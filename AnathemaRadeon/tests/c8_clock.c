/* SPDX-License-Identifier: MIT */
/* A synthetic DAL mailbox and fixed timing. Number every request on a good
 * path, then fail each of those requests in turn. No hardware access. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "../c8_dp_clock.h"

enum { DC = 0x34c0, RESPONSE = 0x16274, PARAM = 0x16273, MESSAGE = 0x1628a };
static struct card {
	uint32_t response, arg;
	unsigned sent, writes, elapsed, fail_at, state;
	int hang, wrong_fw, timing, second, missing, busy, slow, no_status, gone_after;
} card;

static uint32_t read_reg(void *context, uint32_t reg)
{
	struct card *c = context;
	switch (reg) {
	case RESPONSE: return c->response;
	case PARAM: return c->arg;
	case DC + 0x1b41: return c->missing ? ~0u : 0x10001;
	case DC + 0x1bc1: return c->second ? 0x10001 : 0;
	case DC + 0x5f3: return c->busy ? 1 : 0;
	case DC + 0x210c: return 0x10001;
	case DC + 0x20b1: return 0x30000100;
	case DC + 0x1f2c: return c->gone_after && c->sent >= (unsigned)c->gone_after ? 0 : 2;
	case DC + 0x214f: return c->timing ? 0 : 0x0a0005a0;
	case DC + 0x214c: return 0x0aa005c9;
	case 0x141: return 241500000;
	case 0x142: return 716666667;
	case 0x16e37: return 43;
	case 0x16e6f: return 24;
	case 0x16e72: case 0x16e6c: case 0x16e69: return c->slow ? 96 : 64;
	default: return 0;
	}
}

static void write_reg(void *context, uint32_t reg, uint32_t val)
{
	struct card *c = context;
	static const unsigned clocks[] = { 11, 9, 8 };
	c->writes++;
	if (c->state == 0) {
		assert(reg == RESPONSE && val == 0 && c->response == 1);
		c->response=0; c->state=1;
	} else if (c->state == 1) {
		assert(reg == PARAM);
		c->arg=val; c->state=2;
	} else {
		assert(reg == MESSAGE);
		unsigned n=c->sent++;
		c->state=0;
		if (n == 0) {
			assert(val == 2 && !c->arg);
			c->arg = c->wrong_fw ? 0x4e8701 : 0x4e8700;
		} else if (n < 10) {
			static const unsigned idx[] = { 255, 0, 1 };
			static const unsigned reply[] = { 2, 100, 900 };
			assert(val == 11 && c->arg == ((clocks[(n-1)/3]<<16) | idx[(n-1)%3]));
			c->arg=reply[(n-1)%3];
		} else if (n == 10) {
			assert(val == 14 && c->arg == 1);
		} else if (c->no_status && n >= 12) {
			assert(val == 21 && !c->arg);
		} else if (n & 1) {
			assert(n < 17 && val == 9 && c->arg == ((clocks[(n-11)/2]<<16) | 260));
			c->arg=260;
		} else {
			assert(val == 21 && !c->arg);
			c->arg=15;
		}
		c->response = c->sent == c->fail_at ? (c->hang ? 0 : 0xff) : 1;
	}
}
static void delay(uint32_t us) { card.elapsed+=us; assert(card.elapsed<=50000); }
static int run(struct card config)
{
	card=config;
	struct c8_dp_result r={0};
	const struct c8_dp_io io={&card,read_reg,write_reg,delay};
	int status=c8_dp_clocks(&io,&r);
	assert(card.writes==card.sent*3 && !card.state);
	if (status==0) assert(r.wanted==260 && r.actual[2]==260 && r.after[1]==268750);
	return status;
}
int main(void)
{
	assert(run((struct card){.response=1})==0 && card.sent==17);
	for (unsigned n=1;n<=17;n++) {
		assert(run((struct card){.response=1,.fail_at=n})<0 && card.sent==n && card.elapsed==0);
		assert(run((struct card){.response=1,.fail_at=n,.hang=1})<0 && card.sent==n && card.elapsed==50000);
	}
	assert(run((struct card){0})==-2 && !card.sent);
	assert(run((struct card){.response=1,.wrong_fw=1})==-2 && card.sent==1);
	assert(run((struct card){.response=1,.timing=1})==-1 && !card.sent);
	assert(run((struct card){.response=1,.second=1})==-1 && !card.sent);
	assert(run((struct card){.response=1,.busy=1})==-1 && !card.sent);
	assert(run((struct card){.response=1,.missing=1})==-1 && !card.sent);
	assert(run((struct card){.response=1,.gone_after=10})==-4 && card.sent==10);
	assert(run((struct card){.response=1,.gone_after=11})==-5 && card.sent==11);
	assert(run((struct card){.response=1,.no_status=1})==-7 && card.sent==512 && card.elapsed==50000);
	assert(run((struct card){.response=1,.slow=1})==-8 && card.sent==17);
	puts("C8 display clocks: 17 replies, each rejection and timeout, link loss and slow clocks ok");
}
