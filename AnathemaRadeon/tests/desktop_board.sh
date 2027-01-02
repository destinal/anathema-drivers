#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Compile the real probe and the PCI handoff in start(), stopping before IOKit allocation.
set -euo pipefail
cd "$(dirname "$0")"
out=$1
mkdir -p "$out"
src=../AnathemaRadeon.cpp
sed -n '/^AnathemaRadeon::probe(/,/^}/p' "$src" >"$out/board_probe.inc"
sed -n '/^AnathemaRadeon::start(/,/device.workLoop = IOWorkLoop::workLoop()/ {
  /device.workLoop = IOWorkLoop::workLoop()/!p
}' "$src" >"$out/board_start.inc"
grep -q 'configRead16(kIOPCIConfigCommand)' "$out/board_start.inc"
echo ' (void)t; return true; }' >>"$out/board_start.inc"
# Include the entry gate before AnathemaFB chooses a framebuffer path.
sed -n '/^IOService \*AnathemaFB::probe(/,/FBProbeWay way = fbProbeWay/ {
  /FBProbeWay way = fbProbeWay/!p
}' ../../AnathemaFB/AnathemaFB.cpp >"$out/board_fb.inc"
grep -q 'radeonC8Board(pci)' "$out/board_fb.inc"
echo ' (void)hasArg; (void)score; return this; }' >>"$out/board_fb.inc"
"${CXX:-clang++}" -std=c++17 -Wall -Werror -I"$out" -DANATHEMA_C8_DESKTOP=1 \
  desktop_board.cpp -o "$out/c8-board"
"$out/c8-board"
"${CXX:-clang++}" -std=c++17 -Wall -Werror -I"$out" -DANATHEMA_GRANITE=1 \
  desktop_board.cpp -o "$out/granite-board"
"$out/granite-board"
