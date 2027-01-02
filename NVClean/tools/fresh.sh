#!/bin/bash
# fresh.sh NVC_WORK: takes the objects away that were not made from these sources, by this compiler, with these switches. build.sh runs it
# before anything is compiled. make looks at dates only: an unpacked archive gives the sources their commits' dates, older than objects already
# there, and a copy of a work folder gives old objects new dates. Both times the kext was linked from another version's code and every check was
# green. A switch such as NVC_TEST_MAILBOX and a header missing in the lists of build/*.mk are no dates at all.
# What is there without a mark is of unknown origin and goes too. Same content: everything stays, so a small change is still built fast.
# SPDX-License-Identifier: MIT
set -euo pipefail
W=$1; O=$W/out; HERE=$(cd "$(dirname "$0")/.." && pwd); CC=${CLANG:-clang}
sum() { sha256sum | cut -c1-64; }
files() { (cd "$HERE" && find "$@" -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum); }
# NVIDIA's code: its version and whatever was changed in it, the tools and the rules
nvidia=$({ git -C "$W/ogkm" rev-parse HEAD; git -C "$W/ogkm" diff HEAD; "$CC" --version; llc --version; echo "${MBEDTLS_VERSION:-}"
	files build/nvrm.mk build/nvkms.mk; } | sum)
# ours inside it
inside=$({ echo "$nvidia"; files src/rm; } | sum)
# ours around it
around=$({ echo "$inside"; files src build tools ../AnathemaAccel/AnaScanout.h; echo "${NVC_TEST_MAILBOX:-} ${NVC_TEST_MONITOR:-}"; } | sum)
mkdir -p "$O"
# keep NAME VALUE PATH...: the paths stay only if they were made under this value
keep() {
	local mark=$O/made-from.$1 value=$2 p; shift 2
	[ "$(cat "$mark" 2>/dev/null)" != "$value" ] || return 0
	rm -f "$mark"           # first, so that a build broken off here starts over
	for p; do
		[ ! -e "$p" ] || echo "fresh.sh: ${p#"$W"/} was made from something else: built anew"
		rm -rf "$p"
	done
	echo "$value" > "$mark"
}
keep nvidia "$nvidia" "$O/rm" "$O/kms"
keep inside "$inside" "$O/rm/bc/nvclean" "$O/rm/front" "$O/rm/nv-kernel.o" "$O/kms/front" "$O/kms/kapi_mem.o" "$O/kms/nv-modeset-kernel.o"
keep around "$around" "$O/nvos" "$O/kext" "$O/rm/mailboxcheck" "$O/rm/mailboxcheck-test"
