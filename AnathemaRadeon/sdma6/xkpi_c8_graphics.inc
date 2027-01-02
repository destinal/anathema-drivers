/* SPDX-License-Identifier: MIT */
/* The same stock GFX/MES parsers, image order and signed loading path as
 * the GC11 driver. Only the transport and resource lifetime are C8-specific. */
int xkpi_c8_gfx_prepare(struct amdgpu_device *);
int xkpi_c8_stage_one(struct amdgpu_device *, struct amdgpu_firmware_info *, u64, void *);
enum { C8_GC_BYTES = 4u << 20, C8_GC_COUNT = 36 };
static struct amdgpu_firmware_info *gc_images[C8_GC_COUNT];
static int c8_graphics_stage(struct amdgpu_device *adev)
{
	struct c8_allocation *a = &work.graphics;
	struct ttm_resource *r;
	u32 old = adev->firmware.fw_size, i, used = 0;
	u64 off;
	int rc;
	c8->stage = "gfx-fw-profile";
	if (!c8_boot_owner(adev) || !c8->pm_ok || !c8->toc_pinned || c8->gc_found != 1 ||
	    c8->gc[0] != 0x1260 || c8->gc[1] != 0xa000 || c8->gc[2] != 0x1c000 ||
	    adev->ip_versions[GC_HWIP][0] != IP_VERSION(11, 0, 0) || adev->reg_offset[GC_HWIP][0] ||
	    old != 303104 || a->obj || c8->gc_items || adev->enable_uni_mes || adev->gfx.pfp_fw ||
	    adev->gfx.rlc_fw || adev->gfx.imu_fw)
		return -EINVAL;
	c8->stage = "gfx-fw-parse";
	rc = xkpi_c8_gfx_prepare(adev);
	if (rc) return rc;
	if (!adev->gfx.rs64_enable || !adev->gfx.pfp_fw || !adev->gfx.me_fw || !adev->gfx.mec_fw ||
	    !adev->gfx.rlc_fw || !adev->gfx.imu_fw)
		return -EINVAL;
	c8->stage = "gfx-mes-parse";
	rc = amdgpu_mes_init_microcode(adev, AMDGPU_MES_SCHED_PIPE);
	if (!rc) rc = amdgpu_mes_init_microcode(adev, AMDGPU_MES_KIQ_PIPE);
	if (rc) return rc;
	c8->gc_bytes = adev->firmware.fw_size - old;
	printf("AnathemaRadeonC8: GFX and MES signed image bytes=%u\n", c8->gc_bytes);
	if (!c8->gc_bytes || c8->gc_bytes > C8_GC_BYTES || c8->gc_bytes % PAGE_SIZE) return -EINVAL;
	c8->stage = "gfx-fw-vram";
	rc = amdgpu_bo_create_kernel(adev, C8_GC_BYTES, PAGE_SIZE, AMDGPU_GEM_DOMAIN_VRAM, &a->obj, &a->addr,
	                             &a->cpu);
	if (rc) return rc;
	c8->gc_addr = a->addr;
	off = a->addr - adev->gmc.vram_start;
	if (!a->obj || !a->cpu || !a->obj->tbo.pin_count || !(r = a->obj->tbo.resource) ||
	    r->mem_type != TTM_PL_VRAM || !(a->obj->flags & AMDGPU_GEM_CREATE_VRAM_CONTIGUOUS) ||
	    a->addr != amdgpu_bo_gpu_offset(a->obj) || r->start != off / PAGE_SIZE ||
	    r->size != C8_GC_BYTES || ((off | (uintptr_t)a->cpu) & (PAGE_SIZE - 1)) || off < (32ULL << 20) ||
	    off > adev->gmc.real_vram_size - (4ULL << 20) - C8_GC_BYTES ||
	    (a->addr < c8->toc_addr + c8->toc_size && c8->toc_addr < a->addr + C8_GC_BYTES) ||
	    a->addr + C8_GC_BYTES > c8->fw_addr[C8_PRIMARY] || !c8_pinned_layout(adev) ||
	    !c8_boot_owner(adev))
		return -EINVAL;
	for (i = 0; i < C8_GC_BYTES; i += PAGE_SIZE)
		if (xb_vtophys((u8 *)a->cpu + i) != adev->gmc.aper_base + off + i) return -EIO;
	memset(a->cpu, 0, C8_GC_BYTES);
	c8->stage = "gfx-fw-stage";
	for (i = AMDGPU_UCODE_ID_CP_RS64_PFP; i <= AMDGPU_UCODE_ID_RLC_G; i++) {
		struct amdgpu_firmware_info *fw = &adev->firmware.ucode[i];
		if (!fw->fw) continue;
		if (fw->ucode_id != i || fw->mc_addr || c8->gc_items >= C8_GC_COUNT || used >= c8->gc_bytes ||
		    !fw->fw->size || fw->fw->size > C8_GC_BYTES - used)
			return -EIO;
		rc = xkpi_c8_stage_one(adev, fw, a->addr + used, (u8 *)a->cpu + used);
		if (rc) return rc;
		if (!fw->ucode_size || fw->ucode_size > c8->gc_bytes - used || fw->mc_addr != a->addr + used ||
		    fw->kaddr != (u8 *)a->cpu + used || fw->tmr_mc_addr_lo || fw->tmr_mc_addr_hi)
			return -EIO;
		used += ALIGN(fw->ucode_size, PAGE_SIZE);
		gc_images[c8->gc_items++] = fw;
	}
	mb();
	printf("AnathemaRadeonC8: staged %u GFX components (%u bytes)\n", c8->gc_items, used);
	if (used != c8->gc_bytes || c8->gc_items < 18 ||
	    gc_images[c8->gc_items - 1]->ucode_id != AMDGPU_UCODE_ID_RLC_G || !c8_boot_owner(adev))
		return -EIO;
	return 0;
}
static int c8_graphics_command(struct amdgpu_device *adev, struct amdgpu_firmware_info *fw)
{
	struct psp_context *p = &adev->psp;
	const unsigned prev = 4 + c8->pm_load + c8->gc_sent, seq = prev + 1;
	const struct psp_gfx_rb_frame *f;
	const struct psp_gfx_cmd_resp *cmd = p->cmd_buf_mem;
	int rc;
	if (!c8_boot_owner(adev) || !c8->region_open || !c8->region_meta || c8->region_mask != 3 ||
	    c8->region_pending || c8->gc_pending || !c8->mp_pending || c8->gc_sent != c8->gc_done ||
	    prev >= 62 || !work.graphics.obj->tbo.pin_count || adev->asic_funcs ||
	    adev->rmmio_remap.reg_offset || c8->gc_sent > c8->gc_items ||
	    p->funcs->ring_get_wptr(p) != 16 * prev || atomic_read(&p->fence_value) != prev ||
	    *(volatile u32 *)p->fence_buf != prev ||
	    (fw ? c8->gc_sent == c8->gc_items || fw != gc_images[c8->gc_sent] : c8->gc_sent != c8->gc_items))
		return -EBUSY;
	f = p->km_ring.ring_mem + prev;
	if (c8_nonzero(f, sizeof(*f))) return -EIO;
	c8->gc_type = fw ? fw->ucode_id : 0;
	c8->gc_pending = 1;
	c8->gc_sent++;
	adev->asic_funcs = xkpi_c8_asic();
	adev->rmmio_remap.reg_offset = C8_HDP_MEM;
	mb();
	rc = fw ? psp_execute_ip_fw_load(p, fw) : psp_rlc_autoload_start(p);
	mb();
	adev->asic_funcs = NULL;
	adev->rmmio_remap.reg_offset = 0;
	if (!c8_vm_owns(adev)) return -ENODEV;
	c8->gc_fence = *(volatile u32 *)p->fence_buf;
	c8->gc_wp = p->funcs->ring_get_wptr(p);
	c8->gc_status = cmd->resp.status;
	c8->gc_tag = fw ? cmd->cmd.cmd_load_ip_fw.fw_type : 0;
	printf("AnathemaRadeonC8: GFX id=%u type=%u rc=%d status=%x fence=%u wp=%u\n", c8->gc_type,
	       c8->gc_tag, rc, c8->gc_status, c8->gc_fence, c8->gc_wp);
	if (c8->gc_fence != seq || c8->gc_wp != 16 * seq || atomic_read(&p->fence_value) != seq ||
	    f->cmd_buf_addr_lo != lower_32_bits(p->cmd_buf_mc_addr) ||
	    f->cmd_buf_addr_hi != upper_32_bits(p->cmd_buf_mc_addr) ||
	    f->fence_addr_lo != lower_32_bits(p->fence_buf_mc_addr) ||
	    f->fence_addr_hi != upper_32_bits(p->fence_buf_mc_addr) || f->fence_value != seq ||
	    cmd->cmd_id != (fw ? GFX_CMD_ID_LOAD_IP_FW : GFX_CMD_ID_AUTOLOAD_RLC) ||
	    cmd->resp.status != p->cmd->resp.status)
		return -EIO;
	c8->gc_pending = 0;
	if (rc || cmd->resp.status) return rc ? rc : -EIO;
	if (fw && (cmd->cmd.cmd_load_ip_fw.fw_phy_addr_lo != lower_32_bits(fw->mc_addr) ||
	           cmd->cmd.cmd_load_ip_fw.fw_phy_addr_hi != upper_32_bits(fw->mc_addr) ||
	           cmd->cmd.cmd_load_ip_fw.fw_size != fw->ucode_size))
		return -EIO;
	c8->gc_done++;
	return 0;
}
static void c8_queue_sample(struct amdgpu_device *adev)
{
	unsigned i;
	for (i = 0; i < 2; i++) {
		unsigned b = c8->gc[0] + 0x600 * i;
		c8->sd_status[i] = c8_reg(adev, b + 0x25);
		c8->sd_f32[i] = c8_reg(adev, c8->gc[1] + 0x589a + 0x20 * i);
		c8->sd_ctrl[i] = c8_reg(adev, b + 0x80);
		c8->sd_rptr[i] = c8_reg(adev, b + 0x83);
		c8->sd_wptr[i] = c8_reg(adev, b + 0x85);
	}
}
#include "xkpi_c8_board.inc"
#include "xkpi_c8_rings.inc"
static int c8_graphics_start(struct amdgpu_device *adev)
{
	unsigned i;
	int rc;
	c8->stage = "gfx-fw-accept";
	for (i = 0; i < c8->gc_items; i++) {
		rc = c8_graphics_command(adev, gc_images[i]);
		if (rc) return rc;
	}
	c8->stage = "gfx-autoload";
	c8->gc_before = c8_reg(adev, c8->gc[1] + 0x4e82);
	if (c8->gc_before & 0x80000000u) return -EBUSY;
	rc = c8_graphics_command(adev, NULL);
	if (rc) return rc;
	if (c8->board_opt && (rc = c8_board_read(adev))) return rc;
	if (c8->power_opt && (rc = c8_power_start(adev))) return rc;
	c8->stage = "gfx-boot-ready";
	for (i = 0; i < 500; i++) {
		if (!c8_vm_owns(adev)) return -ENODEV;
		c8->gc_wait = i + 1;
		c8->gc_cp = c8_reg(adev, c8->gc[0] + 0xf40);
		c8->gc_after = c8_reg(adev, c8->gc[1] + 0x4e82);
		if (!c8->gc_cp && c8->gc_after != ~0u && (c8->gc_after & 0x80000000u)) {
			c8->gc_boot = 1;
			break;
		}
		xb_sleep_ns(1000000ULL);
	}
	c8_queue_sample(adev);
	if (c8->gc_boot && c8->ring_opt) return c8_ring_run(adev);
	return c8->gc_boot && c8_boot_owner(adev) ? 0 : -ETIME;
}
