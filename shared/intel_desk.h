// intel_desk.h: what AnathemaHSW (the engine) and AnathemaFB (the screen) of one Intel graphics device tell each other about the
// desktop. Properties of the PCI device, and one call. SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
// Whose desktop is drawn on the chip without any boot argument: the HD 4600 of desktop processors and the HD 6000 (AnathemaBDW, seen in a
// MacBook Air 7,2), the only ones that ran. The other Haswells (0416, 041a, 0a16, 0d12) need anhsw=1 anhswclient=3 anfb=33; there's no driver
// for any other Broadwell. anfb=0 leaves the display to macOS's own driver, anhsw=0 the engine alone, anbdw3d=0 the HD 6000 with its display
static inline bool intelBroadwell(uint16_t device) { return device == 0x1626; }
static inline bool intelDeskDefault(uint16_t device) { return device == 0x0412 || intelBroadwell(device); }
// AnathemaHSW: true while it is open whether this start draws the desktop on the chip. WindowServer's open waits for it, and so does
// AnathemaAccel with any service of its own on this device (metal_policy.h). There from AnathemaHSW's probe on: every driver of a device
// is probed before one is started, so a framebuffer is never there without it
#define kIntelDeskWait "AnathemaIntelWait"
// AnathemaFB: WindowServer was let through before that was decided, and draws in software for this start
#define kIntelDeskLate "AnathemaIntelLate"
static const uint32_t kIntelDeskWaitMs = 30000;
// callPlatformFunction(kIntelDeskAsk, false, &IntelDesk, uint64_t *handed or null, ...) on AnathemaFB. *handed: pictures WindowServer gave the
// display pipe since the start, shown or not. Not in the struct, whose size an older one of the two kexts has; one that doesn't know it leaves it
#define kIntelDeskAsk "AnathemaIntelDesk2"
// (kIntelDeskMark, false, task, uint32_t *surface, uint64_t *number, start or null): that task's command buffer `number` starts drawing
// into the surface, or has ended (AnaBusyMarks.h). Only WindowServer's count
#define kIntelDeskMark "AnathemaIntelMark"
// On each AnathemaFB from its start on: the pid of the WindowServer that took its picture off the display pipe itself ("from accelerated"), as one
// does at a log out and at a shutdown, 0: none yet. One that crashes is gone without it. An AnathemaFB that hasn't the word at all is from another
// build and can't tell the two apart: kIntelEndUnknown, never "crashed"
#define kIntelDeskLeft "AnathemaServerLeft"
// the word after WindowServer `pid` said `says` (kIOWSAA_*: 1 accelerated, 2 from accelerated, 3 to accelerated). That of an earlier pid stays: the
// next WindowServer may be here before anyone asks
static inline uint32_t intelDeskLeft(uint32_t left, uint32_t says, int pid)
{
	if (says == 2) return (uint32_t)pid;
	return (says == 1 || says == 3) && left == (uint32_t)pid ? 0 : left;
}
// how WindowServer `pid` ended: one screen after the other, each with its word if it has one
enum IntelEnd { kIntelEndUnknown, kIntelEndItself, kIntelEndGone };
static inline IntelEnd intelDeskEnd(IntelEnd soFar, bool word, uint32_t left, int pid)
{
	if (!word || soFar == kIntelEndItself) return soFar;
	return left == (uint32_t)pid ? kIntelEndItself : kIntelEndGone;
}
struct IntelDesk {
	uint64_t serverAt;      // when WindowServer opened the framebuffer (mach time in ns), 0: it doesn't have it
	uint64_t frames;        // of the display pipe, shown since the start
	uint32_t pipe;          // the display pipe was asked for since then
	int pid;
	uint32_t dark;          // no monitor is there: WindowServer draws nothing then
};
