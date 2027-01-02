/* SPDX-License-Identifier: MIT */
/* Userspace only. Replace the SDMA object in this binary to get its
 * file-local operations. No firmware, PCI device, MMIO or job submission. */
#include "sdma_v6_0.c"
#include "ih_v6_0.h"
#include "nbio_v4_3.h"

int xkpi_init(int);
#define CHECK(c) do { if (!(c)) { printf("IH6 test failed at %d: %s\n", __LINE__, #c); return 1; } } while (0)

enum { CLIENT = SOC21_IH_CLIENTID_GFX, TRAP_ID = GFX_11_0_0__SRCID__SDMA_TRAP };
_Static_assert(CLIENT == 10 && TRAP_ID == 49, "GFX11 SDMA vectors");

static struct amdgpu_device card;
_Static_assert(AMDGPU_NAVI10_DOORBELL_IH == 0x178, "SOC21 IH slot");
static u32 cell[] = {0x12345678, 0, 0x87654321};
static unsigned writes;
static struct dma_fence *pending[2];
static u32 packet[2][8], wb[2], slots[32], head, tail;
static bool expect_empty;
static unsigned queued, consumed, wraps, errors, first, acknowledgements;

static int check_pair(unsigned mask);

static int init_ring(unsigned i)
{
	struct amdgpu_ring *r = &card.sdma.instance[i].ring;
	card.rings[i] = r;
	r->adev = &card;
	r->idx = i;
	r->num_hw_submission = 2;
	r->ring = packet[i];
	r->buf_mask = r->ptr_mask = 7;
	r->count_dw = 6;
	r->fence_cpu_addr = &wb[i];
	r->fence_gpu_addr = 0x123400000000ULL + 4*i; /* packet data only */
	CHECK(!amdgpu_fence_driver_init_ring(r));
	CHECK(!amdgpu_fence_driver_start_ring(r, &card.sdma.trap_irq, AMDGPU_SDMA_IRQ_INSTANCE0 + i));
	return 0;
}

#include "xtx_irq_trial.h"

u32 __wrap_amdgpu_device_rreg(struct amdgpu_device *d, u32 reg, u32 flags)
{
	u32 word;
	if (trap_io(d, reg, flags, &word, false)) return word;
	++errors;
	return 0;
}

void __wrap_amdgpu_device_wreg(struct amdgpu_device *d, u32 reg, u32 value, u32 flags)
{
	if (trap_io(d, reg, flags, &value, true)) return;
	++errors;
}

/* No 64-bit producer doorbell belongs in this IRQ-only fixture. */
void __wrap_amdgpu_mm_wdoorbell64(struct amdgpu_device *d, u32 index, u64 value)
{
	++errors;
}

/* The decoder takes 32-byte vectors and advances a byte offset. */
static void enqueue(unsigned client, unsigned source, unsigned ring_id)
{
	if (queued - consumed >= 3 || tail >= sizeof slots || (tail & 31)) {
		++errors;
		return;
	}
	slots[tail/4] = cpu_to_le32(client | (source << 8) | (ring_id << 16));
	slots[tail/4+1] = cpu_to_le32(++queued);
	tail = (tail + 32) & (sizeof slots - 1);
}

/* The first valid trap must retire only its own fence. Append a second
 * trap during acknowledgement. One process call must handle both. */
void __wrap_amdgpu_mm_wdoorbell(struct amdgpu_device *d, u32 index, u32 value)
{
	/* Linked IH6 publishes a byte offset to RAM, then a 32-bit doorbell.
	 * Two vectors, empty pass, two singles, trap and restart, last pair. */
	static const u32 offsets[] = {64, 64, 96, 0, 32, 64, 0};
	struct amdgpu_ih_ring *ih = &card.irq.ih;
	if (d != &card || card.rmmio || card.doorbell.cpu_addr || !card.no_hw_access ||
	    !ih->enabled || !ih->use_doorbell || ih->doorbell_index != index || index != 0x2f0 ||
	    ih->wptr_cpu != &tail || ih->rptr_cpu != &cell[1] || value != cell[1] || value != ih->rptr ||
	    ih->ring != slots || ih->ring_size != sizeof slots || ih->ptr_mask != sizeof slots - 1 ||
	    cell[0] != 0x12345678 || cell[2] != 0x87654321 ||
	    writes >= ARRAY_SIZE(offsets) || value != offsets[writes] || expect_empty != (writes == 1)) {
		++errors;
		return;
	}
	++writes;
	unsigned bytes = (queued - consumed) * 32;
	if (expect_empty) {
		if (bytes || ih->rptr != tail || tail != head || ih->processed_timestamp != queued)
			++errors;
		expect_empty = false;
		return;
	}
	if (ih->rptr != tail || !bytes || bytes >= sizeof slots ||
	    tail != ((head + bytes) & (sizeof slots - 1)) ||
	    ih->processed_timestamp != queued) {
		++errors;
		return;
	}
	if (head + bytes >= sizeof slots) ++wraps;
	head = ih->rptr;
	consumed = queued;
	++acknowledgements;
	if (consumed == 5) {
		if (check_pair(1u << first)) ++errors;
		enqueue(CLIENT, TRAP_ID, (1-first) << 4);
	}
}

static int drain(void)
{
	struct amdgpu_ih_ring *ih = &card.irq.ih;
	/* Even an empty pass has to store the unchanged pointer again. */
	cell[1] = ~0u;
	CHECK(amdgpu_ih_process(&card, ih) == IRQ_HANDLED);
	CHECK(cell[1] == ih->rptr && cell[0] == 0x12345678 && cell[2] == 0x87654321);
	CHECK(!errors && head == tail && head == ih->rptr && consumed == queued);
	return 0;
}

/* The two allocations are associated with the IH test's fences only.
 * No IB is submitted. Keep a guard on each side of the 512-byte pool. */
enum { SLICE = 256 };
static u8 storage[4*SLICE] __attribute__((aligned(SLICE)));
static unsigned recycled;

static int hold_ibs(void)
{
	struct amdgpu_sa_manager *p = &card.ib_pools[AMDGPU_IB_POOL_DIRECT];
	CHECK(!p->bo && !p->base.size && !p->cpu_ptr && !p->gpu_addr);
	memset(storage, 0xa5, sizeof(storage));
	p->cpu_ptr = storage + SLICE;
	p->gpu_addr = 0x123410000000ULL; /* packet data only */
	drm_suballoc_manager_init(&p->base, 2*SLICE, SLICE);
	for (unsigned i = 0; i < 2; ++i) {
		struct amdgpu_ib ib = {0};
		CHECK(!amdgpu_ib_get(&card, NULL, SLICE, AMDGPU_IB_POOL_DIRECT, &ib));
		CHECK(ib.sa_bo && ib.flags == AMDGPU_IB_FLAG_EMIT_MEM_SYNC);
		CHECK((void *)ib.ptr == storage + (1+i)*SLICE && ib.gpu_addr == p->gpu_addr + i*SLICE);
		memset(ib.ptr, 0x30+i, SLICE);
		/* The test and the fence driver each have one reference.
		 * The allocator keeps its own until the slice is reclaimed. */
		CHECK(kref_read(&pending[i]->refcount) == 2);
		amdgpu_ib_free(&ib, pending[i]);
		CHECK(!ib.sa_bo && kref_read(&pending[i]->refcount) == 3);
	}
	return 0;
}

/* An empty client handle does not imply free space. Even with both
 * writebacks visible, each unsignaled slice still needs its own fence. */
static int retained_ibs(unsigned done)
{
	struct drm_suballoc_manager *m = &card.ib_pools[AMDGPU_IB_POOL_DIRECT].base;
	struct drm_suballoc *sa;
	unsigned seen = 0;
	list_for_each_entry(sa, &m->olist, olist) {
		unsigned i = sa->soffset == SLICE;
		CHECK(sa->manager == m && sa->soffset == i*SLICE && sa->eoffset == (1+i)*SLICE);
		CHECK(!(seen & (1u << i)) && sa->fence == pending[i]);
		seen |= 1u << i;
	}
	CHECK((seen | done) == 3);
	const u8 expected[] = {0xa5, recycled == 1 ? 0x70 : 0x30, recycled == 2 ? 0x71 : 0x31, 0xa5};
	for (unsigned i = 0; i < sizeof(storage); ++i)
		CHECK(storage[i] == expected[i / SLICE]);
	return 0;
}

/* Only the synchronous userspace test calls this between the two
 * dispatches. A real interrupt handler must not allocate a buffer. */
static int reuse_first(void)
{
	struct amdgpu_sa_manager *p = &card.ib_pools[AMDGPU_IB_POOL_DIRECT];
	struct amdgpu_ib one = {0};
	CHECK(!recycled && dma_fence_is_signaled(pending[first]));
	CHECK(!dma_fence_is_signaled(pending[1-first]));
	CHECK(!amdgpu_ib_get(&card, NULL, SLICE, AMDGPU_IB_POOL_DIRECT, &one));
	CHECK((void *)one.ptr == storage + (1+first)*SLICE && one.gpu_addr == p->gpu_addr + first*SLICE);
	memset(one.ptr, 0x70+first, SLICE);
	amdgpu_ib_free(&one, NULL); /* no submission for this allocation */
	recycled = 1u << first;
	CHECK(!one.sa_bo && !retained_ibs(recycled));
	CHECK(kref_read(&pending[first]->refcount) == 1);
	CHECK(kref_read(&pending[1-first]->refcount) == 3);
	return 0;
}

static int reclaim_ibs(void)
{
	struct amdgpu_sa_manager *p = &card.ib_pools[AMDGPU_IB_POOL_DIRECT];
	struct amdgpu_ib joined = {0};
	CHECK(recycled == (1u << first));
	CHECK(dma_fence_is_signaled(pending[0]) && dma_fence_is_signaled(pending[1]));
	CHECK(!amdgpu_ib_get(&card, NULL, 2*SLICE, AMDGPU_IB_POOL_DIRECT, &joined));
	CHECK((void *)joined.ptr == storage + SLICE && joined.gpu_addr == p->gpu_addr);
	amdgpu_ib_free(&joined, NULL);
	CHECK(!joined.sa_bo && list_empty(&p->base.olist) && !retained_ibs(3));
	for (unsigned i = 0; i < ARRAY_SIZE(p->base.flist); ++i)
		CHECK(list_empty(&p->base.flist[i]));
	for (unsigned i = 0; i < ARRAY_SIZE(pending); ++i)
		CHECK(kref_read(&pending[i]->refcount) == 1);
	drm_suballoc_manager_fini(&p->base);
	p->cpu_ptr = NULL;
	p->gpu_addr = 0;
	printf("SDMA 6 IB: reclaimed SDMA%u alone, then both slices after IH dispatch\n", first);
	return 0;
}

static int prepare(unsigned i)
{
	struct amdgpu_ring *r = &card.sdma.instance[i].ring;
	struct amdgpu_fence_driver *d = &r->fence_drv;
	u32 *words = packet[i];
	CHECK(!init_ring(i));
	CHECK(!amdgpu_fence_emit(r, &pending[i], NULL, 0));
	CHECK(r->wptr == 6 && !r->count_dw && !words[6] && !words[7]);
	CHECK(words[0] == 0x30005 && words[1] == 4*i && words[2] == 0x1234 &&
	    words[3] == 1 && words[4] == 6 && !words[5]);
	CHECK(d->initialized && d->fences[1] == pending[i] && pending[i]->seqno == 1);
	return 0;
}

static int check_pair(unsigned mask)
{
	CHECK(!retained_ibs(mask));
	for (unsigned i = 0; i < 2; ++i) {
		struct amdgpu_fence_driver *d = &card.rings[i]->fence_drv;
		int done = (mask >> i) & 1;
		CHECK(atomic_read(&d->last_seq) == done && d->sync_seq == 1);
		CHECK(d->fences[1] == (done ? NULL : pending[i]));
		CHECK(dma_fence_is_signaled(pending[i]) == done && dma_fence_get_status(pending[i]) == done);
	}
	if (mask == (1u << first)) CHECK(!reuse_first());
	return 0;
}

/* Use a separate RAM ring to check the six-word HDP poll, including
 * every wrap position. No commit, doorbell, fence or actual cache poll. */
static int check_hdp(void)
{
	static struct amdgpu_device d;
	/* C8 NBIF 4.3.0 segment bases in dwords, as in xtx_nbio_test.c. */
	static u32 bases[] = {0, 0x14, 0xd20, 0x10400, 0x241b000, 0x4040000};
	d.no_hw_access = true;
	d.reg_offset[NBIO_HWIP][0] = bases;
	d.nbio.funcs = &nbio_v4_3_funcs;
	d.nbio.hdp_flush_reg = &nbio_v4_3_hdp_flush_reg;
	d.sdma.num_instances = 2;
	sdma_v6_0_set_ring_funcs(&d);

	for (unsigned i = 0; i < 2; ++i) {
		struct amdgpu_ring *r = &d.sdma.instance[i].ring;
		/* POLL_REGMEM, DONE and REQ byte offsets, reference, mask,
		 * retry count and interval. Only the SDMA bit changes. */
		const u32 mask = i ? 0x800 : 0x400;
		const u32 poll[] = {0x34000008, 0x389c, 0x3898, mask, mask, 0x0fff000a};
		u32 actual[10], expected[10];

		CHECK(r->me == i && r->funcs && r->funcs->emit_hdp_flush);
		r->adev = &d;
		r->ring = actual + 1;
		r->buf_mask = 7;
		r->ptr_mask = ~0ULL;
		for (unsigned start = 0; start < 8; ++start) {
			memset(actual, 0xa5, sizeof(actual));
			memset(expected, 0xa5, sizeof(expected));
			for (unsigned j = 0; j < 6; ++j)
				expected[1 + (start + j) % 8] = poll[j];
			r->count_dw = 6;
			r->wptr = start;
			amdgpu_device_flush_hdp(&d, r);
			CHECK(!errors && !r->count_dw && r->wptr == start + 6);
			CHECK(!memcmp(actual, expected, sizeof(actual)));
		}
		r->ring = NULL;
	}
	CHECK(!d.rmmio && !d.pdev && !errors);
	printf("SDMA 6 HDP: both NBIF 4.3 polls at all eight RAM offsets\n");
	return 0;
}

int main(int argc, char **argv)
{
	bool traps = argc == 2 && !strcmp(argv[1], "traps");
	first = argc == 2 && !traps;
	if (argc > 2 || (first && strcmp(argv[1], "reverse"))) return 2;
	CHECK(!xkpi_init(0) && !errors);
	CHECK(!check_hdp());
	card.no_hw_access = true;
	card.sdma.num_instances = 2;
	sdma_v6_0_set_ring_funcs(&card);
	sdma_v6_0_set_irq_funcs(&card);
	if (traps) return test_traps();
	CHECK(!amdgpu_irq_add_id(&card, CLIENT, TRAP_ID, &card.sdma.trap_irq));
	CHECK(!prepare(0) && !prepare(1));
	CHECK(pending[0] != pending[1] && pending[0]->context != pending[1]->context);
	CHECK(!hold_ibs() && !check_pair(0));

	struct amdgpu_ip_block block = { .adev = &card, .version = &ih_v6_0_ip_block };
	CHECK(!block.version->funcs->early_init(&block));
	struct amdgpu_ih_ring *ih = &card.irq.ih;
	CHECK(card.irq.ih_funcs && !card.kfd.dev && !card.pdev && !card.rmmio && !ih->enabled);
	CHECK(card.irq.ih_funcs->set_rptr && !card.doorbell.cpu_addr && !amdgpu_sriov_vf(&card));
	/* Supply ring zero's synthetic slot without entering IH hardware init. */
	ih->use_doorbell = true;
	ih->doorbell_index = AMDGPU_NAVI10_DOORBELL_IH << 1;
	ih->ring = slots;
	ih->ring_size = sizeof slots;
	ih->ptr_mask = sizeof slots - 1;
	ih->wptr_cpu = &tail;
	ih->rptr_cpu = &cell[1];
	init_waitqueue_head(&ih->wait_process);
	enqueue(CLIENT, TRAP_ID, 0);
	CHECK(amdgpu_ih_process(&card, ih) == IRQ_NONE && !consumed && !ih->rptr);
	CHECK(!errors && !writes && !cell[1]);
	enqueue(CLIENT, TRAP_ID, 0x10);
	ih->enabled = true;
	CHECK(!drain() && consumed == 2 && !check_pair(0) && !wb[0] && !wb[1]);

	/* Both writebacks are ready. A decoder that selects the wrong instance
	 * or processes every fence would retire the peer too early. */
	wb[0] = wb[1] = cpu_to_le32(1);
	/* With no new vector, an enabled IH still returns IRQ_HANDLED and
	 * publishes the unchanged pointer. Neither fence may signal. */
	expect_empty = true;
	CHECK(!drain() && !expect_empty && !check_pair(0));
	CHECK(queued == 2 && consumed == 2 && head == 64 && acknowledgements == 1 && writes == 2);
	enqueue(CLIENT, TRAP_ID-1, 0);
	CHECK(!drain() && !check_pair(0));
	enqueue(CLIENT, TRAP_ID, 0x11);
	CHECK(!drain() && !check_pair(0));
	enqueue(CLIENT, TRAP_ID, first << 4);
	CHECK(!drain() && consumed == 6 && !check_pair(3));
	/* Both duplicate events are in the same batch. */
	enqueue(CLIENT, TRAP_ID, 0);
	enqueue(CLIENT, TRAP_ID, 0x10);
	CHECK(!drain() && !check_pair(3));
	CHECK(!errors && wraps == 2 && consumed == 8 && !head && !tail && acknowledgements == 6 && writes == 7);
	ih->enabled = false;
	CHECK(!reclaim_ibs());
	for (unsigned i = 0; i < 2; ++i) dma_fence_put(pending[i]);
	amdgpu_fence_driver_sw_fini(&card);
	amdgpu_irq_fini_sw(&card);
	CHECK(!errors && !card.irq.client[CLIENT].sources);
	printf("IH6: SDMA%u first, two ready writebacks, eight vectors, two wraps, seven RAM publications\n", first);
	return 0;
}
