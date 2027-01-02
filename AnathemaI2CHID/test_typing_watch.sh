#!/bin/bash
# test_typing_watch.sh: typing_watch.h itself as a program, on a made-up keyboard service (test_typing_watch.cpp).
# MUTANTS=1: with one of its rules taken out at a time; the test has to notice each.
set -euo pipefail
cd "$(dirname "$0")"
O=$(mktemp -d); trap 'rm -rf -- "$O"' EXIT
mkdir -p "$O/IOKit" "$O/kern"; : > "$O/IOKit/IOService.h"; : > "$O/kern/thread_call.h"
try() {     # the watcher's file
	sed -e "s|#include \"touch_typing.h\"|#include \"$PWD/touch_typing.h\"|" -e "s|#include \"../shared|#include \"$PWD/../shared|" "$1" > "$O/watch.inc"
	nice -n 39 ${CXX:-clang++} -std=gnu++17 -g -O1 -Wall -Wno-overloaded-virtual -Wno-unused-parameter -Wno-inconsistent-missing-override -Wno-unused-private-field \
		-fsanitize=address,undefined -fno-sanitize=vptr -fno-sanitize-recover=all -fno-access-control -DWATCH="\"$O/watch.inc\"" -I"$O" -I. -o "$O/t" test_typing_watch.cpp -pthread || return 99
	timeout 100 "$O/t"
}
try typing_watch.h
[ -n "${MUTANTS:-}" ] || exit 0
missed=0
without() {     # what is lost, the text, what stands there instead
	python3 - "$2" "$3" "$O/m.h" <<'PY'
import sys
s = open('typing_watch.h').read(); a, b, to = sys.argv[1:]
assert s.count(a) == 1, (s.count(a), a)
open(to, 'w').write(s.replace(a, b))
PY
	rc=0; try "$O/m.h" > "$O/out" 2>&1 || rc=$?
	if [ $rc = 99 ]; then echo "DOES NOT COMPILE: $1"; cat "$O/out"; missed=$((missed + 1))
	elif [ $rc = 0 ]; then echo "MISSED: $1"; missed=$((missed + 1))
	else echo "noticed: $1 [$(grep -m1 -E '  line |ERROR: | left$|runtime error' "$O/out" || echo "rc $rc")]"; fi
}
without 'it is the first to open' 'me->keys->isOpen() && hid' 'hid'
without 'a refused open counts' 'if (me->keys->isOpen() && hid_service_open(me->keys, me, 0, nullptr, event)) me->opened = true;' 'if (me->keys->isOpen()) { hid_service_open(me->keys, me, 0, nullptr, event); me->opened = true; }'
without 'it looks only once' '                me->later(me->pause);' ''
without 'pauses without end' '< kMostMs ? me->pause * 2 : (uint32_t)kMostMs' '? me->pause * 2 : 1'
without 'pauses that never grow' 'me->pause = me->pause * 2 < kMostMs ? me->pause * 2 : (uint32_t)kMostMs;' ''
without 'opened after its end' '!me->over && ' ''
without 'left open' 'if (was) keys->close(this);' ''
without 'closed twice' '        opened = false;' ''
without 'left open when it is pulled out' 'options) override {
        quit();' 'options) override {'
without 'left open when it is unloaded' 'provider) override {
        quit();' 'provider) override {'
without 'its call runs on' 'if (look) thread_call_cancel_wait(look);' ''
without 'Command stays down' 'typing.woke(); ' ''
without 'its call is not given back' 'thread_call_free(look);' ''
without 'its lock is not given back' 'IOLockFree(lock);' ''
without 'no lock is no matter' '!lock || !look' '!look'
without 'no call is no matter' '!lock || !look' '!lock'
without 'any event' '!e || hid_event_type(e) != kKeyboard' '!e'
without 'no event' '!e || hid_event' 'hid_event'
without 'any bus' 'return keyboard && inside;' 'return keyboard;'
without 'any device' 'return keyboard && inside;' 'return inside;'
without 'no I2C' ' || bus->isEqualTo("I2C")' ''
without 'no SPI' ' || bus->isEqualTo("SPI")' ''
without 'no off switch' '!anxOff("typing") && ' ''
echo "$missed missed"
[ $missed = 0 ]
