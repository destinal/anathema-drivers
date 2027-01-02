// The service that offers AnathemaPlatform the panel's own PWM (panel_pwm.h). AnathemaPlatform knows whether the firmware's ACPI
// tables do it already; only if they don't it calls kPanelLightTake, and until then nothing is ever written.
#pragma once
#include "panel_pwm.h"
#include "light_hold.h"

struct FBHW;
class IOService;
class AnathemaPanelPWM;
class IOTimerEventSource;

AnathemaPanelPWM *panelLightStart(IOService *on, FBHW *h, const PanelIO &io, const PanelIO &panic);   // nullptr: none. On return AnathemaPlatform has answered
// A light held back until the first new picture (light_hold.h). look: the timer that asks panelLightLook; without one nothing is held
void panelLightTimer(AnathemaPanelPWM *l, IOTimerEventSource *look);
void panelLightHold(AnathemaPanelPWM *l);                                      // the display goes off
bool panelLightOn(AnathemaPanelPWM *l, uint64_t now, uint64_t frames);         // it comes on. false: lit at once
LightHold::Look panelLightLook(AnathemaPanelPWM *l, uint64_t now, uint64_t frames);
bool panelLightRelease(AnathemaPanelPWM *l);                                   // no picture of WindowServer's will come: true if it was held
void panelLightStop(AnathemaPanelPWM *&l);                                     // the firmware's value back, no register access from here on
