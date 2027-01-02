/* SPDX-License-Identifier: MIT */
/* Private, single-board glue for the existing drm-kmod objects. The
 * MMHUB helpers operate only inside the opted-in guest transaction. */
#if defined(XKPI_C8_WB)
int xkpi_c8_wb(struct amdgpu_device *);
int xkpi_c8_wb(struct amdgpu_device *adev) { return amdgpu_device_wb_init(adev); }
#elif defined(XKPI_C8_SOC)
void xkpi_c8_soc(struct amdgpu_device *);
void xkpi_c8_soc(struct amdgpu_device *adev) { soc21_init_doorbell_index(adev); }
const struct amdgpu_asic_funcs *xkpi_c8_asic(void);
const struct amdgpu_asic_funcs *xkpi_c8_asic(void) { return &soc21_asic_funcs; }
#elif defined(XKPI_C8_MMHUB)
/* Use the controller's own aperture helper. This sets the six address
 * registers only. No system domain enable, TLB operation or page walk. */
int xkpi_c8_mmhub_address(struct amdgpu_device *, struct amdgpu_bo *);
int xkpi_c8_mmhub_address(struct amdgpu_device *adev, struct amdgpu_bo *table)
{
	if (adev->gart.bo || adev->gart.ptr || !table || !table->tbo.pin_count ||
	    RREG32_SOC15(MMHUB, 0, regMMVM_CONTEXT0_CNTL) != 0x01fffe00)
		return -EINVAL;
	adev->gart.bo = table;
	mmhub_v3_0_init_gart_aperture_regs(adev);
	adev->gart.bo = NULL;
	return 0;
}
/* Only the VMID 0 subset. The full gart_enable callback enables user
 * contexts, which this single kernel client must leave untouched. */
void xkpi_c8_mmhub_cache(struct amdgpu_device *);
void xkpi_c8_mmhub_cache(struct amdgpu_device *adev)
{
	mmhub_v3_0_init_system_aperture_regs(adev);
	mmhub_v3_0_init_tlb_regs(adev);
	mmhub_v3_0_init_cache_regs(adev);
}
void xkpi_c8_mmhub_vmid0(struct amdgpu_device *);
void xkpi_c8_mmhub_vmid0(struct amdgpu_device *adev) { mmhub_v3_0_enable_system_domain(adev); }
#elif defined(XKPI_C8_PSP)
/* The stock kernel ring allocator sends no command. */
int xkpi_c8_psp_alloc(struct psp_context *);
int xkpi_c8_psp_alloc(struct psp_context *psp) { return psp_ring_init(psp, PSP_RING_TYPE__KM); }
int xkpi_c8_psp_toc(struct psp_context *);
int xkpi_c8_psp_toc(struct psp_context *psp) { return psp_tmr_init(psp); }
int xkpi_c8_psp_smc(struct psp_context *);
int xkpi_c8_psp_smc(struct psp_context *psp) { return psp_load_smu_fw(psp); }
int xkpi_c8_psp_region(struct psp_context *, bool);
int xkpi_c8_psp_region(struct psp_context *psp, bool attach)
{
	return attach ? psp_tmr_load(psp) : psp_tmr_terminate(psp);
}
#elif defined(XKPI_C8_GC)
int xkpi_c8_gfx_prepare(struct amdgpu_device *);
int xkpi_c8_gfx_prepare(struct amdgpu_device *adev)
{
	gfx_v11_0_set_imu_funcs(adev);
	gfx_v11_0_set_rlc_funcs(adev);
	return gfx_v11_0_init_microcode(adev);
}
#elif defined(XKPI_C8_UCODE)
int xkpi_c8_stage_one(struct amdgpu_device *, struct amdgpu_firmware_info *, u64, void *);
int xkpi_c8_stage_one(struct amdgpu_device *adev, struct amdgpu_firmware_info *fw, u64 mc, void *dst)
{
	return amdgpu_ucode_init_single_fw(adev, fw, mc, dst);
}
#elif defined(XKPI_C8_BOARD)
/* Inspect the metadata the linked PMFW client itself parsed. The
 * complete table remains private to the running driver. */
int xkpi_c8_board_summary(struct smu_context *, u32 *);
int xkpi_c8_board_summary(struct smu_context *s, u32 *v)
{
	struct smu_table_context *t = &s->smu_table;
	const struct smu_13_0_0_powerplay_table *b = t->combo_pptable;
	if (!b || !s->adev->scpm_enabled || t->tables[SMU_TABLE_COMBO_PPTABLE].size != 0x4000 ||
	    t->power_play_table || t->power_play_table_size)
		return -EINVAL;
	/* Only the prefix through format_id is common to the observed
	 * firmware and these headers. Do not decode the variable body. */
	v[0] = le16_to_cpu(b->header.structuresize);
	v[1] = b->header.format_revision;
	v[2] = b->header.content_revision;
	v[3] = b->table_revision;
	v[4] = le16_to_cpu(b->table_size);
	v[5] = le16_to_cpu(b->format_id);
	v[6] = le32_to_cpu(b->golden_pp_id);
	v[7] = le32_to_cpu(b->golden_revision);
	v[10] = sizeof(*b);
	v[11] = offsetof(struct smu_13_0_0_powerplay_table, smc_pptable);
	return v[0] == 5424 && v[1] == 20 && !v[2] && v[3] == 3 && v[4] == 832 && v[5] == 0x85 &&
	               v[6] == 3900 && v[7] == 20853
	           ? 0
	           : -EINVAL;
}
#elif defined(XKPI_C8_ENGINE)
int xkpi_c8_run(struct amdgpu_device *, unsigned);
void xkpi_c8_halt(struct amdgpu_device *);
int xkpi_c8_run(struct amdgpu_device *adev, unsigned i)
{
	return sdma_v6_0_gfx_resume_instance(adev, i, false);
}
void xkpi_c8_halt(struct amdgpu_device *adev) { sdma_v6_0_enable(adev, false); }
#elif defined(XKPI_C8_TTM)
int xkpi_c8_gtt(struct amdgpu_device *);
int xkpi_c8_gtt(struct amdgpu_device *adev)
{
	struct ttm_device *dev = &adev->mman.bdev;
	int rc;

	if (adev->gmc.is_app_apu || adev->gart.ptr || adev->mman.initialized ||
	    !adev->ddev.vma_offset_manager || !adev->gmc.gart_size)
		return -EINVAL;
	mutex_init(&adev->mman.gtt_window_lock);
	dma_set_max_seg_size(adev->dev, UINT_MAX);
	rc = ttm_device_init(dev, &amdgpu_bo_driver, adev->dev, NULL, adev->ddev.vma_offset_manager, false,
	                     false);
	if (rc) goto drop_lock;
	rc = amdgpu_gtt_mgr_init(adev, adev->gmc.gart_size);
	if (rc) {
		ttm_device_fini(dev);
		goto drop_lock;
	}
	/* Only TT is present. Do not run the full VRAM teardown on this device. */
	return 0;
drop_lock:
	mutex_destroy(&adev->mman.gtt_window_lock);
	return rc;
}
#endif
