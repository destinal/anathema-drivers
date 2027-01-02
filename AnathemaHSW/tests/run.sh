#!/bin/bash
# host tests of the portable core and of the user client's backend on the simulated chip; OUT = where the programs go
# QUICK=1, for every push: all of it is built, and all but the long hgt_test runs; the long list runs that too
set -e
cd "$(dirname "$0")"; B=${OUT:-.}
F="-std=gnu++17 -g -O1 -Wall -fsanitize=address,undefined"
# without the sanitizers: since the engine is polled through its silences this one took 40 minutes with them; cut_test and accel_test run the same hgt.cpp with them
${CXX:-c++} -std=gnu++17 -g -O2 -Wall hgt_test.cpp ../hgt.cpp ../hgt_eu.cpp ../hgt_parse.cpp -o "$B/hgt_test"
${CXX:-c++} -std=gnu++17 -g -O2 -Wall table_test.cpp ../hgt.cpp ../hgt_eu.cpp ../hgt_parse.cpp -o "$B/table_test"
"$B/table_test"
${CXX:-c++} $F accel_test.cpp ../accel_hsw.cpp ../hgt.cpp ../hgt_eu.cpp ../hgt_parse.cpp -o "$B/accel_test"
${CXX:-c++} $F cut_test.cpp ../hgt.cpp ../hgt_eu.cpp ../hgt_parse.cpp -o "$B/cut_test"
${CXX:-c++} $F parse_test.cpp ../hgt_parse.cpp -o "$B/parse_test"
${CXX:-c++} $F -DHGT_GEN=8 parse8_test.cpp ../hgt_parse.cpp -o "$B/parse8_test"
${CXX:-c++} $F desk_test.cpp -o "$B/desk_test"
"$B/desk_test"
${CXX:-c++} $F -DHGT_GEN=8 desk_test.cpp -o "$B/desk8_test"
"$B/desk8_test"
bash ./record.sh
[ -n "${QUICK:-}" ] || "$B/hgt_test" "$@"
${CXX:-c++} -std=gnu++17 -g -O2 -Wall fair_test.cpp ../hgt.cpp ../hgt_eu.cpp ../hgt_parse.cpp -o "$B/fair_test"
"$B/fair_test"
"$B/cut_test" "$@"
"$B/accel_test"
mkdir -p "$B/inc/IOKit" "$B/inc/sys"; for h in IOKit/IOLib IOKit/IOLocks IOKit/IOUserClient sys/kauth sys/proc; do echo '#include "limit_kern.h"' > "$B/inc/$h.h"; done
${CXX:-c++} $F -DAGPU_USER_QUARTERS=3 -DAGPU_USER_ID=hswUserOf -I"$B/inc" -I. limit_test.cpp -o "$B/limit_test"
"$B/limit_test"

"$B/parse_test" 5
"$B/parse8_test" 5
