// SPDX-License-Identifier: MIT
// Mock callbacks only. Revisions deliberately invented for the test.
#include "xtx_identity.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const struct xtx_owner target={44,88,2,0x1002,0x744c};
static const struct xtx_profile profile={2,4,6,8};
static struct mock {
    struct xtx_owner owner;
    unsigned reads, snapshots, status, lose_at, stalls, polls, change_at;
    uint32_t ready[2], mb[2];
    int no_window, reset, corrupt;
    uint8_t table[RP_DISCOVERY_TMR_SIZE];
} m;
static void put(uint8_t *p, unsigned v) { p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); }
static unsigned sum(const uint8_t *p, size_t n) {
    unsigned s=0;
    while (n--) s+=*p++;
    return s;
}
// Five single-segment blocks followed by an optional v3 harvest table.
static void exclusions(int present, unsigned id, unsigned instance) {
    uint8_t *b=m.table, *h=b+240;
    const unsigned end=present ? 376 : 240;
    memset(h,0,136);
    if (present) {
        memcpy(h,"HARV",4); put(h+4,1); put(h+8,id); h[10]=(uint8_t)instance;
    }
    put(b+28,present ? 240 : 0); put(b+30,sum(h,136)); put(b+32,present ? 136 : 0);
    put(b+10,end); put(b+8,sum(b+10,end-10));
}
static const unsigned ids[]={11,42,255,1,43};
static void fixture(void) {
    memset(&m,0,sizeof m);
    m.owner=target;
    m.ready[0]=m.ready[1]=0x80000000u;
    m.mb[0]=m.mb[1]=24560;
    uint8_t *b=m.table, *ip=b+96, *die=ip+80;
    put(b,0x1407); put(b+2,0x2821); put(b+4,1);
    put(b+12,96); put(b+16,144);
    put(ip,0x5049); put(ip+2,0x5344); put(ip+4,3); put(ip+6,144);
    put(ip+12,1); put(ip+16,176); put(die+2,5);
    const unsigned majors[]={11,6,13,13,6}, revisions[]={2,4,6,8,4};
    for (unsigned i=0;i<5;++i) {
        uint8_t *e=die+4+12*i;
        put(e,ids[i]); e[3]=1; e[4]=majors[i]; e[6]=revisions[i]; e[9]=i+1;
    }
    put(b+14,sum(ip,144));
    exclusions(1,0,0);
}
static int snap(void *ctx, struct xtx_owner *out) {
    struct mock *s=ctx;
    *out=s->owner;
    if (s->reset==3 && s->snapshots==3) ++out->nub;
    return ++s->snapshots==s->lose_at;
}
static uint32_t rd(void *ctx,uint32_t reg) {
    assert(ctx==&m && m.reads<=1 && m.status/2==m.reads);
    assert(m.snapshots==m.polls+m.status+m.reads+1);
    if (m.polls<m.stalls) {
        assert(!m.reads && !m.status && reg==RP_mmMP0_SMN_C2PMSG_33);
        return 0;
    }
    // The reader still samples the size after its last unsuccessful
    // poll. No aperture or post-copy checks may follow that read.
    if (m.polls==1000) {
        assert(reg==RP_mmRCC_CONFIG_MEMSIZE && !m.status && !m.reads);
        ++m.status;
        return m.mb[0];
    }
    if (m.change_at==m.status+1) ++m.owner.nub;
    if (!(m.status++ & 1)) {
        assert(reg==RP_mmMP0_SMN_C2PMSG_33);
        return m.ready[m.reads];
    }
    assert(reg==RP_mmRCC_CONFIG_MEMSIZE);
    if (m.reads && m.reset==2) ++m.owner.reset_epoch;
    return m.mb[m.reads];
}
static int aper(void *ctx,uint64_t pos,uint8_t *buf,size_t len) {
    struct mock *s=ctx;
    assert(s==&m && !s->reads && s->status==2 && s->snapshots==s->polls+3);
    assert(pos==((uint64_t)s->mb[0]<<20)-RP_DISCOVERY_TMR_OFFSET && len==sizeof s->table);
    if (s->mb[0]<24512 || s->mb[0]>24576 || s->mb[0]%16) return -1;
    s->reads++;
    if (s->no_window) return -1;
    memcpy(buf,s->table,len);
    if (s->corrupt) buf[190]^=1;
    if (s->reset==1) s->owner.reset_epoch++;
    return 0;
}
static void wr(void *ctx,uint32_t reg,uint32_t val) {
    (void)ctx; (void)reg; (void)val; assert(0);
}
static void mock_wait(void *ctx,unsigned ms) {
    assert(ctx==&m && ms==1 && m.polls<m.stalls);
    ++m.polls;
}
static struct xtx_provider prov={{&m,rd,NULL,aper,mock_wait,0},snap};
static uint8_t buf[RP_DISCOVERY_TMR_SIZE];
static struct rp_result scratch;
static int check(void) {
    return xtx_identity_matches(&prov,target,&profile,buf,sizeof buf,&scratch);
}
int main(void) {
    fixture();
    assert(check() && m.reads==1 && m.snapshots==6 && m.status==4);
    const struct rp_result valid=scratch;
    // Even with a prior successful record in scratch, reading must succeed again.
    fixture(); m.no_window=1; assert(!check());
    fixture(); m.corrupt=1; assert(!check());
    // Advertise a sixth block just beyond the IP table. Both checksums
    // still match and all five expected blocks fit before the error.
    fixture();
    put(m.table+176+2,6);
    put(m.table+14,sum(m.table+96,144));
    exclusions(1,0,0);
    memset(scratch.block,0,sizeof scratch.block);
    scratch.count=valid.count;
    assert(!check() && m.reads==1 && m.status==4 && m.snapshots==5);
    assert(!scratch.count);
    for (int i=0; i<5; ++i) {
        assert(scratch.block[i].hw_id==ids[i]);
        assert(scratch.block[i].base0==valid.block[i].base0);
    }
    char error[64]={0};
    assert(rp_parse_discovery(buf,sizeof buf,&scratch,error,sizeof error)==-22);
    assert(!strcmp(error,"ip entry outside the ip table"));
    fixture(); m.reset=1; assert(!check() && m.snapshots==4 && m.status==2);
    fixture(); m.reset=2; assert(!check() && m.snapshots==6 && m.status==4);
    fixture(); m.reset=3; assert(!check() && m.snapshots==4 && m.status==2);
    // Ready, size, copy, both rereads and final publication. The
    // underlying reader asks for size even after a failed ready read.
    const unsigned status_before[]={0,1,2,2,3,4};
    for (unsigned fail=1; fail<=6; ++fail) {
        fixture(); m.lose_at=fail;
        assert(!check() && m.snapshots==fail && m.status==status_before[fail-1]);
        assert(m.reads==(fail>3));
    }
    for (unsigned word=1; word<=4; ++word) {
        fixture(); m.change_at=word;
        assert(!check() && m.status==word && m.reads==(word>2));
        assert(m.snapshots==word+m.reads+1);
    }
    fixture(); m.stalls=3;
    assert(check() && m.polls==3 && m.snapshots==9 && m.status==4 && m.reads==1);
    for (unsigned fail=2; fail<=4; ++fail) {
        fixture(); m.stalls=3; m.lose_at=fail;
        assert(!check() && m.polls==fail-1 && m.snapshots==fail && !m.status && !m.reads);
    }
    fixture(); m.stalls=999;
    assert(check() && m.polls==999 && m.snapshots==1005 && m.status==4 && m.reads==1);
    fixture(); m.stalls=1000;
    assert(!check() && m.polls==1000 && m.snapshots==1001 && m.status==1 && !m.reads);
    fixture(); m.stalls=1000; m.lose_at=1001;
    assert(!check() && m.polls==1000 && m.snapshots==1001 && !m.status && !m.reads);
    fixture(); m.ready[0]=UINT32_MAX; assert(!check() && !m.reads);
    fixture(); m.mb[0]=0; assert(!check() && !m.reads);
    fixture(); m.mb[0]=UINT32_MAX; assert(!check() && !m.reads);
    for (unsigned mb=24511; mb<=24577; ++mb) {
        fixture(); m.mb[0]=m.mb[1]=mb;
        assert(check()==(mb%16==0) && m.reads==(mb%16==0));
    }
    // Accept any stable ready word, but catch a change with bit 31 still set.
    fixture(); m.ready[0]=m.ready[1]=0x80000001u; assert(check());
    const uint32_t changed[]={0,UINT32_MAX,0x80000001u};
    for (unsigned i=0; i<3; ++i) {
        fixture(); m.ready[1]=changed[i];
        assert(!check() && m.reads==1 && m.status==3 && m.snapshots==4);
        fixture(); m.mb[1]=i==2 ? 24576 : changed[i];
        assert(!check() && m.reads==1 && m.status==4 && m.snapshots==5);
    }
    fixture(); exclusions(0,0,0);
#ifdef RADEON_P0_XTX_ONLY
    assert(!check() && !scratch.has_harvest_table);
#else
    // The generic ABI cannot establish availability from a clear flag.
    assert(check());
#endif
    for (unsigned i=0; i<5; ++i) {
        fixture(); exclusions(1,ids[i],0);
        assert(!check() && scratch.block[i].harvest);
        fixture(); exclusions(1,ids[i],1); assert(check());
    }
    fixture(); m.owner.boot++; assert(!check() && !m.reads);
    fixture(); m.owner.nub++; assert(!check() && !m.reads);
    fixture(); m.owner.reset_epoch++; assert(!check() && !m.reads);
    fixture(); m.owner.device=0x13c0; assert(!check() && !m.reads);
    fixture(); m.owner.vendor=0x10de; assert(!check() && !m.reads);
    fixture(); m.owner.boot=0; assert(!xtx_same_owner(m.owner,m.owner));
    fixture(); m.owner.nub=0; assert(!xtx_same_owner(m.owner,m.owner));
    fixture(); m.owner.reset_epoch=0; assert(!xtx_same_owner(m.owner,m.owner));
    fixture(); prov.io.allow_index=1; assert(!check()); prov.io.allow_index=0;
    prov.io.wr=wr; assert(!check()); prov.io.wr=NULL;
    assert(!xtx_identity_matches(NULL,target,&profile,buf,sizeof buf,&scratch));
    assert(!xtx_identity_matches(&prov,target,NULL,buf,sizeof buf,&scratch));
    assert(!xtx_identity_matches(&prov,target,&profile,buf,sizeof buf-1,&scratch));
    assert(!xtx_blocks_match(NULL,&profile));
    struct rp_result r=valid;
    r.num_dies=2; assert(!xtx_blocks_match(&r,&profile));
    r=valid; r.count=4; assert(!xtx_blocks_match(&r,&profile));
#ifdef RADEON_P0_XTX_ONLY
    r=valid; r.has_harvest_table=2; assert(!xtx_blocks_match(&r,&profile));
#endif
    r=valid; r.count=RP_MAX_BLOCKS; assert(!xtx_blocks_match(&r,&profile));
    r=valid; r.ip_version=4; assert(!xtx_blocks_match(&r,&profile));
    for (int i=0;i<5;++i) {
        r=valid; r.block[i].revision++; assert(!xtx_blocks_match(&r,&profile));
        r=valid; r.block[i].harvest=1; assert(!xtx_blocks_match(&r,&profile));
        r=valid; r.block[i].num_base=0; assert(!xtx_blocks_match(&r,&profile));
        r=valid; r.block[i].instance=1; assert(!xtx_blocks_match(&r,&profile));
        r=valid; r.block[i].die=1; assert(!xtx_blocks_match(&r,&profile));
        r=valid; r.block[i].major++; assert(!xtx_blocks_match(&r,&profile));
        r=valid; r.block[i].minor=1; assert(!xtx_blocks_match(&r,&profile));
        r=valid; r.block[i].hw_id=12; assert(!xtx_blocks_match(&r,&profile));
        r=valid; r.block[5]=r.block[i]; r.count=6; assert(!xtx_blocks_match(&r,&profile));
        r.block[5].instance=1; assert(!xtx_blocks_match(&r,&profile));
    }
    puts("XTX mock identity: owner, status, aperture, paired engines and exclusions passed");
    return 0;
}
