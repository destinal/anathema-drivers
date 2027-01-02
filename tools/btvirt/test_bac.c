// SPDX-License-Identifier: MIT
// test_bac.c [ROUNDS]: bac.h, no macOS needed. Both sides' packets are made here, cut anywhere, and looked at once they are through
#include "bac.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned checks; static uint64_t rng = 88172645463325252ull;
#define OK(x) do { checks++; if (!(x)) { printf("test_bac.c:%d: %s\n", __LINE__, #x); exit(1); } } while (0)
static uint32_t rnd(uint32_t n) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)(rng >> 20) % n; }
static struct bac b;
static uint32_t taken, cut;             /* cut: pieces of this many bytes, 0: whole, ~0: any */
static uint8_t got[2048]; static uint32_t ngot;         /* the last L2CAP packet as it came out, put together again */
static void packet(bool up, uint16_t cid, const uint8_t *d, uint32_t n)
{
	uint8_t w[2048] = { (uint8_t)n, (uint8_t)(n >> 8), (uint8_t)cid, (uint8_t)(cid >> 8) }; memcpy(w + 4, d, n); n += 4; ngot = 0;
	for (uint32_t at = 0; at < n;) {
		uint32_t m = cut == ~0u ? 1 + rnd(20) : cut ? cut : n; if (m > n - at) m = n - at;
		uint8_t *p = malloc(4 + m);     /* to the byte, so that a look past its end is seen */
		p[0] = 0x0b; p[1] = at ? 0x10 : 0x20; p[2] = (uint8_t)m; p[3] = (uint8_t)(m >> 8); memcpy(p + 4, w + at, m);
		uint8_t head[4]; memcpy(head, p, 4);
		taken += bac_acl(&b, up, p, 4 + m); OK(!memcmp(head, p, 4));
		memcpy(got + ngot, p + 4, m); ngot += m; at += m; free(p);
	}
	OK(ngot == n && !memcmp(got, w, 4));            /* no length and no channel number changes */
}
static void sig(bool up, uint8_t code, int n, const uint16_t *v)
{
	uint8_t d[20] = { code, 7, (uint8_t)(2 * n), 0 }; for (int i = 0; i < n; i++) { d[4 + 2 * i] = (uint8_t)v[i]; d[5 + 2 * i] = (uint8_t)(v[i] >> 8); }
	packet(up, 1, d, 4 + 2 * (uint32_t)n); OK(!memcmp(got + 4, d, ngot - 4));
}
#define SIG(up, code, ...) sig(up, code, sizeof (uint16_t[]){ __VA_ARGS__ } / 2, (uint16_t[]){ __VA_ARGS__ })
static void opened(bool by, uint16_t mac, uint16_t other, uint16_t what) { SIG(by, 2, what, by ? other : mac); SIG(!by, 3, by ? mac : other, by ? other : mac, 0, 0); }
static bool credit, longer;
static const char *frame(bool up, uint16_t cid, uint8_t dlci, uint8_t ctl, const char *t)      /* an RFCOMM frame; what came out of its text */
{
	static char out[1024]; uint8_t d[1100]; uint32_t n = 0, k = (uint32_t)strlen(t);
	d[n++] = (uint8_t)(dlci << 2 | 3); d[n++] = ctl; if (longer || k > 127) { d[n++] = (uint8_t)(k << 1); d[n++] = (uint8_t)(k >> 7); } else d[n++] = (uint8_t)(k << 1 | 1);
	if (ctl == 0xff && credit) d[n++] = '2';                /* a credit that looks like a codec */
	uint32_t at = n; memcpy(d + n, t, k); n += k; d[n++] = '2';     /* the checksum too */
	packet(up, cid, d, n); OK(!memcmp(got + 4, d, at) && got[ngot - 1] == '2');
	memcpy(out, got + 4 + at, k); out[k] = 0; return out;
}
static const char *says(const char *t) { return frame(true, 0x41, 10, credit ? 0xff : 0xef, t); }
static void fresh(void) { memset(&b, 0, sizeof b); taken = 0; }
#define SAME(a, w) OK(!strcmp(a, w))
static void offers(void)
{
	static const struct { const char *in, *out; uint32_t n; } t[] = {
		{ "AT+BAC=1,2\r", "AT+BAC=1,1\r", 1 }, { "AT+BAC=1,2,3\r", "AT+BAC=1,1,1\r", 2 }, { "AT+BAC=1\r", "AT+BAC=1\r", 0 }, { "AT+BAC=2\r", "AT+BAC=1\r", 1 },
		{ "at+bac=1,2\r", "at+bac=1,1\r", 1 }, { "AT+BAC = 1, 2\r", "AT+BAC = 1, 1\r", 1 }, { "AT+BAC=01,02\r", "AT+BAC=01,01\r", 1 }, { "AT+BAC=1,12\r", "AT+BAC=1,12\r", 0 },
		{ "AT+BAC=1;2\r", "AT+BAC=1;2\r", 0 }, { "AT+BAC=1,x2\r", "AT+BAC=1,x2\r", 0 }, { "AT+BAC\r2,2\r", "AT+BAC\r2,2\r", 0 }, { "AT+BACK=2\r", "AT+BACK=2\r", 0 }, { "AT+BA=2\r", "AT+BA=2\r", 0 },
		{ "AT+BCS=2\r", "AT+BCS=2\r", 0 }, { "XAT+BAC=1,2\r", "XAT+BAC=1,2\r", 0 }, { "AT+BIND=1,2\r", "AT+BIND=1,2\r", 0 }, { "AT+VGS=2\rAT+BAC=1,2\rAT+VGM=2\r", "AT+VGS=2\rAT+BAC=1,1\rAT+VGM=2\r", 1 },
		{ "AT+BRSF=252\r", "AT+BRSF=252\r", 0 }, { "AT+BAC=1,2\r\nAT+BAC=2\r", "AT+BAC=1,1\r\nAT+BAC=1\r", 2 }, { "AT+CIND=?\r", "AT+CIND=?\r", 0 }, { "AT+BRAC=2\r", "AT+BRAC=2\r", 0 } };
	for (unsigned c = 0; c < 26; c++) for (int f = 0; f < 4; f++) {
		cut = c == 25 ? ~0u : c; credit = f & 1; longer = f & 2;
		fresh(); opened(c & 1, 0x41, 0x99, 3); says("AT+BRSF=252\r");
		for (unsigned i = 0; i < sizeof t / sizeof *t; i++) { taken = 0; SAME(says(t[i].in), t[i].out); OK(taken == t[i].n); }
		/* in pieces over several frames, with another line's frames in between */
		frame(true, 0x41, 12, 0xef, "AT+BRSF=1\rAT+BA");
		for (const char *i = "AT+BAC=1,2,3\r", *o = "AT+BAC=1,1,1\r"; *i; i++, o++) { char s[2] = { *i }, w[2] = { *o }; SAME(says(s), w); SAME(frame(true, 0x41, 14, 0xef, "2,"), "2,"); says(""); }
		SAME(frame(true, 0x41, 12, 0xef, "C=2\r"), "C=1\r");
	}
	cut = 0; credit = longer = false;
	char big[400], want[400]; memset(big, 'x', 399); memcpy(big + 300, "\rAT+BAC=1,2\r", 12); big[399] = 0; strcpy(want, big); want[310] = '1';
	fresh(); opened(0, 0x41, 0x99, 3); says("AT+BRSF=252\r"); SAME(says(big), want);
}
static void left_alone(void)
{
	#define PASS(t) SAME(says(t), t)
	static const char o[] = "AT+BAC=1,2\r", h[] = "AT+BRSF=252\r";
	cut = 0; credit = longer = false;
	for (int by = 0; by < 2; by++) {
		fresh(); PASS(h); PASS(o);                                              /* no channel */
		fresh(); opened(by, 0x41, 0x99, 3); PASS(o);                            /* no hands-free connection */
		fresh(); opened(by, 0x41, 0x99, 1); PASS(h); PASS(o);                   /* a channel for something else */
		fresh(); opened(by, 0x42, 0x41, 3); PASS(h); PASS(o);                   /* the other side's number is the same by chance */
		fresh(); opened(by, 0x41, 0x99, 3); PASS(h); SAME(frame(false, 0x41, 10, 0xef, o), o); SAME(frame(false, 0x99, 10, 0xef, o), o);      /* what the Mac says */
		says(o); OK(taken == 1);
		SIG(by, 6, by ? 0x41 : 0x99, by ? 0x99 : 0x41); PASS(h); PASS(o);       /* closed, by who opened it */
		opened(!by, 0x41, 0x99, 3); PASS(o); PASS(h); SAME(says(o), "AT+BAC=1,1\r");
		SIG(by, 6, 0x50, 0x51); SAME(says(o), "AT+BAC=1,1\r");                  /* another one closed */
		opened(by, 0x43, 0x98, 1); SAME(says(o), "AT+BAC=1,1\r");               /* and opened */
		opened(by, 0x41, 0x98, 1); PASS(h); PASS(o);                            /* its number given to another */
		fresh(); SIG(by, 2, 3, by ? 0x99 : 0x41); PASS(h); PASS(o);             /* not answered */
		SIG(!by, 3, 0, by ? 0x99 : 0x41, 1, 0); PASS(h); PASS(o);               /* wait */
		SIG(by, 3, by ? 0x99 : 0x41, by ? 0x99 : 0x41, 0, 0); PASS(h); PASS(o); /* the asking side can't answer itself */
		SIG(!by, 3, by ? 0x41 : 0x99, by ? 0x99 : 0x41, 0, 0); PASS(h); SAME(says(o), "AT+BAC=1,1\r");
		SIG(by, 6, by ? 0x41 : 0x99, by ? 0x99 : 0x41); SIG(by, 2, 3, by ? 0x99 : 0x41); SIG(!by, 2, 1, by ? 0x41 : 0x99); SIG(by, 3, 0x70, by ? 0x41 : 0x99, 0, 0);       /* the same numbers again, the other side's for something else */
		SIG(!by, 3, by ? 0x41 : 0x99, by ? 0x99 : 0x41, 0, 0); PASS(h); SAME(says(o), "AT+BAC=1,1\r");
		fresh(); SIG(by, 2, 3, by ? 0x99 : 0x41); SIG(!by, 3, by ? 0x41 : 0x99, by ? 0x99 : 0x41, 4, 0); SIG(!by, 3, by ? 0x41 : 0x99, by ? 0x99 : 0x41, 0, 0); PASS(h); PASS(o);     /* refused */
	}
	/* two at once: each side asked, one is refused; and both there */
	fresh(); SIG(0, 2, 3, 0x41); SIG(1, 2, 3, 0x88); SIG(0, 3, 0, 0x88, 4, 0); SIG(1, 3, 0x99, 0x41, 0, 0); PASS(h); SAME(says(o), "AT+BAC=1,1\r");
	fresh(); opened(0, 0x41, 0x99, 3); opened(1, 0x44, 0x9a, 3); PASS(h); SAME(says(o), "AT+BAC=1,1\r"); frame(true, 0x44, 20, 0xef, h); SAME(frame(true, 0x44, 20, 0xef, o), "AT+BAC=1,1\r");
	/* two commands in one packet */
	fresh(); uint8_t two[] = { 2, 1, 4, 0, 1, 0, 0x50, 0, 2, 2, 4, 0, 3, 0, 0x41, 0 }; packet(false, 1, two, 16); SIG(1, 3, 0x99, 0x41, 0, 0); PASS(h); SAME(says(o), "AT+BAC=1,1\r");
	/* frames that aren't text */
	fresh(); opened(0, 0x41, 0x99, 3); PASS(h); frame(true, 0x41, 0, 0xef, h); SAME(frame(true, 0x41, 0, 0xef, o), o); SAME(frame(true, 0x41, 10, 0x03, "AT+BRSF=1\rAT+BAC=2\r"), "AT+BRSF=1\rAT+BAC=2\r"); SAME(frame(true, 0x41, 10, 0x03, o), o);
	PASS(o);                                                                        /* and such a one ended the line: hands-free starts anew */
	PASS(h); says("AT+B"); frame(true, 0x41, 10, 0x73, ""); PASS(h); SAME(says(o), "AT+BAC=1,1\r");
	uint8_t x[] = { 0x2b, 0xef, 11 * 2 + 1, 'A', 'T', '+', 'B', 'A', 'C', '=', '1', ',', '2', '\r', 9 };
	packet(true, 0x41, x, 15); OK(got[16] == '1');
	x[2] += 2; packet(true, 0x41, x, 15); OK(got[16] == '2'); x[2] -= 4; packet(true, 0x41, x, 15); OK(got[16] == '2'); x[2] += 2;  /* its length doesn't fit */
	x[0] = 0x2a; packet(true, 0x41, x, 15); OK(got[16] == '2'); x[0] = 0x2b;
	uint8_t y[16] = { 0x2b, 0xef, 11 * 2 + 1, 0 }; memcpy(y + 4, x + 3, 12); packet(true, 0x41, y, 16); OK(got[17] == '2');          /* a credit where none can be */
	/* a packet that begins while another isn't through, a rest of nothing, a broadcast */
	says("\r"); uint8_t half[] = { 0x0b, 0x20, 8, 0, 15, 0, 0x41, 0, 0x2b, 0xef, 23, 'A' }; OK(!bac_acl(&b, true, half, 12)); PASS(o);        /* the line has an A too many */
	SAME(says(o), "AT+BAC=1,1\r"); OK(!bac_acl(&b, true, half, 0)); half[1] = 0x60; says("\r"); OK(!bac_acl(&b, true, half, 12)); SAME(says(o), "AT+BAC=1,1\r");
}
/* whatever comes: no step outside, and nothing changes but a digit to a 1 */
static void mad(int rounds)
{
	static const char *const bits[] = { "AT+BAC=", "1,2", "2", "\r", "AT+BRSF=", "AT+BRSF=9\r", ",3", "AT+B", "", " " };
	for (int r = 0; r < rounds; r++) {
		fresh(); cut = ~0u;
		for (int i = 0; i < 60; i++) {
			uint16_t m = (uint16_t)(0x40 + rnd(3)), o = (uint16_t)(0x40 + rnd(3)); bool up = rnd(2);
			switch (rnd(8)) {
			case 0: SIG(up, 2, rnd(3) ? 3 : 1, m); break;
			case 1: SIG(up, 3, m, o, (uint16_t)rnd(3), 0); break;
			case 2: SIG(up, 6, m, o); break;
			case 3: { uint8_t *p = malloc(40), q[40]; uint32_t n = rnd(41); for (int k = 0; k < 40; k++) p[k] = (uint8_t)(rnd(3) ? rnd(256) : rnd(4)); if (n > 7 && rnd(2)) { p[4] = (uint8_t)rnd(40); p[5] = 0; p[6] = (uint8_t)(rnd(2) ? 1 : m); p[7] = 0; }
				memcpy(q, p, 40); bac_acl(&b, up, p, n); for (int k = 0; k < 40; k++) OK(p[k] == q[k] || (p[k] == '1' && q[k] > '1' && q[k] <= '9' && up)); free(p); break; }
			default: { credit = rnd(2); longer = rnd(2); const char *t = bits[rnd(10)], *g = frame(up, m, (uint8_t)(rnd(3) * 2), rnd(5) ? credit ? 0xff : 0xef : 0x3f, t); OK(strlen(g) == strlen(t)); for (; *t; t++, g++) OK(*t == *g || (up && *g == '1' && *t > '1' && *t <= '9')); }
			}
		}
	}
}
int main(int argc, char **argv) { offers(); left_alone(); mad(argc > 1 ? atoi(argv[1]) * 4 : 1200); printf("bac: %u checks\n", checks); return 0; }
