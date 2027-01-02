#!/bin/bash
# panicwait: the driver's part of a kernel panic (gpu.c, panic.cpp) against cards that answer late, wrongly or not at all: how long until the
# restart. usage: run.sh <output folder>; SRC=folder: another version's src
# SPDX-License-Identifier: MIT
set -euo pipefail
T=$(cd "$(dirname "$0")" && pwd)
S=${SRC:-$T/../../src}
O=$1/panicwait
mkdir -p "$O"
# from the line that begins with $2 to the line before the one that begins with $3
part() {
	awk -v f="$2" -v e="$3" '!p && index($0, f) == 1 { p = 1 } p && index($0, e) == 1 { found = 1; exit } p { print } END { exit !found }' "$S/$1" ||
		{ echo "panicwait: $2 is not in $1" >&2; exit 1; }
}
{
	part nvos/gpu.c "enum { GUARD_OFF" "static mk_timer *guard_timer"
	part nvos/gpu.c "static volatile NvU32 *guard_reg[2]" "static void guard_fire("
	part nvos/gpu.c "/* From the panic callback (src/kext/panic.cpp)" "int nvc_start_late(void)"
	part kext/panic.cpp "struct Screen {" "void panic_watch_start("
} > "$O/parts.inc"
if grep -q 'panic_id;' "$O/parts.inc"; then ID=-DHAS_ID; else ID=; fi
c++ -std=gnu++17 -g -O1 -Wall -Wno-format -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable $ID -I"$O" -I"$S" -o "$O/panicwait" "$T/panicwait.cpp"
"$O/panicwait"
