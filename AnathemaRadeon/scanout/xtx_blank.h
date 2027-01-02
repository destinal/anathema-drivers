/* SPDX-License-Identifier: MIT */
#ifndef ANA_XTX_BLANK_H
#define ANA_XTX_BLANK_H
#include "xtx_offscreen.h"

/* Diagnostic contract for a future supervised transition. No register writer,
 * address list, clock policy, or DMA permission. Caller must obtain ownership
 * and epoch evidence independently of the display register samples. */
struct xtx_blank_snapshot {
	struct xtx_pipe_controls controls;
	uint32_t clocks[XTX_PIPES], dpp[XTX_PIPES];
	uint32_t pg[XTX_PIPES], pg_config[XTX_PIPES];
	uint32_t ip_request, pipe_dis;
	uint64_t owner, epoch, desktop_owner;
	uint64_t bar_bytes;
	uint32_t dcn;
};

enum xtx_blank_result {
	XTX_BLANK_UNKNOWN, XTX_BLANK_CHANGED, XTX_BLANK_UNSAFE,
	XTX_BLANK_NO_REQUEST, XTX_BLANK_CLOCK_UNREQUESTED, XTX_BLANK_OBSERVED,
	XTX_BLANK_ALREADY, XTX_BLANK_TTU_DISABLED
};

static inline enum xtx_blank_result
xtx_blank_compare(const struct xtx_blank_snapshot *a, const struct xtx_blank_snapshot *b,
    int confirm)
{
	if ((confirm != 0 && confirm != 1) || !a || !b || a == b || !a->owner || !a->epoch || !a->desktop_owner ||
	    a->owner == a->desktop_owner || a->dcn != 0x34c0 ||
	    a->bar_bytes / 4 <= a->dcn + XTX_OTG_CONTROL + (XTX_PIPES - 1) * XTX_OTG_STRIDE)
		return XTX_BLANK_UNKNOWN;
	if (a->owner != b->owner || a->epoch != b->epoch || a->desktop_owner != b->desktop_owner ||
	    a->bar_bytes != b->bar_bytes || a->dcn != b->dcn) return XTX_BLANK_CHANGED;
	/* Keep the observed raw DCN 3.2.0 profile. Bit 28 of PG_STATUS
	 * is compared verbatim. Its polarity and the DPP power state
	 * cannot be deduced from this snapshot. */
	if (a->ip_request != 1 || a->pipe_dis != 0x10000) return XTX_BLANK_UNSAFE;
	if (b->ip_request != a->ip_request || b->pipe_dis != a->pipe_dis) return XTX_BLANK_CHANGED;
	unsigned missing = 0, disabled = 0;
	for (unsigned n = 0; n < XTX_PIPES; ++n) {
		uint32_t h = a->controls.hubp[n], t = a->controls.otg[n], c = a->clocks[n];
		/* Only accept the measured WideLab routing and stopped timing profile.
		 * Expected status bits are for comparison, never for writeback. */
		/* The DCN 2 blank callback also clears TTU_DISABLE. Exclude profiles
		 * requiring another field change from the bit-zero-only comparison. */
		if (h == UINT32_MAX) return XTX_BLANK_UNSAFE;
		if (h & XTX_HUBP_TTU_DISABLE) return XTX_BLANK_TTU_DISABLED;
		if ((h & ~1u) != (0xf000au | (n << 4)) || t != 0x300 ||
		    (c & ~1u) != 0x500000)
			return XTX_BLANK_UNSAFE;
		if (a->pg[n] != 0x10000000 || a->pg_config[n] ||
		    (a->dpp[n] & ~(uint32_t)XTX_DPP_CLOCK_ENABLE) != 0x70000000)
			return XTX_BLANK_UNSAFE;
		if (b->pg[n] != a->pg[n] || b->pg_config[n] != a->pg_config[n] || b->dpp[n] != a->dpp[n] ||
		    b->controls.otg[n] != t || b->clocks[n] != c ||
		    b->controls.hubp[n] != (confirm ? (h | 1u) : h)) return XTX_BLANK_CHANGED;
		/* A retained request on an unclocked pipe cannot confirm
		 * the transition of the group. Require all four requests. */
		if (!(h & 1)) missing |= 1u << n;
		/* These two enables are necessary in this diagnostic model.
		 * Neither establishes clock delivery or gives permission to act. */
		if (!(c & 1) || !(a->dpp[n] & XTX_DPP_CLOCK_ENABLE)) disabled |= 1u << n;
	}
	if (disabled) return XTX_BLANK_CLOCK_UNREQUESTED;
	if (missing && !confirm) return XTX_BLANK_NO_REQUEST;
	if (xtx_control_issue(&b->controls)) return XTX_BLANK_UNSAFE;
	return confirm && !missing ? XTX_BLANK_ALREADY : XTX_BLANK_OBSERVED;
}

/* Recheck with a fresh sample before each dependent step. A failure invalidates
 * the observation. Success grants no hardware permission. */
static inline int
xtx_blank_recheck(const struct xtx_blank_snapshot *before, const struct xtx_blank_snapshot *after,
    const struct xtx_blank_snapshot *latest)
{
	/* Each comparison rejects null or aliased endpoints. */
	return before != latest && xtx_blank_compare(before, after, 1) == XTX_BLANK_OBSERVED &&
	    xtx_blank_compare(after, latest, 0) == XTX_BLANK_OBSERVED;
}

/* An offline join. Tags must be recorded at capture, never supplied from
 * the other stream during comparison. Session identifies a boot and an
 * uninterrupted observation interval. Device distinguishes PCI functions,
 * including two boards of one model. Sequence starts at one. */
struct xtx_blank_record {
	uint64_t session, device, sequence;
	struct xtx_blank_snapshot display;
};

struct xtx_memory_record {
	uint64_t session, device, sequence;
	uint64_t owner, epoch, desktop_owner;
	struct xtx_offscreen_sample sample;
};

static inline int
xtx_blank_matches(const struct xtx_blank_record *r, const struct xtx_memory_record *m)
{
	if (!r || !m) return 0;
	const struct xtx_blank_snapshot *d = &r->display;
	const struct xtx_offscreen_sample *s = &m->sample;
	if (r->session != m->session || r->device != m->device || r->sequence != m->sequence ||
	    d->owner != m->owner || d->epoch != m->epoch || d->desktop_owner != m->desktop_owner)
		return 0;
	for (unsigned n = 0; n < XTX_PIPES; ++n)
		if (d->controls.hubp[n] != s->controls.hubp[n] || d->controls.otg[n] != s->controls.otg[n])
			return 0;
	return xtx_offscreen_consistent(s);
}

/* The initial missing request is an offscreen refusal. Match the two
 * later records only, with no gaps, duplicates or counter rollover.
 * This checks consistency, not origin or elapsed time. No permission. */
static inline int
xtx_blank_correlated(const struct xtx_blank_record *a, const struct xtx_blank_record *b,
    const struct xtx_blank_record *c, const struct xtx_memory_record *second,
    const struct xtx_memory_record *third)
{
	if (!a || !b || !c || !second || !third || !a->session || !a->device ||
	    a->session != b->session || a->session != c->session ||
	    a->device != b->device || a->device != c->device ||
	    !a->sequence || a->sequence > UINT64_MAX - 2 ||
	    b->sequence != a->sequence + 1 || c->sequence != a->sequence + 2)
		return 0;
	return xtx_blank_recheck(&a->display, &b->display, &c->display) &&
	    xtx_blank_matches(b, second) && xtx_blank_matches(c, third) &&
	    xtx_offscreen_stable(&second->sample, &third->sample);
}

/* Keep a caller-owned cursor over an offline trace. A new trace starts
 * with a zeroed cursor. A duplicate, gap or mismatch ends this one.
 * The cursor never establishes the provenance of the input records. */
struct xtx_blank_series {
	struct xtx_blank_record last;
	struct xtx_memory_record memory;
	int tracking;
};

static inline int
xtx_blank_begin(struct xtx_blank_series *s, const struct xtx_blank_record *a,
    const struct xtx_blank_record *b, const struct xtx_blank_record *c,
    const struct xtx_memory_record *second, const struct xtx_memory_record *third)
{
	if (!s) return 0;
	if (s->tracking || !xtx_blank_correlated(a, b, c, second, third)) {
		s->tracking = -1;
		return 0;
	}
	s->last = *c;
	s->memory = *third;
	s->tracking = 1;
	return 1;
}

static inline int
xtx_blank_advance(struct xtx_blank_series *s, const struct xtx_blank_record *r,
    const struct xtx_memory_record *m)
{
	if (!s) return 0;
	const struct xtx_blank_record *p = &s->last;
	if (s->tracking != 1 || !r || !m || !p->session || !p->device ||
	    p->sequence < 3 || p->sequence == UINT64_MAX || r->sequence != p->sequence + 1 ||
	    r->session != p->session || r->device != p->device ||
	    xtx_blank_compare(&p->display, &r->display, 0) != XTX_BLANK_OBSERVED ||
	    !xtx_blank_matches(p, &s->memory) || !xtx_blank_matches(r, m) ||
	    !xtx_offscreen_stable(&s->memory.sample, &m->sample)) {
		s->tracking = -1;
		return 0;
	}
	s->last = *r;
	s->memory = *m;
	return 1;
}

/* A retained pair can still agree internally after both halves change.
 * Check it again against the saved predecessor without taking a new step.
 * A failed replay ends the current trace, even if its fields are restored. */
static inline int
xtx_blank_revalidate(struct xtx_blank_series *cursor, const struct xtx_blank_series *previous)
{
	if (!cursor) return 0;
	if (previous && previous != cursor && cursor->tracking == 1) {
		struct xtx_blank_series replay = *previous;
		if (xtx_blank_advance(&replay, &cursor->last, &cursor->memory)) return 1;
	}
	cursor->tracking = -1;
	return 0;
}
#endif
