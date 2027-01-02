/* SPDX-License-Identifier: MIT */
/* The desktop's finished frame, copied to the panel by the GPU's copy engine (after the gate opened; radeonpresent=0: never). The
 * processor reads such a frame at some 60 MB/s, the copy engine at memory speed.
 * The source is a surface in system memory, given as its physical pages: they are entered read-only and snooped in a range of
 * GART that amdgpu's own allocator gave us, so nothing of amdgpu's moves there. The destination is one of the hidden screens the
 * display guard set aside for AnathemaFB (xkpi_screens.h), no other place. Any failure is for the caller to answer with its own copy. */
#include "amdgpu.h"
#include "amdgpu_ttm.h"
#include "amdgpu_gart.h"
#include "amdgpu_res_cursor.h"
#include <drm/drm_mm.h>
#include <drm/ttm/ttm_range_manager.h>
#include <linux/dma-fence.h>
#include "xb/xb.h"
#include "lkpi/xkpi_screens.h"

int xkpi_desk_state(uint64_t *off, uint64_t *room);
int xkpi_guard_scanout(uint64_t *addr, uint32_t *pitch, uint32_t *w, uint32_t *h, uint64_t *reserved);	/* xkpi_guard.c */

/* After S3 amdgpu_gtt_mgr_recover takes every entry of its allocator for a ttm_range_mgr_node and enters its buffer's pages again. So ours is
 * one, of a buffer without pages of its own (nobody), which that function passes over. The table itself is in VRAM, the PC's memory on this
 * chip, and keeps our pages through the sleep */
struct source {
	uint32_t pages;
	struct ttm_range_mgr_node range;	/* the last one: it ends in its drm_mm_node, of pages of GART */
};
#define NODE(s)	((s)->range.mm_nodes[0])

static struct ttm_buffer_object nobody;

static struct amdgpu_device *present_dev;
static uint64_t panel_size;
static struct xkpi_screens screens;
static uint32_t panel_row, panel_w, panel_h;

/* after the gate opened: 1 when frames may be copied */
int
xkpi_present_enable(struct amdgpu_device *adev)
{
	struct amdgpu_ring *ring = adev->mman.buffer_funcs_ring;
	uint64_t addr = 0, reserved = 0;
	uint32_t pitch = 0, w = 0, h = 0;

	if (!adev->mman.buffer_funcs_enabled || ring == NULL || !ring->sched.ready || adev->gart.ptr == NULL) {
		printf("AnathemaRadeon: present: no copy engine\n");
		return (0);
	}
	if (!xkpi_guard_scanout(&addr, &pitch, &w, &h, &reserved)) {
		printf("AnathemaRadeon: present: not exactly one 32-bit pipe is scanning out\n");
		return (0);
	}
	pitch &= ~63u;	/* linear rows are whole 64 pixels; firmware leaves the pixels in the register, not pixels - 1 (AnathemaFB/adisp.cpp) */
	/* (u64) pitch is in pixels, 4 bytes each */
	if (!(xkpi_desk_state(&screens.off, &screens.room) & 1) || w > pitch || (uint64_t)pitch * 4 * h > screens.room) {
		printf("AnathemaRadeon: present: no screens for %ux%u, %u pixels a row\n", w, h, pitch);
		return (0);
	}
	screens.n = 3;
	panel_row = pitch * 4;
	panel_w = w;
	panel_h = h;
	panel_size = (uint64_t)panel_row * h;
	nobody.bdev = &adev->mman.bdev;
	smp_store_release(&present_dev, adev);
	printf("AnathemaRadeon: present: the copy engine (%s) may write the screens at %#llx, %ux%u, %u bytes/row\n", ring->name,
	    (unsigned long long)screens.off, w, h, panel_row);
	return (1);
}

/* enters n pages in GART; the caller keeps them wired until xkpi_present_unbind. Returns a positive errno. */
int xkpi_present_bind(const uint64_t *phys, uint32_t n, void **out);
int
xkpi_present_bind(const uint64_t *phys, uint32_t n, void **out)
{
	struct amdgpu_device *adev = smp_load_acquire(&present_dev);
	struct amdgpu_gtt_mgr *mgr;
	struct source *s;
	int r;

	if (adev == NULL)
		return (ENXIO);
	if (n == 0 || (uint64_t)n << PAGE_SHIFT > panel_size + 2 * PAGE_SIZE)
		return (EINVAL);
	s = kzalloc(sizeof(*s) + sizeof(NODE(s)), GFP_KERNEL);
	if (s == NULL)
		return (ENOMEM);
	s->range.base.bo = &nobody;
	mgr = &adev->mman.gtt_mgr;
	spin_lock(&mgr->lock);
	r = drm_mm_insert_node(&mgr->mm, &NODE(s), n);
	spin_unlock(&mgr->lock);
	if (r != 0) {
		kfree(s);
		return (-r);
	}
	s->pages = n;
	/* read-only: the copy engine has no business writing a program's surface */
	amdgpu_gart_map(adev, (uint64_t)NODE(s).start << PAGE_SHIFT, n, __DECONST(dma_addr_t *, phys),
	    adev->gart.gart_pte_flags | AMDGPU_PTE_VALID | AMDGPU_PTE_SYSTEM | AMDGPU_PTE_SNOOPED | AMDGPU_PTE_READABLE,
	    adev->gart.ptr);
	amdgpu_gart_invalidate_tlb(adev);
	*out = s;
	return (0);
}

void xkpi_present_unbind(void *cookie);
void
xkpi_present_unbind(void *cookie)
{
	struct amdgpu_device *adev = present_dev;
	struct amdgpu_gtt_mgr *mgr = &adev->mman.gtt_mgr;
	struct source *s = cookie;

	amdgpu_gart_unbind(adev, (uint64_t)NODE(s).start << PAGE_SHIFT, s->pages);
	spin_lock(&mgr->lock);
	drm_mm_remove_node(&NODE(s));
	spin_unlock(&mgr->lock);
	kfree(s);
}

/* Copies a whole frame from offset off of a bound source into the screen at offset to of VRAM and waits for the fence. Returns a
 * positive errno; after ETIMEDOUT the copy may still run, so the source must stay bound and wired for good, and nothing more is copied. */
int xkpi_present_copy(void *cookie, uint64_t off, uint32_t row, uint32_t w, uint32_t h, uint64_t to);
int
xkpi_present_copy(void *cookie, uint64_t off, uint32_t row, uint32_t w, uint32_t h, uint64_t to)
{
	struct amdgpu_device *adev = smp_load_acquire(&present_dev);
	struct source *s = cookie;
	struct dma_fence *fence = NULL;
	long t;
	int r;

	if (adev == NULL)
		return (ENXIO);
	if (row != panel_row || w != panel_w || h != panel_h || (off & 3) != 0 ||
	    off > (uint64_t)s->pages << PAGE_SHIFT || panel_size > ((uint64_t)s->pages << PAGE_SHIFT) - off)
		return (EINVAL);
	if (!xkpi_screens_ours(&screens, 0, to))
		return (EINVAL);
	mutex_lock(&adev->mman.gtt_window_lock);	/* amdgpu's own copies go to the same scheduler entity under it */
	r = amdgpu_copy_buffer(adev->mman.buffer_funcs_ring, adev->gmc.gart_start + ((uint64_t)NODE(s).start << PAGE_SHIFT) + off,
	    adev->gmc.vram_start + to, (uint32_t)panel_size, NULL, &fence, false, false, 0);
	mutex_unlock(&adev->mman.gtt_window_lock);
	if (r != 0 || fence == NULL)
		return (r < 0 ? -r : EIO);
	t = dma_fence_wait_timeout(fence, false, HZ / 2);
	r = t > 0 ? (fence->error != 0 ? EIO : 0) : ETIMEDOUT;
	dma_fence_put(fence);
	if (r != 0) {
		smp_store_release(&present_dev, NULL);
		printf("AnathemaRadeon: present: copy failed (%d), no more of them\n", r);
	}
	return (r);
}

/* ---- twins: the display server's picture in a buffer of the chip's own, no processor in between (twins.h) ---- */

struct twin {
	struct amdgpu_bo *bo;	/* a reference; the buffer may move */
	uint64_t off;
	int resets;		/* the memory's content doesn't outlive a reset */
};

int xkpi_gate_buffer(void *cookie, uint64_t va, uint64_t size, struct amdgpu_bo **out, uint64_t *off);	/* xkpi_gate.c */

/* the buffer at a GPU address of the program, a whole screen in the screen's rows. Returns a positive errno */
int xkpi_twin_get(void *client, uint64_t va, uint64_t size, uint32_t row, void **out);
int
xkpi_twin_get(void *client, uint64_t va, uint64_t size, uint32_t row, void **out)
{
	struct amdgpu_device *adev = smp_load_acquire(&present_dev);
	struct twin *t;
	int r;

	if (adev == NULL)
		return (ENXIO);
	va &= AMDGPU_GMC_HOLE_MASK;
	if (row != panel_row || size < panel_size || (va & (AMDGPU_GPU_PAGE_SIZE - 1)) != 0)
		return (EINVAL);
	t = kzalloc(sizeof(*t), GFP_KERNEL);
	if (t == NULL)
		return (ENOMEM);
	t->resets = atomic_read(&adev->gpu_reset_counter);
	r = xkpi_gate_buffer(client, va, size, &t->bo, &t->off);
	if (r != 0) {
		kfree(t);
		return (r);
	}
	*out = t;
	return (0);
}

/* a copy that still runs is in the buffer's reservation object: TTM waits for it before the memory goes to anybody */
void xkpi_twin_put(void *cookie);
void
xkpi_twin_put(void *cookie)
{
	struct twin *t = cookie;

	drm_gem_object_put(&t->bo->tbo.base);
	kfree(t);
}

/* bo reserved, nothing of the chip's under way in it. *fence: the last copy's, also after an error if one was handed over */
static int
twin_submit(struct amdgpu_device *adev, struct twin *t, uint64_t to, struct dma_fence **fence)
{
	struct amdgpu_bo *bo = t->bo;
	struct amdgpu_res_cursor cur;
	uint64_t done = 0, base;
	int r;

	r = dma_resv_reserve_fences(bo->tbo.base.resv, 1);
	if (r == 0 && bo->tbo.resource->mem_type == TTM_PL_TT)
		r = amdgpu_ttm_alloc_gart(&bo->tbo);
	if (r != 0)
		return (ENOMEM);
	if (bo->tbo.resource->mem_type == TTM_PL_VRAM)
		base = adev->gmc.vram_start;
	else if (bo->tbo.resource->mem_type == TTM_PL_TT && bo->tbo.resource->start != AMDGPU_BO_INVALID_OFFSET)
		base = adev->gmc.gart_start;
	else
		return (EBUSY);		/* moved out for want of memory */
	mutex_lock(&adev->mman.gtt_window_lock);
	for (amdgpu_res_first(bo->tbo.resource, t->off, panel_size, &cur); cur.remaining != 0; ) {
		struct dma_fence *next = NULL;
		const uint32_t n = (uint32_t)cur.size;

		r = amdgpu_copy_buffer(adev->mman.buffer_funcs_ring, base + cur.start, adev->gmc.vram_start + to + done, n, NULL,
		    &next, false, false, 0);
		if (r != 0 || next == NULL) {
			r = r == -ENOMEM ? ENOMEM : EIO;
			break;
		}
		dma_fence_put(*fence);
		*fence = next;
		done += n;
		amdgpu_res_next(&cur, n);
	}
	mutex_unlock(&adev->mman.gtt_window_lock);
	/* the program's next job draws only once this has read the picture (amdgpu_sync.c: a fence without an owner is always waited for) */
	if (*fence != NULL)
		dma_resv_add_fence(bo->tbo.base.resv, *fence, DMA_RESV_USAGE_BOOKKEEP);
	return (r);
}

/* Like xkpi_present_copy, out of a twin. Everything the program has handed to the chip for its buffers is over first. EBUSY, ESTALE,
 * ENOMEM: not this picture; the copy engine is fine. Returns a positive errno. */
int xkpi_twin_copy(void *cookie, uint32_t row, uint32_t w, uint32_t h, uint64_t to);
int
xkpi_twin_copy(void *cookie, uint32_t row, uint32_t w, uint32_t h, uint64_t to)
{
	struct amdgpu_device *adev = smp_load_acquire(&present_dev);
	struct twin *t = cookie;
	struct dma_resv *resv = t->bo->tbo.base.resv;
	const unsigned long until = jiffies + HZ / 4;
	struct dma_fence *fence = NULL;
	int r;

	if (adev == NULL)
		return (ENXIO);
	if (row != panel_row || w != panel_w || h != panel_h || !xkpi_screens_ours(&screens, 0, to))
		return (EINVAL);
	for (;;) {
		const long left = (long)(until - jiffies);

		if (left <= 0 || dma_resv_wait_timeout(resv, DMA_RESV_USAGE_BOOKKEEP, false, left) <= 0)
			return (EBUSY);
		if (amdgpu_bo_reserve(t->bo, true) != 0)
			return (EBUSY);
		if (dma_resv_test_signaled(resv, DMA_RESV_USAGE_BOOKKEEP))
			break;
		amdgpu_bo_unreserve(t->bo);	/* another job came in between */
	}
	/* under the reservation: a job the reset ended counts as over, too */
	r = t->resets != atomic_read(&adev->gpu_reset_counter) ? ESTALE : twin_submit(adev, t, to, &fence);
	amdgpu_bo_unreserve(t->bo);
	if (fence != NULL) {
		const long left = dma_fence_wait_timeout(fence, false, HZ / 2);

		if (left <= 0)
			r = ETIMEDOUT;
		else if (fence->error != 0)
			r = EIO;
		dma_fence_put(fence);
	}
	if (r == ETIMEDOUT || r == EIO) {
		smp_store_release(&present_dev, NULL);
		printf("AnathemaRadeon: twin: copy failed (%d), no more of them\n", r);
	}
	return (r);
}
