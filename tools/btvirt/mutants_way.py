#!/usr/bin/env python3
"""mutants_way.py: plants one mistake after the other in btway.h; test_way.c has to catch every one (as mutants.py)."""
import os, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
here = os.path.dirname(os.path.abspath(__file__)); F = here + "/../../AnathemaBTFirmware/btway.h"; src = open(F).read()
M = [
	("automatic with the plain look", "m == BTWAY_AUTO ? 0x98 : 0", "0"),
	("the other look with `all`, too", "m == BTWAY_AUTO ? 0x98 : 0", "m ? 0x98 : 0"),
	("a chip that went silent counts as one that works", "return told && !silent;", "return told;"),
	("one that never said what it is counts", "return told && !silent;", "return !silent;"),
	("automatic without the argument", "BTWAY_DEFAULT 0u", "BTWAY_DEFAULT 2u"),
	("everything without the argument", "BTWAY_DEFAULT 0u", "BTWAY_DEFAULT 1u"),
	("an unknown value is on", "arg == 2 ? BTWAY_AUTO : BTWAY_OFF", "arg ? BTWAY_AUTO : BTWAY_OFF"),
	("1 is automatic", "arg == 1 ? BTWAY_ALL : arg == 2", "arg == 1 || arg == 2"),
	("intel plain", "[BTWAY_INTEL]     = { true,", "[BTWAY_INTEL]     = { false,"),
	("ar3012 plain", "[BTWAY_QUALCOMM]  = { true,", "[BTWAY_QUALCOMM]  = { false,"),
	("ub500 virtual", "[BTWAY_REALTEK]   = { false,", "[BTWAY_REALTEK]   = { true,"),
	("mediatek virtual, nothing known", "[BTWAY_MEDIATEK]  = { false,", "[BTWAY_MEDIATEK]  = { true,"),
	("csr virtual", "[BTWAY_UNTOUCHED] = { false,", "[BTWAY_UNTOUCHED] = { true,"),
	("untested virtual", "return untested ? BTWAY_UNTESTED : vendor == 0x0a12", "return vendor == 0x0a12"),
	("the kind of the row not asked", "qualcomm ? BTWAY_QUALCOMM : mediatek", "mediatek"),
	("automatic takes all", "(m == BTWAY_AUTO && btway_lines[f].virt)", "(m == BTWAY_AUTO)"),
	("all leaves some", "return m == BTWAY_ALL || (m == BTWAY_AUTO &&", "return (m != BTWAY_OFF &&"),
	("ours although the plain one works", "	if (see == BTWAY_READY)\n		w->from = now;\n	bool go = leads || (see == BTWAY_NONE", "	bool go = leads || (see == BTWAY_READY || see == BTWAY_NONE"),
	("both for ever", "		if (see != BTWAY_READY) {", "		if (true) {"),
	("a service that looked too early stays so", "			w->late = false;\n			if (taken)", "			w->late = false;\n			if (true)"),
	("ours taken from a service that has it", "			if (taken)\n				return BTWAY_STAY;\n", ""),
	("again and again", "			w->late = false;\n			if (taken)", "			if (taken)"),
	("also with the built-in one alone", "		w->late = w->had;", "		w->late = true;"),
	("not after a plain one that was pulled", "		w->late = w->had;", "		w->late = false;"),
	("a moment beside ours is forgotten", "			w->seen = now;\n			w->late = true;", "			w->seen = now;"),
	("counted from before that moment", "			w->seen = now;\n			w->late = true;", "			w->late = true;"),
	("no time for launchd", "now - w->seen < BTWAY_LATE_MS", "false"),
	("its time counted from the plain one", "		w->late = w->had;\n		w->seen = now;", "		w->late = w->had;"),
	("ours goes before the other works", "		if (see != BTWAY_READY) {", "		if (see == BTWAY_NONE) {"),
	("no patience with a quick replug", "now - w->seen >= (w->had ? BTWAY_GONE_MS : BTWAY_START_MS)", "true"),
	("no patience after it took over", "		w->had = true;\n		return BTWAY_HIDE;", "		return BTWAY_HIDE;"),
	("no wait for a stick at the start", "w->had ? BTWAY_GONE_MS : BTWAY_START_MS", "w->had ? BTWAY_GONE_MS : 0"),
	("the long wait with one adapter only", "w->had ? BTWAY_GONE_MS : BTWAY_START_MS", "BTWAY_GONE_MS"),
	("the short wait for a pulled one too", "w->had ? BTWAY_GONE_MS : BTWAY_START_MS", "BTWAY_START_MS"),
	("a dead one holds ours back", "see == BTWAY_DEAD ? now - w->from >= BTWAY_START_MS", "see == BTWAY_DEAD ? false"),
	("a dead one: no wait for a better one at the start", "see == BTWAY_DEAD ? now - w->from >= BTWAY_START_MS", "see == BTWAY_DEAD ? true"),
	("a dead one works", "!silent && looks < BTWAY_LOOKS ? BTWAY_COMING : BTWAY_DEAD", "BTWAY_READY"),
	("nobody is ever dead", "!silent && looks < BTWAY_LOOKS ? BTWAY_COMING : BTWAY_DEAD", "BTWAY_COMING"),
	("dead at first sight", "!silent && looks < BTWAY_LOOKS ? BTWAY_COMING : BTWAY_DEAD", "BTWAY_DEAD"),
	("a silent one is looked at five times more", "!silent && looks", "looks"),
	("works while its firmware loads", "busy ? BTWAY_COMING : answers ? BTWAY_READY :", "answers ? BTWAY_READY : busy ? BTWAY_COMING :"),
	("never ours after the plain one", "now - w->seen >= (w->had ? BTWAY_GONE_MS : BTWAY_START_MS)", "!w->had"),
	("waits for a broken one for ever", "see == BTWAY_COMING && now - w->from >= BTWAY_COMING_MS", "false"),
	("a new start of the chip counts anew", "	if (see == BTWAY_READY)\n		w->from = now;", "	if (see != BTWAY_COMING)\n		w->from = now;"),
	("the time it worked counts", "	if (see == BTWAY_READY)\n		w->from = now;", ""),
	("the last look not noted", "		w->seen = now;\n		w->had", "		w->had"),
	("decides while asleep", "	if (w->asleep)\n		return BTWAY_STAY;\n", ""),
	("the sleep counts", "w->asleep = down; w->seen = w->from = now;", "w->asleep = down;"),
	("shown without a running chip", "	return go && able ?", "	return go ?"),
	("anbtstick=1 does nothing", "	if (stick)\n		return false;\n", ""),
	("the lead never lost", "now - w->ran >= BTWAY_COMING_MS)", "false)"),
	("the lead lost at once", "now - w->ran >= BTWAY_COMING_MS)", "!able)"),
	("a stick in use taken away when ours runs again", "able && shown :", "able :"),
	("the lead never comes back", "able && shown :", "false :"),
	("the lead back without a chip", "able && shown :", "shown :"),
	("the sleep counts for the lead", "|| w->asleep)\n		w->ran", ")\n		w->ran"),
	("no time for the first firmware", "able || !w->begun ||", "able ||"),
	("a new adapter of ours has the last one's state", "w->begun = w->lost = false;", ""),
	("a working stick makes the leading one go", "	if (leads && see > BTWAY_COMING)\n		see = BTWAY_COMING;", ""),
	("the leading one waits for a stick", "bool go = leads ||", "bool go ="),
	("a hidden number taken for its own", "return hidden ? BTWAY_LEAVE : BTWAY_TAKE;", "return BTWAY_TAKE;"),
	("a working one not put aside", "if (leads || is == BTWAY_DEAD)", "if (is == BTWAY_DEAD)"),
	("a dead one not put aside", "if (leads || is == BTWAY_DEAD)", "if (leads)"),
	("put aside for ever", "return put ? BTWAY_RETURN : BTWAY_LEAVE;", "return BTWAY_LEAVE;"),
	("the number taken while the other driver has it", "is == BTWAY_COMING || is == BTWAY_NONE)", "is == BTWAY_NONE)"),
	("the question over before the answer could be used", "	if (go && able)", "	if (go)"),
]
def one(m):
	name, a, b = m
	if src.count(a) != 1: return name, "TEXT %d times" % src.count(a)
	with tempfile.TemporaryDirectory() as d:
		os.makedirs(d + "/AnathemaBTFirmware"); os.makedirs(d + "/tools/btvirt")
		open(d + "/AnathemaBTFirmware/btway.h", "w").write(src.replace(a, b))
		for n in ("test_way.c", "btgone.h"): open(d + "/tools/btvirt/" + n, "w").write(open(here + "/" + n).read())
		c = subprocess.run(["clang", "-std=gnu2x", "-w", "-O1", "-o", d + "/t", d + "/tools/btvirt/test_way.c"], capture_output=True, text=True)
		if c.returncode: return name, "DOES NOT COMPILE " + c.stderr[:200]
		r = subprocess.run([d + "/t"], capture_output=True, text=True, timeout=60)
		return name, r.stdout.strip() if r.returncode == 1 else "NOT CAUGHT"
with ThreadPoolExecutor(8) as x: R = list(x.map(one, M))
bad = [r for r in R if not r[1].startswith("test_way.c:")]
for n, w in (R if "-v" in sys.argv else bad): print("%s: %s" % (n, w))
print("way: %d of %d mistakes caught" % (len(R) - len(bad), len(R))); sys.exit(bool(bad))
