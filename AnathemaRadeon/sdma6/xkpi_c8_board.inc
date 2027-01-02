/* SPDX-License-Identifier: MIT */
/* Ask this device's running power firmware for its own read-only combo
 * table. The response window sits above the last graphics image, with
 * guard pages on either side. No writes to the board table or clocks. */
int smu_cmn_get_combo_pptable(struct smu_context *);
static u8 c8_first_combo[5424];
int xkpi_c8_board_summary(struct smu_context *, u32 *);
enum { C8_COMBO_AT = 3u << 20, C8_COMBO_SIZE = 0x4000 };
static int c8_board_read(struct amdgpu_device *adev)
{
	struct smu_context *s = &work.smu;
	struct smu_table_context *t = &s->smu_table;
	struct c8_allocation *a = &work.graphics;
	unsigned i, timeout = adev->usec_timeout;
	u8 *dst = (u8 *)a->cpu + C8_COMBO_AT;
	int rc;
	c8->stage = "board-profile";
	if (!c8_boot_owner(adev) || !c8->pm_ok || !c8->region_open || c8->gc_pending ||
	    c8->gc_done != c8->gc_items + 1 || !a->obj->tbo.pin_count ||
	    c8->gc_bytes > C8_COMBO_AT - PAGE_SIZE || a->addr != c8->gc_addr ||
	    adev->reg_offset[MP1_HWIP][0] || adev->asic_funcs || adev->rmmio_remap.reg_offset ||
	    s->smc_fw_state != SMU_FW_RUNTIME || !s->ppt_funcs || !s->ppt_funcs->init_smc_tables ||
	    !s->ppt_funcs->setup_pptable || !s->ppt_funcs->set_driver_table_location ||
	    t->driver_table.mc_address || t->combo_pptable || t->power_play_table || !adev->scpm_enabled ||
	    adev->scpm_status != 0x40000000 || c8_reg(adev, C8_RESP) != 1 || c8_reg(adev, C8_MSG) != 2 ||
	    c8_reg(adev, C8_ARG) != c8->smu_version)
		return -EBUSY;
	c8->stage = "board-allocate";
	rc = s->ppt_funcs->init_smc_tables(s);
	if (rc) return rc;
	if (!t->driver_pptable || !t->combo_pptable ||
	    t->tables[SMU_TABLE_COMBO_PPTABLE].size != C8_COMBO_SIZE)
		return -EINVAL;
	t->driver_table.size = C8_COMBO_SIZE;
	t->driver_table.cpu_addr = dst;
	c8->board_addr = t->driver_table.mc_address = a->addr + C8_COMBO_AT;
	memset(dst - PAGE_SIZE, 0xa5, PAGE_SIZE);
	memset(dst + C8_COMBO_SIZE, 0x5a, PAGE_SIZE);
	memset(dst, 0xcc, C8_COMBO_SIZE);
	memset(t->combo_pptable, 0x33, C8_COMBO_SIZE);
	mb();
	adev->reg_offset[MP1_HWIP][0] = c8->mp;
	adev->asic_funcs = xkpi_c8_asic();
	adev->rmmio_remap.reg_offset = C8_HDP_MEM;
	adev->usec_timeout = 10000;
	amdgpu_device_flush_hdp(adev, NULL);
	c8->stage = "board-window";
	rc = s->ppt_funcs->set_driver_table_location(s);
	if (!rc && c8_vm_owns(adev) && c8_reg(adev, C8_RESP) == 1 && c8_reg(adev, C8_MSG) == 0xf) {
		c8->board_set = 1;
		c8->stage = "board-transfer";
		rc = smu_cmn_get_combo_pptable(s);
		if (!rc && c8_vm_owns(adev) && c8_reg(adev, C8_MSG) == 0x12 && c8_reg(adev, C8_RESP) == 1 &&
		    !memcmp(dst, t->combo_pptable, C8_COMBO_SIZE) &&
		    !xkpi_c8_board_summary(s, c8->board_summary)) {
			memcpy(c8_first_combo, t->combo_pptable, sizeof(c8_first_combo));
			c8->stage = "board-repeat";
			memset(dst, 0x33, C8_COMBO_SIZE);
			memset(t->combo_pptable, 0xcc, C8_COMBO_SIZE);
			mb();
			amdgpu_device_flush_hdp(adev, NULL);
			rc = smu_cmn_get_combo_pptable(s);
			if (!rc) {
				const u8 *second = t->combo_pptable;
				/* Check every changed position. No byte outside the
				 * fixed header supplies input to any driver operation. */
				for (i = 0; i < sizeof(c8_first_combo); i++) {
					if (c8_first_combo[i] == second[i]) continue;
					if (!c8->board_diff++) c8->board_first = i;
					c8->board_last = i;
					if (c8_first_combo[i] == 0xcc && second[i] == 0x33) c8->board_stale++;
				}
				for (i = sizeof(c8_first_combo); i < C8_COMBO_SIZE; i++)
					if (second[i] != 0x33) c8->board_stale++;
				if (!memcmp(c8_first_combo, second, 18) && !c8->board_stale &&
				    !xkpi_c8_board_summary(s, c8->board_summary))
					c8->board_repeat = 18;
				else
					rc = -EIO;
			}
		} else if (!rc)
			rc = -EIO;
	} else if (!rc)
		rc = -EIO;
	mb();
	adev->usec_timeout = timeout;
	adev->asic_funcs = NULL;
	adev->rmmio_remap.reg_offset = 0;
	adev->reg_offset[MP1_HWIP][0] = NULL;
	if (!c8_vm_owns(adev)) return -ENODEV;
	c8->board_msg = c8_reg(adev, C8_MSG);
	c8->board_arg = c8_reg(adev, C8_ARG);
	c8->board_resp = c8_reg(adev, C8_RESP);
	for (i = 0; i < C8_COMBO_SIZE; i++)
		if (dst[i] != 0x33) c8->board_fresh++;
	for (i = 0; i < PAGE_SIZE; i++)
		if ((dst - PAGE_SIZE)[i] != 0xa5 || dst[C8_COMBO_SIZE + i] != 0x5a) return -EOVERFLOW;
	c8->board_guard = 2;
	if (rc) return rc;
	c8->stage = "board-verify";
	if (c8->board_msg != 0x12 || c8->board_resp != 1 || !c8->board_fresh ||
	    s->smc_fw_state != SMU_FW_RUNTIME || !c8_boot_owner(adev) ||
	    memcmp(dst, t->combo_pptable, C8_COMBO_SIZE))
		return -EIO;
	rc = xkpi_c8_board_summary(s, c8->board_summary);
	if (rc) return rc;
	c8->board_match = 1;
	return 0;
}
/* With firmware-managed power tables the vendor's normal startup omits
 * host table uploads and feature-mask writes. Only let the firmware
 * activate its own stock defaults after an exact board match. */
static int c8_power_start(struct amdgpu_device *adev)
{
	struct smu_context *s = &work.smu;
	unsigned timeout = adev->usec_timeout;
	uint64_t enabled = 0;
	int rc;
	c8->stage = "power-profile";
	if (!c8->board_match || c8->board_repeat != 18 || c8->board_stale || c8->board_guard != 2 ||
	    !c8->pm_load || !c8->pm_ok || c8->pm_if != 0x41 || !c8->region_open || !adev->scpm_enabled ||
	    adev->scpm_status != 0x40000000 || !c8_boot_owner(adev) || s->smc_fw_state != SMU_FW_RUNTIME ||
	    !s->ppt_funcs || !s->ppt_funcs->run_btc || !s->ppt_funcs->system_features_control ||
	    !s->ppt_funcs->get_enabled_mask || adev->reg_offset[MP1_HWIP][0] || !c8->gc_done ||
	    c8->gc_pending || c8_reg(adev, C8_RESP) != 1 || c8_reg(adev, C8_MSG) != 0x12)
		return -EBUSY;
	adev->reg_offset[MP1_HWIP][0] = c8->mp;
	adev->usec_timeout = 100000;
	c8->stage = "power-calibration";
	printf("AnathemaRadeonC8: entering power calibration on matched board\n");
	rc = s->ppt_funcs->run_btc(s);
	if (!rc && c8_boot_owner(adev) && c8_reg(adev, C8_MSG) == 0x36 && c8_reg(adev, C8_RESP) == 1) {
		c8->btc = 1;
		c8->stage = "power-features";
		rc = s->ppt_funcs->system_features_control(s, true);
		if (!rc && c8_vm_owns(adev) && c8_reg(adev, C8_MSG) == 6 && c8_reg(adev, C8_RESP) == 1) {
			c8->features = 1;
			c8->stage = "power-confirm";
			rc = s->ppt_funcs->get_enabled_mask(s, &enabled);
			c8->enabled = enabled;
		} else if (!rc)
			rc = -EIO;
	} else if (!rc)
		rc = -EIO;
	adev->usec_timeout = timeout;
	adev->reg_offset[MP1_HWIP][0] = NULL;
	if (!c8_vm_owns(adev)) return -ENODEV;
	c8->pm_last = c8_reg(adev, C8_MSG);
	c8->pm_reply = c8_reg(adev, C8_RESP);
	if (rc) return rc;
	return c8->features && c8->pm_reply == 1 && enabled && enabled != ~0ULL &&
	               s->smc_fw_state == SMU_FW_RUNTIME && c8_boot_owner(adev)
	           ? 0
	           : -EIO;
}
