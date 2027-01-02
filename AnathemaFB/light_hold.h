// SPDX-License-Identifier: MIT
// A display that comes back is lit once there is a new picture on it, not before: until WindowServer has drawn, its memory is
// black at best. After kLimitNS it is lit whatever it shows, so nothing that goes wrong leaves it dark for good.
// No IOKit and no lock in here (the caller has one); `frames` is any counter that grows with each new picture.
#pragma once
#include <stdint.h>

struct LightHold {
	static const uint64_t kLimitNS = 2000000000ull;
	enum Look : uint32_t { nothing, waits, picture, limit };
	bool held;              // the display went off, and nothing has lit it since
	bool on;                // it is asked for again: pictures count from here on
	uint64_t askedNS;       // when the light was first asked for, 0: not yet
	uint64_t frames;        // at the moment the display came on

	void off() { *this = LightHold{true, false, 0, 0}; }
	void end() { *this = LightHold{}; }
	// put out again before the display came on: asked anew next time
	void dark() { if (!on) askedNS = 0; }
	// somebody wants light. false: nothing holds it
	bool ask(uint64_t now)
	{
		if (held && !askedNS) askedNS = now ? now : 1;
		return held;
	}
	bool display(uint64_t now, uint64_t count)
	{
		if (!ask(now)) return false;
		on = true;
		frames = count;
		return true;
	}
	// picture and limit end it, and the caller lights
	Look look(uint64_t now, uint64_t count)
	{
		if (!held) return nothing;
		const Look l = on && count != frames ? picture : askedNS && now - askedNS >= kLimitNS ? limit : waits;
		if (l != waits) end();
		return l;
	}
};
