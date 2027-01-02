/* SPDX-License-Identifier: MIT */
/* C8 MMHUB bring-up. Test the actual NBIO/HDP and MMHUB callbacks with
 * VMID0 disabled by default. No bus mastering or queue submission.
 * Preserve the native NBIO aliases and restore the address registers on exit. */
#include "nbio_v4_3.h"
#include "hdp_v6_0.h"
#include "mmhub_v3_0.h"
#include "nbio/nbio_4_3_0_offset.h"
#include <uapi/linux/kfd_ioctl.h>

enum {
	C8_REMAP_MEM = 0xd20 + regBIF_BX0_REMAP_HDP_MEM_FLUSH_CNTL,
	C8_REMAP_REG = 0xd20 + regBIF_BX0_REMAP_HDP_REG_FLUSH_CNTL,
	C8_MMHUB = 0x1a000,
	C8_HDP_MEM = (0xd20 + regBIF_BX_DEV0_EPF0_VF0_HDP_MEM_COHERENCY_FLUSH_CNTL) * 4,
	C8_HDP_REG = (0xd20 + regBIF_BX_DEV0_EPF0_VF0_HDP_REG_COHERENCY_FLUSH_CNTL) * 4
};
static const u32 c8_words[] = {C8_REMAP_MEM,
                               C8_REMAP_REG,
                               C8_MMHUB + regMMVM_CONTEXT0_CNTL,
                               C8_MMHUB + regMMVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32,
                               C8_MMHUB + regMMVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32,
                               C8_MMHUB + regMMVM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32,
                               C8_MMHUB + regMMVM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32,
                               C8_MMHUB + regMMVM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32,
                               C8_MMHUB + regMMVM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32,
                               C8_MMHUB + regMMMC_VM_MX_L1_TLB_CNTL,
                               C8_MMHUB + regMMVM_L2_CNTL,
                               C8_MMHUB + regMMMC_VM_SYSTEM_APERTURE_LOW_ADDR,
                               C8_MMHUB + regMMMC_VM_SYSTEM_APERTURE_HIGH_ADDR,
                               C8_MMHUB + regMMVM_L2_PROTECTION_FAULT_STATUS,
                               C8_MMHUB + regMMVM_L2_PROTECTION_FAULT_CNTL2};

static bool c8_snapshot(struct amdgpu_device *adev, u32 *out)
{
	unsigned i;
	if (!c8_placements(adev)) return false;
	for (i = 0; i < ARRAY_SIZE(c8_words); i++)
		out[i] = c8_reg(adev, c8_words[i]);
	return out[2] == 0x01fffe00 && !(out[2] & MMVM_CONTEXT0_CNTL__ENABLE_CONTEXT_MASK) && out[0] != ~0u &&
	       out[1] != ~0u && out[9] != ~0u && out[10] != ~0u && c8_placements(adev);
}

static bool c8_profile_equal(struct amdgpu_device *adev, bool root)
{
	u32 observed[ARRAY_SIZE(c8_words)], want[ARRAY_SIZE(c8_words)];
	memcpy(want, c8->initial, sizeof(want));
	if (root) {
		want[3] = c8->root_lo;
		want[4] = c8->root_hi;
		want[5] = lower_32_bits(adev->gmc.gart_start >> 12);
		want[6] = upper_32_bits(adev->gmc.gart_start >> 12);
		want[7] = lower_32_bits(adev->gmc.gart_end >> 12);
		want[8] = upper_32_bits(adev->gmc.gart_end >> 12);
	}
	return c8_snapshot(adev, observed) && !memcmp(observed, want, sizeof(want));
}

static bool c8_restore_permitted(struct amdgpu_device *adev)
{
	return c8_db_present(adev) && xb_pci_read(c8->xb, 0x24, 4) == 0x81000000 &&
	       c8_reg(adev, c8_words[2]) == 0x01fffe00;
}

/* NBIO already points the memory and register aliases at the native
 * per-function flush ports. Do not move these to the KFD user window. */
static bool c8_hdp_port(struct amdgpu_device *adev)
{
	return c8->root_blocks == 7 && c8->nb[2] == 0xd20 && c8->mm[0] == C8_MMHUB && c8->hdp[0] == 0xf20 &&
	       c8_placements(adev) && c8_reg(adev, C8_REMAP_MEM) == C8_HDP_MEM &&
	       c8_reg(adev, C8_REMAP_REG) == C8_HDP_REG;
}
static int c8_hdp_before_upload(struct amdgpu_device *adev)
{
	_Static_assert(KFD_MMIO_REMAP_HDP_MEM_FLUSH_CNTL == 0, "memory port");
	_Static_assert(regBIF_BX_DEV0_EPF0_VF0_HDP_MEM_COHERENCY_FLUSH_CNTL_BASE_IDX == 2 &&
	                   regBIF_BX_DEV0_EPF0_VF0_HDP_REG_COHERENCY_FLUSH_CNTL_BASE_IDX == 2,
	               "NBIO ports");
	if (c8->hdp_flush_issued || !c8_hdp_port(adev) || adev->rmmio_remap.reg_offset ||
	    adev->rmmio_remap.bus_addr)
		return -ENODEV;
	c8->hdp_active = 1;
	adev->rmmio_remap.reg_offset = C8_HDP_MEM;
	mb();
	hdp_v6_0_funcs.flush_hdp(adev, NULL);
	adev->rmmio_remap.reg_offset = 0;
	c8->hdp_flush_issued = 1;
	return c8_hdp_port(adev) ? 0 : -EIO;
}

int xkpi_c8_mmhub_address(struct amdgpu_device *, struct amdgpu_bo *);

#include "xkpi_c8_vm.inc"
#include "xkpi_c8_km.inc"
#include "xkpi_c8_boot.inc"
#include "xkpi_c8_tlb.inc"

static int c8_root_transaction(struct amdgpu_device *adev)
{
	u64 pd, old;
	int i;
	int rc = -EIO;
	c8->stage = "hub-root-address";
	pd = amdgpu_gmc_pd_addr(work.table);
	old = (u64)c8->initial[3] | ((u64)c8->initial[4] << 32);
	c8->root_lo = lower_32_bits(pd);
	c8->root_hi = upper_32_bits(pd);
	if (pd != (amdgpu_gmc_vram_mc2pa(adev, c8->table_addr) | AMDGPU_PTE_VALID) || !pd || old ||
	    c8->initial[13])
		return -EBUSY;
	c8->stage = "hub-address-window";
	if (!c8_hdp_port(adev) || c8->hdp_flush_issued != 1 || c8->initial[5] || c8->initial[6] ||
	    c8->initial[7] || c8->initial[8] || adev->gmc.gart_start != 0x7fff00000000ULL ||
	    adev->gmc.gart_end != 0x7fff1fffffffULL || !c8_profile_equal(adev, false))
		return -EBUSY;
	c8->stage = "hub-root";
	c8->root_attempts++;
	if (xkpi_c8_mmhub_address(adev, work.table)) return -EINVAL;
	if (c8_profile_equal(adev, true)) {
		xb_delay_us(50);
		if (c8_profile_equal(adev, true)) c8->root_match = 1;
	}
	if (c8->root_match) rc = c8->tlb_opt ? c8_tlb(adev) : 0;
	if (c8->mp_pending) return rc ? rc : -EBUSY;
	if (!c8_restore_permitted(adev)) goto restore;
	for (i = 8; i >= 5; i--) {
		if (!c8_restore_permitted(adev)) goto restore;
		amdgpu_device_wreg(adev, c8_words[i], c8->initial[i], AMDGPU_REGS_NO_KIQ);
	}
	if (!c8_restore_permitted(adev)) goto restore;
	adev->mmhub.funcs->setup_vm_pt_regs(adev, 0, old);
	if (!c8_profile_equal(adev, false)) goto restore;
	c8->root_restored = 1;
	/* Keep any invalidation failure even when root rollback is complete. */
restore:
	if (!c8_profile_equal(adev, false)) {
		c8->stage = "hub-restore-incomplete";
		return -EIO;
	}
	c8->hub_rollback = 1;
	if (!c8->root_restored) return -EIO;
	if (!rc)
		c8->stage = c8->signed_opt ? "psp-ring-stopped"
		            : c8->vm_opt   ? "mmhub-system-restored"
		            : !c8->tlb_opt ? "mmhub-disabled-root-verified"
		            : c8->tlb_edge ? "mmhub-invalidation-verified"
		                           : "mmhub-invalidation-observed";
	return rc;
}

static int c8_root(struct amdgpu_device *adev, u64 bar)
{
	int rc;
	_Static_assert(sizeof(c8_words) == sizeof(c8->initial), "C8 snapshot");
	_Static_assert(regBIF_BX0_REMAP_HDP_MEM_FLUSH_CNTL_BASE_IDX == 2 &&
	                   regBIF_BX0_REMAP_HDP_REG_FLUSH_CNTL_BASE_IDX == 2,
	               "NBIO segment");
	c8->stage = "hub-profile";
	if (!c8->table_opt || c8->root_blocks != 7 || c8->table_bytes != C8_TAB || c8->root_attempts ||
	    bar != 0x81000000 || adev->rmmio_size != (1U << 20) || adev->rmmio_base ||
	    adev->rmmio_remap.reg_offset || adev->rmmio_remap.bus_addr || c8->nb[2] != 0xd20 ||
	    c8->mm[0] != C8_MMHUB || c8->hdp[0] != 0xf20 || adev->mmhub.funcs != &mmhub_v3_0_funcs ||
	    !adev->mmhub.funcs->setup_vm_pt_regs || adev->nbio.funcs || adev->hdp.funcs ||
	    adev->reg_offset[NBIO_HWIP][0] || adev->reg_offset[MMHUB_HWIP][0] ||
	    adev->reg_offset[HDP_HWIP][0] || adev->ip_versions[NBIO_HWIP][0] ||
	    adev->ip_versions[HDP_HWIP][0] || adev->ip_versions[MMHUB_HWIP][0] != IP_VERSION(3, 0, 0))
		return -ENODEV;
	c8->stage = "hub-snapshot";
	if (!c8_snapshot(adev, c8->initial)) return -ENODEV;
	xb_delay_us(100);
	if (!c8_profile_equal(adev, false)) return -EBUSY;
	c8->sampled = 2;
	adev->rmmio_base = bar;
	adev->ip_versions[NBIO_HWIP][0] = IP_VERSION(4, 3, 0);
	adev->ip_versions[HDP_HWIP][0] = IP_VERSION(6, 0, 0);
	adev->reg_offset[NBIO_HWIP][0] = c8->nb;
	adev->reg_offset[MMHUB_HWIP][0] = c8->mm;
	adev->reg_offset[HDP_HWIP][0] = c8->hdp;
	adev->nbio.funcs = &nbio_v4_3_funcs;
	adev->hdp.funcs = &hdp_v6_0_funcs;
	rc = c8_root_transaction(adev);
	if (c8->mp_pending) return rc ? rc : -EBUSY;
	adev->rmmio_base = 0;
	adev->rmmio_remap.reg_offset = 0;
	adev->rmmio_remap.bus_addr = 0;
	adev->nbio.funcs = NULL;
	adev->hdp.funcs = NULL;
	adev->reg_offset[NBIO_HWIP][0] = NULL;
	adev->reg_offset[MMHUB_HWIP][0] = NULL;
	adev->reg_offset[HDP_HWIP][0] = NULL;
	adev->ip_versions[NBIO_HWIP][0] = 0;
	adev->ip_versions[HDP_HWIP][0] = 0;
	return rc;
}
