/* SPDX-License-Identifier: MIT */
/* Host tests of btv.c: a strict made-up chip, a made-up service that dies of an answer it did not ask for (as the real one does),
 * and time that passes only when told to. Usage: test_btv [ROUNDS [SEED]] */
#include "btv.h"
#include "btv_table.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma clang diagnostic ignored "-Wmissing-field-initializers"

static unsigned long checks;
static unsigned long long seed0;
static const char *test = "";
#define CHECK(x) do { checks++; if (!(x)) { fprintf(stderr, "%s:%d: %s: %s (seed %llu, %llu ms)\n", __FILE__, __LINE__, test, #x, seed0, (unsigned long long)now); abort(); } } while (0)
static uint64_t now, rng = 1;
static uint32_t rnd(uint32_t n) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return n ? (uint32_t)(rng >> 20) % n : 0; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static int hexd(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }
static uint32_t hex(const char *s, uint8_t *b) { uint32_t n = 0; for (; s[0] && s[1]; s += 2) b[n++] = (uint8_t)(hexd(s[0]) << 4 | hexd(s[1])); return n; }

/* ---- a chip ---- */
struct chip {
	bool strict;            /* no scanning, advertising or connecting with a random address nobody set */
	bool mute, no_credit, twice, there;
	uint8_t bd[6], ver[8];
	uint8_t longer;         /* that much too much in every answer */
	uint8_t pages;          /* the last page of its features, 0: 2 */
	bool single;            /* no advertising beside a search or a call */
	bool boast;             /* it can do everything there is or will be */
	bool ar3012;            /* a real one of Bluetooth 4.0: what it said about itself on 2026-12-31, and it refuses what it did not list */
	uint32_t unknown;       /* commands it refused for that */
	uint16_t sick_op; uint8_t sick;                 /* what it does wrong with this command, see t_insists() */
	uint8_t fault;          /* to LE Set Random Address: 1 refuses it, 2 says nothing (until it is reset) */
	uint8_t lacks;          /* 1: the command for a voice link; else the bit of its features less 1 that is missing */
	uint16_t big;           /* the length of its buffers, 0: the usual */
	uint32_t refusals, cmds, resets, own, rough, confirms;  /* rough: resets in the middle of a search */
	uint8_t own_seen[6];
	/* what an HCI Reset forgets */
	uint8_t addr[6]; bool addr_set;
	uint8_t val[0x400][64], set[0x400];     /* last parameters of the plain settings; index: hash of the opcode */
	uint8_t accept[16][7], naccept, resolve[8][40], nresolve;
	struct { bool params, addr, on; uint8_t own, data[32]; uint32_t ndata; } adv[4];
	uint8_t legacy, extended, scan, xscan, advert, inquiry;
	struct { bool on, le, sco; uint8_t addr[6]; } link[8];
	uint8_t le_pending, page_pending, page[6];
	uint8_t keys[8][22], nkeys;
};
struct msg { struct msg *next; uint64_t at; int to, kind; uint32_t n; uint8_t b[]; };     /* to: 0 host, 1 chip, 2 btv from the chip */
static struct msg *queue;
static void put(int to, int kind, const uint8_t *b, size_t n, uint32_t delay)
{
	struct msg *m = malloc(sizeof *m + n), **p = &queue;
	m->at = now + delay; m->to = to; m->kind = kind; m->n = (uint32_t)n;
	if (n) memcpy(m->b, b, n);
	while (*p && (*p)->at <= m->at) p = &(*p)->next;
	m->next = *p; *p = m;
}
static void forget(int to) { for (struct msg **p = &queue; *p;) if ((*p)->to == to) { struct msg *m = *p; *p = m->next; free(m); } else p = &(*p)->next; }

static struct chip chip;
static uint8_t voice[258]; static uint32_t nvoice, voices; static bool loop;      /* the last sound packet to the chip, how many; the other end sends it back */
static struct btv v;
static bool direct;             /* without btv, to show what goes wrong then */
static void chip_says(struct chip *c, const uint8_t *e, uint32_t n)
{
	if (c != &chip || c->mute) return;
	put(direct ? 0 : 2, BTV_EVENT, e, n, 1);
}
static uint32_t slot(uint16_t op) { return (op >> 10) * 128 + (op & 127) & 0x3ff; }
static const struct { uint16_t op; const char *ret; } consts[] = {
	{ 0x1002, "00f3ffef03ceffe3ff3f3fff1ffe0fe86efff783fffc000418e3f7ffff7f3f0000fef0fb7ffeffff07c0a3ff1f9a01030000000000000000000000000000000000" },
	{ 0x1003, "00fffe8ffedbff1b87" }, { 0x2003, "00ff3900f322400000" }, { 0x2060, "001b0014fd030c" }, { 0x202f, "004a00520140004801" },
	{ 0x201c, "00ffffffffff030000" }, { 0x200f, "0010" }, { 0x1005, "00ff03ff0a000a00" }, { 0x2007, "00f6" }, { 0x2002, "001b0014" }, { 0x202a, "0008" },
	{ 0x203a, "007206" }, { 0x203b, "0004" }, { 0x0c38, "0004" }, { 0x0c58, "0008" }, { 0x100b, "00020203" },
};
enum { WELL, UNKNOWN, UNLISTED, DISALLOWED, FAILS, SHORT, SHORT1, ONLY_BEGUN, STATUS_REFUSES, SILENT_ONCE, SILENT, SICKS };
static void complete(struct chip *c, uint16_t op, const uint8_t *r, uint32_t n)
{
	uint8_t e[257] = { 0x0e, (uint8_t)(3 + n), c->no_credit ? 0 : 1, (uint8_t)op, (uint8_t)(op >> 8) };
	memcpy(e + 5, r, n);
	if (c->longer && n + c->longer < 250) { n += c->longer; e[1] = (uint8_t)(3 + n); }
	chip_says(c, e, 5 + n);
	if (c->twice) chip_says(c, e, 5 + n);
}
static void complete1(struct chip *c, uint16_t op, uint8_t st) { complete(c, op, &st, 1); }
static void status(struct chip *c, uint16_t op, uint8_t st)
{
	uint8_t e[6] = { 0x0f, 4, st, c->no_credit ? 0 : 1, (uint8_t)op, (uint8_t)(op >> 8) };
	chip_says(c, e, 6);
	if (c->twice) chip_says(c, e, 6);
}
static void chip_reset(struct chip *c)
{
	struct chip k = *c;
	memset(c, 0, sizeof *c);
	c->strict = k.strict; c->mute = k.mute; c->no_credit = k.no_credit; c->twice = k.twice; c->there = k.there; c->boast = k.boast; c->ar3012 = k.ar3012; c->unknown = k.unknown; c->single = k.single; c->longer = k.longer; c->sick_op = k.sick_op; c->sick = k.sick; c->pages = k.pages; c->big = k.big; c->lacks = k.lacks;
	memcpy(c->bd, k.bd, 6); memcpy(c->ver, k.ver, 8);
	c->refusals = k.refusals; c->cmds = k.cmds; c->rough = k.rough; c->confirms = k.confirms; c->resets = k.resets; c->own = k.own; memcpy(c->own_seen, k.own_seen, 6);
}
static void chip_new(struct chip *c, bool strict, uint8_t id)
{
	static const uint8_t ver[8] = { 0x0c, 0x30, 0x30, 0x0c, 0x02, 0x00, 0x30, 0x30 };
	memset(c, 0, sizeof *c);
	c->strict = strict; c->there = true;
	for (int i = 0; i < 6; i++) c->bd[i] = (uint8_t)(id + i);
	memcpy(c->ver, ver, 8);
}
static void link_up(struct chip *c, int i, bool le, const uint8_t *addr)
{
	c->link[i].on = true; c->link[i].le = le; c->link[i].sco = false; memcpy(c->link[i].addr, addr, 6);
	if (le) { uint8_t e[21] = { 0x3e, 19, 1, 0, (uint8_t)(0x40 + i), 0, 0, 1 }; memcpy(e + 8, addr, 6); chip_says(c, e, 21); }
	else { uint8_t e[13] = { 3, 11, 0, (uint8_t)(0x40 + i), 0 }; memcpy(e + 5, addr, 6); e[11] = 1; chip_says(c, e, 13); }
}
static int link_of(const struct chip *c, const uint8_t *h) { unsigned x = le16(h); return x >= 0x40 && x < 0x48 && c->link[x - 0x40].on ? (int)x - 0x40 : -1; }

static void chip_cmd(struct chip *c, const uint8_t *b, uint32_t n)
{
	uint16_t op = le16(b);
	const uint8_t *p = b + 3;
	uint8_t r[256] = { 0 }, k = b[2];
	bool all;
	c->cmds++;
	CHECK(n >= 3 && n == 3u + b[2]);
	c->confirms += op == 0x042c;
	if (c->ar3012) {
		static const struct { uint16_t op; const char *ret; } says[] = {
			{ 0x1001, "000602010645000100" }, { 0x1003, "00fffe0dfed87f7b87" }, { 0x2003, "000100000000000000" },
			{ 0x1002, "00bffffb03ceffefff3fffff9ff30fe8fe3cf78fff0c00000001ffffff7f0000000000000000000000000000000000000000000000000000000000000000000000" },
		};
		for (unsigned i = 0; i < 4; i++) if (says[i].op == op) { n = hex(says[i].ret, r); complete(c, op, r, n); return; }
		hex(says[3].ret, r);
		for (unsigned i = 0; i < sizeof cmds / sizeof *cmds; i++) if (cmds[i].op == op && cmds[i].bit && !(r[1 + cmds[i].bit / 10] >> cmds[i].bit % 10 & 1)) { c->unknown++; complete1(c, op, 0x01); return; }
		memset(r, 0, sizeof r);
	}
	if (c->sick && op == c->sick_op)
		switch (c->sick) {
		case SILENT_ONCE: c->sick = 0; return;
		case SILENT: return;
		case UNKNOWN: case UNLISTED: complete1(c, op, 0x01); return;
		case DISALLOWED: complete1(c, op, 0x0c); return;
		case FAILS: complete1(c, op, 0x1f); return;
		case SHORT: complete(c, op, r, 0); return;
		case SHORT1: complete1(c, op, 0); return;
		case ONLY_BEGUN: status(c, op, 0); return;
		case STATUS_REFUSES: status(c, op, 0x01); return;
		}
	if (c->sick == UNLISTED && op == 0x1002) {
		hex(consts[0].ret, r);
		for (unsigned i = 0; i < sizeof cmds / sizeof *cmds; i++) if (cmds[i].op == c->sick_op && cmds[i].bit) r[1 + cmds[i].bit / 10] &= (uint8_t)~(1 << cmds[i].bit % 10);
		complete(c, op, r, 65); return;
	}
	if (op >> 10 == 8 && op != 0x2003) {            /* the two generations of commands do not mix until the next reset */
		bool x = op >= 0x2036 && op <= 0x2045, l = (op >= 0x2006 && op <= 0x200e);
		if ((x && c->legacy) || (l && c->extended)) { if (op == 0x200d || op == 0x2043) status(c, op, 0x0c); else complete1(c, op, 0x0c); return; }
		c->extended |= x; c->legacy |= l;
	}
	if (c->boast && (op == 0x1002 || op == 0x2003)) { memset(r + 1, 0xff, 64); complete(c, op, r, op == 0x1002 ? 65 : 9); return; }
	for (unsigned i = 0; i < sizeof consts / sizeof *consts; i++)
		if (consts[i].op == op && c->big && (op == 0x1005 || op == 0x2002 || op == 0x2060)) { n = hex(consts[i].ret, r); r[1] = (uint8_t)c->big; r[2] = (uint8_t)(c->big >> 8); complete(c, op, r, n); return; }
		else if (consts[i].op == op) { n = hex(consts[i].ret, r); if (op == 0x1002 && c->lacks == 1) r[17] &= (uint8_t)~8; if (op == 0x1003 && c->lacks > 1) r[1 + (c->lacks - 1) / 8] &= (uint8_t)~(1 << (c->lacks - 1) % 8); complete(c, op, r, n); return; }
	switch (op) {
	case 0x0c03: c->rough += c->scan; chip_reset(c); c->resets++; complete1(c, op, 0); return;
	case 0x1001: memcpy(r + 1, c->ver, 8); complete(c, op, r, 9); return;
	case 0x1009: memcpy(r + 1, c->bd, 6); complete(c, op, r, 7); return;
	case 0x1004: r[1] = p[0]; r[2] = c->pages ? c->pages : 2; if (p[0] > r[2]) r[0] = 0x12; else r[3] = (uint8_t)(p[0] + 1); complete(c, op, r, 11); return;
	case 0x0c2c: case 0x0c49: complete1(c, op, 0x01); return;
	case 0x2005:
		if (c->fault == 1) { complete1(c, op, 0x01); return; }
		if (c->fault == 2) return;
		if (c->scan || c->advert || c->le_pending) { complete1(c, op, 0x0c); return; }
		memcpy(c->addr, p, 6); c->addr_set = true; c->own++; memcpy(c->own_seen, p, 6); complete1(c, op, 0); return;
	case 0x200b: if (c->scan) { complete1(c, op, 0x0c); return; } break;
	case 0x2006: if (c->advert) { complete1(c, op, 0x0c); return; } break;
	case 0x200c:
		if (c->single && p[0] && c->advert) { complete1(c, op, 0x0c); return; }
		if (p[0] && c->strict && c->val[slot(0x200b)][5] & 1 && !c->addr_set) { c->refusals++; complete1(c, op, 0x12); return; }
		c->scan = p[0]; complete1(c, op, 0); return;
	case 0x200a:
		if (c->single && p[0] && (c->scan || c->le_pending)) { complete1(c, op, 0x0c); return; }
		if (p[0] && c->strict && c->val[slot(0x2006)][5] & 1 && !c->addr_set) { c->refusals++; complete1(c, op, 0x12); return; }
		c->advert = p[0]; complete1(c, op, 0); return;
	case 0x2042:
		if (p[0] && c->strict && c->val[slot(0x2041)][0] & 1 && !c->addr_set) { c->refusals++; complete1(c, op, 0x12); return; }
		c->xscan = p[0]; complete1(c, op, 0); return;
	case 0x2036: if (p[0] > 3) { r[0] = 0x07; complete(c, op, r, 2); return; }
		c->adv[p[0]].params = true; c->adv[p[0]].own = p[10]; complete(c, op, r, 2); return;
	case 0x2035: if (p[0] > 3 || !c->adv[p[0]].params) { complete1(c, op, 0x42); return; }
		CHECK(p[6] >> 6 == 0); c->adv[p[0]].addr = true; complete1(c, op, 0); return;
	case 0x2037: if (p[0] > 3 || !c->adv[p[0]].params) { complete1(c, op, 0x42); return; }
		if (p[1] & 1) c->adv[p[0]].ndata = 0;
		for (int i = 0; p[1] < 4 && i < p[3]; i++) c->adv[p[0]].data[c->adv[p[0]].ndata++ % 32] ^= p[4 + i];
		if (p[1] == 1 || p[1] == 3) { memset(c->adv[p[0]].data, 0, 32); memcpy(c->adv[p[0]].data, p + 4, p[3] < 32 ? p[3] : 32); }
		complete1(c, op, 0); return;
	case 0x2039:
		for (int i = 0; i < p[1]; i++) {
			const uint8_t *h = p + 2 + 4 * i;
			if (*h > 3 || !c->adv[*h].params) { complete1(c, op, 0x42); return; }
			if (p[0] && c->strict && c->adv[*h].own & 1 && !c->adv[*h].addr) { c->refusals++; complete1(c, op, 0x12); return; }
		}
		if (!p[0] && !p[1]) for (int i = 0; i < 4; i++) c->adv[i].on = false;
		for (int i = 0; i < p[1]; i++) c->adv[p[2 + 4 * i]].on = p[0];
		complete1(c, op, 0); return;
	case 0x203c: if (p[0] > 3 || !c->adv[p[0]].params) { complete1(c, op, 0x42); return; }
		if (c->adv[p[0]].on) { complete1(c, op, 0x0c); return; }
		memset(&c->adv[p[0]], 0, sizeof c->adv[0]); complete1(c, op, 0); return;
	case 0x203d: for (int i = 0; i < 4; i++) if (c->adv[i].on) { complete1(c, op, 0x0c); return; }
		memset(c->adv, 0, sizeof c->adv); complete1(c, op, 0); return;
	case 0x2010: c->naccept = 0; memset(c->accept, 0, sizeof c->accept); complete1(c, op, 0); return;
	case 0x2011: case 0x2012:
		for (int i = 0; i < c->naccept; i++) if (!memcmp(c->accept[i], p, 7)) {
			memmove(c->accept[i], c->accept[i + 1], (15u - i) * 7); memset(c->accept[15], 0, 7); c->naccept--;
		}
		if (op == 0x2011) { if (c->naccept == 16) { complete1(c, op, 0x07); return; } memcpy(c->accept[c->naccept++], p, 7); }
		complete1(c, op, 0); return;
	case 0x2029: c->nresolve = 0; memset(c->resolve, 0, sizeof c->resolve); complete1(c, op, 0); return;
	case 0x204e:
		for (int i = 0; i < c->nresolve; i++) if (!memcmp(c->resolve[i], p, 7)) { c->resolve[i][39] = p[7]; complete1(c, op, 0); return; }
		complete1(c, op, 2); return;
	case 0x2027: case 0x2028: all = false;
		for (int i = 0; i < c->nresolve; i++) if (!memcmp(c->resolve[i], p, 7)) {
			if (op == 0x2027) { complete1(c, op, 0x12); return; }
			memmove(c->resolve[i], c->resolve[i + 1], (7u - i) * 40); memset(c->resolve[7], 0, 40); c->nresolve--; all = true;
		}
		if (op == 0x2028) { complete1(c, op, all ? 0 : 2); return; }
		if (c->nresolve == 8) { complete1(c, op, 0x07); return; }
		memcpy(c->resolve[c->nresolve++], p, 39); complete1(c, op, 0); return;
	case 0x0401: if (c->inquiry) { status(c, op, 0x0c); return; } c->inquiry = p[3]; status(c, op, 0); return;
	case 0x0402: complete1(c, op, c->inquiry ? 0 : 0x0c); c->inquiry = 0; return;
	case 0x0428: status(c, op, 0); return;
	case 0x0405: if (c->page_pending) { status(c, op, 0x0c); return; } c->page_pending = 1; memcpy(c->page, p, 6); status(c, op, 0); return;
	case 0x200d: if (c->le_pending || (c->single && c->advert)) { status(c, op, 0x0c); return; }
		if (c->strict && p[12] & 1 && !c->addr_set) { c->refusals++; status(c, op, 0x12); return; }
		c->le_pending = 1; status(c, op, 0); return;
	case 0x200e: complete1(c, op, c->le_pending ? 0 : 0x0c);
		if (c->le_pending) { uint8_t e[21] = { 0x3e, 19, 1, 2 }; c->le_pending = 0; chip_says(c, e, 21); }
		return;
	case 0x0406: { int i = link_of(c, p); status(c, op, i < 0 ? 2 : 0);
		if (i >= 0) { uint8_t e[6] = { 5, 4, 0, p[0], p[1], 0x16 }; c->link[i].on = false; chip_says(c, e, 6); }
		return; }
	case 0x0411: case 0x0413: case 0x041b: case 0x041d: status(c, op, link_of(c, p) < 0 ? 2 : 0); return;
	case 0x0809: r[0] = link_of(c, p) < 0 ? 2 : 0; memcpy(r + 1, p, 2); complete(c, op, r, 4); return;
	case 0x080d: case 0x0c37: r[0] = link_of(c, p) < 0 ? 2 : 0; memcpy(r + 1, p, 2); complete(c, op, r, 3); return;
	}
	const struct cmd *t = NULL;
	for (unsigned i = 0; i < sizeof cmds / sizeof *cmds; i++) if (cmds[i].op == op) t = &cmds[i];
	CHECK(t && op >> 10 != 0x3f);           /* a maker's own or an unknown command never reaches a chip */
	switch (op) {
	case 0x0404: memset(c->val[slot(0x0403)], 0, 64); break;
	case 0x0c05: if (!p[0]) { memset(c->val[slot(op)], 0, 64); complete1(c, op, 0); return; } break;
	case 0x0c11: for (int i = 0; i < p[0] && c->nkeys < 8; i++) memcpy(c->keys[c->nkeys++], p + 1 + 22 * i, 22);
		r[1] = p[0]; complete(c, op, r, 2); return;
	case 0x0c12: for (int i = 0; i < c->nkeys;) if (p[6] || !memcmp(c->keys[i], p, 6)) { memmove(c->keys[i], c->keys[i + 1], (7u - (unsigned)i) * 22); memset(c->keys[7], 0, 22); c->nkeys--; r[1]++; } else i++;
		complete(c, op, r, 3); return;
	case 0x2037 ... 0x2040: case 0x2047 ... 0x2049: case 0x205c ... 0x207f: complete1(c, op, 0); return;    /* more than one of each: not compared */
	}
	if (t->kind == STATUS) { status(c, op, 0x02); return; }
	if (t->kind == SET) {
		memset(c->val[slot(op)], 0, 64);
		if (!(t->flags & LAST) || p[0]) memcpy(c->val[slot(op)], p, k < 64 ? k : 64);
		complete1(c, op, 0);
		c->set[slot(op)] = 1;
		return;
	}
	if (t->kind == HANDLE && link_of(c, p) < 0) r[0] = 2;
	memcpy(r + 1, p, t->echo);
	if (t->kind == READ) {
		if (c->set[slot(t->from)]) memcpy(r + 1, c->val[slot(t->from)], 64);
		else if (t->def) memcpy(r + 1, t->def, t->rlen & VAR ? 4 : t->rlen - 1u);
	}
	complete(c, op, r, t->rlen & VAR ? 5 : t->rlen);
}

/* do two chips have the same state, but for the address we made up? */
static void same(const struct chip *a, const struct chip *b)
{
	static uint8_t zero[64];
	for (int i = 0; i < 0x400; i++) {
		if (memcmp(a->val[i], b->val[i], 64)) fprintf(stderr, "setting %03x differs: %d %d\n", i, a->set[i], b->set[i]);
		CHECK(!memcmp(a->val[i], b->val[i], 64));
		CHECK(a->set[i] == b->set[i] || !memcmp(a->val[i], zero, 64));
	}
	CHECK(a->naccept == b->naccept && a->nresolve == b->nresolve);
	CHECK(a->nkeys == b->nkeys && !memcmp(a->keys, b->keys, sizeof a->keys));
	CHECK(!memcmp(a->accept, b->accept, sizeof a->accept) && !memcmp(a->resolve, b->resolve, sizeof a->resolve));
	CHECK(a->scan == b->scan && a->xscan == b->xscan && a->advert == b->advert && a->le_pending == b->le_pending);
	CHECK(a->addr_set ? b->addr_set && !memcmp(a->addr, b->addr, 6) : !b->addr_set || b->addr[5] >> 6 == 0);
	for (int i = 0; i < 4; i++)
		CHECK(a->adv[i].params == b->adv[i].params && a->adv[i].on == b->adv[i].on && a->adv[i].own == b->adv[i].own &&
		    a->adv[i].ndata == b->adv[i].ndata && !memcmp(a->adv[i].data, b->adv[i].data, 32) && (a->adv[i].addr || !b->adv[i].addr || b->adv[i].own & 1));
}

/* ---- the service ---- */
static struct {
	bool dead;                      /* it was told something it did not ask for, or a refusal it cannot take */
	uint16_t waits, then;           /* for the answer to this, and to one it sent without waiting */
	uint64_t since, slowest;
	uint8_t ev[257]; uint32_t nev;  /* the last answer */
	uint8_t st;
	uint32_t answers, count[256], le[256], hwerr;
	uint8_t last[257];              /* the last event that is no answer */
	bool link[0x1000];
	uint32_t acl, sco, nacl; uint8_t data[4200];
} svc;
static void svc_event(const uint8_t *e, uint32_t n)
{
	CHECK(n >= 2 && n == 2u + e[1]);
	if (e[0] == 0x0e || e[0] == 0x0f) {
		uint16_t op = le16(e + (e[0] == 0x0e ? 3 : 4));
		if (!direct) CHECK(e[0] == 0x0e ? e[2] == 1 && n >= 6 : e[3] == 1 && n == 6);
		if (!svc.waits || op != svc.waits) { svc.dead = true; return; }
		if (e[0] == 0x0e && !direct)    /* the length has to be the described one, also with an error (btv_table.h, held against the description by check_table.py) */
			for (unsigned i = 0; i < sizeof cmds / sizeof *cmds; i++)
				if (cmds[i].op == op) CHECK(cmds[i].kind != STATUS && (cmds[i].rlen & VAR ? n - 5 >= (cmds[i].rlen & 255u) : n - 5 == cmds[i].rlen));
		svc.st = e[0] == 0x0e ? e[5] : e[2];
		memcpy(svc.ev, e, n); svc.nev = n; svc.waits = svc.then; svc.then = 0; svc.answers++;
		if (now - svc.since > svc.slowest) svc.slowest = now - svc.since;
		if (op == 0x200c && svc.st == 0x12) svc.dead = true;
		if (op == 0x0c03) memset(svc.link, 0, sizeof svc.link);
		return;
	}
	svc.count[e[0]]++;
	if (e[0] == 0x3e) svc.le[e[2]]++;
	if (e[0] == 0x10) svc.hwerr++;
	if ((e[0] == 0x03 || e[0] == 0x2c) && !e[2]) { CHECK(!svc.link[le16(e + 3)]); svc.link[le16(e + 3)] = true; }
	if (e[0] == 0x3e && (e[2] == 1 || e[2] == 0x0a) && !e[3]) { CHECK(!svc.link[le16(e + 4)]); svc.link[le16(e + 4)] = true; }
	if (e[0] == 0x05 && !e[2]) { CHECK(svc.link[le16(e + 3)]); svc.link[le16(e + 3)] = false; }
	CHECK(e[0] != 0xff);
	memcpy(svc.last, e, n);
}

/* ---- between them ---- */
static uint32_t restarts, to_chips, notes[32];
static bool in_btv, reviving = true; static uint64_t back_at;
static void o_host(void *x, int kind, const uint8_t *b, size_t n) { CHECK(x == &v && in_btv && v.open); put(0, kind, b, n, 0); }
static void o_chip(void *x, int kind, const uint8_t *b, size_t n) { CHECK(x == &v && in_btv); put(1, kind, b, n, 1); }
static void o_restart(void *x) { CHECK(x == &v && in_btv); restarts++; if (reviving) back_at = now + 50; }
static void o_random(void *x, uint8_t *b, size_t n) { CHECK(x == &v); while (n--) *b++ = (uint8_t)rnd(256); }
static uint32_t last_setting;
static void o_note(void *x, int code, uint32_t val) { if (code == BTV_N_SETTING) last_setting = val; CHECK(x == &v && code > 0 && code < 32); notes[code]++; }
static struct btv_voice last; static uint32_t overs;
static void o_over(void *x, const struct btv_voice *o) { CHECK(x == &v && in_btv); last = *o; overs++; }
static const struct btv_ops ops = { o_host, o_chip, o_restart, o_random, o_note, o_over };
#define BTV(call) do { in_btv = true; call; in_btv = false; next_tick = now; } while (0)
static uint64_t next_tick;
static uint16_t vendor = 0x8087;

static void (*watch)(const uint8_t *b, uint32_t n);      /* sees what goes to a chip */
static void deliver(struct msg *m)
{
	if (m->to == 0) {
		if (m->kind == BTV_EVENT) svc_event(m->b, m->n);
		else {
			uint32_t h = le16(m->b) & 0xfff;
			CHECK(svc.link[h]);
			CHECK(m->n == (m->kind == BTV_ACL ? 4u + le16(m->b + 2) : 3u + m->b[2]));
			*(m->kind == BTV_ACL ? &svc.acl : &svc.sco) += 1; memcpy(svc.data, m->b, m->n); svc.nacl = m->n;
		}
	} else if (m->to == 1) {
		to_chips++;
		if (m->kind == BTV_SCO) { voices++; CHECK(m->n <= sizeof voice); memcpy(voice, m->b, nvoice = m->n); if (loop) put(2, BTV_SCO, m->b, m->n, 1); }
		if (watch) watch(m->b, m->n);
		if (!chip.there) return;
		if (m->kind == BTV_COMMAND) { chip_cmd(&chip, m->b, m->n); return; }
	} else
		BTV(btv_chip(&v, m->kind, m->b, m->n, now));
}
static void run(uint32_t ms)
{
	uint64_t end = now + ms;
	for (;;) {
		uint64_t t = end;
		if (queue && queue->at < t) t = queue->at;
		if (!direct && next_tick < t) t = next_tick;
		if (back_at && back_at < t) t = back_at;
		if (t > now) now = t;
		if (queue && queue->at <= now) { struct msg *m = queue; queue = m->next; deliver(m); free(m); continue; }
		if (back_at && back_at <= now) {
			back_at = 0; forget(1); forget(2); chip_reset(&chip); chip.mute = false;
			BTV(btv_chip_lost(&v, now)); BTV(btv_chip_ready(&v, vendor, 0x25, now));
			continue;
		}
		if (!direct && next_tick <= now) {
			in_btv = true; uint32_t w = btv_tick(&v, now); in_btv = false;
			CHECK(w); next_tick = w == 0xffffffff ? ~0ull : now + w;
			continue;
		}
		if (now >= end) return;
	}
}
static void say(const uint8_t *b, uint32_t n)
{
	CHECK(!svc.waits);
	svc.waits = le16(b); svc.since = now; svc.st = 0xff;
	if (direct) put(1, BTV_COMMAND, b, n, 1); else BTV(btv_host(&v, BTV_COMMAND, b, n, now));
}
/* sends, waits for the answer, returns its status */
static uint8_t cmd(uint16_t op, const char *params)
{
	uint8_t b[258] = { (uint8_t)op, (uint8_t)(op >> 8) };
	b[2] = (uint8_t)hex(params, b + 3);
	if (op == 0x0c13) b[2] = 248;
	if (op == 0x0c52) b[2] = 241;
	say(b, 3u + b[2]);
	for (int i = 0; svc.waits && !svc.dead && i < 4200; i++) run(1);
	CHECK(!svc.waits || svc.dead);
	return svc.st;
}
static uint32_t bit_of(uint16_t op) { for (unsigned i = 0; i < sizeof cmds / sizeof *cmds; i++) if (cmds[i].op == op) return cmds[i].bit; return 0; }
static void begin(const char *name, bool strict)
{
	test = name; now = 1000 + rnd(100000); next_tick = 0; back_at = 0;
	forget(0); forget(1); forget(2);
	memset(&svc, 0, sizeof svc); memset(notes, 0, sizeof notes); restarts = 0; reviving = true; vendor = 0x8087;
	chip_new(&chip, strict, 0x10);
	memset(&v, 0x5a, sizeof v); btv_init(&v, &ops, &v);
	CHECK(!btv_known(&v));
}
static void plug(void) { chip.there = true; chip_reset(&chip); BTV(btv_chip_ready(&v, vendor, 0x25, now)); }
static void pull(void) { chip.there = false; forget(1); forget(2); BTV(btv_chip_lost(&v, now)); }
static void open_up(void) { plug(); run(500); CHECK(btv_known(&v)); BTV(btv_host_open(&v, now)); }

/* what the real service was seen to send at its start, and the statuses it got */
static const struct { uint16_t op; const char *p; uint8_t st; } start[] = {
	{ 0x0c03, "" }, { 0x1001, "" }, { 0x1002, "" }, { 0x1009, "" }, { 0x1003, "" }, { 0x1004, "02" }, { 0x2003, "" }, { 0x0c01, "ffffffffffffff3f" },
	{ 0x0c63, "0000000000000000" }, { 0x2001, "1f00000000000000" }, { 0x0c56, "01" }, { 0x0c6d, "0101" }, { 0x2060, "" }, { 0x202f, "" },
	{ 0x2031, "000202" }, { 0x2024, "fb004808" }, { 0x201c, "" }, { 0x200f, "" }, { 0x1005, "" }, { 0x2074, "2001", 0x11 }, { 0x2074, "2601" },
	{ 0x207d, "0100230006000000800c" }, { 0x0c33, "0304ff01000100" }, { 0x0c31, "00" }, { 0x2074, "2f01", 0x11 }, { 0x0c7a, "01" }, { 0x080f, "0500" },
	{ 0x0c16, "a01f" }, { 0x0c18, "0020" }, { 0x0c1c, "00081200" }, { 0x0c1e, "00081200" }, { 0x0c26, "6000" }, { 0x0c2c, "00", 1 }, { 0x0c2f, "00" },
	{ 0x0c43, "01" }, { 0x0c45, "02" }, { 0x0c47, "01" }, { 0x0c49, "01", 1 }, { 0x0c13, "4d6163" }, { 0x0c52, "0104094d6163" }, { 0x0c24, "040100" },
	{ 0xfd3c, "ff3900f322400000", 1 }, { 0x0c24, "040138" }, { 0x2007, "" }, { 0x200b, "00e00130000100" }, { 0x200c, "0101" },
};
static void service_start(void)
{
	for (unsigned i = 0; i < sizeof start / sizeof *start; i++) {
		if (direct && start[i].op == 0xfd3c) continue;
		uint8_t st = cmd(start[i].op, start[i].p);
		if (svc.dead) return;
		if (direct) continue;
		if (st != start[i].st) fprintf(stderr, "%04x: status %02x\n", start[i].op, st);
		CHECK(st == start[i].st);
	}
}

/* ---- the tests ---- */
#define is(a, b) do { uint8_t x_ = (a); if (x_ != (b)) { fprintf(stderr, "%02x, not %02x\n", x_, (b)); CHECK(!#a); } } while (0)
/* Apple's service holds back a command whose bit is missing in the answer to 1002, and with any of these its start ends there, reason 108,
 * for good (OBSERVED.md 3c; the real AR3012 in run v3 of bt-our-pcs: nothing after 0c56, which is where 0c6d belongs) */
static void t_lists(void)
{
	static const uint16_t must[] = { 0x0c01, 0x0c13, 0x0c24, 0x0c31, 0x0c33, 0x0c52, 0x0c56, 0x0c63, 0x0c6d, 0x1003, 0x1004, 0x1005, 0x2001, 0x2003, 0x200b, 0x200c, 0x200f, 0x201c };
	static const struct { uint16_t op; const char *p; } sets[] = { { 0x0c01, "ffffffffffffff3f" }, { 0x0c13, "4d6163" }, { 0x0c24, "040100" }, { 0x0c31, "00" },
		{ 0x0c33, "0304ff01000100" }, { 0x0c52, "0104094d6163" }, { 0x0c56, "01" }, { 0x0c63, "0000000000000000" }, { 0x0c6d, "0101" }, { 0x2001, "1f00000000000000" } };
#define LISTED(o) (svc.ev[6 + bit_of(o) / 10] >> bit_of(o) % 10 & 1)
	begin("a real AR3012: older than two commands the service must have", true); chip.ar3012 = true; open_up(); is(cmd(0x1001, ""), 0); CHECK(svc.ev[6] == 0x06);
	for (int there = 1; there >= 0; there--) {
		if (!there) pull();
		is(cmd(0x1002, ""), 0);
		for (unsigned i = 0; i < sizeof must / sizeof *must; i++) { if (!LISTED(must[i])) fprintf(stderr, "%04x is not announced\n", must[i]); CHECK(LISTED(must[i])); }
		CHECK(!LISTED(0x2031) && !LISTED(0x2060) && !LISTED(0x0c7a) && !LISTED(0x2036));    /* the service lives without them: the truth */
		chip.unknown = 0;
		for (unsigned i = 0; i < sizeof sets / sizeof *sets; i++) is(cmd(sets[i].op, sets[i].p), 0);
		CHECK(!chip.unknown);
	}
	plug(); run(2000); CHECK(!chip.unknown && btv_known(&v)); is(cmd(0x0c6d, "0101"), 0); CHECK(!chip.unknown && !svc.dead);      /* nor afterwards, when the settings come again */
	for (unsigned i = 0; i < sizeof sets / sizeof *sets; i++) {
		begin("one of the settings is missing", true); chip.sick_op = sets[i].op; chip.sick = UNLISTED; open_up();
		is(cmd(0x1002, ""), 0); CHECK(LISTED(sets[i].op)); uint32_t was = to_chips; is(cmd(sets[i].op, sets[i].p), 0); CHECK(to_chips == was);
	}
	begin("no LE at all", true); chip.sick_op = 0x0c6d; chip.sick = UNLISTED; chip.lacks = 4 * 8 + 6 + 1; open_up();
	is(cmd(0x1002, ""), 0); CHECK(!LISTED(0x0c6d));
#undef LISTED
}
/* One bad answer to any of these and the service switches Bluetooth off for good, or starts again every 10 s for ever (recorded, bt-virtual/OBSERVED.md 3b).
 * So whatever the chip does with one of them: a good answer, in time; or, when it does not even say what it is, no adapter at all */
static void t_insists(void)
{
	static const uint16_t must[] = { 0x1001, 0x1009, 0x1003, 0x1004, 0x0c01, 0x0c63, 0x2001, 0x0c56, 0x2060, 0x1005, 0x0c33, 0x0c31, 0x0c52, 0x200b, 0x200c, 0x201c, 0x1002, 0x0c03, 0x2003 };
	int bad = 0;
	for (unsigned m = 0; m < sizeof must / sizeof *must; m++) for (int how = 1; how < SICKS; how++) for (int late = 0; late < 2; late++) {
		static char name[60]; snprintf(name, sizeof name, "%04x is wrong, way %d%s", must[m], how, late ? ", later" : "");
		begin(name, true); test = name;
		if (!late) { chip.sick_op = must[m]; chip.sick = (uint8_t)how; }
		plug(); for (int i = 0; i < 60 && !btv_known(&v); i++) run(1000);
		if (!btv_known(&v)) {
			CHECK(!late && how != SILENT_ONCE);
			if (must[m] >> 10 != 4 && must[m] != 0x0c03) { fprintf(stderr, "%s: never there\n", name); bad++; }
			continue;
		}
		chip.sick_op = must[m]; if (late) chip.sick = (uint8_t)how;
		BTV(btv_host_open(&v, now));
		for (int turn = 0; turn < 2; turn++) for (unsigned i = 0; i < sizeof start / sizeof *start; i++) {
			uint8_t st = cmd(start[i].op, start[i].p);
			bool insists = false;
			for (unsigned j = 0; j < sizeof must / sizeof *must; j++) insists |= must[j] == start[i].op && must[j] != 0x2003;
			if (svc.dead || (st && insists)) { fprintf(stderr, "%s: %04x answered %02x\n", name, start[i].op, st); bad++; turn = 2; break; }
		}
		if (svc.slowest >= 8000) { fprintf(stderr, "%s: %d ms\n", name, (int)svc.slowest); bad++; }
		uint32_t r = restarts, h = svc.hwerr; run(600 * 1000);
		if (restarts > r + (must[m] == 0x0c03 ? 16 : 1) || svc.hwerr > h + 1) { fprintf(stderr, "%s: %u restarts, %u errors in 10 min\n", name, restarts - r, svc.hwerr - h); bad++; }
	}
	CHECK(!bad);
	begin("an old chip: features end at page 1, no LE buffers in the newer form", true); chip.pages = 1; chip.sick_op = 0x2060; chip.sick = UNLISTED;
	open_up(); service_start(); CHECK(!svc.dead && chip.scan);
	CHECK(!cmd(0x1004, "02") && svc.ev[6] == 2 && svc.ev[7] == 1 && !svc.ev[8] && !svc.ev[15]);
	CHECK(!cmd(0x2060, "") && svc.ev[6] == 0x1b && svc.ev[8] == 0x14);
}

/* the fault of two of our PCs: scanning with a random address that was never set, which Intel's chips refuse */
static void t_intel(void)
{
	begin("intel, nothing in between", true);
	direct = true; service_start(); direct = false;
	CHECK(svc.dead && chip.refusals == 1);
	begin("a chip that lets it pass, nothing in between", false);
	direct = true; service_start(); direct = false;
	CHECK(!svc.dead && chip.scan);

	static const uint8_t adv[14] = { 0x3e, 12, 2, 1, 0, 0, 1, 2, 3, 4, 5, 6, 0, 0xc0 };
	uint8_t before[6] = { 0 };
	for (int strict = 0; strict < 2; strict++) {
		begin(strict ? "strict chip" : "lenient chip", strict);
		open_up(); CHECK(chip.own == 0 && chip.resets == 2); service_start();
		CHECK(!svc.dead && chip.scan && chip.addr_set && !chip.refusals && chip.own == 1 && chip.resets == 2);
		CHECK(chip.addr[5] >> 6 == 0 && memcmp(chip.addr, chip.bd, 6) && memcmp(chip.addr, before, 6));
		CHECK(!notes[BTV_N_UNASKED] && !svc.hwerr);
		memcpy(before, chip.addr, 6);
		chip_says(&chip, adv, 14); run(10); CHECK(svc.le[2] == 1);              /* what it finds reaches the service */
		/* off and on: no second address before the next reset */
		CHECK(cmd(0x200c, "0001") == 0 && !chip.scan); chip_says(&chip, adv, 14); run(10); CHECK(svc.le[2] == 1);
		CHECK(cmd(0x200c, "0101") == 0 && chip.scan && cmd(0x200c, "0101") == 0 && chip.own == 1);
		service_start(); CHECK(!svc.dead && chip.own == 2 && memcmp(chip.addr, before, 6));
		/* another chip of the same kind: again one, and the search goes on */
		memcpy(before, chip.addr, 6); pull(); run(100); plug(); run(500);
		CHECK(chip.scan && chip.own == 3 && memcmp(chip.addr, before, 6) && !svc.hwerr && !svc.dead);
		/* the service sets one itself: that one counts from then on, also for a chip that comes back */
		CHECK(cmd(0x200c, "0001") == 0 && cmd(0x2005, "0102030405c6") == 0 && cmd(0x200c, "0101") == 0);
		CHECK(chip.addr[0] == 1 && chip.addr[5] == 0xc6);
		uint32_t own = chip.own; pull(); run(100); plug(); run(500);
		CHECK(chip.scan && chip.addr[0] == 1 && chip.addr[5] == 0xc6 && chip.own == own + 1 && !svc.dead && !svc.hwerr);
		CHECK(cmd(0x0c03, "") == 0 && cmd(0x2005, "0102030405c6") == 0 && cmd(0x200b, "00e00130000100") == 0 && cmd(0x200c, "0101") == 0);
		CHECK(chip.addr[5] == 0xc6 && chip.own == own + 2);
		/* the public address is the service's choice: then nothing of ours, and never the other way round */
		CHECK(cmd(0x0c03, "") == 0 && cmd(0x200b, "00e00130000000") == 0 && cmd(0x200c, "0101") == 0 && chip.scan && !chip.addr_set);
		/* it searches so already when something wants a random one: the search stands still for a moment and goes on */
		own = chip.own;
		CHECK(cmd(0x2006, "000800080001000000000000000700") == 0 && cmd(0x200a, "01") == 0);
		CHECK(chip.advert && chip.scan && chip.own == own + 1 && !svc.dead);
		CHECK(cmd(0x0c03, "") == 0 && cmd(0x200b, "00e00130000000") == 0 && cmd(0x200c, "0101") == 0);
		CHECK(cmd(0x200d, "60003000000101020304050601180028000000480000000000") == 0 && chip.le_pending && chip.scan && chip.addr_set);
		pull(); run(100); plug(); run(500); CHECK(chip.le_pending && chip.scan && chip.addr_set && !svc.hwerr);
		/* the newer commands */
		CHECK(cmd(0x0c03, "") == 0 && cmd(0x2041, "0100") == 0x12);    /* too short */
		CHECK(cmd(0x2041, "0100010060003000") == 0 && cmd(0x2042, "010000000000") == 0 && chip.xscan && chip.addr_set);
		for (int s = 0; s < 3; s++) {
			char a[64]; snprintf(a, sizeof a, "%02x1300a00000a0000007%02x00000000000000007f010001%02x00", s, s != 1, s);
			CHECK(cmd(0x2036, a) == 0);
		}
		uint32_t o = notes[BTV_N_OWN_ADDRESS];
		CHECK(cmd(0x2039, "0103000000000100000002000000") == 0 && chip.adv[0].on && chip.adv[1].on && chip.adv[2].on);
		CHECK(notes[BTV_N_OWN_ADDRESS] == o + 2 && !chip.adv[1].addr && chip.adv[2].addr && !svc.dead && !svc.hwerr);
		CHECK(!chip.refusals);
	}
}

/* our own command goes wrong, at the worst place: the service waits for its search */
static void t_own_ages(void)
{
	uint8_t first[6];
	begin("an address for a quarter of an hour", true); open_up(); service_start(); CHECK(chip.own == 1); memcpy(first, chip.own_seen, 6);
	for (int i = 0; i < 80; i++) { run(10000); CHECK(!cmd(0x200c, "0001") && !cmd(0x200b, "00e00130000100") && !cmd(0x200c, "0101")); }
	CHECK(chip.own == 1 && notes[BTV_N_OWN_ADDRESS] == 1);
	for (int i = 0; i < 12; i++) { run(10000); CHECK(!cmd(0x200c, "0001") && !cmd(0x200b, "00e00130000100") && !cmd(0x200c, "0101")); }
	CHECK(chip.own == 2 && memcmp(first, chip.own_seen, 6) && chip.scan && !chip.refusals && !restarts && !svc.dead);
	/* with an advert on the air it has to wait */
	CHECK(!cmd(0x2006, "a000a0000301000000000000000700") && !cmd(0x200a, "01"));
	for (int i = 0; i < 100; i++) { run(10000); CHECK(!cmd(0x200c, "0001") && !cmd(0x200c, "0101") && chip.advert); }
	CHECK(chip.own == 2); CHECK(!cmd(0x200c, "0001") && !cmd(0x200a, "00") && !cmd(0x200a, "01") && chip.own == 3 && chip.advert);
	/* and so for a set */
	CHECK(!cmd(0x0c03, "") && !cmd(0x2036, "000000a00000a000000701" "0000000000000000" "00010001" "0100") && !cmd(0x2039, "010100000000"));
	uint32_t n = notes[BTV_N_OWN_ADDRESS]; run(5000); CHECK(!cmd(0x2039, "0000") && !cmd(0x2039, "010100000000") && notes[BTV_N_OWN_ADDRESS] == n);
	run(1000000); CHECK(!cmd(0x2039, "010100000000") && notes[BTV_N_OWN_ADDRESS] == n && !cmd(0x2039, "0000") && !cmd(0x2039, "010100000000") && notes[BTV_N_OWN_ADDRESS] == n + 1 && !svc.dead);
}

static void t_own_fails(void)
{
	for (int how = 0; how < 6; how++) {
		static const char *names[] = { "address refused", "address never answered", "address answered late", "lost while it is out", "service closes meanwhile", "host resets right after" };
		begin(names[how], true); open_up();
		CHECK(cmd(0x0c03, "") == 0 && cmd(0x200b, "00e00130000100") == 0);
		uint8_t on[] = { 0x0c, 0x20, 2, 1, 1 }, late[] = { 0x0e, 4, 1, 5, 0x20, 0 };
		chip.fault = how == 0 ? 1 : how == 1 || how == 2 ? 2 : 0;
		uint32_t answers = svc.answers;
		say(on, 5); run(1);
		if (how == 0) {                 /* this chip cannot do it. The service would end over it again and again; not searching is the smaller harm. Never the chip's own address */
			run(3000); CHECK(!svc.waits && svc.st == 0 && chip.refusals == 1 && svc.answers == answers + 1 && notes[BTV_N_SETTING] == 2 && !chip.scan);
			CHECK(chip.val[slot(0x200b)][5] == 1);
			chip.fault = 0;         /* it asks again every few seconds: the next time may be better */
			CHECK(!cmd(0x200c, "0001") && !cmd(0x200b, "00e00130000100") && !cmd(0x200c, "0101") && chip.scan && chip.addr_set && !svc.dead && !restarts); continue;
		}
		if (how == 3) { pull(); CHECK(v.state == 0); run(5); plug(); }
		if (how == 4) {
			BTV(btv_host_close(&v, now)); svc.waits = 0; run(100); CHECK(svc.answers == answers && !chip.scan && !chip.addr_set);
			BTV(btv_host_open(&v, now)); service_start(); CHECK(!svc.dead && chip.scan && !chip.refusals); continue;
		}
		if (how == 5) {
			uint8_t reset[] = { 3, 0x0c, 0 };
			BTV(btv_host(&v, BTV_COMMAND, reset, 3, now));          /* two at a time, which the real service does not do */
			run(50); CHECK(svc.answers == answers + 1 && svc.dead); /* our model takes one at a time only */
			CHECK(!chip.scan && !chip.addr_set && !v.qn && !v.own); continue;
		}
		for (int i = 0; svc.waits && i < 2700; i++) run(1);
		CHECK(!svc.waits && svc.st == 0 && svc.answers == answers + 1 && svc.slowest < 2600);
		if (how == 2) { chip.fault = 0; for (int i = 0; i < 20; i++) { put(2, BTV_EVENT, late, 6, 0); run(5); } }
		run(5000);
		CHECK(chip.scan && chip.addr_set && !chip.refusals && !svc.dead && svc.answers == answers + 1);
		CHECK(restarts == (how == 3 ? 0u : 1u));
	}
}

/* the chip stops answering: the service gets its answer all the same, long before its own limit of 10 s, and the chip is started anew */
static void t_silence(void)
{
	begin("silence", true); open_up(); service_start();
	for (int i = 0; i < 2; i++) {
		chip.mute = true;
		CHECK(cmd(i ? 0x0c03 : 0x0c24, i ? "" : "040100") == 0 && svc.slowest <= (i ? 3100 : 2100));
		run(5000); CHECK(restarts == 1u + i && !svc.dead && chip.scan == !i && v.state == 2);
	}
}

/* ---- the reference: a chip that hears everything the service got a yes for, and never goes away ---- */
static struct chip ideal;
static bool following;
static uint8_t tell(uint16_t op, const uint8_t *p, uint32_t n)
{
	uint8_t b[258] = { (uint8_t)op, (uint8_t)(op >> 8), (uint8_t)n };
	memcpy(b + 3, p, n);
	say(b, 3 + n);
	for (int i = 0; svc.waits && !svc.dead && i < 4200; i++) run(1);
	if (svc.waits || svc.dead) fprintf(stderr, "%04x %s\n", op, svc.dead ? "killed the service" : "was never answered");
	CHECK(!svc.waits && !svc.dead);
	if (!svc.st) {
		if (following) chip_cmd(&ideal, b, 3 + n);
		if (op == 0x200e) ideal.le_pending = 0;
	}
	return svc.st;
}
static uint8_t tells(uint16_t op, const char *hexs) { uint8_t p[255]; uint32_t n = hex(hexs, p); return tell(op, p, n); }

/* no chip there: every command there is gets a true answer, and the chip that comes knows everything */
static void t_absent(void)
{
	begin("no chip", true); open_up(); chip_new(&ideal, false, 0x10); following = true;
	tells(0x0c03, ""); pull();
	/* sets are not taken away while they are on, just as a chip refuses it */
	CHECK(tells(0x203d, "") == 0 && tells(0x2036, "000000a00000a000000701" "0000000000000000" "00010001" "0100") == 0 && tells(0x2039, "0101010000" "00") == 0x42);
	CHECK(tells(0x2039, "010100000000") == 0 && tells(0x203c, "00") == 0x0c && tells(0x203d, "") == 0x0c && tells(0x203c, "01") == 0x42);
	CHECK(tells(0x2039, "0000") == 0 && tells(0x203d, "") == 0 && tells(0x2039, "010100000000") == 0x42); tells(0x0c03, "");
	for (unsigned i = 0; i < sizeof start / sizeof *start; i++) {
		uint8_t p[255] = { 0 }; uint32_t n = hex(start[i].p, p);
		if (start[i].op == 0x0c13) n = 248;
		if (start[i].op == 0x0c52) n = 241;
		uint64_t t = now; uint8_t st = tell(start[i].op, p, n);
		CHECK(now - t <= 1);                                    /* at once */
		CHECK(st == (start[i].op == 0x0c2c || start[i].op == 0x0c49 ? 0 : start[i].st));
		if (start[i].op == 0x1009) CHECK(!memcmp(svc.ev + 6, chip.bd, 6));
		if (start[i].op == 0x200f) CHECK(svc.nev == 7 && svc.ev[6] == 0x10);
		if (start[i].op == 0x1004) CHECK(svc.nev == 16 && svc.ev[6] == 2 && svc.ev[7] == 2);
	}
	CHECK(tells(0x0c14, "") == 0 && svc.nev == 254 && !memcmp(svc.ev + 6, "Mac\0", 4));
	CHECK(tells(0x0c23, "") == 0 && svc.nev == 9 && !memcmp(svc.ev + 6, "\4\1\x38", 3));
	CHECK(tells(0x0c39, "") == 0 && svc.nev >= 8 && svc.ev[6] == 1);
	CHECK(tells(0x0c17, "") == 0 && svc.nev == 8 && le16(svc.ev + 6) == 0x2000);
	tells(0x0c03, ""); CHECK(tells(0x0c17, "") == 0 && le16(svc.ev + 6) == 0x2000 && tells(0x0c23, "") == 0 && !svc.ev[6]);
	/* a search ends in time and finds nothing, once; and one that is called off does not end twice */
	uint32_t done1 = svc.count[1];
	uint8_t s1 = tells(0x0401, "338b9e0a00"), s2 = tells(0x0401, "338b9e0a00"); if (s1 || s2 != 0x0c) fprintf(stderr, "inquiry %02x %02x\n", s1, s2);
	CHECK(!s1 && s2 == 0x0c); run(12700); CHECK(svc.count[1] == done1); run(200); CHECK(svc.count[1] == done1 + 1);
	CHECK(tells(0x0401, "338b9e0a00") == 0 && tells(0x0402, "") == 0 && tells(0x0402, "") == 0x0c); run(20000); CHECK(svc.count[1] == done1 + 1);
	/* connections are not reached: page timeout after the time set */
	CHECK(tells(0x0c18, "0020") == 0 && tells(0x0405, "01020304050618cc0100000001") == 0); run(5000); CHECK(!svc.count[3]);
	run(200); CHECK(svc.count[3] == 1 && svc.last[2] == 0x04 && !memcmp(svc.last + 5, "\1\2\3\4\5\6", 6));
	CHECK(tells(0x0405, "01020304050618cc0100000001") == 0 && tells(0x0405, "01020304050618cc0100000001") == 0x0b);
	CHECK(tells(0x0408, "010203040506") == 0 && svc.count[3] == 2 && svc.last[2] == 0x02 && tells(0x0408, "010203040506") == 0x02);
	CHECK(tells(0x0419, "01020304050601000000") == 0); run(5200); CHECK(svc.count[7] == 1 && svc.last[1] == 255 && svc.last[2] == 0x04);
	CHECK(tells(0x200d, "60003000000101020304050600180028000000480000000000") == 0); run(60000); CHECK(!svc.le[1] && !svc.le[10]);
	CHECK(tells(0x200e, "") == 0); run(5); CHECK(svc.le[1] == 1 && svc.last[3] == 0x02 && tells(0x200e, "") == 0x0c);
	/* the example of FIPS 197, C.1; both with the last byte first */
	uint8_t key[32], want[16]; hex("0f0e0d0c0b0a09080706050403020100" "ffeeddccbbaa99887766554433221100", key); hex("5ac5b47080b7cdd830047b6ad8e0c469", want);
	CHECK(tell(0x2017, key, 32) == 0 && !memcmp(svc.ev + 6, want, 16));
	uint8_t a[8]; CHECK(tells(0x2018, "") == 0); memcpy(a, svc.ev + 6, 8); CHECK(tells(0x2018, "") == 0 && memcmp(a, svc.ev + 6, 8));
	/* a wrong length, an unknown command, one that needs a connection */
	is(tells(0x0c24, "0401"), 0x12); is(tells(0x0c24, "04010000"), 0x12); is(tells(0x03ff, ""), 1); is(tells(0xfc05, "ff"), 1); is(tells(0x2062, "00"), 1);
	CHECK(tells(0x0406, "400013") == 2 && tells(0x0406, "4000") == 0x12 && tells(0x1405, "4000") == 2 && !memcmp(svc.ev + 6, "\x40\0", 2));
	uint8_t junk[] = { 3, 0x0c, 9 };
	svc.waits = 0x0c03; BTV(btv_host(&v, BTV_COMMAND, junk, 3, now)); run(1); CHECK(!svc.waits && svc.st == 0x12);         /* says 9, has 0 */
	BTV(btv_host(&v, BTV_COMMAND, junk, 2, now)); BTV(btv_host(&v, 77, junk, 3, now)); run(1); CHECK(!svc.dead);
	/* every command of the table once with zeros: one answer each, of the right length */
	uint32_t answers = svc.answers; uint8_t sup[64]; tells(0x1002, ""); memcpy(sup, svc.ev + 6, 64); answers++;
	for (unsigned i = 0; i < sizeof cmds / sizeof *cmds; i++) {
		if (i) CHECK(cmds[i].op > cmds[i - 1].op);              /* it is searched by halves */
		uint8_t z[255] = { 0 }; following = false;
		uint8_t st = tell(cmds[i].op, z, cmds[i].plen & 255);
		CHECK(++answers == svc.answers);
		if (cmds[i].kind == STATUS) CHECK(svc.nev == 6); else CHECK(cmds[i].rlen & VAR ? svc.nev >= 5u + (cmds[i].rlen & 255) : svc.nev == 5u + cmds[i].rlen);
		bool can = !cmds[i].bit || sup[cmds[i].bit / 10] >> cmds[i].bit % 10 & 1;
		CHECK((st == 1) == !can);
		if (can && (cmds[i].kind == HANDLE || cmds[i].kind == ADDR)) is(st, cmds[i].op == 0x0408 || cmds[i].op == 0x041a ? 0 : 2);  /* these two call off what came just before */
	}
	/* all of the start again, then the chip comes: same settings, a search under way goes on, nothing is said to the service */
	following = true; tells(0x0c03, ""); chip_reset(&ideal);
	for (unsigned i = 1; i < sizeof start / sizeof *start; i++) {
		uint8_t p[255] = { 0 }; uint32_t n = hex(start[i].p, p);
		tell(start[i].op, p, start[i].op == 0x0c13 ? 248 : start[i].op == 0x0c52 ? 241 : n);
	}
	CHECK(tells(0x0c11, "0101020304050600112233445566778899aabbccddeeff") == 0 && tells(0x0c11, "010102030405070011223344556677889900000000ffff") == 0);
	CHECK(tells(0x0c12, "01020304050600") == 0);
	CHECK(tells(0x2011, "00010203040506") == 0 && tells(0x2011, "01010203040506") == 0 && tells(0x2012, "00010203040506") == 0);
	CHECK(tells(0x2027, "00010203040506" "000102030405060708090a0b0c0d0e0f" "101112131415161718191a1b1c1d1e1f") == 0);
	CHECK(tells(0x0c05, "0200") == 0 && tells(0x0c1a, "03") == 0);
	CHECK(tells(0x0401, "338b9e1000") == 0); run(3000);
	uint32_t errs = svc.hwerr, orphans = notes[BTV_N_UNASKED]; done1 = svc.count[1];
	plug(); run(500);
	/* what this chip refuses is missing there, and said to the log, once each */
	CHECK(notes[BTV_N_SETTING] == 2); memset(ideal.val[slot(0x0c2c)], 0, 64); memset(ideal.val[slot(0x0c49)], 0, 64);
	same(&ideal, &chip); CHECK(chip.inquiry == 0x0e && notes[BTV_N_UNASKED] == orphans && !chip.refusals);
	CHECK(svc.hwerr == errs + 1 && svc.last[2] == 2);               /* two settings it was promised are not there: it has to know */
	static const uint8_t end[3] = { 1, 1, 0 }; chip_says(&chip, end, 3); run(5); CHECK(svc.count[1] == done1 + 1);
	/* another chip: the service has to start over */
	service_start(); CHECK(svc.hwerr == errs + 1); pull(); chip_new(&chip, true, 0x77); plug(); run(500);
	CHECK(svc.hwerr == errs + 2 && svc.last[2] == 1 && notes[BTV_N_OTHER_CHIP] == 1);
	cmd(0x1009, ""); CHECK(svc.ev[6] == 0x77); service_start(); CHECK(chip.scan && svc.hwerr == errs + 2);
	following = false;
}

/* what is announced is what the chip and we can do: the service uses it */
static void t_truth(void)
{
	static const uint16_t never[] = { 160, 162, 166, 205, 287, 303, 316, 357, 393, 395, 401, 416, 417, 422, 426, 431, 442, 455, 463, 470, 472, 474, 481, 482, 511 };
	static const uint16_t carried[] = { 107 /* 0c35 */, 240, 405 };
#define SAYS(b) (sup[(b) / 10] >> (b) % 10 & 1)
	begin("a chip that can do everything", true); chip.boast = true; open_up();
	for (int there = 1; there >= 0; there--) {
		if (!there) pull();
		uint8_t sup[64], z[255] = { 0 };
		is(tells(0x1002, ""), 0); memcpy(sup, svc.ev + 6, 64);
		for (unsigned i = 0; i < sizeof never / sizeof *never; i++) { if (SAYS(never[i])) fprintf(stderr, "bit %u\n", never[i]); CHECK(!SAYS(never[i])); }
		for (unsigned i = 0; i < sizeof carried / sizeof *carried; i++) CHECK(SAYS(carried[i]));
		int bits = 0; for (int i = 0; i < 512; i++) bits += sup[i / 8] >> i % 8 & 1;
		int have = 1; for (unsigned i = 0; i < sizeof cmds / sizeof *cmds; i++) { have += cmds[i].bit || cmds[i].op == 0x0401; if (cmds[i].bit) CHECK(sup[cmds[i].bit / 10] >> cmds[i].bit % 10 & 1); }
		CHECK(bits == have);
		is(tells(0x2003, ""), 0); CHECK(!memcmp(svc.ev + 6, "\xff\xff\x01\x0f\xfa\0\0\0", 8));
		is(tells(0x2060, ""), 0); CHECK(svc.ev[6] == 0x1b && svc.ev[8] == 0x14 && !svc.ev[9] && !svc.ev[10] && !svc.ev[11]);
		/* and what is not announced is refused, there or not; so is the host's half of such a feature */
		uint32_t was = to_chips;
		is(tell(0x2062, z, 20), 1); is(tells(0x2074, "2001"), 0x11); is(tells(0x2074, "2f01"), 0x11); is(tells(0x2074, "2901"), 0x11); CHECK(to_chips == was);
		is(tells(0x2074, "2601"), 0); CHECK(to_chips == was + (uint32_t)there);
	}
}

static void data(int kind, int h, uint32_t n, bool down)
{
	uint8_t b[BTV_DATA + 16] = { (uint8_t)h, (uint8_t)(h >> 8), (uint8_t)n, (uint8_t)(n >> 8) };
	uint32_t head = kind == BTV_ACL ? 4 : 3;
	for (uint32_t i = 0; i < n; i++) b[head + i] = (uint8_t)(i * 7);
	if (down) BTV(btv_host(&v, kind, b, head + n, now));
	else for (uint32_t at = 0, m; at < head + n; at += m) { m = 1 + rnd(200); if (m > head + n - at) m = head + n - at; put(2, kind, b + at, m, 1); }
}
static void ends(int h) { uint8_t e[6] = { 5, 4, 0, (uint8_t)h, 0, 0x13 }; chip_says(&chip, e, 6); }
static void sound_up(const uint8_t *addr) { uint8_t e[19] = { 0x2c, 17, 0, 0x47, 0 }; memcpy(e + 5, addr, 6); e[11] = 2; chip.link[7].on = chip.link[7].sco = true; chip_says(&chip, e, 19); }

/* what AirDrop and Handoff live from: several adverts and a search side by side for hours, contents changed on the air. Nothing but the
   service's own commands reaches the chip, so nothing is interrupted; and every report comes through as it is */
static void t_together(void)
{
	begin("adverts and search together", true); open_up(); CHECK(!cmd(0x0c03, ""));
	/* set 0: own random address of the service, set 1: made with the resolving list, set 2: public; 31 bytes each */
	static const char *const kind[3] = { "01", "02", "00" };
	static const char full31[] = "1eff4c001219000102030405060708090a0b0c0d0e0f101112131415161718";
	char s[600];
	for (int i = 0; i < 3; i++) {
		sprintf(s, "%02x1000a00000a0000007%s0000000000000000" "00010001" "%02x00", i, kind[i], i); CHECK(!cmd(0x2036, s));
		if (!i) CHECK(!cmd(0x2035, "00a1a2a3a4a531"));
		sprintf(s, "%02x03011f%s", i, full31); CHECK(!cmd(0x2037, s));
	}
	CHECK(!cmd(0x2039, "0103000000000100000002000000"));
	CHECK(!cmd(0x2041, "0100010030003000") && !cmd(0x2042, "010000000000"));       /* window = interval */
	uint32_t own = chip.own, was = to_chips, mine = 0;
	CHECK(chip.adv[0].on && chip.adv[1].on && chip.adv[2].on && chip.xscan && own == 1 && !chip.refusals);
	for (int i = 0; i < 3 * 360; i++) {             /* three hours, a new payload every 10 s */
		uint8_t want[31], b[38] = { 0x37, 0x20, 35, (uint8_t)(i % 3), 3, 1, 31 };
		for (int k = 0; k < 31; k++) b[7 + k] = want[k] = (uint8_t)rnd(256);
		say(b, 38);
		mine++; run(10000);
		CHECK(!svc.waits && !svc.st && !memcmp(chip.adv[i % 3].data, want, 31) && chip.adv[0].on && chip.adv[1].on && chip.adv[2].on && chip.xscan);
		/* the same neighbour with other contents and strength: every one of them, unchanged */
		uint8_t e[2 + 26 + 31] = { 0x3e, 26 + 31, 0x0d, 1, 0x13, 0, 1, 1, 2, 3, 4, 5, 0x46, 1, 0, 0xff, 0x7f, (uint8_t)-(20 + i % 80) }; e[27] = 31; memcpy(e + 28, want, 31);
		uint32_t n = svc.count[0x3e]; chip_says(&chip, e, sizeof e); run(5); CHECK(svc.count[0x3e] == n + 1 && !memcmp(svc.last, e, 31));
	}
	CHECK(to_chips == was + mine && chip.own == own && !restarts && !svc.dead && !notes[BTV_N_NONSENSE]);
}

static void t_connections(void)
{
	static const uint8_t mouse[6] = { 9, 8, 7, 6, 5, 4 }, phones[6] = { 1, 2, 3, 4, 5, 6 };
	begin("connections", true); open_up(); service_start();
	CHECK(cmd(0x0405, "01020304050618cc0100000001") == 0); link_up(&chip, 0, false, phones); run(5); CHECK(svc.link[0x40]);
	CHECK(cmd(0x200d, "60003000000109080706050400180028000000480000000000") == 0); link_up(&chip, 1, true, mouse); run(5); CHECK(svc.link[0x41]);
	uint8_t sco[] = "010203040506"; (void)sco;
	sound_up(phones); run(5); CHECK(svc.link[0x47]);
	/* data both ways, in pieces of any size */
	uint32_t sent = 0;
	for (int i = 0; i < 50; i++) { data(BTV_ACL, 0x40 + (i & 1), i ? rnd(1000) : 0, false); data(BTV_SCO, 0x47, 48, false); run(9); sent++; }
	CHECK(svc.acl == sent && svc.sco == sent && !notes[BTV_N_NONSENSE]);
	uint32_t was = to_chips; data(BTV_ACL, 0x40, 500, true); data(BTV_ACL, 0x41, 20, true); data(BTV_ACL, 0x33, 20, true); data(BTV_SCO, 0x47, 48, true); run(5);
	CHECK(to_chips == was + 3);                                     /* 0x33 is no connection */
	/* only as many packets come back as were sent */
	uint8_t nocp[7] = { 0x13, 5, 1, 0x40, 0, 9, 0 }; chip_says(&chip, nocp, 7); run(5); CHECK(svc.count[0x13] == 1 && svc.last[5] == 1);
	chip_says(&chip, nocp, 7); run(5); CHECK(svc.count[0x13] == 1);
	/* news of a connection nobody has, data for it, a second one with the same number */
	ends(0x42); data(BTV_ACL, 0x43, 100, false); run(20); CHECK(svc.count[5] == 0 && svc.acl == sent && !restarts);
	/* the chip goes: sound ends first, then the rest, with the reason "connection timeout" */
	pull(); CHECK(svc.count[5] == 0); run(1); CHECK(svc.count[5] == 3 && svc.last[5] == 0x08 && !svc.link[0x40] && !svc.link[0x41] && !svc.link[0x47]);
	CHECK(notes[BTV_N_LOST] == 1); pull(); run(5); CHECK(svc.count[5] == 3);
	data(BTV_ACL, 0x40, 100, true); data(BTV_ACL, 0x40, 100, false); run(20); CHECK(svc.acl == sent && cmd(0x0406, "400013") == 2);
	plug(); run(500); CHECK(chip.scan && !svc.hwerr); link_up(&chip, 0, true, mouse); run(5); CHECK(!svc.link[0x40]);       /* nobody asked for it: the chip starts over */
	run(4000); CHECK(restarts == 1 && chip.scan && v.state == 2 && !chip.link[0].on);
	CHECK(cmd(0x200d, "60003000000109080706050400180028000000480000000000") == 0); link_up(&chip, 2, true, mouse); run(5); CHECK(svc.link[0x42]);
	CHECK(cmd(0x0406, "420013") == 0); run(5); CHECK(!svc.link[0x42] && svc.count[5] == 4);
}

/* encryption asked for again on a link that has it, and the chip only renews the key: the service waits for event 08 and gets it, see still_secret() */
static void t_secret(void)
{
	static const uint8_t keys[6] = { 1, 2, 3, 4, 5, 6 }, other[6] = { 9, 2, 3, 4, 5, 6 };
	uint8_t on[6] = { 8, 4, 0, 0x40, 0, 2 }, off[6] = { 8, 4, 0, 0x40, 0, 0 }, bad[6] = { 8, 4, 5, 0x40, 0, 2 }, v2[7] = { 0x59, 5, 0, 0x40, 0, 1, 16 };
	uint8_t key[5] = { 0x30, 3, 0, 0x40, 0 }, key_bad[5] = { 0x30, 3, 5, 0x40, 0 }, key2[5] = { 0x30, 3, 0, 0x41, 0 };
#define TELL(e) (chip_says(&chip, e, sizeof e), run(5))
#define LINKED(name) begin(name, true); open_up(); service_start(); CHECK(cmd(0x0405, "01020304050618cc0100000001") == 0); link_up(&chip, 0, false, keys); run(5); CHECK(svc.link[0x40])
	LINKED("asked again, the key is renewed"); TELL(on); CHECK(svc.count[8] == 1); CHECK(!cmd(0x0413, "400001")); run(5);
	TELL(key); CHECK(svc.count[0x30] == 1 && svc.count[8] == 2 && svc.last[0] == 8 && !memcmp(svc.last, on, 6));
	TELL(key); CHECK(svc.count[0x30] == 2 && svc.count[8] == 2);    /* it says so twice: once is enough */
	CHECK(!cmd(0x0413, "400001")); TELL(key); CHECK(svc.count[8] == 3);
	LINKED("the event with the key's size counts too"); TELL(v2); CHECK(!cmd(0x0413, "400001")); TELL(key); CHECK(svc.count[8] == 1 && svc.last[5] == 1);
	LINKED("nobody asked"); TELL(on); TELL(key); CHECK(svc.count[0x30] == 1 && svc.count[8] == 1);
	LINKED("the chip says 08 itself"); TELL(on); CHECK(!cmd(0x0413, "400001")); TELL(on); TELL(key); CHECK(svc.count[8] == 2);
	LINKED("never said to be encrypted"); CHECK(!cmd(0x0413, "400001")); TELL(key); CHECK(svc.count[0x30] == 1 && !svc.count[8]);
	LINKED("no longer encrypted"); TELL(on); TELL(off); CHECK(!cmd(0x0413, "400001")); TELL(key); CHECK(svc.count[8] == 2);
	LINKED("encryption failed"); TELL(on); TELL(bad); CHECK(!cmd(0x0413, "400001")); TELL(key); CHECK(svc.count[8] == 2);
	LINKED("switched off in between"); TELL(on); CHECK(!cmd(0x0413, "400001")); TELL(off); TELL(key); CHECK(svc.count[8] == 2);
	LINKED("asked to end it"); TELL(on); CHECK(!cmd(0x0413, "400000")); TELL(key); CHECK(svc.count[8] == 1);
	LINKED("the key was not renewed"); TELL(on); CHECK(!cmd(0x0413, "400001")); TELL(key_bad); CHECK(svc.count[8] == 1); TELL(key); CHECK(svc.count[8] == 2);
	LINKED("the chip refused to"); TELL(on); chip.sick_op = 0x0413; chip.sick = STATUS_REFUSES; CHECK(cmd(0x0413, "400001")); chip.sick_op = 0; TELL(key); CHECK(svc.count[8] == 1);
	LINKED("another link's key"); chip.page_pending = 0; CHECK(cmd(0x0405, "09020304050618cc0100000001") == 0); link_up(&chip, 1, false, other); run(5); TELL(on);
	CHECK(!cmd(0x0413, "400001")); TELL(key2); CHECK(svc.count[8] == 1); TELL(key); CHECK(svc.count[8] == 2 && svc.last[3] == 0x40);
	LINKED("a new link with the same number"); TELL(on); CHECK(!cmd(0x0413, "400001")); ends(0x40); run(5); CHECK(!svc.link[0x40]); chip.page_pending = 0;
	CHECK(cmd(0x0405, "01020304050618cc0100000001") == 0); link_up(&chip, 0, false, keys); run(5); TELL(key); CHECK(svc.count[0x30] == 1 && svc.count[8] == 1);
#undef LINKED
#undef TELL
}

/* the PC sleeps and the chip keeps its power: it comes back as it was left, searching, connected, with an answer under way. Nobody has
   reset it, so ours is the first, and the searches end before it; what it still says of its old life is no news to anybody */
static void woke(void) { chip.there = true; BTV(btv_chip_ready(&v, vendor, 0x25, now)); }
static void t_sleeps(void)
{
	static const uint8_t mouse[6] = { 9, 8, 7, 6, 5, 4 };
	static const uint8_t on[] = { 0x0c, 0x20, 2, 1, 1 }, off[] = { 0x0c, 0x20, 2, 0, 0 }, ask[] = { 0x01, 4, 5, 0x33, 0x8b, 0x9e, 0x0a, 0 };
	begin("asleep with its power on", true); open_up();
	for (int i = 0; i < 60; i++) {
		service_start(); CHECK(chip.scan && !chip.rough);
		if (i % 3 == 1) { CHECK(!cmd(0x200d, "60003000000109080706050400180028000000480000000000")); link_up(&chip, 1, true, mouse); run(5); CHECK(svc.link[0x41]); }
		if (i % 5 == 1) say(ask, sizeof ask);
		if (i % 5 == 2) { cmd(0x200c, "0001"); say(on, 5); }     /* sleep comes before the answer does */
		if (i % 5 == 3) say(off, 5);
		uint32_t n = chip.resets, was = restarts, ended = svc.count[5];
		BTV(btv_chip_lost(&v, now)); chip.there = false; run(rnd(3) ? rnd(50) : 0);
		CHECK(svc.count[5] == ended + (i % 3 == 1));
		if (i % 4 == 3) now += 3600000;                         /* a clock that did go on */
		woke();
		if (i & 1 && chip.link[1].on) { data(BTV_ACL, 0x41, 60, false); ends(0x41); }
		run(400); CHECK(v.state == 2 && !chip.rough && chip.resets == n + 1 && restarts == was && !svc.dead && !svc.link[0x41]);
		svc.waits = 0; CHECK(!cmd(0x0c03, "") && !chip.rough);
	}
	/* another chip in its place, that never searched: to end what is not on does no harm */
	service_start(); BTV(btv_chip_lost(&v, now)); chip_new(&ideal, false, 0x10); plug(); run(300); CHECK(v.state == 2 && !restarts);
}

/* a paired device is really gone: the call to it runs for good, with the chip's real address, and while it runs the chip takes no random
   one. The searches beside it want one, so it has to be there before the call: at first, after a reset, after a sleep (macOS, 2026-12-30) */
static void t_own_beside_a_call(void)
{
	static const char call[] = "e0013000" "0100" "000000000000" "00" "0800" "1800" "0000" "4800" "0200" "0c00";
	for (int old = 1; old >= 0; old--) {
		begin("a search beside a call to one who is gone", true); open_up();
		for (int i = 0; i < 6; i++) {
			CHECK(!cmd(0x0c03, "") && !chip.addr_set && !cmd(0x200d, call) && chip.le_pending);
			if (i % 3 == 1) { BTV(btv_chip_lost(&v, now)); chip.there = false; run(2000); woke(); run(400); }
			if (i % 3 == 2) { BTV(btv_chip_lost(&v, now)); chip.there = false; run(50); chip_new(&ideal, true, 0x10); plug(); run(400); }
			CHECK(v.state == 2 && chip.le_pending && !restarts);
			uint32_t own = chip.own;
			CHECK(!cmd(0x200b, "01e00130000100") && !cmd(0x200c, "0101") && chip.scan && !chip.refusals);
			if (old) now += 1000000;                /* also when ours has become old: it stays until the call is over */
			CHECK(!cmd(0x200c, "0001") && !cmd(0x200c, "0101") && chip.scan && chip.le_pending && !chip.refusals && chip.own == own);
			CHECK(cmd(0x2005, "343983a15156") == 0x0c);     /* the service's own is refused as any chip does, and the search goes on */
			CHECK(!cmd(0x200c, "0001") && !cmd(0x200c, "0101") && chip.scan && !chip.refusals && !svc.dead);
			/* the next call is the moment to replace an old one; one that is not old stays */
			CHECK(!cmd(0x200c, "0001") && !cmd(0x200e, "") && !chip.le_pending && !cmd(0x200d, call) && chip.le_pending && chip.own == own + old);
		}
	}
}

/* no reset reaches the chip while it searches: not from the service, not when it lets go, not when it is back at once */
static void t_ends(void)
{
	static const uint8_t reset[] = { 3, 0x0c, 0 };
	begin("reset in a search", true); open_up(); service_start(); CHECK(chip.scan && !chip.rough);
	uint32_t had = svc.answers, n = chip.resets;
	CHECK(!cmd(0x0c03, "") && !chip.scan && !chip.rough && chip.resets == n + 1 && svc.answers == had + 1);
	for (int i = 0; i < 4; i++) {
		service_start(); CHECK(chip.scan);
		if (i == 1) { say(reset, 3); CHECK(1); }                /* it goes while its reset is under way */
		if (i == 2) { say((const uint8_t *)"\x0c\x20\2\0\0", 5); }
		BTV(btv_host_close(&v, now)); if (i & 1) run(300);
		BTV(btv_host_open(&v, now)); had = svc.answers; svc.waits = 0; CHECK(!cmd(0x0c03, "") && svc.answers == had + 1);
		CHECK(!chip.scan && !chip.rough && !restarts);
	}
	/* the service lets go and comes back at once: one reset, not two at each other's heels; but every reset that has something to undo */
	for (int i = 0; i < 3; i++) {
		service_start(); n = chip.resets;
		BTV(btv_host_close(&v, now)); if (i) run(i == 1 ? 1 : 30);
		BTV(btv_host_open(&v, now)); svc.waits = 0; CHECK(!cmd(0x0c03, "") && chip.resets == n + 1 && !chip.scan);
		CHECK(!cmd(0x0c1a, "02") && !cmd(0x0c03, "") && chip.resets == n + 2);
		CHECK(!cmd(0x0c03, "") && chip.resets == n + 2); run(1100); CHECK(!cmd(0x0c03, "") && chip.resets == n + 3);
		CHECK(!cmd(0x0c03, "")); pull(); chip.resets = 0; plug(); run(300); CHECK(chip.resets == 1 && v.state == 2);   /* what comes back was not reset by us */
	}
	service_start(); CHECK(!cmd(0x0c03, "")); n = chip.resets; BTV(btv_host_close(&v, now)); run(300); CHECK(chip.resets == n && v.state == 2);   /* just reset for it */
	BTV(btv_host_open(&v, now)); svc.waits = 0;
	service_start(); say(reset, 3); BTV(btv_host_close(&v, now)); n = chip.resets; run(300); CHECK(chip.resets == n + 1);     /* its last one is ours too */
	BTV(btv_host_open(&v, now)); svc.waits = 0;
	service_start(); chip.sick_op = 0x200c; chip.sick = SILENT; CHECK(!cmd(0x0c03, "") && svc.slowest < 2300); chip.sick = 0;
	run(5000); CHECK(v.state == 2 && restarts >= 1);
	chip.rough = 0; service_start(); chip.sick_op = 0x200c; chip.sick = DISALLOWED; CHECK(!cmd(0x0c03, "")); chip.sick = 0;   /* then the reset ends it */
	CHECK(!chip.scan && v.state == 2);
}

/* silence over one command, while there are connections: they outlive it, if the chip does */
static void t_spared(void)
{
	static const uint8_t kbd[6] = { 1, 2, 3, 4, 5, 6 };
	static const uint8_t yes[] = { 0x2c, 0x04, 6, 1, 2, 3, 4, 5, 6 };
#define PAIRED(what) begin(what, true); open_up(); service_start(); CHECK(cmd(0x0405, "01020304050618cc0100000001") == 0); link_up(&chip, 0, false, kbd); run(5); CHECK(svc.link[0x40])
	uint32_t had;
	PAIRED("a confirmation gets no answer"); chip.sick_op = 0x042c; chip.sick = SILENT; had = svc.answers;
	say(yes, 9); run(5000); CHECK(svc.answers == had + 1 && svc.st == 0x0c && svc.link[0x40] && !restarts && !svc.count[5]);
	data(BTV_ACL, 0x40, 20, false); run(5); CHECK(svc.acl == 1);
	CHECK(!cmd(0x0c1a, "03") && !cmd(0x200c, "0000") && !chip.scan);
	chip.sick = 0; CHECK(cmd(0x042c, "010203040506") == 0);          /* and it is still sent */
	uint8_t late[12] = { 0x0e, 10, 1, 0x2c, 4, 0 }; had = svc.answers; chip_says(&chip, late, 12); run(5); CHECK(svc.answers == had);

	/* Apple's service confirms twice, 4 ms apart (bench, 2026-12-29): the chip hears it once, however close they come */
	for (int gap = 0; gap < 3; gap++) {
		uint8_t ask[12] = { 0x33, 10, 1, 2, 3, 4, 5, 6, 0x1b }, other[12] = { 0x33, 10, 9, 2, 3, 4, 5, 6, 0x1b };
		PAIRED("confirms twice, the chip hears it once"); chip.confirms = 0;
		for (unsigned round = 1; round < 7; round++) {          /* every time it asks, it is told */
			chip_says(&chip, ask, 12); run(5); had = svc.answers;
			if (gap) { say(yes, 9); if (gap > 1) run(1); svc.then = 0x042c; BTV(btv_host(&v, BTV_COMMAND, yes, 9, now)); run(20); }
			else { CHECK(cmd(0x042c, "010203040506") == 0); CHECK(cmd(0x042c, "010203040506") == 0x0c); }
			CHECK(svc.answers == had + 2 && svc.st == 0x0c && chip.confirms == round && svc.link[0x40] && !restarts);
		}
		chip_says(&chip, other, 12); run(5); CHECK(!cmd(0x042c, "090203040506") && chip.confirms == 7);  /* another device */
		CHECK(cmd(0x042c, "010203040506") == 0x0c); chip.sick_op = 0x042c; chip.sick = DISALLOWED; chip_says(&chip, ask, 12); run(5);
		CHECK(cmd(0x042c, "010203040506") && cmd(0x042c, "010203040506") && chip.confirms == 9); chip.sick = 0;  /* refused is not told */
		CHECK(!cmd(0x042c, "010203040506")); CHECK(chip.confirms == 10); CHECK(!cmd(0x0c03, "")); CHECK(!cmd(0x042c, "010203040506")); CHECK(chip.confirms == 11);
	}

	/* two devices pair at once: both questions are open, both are confirmed, each reaches the chip once */
	{
		uint8_t a[12] = { 0x33, 10, 1, 2, 3, 4, 5, 6, 0x1b }, b[12] = { 0x33, 10, 9, 2, 3, 4, 5, 6, 0x1b };
		PAIRED("two pair at once"); chip.confirms = 0;
		chip_says(&chip, a, 12); chip_says(&chip, b, 12); run(5);
		CHECK(!cmd(0x042c, "010203040506") && chip.confirms == 1);
		CHECK(!cmd(0x042c, "090203040506") && chip.confirms == 2);
		CHECK(cmd(0x042c, "010203040506") == 0x0c && cmd(0x042c, "090203040506") == 0x0c && chip.confirms == 2);
	}

	PAIRED("a setting gets no answer once"); chip.sick_op = 0x200c; chip.sick = SILENT_ONCE;
	CHECK(!cmd(0x200c, "0000") && !chip.scan && svc.link[0x40] && !restarts && svc.slowest < 2100);
	PAIRED("a setting never gets an answer"); chip.sick_op = 0x0c24; chip.sick = SILENT;
	CHECK(!cmd(0x0c24, "040100") && !svc.link[0x40] && svc.count[5] == 1 && svc.slowest < 4100); run(20000); CHECK(restarts <= 3 && v.state == 2 && chip.scan);
	PAIRED("silent and dead"); chip.mute = true; had = svc.answers;
	CHECK(cmd(0x0413, "400001") == 0x0c && svc.link[0x40]); run(4100); CHECK(!svc.link[0x40] && svc.count[5] == 1 && restarts == 1 && svc.answers == had + 1);
	/* the chip has room for one command and it is taken: nothing of ours goes out as long as something shows that it lives */
	{
		static const uint8_t key[] = { 0x40, 0x20, 4, 0, 1, 2, 3, 4 }; uint32_t was;
		PAIRED("silent once, but it lives"); chip.sick_op = 0x0413; chip.sick = SILENT; was = chip.cmds;
		CHECK(cmd(0x0413, "400001") == 0x0c); run(300); put(2, BTV_ACL, key, sizeof key, 1); run(6000);
		CHECK(chip.cmds == was + 1 && svc.link[0x40] && !restarts);
		PAIRED("silent once, the next command shows it"); chip.sick_op = 0x0413; chip.sick = SILENT; was = chip.cmds;
		CHECK(cmd(0x0413, "400001") == 0x0c); CHECK(!cmd(0x0c1a, "03")); run(6000); CHECK(chip.cmds == was + 2 && svc.link[0x40] && !restarts);
		PAIRED("silent once, then nothing: it is asked once"); chip.sick_op = 0x0413; chip.sick = SILENT; was = chip.cmds;
		CHECK(cmd(0x0413, "400001") == 0x0c); run(1500); CHECK(chip.cmds == was + 1); run(6000); CHECK(chip.cmds == was + 2 && svc.link[0x40] && !restarts);
		PAIRED("silent twice in a row"); chip.mute = true; CHECK(cmd(0x0413, "400001") == 0x0c); (void)cmd(0x0413, "400001"); run(20); CHECK(!svc.link[0x40] && svc.count[5] == 1);
	}
	PAIRED("a new connection may still come about, so the chip starts over"); chip.sick_op = 0x0405; chip.sick = SILENT;
	(void)cmd(0x0405, "09080706050418cc0100000001"); run(100); CHECK(!svc.link[0x40]); chip.page_pending = 0;
	PAIRED("waiting behind it"); chip.sick_op = 0x0413; chip.sick = SILENT; had = svc.answers;
	{ uint8_t c[] = { 0x13, 4, 3, 0x40, 0, 1 }, e[] = { 0x1a, 0x0c, 1, 3 }; say(c, 6); run(1); svc.then = 0x0c1a; BTV(btv_host(&v, BTV_COMMAND, e, 4, now)); }
	run(4000); CHECK(svc.answers == had + 2 && svc.link[0x40] && !restarts);
	begin("nobody connected: starts over", true); open_up(); service_start(); chip.sick_op = 0x200c; chip.sick = SILENT_ONCE;
	CHECK(!cmd(0x200c, "0000")); run(3000); CHECK(restarts == 1);
}

/* One test for each rule of the description of Apple's service (bt-cleanroom/spec 09 F, 10 D, 11 F, 12 F) that is the translation's.
 * Those about USB (09: 1-4, 9, 13; 11: 4, 9, 10; 12: 1, 2, 5-7) belong to the USB side. */
static uint32_t find_len(uint16_t op) { for (unsigned i = 0; i < sizeof cmds / sizeof *cmds; i++) if (cmds[i].op == op) return cmds[i].rlen; return 0; }
static void t_rules(void)
{
#define RULE(what) begin(what, true); open_up(); service_start()
	static const uint8_t dev[6] = { 1, 2, 3, 4, 5, 6 }, dev2[6] = { 9, 2, 3, 4, 5, 6 };
	static const uint16_t who[] = { 0x1001, 0x1002, 0x1003, 0x1005, 0x1009, 0x2003, 0x2060 };
	uint8_t was[7][257]; uint32_t had, n;

	RULE("09-5, 09-7, 09-16, 11-14: every command of the start is answered, whatever the chip does");
	for (int i = 0; i < 40; i++) { if (i == 10) pull(); if (i == 20) plug(); if (i == 30) chip.mute = true; had = svc.answers; (void)cmd(who[i % 7], ""); CHECK(svc.answers == had + 1 && svc.slowest < 5000); }

	begin("09-6, 09-14: a chip without an address is not shown", true); memset(chip.bd, 0, 6); plug(); run(5000);
	CHECK(!btv_known(&v) && restarts >= 1); chip.bd[2] = 7; run(130000); CHECK(btv_known(&v));     /* and when its setup worked after all */
	BTV(btv_host_open(&v, now)); CHECK(!cmd(0x1009, "") && svc.ev[8] == 7);
	memset(chip.bd, 0, 6); pull(); plug(); run(3000); CHECK(!cmd(0x1009, "") && svc.ev[8] == 7);  /* it comes back without: the old one stays */

	RULE("09-8, 11-5: the service's own random address is taken and used"); CHECK(!cmd(0x200c, "0000") && !cmd(0x2005, "a1a2a3a4a5c6") && !cmd(0x200c, "0101"));
	CHECK(chip.scan && !memcmp(chip.addr, "\xa1\xa2\xa3\xa4\xa5\xc6", 6)); pull(); plug(); run(500); CHECK(chip.scan && !memcmp(chip.addr, "\xa1\xa2\xa3\xa4\xa5\xc6", 6));

	RULE("09-10, 09-11, 09-12: a maker's commands are unknown, and never reach the chip"); n = chip.cmds;
	CHECK(cmd(0xfc01, "") == 1 && cmd(0xfc4c, "0011") == 1 && cmd(0xffff, "") == 1 && chip.cmds == n);

	RULE("09-15, 11-11: no answer nobody asked for"); had = svc.answers;
	for (unsigned i = 0; i < sizeof cmds / sizeof *cmds; i++) { complete1(&chip, cmds[i].op, 0); status(&chip, cmds[i].op, 0); }
	run(100); CHECK(svc.answers == had && !restarts && notes[BTV_N_UNASKED]);

	RULE("10-1: versions, features and buffers do not contradict each other"); CHECK(!cmd(0x1003, "") && svc.ev[10] & 0x40);
	CHECK(!cmd(0x2003, "") && !cmd(0x2060, "") && le16(svc.ev + 6) && svc.ev[8]); CHECK(!cmd(0x1005, "") && le16(svc.ev + 6) && le16(svc.ev + 9));
	RULE("10-2, 10-4, 10-7: what the list says is taken"); CHECK(!cmd(0x1002, "")); memcpy(was[0], svc.ev + 6, 64);
	for (unsigned i = 0; i < sizeof cmds / sizeof *cmds; i++)
		if (cmds[i].kind == CONST && cmds[i].plen == 0 && was[0][cmds[i].bit / 10] >> cmds[i].bit % 10 & 1) CHECK(cmd(cmds[i].op, "") != 1);
	CHECK(!cmd(0x1003, "") && (!(svc.ev[13] & 0x80) || !cmd(0x1004, "01")));
	begin("10-8, 10-10: a chip that can everything announces only what we carry", true); chip.boast = true; open_up();
	CHECK(!cmd(0x2003, "") && !(svc.ev[6 + 3] & 0xf0) && !(svc.ev[6 + 4] & 1) && !(svc.ev[6 + 5] | svc.ev[6 + 6] | svc.ev[6 + 7])); CHECK(!cmd(0x2060, "") && !svc.ev[11]);

	begin("10-3, 10-9: buffers no larger than we can hold, and they hold", true); chip.big = 0xfff0; open_up(); service_start();
	CHECK(!cmd(0x1005, "") && le16(svc.ev + 6) == BTV_DATA - 4); CHECK(!cmd(0x2060, "") && le16(svc.ev + 6) == BTV_DATA - 4);
	link_up(&chip, 0, false, dev); run(5); had = to_chips; data(BTV_ACL, 0x40, BTV_DATA - 4, true); run(5); CHECK(to_chips == had + 1 && !restarts);
	RULE("10-3: the chip's own size otherwise"); CHECK(!cmd(0x1005, "") && le16(svc.ev + 6) == 0x3ff);

	for (int bad = 1; bad < 20; bad += 6) {
		RULE("11-1, 11-12: one answer of the right size"); chip.longer = (uint8_t)bad; chip.twice = true;
		for (unsigned i = 0; i < 7; i++) { had = svc.answers; CHECK(!cmd(who[i], "")); run(5); CHECK(svc.answers == had + 1 && le16(svc.ev + 3) == who[i]); CHECK(svc.ev[1] == 3 + (find_len(who[i]))); }
	}

	RULE("11-2, 11-13: no more packets done than were sent"); link_up(&chip, 0, false, dev); link_up(&chip, 1, false, dev2); run(5); svc.count[0x13] = 0;
	data(BTV_ACL, 0x40, 20, true); data(BTV_ACL, 0x40, 20, true); run(5); svc.count[0x13] = 0;
	{ static const uint8_t done[] = { 0x13, 9, 2, 0x40, 0, 9, 0, 0x41, 0, 3, 0 }; chip_says(&chip, done, 11); run(5);
	  CHECK(svc.count[0x13] <= 1); had = svc.count[0x13]; chip_says(&chip, done, 11); run(5); CHECK(svc.count[0x13] == had); }

	RULE("11-3: a handle in use is not given twice"); link_up(&chip, 0, false, dev); run(5); CHECK(svc.link[0x40]);
	link_up(&chip, 0, false, dev2); run(20); CHECK(!svc.link[0x40] && svc.count[5] == 1 && restarts <= 1 && !svc.dead);     /* the two no longer agree: both start over */

	RULE("11-8: nothing of connections that are gone"); link_up(&chip, 0, false, dev); run(5); pull(); run(5); CHECK(!svc.link[0x40]); plug(); run(500); memset(&svc.count, 0, sizeof svc.count);
	{ static const uint8_t mode[] = { 0x14, 6, 0, 0x40, 0, 0, 0, 0 }, gone[] = { 5, 4, 0, 0x40, 0, 0x13 }, acl[] = { 0x40, 0x20, 1, 0, 9 };
	  chip_says(&chip, mode, 8); chip_says(&chip, gone, 6); put(2, BTV_ACL, acl, 5, 1); had = svc.acl; run(10); CHECK(!svc.count[0x14] && !svc.count[5] && svc.acl == had); }

	RULE("11-6, 11-7, 12-3, 12-4, 12-9: the same adapter after Off and On, a loss and a return");
	for (int i = 0; i < 7; i++) { CHECK(!cmd(who[i], "")); memcpy(was[i], svc.ev, 257); }
	for (int how = 0; how < 4; how++) {
		if (how == 1) pull();
		if (how == 2) plug();
		if (how != 3) { BTV(btv_host_close(&v, now)); run(how * 40); BTV(btv_host_open(&v, now)); svc.waits = 0; }
		service_start(); CHECK(!svc.dead && !svc.hwerr);
		for (int i = 0; i < 7; i++) { CHECK(!cmd(who[i], "")); CHECK(!memcmp(was[i], svc.ev, 2u + was[i][1])); }
		CHECK(chip.there ? chip.scan : v.state == 0);
	}

	begin("12-8: nothing but a standard reset is needed to come back", true); open_up(); service_start(); BTV(btv_host_close(&v, now)); run(60000);
	BTV(btv_host_open(&v, now)); CHECK(!cmd(0x0c03, "") && !cmd(0x1001, "")); service_start(); CHECK(chip.scan && !restarts);
}

/* a chip that has gone mad: the service sees nothing of it, and it is started anew a limited number of times */
static void t_mad(void)
{
	for (int how = 0; how < 7; how++) {
		static const char *names[] = { "garbage events", "garbage transfers", "a flood of events", "a flood of search results", "every answer twice", "no credit", "answers too short" };
		begin(names[how], true); open_up(); service_start();
		uint32_t seen = 0, answers = svc.answers;
		if (how == 4) chip.twice = true;
		if (how == 5) chip.no_credit = true;
		for (int i = 0; i < 4000; i++) {
			uint8_t b[300]; uint32_t n = rnd(sizeof b);
			for (uint32_t k = 0; k < n; k++) b[k] = (uint8_t)rnd(256);
			if (how == 0) { n = 2 + rnd(255); b[0] = (uint8_t)rnd(0x40); b[1] = (uint8_t)(n - 2); if (b[0] == 0x3e && n > 2) b[2] &= 31; if (b[0] == 0x0e || b[0] == 0x0f) b[2] &= 1; put(2, BTV_EVENT, b, n, 1); }
			if (how == 1) put(2, (int)rnd(6), b, n, 1);
			if (how == 2 || how == 3) for (int k = 0; k < 10; k++) {
				static const uint8_t mode[8] = { 0x1b, 3, 0, 0x40, 0, 5, 0 }, adv[14] = { 0x3e, 12, 2, 1, 0, 0, 1, 2, 3, 4, 5, 6, 0, 0xc0 };
				put(2, BTV_EVENT, how == 2 ? mode : adv, how == 2 ? 5 : 14, 1);
			}
			run(2);
			if (how == 6 && !(i % 50)) { uint8_t c[] = { 0x23, 0x0c, 0 }, e[] = { 0x0e, 4, 1, 0x23, 0x0c, 0 }; chip.mute = true; say(c, 3); put(2, BTV_EVENT, e, 6, 3); run(5); chip.mute = false; CHECK(!svc.waits && svc.st == 0x1f && svc.nev == 9); answers++; }
			else if (!(i % 50)) { cmd(0x0c24, "040100"); answers++; }
		}
		CHECK(!svc.dead && svc.answers == answers);
		if (how == 3) { seen = svc.le[2]; CHECK(seen > 8000 && seen <= 18000 && !restarts && notes[BTV_N_FLOOD] < 10); }
		if (how == 4) CHECK(notes[BTV_N_UNASKED] >= 80 && !restarts);
		if (how == 0 || how == 1 || how == 2) CHECK(restarts >= 1 && restarts < 12);
		/* and once it has come to itself */
		chip.twice = chip.no_credit = false; if (reviving) { run(130000); }
		if (how == 5) run(200);
		CHECK(cmd(0x0c03, "") == 0 && cmd(0x200b, "00e00130000100") == 0 && cmd(0x200c, "0101") == 0); run(1000);
		CHECK(chip.scan && !chip.refusals && v.state == 2 && !svc.dead);
	}
	/* answers longer than they are described: cut */
	begin("answers too long", true); chip.longer = 7; open_up(); service_start(); CHECK(chip.scan && !restarts && !svc.dead);
	/* a little nonsense is overlooked, more of it is not; and a report whose pieces do not add up counts as such */
	begin("reports that do not add up", true); open_up(); CHECK(!cmd(0x0c03, "") && !cmd(0x2041, "0100010030003000") && !cmd(0x2042, "010000000000"));
	uint8_t e[2 + 26 + 4] = { 0x3e, 30, 0x0d, 1, 0x13, 0, 1, 1, 2, 3, 4, 5, 0x46, 1, 0, 0xff, 0x7f, 0xc0 }; e[27] = 4;
	chip_says(&chip, e, sizeof e); run(5); CHECK(svc.le[0x0d] == 1);
	for (int k = 0; k < 12; k++) { e[27] = k & 1 ? 200 : 5; e[3] = k & 1 ? 1 : 2; if (k & 1) e[1] = 30; chip_says(&chip, e, sizeof e); run(5); CHECK(svc.le[0x0d] == 1 && restarts == (k >= 7)); if (restarts) break; }
	run(3000); CHECK(chip.xscan && !svc.dead);
	/* it never comes to itself: asked for a restart more and more rarely, and the service has an empty room */
	begin("dead for good", true); open_up(); service_start(); chip.mute = true; reviving = false; chip.there = false;
	cmd(0x0c24, "040100"); run(3600 * 1000); CHECK(restarts > 20 && restarts <= 125); CHECK(cmd(0x0c24, "040100") == 0 && !svc.dead);
	begin("comes back dead each time", true); open_up(); service_start(); chip.there = false;
	cmd(0x0c24, "040100"); run(3600 * 1000); CHECK(restarts > 20 && restarts <= 70); CHECK(cmd(0x0c24, "040100") == 0 && !svc.dead);
}

/* the service lets go and comes again, which is what it does when something displeases it */
static void t_reopen(void)
{
	begin("closed and opened", true); open_up(); service_start();
	uint8_t c[] = { 0x23, 0x0c, 0 };
	for (int i = 0; i < 40; i++) {
		say(c, 3); run(rnd(4)); if (!svc.waits) cmd(0x0c23, "");
		if (svc.waits || rnd(2)) { BTV(btv_host_close(&v, now)); }
		uint32_t a = svc.answers; run(rnd(3)); forget(0);
		if (rnd(3) == 0) { pull(); if (rnd(2)) plug(); }
		run(rnd(40)); if (!v.open) CHECK(svc.answers <= a + 1);
		BTV(btv_host_open(&v, now)); svc.waits = 0; memset(svc.link, 0, sizeof svc.link); memset(&svc.count, 0, sizeof svc.count);
		if (!chip.there) plug();
		service_start(); CHECK(!svc.dead && chip.scan && !chip.refusals);
	}
	BTV(btv_host_close(&v, now)); run(500); CHECK(!chip.scan && !chip.addr_set);
	uint32_t a = svc.answers; run(5000); CHECK(svc.answers == a && !restarts);
	/* nobody listens, and the chip has something to say: o_host() sees to it that it stays with us */
	static const uint8_t called[12] = { 0x04, 10, 1, 2, 3, 4, 5, 6, 0, 0, 0, 1 }, mode[9] = { 0x20, 7, 1, 2, 3, 4, 5, 6, 1 };
	BTV(btv_chip(&v, BTV_EVENT, called, sizeof called, now)); BTV(btv_chip(&v, BTV_EVENT, mode, sizeof mode, now));
	CHECK(btv_known(&v)); run(100);
	/* what the chip never answers is not sent any more, until the service comes anew */
	begin("silent, then not", true); open_up(); service_start(); chip.sick_op = 0x0c24; chip.sick = SILENT;
	for (int i = 0; i < 3; i++) { cmd(0x0c24, "040100"); run(5000); }
	chip.sick = 0; uint32_t was = chip.cmds; cmd(0x0c24, "040200"); CHECK(!svc.dead && chip.cmds == was);
	BTV(btv_host_close(&v, now)); run(500); BTV(btv_host_open(&v, now)); service_start();
	was = chip.cmds; CHECK(!cmd(0x0c24, "040200") && chip.cmds == was + 1);
}

/* ---- the maker look (recorded: bt-virtual/OBSERVED.md 9) ---- */
static struct { uint8_t on, params[6], d[32]; } wish[8];      /* what the service was told is so */
static uint32_t aired[8], ons;                                 /* how often each was on the air: its data start with ff NUMBER */
static void on_air(const uint8_t *b, uint32_t n)
{
	(void)n;
	bool on = le16(b) == 0x200a && b[3] && !chip.advert;
	if (chip.sick || !(on || (le16(b) == 0x2008 && chip.advert))) return;
	const uint8_t *d = on ? chip.val[slot(0x2008)] : b + 3;
	ons += on;
	if (d[0] > 2 && d[2] == 0xff && d[3] < 8) aired[d[3]]++;
}
static uint8_t ask(uint16_t op, const char *p, const char *whole)      /* the bytes of the answer too */
{
	uint8_t w[260], n = (uint8_t)hex(whole, w), st = cmd(op, p);
	CHECK(!svc.dead && svc.nev == 5u + n && !memcmp(svc.ev + 5, w, n));
	return st;
}
#define NINE "000000000000000000"
static uint8_t revision = 0x66;
static void maker_begin(const char *name) { begin(name, true); btv_maker(&v, revision); memset(wish, 0, sizeof wish); memset(aired, 0, sizeof aired); ons = 0; watch = on_air; }
static void maker_start(void)
{
	for (unsigned i = 0; i < sizeof start / sizeof *start; i++) if (start[i].op != 0xfd3c) CHECK(cmd(start[i].op, start[i].p) == start[i].st);
	ask(0xfd47, "000001", NINE);
}
#define PARAMS "0022012201030700"
#define DATA "02011a0dff4c00090812020a00020f1b58"
static bool shows(const char *params, const char *data)         /* the old advertiser, on, with these, from a random address that is none of the chip's */
{
	uint8_t p[32] = { 0 }, d[32] = { 0 }; hex(params, p); d[0] = (uint8_t)hex(data, d + 1);
	const uint8_t *q = chip.val[slot(0x2006)];
	return chip.advert && !memcmp(q, p + 1, 5) && q[5] == 1 && q[13] == p[6] && !q[14] && !memcmp(chip.val[slot(0x2008)], d, 32) && chip.addr_set && memcmp(chip.addr, chip.bd, 6);
}
static uint8_t data_of(int i, const char *data)
{
	uint8_t p[33] = { (uint8_t)i };
	p[1] = (uint8_t)hex(data, p + 2);
	return tell(0xfd4b, p, 33);
}
#define TURN(x) ("0" #x "010000000000")
#define STOP "00000000000000"

/* the kind that lets a mouse have its fast link (revision b8): answers as recorded in a run that came On, 2026-12-31 */
static void t_kind24(void)
{
	revision = 0xb8; maker_begin("kind 24"); open_up();
	ask(0xfc79, "", "00b80000000000"); ask(0xfcfe, "04", "00040002000000000000");
	ask(0xfdfd, "01", NINE); ask(0xfe6e, "0001680101", NINE); ask(0xfdda, "", NINE); ask(0xfdf2, "01010000000000000101", NINE); ask(0xfe7b, "01", NINE);
	ask(0xfd23, "11040f00ffff00000c420f00ffff0e42ffff4c00ffff0000ffff4600ffff0000ffff", "0011");
	ask(0xfd23, "0a", "000a00");            /* the count belongs to it, and nothing behind it */
	ask(0xfd23, "", "0000"); is(cmd(0xfc01, "00"), 1);
	maker_start(); is(cmd(0xfd4a, PARAMS), 0); is(data_of(0, DATA), 0); is(cmd(0xfd4d, TURN(0)), 0); CHECK(shows(PARAMS, DATA));
	revision = 0x66;
}

static void t_maker(void)
{
	/* the plain look knows none of it, and says nothing of two commands the chip does not have */
	begin("plain look", true); open_up(); service_start();
	static const uint16_t theirs[] = { 0xfc79, 0xfcfe, 0xfce9, 0xfd47, 0xfd4a, 0xfd4b, 0xfd4d, 0xfd49 };
	for (int i = 0; i < 8; i++) { CHECK(cmd(theirs[i], "") == 1 && svc.nev == 6); }
	is(cmd(0x0c5a, ""), 0);

	maker_begin("maker look"); open_up();
	ask(0xfc79, "", "00660000000000"); ask(0xfcfe, "04", "00040002000000000000"); ask(0xfce9, "01ab100400", "00"); ask(0xfce9, "1e", "00");
	ask(0xfd3c, "ff3900f361c00000", NINE); ask(0xfd4e, "0001c1aa9e5d087a", NINE); is(cmd(0xfc01, "00"), 1); is(cmd(0xfca6, ""), 1);
	cmd(0x1002, ""); CHECK((svc.ev[6 + 18] & 0x0c) == 0x0c);
	maker_start(); is(cmd(0x0c5a, ""), 0); CHECK(svc.nev == 7); is(cmd(0x0c5b, "01"), 0);
	uint32_t was = chip.cmds;
	is(cmd(0xfd4d, TURN(0)), 0x0c); is(cmd(0xfd4a, PARAMS), 0); is(data_of(0, DATA), 0); CHECK(chip.cmds == was && !chip.advert);    /* nothing on the air before it is turned on */
	ask(0xfd4d, TURN(0), NINE); CHECK(shows(PARAMS, DATA) && chip.scan);       /* beside a search, byte for byte */
	was = chip.cmds; run(3000); CHECK(chip.cmds == was);
	is(data_of(0, "02011a"), 0); CHECK(shows(PARAMS, "02011a") && ons == 1);     /* other data without a pause */
	is(cmd(0xfd4a, "0040014001030500"), 0); CHECK(shows("0040014001030500", "02011a") && ons == 2);
	is(cmd(0xfd4a, "0010000001030700"), 0x12); is(cmd(0xfd4a, "0022012201010700"), 0x11); is(cmd(0xfd4a, "0022012201030701"), 0x11); is(cmd(0xfd4a, "00"), 0x12);
	is(cmd(0xfd4d, "00010100000000"), 0x11); is(cmd(0xfd4d, "08010000000000"), 0x07); CHECK(shows("0040014001030500", "02011a"));
	is(cmd(0x2006, "a000a00003000000000000000700" "00"), 0x0c); is(cmd(0x200a, "00"), 0x0c); CHECK(chip.advert);        /* the advertiser is taken */
	is(cmd(0xfd4d, STOP), 0); CHECK(!chip.advert && chip.scan); is(cmd(0xfd49, "00"), 0); is(cmd(0xfd49, "00"), 0); is(cmd(0xfd4d, TURN(0)), 0x0c);
	is(cmd(0x2006, "a000a00003000000000000000700" "00"), 0); is(cmd(0x200a, "01"), 0);  /* and free again */
	is(cmd(0xfd4a, PARAMS), 0); is(cmd(0xfd4d, TURN(0)), 0x0c); is(cmd(0x200a, "00"), 0); is(cmd(0xfd4d, TURN(0)), 0); CHECK(chip.advert);

	/* the service's own address: the chip takes none while it advertises */
	maker_begin("address"); open_up(); maker_start(); is(cmd(0xfd4a, PARAMS), 0); is(data_of(0, DATA), 0); is(cmd(0xfd4d, TURN(0)), 0);
	uint8_t own[6]; memcpy(own, chip.addr, 6); CHECK(own[5] >> 6 == 0);
	is(cmd(0x200c, "0001"), 0); is(cmd(0x2005, "c1aa9e5d087a"), 0); is(cmd(0x200c, "0101"), 0); run(50);
	CHECK(shows(PARAMS, DATA) && chip.addr[0] == 0xc1 && chip.scan && ons == 2);
	is(cmd(0x2005, "c2aa9e5d087a"), 0x0c); run(50); CHECK(shows(PARAMS, DATA) && chip.addr[0] == 0xc1);      /* the search is in its way, as ever */

	/* refusals are told, and what was before is there again */
	maker_begin("refused"); open_up(); maker_start(); is(cmd(0xfd4a, PARAMS), 0); is(data_of(0, DATA), 0);
	chip.sick = FAILS; chip.sick_op = 0x200a; is(cmd(0xfd4d, TURN(0)), 0x1f); CHECK(svc.nev == 14); run(30000); CHECK(!chip.advert && !v.advert[0].on && !restarts);
	chip.sick = 0; is(cmd(0xfd4d, TURN(0)), 0); CHECK(shows(PARAMS, DATA));
	chip.sick = FAILS; chip.sick_op = 0x2008; is(data_of(0, "02011a"), 0x1f); chip.sick = 0; run(100); CHECK(shows(PARAMS, DATA));
	chip.sick = FAILS; chip.sick_op = 0x2006; is(cmd(0xfd4a, "0040014001030500"), 0x1f); CHECK(!v.advert[0].on || shows(PARAMS, DATA)); chip.sick = 0;
	is(cmd(0xfd4a, PARAMS), 0); is(cmd(0xfd4d, TURN(0)), 0); CHECK(shows(PARAMS, DATA));
	chip.sick = FAILS; chip.sick_op = 0x200a; is(cmd(0xfd4a, "0040014001030500"), 0); CHECK(restarts == 0); chip.sick = 0;      /* cannot be turned off: a reset */
	run(3000); CHECK(restarts == 1 && shows("0040014001030500", DATA) && !svc.dead);

	/* a chip that cannot advertise while it searches or calls: those go first */
	maker_begin("one at a time"); open_up(); maker_start(); chip.single = true; is(cmd(0x200c, "0001"), 0);
	is(cmd(0xfd4a, PARAMS), 0); is(data_of(0, DATA), 0); is(cmd(0xfd4d, TURN(0)), 0); CHECK(chip.advert);
	is(cmd(0x200c, "0101"), 0); CHECK(chip.scan && !chip.advert); run(3000); CHECK(!chip.advert && chip.scan);
	is(cmd(0xfd4d, TURN(0)), 0x0c); CHECK(chip.scan);        /* no made-up yes */
	is(cmd(0x200c, "0001"), 0); is(cmd(0xfd4d, TURN(0)), 0); CHECK(shows(PARAMS, DATA));
	is(cmd(0x200c, "0101"), 0); is(cmd(0x200c, "0001"), 0); run(100); CHECK(shows(PARAMS, DATA));   /* back by itself */
	is(cmd(0x200d, "600030000000060504030201001800280000002a0000000000"), 0); CHECK(chip.le_pending && !chip.advert);
	is(cmd(0x200e, ""), 0); run(100); CHECK(shows(PARAMS, DATA) && !svc.dead);

	/* a chip that comes back and refuses any part of it is no reason to restart the service: the advert comes when the chip takes it */
	for (int i = 0; i < 6; i++) {
		static const uint16_t part[] = { 0x2006, 0x2008, 0x200a, 0x2036, 0x2037, 0x2039 };
		maker_begin("refused at the return"); open_up(); maker_start(); is(cmd(0xfd4a, PARAMS), 0); is(data_of(0, DATA), 0);
		if (i > 2) { is(cmd(0x200c, "0001"), 0); is(cmd(0x0c03, ""), 0); is(cmd(0x2041, "010001" "0030003000"), 0); is(cmd(0xfd4a, PARAMS), 0); is(data_of(0, DATA), 0); }
		is(cmd(0xfd4d, TURN(0)), 0); CHECK(i > 2 ? chip.adv[0].on : chip.advert);
		pull(); run(50); plug(); chip.sick = FAILS; chip.sick_op = part[i]; run(3000);
		CHECK(!svc.dead && !svc.hwerr && !restarts && v.advert[0].on && !chip.advert && !chip.adv[0].on);
		chip.sick = 0; run(11000); CHECK(i > 2 ? chip.adv[0].on && !chip.advert : shows(PARAMS, DATA)); CHECK(!svc.hwerr);
		pull(); run(50); plug(); chip.sick = FAILS; run(1000); CHECK(!chip.advert && !chip.adv[0].on);
		pull(); chip.sick = 0; plug(); run(500); CHECK(chip.advert || chip.adv[0].on);    /* back is back: no waiting for an old refusal */
	}
	/* macOS asks again at once, for ever (seen in 27.3: 145 times a second, half a processor): after three the refusals take their time */
	maker_begin("refused for ever"); open_up(); maker_start(); is(cmd(0xfd4a, PARAMS), 0); is(data_of(0, DATA), 0);
	chip.sick = FAILS; chip.sick_op = 0x2006; uint64_t from = now;
	for (int i = 0; i < 3; i++) is(cmd(0xfd4d, TURN(0)), 0x1f);
	CHECK(now - from < 200); from = now;
	for (int i = 0; i < 20; i++) { is(cmd(0xfd4d, TURN(0)), 0x1f); CHECK(svc.nev == 14); is(cmd(0xfd4d, STOP), 0); is(cmd(0xfd49, "00"), 0); is(cmd(0xfd4a, PARAMS), 0); is(data_of(0, DATA), 0); }
	CHECK(now - from >= 19 * 500 && now - from < 20 * 600 && !svc.dead && svc.slowest < 700);
	chip.sick = 0; is(cmd(0xfd4d, TURN(0)), 0); CHECK(shows(PARAMS, DATA)); is(cmd(0xfd4d, STOP), 0);
	chip.sick = FAILS; chip.sick_op = 0x200a; from = now; is(cmd(0xfd4d, TURN(0)), 0x1f); is(cmd(0xfd4d, TURN(0)), 0x1f); CHECK(now - from < 200); chip.sick = 0;      /* and forgotten once it went well */

	/* one that never answers a part of it is not reset for ever because of that: it is left alone about it, macOS hears a no, and the rest works */
	for (int i = 0; i < 4; i++) {
		static const uint16_t part[] = { 0x2006, 0x200a, 0x2036, 0x2039 };
		maker_begin("silent about adverts"); open_up(); maker_start(); is(cmd(0x200c, "0001"), 0);
		if (i > 1) { is(cmd(0x0c03, ""), 0); is(cmd(0x2041, "010001" "0030003000"), 0); }
		chip.sick = SILENT; chip.sick_op = part[i];
		for (int k = 0; k < 30; k++) { cmd(0xfd49, "00"); cmd(0xfd4a, PARAMS); data_of(0, DATA); cmd(0xfd4d, TURN(0)); run(1000); if (restarts) { restarts = 0; pull(); run(50); plug(); run(500); } }
		uint32_t r = chip.resets, n = notes[BTV_N_SETTING], c = chip.cmds; restarts = 0;
		is(cmd(0xfd4d, TURN(0)), 1); run(60000); CHECK(!restarts && !svc.dead && !svc.hwerr && chip.resets == r && chip.cmds <= c + 3 && notes[BTV_N_SETTING] <= n + 1);
		if (i < 2) { is(cmd(0x200c, "0101"), 0); CHECK(chip.scan); }
		pull(); is(cmd(0xfd4d, TURN(0)), 1); plug(); run(500); is(cmd(0xfd4d, TURN(0)), 1); CHECK(!restarts);   /* nor is it promised while it is away */
	}

	/* the same for an advert that was on, while macOS has something else to ask each time (seen in 27.3: a new reset every 16 s) */
	maker_begin("silent, and more to do"); open_up(); maker_start(); is(cmd(0xfd4a, PARAMS), 0); is(data_of(0, DATA), 0); is(cmd(0xfd4d, TURN(0)), 0);
	pull(); run(50); chip.sick = SILENT; chip.sick_op = 0x200a; uint32_t times = 0;
	cmd(0x0405, "01020304050618cc0100000001"); plug(); run(100); link_up(&chip, 0, false, (const uint8_t[6]){ 1, 2, 3, 4, 5, 6 });
	for (int k = 0; k < 300; k++) { run(1000); cmd(0xfd4d, TURN(0)); if (restarts) { restarts = 0; times++; pull(); run(50); cmd(0x0405, "01020304050618cc0100000001"); plug(); run(100); link_up(&chip, 0, false, (const uint8_t[6]){ 1, 2, 3, 4, 5, 6 }); } }
	CHECK(times <= 3 && !svc.dead && !svc.hwerr); uint32_t said = notes[BTV_N_SETTING]; run(600000); CHECK(!restarts && notes[BTV_N_SETTING] == said);

	/* the same chip comes back while macOS searches: the advert waits, and other data for it are no reason to forget it */
	maker_begin("waits"); open_up(); maker_start(); is(cmd(0xfd4a, PARAMS), 0); is(data_of(0, DATA), 0); is(cmd(0x200c, "0001"), 0); is(cmd(0xfd4d, TURN(0)), 0);
	pull(); is(cmd(0x200c, "0101"), 0); chip.single = true; plug(); run(200); CHECK(chip.scan && !chip.advert); is(data_of(0, "02011a"), 0); CHECK(v.advert[0].on);
	is(cmd(0x200c, "0001"), 0); run(100); CHECK(shows(PARAMS, "02011a"));

	/* one advertiser, three adverts */
	maker_begin("in turn"); open_up(); maker_start();
	is(cmd(0xfd4a, PARAMS), 0); is(cmd(0xfd4a, "0222012201030700"), 0); is(cmd(0xfd4a, "0540014001030700"), 0);
	is(data_of(0, "05ff00010203"), 0); is(data_of(2, "05ff02010203"), 0); is(data_of(5, "05ff05010203"), 0);
	is(cmd(0xfd4d, TURN(0)), 0); is(cmd(0xfd4d, TURN(2)), 0); is(cmd(0xfd4d, TURN(5)), 0); run(12000);
	CHECK(aired[0] >= 3 && aired[2] >= 3 && aired[5] >= 3 && aired[0] + aired[2] + aired[5] < 18 && !aired[1]);
	is(cmd(0xfd4d, STOP), 0); is(cmd(0xfd4d, "02000000000000"), 0); run(1500); was = aired[5]; run(5000); CHECK(aired[5] == was && shows("0540014001030700", "05ff05010203"));

	/* no chip, a chip that comes, sleeps, falls silent; Off and On; a service that ends */
	maker_begin("comes and goes"); open_up(); maker_start(); pull();
	is(cmd(0xfd4a, PARAMS), 0); is(data_of(0, DATA), 0); ask(0xfd4d, TURN(0), NINE); is(cmd(0x0c5a, ""), 0); is(cmd(0x2005, "c1aa9e5d087a"), 0x0c); plug(); run(200); CHECK(shows(PARAMS, DATA) && chip.scan);
	pull(); is(data_of(0, "02011a"), 0); run(5000); plug(); run(200); CHECK(shows(PARAMS, "02011a"));
	pull(); is(cmd(0xfd4d, STOP), 0); plug(); run(200); CHECK(!chip.advert); is(cmd(0xfd4d, TURN(0)), 0); CHECK(chip.advert);
	for (int i = 0; i < 60; i++) {                          /* gone in the middle of it, at every moment */
		uint8_t c[10] = { 0x4d, 0xfd, 7, 0, (uint8_t)!(i & 1) };
		say(c, 10); run((uint32_t)i % 12); pull(); run(20); CHECK(!svc.waits && !svc.dead); is(svc.st, 0); plug(); run(200); CHECK(chip.advert == !(i & 1));
	}
	is(cmd(0xfd4d, TURN(0)), 0); chip.sick_op = 0x2008; chip.sick = SILENT_ONCE; is(data_of(0, DATA), 0); run(5000); CHECK(shows(PARAMS, DATA) && restarts == 1);
	BTV(btv_host_close(&v, now)); run(500); CHECK(!chip.advert && !chip.scan); BTV(btv_host_open(&v, now)); svc.waits = 0;
	maker_start(); run(2000); CHECK(!chip.advert); is(cmd(0xfd4a, PARAMS), 0); is(data_of(0, DATA), 0); is(cmd(0xfd4d, TURN(0)), 0); CHECK(shows(PARAMS, DATA));
	is(cmd(0x0c03, ""), 0); run(2000); CHECK(!chip.advert);

	/* with a connection: one silence does not cost it */
	maker_begin("beside a connection"); open_up(); maker_start(); is(cmd(0xfd4a, PARAMS), 0); is(data_of(0, DATA), 0);
	is(cmd(0x0405, "01020304050618cc0000000001"), 0); chip.page_pending = 0; link_up(&chip, 1, false, chip.page); run(10); CHECK(svc.link[0x41]);
	chip.sick_op = 0x200a; chip.sick = SILENT_ONCE; is(cmd(0xfd4d, TURN(0)), 0); CHECK(shows(PARAMS, DATA) && svc.link[0x41] && !restarts);

	/* somebody connects to one that allows it: over, as with any chip */
	maker_begin("connected to"); open_up(); maker_start(); is(cmd(0xfd4a, "0022012201000700"), 0); is(data_of(0, DATA), 0); is(cmd(0xfd4d, TURN(0)), 0); chip.advert = 0;
	{ uint8_t e[21] = { 0x3e, 19, 1, 0, 0x42, 0, 1, 1, 9, 9, 9, 9, 9, 9 }; chip.link[2].on = chip.link[2].le = true; chip_says(&chip, e, 21); }
	run(3000); CHECK(svc.link[0x42] && !chip.advert); is(cmd(0xfd4d, TURN(0)), 0); CHECK(chip.advert);

	/* a chip without the two commands for faulty sound: not asked, also when it comes back */
	maker_begin("no 0c5a"); open_up(); maker_start(); chip.sick_op = 0x0c5b; chip.sick = UNLISTED; pull(); plug(); run(500); BTV(btv_host_close(&v, now)); BTV(btv_host_open(&v, now)); svc.waits = 0;
	cmd(0x1002, ""); CHECK((svc.ev[6 + 18] & 0x0c) == 0x0c); maker_start(); is(cmd(0x0c5b, "01"), 0); is(cmd(0x0c5a, ""), 0); CHECK(svc.ev[6] == 1);
	svc.hwerr = 0; pull(); plug(); run(500); CHECK(!svc.hwerr);

	/* a service that uses the new commands: ours are of the same kind */
	maker_begin("with sets"); open_up(); is(cmd(0x0c03, ""), 0); is(cmd(0x2041, "0100010060003000"), 0); is(cmd(0x2042, "010000000000"), 0);
	is(cmd(0xfd4a, PARAMS), 0); is(data_of(0, DATA), 0); is(cmd(0xfd4d, TURN(0)), 0);
	CHECK(chip.adv[0].on && chip.adv[0].own == 1 && chip.adv[0].addr && chip.adv[0].ndata == 17 && chip.xscan && !chip.legacy);
	{ uint8_t d[17]; hex(DATA, d); CHECK(!memcmp(chip.adv[0].data, d, 17)); }
	is(cmd(0xfd4a, "0322012201030700"), 0); is(data_of(3, "05ff03010203"), 0); is(cmd(0xfd4d, TURN(3)), 0); CHECK(chip.adv[0].on && chip.adv[3].on);
	is(cmd(0xfd4a, "0422012201030700"), 0); is(cmd(0xfd4d, TURN(4)), 0x07); run(12000); CHECK(!chip.adv[1].params && chip.adv[0].on && chip.adv[3].on);       /* more than it has room for */
	is(cmd(0x2036, "01000000a00000a0000007000000000000000000000001000100"), 0x0c); is(cmd(0x203d, ""), 0x0c);
	pull(); run(100); plug(); run(300); CHECK(chip.adv[0].on && chip.adv[3].on && chip.xscan);
	{ uint8_t e[8] = { 0x3e, 6, 0x12, 0, 3, 0x40, 0, 0 }; chip.adv[3].on = false; chip_says(&chip, e, 8); } run(3000); CHECK(!chip.adv[3].on && !svc.le[0x12]);
	is(cmd(0xfd4d, STOP), 0); is(cmd(0xfd49, "00"), 0); is(cmd(0xfd49, "03"), 0); CHECK(!chip.adv[0].params && !chip.adv[3].params && !svc.dead);
	watch = NULL;
}

/* any order: at the end the air shows what the service was told */
static void t_maker_random(int rounds)
{
	for (int r = 0; r < rounds; r++) {
		seed0 = rng; maker_begin("maker look, random"); open_up(); maker_start(); chip.single = rnd(4) == 0;
		for (int i = 0, steps = 10 + (int)rnd(120); i < steps; i++) {
			uint32_t k = rnd(3); uint8_t p[33] = { (uint8_t)k };
			switch (rnd(12)) {
			case 0: if (chip.there) pull(); else { bool s = chip.single; plug(); chip.single = s; } break;
			case 1: run(rnd(3) ? rnd(30) : 3000); break;
			case 2: case 3: p[1] = p[3] = (uint8_t)(0x20 + rnd(200)); p[5] = 3; p[6] = 7; if (!tell(0xfd4a, p, 8)) memcpy(wish[k].params, p + 1, 6); break;
			case 4: case 5: p[1] = (uint8_t)(3 + rnd(29)); p[2] = 2; p[3] = 0xff; p[4] = (uint8_t)k; for (int j = 5; j < p[1] + 2; j++) p[j] = (uint8_t)rnd(256);
				if (p[1] < 4) p[1] = 4;
				if (!tell(0xfd4b, p, 33)) { memset(wish[k].d, 0, 32); memcpy(wish[k].d, p + 1, 1u + p[1]); } break;
			case 6: case 7: p[1] = 1; if (!tell(0xfd4d, p, 7)) wish[k].on = 1; break;
			case 8: if (!tell(0xfd4d, p, 7)) wish[k].on = 0; else CHECK(!"no is no answer to that"); break;
			case 9: is(tell(0xfd49, p, 1), 0); memset(&wish[k], 0, sizeof wish[k]); break;
			case 10: is(cmd(0x200c, rnd(2) ? "0101" : "0001"), 0); break;
			case 11: { uint8_t a[6] = { (uint8_t)rnd(256), 2, 3, 4, 5, 0x47 }; tell(0x2005, a, 6); break; }
			}
			for (int j = 0; j < 8; j++) if (v.advert[j].on != wish[j].on) fprintf(stderr, "step %d advert %d: on %u, told %u; there %d single %d hold %u busy %u last %06x\n", i, j, v.advert[j].on, wish[j].on, chip.there, chip.single, v.hold, v.busy, last_setting);
			for (int j = 0; j < 8; j++) CHECK(v.advert[j].on == wish[j].on);
		}
		if (!chip.there) plug();
		is(cmd(0x200c, "0001"), 0); run(200); memset(aired, 0, sizeof aired);
		int on = 0, which = 0; for (int j = 0; j < 8; j++) if (wish[j].on) on++, which = j;
		CHECK(chip.advert == !!on);
		if (on == 1) { const uint8_t *q = chip.val[slot(0x2006)]; CHECK(!memcmp(q, wish[which].params, 5) && q[5] == 1 && q[13] == 7 && !memcmp(chip.val[slot(0x2008)], wish[which].d, 32)); }
		if (on > 1) { run(20000); for (int j = 0; j < 8; j++) if (wish[j].d[0]) CHECK(!!aired[j] == wish[j].on); }
		if (restarts || chip.refusals || svc.hwerr) fprintf(stderr, "%u restarts, %u refusals, %u errors, last setting %06x\n", restarts, chip.refusals, svc.hwerr, last_setting);
		CHECK(!restarts && !svc.dead && !chip.refusals && !svc.hwerr);
	}
	watch = NULL; seed0 = 0;
}

/* any order of commands, answers, losses, returns, and things that happen on the air */
static void t_random(int rounds)
{
	static const uint16_t skip[] = { 0x0c03, 0x0c35, 0x0c2c, 0x0c49, 0x2044, 0x2062, 0x2068, 0x206b, 0x2005, 0x0401, 0x0402, 0x0405, 0x0408, 0x0419, 0x200d, 0x2043, 0x200e };
	for (int r = 0; r < rounds; r++) {
		seed0 = rng; begin("random", rnd(4)); open_up(); chip_new(&ideal, false, 0x10); following = true;
		bool newer = rnd(2); uint32_t errs = 0; tells(0x0c03, "");
		for (int i = 0, steps = 20 + (int)rnd(150); i < steps; i++) {
			uint8_t p[255]; const struct cmd *t = &cmds[rnd(sizeof cmds / sizeof *cmds)]; bool skipped = false;
			for (unsigned k = 0; k < sizeof p; k++) p[k] = (uint8_t)rnd(256);
			for (unsigned k = 0; k < sizeof skip / sizeof *skip; k++) skipped |= t->op == skip[k];
			uint32_t n = t->plen & 255;
			switch (rnd(12)) {
			case 0: if (chip.there) pull(); else plug(); break;
			case 1: if (chip.there) { pull(); run(rnd(20)); plug(); run(rnd(60)); } break;
			case 2: run(rnd(3) ? rnd(30) : 3000); break;
			case 3: tells(0x0401, "338b9e0400"); break;
			case 4: if (chip.inquiry && chip.there) { static const uint8_t e[3] = { 1, 1, 0 }; chip.inquiry = 0; chip_says(&chip, e, 3); } break;
			case 5: { uint8_t own[7] = { 0 }; own[5] = 0xc0; own[0] = (uint8_t)rnd(256); if (!newer) tell(0x2005, own, 6); break; }
			case 6: { static const char *on[] = { "00", "01" }; tells(newer ? 0x2041 : rnd(2) ? 0x200b : 0x2006, newer ? "0100010060003000" : "00000000000000"); (void)on; break; }
			case 7: if (newer) tells(0x2042, rnd(2) ? "010000000000" : "000000000000"); else if (rnd(2)) tells(0x200c, rnd(2) ? "0101" : "0001"); else tells(0x200a, rnd(2) ? "01" : "00"); break;
			case 8: { uint8_t a[13] = { (uint8_t)rnd(3), 2, 3, 4, 5, 6, 0x18, 0xcc, 1, 0, 0, 0, 1 }; tell(0x0405, a, 13); break; }
			case 9: if (chip.page_pending && chip.there) { int k = (int)rnd(7); chip.page_pending = 0; if (!chip.link[k].on) link_up(&chip, k, false, chip.page); } break;
			case 10: { int k = (int)rnd(8); if (chip.link[k].on && chip.there) { chip.link[k].on = false; ends(0x40 + k); } break; }
			case 11: if (!skipped) {
				if (t->op >> 10 == 8 && (t->op & 0x3ff) >= 6 && (t->op & 0x3ff) <= 14 && newer) break;
				if (t->op >= 0x2035 && t->op <= 0x2045 && !newer) break;
				if (t->op == 0x2035 || t->op == 0x2036 || t->op == 0x2037 || t->op == 0x203c) p[0] &= 3;
				if (t->op == 0x2035) p[6] &= 0x3f;
				if (t->op == 0x2037) { p[1] = 3; p[3] = (uint8_t)rnd(32); n = 4u + p[3]; }
				if (t->op == 0x2039) { p[0] = (uint8_t)rnd(2); p[1] = 1; p[2] = (uint8_t)rnd(4); n = 6; }
				if (t->op == 0x2042 || t->op == 0x200c || t->op == 0x200a) p[0] &= 1;
				if (t->op == 0x0c11) { p[0] = 1; n = 23; if (ideal.nkeys > 5) break; }
				if (t->op == 0x0c05) { p[0] = (uint8_t)rnd(2); n = p[0] ? 2 : 1; p[1] = 0; }
				if (t->op == 0x0c3a) { p[0] = 1; n = 4; }
				if (t->plen & VAR && t->op >= 0x2050) break;
				if (t->op != 0x200c && !rnd(20)) n = rnd(255), following = false;
				if (following || !(t->plen & VAR ? n >= (t->plen & 255u) : n == t->plen)) tell(t->op, p, n);
				following = true;
				}
				break;
			}
			CHECK(!svc.dead);
			if (svc.hwerr != errs) { fprintf(stderr, "refused while given again: %06x\n", last_setting); CHECK(!"a hardware error without a reason"); }
		}
		if (!chip.there) plug();
		run(1000); CHECK(!svc.waits && v.state == 2 && !restarts && !svc.dead && !chip.refusals);
		same(&ideal, &chip);
	}
	following = false; seed0 = 0;
}

/* calls in 16 kHz: only in the maker look, only when the link is "transparent"; everything else passes as it is */
static void call_up(uint8_t h, uint8_t st, uint8_t air)
{
	uint8_t e[19] = { 0x2c, 17, st, h, 0, 1, 2, 3, 4, 5, 6, 2, 12, 4, 60, 0, 60, 0, air };
	if (!st) chip.link[h & 7].on = chip.link[h & 7].sco = true;
	chip_says(&chip, e, 19); run(5);
}
static uint32_t speak(uint8_t h, int packets)          /* as macOS sends it: 3 + 96 bytes every 3 ms, here a tone of 500 Hz; returns the loudest sample that came back */
{
	uint32_t most = 0, had = svc.sco;
	for (int i = 0; i < packets; i++) {
		uint8_t b[99] = { h, 0, 96 };
		for (int k = 0; k < 48; k++) { int s = (i * 48 + k) % 32, x = (s < 16 ? s - 8 : 24 - s) * 1000; b[3 + 2 * k] = (uint8_t)x; b[4 + 2 * k] = (uint8_t)(x >> 8); }
		BTV(btv_host(&v, BTV_SCO, b, 99, now)); run(3);
		if (svc.sco != had) { CHECK(svc.nacl == 99 && svc.data[0] == h && !svc.data[1] && svc.data[2] == 96); for (int k = 0; k < 48; k++) { int x = (int16_t)le16(svc.data + 3 + 2 * k); most = (uint32_t)abs(x) > most ? (uint32_t)abs(x) : most; } }
	}
	return most;
}
static void call_begin(bool look, const char *name)
{
	static const uint8_t phone[6] = { 1, 2, 3, 4, 5, 6 };
	if (look) maker_begin(name); else begin(name, true);
	loop = false; open_up(); if (look) maker_start(); else service_start();
	CHECK(cmd(0x0405, "01020304050618cc0100000001") == 0); link_up(&chip, 0, false, phone); run(5);
	CHECK(cmd(0x0428, "4000401f0000401f00000c0063000280" "03") == 0);
}
static void setting(int sizes, uint8_t want, uint8_t bytes)     /* one setting for each bit: 0, 9, 17, 25, 33, 49, 63 */
{
	static const uint8_t size[7] = { 0, 9, 17, 25, 33, 49, 63 };
	uint8_t d[400] = { 9, 2, 0, 0, 2, 1, 0, 0xe0, 50, 9, 4, 0, 0, 3, 0xe0, 1, 1, 0, 7, 5, 0x81, 3, 16, 0, 1, 7, 5, 2, 2, 64, 0, 1, 7, 5, 0x82, 2, 64, 0, 1 }, got; uint32_t n = 39;
	for (uint8_t i = 0; i < 7; i++) if (sizes >> i & 1) { uint8_t s[23] = { 9, 4, 1, i, 2, 0xe0, 1, 1, 0, 7, 5, 3, 1, size[i], 0, 1, 7, 5, 0x83, 1, size[i], 0, 1 }; memcpy(d + n, s, 23); n += 23; }
	d[2] = (uint8_t)n; CHECK(btv_voice_setting(d, n, &got) == want && got == bytes);
	uint8_t *cut = malloc(n);                               /* cut off anywhere, and with nonsense in it */
	for (uint32_t k = 0; k < n; k++) { uint8_t *e = cut + n - k; memcpy(e, d, k); (void)btv_voice_setting(e, k, &got); }
	for (int k = 0; k < 2000; k++) { memcpy(cut, d, n); for (int j = 0; j < 4; j++) cut[rnd(n)] = (uint8_t)rnd(256); (void)btv_voice_setting(cut, n, &got); CHECK(got == 24 || got == 60); }
	free(cut);
}
static void t_call(void)
{
	setting(0x7f, 6, 60); setting(0x3f, 1, 24); setting(0x3d, 2, 24); setting(0x01, 0, 24); setting(0x41, 6, 60); setting(0, 0, 24); CHECK(btv_voice_setting(NULL, 0, (uint8_t[1]){ 0 }) == 0);
	/* telephone quality, and any look but the maker's: byte for byte */
	for (int i = 0; i < 3; i++) {
		call_begin(i > 0, "a call as ever"); btv_piece(&v, 60); call_up(0x47, 0, i == 2 ? 2 : i ? 0 : 3); CHECK(svc.link[0x47] && !btv_wide(&v));
		uint32_t n = voices, s = svc.sco; data(BTV_SCO, 0x47, 48, true); run(2); CHECK(voices == n + 1 && nvoice == 51 && voice[4] == 7 && voice[50] == (uint8_t)(47 * 7));
		data(BTV_SCO, 0x47, 48, false); run(5); CHECK(svc.sco == s + 1 && svc.nacl == 51 && svc.data[4] == 7);
	}
	for (int with = 24; with <= 60; with += 36) {
		call_begin(true, "a call in 16 kHz"); btv_piece(&v, (uint8_t)with); CHECK(cmd(0xfc7e, "010200") == 0);
		call_up(0x47, 0x0d, 3); CHECK(!btv_wide(&v)); CHECK(cmd(0x0428, "4000401f0000401f00000c006300028003") == 0);     /* refused; asked again */
		call_up(0x47, 0, 3); CHECK(svc.link[0x47] && btv_wide(&v));
		loop = true; uint32_t n = voices, s = svc.sco, most = speak(0x47, 200);
		CHECK(voices - n == 200u * 24 / (uint32_t)with && nvoice == 3u + (uint32_t)with && voice[0] == 0x47 && !voice[1] && voice[2] == with);
		CHECK(svc.sco - s >= 194 && svc.sco - s <= 200 && most > 7000 && most < 9000 && !notes[BTV_N_NONSENSE]);
		CHECK(!v.call.n_filled && !v.call.n_odd && !v.call.n_thin);
		/* the service counts its own packets */
		uint8_t nocp[7] = { 0x13, 5, 1, 0x47, 0, 1, 0 }; uint32_t c = svc.count[0x13]; chip_says(&chip, nocp, 7); run(5); CHECK(svc.count[0x13] == c + 1 && le16(svc.last + 5) == 200);
		/* a second one: the coder is taken, so nothing at all is heard of it, never noise */
		chip.link[6].on = true; CHECK(cmd(0x0428, "4000401f0000401f00000c006300028003") == 0); call_up(0x46, 0, 3); n = voices; s = svc.sco;
		data(BTV_SCO, 0x46, 96, true); data(BTV_SCO, 0x46, 60, false); run(5); CHECK(voices == n && svc.sco == s);
		ends(0x46); run(5); CHECK(btv_wide(&v)); CHECK(speak(0x47, 50) > 7000);
		/* how it ends: hung up, chip gone, service gone; each time the next call starts new */
		for (int how = 0; how < 3; how++) {
			loop = true; CHECK(speak(0x47, 33) > (how ? 7000u : 0u));
			if (how == 0) { ends(0x47); run(5); }
			if (how == 1) { BTV(btv_chip_lost(&v, now)); CHECK(!btv_wide(&v)); run(5); }
			if (how == 2) { BTV(btv_host_close(&v, now)); }
			CHECK(!btv_wide(&v)); n = voices; s = svc.sco;
			uint8_t late[99] = { 0x47, 0, 96 }; BTV(btv_host(&v, BTV_SCO, late, 99, now)); if (how != 1) BTV(btv_chip(&v, BTV_SCO, late, 63, now)); run(5);
			CHECK(voices == n && svc.sco == s && !svc.dead);
			if (how == 2) break;
			call_begin(true, "a call in 16 kHz, the next one"); btv_piece(&v, (uint8_t)with); call_up(0x47, 0, 3); CHECK(btv_wide(&v) && !v.call.n_down && !v.call.seq);
		}
		loop = false;
	}
	/* a call ends in the middle of a packet: sound is never sent again, so that says nothing about the chip, and the next call is whole */
	for (int i = 0; i < 12; i++) {
		if (!i) call_begin(true, "calls that end in the middle of a packet");
		uint32_t n = notes[BTV_N_NONSENSE], r = restarts; call_up(0x47, 0, 3); loop = true; CHECK(speak(0x47, 40) > 7000 && notes[BTV_N_NONSENSE] == n && restarts == r && !v.call.n_odd);
		uint8_t half[9] = { 0x47, 0, 24, 1, 8, 0xad }; BTV(btv_chip(&v, BTV_SCO, half, 9, now)); ends(0x47); run(250); loop = false;
	}
	/* anything for sound, in any pieces */
	call_begin(true, "a call full of rubbish"); call_up(0x47, 0, 3);
	for (int i = 0; i < 3000; i++) { uint8_t b[258] = { 0x47, (uint8_t)(rnd(4) << 4), (uint8_t)rnd(256) }; for (int k = 3; k < 258; k++) b[k] = (uint8_t)rnd(256); if (rnd(2)) BTV(btv_chip(&v, BTV_SCO, b, 3u + b[2], now)); else BTV(btv_host(&v, BTV_SCO, b, 3u + b[2], now)); run(rnd(9)); }
	CHECK(btv_wide(&v) && !svc.dead && svc.nacl == 99);
}

/* the numbers of a call have to tell who ended it and whose sound had holes */
static void t_voice(void)
{
	for (int look = 0; look < 2; look++)
		for (int how = 0; how < 5; how++) {
			uint32_t n = overs, had;
			call_begin(look, "the numbers of a call"); btv_piece(&v, 60); call_up(0x47, 0, look ? 3 : 2); loop = true;
			CHECK(btv_wide(&v) == look); had = svc.sco;
			speak(0x47, 100); run(200); speak(0x47, 100); run(20); loop = false;
			CHECK(overs == n);
			if (how == 0) ends(0x47);
			if (how == 1) { uint8_t b[6] = { 6, 4, 3, 0x47, 0, 0x15 }; say(b, 6); run(2); ends(0x47); }
			if (how == 2) { uint8_t b[6] = { 6, 4, 3, 0x40, 0, 0x15 }; say(b, 6); run(2); ends(0x47); }
			if (how == 3) BTV(btv_chip_lost(&v, now));
			if (how == 4) BTV(btv_host_close(&v, now));
			run(how == 4 ? 0 : 20);
			static const uint8_t by[] = { BTV_BY_AIR, BTV_BY_SERVICE, BTV_BY_SERVICE, BTV_BY_LOST, BTV_BY_CLOSE }, why[] = { 0x13, 0x15, 0x15, 0x08, 0 };
			CHECK(overs == n + 1 && last.by == by[how] && last.reason == why[how] && last.coded == look);
			CHECK(last.down.packets == 200 && last.down.bytes == 19200 && last.down.pause >= 200 && last.down.pause <= 210 && last.down.at > 490 && last.down.at < 520);
			CHECK(last.up.packets == svc.sco - had && last.up.packets > 190 && last.up.bytes == 96 * last.up.packets && last.up.pause >= 190 && last.up.pause <= 215 && last.up.at > 480 && last.up.at < 530);
			CHECK(last.ms >= last.up.last + 10 && last.ms < 860 && last.got == (look ? 80u : 200u) && !last.bad);
		}
	/* what the chip marks as wrong is counted, and the next call begins at nothing */
	call_begin(false, "a call with marks"); call_up(0x47, 0, 2);
	for (int i = 0; i < 9; i++) { uint8_t b[51] = { 0x47, (uint8_t)(i % 3 << 4), 48 }; BTV(btv_chip(&v, BTV_SCO, b, 51, now)); run(3); }
	ends(0x47); run(5); CHECK(last.got == 9 && last.bad == 6 && last.up.packets == 9 && !last.down.packets);
	call_up(0x47, 0, 2); run(50); ends(0x47); run(5); CHECK(!last.got && !last.bad && !last.up.packets && last.ms >= 50 && last.ms < 80 && last.by == BTV_BY_AIR);
}
/* A headset's offer of 16 kHz with an adapter that can't carry it: bac.h, tested by itself in test_bac.c; here that it is asked at the right time. Whole packets as the
   controller gives them: the channel for RFCOMM is opened by the headset, its first line, its offer. Returns the codec named second as the service saw it */
static char offered(uint16_t h)
{
	uint8_t ask[] = { 8, 0, 1, 0, 2, 1, 4, 0, 3, 0, 0x99, 0 }, yes[] = { 12, 0, 1, 0, 3, 1, 8, 0, 0x41, 0, 0x99, 0, 0, 0, 0, 0 };
	uint8_t first[] = "\x0f\0\x41\0\x2b\xef\x17" "AT+BRSF=63\r" "\x77", offer[] = "\x0f\0\x41\0\x2b\xef\x17" "AT+BAC=1,2\r" "\x77";
	struct { bool down; uint8_t *b; uint32_t n; } m[] = { { false, ask, sizeof ask }, { true, yes, sizeof yes }, { false, first, sizeof first - 1 }, { false, offer, sizeof offer - 1 } };
	first[0] = (uint8_t)(sizeof first - 1 - 4); offer[0] = (uint8_t)(sizeof offer - 1 - 4);
	first[6] = (uint8_t)((first[0] - 4) << 1 | 1); offer[6] = (uint8_t)((offer[0] - 4) << 1 | 1);
	for (int i = 0; i < 4; i++) {
		uint8_t b[64] = { (uint8_t)h, (uint8_t)(h >> 8 | 0x20), (uint8_t)m[i].n, 0 }; memcpy(b + 4, m[i].b, m[i].n);
		if (m[i].down) BTV(btv_host(&v, BTV_ACL, b, m[i].n + 4, now)); else put(2, BTV_ACL, b, m[i].n + 4, 1);
		run(5);
		if (!m[i].down) { CHECK(svc.nacl == m[i].n + 4); uint8_t d[64]; memcpy(d, svc.data, svc.nacl); if (i == 3) d[20] = b[20]; CHECK(!memcmp(d, b, svc.nacl)); }
	}
	return (char)svc.data[20];
}
static void t_narrow(void)
{
	static const uint8_t lacks[] = { 0, 1, 20, 32, 46 }, phone[6] = { 1, 2, 3, 4, 5, 6 };
	#define UP() do { open_up(); if (v.maker) maker_start(); else service_start(); link_up(&chip, 0, false, phone); run(5); } while (0)
	for (unsigned i = 0; i < sizeof lacks; i++) {
		maker_begin("who can't carry 16 kHz"); chip.lacks = lacks[i]; UP();
		CHECK(offered(0x40) == (i ? '1' : '2') && notes[BTV_N_NARROW] == !!i && !svc.dead);
		ends(0x40); run(5); link_up(&chip, 0, false, phone); run(5);            /* the same number, a new connection: nothing is left of the old one */
		uint8_t o[] = "\x40\x20\x13\0\x0f\0\x41\0\x2b\xef\x17" "AT+BAC=1,2\r" "\x77"; o[4] = 15; o[10] = 23; put(2, BTV_ACL, o, 23, 1); run(5); CHECK(svc.data[20] == '2');
		CHECK(offered(0x40) == (i ? '1' : '2'));
		begin("who can't carry 16 kHz, plain look", true); chip.lacks = lacks[i]; UP(); CHECK(offered(0x40) == '2' && !notes[BTV_N_NARROW]);
	}
	maker_begin("no USB setting for 16 kHz"); BTV(btv_no_wide(&v, true)); UP(); CHECK(offered(0x40) == '1');
	/* another adapter in its place: what counts is the one that is there */
	for (int first = 0; first < 2; first++) {
		maker_begin("16 kHz, another adapter"); chip.lacks = first ? 20 : 0; UP(); CHECK(offered(0x40) == (first ? '1' : '2'));
		pull(); run(500); chip_new(&chip, true, 0x77); chip.lacks = first ? 0 : 20; plug(); run(3000); CHECK(!svc.dead);
		link_up(&chip, 0, false, phone); run(5); CHECK(offered(0x40) == (first ? '2' : '1'));
	}
	/* a link of Bluetooth LE is none of this */
	maker_begin("16 kHz, LE"); chip.lacks = 20; UP(); CHECK(cmd(0x200d, "60003000000109080706050400180028000000480000000000") == 0); link_up(&chip, 1, true, (const uint8_t[6]){ 9, 8, 7, 6, 5, 4 }); run(5); CHECK(offered(0x41) == '2' && offered(0x40) == '1');
	#undef UP
}

int main(int argc, char **argv)
{
	int rounds = argc > 1 ? atoi(argv[1]) : 300;
	if (argc > 2) rng = strtoull(argv[2], NULL, 0);
	seed0 = rng;
	if (argc > 2) { t_random(rounds); return 0; }  /* one that failed, again */
	t_intel();
	t_lists();
	t_insists();
	t_own_ages();
	t_own_beside_a_call();
	t_own_fails();
	t_silence();
	t_absent();
	t_truth();
	t_together();
	t_connections(); t_secret();
	t_ends(); t_sleeps(); t_spared(); t_rules();
	t_mad();
	t_reopen();
	t_call(); t_voice(); t_narrow(); t_maker(); t_kind24(); t_maker_random(rounds);
	t_random(rounds);
	forget(0); forget(1); forget(2);
	printf("btv: %lu checks\n", checks);
	return 0;
}
