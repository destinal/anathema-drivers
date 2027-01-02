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

echo "== pictures in the chip's own memory: the rules, the glue, the engine's queue"
bash "$T/run_twin_table.sh"
bash "$T/run_twins.sh"
bash "$T/run_present.sh"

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
python3 -I "$R/build.py" --twin-mistakes "$out/chip"

echo "== SMU 13.0.0 combo-table mailbox (CPU only)"
"$out/chip/pmfw"
"$out/chip/pmfw" command-failed
"$out/chip/pmfw" board-refused
"$out/chip/pmfw" board-skip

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
one() {	# NAME TRY ...
  local n=$1 i=$2
  shift 2
  if env XB_FIRMWARE_DIR="$src/linux-firmware" radeontrace=0 radeonapps=1 "$@" >"$out/$n.log" 2>&1; then
    echo "ok      $n"
    return
  fi
  # The pretend chip got no processor while the driver waited by the clock (cez_host.c): says nothing, once more, alone. Without that line it counts.
  # Void three times is no result either: red at the end, also for a planted mistake that seems to be caught
  if grep -aq "^HOST STALL:" "$out/$n.log"; then
    echo "VOID    $n, try $i: $(grep -a -m1 "^HOST STALL:" "$out/$n.log")"
    if [ "$i" -lt 3 ]; then
      mv "$out/$n.log" "$out/$n.void$i.log"
      printf '%q ' "$@" >"$out/$n.again"
      return
    fi
    touch "$out/$n.voided"
  fi
  echo "FAILED  $n"
  touch "$out/$n.failed"
}
cez() { local n=$1; shift; one "$n" 1 "$@"; }
# waits for the runs started so far, then repeats the void ones one after another
settle() {
  local i f n
  wait
  for i in 2 3; do
    for f in "$out"/*.again; do
      [ -e "$f" ] || continue
      n=$(basename "$f" .again)
      eval "set -- $(cat "$f")"
      rm "$f"
      one "$n" $i "$@"
    done
  done
}
voided() { # RUN...: the ones void three times become red, whatever was said about them before
  local n
  for n in "$@"; do
    [ -e "$out/$n.voided" ] || continue
    echo "$n.log: void three times, the computer is too busy: no result" >>"$out/$n.log"
    echo "FAILED  $n: void three times, no result"
    touch "$out/$n.failed"
  done
}
ulimit -c 0
echo "== SDMA trap controls through startup and shutdown in RAM"
timeout -k 2s 30s "$out/chip/ih6" traps
echo "== IH6 and two pending SDMA fences in RAM"
# A broken deferred IB reclaim can wait for a fence that this test itself must signal.
timeout -k 2s 30s "$out/chip/ih6"
timeout -k 2s 30s "$out/chip/ih6" reverse

rm -f "$out"/*.failed "$out"/*.voided "$out"/*.again
# the rule itself: a run that is always void ends red, one that is void once and then fine doesn't
(
  out=$out/voidrule
  rm -rf "$out" && mkdir "$out"
  cez always bash -c 'echo "HOST STALL: made up"; echo "FAILED as expected"; exit 1'
  cez onlyonce bash -c '[ -e "$0" ] || { touch "$0"; echo "HOST STALL: made up"; exit 1; }' "$out/been"
  settle
  rm "$out/always.failed"	# as if its mistake had been caught
  voided always onlyonce
  [ -e "$out/always.failed" ] && [ ! -e "$out/onlyonce.failed" ] && [ -e "$out/always.void2.log" ]
) >"$out/voidrule.txt" 2>&1 || { cat "$out/voidrule.txt"; echo "the rule for void runs is broken"; exit 1; }
echo "== PSP 13.0.0 runtime policy in RAM, before the first buffer allocation"
for policy in unknown unknown-gecc no-boot zero-boot gecc two-stage disabled error unknown-boot replay; do
  "$out/chip/psp-policy" "$policy"
done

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
for t in prog spaces twinbuf twincopy twinlate compute register stray again reggfx regcomp straygfx straycomp alias closed length endless stubborn stuck double killnext killcomp killboth toldgfx toldcomp toldlong toldfull queue lost exit exitlate exitlive exitpair outlate behind counts hog vmid reach regread leftover apart seen aparthung1 aparthung2 aparthung3 aparthung4 died price wiped flood maps scatter changes brim crowd mem refused kinds range; do
  start $t "$P" sdma $t
done
# the PC's sleep: the chip keeps its power, or loses it (off)
for t in sleep sleepbusy sleepdesk sleephung sleepwait sleepdoor sleeplost sleepgone sleepdeaf sleepnoirq offsleep offbusy offdesk offhung offwait offkept offgone offdeaf offnoirq offsmu offpsp offstuck offnopost; do start $t "$P" sdma $t; done
for t in sleeptwin offtwin; do for k in 0 1; do start $t$k CEZ_TWINS=$k "$P" sdma $t; done; done	# the same sleeps without and with pictures in the chip's memory
for t in sleeptwo offtwo; do for k in 0 1 2 3 4; do start $t$k CEZ_K=$k "$P" sdma $t; done; done
start killfine CEZ_FINE=1 "$P" sdma killnext
start nottold "$out/chip/mistake-nottold" sdma killnext	# the job that hung is cut off and its program not told: must fail, below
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
# who owns a twin's memory, each rule taken away once (build.py, TWIN_MISTAKES): all must fail, below
for t in anyprogram anyconnection anybody pastend; do start $t "$out/chip/mistake-$t" sdma twinbuf; done
for t in ownwork wrongname; do start $t "$out/chip/mistake-$t" sdma behind; done	# must fail: below
start noreference "$out/chip/mistake-noreference" sdma twincopy; start nofence "$out/chip/mistake-nofence" sdma twinlate
start remembered CEZ_K=1 "$out/chip/mistake-remembered" sdma twincopy; start remembereddead CEZ_K=3 "$out/chip/mistake-remembered" sdma twincopy
start noreport radeonprivint=0 "$P" sdma reggfx
start barcelo CEZ_DEVICE=15e7 "$P" sdma prog; start biosother CEZ_DEVICE=15e7 CEZ_VFCT=1638 "$P" sdma prog	# the sister chip; its BIOS tables for another chip: must fail
for t in fuzz work; do start $t CEZ_SEED=1 CEZ_CALLS=2000 "$P" sdma $t; done
settle
start waits CEZ_SECS=10 "$P" sdma wait	# measures waiting times: alone
settle
start turn "$P" sdma turn; start turnnopause CEZ_NOPAUSE=1 "$P" sdma turn	# a program's next job after its long one; without the pause it must fail: below
settle
# a fourth hang without a pause costs the desktop too much: must fail, below. Red in 64 runs of 66 (cez_progs.c, t_wait): one bad run of three is enough
start fourfree CEZ_NEW=3 CEZ_CASE=1 CEZ_SECS=10 bash -c 'for i in 1 2 3; do "$0" sdma wait || exit 1; done' "$P"
settle
for k in 1 2; do start endless30s$k CEZ_CASE=$k "$P" sdma wait; done	# the two whose first ten seconds say little
# a new program after one, two others hung, or the same one twice: it goes at once. Every rule for it taken away once must fail: below
start innocent "$P" sdma innocent; start innocentsame CEZ_K=1 "$P" sdma innocent; start innocentquiet CEZ_K=2 "$P" sdma innocent
settle
start nofirst CEZ_NEW=0 "$P" sdma innocent; start nosecond CEZ_NEW=1 "$P" sdma innocent; start heldlate CEZ_NEW=3 "$P" sdma innocent
start neverheld CEZ_NEW=99 "$P" sdma innocent; start notknown CEZ_K=1 CEZ_NOKNOWN=1 "$P" sdma innocent
settle
# a harmless program opened beside one hostile program, four, and one with eight connections; and that the test sees it when a rule for it is off
for k in 3 4 7; do start newcomer$k CEZ_GUEST=1 CEZ_SECS=40 CEZ_CASE=$k "$P" sdma wait; done
settle
# the rules for newcomers that are held back: here from the first hang on (CEZ_NEW=0), or beside one hostile program none would be
for k in 3 7; do start heldback$k CEZ_GUEST=1 CEZ_NEW=0 CEZ_SECS=40 CEZ_CASE=$k "$P" sdma wait; done
start noshown CEZ_GUEST=1 CEZ_NEW=0 CEZ_NOSHOWN=1 CEZ_SECS=40 CEZ_CASE=3 "$P" sdma wait
start noline CEZ_GUEST=1 CEZ_NOLINE=1 CEZ_SECS=40 CEZ_CASE=4 "$P" sdma wait
settle
# who goes on and who waits, asked step by step instead of measured: each rule taken away once must fail at its own question, below.
# nothird only here: by the share of time stood still two runs of three with that mistake looked like the healthy driver (cez_progs.c, t_wait)
start newcomers "$P" sdma newcomers
start nothird CEZ_NOTHIRD=1 "$P" sdma newcomers; start asknoshown CEZ_NOSHOWN=1 "$P" sdma newcomers
start asknoline CEZ_NOLINE=1 "$P" sdma newcomers; start asknotback CEZ_NEW=99 "$P" sdma newcomers
settle
for n in noshown noline; do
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
for n in "nothird ^newcomers: second pause: the new program waits for a place" "asknoshown ^newcomers: second pause: the new program waits for the pause" \
    "asknoline FAILED.*== FOR_LINE" "asknotback FAILED.*FRESH, 0) == FOR_PAUSE" "nofirst FAILED.*after_hang.0. <= 1000" "nosecond FAILED.*after_hang.1. <= 1000" "fourfree FAILED.*d.still <=" "turnnopause FAILED.*after + ran >= 5" "nottold FAILED.*fine ? ran" "ownwork FAILED.*r == 0" "wrongname FAILED.*xkpi_cut_for == pb" "heldlate FAILED.*after_hang.HANGS - 1. >= 1500" "neverheld FAILED.*after_hang.HANGS - 1. >= 1500" "notknown FAILED.*hung_for.1. >= 3000" \
    "nowalkreach FAILED.*vm_faults" "reusealias FAILED.*hit == 0" "deskalways FAILED.*rest == UNITWORDS" "brimkept FAILED.*i < 100" "brimswap FAILED.*round for ever" "biosother Unable to locate a BIOS ROM" \
    "anyprogram FAILED.*FIND(2, VA(2)" "anyconnection FAILED.*FIND(0, VA(8)" "anybody FAILED.*== EPERM" "pastend FAILED.*VA(10), ROOM" "noreference fault at" "nofence FAILED.*n == 0" \
    "remembered FAILED.*tw_wrong(2" "remembereddead FAILED.*again) == ENOENT"; do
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
# amdgpu does with Barcelo what it does with Cezanne: the same firmware, guard, power messages and register counts, line by line.
# How many pictures the panel drew is how long the run took on the clock; none at all would still be a difference
same() { sed -E 's/15e7|1638/ID/gI; s/Barcelo|Cezanne/CHIP/g; s/0x[0-9a-f]{9,}/ADDR/g; /^panel: /s/ frames=[1-9][0-9]* / frames=SOME /' "$out/$1.log"; }
if ! grep -q 1002:15e7 "$out/barcelo.log" || ! diff <(same prog) <(same barcelo) >"$out/barcelo.diff"; then
  { echo "barcelo.log differs from prog.log by more than the chip's id and name:"; head -20 "$out/barcelo.diff"; } >>"$out/barcelo.log"; touch "$out/barcelo.failed"
fi
voided "${runs[@]}"
bad=0
for n in "${runs[@]}"; do
  [ -e "$out/$n.failed" ] || continue
  bad=1
  echo "---- $n"
  tail -30 "$out/$n.log"
done
[ $bad = 0 ] || exit 1
echo "all AnathemaRadeon host tests passed (${#runs[@]} runs on the pretend chip)"
