// SPDX-License-Identifier: MIT
// panic_text.cpp: the kernel's panic log on the screen that is shown
#pragma once
#include <stdint.h>
class IOService;
class AnathemaPanicText;
struct PanicScreen;
// Makes the chip show software's screen and says where that is. Called with the other processors stopped: no lock, no wait for anything.
// false: no picture reaches anybody (the display is asleep, or the chip doesn't answer)
typedef bool (*PanicShow)(void *fb, PanicScreen *s);
AnathemaPanicText *panicTextStart(IOService *on, void *fb, PanicShow show);      // nullptr: none
void panicTextStop(AnathemaPanicText *&t);
