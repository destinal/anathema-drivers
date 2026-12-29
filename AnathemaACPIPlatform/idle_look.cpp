// Sleep on a PC without S3: what only the firmware's AML can say, the lid's state. Copyright Anathema.
#include "anacpi.h"
#include <IOKit/IOLib.h>
extern "C" {
#include "acpi.h"
#include "accommon.h"
}
#include "../AnathemaPlatform/acpi_power.h"

static ACPI_HANDLE gLid;
static char gLidName[5];
static uint16_t gController;        // the embedded controller's command and status port

static ACPI_STATUS lidFound(ACPI_HANDLE device, UINT32, void *, void **) {
    ACPI_BUFFER name = { sizeof(gLidName), gLidName };
    AcpiGetName(gLid = device, ACPI_SINGLE_NAME, &name);
    return AE_CTRL_TERMINATE;
}
const char *anacpiLidName(void) { return gLidName; }

static ACPI_STATUS port(ACPI_RESOURCE *r, void *ports) {
    unsigned *n = (unsigned *)ports;
    uint16_t at = r->Type == ACPI_RESOURCE_TYPE_IO ? r->Data.Io.Minimum : r->Type == ACPI_RESOURCE_TYPE_FIXED_IO ? r->Data.FixedIo.Address : 0;
    if (at && ++*n == 2) gController = at;
    return AE_OK;
}
static ACPI_STATUS controllerFound(ACPI_HANDLE device, UINT32, void *, void **) {
    unsigned n = 0;
    AcpiWalkResources(device, (char *)"_CRS", port, &n);
    return gController ? AE_CTRL_TERMINATE : AE_OK;
}

// Thermal zones and batteries
enum { kZones = 16, kBatteries = 4 };
static ACPI_HANDLE gZones[kZones], gBatteries[kBatteries];
static unsigned gZoneCount, gBatteryCount;
static ACPI_STATUS zoneFound(ACPI_HANDLE zone, UINT32, void *, void **) {
    if (gZoneCount == kZones) return AE_CTRL_TERMINATE;
    gZones[gZoneCount++] = zone;
    return AE_OK;
}
static ACPI_STATUS batteryFound(ACPI_HANDLE device, UINT32, void *, void **) {
    if (gBatteryCount == kBatteries) return AE_CTRL_TERMINATE;
    gBatteries[gBatteryCount++] = device;
    return AE_OK;
}

static bool number(ACPI_HANDLE of, const char *method, uint64_t *out) {
    ACPI_OBJECT value;
    ACPI_BUFFER b = { sizeof(value), &value };
    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(of, (char *)method, NULL, &b, ACPI_TYPE_INTEGER))) return false;
    *out = value.Integer.Value;
    return true;
}
static size_t numbers(ACPI_HANDLE of, const char *method, uint64_t *out, size_t max) {
    ACPI_BUFFER b = { ACPI_ALLOCATE_BUFFER, NULL };
    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(of, (char *)method, NULL, &b, ACPI_TYPE_PACKAGE))) return 0;
    const ACPI_OBJECT *p = (const ACPI_OBJECT *)b.Pointer;
    size_t n = 0;
    for (; n < p->Package.Count && n < max; n++)
        out[n] = p->Package.Elements[n].Type == ACPI_TYPE_INTEGER ? p->Package.Elements[n].Integer.Value : 0;
    AcpiOsFree(b.Pointer);
    return n;
}

// Degrees Celsius of the hottest zone that makes sense, or -1. AML: with interrupts on only, as the next.
int anacpiHottest(void) {
    int most = -1;
    for (unsigned i = 0; i < gZoneCount; i++) {
        uint64_t t;
        if (!number(gZones[i], "_TMP", &t) || t < 2742 || t > 2732 + 1250) continue;       // tenths of a kelvin
        int c = (int)(t - 2732) / 10;
        if (c > most) most = c;
    }
    return most;
}

// What is left in all batteries together, in percent, or -1: none, no answer, or none of them empties.
int anacpiBatteryLeft(void) {
    uint64_t left = 0, full = 0;
    bool empties = false;
    for (unsigned i = 0; i < gBatteryCount; i++) {
        uint64_t n[24], status;
        if (number(gBatteries[i], "_STA", &status) && !(status & 0x10)) continue;      // not in its place
        BatteryInfo info = {};
        BatteryState state = {};
        size_t c = numbers(gBatteries[i], "_BIX", n, 24);
        if (!c || !battery_info(n, c, 1, &info)) {
            c = numbers(gBatteries[i], "_BIF", n, 24);
            if (!c || !battery_info(n, c, 0, &info)) return -1;
        }
        c = numbers(gBatteries[i], "_BST", n, 4);
        if (!battery_state(n, c, &info, 0, &state) || !state.voltage_mv) return -1;     // a controller that answers zeros
        left += state.current_mah; full += info.full_mah;
        empties |= state.discharging;
    }
    return empties && full ? (int)(left * 100 / full) : -1;
}

void anacpiFindLid(void) {
    AcpiWalkNamespace(ACPI_TYPE_THERMAL, ACPI_ROOT_OBJECT, ACPI_UINT32_MAX, zoneFound, NULL, NULL, NULL);
    AcpiGetDevices((char *)"PNP0C0A", batteryFound, NULL, NULL);
    AcpiGetDevices((char *)"PNP0C0D", lidFound, NULL, NULL);
    AcpiGetDevices((char *)"PNP0C09", controllerFound, NULL, NULL);
}

// It evaluates AML: with interrupts on only.
bool anacpiLidClosed(bool before) {
    ACPI_OBJECT value;
    ACPI_BUFFER out = { sizeof(value), &value };
    bool says = gLid && ACPI_SUCCESS(AcpiEvaluateObjectTyped(gLid, (char *)"_LID", NULL, &out, ACPI_TYPE_INTEGER));
    return gLid && anIdleLidClosed(says, says ? value.Integer.Value : 0, before);
}

// Its driver, AnathemaEC, answers events only where that is switched on (anec_query): not here in its place then.
static IOService *gAnswers;
void anacpiFindController(void) {
    if (gAnswers) return;
    OSDictionary *match = IOService::serviceMatching("AnathemaEC");
    gAnswers = match ? IOService::copyMatchingService(match) : NULL;
    OSSafeReleaseNULL(match);
}
// All events that wait, and all that their methods set off: a lid still being opened by one is not to be missed. False:
// not answered, or not done within five seconds. AML: with interrupts on only.
bool anacpiControllerAnswers(void) {
    return gAnswers && gAnswers->message('anQy', IOService::getPlatform()) == kIOReturnSuccess && anacpiEventsDone(5000);
}

// Its status register says that a query is waiting (SCI_EVT, ACPI 6.5 chapter 12.2.1). Reading it changes nothing.
bool anacpiControllerEvent(void) {
    if (!gController) return false;
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "d"(gController));
    return v != 0xff && (v & 0x20);
}
