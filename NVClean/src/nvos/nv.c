/*
 * nv.c: the nv_* functions NVIDIA's resource manager calls on its OS layer (arch/nvalloc/unix/include/nv.h), on macOS.
 *
 * System memory: wired IOKit buffers; on this platform (AMD, no DMA remapping in macOS) the device address of a page
 * is its physical address. Memory-mapped I/O is mapped with the cache mode RM asks for.
 * What a display-only driver on a desktop does not have (ACPI display methods, Tegra, NUMA, user mappings, dma-buf,
 * NVLink, vGPU) answers "not supported".
 *
 * SPDX-License-Identifier: MIT
 */
#include "nvos.h"
#include "starttimes.h"

/* ---- system memory ----------------------------------------------------------------------------------------- */
typedef struct nvc_alloc {
    NvU64 num_pages;            /* 4 KiB pages */
    NvU32 cache;                /* NV_MEMORY_* */
    int contig, physical;       /* physical: pages registered by RM, not ours */
    volatile NvS64 refs;
    NvU64 *phys;                /* per page */
    NvU64 chunk_pages;          /* pages per mk_dma chunk */
    NvU64 nchunks;
    mk_dma **chunks;
    NvU64 page_size;            /* as RM asked for it */
    struct nvc_alloc *next;     /* in kept */
    unsigned wake;              /* the wake RM last asked for it in, 0: before the first sleep */
    int first;                  /* the firmware's largest buffer, in one piece, from the first start: see held */
} nvc_alloc;

static int mk_cache_of(NvU32 t) { return t == NV_MEMORY_CACHED ? MK_CACHE_DEFAULT : t == NV_MEMORY_WRITECOMBINED ? MK_CACHE_WC : MK_CACHE_UNCACHED; }

/* A second kernel mapping of a page of RAM takes an entry from a reserve of the kernel: 3,000 on a machine with 4 GB,
 * refilled by a thread. Early in the start nothing else is used, and a kernel that finds the reserve empty panics ("Mapping
 * alias chain exhaustion"). So no larger second mapping than this: RM then gets no mapping, and the start ends with the
 * boot screen still there. */
enum { MAP_AGAIN_MAX = 1024 };

static nvc_alloc *alloc_new(NvU64 pages)
{
    nvc_alloc *a = mk_alloc(sizeof(*a));
    if (!a) return NULL;
    a->num_pages = pages;
    a->phys = mk_alloc(pages * sizeof(NvU64));
    if (!a->phys) { mk_free(a, sizeof(*a)); return NULL; }
    return a;
}

static void alloc_free(nvc_alloc *a)
{
    NvU64 i;
    if (a->chunks) {
        for (i = 0; i < a->nchunks; i++) if (a->chunks[i]) mk_dma_free(a->chunks[i]);
        mk_free(a->chunks, a->nchunks * sizeof(mk_dma *));
    }
    mk_free(a->phys, a->num_pages * sizeof(NvU64));
    mk_free(a, sizeof(*a));
}

/* ---- kept over a sleep that stops the card (nvc_sleep=1) ----
 * The wake starts the card as at boot, and RM asks for the same buffers again, two of them large (17 and 54 MB for the GSP). Minutes
 * after the start no contiguous memory of that size was free any more, and the card did not come back (rtx 3070, 2027-01-01). So what
 * RM gives back while the card is stopped stays ours until the card is lit again, and the start gets it back. It costs nothing that
 * was not taken before the sleep. */
static mk_mutex *kept_lock;
static nvc_alloc *kept;
static int keeping;
static unsigned wakes;          /* raised when the card is about to be stopped */

/* ---- held for as long as the driver runs (nvc_sleep=1 only) ----
 * RM gives the largest one (54 MB, pExternalBindata) back by itself as soon as the card has started, so the sleep finds nothing to keep.
 * In single pages it lies in 5,200 to 9,800 pieces at a wake, and every piece costs the GSP 0.07 to 0.08 ms with the screen dark (rtx 3070,
 * 2027-01-01). At the first start it was in one piece. Looking for large pieces later is no way: in a macOS that has run for a while there
 * is none of 1 MB, and the search takes 0.3 to 2.5 s (measured 2027-01-01). So the one of the first start stays, 54 MB that nobody else
 * gets, until the driver is stopped or the card given up. Without nvc_sleep=1 nothing is held. */
static int holding;
static nvc_alloc *held;
static NvU32 held_taken, held_back;     /* how often one was held for good, and given back: equal once the driver is stopped */

static void held_free(nvc_alloc *a, const char *why)
{
    const NvU64 n = a->num_pages;
    alloc_free(a);
    held_back++;
    mk_log("system memory: %llu pages held for the wakes given back: %s (%u held, %u given back)", (unsigned long long)n, why, held_taken, held_back);
}

/* 1: before the first start, when the card will be stopped for sleeps. 0: no start comes any more */
void nvc_pages_hold(int on)
{
    nvc_alloc *a;
    if (!kept_lock) {
        mk_mutex *m = on ? mk_mutex_alloc() : NULL;
        if (!m) return;
        __atomic_store_n(&kept_lock, m, __ATOMIC_RELEASE);
    }
    mk_mutex_lock(kept_lock);
    holding = on;
    a = on ? NULL : held;
    if (!on) held = NULL;
    mk_mutex_unlock(kept_lock);
    if (a) held_free(a, "no wake needs them any more");
}

/* RM has given one back. 1: it is dealt with */
static int hold(nvc_alloc *a)
{
    int yes;
    mk_mutex *l = __atomic_load_n(&kept_lock, __ATOMIC_ACQUIRE);
    if (!a->first || !l) return 0;
    mk_mutex_lock(l);
    yes = holding && !held;
    if (yes) held = a;
    mk_mutex_unlock(l);
    if (!yes) held_free(a, holding ? "one is enough" : "the driver was stopped while the card had them");
    return 1;
}

static int keep(nvc_alloc *a)
{
    int yes;
    mk_mutex *l = __atomic_load_n(&kept_lock, __ATOMIC_ACQUIRE);
    if (!l || !a->chunks || a->num_pages < 2) return 0;      /* a single page is always found */
    mk_mutex_lock(l);
    yes = keeping;
    if (yes) { a->next = kept; kept = a; }
    mk_mutex_unlock(l);
    return yes;
}

/* take 0: only whether there is one */
static nvc_alloc *kept_find(NvU64 pages, NvU64 page_size, int contig, NvU32 cache, int take)
{
    nvc_alloc **p, *a;
    mk_mutex *l = __atomic_load_n(&kept_lock, __ATOMIC_ACQUIRE);
    const unsigned how = pages > 8192 ? (unsigned)mk_boot_arg("nvc_onepage", 0) : 0;      /* to compare: 2: nothing is held, 3: at every second wake it is left where it is */
    if (!l) return NULL;
    mk_mutex_lock(l);
    for (p = &kept; (a = *p); p = &a->next)
        if (a->num_pages == pages && a->page_size == page_size && !a->contig == !contig && a->cache == cache) break;
    if (a && take) { *p = a->next; a->next = NULL; }
    if (!a && held && held->num_pages == pages && held->page_size == page_size && !contig && held->cache == cache &&
        !(how == 3 && wakes % 2)) {
        a = held;
        if (take) held = NULL;
    }
    mk_mutex_unlock(l);
    return a;
}

/* From the sleep until the card is lit again: a start now is one at a wake */
static int waking(void)
{
    int yes;
    mk_mutex *l = __atomic_load_n(&kept_lock, __ATOMIC_ACQUIRE);
    if (!l) return 0;
    mk_mutex_lock(l); yes = keeping; mk_mutex_unlock(l);
    return yes;
}

void nvc_pages_keep(int on)
{
    nvc_alloc *a;
    NvU64 used = 0, unused = 0;
    if (!kept_lock) {
        mk_mutex *m = on ? mk_mutex_alloc() : NULL;
        if (!m) return;
        __atomic_store_n(&kept_lock, m, __ATOMIC_RELEASE);
    }
    mk_mutex_lock(kept_lock);
    keeping = on;
    if (on) wakes++;
    a = on ? NULL : kept;
    if (!on) kept = NULL;
    mk_mutex_unlock(kept_lock);
    while (a) {
        nvc_alloc *n = a->next;
        *(a->wake == wakes ? &used : &unused) += a->num_pages;
        alloc_free(a);
        a = n;
    }
    /* RM itself gives the larger firmware buffer back as soon as the card has started: that one is no leftover of the sleep */
    if (used || unused) mk_log("system memory: given back: %llu pages that only this start needed, %llu pages kept over the sleep that it did not ask for",
                               (unsigned long long)used, (unsigned long long)unused);
}

/* In how many pieces a large buffer lies in physical memory. The GSP reads it itself while it boots, so this stands beside the start times */
static NvU64 pieces(const nvc_alloc *a)
{
    NvU64 i, n = 1;
    for (i = 1; i < a->num_pages; i++) n += a->phys[i] != a->phys[i - 1] + 4096;
    return n;
}

static NV_STATUS alloc_pages(nv_state_t *nv, NvU32 page_count, NvU64 page_size, NvBool contiguous,
                             NvU32 cache_type, NvU64 *pte_array, void **priv_data)
{
    nvc_alloc *a;
    mk_dma *whole = NULL;
    NvU64 i, chunk_pages;
    unsigned bits = (nv && nvc_the_dev && nvc_the_dev->dma_bits) ? nvc_the_dev->dma_bits : 64;

    if (!page_count) return NV_ERR_INVALID_ARGUMENT;
    mk_trace("nv_alloc_pages %u x %llu %s cache %u", page_count, (unsigned long long)page_size,
             contiguous ? "contig" : "scattered", cache_type);
    a = kept_find(page_count, page_size, contiguous, cache_type, 1);
    if (a) {
        for (i = 0; i < a->nchunks; i++)
            mk_memset(mk_dma_va(a->chunks[i]), 0, (i == a->nchunks - 1 ? page_count - i * a->chunk_pages : a->chunk_pages) * 4096);
        goto have;
    }
    a = alloc_new(page_count);
    if (!a) return NV_ERR_NO_MEMORY;
    a->cache = cache_type;
    a->page_size = page_size;
    a->contig = contiguous;
    /* Contiguous: one chunk. Otherwise chunks of page_size (RM's big pages must be physically contiguous inside),
     * or for 4 KiB pages one buffer of scattered pages with one kernel mapping. */
    if (contiguous) chunk_pages = page_count;
    else if (page_size > 4096) chunk_pages = page_size / 4096;
    else chunk_pages = page_count;
    /* RM maps its large buffers as a whole (the GSP firmware: 13,733 pages and 4,458 more). Across chunks that is a second
     * mapping of every page, see MAP_AGAIN_MAX. One contiguous buffer has its own mapping of everything. On RM's page
     * boundary if there is one; if not, any: the chunks are not on such a boundary either.
     * No such buffer: RM hears it, and not that it has one in pieces, which it can't map. It then asks for 4 KiB pages by itself
     * (kgspCreateRadix3, GspMsgQueuesInit, sysmemConstruct), and those are one buffer with one mapping wherever its pages lie. */
    if (!contiguous && page_size > 4096 && page_count > MAP_AGAIN_MAX) {
        /* At a wake no search: it took 0.36 to 0.97 s in 9 wakes of an rtx 3070 and found nothing in any of them (2027-01-01), with the
         * screen dark meanwhile. Who asks for more than MAP_AGAIN_MAX pages takes 4 KiB pages as well (above), and the card gets each
         * page's address. The firmware's other large buffer was kept over the sleep, in one piece, and does not come here. */
        /* nvc_onepage=1, to compare: a first start with its memory as at a wake. The smaller buffer (4,458 pages) is in one piece at both */
        const int asked = !waking() && page_count > 8192 && mk_boot_arg("nvc_onepage", 0) == 1, single = asked || waking();
        if (asked) mk_log("system memory: %u pages: nvc_onepage=1, RM asks for single pages at the first start too", page_count);
        else if (single) mk_log("system memory: %u pages: at a wake without a search, RM asks for single pages (%s)", page_count,
                                held ? "what is held is left out, to compare" : holding ? "none is held from the first start" : "nothing is held");
        else whole = mk_dma_alloc_aligned((NvU64)page_count * 4096, page_size, mk_cache_of(cache_type), bits);
        if (!single && !whole) {
            whole = mk_dma_alloc_aligned((NvU64)page_count * 4096, 4096, mk_cache_of(cache_type), bits);
            mk_log("system memory: %u pages: %s", page_count, whole ? "contiguous, not aligned" : "no contiguous buffer, RM asks for single pages");
        }
        if (!whole) { alloc_free(a); return NV_ERR_NO_MEMORY; }
        chunk_pages = page_count;
    }
    a->chunk_pages = chunk_pages;
    a->nchunks = (page_count + chunk_pages - 1) / chunk_pages;
    a->chunks = mk_alloc(a->nchunks * sizeof(mk_dma *));
    if (!a->chunks) { if (whole) mk_dma_free(whole); alloc_free(a); return NV_ERR_NO_MEMORY; }
    for (i = 0; i < a->nchunks; i++) {
        NvU64 n = (i == a->nchunks - 1) ? page_count - i * chunk_pages : chunk_pages, j;
        int contig_chunk = contiguous || page_size > 4096;
        a->chunks[i] = whole ? whole : mk_dma_alloc(n * 4096, contig_chunk, mk_cache_of(cache_type), bits);
        if (!a->chunks[i]) {
            mk_log("NVRM: system memory: %u pages (%s, chunk %llu) failed", page_count,
                   contiguous ? "contiguous" : "scattered", (unsigned long long)chunk_pages);
            mk_trace_error("nv_alloc_pages %u pages FAILED", page_count);
            alloc_free(a);
            return NV_ERR_NO_MEMORY;
        }
        for (j = 0; j < n; j++) a->phys[i * chunk_pages + j] = mk_dma_page(a->chunks[i], j);
    }
    if (whole && page_count > 8192 && holding && !wakes && mk_boot_arg("nvc_onepage", 0) != 2) {
        a->first = 1;
        held_taken++;
        mk_log("system memory: %u pages in one piece stay held for the wakes (nvc_sleep=1)", page_count);
    }
have:
    for (i = 0; i < (contiguous ? 1 : page_count); i++) pte_array[i] = a->phys[i];
    a->refs = 1;
    a->wake = wakes;
    if (page_count > MAP_AGAIN_MAX) mk_log("system memory: %u pages for the firmware in %llu pieces%s", page_count, (unsigned long long)pieces(a), a->first && wakes ? " (held since the first start)" : "");
    *priv_data = a;
    return NV_OK;
}

NV_STATUS NV_API_CALL nv_alloc_pages(nv_state_t *nv, NvU32 page_count, NvU64 page_size, NvBool contiguous,
                                     NvU32 cache_type, NvBool zeroed, NvBool unencrypted, NvS32 node_id,
                                     NvU64 *pte_array, void **priv_data)
{
    const NvU64 from = page_count > MAP_AGAIN_MAX ? mk_now_ns() : 0;
    const NV_STATUS st = alloc_pages(nv, page_count, page_size, contiguous, cache_type, pte_array, priv_data);
    if (page_count > MAP_AGAIN_MAX) times_large(from);
    return st;
}

NV_STATUS NV_API_CALL nv_free_pages(nv_state_t *nv, NvU32 page_count, NvBool contiguous, NvU32 cache_type, void *priv)
{
    nvc_alloc *a = priv;
    if (!a) return NV_OK;
    if (__atomic_sub_fetch(&a->refs, 1, __ATOMIC_ACQ_REL) == 0 && !hold(a) && !keep(a)) alloc_free(a);
    return NV_OK;
}

void NV_API_CALL nv_inc_alloc_refcount(void *priv) { __atomic_add_fetch(&((nvc_alloc *)priv)->refs, 1, __ATOMIC_ACQ_REL); }
void NV_API_CALL nv_dec_alloc_refcount(nv_state_t *nv, void *priv) { __atomic_sub_fetch(&((nvc_alloc *)priv)->refs, 1, __ATOMIC_ACQ_REL); }

void *NV_API_CALL nv_alloc_kernel_mapping(nv_state_t *nv, void *priv, NvU64 page, NvU32 offset, NvU64 size, void **pPrivate)
{
    nvc_alloc *a = priv;
    NvU64 pages, chunk = page / (a->chunk_pages ? a->chunk_pages : 1);
    *pPrivate = NULL;
    if (page >= a->num_pages) return NULL;
    pages = (offset + size + 4095) / 4096;
    /* inside one of our buffers: its own kernel mapping */
    if (!a->physical && a->chunks && (page % a->chunk_pages) + pages <= a->chunk_pages)
        return (NvU8 *)mk_dma_va(a->chunks[chunk]) + (page % a->chunk_pages) * 4096 + offset;
    /* across chunks, or registered pages: a new mapping of the pages */
    if (page + pages > a->num_pages) return NULL;
    if (a->chunks && pages > MAP_AGAIN_MAX) {
        mk_log("system memory: no second mapping of %llu pages: more than the kernel can be asked for", (unsigned long long)pages);
        return NULL;
    }
    {
        NvU8 *va = mk_map_pages(&a->phys[page], pages, mk_cache_of(a->cache));
        if (!va) return NULL;
        *pPrivate = va;
        return va + offset;
    }
}

void NV_API_CALL nv_free_kernel_mapping(nv_state_t *nv, void *priv, void *address, void *pPrivate)
{
    if (pPrivate) mk_unmap(pPrivate);
}

NV_STATUS NV_API_CALL nv_register_phys_pages(nv_state_t *nv, NvU64 *phys, NvU64 count, NvU32 cache, void **priv)
{
    nvc_alloc *a = alloc_new(count);
    NvU64 i;
    if (!a) return NV_ERR_NO_MEMORY;
    a->physical = 1;
    a->cache = cache;
    a->chunk_pages = 1;
    for (i = 0; i < count; i++) a->phys[i] = phys[i];
    a->refs = 1;
    *priv = a;
    return NV_OK;
}
void NV_API_CALL nv_unregister_phys_pages(nv_state_t *nv, void *priv) { if (priv) alloc_free(priv); }

NV_STATUS NV_API_CALL nv_get_num_phys_pages(void *priv, NvU32 *n)
{
    if (!priv || !n) return NV_ERR_INVALID_ARGUMENT;
    *n = (NvU32)((nvc_alloc *)priv)->num_pages;
    return NV_OK;
}
/* Linux returns struct page pointers; there are none here */
NV_STATUS NV_API_CALL nv_get_phys_pages(void *priv, void *pages, NvU32 *n) { return NV_ERR_NOT_SUPPORTED; }

NV_STATUS NV_API_CALL nv_alias_pages(nv_state_t *nv, NvU32 n, NvU64 ps, NvU32 contig, NvU32 cache, NvU64 guest,
                                     NvU64 *pte, NvBool carveout, void **priv) { return NV_ERR_NOT_SUPPORTED; }
/* Pages the GPU user client wired (its buffers, later IOSurfaces), described to RM as NVOS32_DESCRIPTOR_TYPE_OS_PAGE_ARRAY
 * (accel.c): *priv comes in as the user client's page list. RM gets their addresses and, as private data, a record of
 * ours like nv_register_phys_pages makes (so a kernel mapping of them works); the pages stay the user client's. */
NV_STATUS NV_API_CALL nv_register_user_pages(nv_state_t *nv, NvU64 n, NvU64 *p, void *ip, void **priv, NvBool u)
{
    const nvc_pagelist *l = priv ? *priv : NULL;
    nvc_alloc *a;
    NvU64 i;
    if (!l || l->count != n) return NV_ERR_INVALID_ARGUMENT;
    a = alloc_new(n);
    if (!a) return NV_ERR_NO_MEMORY;
    a->physical = 1;
    a->cache = NV_MEMORY_CACHED;
    a->chunk_pages = 1;
    for (i = 0; i < n; i++) p[i] = a->phys[i] = l->phys[i];
    a->refs = 1;
    *priv = a;
    return NV_OK;
}
void NV_API_CALL nv_unregister_user_pages(nv_state_t *nv, NvU64 n, void **ip, void **priv)
{
    if (priv && *priv) { alloc_free(*priv); *priv = NULL; }
}
NV_STATUS NV_API_CALL nv_register_sgt(nv_state_t *nv, NvU64 *p, NvU64 n, NvU32 c, void **priv, struct sg_table *s, void *ip, NvBool io) { return NV_ERR_NOT_SUPPORTED; }
void NV_API_CALL nv_unregister_sgt(nv_state_t *nv, struct sg_table **s, void **ip, void *priv) {}
NV_STATUS NV_API_CALL nv_register_peer_io_mem(nv_state_t *nv, NvU64 *p, NvU64 n, void **priv) { return NV_ERR_NOT_SUPPORTED; }
void NV_API_CALL nv_unregister_peer_io_mem(nv_state_t *nv, void *priv) {}
NV_STATUS NV_API_CALL nv_alloc_user_mapping(nv_state_t *nv, void *p, NvU64 i, NvU32 o, NvU64 s, NvU32 prot, NvU64 *va, void **priv) { return NV_ERR_NOT_SUPPORTED; }
void NV_API_CALL nv_free_user_mapping(nv_state_t *nv, void *p, NvU64 va, void *priv) {}

/* ---- DMA: device address == physical address --------------------------------------------------------------- */
NvBool NV_API_CALL nv_requires_dma_remap(nv_state_t *nv) { return NV_FALSE; }
void NV_API_CALL nv_set_dma_address_size(nv_state_t *nv, NvU32 bits) { if (nvc_the_dev) nvc_the_dev->dma_bits = bits; }
NV_STATUS NV_API_CALL nv_dma_map_alloc(nv_dma_device_t *d, NvU64 n, NvU64 *va, NvBool contig, NvBool cached, void **priv) { return NV_OK; }
NV_STATUS NV_API_CALL nv_dma_unmap_alloc(nv_dma_device_t *d, NvU64 n, NvU64 *va, void **priv) { return NV_OK; }
NV_STATUS NV_API_CALL nv_dma_map_mmio(nv_dma_device_t *d, NvU64 n, NvU64 *va) { return NV_OK; }
void NV_API_CALL nv_dma_unmap_mmio(nv_dma_device_t *d, NvU64 n, NvU64 va) {}
NV_STATUS NV_API_CALL nv_dma_map_peer(nv_dma_device_t *d, nv_dma_device_t *p, NvU8 bar, NvU64 n, NvU64 *va) { return NV_ERR_NOT_SUPPORTED; }
void NV_API_CALL nv_dma_unmap_peer(nv_dma_device_t *d, NvU64 n, NvU64 va) {}
NvBool NV_API_CALL nv_dma_is_map_resource_usable(nv_dma_device_t *d) { return NV_FALSE; }
void NV_API_CALL nv_dma_cache_invalidate(nv_dma_device_t *d, void *priv) {}
void NV_API_CALL nv_flush_coherent_cpu_cache_range(nv_state_t *nv, NvU64 va, NvU64 size) {}
void *NV_API_CALL nv_dma_get_dev_pagemap(NvU64 a) { return NULL; }
void NV_API_CALL nv_dma_put_dev_pagemap(void *p) {}
NV_STATUS NV_API_CALL nv_dma_import_dma_buf(nv_dma_device_t *d, struct dma_buf *b, NvBool f, NvU32 *s, struct sg_table **t, nv_dma_buf_t **o) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL nv_dma_import_from_fd(nv_dma_device_t *d, NvS32 fd, NvBool f, NvU32 *s, struct sg_table **t, nv_dma_buf_t **o) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL nv_dma_import_sgt(nv_dma_device_t *d, struct sg_table *t, struct drm_gem_object *g) { return NV_ERR_NOT_SUPPORTED; }
void NV_API_CALL nv_dma_release_dma_buf(nv_dma_buf_t *b) {}
void NV_API_CALL nv_dma_release_sgt(struct sg_table *t, struct drm_gem_object *g) {}
NV_STATUS NV_API_CALL nv_dma_init_sysmem_window_for_fabric_access(nv_state_t *nv, NvU64 a, NvU64 *b, NvU64 *c, NvBool *d) { return NV_ERR_NOT_SUPPORTED; }
void NV_API_CALL nv_dma_destroy_sysmem_window_for_fabric_access(nv_state_t *nv, NvU64 a, NvU64 b) {}
NvBool NV_API_CALL nv_grdma_pci_topology_supported(nv_state_t *nv, nv_dma_device_t *d) { return NV_FALSE; }

/* ---- the boot screen --------------------------------------------------------------------------------------- */
/* RM keeps the console it is told about mapped at the start of BAR1 (NV_IS_CONSOLE_MAPPED), so macOS's boot screen
 * keeps working while the card starts. */
void NV_API_CALL nv_get_screen_info(nv_state_t *nv, NvU64 *phys, NvU32 *w, NvU32 *h, NvU32 *depth, NvU32 *pitch, NvU64 *size)
{
    mk_screen s;
    *phys = 0; *w = *h = *depth = *pitch = 0; *size = 0;
    if (nvc_the_dev && nvc_the_dev->desc.headless) return;     /* the boot screen is another card's */
    if (!mk_boot_screen(&s)) return;
    if (!NV_IS_CONSOLE_MAPPED(nv, s.base)) {
        mk_log("boot screen at 0x%llx is not at the start of BAR1 (0x%llx): RM is not told about it",
               (unsigned long long)s.base, (unsigned long long)nv->bars[NV_GPU_BAR_INDEX_FB].cpu_address);
        mk_trace_error("boot screen 0x%llx not at BAR1 start 0x%llx: RM not told", (unsigned long long)s.base,
                       (unsigned long long)nv->bars[NV_GPU_BAR_INDEX_FB].cpu_address);
        return;
    }
    mk_trace("screen info: 0x%llx %ux%u %u bpp pitch %u", (unsigned long long)s.base, s.width, s.height, s.depth, s.pitch);
    *phys = s.base; *w = s.width; *h = s.height; *depth = s.depth; *pitch = s.pitch;
    *size = (NvU64)s.height * s.pitch;
}

/* ---- firmware ---------------------------------------------------------------------------------------------- */
const void *NV_API_CALL nv_get_firmware(nv_state_t *nv, nv_firmware_type_t type, nv_firmware_chip_family_t family,
                                        const void **data, NvU32 *size)
{
    /* The family RM derives from PMC_BOOT_42 must be the one the card was taken as (family.c): Turing's TU10X/TU11X
     * with gsp_tu10x, Blackwell's GB20X, Ampere's GA10X or Ada's AD10X with gsp_ga10x (nv-firmware.h). */
    int want = nvc_the_dev ? nvc_the_dev->desc.family : NVC_FAMILY_NONE;
    int ok = (family == NV_FIRMWARE_CHIP_FAMILY_TU10X || family == NV_FIRMWARE_CHIP_FAMILY_TU11X) ? want == NVC_FAMILY_TURING
           : family == NV_FIRMWARE_CHIP_FAMILY_GB20X ? want == NVC_FAMILY_GB20X
           : family == NV_FIRMWARE_CHIP_FAMILY_GA10X ? want == NVC_FAMILY_GA10X_AD10X
           : family == NV_FIRMWARE_CHIP_FAMILY_AD10X ? want == NVC_FAMILY_AD10X
           : 0;
    if (!ok) {
        mk_log("firmware: chip family %d does not match the card's (%s): refused", (int)family, nvc_family_name(want));
        mk_trace_error("nv_get_firmware: chip family %d, card taken as %s: refused", (int)family, nvc_family_name(want));
        return NULL;
    }
    mk_trace("nv_get_firmware type %d family %d", (int)type, (int)family);
    if (!nvc_fw_get(type, family, data, size)) return NULL;
    return *data;   /* the handle is the image itself */
}
void NV_API_CALL nv_put_firmware(const void *h) {}

/* ---- timers ------------------------------------------------------------------------------------------------ */
struct nv_nano_timer { mk_timer *t; nv_state_t *nv; void *event; };

static void nano_fire(void *arg)
{
    struct nv_nano_timer *n = arg;
    rm_run_nano_timer_callback(NULL, n->nv, n->event);
}
void NV_API_CALL nv_create_nano_timer(nv_state_t *nv, void *event, nv_nano_timer_t **out)
{
    struct nv_nano_timer *n = mk_alloc(sizeof(*n));
    *out = NULL;
    if (!n) return;
    n->nv = nv; n->event = event;
    n->t = mk_timer_alloc(nano_fire, n);
    if (!n->t) { mk_free(n, sizeof(*n)); return; }
    *out = n;
}
void NV_API_CALL nv_start_nano_timer(nv_state_t *nv, nv_nano_timer_t *n, NvU64 ns) { if (n) mk_timer_arm(n->t, (ns + 999) / 1000); }
void NV_API_CALL nv_cancel_nano_timer(nv_state_t *nv, nv_nano_timer_t *n) { if (n) mk_timer_cancel(n->t); }
void NV_API_CALL nv_destroy_nano_timer(nv_state_t *nv, nv_nano_timer_t *n)
{
    if (!n) return;
    mk_timer_cancel_wait(n->t);     /* as hrtimer_cancel: a callback still running uses n */
    mk_timer_free(n->t);
    mk_free(n, sizeof(*n));
}

/* robust-channel watchdog: once a second, as on Linux */
static void rc_fire(void *arg)
{
    nvc_dev *d = arg;
    if (!d->rc_running) return;
    rm_run_rc_callback(NULL, &d->nv);
    nvc_card_figures(0);
    if (d->rc_running) mk_timer_arm(d->rc_timer, 1000000);
}
NvS32 NV_API_CALL nv_start_rc_timer(nv_state_t *nv)
{
    nvc_dev *d = (nvc_dev *)nv;
    if (d->rc_running) return -1;
    if (!d->rc_timer) d->rc_timer = mk_timer_alloc(rc_fire, d);
    if (!d->rc_timer) return -1;
    d->rc_running = 1;
    mk_timer_arm(d->rc_timer, 1000000);
    return 0;
}
NvS32 NV_API_CALL nv_stop_rc_timer(nv_state_t *nv)
{
    nvc_dev *d = (nvc_dev *)nv;
    if (!d->rc_running) return -1;
    d->rc_running = 0;
    if (d->rc_timer) mk_timer_cancel(d->rc_timer);
    return 0;
}

/* ---- devices ----------------------------------------------------------------------------------------------- */
static nv_state_t ctl_state;
nv_state_t *NV_API_CALL nv_get_ctl_state(void) { return &ctl_state; }
nv_state_t *NV_API_CALL nv_get_adapter_state(NvU32 domain, NvU8 bus, NvU8 slot)
{
    nvc_dev *d = nvc_the_dev;
    if (d && d->nv.pci_info.domain == domain && d->nv.pci_info.bus == bus && d->nv.pci_info.slot == slot) return &d->nv;
    return NULL;
}
NvU32 NV_API_CALL nv_get_dev_minor(nv_state_t *nv) { return 0; }
NvBool NV_API_CALL nv_match_gpu_os_info(nv_state_t *nv, void *os_info) { return NV_FALSE; }
NvBool NV_API_CALL nv_is_gpu_accessible(nv_state_t *nv) { return NV_TRUE; }

/* events and files belong to user-space clients, which this version has none of */
void NV_API_CALL nv_post_event(nv_event_t *e, NvHandle h, NvU32 i, NvU32 d, NvU16 s, NvBool dl) {}
NvS32 NV_API_CALL nv_get_event(nv_file_private_t *f, nv_event_t *e, NvU32 *p) { return -1; }
nv_file_private_t *NV_API_CALL nv_get_file_private(NvS32 fd, void **os) { return NULL; }
void NV_API_CALL nv_put_file_private(void *p) {}
nv_state_t *NV_API_CALL nv_get_state_ptr_from_nvfp(nv_file_private_t *f) { return NULL; }
nv_alloc_mapping_list_node_t **NV_API_CALL nv_acquire_file_va(nv_file_private_t *f, NvBool w) { return NULL; }
void NV_API_CALL nv_release_file_va(nv_file_private_t *f, NvBool w) {}
void NV_API_CALL nv_acquire_mmap_lock(nv_state_t *nv) {}
void NV_API_CALL nv_release_mmap_lock(nv_state_t *nv) {}
NvBool NV_API_CALL nv_get_all_mappings_revoked_locked(nv_state_t *nv) { return NV_TRUE; }
void NV_API_CALL nv_set_safe_to_mmap_locked(nv_state_t *nv, NvBool s) {}
NV_STATUS NV_API_CALL nv_revoke_gpu_mappings(nv_state_t *nv) { return NV_OK; }
NV_STATUS NV_API_CALL nv_acquire_fabric_mgmt_cap(int fd, int *dup) { return NV_ERR_NOT_SUPPORTED; }
nv_cap_t *nvidia_caps_root = NULL;

/* ---- power ------------------------------------------------------------------------------------------------- */
NvBool NV_API_CALL nv_dynamic_power_available(nv_state_t *nv) { return NV_FALSE; }
NV_STATUS NV_API_CALL nv_indicate_idle(nv_state_t *nv) { return NV_OK; }
NV_STATUS NV_API_CALL nv_indicate_not_idle(nv_state_t *nv) { return NV_OK; }
void NV_API_CALL nv_idle_holdoff(nv_state_t *nv) {}
void NV_API_CALL nv_allow_runtime_suspend(nv_state_t *nv) {}
void NV_API_CALL nv_disallow_runtime_suspend(nv_state_t *nv) {}
void NV_API_CALL nv_audio_dynamic_power(nv_state_t *nv) {}
NvBool NV_API_CALL nv_is_chassis_notebook(void) { return NV_FALSE; }
NvBool NV_API_CALL nv_platform_supports_s0ix(void) { return NV_FALSE; }
NvBool NV_API_CALL nv_s2idle_pm_configured(void) { return NV_FALSE; }

/* ---- ACPI: Apple's ACPI is not driven by this driver; RM falls back to the VBIOS and PCI ROM ----------------- */
void NV_API_CALL nv_acpi_methods_init(NvU32 *handles) { if (handles) *handles = 0; }
void NV_API_CALL nv_acpi_methods_uninit(void) {}
NV_STATUS NV_API_CALL nv_acpi_method(NvU32 a, NvU32 b, NvU32 c, void *d, NvU16 e, NvU32 *f, void *g, NvU16 *h) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL nv_acpi_dsm_method(nv_state_t *nv, NvU8 *a, NvU32 b, NvBool c, NvU32 d, void *e, NvU16 f, NvU32 *g, void *h, NvU16 *i) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL nv_acpi_ddc_method(nv_state_t *nv, void *a, NvU32 *b, NvBool c) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL nv_acpi_dod_method(nv_state_t *nv, NvU32 *a, NvU32 *b) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL nv_acpi_rom_method(nv_state_t *nv, NvU32 *a, NvU32 *b) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL nv_acpi_mux_method(nv_state_t *nv, NvU32 *a, NvU32 b, const char *c) { return NV_ERR_NOT_SUPPORTED; }
/* RM asks this at its start, and only on a laptop's card (osinit.c, b_mobile_config_enabled). Without an answer such a card
 * runs as on battery (seen on an RTX 3050 Ti Laptop). perf.c tells RM when it changes, as NVIDIA's nv-acpi.c does. */
NV_STATUS NV_API_CALL nv_acpi_get_powersource(NvU32 *a) { *a = nvc_power_asked(); return NV_OK; }
NvBool NV_API_CALL nv_acpi_is_battery_present(void) { return NV_FALSE; }
NV_STATUS NV_API_CALL nv_acpi_d3cold_dsm_for_upstream_port(nv_state_t *nv, NvU8 *a, NvU32 b, NvU32 c, NvU32 *d) { return NV_ERR_NOT_SUPPORTED; }

/* ---- the rest: Tegra/SoC, NUMA, clocks, UVM, I2C adapters, CXL, tracing ----------------------------------- */
void *NV_API_CALL nv_i2c_add_adapter(nv_state_t *nv, NvU32 port) { return NULL; }
void NV_API_CALL nv_i2c_del_adapter(nv_state_t *nv, void *a) {}
void NV_API_CALL nv_schedule_uvm_isr(nv_state_t *nv) {}
NV_STATUS NV_API_CALL nv_schedule_uvm_drain_p2p(NvU8 *uuid) { return NV_ERR_NOT_SUPPORTED; }
void NV_API_CALL nv_schedule_uvm_resume_p2p(NvU8 *uuid) {}
NV_STATUS NV_API_CALL nv_get_device_memory_config(nv_state_t *nv, NvU64 *a, NvU64 *b, NvU64 *c, NvU64 *d, NvU32 *e, NvS32 *f) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL nv_get_egm_info(nv_state_t *nv, NvU64 *a, NvU64 *b, NvS32 *c) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL nv_get_carveout_info(NvU64 *a, NvU64 *b) { return NV_ERR_NOT_SUPPORTED; }
void NV_API_CALL nv_get_updated_emu_seg(NvU32 *start, NvU32 *end) {}
NV_STATUS NV_API_CALL nv_get_syncpoint_aperture(NvU32 a, NvU64 *b, NvU64 *c, NvU32 *d) { return NV_ERR_NOT_SUPPORTED; }
void NV_API_CALL nv_get_disp_smmu_stream_ids(nv_state_t *nv, NvU32 *iso, NvU32 *niso) { *iso = nv->iommus.dispIsoStreamId; *niso = nv->iommus.dispNisoStreamId; }
nv_soc_irq_type_t NV_API_CALL nv_get_current_irq_type(nv_state_t *nv) { return (nv_soc_irq_type_t)0; }
void NV_API_CALL nv_control_soc_irqs(nv_state_t *nv, NvBool on) {}
NV_STATUS NV_API_CALL nv_enable_clk(nv_state_t *nv, TEGRASOC_WHICH_CLK c) { return NV_ERR_NOT_SUPPORTED; }
void NV_API_CALL nv_disable_clk(nv_state_t *nv, TEGRASOC_WHICH_CLK c) {}
NV_STATUS NV_API_CALL nv_get_max_freq(nv_state_t *nv, TEGRASOC_WHICH_CLK c, NvU32 *f) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL nv_set_freq(nv_state_t *nv, TEGRASOC_WHICH_CLK c, NvU32 f) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL nv_imp_get_import_data(TEGRA_IMP_IMPORT_DATA *d) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL nv_imp_get_uefi_data(nv_state_t *nv, NvU32 *a, NvU32 *b) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL nv_imp_icc_set_bw(nv_state_t *nv, NvU32 a, NvU32 b) { return NV_ERR_NOT_SUPPORTED; }
NvBool NV_API_CALL nv_pci_tegra_pm_init(nv_state_t *nv) { return NV_FALSE; }
void NV_API_CALL nv_pci_tegra_pm_deinit(nv_state_t *nv) {}
NV_STATUS NV_API_CALL nv_tegra_dce_register_ipc_client(NvU32 a, void *b, nvTegraDceClientIpcCallback c, NvU32 *d) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL nv_tegra_dce_client_ipc_send_recv(NvU32 a, void *b, NvU32 c) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL nv_tegra_dce_unregister_ipc_client(NvU32 a) { return NV_ERR_NOT_SUPPORTED; }
NvU32 NV_API_CALL nv_tegra_get_rm_interface_type(NvU32 a) { return 0; }
void NV_API_CALL nv_pci_cxl_set_caching(nv_state_t *nv, NvBool on) {}
NV_STATUS NV_API_CALL nv_pci_read_gpu_pdi_from_dvsec(nv_state_t *nv, NvU64 *pdi) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS NV_API_CALL nv_emit_tracepoint_gpu_op_event(nv_state_t *nv, const nv_gpu_op_event_t *e) { return NV_OK; }
