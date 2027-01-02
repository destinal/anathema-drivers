#!/usr/bin/env python3
"""Planted mistakes for the lock_*_test.cpp: each is built into a copy and must turn the test red, with a word about the old picture.
lock_mutants.py OUTDIR [NAME]   OUTDIR on a disk, it holds the builds; -j jobs by JOBS (6)"""
import os, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
TOP = os.path.dirname(HERE)
OUT = os.path.abspath(sys.argv[1])
ONLY = sys.argv[2] if len(sys.argv) > 2 else ''
FB, LIM, INTEL = 'AnathemaFB/AnathemaFB.cpp', 'AnathemaFB/paint_limit.h', 'AnathemaFB/hw_intel.cpp'
ID, PANEL, GEN9 = 'AnathemaFB/idisp.cpp', 'AnathemaFB/idisp_panel.cpp', 'AnathemaFB/idisp_gen9.cpp'
AMD, NV, FW, ASL = 'AnathemaFB/hw_amd.cpp', 'NVClean/src/kext/displaysleep.h', 'AnathemaFB/firmware_dark.cpp', 'AnathemaFB/paint_asleep.h'
IDISP = ['idisp.cpp', 'idisp_edid.cpp', 'idisp_gen9.cpp', 'idisp_panel.cpp']
TESTS = {'hsw': ['lock_hsw_test.cpp'] + IDISP, 'bdw': ['lock_bdw_test.cpp'] + IDISP, 'gen9': ['lock_gen9_test.cpp'] + IDISP,
         'amd': ['lock_amd_test.cpp', 'adisp.cpp', 'adisp_edid.cpp'], 'virtio': ['-Ihosttest', 'lock_virtio_test.cpp', 'edid.cpp'],
         'nv': ['lock_nv_test.cpp'], 'firmware': ['lock_firmware_test.cpp'], 'gen12': ['lock_gen12_test.cpp']}
GLUE = ['hsw', 'bdw', 'gen9', 'virtio']         # dropPicture paints; the Radeon leaves it alone and paints by itself (firstFrame), its mistakes are below
DISPLAY = GLUE + ['gen12']                     # a display sleep; Gen12 has no system sleep and its output stays on
CARDS = ['hsw', 'bdw', 'gen9']           # an output that goes dark; virtio's window never does, so there "after the light" is nothing
DROP = '\tif (!on || oldPicture) dropPicture(on ? "display on" : "display asleep");\n'

# name: tests that must notice, [(file, old text, new text)]. The old text must be there exactly once
PLANTS = {
    'nothing': ([], []),
    'painted after the light': (CARDS, [(FB, DROP, '\tconst bool after = on && oldPicture;\n\tif (!on) dropPicture("display asleep");\n'),
                                        (FB, '\t\tif (displayOn && amdPower(&hw, on)) FB_LOG("radeon: display %s", on ? "on, lit with the first new picture" : "asleep");\n\t\tif (on && refreshTimer) refreshTimer->setTimeoutMS(1);     // looks for it\n\t}\n',
                                         '\t\tif (displayOn && amdPower(&hw, on)) FB_LOG("radeon: display %s", on ? "on, lit with the first new picture" : "asleep");\n\t\tif (on && refreshTimer) refreshTimer->setTimeoutMS(1);     // looks for it\n\t}\n\tif (after) dropPicture("display on");\n')]),
    'nothing painted': (DISPLAY + ['nv'], [(LIM, '\t\tmemset((void *)(p + done), 0, (size_t)n);\n', '')]),
    'half painted': (DISPLAY + ['nv'], [(LIM, '\twhile (done < bytes) {\n\t\tconst uint64_t n = bytes - done', '\twhile (done < bytes / 2) {\n\t\tconst uint64_t n = bytes - done')]),
    'last step not painted': (DISPLAY + ['nv'], [(LIM, '\twhile (done < bytes) {\n\t\tconst uint64_t n = bytes - done', '\twhile (done + kPaintStep < bytes) {\n\t\tconst uint64_t n = bytes - done')]),
    'not painted at off': (DISPLAY, [(FB, DROP, '\tif (on && oldPicture) dropPicture("display on");\n')]),
    'not painted at on': (DISPLAY, [(FB, DROP, '\tif (!on) dropPicture("display asleep");\n')]),
    'not painted at a system sleep': (GLUE, [(FB, '\tdropPicture("system sleep");', '\t')]),
    'no word of a wake in the dark': (GLUE, [(FB, '\toldPicture = !lit;\n', '\tif (lit) oldPicture = false;\n')]),
    'a lit wake still counts as off': (GLUE, [(FB, '\toldPicture = !lit;\n', '\tif (!lit) oldPicture = true;\n')]),
    'lit by the firmware and left on (HD 4600)': (['hsw'], [(ID, 'all off"); idAllOff(d); }', 'all off"); }')]),
    'lit by the firmware and left on (HD 6000)': (['bdw'], [(PANEL, '\tif (!lightOff(d)) return false;\n\td->on = true;\n', '\treturn true;\n\td->on = true;\n')]),
    'lit by the firmware and left on (Gen9)': (['gen9'], [(GEN9, '\tconst bool dark = off(d);\n', '\tconst bool dark = true;\n\td->on = false;\n')]),
    'nobody asks what the firmware did': (['bdw', 'gen9'], [(ID, '\tif (d->on || !d->g9.armed || ', '\tif (true || ')]),
    'the flipped screen stays (HSW)': (['hsw'], [(FB, '\tif (hw.kind == kFBIntelHSW) intelFlipHome(&hw, true);\n', ''), (INTEL, '\tintelFlipHome(h, false);\n\th->curVisible', '\th->curVisible'),
                                                 (INTEL, '\t\tif (!on) intelFlipHome(h, true); ', '\t\t')]),
    'the flipped screen stays (Gen12)': (['gen12'], [(FB, '\tif (hw.kind == kFBIntelGen12) gen12FlipRestore(&hw); ', '\t')]),
    'the flipped screen stays (Radeon)': (['amd'], [(AMD, 0, 'a->p.newest = a->p.home;', '')]),
    'Radeon: nothing painted': (['amd'], [(AMD, 'if (homeThere(h)) paintOn(h, a->p.home, &a->homeDone, 6 * kLookNS);', '')]),
    'Radeon: painted only after a sleep of the PC': (['amd'], [(AMD, '\t\t\tif (a->p.newest == a->p.home && !h->textOnly && now +', '\t\t\tif (a->slept && a->p.newest == a->p.home && !h->textOnly && now +')]),
    'Radeon: lit at once': (['amd'], [(AMD, '\t\tif (!a->fresh && !(', '\t\tif (false && !(')]),
    'the flipped screen stays (virtio)': (['virtio'], [(FB, '\tif (hw.kind == kFBVirtio) virtioPipeRelease(&hw);\n\tif', '\tif')]),
    'NVIDIA: painted after the light': (['nv'], [(NV, '\t\tfor (int i = 0; i < 32; i++) if (those & 1u << i) io.forget(i);\n\t\tif (dark) io.dark(false);\n'.replace('\t\t', '        '),
                                                  '        if (dark) io.dark(false);\n        for (int i = 0; i < 32; i++) if (those & 1u << i) io.forget(i);\n')]),
    'NVIDIA: a wake in the dark is forgotten': (['nv'], [('NVClean/src/kext/fb.cpp', 'word.lights && card->dark && io->keeps() ? screens.open() | me : 0', '0')]),
    'NVIDIA: not painted at off': (['nv'], [(NV, '        io.forget(n); ', '        ')]),
    'NVIDIA: not painted at on': (['nv'], [(NV, '        for (int i = 0; i < 32; i++) if (those & 1u << i) io.forget(i);\n        if (dark)', '        if (dark)')]),
    'NVIDIA: the flipped screen stays': (['nv'], [('NVClean/src/kext/fb.cpp', 'const bool rests = scan_forget(fb->s->pipe);', 'const bool rests = true;')]),
    'firmware: nothing painted': (['firmware'], [(ASL, '\t\tmemset((void *)(p + o), 0, (size_t)size(o));\n', '')]),
    'firmware: half painted': (['firmware'], [(ASL, '{ bytes = size; row', '{ bytes = size / 2; row')]),
    'firmware: not painted at off': (['firmware'], [(ASL, '\t\twhile (step(p, now) && now() - t0 < turnNS) { }\n\t\treturn !more() ? 0 : pass == was ? 2 : gap[pass - 1 < 2 ? pass - 1 : 2];',
                                                     '\t\t(void)p; (void)gap; (void)t0; (void)was; (void)turnNS; return 0;')]),
    'firmware: not painted straight to a system sleep': (['firmware'], [(FW, 'if (!st && !d->paint.active()) {', 'if (false) {')]),
    'firmware: not painted at on': (['firmware'], [(FW, 'd->paint.wake(d->mem(), darkNS, st ? kWakeNS : kDownNS, kFullNS)', '(d->paint.stop(), 0ull)')]),
}


def overlay(root, files):
    """root: TOP by links, with the files of its own"""
    def link(rel):
        for n in os.listdir(os.path.join(TOP, rel)):
            to = os.path.join(root, rel, n)
            if not os.path.lexists(to): os.symlink(os.path.join(TOP, rel, n), to)
    dirs = {''}
    for f in list(files) + ['AnathemaFB/x']:
        d = os.path.dirname(f)
        while d: dirs.add(d); d = os.path.dirname(d)
    for d in sorted(dirs):
        p = os.path.join(root, d)
        if os.path.islink(p): os.unlink(p)
        os.makedirs(p, exist_ok=True)
    for f, text in files.items():
        p = os.path.join(root, f)
        if os.path.lexists(p): os.unlink(p)          # a link of an earlier run leads into the sources
        with open(p, 'w') as o: o.write(text)
    for d in sorted(dirs): link(d)


def make(n, name, edits):
    files = {}
    for e in edits:
        f, old, new = (e[0], e[-2], e[-1])
        s = files.get(f) or open(os.path.join(TOP, f)).read()
        if s.count(old) != 1 and not (len(e) == 4 and s.count(old)): sys.exit(f'{name}: {s.count(old)} times in {f}: {old!r}')
        files[f] = s.replace(old, new)
    root = os.path.join(OUT, f'm{n}')
    if os.path.lexists(root): sys.exit(f'{root} is there already: a new OUTDIR for each run')
    overlay(root, files)
    for h in ('IOLib', 'IOService', 'IOWorkLoop', 'IOTimerEventSource', 'IODeviceMemory', 'IOMemoryDescriptor', 'IOBufferMemoryDescriptor', 'pci/IOPCIDevice', 'IOReturn', 'IOLocks',
              'IOPlatformExpert', 'IOMessage', 'graphics/IOFramebuffer'):
        p = os.path.join(root, 'kit/IOKit', h + '.h'); os.makedirs(os.path.dirname(p), exist_ok=True); open(p, 'w').close()
    for h in ('libkern/OSAtomic', 'pexpert/pexpert'):
        p = os.path.join(root, 'kit', h + '.h'); os.makedirs(os.path.dirname(p), exist_ok=True); open(p, 'w').close()
    subprocess.run(['bash', 'lock_watch.sh', root, os.path.join(root, FB), os.path.join(root, 'NVClean/src/kext/fb.cpp')], cwd=os.path.join(root, 'AnathemaFB'), check=True)
    return root


def run(job):
    name, root, t, want = job
    exe = os.path.join(root, t)
    c = subprocess.run(['nice', '-n', '39', *os.environ.get('CXX', 'c++').split(), '-std=gnu++17', '-w', '-O1', *TESTS[t], '-I' + root, '-I' + root + '/kit', '-o', exe],
                       cwd=os.path.join(root, 'AnathemaFB'), capture_output=True, text=True)
    if c.returncode: return f'NOT BUILT  {name} / {t}: {c.stderr[:300]}', False
    try: r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired: return f'HANGS      {name} / {t}', False
    bad = [l for l in r.stdout.splitlines() if l.startswith('LOCK ')]
    first = bad[0][:170] if bad else ''
    if not want: return f'{"ok        " if not r.returncode else "RED       "} {name} / {t} {first}', not r.returncode
    why = [l for l in bad if re.search(r'old rows|lit and not black|stays lit|"on" once more', l)]
    return f'{"caught    " if r.returncode and why else "NOT CAUGHT"} {name} / {t}: {len(bad)} lines, {(why or [first])[0][:170]}', bool(r.returncode and why)


jobs = []
for n, (name, (want, edits)) in enumerate(PLANTS.items()):
    if ONLY and ONLY not in name: continue
    root = make(n, name, edits)
    jobs += [(name, root, t, bool(want)) for t in (want or TESTS)]
with ThreadPoolExecutor(int(os.environ.get('JOBS', '6'))) as ex: done = list(ex.map(run, jobs))
for line, _ in done: print(line)
print(f'{sum(ok for _, ok in done)} of {len(done)} as they should be')
sys.exit(not all(ok for _, ok in done))
