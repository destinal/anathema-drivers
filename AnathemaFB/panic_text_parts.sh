#!/bin/bash
# cuts what panic_text_test.cpp runs out of the driver, into the folder $1
set -e
cd "$(dirname "$0")"
cut_out() { # FILE START-OF-LINE OUT: from the line that starts so to the first closing brace at the margin
	awk -v f="$2" '!on && index($0, f) == 1 && !/;$/ { on = 1; print; if (/}$/) exit; next } on { print; if (/^}/) exit }' "$1" > "$T/one.inc"
	[ -s "$T/one.inc" ] || { echo "panic_text_parts: no '$2' in $1"; exit 1; }
	cat "$T/one.inc" >> "$T/$3"
}
T=$1
: > "$T/intel.inc"; : > "$T/gen12.inc"; : > "$T/amd.inc"; : > "$T/fb.inc"
echo 'volatile bool gPanic;' > "$T/intel.inc"
for f in 'struct RegLock {' 'uint32_t iRd(' 'void iWr(' 'static bool planeRuns(' 'static void planeSet(' 'bool intelPanicHome('; do cut_out hw_intel.cpp "$f" intel.inc; done
for f in 'void gen12FlipRestore(' 'bool gen12PanicHome('; do cut_out hw_gen12.cpp "$f" gen12.inc; done
cut_out hw_amd.cpp 'bool amdPanicHome(' amd.inc
cut_out AnathemaFB.cpp 'bool AnathemaFB::panicScreen(' fb.inc
cp panic_text.h panic_show.h "$T/"
sed '/^#include <\(IOKit\|pexpert\)/d' panic_text.cpp > "$T/panic_text.cpp"
