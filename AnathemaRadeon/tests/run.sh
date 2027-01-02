#!/bin/bash
# Every test of this folder that runs on a Linux x86_64 host; CI runs this (.github/workflows/radeon.yml).
#   AnathemaRadeon/tests/run.sh SRC OUT     SRC: filled by fetch_sources.sh
# Needs clang and llvm-nm, llvm-objdump, llvm-objcopy, llvm-symbolizer on PATH. env CC, CXX, JOBS.
# Not run here: cez_mac.c against the built kext (the pretend chip's programs inside macOS; only its way out without a chip) and the QEMU device
# that uses cez.c and cez_cp.c (tests/cez/README.md).
set -euo pipefail
src=$(cd "${1:?usage: run.sh SRC OUT}" && pwd)
mkdir -p "${2:?usage: run.sh SRC OUT}"
out=$(cd "$2" && pwd)
T=$(cd "$(dirname "$0")" && pwd)
R=$(dirname "$T")
CC=${CC:-clang} CXX=${CXX:-clang++}
export JOBS=${JOBS:-$(nproc)} DRMKMOD=$src/drm-kmod FBSD_SYS=$src/freebsd-src/sys
export UBSAN_OPTIONS=print_stacktrace=1
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all -g"

# The earlier scanout suite runs before the pinned AMD headers are fetched.
echo "== desktop display register layouts"
(
  export CC CXX ASIC_REG="$DRMKMOD/drivers/gpu/drm/amd/include/asic_reg"
  bash "$T/run_desktop_regs.sh"
  bash "$T/run_xtx_guard.sh"
  bash "$T/run_mes_gate.sh"
  bash "$T/run_c8_lab.sh"
)

echo "== SDMA copies against the AMD writers"
python3 -IB "$T/xtx/compare_sdma.py"

echo "== pending jobs on close"
CC="$CC" bash "$T/run_close_scan.sh"

echo "== rules of single files"
cd "$T"
for t in screens_test gate_rules smu_rules; do
  $CC -Wall -Werror $SAN -pthread -I"$R" -o "$out/$t" $t.c
  "$out/$t"
done
for t in test_edp_aux test_radeon_bl; do
  $CXX -std=gnu++17 -Wall -Werror $SAN -o "$out/$t" $t.cpp
  "$out/$t"
done
sed -n '/^AnathemaRadeon::probe/,/^}/p' "$R/AnathemaRadeon.cpp" >"$out/probe.inc"
$CXX -std=gnu++17 -Wall -Werror $SAN -I"$out" -o "$out/probe_test" probe_test.cpp
"$out/probe_test"
sed -n '/^AnathemaRadeon::serializeProperties/,/^}/p' "$R/AnathemaRadeon.cpp" >"$out/serialize.inc"
$CXX -std=gnu++17 -Wall -Werror $SAN -I"$out" -o "$out/work_list_test" work_list_test.cpp
"$out/work_list_test"
$CC -Wall -Werror $SAN -I"$R/user" -pthread -o "$out/andrm_test" andrm_test.c "$R/user/andrm.c"
"$out/andrm_test"

echo "== the shaders that wipe the units, on a model of one unit"
if python3 -c "import numpy" 2>/dev/null && command -v llvm-mc >/dev/null; then python3 -I "$T/wipe_code.py"; else echo "NOT RUN: needs numpy and llvm-mc"; fi

echo "== host bridge waits and nested locks"
"$CC" -std=gnu17 -pthread -UNDEBUG "$T/xb_host_wait.c" "$R/xb/xb_host.c" -o "$out/xb_host_wait"
"$out/xb_host_wait"

echo "== the layer's self-tests"
python3 -I "$R/build.py" --host-test "$out/layer"

echo "== CPU frame copies with the SDMA 5.2 and 6.0 writers"
python3 -I "$R/build.py" --present-test "$out/chip"

echo "== amdgpu on the pretend Cezanne"
python3 -I "$R/build.py" --chip-test "$out/chip"

echo "== SMU 13.0.0 combo-table mailbox (CPU only)"
"$out/chip/pmfw"
"$out/chip/pmfw" command-failed

echo "== the same programs in a Mac without the chip"
bash "$T/cez/run_nochip.sh" "$DRMKMOD" "$out/nochip"

echo "== C8 training page offsets against linked TTM (synthetic, no firmware)"
"$out/chip/discovery" training-layout

echo "== rollback after DMA mapping failure"
"$out/chip/discovery" tt-rollback
"$out/chip/discovery" tt-pairs

echo "== P0 and amdgpu on the same discovery records"
"$out/chip/discovery" coherent-pages
for profile in apu dgpu; do
  "$out/chip/discovery" "$profile"
  for block in psp smu gfx; do
    "$out/chip/discovery" "$profile" "$block"
  done
done
"$out/chip/discovery" dgpu mes
"$out/chip/discovery" sdma-order
"$out/chip/discovery" sdma-idle
if [[ -n ${XTX_C8_DIR:-} ]]; then
  echo "== linked SDMA 6 startup and copies (CPU model only)"
  bash "$T/run_xtx_sdma_model.sh" "$out/chip/discovery" "$XTX_C8_DIR"
fi

echo "== SOC21 doorbell indices and NBIO 4.3 routing in RAM"
"$out/chip/nbio"

# one run of the program: log name, then settings and arguments
cez() {
  local n=$1
  shift
  if env XB_FIRMWARE_DIR="$src/linux-firmware" radeontrace=0 radeonapps=1 "$@" >"$out/$n.log" 2>&1; then
    echo "ok      $n"
  else
    echo "FAILED  $n"
    touch "$out/$n.failed"
  fi
}
ulimit -c 0
echo "== SDMA trap controls through startup and shutdown in RAM"
timeout -k 2s 30s "$out/chip/ih6" traps
echo "== IH6 and two pending SDMA fences in RAM"
# A broken deferred IB reclaim can wait for a fence that this test itself must signal.
timeout -k 2s 30s "$out/chip/ih6"
timeout -k 2s 30s "$out/chip/ih6" reverse

rm -f "$out"/*.failed
echo "== PSP 13.0.0 boot staging and KM failure cleanup in RAM"
for stage in kdb spl sys sos pre km alloc toc tmr status; do
  "$out/chip/psp-test" "$stage"
done

P=$out/chip/cez
runs=()
start() {
  while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n || true; done
  cez "$@" &
  runs+=("$1")
}
for s in discovery selftest; do start $s "$P" $s; done
start nofirmware env -u XB_FIRMWARE_DIR "$P" gmc
for t in prog spaces compute register stray again reggfx regcomp straygfx straycomp alias closed length endless stubborn stuck double killnext killcomp killboth toldgfx toldcomp toldlong toldfull queue lost exit exitlate exitlive exitpair outlate counts hog vmid reach regread leftover apart seen aparthung1 aparthung2 aparthung3 aparthung4 died price wiped flood maps scatter changes brim crowd mem refused kinds range; do
  start $t "$P" sdma $t
done
# the PC's sleep: the chip keeps its power, or loses it (off)
for t in sleep sleepbusy sleepdesk sleephung sleepwait sleepdoor sleeplost sleepgone sleepdeaf sleepnoirq offsleep offbusy offdesk offhung offwait offkept offgone offdeaf offnoirq offsmu offpsp offstuck offnopost; do start $t "$P" sdma $t; done
for t in sleeptwo offtwo; do for k in 0 1 2 3 4; do start $t$k CEZ_K=$k "$P" sdma $t; done; done
start killfine CEZ_FINE=1 "$P" sdma killnext
for k in 0 1 2 3 4 5; do start nonsense$k CEZ_K=$k "$P" sdma nonsense; done
start holderwake "$P" sdma holderwake
for t in wipeonce wipehang; do start $t "$P" sdma $t; done
start wipeshut CEZ_WIPESTUCK=1 "$P" sdma wipeshut
start wipecover CEZ_COVER=1 "$P" sdma wipeshut
start coverok CEZ_COVER=2 radeonwipetry=1 "$P" sdma prog
for i in 3 4 5; do start cover$i CEZ_COVER=$i "$P" sdma wipeshut; done
start wipetry radeonwipetry=1 "$P" sdma prog
for t in wipeonce wipehang; do start blind$t CEZ_BLIND=1 "$P" sdma $t; done	# must fail: below
for t in leftover apart aparthung1 aparthung2 aparthung3 aparthung4; do start nowipe$t CEZ_NOWIPE=1 "$P" sdma $t; done	# must fail: below
start nowalkreach CEZ_OPEN=1 "$P" sdma reach; start reusealias CEZ_REUSE=1 "$P" sdma alias	# must fail: below
start deskbeside CEZ_DESK=3 "$P" sdma apart; start deskalways CEZ_DESK=1000 "$P" sdma apart	# another program between a program's own two jobs; the second must fail: below
start brimbeside CEZ_DESK=1 "$P" sdma brim; start brimkept CEZ_DESK=200 "$P" sdma brim; start brimswap CEZ_DESK=1 CEZ_SWAP=1 "$P" sdma brim	# a desktop makes buffers meanwhile; the second and third must fail: below
start noreport radeonprivint=0 "$P" sdma reggfx
start barcelo CEZ_DEVICE=15e7 "$P" sdma prog; start biosother CEZ_DEVICE=15e7 CEZ_VFCT=1638 "$P" sdma prog	# the sister chip; its BIOS tables for another chip: must fail
for t in fuzz work; do start $t CEZ_SEED=1 CEZ_CALLS=2000 "$P" sdma $t; done
wait
start waits CEZ_SECS=10 "$P" sdma wait	# measures waiting times: alone
wait
# a harmless program opened beside one hostile program, four, and one with eight connections; and that the test sees it when a rule for it is off
for k in 3 4 7; do start newcomer$k CEZ_GUEST=1 CEZ_SECS=40 CEZ_CASE=$k "$P" sdma wait; done
wait
start noshown CEZ_GUEST=1 CEZ_NOSHOWN=1 CEZ_SECS=40 CEZ_CASE=3 "$P" sdma wait
# without its place of its own the newcomer is lucky in about two runs of five (12-29: 38, 39, 51, 68, 76 % still): one bad run of six is enough
start nothird CEZ_GUEST=1 CEZ_NOTHIRD=1 CEZ_SECS=40 CEZ_CASE=7 bash -c 'for i in 1 2 3 4 5 6; do "$0" sdma wait || exit 1; done' "$P"
start noline CEZ_GUEST=1 CEZ_NOLINE=1 CEZ_SECS=40 CEZ_CASE=4 "$P" sdma wait
wait
for n in noshown nothird noline; do
  if [ -e "$out/$n.failed" ] && grep -q "FAILED.*g\.d\.\|FAILED.*wait_for" "$out/$n.log"; then rm "$out/$n.failed"; echo "ok      $n fails, as it must"
  else echo "$n.log: this run must fail at the newcomer's bound" >>"$out/$n.log"; touch "$out/$n.failed"; fi
done
for n in blindwipeonce blindwipehang; do
  if [ -e "$out/$n.failed" ] && grep -q "FAILED.*xkpi_wipes\|FAILED.*lost\|FAILED.*sh_send" "$out/$n.log"; then rm "$out/$n.failed"; echo "ok      $n fails, as it must"
  else echo "$n.log: this run must fail" >>"$out/$n.log"; touch "$out/$n.failed"; fi
done
for n in nowipeleftover nowipeapart nowipeaparthung1 nowipeaparthung2 nowipeaparthung3 nowipeaparthung4; do
  if [ -e "$out/$n.failed" ] && grep -q "524288 of 524288 words are the other's marks\|still runs: .* found: vector registers 131072 of" "$out/$n.log"; then rm "$out/$n.failed"; echo "ok      $n fails, as it must"
  else echo "$n.log: this run must find the other program's marks" >>"$out/$n.log"; touch "$out/$n.failed"; fi
done
for n in "nowalkreach FAILED.*vm_faults" "reusealias FAILED.*hit == 0" "deskalways FAILED.*rest == UNITWORDS" "brimkept FAILED.*i < 100" "brimswap FAILED.*round for ever" "biosother Unable to locate a BIOS ROM"; do
  t=${n#* } n=${n%% *}
  if [ -e "$out/$n.failed" ] && grep -q "$t" "$out/$n.log"; then rm "$out/$n.failed"; echo "ok      $n fails, as it must"
  else echo "$n.log: this run must fail at '$t'" >>"$out/$n.log"; touch "$out/$n.failed"; fi
done
# the log tells work a closed program left behind (stopped on purpose) from a job that hung; amdgpu's own line calls both "timeout"
says() { # LOG with|without TEXT
  if grep -q "$3" "$out/$1.log"; then [ "$2" = with ]; else [ "$2" = without ]; fi || { echo "$1.log: expected $2 '$3'" >>"$out/$1.log"; touch "$out/$1.failed"; }
}
says discovery with "firmware: host directory configured"
says nofirmware with "firmware: 0 files embedded - stages that require firmware cannot complete"
says nofirmware without "could not load firmware image"
says wipehang with "THE WIPE OF THE SHADER UNITS HANGS"
says wipehang without "the program's connection is out"
says wipecover with "gate stays shut: the shader units can't be wiped"
says wipecover with "the wipe was in 0 of"
says coverok with "left 25600 of 25600 scalar registers, 522240 of 522240 vector registers, 131072 of 131072 shared words (2368 of 2368"
says coverok with "left 0 of 25600 scalar registers, 0 of 522240 vector registers, 0 of 131072 shared words (2368 of 2368"
says coverok with "gate open for programs"
says cover3 with "and 1, 0, 0 (2368) after it"
says cover4 with "and 0, 0, 1 (2368) after it"
says cover5 with "the wipe was in 7 of 8 shader units, and in 1 not"
for i in 3 4 5; do says cover$i with "gate stays shut: the shader units can't be wiped"; done
says wipeshut with "gate stays shut: the shader units can't be wiped"
says exit with "work left behind by process"
says exit without "a job that hung"
says endless with "takes more than 900 ms and others wait"	# another program's job is in line there
says register with "a job that hung, of process"		# nobody waits: five seconds
# 4000 refused mappings and almost 2000 refused connections, 64 lines of each kind at most
lines=$(grep -c "AnathemaRadeon: gate:" "$out/refused.log" || true)
[ "$lines" -le 150 ] || { echo "refused.log: $lines lines from the driver" >>"$out/refused.log"; touch "$out/refused.failed"; }
# eight threads fail the same way at the same time: each way is written down once
twice=$(grep -o "gate: ioctl .* failed: .*" "$out/kinds.log" | sort | uniq -d)
[ -z "$twice" ] || { echo "kinds.log: written down twice: $twice" >>"$out/kinds.log"; touch "$out/kinds.failed"; }
# amdgpu does with Barcelo what it does with Cezanne: the same firmware, guard, power messages and register counts, line by line
same() { sed -E 's/15e7|1638/ID/gI; s/Barcelo|Cezanne/CHIP/g; s/0x[0-9a-f]{9,}/ADDR/g' "$out/$1.log"; }
if ! grep -q 1002:15e7 "$out/barcelo.log" || ! diff <(same prog) <(same barcelo) >"$out/barcelo.diff"; then
  { echo "barcelo.log differs from prog.log by more than the chip's id and name:"; head -20 "$out/barcelo.diff"; } >>"$out/barcelo.log"; touch "$out/barcelo.failed"
fi
bad=0
for n in "${runs[@]}"; do
  [ -e "$out/$n.failed" ] || continue
  bad=1
  echo "---- $n"
  tail -30 "$out/$n.log"
done
[ $bad = 0 ] || exit 1
echo "all AnathemaRadeon host tests passed (${#runs[@]} runs on the pretend chip)"
