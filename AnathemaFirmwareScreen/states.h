// The caller's power states without "refuses system sleep". False: leave them as they are.
#pragma once
enum { kMostStates = 8 };
template <class State> static bool statesThatSleep(State *own, const State *states, unsigned long count) {
    if (!states || !count || count > kMostStates) return false;
    bool refused = false;
    for (unsigned long i = 0; i < count; i++) {
        own[i] = states[i];
        refused |= (own[i].capabilityFlags & kIOPMPreventSystemSleep) != 0;
        own[i].capabilityFlags &= ~(decltype(own[i].capabilityFlags))kIOPMPreventSystemSleep;
    }
    return refused;
}
