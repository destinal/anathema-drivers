/* SPDX-License-Identifier: MIT */
/* One attachment per guest boot, exclusive to the firmware-free C8 variant.
 * No character device, user addresses, scheduler, display or system DMA.
 * The driver owns both BOs for the entire boot, including a timeout. */
#include "amdgpu.h"
#include "../../xb/xb.h"
#include "xkpi_c8.h"
#include <drm/drm_drv.h>
#include <drm/drm_managed.h>
#include "gmc_v11_0.h"
#include "amdgpu_lsdma.h"
#include "lsdma_v6_0.h"
#include "lsdma/lsdma_6_0_0_offset.h"
#include "lsdma/lsdma_6_0_0_sh_mask.h"
#include "mmhub/mmhub_3_0_0_offset.h"
#include "mmhub/mmhub_3_0_0_sh_mask.h"

/* Direct BAR5 dword offsets shared with the aperture probe. */
enum { C8_MEMSIZE = 0xde3, C8_BOOT = 0x16061 };
enum { C8_LOCAL_SIZE = 4 * 4096, C8_OFFSET = 4096, C8_LENGTH = 4096 };
struct c8_local {
	struct amdgpu_bo *obj;
	u64 start;
	void *mapping;
	volatile u32 *cpu;
};

int xkpi_init(int verbose);
int xkpi_pci_attach_driver(void *xb, struct pci_driver *only);
int xkpi_c8_ttm(struct amdgpu_device *);
static struct xkpi_c8_device *c8;
struct c8_attachment {
	struct amdgpu_device *adev;
	struct c8_local bo[2];
};
static struct c8_attachment card;
static const struct drm_driver c8_drm = {
    .driver_features = DRIVER_GEM,
    .name = "anathema_c8",
    .desc = "Anathema C8 LSDMA",
    .major = 1,
};

static bool c8_db_present(struct amdgpu_device *adev)
{
	const volatile unsigned *w = c8->runtime;
	if (adev != card.adev || !c8->local_opt || !w || xb_pci_read(c8->xb, 8, 4) != 0x030000c8 ||
	    xb_pci_read(c8->xb, 0x2c, 4) != 0x79011eae || xb_pci_read(c8->xb, 0x24, 4) != 0x81000000 ||
	    xb_pci_read(c8->xb, 0, 4) != 0x744c1002 || xb_pci_read(c8->xb, 4, 2) != 2 ||
	    xb_pci_read(c8->xb, 0x14, 4) != 0x20 || (xb_pci_read(c8->xb, 0x10, 4) & ~15u))
		return false;
	return w[0] == 0x01000ed5 && (w[1] & 0xffff) == 1 && w[2] == 6 && w[3] == 0x00040208 &&
	       w[130] == 0x40000000;
}

static int c8_exclude(struct amdgpu_device *adev, u64 offset, u64 bytes)
{
	struct amdgpu_vram_mgr *mgr = &adev->mman.vram_mgr;
	int rc = amdgpu_vram_mgr_reserve_range(mgr, offset, bytes);
	if (rc) return rc;
	if (amdgpu_vram_mgr_query_page_status(mgr, offset) ||
	    amdgpu_vram_mgr_query_page_status(mgr, offset + bytes - PAGE_SIZE))
		return -EIO;
	c8->vram_ranges++;
	return 0;
}

static int c8_memory(struct amdgpu_device *adev)
{
	struct amdgpu_ip_block *gmc;
	struct amdgpu_gmc *mc = &adev->gmc;
	struct xb_pci_info info = {0};
	u64 bytes = (u64)c8->vram_mb << 20;
	int rc;
	c8->stage = "vram-profile";
	xb_pci_info(c8->xb, &info);
	if (c8->idle != 2 || !c8_db_present(adev) || info.bar_phys[0] != 0x2000000000ULL ||
	    info.bar_len[0] != (32ULL << 30) || bytes != (24560ULL << 20) || c8->fb_base != 0x8000 ||
	    c8->fb_top != 0x85ff || c8->fb_offset)
		return -ENODEV;
	c8->stage = "gmc-early-init";
	/* xtxProfileIssue has matched the unharvested die-0 GC and MMHUB. */
	adev->ip_versions[GC_HWIP][0] = IP_VERSION(11, 0, 0);
	adev->ip_versions[MMHUB_HWIP][0] = IP_VERSION(3, 0, 0);
	rc = amdgpu_device_ip_block_add(adev, &gmc_v11_0_ip_block);
	if (rc) return rc;
	gmc = amdgpu_device_ip_get_ip_block(adev, AMD_IP_BLOCK_TYPE_GMC);
	if (!gmc || !gmc->version->funcs->early_init) return -ENODEV;
	rc = gmc->version->funcs->early_init(gmc);
	if (rc) return rc;

	mc->mc_mask = DMA_BIT_MASK(48);
	mc->real_vram_size = mc->mc_vram_size = mc->visible_vram_size = bytes;
	mc->aper_base = info.bar_phys[0];
	mc->aper_size = info.bar_len[0];
	amdgpu_gmc_set_agp_default(adev, mc);
	amdgpu_gmc_vram_location(adev, mc, (u64)c8->fb_base << 24);
	if (mc->vram_start != 0x8000000000ULL || mc->vram_end + 1 != mc->vram_start + bytes ||
	    mc->real_vram_size != bytes || mc->visible_vram_size != bytes)
		return -ERANGE;

	c8->stage = "ttm";
	rc = xkpi_c8_ttm(adev);
	if (rc) return rc;
	c8->stage = "vram-mgr";
	rc = amdgpu_vram_mgr_init(adev);
	if (rc) return rc;
	c8->stage = "vram-exclusions";
	/* The C8 VBIOS report has a 4 MiB firmware reservation. Keep the first
	 * 32 MiB out of the allocator as well. Never train from this path. */
	rc = c8_exclude(adev, 0, 32ULL << 20);
	if (rc) return rc;
	rc = c8_exclude(adev, bytes - (4ULL << 20), 4ULL << 20);
	if (rc) return rc;
	return 0;
}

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
	    (offset & (PAGE_SIZE - 1)) || r->start != (offset >> PAGE_SHIFT))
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
		const volatile u32 *cpu = card.bo[which].cpu;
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

static bool c8_local_current(struct amdgpu_device *adev)
{
	const u32 dc = 0x34c0, hub = 0x1a000;
	unsigned i;
	if (!c8_db_present(adev) || c8->idle != 2 || c8->ls_base[0] != 0x11400 || c8->vram_ranges != 2 ||
	    adev->gart.ptr || c8_reg(adev, C8_MEMSIZE) != 24560 || c8_reg(adev, C8_BOOT) != 0x80000000u ||
	    c8_reg(adev, hub + regMMVM_CONTEXT0_CNTL) != 0x01fffe00 ||
	    c8_reg(adev, hub + 0x8ec) != c8->fb_base || c8_reg(adev, hub + 0x8ed) != c8->fb_top ||
	    c8_reg(adev, hub + 0x8d7) != 0 || c8_reg(adev, dc + 0xca) != 0x10000 ||
	    c8_reg(adev, dc + 0x95) != 1)
		return false;
	/* The same four DCN 3.2 pipes and zero clock requests as the two
	 * observations in the IOKit front end. Never set blanking or clock bits. */
	for (i = 0; i < 4; i++)
		if (c8_reg(adev, dc + 0x5f3 + i * 0xdc) != (0xf000a | (i << 4)) ||
		    c8_reg(adev, dc + 0x1b41 + i * 0x80) != 0x300 || (c8_reg(adev, dc + 0x5f4 + i * 0xdc) & 1) ||
		    (c8_reg(adev, dc + 0xcc5 + i * 0x16b) & 0x10) || c8_reg(adev, dc + 0x80 + i * 2) != 0 ||
		    c8_reg(adev, dc + 0x81 + i * 2) != 0x10000000)
			return false;
	return c8_reg(adev, c8->ls_base[0] + regLSDMA_PIO_CONTROL) == 0 &&
	       c8_reg(adev, c8->ls_base[0] + regLSDMA_PIO_STATUS) == 0x90000000 && c8_db_present(adev);
}

static int c8_local_transfer(struct amdgpu_device *adev)
{
	struct c8_local *src = &card.bo[0], *dst = &card.bo[1];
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
			card.bo[which].cpu[n] = c8_local_word(n, which, false);
	mb();
	rc = c8_local_match(false);
	if (rc) return rc;
	/* Both BOs are uncached. Complete the full readback and a BAR5 status
	 * read before submission. The generic HDP flush remap is not installed. */
	mb();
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

static int c8_local_start(struct amdgpu_device *adev)
{
	struct xb_pci_info info = {0};
	void *map = NULL;
	u32 timeout = adev->usec_timeout;
	unsigned i;
	int rc;
	c8->stage = "lsdma-profile";
	xb_pci_info(c8->xb, &info);
	if (!c8->lsdma || c8->ls_base[0] != 0x11400 || c8->ls_base[1] != 0x2456800 ||
	    info.bar_phys[5] != 0x81000000 || info.bar_len[5] != 0x100000 || adev->rmmio ||
	    adev->rmmio_size || adev->lsdma.funcs || adev->reg_offset[LSDMA_HWIP][0] ||
	    adev->ip_versions[LSDMA_HWIP][0] || adev->gart.ptr || adev->gmc.aper_base != info.bar_phys[0] ||
	    c8->vram_ranges != 2 || !c8_db_present(adev) || c8->attempts)
		return -ENODEV;
	void *base = xb_iomap(info.bar_phys[5], info.bar_len[5], 0, &map);
	if (!base || !map) {
		if (map) xb_iounmap(map);
		return -ENOMEM;
	}
	adev->rmmio_size = info.bar_len[5];
	adev->rmmio = base;
	adev->ip_versions[LSDMA_HWIP][0] = IP_VERSION(6, 0, 0);
	adev->reg_offset[LSDMA_HWIP][0] = c8->ls_base;
	adev->lsdma.funcs = &lsdma_v6_0_funcs;
	adev->usec_timeout = 50000;
	rc = c8_local_transfer(adev);
	for (i = 0; i < 2; i++) {
		if (card.bo[i].mapping) xb_iounmap(card.bo[i].mapping);
		card.bo[i].cpu = NULL;
		card.bo[i].mapping = NULL;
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

static int c8_probe(struct pci_dev *pci, const struct pci_device_id *match)
{
	struct amdgpu_device *adev;
	int rc;

	c8->stage = "pci-identity";
	if (!pci || pci->vendor != 0x1002 || pci->device != 0x744c || pci->revision != 0xc8 ||
	    pci->subsystem_vendor != 0x1eae || pci->subsystem_device != 0x7901 || pci->class != 0x030000 ||
	    pci->bus->number != 1 || pci->devfn != 0)
		return -ENODEV;
	c8->stage = "device-alloc";
	adev = devm_drm_dev_alloc(&pci->dev, &c8_drm, struct amdgpu_device, ddev);
	if (IS_ERR(adev)) return PTR_ERR(adev);
	adev->dev = &pci->dev;
	adev->pdev = pci;
	adev->asic_type = CHIP_IP_DISCOVERY;
	card.adev = adev;
	pci_set_drvdata(pci, &adev->ddev);
	c8->attached = 1;
	rc = c8_memory(adev);
	if (!rc) rc = c8_local_start(adev);
	/* Keep the attachment alive even on a partial allocation or a timeout.
	 * Return the actual operation result separately from PCI attachment. */
	c8->operation = rc;
	return 0;
}

static const struct pci_device_id c8_ids[] = {{.vendor = 0x1002,
                                               .device = 0x744c,
                                               .subvendor = 0x1eae,
                                               .subdevice = 0x7901,
                                               .class = 0x030000,
                                               .class_mask = 0xffffff},
                                              {0}};
static struct pci_driver c8_driver = {
    .name = "anathema_c8",
    .id_table = c8_ids,
    .probe = c8_probe,
};

int xkpi_c8_start(void *arg)
{
	struct xkpi_c8_device *in = arg;
	int rc;
	if (!in || !in->xb || !in->local_opt || !in->runtime || in->idle != 2 || !in->lsdma) return -ENODEV;
	if (!__sync_bool_compare_and_swap(&c8, NULL, in)) return -EBUSY;
	c8->operation = -ENODEV;
	c8->stage = "xkpi";
	rc = xkpi_init(0);
	if (rc) return rc;
	c8->stage = "register-pci";
	rc = pci_register_driver(&c8_driver);
	if (rc) return rc;
	c8->stage = "attach-pci";
	rc = xkpi_pci_attach_driver(c8->xb, &c8_driver);
	if (rc && !c8->attached) pci_unregister_driver(&c8_driver);
	return rc;
}
