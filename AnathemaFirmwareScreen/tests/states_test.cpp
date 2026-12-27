// clang++ -std=c++17 -fsanitize=address,undefined tests/states_test.cpp && ./a.out      the power states without "refuses system sleep" (../states.h)
#include <stdio.h>
#include <string.h>
enum { kIOPMPreventIdleSleep = 0x40, kIOPMPreventSystemSleep = 0x10, kIOPMPowerOn = 2 };     // IOPM.h
#include "../states.h"
struct State { unsigned long version, capabilityFlags, outputPowerCharacter, inputPowerRequirement, rest[8]; };
static int checks, bad;
#define CHECK(x) do { checks++; if (!(x)) { bad++; printf("line %d: %s\n", __LINE__, #x); } } while (0)
int main() {
    State in[kMostStates + 1], own[kMostStates], keep;
    memset(in, 0x5a, sizeof(in)); memset(own, 0x77, sizeof(own)); memset(&keep, 0x77, sizeof(keep));
    in[0].capabilityFlags = kIOPMPreventSystemSleep; in[1].capabilityFlags = kIOPMPreventSystemSleep | kIOPMPreventIdleSleep; in[2].capabilityFlags = kIOPMPreventSystemSleep | kIOPMPowerOn;
    CHECK(statesThatSleep(own, in, 3ul));                   // as Apple's initForPM gives them
    CHECK(own[0].capabilityFlags == 0 && own[1].capabilityFlags == kIOPMPreventIdleSleep && own[2].capabilityFlags == kIOPMPowerOn);
    for (int i = 0; i < 3; i++) { State a = own[i], b = in[i]; a.capabilityFlags = b.capabilityFlags = 0; CHECK(!memcmp(&a, &b, sizeof(a))); }
    CHECK(in[0].capabilityFlags == kIOPMPreventSystemSleep);                      // the caller's stay as they were
    CHECK(!memcmp(&own[3], &keep, sizeof(keep)));
    in[0].capabilityFlags = in[1].capabilityFlags = 0;
    CHECK(statesThatSleep(own, in, 3ul));                   // one is enough
    CHECK(!statesThatSleep(own, in, 2ul));                  // none refuses: nothing to do
    for (auto &s : in) s.capabilityFlags = kIOPMPreventSystemSleep;
    CHECK(statesThatSleep(own, in, (unsigned long)kMostStates) && !own[kMostStates - 1].capabilityFlags);
    memset(own, 0x77, sizeof(own));
    CHECK(!statesThatSleep(own, in, (unsigned long)kMostStates + 1) && !memcmp(&own[0], &keep, sizeof(keep)));     // more than fit: not touched
    CHECK(!statesThatSleep(own, in, 0ul)); CHECK(!statesThatSleep(own, (State *)nullptr, 3ul));
    printf("firmware screen: %d checks, %d bad\n", checks, bad);
    return bad != 0;
}
