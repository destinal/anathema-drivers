/* SPDX-License-Identifier: MIT */
/* Invoke the linked GMC 11 callback on the validated table.
 * Engine 17 is reserved by this driver for the GART. Observe the return
 * values of the real MMIO reads, with no extra reads of the semaphore. */
enum {
	C8_TSEM = C8_MMHUB + regMMVM_INVALIDATE_ENG17_SEM,
	C8_TREQ = C8_MMHUB + regMMVM_INVALIDATE_ENG17_REQ,
	C8_TACK = C8_MMHUB + regMMVM_INVALIDATE_ENG17_ACK,
	C8_TLO = C8_MMHUB + regMMVM_INVALIDATE_ENG17_ADDR_RANGE_LO32,
	C8_THI = C8_MMHUB + regMMVM_INVALIDATE_ENG17_ADDR_RANGE_HI32,
	C8_TCID = C8_MMHUB + regMMVM_L2_BANK_SELECT_RESERVED_CID2
};
static struct amdgpu_device *tlb_owner;
static u32 tlb_expect;
void xkpi_c8_tlb_event(struct amdgpu_device *, u32, u32, bool);
void xkpi_c8_tlb_event(struct amdgpu_device *adev, u32 reg, u32 value, bool write)
{
	if (!tlb_owner || tlb_owner != adev) return;
	if (reg == C8_TSEM && !write) {
		if (value == ~0u || c8->tlb_req) c8->tlb_bad++;
		if (value & 1) c8->tlb_sem++;
	} else if (reg == C8_TREQ && write) {
		if (c8->tlb_sem != 1 || c8->tlb_req || value != tlb_expect) c8->tlb_bad++;
		c8->tlb_req = value;
	} else if (reg == C8_TACK && !write) {
		if (value == ~0u || c8->tlb_req != tlb_expect || c8->tlb_release) c8->tlb_bad++;
		/* While the semaphore is held, ACK bit 16 reports the lock
		 * independently of the per-VMID response in bits 0 through 15. */
		c8->tlb_reads++;
		c8->tlb_raw = value;
		if (value & ~(MMVM_INVALIDATE_ENG17_ACK__PER_VMID_INVALIDATE_ACK_MASK |
		              MMVM_INVALIDATE_ENG17_ACK__SEMAPHORE_MASK))
			c8->tlb_bad++;
		switch (value & MMVM_INVALIDATE_ENG17_ACK__PER_VMID_INVALIDATE_ACK_MASK) {
		case 0:
			break;
		case 1:
			c8->tlb_acked++;
			if (!c8->tlb_before || c8->tlb_reads > 1) c8->tlb_edge = 1;
			break;
		default:
			c8->tlb_bad++;
		}
	} else if (reg == C8_TSEM && write) {
		if (value || c8->tlb_acked != 1 || c8->tlb_release) c8->tlb_bad++;
		c8->tlb_release++;
	} else if (reg == C8_TCID && write) {
		if (!c8->tlb_release || !(value & (1u << 25))) c8->tlb_bad++;
		c8->tlb_priv++;
	}
}

static int c8_tlb(struct amdgpu_device *adev)
{
	const unsigned index = AMDGPU_MMHUB0(0);
	struct amdgpu_vmhub *h = &adev->vmhub[index];
	u32 timeout = adev->usec_timeout;
	unsigned i;
	int rc = -EIO;
	c8->stage = "mmhub-tlb-profile";
	if (!c8->root_match || !c8_hdp_port(adev) || !c8_profile_equal(adev, true) ||
	    !adev->mmhub.funcs->init || !adev->gmc.gmc_funcs || !adev->gmc.gmc_funcs->flush_gpu_tlb ||
	    adev->gfx.kiq[0].ring.sched.ready || adev->mes.ring[0].sched.ready || tlb_owner || c8->tlb_req ||
	    adev->rmmio_remap.reg_offset || c8_reg(adev, C8_TLO) || c8_reg(adev, C8_THI) ||
	    c8_reg(adev, C8_MMHUB + regMMVM_CONTEXTS_DISABLE))
		return -EBUSY;
	for (i = 1; i < 16; i++)
		if (c8_reg(adev, C8_MMHUB + regMMVM_CONTEXT0_CNTL + i) != 0x01fffe00) return -EBUSY;
	adev->mmhub.funcs->init(adev);
	if (h->vm_inv_eng0_sem + 17 * h->eng_distance != C8_TSEM ||
	    h->vm_inv_eng0_req + 17 * h->eng_distance != C8_TREQ ||
	    h->vm_inv_eng0_ack + 17 * h->eng_distance != C8_TACK ||
	    h->vm_l2_bank_select_reserved_cid2 != C8_TCID || !h->vmhub_funcs ||
	    !h->vmhub_funcs->get_invalidate_req)
		return -ENODEV;
	tlb_expect = h->vmhub_funcs->get_invalidate_req(0, 0);
	c8->tlb_before = c8_reg(adev, C8_TACK);
	/* A VMID0 ACK can outlive the guest. Require a stable unlocked
	 * starting value and distinguish a level from a measured edge. */
	if ((tlb_expect & 0xffff) != 1 || c8->tlb_before > 1) return -EBUSY;

	spin_lock_init(&adev->gmc.invalidate_lock);
	c8->stage = "mmhub-tlb-range";
	amdgpu_device_wreg(adev, C8_TLO, 0xffffffffu, AMDGPU_REGS_NO_KIQ);
	amdgpu_device_wreg(adev, C8_THI, 0x1fu, AMDGPU_REGS_NO_KIQ);
	if (c8_reg(adev, C8_TLO) != 0xffffffffu || c8_reg(adev, C8_THI) != 0x1fu ||
	    c8_reg(adev, C8_TACK) != c8->tlb_before || !c8_hdp_port(adev) || !c8_profile_equal(adev, true))
		goto restore;
	if (c8->vm_opt && c8_vm_activate(adev)) goto restore;
	c8->stage = "mmhub-tlb-ack";
	adev->usec_timeout = 10000;
	adev->rmmio_remap.reg_offset = C8_HDP_MEM;
	tlb_owner = adev;
	adev->gmc.gmc_funcs->flush_gpu_tlb(adev, 0, index, 0);
	tlb_owner = NULL;
	adev->rmmio_remap.reg_offset = 0;
	adev->usec_timeout = timeout;
	c8->tlb_after = c8_reg(adev, C8_TACK);
	if (c8->tlb_sem == 1 && c8->tlb_req == tlb_expect && c8->tlb_acked == 1 && c8->tlb_release == 1 &&
	    c8->tlb_priv == 1 && c8->tlb_raw == (MMVM_INVALIDATE_ENG17_ACK__SEMAPHORE_MASK | 1u) &&
	    !c8->tlb_bad && c8->tlb_after == 1 &&
	    (c8->vm_opt ? c8_vm_sample(adev) : c8_profile_equal(adev, true)))
		rc = 0;
	if (!rc && c8->km_opt) rc = c8_km_ready(adev);
	if (!rc && c8->signed_opt) rc = c8_psp_startup(adev);
	/* A timed-out mailbox can still own its buffers. Preserve every
	 * mapping and stop, even if the rest of the profile looks idle. */
	if (c8->mp_pending) return rc ? rc : -EBUSY;
restore:
	if (c8->vm_changed && c8_vm_restore(adev)) rc = -EIO;
	if (!c8_restore_permitted(adev)) return -EIO;
	amdgpu_device_wreg(adev, C8_TLO, 0, AMDGPU_REGS_NO_KIQ);
	amdgpu_device_wreg(adev, C8_THI, 0, AMDGPU_REGS_NO_KIQ);
	if (c8_reg(adev, C8_TLO) || c8_reg(adev, C8_THI)) return -EIO;
	c8->tlb_restore = 1;
	return rc;
}
