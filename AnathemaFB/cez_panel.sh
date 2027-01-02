#!/bin/bash
# cez_panel_test.cpp on the pretend Cezanne. CEZ= the model's folder (AnathemaRadeon/tests/cez), DRMKMOD= the drm-kmod source, OUT= where to build. O=, CXX=, ROUNDS=
set -e
D=$(cd "$(dirname "$0")" && pwd); CEZ=${CEZ:-$D/../AnathemaRadeon/tests/cez}; S=${O:--O2}; mkdir -p "$OUT/kit/regs" "$OUT/kit/IOKit/pci"; K=$OUT/kit
[ -s "$K/regs/cez_regs.h" ] || python3 -I "$CEZ/gen_regs.py" "$DRMKMOD/drivers/gpu/drm/amd/include" "$K/regs/cez_regs.h"
for f in IOLib.h IOMemoryDescriptor.h IOBufferMemoryDescriptor.h pci/IOPCIDevice.h IOReturn.h; do : > "$K/IOKit/$f"; done
for f in cez cez_cp cez_dcn cez_two cez_dig cez_out cez_i2c; do nice -n 39 ${CC:-gcc} $S -c -I"$CEZ" -I"$K/regs" "$CEZ/$f.c" -o "$K/$f.o"; done
nice -n 39 ${CXX:-g++} -std=gnu++17 $S -Wall -Wextra -Wno-multichar -Wno-unused-function -mno-red-zone -I"$K" -I"$CEZ" -I"$K/regs" -I"$D" "$D/cez_panel_test.cpp" "$D/adisp.cpp" "$D/adisp_edid.cpp" "$K"/cez*.o -o "$K/t"
timeout "${LIMIT:-600}" nice -n 39 "$K/t"
