// SPDX-License-Identifier: MIT
// host test for AnaBusyMarks.h (a frame waits only for the work submitted before it):
//   clang++ -std=gnu++17 -Wall -Wextra -Werror busymarks_test.cpp -o /tmp/t && /tmp/t
#include "AnaBusyMarks.h"
#include <stdio.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAILED line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main()
{
	static AnaBusyMarks b;
	const uint64_t stale = 1000;
	uint64_t now = 10, mark = 0;
	b.reset();
	// a surface the display never showed (the picture of a window that a program reads) gets no mark: the caller waits
	CHECK(!b.add(6, 1, now, stale));
	CHECK(!b.busy(6, &mark, now, stale) && mark == 0);
	CHECK(!b.busy(7, &mark, now, stale) && !b.busy(9, &mark, now, stale) && mark == 0);     // their first frames

	// the GPU is behind: frame N (submissions 1, 2) draws surface 6, the flip of N comes, then frame N+1 (3) marks the
	// same surface before N is done. Once 1 and 2 are done the flip of N may go though 3 is still outstanding.
	CHECK(b.add(6, 1, now, stale) && b.add(6, 2, now, stale) && b.add(7, 2, now, stale));
	mark = 0;
	CHECK(b.busy(6, &mark, now, stale) && mark == 2);
	CHECK(b.add(6, 3, now, stale));
	uint64_t m = mark;
	CHECK(b.busy(6, &m, now, stale));
	b.remove(6, 1);
	m = mark;
	CHECK(b.busy(6, &m, now, stale));       // 2 still drawing
	b.remove(6, 2);
	m = mark;
	CHECK(!b.busy(6, &m, now, stale));      // only 3 left, submitted after the frame
	m = 0;
	CHECK(b.busy(6, &m, now, stale) && m == 3);   // the next frame waits for 3
	m = 0;
	CHECK(b.busy(7, &m, now, stale) && m == 2);   // other surfaces keep their own marks
	b.remove(6, 3);
	b.remove(7, 2);
	b.remove(7, 99);                        // an IDLE nobody marked
	m = 0;
	CHECK(!b.busy(6, &m, now, stale) && !b.busy(7, &m, now, stale));

	// a lost IDLE: gone after `stale`
	CHECK(b.add(9, 5, now, stale));
	m = 0;
	CHECK(b.busy(9, &m, now + stale - 1, stale));
	m = 0;
	CHECK(!b.busy(9, &m, now + stale, stale));

	// full: the 65th live mark is refused (the caller waits for its GPU); stale ones make room
	b.reset();
	CHECK(!b.add(4, 1, now, stale));             // a new server's display has shown nothing yet
	CHECK(!b.busy(4, &(m = 0), now, stale) && !b.busy(5, &(m = 0), now, stale));
	for (uint64_t i = 1; i <= AnaBusyMarks::kN; i++) CHECK(b.add(4, i, now, stale));
	CHECK(!b.add(4, 100, now, stale));
	CHECK(b.add(4, 100, now + stale, stale));
	b.remove(4, 7);
	CHECK(b.add(5, 101, now, stale));
	CHECK(!b.busy(0, &(m = 0), now, stale));     // surface 0 is never busy

	// a surface that feeds a shown one (4) is known as that for half of `stale` after the last time; nothing else is. It gets no mark by add():
	// a program may read it, so a driver says so itself (put) for a server that knows (ANVGPU_TWIN_KNOWS)
	auto fed = [&](uint32_t sid, uint64_t seq, uint64_t at) { return !b.add(sid, seq, at, stale) && b.isFed(sid, at, stale) && b.put(sid, seq, at, stale); };
	b.reset();
	const uint64_t lasts = stale / AnaBusyMarks::kFedPart;
	CHECK(!b.feeds(8, 4, now, stale) && !b.add(8, 1, now, stale));                 // 4 isn't shown yet
	b.busy(4, &(m = 0), now, stale);
	CHECK(b.feeds(8, 4, now, stale) && fed(8, 1, now) && !fed(9, 1, now));
	CHECK(b.busy(8, &(m = 0), now, stale) && m == 1);                               // should the display get it after all: held back
	b.reset();
	b.busy(4, &(m = 0), now, stale);
	CHECK(b.feeds(8, 4, now, stale) && fed(8, 1, now + lasts - 1) && !fed(8, 2, now + lasts));
	CHECK(!b.feeds(0, 4, now, stale) && !b.feeds(8, 0, now, stale) && !b.feeds(4, 4, now, stale));
	// a program's picture (9) is drawn from the same surfaces, and from the shown one: that makes nobody a feeder of the screen
	CHECK(b.feeds(8, 4, now, stale) && !b.feeds(8, 9, now, stale) && !b.feeds(4, 9, now, stale) && !fed(9, 3, now));
	// nor does a feeder make one of what it is drawn from: a program's picture (10) of a window is read for such a surface too
	CHECK(b.isFed(8, now, stale) && !b.feeds(10, 8, now, stale) && !fed(10, 4, now));
	// said again: half of `stale` from then on
	CHECK(b.feeds(8, 4, now + 100, stale) && fed(8, 5, now + lasts + 99) && !fed(8, 6, now + lasts + 100));
	// the oldest goes first, and another server begins anew
	b.reset();
	b.busy(4, &(m = 0), now, stale);
	for (uint32_t i = 0; i <= AnaBusyMarks::kFed; i++) CHECK(b.feeds(100 + i, 4, now + i, stale));
	CHECK(!b.isFed(100, now + 40, stale) && b.isFed(101, now + 40, stale) && b.isFed(100 + AnaBusyMarks::kFed, now + 40, stale));
	b.reset();
	b.busy(4, &(m = 0), now, stale);
	CHECK(!b.isFed(101, now + 40, stale));

	// ids are used again: shown long ago does not count; the frames of 16 surfaces are known, the oldest goes first
	b.reset();
	b.busy(3, &(m = 0), now, stale);
	CHECK(b.add(3, 1, now + 10 * stale - 1, stale) && !b.add(3, 2, now + 10 * stale, stale));
	b.reset();
	for (uint32_t sid = 1; sid <= 17; sid++) b.busy(sid, &(m = 0), now + sid, stale);
	CHECK(!b.add(1, 1, now + 20, stale) && b.add(2, 1, now + 20, stale) && b.add(17, 1, now + 20, stale));
	if (!fails) printf("ok\n");
	return fails != 0;
}
