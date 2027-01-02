#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail

cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT

cc="${CC:-clang}"
cxx="${CXX:-clang++}"
flags=(
    -Wall -Wextra -Werror -pedantic -UNDEBUG
    -fsanitize=address,undefined -fno-sanitize-recover=all
)

echo "+ $cc -std=c11 ${flags[*]} xtx_vbios_test.c -o $tmp/test_c11"
"$cc" -std=c11 "${flags[@]}" xtx_vbios_test.c -o "$tmp/test_c11"
ASAN_OPTIONS=detect_leaks=0 "$tmp/test_c11"

echo "+ $cxx -x c++ -std=c++17 ${flags[*]} xtx_vbios_test.c -o $tmp/test_cxx17"
"$cxx" -x c++ -std=c++17 "${flags[@]}" xtx_vbios_test.c -o "$tmp/test_cxx17"
ASAN_OPTIONS=detect_leaks=0 "$tmp/test_cxx17"

# Check offline training and reservation geometry in both language modes.
"$cc" -std=c11 "${flags[@]}" xtx_vram_test.c -o "$tmp/vram_c11"
"$tmp/vram_c11"
"$cxx" -x c++ -std=c++17 "${flags[@]}" xtx_vram_test.c -o "$tmp/vram_cxx17"
"$tmp/vram_cxx17"
echo "XTX VRAM geometry passed in C11 and C++17"

# Exercise the offline text report with generated images only.
"$cc" -std=c11 "${flags[@]}" ../xtx_board_report.c -o "$tmp/board_c11"
"$cxx" -x c++ -std=c++17 "${flags[@]}" ../xtx_board_report.c -o "$tmp/board_cxx17"
python3 -IB test_xtx_board_report.py "$tmp/board_c11"
python3 -IB test_xtx_board_report.py "$tmp/board_cxx17"
