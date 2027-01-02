// host test: g++ -std=gnu++17 -Wall -o t lid_opened_test.cpp && ./t        with deliberate mistakes: bash lid_opened.sh
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <vector>
#include "../lid_opened.h"
struct Mac {
    bool lid;
    std::vector<int> reads;
    bool byLid() { return lid; }
    unsigned lids() { return (unsigned)reads.size(); }
    int open(unsigned i) { return reads.at(i); }
};
static bool stays(bool lid, std::vector<int> reads) { LidOpened o; Mac m{lid, reads}; return o.stay(m); }
int main() {
    assert(stays(true, {1}));                   // the lid's own sleep, and it is open again
    assert(!stays(true, {0}));                  // still closed, or closed again right after
    assert(!stays(false, {1}));                 // the menu's sleep with the lid open: sleeps
    assert(!stays(false, {0}));
    assert(!stays(true, {}) && !stays(false, {}));      // no lid
    assert(!stays(true, {-1}));                 // no usable answer
    assert(!stays(true, {1, 0}) && !stays(true, {0, 1}) && !stays(true, {1, -1}));   // one of two
    assert(stays(true, {1, 1}));
    {   // reads open for ever: awake once, then it sleeps, and only a real sleep gives the next chance
        LidOpened o; Mac m{true, {1}};
        assert(o.stay(m)); assert(!o.stay(m)); assert(!o.stay(m));
        o.slept(); assert(o.stay(m)); assert(!o.stay(m));
    }
    {   // a sleep that goes ahead uses nothing up
        LidOpened o; Mac closed{true, {0}}, none{true, {}}, menu{false, {1}}, m{true, {1}};
        assert(!o.stay(closed) && !o.stay(none) && !o.stay(menu)); assert(o.stay(m));
    }
    puts("lid_opened: ok");
}
