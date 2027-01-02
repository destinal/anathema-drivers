// SPDX-License-Identifier: MIT
// Exercise the generic P0 result without the XTX harvest-table field.
#include "../xtx_sdma_status.h"
#include <cassert>

#ifdef RADEON_P0_XTX_ONLY
#error This test needs the generic P0 layout
#endif

int main()
{
    rp_result r{};
    r.count=3; r.num_dies=1; r.ip_version=3;
    for (int i=0; i<3; ++i) {
        auto &b=r.block[i];
        b.hw_id=i ? 41+i : 11;
        b.major=i ? 6 : 11;
        b.num_base=4; b.base0=0x1260;
    }
    // Every layout check passes. Only the missing evidence must stop the read.
    assert(xtx_sdma::layout(r));
    unsigned checks=0, reads=0;
    auto current=[&] { ++checks; return true; };
    auto read=[&](unsigned) { ++reads; return 2u; };
    xtx_sdma::Snapshot out{{1,1},{1,1}};
    assert(!xtx_sdma::sample(r,0x2000,current,read,out));
    assert(!checks && !reads);
    for (int i=0; i<2; ++i) assert(!out.ring[i] && !out.indirect[i]);
}
