/* SPDX-License-Identifier: MIT */
/*
 * msbc: calls in 16 kHz. Raw samples (16 bit, 16 kHz, mono) on one side, what goes over the air on the other: mSBC frames of 57
 * bytes behind the two bytes of the H2 header, one byte of padding, 60 bytes for 7.5 ms (Hands-Free Profile 1.7 and later, 5.7).
 * The coder is Android's, see sbc/README.md. Bytes in, bytes out: no kernel call, no allocation, no lock, no floating point.
 *
 * ONE at a time: the encoder keeps its history in static variables. All calls under one lock.
 */
#ifndef ANX_MSBC_H
#define ANX_MSBC_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MSBC_PCM        120     /* samples in a frame */
#define MSBC_RAW        240     /* the same in bytes */
#define MSBC_AIR        60      /* a frame on the air */
#define MSBC_HOST       96      /* raw bytes in one packet for macOS (measured: 3 + 96) */
#define MSBC_PAST       360     /* samples kept for filling holes */

/* one whole payload: up, raw for macOS, MSBC_HOST bytes; down, for the air, as many as msbc_start() was told */
typedef void (*msbc_put)(void *ctx, bool up, const uint8_t *bytes, uint32_t len);

struct msbc_thin { uint8_t due; uint64_t at; int16_t was[MSBC_PCM]; };  /* takes one frame out, blended with the next */

struct msbc {
	msbc_put put;
	void *ctx;
	/* to the air */
	uint32_t piece, down_n, coded_n;
	uint8_t down[MSBC_RAW], coded[2 * MSBC_AIR], seq;
	/* from the air */
	uint32_t in_n, up_n;
	uint8_t in[MSBC_AIR + 2], marked[MSBC_AIR + 2];         /* marked: the adapter said this byte may be wrong */
	uint8_t up[MSBC_HOST];
	uint8_t next, odd, marks, heard;        /* the number that comes next; numbers out of turn in a row; marked frames in a row; a good one was there */
	/* holes */
	int16_t past[MSBC_PAST];
	int16_t hole[240];                      /* the piece that is repeated, lag samples of it */
	uint32_t lost, lag;                     /* lost: frames missing in a row */
	/* the two clocks: frames from macOS less frames from the air */
	int32_t ahead;
	uint64_t down_at, up_at;
	struct msbc_thin thin_down, thin_up;
	/* what happened, for the log and the tests */
	uint32_t n_down, n_up, n_filled, n_odd, n_thin;
	int16_t pcm[MSBC_PCM];                  /* scratch: a kernel's stack is small */
	uint64_t coder[420];                    /* the coder's own */
};

void msbc_start(struct msbc *m, uint32_t piece, uint64_t now, msbc_put put, void *ctx);
void msbc_down(struct msbc *m, const uint8_t *raw, uint32_t len, uint64_t now);
/* mark: the packet status of the adapter, 0 when the bytes are right */
void msbc_up(struct msbc *m, const uint8_t *air, uint32_t len, uint8_t mark, uint64_t now);

#ifdef __cplusplus
}
#endif
#endif
