/* SPDX-License-Identifier: MIT */
/* Normal signed PM firmware startup. Use the driver's existing runtime
 * checks and version queries. Feature enablement follows board identification. */
int xkpi_c8_psp_smc(struct psp_context *);
int smu_v13_0_check_fw_status(struct smu_context *);
int smu_v13_0_check_fw_version(struct smu_context *);
void smu_v13_0_0_set_ppt_funcs(struct smu_context *);
int smu_cmn_get_smc_version(struct smu_context *, u32 *, u32 *);
enum {
	C8_MSG = C8_MP0 + regMP1_SMN_C2PMSG_66,
	C8_ARG = C8_MP0 + regMP1_SMN_C2PMSG_82,
	C8_RESP = C8_MP0 + regMP1_SMN_C2PMSG_90,
	C8_FLAGS = 0x03b00000 | 0x03010024
};
static int c8_pm_sample(struct amdgpu_device *adev, u32 *value)
{
	unsigned int idx = adev->nbio.funcs->get_pcie_index_offset(adev);
	u32 old;
	int rc;
	if (idx != 0x14 || adev->nbio.funcs->get_pcie_data_offset(adev) != 0x15 || !c8_boot_owner(adev) ||
	    adev->pcie_rreg)
		return -EINVAL;
	old = c8_reg(adev, idx);
	if (old == ~0u) return -EIO;
	adev->pcie_rreg = amdgpu_device_indirect_rreg;
	*value = adev->pcie_rreg(adev, C8_FLAGS);
	rc = smu_v13_0_check_fw_status(&work.smu);
	adev->pcie_rreg = NULL;
	if (!c8_vm_owns(adev)) return -ENODEV;
	amdgpu_device_wreg(adev, idx, old, AMDGPU_REGS_NO_KIQ);
	if (c8_reg(adev, idx) != old || *value == ~0u || rc != ((*value & 1) ? 0 : -EIO)) return -EIO;
	return 0;
}
static int c8_pm_image(struct amdgpu_device *adev)
{
	struct psp_context *p = &adev->psp;
	struct amdgpu_firmware_info *fw = &adev->firmware.ucode[AMDGPU_UCODE_ID_SMC];
	const struct psp_gfx_rb_frame *f = p->km_ring.ring_mem + 1;
	const struct psp_gfx_cmd_load_ip_fw *cmd = &p->cmd_buf_mem->cmd.cmd_load_ip_fw;
	int rc;
	c8->stage = "pmfw-image";
	if (!c8_boot_owner(adev) || !fw->fw || fw->fw != adev->pm.fw || fw->ucode_id != AMDGPU_UCODE_ID_SMC ||
	    fw->ucode_size != 261632 || fw->mc_addr != c8->fw_addr[C8_PAYLOAD] + 40960 ||
	    fw->fw->size < fw->ucode_size + 256 || memcmp(fw->kaddr, fw->fw->data + 256, fw->ucode_size) ||
	    p->funcs->ring_get_wptr(p) != 16 || atomic_read(&p->fence_value) != 1 ||
	    *(volatile u32 *)p->fence_buf != 1 || c8_nonzero(f, sizeof(*f)) || adev->in_runpm ||
	    !adev->reset_domain || amdgpu_in_reset(adev) || adev->asic_funcs || adev->rmmio_remap.reg_offset)
		return -EINVAL;
	c8->stage = "pmfw-start";
	printf("AnathemaRadeonC8: entering %s version=%x\n", c8->stage, c8->smu_version);
	adev->asic_funcs = xkpi_c8_asic();
	adev->rmmio_remap.reg_offset = C8_HDP_MEM;
	c8->pm_load = 1;
	mb();
	rc = xkpi_c8_psp_smc(p);
	mb();
	adev->asic_funcs = NULL;
	adev->rmmio_remap.reg_offset = 0;
	if (!c8_vm_owns(adev)) return -ENODEV;
	c8->pm_fence = *(volatile u32 *)p->fence_buf;
	c8->pm_wp = p->funcs->ring_get_wptr(p);
	c8->pm_status = p->cmd_buf_mem->resp.status;
	c8->pm_frame = f->cmd_buf_addr_lo == lower_32_bits(p->cmd_buf_mc_addr) &&
	               f->cmd_buf_addr_hi == upper_32_bits(p->cmd_buf_mc_addr) &&
	               f->fence_addr_lo == lower_32_bits(p->fence_buf_mc_addr) &&
	               f->fence_addr_hi == upper_32_bits(p->fence_buf_mc_addr) && f->fence_value == 2;
	if (rc) return rc;
	c8->stage = "pmfw-reply";
	if (c8->pm_status || !c8->pm_frame || c8->pm_wp != 32 || c8->pm_fence != 2 ||
	    atomic_read(&p->fence_value) != 2 || p->cmd->resp.status ||
	    p->cmd_buf_mem->cmd_id != GFX_CMD_ID_LOAD_IP_FW || cmd->fw_type != GFX_FW_TYPE_SMU ||
	    cmd->fw_size != fw->ucode_size || cmd->fw_phy_addr_lo != lower_32_bits(fw->mc_addr) ||
	    cmd->fw_phy_addr_hi != upper_32_bits(fw->mc_addr) || !c8_boot_owner(adev))
		return -EIO;
	return 0;
}
static int c8_pmfw(struct amdgpu_device *adev)
{
	struct smu_context *s = &work.smu;
	unsigned i;
	u32 timeout = adev->usec_timeout;
	int rc;
	c8->stage = "pmfw-profile";
	if (!c8_boot_owner(adev) || !c8->toc_pinned || c8->toc_size != 19 * PSP_1_MEG ||
	    c8->toc_addr != 0x85fc000000ULL || c8->mp_bases != 3 || s->adev != adev || s->ppt_funcs ||
	    adev->reg_offset[MP1_HWIP][0] || adev->ip_versions[MP1_HWIP][0] != IP_VERSION(13, 0, 0) ||
	    !adev->nbio.funcs || !adev->nbio.funcs->get_pcie_index_offset ||
	    !adev->nbio.funcs->get_pcie_data_offset || s->smc_fw_version || s->smc_fw_if_version ||
	    s->smc_fw_state != SMU_FW_INIT || c8->smu_version != 0x4e8700 || c8->staged != 303104 ||
	    c8->payloads != 3)
		return -EINVAL;
	spin_lock_init(&adev->pcie_idx_lock);
	c8->stage = "pmfw-entry";
	rc = c8_pm_sample(adev, &c8->pm_before);
	if (rc) return rc;
	printf("AnathemaRadeonC8: MP1 entry flags=%x response=%x\n", c8->pm_before, c8_reg(adev, C8_RESP));
	/* The MP1 reply and interrupt-enable bit can survive a VFIO reset
	 * with no runtime behind them. In this measured state the normal
	 * initial-attach path must load SMU before querying its interface. */
	c8->stage = "pmfw-attach";
	if (c8->pm_initial || !c8->mp_pending || !adev->psp.pmfw_centralized_cstate_management ||
	    adev->in_runpm || !c8->post_pm || c8->pm_before != 1)
		return -EBUSY;
	if ((c8_reg(adev, C8_MSG) == 3 && !c8_reg(adev, C8_ARG) && !c8_reg(adev, C8_RESP)) ||
	    (!c8->warm && c8->mp_done == 4 && c8_reg(adev, C8_RESP) == 1)) {
		rc = c8_pm_image(adev);
		if (rc) return rc;
	} else if (!c8->warm || c8_reg(adev, C8_MSG) != 2 || c8_reg(adev, C8_ARG) != c8->smu_version ||
	           c8_reg(adev, C8_RESP) != 1)
		return -EBUSY;
	c8->stage = "pmfw-runtime";
	for (i = 0; i < 100; i++) {
		rc = c8_pm_sample(adev, &c8->pm_after);
		if (rc) return rc;
		if (c8->pm_after & 1) break;
		xb_sleep_ns(5000000ULL);
	}
	if (!(c8->pm_after & 1) || !c8_boot_owner(adev)) return -ETIME;
	c8->stage = "pmfw-mailbox";
	adev->reg_offset[MP1_HWIP][0] = c8->mp;
	smu_v13_0_0_set_ppt_funcs(s);
	c8->pm_msg = c8_reg(adev, C8_MSG);
	c8->pm_arg = c8_reg(adev, C8_ARG);
	c8->pm_resp = c8_reg(adev, C8_RESP);
	printf("AnathemaRadeonC8: PMFW transport status=%x fence=%u mp1=%x,%x,%x\n", c8->pm_status,
	       c8->pm_fence, c8->pm_msg, c8->pm_arg, c8->pm_resp);
	if (s->msg_reg != C8_MSG || s->param_reg != C8_ARG || s->resp_reg != C8_RESP ||
	    s->smc_driver_if_version != 0x3d || c8_reg(adev, C8_RESP) != 1) {
		adev->reg_offset[MP1_HWIP][0] = NULL;
		return -EBUSY;
	}
	mutex_init(&s->message_lock);
	adev->usec_timeout = 10000;
	c8->pm_asked = 1;
	rc = smu_cmn_get_smc_version(s, &c8->pm_if, &c8->pm_ver);
	/* The stock comparison is diagnostic for newer interfaces. This
	 * board still has to supply the exact measured firmware release. */
	if (!rc) rc = smu_v13_0_check_fw_version(s);
	adev->usec_timeout = timeout;
	adev->reg_offset[MP1_HWIP][0] = NULL;
	if (!c8_vm_owns(adev)) return -ENODEV;
	c8->pm_msg = c8_reg(adev, C8_MSG);
	c8->pm_arg = c8_reg(adev, C8_ARG);
	c8->pm_resp = c8_reg(adev, C8_RESP);
	if (rc) return rc;
	c8->stage = "pmfw-version";
	if (c8->pm_resp != 1 || c8->pm_msg != 2 || c8->pm_arg != c8->pm_ver ||
	    c8->pm_ver != c8->smu_version || (c8->pm_if != 0x41 && c8->pm_if != s->smc_driver_if_version) ||
	    s->smc_fw_state != SMU_FW_RUNTIME || !c8_boot_owner(adev))
		return -EIO;
	c8->pm_ok = 1;
	return 0;
}
