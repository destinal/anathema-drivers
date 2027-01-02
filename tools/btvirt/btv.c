/* SPDX-License-Identifier: MIT */
/*
 * With no chip there, the adapter behaves like a healthy one in an empty room: every command gets the answer the specification
 * asks for, searches find nothing, connections are not reached. What the service set is remembered and given to the chip that
 * comes. A chip gets one command at a time and is believed only as far as its bytes make sense.
 */
#include "btv.h"
#include <string.h>
#include "btv_table.h"

enum { GONE, UP, READY };                       /* v->state */
#define DEEP __attribute__((noinline))          /* kernel stack: inlined, these would lie on it all at once (test: ./depth.py) */

enum { P_RESET, P_ID, P_FETCH, P_RESET2, P_REPLAY, P_LAST, P_PEND };    /* v->phase while UP */
enum { THEIRS, MINE, OWN, UNHEARD, PROBE, ADVERT };     /* whose a command is. ADVERT: what an advert of the maker look needs. OWN: for the random address. UNHEARD: its answer interests nobody any more. PROBE: only that it answers */
enum { T_ACL, T_LE, T_SCO };
enum { NONE = 0xffffffff, REFUSED_OP = 0xffff };
enum { CMD_MS = 2000, RESET_MS = 3000, HELD_MS = 2500, PIECE_MS = 200, PER_SECOND = 2000, BADS = 8, AGAIN_MS = 30000,
       CLEAN_MS = 1000, TURN_MS = 1000, ADVERT_MS = 10000, NOES = 3, NO_MS = 500,
       ADDRESS_MS = 15 * 60000 /* the age at which the specification recommends a new private address */ };
#define NEVER (~0ull)

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void put16(uint8_t *p, uint32_t x) { p[0] = (uint8_t)x; p[1] = (uint8_t)(x >> 8); }
static uint32_t min32(uint32_t a, uint32_t b) { return a < b ? a : b; }
static void note(struct btv *v, int code, uint32_t value) { if (v->ops->note) v->ops->note(v->ctx, code, value); }
static bool pump(struct btv *v);
static void fail(struct btv *v);
static void emulate(struct btv *v, const uint8_t *c);
static uint32_t advert_next(struct btv *v, uint8_t *c);

static const struct cmd *find(uint16_t op)
{
	unsigned a = 0, b = sizeof cmds / sizeof *cmds;
	while (a < b) {
		unsigned m = (a + b) / 2;
		if (cmds[m].op == op)
			return &cmds[m];
		if (cmds[m].op < op)
			a = m + 1;
		else
			b = m;
	}
	return NULL;
}

/* ---- records { size of all, opcode, bytes }, in the order they came ---- */
static uint32_t st_find(const struct btv_store *s, uint16_t op, const uint8_t *key, uint32_t klen, uint32_t from)
{
	for (uint32_t i = from; i < s->n; i += le16(s->b + i))
		if (le16(s->b + i + 2) == op && le16(s->b + i) >= 4 + klen && (!klen || !memcmp(s->b + i + 4, key, klen)))
			return i;
	return NONE;
}

static void st_drop(struct btv *v, struct btv_store *s, uint16_t op, const uint8_t *key, uint32_t klen)
{
	for (uint32_t i = 0; (i = st_find(s, op, key, klen, i)) != NONE;) {
		uint32_t n = le16(s->b + i);
		memmove(s->b + i, s->b + i + n, s->n - i - n);
		s->n -= n;
		memset(s->b + s->n, 0, n);              /* it may have been a key */
		if (s == &v->set && i < v->rp)
			v->rp -= n;
	}
}

static bool st_add(struct btv *v, struct btv_store *s, uint16_t op, const uint8_t *a, uint32_t an, const uint8_t *b, uint32_t bn)
{
	uint32_t n = 4 + an + bn;
	if (n > s->cap - s->n) {
		note(v, BTV_N_FULL, op);
		return false;
	}
	uint8_t *p = s->b + s->n;
	put16(p, n);
	put16(p + 2, op);
	memcpy(p + 4, a, an);
	if (bn)
		memcpy(p + 4 + an, b, bn);
	s->n += n;
	return true;
}

static void st_wipe(struct btv_store *s) { memset(s->b, 0, s->n); s->n = 0; }

/* the state the service made, after the chip (or nobody) agreed to command c */
static void keep(struct btv *v, const uint8_t *c)
{
	static const uint8_t one = 1;
	const struct cmd *t = find(le16(c));
	const uint8_t *p = c + 3;
	uint32_t op = le16(c), n = c[2];
	struct btv_store *s = &v->set;
	uint8_t k[8];
	if (!t)
		return;
	switch (op) {
	case 0x0404: st_drop(v, s, 0x0403, p, 0); return;
	case 0x0c05:
		if (!p[0]) {
			st_drop(v, s, 0x0c05, p, 0);
			return;
		}
		break;
	case 0x0c11:
		for (uint32_t i = 0; i < p[0] && 1 + 22 * (i + 1) <= n; i++) {
			k[0] = 1;
			memcpy(k + 1, p + 1 + 22 * i, 6);
			st_drop(v, s, 0x0c11, k, 7);
			if (!st_add(v, s, 0x0c11, &one, 1, p + 1 + 22 * i, 22))
				v->unkept = 1;
		}
		return;
	case 0x0c12:
		k[0] = 1;
		memcpy(k + 1, p, 6);
		st_drop(v, s, 0x0c11, k, p[6] ? 0 : 7);
		return;
	case 0x2010: st_drop(v, s, 0x2011, p, 0); return;
	case 0x2012: st_drop(v, s, 0x2011, p, 7); return;
	case 0x2028: case 0x2029:
		st_drop(v, s, 0x2027, p, op == 0x2028 ? 7 : 0);
		st_drop(v, s, 0x204e, p, op == 0x2028 ? 7 : 0);
		return;
	case 0x2048: case 0x2049: st_drop(v, s, 0x2047, p, op == 0x2048 ? 8 : 0); return;
	case 0x2037: case 0x2038: case 0x203f:          /* data in pieces: 1 first, 0 next, 2 last, 3 all of it, 4 as before */
		if (p[1] == 4)
			return;
		if (p[1] & 1)
			st_drop(v, s, (uint16_t)op, p, 1);
		if (!st_add(v, s, (uint16_t)op, p, n, NULL, 0))
			v->unkept = 1;
		return;
	case 0x2039:                                    /* one record for each set that is on */
		if (!p[0] && !p[1])
			st_drop(v, s, 0x2039, p, 0);
		for (uint32_t i = 0; i < p[1] && 2 + 4 * (i + 1) <= n; i++) {
			k[0] = k[1] = 1;
			memcpy(k + 2, p + 2 + 4 * i, 4);
			st_drop(v, s, 0x2039, k, 3);
			if (p[0] && !st_add(v, s, 0x2039, k, 6, NULL, 0))
				v->unkept = 1;
		}
		return;
	case 0x203c: case 0x203d:
		for (uint16_t x = 0x2035; x <= 0x203f; x++)
			if (x != 0x2039 && x != 0x203c && x != 0x203d)
				st_drop(v, s, x, p, op == 0x203c ? 1 : 0);
		st_drop(v, s, 0x207c, p, op == 0x203c ? 1 : 0);
		if (op == 0x203d)
			memset(v->set_at, 0, sizeof v->set_at);
		else if (p[0] < 64)
			v->set_at[p[0]] = 0;
		return;
	case 0x2040:
		for (k[0] = 0; k[0] < 4; k[0]++) {
			k[1] = p[1];
			st_drop(v, s, 0x2040, k, 2);
		}
		if (p[0] && !st_add(v, s, 0x2040, p, n, NULL, 0))
			v->unkept = 1;
		return;
	case 0x2044:                                    /* lives in the chip; the service has to make it anew */
		v->unkept = 1;
		return;
	}
	if (t->kind != SET)
		return;
	if (op == 0x200a)
		v->ours = 0;
	st_drop(v, s, (uint16_t)op, p, t->flags & EACH ? min32(t->key, n) : 0);
	if ((t->flags & LAST) && !p[0])
		return;
	if (!st_add(v, s, (uint16_t)op, p, n, NULL, 0))
		v->unkept = 1;
}

static bool is_on(const struct btv *v, uint16_t op) { return st_find(&v->set, op, NULL, 0, 0) != NONE; }

/* ---- to the service ---- */
static void to_host(struct btv *v, int kind, const uint8_t *b, size_t n)
{
	if (v->open)
		v->ops->to_host(v->ctx, kind, b, n);
}

/* Settings the service takes no refusal of: it ends its start and never uses the adapter again, or starts anew every 10 s (recorded, one refusal each).
 * It hears "done" then, and note() the truth: Bluetooth without that one thing is worth more than none */
static bool insists(uint16_t op)
{
	switch (op) {
	case 0x0c01: case 0x0c31: case 0x0c33: case 0x0c52: case 0x0c56: case 0x0c63: case 0x2001: case 0x200b: case 0x200c: return true;
	default: return false;
	}
}

/* the maker's commands the service sends (recorded, 2026-12-30; the last six with the revisions a7, af and b8 only, 12-31), and how long their answers were. 0: not one of them */
static uint8_t maker_len(const struct btv *v, uint16_t op)
{
	switch (v->maker ? op : 0) {
	case 0xfce9: return 1;                          /* exactly: with a longer one it never gets On */
	case 0xfc79: return 7;
	case 0xfcfe: return 10;
	case 0xfc37: case 0xfc3b: case 0xfcf7: case 0xfd03: case 0xfd3c: case 0xfce2: case 0xfd48: case 0xfd4e: case 0xfda8:
	case 0xfd47: case 0xfd49: case 0xfd4a: case 0xfd4b: case 0xfd4d:
	case 0xfdfd: case 0xfe6e: case 0xfdda: case 0xfdf2: case 0xfe7b: return 9;
	case 0xfd23: return 2;
	default: return 1;
	}
}

/* the answer to command c, from what the chip or we have: the right event, the right length, one more command welcome */
static bool supported(const struct btv *v, uint32_t bit);
/* Settings Apple's service can't start without: where the list of supported commands lacks one, it gives the adapter up for good ("HCI
 * initialization failed", OBSERVED.md 3c), although it lives with the same command refused. Chips older than Bluetooth 4.1 lack some. So
 * they are always announced, and what the chip doesn't know stays with us: it loses nothing, each of them only chooses among things the
 * chip has or hasn't. Not 2060: a real AX200 lacks it and starts. */
static const uint16_t needed[] = { 0x0c01, 0x0c13, 0x0c24, 0x0c31, 0x0c33, 0x0c52, 0x0c56, 0x0c63, 0x0c6d, 0x2001 };
static bool need(const struct btv *v, uint16_t op)
{
	uint32_t i = st_find(&v->told_c, 0x1003, NULL, 0, 0);
	if ((op == 0x0c6d || op == 0x2001) && (i == NONE || !(v->told_c.b[i + 9] & 0x40)))
		return false;                           /* no LE: none of its commands comes then */
	for (unsigned k = 0; k < sizeof needed / sizeof *needed; k++)
		if (needed[k] == op)
			return true;
	return false;
}
/* the chip said what it knows, and this isn't on its list: the service gets its answer from us */
static bool stands_in(const struct btv *v, uint16_t op) { return need(v, op) && st_find(&v->told_c, 0x1002, NULL, 0, 0) != NONE && !supported(v, find(op)->bit); }

static void answer(struct btv *v, const uint8_t *c, const uint8_t *ret, uint32_t n)
{
	const struct cmd *t = find(le16(c));
	uint8_t *e = v->out, st = n ? ret[0] : 0x1f;
	if (t && t->kind == STATUS) {
		e[0] = 0x0f; e[1] = 4; e[2] = st; e[3] = 1; e[4] = c[0]; e[5] = c[1];
		to_host(v, BTV_EVENT, e, 6);
		return;
	}
	uint32_t want = t ? t->rlen & 255 : maker_len(v, le16(c));
	if (n < want && !st)
		st = 0x1f, n = 0;
	if (st && t && c[2] == t->plen && (insists(t->op) || (v->maker && t->op == 0x0c5b))) {
		note(v, BTV_N_SETTING, (uint32_t)st << 16 | t->op);
		st = 0, n = 0;
	}
	if (n > 252 || (t && !(t->rlen & VAR) && n > want))
		n = min32(n, t && !(t->rlen & VAR) ? want : 252);
	memset(e, 0, 6 + want);
	if (n)
		memcpy(e + 5, ret, n);
	if (n < want)
		n = want;
	e[0] = 0x0e; e[1] = (uint8_t)(3 + n); e[2] = 1; e[3] = c[0]; e[4] = c[1]; e[5] = st;
	if (t && t->echo && c[2] >= t->echo)
		memcpy(e + 6, c + 3, t->echo);
	if (v->maker && le16(c) == 0x1002 && !st)
		e[6 + 18] |= 0x0c;                      /* 0c5a, 0c5b: without them the service never gets On; see errdata() */
	if (le16(c) == 0x1002 && !st)
		for (unsigned k = 0; k < sizeof needed / sizeof *needed; k++)
			if (need(v, needed[k]))
				e[6 + find(needed[k])->bit / 10] |= (uint8_t)(1 << find(needed[k])->bit % 10);
	to_host(v, BTV_EVENT, e, 5 + n);
}
static void answer1(struct btv *v, const uint8_t *c, uint8_t status) { answer(v, c, &status, 1); }

static struct btv_conn *conn(struct btv *v, uint32_t handle)
{
	for (int i = 0; i < BTV_CONNS; i++)
		if (v->conn[i].handle == (handle & 0xfff))
			return &v->conn[i];
	return NULL;
}
static void no_conn(struct btv_conn *c) { memset(c, 0, sizeof *c); c->handle = 0xffff; }

/* ---- what happened in a call ---- */
static void voice_way(const struct btv *v, const struct btv_voice *o, struct btv_way *w, uint32_t n)
{
	uint32_t t = (uint32_t)(v->now - o->from);
	if (t - w->last > w->pause) {                   /* the wait for the first one counts too */
		w->pause = t - w->last;
		w->at = t;
	}
	w->last = t;
	w->packets++;
	w->bytes += n;
}
static void voice_over(struct btv *v, struct btv_conn *k, uint8_t by, uint8_t reason)
{
	if (k->handle == 0xffff || k->type != T_SCO)
		return;
	struct btv_voice *o = &k->voice;
	o->ms = (uint32_t)(v->now - o->from);
	o->coded = k->wide == 1;
	o->by = by == BTV_BY_AIR && o->asked ? BTV_BY_SERVICE : by;
	o->reason = o->by == BTV_BY_SERVICE ? o->why : reason;
	if (v->ops->over)
		v->ops->over(v->ctx, o);
}
/* the service ends a connection: with one for data goes the sound it carried */
static void voice_asked(struct btv *v, uint32_t handle, uint8_t why)
{
	const struct btv_conn *c = conn(v, handle);
	for (int i = 0; c && i < BTV_CONNS; i++) {
		struct btv_conn *k = &v->conn[i];
		if (k->handle != 0xffff && k->type == T_SCO && (k == c || !memcmp(k->addr, c->addr, 6)))
			k->voice.asked = 1, k->voice.why = why;
	}
}

static struct btv_pend *pend(struct btv *v, uint16_t op, const uint8_t *addr)
{
	for (int i = 0; i < BTV_PENDS; i++)
		if (v->pend[i].op == op && (!addr || !memcmp(v->pend[i].addr, addr, 6)))
			return &v->pend[i];
	return NULL;
}
static struct btv_pend *le_pend(struct btv *v) { struct btv_pend *p = pend(v, 0x200d, NULL); return p ? p : pend(v, 0x2043, NULL); }

/* something the service waits for the end of. at: when it ends without a chip; until: when a chip is no longer believed to end it */
static bool pend_add(struct btv *v, uint16_t op, const uint8_t *addr, uint8_t type, bool real, uint64_t at, uint64_t until)
{
	struct btv_pend *p = pend(v, op, addr);
	for (int i = 0; !p && i < BTV_PENDS; i++)
		if (!v->pend[i].op)
			p = &v->pend[i];
	if (!p)
		return false;
	memset(p, 0, sizeof *p);
	p->op = op; p->type = type; p->real = real; p->at = at; p->until = until;
	if (addr)
		memcpy(p->addr, addr, 6);
	return true;
}

static uint64_t page_ms(const struct btv *v)
{
	uint32_t i = st_find(&v->set, 0x0c18, NULL, 0, 0);
	return (i == NONE ? 0x2000u : le16(v->set.b + i + 4)) * 5 / 8;
}

/* the event that ends p, without success but for a search */
static void finish(struct btv *v, struct btv_pend *p, uint8_t st)
{
	struct btv_pend d = *p;
	uint8_t *e = v->out;
	p->op = 0;
	memset(e, 0, 257);
	switch (d.op) {
	case 0x0401:
		e[0] = 0x01; e[1] = 1;
		break;
	case 0x0405: case 0x0409:
		e[0] = 0x03; e[1] = 11; e[2] = st; e[11] = 1;
		memcpy(e + 5, d.addr, 6);
		break;
	case 0x0419:
		e[0] = 0x07; e[1] = 255; e[2] = st;
		memcpy(e + 3, d.addr, 6);
		break;
	case 0x0428: case 0x0429:
		e[0] = 0x2c; e[1] = 17; e[2] = st; e[11] = 2;
		memcpy(e + 5, d.addr, 6);
		break;
	default: {                                      /* the enhanced event where the service asked for it */
		uint32_t i = st_find(&v->set, 0x2001, NULL, 0, 0);
		bool enhanced = i != NONE && v->set.b[i + 5] & 2;
		e[0] = 0x3e; e[1] = enhanced ? 31 : 19; e[2] = enhanced ? 0x0a : 0x01; e[3] = st;
		v->le_create_n = 0;
	} }
	to_host(v, BTV_EVENT, e, 2u + e[1]);
}

static void hardware_error(struct btv *v, uint8_t code)
{
	uint8_t e[3] = { 0x10, 1, code };
	note(v, BTV_N_TOLD, code);
	to_host(v, BTV_EVENT, e, 3);
}

/* as after an HCI Reset, or with nobody there any more */
static void wipe(struct btv *v)
{
	st_wipe(&v->set);
	v->rp = 0;
	for (int i = 0; i < BTV_CONNS; i++) {
		voice_over(v, &v->conn[i], BTV_BY_CLOSE, 0);
		no_conn(&v->conn[i]);
	}
	memset(v->pend, 0, sizeof v->pend);
	memset(v->said, 0, sizeof v->said);
	v->le_create_n = 0;
	v->addr_set = v->unkept = v->refused = 0;
	memset(v->advert, 0, sizeof v->advert);
	v->ours = v->shown = v->busy = v->hold = 0;
	v->advert_at = v->no_at = 0;
	v->noes = 0;
	memset(v->set_at, 0, sizeof v->set_at);
}

/* ---- answers that need no chip ---- */
static bool supported(const struct btv *v, uint32_t bit)
{
	uint32_t i = st_find(&v->told_c, 0x1002, NULL, 0, 0);
	return !bit || (i != NONE && le16(v->told_c.b + i) >= 69 && v->told_c.b[i + 5 + bit / 10] >> bit % 10 & 1);
}

/* this chip fell silent over this command twice: it is not sent any more */
static bool is_mute(const struct btv *v, uint16_t op)
{
	for (int i = 0; i < BTV_MUTE; i++)
		if (v->mute[i] == op)
			return true;
	return false;
}
static bool adverts_mute(const struct btv *v)
{
	return is_mute(v, 0x2006) || is_mute(v, 0x2008) || is_mute(v, 0x200a) || is_mute(v, 0x2036) || is_mute(v, 0x2037) || is_mute(v, 0x2039);
}
static void silent_over(struct btv *v, uint16_t op)
{
	note(v, BTV_N_SILENT, op);
	if (op != 0x0c03 && op != 0x1001 && op != 0x1002 && op != 0x1003 && op != 0x1005 && op != 0x1009) {     /* without these it is no controller */
		if (op == v->silent)
			v->mute[v->mute_at++ % BTV_MUTE] = op;
		v->silent = op;
	}
}

static bool was_refused(const struct btv *v, const uint8_t *c) { return is_mute(v, le16(c)) ||  st_find(&v->told_c, REFUSED_OP, c, 2, 0) != NONE; }

/* What the chip did not tell, although the service cannot do without: the least that is true of every chip */
static bool least(struct btv *v, const uint8_t *c)
{
	uint8_t r[11] = { 0 };
	uint32_t i, n;
	switch (le16(c)) {
	case 0x1004:                            /* a page it does not have: nothing on it. The service asks for page 2 of old chips too */
		i = st_find(&v->told_c, 0x1004, (const uint8_t[1]){ 0 }, 1, 0);
		r[1] = c[3];
		r[2] = i == NONE ? 0 : v->told_c.b[i + 7];
		n = 11;
		break;
	case 0x2060:                            /* the older command has the same; 0: LE shares the buffers of 1005 */
		i = st_find(&v->told_c, 0x2002, NULL, 0, 0);
		if (i != NONE)
			memcpy(r + 1, v->told_c.b + i + 5, 3);
		n = 7;
		break;
	case 0x201c:                            /* one thing at a time: advertise, search or connect */
		i = st_find(&v->told_c, 0x1003, NULL, 0, 0);
		if (i == NONE || !(v->told_c.b[i + 9] & 0x40))
			return false;           /* no LE */
		r[1] = 0x77;
		n = 9;
		break;
	default: return false;
	}
	answer(v, c, r, n);
	return true;
}

/* answers c when that is the same with or without a chip */
/* the question of the chip a command of the service answers, or 0. All of them name the other side first */
static uint8_t question(uint16_t op)
{
	switch (op) {
	case 0x040b: case 0x040c: return 0x17;
	case 0x040d: case 0x040e: return 0x16;
	case 0x042b: case 0x0434: return 0x31;
	case 0x042c: case 0x042d: return 0x33;
	case 0x042e: case 0x042f: return 0x34;
	case 0x0430: case 0x0431: case 0x0433: return 0x35;
	}
	return 0;
}
static int said(const struct btv *v, uint8_t event, const uint8_t *addr)
{
	for (int i = 0; event && i < 4; i++)
		if (v->said[i].event == event && !memcmp(v->said[i].addr, addr, 6))
			return i;
	return -1;
}

/* ---- the maker look ----
 * What Apple's service says to the one maker's chips it knows best: recorded in a VM whose adapter answered "done" to all of it, never
 * read out of a program. Its adverts go through here only; the rest is answered so that it starts at all. */
static bool advertises(const struct btv *v, uint16_t op)
{
	return v->maker && (op == 0xfd47 || op == 0xfd49 || op == 0xfd4a || op == 0xfd4b || op == 0xfd4d);
}
static bool any_advert(const struct btv *v)
{
	for (int i = 0; i < BTV_ADVERTS; i++)
		if (v->advert[i].on)
			return true;
	return false;
}
/* a chip that does not have these two gets no such command, but the service has to hear an answer: they say whether sound with errors in it is marked */
static bool errdata(const struct btv *v, uint16_t op) { return v->maker && (op == 0x0c5a || op == 0x0c5b) && (!supported(v, find(op)->bit) || st_find(&v->told_c, REFUSED_OP, op == 0x0c5a ? (const uint8_t[2]){ 0x5a, 0x0c } : (const uint8_t[2]){ 0x5b, 0x0c }, 2, 0) != NONE); }

static void maker(struct btv *v, const uint8_t *c)
{
	uint8_t r[10] = { 0 };
	switch (v->maker ? le16(c) : 0) {
	case 0xfc79: r[1] = v->maker; break;            /* the revision: from it the service knows the kind of chip */
	case 0xfc7e: break;                             /* the next voice link is one in 16 kHz, or no longer: its air mode says so too */
	case 0xfcfe:                                    /* what it has: the service ends itself without the 02 */
		r[1] = c[2] ? c[3] : 0;
		r[3] = 0x02;
		break;
	/* Said to be done, and nothing is: fce9 are filters for a search, without them it hears of more devices than it asked for; the meaning of
	 * the others is not known. With 01 for them it does not advertise. */
	case 0xfce9: case 0xfc37: case 0xfc3b: case 0xfcf7: case 0xfd03: case 0xfd3c: case 0xfce2: case 0xfd48: case 0xfd4e: case 0xfda8:
	case 0xfdfd: case 0xfe6e: case 0xfdda: case 0xfdf2: case 0xfe7b: break;
	case 0xfd23:                                    /* its first byte says what is meant, and comes back */
		r[1] = c[2] ? c[3] : 0;
		if (r[1] == 0x0a) {                     /* what the chip remembers: how many bytes, then those. None. Without the count, or with
							 * more bytes than it says, the service starts the chip again every 10 s and never gets On */
			answer(v, c, r, 3);
			return;
		}
		break;
	default: r[0] = 0x01;
	}
	answer(v, c, r, r[0] ? 1 : maker_len(v, le16(c)));
}

static void maker_answer(struct btv *v, const uint8_t *c, uint8_t st)
{
	uint8_t r[9] = { st };
	answer(v, c, r, st ? 1 : 9);
}

static bool simple(struct btv *v, const uint8_t *c)
{
	uint16_t op = le16(c);
	const struct cmd *t = find(op);
	if (advertises(v, op) || errdata(v, op))
		return false;
	if (!op || op >> 10 == 0x3f) {          /* a maker's own commands: meant for another chip than the one that is there */
		maker(v, c);
		return true;
	}
	if ((v->ours || any_advert(v)) && ((op >= 0x2006 && op <= 0x200a && op != 0x2007) || (op >= 0x2035 && op <= 0x203f && (!t || t->kind != CONST)))) {
		answer1(v, c, 0x0c);            /* one advertiser, and it is taken */
		return true;
	}
	if (!t) {                               /* the list of supported commands said so, see truth() */
		answer1(v, c, 0x01);
		return true;
	}
	if (t->plen & VAR ? c[2] < (t->plen & 255) : c[2] != t->plen) {
		answer1(v, c, 0x12);
		return true;
	}
	/* Apple's service confirms a pairing twice within 4 ms. To the second a chip may say nothing (and lose the connection over
	 * it, bench 2026-12-29): it was asked once, so it is told once, and the service hears what a chip should have said. */
	if (said(v, question(op), c + 3) >= 0) {
		answer1(v, c, 0x0c);
		return true;
	}
	if (op == 0x2074 && c[3] < 64 && !(LE_FEATURES >> c[3] & 1)) {
		answer1(v, c, 0x11);            /* the host's half of a feature we do not carry */
		return true;
	}
	if (t->kind != CONST)
		return false;
	uint32_t i = st_find(&v->told_c, op, c + 3, c[2], 0);
	if (i != NONE)
		answer(v, c, v->told_c.b + i + 4 + c[2], le16(v->told_c.b + i) - 4u - c[2]);
	else if (v->known && least(v, c))
		;
	else if (!supported(v, t->bit))
		answer1(v, c, 0x01);
	else
		return false;
	return true;
}

/* AES-128 for LE Encrypt: key and text come with the last byte first */
static uint8_t gmul(uint8_t a, uint8_t b)
{
	uint8_t r = 0;
	for (; b; b >>= 1, a = (uint8_t)(a << 1 ^ (a >> 7) * 0x1b))
		if (b & 1)
			r ^= a;
	return r;
}
static uint8_t sbox(uint8_t x)
{
	uint8_t y = x, r;
	for (int i = 0; i < 6; i++)             /* x^254, the inverse */
		y = gmul(gmul(y, y), x);
	y = gmul(y, y);
	r = y;
	for (int i = 0; i < 4; i++)
		r ^= y = (uint8_t)(y << 1 | y >> 7);
	return r ^ 0x63;
}
static void encrypt(const uint8_t *p, uint8_t *out)
{
	uint8_t k[16], s[16], t[16], rc = 1;
	for (int i = 0; i < 16; i++) {
		k[i] = p[15 - i];
		s[i] = p[31 - i] ^ k[i];
	}
	for (int r = 1; r <= 10; r++) {
		for (int i = 0; i < 16; i++)
			t[i] = sbox(s[(i + 4 * (i % 4)) % 16]);
		for (int i = 0; i < 4; i++)
			k[i] ^= sbox(k[12 + (i + 1) % 4]) ^ (i ? 0 : rc);
		for (int i = 4; i < 16; i++)
			k[i] ^= k[i - 4];
		rc = gmul(rc, 2);
		for (int i = 0; i < 16; i++) {
			const uint8_t *q = t + i / 4 * 4;
			s[i] = (r == 10 ? t[i] : gmul(q[i % 4], 2) ^ gmul(q[(i + 1) % 4], 3) ^ q[(i + 2) % 4] ^ q[(i + 3) % 4]) ^ k[i];
		}
	}
	for (int i = 0; i < 16; i++)
		out[i] = s[15 - i];
	memset(k, 0, sizeof k);
	memset(s, 0, sizeof s);
	memset(t, 0, sizeof t);
}

static uint32_t count(const struct btv *v, uint16_t op)
{
	uint32_t n = 0;
	for (uint32_t i = 0; (i = st_find(&v->set, op, NULL, 0, i)) != NONE; i += le16(v->set.b + i))
		n++;
	return n;
}
static bool full(const struct btv *v, uint16_t op, const uint8_t *p, uint32_t klen, uint16_t size_op)
{
	uint32_t i = st_find(&v->told_c, size_op, NULL, 0, 0);
	return st_find(&v->set, op, p, klen, 0) == NONE && i != NONE && count(v, op) >= v->told_c.b[i + 5];
}

static bool has_set(const struct btv *v, const uint8_t *h) { return st_find(&v->set, 0x2036, h, 1, 0) != NONE; }
static bool set_on(const struct btv *v, const uint8_t *h) { const uint8_t k[3] = { 1, 1, *h }; return st_find(&v->set, 0x2039, k, 3, 0) != NONE; }

/* ---- the adverts of the maker look ----
 * v->advert says what the service wants, v->set what the chip was told in standard commands; advert_next() is the next step from one to the
 * other. So a chip that comes, a search that needs the air for itself and a setting that changes are all the same case. A chip can have
 * the old advertising commands or the new ones, not both between two resets (it answers 0c): we use those the service searches with. */
enum { FREE, ADDRESS, SEARCH, SEARCHING };      /* v->hold: nothing on the air while the chip gets the service's address, or starts a search or call it refused beside an advert */
enum { TRY = 1, UNDO, OVER };                   /* v->busy */
static bool newer(const struct btv *v) { return (is_on(v, 0x2036) || is_on(v, 0x2041)) && !is_on(v, 0x2006) && !is_on(v, 0x200b); }
static bool has(const struct btv *v, uint16_t op, const uint8_t *p, uint32_t n) { return st_find(&v->set, op, p, n, 0) != NONE; }
static uint32_t say(uint8_t *c, uint16_t op, const uint8_t *p, uint32_t n)
{
	put16(c, op);
	c[2] = (uint8_t)n;
	memcpy(c + 3, p, n);
	return 3 + n;
}

/* the next command for one advert; 0: the chip has it as it should be. sets: it has the advertising set h; otherwise the old advertiser */
static uint32_t advert_step(const struct btv *v, const struct btv_advert *a, uint8_t h, bool sets, uint8_t *c)
{
	const uint8_t *q = a->params;                   /* interval from, to; kind; channels */
	uint8_t p[25] = { 0 }, d[35] = { 0 }, onoff[6] = { 0, 1, h };
	bool on = sets ? set_on(v, &h) : is_on(v, 0x200a);
	uint32_t np = sets ? 25 : 15, nd = sets ? 4u + a->len : 32;
	uint16_t op = sets ? 0x2036 : 0x2006;
	if (sets) {
		p[0] = h;
		p[1] = q[4] == 0 ? 0x13 : q[4] == 2 ? 0x12 : 0x10;      /* the same packets as the old kinds */
		p[3] = q[0]; p[4] = q[1]; p[6] = q[2]; p[7] = q[3]; p[9] = q[5];
		p[10] = 1; p[19] = 0x7f; p[20] = 1; p[22] = 1;
		d[0] = h; d[1] = 3; d[2] = 1; d[3] = a->len;
		memcpy(d + 4, a->data, a->len);
	} else {
		memcpy(p, q, 5);
		p[5] = 1;                               /* a random address, never the chip's own: that one says who we are */
		p[13] = q[5];
		d[0] = a->len;
		memcpy(d + 1, a->data, a->len);
	}
	if (on && (!a->on || !has(v, op, p, np)))
		return say(c, sets ? 0x2039 : 0x200a, onoff, sets ? 6 : 1);
	if (!a->on)
		return sets && has_set(v, &h) ? say(c, 0x203c, &h, 1) : 0;
	if (!has(v, op, p, np))
		return say(c, op, p, np);
	if (!has(v, op + (sets ? 1 : 2), d, nd))
		return say(c, op + (sets ? 1 : 2), d, nd);
	onoff[0] = 1;
	return on ? 0 : say(c, sets ? 0x2039 : 0x200a, onoff, sets ? 6 : 1);
}

static uint32_t advert_next(struct btv *v, uint8_t *c)
{
	static const struct btv_advert none;
	if (!v->maker)
		return 0;
	if (v->hold == SEARCHING && !(v->air & 3) && !le_pend(v))
		v->hold = FREE;
	if (newer(v)) {
		for (uint8_t i = 0; i < BTV_ADVERTS; i++) {
			uint32_t n = advert_step(v, v->hold >= SEARCH ? &none : &v->advert[i], i, true, c);
			if (n)
				return n;
		}
		return 0;
	}
	for (int i = 0; i < BTV_ADVERTS && !v->advert[v->shown].on; i++)
		v->shown = (v->shown + 1) % BTV_ADVERTS;
	const struct btv_advert *a = v->hold ? &none : &v->advert[v->shown];
	return a->on || v->ours ? advert_step(v, a, 0, false, c) : 0;
}
/* the chip agreed to c, or there is none */
static void advert_took(struct btv *v, const uint8_t *c)
{
	keep(v, c);
	if (le16(c) == 0x200a)
		v->ours = c[3];
	else if (le16(c) == 0x2036 || le16(c) == 0x203c)
		v->ours = is_on(v, 0x2036);
}

/* what the service asks for becomes the wish. The status when it cannot be one */
static uint8_t advert_wish(struct btv *v, const uint8_t *c)
{
	static const uint8_t nothing[5];
	const uint8_t *p = c + 3;
	struct btv_advert *a;
	uint32_t op = le16(c), n = c[2];
	if (n != (op == 0xfd47 ? 3 : op == 0xfd49 ? 1 : op == 0xfd4a ? 8 : op == 0xfd4b ? 33 : 7))
		return 0x12;
	if (p[0] >= BTV_ADVERTS)
		return 0x07;
	a = &v->advert[p[0]];
	v->was = *a;
	switch (op) {
	case 0xfd47: break;                             /* announces it; what it says is not known, and there is room anyway */
	case 0xfd49: memset(a, 0, sizeof *a); break;
	case 0xfd4a:
		if (le16(p + 1) < 0x20 || le16(p + 1) > le16(p + 3) || le16(p + 3) > 0x4000 || !(p[6] & 7) || p[6] > 7)
			return 0x12;
		if ((p[5] != 0 && p[5] != 2 && p[5] != 3) || p[7])
			return 0x11;                    /* for one peer only, or something we have never seen */
		memcpy(a->params, p + 1, 6);
		break;
	case 0xfd4b:
		if (p[1] > 31)
			return 0x12;
		a->len = p[1];
		memset(a->data, 0, 31);
		memcpy(a->data, p + 2, p[1]);
		break;
	default:
		if (p[1] > 1 || memcmp(p + 2, nothing, 5))
			return 0x11;
		if (p[1] && (!a->params[5] || ((is_on(v, 0x200a) || is_on(v, 0x2036)) && !v->ours)))
			return 0x0c;                    /* nobody said how; or the service has the advertiser itself */
		a->on = p[1];
		if (a->on && v->hold == SEARCHING)
			v->hold = FREE;         /* the chip may refuse it once more, and the service hears that */
	}
	if (a->on)
		v->shown = p[0];                        /* its turn now, so that the answer is the chip's */
	return 0;
}

/* no chip to tell: what it would be told is what the next one gets */
static void advert_settle(struct btv *v)
{
	uint8_t c[40];
	for (int i = 0; i < 8 * BTV_ADVERTS && advert_next(v, c); i++)
		advert_took(v, c);
}
/* a command of an advert, all of it at once, with nobody there */
static void advert_alone(struct btv *v, const uint8_t *c)
{
	if (v->busy) {                                  /* the chip went in the middle of it: from the start */
		if (v->busy == TRY)
			v->advert[c[3] % BTV_ADVERTS] = v->was;
		v->busy = 0;
	}
	uint8_t st = advert_wish(v, c);
	if (!st && v->advert[c[3]].on && v->known && (adverts_mute(v) || !(supported(v, find(0x2006)->bit) && supported(v, find(0x200a)->bit)))) {
		v->advert[c[3]] = v->was;
		st = 0x01;
	}
	if (!st)
		advert_settle(v);
	maker_answer(v, c, st);
}

/* what a controller without neighbours says */
static void emulate(struct btv *v, const uint8_t *c)
{
	uint16_t op = le16(c);
	const struct cmd *t = find(op);
	const uint8_t *p = c + 3;
	uint8_t *r = v->ret, st = 0;
	struct btv_pend *d = NULL;
	if (op == 0x0c35 || simple(v, c))
		return;
	if (advertises(v, op)) {
		advert_alone(v, c);
		return;
	}
	if (!errdata(v, op) && !stands_in(v, op) && (was_refused(v, c) || (v->known && !supported(v, t->bit)))) {
		answer1(v, c, 0x01);
		return;
	}
	uint32_t n = t->rlen & 255;
	memset(r, 0, 256);
	switch (op) {
	case 0x0401:
		st = pend(v, op, NULL) || is_on(v, 0x0403) ? 0x0c : p[3] < 1 || p[3] > 0x30 ? 0x12 : 0;
		if (!st) {
			uint8_t a[6] = { p[0], p[1], p[2], p[4] };
			pend_add(v, op, a, 0, false, v->now + p[3] * 1280u, NEVER);
		}
		break;
	case 0x0402:
		if (!(d = pend(v, 0x0401, NULL)))
			st = 0x0c;
		else
			d->op = 0;
		break;
	case 0x0405: case 0x0419:
		st = pend(v, op, p) ? 0x0b : pend_add(v, op, p, 1, false, v->now + page_ms(v), NEVER) ? 0 : 0x0d;
		break;
	case 0x0408: case 0x041a:
		d = pend(v, op == 0x0408 ? 0x0405 : 0x0419, p);
		st = d ? 0 : 0x02;
		break;
	case 0x200d: case 0x2043:
		st = le_pend(v) ? 0x0c : pend_add(v, op, NULL, 0, false, NEVER, NEVER) ? 0 : 0x0d;
		if (!st)
			memcpy(v->le_create, c, v->le_create_n = (uint16_t)(3 + c[2]));
		break;
	case 0x200e:
		d = le_pend(v);
		st = d ? 0 : 0x0c;
		break;
	case 0x0c03: wipe(v); break;
	case 0x0c11: r[1] = p[0]; break;
	case 0x0c12: put16(r + 1, 0); break;
	case 0x0c57: case 0x0c7d: v->ops->random(v->ctx, r + 1, n - 1); break;
	case 0x2005: st = is_on(v, 0x200c) || (is_on(v, 0x200a) && !v->ours) ? 0x0c : 0; break;
	case 0x2006: st = is_on(v, 0x200a) ? 0x0c : 0; break;
	case 0x200b: st = is_on(v, 0x200c) ? 0x0c : 0; break;
	case 0x2041: st = is_on(v, 0x2042) ? 0x0c : 0; break;
	case 0x2011: st = full(v, op, p, 7, 0x200f) ? 0x07 : 0; break;
	case 0x2027: st = st_find(&v->set, op, p, 7, 0) != NONE ? 0x12 : full(v, op, p, 7, 0x202a) ? 0x07 : 0; break;
	case 0x2047: st = st_find(&v->set, op, p, 8, 0) != NONE ? 0x12 : full(v, op, p, 8, 0x204a) ? 0x07 : 0; break;
	case 0x2028: case 0x204e: st = st_find(&v->set, 0x2027, p, 7, 0) == NONE ? 0x02 : 0; break;
	case 0x2048: st = st_find(&v->set, 0x2047, p, 8, 0) == NONE ? 0x42 : 0; break;
	case 0x202b: case 0x202c: st = 0x02; break;
	case 0x2045: st = 0x0c; break;
	case 0x2036: st = set_on(v, p) ? 0x0c : 0; break;
	case 0x203c: st = !has_set(v, p) ? 0x42 : set_on(v, p) ? 0x0c : 0; break;
	case 0x203d: st = is_on(v, 0x2039) ? 0x0c : 0; break;
	case 0x2035: case 0x2037: case 0x2038: case 0x203e: case 0x207c: st = has_set(v, p) ? 0 : 0x42; break;
	case 0x203f: st = !has_set(v, p) ? 0x42 : st_find(&v->set, 0x203e, p, 1, 0) == NONE ? 0x0c : 0; break;
	case 0x2040: st = !has_set(v, p + 1) ? 0x42 : p[0] && st_find(&v->set, 0x203e, p + 1, 1, 0) == NONE ? 0x0c : 0; break;
	case 0x2039:
		st = c[2] != 2 + 4 * p[1] || (p[0] && !p[1]) ? 0x12 : 0;
		for (uint32_t i = 0; !st && i < p[1]; i++)
			st = has_set(v, p + 2 + 4 * i) ? 0 : 0x42;
		break;
	case 0x2046: case 0x2059: st = 0x42; break;
	case 0x2017: encrypt(p, r + 1); break;
	case 0x2018: v->ops->random(v->ctx, r + 1, 8); break;
	case 0x2025: case 0x2026: case 0x205e: st = 0x1f; break;
	case 0x2044: st = 0x0c; break;
	default:
		if (t->kind == HANDLE || t->kind == ADDR || t->kind == STATUS)
			st = 0x02;
		if (t->kind == CONST)                   /* a page or a thing the chip did not tell about */
			st = 0x12;
		if (t->kind == READ) {
			uint32_t i = st_find(&v->set, t->from, NULL, 0, 0);
			if (i != NONE) {
				uint32_t m = le16(v->set.b + i) - 4u;
				if (!(t->rlen & VAR))
					m = min32(m, n - 1);
				memcpy(r + 1, v->set.b + i + 4, min32(m, 251));
				n = 1 + min32(m, 251);
			} else if (t->def)
				memcpy(r + 1, t->def, n = t->rlen & VAR ? 4 : n - 1), n++;
		}
	}
	r[0] = st;
	if (!st)
		keep(v, c);
	answer(v, c, r, st || !n ? 1 : n);
	if (d && d->op && !st)
		finish(v, d, 0x02);
}

/* ---- to the chip ---- */
/* Reset a moment ago and nothing to undo since: another reset would change nothing. When the service lets go of the adapter and takes it
 * again, ours and its own would follow each other within 30 ms; at such a moment a real AR3012 left the bus (2026-12-29, cause not proven).
 * Only for a moment: later a reset also shows whether the chip still lives. */
static bool clean(const struct btv *v) { return v->clean_at && v->now - v->clean_at < CLEAN_MS; }

static void send(struct btv *v, const uint8_t *c, uint32_t n, uint8_t whose)
{
	if (c != v->fl.cmd)
		memcpy(v->fl.cmd, c, n);
	v->fl.n = (uint16_t)n;
	v->fl.mine = whose;
	v->fl.again = 0;
	if (le16(c) != 0x1001 && le16(c) != 0x1002 && le16(c) != 0x1009)
		v->clean_at = 0;
	v->fl.until = v->now + (le16(c) == 0x0c03 ? RESET_MS : CMD_MS);
	v->ops->to_chip(v->ctx, BTV_COMMAND, v->fl.cmd, n);
}
static void send_op(struct btv *v, uint16_t op, const uint8_t *p, uint32_t n)
{
	uint8_t *c = v->out;
	put16(c, op);
	c[2] = (uint8_t)n;
	if (n)
		memcpy(c + 3, p, n);
	send(v, c, 3 + n, MINE);
}

/* ---- a random address of our own ----
 * A chip told to use a random address nobody set may refuse (measured: Intel's AX200 and AX201 do, with 0x12) or go on the air
 * with zeros, and the service sets one late or never. So before the first such command after a reset we do, without a word to the
 * service: a fresh one that cannot be resolved. Never the chip's real one, which would tell the neighbours who we are. */
static void send_address(struct btv *v, uint16_t op, uint8_t set)
{
	uint8_t b[7] = { set }, *a = b + 1;
	v->ops->random(v->ctx, a, 6);
	a[5] &= 0x3f;
	uint8_t all = a[0] & a[1] & a[2] & a[3] & a[4] & (a[5] | 0xc0), any = a[0] | a[1] | a[2] | a[3] | a[4] | a[5];
	if (!any || all == 0xff)                        /* all the same is not allowed */
		a[0] = 0x5a;
	note(v, BTV_N_OWN_ADDRESS, op);
	send_op(v, op, op == 0x2005 ? a : b, op == 0x2005 ? 6 : 7);
	v->fl.mine = OWN;
}

/* While it searches or advertises a chip takes no address. So: 1-3 that off, 4 the address, 5-7 that on again */
static bool own_next(struct btv *v)
{
	static const uint16_t on[] = { 0x200a, 0x200c, 0x2042 };
	static const uint8_t off[6];
	while (v->own) {
		uint32_t at = v->own++;
		if (at == 4) {
			v->addr_at = v->now;
			v->addr_set = 1;                /* also when it refuses, but see done() */
			send_address(v, 0x2005, 0);
			return true;
		}
		if (at > 7) {
			v->own = 0;
			return false;
		}
		uint16_t op = on[(at - 1) % 4];
		uint32_t i = st_find(&v->set, op, NULL, 0, 0);
		if (i == NONE || (v->state == UP && v->phase < P_PEND && i >= v->rp))   /* off, or not on yet */
			continue;
		send_op(v, op, at < 4 ? off : v->set.b + i + 4, le16(v->set.b + i) - 4u);
		v->fl.mine = OWN;
		return true;
	}
	return false;
}

/* does this command need an address that is not there? Then one is on its way now, and the command has to wait */
static bool own_first(struct btv *v, uint16_t op, const uint8_t *p, uint32_t n)
{
	uint32_t i, params = 0, at = 5;
	switch (op) {
	case 0x2039:
		for (uint32_t k = 0; p[0] && k < p[1] && 2 + 4 * (k + 1) <= n; k++) {
			const uint8_t *h = p + 2 + 4 * k;
			i = st_find(&v->set, 0x2036, h, 1, 0);
			if (*h > 63 || (v->set_at[*h] && (v->now - v->set_at[*h] < ADDRESS_MS || set_on(v, h))) || i == NONE || !(v->set.b[i + 4 + 10] & 1) ||
			    st_find(&v->set, 0x2035, h, 1, 0) != NONE)
				continue;
			v->set_at[*h] = v->now + !v->now;
			send_address(v, 0x2035, *h);
			return true;
		}
		return false;
	case 0x200a: params = 0x2006; break;
	case 0x200c: params = 0x200b; break;
	case 0x2042: params = 0x2041; at = 0; break;
	case 0x200d: at = 12; break;
	case 0x2043: at = 1; break;
	default: return false;
	}
	if (params) {
		if (!p[0] || (i = st_find(&v->set, params, NULL, 0, 0)) == NONE)
			return false;
		p = v->set.b + i + 4;
	}
	/* a call to one who is gone runs for good, and while it runs the chip takes no address: the searches beside it would stay refused */
	bool call = op == 0x200d || op == 0x2043;
	if ((!(p[at] & 1) && !call) || is_on(v, 0x2005) || !supported(v, 254))
		return false;
	if (v->addr_set && (v->now - v->addr_at < ADDRESS_MS || le_pend(v) || is_on(v, 0x200a) || is_on(v, 0x200c) || is_on(v, 0x2042)))
		return false;                           /* an old one is replaced when nothing has to be interrupted for it */
	v->own = 1;
	return own_next(v);
}

static void advert_answer(struct btv *v, const uint8_t *c, uint8_t st);
/* the next command for the adverts goes out, if there is one */
static bool advert_send(struct btv *v)
{
	uint8_t c[40];
	uint32_t n = advert_next(v, c);
	if (n && is_mute(v, le16(c)) && !((le16(c) == 0x200a || le16(c) == 0x2039) && !c[3])) {
		advert_answer(v, c, 0x01);
		if (!v->busy)
			v->advert_at = NEVER;           /* nothing changes until it is reset or another one */
		return false;
	}
	if (!n)
		return false;
	if (own_first(v, le16(c), c + 3, n - 3))
		return true;
	send(v, c, n, ADVERT);
	return true;
}

/* the chip answered one of them */
static void advert_answer(struct btv *v, const uint8_t *c, uint8_t st)
{
	struct btv_advert *a = v->qn ? &v->advert[v->q[v->qat].cmd[3] % BTV_ADVERTS] : NULL;
	if (!st) {
		advert_took(v, c);
		return;
	}
	note(v, BTV_N_SETTING, (uint32_t)st << 16 | le16(c));
	if ((le16(c) == 0x200a || le16(c) == 0x2039) && !c[3]) {        /* not to be stopped: only a reset does that now */
		fail(v);
		return;
	}
	if (v->busy == TRY && a && a->on) {                    /* the service hears it, and what was before comes back */
		v->busy_st = st;
		v->noes += v->noes < NOES;
		v->no_at = v->noes < NOES ? 0 : v->now + NO_MS;
		*a = v->was;
		v->busy = UNDO;
	} else {                                        /* one the service was told is on: no word for "not any more", so it stays wanted */
		v->busy = v->busy ? OVER : 0;
		if (st == 0x0c && ((v->air & 3) || le_pend(v)))
			v->hold = SEARCHING;
		else
			v->advert_at = v->now + ADVERT_MS;
	}
}

/* the next command on the way from "there is a chip" to READY; false when there is none left */
static bool step(struct btv *v)
{
	static const uint16_t id[] = { 0x1001, 0x1002, 0x1009 };
	for (;; v->phase++, v->step = 0, v->page = 0, v->rp = 0)
		switch (v->phase) {
		case P_RESET: case P_RESET2:
			if (v->step || clean(v))
				continue;
			send_op(v, 0x0c03, NULL, 0);
			return true;
		case P_ID:
			if (v->step == 3) {
				if (!v->fetch)
					v->phase = P_RESET2;
				else                    /* what the last chip said is worth nothing now */
					for (uint32_t i = 0; i < v->told_c.n;) {
						uint16_t op = le16(v->told_c.b + i + 2);
						if (op == id[0] || op == id[1] || op == id[2])
							i += le16(v->told_c.b + i);
						else
							st_drop(v, &v->told_c, op, NULL, 0);
					}
				continue;
			}
			send_op(v, id[v->step], NULL, 0);
			return true;
		case P_FETCH:
			for (; v->step < sizeof cmds / sizeof *cmds; v->step++) {
				const struct cmd *t = &cmds[v->step];
				if (t->kind == CONST && t->op != id[0] && t->op != id[1] && t->op != id[2] && !is_mute(v, t->op) &&
				    (supported(v, t->bit) || t->op == 0x1003 || t->op == 0x1005)) {
					send_op(v, t->op, &v->page, t->plen);
					return true;
				}
			}
			v->fetch = 0;
			v->known = 1;
			continue;
		case P_REPLAY: case P_LAST:
			while (v->rp < v->set.n) {
				uint8_t *p = v->set.b + v->rp;
				const struct cmd *t = find(le16(p + 2));
				if (v->ours && (t->op == 0x2006 || t->op == 0x2008 || t->op == 0x200a || t->op == 0x2036 || t->op == 0x2037 || t->op == 0x2039)) {
					st_drop(v, &v->set, t->op, NULL, 0);    /* ours come after the searches, and may be refused: advert_next() */
					continue;
				}
				bool turn = (t->flags & LAST) == (v->phase == P_LAST ? LAST : 0);
				turn = turn && !is_mute(v, t->op) && !stands_in(v, t->op);
				if (turn && own_first(v, t->op, p + 4, le16(p) - 4u))
					return true;
				v->rp += le16(p);
				if (turn) {
					send_op(v, t->op, p + 4, le16(p) - 4u);
					return true;
				}
			}
			continue;
		case P_PEND:
			for (; v->step < BTV_PENDS; v->step++) {
				struct btv_pend *p = &v->pend[v->step];
				if (!p->op || p->real)
					continue;
				if (p->op == 0x0401 && p->at > v->now) {
					uint8_t a[5] = { p->addr[0], p->addr[1], p->addr[2], (uint8_t)((p->at - v->now + 1279) / 1280), p->addr[3] };
					send_op(v, 0x0401, a, 5);
					return true;
				}
				if (p->op == 0x200d || p->op == 0x2043) {
					if (own_first(v, p->op, v->le_create + 3, v->le_create_n - 3u))
						return true;
					send(v, v->le_create, v->le_create_n, MINE);
					return true;
				}
			}
			return false;
		}
}

/* an answer to a command of the way up. False: this chip will not do */
static bool stepped(struct btv *v, const uint8_t *c, const uint8_t *ret, uint32_t n)
{
	uint16_t op = le16(c);
	const struct cmd *t = find(op);
	struct btv_pend *p;
	bool ok = n && !ret[0] && (t->kind == STATUS || n >= (t->rlen & 255u));
	uint32_t i;
	switch (v->phase) {
	case P_RESET: case P_RESET2:
		v->step = 1;
		v->addr_set = 0;
		memset(v->set_at, 0, sizeof v->set_at);
		return ok;
	case P_ID:
		v->step++;
		if (!ok)
			return false;
		if (op == 0x1009 && !(ret[1] | ret[2] | ret[3] | ret[4] | ret[5] | ret[6]))
			return false;                   /* no address: its setup did not work, and the service may not see that */
		i = st_find(&v->told_c, op, NULL, 0, 0);
		if (i == NONE || (op == 0x1001 ? v->told_c.b[i + 5] != ret[1] || memcmp(v->told_c.b + i + 8, ret + 4, 3) :
		    memcmp(v->told_c.b + i + 4, ret, t->rlen))) {
			v->fetch = 1;
			v->changed |= i != NONE;
			if (i != NONE)
				memset(v->mute, 0, sizeof v->mute);     /* another chip */
			st_drop(v, &v->told_c, op, NULL, 0);
			st_add(v, &v->told_c, op, ret, t->rlen, NULL, 0);
		}
		return true;
	case P_FETCH:
		if (ok)
			st_add(v, &v->told_c, op, c + 3, c[2], ret, t->rlen & VAR ? n : t->rlen);
		if (!ok && (op == 0x1003 || op == 0x1005))
			return false;                   /* no controller either */
		if (op == 0x1004 && ok && v->page < 3 && v->page < ret[2])
			v->page++;
		else
			v->page = 0, v->step++;
		return true;
	case P_REPLAY: case P_LAST:
		if (ok)
			break;
		note(v, BTV_N_SETTING, (uint32_t)(n ? ret[0] : 0x1f) << 16 | op);
		if (op == 0x0c5b && v->maker)
			break;
		v->refused = 1;
		break;
	case P_PEND:
		p = &v->pend[v->step++];
		if (p->op != op)                        /* it ended meanwhile */
			break;
		p->real = ok;
		p->until = op == 0x0401 ? p->at + 3000 : NEVER;
		if (!ok && op != 0x0401)
			finish(v, p, n && ret[0] ? ret[0] : 0x1f);
	}
	return true;
}

/* the chip answered a command of the service */
static void answered(struct btv *v, const uint8_t *c, const uint8_t *ret, uint32_t n)
{
	uint16_t op = le16(c);
	const struct cmd *t = find(op);
	const uint8_t *p = c + 3;
	struct btv_conn *k;
	struct btv_pend *d;
	uint8_t st = n ? ret[0] : 0x1f;
	if (st == 0x01 && t && t->kind == SET && !was_refused(v, c))
		st_add(v, &v->told_c, REFUSED_OP, c, 2, NULL, 0);
	if (!st && t && (t->kind == STATUS || n >= (t->rlen & 255u)))
		switch (op) {
		case 0x0c03: wipe(v); break;            /* everything is forgotten there and here */
		case 0x0401: {
			uint8_t a[6] = { p[0], p[1], p[2], p[4] };
			pend_add(v, op, a, 0, true, v->now + p[3] * 1280u, v->now + p[3] * 1280u + 3000);
			break;
		}
		case 0x0402:
			if ((d = pend(v, 0x0401, NULL)))
				d->op = 0;
			break;
		case 0x0405: case 0x0409: case 0x0419:
			pend_add(v, op, p, 1, true, v->now + page_ms(v), v->now + 60000);
			break;
		case 0x0428: case 0x043d:
			if ((k = conn(v, le16(p))))
				pend_add(v, 0x0428, k->addr, 2, true, 0, v->now + 60000);
			break;
		case 0x0429: case 0x043e: pend_add(v, 0x0429, p, 2, true, 0, v->now + 60000); break;
		case 0x200d: case 0x2043:
			pend_add(v, op, NULL, 0, true, NEVER, NEVER);
			memcpy(v->le_create, c, v->le_create_n = (uint16_t)(3 + c[2]));
			break;
		case 0x200e:
			if ((d = le_pend(v)))
				d->until = v->now + 2000;
			break;
		default: keep(v, c);
		}
	answer(v, c, ret, n);
}

/* What the service hears of the chip's abilities is what the chip AND we can do: it uses what is announced */
static void truth(uint16_t op, uint8_t *ret, uint32_t n)
{
	if (op == 0x1002 && n >= 65) {
		uint8_t can[64] = { 0 };
		can[10] = 0x80;                         /* 0c35, see btv_host() */
		for (unsigned i = 0; i < sizeof cmds / sizeof *cmds; i++)
			can[cmds[i].bit / 10] |= (uint8_t)(1 << cmds[i].bit % 10);
		for (int i = 0; i < 64; i++)
			ret[1 + i] &= can[i];
	} else if (op == 0x2003 && n >= 9)
		for (int i = 0; i < 8; i++)
			ret[1 + i] &= (uint8_t)(LE_FEATURES >> 8 * i);
	else if ((op == 0x1005 || op == 0x2002 || op == 0x2060) && n >= 3 && le16(ret + 1) > BTV_DATA - 4)
		put16(ret + 1, BTV_DATA - 4);           /* the service fills packets up to what is announced: no more than we hold */
	if (op == 0x2060 && n >= 7)
		memset(ret + 4, 0, 3);                  /* no buffers for isochronous data */
}

/* an answer came: complete event or status event, its return parameters or its status */
/* which search a command turns on or off, as in v->air */
static uint8_t search(uint16_t op)
{
	return op == 0x200c ? 1 : op == 0x2042 ? 2 : op == 0x0401 || op == 0x0402 ? 4 : 0;
}

/* the chip agreed to c, whoever sent it */
static void took(struct btv *v, const uint8_t *c, uint8_t mine)
{
	uint16_t op = le16(c);
	uint8_t bit = search(op);
	if (op == 0x0c03) {
		v->air = 0;
		v->clean_at = v->now + !v->now;
	}
	else if (bit)
		v->air = (uint8_t)((v->air & ~bit) | (op == 0x0401 || (bit < 4 && c[3]) ? bit : 0));
	else if (mine == THEIRS && op == 0x0413) {
		struct btv_conn *k = conn(v, le16(c + 3));
		if (k && k->secret && c[5])
			k->anew = 1;
	}
	else if (mine == THEIRS && question(op)) {
		v->said[v->said_at].event = question(op);
		memcpy(v->said[v->said_at].addr, c + 3, 6);
		v->said_at = (v->said_at + 1) % 4;
	}
}

/* No reset in the middle of a search: the searches end first. In the specification a reset may come at any time, but a real AR3012
 * left the bus about when it got one while it searched, and the next start at its heels (2026-12-29). */
static bool hushed(struct btv *v)
{
	static const uint8_t off[6];
	const uint8_t *c = v->q[v->qat].cmd;
	bool reset = v->state == UP ? !v->step && (v->phase == P_RESET || v->phase == P_RESET2) :
	    !v->own && v->qn && le16(c) == 0x0c03 && !c[2];
	if (!reset || !v->air)
		return false;
	uint8_t bit = v->air & 1 ? 1 : v->air & 2 ? 2 : 4;
	v->air &= (uint8_t)~bit;
	send_op(v, bit == 1 ? 0x200c : bit == 2 ? 0x2042 : 0x0402, off, bit == 1 ? 2 : bit == 2 ? 6 : 0);
	v->fl.mine = PROBE;
	return true;
}

static bool looks(uint16_t op, const uint8_t *p) { return op == 0x200d || op == 0x2043 || ((op == 0x200c || op == 0x2042) && p[0]); }

DEEP static void done(struct btv *v, bool status, uint8_t *ret, uint32_t n)
{
	const uint8_t *c = v->fl.cmd;
	const struct cmd *t = find(le16(c));
	uint8_t mine = v->fl.mine;
	bool ok = true;
	if (status && !ret[0] && t && t->kind != STATUS)
		return;                                 /* "I am at it": the other event follows */
	if (le16(c) == v->silent)
		v->silent = 0;
	if (n && !ret[0])
		took(v, c, mine);
	if (!status)
		truth(le16(c), ret, n);
	if (mine == OWN && (!n || ret[0])) {
		note(v, BTV_N_SETTING, (uint32_t)(n ? ret[0] : 0x1f) << 16 | le16(c));
		if (le16(c) == 0x2005)
			v->addr_at = v->now - ADDRESS_MS + 1000;     /* the next search tries again, if nothing is on the air */
		else if (le16(c) == 0x2035)
			v->set_at[c[3] & 63] = v->now - ADDRESS_MS + 1000;
		if (v->own > 5)                         /* it does not go on with what it did a moment ago */
			ok = false;
	} else if (mine == MINE)
		ok = stepped(v, c, ret, n);
	else if (mine == THEIRS && le16(c) == 0x0c03 && (!n || ret[0]))
		ok = false;                             /* not clean, so not usable: fail() answers for it */
	else if (mine == ADVERT) {
		v->fl.n = 0;
		advert_answer(v, c, n ? ret[0] : 0x1f);
		return;
	} else if (mine == THEIRS && n && ret[0] && !v->hold && v->qn < BTV_QUEUE && v->ours && looks(le16(c), c + 3)) {
		v->hold = SEARCH;                       /* searching goes before advertising: off with that, and once more */
		v->qat = (v->qat + BTV_QUEUE - 1) % BTV_QUEUE;
		v->qn++;
	} else if (mine == THEIRS) {
		if (v->hold == SEARCH ? looks(le16(c), c + 3) : v->hold == ADDRESS && le16(c) == 0x2005)
			v->hold = v->hold == SEARCH ? SEARCHING : FREE;
		answered(v, c, ret, n);
	}
	if (ok)
		v->fl.n = 0;
	if (!ok)
		fail(v);
}

/* can the adapter carry a call in 16 kHz? See btv_no_wide() */
static bool carries(const struct btv *v)
{
	uint32_t i = st_find(&v->told_c, 0x1003, NULL, 0, 0);
	if (v->no_wide || i == NONE || !supported(v, find(0x0428)->bit))
		return false;
	const uint8_t *f = v->told_c.b + i + 5;
	return f[2] & 0x08 && f[3] & 0x80 && f[5] & 0x20;
}
/* gives the chip its next command, if it wants one. True: one was sent */
static bool pump(struct btv *v)
{
	while (v->state != GONE && !v->fl.n && v->credit) {
		if (hushed(v))
			return true;
		if (own_next(v))
			return true;
		if (v->state == UP) {
			if (step(v))
				return true;
			v->state = READY;
			v->narrow = v->maker && !carries(v);
			v->ours = 0;
			v->advert_at = 0;
			if (v->up_at)
				note(v, BTV_N_READY, (uint32_t)(v->now - v->up_at));
			if (v->up_at)
				v->ready_at = v->now;
			v->up_at = 0;
			if (v->changed)
				note(v, BTV_N_OTHER_CHIP, 0);
			if (v->told && (v->changed || v->unkept || v->refused))
				hardware_error(v, v->changed ? 1 : 2);
			v->changed = v->unkept = v->refused = 0;
			continue;
		}
		if (!v->qn) {
			if (v->now >= v->advert_at && advert_send(v))
				return true;
			break;
		}
		uint8_t *c = v->q[v->qat].cmd;
		uint32_t n = v->q[v->qat].n;
		if (advertises(v, le16(c))) {
			if (!v->busy && le16(c) == 0xfd4d && v->now < v->no_at)
				break;                  /* macOS asks for a refused advert again at once, without end: so not at full speed */
			if (!v->busy)
				v->busy = (v->busy_st = advert_wish(v, c)) ? OVER : TRY;
			if (v->busy != OVER && advert_send(v))
				return true;
			if (v->busy == TRY && le16(c) == 0xfd4d && c[4])
				v->noes = 0;
			v->busy = 0;
			v->qat = (v->qat + 1) % BTV_QUEUE;
			v->qn--;
			maker_answer(v, c, v->busy_st);
			continue;
		}
		if (le16(c) == 0x2005 && v->ours && is_on(v, 0x200a) && !v->hold)
			v->hold = ADDRESS;
		if (v->hold && v->hold != SEARCHING && advert_send(v))
			return true;
		bool said = simple(v, c);
		if (!said && (is_mute(v, le16(c)) || errdata(v, le16(c)) || stands_in(v, le16(c)))) {
			emulate(v, c);
			said = true;
		}
		if (!said && le16(c) == 0x0c03 && clean(v)) {
			wipe(v);
			answer1(v, c, 0);
			said = true;
		}
		if (!said && own_first(v, le16(c), c + 3, c[2]))
			return true;
		v->qat = (v->qat + 1) % BTV_QUEUE;
		v->qn--;
		if (said) {
			if (v->hold == ADDRESS)
				v->hold = FREE;
			continue;
		}
		send(v, c, n, THEIRS);
		return true;
	}
	return false;
}

/* no chip from now on. Connections end, what is under way goes on without it */
static void drop(struct btv *v)
{
	uint32_t ended = 0;
	if (v->state == GONE)
		return;
	v->state = GONE;
	if (v->fl.n)                                    /* v->air stays: after a sleep the chip may still be at it, see hushed() */
		v->air |= search(le16(v->fl.cmd));
	v->clean_at = v->doubt = 0;
	memset(v->said, 0, sizeof v->said);
	v->ev.n = v->up_acl.n = v->up_sco.n = 0;
	v->own = 0;
	for (int pass = 0; pass < 2; pass++)            /* sound and the like first, then what carried it */
		for (int i = 0; i < BTV_CONNS; i++) {
			struct btv_conn *k = &v->conn[i];
			if (k->handle == 0xffff || (k->type < T_SCO) != pass)
				continue;
			uint8_t e[6] = { 0x05, 4, 0, (uint8_t)k->handle, (uint8_t)(k->handle >> 8), 0x08 };
			voice_over(v, k, BTV_BY_LOST, 0x08);
			no_conn(k);
			ended++;
			to_host(v, BTV_EVENT, e, 6);
		}
	for (int i = 0; i < BTV_PENDS; i++)
		if (v->pend[i].op) {
			v->pend[i].real = 0;
			v->pend[i].until = NEVER;
		}
	note(v, BTV_N_LOST, ended);
	bool theirs = v->fl.n && v->fl.mine == THEIRS;
	v->fl.n = 0;
	if (theirs)
		emulate(v, v->fl.cmd);
	while (v->qn) {
		uint8_t *c = v->q[v->qat].cmd;
		v->qat = (v->qat + 1) % BTV_QUEUE;
		v->qn--;
		emulate(v, c);
	}
	v->hold = FREE;
}

/* this chip is of no use as it is: go on without it and have it started anew, soon at first, then more and more rarely */
static void fail(struct btv *v)
{
	drop(v);
	v->air = 0;                                     /* reset on the bus; and one that is silent when a search ends would go round for ever */
	v->restart_at = v->now + v->backoff + 1;
	v->backoff = v->backoff ? min32(v->backoff * 2, 60000) : 1000;
}

static void bad(struct btv *v, uint32_t what)
{
	note(v, BTV_N_NONSENSE, what);
	if (v->now - v->bad_at > 10000)
		v->bads = 0, v->bad_at = v->now;
	if (++v->bads >= BADS)
		v->bads = 0, fail(v);
}

/* ---- calls in 16 kHz ---- */
static void coded(void *ctx, bool up, const uint8_t *b, uint32_t n)
{
	struct btv *v = ctx;
	uint8_t *p = v->call_b;                         /* n is MSBC_HOST at most */
	put16(p, v->call_h);
	p[2] = (uint8_t)n;
	memcpy(p + 3, b, n);
	if (up) {
		struct btv_conn *k = conn(v, v->call_h);
		if (k)
			voice_way(v, &k->voice, &k->voice.up, n);
		to_host(v, BTV_SCO, p, 3 + n);
	} else
		v->ops->to_chip(v->ctx, BTV_SCO, p, 3 + n);
}
static void call(struct btv *v, uint16_t h)
{
	struct btv_conn *k = conn(v, h);
	k->wide = btv_wide(v) ? 2 : 1;
	if (k->wide == 2)
		return;
	v->call_h = h;
	msbc_start(&v->call, v->piece ? v->piece : 24, v->now, coded, v);
}
void btv_piece(struct btv *v, uint8_t bytes) { v->piece = bytes; }
void btv_no_wide(struct btv *v, bool none) { v->no_wide = none; }
bool btv_wide(const struct btv *v)
{
	for (int i = 0; i < BTV_CONNS; i++)
		if (v->conn[i].handle != 0xffff && v->conn[i].wide == 1)
			return true;
	return false;
}

uint8_t btv_voice_setting(const uint8_t *c, uint32_t len, uint8_t *bytes)
{
	uint8_t setting = 0, best = 0;
	uint32_t in = 0, out = 0, size = 0;
	*bytes = 24;
	for (; len >= 2 && c[0] >= 2 && c[0] <= len; len -= c[0], c += c[0]) {
		if (c[1] == 4 && c[0] >= 9) {
			setting = c[2] == 1 ? c[3] : 0;
			in = out = 0;
		} else if (c[1] == 5 && c[0] >= 7 && setting && (c[3] & 3) == 1) {
			*(c[2] & 0x80 ? &in : &out) = le16(c + 4) & 0x7ff;
			if (in != out || in < 9 || size == 63)
				continue;
			if (in == 63 || !best || in < size) {   /* a frame of the call in one of USB; else the least that carries 8 bytes a ms */
				best = setting;
				size = in;
				*bytes = in == 63 ? 60 : 24;
			}
		}
	}
	return best;
}

/* ---- from the chip ---- */
static bool new_conn(struct btv *v, const uint8_t *h, uint8_t type, const uint8_t *addr)
{
	uint32_t handle = le16(h);
	struct btv_conn *k = NULL;
	if (handle > 0xeff || conn(v, handle))
		return false;
	for (int i = 0; i < BTV_CONNS; i++)
		if (v->conn[i].handle == 0xffff)
			k = &v->conn[i];
	if (!k)
		return false;
	k->handle = (uint16_t)handle;
	k->type = type;
	k->out = 0;
	k->voice.from = v->now;
	if (addr)
		memcpy(k->addr, addr, 6);
	return true;
}

static void advert_ended(struct btv *v)
{
	if (!is_on(v, 0x200a))
		return;
	st_drop(v, &v->set, 0x200a, NULL, 0);
	if (v->ours)
		v->advert[v->shown].on = 0;
	v->ours = 0;
}

/* do the reports of a search result add up? */
static bool reports_fit(const uint8_t *p, uint32_t n, uint32_t fixed, uint32_t len_at)
{
	uint32_t at = 2;
	for (int i = 0; i < p[1]; i++) {
		if (at + fixed > n || at + fixed + p[at + len_at] > n)
			return false;
		at += fixed + p[at + len_at];
	}
	return p[1];
}

/* p: what follows the event's length. False: not for the service. *broken: it makes no sense at all */
DEEP static bool sound_event(struct btv *v, uint8_t *e, uint32_t *len, bool *broken)
{
	uint8_t *p = e + 2, code = e[0], sub = code == 0x3e && *len > 2 ? p[0] : 0;
	uint32_t n = *len - 2, sets;
	const struct evt *t = NULL;
	struct btv_conn *k = NULL;
	struct btv_pend *d;
	for (unsigned i = 0; !t && i < sizeof evts / sizeof *evts; i++)
		if (evts[i].code == code && evts[i].sub == sub)
			t = &evts[i];
	if (!t)
		return false;                           /* new, or a maker's own: the service would not know it either */
	if ((code == 0x07 && n >= 7) || (code == 0x2f && n >= 15)) {    /* some leave out the empty rest */
		memset(p + n, 0, 255 - n);
		n = 255;
		e[1] = 255;
		*len = 257;
	}
	*broken = true;
	if (n < t->min)
		return false;
	if (t->at && !(k = conn(v, le16(p + (t->at & 0x7f))))) {
		*broken = false;                        /* late news of a connection that has ended */
		return false;
	}
	switch (code << 8 | sub) {
	case 0x0100:
		*broken = false;
		if (!(d = pend(v, 0x0401, NULL)) || !d->real)
			return false;
		d->op = 0;
		return true;
	case 0x0200: case 0x2200: case 0x2f00:
		if (!p[0] || (code != 0x2f && n < 1 + 14u * p[0]))
			return false;
		*broken = false;
		return pend(v, 0x0401, NULL) || is_on(v, 0x0403);
	case 0x0300:
		if (!p[0]) {
			if (!new_conn(v, p + 1, p[9] == 1 ? T_ACL : T_SCO, p + 3))
				break;
		} else if (!pend(v, 0x0405, p + 3) && !pend(v, 0x0409, p + 3))
			return *broken = false;
		if ((d = pend(v, 0x0405, p + 3)))
			d->op = 0;
		if ((d = pend(v, 0x0409, p + 3)))
			d->op = 0;
		return true;
	case 0x2c00:
		if (!p[0] && !new_conn(v, p + 1, T_SCO, p + 3))
			break;
		if (!p[0] && v->maker && p[16] == 3)
			call(v, (uint16_t)le16(p + 1));
		if ((d = pend(v, 0x0428, p + 3)) || (d = pend(v, 0x0429, p + 3)))
			d->op = 0;
		else if (p[0])
			return *broken = false;
		return true;
	case 0x0500:
		if (!p[0]) {
			voice_over(v, k, BTV_BY_AIR, p[3]);
			no_conn(k);
		}
		return true;
	case 0x0800: case 0x5900:
		k->secret = p[0] ? 0 : p[3];
		k->anew = 0;
		return true;
	case 0x0700:
		*broken = false;
		if (!(d = pend(v, 0x0419, p + 1)))
			return false;
		d->op = 0;
		return true;
	case 0x1300:                                    /* only for connections there are, and no more than was sent */
		if (n < 1 + 4u * p[0])
			return false;
		*broken = false;
		sets = 0;
		for (uint32_t i = 0; i < p[0]; i++) {
			uint32_t h = le16(p + 1 + 4 * i), m = le16(p + 3 + 4 * i);
			if ((k = conn(v, h)) && k->wide)
				m = k->out;             /* the service counts its packets, not ours */
			if (!k || !(m = min32(m, k->out)))
				continue;
			k->out = (uint16_t)(k->out - m);
			put16(p + 1 + 4 * sets, h);
			put16(p + 3 + 4 * sets++, m);
		}
		p[0] = (uint8_t)sets;
		e[1] = (uint8_t)(1 + 4 * sets);
		*len = 2u + e[1];
		return sets;
	case 0x3e01: case 0x3e0a:
		d = le_pend(v);
		if (!p[1]) {
			if ((!p[4] && !d) || !new_conn(v, p + 2, T_LE, p + 6))  /* we call: only when asked to */
				break;
			if (p[4])
				advert_ended(v);                /* being connected to ends the advertising */
			else if (d)
				d->op = 0;
			return true;
		}
		if (p[1] == 0x3c && is_on(v, 0x200a))
			advert_ended(v);
		else if (d)
			d->op = 0;
		else
			return *broken = false;
		return true;
	case 0x3e02:
		if (!reports_fit(p, n, 10, 8))
			return false;
		*broken = false;
		return is_on(v, 0x200c);
	case 0x3e0b:
		if (!p[1] || n < 2 + 16u * p[1])
			return false;
		*broken = false;
		return is_on(v, 0x200c);
	case 0x3e0d:
		if (!reports_fit(p, n, 24, 23))
			return false;
		*broken = false;
		return is_on(v, 0x2042);
	case 0x3e11: st_drop(v, &v->set, 0x2042, NULL, 0); return true;
	case 0x3e12: {
		uint8_t key[3] = { 1, 1, p[2] };
		st_drop(v, &v->set, 0x2039, key, 3);
		if (v->ours && p[2] < BTV_ADVERTS) {
			v->advert[p[2]].on = 0;
			return *broken = false;         /* a set the service knows nothing of */
		}
		return true;
	}
	default: return true;
	}
	/* a connection that cannot be: the two sides would never agree again */
	note(v, BTV_N_NONSENSE, code);
	fail(v);
	return *broken = false;
}

/* Events and data come over two pipes, so a device's first request may be seen before the event that its link is encrypted. The service then asks for
 * encryption itself and answers the request only after an event 08. But on a link that is encrypted already a chip may just renew the key and say so with
 * event 30 (Intel's AX201 does, 01-01): the service waited for ever, and the keyboard that had called was connected and dead. So it gets the 08 as well,
 * once, only if it asked and the chip has said before that this link is encrypted, and nothing has ended that since */
static void still_secret(struct btv *v, const uint8_t *e)
{
	struct btv_conn *k = conn(v, le16(e + 3));
	if (!k || !k->anew || e[2])
		return;
	k->anew = 0;
	uint8_t on[6] = { 0x08, 4, 0, e[3], e[4], k->secret };
	to_host(v, BTV_EVENT, on, sizeof on);
}

DEEP static void event(struct btv *v, uint8_t *e, uint32_t n)
{
	bool report = e[0] == 0x02 || e[0] == 0x22 || e[0] == 0x2f || (e[0] == 0x3e && n > 2 && (e[2] == 0x02 || e[2] == 0x0b || e[2] == 0x0d));
	bool broken = false;
	if (v->now - v->second_at >= 1000)
		v->second_at = v->now, v->events = v->reports = 0;
	if (++*(report ? &v->reports : &v->events) > PER_SECOND) {
		if (v->reports == PER_SECOND + 1 || !report)
			note(v, BTV_N_FLOOD, e[0]);
		v->reports += report && v->reports == PER_SECOND + 1;
		if (!report)
			fail(v);
		return;
	}
	if (e[0] == 0x0e || e[0] == 0x0f) {
		bool status = e[0] == 0x0f;
		if (n < (status ? 6 : 5)) {
			bad(v, e[0]);
			return;
		}
		uint16_t op = le16(e + (status ? 4 : 3));
		v->doubt = 0;
		v->credit = e[status ? 3 : 2] != 0;
		v->credit_at = v->now + CMD_MS;
		if (v->fl.n && op == le16(v->fl.cmd) && op)
			done(v, status, e + (status ? 2 : 5), status ? 1 : n - 5);
		else if (op)
			note(v, BTV_N_UNASKED, op);
		return;
	}
	if (e[0] == 0x10 || (e[0] == 0xff && v->vendor >> 16 == 0x8087 && n > 2 && e[2] == 0x02)) {     /* Intel's says "I have started" */
		note(v, BTV_N_CHIP_ERROR, n > 2 ? e[2] : 0);
		fail(v);
		return;
	}
	if (e[0] == 0x01)
		v->air &= 3;                            /* the inquiry ended by itself */
	int asked = n >= 8 ? said(v, e[0], e + 2) : -1;
	if (asked >= 0)
		v->said[asked].event = 0;               /* asked anew */
	if (sound_event(v, e, &n, &broken)) {
		v->doubt = 0;
		to_host(v, BTV_EVENT, e, n);
		if (e[0] == 0x30)
			still_secret(v, e);
	} else if (broken)
		bad(v, e[0]);
}

/* one whole packet, either way */
static void whole(struct btv *v, int kind, bool up, uint8_t *b, uint32_t n)
{
	if (kind == BTV_EVENT) {
		event(v, b, n);
		return;
	}
	struct btv_conn *k = conn(v, le16(b));
	if (!k || (k->type == T_SCO) != (kind == BTV_SCO) || v->state != READY)
		return;                                 /* the connection ended while it was on its way */
	if (v->narrow && k->type == T_ACL) {
		uint32_t taken = bac_acl(&k->bac, up, b, n);
		if (taken)
			note(v, BTV_N_NARROW, taken);
	}
	if (up) {
		v->doubt = 0;
		if (kind == BTV_SCO) {
			k->voice.got++;
			k->voice.bad += (b[1] >> 4 & 3) != 0;
			if (!k->wide)
				voice_way(v, &k->voice, &k->voice.up, n - 3);
		}
		if (k->wide == 1)
			msbc_up(&v->call, b + 3, n - 3, b[1] >> 4 & 3, v->now);
		else if (!k->wide)
			to_host(v, kind, b, n);
	} else {
		k->out += k->out < 0xffff;
		if (kind == BTV_SCO)
			voice_way(v, &k->voice, &k->voice.down, n - 3);
		if (k->wide == 1)
			msbc_down(&v->call, b + 3, n - 3, v->now);
		else if (!k->wide)
			v->ops->to_chip(v->ctx, kind, b, n);
	}
}

/* bytes as they come out of a pipe, put together to packets again */
static void feed(struct btv *v, int kind, bool up, struct btv_asm *a, const uint8_t *b, size_t len)
{
	uint32_t head = kind == BTV_EVENT ? 2 : kind == BTV_SCO ? 3 : 4;
	if (a->n && v->now - a->at > PIECE_MS) {        /* its rest never came */
		a->n = 0;
		if (up && kind != BTV_SCO)              /* a call may end anywhere, and sound is not sent again */
			bad(v, 0x100u | (unsigned)kind);
	}
	a->at = v->now;
	while (len && (!up || v->state != GONE)) {
		uint32_t m = (uint32_t)(a->n < head ? head - a->n : 0), total;
		if (m > len)
			m = (uint32_t)len;
		memcpy(a->b + a->n, b, m);
		a->n += m; b += m; len -= m;
		if (a->n < head)
			return;
		total = head + (kind == BTV_ACL ? le16(a->b + 2) : a->b[head - 1]);
		if (m && kind != BTV_EVENT && (total > a->cap || (up && !conn(v, le16(a->b))))) {
			a->n = 0;                       /* not the start of a packet, or of no use: the next transfer starts with one */
			if (total > a->cap && up)
				bad(v, 0x100u | (unsigned)kind);
			return;
		}
		m = total - a->n < len ? total - a->n : (uint32_t)len;
		memcpy(a->b + a->n, b, m);
		a->n += m; b += m; len -= m;
		if (a->n < total)
			return;
		a->n = 0;
		whole(v, kind, up, a->b, total);
	}
}

/* ---- what the USB side calls ---- */
void btv_init(struct btv *v, const struct btv_ops *ops, void *ctx)
{
	memset(v, 0, sizeof *v);
	v->ops = ops;
	v->ctx = ctx;
	v->set.b = v->set_b; v->set.cap = sizeof v->set_b;
	v->told_c.b = v->told_b; v->told_c.cap = sizeof v->told_b;
	v->ev.b = v->ev_b; v->ev.cap = sizeof v->ev_b;
	v->up_acl.b = v->ua_b; v->up_acl.cap = sizeof v->ua_b;
	v->up_sco.b = v->us_b; v->up_sco.cap = sizeof v->us_b;
	v->dn_acl.b = v->da_b; v->dn_acl.cap = sizeof v->da_b;
	v->dn_sco.b = v->ds_b; v->dn_sco.cap = sizeof v->ds_b;
	wipe(v);
}

void btv_maker(struct btv *v, uint8_t revision) { v->maker = revision; }

void btv_host_close(struct btv *v, uint64_t now)
{
	v->now = now;
	v->open = v->told = 0;
	v->qn = 0;
	v->dn_acl.n = v->dn_sco.n = 0;
	if (v->fl.n && v->fl.mine == THEIRS)
		v->fl.mine = UNHEARD;
	wipe(v);
	v->doubt = 0;
	memset(v->mute, 0, sizeof v->mute);             /* Off and On is another try */
	if (v->state == READY || (v->state == UP && v->phase > P_RESET2)) {     /* nobody should go on searching, or stay connected */
		v->state = UP;
		v->phase = P_RESET2;
		v->step = 0;
		v->own = 0;
		if (v->fl.n)
			v->fl.mine = UNHEARD;
	}
	pump(v);
}

void btv_host_open(struct btv *v, uint64_t now)
{
	if (v->open)
		btv_host_close(v, now);
	v->now = now;
	v->open = 1;
	v->changed = 0;                                 /* this one was told nothing yet */
}

void btv_host(struct btv *v, int kind, const uint8_t *b, size_t len, uint64_t now)
{
	v->now = now;
	if (!v->open)
		return;
	if (kind != BTV_COMMAND) {
		if (kind == BTV_ACL || kind == BTV_SCO)
			feed(v, kind, false, kind == BTV_ACL ? &v->dn_acl : &v->dn_sco, b, len);
		return;
	}
	if (len < 3 || len > BTV_CMD)
		return;
	if (le16(b) == 0x0c35) {                        /* has no answer and waits for nobody */
		bool all = v->state == READY && len >= 4 && len == 3u + b[2] && b[2] == 1 + 4u * b[3];
		for (uint32_t i = 0; all && i < b[3]; i++)
			all = conn(v, le16(b + 4 + 4 * i));
		if (all)
			v->ops->to_chip(v->ctx, BTV_COMMAND, b, len);
		return;
	}
	v->told = 1;
	if (le16(b) == 0x0406 && len == 6)
		voice_asked(v, le16(b + 3), b[5]);
	if (len != 3u + b[2])
		answer1(v, b, 0x12);
	else if (v->state == GONE || (v->state == UP && v->phase < P_FETCH))
		emulate(v, b);
	else if (v->qn == BTV_QUEUE) {
		note(v, BTV_N_FULL, le16(b));
		answer1(v, b, 0x07);
	} else {
		unsigned i = (v->qat + v->qn++) % BTV_QUEUE;
		memcpy(v->q[i].cmd, b, len);
		v->q[i].n = (uint16_t)len;
		v->q[i].at = now;
		pump(v);
	}
}

void btv_chip(struct btv *v, int kind, const uint8_t *b, size_t len, uint64_t now)
{
	v->now = now;
	if (v->state == GONE)
		return;
	if (kind == BTV_EVENT)
		feed(v, kind, true, &v->ev, b, len);
	else if (kind == BTV_ACL || kind == BTV_SCO)
		feed(v, kind, true, kind == BTV_ACL ? &v->up_acl : &v->up_sco, b, len);
	pump(v);
}

void btv_chip_ready(struct btv *v, uint16_t vendor, uint16_t product, uint64_t now)
{
	v->now = now;
	drop(v);
	v->vendor = (uint32_t)vendor << 16 | product;
	v->state = UP;
	v->phase = P_RESET;
	v->step = 0;
	v->fetch |= !v->known;
	v->credit = 1;
	v->restart_at = 0;
	v->up_at = now ? now : 1;
	v->events = v->reports = v->bads = 0;
	pump(v);
}

void btv_chip_lost(struct btv *v, uint64_t now)
{
	v->now = now;
	drop(v);
}

bool btv_known(const struct btv *v)
{
	return v->known;
}

/* No answer in time. A fresh start would end every connection, so while there are any the chip gets one more chance, as BSD's
 * and others' stacks go on too: what may be said twice is said again; of the rest the service hears that it was not taken.
 * The chip has not said that it takes another command, so nothing of ours goes out while there is another way to see that it
 * lives: an event, data, its answer to the service's next command. Only after two seconds of nothing it is asked. What starts something new is not spared: it might still come about. */
static bool spared(struct btv *v)
{
	const struct cmd *t = find(le16(v->fl.cmd));
	bool any = false;
	for (int i = 0; i < BTV_CONNS; i++)
		any |= v->conn[i].handle != 0xffff;
	if (v->state != READY || !any || v->fl.again || v->doubt || !t || t->op == 0x0c03 || (v->fl.mine != THEIRS && v->fl.mine != OWN && v->fl.mine != ADVERT))
		return false;
	if (t->kind < HANDLE)
		send(v, v->fl.cmd, v->fl.n, v->fl.mine);
	else {
		switch (t->op) {
		case 0x0401: case 0x0405: case 0x0409: case 0x0419: case 0x0428: case 0x0429: case 0x043d: case 0x043e:
		case 0x200d: case 0x2025: case 0x2026: case 0x2043: case 0x2044: case 0x205e:
			return false;
		}
		note(v, BTV_N_SILENT, t->op);
		answer1(v, v->fl.cmd, 0x0c);
		v->fl.n = 0;
		v->doubt = v->now + CMD_MS;
		pump(v);
		return true;
	}
	v->fl.again = 1;
	return true;
}

uint32_t btv_tick(struct btv *v, uint64_t now)
{
	uint64_t next = NEVER;
	v->now = now;
	if (v->state != GONE) {
		if (v->fl.n && now >= v->fl.until && spared(v))
			;
		else if (v->fl.n && now >= v->fl.until) {
			silent_over(v, le16(v->fl.cmd));
			fail(v);
		} else if ((!v->credit && now >= v->credit_at) || (v->qn && now >= v->q[v->qat].at + HELD_MS)) {
			if (v->fl.n && v->fl.mine == ADVERT)    /* the start of one waits in the queue while we do it */
				silent_over(v, le16(v->fl.cmd));
			else
				note(v, BTV_N_SILENT, 0);
			fail(v);
		} else if (v->doubt && now >= v->doubt && !v->fl.n) {
			send_op(v, 0x1009, NULL, 0);
			v->fl.mine = PROBE;
		}
	}
	if (v->maker && v->state == READY) {            /* one advertiser and several adverts: in turn */
		uint32_t on = 0;
		for (int i = 0; i < BTV_ADVERTS; i++)
			on += v->advert[i].on;
		if (on > 1 && !newer(v) && now >= v->turn_at) {
			if (!v->busy && !v->fl.n && !v->qn && !v->hold)
				do v->shown = (v->shown + 1) % BTV_ADVERTS; while (!v->advert[v->shown].on);
			v->turn_at = now + TURN_MS;
		}
		pump(v);
		if (on > 1 && !newer(v))
			next = v->turn_at;
		if (v->advert_at > now && v->advert_at < next)
			next = v->advert_at;
		if (v->no_at > now && v->no_at < next)
			next = v->no_at;
	}
	for (int i = 0; i < BTV_PENDS; i++) {
		struct btv_pend *p = &v->pend[i];
		uint64_t end = p->real ? p->until : p->at;
		if (p->op && now >= end)
			finish(v, p, p->op == 0x0428 || p->op == 0x0429 ? 0x08 : p->op == 0x200d || p->op == 0x2043 ? 0x02 : 0x04);
		else if (p->op && end < next)
			next = end;
	}
	if (v->restart_at && now >= v->restart_at) {
		v->restart_at = now + (v->backoff > AGAIN_MS ? v->backoff : AGAIN_MS);
		note(v, BTV_N_RESTART, (uint32_t)(v->restart_at - now));
		v->ops->restart(v->ctx);
	}
	if (v->restart_at && v->restart_at < next)
		next = v->restart_at;
	if (v->state != GONE) {
		if (v->fl.n && v->fl.until < next)
			next = v->fl.until;
		if (v->doubt && !v->fl.n && v->doubt < next)
			next = v->doubt;
		if (!v->credit && v->credit_at < next)
			next = v->credit_at;
		if (v->qn && v->q[v->qat].at + HELD_MS < next)
			next = v->q[v->qat].at + HELD_MS;
		if (v->state == READY && v->backoff) {          /* a good minute: forgiven */
			if (now - v->ready_at >= 60000)
				v->backoff = 0;
			else if (v->ready_at + 60000 < next)
				next = v->ready_at + 60000;
		}
	}
	return next == NEVER ? 0xffffffff : next <= now ? 1 : (uint32_t)(next - now);
}
