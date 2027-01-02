#!/bin/bash
# SPDX-License-Identifier: MIT
# The GC 11 chips' MES slot check, cut out of the stage gate, on a discovered block list of each kind.
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
sed -n '/^enum { MES_SLOT/p; /^enum { B_COMMON/,/};/p' xkpi_amdgpu.c > "$tmp/mes_bits.inc"
sed -n '/^\tif (.*active->ip_block_mask & B_MES)) {$/,/^\t}$/p' xkpi_amdgpu.c > "$tmp/mes_gate.inc"
if ! grep -q 'AMD_IP_BLOCK_TYPE_MES' "$tmp/mes_gate.inc"; then
    echo "Could not extract the MES slot check from xkpi_amdgpu.c" >&2
    exit 1
fi
${CC:-clang} -Wall -Werror -Wno-unused -fsanitize=address,undefined -fno-sanitize-recover=all -g -I"$tmp" -o "$tmp/t" tests/mes_gate_test.c
"$tmp/t"
