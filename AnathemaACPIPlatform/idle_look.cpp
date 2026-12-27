// Sleep on a PC without S3: what only the firmware's AML can say, the lid's state. Copyright Anathema.
#include "anacpi.h"
#include <IOKit/IOLib.h>
extern "C" {
#include "acpi.h"
#include "accommon.h"
}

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

void anacpiFindLid(void) {
    AcpiGetDevices((char *)"PNP0C0D", lidFound, NULL, NULL);
    AcpiGetDevices((char *)"PNP0C09", controllerFound, NULL, NULL);
}

// It evaluates AML: with interrupts on only.
bool anacpiLidClosed(void) {
    ACPI_OBJECT value;
    ACPI_BUFFER out = { sizeof(value), &value };
    return gLid && ACPI_SUCCESS(AcpiEvaluateObjectTyped(gLid, (char *)"_LID", NULL, &out, ACPI_TYPE_INTEGER)) && !value.Integer.Value;
}

// Its status register says that a query is waiting (SCI_EVT, ACPI 6.5 chapter 12.2.1). Reading it changes nothing.
bool anacpiControllerEvent(void) {
    if (!gController) return false;
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "d"(gController));
    return v != 0xff && (v & 0x20);
}
