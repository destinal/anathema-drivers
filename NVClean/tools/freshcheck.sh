#!/bin/bash
# freshcheck.sh NVC_WORK: no object of another version may get into the kext (fresh.sh). Builds a few real objects from a copy of the sources and
# changes that copy in ways make does not see. NOFRESH=1: without fresh.sh, every case but the last must then be red
# SPDX-License-Identifier: MIT
set -euo pipefail
W=$(cd "$1" && pwd); HERE=$(cd "$(dirname "$0")/.." && pwd); D=$W/freshcheck; bad=0
[ ! -e "$D" ] || rm -rf "$D"
mkdir -p "$D/w" "$D/k/AnathemaAccel"
ln -s "$W/ogkm" "$D/w/ogkm"
cp "$HERE/../AnathemaAccel/AnaScanout.h" "$D/k/AnathemaAccel/"
T=$D/k/NVClean; O=$D/w/out
new() { rm -rf "$T" "$O"; mkdir -p "$T"; cp -r "$HERE/src" "$HERE/build" "$HERE/tools" "$T/"; find "$T" -type f -exec touch -d 2026-01-01 {} +; }
build() {
	[ -n "${NOFRESH:-}" ] || bash "$T/tools/fresh.sh" "$D/w" > /dev/null
	make -s -f "$T/build/nvos.mk" NV="$D/w/ogkm" OUT="$O/nvos" "$O/nvos/perf.o" "$O/nvos/os.o" "$O/nvos/mailbox.o" > /dev/null 2>&1
	make -s -f "$T/build/nvrm.mk" NV="$D/w/ogkm" OUT="$O/rm" "$O/rm/bc/nvclean/accel_rm.c.bc" > /dev/null 2>&1
}
old() { touch -d 2026-01-02 "$1"; }                                     # changed, and dated before the objects
has() { [ "$(grep -ac "$2" "$O/$1")" -gt 0 ]; }
verdict() { if [ "$2" = ok ]; then echo "freshcheck: $1: ok"; else echo "freshcheck: RED: $1"; bad=1; fi; }

new; build; has nvos/perf.o nvc_fresh_mark && verdict "the mark is not in the sources as they are" red
echo 'int nvc_fresh_mark = 1;' >> "$T/src/nvos/perf.c"; old "$T/src/nvos/perf.c"; build
has nvos/perf.o nvc_fresh_mark && r=ok || r=red; verdict "a source changed, with an older date than the object" $r

new; build; echo 'int nvc_fresh_mark = 1;' >> "$T/src/nvos/sema.h"; build
has nvos/os.o nvc_fresh_mark && r=ok || r=red; verdict "a header changed that the rules don't name" $r

new; export NVC_TEST_MAILBOX=1; build; unset NVC_TEST_MAILBOX
has nvos/mailbox.o 'TEST BUILD: the mailbox' || verdict "the test build has its failure on purpose" red
build; has nvos/mailbox.o 'TEST BUILD: the mailbox' && r=red || r=ok; verdict "a build for users after a test build" $r

new; build; echo 'int nvc_fresh_mark = 1;' >> "$T/src/rm/accel_rm.c"; old "$T/src/rm/accel_rm.c"; build
has rm/bc/nvclean/accel_rm.c.bc nvc_fresh_mark && r=ok || r=red; verdict "our code inside NVIDIA's changed, with an older date" $r

# a work folder that came from elsewhere: another version's objects, newly dated, and nothing that says what they were made from
new; build; echo 'int nvc_fresh_mark = 1;' >> "$T/src/nvos/perf.c"; cp "$O/nvos/os.o" "$O/nvos/gone.o"; rm -f "$O"/made-from.*; touch "$O"/nvos/*.o; old "$T/src/nvos/perf.c"; build
has nvos/perf.o nvc_fresh_mark && r=ok || r=red; verdict "objects of unknown origin with new dates" $r
[ ! -e "$O/nvos/gone.o" ] && r=ok || r=red; verdict "an object whose source is gone (the link takes every .o)" $r

new; build; a=$(stat -c '%i %Y' "$O/nvos/perf.o" "$O/rm/bc/nvclean/accel_rm.c.bc"); find "$T" -type f -exec touch -d 2026-01-03 {} +; build
[ "$a" = "$(stat -c '%i %Y' "$O/nvos/perf.o" "$O/rm/bc/nvclean/accel_rm.c.bc")" ] && r=ok || r=red; verdict "nothing changed: nothing is built again" $r
rm -rf "$D"
[ $bad = 0 ] && echo "freshcheck: ok"
