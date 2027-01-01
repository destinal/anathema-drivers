// SPDX-License-Identifier: MIT
// A pass only binds a parsed discovery profile to a simulated provider.
// Never use it alone to authorize initialization, mapping or submission.
#ifndef XTX_IDENTITY_H
#define XTX_IDENTITY_H
#include "radeon_probe.h"

struct xtx_owner {
    uint64_t boot, nub, reset_epoch; // nonzero, opaque, never serialized
    uint16_t vendor, device;
};

struct xtx_profile {
    // No production default. Caller must independently verify these IP revisions.
    uint8_t gc, sdma, mp0, mp1;
};

struct xtx_provider {
    struct rp_mmio io;
    // Driver-owned callback must sample the provider backing io.ctx.
    // Captured files must never implement this interface in production.
    int (*snapshot)(void *, struct xtx_owner *);
};

static inline int xtx_same_owner(struct xtx_owner a, struct xtx_owner b)
{
    return a.boot && a.nub && a.reset_epoch &&
           a.vendor == 0x1002 && a.device == 0x744c &&
           a.boot == b.boot && a.nub == b.nub && a.reset_epoch == b.reset_epoch &&
           a.vendor == b.vendor && a.device == b.device;
}

// Check packet-family prerequisites separately from provider identity.
static inline int xtx_blocks_match(const struct rp_result *r, const struct xtx_profile *p)
{
    if (!p || !r || r->ip_version != 3 || r->num_dies != 1 ||
        r->count < 5 || r->count >= RP_MAX_BLOCKS) return 0;
#ifdef RADEON_P0_XTX_ONLY
    // Only this result layout distinguishes an empty table from no table.
    if (r->has_harvest_table != 1) return 0;
#endif
    const struct { uint16_t id; uint8_t major, revision; } need[] = {
        {11,11,p->gc}, {42,6,p->sdma}, {43,6,p->sdma}, {255,13,p->mp0}, {1,13,p->mp1}
    };
    for (size_t k=0; k<sizeof need/sizeof *need; ++k) {
        int seen=0;
        for (int i=0; i<r->count; ++i) {
            const struct rp_block *b=&r->block[i];
            if (b->hw_id != need[k].id) continue;
            if (seen || b->instance || b->die || b->harvest || !b->num_base ||
                b->major != need[k].major || b->minor || b->revision != need[k].revision)
                return 0;
            seen=1;
        }
        if (!seen) return 0;
    }
    return 1;
}

// rp_read_discovery can poll, read the size and enter the aperture
// before it returns. Sample the same provider at each read, including
// inside that call. Once the owner is lost, do not re-enter the provider
// even if the reader requests another word on the error path.
struct xtx_identity_source {
    struct xtx_provider provider;
    struct xtx_owner target;
    int lost;
};

static inline int xtx_identity_current(struct xtx_identity_source *s)
{
    if (s->lost) return 0;
    struct xtx_owner observed={0};
    if (!s->provider.snapshot(s->provider.io.ctx,&observed) &&
        xtx_same_owner(observed,s->target)) return 1;
    s->lost=1;
    return 0;
}

static inline uint32_t xtx_identity_read(void *ctx,uint32_t reg)
{
    struct xtx_identity_source *s=(struct xtx_identity_source *)ctx;
    return xtx_identity_current(s) ? s->provider.io.rd(s->provider.io.ctx,reg) : UINT32_MAX;
}

static inline int xtx_identity_copy(void *ctx,uint64_t pos,uint8_t *dst,size_t n)
{
    struct xtx_identity_source *s=(struct xtx_identity_source *)ctx;
    return xtx_identity_current(s) ? s->provider.io.aper(s->provider.io.ctx,pos,dst,n) : -1;
}

static inline void xtx_identity_wait(void *ctx,unsigned ms)
{
    struct xtx_identity_source *s=(struct xtx_identity_source *)ctx;
    if (!s->lost) s->provider.io.sleep_ms(s->provider.io.ctx,ms);
}

// Scratch is temporary, caller-owned, disjoint and untrusted on every return.
// Require a successful read in this call. No interface accepts saved records.
// The owner must hold its provider reference and serialize reset/detach
// throughout the check. Epochs must advance on reset and cannot be reused.
static inline int xtx_identity_matches(const struct xtx_provider *provider,
        struct xtx_owner target, const struct xtx_profile *profile,
        uint8_t *bytes, size_t capacity, struct rp_result *scratch)
{
    if (!provider || !profile || !provider->snapshot || !scratch || !bytes ||
        capacity < RP_DISCOVERY_TMR_SIZE) return 0;
    const struct rp_mmio *raw=&provider->io;
    if (!raw->ctx || !raw->rd || !raw->aper || !raw->sleep_ms || raw->wr || raw->allow_index)
        return 0;
    struct xtx_identity_source source={*provider,target,0};
    const struct rp_mmio io={&source,xtx_identity_read,NULL,xtx_identity_copy,xtx_identity_wait,0};
    uint32_t mb=0, msg=0;
    if (rp_read_discovery(&io,bytes,RP_DISCOVERY_TMR_SIZE,&mb,&msg,NULL,0)
            != RP_SRC_APERTURE) return 0;
    // A changed owner after the copy disallows even the two status
    // rereads. Equal owner samples alone cannot establish a stable window.
    if (io.rd(io.ctx,RP_mmMP0_SMN_C2PMSG_33) != msg ||
        io.rd(io.ctx,RP_mmRCC_CONFIG_MEMSIZE) != mb ||
        rp_parse_discovery(bytes,RP_DISCOVERY_TMR_SIZE,scratch,NULL,0) ||
        !xtx_blocks_match(scratch,profile)) return 0;
    return xtx_identity_current(&source);
}
#endif
