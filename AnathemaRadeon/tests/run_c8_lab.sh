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
