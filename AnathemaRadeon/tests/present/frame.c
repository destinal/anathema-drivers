/* SPDX-License-Identifier: MIT */
/* Linux host test. The driver writes a RAM page table and the real AMD copy commands.
 * At the submit boundary the CPU interprets them and returns a signaled stub fence. */
#include "amdgpu.h"
#include "amdgpu_job.h"
#include <asm/barrier.h>
/* The kernel's sequentially consistent barrier needs a per-CPU cache line. */
#undef smp_mb
#define smp_mb() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#include "xkpi_present.c"

void use_sdma52(struct amdgpu_device *);
void use_sdma60(struct amdgpu_device *);
void frame_failed(int, const char *);
#define CHECK(c) do { if (!(c)) frame_failed(__LINE__, #c); } while (0)

/* FIRST reserves the first 32 pages. ROOM is the aligned reservation for 2000 x 1080 pixels. */
enum { FIRST = 32, PAGES = 2100, ROOM = 132 * 65536, CHUNK = 4 << 20 };
static struct amdgpu_device gpu;
static struct xkpi_screens slots;
static struct amdgpu_job *job;
static uint32_t ib[26];
static uint64_t table[FIRST + PAGES + 1], pages[PAGES];
static uint8_t input[PAGES][4096], output[4096 + 3 * ROOM + 4096], expected[sizeof(output)];
static unsigned width, height, raw_pitch, size, skip, slot, npages, packets, dwords, completed;
static enum { EMPTY, MAPPED, BUILT, SUBMITTED, WAITED } stage;

/* ---- twins: pictures in the chip's own memory. While twin_on, the hooks below are those of the twin cases ---- */
enum { STORE = 20 << 20 };
static uint8_t store[2][STORE];		/* video memory, and the system memory the chip reaches through its table */
static int twin_on, jobs_made, job_error, copies_end, programs_end;	/* *_end: 0 done, 1 never, 2 with an error */
static struct amdgpu_bo twin_bo;
static struct dma_fence *program_job;
static const uint8_t *then;			/* and right after it another job */
static void twin_draws(const uint8_t *picture);
static const uint8_t *drawn;			/* what the program's job draws, once it runs */
static spinlock_t fence_lock;
static void twin_fill(const uint8_t *picture);
static const char *fence_name(struct dma_fence *f) { (void)f; return "model"; }
static const struct dma_fence_ops fence_ops = { .get_driver_name = fence_name, .get_timeline_name = fence_name };
static struct dma_fence *fence_new(void)
{
	static unsigned seq;
	struct dma_fence *f = kzalloc(sizeof(*f), GFP_KERNEL);
	CHECK(f);
	dma_fence_init(f, &fence_ops, &fence_lock, dma_fence_context_alloc(1), ++seq);
	return f;
}

int __wrap_xkpi_guard_scanout(uint64_t *a, uint32_t *p, uint32_t *w, uint32_t *h, uint64_t *r)
{
	*a = *r = 0;
	*p = raw_pitch;
	*w = width;
	*h = height;
	return 1;
}

int __wrap_xkpi_desk_state(uint64_t *off, uint64_t *room)
{
	*off = slots.off;
	*room = slots.room;
	return 1;
}

void __wrap_amdgpu_gart_invalidate_tlb(struct amdgpu_device *dev)
{
	const uint64_t flags = AMDGPU_PTE_VALID | AMDGPU_PTE_SYSTEM | AMDGPU_PTE_SNOOPED | AMDGPU_PTE_READABLE;
	CHECK(dev == &gpu && stage == EMPTY);
	for (unsigned i = 0; i < FIRST + PAGES + 1; i++)
		CHECK(table[i] == (i >= FIRST && i < FIRST + npages ? pages[i - FIRST] | flags : 0));
	stage = MAPPED;
}

void __wrap_amdgpu_gart_unbind(struct amdgpu_device *dev, uint64_t off, int n)
{
	CHECK(dev == &gpu && stage == WAITED && off == FIRST * 4096 && n == (int)npages);
	memset(table, 0, sizeof(table));
	stage = EMPTY;
}

int __wrap_amdgpu_job_alloc_with_ib(struct amdgpu_device *dev, struct drm_sched_entity *entity,
    void *owner, size_t bytes, enum amdgpu_ib_pool_type pool, struct amdgpu_job **out)
{
	(void)owner;
	if (twin_on) {
		if (job_error != 0) return job_error;
		CHECK(bytes <= 24 * 4 && dma_resv_is_locked(twin_bo.tbo.base.resv));
		job = kzalloc(sizeof(*job) + sizeof(struct amdgpu_ib), GFP_KERNEL);
		CHECK(job);
		memset(ib, 0, sizeof(ib));
		job->num_ibs = 1;
		job->ibs[0].ptr = ib + 1;
		*out = job;
		return 0;
	}
	CHECK(dev == &gpu && stage == MAPPED && entity == &gpu.mman.high_pr && pool == AMDGPU_IB_POOL_DELAYED);
	CHECK(bytes == dwords * 4 && dwords <= 24);
	job = kzalloc(sizeof(*job) + sizeof(struct amdgpu_ib), GFP_KERNEL);
	CHECK(job);
	memset(ib, 0x5a, sizeof(ib));
	job->num_ibs = 1;
	job->ibs[0].ptr = ib + 1;
	*out = job;
	stage = BUILT;
	return 0;
}

static uint64_t address(const uint32_t *p) { return p[0] | ((uint64_t)p[1] << 32); }

static struct dma_fence *twin_job(struct amdgpu_job *j)
{
	CHECK(j == job && dma_resv_test_signaled(twin_bo.tbo.base.resv, DMA_RESV_USAGE_BOOKKEEP) && program_job == NULL);
	for (const uint32_t *p = ib + 1; p + 7 <= ib + 1 + j->ibs[0].length_dw && p[0] == 1; p += 7) {
		const unsigned n = p[1] + 1;
		const uint64_t src = address(p + 3), dst = address(p + 5) - gpu.gmc.vram_start - slots.off;
		const int table = src >= gpu.gmc.gart_start && src < gpu.gmc.gart_start + STORE;
		const uint64_t at = src - (table ? gpu.gmc.gart_start : gpu.gmc.vram_start);
		CHECK(n <= CHUNK && at + n <= STORE && dst + n <= 3 * ROOM);
		memcpy(output + 4096 + dst, store[table] + at, n);
	}
	jobs_made++;
	kfree(j);
	return fence_new();
}

struct dma_fence *__wrap_amdgpu_job_submit(struct amdgpu_job *j)
{
	if (twin_on) return twin_job(j);
	CHECK(stage == BUILT && j == job && j->ibs[0].ptr == ib + 1 && j->ibs[0].length_dw == dwords);
	CHECK(ib[0] == 0x5a5a5a5a && ib[dwords + 1] == 0x5a5a5a5a);
	unsigned done = 0;
	for (unsigned i = 0; i < packets; i++) {
		const uint32_t *p = ib + 1 + 7 * i;
		unsigned n = size - done;
		if (n > CHUNK) n = CHUNK;
		CHECK(p[0] == 1 && p[1] == n - 1 && p[2] == 0);
		uint64_t src = address(p + 3) - gpu.gmc.gart_start;
		uint64_t dst = address(p + 5) - gpu.gmc.vram_start - slots.off;
		CHECK(src == FIRST * 4096 + skip + done && dst == slot * slots.room + done);
		/* Each packet can cross many pages. The backing pages are numbered in reverse order. */
		while (n) {
			unsigned offset = src % 4096, span = 4096 - offset;
			if (span > n) span = n;
			uint64_t bank = ((table[src / 4096] & ~4095ULL) - 0x400000000ULL) / 8192;
			CHECK(bank < npages);
			memcpy(output + 4096 + dst, input[bank] + offset, span);
			n -= span;
			done += span;
			src += span;
			dst += span;
		}
	}
	CHECK(done == size);
	for (unsigned i = 7 * packets; i < dwords; i++)
		CHECK(ib[i + 1] == (gpu.sdma.instance[0].burst_nop && i == 7 * packets ? (dwords - i - 1) << 16 : 0));
	stage = SUBMITTED;
	return dma_fence_get_stub();
}

long __real_dma_fence_wait_timeout(struct dma_fence *, bool, long);
long __wrap_dma_fence_wait_timeout(struct dma_fence *f, bool intr, long limit)
{
	if (twin_on && f == program_job) {
		CHECK(!intr && limit > 0 && limit <= HZ / 4 && !dma_resv_is_locked(twin_bo.tbo.base.resv));
		if (programs_end == 1) return 0;
		twin_fill(drawn);
		program_job = NULL;
		dma_fence_signal(f);
		const uint8_t *more = then;
		then = NULL;
		const long ret = __real_dma_fence_wait_timeout(f, intr, limit);
		if (more) twin_draws(more);		/* after the wait has counted the jobs, before the buffer is reserved */
		return ret;
	} else if (twin_on && !dma_fence_is_signaled(f)) {
		/* ours: until it is over, whoever wants to draw or to have the memory has to see it */
		CHECK(!intr && limit == HZ / 2 && !dma_resv_is_locked(twin_bo.tbo.base.resv));
		CHECK(!dma_resv_test_signaled(twin_bo.tbo.base.resv, DMA_RESV_USAGE_BOOKKEEP));
		if (copies_end == 1) return 0;
		if (copies_end == 2) dma_fence_set_error(f, -EIO);
		dma_fence_signal(f);
	}
	if (twin_on) return __real_dma_fence_wait_timeout(f, intr, limit);
	CHECK(stage == SUBMITTED && f && !intr && limit == HZ / 2);
	stage = WAITED;
	return __real_dma_fence_wait_timeout(f, intr, limit);
}

static void cycle(unsigned pitch, unsigned room)
{
	struct amdgpu_gtt_mgr *mgr = &gpu.mman.gtt_mgr;
	const unsigned row = 4 * pitch;
	size = row * height;
	packets = (size + CHUNK - 1) / CHUNK;
	dwords = (7 * packets + 7) & ~7u;
	CHECK(xkpi_screens_plan(&slots, 128 << 20, 1 << 30, raw_pitch, height));
	CHECK(slots.n == 3 && slots.off == (128 << 20) && slots.room == room && room <= ROOM && size <= room);
	CHECK(xkpi_present_enable(&gpu));
	memset(output, 0x3c, sizeof(output));
	memset(expected, 0x3c, sizeof(expected));
	for (unsigned frame = 0; frame < 6; frame++) {
		void *cookie = NULL;
		slot = frame % 3;
		skip = slot == 0 ? 0 : slot == 1 ? 12 : 4096;
		npages = (skip + size + 4095) / 4096;
		CHECK(npages <= PAGES);
		gpu.sdma.instance[0].burst_nop = frame >= 3;
		memset(input, 0x94, sizeof(input));
		for (unsigned i = 0; i < npages; i++)
			pages[i] = 0x400000000ULL + 8192ULL * (npages - 1 - i);
		for (unsigned i = 0; i < size; i++) {
			uint8_t value = (i % row < 4 * width ? i ^ (i >> 10) ^ (i >> 19) : i / row) + 37 * frame;
			input[npages - 1 - (skip + i) / 4096][(skip + i) % 4096] = value;
			expected[4096 + slots.room * slot + i] = value;
		}
		uint64_t to = slots.off + slot * slots.room;
		CHECK(!xkpi_present_bind(pages, npages, &cookie) && cookie && stage == MAPPED);
		CHECK(xkpi_present_copy(cookie, skip, row, width, height, to + 4) == EINVAL && stage == MAPPED);
		CHECK(!xkpi_present_copy(cookie, skip, row, width, height, to) && stage == WAITED);
		CHECK(!memcmp(output, expected, sizeof(output)));
		xkpi_present_unbind(cookie);
		CHECK(stage == EMPTY && drm_mm_clean(&mgr->mm));
		kfree(job);
		completed++;
	}
}

static struct amdgpu_vram_mgr_resource in_vram;
static struct ttm_range_mgr_node *in_table;
static struct twin twin;
enum { PIECES = 5 };
static struct { uint64_t at, n; } pieces[2][PIECES] = {
	{ { 8 << 20, 4 << 20 }, { 0, 2 << 20 }, { 16 << 20, 2 << 20 }, { 19 << 20, 256 << 10 }, { 6 << 20, 2 << 20 } },
	{ { 5 << 12, 100 << 12 }, { 2000 << 12, 1 << 12 }, { 300 << 12, 1100 << 12 }, { 3000 << 12, 1000 << 12 }, { 4500 << 12, 400 << 12 } },
};

static void twin_fill(const uint8_t *picture)
{
	const int table = twin_bo.tbo.resource->mem_type == TTM_PL_TT;
	uint64_t done = 0;
	memset(store, 0xee, sizeof(store));		/* other programs' memory */
	for (int i = 0; i < PIECES; i++)
		for (uint64_t k = 0; k < pieces[table][i].n; k += 4096, done += 4096)
			if (done >= twin.off && done < twin.off + size)
				memcpy(store[table] + pieces[table][i].at + k, picture + done - twin.off, size - (done - twin.off) < 4096 ? size - (done - twin.off) : 4096);
}

/* the program hands a job for the picture to the chip, as one of its buffer's users nobody waits for by itself */
static void twin_draws(const uint8_t *picture)
{
	struct dma_resv *resv = twin_bo.tbo.base.resv;
	drawn = picture;
	program_job = fence_new();
	CHECK(!dma_resv_lock(resv, NULL) && !dma_resv_reserve_fences(resv, 1));
	dma_resv_add_fence(resv, program_job, DMA_RESV_USAGE_BOOKKEEP);
	dma_resv_unlock(resv);
	dma_fence_put(program_job);			/* the reservation object has its own */
}

static int twin_shown(const uint8_t *picture)
{
	memset(expected, 0x3c, sizeof(expected));
	if (picture) memcpy(expected + 4096 + slots.room, picture, size);
	return !memcmp(output, expected, sizeof(output));
}

static void twins(void)
{
	static uint8_t pictures[2][ROOM], *one = pictures[0], *two = pictures[1];
	static struct drm_buddy_block blocks[PIECES];
	struct dma_resv *resv = &twin_bo.tbo.base._resv;
	const uint64_t to = slots.off + slots.room;
	const unsigned row = 4 * 1984;
#define COPY() (memset(output, 0x3c, sizeof(output)), jobs_made = 0, xkpi_twin_copy(&twin, row, width, height, to))
	twin_on = 1;
	spin_lock_init(&fence_lock);
	dma_resv_init(resv);
	twin_bo.tbo.base.resv = resv;
	for (unsigned i = 0; i < size; i++) one[i] = i ^ (i >> 9) ^ (i >> 17), two[i] = i * 7 + (i >> 11);
	INIT_LIST_HEAD(&in_vram.blocks);
	in_table = kzalloc(sizeof(*in_table) + PIECES * sizeof(in_table->mm_nodes[0]), GFP_KERNEL);
	CHECK(in_table);
	for (int i = 0; i < PIECES; i++) {
		blocks[i].header = pieces[0][i].at | (1 << 10) | ilog2(pieces[0][i].n >> 12);
		list_add_tail(&blocks[i].link, &in_vram.blocks);
		in_table->mm_nodes[i].start = pieces[1][i].at >> 12;
		in_table->mm_nodes[i].size = pieces[1][i].n >> 12;
	}
	in_vram.base.mem_type = TTM_PL_VRAM;
	in_table->base.mem_type = TTM_PL_TT;
	in_table->base.start = pieces[1][0].at >> 12;
	in_vram.base.size = in_table->base.size = 10 << 20;
	twin.bo = &twin_bo;
	twin.off = 3 * 4096;
	struct ttm_resource *places[2] = { &in_vram.base, &in_table->base };
	spin_lock_init(&gpu.mman.bdev.lru_lock);	/* as much of TTM as giving a buffer back touches */
	INIT_LIST_HEAD(&gpu.mman.bdev.unevictable);
	twin_bo.tbo.bdev = &gpu.mman.bdev;
	twin_bo.tbo.pin_count = 1;
	for (int i = 0; i < 2; i++) {
		places[i]->bo = &twin_bo.tbo;
		INIT_LIST_HEAD(&places[i]->lru.link);
	}
	for (int i = 0; i < 2; i++) {
		twin_bo.tbo.resource = places[i];
		twin_fill(one);
		CHECK(COPY() == 0 && jobs_made >= 3 && twin_shown(one));
		twin_draws(two);			/* the old picture is still there while the job waits for its turn */
		CHECK(COPY() == 0 && twin_shown(two) && dma_resv_test_signaled(resv, DMA_RESV_USAGE_BOOKKEEP));
	}
	twin_bo.tbo.resource = places[0];
	then = one;
	twin_draws(two);
	CHECK(COPY() == 0 && twin_shown(one) && !then && !program_job);
	twin_fill(one);
	CHECK(xkpi_twin_copy(&twin, row + 256, width, height, to) == EINVAL && xkpi_twin_copy(&twin, row, width - 1, height, to) == EINVAL &&
	    xkpi_twin_copy(&twin, row, width, height + 1, to) == EINVAL && xkpi_twin_copy(&twin, row, width, height, to + 4) == EINVAL);
	programs_end = 1;				/* a job that hangs: no picture, and the engine is not to blame */
	twin_draws(two);
	CHECK(COPY() == EBUSY && !jobs_made && twin_shown(NULL));
	programs_end = 0;
	CHECK(COPY() == 0 && twin_shown(two));
	job_error = -ENOMEM;
	CHECK(COPY() == ENOMEM && twin_shown(NULL));
	job_error = 0;
	in_vram.base.mem_type = TTM_PL_SYSTEM;		/* moved out for want of memory */
	CHECK(COPY() == EBUSY && !jobs_made);
	in_vram.base.mem_type = TTM_PL_VRAM;
	in_table->base.start = AMDGPU_BO_INVALID_OFFSET;
	CHECK(COPY() == 0 && twin_shown(two));
	atomic_inc(&gpu.gpu_reset_counter);		/* video memory is not what it was */
	CHECK(COPY() == ESTALE && !jobs_made && twin_shown(NULL));
	twin.resets++;
	copies_end = 2;
	CHECK(COPY() == EIO && COPY() == ENXIO);
	CHECK(xkpi_present_enable(&gpu));
	copies_end = 1;					/* the memory stays taken: the chip may still read it */
	CHECK(COPY() == ETIMEDOUT && !dma_resv_test_signaled(resv, DMA_RESV_USAGE_BOOKKEEP) && COPY() == ENXIO);
	twin_on = 0;
}

void test_frames(int use52)
{
	struct amdgpu_ring *ring = &gpu.sdma.instance[0].ring;
	struct amdgpu_gtt_mgr *mgr = &gpu.mman.gtt_mgr;
	gpu.sdma.num_instances = 1;
	ring->adev = &gpu;
	snprintf(ring->name, sizeof(ring->name), "model %s", use52 ? "5.2" : "6.0");
	if (use52) use_sdma52(&gpu);
	else use_sdma60(&gpu);
	CHECK(gpu.mman.buffer_funcs_ring == ring && ring->funcs && gpu.mman.buffer_funcs);
	/* Synthetic readiness and addresses only. No GPU initialization or scheduler. */
	gpu.gmc.gart_start = 0x1fff00000ULL;
	gpu.gmc.vram_start = 0x5f7f00000ULL;
	gpu.gart.ptr = table;
	gpu.mman.buffer_funcs_enabled = true;
	ring->sched.ready = true;
	mutex_init(&gpu.mman.gtt_window_lock);
	spin_lock_init(&mgr->lock);
	drm_mm_init(&mgr->mm, FIRST, PAGES);
	width = height = 1024;
	raw_pitch = 1024;
	cycle(1024, 4 << 20);  /* exactly one 4 MiB copy */
	width = 1920;
	height = 1080;
	raw_pitch = 2000;
	cycle(1984, 8650752);  /* pitch rounds down, 256 padding bytes per row, three packets */
	CHECK(completed == 12);
	twins();
	drm_mm_takedown(&mgr->mm);
	mutex_destroy(&gpu.mman.gtt_window_lock);
}
