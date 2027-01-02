#!/bin/bash
# plants one fault after the other into what is Broadwell's in idisp: idisp_bdw_test must fail on each, with a reason
# PART=2/6 takes every sixth, from the second on: side by side, or on several machines
set -euo pipefail
cd "$(dirname "$0")"
T=$(mktemp -d); trap 'rm -r "${T:?}"' EXIT
n=0; missed=0; at=0; part=${PART:-1/1}
mine() { at=$((at + 1)); (( (at - 1) % ${part#*/} == ${part%/*} - 1 )); }
try() {        # FILE OLD NEW
	cp idisp.h idisp_fence.h idisp_int.h idisp_gen9.h idisp_edid.cpp idisp.cpp idisp_gen9.cpp idisp_panel.cpp idisp_bdw_test.cpp idisp_bdw_two_test.cpp fbmode.h "$T/"
	python3 -c 'import sys
p,a,b=sys.argv[1:]; s=open(p).read()
if s.count(a)<1: sys.exit("text not found: "+a)
open(p,"w").write(s.replace(a,b,1))' "$T/$1" "$2" "$3"
	if [[ -n ${ONLY:-} && $1 != "$ONLY" ]] || ! mine; then return 0; fi
	${CXX:-c++} -std=gnu++17 -O1 -I"$PWD" -I"$PWD/../shared" "$T/$JUDGE.cpp" "$T/idisp.cpp" "$T/idisp_edid.cpp" "$T/idisp_gen9.cpp" "$T/idisp_panel.cpp" -o "$T/t"
	n=$((n + 1))
	if out=$(timeout 60 "$T/t" 2>&1) || [[ $out != FAILED* ]]; then echo "NOT CAUGHT: $2 -> $3 ($out)"; missed=$((missed + 1)); else echo "caught: $(sed 's/^FAILED [^:]*:/line /' <<< "$out" | cut -c1-100)"; fi
}
# without a fault they pass, else the rest says nothing
${CXX:-c++} -std=gnu++17 -O1 idisp_bdw_two_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp idisp_panel.cpp -o "$T/t"
"$T/t"
JUDGE=idisp_bdw_test
${CXX:-c++} -std=gnu++17 -O1 idisp_bdw_test.cpp idisp.cpp idisp_edid.cpp idisp_gen9.cpp idisp_panel.cpp -o "$T/t"
"$T/t"
try idisp.cpp '{450000, 540000, 337500, 675000}' '{450000, 540000, 540000, 540000}'
try idisp.cpp 'fuse & (1u << 24) ? 450000 : kHz' 'false ? 450000 : kHz'
try idisp.cpp 'idChip(d)->bdw ? idBdwCdclk(lc, rd(d, FUSE_STRAP)) :' ''
try idisp.cpp 'if (idChip(d)->bdw && !d->lead) return false; ' ''
try idisp.cpp 'if (idChip(d)->bdw || !(d->gen' 'if (!(d->gen'
try idisp_int.h 'd->gen == kIDGen9 || idChip(d)->bdw;' 'd->gen == kIDGen9;'
try idisp_gen9.cpp 'want ? want | UNDERRUN : 0));
	for' 'want));
	for'
try idisp_gen9.cpp 'if (is != ~0u && is & UNDERRUN) o->dry++;' ''
try idisp_gen9.cpp 'if (m == ~0u) return false; ' ''
try idisp.cpp 'if (idChip(d)->bdw && t != 3 && !(rd(d, WELL_DRIVER) >> 30 & 1)) continue;' ''
# the panel's power, light and picture
try idisp_panel.cpp 'if (!waitSlow(d, LCPLL, 3u << 30 | 3u << 21, 1u << 30, 20000))' 'if (false)'
try idisp_panel.cpp 'rest(d, lo(d->panel.off) * 100);                           //' '//'
try idisp_panel.cpp '	pipeOff(d);
	const bool dark = powerOff(d);' '	const bool dark = powerOff(d);
	pipeOff(d);'
try idisp_panel.cpp 'if (!lightBit(d, false)) return false;
' '(void)lightBit(d, false);
'
try idisp_panel.cpp 'if (waitSlow(d, PP_STATUS, ON | PP_SEQUENCE, 0, most)) return true;' 'return true;'
try idisp_panel.cpp 'rest(d, cycleUs(p.divisor));' ''
try idisp_panel.cpp 'wr(d, PP_ON, p.on); wr(d, PP_OFF, p.off); wr(d, PP_DIVISOR, p.divisor);' ''
try idisp_panel.cpp 'if (rd(d, PP_STATUS) & (ON | PP_SEQUENCE) && !powerOff(d)) return false; ' ''
try idisp_panel.cpp 'if (!lost && powered(d)' 'if (powered(d)'
try idisp_panel.cpp 'ON | PP_SEQUENCE | PP_CYCLE | PP_STATE, 0, cycleUs' '0, 0, cycleUs'
try idisp_panel.cpp 'if (waitSlow(d, PP_STATUS, ON | PP_SEQUENCE | PP_STATE, ON | 8, hi(p.on) * 100 * 2 + 200000)) return true;' 'return true;'
try idisp_panel.cpp '	rest(d, lo(p.on) * 100);
' ''
try idisp_panel.cpp 'wr(d, PWM2, p.pwm2);' ''
try idisp_panel.cpp 'if (p.byCpu) { wr(d, CPU_DUTY' 'if (false) { wr(d, CPU_DUTY'
try idisp_panel.cpp 'if (hi(p->on) < 2 ||' 'if (false && hi(p->on) < 2 ||'
try idisp_panel.cpp 'if (!(p->control & PP_LIGHT)) return' 'if (false) return'
try idisp_panel.cpp 'if (rd(d, SRD_CTL) & ON) return' 'if (false) return'
try idisp_panel.cpp 'if (rd(d, IPS_CTL) & ON) return' 'if (false) return'
try idisp_panel.cpp 'else if (idChip(d)->pipes != 1)' 'else if (false)'
try idisp_panel.cpp '!same(now, d->fw)' 'false'
try idisp_panel.cpp '!panelAnswers(d, now, &scramble)' 'false'
try idisp_panel.cpp 'if (d->g9.offFails >= 2) return false;' ''
try idisp_panel.cpp 'if (v) auxDo(d, 8, 0x10A, &v, 1);' ''
try idisp_panel.cpp 'if (lost) s.planeCtl &= ~(1u << 30 | 1u << 24);' ''
try idisp_panel.cpp 'if (!last) return false; ' ''
try idisp_panel.cpp 'wr(d, CURSOR[i], p.cursor[i]);' ''
try idisp_panel.cpp 'for (int i = 0; i < 2; i++) {
		if (up(d, i))' 'for (int i = 0; i < 1; i++) {
		if (up(d, i))'
try idisp_panel.cpp '		powerOff(d);
	}
	d->on = false;' '	}
	d->on = false;'
try idisp_panel.cpp 'if (!dutyOf(p)) { p.pwm2' 'if (false) { p.pwm2'
try idisp_panel.cpp 'if (v == ~0u) return false;
		if ((v' 'if ((v'
try idisp.cpp 'if (isPanel(d)) return (rd(d, tp)' 'if (false) return (rd(d, tp)'
try idisp.cpp 'return (rd(d, tp) & 7u << 8) == TP_IDLE;' 'return true;'
try idisp.cpp 'for (int i = 0; i < 2 && isPanel(d) &&' 'for (int i = 0; i < 0 && isPanel(d) &&'
try idisp.cpp 'const bool ok = !d->g9.armed || panelPower(d, on);' 'const bool ok = panelPower(d, on);'
# a monitor beside the panel
JUDGE=idisp_bdw_two_test
try idisp.cpp 'if (idChip(d)->bdw) bdwSockets(d);' ''
try idisp.cpp '		bdwSockets(d);
' ''
try idisp.cpp 'else raw = idChip(d)->rawMHz;' ''
try idisp.cpp 'if (runs != ~0u) d->on = runs >> 30;' 'if (!(w >> 30 & 1)) d->on = false;'
try idisp.cpp 'if (idChip(d)->bdw) wr(d, WELL_DRIVER, ON);' 'if (false) ;'
try idisp.cpp 'if (idChip(d)->bdw && !was) bdwWellIrqs(d);' ''
try idisp.cpp 'if (othersOn(d)) lpOff(d);' ''
try idisp.cpp 'if (idChip(d)->bdw && !wellOn(d)) continue;' ''
JUDGE=idisp_bdw_test
# what a sleep or a slow panel shows
try idisp_panel.cpp '	pchAwake(d);  ' '	'
try idisp_panel.cpp 'i < 25 && rd' 'i < 1 && rd'
try idisp.cpp 'isPanel(d) ? d->panel.misc : 0' '0'
try idisp_panel.cpp 'p->misc = idChip(d)->bdw ? rd(d, PIPE_MISC) : 0;' ''
try idisp.cpp 'ON | s->bufCtl | ((uint32_t)kDPIndex[swing][pre] << 24)' 'ON | s->bufCtl | ((uint32_t)kDPIndex[isPanel(d) ? 3 : swing][pre] << 24)'
try idisp_panel.cpp 's.planeCtl &= ~(1u << 30 | 1u << 24);' 's.planeCtl &= ~(1u << 30 | 1u << 24 | TILED);'
try idisp_panel.cpp 'if (lost) s.planeCtl' 'if (lost) s.planeStride /= 2;
	if (lost) s.planeCtl'
try idisp_panel.cpp 'if (lost) s.planeCtl' 'if (lost) s.planeSurf += 4096;
	if (lost) s.planeCtl'
try idisp.cpp 'if (!(rd(d, VGA_CTL) & ON)) wr(d, VGA_CTL, ON);' ''
try idisp.cpp 'if (isDP(d)) dpcdWr(d, 0x600, 2);' ''
# what the light's frequency counts in
try idisp_panel.cpp 'if (idChip(d)->bdw) pwmStep(d);' ''
try idisp_panel.cpp 'p->pwmStep = step & PWM_STEP;' ''
try idisp_panel.cpp 'p->cpuDuty, step};' 'p->cpuDuty};'
try idisp_panel.cpp 'wr(d, PCH_CHICKEN1, (v & ~PWM_STEP) | want);' 'wr(d, PCH_CHICKEN1, want);'
try idisp_panel.cpp '(v & ~PWM_STEP) | want' 'v | want'
try idisp_panel.cpp 'if (v == ~0u || (v & PWM_STEP) == want) return;' 'if (v == ~0u || (v & PWM_STEP) == want || i) return;'
try idisp_panel.cpp '	rmw(d, PWM1, ON, 0);
	if (idChip(d)->bdw) pwmStep(d);' '	if (idChip(d)->bdw) pwmStep(d);
	rmw(d, PWM1, ON, 0);'
# the firmware's tiled picture and its fence
try idisp_fence.h 'if (ctl & 1 || arb & 1u << 13)' 'if (arb & 1u << 13)'
try idisp_fence.h 'if (ctl & 1 || arb & 1u << 13)' 'if (ctl & 1)'
try idisp_fence.h 'if (ctl == ~0u || arb == ~0u) return "the chip' 'if (false) return "the chip'
try idisp_fence.h 'if (tileOff) return' 'if (false) return'
try idisp_fence.h '!stride || stride % 512 ||' '!stride ||'
try idisp_fence.h '(rows + 7) & ~7u' 'rows'
try idisp_fence.h '!(lo & FENCE_VALID) || from > surf ||' 'from > surf ||'
try idisp_fence.h 'from > surf || ' ''
try idisp_fence.h '|| (uint64_t)(hi & ~0xfffu) + 4096 < surf + len) continue' ') continue'
try idisp_fence.h '(uint64_t)(hi & ~0xfffu) + 4096 < surf + len' '(uint64_t)(hi & ~0xfffu) + 8192 < surf + len'
try idisp_fence.h 'if (lo & FENCE_Y) {' 'if (false) {'
try idisp_fence.h 'if (((hi & 0xfff) + 1) * 128 != stride)' 'if (false)'
try idisp_fence.h 'if ((surf - from) % (stride * 8))' 'if (false)'
try idisp_fence.h 'if (fenceOver(io, surf, len, n)) return' 'if (false) return'
try idisp_fence.h 'if (lo == ~0u || hi == ~0u) return "the' 'if (false) return "the'
try idisp_fence.h 'f->all |= 1u << k' 'f->all |= 0'
try idisp_fence.h '!(lo & FENCE_VALID) || f.all >> n & 1' 'true'
try idisp_fence.h 'if (lo == ~0u) return false;
			if (mine' 'if (mine'
try idisp_fence.h 'if (i == 3) return false;' 'if (i == 1) return false;'
try idisp_fence.h 'io.wr(io.ctx, at, 0);                      //' '//'
try idisp_fence.h ' && fenceRd(io, n, true) == f.hi' ''
try idisp_panel.cpp 'if (!fenceBack(d->io, idChip(d)->fence)) LOG' 'if (false) LOG'
try idisp_panel.cpp '	idChip(d)->fence = f;
' ''
try idisp_panel.cpp ' || !(now.planeCtl & TILED) != !idChip(d)->fence.used' ''
try idisp_panel.cpp 'else if (fenceOver(d->io,' 'else if (false && fenceOver(d->io,'
# the table's entries, in the test of the whole hardware side
mkdir -p "$T/kit" "$T/top/fb"; cp -r ../shared "$T/top/shared"; cp ./*.cpp ./*.h "$T/top/fb/"
eval "$(sed -n '/^for f in IOKit/,/pexpert\.h"$/p' test.sh)"	# the same empty headers
hwBuild() { ${CXX:-c++} -std=gnu++17 -O1 -Wno-multichar -mno-red-zone "$T/top/fb/hw_test.cpp" -I"$T/kit" -o "$T/t"; }
hwBuild; "$T/t" 30
table() {      # OLD NEW [the header in shared/ that has it, not hw_intel.cpp]
	cp hw_intel.cpp "$T/top/fb/"; cp ../shared/*.h "$T/top/shared/"
	python3 -c 'import sys
p,a,b=sys.argv[1:]; s=open(p).read()
if s.count(a)<1: sys.exit("text not found: "+a)
open(p,"w").write(s.replace(a,b,1))' "$T/top/${3:+shared/}${3:-fb/hw_intel.cpp}" "$1" "$2"
	mine || return 0
	n=$((n + 1))
	hwBuild
	if out=$(timeout 60 "$T/t" 30 2>&1) || ! [[ $out =~ ^hw_test.cpp:[0-9]+:\  ]]; then echo "NOT CAUGHT: $1 -> $2 ($out)"; missed=$((missed + 1)); else echo "caught: ${out:0:100}"; fi
}
table 'if (h->kind == kFBIntelHSW && !h->bdw) {' 'if (h->kind == kFBIntelHSW) {'
table 'h->bdw ? pa | 1 : ' ''
table 'h->bdw ? pa | 1' 'h->bdw ? pa'
table 'page * 8 + 4, (uint32_t)(pte >> 32)' 'page * 8 + 4, 0'
table 'if (in && intelPanel(h)) panelPages(h);' ''
table 'return device == 0x1626;' 'return device == 0x1626 || device == 0x0412;' intel_desk.h
table '(tiled && !h->bdw)' 'tiled'
table '(tiled && !h->bdw)' 'false'
table '(tiled ? 0 : iRd(h, PLANE_LINOFF + po))' 'iRd(h, PLANE_LINOFF + po)'
table 'if (why) { FB_LOG("intel: %s (ctl' 'if (false) { FB_LOG("intel: %s (ctl'
table '} else if (h->bdw && idi::fenceOver(' '} else if (false && idi::fenceOver('
table 'in->d.fence.used ? idi::tiledBytes(h->stride, m.srcH) :' ''
table 'holesIn(h, h->surfOffset, in->fwBytes, &at)' 'holesIn(h, h->surfOffset, h->surfMax, &at)'
table 'h->surfOffset % 4096 + in->fwBytes + 4095) / 4096);' 'h->surfOffset % 4096 + h->surfMax + 4095) / 4096);'
table 'h->flags & kANFBScaled && !in->d.fence.used' 'h->flags & kANFBScaled'
# a first start: the panel stays lit
table 'if (!on && h->staysLit) return false;' ''
table 'if (!on && h->staysLit) return false;' 'if (h->staysLit) return false;'
# VT-d
table 'if (h->bdw && vtdOn(h)) return false;' ''
table 'if (h->pci->getProperty("iommu-parent")) {' 'if (false) {'
table 'if (lo == ~0u || !(lo & 1) || hi || lo >> 20 != 0xFED)' 'if (true)'
table '|| !(lo & 1) || hi' '|| hi'
table '!(lo & 1) || hi || lo' '!(lo & 1) || lo'
table ' || lo >> 20 != 0xFED' ''
table 'if (st == ~0u || !(st >> 31))' 'if (!(st >> 31))'
table 'if (st == ~0u || !(st >> 31))' 'if (st == ~0u || !(st >> 30))'
table 'if (st == ~0u || !(st >> 31))' 'if (true)'
table '(lo & ~4095u) + 0x1C' '(lo & ~4095u) + 0x18'
# a monitor beside the panel
table '	h->bdw = primary->bdw;
' ''
table 'if (in->lead == in && h->flags & kANFBModes) makeMore(h);' 'if (in->lead == in) makeMore(h);'
table 'if (in->lead == in && h->flags & kANFBModes) makeMore(h);' ''
table 'if (h->bdw && idi::fenceOver(' 'if (false && idi::fenceOver('
table 'if (I(h)->d.fence.used && !I(h)->setsModes) {' 'if (false) {'
table '? c0 | idi::TILED : c0 & ~idi::TILED;' '? c0 : c0 & ~idi::TILED;'
table 'iWr(h, PLANE_LINOFF + po, c1 & idi::TILED ? off : 0);' ''
table '(!(in->d.fence.used && !in->setsModes) && planeMoved(h, PLANE_LINOFF))' 'planeMoved(h, PLANE_LINOFF)'
table 'if (I(h)->d.fence.used) {' 'if (false) {'
table '	intelFenceBack(h);
' ''
echo "$n faults planted, $missed not caught"
exit $((missed != 0))
