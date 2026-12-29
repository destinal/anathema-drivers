#!/bin/bash
# Each rule of ../idle_sleep.h taken out once: the test has to notice every one.      bash tests/idle_sleep_mutants.sh
set -eu
cd "$(dirname "$0")"; D=$(mktemp -d); mkdir "$D/tests"; cp idle_sleep_test.cpp "$D/tests/"; left=0; n=0
try() { ${CXX:-clang++} -std=c++17 -w -o "$D/t" "$D/tests/idle_sleep_test.cpp" && "$D/t" >/dev/null 2>&1; }
cp ../idle_sleep.h "$D/"; try || { echo "the unchanged file fails"; exit 1; }
while IFS='|' read old new; do
    python3 - "$old" "$new" ../idle_sleep.h "$D/idle_sleep.h" <<'P'
import sys
s = open(sys.argv[3]).read(); assert s.count(sys.argv[1]) == 1, "not once: " + sys.argv[1]
open(sys.argv[4], "w").write(s.replace(sys.argv[1], sys.argv[2]))
P
    ${CXX:-clang++} -std=c++17 -w -fsyntax-only "$D/tests/idle_sleep_test.cpp" 2>/dev/null || { echo "does not compile, so it proves nothing: $old -> $new"; left=$((left + 1)); }
    n=$((n + 1)); if try; then left=$((left + 1)); echo "NOT CAUGHT: $old -> $new"; fi
done <<'M'
arg && (!hasS3 \|\| arg == 3)|arg
&& !reduced && ports|&& ports
&& ports &&|&&
arg >= 2|arg >= 1
if (status & 0x20) return false;|
*prefix = false;|
if (byte & 0x80) return false;|
extended && (byte|(byte
byte == 0x2a \|\| byte == 0x36|byte == 0x2a
return byte != 0;|return true;
return says ? !open : before;|return says && !open;
return says ? !open : before;|return says ? open == 1 : before;
return says ? !open : before;|return before;
if (wasClosed && !closed) return kAnIdleUser;|
return isLid ? kAnIdleStay : kAnIdleUser;|return kAnIdleUser;
return isLid ? kAnIdleStay : kAnIdleUser;|return kAnIdleStay;
case kAnIdleAlarm: return kAnIdleTimer;|
if (button) return kAnIdleUser;|
since += seconds;|since = seconds;
kAnIdleLookEvery - 1)|kAnIdleNewsAfter)
if (hw.device()) return kAnIdleDevice;|
if (hw.look()) return kAnIdleLook;|
if (hw.powerButton()) return kAnIdlePower;|
hot > 0 && closed|closed
&& closed &&|&&
&& asleep >= kSettles|
celsius >= hot|celsius > hot
&& celsius <= kHottest|
low > 0 &&|
percent >= 0 &&|
percent <= low|percent < low
isHot ? hots + 1 : 0|isHot ? hots + 1 : hots
isLow ? lows + 1 : 0|isLow ? lows + 1 : lows
kReadings = 2|kReadings = 1
rtc = r; lost = 0;|rtc = r;
if (ended > back) lost|lost
lost += ended - back|lost = ended - back
        good = false;|
now - start + lost|lost
if (off > 2 + s / 1000) return false;|
2 + s / 1000|2
M
rm "$D/t" "$D/idle_sleep.h" "$D/tests/idle_sleep_test.cpp"; rmdir "$D/tests" "$D"
echo "$n mutants, $left not caught"; [ $left = 0 ]
