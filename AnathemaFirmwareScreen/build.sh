#!/bin/bash
# builds AnathemaFirmwareScreen.kext (x86_64) against the SDK's Kernel.framework headers
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall -Wno-deprecated-declarations -Wno-sign-conversion -Wno-implicit-int-conversion -Wno-inconsistent-missing-override $ANA_DEFS"
CXX="-fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter"
for f in AnathemaFirmwareScreen; do clang++ $F $CXX -c $f.cpp -o $f.o; done
clang $F -c info.c -o i.o
clang $F -c kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic AnathemaFirmwareScreen.o i.o k.o -o AnathemaFirmwareScreen
rm -rf AnathemaFirmwareScreen.kext && mkdir -p AnathemaFirmwareScreen.kext/Contents/MacOS
cp Info.plist AnathemaFirmwareScreen.kext/Contents/ && cp AnathemaFirmwareScreen AnathemaFirmwareScreen.kext/Contents/MacOS/
rm -f ./*.o AnathemaFirmwareScreen
