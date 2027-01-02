/* SPDX-License-Identifier: BSD-2-Clause */
#include "btv_up.h"

enum { TRIES = 3 };

static enum btv_up ready(struct btv_past *past)
{
	past->loads = past->fails = 0;
	return BTV_UP_READY;
}

/* once more from a reset, but not for ever: then the caller waits, and it is as if it were new */
static enum btv_up again(struct btv_past *past)
{
	if (++past->fails < TRIES)
		return BTV_UP_RESET;
	past->loads = past->fails = 0;
	return BTV_UP_FAILED;
}

/* what is left of an old search is read away: btv has to begin at the beginning of an event */
static enum btv_up settled(struct btfw *b, struct btv_past *past)
{
	return btfw_settle(b) < 0 ? again(past) : ready(past);
}

enum btv_up btv_bring_up(struct btfw *b, struct btv_past *past, const struct btfw_ops *ops, void *ctx,
    enum btfw_maker maker, uint16_t product, uint16_t release)
{
	btfw_init(b, ops, ctx, maker, product);
	b->release = release;
	switch (btfw_identify(b)) {
	case BTFW_RUNNING: return settled(b, past);
	case BTFW_REFUSED: return BTV_UP_NO_USE;
	case BTFW_FAILED: return again(past);
	case BTFW_NEEDS: break;
	}
	if (!b->nfiles)
		return again(past);                     /* wants something and cannot say what: loading nothing would count as a load */
	maker = b->maker;                               /* BTFW_ANY: the chip was asked */
	/* some are Bluetooth controllers without their firmware too, only older ones */
	bool bare = maker == BTFW_MEDIATEK || maker == BTFW_QUALCOMM || (maker == BTFW_INTEL && !b->reset_first);
	if (past->loads && !bare)
		return settled(b, past);                /* looks the same with it: loading again would go round for ever */
	if (past->loads + past->fails >= TRIES) {
		if (!bare)
			return settled(b, past);
		past->loads = past->fails = 0;
		return BTV_UP_FAILED;
	}
	if (!btfw_files_there(b))
		return BTV_UP_NO_FILES;
	int r = btfw_load(b);
	if (r == BTFW_WAIT)                             /* has its patch and says now which settings it wants: only those are in b->files */
		return BTV_UP_NO_FILES;
	if (r == BTFW_NOT_NEEDED)
		return settled(b, past);
	if (r)
		return again(past);
	if (maker == BTFW_MEDIATEK || b->stays)         /* a reset might switch it off again */
		return settled(b, past);
	past->loads++;
	return maker == BTFW_QUALCOMM ? BTV_UP_LEAVES : BTV_UP_RESET;
}
