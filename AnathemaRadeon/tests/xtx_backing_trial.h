/* SPDX-License-Identifier: MIT */
/* The CPU test uses real xkpi_tt_alloc storage on xb_host. Its DMA tokens
 * have no meaning outside this process. Never print them or touch a device. */
#include "xtx_cpu_pair.h"

enum { PAIR_PAGES = 16, PAIR_OBJECTS = 4, ALL_PAGES = PAIR_PAGES * PAIR_OBJECTS };
_Static_assert(PAIR_PAGES <= XTT_LIMIT, "mapping trace capacity");
static struct {
	struct ttm_tt tt;
	struct xtt_trace trace;
	struct vm_page *pages[PAIR_PAGES];
	dma_addr_t dma[PAIR_PAGES];
	void *handle;
} backing[PAIR_OBJECTS];
static struct xtx_cpu_pair owned[2];
static struct ttm_pool payload_pool = { .dev = &xtt_dev };
static unsigned backing_count;
static u_long backing_base;
static const unsigned slot_order[16] = {0,13,10,7,4,1,14,11,8,5,2,15,12,9,6,3};

static unsigned backing_seq(unsigned i)
{
	return 0x58400000u | i;
}

static bool backing_valid(void)
{
	if (backing_count != PAIR_OBJECTS || xtt.tt || xtt_stray || xtt_live != ALL_PAGES ||
	    xkpi_pages_live() != backing_base + ALL_PAGES) return false;
	for (unsigned b = 0; b < PAIR_OBJECTS; ++b) {
		const struct ttm_tt *tt = &backing[b].tt;
		const struct xtx_cpu_pair *pair = &owned[b/2];
		size_t pages = 0;
		const struct xtt_trace *trace = &backing[b].trace;
		if (trace->tt != tt || trace->first != backing[b].pages[0] || trace->slots != PAIR_PAGES ||
		    trace->bad || trace->maps != PAIR_PAGES || trace->unmaps || trace->releases ||
		    tt->pages != backing[b].pages || tt->dma_address != backing[b].dma ||
		    tt->num_pages != PAIR_PAGES || tt->caching != ttm_cached || !tt->pages[0] ||
		    !backing[b].handle || xkpi_buffer_handle(tt->pages[0], &pages) != backing[b].handle ||
		    pages != PAIR_PAGES) return false;
		for (unsigned j = 0; j < PAIR_PAGES; ++j) {
			const unsigned k = slot_order[j], s = j + (b%2)*16;
			if (!tt->pages[k] || tt->pages[k] != tt->pages[0]+k ||
			    pair->dma[s] != trace->mapped[k] || pair->dma[s] != tt->dma_address[k] || pair->dma[s] != tt->pages[k]->phys_addr ||
			    !pair->page[s] || page_address(tt->pages[k]) != pair->page[s]) return false;
		}
	}
	return true;
}

static bool backing_bytes(unsigned mask)
{
	if (!backing_valid() || mask > 3) return false;
	for (unsigned i = 0; i < 2; ++i)
		if (discovery_check_pair(&owned[i], i, backing_seq(i), !!(mask & (1u << i)))) return false;
	return true;
}

/* Only used before publishing a single mapping, or after the complete
 * shutdown check below. Successful xkpi_tt_free leaves stale client slots. */
static int backing_drop(void)
{
	while (backing_count) {
		const unsigned b = backing_count-1;
		const u_long before = xkpi_pages_live();
		CHECK(!xtt.tt && !xtt_stray && xtt_live == backing_count * PAIR_PAGES &&
		    before == backing_base + backing_count * PAIR_PAGES);
		xtt = backing[b].trace;
		CHECK(xtt.baseline == before - PAIR_PAGES);
		xkpi_tt_free(&payload_pool, &backing[b].tt);
		xtt.tt = NULL;
		CHECK(!xtt.bad && xtt.releases == 1 && xtt.unmaps == PAIR_PAGES);
		memset(&backing[b], 0, sizeof(backing[b]));
		--backing_count;
		CHECK(before == xkpi_pages_live() + PAIR_PAGES);
	}
	memset(owned, 0, sizeof(owned));
	CHECK(!xtt_live && !xtt_stray && xkpi_pages_live() == backing_base);
	return 0;
}

static int backing_prepare(unsigned fail)
{
	CHECK(!backing_count && !sim.active && !sim.count && !sim.bells && !xtt.tt);
	CHECK(!xtt_live && !xtt_stray && fail <= ALL_PAGES && !linux_dma_tag_init(&xtt_dev, DMA_BIT_MASK(48)));
	backing_base = xkpi_pages_live();
	for (unsigned b = 0; b < PAIR_OBJECTS; ++b) {
		const u_long before = xkpi_pages_live();
		struct ttm_tt *tt = &backing[b].tt;
		struct xtx_cpu_pair *pair = &owned[b/2];
		*tt = (struct ttm_tt){.pages=backing[b].pages, .dma_address=backing[b].dma,
		    .num_pages=PAIR_PAGES, .caching=ttm_cached};
		/* An untouched tail must be cleared by the rollback itself. */
		for (unsigned j = 0; j < PAIR_PAGES; ++j)
			tt->dma_address[j] = (b*PAIR_PAGES + j + 1)*PAGE_SIZE;
		const int at = fail / PAIR_PAGES == b ? fail % PAIR_PAGES : PAIR_PAGES;
		xtt = (struct xtt_trace){.tt=tt, .slots=PAIR_PAGES, .fail_at=at, .baseline=before};
		int rc = xkpi_tt_alloc(&payload_pool, tt, NULL);
		backing[b].trace = xtt;
		xtt.tt = NULL;
		if (rc) {
			const bool refused = rc == -EFAULT && at < PAIR_PAGES && !xtt.bad &&
			    xtt.maps == at+1 && xtt.unmaps == at && xtt.releases == 1;
			CHECK(before == xkpi_pages_live() && !backing_drop());
			memset(&backing[b], 0, sizeof(backing[b]));
			return refused ? -EFAULT : 1;
		}
		CHECK(at == PAIR_PAGES && !xtt.bad && xtt.maps == PAIR_PAGES && !xtt.unmaps && !xtt.releases);
		++backing_count;
		CHECK(xkpi_pages_live() == before + PAIR_PAGES);
		size_t pages = 0;
		backing[b].handle = xkpi_buffer_handle(tt->pages[0], &pages);
		CHECK(backing[b].handle && pages == PAIR_PAGES);
		for (unsigned j = 0; j < PAIR_PAGES; ++j) {
			const unsigned k = slot_order[j], s = j + (b%2)*16;
			CHECK(tt->pages[k]);
			pair->page[s] = page_address(tt->pages[k]);
			pair->dma[s] = tt->dma_address[k];
			CHECK(pair->page[s] && pair->dma[s] && pair->dma[s] <= DMA_BIT_MASK(48) && !(pair->dma[s] & 4095));
			for (unsigned n = 0; n < b*16+j; ++n)
				CHECK(owned[n/32].page[n%32] != pair->page[s] && owned[n/32].dma[n%32] != pair->dma[s]);
		}
	}
	CHECK(backing_valid());
	for (unsigned i = 0; i < 2; ++i)
		discovery_seed_pair(&owned[i], i, backing_seq(i));
	CHECK(backing_bytes(0));
	return 0;
}

/* Each page must appear at its own slot exactly once, guards nowhere.
 * Reject aliases into the command, ring or writeback mappings as well. */
static bool backing_mapped(void)
{
	if (!backing_valid()) return false;
	for (unsigned i = 0; i < 2; ++i) {
		const unsigned first = VM_FIRST + i * VM_STRIDE;
		for (unsigned j = 0; j < 32; ++j) {
			const bool guard = j%16 == 0 || j%16 == 15;
			const u64 dma = owned[i].dma[j];
			if (ring_ptes[first+j] != (guard ? 0 : dma | (j < 16 ? 0x27 : 0x67))) return false;
			for (unsigned s = 0; s < VM_PAGES; ++s)
				if ((ring_ptes[s] & ~4095ULL) == dma && (guard || s != first+j)) return false;
		}
	}
	return true;
}

/* Firmware-free control. One bad mapping in each possible position, then
 * a complete retry with a changed page, stale token and wrong translation.
 * Only this control fills the RAM table by hand. The ring paths use the
 * linked GART encoder and supply the linked copy packet. */
int xtx_packet(uint32_t *, uint64_t, uint64_t);
int discovery_pairs_trial(void);
int discovery_pairs_trial(void)
{
	const u_long baseline = xkpi_pages_live();
	const u64 aperture = 0x123440000000ULL;
	for (unsigned bad = 0; bad < ALL_PAGES; ++bad) {
		CHECK(backing_prepare(bad) == -EFAULT);
		CHECK(!backing_count && !backing_valid() && xkpi_pages_live() == baseline);
		CHECK(!backing_prepare(ALL_PAGES) && backing_bytes(0));
		for (unsigned i = 0; i < 2; ++i) {
			u64 *pte = &ring_ptes[VM_FIRST + i*VM_STRIDE];
			for (unsigned j = 0; j < 32; ++j)
				if (j%16 && j%16 != 15)
					pte[j] = owned[i].dma[j] | (j < 16 ? 0x27 : 0x67);
		}
		CHECK(backing_mapped());
		const unsigned e = bad/32, s = bad%32;
		u64 *entry = &ring_ptes[VM_FIRST + e*VM_STRIDE + s];
		u64 prior = *entry;
		*entry = owned[1-e].dma[s] | (s < 16 ? 0x27 : 0x67);
		u32 words[8] = {0};
		const u64 from = aperture + 0x40000 + 0x40000*e;
		CHECK(!xtx_packet(words, from, from+0x10000));
		unsigned copied = 0;
		CHECK(!backing_mapped() && discovery_payload_trial(words, ring_ptes, aperture,
		    e, backing_seq(e), &copied, &owned[e]) && !copied && backing_bytes(0));
		*entry = prior;
		/* Exchange two payload pages on the same side of this pair.
		 * Every token is present exactly once with the right flags.
		 * Check the copy itself refuses before touching the first page. */
		if (s%16 >= 1 && s%16 <= 7) {
			u64 *other = &ring_ptes[VM_FIRST + e*VM_STRIDE + (s^15u)];
			*entry = *other;
			*other = prior;
			CHECK(!backing_mapped());
			CHECK(discovery_payload_trial(words, ring_ptes, aperture,
			    e, backing_seq(e), &copied, &owned[e]) && !copied && backing_bytes(0));
			*other = *entry;
			*entry = prior;
		}
		ring_ptes[VM_PAGES-1] = owned[e].dma[s] | 0x67;
		CHECK(!backing_mapped());
		ring_ptes[VM_PAGES-1] = 0;
		owned[e].dma[s] ^= PAGE_SIZE;
		CHECK(!backing_valid());
		owned[e].dma[s] ^= PAGE_SIZE;
		CHECK(backing_mapped() && !discovery_payload_trial(words, ring_ptes, aperture,
		    e, backing_seq(e), &copied, &owned[e]));
		CHECK(copied == 14 && backing_bytes(1u << e));
		/* First and last byte of every source, target and guard page. */
		for (unsigned off = 0; off < PAGE_SIZE; off += PAGE_SIZE-1) {
			owned[e].page[s][off] ^= 1;
			CHECK(!backing_bytes(1u << e));
			owned[e].page[s][off] ^= 1;
		}
		CHECK(backing_bytes(1u << e));
		memset(ring_ptes, 0, sizeof(ring_ptes));
		CHECK(!backing_drop() && !backing_count && !backing_valid() && xkpi_pages_live() == baseline);
	}
	printf("CPU TT pairs: 64 rollbacks and retries, 64 peer swaps, 28 within-pair swaps, 64 aliases, 64 stale tokens, 128 byte changes refused\n");
	return 0;
}
