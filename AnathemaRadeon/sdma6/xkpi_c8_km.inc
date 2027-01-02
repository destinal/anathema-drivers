/* SPDX-License-Identifier: MIT */
/* Local PSP command transport. The allocator and readiness reads use the
 * pinned vendor implementation and never change firmware or clock policy. */
#include "mp/mp_13_0_0_offset.h"
int xkpi_c8_psp_alloc(struct psp_context *);
enum {
	C8_MP0 = 0x16000,
	C8_BOOT = C8_MP0 + regMP0_SMN_C2PMSG_35,
	C8_ADDR = C8_MP0 + regMP0_SMN_C2PMSG_36,
	C8_VERSION = C8_MP0 + regMP0_SMN_C2PMSG_58,
	C8_RING = C8_MP0 + regMP0_SMN_C2PMSG_64,
	C8_TICK = C8_MP0 + regMP0_SMN_C2PMSG_81
};
static bool c8_nonzero(const volatile void *bytes, unsigned length)
{
	const volatile u32 *p = bytes;
	unsigned i;
	if (length & 3) return true;
	for (i = 0; i < length / 4; i++)
		if (p[i]) return true;
	return false;
}
static int c8_km_alloc(struct amdgpu_device *adev)
{
	struct psp_context *p = &adev->psp;
	struct psp_ring *ring = &p->km_ring;
	int rc;
	c8->stage = "psp-km-profile";
	if (!c8->fw_local || !c8->psp_sw || c8->fw_objects != 4 || c8->fw_checks != 332 ||
	    !c8_db_present(adev) || !p->pmfw_centralized_cstate_management || !p->autoload_supported ||
	    adev->no_hw_access || adev->debug_use_vram_fw_buf || adev->firmware.rbuf || ring->ring_mem ||
	    ring->ring_mem_mc_addr || ring->ring_size || ring->ring_wptr || c8->mp_bases != 3 ||
	    adev->firmware.load_type != AMDGPU_FW_LOAD_PSP || !p->funcs || !p->funcs->ring_create ||
	    !p->funcs->ring_stop || !p->funcs->bootloader_load_kdb || !p->funcs->bootloader_load_spl ||
	    !p->funcs->bootloader_load_sysdrv || !p->funcs->bootloader_load_sos ||
	    p->kdb.size_bytes != 5888 || p->spl.size_bytes != 672 || !p->sys.size_bytes ||
	    !p->sos.size_bytes || p->soc_drv.size_bytes || p->intf_drv.size_bytes || p->dbg_drv.size_bytes ||
	    p->ras_drv.size_bytes || p->ipkeymgr_drv.size_bytes || p->spdm_drv.size_bytes)
		return -EINVAL;
	c8->mp_parts = 4;
	c8->stage = "psp-km-alloc";
	rc = xkpi_c8_psp_alloc(p);
	if (rc) return rc;
	c8->stage = "psp-km-placement";
	if (ring->ring_type != PSP_RING_TYPE__KM || ring->ring_size != PAGE_SIZE || ring->ring_wptr)
		return -EINVAL;
	rc = c8_check_vram(adev, C8_KM, adev->firmware.rbuf, ring->ring_mem_mc_addr, ring->ring_mem,
	                   ring->ring_size);
	if (rc) return rc;
	c8->stage = "psp-km-clear";
	memset(ring->ring_mem, 0, PAGE_SIZE);
	memset(p->fence_buf, 0, PSP_FENCE_BUFFER_SIZE);
	memset(p->cmd_buf_mem, 0, PSP_CMD_BUFFER_SIZE);
	memset(p->fw_pri_buf, 0, PSP_1_MEG);
	mb();
	if (c8_nonzero(ring->ring_mem, PAGE_SIZE) || c8_nonzero(p->fence_buf, PSP_FENCE_BUFFER_SIZE) ||
	    c8_nonzero(p->cmd_buf_mem, PSP_CMD_BUFFER_SIZE) || c8_nonzero(p->fw_pri_buf, PSP_1_MEG) ||
	    !c8_db_present(adev))
		return -EIO;
	c8->km_clear = 1;
	return 0;
}
static int c8_heartbeat(struct amdgpu_device *adev, u32 first)
{
	/* Let the thread sleep between reads. The normal cold-boot tick can
	 * be much faster than the observed ~108 ms runtime cadence. */
	unsigned i;
	if (!first || first == ~0u) return -EIO;
	for (i = 0; i < 100; i++) {
		u32 tick;
		xb_sleep_ns(5000000ULL);
		if (!c8_vm_owns(adev) || c8_reg(adev, C8_VERSION) != 0x00310036) return -EIO;
		tick = c8_reg(adev, C8_TICK);
		if (!tick || tick == ~0u) return -EIO;
		if (tick != first) return 0;
	}
	return -ETIME;
}
static bool c8_km_idle(struct amdgpu_device *adev, bool warm)
{
	u32 state = c8_reg(adev, C8_RING), wptr = c8_reg(adev, C8_MP0 + regMP0_SMN_C2PMSG_67);
	u32 lo = c8_reg(adev, C8_MP0 + regMP0_SMN_C2PMSG_69);
	u32 hi = c8_reg(adev, C8_MP0 + regMP0_SMN_C2PMSG_70);
	u32 size = c8_reg(adev, C8_MP0 + regMP0_SMN_C2PMSG_71);
	if (warm && state == 0x80030000)
		return (wptr == 0 || wptr == 16 || wptr == 32 || wptr == 96) && lo == 0xfe7cf000 && hi == 0x85 &&
		       size == PAGE_SIZE;
	if (wptr) return false;
	return state == (warm ? 0x80000000 : 0) && !lo && !hi && !size;
}
static bool c8_transport_empty(struct amdgpu_device *adev, bool warm)
{
	if (c8_reg(adev, C8_BOOT) != 0x80000000 || c8_reg(adev, C8_ADDR) || !c8_km_idle(adev, warm))
		return false;
	if (!warm)
		return c8_reg(adev, 0x16061) == 0x80000000 && !c8_reg(adev, C8_VERSION) && !c8_reg(adev, C8_TICK);
	if (c8_reg(adev, 0x16061) || c8_reg(adev, C8_VERSION) != 0x00310036 ||
	    c8_heartbeat(adev, c8_reg(adev, C8_TICK)))
		return false;
	return c8_km_idle(adev, true) && !c8_reg(adev, 0x16061);
}
static int c8_km_ready(struct amdgpu_device *adev)
{
	struct psp_context *p = &adev->psp;
	unsigned i;
	int rc;
	c8->stage = "psp-km-ready";
	_Static_assert(regMP0_SMN_C2PMSG_35_BASE_IDX == 0 && regMP0_SMN_C2PMSG_36_BASE_IDX == 0 &&
	                   regMP0_SMN_C2PMSG_58_BASE_IDX == 0 && regMP0_SMN_C2PMSG_64_BASE_IDX == 0 &&
	                   regMP0_SMN_C2PMSG_81_BASE_IDX == 0,
	               "MP0 direct registers");
	if (!c8->km_clear || c8->fw_checks != 333 || c8->mp_bases != 3 || c8->mp[0] != C8_MP0 ||
	    adev->reg_offset[MP0_HWIP][0] || adev->ip_versions[MP0_HWIP][0] != IP_VERSION(13, 0, 0) ||
	    c8->vm_samples != 3 || c8->tlb_bad || c8->tlb_release != 1 || !c8_vm_profile(adev, VM0_ON) ||
	    adev->no_hw_access || !adev->usec_timeout)
		return -ENODEV;
	for (i = 0; i < 2; i++) {
		rc = psp_wait_for(p, C8_BOOT, 0x80000000, ~0u, false);
		if (rc) return rc;
		c8->mp_before = c8_reg(adev, C8_BOOT);
		c8->mp_addr = c8_reg(adev, C8_ADDR);
		c8->mp_ver = c8_reg(adev, C8_VERSION);
		c8->mp_tick = c8_reg(adev, C8_TICK);
		if (c8->mp_before != 0x80000000 || c8->mp_addr || (!c8->warm && (c8->mp_tick || c8->mp_ver)) ||
		    (c8->warm && (!c8->mp_tick || c8->mp_tick == ~0u || c8->mp_ver != 0x00310036)) ||
		    !c8_transport_empty(adev, c8->warm) || !c8_vm_profile(adev, VM0_ON))
			return -EBUSY;
		c8->mp_ready++;
		if (!i) xb_delay_us(100);
	}
	return 0;
}
