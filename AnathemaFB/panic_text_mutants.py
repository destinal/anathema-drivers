#!/usr/bin/env python3
# takes the parts of the panic text out one by one: panic_text_test.cpp has to notice each. panic_text_mutants.py FOLDER
import os, subprocess, sys
here, out = os.path.dirname(os.path.abspath(__file__)), sys.argv[1]
os.chdir(here)
M = [("intel.inc", "gPanic || ", ""),
     ("intel.inc", "	gPanic = true;\n", ""),
     ("intel.inc", "	if (!planeRuns(h)) return false;\n	const uint32_t r = PLANE_SURF + pipeOff(h->pipe), home", "	const uint32_t r = PLANE_SURF + pipeOff(h->pipe), home"),
     ("intel.inc", "if (is == 0xffffffffu) return false;", ""),
     ("intel.inc", "if ((is ^ home) & ~0xfffu) planeSet", "planeSet"),
     ("intel.inc", "if ((is ^ home) & ~0xfffu) planeSet(h, home);", ""),
     ("intel.inc", "return !((rd32(h, r) ^ home) & ~0xfffu);", "return true;"),
     ("intel.inc", "in->flip.n ? in->flip.home : (uint32_t)h->surfOffset", "in->flip.home"),
     ("gen12.inc", "	gen12FlipRestore(h);\n", ""),
     ("gen12.inc", "if (rd32(h, r) == 0xffffffffu) return false;", ""),
     ("gen12.inc", "return !was || !((rd32(h, r) ^ gFwSurf) & ~0xfffu);", "return true;"),
     ("amd.inc", "a->stopped || ", ""), ("amd.inc", "a->away || ", ""), ("amd.inc", "a->dark || ", ""), ("amd.inc", "a->hold || ", ""), ("amd.inc", " || !a->p.d.taken", ""),
     ("amd.inc", "	adHome(&a->p.d);\n", ""), ("amd.inc", "return !a->p.d.dead;", "return true;"),
     ("fb.inc", "fb->poweredOff || ", ""), ("fb.inc", "fb->darkAt || ", ""), ("fb.inc", " || !fb->fFrameBuffer", ""),
     ("fb.inc", "default: return false;", "default: break;"),
     ("fb.inc", "if (fb->shadow) at =", "if (0) at ="), ("fb.inc", "h->picture ? h->picture : ", ""),
     ("fb.inc", "return (uint64_t)s->stride * s->h <= h->surfMax;", "return true;"),
     ("panic_text.cpp", "!open || inside", "inside"), ("panic_text.cpp", "!open || inside", "!open"),
     ("panic_text.cpp", "if (!holdUntil) holdUntil", "holdUntil"),
     ("panic_text.cpp", "type == kPEPanicRestartCPU && ", ""), ("panic_text.cpp", "drawnAny && holdS", "holdS"),
     ("panic_text.cpp", "if (holdS > kPanicMaxS) holdS = kPanicMaxS;", ""),
     ("panic_text.cpp", "if (t.all(head, debug_buf_base, debug_buf_ptr)) drawnAny = true;", "t.all(head, debug_buf_base, debug_buf_ptr); drawnAny = true;"),
     ("panic_text.cpp", "0x7ffffffe", "0x7fffffff"), ("panic_text.cpp", "	t->open = false;\n", ""),
     ("panic_text.h", " && still < kPanicStill", ""), ("panic_text.h", "last = t; still = 0;", "last = t;"),
     ("panic_text.h", "b && e > b && (uint64_t)(e - b) <= kPanicLog", "b && e > b"), ("panic_text.h", "b && e > b && ", "b && "),
     ("panic_text.h", "while (b < e && *b && row", "while (*b && row"),
     ("panic_text.h", "if (b < e && *b == '\\n') b++;", ""), ("panic_text.h", "n < cols && b + n < e", "b + n < e"),
     ("panic_text.h", "while (row < s.h / 16 && !slow) line(\"\", 0, 0);", ""), ("panic_text.h", "font[ch * 16 + y] >> (x & 7)", "font[ch * 16 + y] >> (7 - (x & 7))"),
     ("panic_text.h", "slow = c.ns(c.ctx) - t0 > kPanicDrawNS;", ""), ("panic_text.h", "|| row >= s.h / 16", "")]
def run():
    if subprocess.run(["c++", "-std=gnu++17", "-w", "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-I" + out, "panic_text_test.cpp", "-o", out + "/m"], stderr=subprocess.DEVNULL).returncode: return "DOES NOT COMPILE"
    try: r = subprocess.run([out + "/m"], capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired: return "never ends"
    return "" if r.returncode == 0 else (r.stdout.strip() or r.stderr.strip()[:90]).split("\n")[-1]
subprocess.check_call(["bash", "./panic_text_parts.sh", out])
assert run() == "", "the unchanged driver fails"
bad = 0
for f, a, b in M:
    s = open(out + "/" + f).read()
    assert s.count(a) == 1, (f, s.count(a), a)
    open(out + "/" + f, "w").write(s.replace(a, b))
    r = run()
    open(out + "/" + f, "w").write(s)
    if not r or r.startswith("DOES"): bad += 1
    print("%-9s %s: %s" % ("caught" if r and not r.startswith("DOES") else "SURVIVED" if not r else r, a.strip().split("\n")[0][:70], r[:90]), flush=True)
print("%d of %d caught" % (len(M) - bad, len(M)))
sys.exit(bad != 0)
