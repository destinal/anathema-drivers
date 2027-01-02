#!/usr/bin/env python3
"""mutants.py: the driver with one deliberate mistake at a time. test.sh has to notice every one. Not in the list, because no test
of ours shows them: the second thread_call_cancel_wait in quit() (a race of a few instructions), and "aborting" (only a log line)."""
import os, shutil, subprocess, sys, tempfile
here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
text = open(here + '/AnathemaUSBTrackpad.cpp').read()
M = [
 ('cannot be switched off', '!anxOff("usbtrackpad") && ', ''),
 ('a finger that only comes near is a touch', 'if (p.near && !f.button && !holds(p.id)) continue;', ''),
 ('a finger that is down leaves when the pad calls it near', ' && !holds(p.id)) continue;', ') continue;'),
 ('a press by a near finger is lost', 'if (p.near && !f.button &&', 'if (p.near &&'),
 ('silence never lifts', 'const bool quiet = down &&', 'const bool quiet = false && down &&'),
 ('silence lifts at once', 'kQuietMs = 100,', 'kQuietMs = 5,'),
 ("silence by the pad's clock is not seen", 'if (about.timed && (uint16_t)', 'if (0 && (uint16_t)'),
 ('no last word when it is pulled out', 'willTerminate(IOService *provider, IOOptionBits options) override {\n        hush();', 'willTerminate(IOService *provider, IOOptionBits options) override {'),
 ('fingers after a refused switch do not count', '        fingers = true;                 //', '        //'),
 ('a refused switch is not tried again', '        if (!fingers) wake(kFirstPauseMs);', ''),
 ('the pipe is taken as it was left', '        afresh();       //', '        //'),
 ('no clearing of a halt', 'if (pipe->clearStall(true) != kIOReturnSuccess) pipe->clearStall(false);', ''),
 ('a refused clear is the end', 'pipe->clearStall(true) != kIOReturnSuccess', 'pipe->clearStall(true) == 12345'),
 ('pauses do not grow', 'return t < 6 ?', 't < 0 ?'.replace('t <', 'return t <')),
 ('no letting go on an error', '        letUp();\n        if (errors++', '        if (errors++'),
 ('no letting go before sleep', '            me->asleep = true;\n            me->letUp();', '            me->asleep = true;'),
 ('reads on in sleep', 'const bool go = !over && !asleep &&', 'const bool go = !over &&'),
 ('Command stays down over a sleep', '            typing.woke();\n', ''),
 ('not switched again after sleep', '            me->fingers = false;        // who', '            // who'),
 ('the read is not begun again after sleep', '            me->broken = true;                  // the', '            // the'),
 ('odd reports are never too many', 'const bool lost = me->odd >= kOddOnes;', 'const bool lost = false;'),
 ('unloading ends it only in stop, under the loop', '        quit(p && !p->isInactive());\n        return IOService::terminate', '        return IOService::terminate'),
 ('no mouse again after unloading', 'quit(p && !p->isInactive());', 'quit(false);'),
 ('interface left open when it goes', '        if (!ender || ended || thread_call_enter(ender)) release();     // true', '        release();     // true'),
 ('pulled out it waits under the loop', '        if (!ender || ended || thread_call_enter(ender)) release();     // true', '        quit(false); release();     // true'),
 ('ended twice', '        if (ended) { IOLockUnlock(life); return; }\n', ''),
 ('the end does not wait for the start', '        IOLockLock(life);\n        const bool ok = !ended && begin(static_cast<IOUSBHostInterface *>(provider));\n        IOLockUnlock(life);', '        const bool ok = begin(static_cast<IOUSBHostInterface *>(provider));'),
 ('a device is shown although the pad is gone', '!d->init() || over', '!d->init()'),
 ('no aborting at the end', '        if (pipe) pipe->abort(IOUSBHostIOSource::kAbortSynchronous, kIOReturnAborted);\n', ''),
 ('no word about sleep any more, but asked for', 'if (power) { power->remove(); power = nullptr; }', ''),
 ('buffer of odd size', 'size = (about.longest + packet - 1) / packet * packet;', 'size = about.longest;'),
 ('fingers without numbers', 'if (!about.numbered) follow.take(about, &f);', ''),
 ('no memory for the buffer', '        if (!buffer) return false;\n', ''),
 ('no sizes', 'p.major, p.minor, p.going}', '0, 0, p.going}'),
 ('the axes the wrong way round', 'p.major, p.minor, p.going}', 'p.minor, p.major, p.going}'),
 ('nobody hears that a finger is leaving', 'p.major, p.minor, p.going}', 'p.major, p.minor, 0}'),
 ('two reads at once', '!broken && !reading;', '!broken;'),
 ('the pad is not asked what it is', 'fingers && learn(&d->mt);', 'false;'),
 ('a pad that did not answer is waited for again', 'fingers && learn(&d->mt);', 'learn(&d->mt);'),
 ('half an answer counts', '&got) && got == length && mt', '&got) && mt'),
]
# the same in the part it shares with the I2C touchpad, on a copy
H = [
 ('places stretched although the pad said its size', 'learned ? limit(x / 2) : ', ''),
 ('heights stretched although the pad said its size', 'learned ? limit((pad.minY + pad.maxY - y) / 2 - kMiddle) : ', ''),
 ('a finger 17 mm too high where the pad said nothing', 'high(kTop) / 2 - kMiddle, high(kBottom) / 2 - kMiddle', 'high(5174) / 2, high(-4956) / 2'),
 ('a part beyond the end', 'if (!len || len > n - at) return false;', 'if (!len) return false;'),
 ('a part that is too long', 'len > kPartMost || ', ''),
 ('a part twice', ' || partLength[k])', ')'),
 ('no family', 'partLength[0] != 2 || ', ''), ('no sensor', 'partLength[1] != 13 || ', ''), ('no param', 'partLength[3] != 7 || ', ''),
 ('no rows', 'rows < 4 || ', ''), ('any rows', 'rows > 64 || ', ''), ('no columns', 'columns < 4 || ', ''), ('any columns', ' || columns > 64', ''),
 ('regions of any length', 'partLength[2] < 9 || partLength[2] != 2 + 7 * d0[1]', 'false'),
 ('regions outside the sensor', 'd0[i + 1] + d0[i + 2] > rows || d0[i + 4] + d0[i + 5] > columns', 'false'),
 ('empty regions', '!d0[i + 2] || !d0[i + 5] || ', ''),
 ('a huge surface', 'if (d9[3] || d9[4] || d9[7] || d9[8]) return false;', ''),
 ('any width', '!about(w, (int)pad.width, (int)pad.width / 10) || ', ''), ('any height', ' || !about(h, (int)pad.height, (int)pad.height / 10)', ''),
 ('left edge anywhere', '!about(s16(d9 + 9), pad.minX, kOff) || ', ''), ('front edge anywhere', '!about(s16(d9 + 11), pad.minY, kOff) ||', ''),
 ('right edge anywhere', '!about(s16(d9 + 13), pad.maxX, kOff) || ', ''), ('back edge anywhere', ' || !about(s16(d9 + 15), pad.maxY, kOff)', ''),
]
want = sys.argv[1:]
missed = 0
def one(name, text, a, b, test, suffix, put=None):
    global missed
    if want and not any(w in name for w in want): return
    if text.count(a) != 1: print('CANNOT BE MADE:', name, text.count(a)); missed += 1; return
    with tempfile.NamedTemporaryFile('w', suffix=suffix) as f:
        f.write(text.replace(a, b)); f.flush()
        if put: shutil.copyfile(f.name, put)
        try: r = subprocess.run(['bash', test], env={**os.environ, 'SRC': 'AnathemaUSBTrackpad.cpp' if put else f.name}, capture_output=True, text=True, timeout=400)
        except subprocess.TimeoutExpired: print('noticed (stands still):', name); return
    out = r.stdout + r.stderr
    if 'error generated' in out or 'errors generated' in out: print('DOES NOT COMPILE:', name); missed += 1; return
    why = next((l.strip() for l in out.splitlines() if l.startswith('  line ') or 'ERROR: ' in l or ' calls left' in l or 'runtime error' in l), 'rc %d' % r.returncode)
    print(('noticed: ' if r.returncode else 'MISSED: ') + name + ('  [' + why[:90] + ']' if r.returncode else '')); missed += not r.returncode
    sys.stdout.flush()
for name, a, b in M: one(name, text, a, b, here + '/test.sh', '.cpp')
with tempfile.TemporaryDirectory() as t:
    for d in ('AnathemaUSBTrackpad', 'AnathemaI2CHID', 'shared'): shutil.copytree(os.path.dirname(here) + '/' + d, t + '/' + d)
    h = t + '/AnathemaI2CHID/apple_trackpad.h'
    shared = open(h).read()
    for name, a, b in H: one(name, shared, a, b, t + '/AnathemaUSBTrackpad/test.sh', '.h', h)
print('%d missed' % missed)
sys.exit(missed != 0)
