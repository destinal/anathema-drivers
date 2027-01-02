/* SPDX-License-Identifier: MIT */
/* Temporary MMHUB domain for the owned C8 table. SDMA6 uses local VRAM via GFXHUB.
 * The C8 device has one private boot-time caller. All guest allocations
 * remain wired for the entire boot, including on an incomplete restore. */
void xkpi_c8_mmhub_cache(struct amdgpu_device *);
void xkpi_c8_mmhub_vmid0(struct amdgpu_device *);

enum { VM0_IDLE = 0x1fffe00, VM0_ON = VM0_IDLE | MMVM_CONTEXT0_CNTL__ENABLE_CONTEXT_MASK };
static const u32 vm_other[] = {regMMMC_VM_AGP_BASE,
                               regMMMC_VM_AGP_BOT,
                               regMMMC_VM_AGP_TOP,
                               regMMMC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB,
                               regMMMC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB,
                               regMMVM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32,
                               regMMVM_L2_PROTECTION_FAULT_DEFAULT_ADDR_HI32,
                               regMMVM_L2_CNTL2,
                               regMMVM_L2_CNTL3,
                               regMMVM_L2_CNTL4,
                               regMMVM_L2_CNTL5};
static const u32 vm_reset[] = {0, 0, 0, 0, 0, 0, 0, 0, 0x80100007, 0xc1, 0x3fe0};
static u32 vm_setup[ARRAY_SIZE(vm_other)];
static bool c8_vm_word(struct amdgpu_device *adev, u32 word, u32 expect)
{
	u32 got = c8_reg(adev, word);
	if (got == expect) return true;
	if (!c8->vm_mismatch) {
		c8->vm_mismatch = word;
		c8->vm_got = got;
		c8->vm_expected = expect;
	}
	return false;
}
static bool c8_vm_extra(struct amdgpu_device *adev, const u32 *want)
{
	unsigned i;
	for (i = 0; i < ARRAY_SIZE(vm_other); i++)
		if (!c8_vm_word(adev, C8_MMHUB + vm_other[i], want[i])) return false;
	if (!c8_vm_word(adev, C8_MMHUB + regMMVM_L2_PROTECTION_FAULT_CNTL, 0x3ffffffc) ||
	    !c8_vm_word(adev, C8_MMHUB + regMMVM_CONTEXTS_DISABLE, 0))
		return false;
	for (i = 1; i < 16; i++)
		if (!c8_vm_word(adev, C8_MMHUB + regMMVM_CONTEXT0_CNTL + i, VM0_IDLE)) return false;
	return true;
}
static bool c8_vm_owns(struct amdgpu_device *adev)
{
	return c8_db_present(adev) && adev->rmmio && adev->rmmio_base == 0x81000000 &&
	       xb_pci_read(c8->xb, 0x24, 4) == 0x81000000 && c8_reg(adev, 0xde3) == 24560 &&
	       c8_reg(adev, C8_REMAP_MEM) == C8_HDP_MEM && c8_reg(adev, C8_REMAP_REG) == C8_HDP_REG;
}
static bool c8_vm_profile(struct amdgpu_device *adev, u32 context)
{
	/* Expected postconditions of the pinned native helpers with a
	 * one-level GART, translate_further=false and UC system aperture. */
	u32 expected[] = {C8_HDP_MEM,
	                  C8_HDP_REG,
	                  context,
	                  c8->root_lo,
	                  c8->root_hi,
	                  lower_32_bits(adev->gmc.gart_start >> 12),
	                  upper_32_bits(adev->gmc.gart_start >> 12),
	                  lower_32_bits(adev->gmc.gart_end >> 12),
	                  upper_32_bits(adev->gmc.gart_end >> 12),
	                  0x1859,
	                  0x80e01,
	                  0x200000,
	                  0x217fff,
	                  0,
	                  0xe0000};
	unsigned i;
	_Static_assert(sizeof(expected) == sizeof(c8_words), "Expected profile");
	if (!c8_vm_owns(adev)) return false;
	c8->vm_ctx = c8_reg(adev, c8_words[2]);
	c8->vm_l1 = c8_reg(adev, c8_words[9]);
	c8->vm_l2 = c8_reg(adev, c8_words[10]);
	c8->vm_fault = c8_reg(adev, c8_words[13]);
	for (i = 0; i < ARRAY_SIZE(expected); i++)
		if (!c8_vm_word(adev, c8_words[i], expected[i])) return false;
	return c8_vm_extra(adev, vm_setup) && c8_vm_owns(adev) && c8->vm_ctx == context &&
	       c8->vm_l1 == expected[9] && c8->vm_l2 == expected[10] && !c8->vm_fault;
}
static bool c8_vm_sample(struct amdgpu_device *adev)
{
	if (!c8_vm_profile(adev, VM0_ON)) return false;
	c8->vm_samples++;
	return true;
}
static bool c8_vm_defaults(struct amdgpu_device *adev, u64 scratch)
{
	struct page *page = ttm_glob.dummy_read_page;
	size_t n = 0;
	void *owner, *mapping = NULL;
	u64 pa = amdgpu_gmc_vram_mc2pa(adev, scratch);
	u64 dummy = adev->dummy_page_addr;
	volatile u64 *cpu;
	unsigned i;
	if (!page || !dummy || (dummy & (PAGE_SIZE - 1)) || dummy >> 44 || page_to_phys(page) != dummy ||
	    !pa || (pa & (PAGE_SIZE - 1)) || pa > adev->gmc.real_vram_size - PAGE_SIZE)
		return false;
	owner = xkpi_buffer_handle(page, &n);
	if (!owner || n != 1 || xb_c8_owned_page(owner, 0, 1) != dummy) return false;
	c8->vm_dummy = 1;
	/* The middle of pad[0] is a separate owned page, disjoint from
	 * the sentinel pages immediately adjacent to the table. */
	cpu = xb_iomap(adev->gmc.aper_base + pa, PAGE_SIZE, 0, &mapping);
	if (!cpu || !mapping || ((uintptr_t)cpu & 7)) {
		if (mapping) xb_iounmap(mapping);
		return false;
	}
	for (i = 0; i < PAGE_SIZE / sizeof(*cpu); i++)
		cpu[i] = 0;
	mb();
	for (i = 0; i < PAGE_SIZE / sizeof(*cpu); i++)
		if (cpu[i]) break;
	xb_iounmap(mapping);
	if (i != PAGE_SIZE / sizeof(*cpu)) return false;
	vm_setup[0] = 0;
	vm_setup[1] = 0xffffff;
	vm_setup[2] = 0;
	vm_setup[3] = lower_32_bits(pa >> 12);
	vm_setup[4] = upper_32_bits(pa >> 12);
	vm_setup[5] = lower_32_bits(dummy >> 12);
	vm_setup[6] = upper_32_bits(dummy >> 12);
	/* C8 retains the requested invalidate bits. Observe this exact
	 * register image independently from engine 17's ACK. */
	vm_setup[7] = MMVM_L2_CNTL2__INVALIDATE_ALL_L1_TLBS_MASK | MMVM_L2_CNTL2__INVALIDATE_L2_CACHE_MASK;
	vm_setup[8] = 0x80130009;
	vm_setup[9] = 1;
	vm_setup[10] = 0x3fe0;
	return true;
}
static int c8_vm_activate(struct amdgpu_device *adev)
{
	struct amdgpu_gmc *mc = &adev->gmc;
	u64 end = mc->fb_end, scratch = work.pad[0].addr + C8_TAB / 2;
	_Static_assert(sizeof(vm_other) == sizeof(vm_reset), "VM register list");
	c8->stage = "vm0-ownership";
	if (!c8->tlb_opt || !c8->root_match || c8->vm_changed || !c8_vm_owns(adev) ||
	    !c8_profile_equal(adev, true) || c8->initial[9] != 0x501 || c8->initial[10] != 0x80602 ||
	    c8->initial[11] != 0x200000 || c8->initial[12] != 0x217fff || c8->initial[14] != 0xa0000 ||
	    mc->translate_further || mc->agp_start != 0xffffffffffffULL || mc->agp_end || mc->agp_size ||
	    mc->fb_start != 0x8000000000ULL || end != 0x85feffffffULL || c8->fb_top != 0x85ff ||
	    adev->mem_scratch.gpu_addr || !c8_vm_extra(adev, vm_reset))
		return -EBUSY;
	c8->stage = "vm0-defaults";
	if (!c8_vm_defaults(adev, scratch) || !c8_profile_equal(adev, true) || !c8_vm_extra(adev, vm_reset))
		return -EIO;
	c8->vm_prepared = 1;
	c8->stage = "vm0-cache";
	c8->vm_changed = 1;
	/* Keep the exact firmware aperture, including its reserved 16 MiB at
	 * the top. VRAM manager limits and allocatable bytes never change. */
	adev->mem_scratch.gpu_addr = scratch;
	mc->fb_end = (((u64)c8->fb_top + 1) << 24) - 1;
	xkpi_c8_mmhub_cache(adev);
	mc->fb_end = end;
	adev->mem_scratch.gpu_addr = 0;
	mb();
	if (!c8_vm_profile(adev, VM0_IDLE) || !c8_placements(adev)) return -EIO;
	c8->stage = "vm0-enable";
	xkpi_c8_mmhub_vmid0(adev);
	if (!c8_vm_sample(adev)) return -EIO;
	xb_delay_us(50);
	return c8_vm_sample(adev) ? 0 : -EIO;
}
/* Disable first. Never remove a root or its fault targets while the
 * context is live. No writes to the fault status or ACK. */
static int c8_vm_restore(struct amdgpu_device *adev)
{
	int i;
	u32 ctx;
	if (!c8_vm_owns(adev)) goto fail;
	ctx = c8_reg(adev, c8_words[2]);
	if (ctx == VM0_ON) amdgpu_device_wreg(adev, c8_words[2], VM0_IDLE, AMDGPU_REGS_NO_KIQ);
	if (!c8_restore_permitted(adev)) goto fail;
	c8->vm_disabled = 1;
	for (i = 9; i <= 10; i++) {
		if (!c8_restore_permitted(adev)) goto fail;
		amdgpu_device_wreg(adev, c8_words[i], c8->initial[i], AMDGPU_REGS_NO_KIQ);
		if (c8_reg(adev, c8_words[i]) != c8->initial[i]) goto fail;
	}
	for (i = ARRAY_SIZE(vm_other) - 1; i >= 0; i--) {
		if (!c8_restore_permitted(adev)) goto fail;
		amdgpu_device_wreg(adev, C8_MMHUB + vm_other[i], vm_reset[i], AMDGPU_REGS_NO_KIQ);
	}
	if (!c8_restore_permitted(adev)) goto fail;
	amdgpu_device_wreg(adev, c8_words[14], c8->initial[14], AMDGPU_REGS_NO_KIQ);
	if (!c8_vm_extra(adev, vm_reset) || !c8_profile_equal(adev, true)) goto fail;
	c8->vm_restored = 1;
	return 0;
fail:
	c8->stage = "vm0-restore-incomplete";
	return -EIO;
}
