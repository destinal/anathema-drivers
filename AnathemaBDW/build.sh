#!/bin/bash
# builds AnathemaBDW.kext (x86_64): the sources of ../AnathemaHSW for Broadwell's engine (HGT_GEN 8), under names of its own, so that both can be in one collection
set -e
cd "$(dirname "$0")"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers; S=../AnathemaHSW
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall -Wno-deprecated-declarations -Wno-sign-conversion -Wno-implicit-int-conversion -Wno-inconsistent-missing-override -Wframe-larger-than=2048"
CXX="-fapple-kext -std=gnu++17 -DHGT_GEN=8 -DAnathemaHSW=AnathemaBDW -DAnathemaHSWGPU=AnathemaBDWGPU -fno-rtti -fno-exceptions -Wno-unused-parameter"
# MARKS_TEST=never-ship: the build for tools/bdw-marks.cpp, which lets a second program in (hgt.h). Its name says so everywhere, and it ends after 14 days
NAME=AnathemaBDW; ID=net.summyt.anathema.bdw
if [ -n "$MARKS_TEST" ]; then
	[ "$MARKS_TEST" = never-ship ] || { echo "MARKS_TEST=never-ship or nothing" >&2; exit 1; }
	NAME=AnathemaBDW-MARKS-TEST-NEVER-SHIP; ID=$ID.marks-test-never-ship; F="$F -DHGT_MARKS_TEST_NEVER_SHIP -DHGT_MARKS_UNTIL=$(($(date +%s) + 14 * 86400))ull"
fi
for f in AnathemaHSW hgt hgt_eu hgt_parse; do clang++ $F $CXX -c $S/$f.cpp -o $f.o; done
# the user client is NVClean's, under names of its own: both kexts can be in one collection
N="-DHSWGpuBase=BDWGpuBase -DNVCleanGPU=BDWGpuBase -DNVCleanGPUClient=AnathemaBDWClient -DNVCleanPanic=BDWPanicUnused -DAGPU_THIS_DRIVER=AGPU_DRIVER_BROADWELL -DAGPU_CONNECTIONS=32,512 -DAGPU_USER_MEMORY=0x8000000ull -DAGPU_USER_QUARTERS=3 -DAGPU_USER_ID=hswUserOf -DAGPU_LEAVES -DAGPU_UNMAP_PART -DAGPU_NO_SURFACE_FENCES -DAGPU_SURFACE_MARKS"       # hgt.h has 127 places
clang++ $F $CXX $N -Wno-unused-private-field -c $S/gpu.cpp -o gpu.o
clang++ $F $CXX $N -c $S/accel_hsw.cpp -o accel.o
# whether the desktop is drawn on the chip, kept from start to start: NVClean's record, in a file of its own and for this very build
BID=$(cat $S/*.cpp $S/*.h build.sh ../shared/intel_desk.h ../NVClean/src/kext/{gpuclient,gpusync,gpulimit,accelkeep}.cpp ../NVClean/src/kext/accelstate.h | shasum -a 256 | cut -c1-12)
R="-DACCEL_RETRY -DACCEL_NAME=\"anathema-bdw\" -DNVC_BUILD_ID=\"$BID\""
clang++ $F $CXX $N $R $ANA_DEFS_DESK -c $S/desk.cpp -o desk.o
clang++ $F $CXX $N $R -c ../NVClean/src/kext/accelkeep.cpp -o accelkeep.o
for f in gpuclient gpusync gpulimit surffence; do clang++ $F $CXX $N -Wno-unused-private-field -c ../NVClean/src/kext/$f.cpp -o c_$f.o; done
clang $F -c info.c -o i.o
clang $F -c $S/kmod_glue.c -o k.o
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic AnathemaHSW.o hgt.o hgt_eu.o hgt_parse.o gpu.o accel.o desk.o accelkeep.o c_*.o i.o k.o -o "$NAME"
rm -rf "./$NAME.kext" && mkdir -p "$NAME.kext/Contents/MacOS"
sed "1,/IOKitPersonalities/s|>AnathemaBDW</string>|>$NAME</string>|; s|>net.summyt.anathema.bdw</string>|>$ID</string>|" Info.plist > "$NAME.kext/Contents/Info.plist" && cp "$NAME" "$NAME.kext/Contents/MacOS/"
rm -f ./*.o "./$NAME"
