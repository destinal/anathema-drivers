#!/bin/bash
# builds AnathemaFB.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall -Wno-deprecated-declarations -Wno-sign-conversion -Wno-implicit-int-conversion -Wno-inconsistent-missing-override $ANA_DEFS"
# Keep physical scanout selection in sync with AnathemaRadeon/build.py.
if [ "${RADEON_CHIPS:-}" = granite_610m ]; then
	F="$F -DANATHEMA_GRANITE=1"
fi
if [ "${RADEON_C8_DESKTOP:-0}" = 1 ]; then
	[ "${RADEON_CHIPS:-}" = navi31_c8 ] || { echo 'RADEON_C8_DESKTOP requires RADEON_CHIPS=navi31_c8' >&2; exit 1; }
	F="$F -DANATHEMA_C8_DESKTOP=1"
fi
CXX="-fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter"
P="AnathemaFB edid hw_bochs hw_intel hw_gen12 hw_svga idisp idisp_edid idisp_gen9 idisp_panel adisp adisp_edid hw_amd hw_virtio virtgpu3d svga3d colour_screen boot_screen firmware_dark panel_light panic_text"   # one list: a part compiled but not linked is missed only when the kext loads
for f in $P; do clang++ $F $CXX -c $f.cpp -o $f.o; done
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic $(printf '%s.o ' $P) i.o k.o -o AnathemaFB
rm -rf AnathemaFB.kext && mkdir -p AnathemaFB.kext/Contents/MacOS
cp Info.plist AnathemaFB.kext/Contents/ && cp AnathemaFB AnathemaFB.kext/Contents/MacOS/
rm -f ./*.o AnathemaFB
