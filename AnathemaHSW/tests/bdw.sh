#!/bin/bash
# host tests of the Gen8 engine on the simulated Broadwell; OUT = where the program goes
# QUICK=1, for every push: all of it is built, and all but the long bdw_test runs; the long list runs that too
set -e
cd "$(dirname "$0")"; B=${OUT:-.}
F="-std=gnu++17 -g -O1 -Wall -Wno-unused-parameter -DHGT_GEN=8 -fsanitize=address,undefined -fno-sanitize-recover=undefined"
nice -n 39 ${CXX:-c++} $F ${X:-} bdw_test.cpp ${ENGINE:-../hgt.cpp} ../hgt_eu.cpp -I.. -o "$B/bdw_test"
nice -n 39 ${CXX:-c++} $F -DREAL_CHECKER -Wno-unused-function -Wno-unused-variable bdw_test.cpp ../hgt.cpp ../hgt_eu.cpp ../hgt_parse.cpp -I.. -o "$B/bdw_real"
nice -n 39 ${CXX:-c++} $F -DHGT_CLEAR_PROVEN=0 -Wno-unused-function bdw_test.cpp ../hgt.cpp ../hgt_eu.cpp -I.. -o "$B/bdw_one"        # for one program: what a chip gets whose clearing nobody has seen
nice -n 39 ${CXX:-c++} $F -DHGT_CLEAR_PROVEN=0 -DREAL_CHECKER -DHGT_MARKS_TEST_NEVER_SHIP -DHGT_MARKS_UNTIL=0 -Wno-unused-function -Wno-unused-variable bdw_test.cpp ../hgt.cpp ../hgt_eu.cpp ../hgt_parse.cpp -I.. -o "$B/bdw_marks"        # the kext's test build
"$B/bdw_one"
"$B/bdw_real"
"$B/bdw_marks"
[ -n "${QUICK:-}" ] || (ulimit -t 600; "$B/bdw_test" "$@")
nice -n 39 ${CXX:-c++} $F bdw_skip_test.cpp ../hgt_eu.cpp -I.. -o "$B/bdw_skip_test"
"$B/bdw_skip_test"
