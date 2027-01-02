/* SPDX-License-Identifier: MIT */
/* Which way an adapter goes: plain (AnathemaBTFirmware gives it its firmware and the service drives the adapter itself) or
 * virtual (AnathemaBTVirt drives it and shows macOS an adapter of its own). The one place for that choice: both drivers ask here in
 * their probe(), so exactly one of them takes an adapter. And, with one of each in the PC, which of them macOS gets to see.
 * No IOKit here: tools/btvirt/test_way.c plays the PC. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* the boot argument anbtvirt. An unknown value is off: a typing mistake must not change which driver runs. Without the argument it is
 * BTWAY_DEFAULT, for both drivers: if only one of them had it, an adapter would belong to both or to nobody */
#define BTWAY_DEFAULT 0u    /* 2u once a real PC with Intel Bluetooth and one with only a stick have started with anbtvirt=2 */
enum btway_mode { BTWAY_OFF, BTWAY_ALL, BTWAY_AUTO };
static inline enum btway_mode btway_mode(uint32_t arg) { return arg == 1 ? BTWAY_ALL : arg == 2 ? BTWAY_AUTO : BTWAY_OFF; }

/* the boot argument anbtlook without a value. Every run with a real adapter and every headset call was made with 0x98, none with the
 * plain look, so `automatic` shows that one. It doesn't keep the pairings over a change of adapter: no look does (btway_leads()) */
static inline uint32_t btway_look(enum btway_mode m) { return m == BTWAY_AUTO ? 0x98 : 0; }

/* by the driver that loads its firmware, which is the chip's family; the same rows for both drivers (ids.py) */
enum btway_family { BTWAY_UNTESTED, BTWAY_UNTOUCHED, BTWAY_INTEL, BTWAY_QUALCOMM, BTWAY_MEDIATEK, BTWAY_RUNS, BTWAY_REALTEK, BTWAY_FAMILIES };
enum btway_known { BTWAY_MEASURED, BTWAY_SIMULATED, BTWAY_UNKNOWN };    /* how it does the plain way */

/* `automatic` may say virtual only for a family that is known not to work plain. Nothing known: plain, the way with less in it */
static const struct btway_line { bool virt; enum btway_known known; const char *why; } btway_lines[BTWAY_FAMILIES] = {
	[BTWAY_UNTESTED]  = { false, BTWAY_UNKNOWN,   "no row of ours has seen one work; AnathemaBTVirt can't bring them up either" },
	[BTWAY_UNTOUCHED] = { false, BTWAY_UNKNOWN,   "CSR and Broadcom: on the service's own list, it drives them as they are" },
	[BTWAY_INTEL]     = { true,  BTWAY_MEASURED,  "AX200 and AX201: macOS finds no Bluetooth. The older ones share the firmware's ways and the refused commands" },
	[BTWAY_QUALCOMM]  = { true,  BTWAY_MEASURED,  "AR3012: Bluetooth stays Off. The row has only its kind" },
	[BTWAY_MEDIATEK]  = { false, BTWAY_UNKNOWN,   "the one Off on record came from a number the service has a loader for; not shown any more (btid.h)" },
	[BTWAY_RUNS]      = { false, BTWAY_UNKNOWN,   "made for Macs, runs without firmware from us" },
	[BTWAY_REALTEK]   = { false, BTWAY_MEASURED,  "UB500: On, pairs, types and plays the plain way" },
};

static inline enum btway_family btway_family(uint32_t vendor, bool untested, bool runs, bool qualcomm, bool mediatek)
{
	return untested ? BTWAY_UNTESTED : vendor == 0x0a12 || vendor == 0x0a5c ? BTWAY_UNTOUCHED : vendor == 0x8087 ? BTWAY_INTEL :
	    runs ? BTWAY_RUNS : qualcomm ? BTWAY_QUALCOMM : mediatek || vendor == 0x0e8d ? BTWAY_MEDIATEK : BTWAY_REALTEK;
}

/* true: AnathemaBTVirt's, false: AnathemaBTFirmware's. With `all` the untested rows belong to nobody, as ever */
static inline bool btway_virtual(enum btway_mode m, enum btway_family f) { return m == BTWAY_ALL || (m == BTWAY_AUTO && btway_lines[f].virt); }

/* One of each. macOS uses one adapter and pairs with that one only, so it gets to see one, and always the same. At every start with
 * another adapter than last time its service deletes all pairings, those of both (its log, 2027-01-01), so each change costs them.
 * Ours leads while its chip runs (btway_leads()): a stick plugged in, pulled or dying then changes nothing. With the boot argument
 * anbtstick=1, or when our chip doesn't run, a plain one that works comes first, whichever was there earlier; ours stays behind it,
 * with its chip running, and comes when the plain one is gone for good */
enum btway_see { BTWAY_NONE, BTWAY_DEAD, BTWAY_COMING, BTWAY_READY };    /* the best plain one: none, one that answers nobody, not decided yet, works */
enum btway_next { BTWAY_STAY, BTWAY_SHOW, BTWAY_HIDE };
enum {
	BTWAY_GONE_MS = 10000,          /* as BTGONE_MS: a reset after the firmware, a quick replug, the bus after a sleep */
	BTWAY_COMING_MS = 30000,        /* firmware takes 1 to 6 s; longer is a chip without a file, or one that doesn't take it */
	BTWAY_START_MS = 5000,          /* at a start of macOS the built-in one may be found first: so long a stick has to appear. Our chip's firmware takes most of it anyway */
	BTWAY_LATE_MS = 20000,          /* launchd starts an ended service 10 s after its last start, and it opens what it finds within about 2 */
	BTWAY_LOOKS = 5,                /* about a second apart: a new device that no driver has looked at yet */
};
struct btway { uint64_t seen, from, ran; bool asked, had, asleep, late, begun, lost; };   /* late: the service may have looked when a plain one was there */

/* did its chip answer, all in all? `told`: it said what it is; `silent`: and then nothing to a reset, for seconds. The service may still
 * have that one, where it's the only one. Next to ours it doesn't count: ours made room for it, and there was no Bluetooth (2027-01-01) */
static inline bool btway_answers(bool told, bool silent) { return told && !silent; }
/* does a plain one work? `busy`: AnathemaBTFirmware is at it; `answers`: its chip has answered commands, as the service's first ones;
 * `silent`: AnathemaBTFirmware waited for it for seconds, which needs no more looks: ours came while the dead one still had its number, and
 * the service took that one, twice (116 s without Bluetooth, 2027-01-01). `looks`: how often it was seen with neither. Nobody's word is taken for it: a dead stick must not take Bluetooth from a good adapter */
static inline enum btway_see btway_judge(bool busy, bool answers, bool silent, uint32_t looks)
{
	return busy ? BTWAY_COMING : answers ? BTWAY_READY : !silent && looks < BTWAY_LOOKS ? BTWAY_COMING : BTWAY_DEAD;
}

/* our adapter could be shown from now on */
static inline void btway_ask(struct btway *w, uint64_t now) { w->seen = w->from = now; w->asked = true; w->had = false; }
/* no USB while asleep, and after waking a plain one is given to macOS anew: both times count from there */
static inline void btway_sleep(struct btway *w, bool down, uint64_t now) { w->asleep = down; w->seen = w->from = now; }

/* how the two drivers tell each other. On IOResources: ours leads now. On an adapter: put aside, and its number until then */
#define BTWAY_LEADS "AnathemaBTLeads"
#define BTWAY_ASIDE "AnathemaBTAside"
/* what to do with the number of a plain one. `leads`: ours does; `put`: put aside; `hidden`: it shows a number nobody drives, and when it isn't
 * put aside that's AnathemaBTFirmware's doing for a moment, whose number must not be taken for its own */
enum btway_number { BTWAY_LEAVE, BTWAY_TAKE, BTWAY_RETURN };
static inline enum btway_number btway_number(bool leads, bool put, bool hidden, enum btway_see is)
{
	if (is == BTWAY_COMING || is == BTWAY_NONE)
		return BTWAY_LEAVE;
	if (leads || is == BTWAY_DEAD)
		return hidden ? BTWAY_LEAVE : BTWAY_TAKE;
	return put ? BTWAY_RETURN : BTWAY_LEAVE;
}
/* a new adapter of ours: it leads again, whatever the last one did */
static inline void btway_new(struct btway *w) { w->begun = w->lost = false; }
/* does ours lead? Until its chip hasn't run for BTWAY_COMING_MS. Then the plain ones may come, and when ours runs again it leads only
 * once macOS sees it: a stick that is in use by then is not taken away. `stick`: the boot argument anbtstick=1 */
static inline bool btway_leads(struct btway *w, uint64_t now, bool stick, bool able, bool shown)
{
	if (stick)
		return false;
	if (able || !w->begun || w->asleep)
		w->ran = now;
	w->begun = true;
	if (w->lost ? able && shown : now - w->ran >= BTWAY_COMING_MS)
		w->lost = !w->lost;
	return !w->lost;
}

/* asked about once a second while the real adapter of ours is there. `able`: its chip runs; `shown`: macOS sees ours; `taken`: and the
 * service has it open. The service takes an adapter only while it starts. One that started just when a dying stick was back for a moment
 * has that one, and nothing tells it about ours: Bluetooth stayed off until the stick was pulled (2027-01-01). So ours leaves once and
 * comes again, which ends such a service. Once for each plain one that came or went, never with the built-in one alone.
 * `leads`: btway_leads() just now; then a plain one never makes ours leave, and ours waits for none */
static inline enum btway_next btway_next(struct btway *w, uint64_t now, bool leads, bool able, bool shown, bool taken, enum btway_see see)
{
	if (w->asleep)
		return BTWAY_STAY;
	if (leads && see > BTWAY_COMING)
		see = BTWAY_COMING;             /* put aside a moment ago: it was there for the service, no more than that */
	if (shown) {
		if (see == BTWAY_COMING) {
			w->seen = now;
			w->late = true;
		}
		if (see != BTWAY_READY) {
			if (!w->late || now - w->seen < BTWAY_LATE_MS)
				return BTWAY_STAY;
			w->late = false;
			if (taken)
				return BTWAY_STAY;
			btway_ask(w, now);
			return BTWAY_HIDE;
		}
		btway_ask(w, now);
		w->had = true;
		return BTWAY_HIDE;
	}
	if (!w->asked)
		btway_ask(w, now);
	if (see >= BTWAY_COMING) {
		w->seen = now;
		w->had = true;
	}
	if (see == BTWAY_READY)
		w->from = now;
	bool go = leads || (see == BTWAY_NONE ? now - w->seen >= (w->had ? BTWAY_GONE_MS : BTWAY_START_MS) : see == BTWAY_DEAD ? now - w->from >= BTWAY_START_MS :
	    see == BTWAY_COMING && now - w->from >= BTWAY_COMING_MS);
	if (go && able) {
		w->asked = false;
		w->late = w->had;
		w->seen = now;
	}
	return go && able ? BTWAY_SHOW : BTWAY_STAY;
}
