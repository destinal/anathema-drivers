/* SPDX-License-Identifier: MIT */
/* The display guard's registers: Granite Ridge. MMHUB 2.4.1 uses the 2.3 register layout. */
#include "amdgpu.h"
#include "dcn/dcn_3_1_5_offset.h"
#include "dcn/dcn_3_1_5_sh_mask.h"
#include "mmhub/mmhub_2_3_0_offset.h"
#include "xkpi_chip.h"

#define R(x) R_(x)
#define R_(x) reg##x
#include "xkpi_regs_dcn.h"
_Static_assert(mmMMMC_VM_FB_LOCATION_BASE_BASE_IDX == 1 && mmMMMC_VM_AGP_BOT_BASE_IDX == 1 && mmMMMC_VM_SYSTEM_APERTURE_HIGH_ADDR_BASE_IDX == 1, "register segments");

const struct xkpi_guard_regs xkpi_regs_dcn315 = {
	.name = "DCN 3.1.5",
	.pipe = { PIPE(0), PIPE(1), PIPE(2), PIPE(3) },
	.mmhub_seg = 1,
	.mmhub = { mmMMMC_VM_FB_LOCATION_BASE, mmMMMC_VM_FB_LOCATION_TOP, mmMMMC_VM_FB_OFFSET, mmMMMC_VM_AGP_BASE, mmMMMC_VM_AGP_BOT,
	    mmMMMC_VM_AGP_TOP, mmMMMC_VM_SYSTEM_APERTURE_LOW_ADDR, mmMMMC_VM_SYSTEM_APERTURE_HIGH_ADDR },
};
