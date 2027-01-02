#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Cross-build a single GUI executable, including the application's pixel art.
set -euo pipefail
cd "$(dirname "$0")/.."
output=${1:-Anathema-Hardware-Check.exe}
work=$(mktemp -d)
object=resources_windows_amd64.syso
if [[ -e $object ]]; then
    rmdir "$work"
    echo "Move $object aside before building." >&2
    exit 1
fi
trap 'rm -f "$object"; rm -rf "$work"' EXIT
cp windows/program.rc windows/program.manifest "$work/"
{ cat ui/art.js; echo "process.stdout.write(icon('mac', 240))"; } | node > "$work/computer.svg"
(
    cd "$work"
    magick -background none computer.svg -filter point -define icon:auto-resize=256,64,48,32,24,16 computer.ico
    llvm-windres --target=x86_64-w64-mingw32 -i program.rc -o resources.o -O coff
)
cp "$work/resources.o" "$object"
CGO_ENABLED=0 GOOS=windows GOARCH=amd64 go build -trimpath -buildvcs=false -ldflags '-s -w -H windowsgui' -o "$output" .
