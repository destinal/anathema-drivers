// SPDX-License-Identifier: MIT
// test_gone.c: btgone.h, no macOS needed
#include "btgone.h"
#include <stdio.h>
#include <stdlib.h>
static unsigned checks;
#define OK(x) do { checks++; if (!(x)) { printf("test_gone.c:%d: %s\n", __LINE__, #x); return 1; } } while (0)
int main(void)
{
	struct btgone g = { 0 };
	uint64_t t = 1000000;
	OK(btgone_left(&g, t) == BTGONE_NEVER);                         /* nothing plugged in since the start */
	btgone_lost(&g, t);
	OK(btgone_left(&g, t) == BTGONE_MS);
	OK(btgone_left(&g, t + 3500) == BTGONE_MS - 3500);              /* the slowest return seen */
	OK(btgone_left(&g, t + BTGONE_MS - 1) == 1);
	OK(btgone_left(&g, t + BTGONE_MS) == 0 && btgone_left(&g, t + (1ull << 33)) == 0);
	btgone_back(&g);
	OK(btgone_left(&g, t + (1ull << 33)) == BTGONE_NEVER);
	btgone_lost(&g, t += 9000);                                     /* twice quickly: the second pull has its own time */
	btgone_back(&g);
	btgone_lost(&g, t += 9000);
	OK(btgone_left(&g, t + 9000) == 1000);
	btgone_sleep(&g, 1, t += 9000);                                 /* pulled, then asleep: nothing happens, however long */
	OK(btgone_left(&g, t) == BTGONE_NEVER && btgone_left(&g, t + 1000000) == BTGONE_NEVER);
	btgone_sleep(&g, 0, t += 1000000);
	OK(btgone_left(&g, t) == BTGONE_MS && btgone_left(&g, t + BTGONE_MS) == 0);
	btgone_back(&g);                                                /* pulled while asleep: seen before or after the waking message */
	btgone_sleep(&g, 1, t);
	btgone_lost(&g, t + 5);
	OK(btgone_left(&g, t + 50000) == BTGONE_NEVER);
	btgone_sleep(&g, 0, t += 50000);
	OK(btgone_left(&g, t + 3500) > 0 && btgone_left(&g, t + BTGONE_MS) == 0);
	btgone_back(&g);                                                /* there all the time: a sleep changes nothing */
	btgone_sleep(&g, 1, t);
	btgone_sleep(&g, 0, t);
	OK(btgone_left(&g, t + 1000000) == BTGONE_NEVER);
	printf("gone: %u checks\n", checks);
	return 0;
}
