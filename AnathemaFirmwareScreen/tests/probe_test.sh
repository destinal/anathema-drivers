#!/bin/bash
# probe_test.sh: probe_test.cpp with the driver itself, then with a mistake for each condition: every one has to be noticed
set -euo pipefail
cd "$(dirname "$0")"
O=$(mktemp -d); trap 'rm -rf -- "$O"' EXIT
try() { sed -e '/^#include </d' -e "s|#include \"states.h\"|#include \"$PWD/../states.h\"|" "$O/d.cpp" > "$O/driver.inc"; ${CXX:-c++} -std=gnu++17 -w -I"$O" probe_test.cpp -o "$O/t" && "$O/t"; }
cp ../AnathemaFirmwareScreen.cpp "$O/d.cpp"; try
while IFS= read -r line; do
    F="${line%% =>*}" T="${line#*=>}" python3 -I -c 'import os,sys; s=open("../AnathemaFirmwareScreen.cpp").read(); f=os.environ["F"]; assert f in s, f; open(sys.argv[1],"w").write(s.replace(f,os.environ["T"],1))' "$O/d.cpp"
    if try > /dev/null; then echo "NOT NOTICED: $line"; exit 1; fi
done <<'M'
 || platform->getProperty("AnathemaIdleSleep") != kOSBooleanTrue =>
platform->getProperty("AnathemaIdleSleep") != kOSBooleanTrue =>!platform->getProperty("AnathemaIdleSleep")
IONDRVFramebuffer::metaClass->getClassSize() != sizeof(IONDRVFramebuffer) =>false
M
echo "every mistake noticed"
