// SPDX-License-Identifier: MIT
// btgone.h: how long our adapter outlives the real one. macOS may only learn of a loss that lasts: an adapter that resets itself, gets its
// firmware or wakes up leaves the bus too and is back at once, often under other ids. As drivers of storage networks do it (FreeBSD isp(4)
// gone_device_time, SCSI dev_loss_tmo): a short loss stays hidden, a long one is passed on. No code of theirs.
// Measured from "off the bus" to "on the bus": 0.5 s with firmware just loaded, 3.4 s the slowest replug by script. Too early costs the user
// a restart of the Bluetooth service, too late only an old picture in the menu bar.
#pragma once
#include <stdint.h>

#define BTGONE_MS 10000u
#define BTGONE_NEVER UINT32_MAX

struct btgone { uint64_t since; uint8_t away, asleep; };        /* all zero: no adapter was ever there, nothing to take back */

static inline void btgone_lost(struct btgone *g, uint64_t now) { g->away = 1; g->since = now; }
static inline void btgone_back(struct btgone *g) { g->away = 0; }
/* no USB while asleep, and after waking the bus needs its time again: counted anew. Also when the sleep was called off */
static inline void btgone_sleep(struct btgone *g, int down, uint64_t now) { g->asleep = !!down; g->since = now; }
/* ms until ours has to go, 0: now */
static inline uint32_t btgone_left(const struct btgone *g, uint64_t now)
{
	if (!g->away || g->asleep)
		return BTGONE_NEVER;
	uint64_t t = now - g->since;
	return t >= BTGONE_MS ? 0 : (uint32_t)(BTGONE_MS - t);
}
