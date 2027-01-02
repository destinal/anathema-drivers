#!/bin/bash
# builds AnathemaBTVirt.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -I../shared -I../tools/btvirt -I../AnathemaBTFirmware -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall"
X="-fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override"
[ ! -e always_on ] || X+=" -DVIRT_ALWAYS"        # tests that load the kext into a running macOS, without a boot argument
[ ! -e maker_on ] || X+=" -DVIRT_MAKER"           # the same for anbtlook=1
B=$(mktemp -d); trap 'rm -r "$B"' EXIT
python3 -I ../shared/fw_pins.py "$B/pins.c" AnathemaBTFirmware      # the same adapters, the same files
for f in AnathemaBTVirt virt mid real up; do clang++ $F $X -c $f.cpp -o "$B/$f.o"; done
T=../tools/btvirt/btv.c; [ ! -e pass_only ] || T=pass.c        # tests: nothing between macOS and the adapter
# the coder for calls in 16 kHz, unchanged Android code (Apache-2.0): why -fwrapv, see its README.md
S=../tools/btvirt/sbc; I="-isystem $S/kernel -isystem $S/encoder/include -isystem $S/decoder/include"
for f in $S/encoder/srce/*.c $S/decoder/srce/*.c; do clang $F -w -fwrapv $I -c $f -o "$B/$(basename $f .c).o"; done
clang $F $I -c ../tools/btvirt/msbc.c -o "$B/msbc.o"
clang++ $F $X -c ../shared/fw_file.cpp -o "$B/fw_file.o"
W=../AnathemaBTFirmware
for f in info.c kmod_glue.c $T ../tools/btvirt/btv_up.c $W/btfw.c $W/btfw_intel.c $W/btfw_rtl.c $W/btfw_mtk.c $W/btfw_qca.c ../shared/fw_check.c "$B/pins.c"; do clang $F -c $f -o "$B/$(basename $f .c).o"; done
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic "$B"/*.o -o "$B/AnathemaBTVirt"
rm -rf AnathemaBTVirt.kext && mkdir -p AnathemaBTVirt.kext/Contents/{MacOS,Resources}
cp $S/NOTICE AnathemaBTVirt.kext/Contents/Resources/NOTICE-sbc.txt      # the coder's licence and notices go wherever the kext goes
cp Info.plist AnathemaBTVirt.kext/Contents/ && cp "$B/AnathemaBTVirt" AnathemaBTVirt.kext/Contents/MacOS/
