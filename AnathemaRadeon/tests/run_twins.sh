#!/bin/bash
# SPDX-License-Identifier: MIT
# twins_test.cpp, then with one mistake planted in twins.h at a time: each must be found
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf -- "${tmp:?}"' EXIT
build() { "${CXX:-c++}" -std=gnu++17 -O1 -Wall -Wextra -Wno-missing-field-initializers ${3:--Werror} -fsanitize=address,undefined -I"$PWD" -DTWINS="\"$1\"" tests/twins_test.cpp -o "$2"; }
build "$PWD/twins.h" "$tmp/good"; "$tmp/good"
n=0
mutant() {
	n=$((n + 1))
	python3 -I - twins.h "$tmp/m$n.h" "$2" "$3" <<'P'
import sys
s = open(sys.argv[1]).read()
assert s.count(sys.argv[3]) == 1, 'found %d times: %s' % (s.count(sys.argv[3]), sys.argv[3])
open(sys.argv[2], 'w').write(s.replace(sys.argv[3], sys.argv[4]))
P
	build "$tmp/m$n.h" "$tmp/m$n" -w
	local rc=0; timeout 20 "$tmp/m$n" > "$tmp/out" 2>&1 || rc=$?
	[ $rc = 1 ] && grep -q FAILED "$tmp/out" || { echo "NOT FOUND (rc $rc): $1"; exit 1; }
}
mutant "a refused buffer is kept" "	if (r != TWIN_OK) {" "	if (0) {"
mutant "a stale twin counts as none" "	if (have == TWIN_STALE)
		return true;" "	if (have == TWIN_STALE)
		return false;"
mutant "a failed picture is tried again" "		twin_failed(&twinTable, sid);" ""
mutant "a late picture stops the engine for good" "*out == EBUSY || " ""
mutant "a cleared buffer stays" "	twin_clear(&twinTable, owner, sid);
	IOLockUnlock(twinLock);
	twins_drain();" "	twin_clear(&twinTable, owner, sid);
	IOLockUnlock(twinLock);"
mutant "a dead program's buffers stay" "	twin_gone(&twinTable, owner);
	IOLockUnlock(twinLock);
	twins_drain();" "	twin_gone(&twinTable, owner);
	IOLockUnlock(twinLock);"
mutant "twins though the engine is off" "presentDead ? 0 : " ""
mutant "the switch does nothing" "	if (!twinsOn)
		return false;" ""
mutant "on without being asked" "	uint32_t on = 0;" "	uint32_t on = 1;"
mutant "any number turns them on" "	if (on != 1)" "	if (on == 0)"
mutant "a table though nobody asked" "	if (on != 1)
		return;
	twinLock = IOLockAlloc();
	twinsOn = twinLock != NULL;" "	twinLock = IOLockAlloc();
	twinsOn = on == 1 && twinLock != NULL;"
echo "twins: $n planted mistakes found"
