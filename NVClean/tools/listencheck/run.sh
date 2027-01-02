#!/bin/bash
# listencheck: the functions of fb.cpp around macOS's handler for a changed monitor, on real threads, and then with mistakes put into them.
# usage: run.sh <output folder>      SPDX-License-Identifier: MIT
set -euo pipefail
T=$(cd "$(dirname "$0")" && pwd)
S=${LISTEN_SRC:-$T/../../src}
O=$1/listencheck
mkdir -p "$O"
# from the line that begins with $1 to the next "}" in the first column
part() {
	awk -v f="$1" 'index($0, f) == 1 { p = 1 } p { print } p && /^}/ { found = 1; exit } END { exit !found }' "$S/kext/fb.cpp" ||
		{ echo "listencheck: $1 is not in fb.cpp" >&2; exit 1; }
}
build() {       # build NAME: $O/NAME/{parts.inc,listener.h} -> $O/NAME/listencheck
	c++ -std=gnu++17 -g -O1 -Wall ${LISTEN_SAN:--fsanitize=address,undefined} -fno-sanitize-recover=all -I"$O/$1" -I"$S" -o "$O/$1/listencheck" "$T/listencheck.cpp" -lpthread
}
mkdir -p "$O/real"
{
	part "void NVCleanFB::displayChanged("
	part "IOReturn NVCleanFB::registerForInterruptType("
	part "IOReturn NVCleanFB::unregisterInterrupt("
	part "IOReturn NVCleanFB::setInterruptState("
} > "$O/real/parts.inc"
cp "$S/mk.h" "$O/"           # listener.h finds it one folder up
[ ! -e "$S/kext/listener.h" ] || cp "$S/kext/listener.h" "$O/real/"
build real
"$O/real/listencheck"
# the lock is made before the framebuffer can be opened, for every screen, and goes with the framebuffer
awk '/^bool NVCleanFB::start\(/ { p = 1 } p && /connect\.init\(\)/ { i = NR } p && /startHead\(|IOFramebuffer::start\(/ && !s { s = NR } p && /^}/ { exit !(i && i < s) }' "$S/kext/fb.cpp" ||
	{ echo "listencheck: FAILED: start() doesn't make the handler's lock first" >&2; exit 1; }
part "void NVCleanFB::free(" | grep -q 'connect\.destroy()' || { echo "listencheck: FAILED: free() leaves the handler's lock" >&2; exit 1; }

# each mistake has to be found, and by the check that is meant for it
n=0
wrong() {       # wrong FILE OLD NEW WHAT IT SAYS
	n=$((n + 1)); local d=$O/wrong$n
	mkdir -p "$d"; cp "$O/real/parts.inc" "$O/real/listener.h" "$d/"
	python3 -I - "$d/$1" "$2" "$3" <<'P'
import sys
f, a, b = sys.argv[1:]; s = open(f).read()
if s.count(a) != 1: sys.exit("listencheck: the place of a mistake is there %d times: %s" % (s.count(a), a))
open(f, "w").write(s.replace(a, b))
P
	build "wrong$n" || { echo "listencheck: FAILED: mistake $n doesn't compile: $3" >&2; exit 1; }
	! LISTEN_LIMIT=20 "$d/listencheck" > "$d/out" 2>&1 && grep -q "FAILED: .*$4" "$d/out" ||
		{ echo "listencheck: FAILED: not found: $2 -> $3" >&2; head -3 "$d/out" >&2; exit 1; }
}
ran='still ran when it had been taken off'
# a wait with an end; the handler takes itself off: for ever; anybody's call is taken for our own; the thread stays the holder
wrong listener.h 'mk_mutex_lock(lock);' 'if (!mk_mutex_trylock(lock)) { mk_sleep_ms(10); go(); return; }' "$ran"
wrong listener.h 'if (mine(me)) { go(); return; }' '' 'wait for each other'
wrong listener.h 'if (mine(me)) { go(); return; }' 'if (!mine(0)) { go(); return; }' "$ran"
wrong listener.h 'hold(0);' '' 'while another thread had the lock'
# called after the lock, as it was; called although switched off; registered but not switched on; not taken off; not switched
wrong listener.h 'locked([&] { if (proc && on) proc(target, ref); });' 'IOFBInterruptProc p = nullptr; OSObject *t = nullptr; void *r = nullptr; locked([&] { if (on) { p = proc; t = target; r = ref; } }); if (p) p(t, r);' "$ran"
wrong listener.h 'if (proc && on) proc' 'if (proc) proc' 'while switched off'
wrong listener.h 'proc = p; target = t; ref = r; on = true;' 'proc = p; target = t; ref = r;' 'not called once it was registered'
wrong parts.inc 'connect.off();' 'connect.state(true);' 'called after it was taken off'
wrong parts.inc 'connect.state(state != 0);' '' 'while switched off'
echo "listencheck: $n mistakes put in, all found"
