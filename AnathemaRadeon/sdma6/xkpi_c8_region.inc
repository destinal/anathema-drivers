/* SPDX-License-Identifier: MIT */
/* The ordinary PSP firmware commands own the reservation for the lifetime
 * of this transaction. Never CPU-map it. Keep all buffers pinned on timeout. */
int xkpi_c8_psp_region(struct psp_context *, bool);
enum { C8_ATTACH, C8_CONTEXT, C8_CONTROL, C8_RELEASE };
static int c8_region_request(struct amdgpu_device *adev, unsigned op, struct amdgpu_firmware_info *fw)
{
	struct psp_context *p = &adev->psp;
	const struct psp_gfx_cmd_resp *cmd = p->cmd_buf_mem;
	const unsigned prev = 1 + c8->pm_load + c8->region_count + c8->gc_sent, seq = prev + 1;
	const struct psp_gfx_rb_frame *f = p->km_ring.ring_mem + prev;
	int rc;
	if (op > C8_RELEASE || prev > 4 + c8->pm_load + c8->gc_sent || prev >= 63 || c8->gc_pending ||
	    c8->region_pending || !c8->mp_pending ||
	    (op == C8_ATTACH ? c8->region_open || prev != 1 + c8->pm_load : !c8->region_open) ||
	    !!fw != (op == C8_CONTEXT || op == C8_CONTROL) || !c8_boot_owner(adev) || !p->tmr_bo ||
	    p->tmr_mc_addr != c8->toc_addr || !p->tmr_bo->tbo.pin_count ||
	    amdgpu_bo_size(p->tmr_bo) != c8->toc_size || p->funcs->ring_get_wptr(p) != prev * 16 ||
	    atomic_read(&p->fence_value) != prev || *(volatile u32 *)p->fence_buf != prev ||
	    c8_nonzero(f, sizeof(*f)) || adev->asic_funcs || adev->rmmio_remap.reg_offset)
		return -EBUSY;
	printf("AnathemaRadeonC8: entering %s seq=%u\n", c8->stage, seq);
	c8->region_pending = 1;
	c8->region_count++;
	adev->asic_funcs = xkpi_c8_asic();
	adev->rmmio_remap.reg_offset = C8_HDP_MEM;
	mb();
	rc = fw ? psp_execute_ip_fw_load(p, fw) : xkpi_c8_psp_region(p, op == C8_ATTACH);
	mb();
	adev->rmmio_remap.reg_offset = 0;
	adev->asic_funcs = NULL;
	if (!c8_vm_owns(adev)) return -ENODEV;
	c8->region_fence = *(volatile u32 *)p->fence_buf;
	c8->region_wp = p->funcs->ring_get_wptr(p);
	c8->region_status[op] = cmd->resp.status;
	printf("AnathemaRadeonC8: op=%u rc=%d status=%x fence=%u wp=%u\n", op, rc, cmd->resp.status,
	       c8->region_fence, c8->region_wp);
	if (c8->region_fence != seq || c8->region_wp != seq * 16 || atomic_read(&p->fence_value) != seq ||
	    f->cmd_buf_addr_lo != lower_32_bits(p->cmd_buf_mc_addr) ||
	    f->cmd_buf_addr_hi != upper_32_bits(p->cmd_buf_mc_addr) ||
	    f->fence_addr_lo != lower_32_bits(p->fence_buf_mc_addr) ||
	    f->fence_addr_hi != upper_32_bits(p->fence_buf_mc_addr) || f->fence_value != seq ||
	    cmd->cmd_id != (fw                ? GFX_CMD_ID_LOAD_IP_FW
	                    : op == C8_ATTACH ? GFX_CMD_ID_SETUP_TMR
	                                      : GFX_CMD_ID_DESTROY_TMR) ||
	    p->cmd->resp.status != cmd->resp.status)
		return -EIO;
	c8->region_frames |= 1u << op;
	c8->region_pending = 0;
	if (rc || cmd->resp.status) return rc ? rc : -EIO;
	c8->region_done++;
	if (op == C8_ATTACH) {
		const struct psp_gfx_cmd_setup_tmr *m = &cmd->cmd.cmd_setup_tmr;
		c8->region_enter = c8->region_open = 1;
		if (m->buf_phy_addr_lo != lower_32_bits(c8->toc_addr) ||
		    m->buf_phy_addr_hi != upper_32_bits(c8->toc_addr) || m->buf_size != c8->toc_size ||
		    !m->bitfield.virt_phy_addr || m->bitfield.sriov_enabled ||
		    m->system_phy_addr_lo != 0xfc000000 || m->system_phy_addr_hi != 5)
			return -EIO;
		c8->region_meta = 1;
	} else if (op == C8_RELEASE) {
		c8->region_exit = 1;
		c8->region_open = 0;
	} else {
		const struct psp_gfx_cmd_load_ip_fw *image = &cmd->cmd.cmd_load_ip_fw;
		u64 addr = (u64)cmd->resp.fw_addr_hi << 32 | cmd->resp.fw_addr_lo;
		c8->ip_return[op - C8_CONTEXT] = addr;
		if (image->fw_size != fw->ucode_size || image->fw_phy_addr_lo != lower_32_bits(fw->mc_addr) ||
		    image->fw_phy_addr_hi != upper_32_bits(fw->mc_addr) ||
		    image->fw_type !=
		        (op == C8_CONTEXT ? GFX_FW_TYPE_SDMA_UCODE_TH0 : GFX_FW_TYPE_SDMA_UCODE_TH1) ||
		    fw->tmr_mc_addr_lo != cmd->resp.fw_addr_lo || fw->tmr_mc_addr_hi != cmd->resp.fw_addr_hi)
			return -EIO;
		c8->region_mask |= 1u << (op - C8_CONTEXT);
	}
	return c8_boot_owner(adev) ? 0 : -EIO;
}
static int c8_region(struct amdgpu_device *adev)
{
	struct psp_context *p = &adev->psp;
	struct amdgpu_firmware_info *group[2];
	const unsigned ids[] = {AMDGPU_UCODE_ID_SDMA_UCODE_TH0, AMDGPU_UCODE_ID_SDMA_UCODE_TH1};
	const unsigned sizes[] = {17408, 16896}, starts[] = {256, 17664}, offsets[] = {0, 20480};
	const char *failed;
	unsigned i;
	int rc, release;
	c8->stage = "sdma-fw-profile";
	if (!c8->pm_ok ||
	    (c8->pm_load && (c8->pm_fence != 2 || c8->pm_wp != 32 || !c8->pm_frame || c8->pm_status)) ||
	    c8->region_count || c8->region_enter || !c8->toc_pinned || p->boot_time_tmr || !p->tmr_bo ||
	    !p->autoload_supported || amdgpu_gmc_vram_pa(adev, p->tmr_bo) != 0x5fc000000ULL ||
	    p->tmr_mc_addr != 0x85fc000000ULL || c8->toc_size != 19 * PSP_1_MEG || c8->toc_fence != 1 ||
	    c8->toc_wp != 16 || !c8_boot_owner(adev))
		return -EINVAL;
	for (i = 0; i < 2; i++) {
		struct amdgpu_firmware_info *image = group[i] = &adev->firmware.ucode[ids[i]];
		if (image->ucode_id != ids[i] || !image->fw || image->fw != adev->sdma.instance[0].fw ||
		    image->ucode_size != sizes[i] || image->mc_addr != c8->fw_addr[C8_PAYLOAD] + offsets[i] ||
		    image->fw->size < starts[i] + sizes[i] || !image->kaddr ||
		    memcmp(image->kaddr, image->fw->data + starts[i], sizes[i]) || image->tmr_mc_addr_lo ||
		    image->tmr_mc_addr_hi)
			return -EINVAL;
	}
	if (c8->gc_opt && (rc = c8_graphics_stage(adev))) return rc;
	c8->stage = "sdma-fw-setup";
	rc = c8_region_request(adev, C8_ATTACH, NULL);
	for (i = 0; !rc && i < 2; i++) {
		c8->stage = i ? "sdma-fw-ctl" : "sdma-fw-ctx";
		rc = c8_region_request(adev, C8_CONTEXT + i, group[i]);
	}
	if (!rc && c8->gc_opt) rc = c8_graphics_start(adev);
	if (c8->gc_pending || c8->queues_live) return rc ? rc : -EBUSY;
	failed = c8->stage;
	if (c8->region_pending || !c8->region_open) return rc ? rc : -EIO;
	c8->stage = "sdma-fw-release";
	release = c8_region_request(adev, C8_RELEASE, NULL);
	if (release) return release;
	if (rc) {
		c8->stage = failed;
		return rc;
	}
	c8->stage = "sdma-fw-check";
	return c8->region_mask == 3 && c8->region_frames == 15 &&
	               c8->region_fence == 5 + c8->pm_load + c8->gc_sent &&
	               c8->region_wp == 16 * (5 + c8->pm_load + c8->gc_sent) && c8->region_done == 4 &&
	               c8->region_exit && c8->region_meta
	           ? 0
	           : -EIO;
}
