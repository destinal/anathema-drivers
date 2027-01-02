// SPDX-License-Identifier: MIT
// twin_room.h: whether a display driver's table of surface twins takes one more. The Metal layer keeps at most kTwinsLayer images with a
// twin (texture.mm, kTwinMax). Only it can give one up, for the surface's pages hold an old picture until it has written them, and it does
// so AFTER the driver took the next one. So the table has more places than that: with as many, the next one is refused, none is ever given
// up, and after a change of the resolution every new surface goes without a twin for ever.
// But while kTwinsLayer others are on the screen, one more would only push one of them out, at every frame: then there is no room.
#pragma once
#include <stdint.h>
#ifdef KERNEL
#include <kern/clock.h>
#endif
enum : uint32_t { kTwinsLayer = 4, kTwinPlaces = 8 };
enum : uint64_t { kTwinLiveNs = 1000000000 };            // shown this recently: on the screen

// twins: .sid (0: free). shown: .sid, .at (absolute time). With the lock of both held
template <class T, class S, uint32_t N, uint32_t M> static inline bool twinRoom(const T (&twins)[N], const S (&shown)[M], uint32_t sid, uint64_t now)
{
	static_assert(N > kTwinsLayer, "the layer gives a twin up only after the next one was taken");
	bool free = false;
	uint32_t live = 0;
	for (auto &t : twins) {
		if (t.sid == sid) return true;                   // has its place already
		if (!t.sid) { free = true; continue; }
		for (auto &q : shown) {
			if (q.sid != t.sid) continue;
			uint64_t age = 0;
			absolutetime_to_nanoseconds(now - q.at, &age);
			live += age < kTwinLiveNs;
			break;
		}
	}
	return free && live < kTwinsLayer;
}
