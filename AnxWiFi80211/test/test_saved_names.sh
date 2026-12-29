#!/bin/bash
# test_saved_names.sh FOLDER [COMPILER FLAGS]: a scan for a list of saved names. SRC=FILE another AnxWiFiController.cpp;
# test_saved_names.sh FOLDER mutants: with each part taken out, which it must notice. SPDX-License-Identifier: BSD-3-Clause
set -e; cd "$(dirname "$0")"; t=$1; shift; S=${SRC:-../src/AnxWiFiController.cpp}
body() { awk -v f="AnxWiFiController::$1(" 'index($0, f) && !/^\t/ {on=1} on {print} on && /^}/ {n++; exit} END {exit !n}' "$S"; }
build() {
	{ body getCARD_CAPABILITIES; body reqScan; body onScanDone; } > "$t/saved.inc"
	${CXX:-clang++} -std=gnu++17 -Wall -Wno-unused -Werror "$@" -I"$t" -I../include -I../../AnathemaWiFi/include test_saved_names.cpp -o "$t/test_saved_names"
}
if [ "$1" = mutants ]; then
	bad=0 s0=$S F="-g -fsanitize=address,undefined"
	build $F; "$t/test_saved_names" || { echo "fails without a mutant"; exit 1; }
	while IFS='|' read -r what edit; do
		S=$s0; perl -0pe "$edit" "$s0" > "$t/saved.mut"; cmp -s "$s0" "$t/saved.mut" && { echo "changes nothing: $what"; bad=1; continue; }
		S=$t/saved.mut; build $F > "$t/saved.out" 2>&1 || { echo "does not build: $what"; bad=1; continue; }
		r=0; timeout 60 "$t/test_saved_names" > "$t/saved.out" 2>&1 || r=$?
		why=$(grep -am1 'FAIL\|ERROR' "$t/saved.out" | cut -c1-110) || true
		if [ $r = 0 ]; then echo "NOT caught: $what"; bad=1; elif [ -z "$why" ]; then echo "ended with $r for no known reason: $what"; bad=1; else echo "caught: $what: $why"; fi
	done <<'M'
macOS is not told|s/21, 46, 73, 143/21, 46, 143/
only the first scan is made|s/\tif \(l\) \{\n\t\tbzero\(scanReq/\tif (false) {\n\t\tbzero(scanReq/
the names of the list are dropped|s/\*\(const uint32_t \*\)\(d \+ kSR_SSIDCount\), q.passive/0, q.passive/
M
	exit $bad
fi
build "$@"; "$t/test_saved_names"
