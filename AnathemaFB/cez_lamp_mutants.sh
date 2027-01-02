#!/bin/bash
# Mistakes planted in hw_amd.cpp: cez_lamp_test.cpp must turn red for each. RUN= a command that builds and runs it, with PERKB=0 and =118000: RUN SRC OUT. OUT= where to work
set -u
D=$(cd "$(dirname "$0")" && pwd); bad=0
m() {	# NAME FROM TO
	local w=$OUT/$1; mkdir -p "$w/AnathemaFB"; cp "$D"/*.cpp "$D"/*.h "$w/AnathemaFB/"; ln -sfn "$D/../shared" "$w/shared"
	F=$2 T=$3 perl -0pi -e '$n = s/\Q$ENV{F}\E/$ENV{T}/g; END { exit($n ? 0 : 3) }' "$w/AnathemaFB/hw_amd.cpp" || { echo "$1: the place is not there"; return 1; }
	$RUN "$w/AnathemaFB" "$w/o" > "$w/run.txt" 2>&1
	local rc=$? last; last=$(grep 'wakes:' "$w/run.txt")
	[ -n "$last" ] && [ $rc != 0 ] && echo "$1: noticed: $last" || { echo "$1: NOT NOTICED (rc $rc) $last"; return 1; }
}
pids=()
m nopaint 'if (!h->textOnly) blackHome(h, end);' '' & pids+=($!)
m nosteps 'paintOn(h, p.home, &a->homeDone, kStepNS);' '' & pids+=($!)
m nohold 'a->holdNS = nowNS() + kFirstFrameNS;' 'a->holdNS = nowNS();' & pids+=($!)
m nolimit 'if (now < a->holdNS) return;' 'return;' & pids+=($!)
m oldframe 'a->p.newest = a->p.home;                // not a frame' '// not a frame' & pids+=($!)
m putback 'other = other || (v != a->before[i] && (v & 0xffffff));' 'other = other || (v & 0xffffff);' & pids+=($!)
wait "${pids[@]}"
m putbackshown '!changed(h) && !homeBlack(h)) {
				if' 'false) {
				if' & pids+=($!)
m wakepaint 'else if ((a->slept || (a->endNS && a->p.d.fwLamp != ~0u)) && adState' 'else if (false && adState' & pids+=($!)
m firmwarelight 'adLamp(&a->p.d, false);
		a->p.off = false;' 'a->p.off = true;' & pids+=($!)
m lidforgot 'if (!on) a->hold = false;' '' & pids+=($!)
m deaf 'a->fresh = true;' '' & pids+=($!)
m early 'if (a->p.going && !a->p.stuck) return;          // the chip' '// the chip' & pids+=($!)
m shortsleep 'kSleepPaintNS = 2000000000;' 'kSleepPaintNS = 200000000;' & pids+=($!)
m sleepforever 'while (*done < h->surfMax && nowNS() < end) {' 'while (*done < h->surfMax) { end = ~0ull;' & pids+=($!)
m longanswers 'homeThere(h) && nowNS() < end; i++, a->known = i)' 'homeThere(h); i++, a->known = i)' & pids+=($!)
m goneunseen 'if (adGone(&A(h)->p.d)) return false;' '' & pids+=($!)
m goneasked 'if (a->stopped || adGone(&a->p.d)) return;' 'if (a->stopped) return;' & pids+=($!)
m guessed 'i < a->known; i++' 'i < kSpots; i++' & pids+=($!)
for p in "${pids[@]}"; do wait "$p" || bad=1; done
exit $bad
