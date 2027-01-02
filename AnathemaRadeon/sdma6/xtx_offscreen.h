/* SPDX-License-Identifier: MIT */
#ifndef ANA_XTX_OFFSCREEN_H
#define ANA_XTX_OFFSCREEN_H
#include "../scanout/xtx_guard.h"

/* Read-only observation. Require two independently captured samples. The caller
 * must separately establish device identity, reset epoch and desktop owner.
 * A pass is not permission to start the device or allocate VRAM. */
struct xtx_offscreen_sample {
	struct xtx_guard_state state;
	struct xtx_guard_memory memory;
	int valid;
	struct xtx_pipe_controls controls; /* snapshot only, even on a blanking refusal */
};

/* Distinguish stopped timing with blank status but no blank request.
 * This is still a refusal, even when the request queues report empty. */
static inline const char *xtx_control_issue(const struct xtx_pipe_controls *raw)
{
	const uint32_t drained = XTX_HUBP_NO_REQ | XTX_HUBP_IN_BLANK | XTX_HUBP_XRQ_EMPTY;
	unsigned missing = 0, quiet = 1;
	for (unsigned i = 0; i < XTX_PIPES; ++i) {
		uint32_t h = raw->hubp[i], t = raw->otg[i];
		if (t == UINT32_MAX || h == UINT32_MAX) return "display-unreadable";
		if (t & (XTX_OTG_CURRENT | 1)) return "display-active";
		if (h & (XTX_HUBP_RESET | XTX_HUBP_SEG_ERR | XTX_HUBP_TIMEOUT | XTX_HUBP_UNDERFLOW))
			return "display-fault";
		if (!(h & 1)) missing = 1;
		if ((h & drained) != drained) quiet = 0;
	}
	if (missing) return quiet ? "blank-status-only" : "display-active";
	if (!quiet) return "blank-not-drained";
	return 0;
}

static inline int xtx_offscreen_empty_plan(const struct xtx_guard_state *state,
                                           const struct xtx_guard_memory *mem)
{
	struct xtx_guard_plan plan;
	return xtx_guard_make_plan(state, mem, &plan) == XTX_GUARD_OK && !plan.boot_fb_here && !plan.lit &&
	       !plan.keep_bytes && !plan.training_overlap;
}

static inline const char *xtx_offscreen_issue(struct xtx_offscreen_sample *out,
                                              const struct xtx_guard_regs *io,
                                              const struct xtx_guard_memory *mem)
{
	const struct xtx_pipe_controls empty = {{0}, {0}};
	const char *issue;

	if (!out) return "invalid-sample";
	out->valid = 0;
	out->controls = empty;
	if (!mem || !mem->boot_fb_bytes) return "console-unknown";
	if (mem->bar0_bytes < mem->vram_bytes) return "short-aperture";
	if (xtx_guard_observe(io, &out->state, &out->controls) != XTX_GUARD_OK) return "display-unreadable";
	issue = xtx_control_issue(&out->controls);
	if (issue) return issue;
	if (!xtx_offscreen_empty_plan(&out->state, mem)) return "unsafe-memory";
	out->memory = *mem;
	out->valid = 1;
	return (0);
}

static inline int xtx_offscreen_capture(struct xtx_offscreen_sample *out, const struct xtx_guard_regs *io,
                                        const struct xtx_guard_memory *mem)
{
	return (xtx_offscreen_issue(out, io, mem) == 0);
}

/* Recheck stored data without reading registers. Neither the valid bit
 * nor a second identical record proves that these fields agree. */
static inline int xtx_offscreen_consistent(const struct xtx_offscreen_sample *s)
{
	if (!s || s->valid != 1 || !s->memory.boot_fb_bytes || s->memory.bar0_bytes < s->memory.vram_bytes ||
	    (s->state.fb_base | s->state.fb_top | s->state.fb_offset) > 0xffffffu ||
	    xtx_control_issue(&s->controls))
		return 0;
	for (unsigned n = 0; n < XTX_PIPES; ++n) {
		const struct xtx_guard_pipe *p = &s->state.pipe[n];
		if (p->blank != 1 || p->running || p->timing != ((s->controls.hubp[n] >> 4) & 15u)) return 0;
	}
	return xtx_offscreen_empty_plan(&s->state, &s->memory);
}

static inline int xtx_offscreen_stable(const struct xtx_offscreen_sample *a,
                                       const struct xtx_offscreen_sample *b)
{
	if (a == b || !xtx_offscreen_consistent(a) || !xtx_offscreen_consistent(b)) return 0;
	/* Two idle samples can disagree on TTU disable or other control
	 * bits outside the decoded route. Ignore stale surfaces as before. */
	for (unsigned n = 0; n < XTX_PIPES; ++n)
		if (a->controls.hubp[n] != b->controls.hubp[n] || a->controls.otg[n] != b->controls.otg[n] ||
		    a->state.pipe[n].timing != b->state.pipe[n].timing)
			return 0;
	return (a->memory.bar0 == b->memory.bar0 && a->memory.bar0_bytes == b->memory.bar0_bytes &&
	        a->memory.vram_bytes == b->memory.vram_bytes && a->memory.boot_fb == b->memory.boot_fb &&
	        a->memory.boot_fb_bytes == b->memory.boot_fb_bytes && xtx_guard_same(&a->state, &b->state));
}
#endif
