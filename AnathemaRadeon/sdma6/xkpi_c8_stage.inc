/* SPDX-License-Identifier: MIT */
/* Optional real table upload. The GART remains detached and VMID0 stays
 * disabled. Every device address passed to LSDMA is local to this card.
 * Keep all four objects pinned, even if we time out or fail a comparison. */
#include "../lkpi/xkpi_buffer.h"

u64 xb_c8_owned_page(void *handle, unsigned index, unsigned pages);
enum { C8_TAB = 1U << 20, C8_SLOTS = C8_TAB / sizeof(u64), C8_MAPS = 4 };
enum { TAB_UPLOAD, TAB_TARGET, TAB_LOW, TAB_HIGH };
struct c8_view {
	void *mapping;
	volatile u64 *cpu;
};
static struct c8_view view[C8_MAPS];

static int c8_collect_pages(struct amdgpu_device *adev, struct amdgpu_bo *bo, u64 addr)
{
	struct ttm_resource *r;
	struct ttm_tt *tt;
	unsigned i, j;
	size_t count = 0;
	void *owner;
	/* GC 11 uses NV10 UC GART mappings. xkpi_tt_alloc supplies wired,
	 * CPU-cached, bidirectional pages on this mapper-free guest. */
	const u64 flags = AMDGPU_PTE_MTYPE_NV10(0ULL, MTYPE_UC) | AMDGPU_PTE_EXECUTABLE | AMDGPU_PTE_VALID |
	                  AMDGPU_PTE_SYSTEM | AMDGPU_PTE_SNOOPED | AMDGPU_PTE_READABLE | AMDGPU_PTE_WRITEABLE;
	if (!bo || !(r = bo->tbo.resource) || !r->size || r->size > C8_TAB ||
	    c8_pages(adev, bo, addr, r->size) || amdgpu_bo_gpu_offset(bo) != addr)
		return -EINVAL;
	tt = bo->tbo.ttm;
	if (tt->caching != ttm_cached || !tt->pages || !tt->pages[0] ||
	    !(owner = xkpi_buffer_handle(tt->pages[0], &count)) || count != tt->num_pages ||
	    r->start >= C8_SLOTS || count > C8_SLOTS - r->start ||
	    count > ARRAY_SIZE(work.bus) - c8->page_checks)
		return -EIO;
	for (i = 0; i < count; i++) {
		u64 bus = xb_c8_owned_page(owner, i, count);
		size_t slot = r->start + i;
		if (!bus || !tt->pages[i] || page_to_phys(tt->pages[i]) != bus || bus != tt->dma_address[i] ||
		    bus > DMA_BIT_MASK(44) || work.expected[slot] || work.image[slot] != (bus | flags))
			return -EIO;
		for (j = 0; j < c8->page_checks; j++)
			if (bus == work.bus[j]) return -EEXIST;
		work.bus[c8->page_checks++] = bus;
		work.expected[slot] = bus | flags;
	}
	return 0;
}

static int c8_seal_table(struct amdgpu_device *adev)
{
	struct psp_context *p = &adev->psp;
	struct c8_workspace *q = &work;
	struct amdgpu_ring *r0 = &adev->sdma.instance[0].ring, *r1 = &adev->sdma.instance[1].ring;
	struct amdgpu_ip_block *ip = amdgpu_device_ip_get_ip_block(adev, AMD_IP_BLOCK_TYPE_SDMA);
	const struct {
		struct amdgpu_bo *bo;
		u64 addr;
	} list[] = {{adev->wb.wb_obj, adev->wb.gpu_addr},
	            {r0->ring_obj, r0->gpu_addr},
	            {r1->ring_obj, r1->gpu_addr},
	            {adev->firmware.fw_buf, adev->firmware.fw_buf_mc},
	            {q->from.obj, q->from.addr},
	            {q->to.obj, q->to.addr},
	            {q->commands.obj, q->commands.addr},
	            {p->fw_pri_bo, p->fw_pri_mc_addr},
	            {p->fence_buf_bo, p->fence_buf_mc_addr},
	            {p->cmd_buf_bo, p->cmd_buf_mc_addr}};
	unsigned i;
	int rc;
	if (!ip || !ip->status.sw || ip->status.hw || c8->rings != 2 || c8->backing != 3 || c8->hw_mask ||
	    (c8->fw_local ? (c8->gtt_bos || c8->vram_bos != 3 || c8->ptes != 15 ||
	                     c8->fw_objects != 4 + c8->km_opt || c8->fw_checks != 332 + c8->km_opt)
	                  : (c8->gtt_bos != 1 || c8->vram_bos != 2 || c8->ptes != ARRAY_SIZE(work.bus))) ||
	    work.expected || work.sealed || !work.image || !work.table || adev->gart.bo || adev->gart.ptr ||
	    xb_pci_has_mapper(c8->xb) || adev->gart.table_size != C8_TAB ||
	    adev->gart.num_gpu_pages != C8_SLOTS || !c8_local_current(adev))
		return -EINVAL;
	work.expected = kvzalloc(C8_TAB, GFP_KERNEL);
	if (!work.expected) return -ENOMEM;

	for (i = 0; i < ARRAY_SIZE(list); i++) {
		struct amdgpu_bo *bo = list[i].bo;
		if (!bo || !bo->tbo.resource) return -EINVAL;
		if ((i >= 7 || (i == 3 && c8->fw_local)) && bo->tbo.resource->mem_type == TTM_PL_VRAM) continue;
		rc = c8_collect_pages(adev, bo, list[i].addr);
		if (rc) return rc;
	}
	if (c8->page_checks != c8->ptes || memcmp(work.expected, work.image, C8_TAB)) return -EIO;
	work.sealed = true;
	c8->table_sealed = 1;
	return 0;
}

static bool c8_local_table_bo(struct amdgpu_device *adev, struct amdgpu_bo *bo, u64 addr)
{
	struct ttm_resource *r;
	u64 offset = addr - adev->gmc.vram_start;
	return bo && bo->tbo.pin_count && (r = bo->tbo.resource) &&
	       (bo->flags & AMDGPU_GEM_CREATE_VRAM_CONTIGUOUS) && r->mem_type == TTM_PL_VRAM &&
	       r->size == C8_TAB && addr >= adev->gmc.vram_start && !(addr & (PAGE_SIZE - 1)) &&
	       offset >= (32ULL << 20) && offset <= adev->gmc.real_vram_size - (4ULL << 20) - C8_TAB &&
	       r->start == (offset >> PAGE_SHIFT) && addr == amdgpu_bo_gpu_offset(bo);
}

static bool c8_pinned_layout(struct amdgpu_device *adev)
{
	u64 a = work.pad[0].addr, b = work.pad[1].addr, d = c8->table_addr, s = work.upload.addr;
	return !adev->gart.ptr && !adev->gart.bo && work.sealed && c8->table_sealed &&
	       c8_local_table_bo(adev, work.pad[0].obj, a) && c8_local_table_bo(adev, work.pad[1].obj, b) &&
	       c8_local_table_bo(adev, work.upload.obj, s) && c8_local_table_bo(adev, work.table, d) &&
	       ((a + C8_TAB == d && d + C8_TAB == b) || (b + C8_TAB == d && d + C8_TAB == a)) &&
	       (s + C8_TAB <= d - C8_TAB || s >= d + 2 * C8_TAB) &&
	       amdgpu_gmc_vram_mc2pa(adev, d) == d - adev->gmc.vram_start;
}

static bool c8_placements(struct amdgpu_device *adev)
{
	return c8_pinned_layout(adev) && c8_local_current(adev);
}

static u64 c8_sentinel(unsigned n, unsigned which)
{
	/* All sentinels have VALID clear and differ from zero. */
	return (0x5410000000000000ULL | ((u64)which << 48) | ((u64)n << 1) | (1ULL << 32));
}

static int c8_verify_table(bool copied)
{
	unsigned i, side;
	const volatile u64 *src = view[TAB_UPLOAD].cpu, *dst = view[TAB_TARGET].cpu;
	const volatile u64 *guards[2] = {view[TAB_LOW].cpu, view[TAB_HIGH].cpu};
	if (memcmp(work.expected, work.image, C8_TAB)) return -EIO;
	for (i = 0; i < C8_SLOTS; i++) {
		const u64 expected = work.expected[i];
		if (src[i] != expected || dst[i] != (copied ? expected : c8_sentinel(i, TAB_TARGET))) {
			c8->table_bad = i;
			return -EIO;
		}
		if (copied) {
			c8->table_matches++;
			if (!expected) c8->verified_zeros++;
		}
	}
	for (side = 0; side < 2; side++)
		for (i = 0; i < PAGE_SIZE / sizeof(u64); i++) {
			if (guards[side][i] != c8_sentinel(i, TAB_LOW + side)) {
				c8->table_bad = C8_SLOTS + side * (PAGE_SIZE / sizeof(u64)) + i;
				return -EIO;
			}
			if (copied) c8->table_guards++;
		}
	return 0;
}

static int c8_hdp_before_upload(struct amdgpu_device *adev);

static int c8_push_table(struct amdgpu_device *adev)
{
	unsigned i, side;
	u32 base = c8->ls_base[0];
	u64 src = work.upload.addr, dst = c8->table_addr;
	const u64 pa[] = {src, dst, dst - PAGE_SIZE, dst + C8_TAB};
	const u64 aperture = adev->gmc.aper_base;
	int rc;
	_Static_assert(C8_TAB <= LSDMA_PIO_COMMAND__BYTE_COUNT_MASK, "one local command");
	c8->stage = "table-placements";
	if (!c8_placements(adev)) return -ERANGE;
	c8->table_bos = 4;
	c8->stage = "table-map";
	for (i = 0; i < C8_MAPS; i++) {
		u64 len = i < TAB_LOW ? C8_TAB : PAGE_SIZE;
		u64 offset = pa[i] - adev->gmc.vram_start;
		if (offset > adev->gmc.aper_size - len) return -ERANGE;
		view[i].cpu = xb_iomap(aperture + offset, len, 0, &view[i].mapping);
		if (!view[i].cpu || !view[i].mapping || ((uintptr_t)view[i].cpu & 7)) return -ENOMEM;
		for (side = 0; side < i; side++)
			if (view[i].cpu == view[side].cpu) return -EIO;
	}

	c8->stage = "table-prime";
	if (!c8_placements(adev)) return -EBUSY;
	for (side = TAB_LOW; side <= TAB_HIGH; side++)
		for (i = 0; i < PAGE_SIZE / sizeof(u64); i++)
			view[side].cpu[i] = c8_sentinel(i, side);
	for (i = 0; i < C8_SLOTS; i++) {
		view[TAB_TARGET].cpu[i] = c8_sentinel(i, TAB_TARGET);
		view[TAB_UPLOAD].cpu[i] = c8_sentinel(i, TAB_UPLOAD);
	}
	mb();
	if (!c8_placements(adev)) return -EBUSY;
	for (i = 0; i < C8_SLOTS; i++)
		if (view[TAB_UPLOAD].cpu[i] != c8_sentinel(i, TAB_UPLOAD) ||
		    view[TAB_TARGET].cpu[i] != c8_sentinel(i, TAB_TARGET))
			return -EIO;
	if (!c8_placements(adev)) return -EBUSY;
	for (i = 0; i < C8_SLOTS; i++)
		view[TAB_UPLOAD].cpu[i] = work.image[i];
	mb();
	rc = c8_verify_table(false);
	if (rc) return rc;
	c8->table_primed = 1;
	if (c8->root_opt) {
		c8->stage = "native-hdp";
		rc = c8_hdp_before_upload(adev);
		if (rc) return rc;
	}
	c8->stage = "table-ready";
	mb();
	c8->table_before = c8_reg(adev, base + regLSDMA_PIO_STATUS);
	if (c8->table_before != 0x90000000 || !c8_placements(adev) || c8->table_attempts) return -EBUSY;
	/* No CPU stores to any of these four mappings during or after submission. */
	c8->stage = "table-copy";
	c8->table_attempts++;
	rc = amdgpu_lsdma_copy_mem(adev, src, dst, C8_TAB);
	c8->table_after = c8_reg(adev, base + regLSDMA_PIO_STATUS);
	c8->table_cmd = c8_reg(adev, base + regLSDMA_PIO_COMMAND);
	if (rc) return rc;
	c8->stage = "table-registers";
	if (c8->table_after != 0x90000000 || c8->table_cmd != C8_TAB ||
	    c8_reg(adev, base + regLSDMA_PIO_SRC_ADDR_LO) != lower_32_bits(src) ||
	    c8_reg(adev, base + regLSDMA_PIO_SRC_ADDR_HI) != upper_32_bits(src) ||
	    c8_reg(adev, base + regLSDMA_PIO_DST_ADDR_LO) != lower_32_bits(dst) ||
	    c8_reg(adev, base + regLSDMA_PIO_DST_ADDR_HI) != upper_32_bits(dst) || !c8_placements(adev))
		return -EIO;
	mb();
	c8->stage = "table-verify";
	rc = c8_verify_table(true);
	if (rc) return rc;
	if (c8->table_matches != C8_SLOTS || c8->verified_zeros != C8_SLOTS - c8->ptes ||
	    c8->table_guards != 2 * PAGE_SIZE / sizeof(u64) || !c8_placements(adev))
		return -EIO;
	c8->table_bytes = C8_TAB;
	c8->stage = "lsdma-gart-staged";
	return 0;
}

static int c8_stage_table(struct amdgpu_device *adev)
{
	unsigned i;
	int rc;
	if (!c8->local_opt || !c8->table_opt || c8->attempts || c8->table_attempts || work.sealed)
		return -EINVAL;
	c8->stage = "table-page-owners";
	c8->table_bad = ~0u;
	rc = c8_seal_table(adev);
	if (!rc) rc = c8_push_table(adev);
	for (i = 0; i < C8_MAPS; i++) {
		if (view[i].mapping) xb_iounmap(view[i].mapping);
		view[i].mapping = NULL;
		view[i].cpu = NULL;
	}
	return rc;
}
