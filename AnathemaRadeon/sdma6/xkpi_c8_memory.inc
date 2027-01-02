/* SPDX-License-Identifier: MIT */
/* Native C8 staging. All BOs remain pinned with the lifetime of this
 * single PCI attachment. The CPU assembles the GART image here. A later
 * MMHUB transaction installs and then removes that table. */
#include "amdgpu_smu.h"
#include "amdgpu_reset.h"
#include "navi10_enum.h"
extern int smu_v13_0_init_microcode(struct smu_context *);

struct c8_allocation {
	struct amdgpu_bo *obj;
	u64 addr;
	void *cpu;
};
struct c8_workspace {
	struct smu_context smu;
	struct c8_allocation from, to, commands;
	struct amdgpu_ib ib;
	u64 *image;
	struct amdgpu_bo *table;
	struct c8_allocation pad[2], upload, graphics;
	u64 *expected;
	u64 bus[345];
	bool sealed;
};
static struct c8_workspace work;
static bool c8_db_present(struct amdgpu_device *);
#include "xkpi_c8_vram.inc"

static int c8_psp_images(struct amdgpu_device *adev)
{
	struct psp_context *psp = &adev->psp;
	struct amdgpu_ip_block *ip;
	const struct psp_bin_desc *parts[] = {&psp->sys, &psp->sos, &psp->toc,
	                                      &psp->kdb, &psp->spl, &psp->rl};
	unsigned n;
	int rc;

	c8->stage = "psp-early-init";
	/* Both MP versions were required by the C8 discovery profile. */
	adev->ip_versions[MP0_HWIP][0] = IP_VERSION(13, 0, 0);
	adev->ip_versions[MP1_HWIP][0] = IP_VERSION(13, 0, 0);
	rc = amdgpu_device_ip_block_add(adev, &psp_v13_0_ip_block);
	if (rc) return rc;
	ip = amdgpu_device_ip_get_ip_block(adev, AMD_IP_BLOCK_TYPE_PSP);
	if (!ip || !ip->version->funcs->early_init) return -ENODEV;
	rc = ip->version->funcs->early_init(ip);
	if (rc) return rc;
	if (!psp->sos_fw || !psp->ta_fw || !psp->funcs || psp->adev != adev || !psp->autoload_supported ||
	    ip->status.hw)
		return -ENODEV;
	c8->sos_bytes = psp->sos_fw->size;
	c8->ta_bytes = psp->ta_fw->size;
	for (n = 0; n < ARRAY_SIZE(parts); n++) {
		const struct psp_bin_desc *p = parts[n];
		uintptr_t first = (uintptr_t)psp->sos_fw->data;
		uintptr_t pos = (uintptr_t)p->start_addr;
		if (pos < first || pos - first >= psp->sos_fw->size || !p->size_bytes ||
		    p->size_bytes > psp->sos_fw->size - (pos - first))
			return -EINVAL;
		c8->psp_parts++;
	}
	printf("AnathemaRadeonC8: PSP firmware parsed, %u components\n", c8->psp_parts);

	c8->stage = "smu-parse";
	work.smu.adev = adev;
	rc = smu_v13_0_init_microcode(&work.smu);
	if (rc) return rc;
	if (!adev->pm.fw || adev->firmware.fw_size != 303104 ||
	    adev->pm.fw != adev->firmware.ucode[AMDGPU_UCODE_ID_SMC].fw)
		return -EINVAL;
	c8->smu_version = adev->pm.fw_version;
	return 0;
}

static int c8_fw_payloads(struct amdgpu_device *adev)
{
	const struct {
		unsigned id, source, size;
	} plan[] = {
	    {AMDGPU_UCODE_ID_SDMA_UCODE_TH0, 256, 17408},
	    {AMDGPU_UCODE_ID_SDMA_UCODE_TH1, 17664, 16896},
	    {AMDGPU_UCODE_ID_SMC, 256, 261632},
	};
	unsigned n, used = 0;
	int rc;

	c8->stage = "fw-buffer";
	adev->reset_domain = amdgpu_reset_create_reset_domain(SINGLE_DEVICE, "c8-reset");
	if (!adev->reset_domain) return -ENOMEM;
	if (adev->debug_use_vram_fw_buf) return -EBUSY;
	adev->debug_use_vram_fw_buf = c8->fw_local;
	rc = amdgpu_ucode_create_bo(adev);
	adev->debug_use_vram_fw_buf = false;
	if (rc) return rc;
	if (c8->fw_local) {
		c8->stage = "payload-vram";
		rc = c8_check_vram(adev, C8_PAYLOAD, adev->firmware.fw_buf, adev->firmware.fw_buf_mc,
		                   adev->firmware.fw_buf_ptr, adev->firmware.fw_size);
	} else
		rc = c8_pages(adev, adev->firmware.fw_buf, adev->firmware.fw_buf_mc, adev->firmware.fw_size);
	if (rc || !adev->firmware.fw_buf_ptr) return rc ? rc : -EIO;
	memset(adev->firmware.fw_buf_ptr, 0, adev->firmware.fw_size);
	c8->stage = "fw-stage";
	rc = amdgpu_ucode_init_bo(adev);
	if (rc) return rc;
	for (n = 0; n < ARRAY_SIZE(plan); n++) {
		const struct amdgpu_firmware_info *f = &adev->firmware.ucode[plan[n].id];
		const u8 *p = (const u8 *)adev->firmware.fw_buf_ptr + used;
		if (!f->fw || f->mc_addr != adev->firmware.fw_buf_mc + used || f->ucode_size != plan[n].size ||
		    f->kaddr != p || plan[n].source + plan[n].size > f->fw->size ||
		    memcmp(p, f->fw->data + plan[n].source, plan[n].size))
			return -EIO;
		used += ALIGN(f->ucode_size, PAGE_SIZE);
		c8->payloads++;
	}
	if (used != adev->firmware.fw_size) return -EINVAL;
	c8->staged = used;
	printf("AnathemaRadeonC8: checked staged SDMA/SMU image (%u bytes)\n", used);
	return 0;
}

static int c8_table_init(struct amdgpu_device *adev)
{
	int rc;
	c8->stage = "gart-init";
	if (PAGE_SIZE != AMDGPU_GPU_PAGE_SIZE || adev->gart.ptr || adev->gart.bo) return -EINVAL;
	rc = amdgpu_gart_init(adev);
	if (rc) return rc;
	if (adev->gart.num_gpu_pages != 131072) return -ERANGE;
	adev->gart.table_size = adev->gart.num_gpu_pages * sizeof(u64);
	adev->gart.gart_pte_flags = AMDGPU_PTE_MTYPE_NV10(0ULL, MTYPE_UC) | AMDGPU_PTE_EXECUTABLE;
	work.image = kvzalloc(adev->gart.table_size, GFP_KERNEL);
	return work.image ? 0 : -ENOMEM;
}

static int c8_add_pages(struct amdgpu_device *adev, struct amdgpu_bo *bo)
{
	struct ttm_buffer_object *tbo = &bo->tbo;
	struct ttm_tt *tt = tbo->ttm;
	u64 start = tbo->resource->start;
	u64 flags = amdgpu_ttm_tt_pte_flags(adev, tt, tbo->resource);
	const u64 needed = AMDGPU_PTE_SYSTEM | AMDGPU_PTE_VALID | AMDGPU_PTE_READABLE | AMDGPU_PTE_WRITEABLE;
	unsigned i;

	if (work.sealed || !work.image || adev->gart.ptr || (flags & needed) != needed || !tt->num_pages ||
	    tbo->resource->size != ((u64)tt->num_pages << PAGE_SHIFT) || start >= adev->gart.num_gpu_pages ||
	    tt->num_pages > adev->gart.num_gpu_pages - start)
		return -EINVAL;
	for (i = 0; i < tt->num_pages; i++)
		if (work.image[start + i]) return -EEXIST;
	amdgpu_gart_map(adev, start << PAGE_SHIFT, tt->num_pages, tt->dma_address, flags, work.image);
	for (i = 0; i < tt->num_pages; i++) {
		if (work.image[start + i] != (tt->dma_address[i] | flags)) return -EIO;
		c8->ptes++;
	}
	return 0;
}

static int c8_new_page(struct amdgpu_device *adev, struct c8_allocation *b)
{
	int rc = amdgpu_bo_create_kernel(adev, PAGE_SIZE, PAGE_SIZE, AMDGPU_GEM_DOMAIN_GTT, &b->obj, &b->addr,
	                                 &b->cpu);
	if (rc) return rc;
	if (!b->cpu) return -ENOMEM;
	return c8_pages(adev, b->obj, b->addr, PAGE_SIZE);
}

static int c8_copy_prepare(struct amdgpu_device *adev)
{
	struct c8_workspace *q = &work;
	struct amdgpu_ib *ib = &q->ib;
	int rc;
	unsigned i;

	c8->stage = "copy-alloc";
	if ((rc = c8_new_page(adev, &q->from)) || (rc = c8_new_page(adev, &q->to)) ||
	    (rc = c8_new_page(adev, &q->commands)))
		return rc;
	c8->stage = "pte-image";
	struct amdgpu_bo *list[] = {adev->wb.wb_obj,
	                            adev->sdma.instance[0].ring.ring_obj,
	                            adev->sdma.instance[1].ring.ring_obj,
	                            adev->firmware.fw_buf,
	                            q->from.obj,
	                            q->to.obj,
	                            q->commands.obj};
	for (i = 0; i < ARRAY_SIZE(list); i++) {
		if (c8->fw_local && list[i] == adev->firmware.fw_buf) continue;
		rc = c8_add_pages(adev, list[i]);
		if (rc) return rc;
	}
	if (adev->gart.ptr || c8->ptes != (c8->fw_local ? 15 : 89)) return -EINVAL;
	c8->stage = "copy-emit";
	if (c8->copy_dw != 7) return -EINVAL;
	for (i = 0; i < PAGE_SIZE / sizeof(u32); i++) {
		u32 value = 0xc8000000U ^ (0x01010101U * i);
		((u32 *)q->from.cpu)[i] = value;
		((u32 *)q->to.cpu)[i] = ~value;
	}
	memset(q->commands.cpu, 0, PAGE_SIZE);
	ib->ptr = q->commands.cpu;
	ib->gpu_addr = q->commands.addr;
	adev->mman.buffer_funcs->emit_copy_buffer(ib, q->from.addr, q->to.addr, PAGE_SIZE, 0);
	c8->emitted = ib->length_dw;
	if (ib->length_dw != 7 || ib->ptr[1] != PAGE_SIZE - 1 || ib->ptr[3] != lower_32_bits(q->from.addr) ||
	    ib->ptr[4] != upper_32_bits(q->from.addr) || ib->ptr[5] != lower_32_bits(q->to.addr) ||
	    ib->ptr[6] != upper_32_bits(q->to.addr) || !memcmp(q->from.cpu, q->to.cpu, PAGE_SIZE))
		return -EIO;
	c8->stage = "sdma-copy-prepared";
	return 0;
}
