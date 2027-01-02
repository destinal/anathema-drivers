#!/bin/bash
# host test of the record from start to start (accelkeep.cpp, accelstate.h); OUT = where the programs go
set -e
cd "$(dirname "$0")"; B=${OUT:-.}
mkdir -p "$B/rec/IOKit" "$B/rec/sys" "$B/rec/kern"; for h in IOKit/IOLib sys/vnode sys/vnode_if sys/fcntl sys/uio sys/errno sys/sysctl kern/clock; do echo '#include "record_kern.h"' > "$B/rec/$h.h"; done
for r in "" -DACCEL_RETRY; do
	${CXX:-c++} -std=gnu++17 -g -O1 -Wall -Wno-format -fsanitize=address,undefined $r -I"$B/rec" -I. record_test.cpp -pthread -o "$B/record_test$r"
	"$B/record_test$r"
done
