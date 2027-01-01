// SPDX-License-Identifier: MIT
#undef NDEBUG
// Pure host test. Deliberately never links a DRM or IOKit transport.
#include <assert.h>
#include <stdio.h>
#include "copy.h"
enum scenario { OK,PROBE,IGPU,NO_RING,NO_BLOCKS,FAIL_DEVICE,FAIL_GFX,FAIL_DMA,
    WRONG_ENGINE,MISSING_IP,MIXED_IP,WRONG_BOARD,SHORT_VM,BAD_ALIGN,
    ZERO_VM_ALIGN,LARGE_VM_ALIGN,ODD_VM_ALIGN,ALIAS,CPU_ALIAS,MAP_NULL,NO_LIST,
    RESET_AFTER_LIST,QUERY_ERROR_AFTER_LIST,HANG_AFTER_LIST,
    PREFILLED_NO_OP,PREFILLED_SHORT,NO_FENCE,MAX_FENCE,TIMEOUT,TIMEOUT_COPIED,RESET,NO_OP,SHORT_COPY,
    SOURCE_HIT,GUARD_HIT,COMMAND_HIT,UNMAP_FAIL,COUNT };
static enum scenario test;
static unsigned busy_fence(void) { return test==TIMEOUT || test==TIMEOUT_COPIED; }
static unsigned created,mapped,released,submitted,waited;
static struct drm_amdgpu_gem_va views[NOBJ];
static unsigned fail_object;
static int list_ready;
static unsigned command_byte=19;
static unsigned data_object=NOBJ, data_byte;
static int damage_before;
static unsigned alias_at=DEST, alias_of=SOURCE;
static unsigned long fail_ioctl;
// Per-object tokens deliberately unrelated to allocation order and GPU VA.
static const uint32_t handles[NOBJ]={73,11,29};
static const uint64_t offsets[NOBJ]={0x70000,0x20000,0x50000};
static uint32_t expected_handle(unsigned i) {
    assert(i<NOBJ);
    return test==ALIAS && i==alias_at ? handles[alias_of] : handles[i];
}
static _Alignas(4096) uint8_t data[NOBJ][XTX_SIZE];
static void *map_mock(int fd,uint64_t off) {
    assert(fd==7 && mapped<NOBJ && off==offsets[mapped]);
    unsigned i=mapped++;
    if (test==CPU_ALIAS && i==DEST) return data[SOURCE];
    if (test==MAP_NULL && i==IB) return NULL;
    if (i==IB) memset(data[IB],0xa5,XTX_SIZE);
    return data[i];
}
static int drop(void *p) {
    assert(released<NOBJ && p==data[released++]);
    return test==UNMAP_FAIL && released==1 ? -1 : 0;
}
static int call(int fd,unsigned long cmd,void *arg) {
    assert(fd==7);
    if (cmd==DRM_IOCTL_AMDGPU_INFO) {
        struct drm_amdgpu_info *q=arg;
        if (q->query==AMDGPU_INFO_DEV_INFO) {
            struct drm_amdgpu_info_device *d=(void*)(uintptr_t)q->return_pointer;
            assert(q->return_size==sizeof *d);
            if (test==FAIL_DEVICE) return -1;
            d->device_id=test==IGPU ? 0x13c0 : 0x744c;
            d->pci_rev=test==WRONG_BOARD ? 0 : 0xc8;
            d->family=AMDGPU_FAMILY_GC_11_0_0;
            d->virtual_address_max=test==SHORT_VM ? START_VA+NOBJ*XTX_SIZE-1 : (1ULL<<47);
            d->virtual_address_alignment=4096;
            if (test==ZERO_VM_ALIGN) d->virtual_address_alignment=0;
            if (test==LARGE_VM_ALIGN) d->virtual_address_alignment=8192;
            if (test==ODD_VM_ALIGN) d->virtual_address_alignment=3072;
        } else {
            assert(q->query==AMDGPU_INFO_HW_IP_INFO);
            struct drm_amdgpu_info_hw_ip *i=(void*)(uintptr_t)q->return_pointer;
            int gfx=q->query_hw_ip.type==AMDGPU_HW_IP_GFX;
            assert(gfx || q->query_hw_ip.type==AMDGPU_HW_IP_DMA);
            assert(q->return_size==sizeof *i && !q->query_hw_ip.ip_instance);
            if (test==(gfx ? FAIL_GFX : FAIL_DMA)) return -1;
            if (test==NO_BLOCKS) return 0;
            i->hw_ip_version_major=gfx ? 11 : (test==WRONG_ENGINE ? 5 : 6);
            i->ip_discovery_version=gfx ? 0x0b0000 : 0x060000;
            if(test==MISSING_IP) i->ip_discovery_version=0;
            if(test==MIXED_IP && gfx) i->ip_discovery_version=0x0a0300;
            i->available_rings=(!gfx && test==NO_RING) ? 0 : 1;
            i->ib_start_alignment=gfx ? 32 : 256;
            // The SDMA reply in the pinned driver uses 4. Keep an accepted 32-byte case too.
            i->ib_size_alignment=(gfx || test==PROBE) ? 32 : 4;
            if (!gfx && test==BAD_ALIGN) i->ib_size_alignment=64;
        }
    } else if (cmd==DRM_IOCTL_AMDGPU_CTX) {
        union drm_amdgpu_ctx *q=arg;
        if (q->in.op==AMDGPU_CTX_OP_ALLOC_CTX) {
            memset(views,0,sizeof views);
            list_ready=0;
            q->out.alloc.ctx_id=17;
        } else {
            assert(q->in.op==AMDGPU_CTX_OP_QUERY_STATE2 && q->in.ctx_id==17);
            memset(q,0,sizeof *q);
            if (list_ready && !submitted) {
                if (damage_before) data[IB][command_byte]^=1;
                if (data_object!=NOBJ) data[data_object][data_byte]^=1;
                // Change the data after the initial check, while reporting
                // a healthy context. Leave both guards intact.
                if (test==PREFILLED_NO_OP)
                    memcpy(data[DEST]+XTX_GUARD,data[SOURCE]+XTX_GUARD,XTX_BYTES);
                if (test==PREFILLED_SHORT) {
                    unsigned last=XTX_GUARD+XTX_BYTES-1;
                    data[DEST][last]=data[SOURCE][last];
                }
                if (test==QUERY_ERROR_AFTER_LIST) return -1; // zeroed output is invalid
                if (test==RESET_AFTER_LIST) q->out.state.flags=AMDGPU_CTX_QUERY2_FLAGS_RESET;
                if (test==HANG_AFTER_LIST) q->out.state.hangs=1;
            }
            if (waited && test==RESET) q->out.state.flags=AMDGPU_CTX_QUERY2_FLAGS_RESET;
        }
    } else if (cmd==DRM_IOCTL_AMDGPU_GEM_CREATE) {
        union drm_amdgpu_gem_create *a=arg;
        assert(a->in.bo_size==XTX_SIZE && a->in.domains==AMDGPU_GEM_DOMAIN_GTT);
        ++created;
        a->out.handle=expected_handle(created-1);
    } else if (cmd==DRM_IOCTL_AMDGPU_GEM_VA) {
        struct drm_amdgpu_gem_va *v=arg;
        assert(created>0 && created<=NOBJ);
        const unsigned i=created-1;
        assert(test!=ALIAS || i<alias_at);
        const uint32_t flags=AMDGPU_VM_PAGE_READABLE |
            (i==DEST ? AMDGPU_VM_PAGE_WRITEABLE : 0) |
            (i==IB ? AMDGPU_VM_PAGE_EXECUTABLE : 0);
        assert(v->handle==expected_handle(i) && v->operation==AMDGPU_VA_OP_MAP);
        assert(!views[i].map_size && v->flags==flags);
        const uint64_t base=START_VA+(uint64_t)i*65536;
        assert(v->offset_in_bo==(i==IB ? 0 : 4096));
        assert(v->map_size==(i==IB ? 16 : 14)*4096);
        assert(v->va_address==base+v->offset_in_bo);
        if (created==fail_object && cmd==fail_ioctl) return -1;
        views[i]=*v;
    } else if (cmd==DRM_IOCTL_AMDGPU_GEM_MMAP) {
        union drm_amdgpu_gem_mmap *m=arg;
        assert(test!=ALIAS || created<=alias_at);
        assert(created>0 && created<=NOBJ && m->in.handle==expected_handle(created-1));
        assert(views[created-1].handle==m->in.handle);
        m->out.addr_ptr=offsets[created-1]; /* Valid even on error, so only the ioctl result rejects it. */
        if (created==fail_object && cmd==fail_ioctl) return -1;
    } else if (cmd==DRM_IOCTL_AMDGPU_BO_LIST) {
        union drm_amdgpu_bo_list *l=arg;
        assert(!fail_object && created==NOBJ && mapped==NOBJ);
        assert(l->in.bo_number==3 && l->in.operation==AMDGPU_BO_LIST_OP_CREATE);
        struct drm_amdgpu_bo_list_entry *e=(void*)(uintptr_t)l->in.bo_info_ptr;
        for(unsigned i=0;i<NOBJ;i++) assert(e[i].bo_handle==handles[i]);
        if (test==NO_LIST) return -1;
        list_ready=1;
        l->out.list_handle=8;
    } else if (cmd==DRM_IOCTL_AMDGPU_CS) {
        union drm_amdgpu_cs *cs=arg;
        assert(!submitted++ && cs->in.ctx_id==17 && cs->in.num_chunks==1 && cs->in.bo_list_handle==8);
        uint64_t *addr=(void*)(uintptr_t)cs->in.chunks;
        struct drm_amdgpu_cs_chunk *chunk=(void*)(uintptr_t)*addr;
        assert(chunk->chunk_id==AMDGPU_CHUNK_ID_IB && chunk->length_dw==8);
        struct drm_amdgpu_cs_chunk_ib *ib=(void*)(uintptr_t)chunk->chunk_data;
        assert(ib->ip_type==AMDGPU_HW_IP_DMA && !ib->ring && !ib->ip_instance);
        assert(!ib->flags && ib->va_start==views[IB].va_address && ib->ib_bytes==32);
        for (unsigned j=32;j<XTX_SIZE;++j) assert(!data[IB][j]);
        cs->out.handle=test==NO_FENCE ? 0 : (test==MAX_FENCE ? UINT64_MAX : 42);
    } else if (cmd==DRM_IOCTL_AMDGPU_WAIT_CS) {
        union drm_amdgpu_wait_cs *w=arg;
        assert(submitted && !waited++ && w->in.ctx_id==17 && w->in.handle==42);
        assert(w->in.ip_type==AMDGPU_HW_IP_DMA && !w->in.ring && w->in.timeout>ticks());
        // TIMEOUT_COPIED makes the whole payload visible without completion.
        w->out.status=busy_fence();
        if (test==TIMEOUT || test==NO_OP || test==PREFILLED_NO_OP) return 0;
        uint32_t p[8]; memcpy(p,data[IB],sizeof p);
        assert(p[0]==1 && !p[2] && !p[7] && p[1]+1==XTX_BYTES);
        uint64_t a=p[3]|((uint64_t)p[4]<<32), b=p[5]|((uint64_t)p[6]<<32);
        assert(a==views[SOURCE].va_address && b==views[DEST].va_address);
        assert(p[1]+1==views[SOURCE].map_size && p[1]+1==views[DEST].map_size);
        memcpy(data[DEST]+views[DEST].offset_in_bo,data[SOURCE]+views[SOURCE].offset_in_bo,
               p[1]+1-(test==SHORT_COPY || test==PREFILLED_SHORT));
        if (test==SOURCE_HIT) data[SOURCE][1234]^=1;
        if (test==GUARD_HIT) data[DEST][XTX_SIZE-1]^=1;
        if (test==COMMAND_HIT) data[IB][command_byte]^=1;
    } else assert(0);
    return 0;
}
// Check the injection independently of the client error. The mock
// keeps the arrays available after the CPU mappings have been released.
static inline void check_prefill(uint32_t seed) {
    assert(test==PREFILLED_NO_OP || test==PREFILLED_SHORT);
    unsigned end=XTX_GUARD+XTX_BYTES;
    unsigned start=test==PREFILLED_NO_OP ? XTX_GUARD : end-1;
    for (unsigned i=0;i<XTX_SIZE;++i) {
        uint8_t source=expect_byte(i,seed);
        uint8_t dest=(i>=start && i<end) ? source : (uint8_t)(source^255);
        assert(data[SOURCE][i]==source && data[DEST][i]==dest);
    }
}
int main(void) {
    struct transport t={7,call,map_mock,drop};
    for (test=0;test<COUNT;test++) {
        created=mapped=released=submitted=waited=0;
        const char *e=run_copy(&t,test!=PROBE,0x12597631u+test);
        assert((e==NULL)==(test==OK||test==PROBE));
        if (test==SHORT_VM || test==BAD_ALIGN || test==ZERO_VM_ALIGN ||
            test==LARGE_VM_ALIGN || test==ODD_VM_ALIGN) {
            assert(e && !strcmp(e,"incompatible VM or IB alignment"));
            assert(!created && !mapped && !released);
        }
        // Count map attempts separately from the unique views requiring cleanup.
        if (test==ALIAS) {
            assert(created==2 && mapped==1 && released==1);
            assert(e && !strcmp(e,"private buffer allocation, mapping or identity failed"));
        } else if (test==CPU_ALIAS || test==MAP_NULL) {
            unsigned attempts=test==CPU_ALIAS ? 2 : 3;
            assert(created==attempts && mapped==attempts && released==attempts-1);
            assert(e && !strcmp(e,"private buffer allocation, mapping or identity failed"));
        } else {
            assert(mapped==released && (test!=PROBE||!created));
        }
        if (test==RESET_AFTER_LIST || test==QUERY_ERROR_AFTER_LIST || test==HANG_AFTER_LIST) {
            assert(list_ready && released==NOBJ && !submitted && !waited);
            assert(e && !strcmp(e,"context check failed before submission"));
        }
        if (test==PREFILLED_NO_OP || test==PREFILLED_SHORT) {
            assert(list_ready && released==NOBJ && !submitted && !waited);
            assert(e && !strcmp(e,"pre-submit content mismatch"));
            check_prefill(0x12597631u+test);
        }
        if (busy_fence()) {
            assert(e && !strcmp(e,"fence wait failed or timed out"));
            assert(submitted==1 && waited==1 && mapped==NOBJ && released==NOBJ);
            assert(!xtx_check(data[SOURCE],data[DEST],0x12597631u+test,test==TIMEOUT_COPIED));
        }
        if (test==UNMAP_FAIL) {
            assert(released==NOBJ && e && !strcmp(e,"CPU mapping release failed"));
        }
        if (test==MAX_FENCE) {
            assert(created==NOBJ && mapped==NOBJ && released==NOBJ);
            assert(e && !strcmp(e,"submission failed or missing fence"));
        }
        assert(submitted==(test==OK||test>=NO_FENCE));
        assert(waited==(test==OK||test>=TIMEOUT));
    }
    // One changed byte at either end of every source and destination
    // page, including guards. A correct copy could hide a destination hit.
    test=OK;
    for (data_object=SOURCE;data_object<=DEST;++data_object) {
        for (unsigned page=0;page<XTX_SIZE;page+=XTX_GUARD) {
            for (unsigned edge=0;edge<2;++edge) {
                data_byte=page+edge*(XTX_GUARD-1);
                created=mapped=released=submitted=waited=0;
                const char *e=run_copy(&t,1,0x12597631u);
                assert(e && !strcmp(e,"pre-submit content mismatch"));
                assert(list_ready && released==NOBJ && !submitted && !waited);
            }
        }
    }
    data_object=NOBJ;
    // Each packet byte, the first unused byte, and both ends of every
    // page. Damage at the last context check must prevent submission.
    test=COMMAND_HIT;
    for (unsigned phase=0;phase<2;++phase) {
        damage_before=phase==0;
        unsigned tried=0;
        for (command_byte=0;command_byte<XTX_SIZE;++command_byte) {
            unsigned off=command_byte%4096;
            if (command_byte>32 && off!=0 && off!=4095) continue;
            created=mapped=released=submitted=waited=0;
            const char *e=run_copy(&t,1,0x12597631u);
            assert(e && !strcmp(e,damage_before ? "pre-submit content mismatch" :
                                                "readback, source, guard or packet mismatch"));
            assert(submitted==phase && waited==phase && released==NOBJ);
            ++tried;
        }
        assert(tried==64);
    }
    // The third handle must be distinct from both preceding handles.
    test=ALIAS;
    alias_at=IB;
    for (alias_of=SOURCE;alias_of<IB;alias_of++) {
        created=mapped=released=submitted=waited=0;
        const char *e=run_copy(&t,1,0x12597631u);
        assert(e && !strcmp(e,"private buffer allocation, mapping or identity failed"));
        assert(created==3 && mapped==2 && released==2 && !submitted && !waited);
    }
    // A failed mapping ioctl must release only the preceding CPU views.
    test=OK;
    for (unsigned i=0;i<NOBJ;i++) {
        for (unsigned stage=0;stage<2;stage++) {
            created=mapped=released=submitted=waited=0;
            fail_object=i+1;
            fail_ioctl=stage ? DRM_IOCTL_AMDGPU_GEM_MMAP : DRM_IOCTL_AMDGPU_GEM_VA;
            const char *e=run_copy(&t,1,0x12597631u);
            assert(e && !strcmp(e,"private buffer allocation, mapping or identity failed"));
            assert(created==i+1 && mapped==i && released==i && !submitted && !waited);
        }
    }
    printf("Mapping failures: %u cases passed.\n",2u*NOBJ);
    printf("Host transport only: %u scenarios passed. No GPU used.\n",(unsigned)COUNT);
}
