/* SPDX-License-Identifier: MIT */
/* twin_table.h: fixed cases, then random calls against a plain model of what each surface's newest picture is. run_twin_table.sh */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include TABLE
static int bad;
#define CHECK(c) do { if (!(c)) { if (bad++ < 5) printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)
#define S 1000000000ull
enum { ROW = 7680, H = 1200, SIZE = ROW * H };
static struct twin_table t;
static char held[1 << 20];			/* the buffers alive, by number */
static int made, alive;
static void *fresh(void) { if (++made >= (int)sizeof(held)) exit(3); held[made] = 1; alive++; return &held[made]; }
static void drain(void) { char *c; while ((c = twin_dead(&t)) != 0) { CHECK(*c == 1); *c = 0; alive--; } }
static void letgo(void *c) { *(char *)c = 0; alive--; }
static int frame(uint32_t sid, uint64_t now, void **c) { int r = twin_frame(&t, sid, ROW, H, 1, now, c); drain(); return r; }
static int set(const void *o, uint32_t sid, void *c, uint64_t now) { int r = twin_set(&t, o, sid, SIZE, ROW, c, now); if (r != TWIN_OK) letgo(c); drain(); return r; }

int main(void)
{
	int ws, other;
	void *c, *a;

	CHECK(set(&ws, 7, fresh(), S) == TWIN_LATER);				/* never shown: no twin */
	CHECK(frame(7, S, &c) == TWIN_NONE && twin_state(&t, &ws, 7, S) == TWIN_SHOWN);
	CHECK(twin_state(&t, &ws, 7, 12 * S) == 0);
	a = fresh(); CHECK(set(&ws, 7, a, 2 * S) == TWIN_OK && frame(7, 2 * S, &c) == TWIN_SHOW && c == a);
	CHECK(twin_state(&t, &ws, 7, 2 * S) == (TWIN_SHOWN | TWIN_IS_SET));
	CHECK(twin_state(&t, &other, 7, 2 * S) == 0 && set(&other, 7, fresh(), 2 * S) == TWIN_LATER);	/* another program */
	twin_clear(&t, &other, 7); twin_gone(&t, &other); drain(); CHECK(frame(7, 2 * S, &c) == TWIN_SHOW && c == a);
	a = fresh(); CHECK(set(&ws, 7, a, 2 * S) == TWIN_OK && frame(7, 2 * S, &c) == TWIN_SHOW && c == a && alive == 1);
	twin_forget(&t, 1); drain(); CHECK(alive == 0 && frame(7, 3 * S, &c) == TWIN_STALE && c == 0);	/* screen off */
	CHECK(set(&ws, 7, fresh(), 3 * S) == TWIN_LATER);
	twin_forget(&t, 2); twin_lit(&t, 1); CHECK(twin_state(&t, &ws, 7, 3 * S) == 0);	/* lit, but the chip sleeps */
	twin_lit(&t, 2); CHECK(frame(7, 3 * S, &c) == TWIN_STALE && twin_state(&t, &ws, 7, 3 * S) == TWIN_SHOWN);
	twin_clear(&t, &ws, 7); CHECK(frame(7, 3 * S, &c) == TWIN_NONE);
	a = fresh(); CHECK(set(&ws, 7, a, 3 * S) == TWIN_OK);
	CHECK(twin_frame(&t, 7, ROW, H + 1, 1, 3 * S, &c) == TWIN_STALE); drain(); CHECK(alive == 0);	/* larger than its buffer */
	CHECK(set(&ws, 7, fresh(), 3 * S) == TWIN_OK && twin_frame(&t, 7, ROW + 64, 10, 1, 3 * S, &c) == TWIN_STALE); drain();
	CHECK(set(&ws, 7, fresh(), 3 * S) == TWIN_OK && twin_frame(&t, 7, ROW, H, 0, 3 * S, &c) == TWIN_STALE); drain();
	CHECK(twin_state(&t, &ws, 7, 3 * S) == 0);				/* one that doesn't fit isn't asked for a twin */
	frame(7, 3 * S, &c); CHECK(set(&ws, 7, fresh(), 3 * S) == TWIN_OK); twin_failed(&t, 7); drain(); CHECK(frame(7, 3 * S, &c) == TWIN_STALE && alive == 0);
	twin_clear(&t, &ws, 7); frame(7, 3 * S, &c); CHECK(twin_missed(&t, 7) == 0 && twin_state(&t, &ws, 7, 3 * S) == 0);
	frame(7, 3 * S, &c); CHECK(set(&ws, 7, fresh(), 3 * S) == TWIN_OK && twin_missed(&t, 7) == 1 && twin_missed(&t, 7) == 1); drain();
	CHECK(alive == 0 && twin_state(&t, &ws, 7, 3 * S) == 0 && twin_missed(&t, 0) == 0);
	frame(7, 3 * S, &c); a = 0;						/* nobody lets go: no room is overrun, none is lost */
	for (int i = 0; i < 9; i++) { a = fresh(); int r = twin_set(&t, &ws, 7, SIZE, ROW, a, 3 * S); CHECK(r == (i < 5 ? TWIN_OK : TWIN_FULL)); if (r) letgo(a); }
	twin_forget(&t, 0); drain(); CHECK(alive == 0);
	for (uint32_t i = 20; i < 23; i++) { frame(i, 3 * S, &c); CHECK(set(&ws, i, fresh(), 3 * S) == TWIN_OK); }
	frame(23, 3 * S, &c); CHECK(set(&ws, 23, fresh(), 3 * S) == TWIN_FULL && frame(23, 3 * S, &c) == TWIN_NONE);	/* today's copy */
	twin_gone(&t, &ws); drain(); CHECK(alive == 0);				/* died in the middle */
	CHECK(frame(20, 3 * S, &c) == TWIN_NONE && frame(7, 3 * S, &c) == TWIN_NONE);
	twin_gone(&t, &ws);
	frame(30, 3 * S, &c); frame(31, 3 * S, &c);				/* a surface whose frames are all dropped: the others are still known */
	for (uint64_t i = 1; i < 40; i++) { frame(32, 3 * S + i, &c); twin_missed(&t, 32); }
	for (uint64_t i = 1; i < 40; i++) twin_frame(&t, 33, ROW, H, i & 1, 3 * S + i, &c);
	CHECK(twin_state(&t, &ws, 30, 4 * S) == TWIN_SHOWN && twin_state(&t, &ws, 31, 4 * S) == TWIN_SHOWN);
	for (uint32_t i = 40; i < 46; i++) frame(i, 4 * S, &c);			/* eight at most, the oldest goes */
	frame(31, 4 * S, &c); frame(46, 5 * S, &c);
	CHECK(twin_state(&t, &ws, 30, 5 * S) == 0 && twin_state(&t, &ws, 31, 5 * S) == TWIN_SHOWN && twin_state(&t, &ws, 40, 5 * S) == TWIN_SHOWN);
	CHECK(twin_set(&t, &ws, 7, SIZE, ROW + 4, &c, 3 * S) == TWIN_BAD && twin_set(&t, &ws, 7, ROW - 64, ROW, &c, 3 * S) == TWIN_BAD &&
	    twin_set(&t, &ws, 7, TWIN_LARGEST + 1, ROW, &c, 3 * S) == TWIN_BAD && twin_set(&t, &ws, 0, SIZE, ROW, &c, 3 * S) == TWIN_BAD);

	/* random: may[sid] is the one buffer that may be shown; old[sid]: the pages are out of date, so "from its pages" is wrong */
	memset(&t, 0, sizeof(t));
	srand(1);
	void *may[10] = {0}; int old[10] = {0}, off = 0;
	uint64_t now = S;
	for (int n = 0; n < 600000 && !bad; n++) {
		uint32_t sid = 1 + rand() % 9;
		now += rand() % (S / 2);
		switch (rand() % 16) {
		case 0: twin_clear(&t, &ws, sid); drain(); may[sid] = 0; old[sid] = 0; break;
		case 1: if (rand() % 8 == 0) { off = rand() & 1; twin_forget(&t, off); off |= t.off; memset(may, 0, sizeof(may)); drain(); } break;
		case 2: twin_lit(&t, 1); off = 0; break;
		case 3: if (rand() % 8 == 0) { twin_gone(&t, &ws); drain(); memset(may, 0, sizeof(may)); memset(old, 0, sizeof(old)); CHECK(alive == 0); } break;
		case 4: twin_failed(&t, sid); drain(); may[sid] = 0; break;
		case 5: twin_frame(&t, sid, ROW, H, 0, now, &c); drain(); may[sid] = 0; break;
		case 6: case 7: case 8: a = fresh(); if (set(&ws, sid, a, now) == TWIN_OK) { CHECK(!off); may[sid] = a; old[sid] = 1; } break;
		default: {
			int r = frame(sid, now, &c);
			if (off) may[sid] = 0;
			CHECK(r == (may[sid] ? TWIN_SHOW : old[sid] ? TWIN_STALE : TWIN_NONE));
			CHECK(c == may[sid] && (c == 0 || *(char *)c == 1));
		}
		}
		CHECK(alive <= TWIN_SLOTS);
	}
	printf(bad ? "twin table: %d FAILED\n" : "twin table: ok\n", bad);
	return bad != 0;
}
