// Which devices keep a PC without S3 from using little: said, not acted on. And the calls that tell the firmware of such a
// sleep (boot-arg anacpi_dsm=1, off by default: what an embedded controller does with them no real PC has shown yet).
#include <IOKit/IOLib.h>
#include "anacpi.h"
extern "C" {
#include "acpi.h"
}
#include "lps0.h"

struct Listed { ACPI_HANDLE device; ACPI_PCI_ID pci; bool isPci; unsigned deepest; char path[64]; };
static Listed gListed[64];
static size_t gCount;
static unsigned gVendorHas, gMicrosoftHas;      // the functions each identifier has
static bool gAMD, gTold;
static ACPI_HANDLE gRoot;

static ACPI_STATUS first(ACPI_HANDLE device, UINT32, void *out, void **) { *(ACPI_HANDLE *)out = device; return AE_CTRL_TERMINATE; }

static bool dsm(ACPI_HANDLE device, const UINT8 *uuid, unsigned revision, unsigned function, ACPI_OBJECT_TYPE type, ACPI_BUFFER *out) {
    ACPI_OBJECT a[4] = {};
    a[0].Type = ACPI_TYPE_BUFFER; a[0].Buffer.Length = 16; a[0].Buffer.Pointer = (UINT8 *)uuid;
    a[1].Type = a[2].Type = ACPI_TYPE_INTEGER; a[1].Integer.Value = revision; a[2].Integer.Value = function;
    a[3].Type = ACPI_TYPE_PACKAGE;
    ACPI_OBJECT_LIST args = { 4, a };
    *out = { ACPI_ALLOCATE_BUFFER, NULL };
    return ACPI_SUCCESS(AcpiEvaluateObjectTyped(device, (char *)"_DSM", &args, out, type));
}

static bool number(ACPI_HANDLE device, const char *name, UINT64 *out) {
    ACPI_OBJECT value;
    ACPI_BUFFER b = { sizeof(value), &value };
    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(device, (char *)name, NULL, &b, ACPI_TYPE_INTEGER))) return false;
    *out = value.Integer.Value;
    return true;
}

// D-state now: 0 to 3, -1 if neither its PCI registers nor its firmware tell. A device that is off answers with all ones: 3.
static int state(const Listed &d) {
    ACPI_PCI_ID id = d.pci;
    UINT64 v;
    if (d.isPci && ACPI_SUCCESS(AcpiOsReadPciConfiguration(&id, 0, &v, 16))) {
        if ((v & 0xffff) == 0xffff) return 3;
        AcpiOsReadPciConfiguration(&id, 6, &v, 16);
        if (v & 0x10) {
            AcpiOsReadPciConfiguration(&id, 0x34, &v, 8);
            for (unsigned at = v & 0xfc, n = 0; at >= 0x40 && n < 48; n++) {
                if (ACPI_FAILURE(AcpiOsReadPciConfiguration(&id, at, &v, 16))) break;
                if ((v & 0xff) == 1) { AcpiOsReadPciConfiguration(&id, at + 4, &v, 16); return v & 3; }
                at = (v >> 8) & 0xfc;
            }
        }
    }
    return number(d.device, "_PSC", &v) && v <= 4 ? v > 3 ? 3 : (int)v : -1;
}

// Where the device is on the PCI bus. ACPICA's own AcpiHwDerivePciId() is for a register region: given a device it answers
// with the bridge above it.
static bool findPci(ACPI_HANDLE device, ACPI_PCI_ID *out) {
    ACPI_HANDLE way[8], up = device;
    size_t n = 0;
    for (;; n++) {
        ACPI_DEVICE_INFO *info;
        if (n && ACPI_FAILURE(AcpiGetParent(up, &up))) return false;
        if (ACPI_FAILURE(AcpiGetObjectInfo(up, &info))) return false;
        bool root = info->Flags & ACPI_PCI_ROOT_BRIDGE;
        AcpiOsFree(info);
        if (root) break;
        if (n == sizeof(way) / sizeof(*way)) return false;
        way[n] = up;
    }
    UINT64 v;
    *out = {};
    if (number(up, "_SEG", &v)) out->Segment = (UINT16)v;
    if (number(up, "_BBN", &v)) out->Bus = (UINT16)v;
    for (size_t left = n; left--;) {
        // no function of its own (a root port's "any function", 0xffff): nothing to read there
        if (!number(way[left], "_ADR", &v) || (v & 0xffff) > 7 || v >> 16 > 31) return false;
        out->Device = (UINT16)(v >> 16);
        out->Function = (UINT16)(v & 0xffff);
        if (!left) return true;
        AcpiOsReadPciConfiguration(out, 0x0e, &v, 8);
        if ((v & 0x7f) != 1) return false;                  // no bridge, or one that is switched off
        AcpiOsReadPciConfiguration(out, 0x19, &v, 8);
        if (!v) return false;
        out->Bus = (UINT16)v;
    }
    return false;                                           // the root bridge itself
}

static void take(ACPI_HANDLE from, const AnNeed &need) {
    Listed &d = gListed[gCount];
    d = {};
    d.deepest = need.deepest;
    strlcpy(d.path, need.name, sizeof(d.path));
    if (ACPI_FAILURE(AcpiGetHandle(need.name[0] == '\\' ? NULL : from, d.path, &d.device))) {
        IOLog("AnathemaACPI: low power wants %s in D%u: not on this PC\n", d.path, d.deepest);
        return;
    }
    d.isPci = findPci(d.device, &d.pci);
    gCount++;
    int now = state(d);
    IOLog("AnathemaACPI: low power wants %s in D%u, now %s%d\n", d.path, d.deepest, now < 0 ? "unknown " : "D", now);
}

static const UINT8 kIntel[16] = { 0xa0,0x40,0xeb,0xc4, 0xd2,0x6c, 0xe2,0x11, 0xbc,0xfd, 0x08,0x00,0x20,0x0c,0x9a,0x66 },
                   kAMD[16] = { 0x52,0x24,0xf3,0xe3, 0xbc,0xfe, 0xce,0x43, 0x90,0x39, 0x93,0x21,0x22,0xd3,0x77,0x21 },
                   kMicrosoft[16] = { 0x56,0x0d,0xe0,0x11, 0x64,0xce, 0xce,0x47, 0x83,0x7b, 0x1f,0x89,0x8f,0x9a,0xa4,0x61 };

// Function 0's answer as a number. Two bytes: Microsoft's function 8 is in the second.
static unsigned functions(const UINT8 *uuid, unsigned revision) {
    ACPI_BUFFER b;
    if (!dsm(gRoot, uuid, revision, 0, ACPI_TYPE_BUFFER, &b)) return 0;
    const ACPI_OBJECT *mask = (const ACPI_OBJECT *)b.Pointer;
    unsigned has = 0;
    for (unsigned i = 0; i < mask->Buffer.Length && i < 2; i++) has |= (unsigned)mask->Buffer.Pointer[i] << 8 * i;
    AcpiOsFree(b.Pointer);
    return has;
}

// Before the halt and after it, always in pairs. AML: with interrupts on only.
void anacpiTellFirmware(bool down) {
    if (!gRoot || down == gTold) return;
    AnCall calls[6];
    size_t n = anFirmwareCalls(down, gAMD, gVendorHas, gMicrosoftHas, calls);
    for (size_t i = 0; i < n; i++) {
        ACPI_OBJECT a[4] = {};
        a[0].Type = ACPI_TYPE_BUFFER; a[0].Buffer.Length = 16;
        a[0].Buffer.Pointer = (UINT8 *)(calls[i].microsoft ? kMicrosoft : gAMD ? kAMD : kIntel);
        a[1].Type = a[2].Type = ACPI_TYPE_INTEGER;
        a[1].Integer.Value = gAMD && !calls[i].microsoft ? 0 : 1; a[2].Integer.Value = calls[i].function;
        a[3].Type = ACPI_TYPE_PACKAGE;
        ACPI_OBJECT_LIST args = { 4, a };
        ACPI_STATUS s = AcpiEvaluateObject(gRoot, (char *)"_DSM", &args, NULL);       // most answer nothing at all
        kprintf("AnathemaACPI: told the firmware, %s: %s function %u: %s\n", down ? "asleep" : "awake", calls[i].microsoft ? "Microsoft's" : gAMD ? "AMD's" : "Intel's",
                calls[i].function, AcpiFormatException(s));
    }
    gTold = down;
}

// Asked once: some firmware fails at the second time (FreeBSD's acpi_spmc.c says so).
void anacpiFindNeeds(void) {
    AcpiGetDevices((char *)"PNP0D80", first, &gRoot, NULL);
    if (!gRoot) { IOLog("AnathemaACPI: the firmware has no low-power device\n"); return; }
    ACPI_DEVICE_INFO *info = NULL;
    char id[16] = "";
    if (ACPI_SUCCESS(AcpiGetObjectInfo(gRoot, &info))) {
        if ((info->Valid & ACPI_VALID_HID) && info->HardwareId.String) strlcpy(id, info->HardwareId.String, sizeof(id));
        AcpiOsFree(info);
    }
    gMicrosoftHas = functions(kMicrosoft, 1);
    for (unsigned vendor = 0; vendor < 2; vendor++) {
        unsigned revision = vendor ? 0 : 1;     // the one each firmware takes; another one isn't tried
        const UINT8 *uuid = vendor ? kAMD : kIntel;
        ACPI_BUFFER b;
        unsigned has = functions(uuid, revision);
        if (vendor) has = anFunctions(has, id);
        if (has & ~1u) { gVendorHas = has; gAMD = vendor; }
        if (!(has & 2)) continue;
        AnNeed needs[sizeof(gListed) / sizeof(*gListed)];
        size_t n = 0;
        if (dsm(gRoot, uuid, revision, 1, ACPI_TYPE_PACKAGE, &b)) {
            n = anNeeds(*(const ACPI_OBJECT *)b.Pointer, vendor, needs, sizeof(needs) / sizeof(*needs));
            for (size_t i = 0; i < n; i++) take(gRoot, needs[i]);
            AcpiOsFree(b.Pointer);
        }
        IOLog("AnathemaACPI: %s: %s low-power functions 0x%x, revision %u: %zu devices listed\n", id, vendor ? "AMD's" : "Intel's", has, revision, n);
        return;
    }
    IOLog("AnathemaACPI: the low-power device lists no devices\n");
}

// Once a sleep, with everything asleep: who is still too awake. AML: with interrupts on only.
void anacpiSayNeeds(void) {
    unsigned bad = 0;
    for (size_t i = 0; i < gCount; i++) {
        int now = state(gListed[i]), least = gListed[i].deepest > 3 ? 3 : (int)gListed[i].deepest;
        if (now >= least) continue;
        bad++;
        kprintf("AnathemaACPI: keeps the PC from low power: %s, %s%d instead of D%u\n", gListed[i].path, now < 0 ? "unknown " : "D", now, gListed[i].deepest);
    }
    if (gCount) kprintf("AnathemaACPI: %u of %zu listed devices not low enough\n", bad, gCount);
}
