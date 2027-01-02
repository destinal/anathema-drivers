#!/bin/bash
# lid_opened_test.cpp, then once more with a deliberate mistake for each rule: every one has to be noticed
set -euo pipefail
cd "$(dirname "$0")"
O=$(mktemp -d); trap 'rm -rf -- "$O"' EXIT; mkdir "$O/tests"; cp lid_opened_test.cpp "$O/tests/"
try() { ${CXX:-g++} -std=gnu++17 -Wall -Werror -fsanitize=address,undefined -o "$O/t" "$O/tests/lid_opened_test.cpp" && "$O/t"; }
cp ../lid_opened.h "$O/"; try
n=0
while IFS= read -r line; do
    FROM="${line%% => *}" TO="${line#* => }" python3 -I -c 'import os,sys; s=open(sys.argv[1]).read(); f=os.environ["FROM"]; assert s.count(f)==1, f; open(sys.argv[2],"w").write(s.replace(f,os.environ["TO"]))' ../lid_opened.h "$O/lid_opened.h"
    if try > "$O/out" 2>&1; then echo "NOT NOTICED: $line"; exit 1; fi
    grep -q "Assertion\|ERROR: AddressSanitizer\|terminate called" "$O/out" || { echo "does not build: $line"; cat "$O/out"; exit 1; }
    n=$((n + 1))
done <<'M'
if (refused || !mac.byLid()) => if (!mac.byLid())
if (refused || !mac.byLid()) => if (refused)
if (mac.open(i) != 1) => if (mac.open(i) == 0)
if (mac.open(i) != 1) => if (mac.open(i) == -1)
if (mac.open(i) != 1) => if (mac.open(i) != 0)
i < n; i++ => i < 1 && i < n; i++
unsigned i = 0; i < n => unsigned i = 1; i < n
return refused = n != 0; => return n != 0;
return refused = n != 0; => return refused = true;
return refused = n != 0; => refused = n != 0; return false;
void slept() { refused = false; } => void slept() {}
M
echo "$n mistakes noticed"
