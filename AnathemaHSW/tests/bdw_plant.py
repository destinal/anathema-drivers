#!/usr/bin/env python3
# Plants one defect after the other into a copy of the engine: bdw_test must fail with each. OUT = a folder for the copies and programs
import os, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
NICE = os.environ.get("NICE", "nice -n 39").split()
here = os.path.dirname(os.path.abspath(__file__)); out = os.environ["OUT"]; src = {f: open(here + "/../" + f).read() for f in ("hgt.cpp", "hgt.h", "hgt_eu.cpp", "hgt_eu.h", "hgt_marks.h")}
plants = [
 ("stage 2 resets", "\th->up = false;\n\thgtStop(h);\n\treturn HGT_ESTAGE;", "\thgtStop(h);\n\treturn HGT_ESTAGE;"),
 ("clock kept out, back after sleep", "if (!h->noClock) clock(h, cap);", "clock(h, cap);"),
 ("stage 1 wakes", 'if (h->ops.step) look(h);', 'if (h->ops.step) { look(h); forcewake(h, true); }'),
 ("park: work on the ring", "|| !hgtIdle(h) || onRing(h)) return;", "|| h->put != h->issued) return;"),
 ("park: the old answer is taken for the new one", "if ((!h->up || h->released) && !until(", "if (!h->up && !until("),
 ("park: never", "\tpark(h);\n}", "}"),
 ("park: clock stays high", "h->ops.now(h->ops.ctx) - h->startNs > HGT_SLOW_NS;", "false;"),
 ("park: clock stays low", "if (h->slow) { h->slow = false; wr(h, RPNSWREQ, h->top << 24); }", ""),
 ("park: low clock asked for again and again", "\th->slow |= slow;\n", ""),
 ("park: tries again after it didn't wake", "h->st.unparkFails++; h->noPark = true;", "h->st.unparkFails++;"),
 ("park: not asked again after it didn't wake", "!h->parked && !wakeUp(h)) return;", "!h->parked) return;"),
 ("park: gives up at once", "if (!forcewake(h, true)) { tooLong(h, h->deafNs); return h->lost; }", "if (!forcewake(h, true)) { h->lost = h->stuck = true; return true; }"),
 ("park: a job begins with a sleeping engine", "\tif (!h->lost && h->put != h->issued && !canWake(h)) return;", "\t"),
 ("park: the sleep isn't set up", "if (!h->rcKnown) { sleepStates(h); h->rcKnown = true; }", ""),
 ("park: the firmware's setting isn't given back", "\tif (h->rcSet) wr(h, RC_CONTROL, h->rcWas);\n", ""),
 ("park: not set up after the PC's sleep", "h->rcSet = h->rcKnown = h->slow = false;", "h->rcSet = h->slow = false;"),
 ("park: stopped without waking it", "if (canWake(h)) off(h);\n\t\tif (h->stuck)", "if (h->awake) off(h);\n\t\tif (h->stuck)"),
 ("park: a look leaves it awake", "\tl->acthd2 = rd(h, RING_ACTHD);\n\tpark(h);", "\tl->acthd2 = rd(h, RING_ACTHD);"),
 ("park: switched off, the clock stays low", "if (canWake(h) && h->slow) {", "if (canWake(h) && false) {"),
 ("park: the switch does nothing", "if (h->noPark || h->noClock ||", "if (h->noClock ||"),
 ("copy writable", "on ? pteRO(", "on ? pteOf("),
 ("copy stays mapped", "\tshow(h, j.s, j.copyPage, j.shown, false);\n", ""),
 ("ring's part shown", "j.shown = c->pages ? c->progAt / 1024 - c->at : 0;", "j.shown = c->pages ? c->progAt / 1024 - c->at + 1 : 0;"),
 ("piece not emptied", "{ __builtin_memset(h->chunk[i].cpu, 0, 256 * 4096); h->chunkOf[i] = s; }", "h->chunkOf[i] = s;"),
 ("pieces shared", "k = h->copyUsed[i] || (o != s && !(fresh && !o)) ? 0", "k = h->copyUsed[i] || (o && !o->open) ? 0"),
 ("TLB kept", "PC_GLOBAL_GTT | PC_TLB_INV |", "PC_GLOBAL_GTT |"),
 ("directories not loaded", "\tfor (uint32_t n = 4; n--;) {\n\t\tput(o, MI(OP_LRI, 1));", "\tfor (uint32_t n = 0; n--;) {\n\t\tput(o, MI(OP_LRI, 1));"),
 ("high half of a directory forgotten", "put(o, (uint32_t)(ppDir(s, n) >> 32));", "put(o, 0);"),
 ("reset without asking", "\tif (ok) {\n\t\twr(h, RESET_CTL", "\tif (false) {\n\t\twr(h, RESET_CTL"),
 ("reset although not ready", "\t\tif (!ok) { LOG(h, \"the engine isn't ready", "\t\tif (!ok) { ok = true; LOG(h, \"the engine isn't ready"),
 ("privileged batch", "cmd != (MI(OP_BATCH_START, 1) | MI_BATCH_PPGTT)", "false"),
 ("batch outside of the copy", "p.prog[i + 1] < HGT_COPY_VA + c->at * 4096", "false"),
 ("start's own client left in the global table", "\tif (!h->stuck) {                                        // or place 1", "\tif (false) {                                        // or place 1"),
 ("pipe control of Haswell's length", "put(o, 0); put(o, v); put(o, 0); }\nvoid srm", "put(o, 0); put(o, v); }\nvoid srm"),
 ("client maps into the copies", "va >= HGT_VA_SIZE || pages > (HGT_VA_SIZE - va) >> 12) return HGT_EINVAL;\n\tfor (uint32_t i", "false) return HGT_EINVAL;\n\tfor (uint32_t i"),
 ("no clearing between two clients", "if (other && !clearEU", "if (false && !clearEU"),
 ("no reset before another client", "if (other && !fresh && !reset", "if (false && !fresh && !reset"),
 ("marks not looked at", "seen = hgtClearSeen((const volatile uint32_t *)h->eu.cpu, h->mark);\n\t\tif (seen", "seen = EU_ALL;\n\t\tif (seen"),
 ("clearing without the modes set", ("\t\tstate8(o);\n\t\tput(o, MI(OP_BATCH_START", "for (const auto &r : kState8) wr(h, r[0], r[1]);"), ("\t\tput(o, MI(OP_BATCH_START", "")),      # the reset before it writes them too: one of the two is enough
 ("a client's mode stays on", " | mDis(NP_PMA_FIX_ENABLE | NP_EARLY_Z_FAILS_DISABLE)", ""),
 ("no local memory in the level 3 cache", "\t{L3CNTLREG, L3CNTLREG_VALUE},", "\t"),
 ("split of the level 3 cache without its flushes", "PC_CS_STALL | PC_SCOREBOARD, 0, 0);\n\tflush(o);", "PC_CS_STALL | PC_SCOREBOARD, 0, 0);"),
 ("clearing in the last client's directories", "\t\tload(o, k);\n", "\t\tload(o, h->residue == HGT_NOBODY ? k : h->residue);\n"),      # leaving the line out is none: whoever leaves or starts the engine has loaded them already
 ("clearing always at the same place", "h->euVa = (uint32_t)(((r & 0x3ff) % (HGT_PTS - 1) + 1) << TABLE | ((r >> 10 & 0x3ff) % (PT_MASK + 1 - EU_PAGES + 1)) << 12);", "h->euVa = 5u << TABLE;"),
 ("another chip's fuses: slices", "(f2 >> 25 & 7) != 3", "false"),
 ("another chip's fuses: subslices", "f2 >> 21 & 7 ||", "false ||"),
 ("another chip's fuses: units, first slice", "|| d0 ||", "||"),
 ("another chip's fuses: units, second slice", "d1 & 0xffff) {", "false) {"),
 ("the third slice's fuses count", "d1 & 0xffff) {", "d1) {"),
 ("half of the threads", "o.put((EU_THREADS - 1) << 16 | 2 << 8", "o.put((EU_THREADS / 2 - 1) << 16 | 2 << 8", "hgt_eu.cpp"),
 ("half of the groups", "REST = EU_THREADS - SLM_GROUPS", "REST = EU_THREADS / 2 - SLM_GROUPS", "hgt_eu.cpp"),
 ("one slice only", "| 1 << 7 | 1 << 6); o.put(0); o.put(2 << 16 | 2);", "| 1 << 7 | 1 << 6); o.put(1); o.put(2 << 16 | 2);", "hgt_eu.cpp"),
 ("local memory of one slice", "SLM_GROUPS = EU_SLMS,", "SLM_GROUPS = 3,", "hgt_eu.cpp"),
 ("a mark where no thread is counts", "case EU_NONE: n |= EU_ODD; break;", "case EU_NONE: break;", "hgt_eu.cpp"),
 ("units numbered 0 to 7", "i < 1024 && (i >> 7 & 3) < 3 && !(i >> 3 & 4) && (i & 7) < 7", "i < 1024 && (i >> 7 & 3) < 3 && (i >> 3 & 15) < 8 && (i & 7) < 7", "hgt_eu.h"),
 ("a third slice counts", "return i < 1024 && (i >> 7 & 3) < 3", "return (i >> 7 & 3) < 3", "hgt_eu.h"),
 ("local memories' marks not looked at", "case EU_LOCAL: n += 1 << 16; break;", "case EU_LOCAL: n = (n & 0xffff) | EU_SLMS << 16; break;", "hgt_eu.cpp"),
 # the probe for read-only pages
 ("the probe's page is writable", ".cpu)[i] = pteRO(m.bus[i]);", ".cpu)[i] = pteOf(m.bus[i]);"),
 ("the probe's marks are writable", "if (h->marksRO) for", "if (false) for"),
 ("the probe doesn't look at the page", "if (d[1024 + i]) { got &= ~HGT_RO_COMMAND; through = true; }", ""),
 ("the probe doesn't look at the marks", "if (!all && !h->lost && !hgtClearSeen((const volatile uint32_t *)h->eu.cpu, h->mark)) got", "if (!h->lost) got"),
 ("a chip that fails the probe is opened", "if (!h->roGood) {", "if (false) {"),
 ("the probe's answer is always good", "h->roGood = got == HGT_RO_GOOD && !h->lost;", "h->roGood = true;"),
 # the chip goes by the directory as it was when it was loaded (start C, 2026-12-30)
 ("directory: the probe maps behind its loading", ("\tif (!hgtMap(h, k, va, m.bus, 3)) {\n", "const bool in = enter(h, k);"), ("\tif (enter(h, k) && !hgtMap(h, k, va, m.bus, 3)) {\n", "const bool in = true;")),
 ("directory: more memory isn't noted", "\t\tif (h->cur == s) s->stale = true;                   // the chip read", "\t\t// the chip read"),
 ("directory: the copies' tables aren't noted", "\t\tif (h->cur == s) s->stale = true;\n\t}\n\treturn true;", "\t}\n\treturn true;"),
 ("directory: the note is ignored", "if (j.s != h->cur || j.s->stale) {", "if (j.s != h->cur) {"),
 ("directory: not loaded where the clearing's table moved", "\t\tload(o, k);\n\t\tinvalidate(o);\n\t\tstate8(o);", "\t\tinvalidate(o);\n\t\tstate8(o);"),
 ("probe: the kernel's space is left twice", "\tif (left) h->cur = nullptr; ", "\tif (left) ; "),
 ("probe: no second try", "\tif (silent) { ", "\tif (false) { "),
 ("probe: a second try behind a write that went through", "*silent = !answer && !through;", "*silent = !answer;"),
 ("probe: a second try whatever was seen", "*silent = !answer && !through;", "*silent = true;"),
 ("probe: its table stays, the clearing's comes on top", "\t\t\ttable = k->pt[va >> TABLE]; k->pt[va >> TABLE] = HgtMem{};\n\t\t\tif", "\t\t\tif"),
 # for one program (HGT_CLEAR_PROVEN 0)
 ("a second program gets in", "if (h->taken && (", "if (false && (", "one"),
 ("the first program is forgotten", "\t\th->taken = true;\n", "", "one"),
 ("nobody's program counts as the same", "(!owner.pid || h->only.pid != owner.pid", "(h->only.pid != owner.pid", "one"),
 ("the user isn't compared", "h->only.uid != owner.uid", "false", "one"),
 ("the code isn't compared", "__builtin_memcmp(h->only.code, owner.code, sizeof owner.code)))", "false))", "one"),
 # the engine's stop; hsw: seen by Haswell's tests
 ("stop: without the idle bit it's a hang", "if (!came || !l.empty || !l.told) return false;", "if (!came || !l.empty || !l.idle || !l.told) return false;"),
 ("stop: only one stop", "while (l.tries++, !(l.zero = ringOff(h)) && came && h->ops.now(h->ops.ctx) < end)", "while (l.tries++, !(l.zero = ringOff(h)) && false)"),
 ("stop: a ring that isn't empty will do", "if (!came || !l.empty || !l.told) return false;", "if (!came || !l.told) return false;"),
 ("stop: a hang isn't looked for", "const bool there = came(h, 50000, patient);", "came(h, 50000, patient); const bool there = true;"),
 ("stop: no reset for a head that stays", "		l.zero = resetEngine(h) && forcewake(h, true);\n", "		l.zero = false;\n"),
 ("stop: a head that stays is no matter", "	if (!l.zero) {\n		if (h->st.headStuck", "	if (!l.zero) l.zero = true;\n	if (false) {\n		if (h->st.headStuck"),
 ("stop: whoever was cleared behind is to blame", "!h->clearOdd && !quiet()", "!quiet()"),
 ("stop: without the idle bit it's a hang, hsw", "if (!came || !l.empty || !l.told) return false;", "if (!came || !l.empty || !l.idle || !l.told) return false;", "hsw"),
 ("stop: only one stop, hsw", "while (l.tries++, !(l.zero = ringOff(h)) && came && h->ops.now(h->ops.ctx) < end)", "while (l.tries++, !(l.zero = ringOff(h)) && false)", "hsw"),
 ("stop: a bare reset after a client, hsw", "		if (h->cur && h->cur->idx) return false;\n", "", "hsw"),
 ("keep: the one before loses its device", "else if (!l.came) { if (h->st.outKept++", "else if (!l.came) { out->dead = true; if (h->st.outKept++"),
 ("keep: half of an image goes back in", "if (s->torn) { copy(", "if (false) { copy("),
 ("keep: nobody says that the image is half", "h->cur->torn = h->cur->idx && !h->stand.saved;", "h->cur->torn = false;"),
 ("keep: the saving is taken for done", "h->stand.saved = there || hws(h, HGT_HWS_SAVED) == n;", "h->stand.saved = true;"),
 ("keep: a whole image is thrown away", "h->stand.saved = there || hws(h, HGT_HWS_SAVED) == n;", "h->stand.saved = false;"),
 ("keep: the other copy is never made", "copy(s->kept.cpu, s->ctx.cpu, HGT_CTX_PAGES * 4096);", ""),
 ("keep: the other copy is the kernel's", "copy(s->kept.cpu, s->ctx.cpu, HGT_CTX_PAGES * 4096);", "copy(s->kept.cpu, h->space[0].ctx.cpu, HGT_CTX_PAGES * 4096);"),
 ("keep: work that never ends is forgiven for ever", "const bool again = !l.quiet && tooOften(out, now) == 3;", "const bool again = false;"),
 ("keep: work that never ends, once is enough", "!l.quiet && tooOften(out, now) == 3;", "!l.quiet;"),
 ("keep: work that never ends, twice is enough", "!l.quiet && tooOften(out, now) == 3;", "!l.quiet && tooOften(out, now) >= 2;"),
 ("keep: registers that don't load, two tries", "out = tooOften(s, h->ops.now(h->ops.ctx)) == 3;", "out = tooOften(s, h->ops.now(h->ops.ctx)) >= 2;"),
 ("keep: nothing is ever forgotten", "const uint32_t n = 1 + (s->odd[1] && t - s->odd[1] < HGT_ODD_NS) + (s->odd[0] && t - s->odd[0] < HGT_ODD_NS);", "const uint32_t n = 1 + !!s->odd[1] + !!s->odd[0];"),
 ("keep: a stuck saving counts as its work", "!l.quiet && tooOften(out, now) == 3;", "tooOften(out, now) == 3;"),
 ("keep: registers that don't load, one try", "out = tooOften(s, h->ops.now(h->ops.ctx)) == 3;", "out = true;"),
 ("keep: registers that don't load, tries for ever", "out = tooOften(s, h->ops.now(h->ops.ctx)) == 3;", ""),
 ("keep: the kernel's tries are never forgotten", "	h->space[0].odd[0] = h->space[0].odd[1] = 0;", ""),
 ("keep: only its own success forgets them", "	h->space[0].odd[0] = h->space[0].odd[1] = 0;", "	if (!s->idx) s->odd[0] = s->odd[1] = 0;"),
 ("keep: the copy is made only once", "if (s->keptNs && (", "if (s->keptNs || ("),
 ("keep: the copy is made every time", "(s->completed > HGT_KEPT_JOBS && t - s->keptNs < HGT_KEPT_NS)", "false"),
 ("keep: the copy waits from the start", "s->completed > HGT_KEPT_JOBS && ", ""),
 ("keep: the copy gets too old", "HGT_KEPT_NS = 1000000000", "HGT_KEPT_NS = 3000000000", "hgt.h"),
 ("keep: the next one pays for it", "if (!l.came) { charge(out->prog, now - t); t = now; }", ""),
 ("keep: the one before loses its device, hsw", "else if (!l.came) { if (h->st.outKept++", "else if (!l.came) { out->dead = true; if (h->st.outKept++", "hsw"),
 ("keep: half of an image goes back in, hsw", "if (s->torn) { copy(", "if (false) { copy(", "hsw"),
 ("keep: the other copy is never made, hsw", "copy(s->kept.cpu, s->ctx.cpu, HGT_CTX_PAGES * 4096);", "", "hsw"),
 ("keep: registers that don't load, one try, hsw", "out = tooOften(s, h->ops.now(h->ops.ctx)) == 3;", "out = true;", "hsw"),
 ("keep: half of a job goes on without its registers, cut", "(!l.saved && halfDone(h, out))", "false", "hsw", "cut"),
 ("keep: a waiting rest isn't seen, cut", "if (j.s == s && j.progDone && j.progDone < j.progLen) return true;", "if (j.s == s && j.progDone && j.progDone < j.progLen && i < h->issued) return true;", "hsw", "cut"),
 ("keep: whoever has a job waiting loses it, cut", "if (j.s == s && j.progDone && j.progDone < j.progLen) return true;", "if (j.progDone < j.progLen) return true;", "hsw", "cut"),
 ("the thread that hasn't started, hsw", "h->stand.thread = true;", "", "hsw"),
 # the test build: the driver's own marks
 ("marks: no clearing between two clients", "if (other && !clearEU", "if (false && !clearEU", "marks"),
 ("marks: units numbered 0 to 7", "i < 1024 && (i >> 7 & 3) < 3 && !(i >> 3 & 4) && (i & 7) < 7", "i < 1024 && (i >> 7 & 3) < 3 && (i >> 3 & 15) < 8 && (i & 7) < 7", "hgt_eu.h", "marks"),
 ("marks: half of the threads cleared", "o.put((EU_THREADS - 1) << 16 | 2 << 8", "o.put((EU_THREADS / 2 - 1) << 16 | 2 << 8", "hgt_eu.cpp", "marks"),
 ("marks: clearing leaves something, says all is well", "__builtin_memset(h->eu.cpu, 0, EU_PAGES * 4096);\n\t\tconst uint32_t bytes = hgtClearJob((uint32_t *)h->euBatch.cpu, (uint32_t *)h->eu.cpu, h->euVa, h->mark, h->looks << i * 2, h->rest, (uint32_t)(r >> 20));", "__builtin_memset(h->eu.cpu, 0, EU_PAGES * 4096);\n\t\tconst uint32_t bytes = hgtClearJob((uint32_t *)h->euBatch.cpu, (uint32_t *)h->eu.cpu, h->euVa, h->mark, h->looks << i * 2, h->rest, (uint32_t)(r >> 20)); ((uint32_t *)h->eu.cpu)[0x2100 / 4] = 0xb1a5f00d;", "marks"),
 ("marks: the clearing is never taken out", "hgtMarksKept = out;", "hgtMarksKept = false;", "hgt_marks.h", "marks"),
 ("marks: the clearing stays out", "hgtMarksKept = out;", "hgtMarksKept = true;", "hgt_marks.h", "marks"),
 ("marks: nothing is left", "VA, PATTERN, look)", "VA, 0, look)", "hgt_marks.h", "marks"),
]
def run(i):
	name, a, b, *more = plants[i]; one = "one" in more; marks = "marks" in more; file = next((m for m in more if m in src), "hgt.cpp")
	text = src[file]
	for x, y in zip(*((a, b) if isinstance(a, tuple) else ((a,), (b,)))):
		if text.count(x) != 1: return name, "NOT PLANTED (%d places)" % text.count(x)
		text = text.replace(x, y)
	exe = "%s/plant%d" % (out, i); tree = "%s/tree%d" % (out, i); os.makedirs(tree + "/tests", exist_ok=True)              # a whole copy: a defect in a header must reach every file
	for d in ("", "tests/"):
		for n in os.listdir(here + "/../" + d):
			if n.endswith((".h", ".cpp")): shutil.copyfile(here + "/../" + d + n, tree + "/" + d + n)
	open(tree + "/" + file, "w").write(text)
	hsw = "hsw" in more
	if hsw: c = subprocess.run(NICE + ["c++", "-std=gnu++17", "-g", "-O1", "-w", "-I" + tree, tree + "/tests/" + ("cut_test.cpp" if "cut" in more else "hgt_test.cpp"), tree + "/hgt.cpp", tree + "/hgt_eu.cpp", tree + "/hgt_parse.cpp", "-o", exe], capture_output=True, text=True)
	else: c = subprocess.run(NICE + ["c++", "-std=gnu++17", "-g", "-O1", "-w", "-DHGT_GEN=8", "-DHGT_CLEAR_PROVEN=%d" % (not one and not marks), *(["-DREAL_CHECKER", "-DHGT_MARKS_TEST_NEVER_SHIP", "-DHGT_MARKS_UNTIL=0", tree + "/hgt_parse.cpp"] if marks else []), "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", tree + "/tests/bdw_test.cpp", tree + "/hgt.cpp", tree + "/hgt_eu.cpp", "-o", exe], capture_output=True, text=True)
	if c.returncode: return name, "NOT BUILT " + c.stderr[:300]
	try: r = subprocess.run(NICE + [exe] + (["parking"] if name.startswith("park:") else ["stops"] if name.startswith("stop:") or (hsw and name.startswith("keep:") and "cut" not in more) else ["stuck"] if name.startswith("keep:") and not hsw else []), capture_output=True, text=True, timeout=1800, env=dict(os.environ, FIRST="1", ASAN_OPTIONS="quarantine_size_mb=8"))
	except subprocess.TimeoutExpired: return name, "NOT CAUGHT: never ends, no check said so"
	line = next((l for l in (r.stdout + r.stderr).splitlines() if "FAIL" in l or "ERROR" in l or "runtime error" in l), "")
	return name, "caught: " + line[:110] if r.returncode else "MISSED"
missed = 0
if len(sys.argv) > 1: plants = [p for p in plants if any(w in p[0] for w in sys.argv[1:])]          # words of the names wanted
with ThreadPoolExecutor(int(os.environ.get("JOBS", 12))) as p:
	for name, r in p.map(run, range(len(plants))): print("%-45s %s" % (name, r)); missed += not r.startswith("caught")
print("%d planted, %d missed" % (len(plants), missed)); sys.exit(missed != 0)
