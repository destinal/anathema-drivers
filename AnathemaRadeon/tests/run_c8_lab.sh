#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")"
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
gate() {
    local profile=$1 src=$2 variant=$3
    shift 3
    {
        sed -n '/^bool xtxBoard(/,/^}/p' "$profile"
        sed -n '/^bool c8Board(/,/^}/p' "$src"
        sed -n '/^bool AnathemaRadeonC8::start(/,/setProperty("ProbeMode"/ {
          /setProperty("ProbeMode"/!p
        }' "$src"
        echo 'return true; }'
        printf 'static const char *required[] = {"c8localcopy"'
        for key in "$@"; do printf ',"%s"' "$key"; done
        echo '};'
    } >"$out/lab_gate.inc"
    grep -q 'setMemoryEnable(true)' "$out/lab_gate.inc"
    "${CXX:-clang++}" -std=c++17 -Wall -Wextra -Werror -UNDEBUG -I"$out" c8_lab.cpp -o "$out/$variant"
    "$out/$variant"
}
gate ../probe/xtx_probe.inc ../probe/lsdma6/AnathemaRadeonC8.cpp lsdma6
gate ../sdma6/xtx_probe.inc ../probe/AnathemaRadeonSDMA.cpp sdma6 \
    c8gartcopy c8gartroot c8tlb c8vm c8vramfw c8km c8psp c8toc \
    c8pmfw c8sdmafw c8gc c8combo c8power c8rings
sed -n '/rc = c8->signed_opt ? c8_entry(adev)/,/c8->sw_error = rc;/p' \
    ../sdma6/xkpi_c8.c >"$out/lab_early.inc"
sed -n '/^static int c8_power_start(/,/^}/p' ../sdma6/xkpi_c8_board.inc >"$out/lab_power.inc"
sed -n '/^static int c8_graphics_start(/,/^}/p' ../sdma6/xkpi_c8_graphics.inc >>"$out/lab_power.inc"
"${CC:-clang}" -std=c11 -Wall -Wextra -Werror -UNDEBUG -I"$out" c8_queue_order.c -o "$out/order"
"$out/order"
