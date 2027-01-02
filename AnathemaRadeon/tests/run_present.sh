#!/bin/bash
# SPDX-License-Identifier: MIT
# present_test.cpp with the real lines of AnathemaRadeon.cpp (or of the file in $1)
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -f "$tmp/test" "$tmp/present_part.inc"; rmdir "$tmp"' EXIT
sed -n '/^static volatile bool gateDead;/,/^\/\/ ---- the PC.s sleep/p; /^static struct present_source {/,/^} sources/p; /^present_source_for(/,/^}/{s/^present_source_for(/static int\n&/;p}' \
	"${1:-AnathemaRadeon.cpp}" | grep -v '^#include "twins.h"' > "$tmp/present_part.inc"
grep -q '^present_source_for(' "$tmp/present_part.inc" && grep -q '^gate_enter(' "$tmp/present_part.inc"
"${CXX:-c++}" -std=gnu++17 -Wall -Wextra -Wno-unused-variable -Wno-unused-function -Wno-missing-field-initializers -Werror -fsanitize=address,undefined -I"$tmp" tests/present_test.cpp -o "$tmp/test"
"$tmp/test"
