/* SPDX-License-Identifier: MIT */
/* Submit the stock firmware table through the normal PSP driver and
 * validate the returned reservation without activating or mapping it. */
const struct amdgpu_asic_funcs *xkpi_c8_asic(void);
int xkpi_c8_psp_toc(struct psp_context *);
static int c8_toc(struct amdgpu_device *adev)
{
	struct psp_context *p = &adev->psp;
	const struct psp_gfx_rb_frame *f = p->km_ring.ring_mem;
	const struct amdgpu_bo *bo;
	const struct ttm_resource *r;
	u64 a;
	u32 size;
	int rc;
	_Static_assert(sizeof(*f) == 64, "PSP frame size");
	c8->stage = "psp-toc-ready";
	if (!c8_boot_owner(adev) || !c8->live || !c8->km_match || !c8->km_created || !c8->mp_pending ||
	    !p->cmd || !p->cmd_buf_mem || !p->fence_buf || !p->toc.start_addr || !p->toc.size_bytes ||
	    p->toc.size_bytes > PSP_1_MEG || p->tmr_bo || p->boot_time_tmr ||
	    !p->pmfw_centralized_cstate_management || !p->autoload_supported || !p->funcs->ring_get_wptr ||
	    !p->funcs->ring_set_wptr || p->funcs->ring_get_wptr(p) || atomic_read(&p->fence_value) ||
	    c8_nonzero(p->fence_buf, PSP_FENCE_BUFFER_SIZE) || c8_nonzero(f, PAGE_SIZE) || !adev->hdp.funcs ||
	    adev->asic_funcs || adev->rmmio_remap.reg_offset || adev->psp_timeout != 20000 || c8->toc_issued)
		return -EINVAL;
	/* This single-device lab initializes only selected device services. */
	mutex_init(&p->mutex);
	adev->asic_funcs = xkpi_c8_asic();
	adev->rmmio_remap.reg_offset = C8_HDP_MEM;
	c8->stage = "psp-toc-request";
	printf("AnathemaRadeonC8: entering %s bytes=%u\n", c8->stage, p->toc.size_bytes);
	c8->toc_issued = 1;
	mb();
	rc = xkpi_c8_psp_toc(p);
	mb();
	adev->rmmio_remap.reg_offset = 0;
	adev->asic_funcs = NULL;
	if (!c8_vm_owns(adev)) return -ENODEV;
	c8->toc_wp = p->funcs->ring_get_wptr(p);
	c8->toc_fence = *(volatile u32 *)p->fence_buf;
	c8->toc_seq = atomic_read(&p->fence_value);
	c8->toc_status = p->cmd_buf_mem->resp.status;
	c8->toc_size = size = p->cmd_buf_mem->resp.tmr_size;
	c8->toc_addr = a = p->tmr_mc_addr;
	c8->toc_frame = f->cmd_buf_addr_lo == lower_32_bits(p->cmd_buf_mc_addr) &&
	                f->cmd_buf_addr_hi == upper_32_bits(p->cmd_buf_mc_addr) &&
	                f->fence_addr_lo == lower_32_bits(p->fence_buf_mc_addr) &&
	                f->fence_addr_hi == upper_32_bits(p->fence_buf_mc_addr) && f->fence_value == 1;
	if (rc) return rc;
	c8->stage = "psp-toc-reply";
	if (!c8->toc_frame || c8->toc_fence != 1 || c8->toc_wp != 16 || c8->toc_seq != 1 || c8->toc_status ||
	    !size || p->cmd->resp.status || p->cmd->resp.tmr_size != size ||
	    p->cmd_buf_mem->cmd_id != GFX_CMD_ID_LOAD_TOC || !c8_boot_owner(adev))
		return -EIO;
	c8->stage = "psp-toc-placement";
	bo = p->tmr_bo;
	if (!bo || !bo->tbo.pin_count || !(r = bo->tbo.resource) || r->mem_type != TTM_PL_VRAM ||
	    r->size != size || (a & (PSP_TMR_ALIGNMENT - 1)) || a != amdgpu_bo_gpu_offset(p->tmr_bo) ||
	    r->start != (a - adev->gmc.vram_start) / PAGE_SIZE || a < adev->gmc.vram_start + (32ULL << 20) ||
	    a > adev->gmc.vram_end + 1 - (4ULL << 20) - size)
		return -EINVAL;
	c8->toc_pinned = 1;
	return 0;
}
