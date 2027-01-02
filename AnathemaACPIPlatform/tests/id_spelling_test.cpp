// c++ -std=c++17 -Wall -o id_spelling_test tests/id_spelling_test.cpp && ./id_spelling_test
#include "../id_spelling.h"
#include <cassert>
#include <cstdio>
#include <string>

static bool add(const std::string &list, const std::string &id) { return anAddSpelling(list.data(), list.size(), id.data(), id.size()); }

int main() {
    using namespace std::string_literals;
    const std::string panel = "APP0002\0BACKLIGHT\0"s, bus = "SMBUS\0"s;
    // the MacBookAir7,2's ids
    assert(!add(panel, "backlight"));       // the brightness stays ours
    assert(add(bus, "smbus"));
    assert(add("BACKLIGHTS\0"s, "backlights"));
    assert(add("APP0001\0SMC-HURONRIVER\0"s, "smc-huronriver"));
    // already in capitals, as on nearly every PC: nothing is added
    assert(!add(panel, "BACKLIGHT"));
    assert(!add("PNP0C0A\0"s, "PNP0C0A"));
    // some PCs
    assert(add("PNP0C14\0"s, "pnp0c14") && add("PNP0C14\0"s, "*pnp0c14") && add("PNP0C14\0"s, "*PNP0C14"));
    // once only
    assert(!add("SMBUS\0smbus\0"s, "smbus"));
    // only what ACPICA reported, the whole id
    assert(!add(panel, "smbus") && !add(panel, "back") && !add(panel, "backlight2") && !add(panel, "panel") && !add(""s, "smbus"));
    // nothing, only the star, a NUL inside, too long, a list without its last NUL
    assert(!add(panel, "") && !add(panel, "*") && !add("\0"s, "*") && !add("SMB\0"s, "smb\0us"s));
    assert(!add(std::string(300, 'A') + "\0"s, std::string(300, 'a')) && add("SMBUS"s, "smbus"));
    puts("id_spelling: ok");
}
