/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * btv_up: from "a real adapter is plugged in" to "btv_chip_ready() may be called". Around btfw_*.c of AnathemaBTFirmware, which
 * know the chips; here is only what to do next. It waits (up to 20 s), so: a thread of its own, no lock held, not under btv's lock.
 */
#ifndef ANX_BTV_UP_H
#define ANX_BTV_UP_H
#include "btfw.h"

#ifdef __cplusplus
extern "C" {
#endif

enum btv_up {
	BTV_UP_READY,           /* a standard controller now: btv_chip_ready() */
	BTV_UP_RESET,           /* reset it on the bus, then call again */
	BTV_UP_LEAVES,          /* it goes from the bus by itself and comes back; not after 3 s: reset it. Then call again */
	BTV_UP_NO_FILES,        /* call again when btfw_files_there(b). No reset between: the chip may have a part of them */
	BTV_UP_NO_USE,          /* nobody has firmware for it, and it is of no use without: leave it alone until it is plugged in again */
	BTV_UP_FAILED,          /* no answer, or does not take its firmware: call again later, more and more rarely, with a reset before */
};

/* of one adapter in one place; all 0 when it is plugged in, kept over its resets and over its leaving after BTV_UP_LEAVES */
struct btv_past { uint8_t loads, fails; };

/* b: room for it, nothing in it matters between two calls but b->files for BTV_UP_NO_FILES. release: bcdDevice */
enum btv_up btv_bring_up(struct btfw *b, struct btv_past *past, const struct btfw_ops *ops, void *ctx,
    enum btfw_maker maker, uint16_t product, uint16_t release);

#ifdef __cplusplus
}
#endif
#endif
