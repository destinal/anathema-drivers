/* SPDX-License-Identifier: MIT */
/* Use only the stock MP0 13.0.0 callbacks and the vendor files supplied
 * to the driver. This lab option releases its firmware region before stopping.
 * No clock policy changes, persistent firmware updates or direct loading. */
enum {
	C8_KLO = C8_MP0 + regMP0_SMN_C2PMSG_69,
	C8_KHI = C8_MP0 + regMP0_SMN_C2PMSG_70,
	C8_KSIZE = C8_MP0 + regMP0_SMN_C2PMSG_71
};
static bool c8_boot_owner(struct amdgpu_device *adev)
{
	return !adev->no_hw_access && !amdgpu_sriov_vf(adev) &&
	       adev->firmware.load_type == AMDGPU_FW_LOAD_PSP && adev->reg_offset[MP0_HWIP][0] == c8->mp &&
	       c8_vm_profile(adev, VM0_ON) && c8_local_context(adev, VM0_ON);
}
#include "xkpi_c8_toc.inc"
#include "xkpi_c8_pmfw.inc"
#include "xkpi_c8_graphics.inc"
#include "xkpi_c8_region.inc"
static int c8_psp_startup(struct amdgpu_device *adev)
{
	struct psp_context *p = &adev->psp;
	const struct psp_funcs *ops = p->funcs;
	const struct psp_ring *ring = &p->km_ring;
	/* c8_km_alloc rejected any other nonempty boot descriptor. In
	 * particular the pinned SPL callback owns its payload selection. */
	const struct {
		const char *name;
		int (*load)(struct psp_context *);
	} phase[] = {{"psp-load-kdb", ops->bootloader_load_kdb},
	             {"psp-load-spl", ops->bootloader_load_spl},
	             {"psp-load-sys", ops->bootloader_load_sysdrv},
	             {"psp-load-sos", ops->bootloader_load_sos}};
	unsigned i;
	int rc = 0, command_rc = 0;
	const char *failed = NULL;
	c8->stage = "psp-start-check";
	_Static_assert(regMP0_SMN_C2PMSG_69_BASE_IDX == 0 && regMP0_SMN_C2PMSG_70_BASE_IDX == 0 &&
	                   regMP0_SMN_C2PMSG_71_BASE_IDX == 0,
	               "MP0 ring registers");
	if (c8->mp_ready != 2 || c8->mp_pending || c8->mp_steps || c8->mp_parts != 4 ||
	    c8->fw_checks != 333 || c8->fw_objects != C8_FW_COUNT ||
	    c8->fw_addr[C8_PRIMARY] != p->fw_pri_mc_addr || c8->fw_addr[C8_KM] != ring->ring_mem_mc_addr ||
	    c8->sos_bytes != 272400 || c8->psp_parts != 6 || c8->files != 11 ||
	    c8->training != PSP_MEM_TRAIN_NOT_SUPPORT || p->mem_train_ctx.sys_cache || !adev->scpm_enabled ||
	    adev->scpm_status != c8->scpm || p->boot_cfg_bitmask || adev->reg_offset[MP0_HWIP][0] ||
	    !p->sos_fw || !ring->ring_mem || !c8_transport_empty(adev, c8->warm) ||
	    c8_nonzero(ring->ring_mem, PAGE_SIZE) || c8_nonzero(p->fw_pri_buf, PSP_1_MEG))
		return -EBUSY;
	adev->reg_offset[MP0_HWIP][0] = c8->mp;
	if (!c8_boot_owner(adev)) {
		adev->reg_offset[MP0_HWIP][0] = NULL;
		return -ENODEV;
	}
	/* The memory decoder belongs exclusively to this guest. All data and
	 * command buffers referenced by these callbacks reside in card memory. */
	for (i = 0; !c8->warm && i < ARRAY_SIZE(phase); i++) {
		c8->stage = phase[i].name;
		if (!c8_boot_owner(adev) || c8_reg(adev, C8_TICK) != 0 || c8_reg(adev, C8_BOOT) != 0x80000000) {
			rc = -EBUSY;
			goto out;
		}
		printf("AnathemaRadeonC8: entering %s\n", c8->stage);
		c8->mp_pending = 1;
		c8->mp_steps++;
		mb();
		rc = phase[i].load(p);
		if (!c8_vm_owns(adev)) return -ENODEV;
		c8->mp_status = c8_reg(adev, C8_BOOT);
		c8->mp_page = c8_reg(adev, C8_ADDR);
		printf("AnathemaRadeonC8: %s rc=%d boot=%x page=%x\n", c8->stage, rc, c8->mp_status, c8->mp_page);
		if (rc) return rc;
		if (i + 1 < ARRAY_SIZE(phase) && c8->mp_status != 0x80000000) return -EIO;
		c8->mp_done++;
	}
	c8->stage = "psp-heartbeat";
	c8->sos_a = c8_reg(adev, C8_TICK);
	c8->sos_version = c8_reg(adev, C8_VERSION);
	if (!c8->sos_a || c8->sos_a == ~0u || !c8->sos_version || c8->sos_version == ~0u ||
	    c8->sos_version != 0x00310036 || (!c8->warm && c8->sos_version != p->sos.fw_version))
		return -EIO;
	rc = c8_heartbeat(adev, c8->sos_a);
	c8->sos_b = c8_reg(adev, C8_TICK);
	if (rc || !c8->sos_b || c8->sos_b == ~0u || c8->sos_a == c8->sos_b) return -EIO;
	c8->stage = "psp-transport-ready";
	rc = psp_wait_for(p, C8_RING, 0x80000000, 0x8000ffff, false);
	if (rc || !c8_transport_empty(adev, true)) return rc ? rc : -EIO;
	/* Sign-of-life and the independent queue-ready response establish
	 * completion of the boot phase. A warm attachment sends no loader commands. */
	c8->live = 1;
	c8->mp_pending = 0;
	if (!c8_boot_owner(adev)) {
		rc = -EIO;
		goto out;
	}
	c8->stage = "psp-transport-create";
	c8->mp_pending = 1;
	rc = ops->ring_create(p, PSP_RING_TYPE__KM);
	if (!c8_vm_owns(adev)) return -ENODEV;
	c8->km_status = c8_reg(adev, C8_RING);
	if (rc || (c8->km_status & 0x8000ffff) != 0x80000000) return rc ? rc : -EIO;
	c8->km_created = 1;
	if (c8_reg(adev, C8_KLO) == lower_32_bits(ring->ring_mem_mc_addr) &&
	    c8_reg(adev, C8_KHI) == upper_32_bits(ring->ring_mem_mc_addr) &&
	    c8_reg(adev, C8_KSIZE) == ring->ring_size)
		c8->km_match = 1;
	if (c8->toc_opt) {
		c8->pm_initial = c8_reg(adev, C8_MP0 + regMP0_SMN_C2PMSG_67);
		command_rc = c8_toc(adev);
		if (!command_rc && c8->pm_opt) command_rc = c8_pmfw(adev);
		if (c8->pm_load && c8->pm_fence != 2) return -EIO;
		if (!command_rc && c8->region_opt) command_rc = c8_region(adev);
		if (c8->region_pending || c8->gc_pending || c8->region_open)
			return command_rc ? command_rc : -EBUSY;
		if (command_rc) failed = c8->stage;
		if (c8->toc_issued && c8->toc_fence != 1) return -EIO;
	}
	/* Only a completed frame, or an empty queue, may be stopped. */
	c8->stage = "psp-transport-stop";
	if (!c8_vm_owns(adev)) return -ENODEV;
	rc = ops->ring_stop(p, PSP_RING_TYPE__KM);
	if (!c8_vm_owns(adev)) return -ENODEV;
	c8->km_stop = c8_reg(adev, C8_RING);
	if (rc || (c8->km_stop & 0x8000ffff) != 0x80000000) return rc ? rc : -EIO;
	c8->km_stopped = 1;
	c8->mp_pending = 0;
	c8->stage = "psp-transport-check";
	if (!c8->km_match || !c8_boot_owner(adev)) rc = -EIO;
	if (!rc && failed) {
		c8->stage = failed;
		rc = command_rc;
	}
out:
	if (!c8->mp_pending) adev->reg_offset[MP0_HWIP][0] = NULL;
	return rc;
}
