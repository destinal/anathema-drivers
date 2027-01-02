/* SPDX-License-Identifier: MIT */
/* Single-board attachment for fenced SDMA6 copies in local VRAM.
 * The binding lasts until the disposable guest shuts down. */
#include <linux/firmware.h>
#include "amdgpu.h"
#include "sdma_v6_0.h"
#include "../xb/xb.h"
#include "xkpi_c8.h"

int xkpi_init(int verbose);
int xkpi_pci_attach_driver(void *xb, struct pci_driver *only);
static struct xkpi_c8_device *c8;
static struct amdgpu_device *bound;

#include <drm/drm_drv.h>
#include <drm/ttm/ttm_tt.h>
#include <drm/drm_managed.h>
#include "gmc_v11_0.h"

int xkpi_c8_gtt(struct amdgpu_device *);
int xkpi_c8_wb(struct amdgpu_device *);
void xkpi_c8_soc(struct amdgpu_device *);

static const struct drm_driver c8_drm = {
    .driver_features = DRIVER_GEM,
    .name = "anathema_c8",
    .desc = "Anathema WideLab SDMA",
    .major = 1,
};

static int c8_pages(struct amdgpu_device *adev, struct amdgpu_bo *bo, u64 addr, u32 bytes)
{
	struct ttm_buffer_object *obj;
	unsigned p;

	if (!bo || !bytes || addr < adev->gmc.gart_start || addr > adev->gmc.gart_end ||
	    bytes - 1 > adev->gmc.gart_end - addr || (addr & (PAGE_SIZE - 1)))
		return -ERANGE;
	obj = &bo->tbo;
	if (!obj->resource || obj->resource->mem_type != TTM_PL_TT || !obj->pin_count || !obj->ttm ||
	    !obj->ttm->dma_address || obj->resource->size != ALIGN((u64)bytes, PAGE_SIZE) ||
	    obj->ttm->num_pages != (obj->resource->size >> PAGE_SHIFT) ||
	    obj->resource->start != ((addr - adev->gmc.gart_start) >> PAGE_SHIFT))
		return -EIO;

	for (p = 0; p < obj->ttm->num_pages; p++) {
		dma_addr_t bus = obj->ttm->dma_address[p];
		if ((bus & (PAGE_SIZE - 1)) || bus > DMA_BIT_MASK(44) || dma_mapping_error(adev->dev, bus))
			return -EIO;
	}
	return 0;
}

#include "xkpi_c8_memory.inc"
#include "xkpi_c8_psp.inc"
#include "xkpi_c8_local.inc"
#include "xkpi_c8_entry.inc"

/* The GMC address range is a reservation. With gart.ptr NULL the AMD
 * mapping path installs no PTE and performs no HW invalidation. A later
 * start must bind these BOs again and verify actual page translations. */
static int c8_backing(struct amdgpu_device *adev, struct amdgpu_ip_block *sdma)
{
	struct amdgpu_ip_block *gmc;
	struct amdgpu_gmc *mc = &adev->gmc;
	unsigned i, n;
	int rc;

	c8->stage = "memory-profile";
	printf("AnathemaRadeonC8: MC %x..%x offset=%x mb=%u\n", c8->fb_base, c8->fb_top, c8->fb_offset,
	       c8->vram_mb);
	if (c8->vram_mb != 24560 || c8->fb_top < c8->fb_base ||
	    (c8->fb_top - c8->fb_base + 1) * 16u < c8->vram_mb || adev->gart.ptr ||
	    !sdma->version->funcs->sw_init)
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

	c8->stage = "gtt-layout";
	mc->mc_mask = DMA_BIT_MASK(48);
	rc = dma_set_mask_and_coherent(adev->dev, DMA_BIT_MASK(44));
	if (rc) return rc;
	mc->real_vram_size = mc->mc_vram_size = (u64)c8->vram_mb << 20;
	mc->visible_vram_size = mc->real_vram_size;
	mc->gart_size = 512ULL << 20;
	amdgpu_gmc_set_agp_default(adev, mc);
	amdgpu_gmc_vram_location(adev, mc, (u64)c8->fb_base << 24);
	amdgpu_gmc_gart_location(adev, mc, AMDGPU_GART_PLACEMENT_HIGH);
	if (mc->real_vram_size != mc->mc_vram_size || mc->gart_start <= (((u64)c8->fb_top + 1) << 24) ||
	    mc->gart_end < mc->gart_start || mc->gart_end > mc->mc_mask)
		return -ERANGE;
	c8->gtt_base = mc->gart_start;
	adev->vm_manager.vram_base_offset = (u64)c8->fb_offset << 24;
	xkpi_c8_soc(adev);
	amdgpu_gpu_recovery = 0;
	spin_lock_init(&adev->wb.lock);
	spin_lock_init(&adev->irq.lock);

	c8->stage = "gtt-init";
	rc = xkpi_c8_gtt(adev);
	if (rc) return rc;
	rc = c8_table_init(adev);
	if (rc) return rc;
	c8->stage = "wb-init";
	rc = xkpi_c8_wb(adev);
	if (rc) return rc;
	c8->wb_addr = adev->wb.gpu_addr;
	rc = c8_pages(adev, adev->wb.wb_obj, c8->wb_addr, AMDGPU_MAX_WB * 32);
	if (rc || !adev->wb.wb) return rc ? rc : -EIO;
	printf("AnathemaRadeonC8: WB ready, entering SDMA sw_init\n");

	c8->stage = "sdma-sw-init";
	rc = sdma->version->funcs->sw_init(sdma);
	c8->rings = adev->num_rings;
	if (rc) return rc;
	c8->stage = "sdma-sw-check";
	if (c8->rings != 2 || adev->gart.ptr || sdma->status.hw) return -EIO;
	for (n = 0; n < adev->wb.num_wb; n++)
		if (test_bit(n, adev->wb.used)) c8->wb_slots++;
	for (i = 0; i < 2; i++) {
		struct amdgpu_ring *r = &adev->sdma.instance[i].ring;
		if (r->me != i || r->idx != i || adev->rings[i] != r || !r->ring || !r->use_doorbell ||
		    !r->fence_drv.initialized || r->sched.ready ||
		    r->fence_drv.cpu_addr != &adev->wb.wb[r->fence_offs] || !r->rptr_cpu_addr ||
		    !r->wptr_cpu_addr || *r->rptr_cpu_addr || *r->wptr_cpu_addr || *r->fence_cpu_addr ||
		    *r->cond_exe_cpu_addr != 1)
			return -EIO;
		rc = c8_pages(adev, r->ring_obj, r->gpu_addr, r->ring_size);
		if (rc) return rc;
		c8->ring_hub[i] = r->vm_hub;
		if (r->vm_hub != AMDGPU_GFXHUB(0)) return -EINVAL;
		c8->ring_bytes[i] = r->ring_size;
		c8->db[i] = r->doorbell_index;
		c8->ring_addr[i] = r->gpu_addr;
		c8->backing |= 1u << i;
	}
	if (c8->wb_slots != 10 || c8->db[0] == c8->db[1] || c8->ring_addr[0] == c8->ring_addr[1]) return -EIO;
	sdma->status.sw = true;
	c8->stage = "sdma-sw-ready";
	return 0;
}

static int c8_probe(struct pci_dev *pci, const struct pci_device_id *match)
{
	struct amdgpu_device *adev;
	struct amdgpu_ip_block *ip;
	unsigned i;
	int rc;

	c8->stage = "pci-identity";
	if (!pci || pci->vendor != 0x1002 || pci->device != 0x744c || pci->revision != 0xc8 ||
	    pci->subsystem_vendor != 0x1eae || pci->subsystem_device != 0x7901 || pci->class != 0x030000 ||
	    pci->bus->number != 1 || pci->devfn != 0)
		return -ENODEV;
	c8->stage = "sdma-discovery";
	for (i = 0; i < 2; i++)
		if (c8->major[i] != 6 || c8->minor[i] || c8->revision[i] || c8->bases[i] != 4) return -ENODEV;
	c8->stage = "device-alloc";
	adev = devm_drm_dev_alloc(&pci->dev, &c8_drm, struct amdgpu_device, ddev);
	if (IS_ERR(adev)) return PTR_ERR(adev);
	adev->dev = &pci->dev;
	adev->pdev = pci;
	adev->asic_type = CHIP_IP_DISCOVERY;
	adev->firmware.load_type = AMDGPU_FW_LOAD_PSP;
	adev->sdma.num_instances = 2;
	for (i = 0; i < 2; i++)
		adev->ip_versions[i ? SDMA1_HWIP : SDMA0_HWIP][0] =
		    IP_VERSION(c8->major[i], c8->minor[i], c8->revision[i]);

	c8->stage = "sdma-block";
	rc = amdgpu_device_ip_block_add(adev, &sdma_v6_0_ip_block);
	if (rc) goto failed;
	ip = amdgpu_device_ip_get_ip_block(adev, AMD_IP_BLOCK_TYPE_SDMA);
	if (!ip || !ip->version->funcs->early_init) {
		rc = -ENODEV;
		goto failed;
	}
	c8->stage = "sdma-early-init";
	rc = ip->version->funcs->early_init(ip);
	if (rc) goto failed;

	c8->stage = "sdma-dispatch";
	c8->image_bytes = adev->firmware.fw_size;
	c8->scheds = adev->vm_manager.vm_pte_num_scheds;
	c8->rings = adev->num_rings;
	if (adev->mman.buffer_funcs && adev->mman.buffer_funcs->emit_copy_buffer)
		c8->copy_dw = adev->mman.buffer_funcs->copy_num_dw;
	for (i = 0; i < 2; i++) {
		struct amdgpu_sdma_instance *sd = &adev->sdma.instance[i];
		if (!sd->fw || !sd->ring.funcs || sd->ring.funcs->type != AMDGPU_RING_TYPE_SDMA ||
		    adev->vm_manager.vm_pte_scheds[i] != &sd->ring.sched || sd->fw != adev->sdma.instance[0].fw ||
		    sd->fw_version != adev->sdma.instance[0].fw_version ||
		    sd->feature_version != adev->sdma.instance[0].feature_version)
			break;
		c8->callbacks |= 1u << i;
		c8->bytes = sd->fw->size;
		c8->version = sd->fw_version;
		c8->feature = sd->feature_version;
	}
	if (c8->callbacks != 3 || !c8->image_bytes || !c8->copy_dw || c8->scheds != 2 || c8->rings ||
	    !adev->vm_manager.vm_pte_funcs || !adev->sdma.trap_irq.funcs) {
		amdgpu_sdma_destroy_inst_ctx(adev, true);
		rc = -EIO;
		goto failed;
	}
	/* Preserve the live driver context and its shared firmware reference.
	 * Even a partial allocation remains bound until the isolated guest exits. */
	bound = adev;
	pci_set_drvdata(pci, &bound->ddev);
	printf("AnathemaRadeonC8: sdma-early-ready\n");
	rc = c8->signed_opt ? c8_entry(adev) : 0;
	if (!rc) rc = c8_backing(adev, ip);
	if (!rc) rc = c8_psp_images(adev);
	if (!rc && c8->fw_local) rc = c8_vram(adev);
	if (!rc) rc = c8_fw_payloads(adev);
	if (!rc) rc = c8_copy_prepare(adev);
	if (!rc && !c8->fw_local) rc = c8_vram(adev);
	if (!rc) rc = c8_psp_software(adev);
	if (!rc && c8->km_opt) rc = c8_km_alloc(adev);
	if (!rc && c8->local_opt) rc = c8_local_start(adev);
	c8->sw_error = rc;
	return 0;
failed:
	return rc;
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
	if (!in || !in->xb || c8) return -EBUSY;
	c8 = in;
	c8->stage = "xkpi";
	rc = xkpi_init(0);
	if (rc) return rc;
	c8->stage = "firmware";
	c8->files = xb_firmware_count();
	if (c8->files != 11) return -ENOENT;
	c8->stage = "register-pci";
	rc = pci_register_driver(&c8_driver);
	if (rc) return rc;
	c8->stage = "attach-pci";
	rc = xkpi_pci_attach_driver(c8->xb, &c8_driver);
	if (rc)
		pci_unregister_driver(&c8_driver);
	else
		rc = c8->sw_error;
	return rc;
}
