#!/bin/bash
# cez_lamp_test.cpp on the pretend Cezanne, with quick and with slow memory; fails if either does. With RUN="bash cez_lamp.sh" cez_lamp_mutants.sh builds its copies with it.
#   cez_lamp.sh [SRC OUT]       SRC= the folder of hw_amd.cpp (default: this one)
# CEZ= the model's folder (AnathemaRadeon/tests/cez), DRMKMOD= the drm-kmod source, OUT= where to build. CC=, CXX=, LIMIT= seconds for one run
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); D=${1:-$H}; O=${2:-$OUT}; CEZ=${CEZ:-$H/../AnathemaRadeon/tests/cez}; K=$O/kit
mkdir -p "$K/regs" "$K/IOKit/pci"
[ -s "$K/regs/cez_regs.h" ] || python3 -I "$CEZ/gen_regs.py" "$DRMKMOD/drivers/gpu/drm/amd/include" "$K/regs/cez_regs.h"
for f in IOLib.h IOMemoryDescriptor.h IOBufferMemoryDescriptor.h pci/IOPCIDevice.h IOReturn.h; do : > "$K/IOKit/$f"; done
for f in cez cez_cp cez_dcn cez_two cez_dig cez_out cez_i2c; do nice -n 39 ${CC:-gcc} -O2 -c -I"$CEZ" -I"$K/regs" "$CEZ/$f.c" -o "$K/$f.o"; done
nice -n 39 ${CXX:-g++} -std=gnu++17 -O2 -Wall -Wextra -Wno-multichar -Wno-unused-function -Wno-sign-compare -Wno-missing-field-initializers -mno-red-zone \
	-I"$K" -I"$CEZ" -I"$K/regs" -I"$D" "$D/cez_lamp_test.cpp" "$D/adisp.cpp" "$D/adisp_edid.cpp" "$K"/cez*.o -o "$K/t"
bad=0
for p in 0 118000; do PERKB=$p timeout "${LIMIT:-250}" nice -n 39 "$K/t" || bad=1; done
exit $bad
