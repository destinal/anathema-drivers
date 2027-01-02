/* SPDX-License-Identifier: MIT */
/* Which of the display's surfaces have their picture in a buffer on the chip (a twin) instead of in their own pages, and whether that
 * picture may be shown. Plain C without kernel headers: tests/twin_table_test.c runs it on the host. The caller holds one lock around
 * every call and looks after the buffers; here they are only cookies. A cookie that is over comes out of twin_dead(), once.
 *
 * While a surface has an entry its pages hold an OLD picture. So an entry that can't be shown any more stays, as stale, and nothing of
 * that surface is shown until the display server has written the pages and taken the entry away, or has set a new twin. */
#ifndef ANATHEMA_TWIN_TABLE_H
#define ANATHEMA_TWIN_TABLE_H
#include <stdint.h>

enum { TWIN_SLOTS = 4, TWIN_SEEN = 8 };
enum { TWIN_SHOWN = 1, TWIN_IS_SET = 2 };		/* what the Metal layer is told: AGPU_TWIN_SHOWN, AGPU_TWIN_IS_SET */
enum { TWIN_NONE, TWIN_STALE, TWIN_SHOW };		/* a frame: from its pages; not at all; from the twin */
enum { TWIN_OK, TWIN_BAD, TWIN_LATER, TWIN_FULL };
#define TWIN_LATELY 10000000000ull			/* ns: shown this recently, a surface may get a twin */
#define TWIN_LARGEST (64ull << 20)

struct twin_table {
	const void *owner;				/* the connection all entries belong to */
	struct { uint32_t sid, row; uint64_t size; void *cookie; int stale; } slot[TWIN_SLOTS];
	struct { uint32_t sid; uint64_t at; } seen[TWIN_SEEN];
	void *dead[TWIN_SLOTS * 2];
	uint32_t ndead;
	int off;					/* bits: the screen is off, the chip asleep */
};

static inline int
twin_slot(const struct twin_table *t, uint32_t sid)
{
	for (int i = 0; i < TWIN_SLOTS; i++)
		if (sid != 0 && t->slot[i].sid == sid)
			return (i);
	return (-1);
}

/* the buffer of entry i is over; the entry itself stays */
static inline void
twin_bury(struct twin_table *t, int i)
{
	if (t->slot[i].cookie != 0)
		t->dead[t->ndead++] = t->slot[i].cookie;
	t->slot[i].cookie = 0;
	t->slot[i].stale = 1;
}

/* after every other call, until it says 0: a buffer to let go of */
static inline void *
twin_dead(struct twin_table *t)
{
	return (t->ndead != 0 ? t->dead[--t->ndead] : 0);
}

static inline uint32_t
twin_state(const struct twin_table *t, const void *owner, uint32_t sid, uint64_t now)
{
	const int i = twin_slot(t, sid);
	uint32_t r = 0;

	if (t->off || (t->owner != 0 && t->owner != owner))
		return (0);
	for (int k = 0; k < TWIN_SEEN; k++)
		if (sid != 0 && t->seen[k].sid == sid && now - t->seen[k].at < TWIN_LATELY)
			r |= TWIN_SHOWN;
	return (r | (i >= 0 && !t->slot[i].stale ? TWIN_IS_SET : 0));
}

/* The chip has finished the picture in this buffer. Only TWIN_OK takes the cookie. Call twin_dead() until 0 before the next one */
static inline int
twin_set(struct twin_table *t, const void *owner, uint32_t sid, uint64_t size, uint32_t row, void *cookie, uint64_t now)
{
	int i = twin_slot(t, sid);

	if (owner == 0 || sid == 0 || cookie == 0 || row == 0 || (row & 63) != 0 || size < row || size > TWIN_LARGEST)
		return (TWIN_BAD);
	if (!(twin_state(t, owner, sid, now) & TWIN_SHOWN))
		return (TWIN_LATER);
	if (t->ndead >= TWIN_SLOTS)			/* nobody lets go of the old ones: dead[] must hold every entry's, too */
		return (TWIN_FULL);
	for (int k = 0; i < 0 && k < TWIN_SLOTS; k++)
		if (t->slot[k].sid == 0)
			i = k;
	if (i < 0)
		return (TWIN_FULL);
	twin_bury(t, i);
	t->owner = owner;
	t->slot[i].sid = sid;
	t->slot[i].row = row;
	t->slot[i].size = size;
	t->slot[i].cookie = cookie;
	t->slot[i].stale = 0;
	return (TWIN_OK);
}

/* the pages hold the picture again */
static inline void
twin_clear(struct twin_table *t, const void *owner, uint32_t sid)
{
	const int i = twin_slot(t, sid);

	if (i < 0 || t->owner != owner)
		return;
	twin_bury(t, i);
	t->slot[i].sid = 0;
}

/* A frame of this surface is to be shown. fits: it covers the screen, in the screen's layout, and the copy engine can take it.
 * TWIN_SHOW: *cookie is its picture */
static inline int
twin_frame(struct twin_table *t, uint32_t sid, uint32_t row, uint32_t h, int fits, uint64_t now, void **cookie)
{
	const int i = twin_slot(t, sid);
	int k, old = 0, at = -1;

	*cookie = 0;
	if (sid == 0)
		return (TWIN_NONE);
	for (k = 0; k < TWIN_SEEN; k++)
		if (t->seen[k].sid == sid)
			at = k;
	for (k = 0; fits && at < 0 && k < TWIN_SEEN; k++)
		old = t->seen[k].at < t->seen[old].at ? k : old;	/* a free one is 0: a surface whose frames are all dropped takes no other's place */
	if (fits && at < 0)
		at = old;
	if (at >= 0) {					/* one that doesn't fit would get a twin again at once */
		t->seen[at].sid = fits ? sid : 0;
		t->seen[at].at = fits ? now : 0;
	}
	if (i < 0)
		return (TWIN_NONE);
	if (t->off || !fits || t->slot[i].row != row || (uint64_t)row * h > t->slot[i].size)
		twin_bury(t, i);
	if (t->slot[i].stale)
		return (TWIN_STALE);
	*cookie = t->slot[i].cookie;
	return (TWIN_SHOW);
}

/* the copy of this surface's twin failed */
static inline void
twin_failed(struct twin_table *t, uint32_t sid)
{
	const int i = twin_slot(t, sid);

	if (i >= 0)
		twin_bury(t, i);
}

/* The screen goes off, the PC sleeps, the chip was reset (off: who says so, a bit each, until twin_lit()): no picture from before is ever shown again */
static inline void
twin_forget(struct twin_table *t, int off)
{
	for (int i = 0; i < TWIN_SLOTS; i++)
		if (t->slot[i].sid != 0)
			twin_bury(t, i);
	t->off |= off;
}

static inline void
twin_lit(struct twin_table *t, int off)
{
	t->off &= ~off;
}

/* This frame doesn't come by the copy engine. Nonzero: nor from the pages, they are old. No new twin before the engine showed it again */
static inline int
twin_missed(struct twin_table *t, uint32_t sid)
{
	for (int k = 0; k < TWIN_SEEN; k++)
		if (t->seen[k].sid == sid)
			t->seen[k].sid = 0, t->seen[k].at = 0;
	twin_failed(t, sid);
	return (twin_slot(t, sid) >= 0);
}

/* The connection closed, or its program died. The next display server's surfaces may get the same numbers */
static inline void
twin_gone(struct twin_table *t, const void *owner)
{
	if (owner == 0 || t->owner != owner)
		return;
	twin_forget(t, 0);
	for (int i = 0; i < TWIN_SLOTS; i++)
		t->slot[i].sid = 0;
	for (int k = 0; k < TWIN_SEEN; k++)
		t->seen[k].at = t->seen[k].sid = 0;
	t->owner = 0;
}
#endif
