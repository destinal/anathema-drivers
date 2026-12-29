/* The devices a PC without S3 wants in a low-power state before it uses little, as its firmware lists them: function 1 of
 * the low-power device's _DSM (PNP0D80). Intel's form is in its document "Low-power S0 Idle" (338944), AMD's is taken over
 * from FreeBSD's acpi_spmc.c (BSD-2-Clause, Copyright (c) 2024-2026 The FreeBSD Foundation). No kernel dependencies:
 * tests/lps0_test.cpp.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2024-2026 The FreeBSD Foundation
 *
 * This software was developed by Aymeric Wibo <obiwac@freebsd.org> under sponsorship from the FreeBSD Foundation.
 * Portions of this software were developed by Olivier Certner <olce@FreeBSD.org> at Kumacom SARL under sponsorship from the
 * FreeBSD Foundation. */
#pragma once
#include <stddef.h>
#include <stdint.h>

struct AnNeed { const char *name; unsigned deepest; };      // it has to be at least in this D-state (4: D3cold)

// The enabled entries of the answer, at most `max`. Firmware writes this: whatever isn't as described is left out.
// Which functions the firmware has, bit n for function n. Three older AMD parts leave function 0 out of the answer, so that all
// others stand one bit too low. An answer of 3 or less is right as it is there, too.
static inline unsigned anFunctions(unsigned answer, const char *id) {
    bool low = id && (!strcmp(id, "AMD0004") || !strcmp(id, "AMD0005") || !strcmp(id, "AMDI0005"));
    return low && answer > 3 ? answer << 1 | 1 : answer;
}

// What the firmware wants to hear around the halt, in this order. Each identifier has numbers of its own for it; a function
// is called only where the answer to function 0 names it. Microsoft's extra steps (7, 9, 8) stand inside the vendor's.
// Its "screen on" may be missing while the vendor's is there (an HP of 2024): then the vendor's is the one, or whatever
// "screen off" and "entry" set stays set.
struct AnCall { bool microsoft; uint8_t function; };
static inline size_t anFirmwareCalls(bool down, bool amd, unsigned vendor, unsigned microsoft, AnCall *out) {      // at most 6
    size_t n = 0;
    auto call = [&](bool ms, unsigned f) {
        if (!((ms ? microsoft : vendor) >> f & 1)) return false;
        out[n++] = { ms, (uint8_t)f };
        return true;
    };
    if (down) {
        call(false, amd ? 4 : 3);           // screen off
        call(true, 3);
        if (amd) call(false, 2);            // entry
        call(true, 7);
        call(true, 5);
        if (!amd) call(false, 5);
    } else {
        call(false, amd ? 3 : 6);           // exit
        call(true, 6);
        call(true, 9);
        call(true, 8);
        if (!call(true, 4)) call(false, amd ? 5 : 4);       // screen on
    }
    return n;
}

template <class O> size_t anNeeds(const O &answer, bool amd, AnNeed *out, size_t max) {
    if (answer.Type != ACPI_TYPE_PACKAGE) return 0;
    const O *list = &answer;
    if (amd) {                                              // { revision, count, { entries } }
        if (answer.Package.Count != 3) return 0;
        list = &answer.Package.Elements[2];
        if (list->Type != ACPI_TYPE_PACKAGE) return 0;
    }
    size_t n = 0;
    for (uint32_t i = 0; i < list->Package.Count && n < max; i++) {
        const O &e = list->Package.Elements[i];
        if (e.Type != ACPI_TYPE_PACKAGE || e.Package.Count != (amd ? 4 : 3)) continue;
        const O *p = e.Package.Elements, *name = &p[amd ? 1 : 0], *enabled = &p[amd ? 0 : 1], *state = &p[3];
        if (!amd) {                                         // { path, enabled, { 0, { which idle state, D-state, ... } } }
            if (p[2].Type != ACPI_TYPE_PACKAGE || p[2].Package.Count != 2) continue;
            const O *d = p[2].Package.Elements;
            if (d[0].Type != ACPI_TYPE_INTEGER || d[0].Integer.Value || d[1].Type != ACPI_TYPE_PACKAGE || d[1].Package.Count < 2) continue;
            state = &d[1].Package.Elements[1];
        }
        if (name->Type != ACPI_TYPE_STRING || !name->String.Pointer || enabled->Type != ACPI_TYPE_INTEGER || state->Type != ACPI_TYPE_INTEGER) continue;
        if (!enabled->Integer.Value || !state->Integer.Value || state->Integer.Value > 4) continue;       // D0 is no demand
        out[n++] = { name->String.Pointer, (unsigned)state->Integer.Value };
    }
    return n;
}
