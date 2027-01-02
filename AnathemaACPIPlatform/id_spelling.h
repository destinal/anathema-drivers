// The ids of an ACPI device as its firmware spells them. Plain C++, tested on the host (tests/id_spelling_test.cpp). Copyright Anathema.
#pragma once
#include <stddef.h>
#include <string.h>

// ACPICA hands out every _HID and _CID in capitals and without a leading '*'. Macs have ids in small letters ("smbus", "backlight"), and
// Apple's drivers ask for exactly those. So "compatible" gets the firmware's spelling too, after the capital one.
// "backlight" alone stays in capitals. A display looks for its brightness below the first service that answers to that name (IODisplay.cpp,
// IODisplay::start), and on a Mac that has to remain AnathemaPlatform's: the firmware's device of that name has Apple's driver, which
// nobody has tried here on a real Mac, or none at all.
// `list` is "compatible" so far: texts with a NUL after each. Whether `id`, `len` characters without a NUL, has to be added to it.
static inline bool anAddSpelling(const char *list, size_t size, const char *id, size_t len) {
    if (!len || len > 255 || memchr(id, 0, len)) return false;
    if (len == 9 && !memcmp(id, "backlight", len)) return false;
    bool capitals = false;
    size_t skip = id[0] == '*';
    for (size_t at = 0; at < size;) {
        size_t n = strnlen(list + at, size - at);
        if (n == len && !memcmp(list + at, id, len)) return false;
        bool same = n == len - skip;
        for (size_t i = 0; same && i < n; i++) {
            char c = id[skip + i];
            if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
            same = list[at + i] == c;
        }
        capitals |= same && n;
        at += n + 1;
    }
    return capitals;      // never an id that ACPICA did not report
}
