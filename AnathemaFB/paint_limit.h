// SPDX-License-Identifier: MIT
// A chip whose memory answers a thousand times slower than it should must not hold macOS for a minute: IOFramebuffer paints
// whole pictures with the controller's gate held, and a power change that takes 45 s ends in a panic.
#pragma once
#include <stdint.h>
#include <string.h>

static const uint64_t kPaintProbe = 8192, kPaintStep = 65536, kClearNS = 2000000000ull, kHeldNS = 6000000000ull, kPictureNS = 10000000000ull;

// How long a picture of so many bytes would take, from the quickest of three small writes that change nothing
template <class Now> uint64_t paintNS(volatile uint64_t *p, uint64_t bytes, Now now)
{
	if (bytes < kPaintProbe) return 0;
	uint64_t was[128], best = ~0ull;
	const uint32_t rounds = (uint32_t)(kPaintProbe / sizeof was);
	for (int t = 0; t < 3; t++) {
		uint64_t took = 0;
		for (uint32_t r = 0; r < rounds; r++, p += 128) {
			for (int i = 0; i < 128; i++) was[i] = p[i];
			const uint64_t t0 = now();
			for (int i = 0; i < 128; i++) p[i] = was[i];
			__sync_synchronize();
			took += now() - t0;
		}
		p -= 128 * rounds;
		if (took < best) best = took;
		if (best * (bytes / kPaintProbe) <= kPictureNS) break;
	}
	return best * (bytes / kPaintProbe);
}

// Black. A slow chip gets kClearNS (and one step). When it is the processor that is held up instead (a loaded host under a VM),
// the quickest step tells so, and the picture is finished, within kHeldNS: what stays unpainted is what the screen showed before.
// Returns how much of it was painted
template <class Now> uint64_t paintBlack(volatile uint8_t *p, uint64_t bytes, Now now)
{
	const uint64_t t0 = now();
	uint64_t done = 0, last = t0, best = ~0ull;
	while (done < bytes) {
		const uint64_t n = bytes - done < kPaintStep ? bytes - done : kPaintStep;
		memset((void *)(p + done), 0, (size_t)n);
		__sync_synchronize();
		done += n;
		const uint64_t t = now();
		if (t - last < best) best = t - last;
		last = t;
		if (t - t0 > kHeldNS || (t - t0 > kClearNS && best * (bytes / kPaintStep) > kClearNS)) break;
	}
	return done;
}
