/* SPDX-License-Identifier: MIT */
/* Check the dormant controller before any local memory reuse. No
 * transition is accepted from a running translation context. */
static const u32 entry_idle[] = {C8_HDP_MEM, C8_HDP_REG, VM0_IDLE, 0,        0,        0, 0,      0,
                                 0,          0x501,      0x80602,  0x200000, 0x217fff, 0, 0xa0000};

static int c8_entry_check(struct amdgpu_device *adev)
{
	unsigned i, sample;
	_Static_assert(sizeof(entry_idle) == sizeof(c8_words), "admission");
	c8->stage = "psp-entry-profile";
	for (sample = 0; sample < 2; sample++) {
		if (!c8_vm_owns(adev) || !c8_physical_idle(adev, VM0_IDLE) || !c8_transport_empty(adev, c8->warm))
			return -EBUSY;
		for (i = 0; i < ARRAY_SIZE(c8_words); i++)
			if (!c8_vm_word(adev, c8_words[i], entry_idle[i])) return -EIO;
		if (!c8_vm_extra(adev, vm_reset) || !c8_vm_word(adev, C8_TLO, 0) ||
		    !c8_vm_word(adev, C8_THI, 0) || c8_reg(adev, C8_TACK) > 1 || !c8_vm_owns(adev))
			return -EIO;
		if (!sample) xb_delay_us(200);
	}
	return 0;
}
static int c8_entry(struct amdgpu_device *adev)
{
	struct xb_pci_info info = {0};
	void *map = NULL;
	int rc;
	c8->stage = "psp-entry";
	xb_pci_info(c8->xb, &info);
	if (!c8->signed_opt || c8->mp_bases != 3 || c8->root_blocks != 7 || !c8_db_present(adev) ||
	    c8->idle != 2 || c8->fb_base != 0x8000 || c8->fb_top != 0x85ff || c8->vram_mb != 24560 ||
	    c8->fb_offset || !c8->lsdma || c8->ls_base[0] != 0x11400 || info.bar_phys[5] != 0x81000000 ||
	    info.bar_len[5] != 0x100000 || info.bar_phys[0] != 0x2000000000ULL ||
	    info.bar_len[0] != (32ULL << 30) || adev->no_hw_access || adev->rmmio || adev->rmmio_size ||
	    adev->rmmio_base)
		return -ENODEV;
	adev->rmmio = xb_iomap(info.bar_phys[5], info.bar_len[5], 0, &map);
	if (!adev->rmmio || !map) return -ENOMEM;
	adev->rmmio_base = info.bar_phys[5];
	adev->rmmio_size = info.bar_len[5];
	rc = c8_entry_check(adev);
	adev->rmmio = NULL;
	adev->rmmio_size = 0;
	adev->rmmio_base = 0;
	xb_iounmap(map);
	return rc;
}
