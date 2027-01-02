#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Take the rules for trying the chip again out of the record one by one: record_test must fail each time. usage: record_mut.py [NUMBER...]"""
import os, shutil, subprocess, sys, tempfile
from pathlib import Path
K = Path(__file__).resolve().parent.parent.parent
S, F = "NVClean/src/kext/accelstate.h", "NVClean/src/kext/accelkeep.cpp"
M = [
    (S, "if (r.step == 1 && r.after && !offered) r.step = 2;\n    else if", "if"),                # one failure over a restart counts twice
    (S, "r.step == 1 && r.after && !offered", "r.step == 1 && !offered"),                     # one after the chip had worked is taken for the same
    (S, "r.step == 1 && r.after && !offered", "r.step == 1 && r.after"),
    (S, "r.step == 1 && r.after && !offered", "r.step <= 2 && r.after && !offered"),          # a dead chip is asked at every start
    (S, "r.step < kAccelStepMax ? r.step + 1 : kAccelStepMax", "r.step"),                     # no growing distance
    (S, "r.step < kAccelStepMax ? r.step + 1 : kAccelStepMax", "r.step + 1"),
    (S, "if (r.bad && r.step < 3) r.step = 3;", ""),
    (S, "r.bad + (r.step != 0) >= kAccelBadMax", "r.bad >= kAccelBadMax"),                    # one dead start more than before
    (S, "        r.again = 0;\n        r.state = r.bad", "        r.state = r.bad"),
    (S, "if (r.bad >= kAccelBadMax) r.again = 0;", ""),
    (S, "(r.state == kAccelOff && r.again != 1)", "(r.state == kAccelOff && !r.again)"),      # tried at once
    (S, "(r.state == kAccelOff && r.again != 1)", "r.state == kAccelOff"),                    # never again
    (S, "r.bad = r.step = 0;", "r.bad = 0;"),
    (S, "if ((n = n * 10 + (uint32_t)(*t - '0')) > most) return most;", "n = n * 10 + (uint32_t)(*t - '0');"),
    (S, "return *t ? 0 : n;", "return n;"),
    (S, "    r.again--;\n", ""),
    (S, "r.again < 2 || r.bad", "r.bad"),
    (S, "else if (!loggedOut) shortLives++;", "else shortLives++;"),                          # log outs are failures
    (S, "return left && (drew || !piped);", "return true;"),                                   # no crash is one
    (S, "if (r.step > counted) r.bad = kAccelBadMax;", ""),                                   # a lost card is tried although it had failed
    (S, "r.step > counted", "r.step"),
    (S, "r.state = kAccelOff; r.again = 0; return kCardLeave;", "r.state = kAccelOff; return kCardLeave;"),
    (F, "accelFailed(accel, kAccelRetry, offered)", "accelFailed(accel, kAccelRetry)"),
    (F, "accelFailed(accel, kAccelRetry, offered)", "accelFailed(accel, true, offered)"),     # no build without it any more
    (F, "accelRested(accel) && accelKeep(why)", "accelRested(accel)"),                        # not written down
    (F, "accelRested(accel) && accelKeep(why)", "accelRested(accel) && accelKeep(\"\")"),
    (F, "accelNumber(step, kAccelStepMax)", "accelNumber(step, ~0u)"),
    (F, "accelNumber(again, kAccelAgainMax)", "accelNumber(again, ~0u)"),
    (F, "accel.again ? kAccelPauses : kAccelStaysOff", "kAccelStaysOff"),
    (S, "!serverAt || serverAt != *seen", "!serverAt"),
    (S, "t - *from >= kAccelSomeNs", "true"),
]
missed = 0
if len(sys.argv) > 1: M = [m for i, m in enumerate(M, 1) if str(i) in sys.argv[1:]]
for f, old, new in M:
    with tempfile.TemporaryDirectory(dir=os.getenv("TMPDIR")) as t:
        t = Path(t)
        for d in ("AnathemaHSW", "NVClean/src", "shared"): shutil.copytree(K / d, t / d, ignore=shutil.ignore_patterns("*.kext", "*.o"))
        s = (t / f).read_text()
        if s.count(old) != 1: sys.exit(f"{f}: {s.count(old)} times there: {old}")
        (t / f).write_text(s.replace(old, new))
        r = subprocess.run(["timeout", "-k", "5", "300", "bash", t / "AnathemaHSW/tests/record.sh"], env={**os.environ, "OUT": str(t)}, capture_output=True, text=True)
        if "error:" in r.stderr and "Sanitizer" not in r.stderr: sys.exit(f"does not compile, proves nothing: {old}\n{r.stderr[:600]}")
        why = next((l for l in r.stdout.splitlines() if "FAIL" in l), "ended " + str(r.returncode))
        missed += r.returncode == 0; print("caught" if r.returncode else "MISSED", repr(new[:50]), "for", repr(old[:60]), why[:110], flush=True)
print(len(M) - missed, "of", len(M), "caught"); sys.exit(missed != 0)
