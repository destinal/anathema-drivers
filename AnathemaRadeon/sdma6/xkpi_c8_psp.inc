/* SPDX-License-Identifier: MIT */
/* Read the actual attached board's runtime database via an IOKit read-only
 * window. Its lifetime is exactly the call into this kernel component.
 * No fallback to indexed MMIO for out-of-window transfers. */
static bool c8_db_present(struct amdgpu_device *adev)
{
	const volatile unsigned *w = c8->runtime;
	if (adev != bound || !c8->runtime_seen || !w || c8->db_error ||
	    xb_pci_read(c8->xb, 0, 4) != 0x744c1002 || xb_pci_read(c8->xb, 4, 2) != 2 ||
	    xb_pci_read(c8->xb, 0x14, 4) != 0x20 || (xb_pci_read(c8->xb, 0x10, 4) & ~15u))
		return false;
	return w[0] == 0x01000ed5 && (w[1] & 0xffff) == 1 && w[2] == 6 && w[3] == 0x00040208 &&
	       w[130] == 0x40000000;
}

void xkpi_c8_psp_vram(struct amdgpu_device *, loff_t, void *, size_t, bool);
void xkpi_c8_psp_vram(struct amdgpu_device *adev, loff_t pos, void *buf, size_t size, bool write)
{
	u64 base = ((u64)c8->vram_mb << 20) - PSP_RUNTIME_DB_OFFSET;
	size_t at = (u64)pos - base;
	size_t i;
	const unsigned expected[] = {0, 4, 520, 0, 4};
	const unsigned lengths[] = {4, 516, 4, 4, 516};
	_Static_assert(sizeof(struct psp_runtime_data_directory) == 516, "C8 directory ABI");
	if (!buf || write || c8->reads >= ARRAY_SIZE(expected) || expected[c8->reads] != at ||
	    lengths[c8->reads] != size || !c8_db_present(adev)) {
		c8->db_error = 1;
		if (!write && buf && size <= 516) memset(buf, 0, size);
		return;
	}
	for (i = 0; i < size; i += 4) {
		u32 word = c8->runtime[(at + i) / 4];
		memcpy((u8 *)buf + i, &word, 4);
	}
	c8->reads++;
	if (!c8_db_present(adev)) c8->db_error = 2;
}

static int c8_exclude(struct amdgpu_device *adev, u64 offset, u64 bytes)
{
	struct amdgpu_vram_mgr *mgr = &adev->mman.vram_mgr;
	int rc = amdgpu_vram_mgr_reserve_range(mgr, offset, bytes);
	if (rc) return rc;
	if (amdgpu_vram_mgr_query_page_status(mgr, offset) ||
	    amdgpu_vram_mgr_query_page_status(mgr, offset + bytes - PAGE_SIZE))
		return -EIO;
	c8->vram_ranges++;
	return 0;
}

static int c8_vram(struct amdgpu_device *adev)
{
	struct xb_pci_info info = {0};
	u64 bytes = adev->gmc.real_vram_size;
	struct amdgpu_bo *table = NULL;
	u64 addr = 0;
	int rc;

	c8->stage = "vram-limits";
	xb_pci_info(c8->xb, &info);
	if (c8->idle != 2 || !c8_db_present(adev) || info.bar_phys[0] != 0x2000000000ULL ||
	    info.bar_len[0] != (32ULL << 30) || bytes != (24560ULL << 20) || c8->fb_base != 0x8000 ||
	    c8->fb_top != 0x85ff || c8->fb_offset)
		return -ENODEV;
	adev->gmc.aper_base = info.bar_phys[0];
	adev->gmc.aper_size = info.bar_len[0];
	c8->stage = "vram-mgr";
	rc = amdgpu_vram_mgr_init(adev);
	if (rc) return rc;
	c8->stage = "vram-exclusions";
	/* The C8 VBIOS report has a 4 MiB firmware reservation. Keep the first
	 * 32 MiB out of the allocator as well. Never train from this path. */
	rc = c8_exclude(adev, 0, 32ULL << 20);
	if (rc) return rc;
	rc = c8_exclude(adev, bytes - (4ULL << 20), 4ULL << 20);
	if (rc) return rc;
	c8->stage = "vram-table-bo";
	/* Keep the table as a normal full-sized, page-aligned kernel BO.
	 * For a staging run require owned neighbors on both sides. */
	if (c8->table_opt) {
		rc = amdgpu_bo_create_kernel(adev, adev->gart.table_size, PAGE_SIZE, AMDGPU_GEM_DOMAIN_VRAM,
		                             &work.pad[0].obj, &work.pad[0].addr, NULL);
		if (rc) return rc;
	}
	rc = amdgpu_bo_create_kernel(adev, adev->gart.table_size, PAGE_SIZE, AMDGPU_GEM_DOMAIN_VRAM, &table,
	                             &addr, NULL);
	if (rc) return rc;
	work.table = table;
	if (!table || !table->tbo.resource || !table->tbo.pin_count ||
	    table->tbo.resource->mem_type != TTM_PL_VRAM || addr < adev->gmc.vram_start + (32ULL << 20) ||
	    addr > adev->gmc.vram_start + bytes - (4ULL << 20) - adev->gart.table_size)
		return -ERANGE;
	c8->table_addr = addr;
	if (c8->table_opt) {
		rc = amdgpu_bo_create_kernel(adev, adev->gart.table_size, PAGE_SIZE, AMDGPU_GEM_DOMAIN_VRAM,
		                             &work.pad[1].obj, &work.pad[1].addr, NULL);
		if (rc) return rc;
		rc = amdgpu_bo_create_kernel(adev, adev->gart.table_size, PAGE_SIZE, AMDGPU_GEM_DOMAIN_VRAM,
		                             &work.upload.obj, &work.upload.addr, NULL);
		if (rc) return rc;
	}
	printf("AnathemaRadeonC8: VRAM table destination pinned, both ranges reserved\n");
	return 0;
}

static int c8_psp_bo(struct amdgpu_device *adev, struct amdgpu_bo *bo, u64 addr, unsigned size)
{
	int rc;
	if (!bo || !bo->tbo.resource || !bo->tbo.pin_count) return -EIO;
	if (bo->tbo.resource->mem_type == TTM_PL_TT) {
		rc = c8_pages(adev, bo, addr, size);
		if (!rc) rc = c8_add_pages(adev, bo);
		if (!rc) c8->gtt_bos++;
		return rc;
	}
	if (bo->tbo.resource->mem_type != TTM_PL_VRAM || addr < adev->gmc.vram_start + (32ULL << 20) ||
	    addr > adev->gmc.vram_end + 1 - (4ULL << 20) - size)
		return -ERANGE;
	c8->vram_bos++;
	return 0;
}

static int c8_psp_software(struct amdgpu_device *adev)
{
	struct psp_context *psp = &adev->psp;
	struct amdgpu_ip_block *ip = amdgpu_device_ip_get_ip_block(adev, AMD_IP_BLOCK_TYPE_PSP);
	int rc;
	c8->stage = "psp-profile";
	/* FirmwareInfo 3.4 on this exact C8 board has 0x00104001. Its two-stage
	 * BIST bit (0x400) is clear. There is no training allocation here.
	 * The pinned PSP code records a missing boot entry separately. */
	if (!ip || !ip->version->funcs->sw_init || ip->status.hw || ip->status.sw || !c8_db_present(adev) ||
	    psp->mem_train_ctx.init != PSP_MEM_TRAIN_NOT_SUPPORT || psp->mem_train_ctx.sys_cache ||
	    psp->mem_train_ctx.c2p_bo || adev->gart.ptr)
		return -ENODEV;
	c8->stage = "psp-sw-init";
	printf("AnathemaRadeonC8: entering PSP sw_init\n");
	if (adev->debug_use_vram_fw_buf) return -EBUSY;
	adev->debug_use_vram_fw_buf = c8->fw_local;
	rc = ip->version->funcs->sw_init(ip);
	adev->debug_use_vram_fw_buf = false;
	c8->scpm = adev->scpm_status;
	c8->training = psp->mem_train_ctx.init;
	if (rc) return rc;
	c8->stage = "psp-sw-check";
	if (!c8_db_present(adev) || c8->reads != 5 || c8->scpm != 0x40000000 || !adev->scpm_enabled ||
	    !psp->mem_train_ctx.enable_mem_training || c8->training != PSP_MEM_TRAIN_NOT_SUPPORT ||
	    psp->mem_train_ctx.sys_cache || !psp->cmd || !psp->fw_pri_buf || !psp->cmd_buf_mem ||
	    !psp->fence_buf || (psp->fw_pri_mc_addr & (PSP_1_MEG - 1)) || !psp->fw_pri_bo || ip->status.hw ||
	    psp->km_ring.ring_mem || adev->gart.ptr)
		return -EIO;
	rc = c8_psp_bo(adev, psp->fw_pri_bo, psp->fw_pri_mc_addr, PSP_1_MEG);
	if (!rc) rc = c8_psp_bo(adev, psp->fence_buf_bo, psp->fence_buf_mc_addr, PSP_FENCE_BUFFER_SIZE);
	if (!rc) rc = c8_psp_bo(adev, psp->cmd_buf_bo, psp->cmd_buf_mc_addr, PSP_CMD_BUFFER_SIZE);
	if (rc) return rc;
	if (c8->fw_local) {
		c8->stage = "psp-vram";
		if (c8->gtt_bos || c8->vram_bos != 3) return -EINVAL;
		rc = c8_check_vram(adev, C8_PRIMARY, psp->fw_pri_bo, psp->fw_pri_mc_addr, psp->fw_pri_buf,
		                   PSP_1_MEG);
		if (!rc)
			rc = c8_check_vram(adev, C8_FENCE, psp->fence_buf_bo, psp->fence_buf_mc_addr, psp->fence_buf,
			                   PSP_FENCE_BUFFER_SIZE);
		if (!rc)
			rc = c8_check_vram(adev, C8_COMMAND, psp->cmd_buf_bo, psp->cmd_buf_mc_addr, psp->cmd_buf_mem,
			                   PSP_CMD_BUFFER_SIZE);
		if (rc || c8->fw_objects != 4 || c8->fw_checks != 332) return rc ? rc : -EIO;
	}
	c8->psp_sw = 1;
	ip->status.sw = true;
	c8->stage = "psp-sw-ready";
	return 0;
}
