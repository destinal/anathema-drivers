#!/bin/bash
# mutants_start.sh: each rule about a firmware that fails during a start, and each check for memory, taken out once; the start test must notice every time.
# From run.sh: OBJS (the C objects), INC (the forwarding headers)
cd "$(dirname "$0")/.." || exit 1
. test/judge.sh
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
B=src/mt76/Mt76Backend.cpp; bad=0; n=0
try() {         # WHAT, the text, what it becomes
	F=$2 perl -0ne 'exit(index($_, $ENV{F}) < 0)' $B || { echo "mutants_start: '$2' is not in $B"; bad=1; return; }
	F=$2 T=$3 perl -0pe 'substr($_, index($_, $ENV{F}), length $ENV{F}) = $ENV{T}' $B > "$t/$B"
	n=$((n + 1))
	clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/mt76" "$t/test/host/test_start_mt76.cpp" $OBJS -o "$t/m" ||
	    { echo "does not build: $1"; bad=1; return; }
	ASAN_OPTIONS=detect_leaks=0 judge "$1" "$t/out" 100 "$t/m" || bad=1
}
try 'nobody asks whether it failed' 'up = !fwDied;' 'up = true;'
# The host fixture runs the original mt76 path. The MT7925 branch comes first.
try 'the news is not kept' $'\n\t\t\tfwDied = true;' $'\n\t\t\t;'
try 'the next start still sees it' '	fwDied = false;' ''
try 'a started card does not hear it' $'\n\t\t\tevents |= EV_FW_ERROR;' $'\n\t\t\t;'
try 'asked first, up later' 'up = !fwDied;' 'r = fwDied; IOLockUnlock(evLock); IOLockLock(evLock); up = !r;'
try 'a lock that is not there' 'if (!mcuLock || !evLock || !txLock || !pnLock || !remapLock)' 'if (false)'
try 'no work loop' 'if (!wl)' 'if (false)'
try 'no timer' 'if (!poller || ' 'if ('
[ $bad = 0 ] && echo "mutants_start: $n of $n caught"
exit $bad
