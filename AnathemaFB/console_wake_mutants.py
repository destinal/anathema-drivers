#!/usr/bin/env python3
# takes the parts of the wake's cure out one by one: console_wake_test.cpp has to notice each. console_wake_mutants.py FOLDER
import os, subprocess, sys
here, out = os.path.dirname(os.path.abspath(__file__)), sys.argv[1]
os.chdir(here)
M = [("fb_parts.inc", 'if (intelFlipped(&hw)) dropPicture("WindowServer\'s frames stop");', ''),
     ("fb_parts.inc", 'if (st != kIOWSAA_Sleep) noPicture("WindowServer draws in software");', ''),
     ("fb_parts.inc", 'if (intelFlipped(&hw)) dropPicture', 'dropPicture'),
     ("fb_parts.inc", 'if (flipsIn) panelLightHold', 'panelLightHold'),
     ("fb_parts.inc", '	noPicture("WindowServer is gone");\n', ''),
     ("fb_parts.inc", 'if (!on || oldPicture) dropPicture', 'if (0) dropPicture'),
     ("fb_parts.inc", '	lightOff();\n	if (colours) colours->setAwake(false);', '	if (colours) colours->setAwake(false);'),
     ("fb_parts.inc", '	if (!on) lightOff();\n	else if (darkAt)', '	if (on && darkAt)'),
     ("fb_parts.inc", 't->setTimeoutMS(4)', '(void)t'),
     ("light_hold.h", 'now - askedNS >= kLimitNS ? limit', 'false ? limit'),
     ("light_hold.h", '2000000000ull', '20000000000ull'),
     ("light_hold.h", 'on && count != frames ? picture', 'count != frames ? picture'),
     ("light_hold.h", '	void dark() { if (!on) askedNS = 0; }', '	void dark() {}'),
     ("light_hold.h", 'if (l != waits) end();', ''),
     ("panel_light.cpp", 'if (lit && hold.ask(nowNS())) {', 'if (0) {'),
     ("panel_light.cpp", 'if (l > LightHold::waits && lit) show();', 'if (l > LightHold::waits) show();'),
     ("panel_light.cpp", 'if (was && asked && lit) show();', ''),
     ("panel_light.cpp", 'p.io = panicIO;', ''),
     ("panel_light.cpp", '(lit && !hold.held)', 'lit'),
     ("panel_light.cpp", '	l->setProperty(kPanicAction, 1000, 32);\n', '')]
def run():
    if subprocess.run(["c++", "-std=gnu++17", "-w", "-O1", "-I" + out, "console_wake_test.cpp", "-o", out + "/m"], stderr=subprocess.DEVNULL).returncode: return "DOES NOT COMPILE"
    r = subprocess.run([out + "/m"], capture_output=True, text=True, timeout=60)
    return "" if r.returncode == 0 else r.stdout.strip().split("\n")[-1]
subprocess.check_call(["bash", "./console_wake_parts.sh", out])
first = run()
assert first == "", "the unchanged driver: " + first
bad = 0
for f, a, b in M:
    s = open(out + "/" + f).read()
    assert s.count(a) == 1, (f, s.count(a), a)
    open(out + "/" + f, "w").write(s.replace(a, b))
    r = run()
    open(out + "/" + f, "w").write(s)
    if not r or r.startswith("DOES"): bad += 1
    print("%-9s %s: %s" % ("caught" if r and not r.startswith("DOES") else "SURVIVED" if not r else r, a.strip().split("\n")[0][:70], r[:90]))
print("%d of %d caught" % (len(M) - bad, len(M)))
sys.exit(bad != 0)
