// SPDX-License-Identifier: MIT
// A laptop's own panel (eDP) on Broadwell: off and on again, with its power sequencer and its light.
//
// Registers and order: Intel's Broadwell PRM vol. 2c and 12, and the MIT licensed i915 files as OpenBSD ships them (f775298:
// intel_pps.c, intel_pps_regs.h, intel_backlight.c, intel_ddi.c). Copyright © 2006-2024 Intel Corporation; the licence is the one
// at the top of idisp.cpp.
//
// The rules here:
//  - no number of the panel is typed in. Its waiting times, link, voltage tables, timing and the light's frequency are what the
//    firmware left in the registers. Where one is missing the panel isn't switched at all, and the log says which (idPanelArm)
//  - the panel is asked over AUX before its picture goes: a link that couldn't be trained again isn't given up
//  - power goes up and down only as a whole. If the picture doesn't come, the panel is switched off in order, then tried again
#include "idisp_int.h"
#include "idisp_fence.h"
using namespace idi;

namespace {

const uint32_t PP_STATUS = 0xC7200, PP_CONTROL = 0xC7204, PP_ON = 0xC7208, PP_OFF = 0xC720C, PP_DIVISOR = 0xC7210;
const uint32_t PP_CYCLE = 1u << 27, PP_SEQUENCE = 3u << 28, PP_STATE = 0xf;                      // STATUS; bit 31: power is on
const uint32_t PP_POWER = 1, PP_RESET = 2, PP_LIGHT = 4, PP_VDD = 8;                             // CONTROL
const uint32_t CPU_PWM = 0x48250, CPU_DUTY = 0x48254, PWM1 = 0xC8250, PWM2 = 0xC8254, PWM_OVERRIDE = 1u << 30;
const uint32_t PCH_CHICKEN1 = 0xC2004, PWM_STEP = 1u << 5;                                      // what PWM2 counts in: 16 or 128 clocks of 24 MHz
const uint32_t PIPE_MISC = 0x70030, SRD_CTL = 0x6F800, IPS_CTL = 0x43408, HTOTAL = 0x6F000, CONF = 0x7F008, WELL = 0x45404, LCPLL = 0x130040;
const uint32_t CURSOR[3] = {0x70088, 0x70080, 0x70084};                                         // position, control, base: that one arms the others

uint32_t hi(uint32_t v) { return v >> 16 & 0x1fff; }
uint32_t lo(uint32_t v) { return v & 0x1fff; }
// the sequencer counts in 100 us, the power cycle in 100 ms and one more than it waits
uint32_t cycleUs(uint32_t divisor) { return ((divisor & 0x1f) - 1) * 100000; }

// up to half a second: in steps that let others run. All ones is a chip that is gone, and ends it
bool waitSlow(const IDisp *d, uint32_t reg, uint32_t mask, uint32_t val, uint32_t us)
{
	for (uint32_t t = 0;; t += 2000) {
		const uint32_t v = rd(d, reg);
		if (v == ~0u) return false;
		if ((v & mask) == val) return true;
		if (t >= us) return false;
		usleep_(d, 2000);
	}
}

void rest(const IDisp *d, uint32_t us) { if (us) usleep_(d, us < 2000 ? 2000 : us); }

bool powered(const IDisp *d)
{
	const uint32_t v = rd(d, PP_STATUS);
	return v != ~0u && (v & (ON | PP_SEQUENCE | PP_STATE)) == (ON | 8);
}

// what makes this state one that can't be brought back, or nullptr
const char *odd(const IDState &s)
{
	const uint32_t all[] = {s.htotal, s.hblank, s.hsync, s.vtotal, s.vblank, s.vsync, s.pipesrc, s.funcCtl, s.dataM, s.dataN, s.linkM, s.linkN, s.planeStride, s.planeCtl};
	for (uint32_t v : all) if (!v || v == ~0u) return "its timing isn't all there";
	if (!s.rateKHz || !s.lanes || s.lanes == 3 || !s.pclkKHz) return "its link isn't known";
	if (!s.trans[0] || s.trans[0] == ~0u) return "its voltage table is empty";
	if (!(s.planeCtl & ON)) return "its picture is off";
	return nullptr;
}

// the timing and the link
bool same(const IDState &a, const IDState &b)
{
	return a.htotal == b.htotal && a.hblank == b.hblank && a.hsync == b.hsync && a.vtotal == b.vtotal && a.vblank == b.vblank && a.vsync == b.vsync &&
	       a.pipesrc == b.pipesrc && a.funcCtl == b.funcCtl && a.rateKHz == b.rateKHz && a.lanes == b.lanes && a.dataM == b.dataM && a.dataN == b.dataN &&
	       a.linkM == b.linkM && a.linkN == b.linkN;
}

const char *readPanel(IDisp *d, IDPanel *p)
{
	const uint32_t st = rd(d, PP_STATUS);
	p->control = rd(d, PP_CONTROL); p->on = rd(d, PP_ON); p->off = rd(d, PP_OFF); p->divisor = rd(d, PP_DIVISOR);
	p->pwm1 = rd(d, PWM1); p->pwm2 = rd(d, PWM2); p->cpuPwm = rd(d, CPU_PWM); p->cpuDuty = rd(d, CPU_DUTY);
	const uint32_t step = idChip(d)->bdw ? rd(d, PCH_CHICKEN1) : 0;
	const uint32_t all[] = {st, p->control, p->on, p->off, p->divisor, p->pwm1, p->pwm2, p->cpuPwm, p->cpuDuty, step};
	for (uint32_t v : all) if (v == ~0u) return "its registers don't answer";
	if ((st & (ON | PP_SEQUENCE | PP_STATE)) != (ON | 8) || !(p->control & PP_POWER)) return "its power sequencer isn't in use";
	// 0 or 1 (100 us) is what drivers write that wait by themselves: then the real time isn't known here
	if (hi(p->on) < 2 || lo(p->on) < 2 || hi(p->off) < 2 || lo(p->off) < 2 || (p->divisor & 0x1f) < 2 || !(p->divisor >> 8)) return "its waiting times aren't in the registers";
	if (!(p->control & PP_LIGHT)) return "its light isn't on";
	if (!(p->pwm1 & ON) || !(p->pwm2 >> 16)) return "its light's frequency isn't in the registers";
	p->pwmStep = step & PWM_STEP;
	p->misc = idChip(d)->bdw ? rd(d, PIPE_MISC) : 0;
	p->byCpu = !(p->pwm1 & PWM_OVERRIDE);
	if (p->byCpu && !(p->cpuPwm & ON)) return "its light's frequency isn't in the registers";
	if (rd(d, SRD_CTL) & ON) return "it refreshes itself";
	if (rd(d, IPS_CTL) & ON) return "the pipe's power saving (IPS) is on";
	return nullptr;
}

uint32_t dutyOf(const IDPanel &p) { return (p.byCpu ? p.cpuDuty : p.pwm2) & 0xffff; }

bool lightBit(IDisp *d, bool on)          // read back: one write may be lost, and nothing else may follow behind that
{
	for (int i = 0; i < 3; i++) {
		const uint32_t c = rd(d, PP_CONTROL);
		if (c == ~0u) return false;
		if (!(c & PP_LIGHT) == !on) return true;
		wr(d, PP_CONTROL, (c & 0xffff & ~PP_LIGHT) | (on ? PP_LIGHT : 0));
		post(d, PP_CONTROL);
	}
	return !(rd(d, PP_CONTROL) & PP_LIGHT) == !on;
}

bool lightOff(IDisp *d)
{
	if (!lightBit(d, false)) return false;
	rest(d, lo(d->panel.off) * 100);                           // the panel wants its picture this much longer than the light
	if (d->panel.byCpu) rmw(d, CPU_PWM, ON, 0);
	rmw(d, PWM1, ON, 0);
	return true;
}

// a sleep loses the step, and the light would flicker or stay dark at a frequency eight times off. Only its own bit: the others aren't ours
void pwmStep(IDisp *d)
{
	const uint32_t want = d->panel.pwmStep ? PWM_STEP : 0;
	for (int i = 0; i < 3; i++) {
		const uint32_t v = rd(d, PCH_CHICKEN1);
		if (v == ~0u || (v & PWM_STEP) == want) return;
		wr(d, PCH_CHICKEN1, (v & ~PWM_STEP) | want);
		post(d, PCH_CHICKEN1);
	}
	if ((rd(d, PCH_CHICKEN1) & PWM_STEP) != want) LOG(d, "panel: the light's step doesn't hold (%08x)", rd(d, PCH_CHICKEN1));
}

bool lightOn(IDisp *d)
{
	const IDPanel &p = d->panel;
	rmw(d, PWM1, ON, 0);
	if (idChip(d)->bdw) pwmStep(d);
	wr(d, PWM2, p.pwm2);
	if (p.byCpu) { wr(d, CPU_DUTY, p.cpuDuty); wr(d, CPU_PWM, p.cpuPwm); }
	wr(d, PWM1, p.pwm1 & ~ON);
	post(d, PWM1);
	wr(d, PWM1, p.pwm1);
	post(d, PWM1);
	rest(d, lo(p.on) * 100);
	return lightBit(d, true) && rd(d, PWM1) & ON && rd(d, PWM2) == p.pwm2;
}

// Everything the sequencer drives, in one write: the chip does the steps and their times. true: the panel has no power
bool powerOff(IDisp *d)
{
	const uint32_t most = (hi(d->panel.off) + lo(d->panel.off)) * 100 * 2 + 100000;
	for (int i = 0; i < 3; i++) {
		const uint32_t c = rd(d, PP_CONTROL);
		if (c == ~0u) return false;
		wr(d, PP_CONTROL, c & 0xffff & ~(PP_POWER | PP_RESET | PP_LIGHT | PP_VDD));
		post(d, PP_CONTROL);
		if (waitSlow(d, PP_STATUS, ON | PP_SEQUENCE, 0, most)) return true;
	}
	LOG(d, "panel: its power doesn't go off (%08x, %08x)", rd(d, PP_STATUS), rd(d, PP_CONTROL));
	return false;
}

bool powerOn(IDisp *d)
{
	const IDPanel &p = d->panel;
	// a sleep takes the times with it. How long the panel has been without power nobody knows then: all of its pause again
	const bool lost = rd(d, PP_ON) != p.on || rd(d, PP_OFF) != p.off || rd(d, PP_DIVISOR) != p.divisor;
	if (!lost && powered(d) && rd(d, PP_CONTROL) & PP_POWER) return true;
	if (lost) {
		if (rd(d, PP_STATUS) & (ON | PP_SEQUENCE) && !powerOff(d)) return false;     // the times don't change under a running sequence
		wr(d, PP_ON, p.on); wr(d, PP_OFF, p.off); wr(d, PP_DIVISOR, p.divisor);
		if (rd(d, PP_ON) != p.on || rd(d, PP_OFF) != p.off || rd(d, PP_DIVISOR) != p.divisor) { LOG(d, "panel: the sequencer doesn't take its times"); return false; }
		rest(d, cycleUs(p.divisor));
	}
	if (!waitSlow(d, PP_STATUS, ON | PP_SEQUENCE | PP_CYCLE | PP_STATE, 0, cycleUs(p.divisor) * 2 + 200000)) {
		LOG(d, "panel: the pause between off and on doesn't end (%08x)", rd(d, PP_STATUS));
		return false;
	}
	wr(d, PP_CONTROL, (rd(d, PP_CONTROL) & 0xffff & ~(PP_LIGHT | PP_VDD)) | PP_POWER | PP_RESET);
	post(d, PP_CONTROL);
	if (waitSlow(d, PP_STATUS, ON | PP_SEQUENCE | PP_STATE, ON | 8, hi(p.on) * 100 * 2 + 200000)) return true;
	LOG(d, "panel: its power doesn't come on (%08x, %08x)", rd(d, PP_STATUS), rd(d, PP_CONTROL));
	return false;
}

bool running(IDisp *d)
{
	return !d->dead && idClockOn(d) && rd(d, CONF) >> 30 == 3 && rd(d, HTOTAL) == d->cur.htotal && powered(d);
}

// the link as the firmware trained it, by the panel's own word
bool panelAnswers(IDisp *d, const IDState &s, uint8_t *scramble)
{
	uint8_t link[2], cap[16];
	if (!auxDo(d, 9, 0, cap, 16) || !auxDo(d, 9, 0x100, link, 2) || !auxDo(d, 9, 0x10A, scramble, 1)) return false;
	if (link[0] * 27000u != s.rateKHz || (link[1] & 0x1f) != s.lanes) return false;
	for (int i = 0; i < 16; i++) d->sink.dpcd[i] = cap[i];
	return true;
}

bool off(IDisp *d)
{
	if (d->g9.offFails >= 2) return false;
	const char *why = nullptr;
	IDState now;
	IDPanel p = {};
	uint8_t scramble = 0;
	if (!idClockOn(d)) why = "its clock is off";
	else if (!(why = readPanel(d, &p))) {
		readBack(d, &now);
		if (!(why = odd(now)) && (!same(now, d->fw) || !(now.planeCtl & TILED) != !idChip(d)->fence.used)) why = "somebody else has set it";
		else if (!why && !panelAnswers(d, now, &scramble)) why = "it doesn't confirm its link";
	}
	if (why) { d->g9.offFails++; LOG(d, "panel: %s: it stays on", why); return false; }
	if (!dutyOf(p)) { p.pwm2 = d->panel.pwm2; p.cpuDuty = d->panel.cpuDuty; }        // dark already: not what it comes back with
	p.scramble = scramble;
	p.well = rd(d, WELL) & ON;
	for (int i = 0; i < 3; i++) p.cursor[i] = rd(d, CURSOR[i]);
	d->panel = p;
	// beside another output the low power watermarks are off, and are the panel's again once it is alone
	if (othersOn(d)) for (int i = 0; i < 3; i++) { now.wmLP[i] = d->cur.wmLP[i]; now.wmSpr[i] = d->cur.wmSpr[i]; }
	d->cur = now;
	if (!lightOff(d)) { d->g9.offFails++; LOG(d, "panel: its light doesn't go off: it stays on"); return false; }
	pipeOff(d);
	const bool dark = powerOff(d);
	d->on = d->dead = false;                                   // on() looks at the clock itself
	if (dark) d->g9.offFails = 0;
	d->g9.onFails = 0;
	return dark;
}

bool up(IDisp *d, bool last)
{
	const IDPanel &p = d->panel;
	if (!waitSlow(d, LCPLL, 3u << 30 | 3u << 21, 1u << 30, 20000)) { LOG(d, "panel: no display clock (%08x)", rd(d, LCPLL)); return false; }
	d->dead = false;
	readClock(d);
	if (d->cur.pclkKHz > idChip(d)->cdclkKHz / 100 * 95) { LOG(d, "panel: the display clock is too slow (%u kHz)", idChip(d)->cdclkKHz); return false; }
	const bool lost = rd(d, PP_ON) != p.on;                    // asked here: the pipe's own registers have no clock yet
	// after a sleep the firmware may have lit something itself
	if (rd(d, CONF) >> 30 && idClockOn(d)) {
		if (!lightOff(d)) return false;
		d->on = true;
		pipeOff(d);
	}
	pchAwake(d);                                                // before the panel's power and AUX (PRM vol. 2c, PP_CONTROL); a sleep loses it
	if (!powerOn(d)) return false;
	uint8_t v = p.scramble;
	// the sequencer's power up time is what the firmware wrote there, not when this panel listens: eDP allows it 200 ms
	bool heard = false;
	for (int i = 0; !(heard = auxDo(d, 9, 0, d->sink.dpcd, 16)) && i < 25 && rd(d, LCPLL) != ~0u; i++) rest(d, 10000);
	if (!heard) { LOG(d, "panel: it doesn't answer"); return false; }
	if (v) auxDo(d, 8, 0x10A, &v, 1);
	IDState s = d->cur;
	// a sleep has emptied the tables for colour the firmware's picture went through: straight through then
	if (lost) s.planeCtl &= ~(1u << 30 | 1u << 24);
	if (!pipeOn(d, &s)) return false;
	IDState is;
	readBack(d, &is);
	if (!same(is, s) || is.planeCtl != s.planeCtl || is.planeStride != s.planeStride || is.planeSurf != s.planeSurf || is.pfCtl != s.pfCtl || is.pfSize != s.pfSize ||
	    is.conf != s.conf || (is.dpTpCtl & 7u << 8) != 3u << 8) {
		LOG(d, "panel: the chip doesn't hold what was set (%08x %08x %08x)", is.funcCtl, is.planeCtl, is.conf);
		if (!last) return false;                           // twice the same is a register that reads otherwise, no lost write: a picture counts more
	}
	for (int i = 0; i < 3; i++) wr(d, CURSOR[i], p.cursor[i]);
	return lightOn(d);
}

bool on(IDisp *d)
{
	if (rd(d, LCPLL) == ~0u) return false;
	// also under a running pipe: whoever is told yes draws
	if (!fenceBack(d->io, idChip(d)->fence)) LOG(d, "panel: the picture's fence doesn't hold");
	if (d->on && running(d)) return true;
	for (int i = 0; i < 2; i++) {
		if (up(d, i)) { d->on = true; d->g9.onFails = 0; return true; }
		if (rd(d, LCPLL) == ~0u) break;
		// back down as a whole: no light, no pipe, no power
		if (lightBit(d, false)) rest(d, lo(d->panel.off) * 100);
		if (idClockOn(d) && rd(d, CONF) >> 30) { d->on = true; pipeOff(d); }
		powerOff(d);
	}
	d->on = false;
	if (d->g9.onFails < 255) d->g9.onFails++;
	LOG(d, "panel: the picture doesn't come (try %u)", d->g9.onFails);
	return false;
}

} // namespace

bool idPanelArm(IDisp *d)
{
	d->g9.armed = false;
	if (!isPanel(d)) return false;
	const char *why = nullptr;
	IDPanel p = {};
	IDFence f = {};
	if (d->ddi || d->pipe) why = "it isn't on pipe A";
	else if (d->link != kIDDP) why = "its link isn't known";
	else if (idChip(d)->pipes != 1) why = "another pipe runs beside it";
	else if (!idChip(d)->cdclkKHz || !idClockOn(d)) why = "its clock isn't known";
	else if (!(why = odd(d->fw)) && !(why = readPanel(d, &p)) && !dutyOf(p)) why = "it is lit without this chip's light control";
	const uint32_t surf = d->fw.planeSurf & ~0xfffu, rows = (d->fw.pipesrc & 0x1fff) + 1;
	if (why) {}
	else if (d->fw.planeCtl & TILED) why = fenceFor(d->io, surf, d->fw.planeStride, d->fw.planeOff, rows, &f);
	else if (fenceOver(d->io, (uint64_t)surf + d->fw.planeLinOff, (uint64_t)d->fw.planeStride * rows)) why = "a fence lies over its linear picture";
	if (why) { LOG(d, "panel: %s: it isn't switched off", why); return false; }
	d->panel = p;
	idChip(d)->fence = f;
	d->cur = d->fw;
	LOG(d, "panel: power up %u, light on %u, light off %u, power down %u (100 us), pause %u ms, light 1:%u", hi(p.on), lo(p.on), lo(p.off), hi(p.off),
	    cycleUs(p.divisor) / 1000, p.pwm2 >> 16);
	return d->g9.armed = true;
}

// as up() and on() take such a picture down
bool idi::panelRest(IDisp *d)
{
	if (!lightOff(d)) return false;
	d->on = true;
	pipeOff(d);
	d->on = false;
	return powerOff(d);
}

bool idi::panelPower(IDisp *d, bool want) { return want ? on(d) : !d->on || off(d); }
