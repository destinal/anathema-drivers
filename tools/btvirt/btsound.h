// SPDX-License-Identifier: MIT
// btsound.h: what macOS got and gave at our device's sound endpoints, counted where it happens: one USB frame is one ms. It is there to
// prove or disprove that a call ended because of what we handed up: a good call and one that ended must differ here, or it was something else.
#pragma once
#include <stdint.h>

struct btsound {
	uint64_t next;                  /* the frame that should come next, 0: none yet */
	uint32_t frames, empty, bytes;  /* frames macOS asked for or gave; those with nothing in them, and the bytes in the others */
	uint32_t gaps, longest, at;     /* rows of empty frames between two with sound; the longest, and the frame it ended at */
	uint32_t run;                   /* empty ones since the last with sound: at the end, for how long macOS had got nothing */
	uint32_t unasked, pause;        /* frames macOS had no transfer for, and the most in a row */
	uint32_t dropped, peak;         /* packets there was no room for; the most bytes that waited */
	uint8_t heard;
};

static inline void btsound_frame(struct btsound *s, uint64_t frame, uint32_t bytes)
{
	if (s->next && frame > s->next) {
		uint32_t n = (uint32_t)(frame - s->next);
		s->unasked += n;
		if (n > s->pause)
			s->pause = n;
	}
	s->next = frame + 1;
	s->frames++;
	s->bytes += bytes;
	if (!bytes) {
		s->empty++;
		s->run += s->heard;     /* before the first sound it is no gap */
		return;
	}
	if (s->run) {
		s->gaps++;
		if (s->run > s->longest) {
			s->longest = s->run;
			s->at = s->frames;
		}
	}
	s->run = 0;
	s->heard = 1;
}
static inline void btsound_put(struct btsound *s, int took, uint32_t waiting)
{
	s->dropped += !took;
	if (waiting > s->peak)
		s->peak = waiting;
}
