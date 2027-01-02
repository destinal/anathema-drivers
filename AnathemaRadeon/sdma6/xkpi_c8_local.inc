/* SPDX-License-Identifier: MIT */
/* Private C8 opt-in for a single local VRAM transfer on the independent
 * LSDMA 6.0.0 block. No scheduler, SDMA doorbell, host DMA or display change.
 * Addresses come only from pinned VRAM BOs owned by this attachment. */
#include "amdgpu_lsdma.h"
#include "lsdma_v6_0.h"
#include "lsdma/lsdma_6_0_0_offset.h"
#include "lsdma/lsdma_6_0_0_sh_mask.h"
#include "mmhub/mmhub_3_0_0_offset.h"
#include "mmhub/mmhub_3_0_0_sh_mask.h"

enum { C8_LOCAL_SIZE = 4 * 4096, C8_OFFSET = 4096, C8_LENGTH = 4096 };
struct c8_local {
	struct amdgpu_bo *obj;
	u64 start;
	void *mapping;
	volatile u32 *cpu;
};
static struct c8_local local_vram[2];

static int c8_local_bo(struct amdgpu_device *adev, struct c8_local *p)
{
	struct ttm_resource *r;
	u64 offset;
	int rc = amdgpu_bo_create_kernel(adev, C8_LOCAL_SIZE, PAGE_SIZE, AMDGPU_GEM_DOMAIN_VRAM, &p->obj,
	                                 &p->start, NULL);
	if (rc) return rc;
	if (!p->obj || !p->obj->tbo.pin_count || !(r = p->obj->tbo.resource) || r->mem_type != TTM_PL_VRAM ||
	    r->size != C8_LOCAL_SIZE || !(p->obj->flags & AMDGPU_GEM_CREATE_VRAM_CONTIGUOUS) ||
	    p->start != amdgpu_bo_gpu_offset(p->obj) || p->start < adev->gmc.vram_start)
		return -EIO;
	offset = p->start - adev->gmc.vram_start;
	if (offset < (32ULL << 20) || offset > adev->gmc.real_vram_size - (4ULL << 20) - C8_LOCAL_SIZE ||
	    (offset & (PAGE_SIZE - 1)) || r->start != (offset >> PAGE_SHIFT) ||
	    p->start + C8_LOCAL_SIZE > c8->table_addr)
		return -ERANGE;
	p->cpu = xb_iomap(adev->gmc.aper_base + offset, C8_LOCAL_SIZE, 0, &p->mapping);
	if (!p->cpu || !p->mapping) return -ENOMEM;
	return 0;
}

static u32 c8_local_word(unsigned n, unsigned dst, bool after)
{
	const bool payload = n >= C8_OFFSET / 4 && n < (C8_OFFSET + C8_LENGTH) / 4;
	u32 value = c8->seed ^ ((n + 1) * 0x9e3779b9u);
	if (!payload) value ^= 0x78a52035u;
	return dst && (!payload || !after) ? ~value : value;
}

static int c8_local_match(bool after)
{
	unsigned which, n;
	for (which = 0; which < 2; which++) {
		const volatile u32 *cpu = local_vram[which].cpu;
		for (n = 0; n < C8_LOCAL_SIZE / 4; n++)
			if (cpu[n] != c8_local_word(n, which, after)) {
				c8->bad = which * C8_LOCAL_SIZE + n * 4;
				return -EIO;
			}
	}
	return 0;
}

static u32 c8_reg(struct amdgpu_device *adev, u32 word)
{
	if (!adev->rmmio || word >= adev->rmmio_size / 4) return ~0u;
	return amdgpu_device_rreg(adev, word, AMDGPU_REGS_NO_KIQ);
}

static bool c8_physical_idle(struct amdgpu_device *adev, u32 context)
{
	const u32 dc = 0x34c0, hub = 0x1a000;
	unsigned i;
	if (!c8_db_present(adev) || c8->idle != 2 || c8->ls_base[0] != 0x11400 || adev->gart.ptr ||
	    xb_pci_read(c8->xb, 0x24, 4) != 0x81000000 || c8_reg(adev, 0xde3) != 24560 ||
	    c8_reg(adev, 0x16061) != ((c8->warm || c8->live) ? 0 : 0x80000000u) ||
	    ((c8->warm || c8->live) && (c8_reg(adev, 0x1607a) != 0x00310036 || !c8_reg(adev, 0x16091) ||
	                                c8_reg(adev, 0x16091) == ~0u)) ||
	    c8_reg(adev, hub + regMMVM_CONTEXT0_CNTL) != context ||
	    c8_reg(adev, hub + 0x8ec) != c8->fb_base || c8_reg(adev, hub + 0x8ed) != c8->fb_top ||
	    c8_reg(adev, hub + 0x8d7) != 0 || c8_reg(adev, dc + 0xca) != 0x10000 ||
	    c8_reg(adev, dc + 0x95) != (c8->post_pm ? 0u : 1u))
		return false;
	/* The same four DCN 3.2 pipes and zero clock requests as the two
	 * independent samples in xtxDark. Never set blanking or clock bits. */
	for (i = 0; i < 4; i++)
		if (c8_reg(adev, dc + 0x80 + i * 2) != (c8->post_pm ? 1u : 0u) ||
		    c8_reg(adev, dc + 0x5f3 + i * 0xdc) != (c8->post_pm ? 0xf100bu : (0xf000a | (i << 4))) ||
		    c8_reg(adev, dc + 0x1b41 + i * 0x80) != (c8->post_pm ? 0x100u : 0x300u) ||
		    (c8_reg(adev, dc + 0x5f4 + i * 0xdc) & 1) || (c8_reg(adev, dc + 0xcc5 + i * 0x16b) & 0x10) ||
		    c8_reg(adev, dc + 0x81 + i * 2) != 0x10000000)
			return false;
	return c8_reg(adev, c8->ls_base[0] + regLSDMA_PIO_CONTROL) == 0 &&
	       c8_reg(adev, c8->ls_base[0] + regLSDMA_PIO_STATUS) == 0x90000000 && c8_db_present(adev);
}

static bool c8_local_context(struct amdgpu_device *adev, u32 context)
{
	return c8->psp_sw && c8->table_addr && c8_physical_idle(adev, context);
}
static bool c8_local_current(struct amdgpu_device *adev) { return c8_local_context(adev, 0x01fffe00); }

static int c8_local_transfer(struct amdgpu_device *adev)
{
	struct c8_local *src = &local_vram[0], *dst = &local_vram[1];
	const u32 base = c8->ls_base[0];
	unsigned which, n;
	int rc;

	c8->stage = "lsdma-idle";
	c8->before = c8_reg(adev, base + regLSDMA_PIO_STATUS);
	if (c8->before != 0x90000000 || !c8_local_current(adev)) return -EBUSY;
	c8->stage = "lsdma-allocate";
	if ((rc = c8_local_bo(adev, src)) || (rc = c8_local_bo(adev, dst))) return rc;
	if (src->obj == dst->obj || src->cpu == dst->cpu ||
	    (src->start < dst->start + C8_LOCAL_SIZE && dst->start < src->start + C8_LOCAL_SIZE))
		return -EINVAL;
	c8->ls_src = src->start + C8_OFFSET;
	c8->ls_dst = dst->start + C8_OFFSET;
	c8->stage = "lsdma-prime";
	if (!c8_local_current(adev)) return -EBUSY;
	c8->seed = (u32)xb_uptime_ns() ^ 0xc891744cu;
	c8->bad = ~0u;
	for (which = 0; which < 2; which++)
		for (n = 0; n < C8_LOCAL_SIZE / 4; n++)
			local_vram[which].cpu[n] = c8_local_word(n, which, false);
	mb();
	rc = c8_local_match(false);
	if (rc) return rc;
	c8->primed = 1;
	if (!c8_local_current(adev)) return -EBUSY;
	/* No CPU stores to either VRAM mapping below this point. */
	c8->stage = "lsdma-copy";
	printf("AnathemaRadeonC8: LSDMA VRAM primed src=%llx dst=%llx seed=%x\n", c8->ls_src, c8->ls_dst,
	       c8->seed);
	c8->attempts++;
	rc = amdgpu_lsdma_copy_mem(adev, c8->ls_src, c8->ls_dst, C8_LENGTH);
	c8->after = c8_reg(adev, base + regLSDMA_PIO_STATUS);
	c8->command = c8_reg(adev, base + regLSDMA_PIO_COMMAND);
	if (rc) return rc;
	c8->stage = "lsdma-verify";
	if (c8->after != 0x90000000 || c8->command != C8_LENGTH ||
	    c8_reg(adev, base + regLSDMA_PIO_SRC_ADDR_LO) != lower_32_bits(c8->ls_src) ||
	    c8_reg(adev, base + regLSDMA_PIO_SRC_ADDR_HI) != upper_32_bits(c8->ls_src) ||
	    c8_reg(adev, base + regLSDMA_PIO_DST_ADDR_LO) != lower_32_bits(c8->ls_dst) ||
	    c8_reg(adev, base + regLSDMA_PIO_DST_ADDR_HI) != upper_32_bits(c8->ls_dst) ||
	    !c8_local_current(adev))
		return -EIO;
	mb();
	rc = c8_local_match(true);
	if (rc || !c8_local_current(adev)) return rc ? rc : -EBUSY;
	c8->copied = C8_LENGTH;
	c8->stage = "lsdma-vram-verified";
	return 0;
}

#include "xkpi_c8_stage.inc"
#include "xkpi_c8_root.inc"

static int c8_local_start(struct amdgpu_device *adev)
{
	struct xb_pci_info info = {0};
	void *map = NULL;
	unsigned i;
	int rc;
	u32 timeout = adev->usec_timeout;
	c8->stage = "lsdma-profile";
	xb_pci_info(c8->xb, &info);
	if (!c8->lsdma || c8->ls_base[0] != 0x11400 || c8->ls_base[1] != 0x2456800 ||
	    info.bar_phys[5] != 0x81000000 || info.bar_len[5] != 0x100000 || adev->rmmio ||
	    adev->rmmio_size || adev->lsdma.funcs || adev->reg_offset[LSDMA_HWIP][0] ||
	    adev->ip_versions[LSDMA_HWIP][0] || adev->gart.ptr || adev->gmc.aper_base != info.bar_phys[0] ||
	    adev->gmc.vram_start != 0x8000000000ULL || adev->gmc.vram_end + 1 != 0x85ff000000ULL ||
	    c8->vram_ranges != 2 || !c8_db_present(adev) || !c8->psp_sw || c8->attempts)
		return -ENODEV;
	adev->rmmio_size = info.bar_len[5];
	adev->rmmio = xb_iomap(info.bar_phys[5], adev->rmmio_size, 0, &map);
	if (!adev->rmmio || !map) return -ENOMEM;
	adev->ip_versions[LSDMA_HWIP][0] = IP_VERSION(6, 0, 0);
	adev->reg_offset[LSDMA_HWIP][0] = c8->ls_base;
	adev->lsdma.funcs = &lsdma_v6_0_funcs;
	adev->usec_timeout = 50000;
	rc = c8->table_opt ? c8_stage_table(adev) : c8_local_transfer(adev);
	if (!rc && c8->root_opt) rc = c8_root(adev, info.bar_phys[5]);
	if (c8->mp_pending) return rc ? rc : -EBUSY;
	for (i = 0; i < 2; i++) {
		if (local_vram[i].mapping) xb_iounmap(local_vram[i].mapping);
		local_vram[i].cpu = NULL;
		local_vram[i].mapping = NULL;
	}
	adev->usec_timeout = timeout;
	adev->lsdma.funcs = NULL;
	adev->ip_versions[LSDMA_HWIP][0] = 0;
	adev->reg_offset[LSDMA_HWIP][0] = NULL;
	adev->rmmio = NULL;
	adev->rmmio_size = 0;
	xb_iounmap(map);
	return rc;
}
