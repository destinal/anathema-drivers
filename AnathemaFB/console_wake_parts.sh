#!/bin/bash
# cuts what console_wake_test.cpp runs out of the driver, into the folder $1. REV=COMMIT: out of that version instead
set -e
cd "$(dirname "$0")"
file() { if [ -n "$REV" ]; then git show "$REV:./$1"; else cat "$1"; fi; }
: > "$1/has.inc"
file AnathemaFB.cpp > "$1/fb.cpp"
: > "$1/fb_parts.inc"
for f in dropPicture displayPower setAttribute close hardwareSleep hardwareWake lightOff lightOn lightTick noPicture; do
	awk -v f=" AnathemaFB::$f(" '!on && /^[a-zA-Z]/ && index($0, f) { on = 1; print; if (/}$/) exit; next } on { print; if (/^}/) exit }' "$1/fb.cpp" > "$1/one.inc"
	if [ -s "$1/one.inc" ]; then echo "#define HAS_$f" >> "$1/has.inc"; cat "$1/one.inc" >> "$1/fb_parts.inc"
	elif [ -z "$REV" ]; then echo "console_wake_parts: no $f in AnathemaFB.cpp"; exit 1; fi
done
for f in flip.h panel_pwm.h panel_light.h panel_light.cpp paint_limit.h light_hold.h; do file $f > "$1/$f" 2>/dev/null || [ -n "$REV" ]; done
# the headers of IOKit are in the test itself
sed -i '/^#include [<"]\(IOKit\|pexpert\|hw.h\)/d;/^typedef .*IOPMDriver/d;s@"../AnathemaPlatform/panel_call.h"@"panel_call.h"@' "$1/panel_light.cpp"
cp ../AnathemaPlatform/panel_call.h "$1/"
