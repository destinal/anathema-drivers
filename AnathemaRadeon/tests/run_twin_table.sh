#!/bin/bash
# SPDX-License-Identifier: MIT
# twin_table_test.c, then the same with one mistake planted at a time: each must be found
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf -- "${tmp:?}"' EXIT
build() { "${CC:-cc}" -std=gnu11 -O1 ${3:--Wall -Wextra -Werror} -fsanitize=address,undefined -DTABLE="\"$1\"" tests/twin_table_test.c -o "$2"; }
build "$PWD/twin_table.h" "$tmp/good"; "$tmp/good"
n=0
mutant() {	# what, the line's text, what stands there instead
	n=$((n + 1))
	python3 -I - twin_table.h "$tmp/m$n.h" "$2" "$3" <<'P'
import sys
s = open(sys.argv[1]).read()
assert s.count(sys.argv[3]) == 1, 'found %d times: %s' % (s.count(sys.argv[3]), sys.argv[3])
open(sys.argv[2], 'w').write(s.replace(sys.argv[3], sys.argv[4]))
P
	build "$tmp/m$n.h" "$tmp/m$n" -w	# a mistake may leave a parameter unused
	local rc=0; timeout 60 "$tmp/m$n" > "$tmp/out" 2>&1 || rc=$?
	[ $rc = 1 ] && grep -qE 'FAILED|runtime error|AddressSanitizer' "$tmp/out" || { echo "NOT FOUND (rc $rc): $1"; exit 1; }
}
mutant "a buffer that is over is never let go of" "t->dead[t->ndead++] = t->slot[i].cookie;" "(void)t;"
mutant "a buffer let go of is still shown" "	t->slot[i].cookie = 0;
	t->slot[i].stale = 1;" "	;"
mutant "a stale entry counts as none: old pages are shown" "return (TWIN_STALE);" "return (TWIN_NONE);"
mutant "a twin while the screen is off" "if (t->off || (t->owner" "if ((t->owner"
mutant "the picture from before the sleep comes back" "		if (t->slot[i].sid != 0)
			twin_bury(t, i);
	t->off |= off;" "		;
	t->off |= off;"
mutant "another program clears it" "if (i < 0 || t->owner != owner)" "if (i < 0)"
mutant "another program ends it" "if (owner == 0 || t->owner != owner)" "if (owner == 0)"
mutant "another program sets one" "(t->owner != 0 && t->owner != owner)" "0"
mutant "a dead program's surfaces stay" "		t->slot[i].sid = 0;
	for" "		;
	for"
mutant "a surface nobody showed gets one" "if (!(twin_state(t, owner, sid, now) & TWIN_SHOWN))" "if (t->off)"
mutant "a frame larger than its buffer" "|| (uint64_t)row * h > t->slot[i].size" ""
mutant "a frame with other rows" "|| t->slot[i].row != row" ""
mutant "a frame that doesn't fit" "if (t->off || !fits" "if (t->off"
mutant "a failed copy is shown again" "	if (i >= 0)
		twin_bury(t, i);
}" "	(void)i;
}"
mutant "the old ones pile up" "if (t->ndead >= TWIN_SLOTS)" "if (0)"
mutant "the screen's light wakes the chip" "t->off &= ~off;" "t->off = 0; (void)off;"
mutant "the processor copies old pages" "return (twin_slot(t, sid) >= 0);" "return (0);"
mutant "dropped frames push the others out" "t->seen[k].sid = 0, t->seen[k].at = 0;" "t->seen[k].sid = 0;"
mutant "frames that don't fit push the others out" "fits ? now : 0;" "now;"
mutant "a program that ended leaves its places taken" "t->seen[k].at = t->seen[k].sid = 0;" "t->seen[k].sid = 0;"
mutant "not the oldest goes" "t->seen[k].at < t->seen[old].at" "t->seen[k].at > t->seen[old].at"
echo "twin table: $n planted mistakes found"
