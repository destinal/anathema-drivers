/* SPDX-License-Identifier: MIT */
/* A single attachment, no client submissions. Reserve the unused end of
 * the pinned graphics allocation while the PSP region is still held. */
int xkpi_c8_run(struct amdgpu_device *, unsigned);
void xkpi_c8_halt(struct amdgpu_device *);
enum { C8_WB = 0x380000, C8_RB = 0x390000, C8_DATA = 0x3a0000 };
_Static_assert(AMDGPU_MAX_WB * 32 <= C8_RB - C8_WB && C8_DATA + 0x10000 <= C8_GC_BYTES, "scratch");
static void c8_ring_slots(struct amdgpu_device *adev, struct amdgpu_ring *r)
{
#define C8_BIND(f)                                                                                       \
	do {                                                                                                 \
		r->f##_gpu_addr = adev->wb.gpu_addr + r->f##_offs * 4;                                           \
		r->f##_cpu_addr = adev->wb.wb + r->f##_offs;                                                     \
	} while (0)
	C8_BIND(rptr);
	C8_BIND(wptr);
	C8_BIND(fence);
	C8_BIND(trail_fence);
	C8_BIND(cond_exe);
#undef C8_BIND
	r->fence_drv.cpu_addr = r->fence_cpu_addr;
	r->fence_drv.gpu_addr = r->fence_gpu_addr;
}
enum { C8_REPEATS = C8_COPIES_PER_RING };
static u32 c8_pattern(unsigned i, unsigned n, unsigned seq)
{
	return 0x6a310000u ^ (0x9e3779b9u * n) ^ (i << 24) ^ (seq * 0x1f37u);
}
static int c8_ring_drain(struct amdgpu_device *adev, struct amdgpu_ring *r, unsigned i)
{
	unsigned n, b = c8->gc[0] + i * 0x600;
	for (n = 0; n < 5000; n++) {
		if (c8_reg(adev, b + 0x83) == (r->wptr << 2) && c8_reg(adev, b + 0x85) == (r->wptr << 2) &&
		    r->wptr && (c8_reg(adev, b + 0x25) & 1))
			return 0;
		udelay(10);
	}
	return -ETIME;
}
static int c8_ring_copy(struct amdgpu_device *adev, struct amdgpu_ring *r, unsigned i, unsigned seq)
{
	unsigned off = C8_DATA + i * 0x8000, n;
	struct c8_allocation *a = &work.graphics;
	volatile u32 *p = (volatile u32 *)((u8 *)a->cpu + off);
	/* Reuse each slot in the opposite direction after the first lap. */
	unsigned from = seq <= 128 ? 1024 : 3072, to = 4096 - from;
	u64 src = a->addr + off + 4 * from, dst = a->addr + off + 4 * to;
	/* A separate fence slot per submission lets the host check the full history. */
	u64 fence = a->addr + off + 0x5000 + 4 * (seq - 1);
	volatile u32 *done = p + 5120 + seq - 1;
	u32 token = 0xc8060000u | (i << 12) | seq;
	u32 packet[16] = {0};
	struct amdgpu_ib ib = {.ptr = packet};
	int rc;
	if (!seq || seq > C8_REPEATS || *done != ~token) return -EIO;
	for (n = 0; n < 1024; n++) {
		u32 v = c8_pattern(i, n, seq);
		p[n] = 0x31fade01u ^ n;
		p[from + n] = v;
		p[2048 + n] = 0xa5370002u ^ n;
		p[to + n] = ~v;
		p[4096 + n] = 0x923c0003u ^ n;
	}
	mb();
	amdgpu_device_flush_hdp(adev, NULL);
	if (*done != ~token) return -EIO;
	for (n = 0; n < 1024; n++)
		if (p[from + n] != c8_pattern(i, n, seq) || p[to + n] != ~c8_pattern(i, n, seq)) return -EIO;
	adev->mman.buffer_funcs->emit_copy_buffer(&ib, src, dst, 4096, 0);
	if (ib.length_dw != 7 || packet[1] != 4095 || packet[3] != lower_32_bits(src) ||
	    packet[4] != upper_32_bits(src) || packet[5] != lower_32_bits(dst) ||
	    packet[6] != upper_32_bits(dst) || !c8_boot_owner(adev))
		return -EINVAL;
	rc = amdgpu_ring_alloc(r, ib.length_dw + 4);
	if (rc) return rc;
	for (n = 0; n < ib.length_dw; n++)
		amdgpu_ring_write(r, packet[n]);
	r->funcs->emit_fence(r, fence, token, 0);
	amdgpu_ring_commit(r);
	rc = c8_ring_drain(adev, r, i);
	if (rc) return rc;
	for (n = 0; n < 5000 && *done != token; n++)
		udelay(10);
	c8->ring_sequence[i] = *done;
	if (c8->ring_sequence[i] != token) return -ETIME;
	mb();
	for (n = 0; n < 1024; n++) {
		u32 v = c8_pattern(i, n, seq);
		if (p[n] != (0x31fade01u ^ n) || p[1024 + n] != v || p[2048 + n] != (0xa5370002u ^ n) ||
		    p[3072 + n] != v || p[4096 + n] != (0x923c0003u ^ n)) {
			c8->ring_bad[i] = n;
			return -EIO;
		}
	}
	c8->ring_done[i] = seq;

	return 0;
}
/* A posted CPU write into the local BAR has to reach VRAM before
 * either native submission publishes the new pointer. */
static const struct amdgpu_ring_funcs *c8_orig[2];
static struct amdgpu_ring_funcs c8_vram_funcs[2];
static void c8_vram_publish(struct amdgpu_ring *r)
{
	amdgpu_device_flush_hdp(r->adev, NULL);
	c8_orig[r->me]->set_wptr(r);
}
#include "xkpi_c8_surface.inc"
static int c8_ring_run(struct amdgpu_device *adev)
{
	struct c8_allocation *a = &work.graphics;
	u32 *prev[2], *wb = adev->wb.wb;
	unsigned i, timeout = adev->usec_timeout, g = c8->gc[0];
	int rc = 0;
	u32 idx;
	c8->stage = "sdma-profile";
	if (c8->ring_started || c8->ring_halted || c8->queues_live || adev->rmmio_remap.reg_offset)
		return -EBUSY;
	if (!c8_boot_owner(adev) || !c8->features || !c8->pm_ok || !c8->region_open || !c8->gc_boot ||
	    !a->obj->tbo.pin_count || !a->cpu || a->addr != c8->gc_addr || c8->gc_bytes > 0x2ff000 ||
	    adev->asic_funcs || adev->reg_offset[GC_HWIP][0] || !adev->nbio.funcs->sdma_doorbell_range ||
	    adev->sdma.num_instances != 2 || adev->wb.gpu_addr != c8->wb_addr ||
	    c8_reg(adev, g + 0x1678) != c8->fb_base || c8_reg(adev, g + 0x1679) != c8->fb_top ||
	    c8_reg(adev, g + 0x15a7) || (c8_reg(adev, g + 0x1688) & 1) || c8_reg(adev, g + 0x15c8))
		return -EINVAL;
	for (i = 0; i < 2; i++) {
		struct amdgpu_ring *r = &adev->sdma.instance[i].ring;
		if (!(c8->sd_status[i] & 1) || !(c8->sd_f32[i] & 1) || (c8->sd_ctrl[i] & 1) || c8->sd_rptr[i] ||
		    c8->sd_wptr[i] || (c8_reg(adev, g + 0x600 * i + 0x8a) & 1) || r->me != i ||
		    r->ring_size != 8192 || r->buf_mask != 2047 || !r->funcs->emit_fence ||
		    !r->funcs->support_64bit_ptrs || r->sched.ready || !r->use_doorbell ||
		    r->gpu_addr != c8->ring_addr[i] || r->wptr)
			return -EBUSY;
	}
	/* NBIO disables the unused doorbell range through the indirect
	 * PCIe callbacks even when queue publication uses MMIO. */
	if (adev->pcie_rreg || adev->pcie_wreg || adev->nbio.funcs->get_pcie_index_offset(adev) != 0x14 ||
	    adev->nbio.funcs->get_pcie_data_offset(adev) != 0x15)
		return -EINVAL;
	idx = c8_reg(adev, 0x14);
	if (idx == ~0u) return -EIO;
	adev->pcie_rreg = amdgpu_device_indirect_rreg;
	adev->pcie_wreg = amdgpu_device_indirect_wreg;
	adev->reg_offset[GC_HWIP][0] = c8->gc;
	adev->asic_funcs = xkpi_c8_asic();
	adev->rmmio_remap.reg_offset = C8_HDP_MEM;
	adev->usec_timeout = 100000;
	adev->wb.wb = (u32 *)((u8 *)a->cpu + C8_WB);
	adev->wb.gpu_addr = a->addr + C8_WB;
	memset(adev->wb.wb, 0, AMDGPU_MAX_WB * 32);
	for (i = 0; i < 2; i++) {
		struct amdgpu_ring *r = &adev->sdma.instance[i].ring;
		unsigned off = C8_RB + i * 0x4000;
		c8_orig[i] = r->funcs;
		c8_vram_funcs[i] = *r->funcs;
		c8_vram_funcs[i].set_wptr = c8_vram_publish;
		r->funcs = &c8_vram_funcs[i];
		prev[i] = r->ring;
		r->ring = (u32 *)((u8 *)a->cpu + off);
		r->gpu_addr = a->addr + off;
		r->use_doorbell = false;
		c8_ring_slots(adev, r);
		*r->cond_exe_cpu_addr = 1;
		amdgpu_ring_clear_ring(r);
		c8->ring_bad[i] = ~0u;
		volatile u32 *history = (volatile u32 *)((u8 *)a->cpu + C8_DATA + i * 0x8000 + 0x5000);
		for (unsigned seq = 1; seq <= C8_REPEATS; seq++)
			history[seq - 1] = ~(0xc8060000u | (i << 12) | seq);
	}
	mb();
	amdgpu_device_flush_hdp(adev, NULL);
	c8->queues_live = 1;
	for (i = 0; i < 2; i++) {
		struct amdgpu_ring *r = &adev->sdma.instance[i].ring;
		c8->stage = "sdma-run";
		if (!c8_boot_owner(adev)) {
			rc = -EIO;
			break;
		}
		c8->ring_started |= 1u << i;
		rc = xkpi_c8_run(adev, i);
		if (!rc) rc = c8_ring_drain(adev, r, i);
		if (rc) break;
		c8->ring_pass |= 1u << i;
		c8->stage = "sdma-copy";
		for (unsigned seq = 1; seq <= C8_REPEATS; seq++) {
			rc = c8_ring_copy(adev, r, i, seq);
			if (rc) break;
			c8->ring_fault = c8_reg(adev, g + 0x15c8);
			if (c8->ring_fault) {
				rc = -EIO;
				break;
			}
		}
		if (rc) break;
		volatile const u32 *history =
		    (volatile const u32 *)((u8 *)a->cpu + C8_DATA + i * 0x8000 + 0x5000);
		for (unsigned seq = 1; seq <= C8_REPEATS; seq++) {
			if (history[seq - 1] != (0xc8060000u | (i << 12) | seq)) {
				rc = -EIO;
				break;
			}
		}
		if (rc) break;
		c8->ring_copy |= 1u << i;
		if (c8->surface_opt) {
			rc = c8_surface(adev, r, i);
			if (rc) break;
		}
	}
	if (!c8_vm_owns(adev)) return -EIO;
	c8_queue_sample(adev);
	if (!c8->ring_fault) c8->ring_fault = c8_reg(adev, g + 0x15c8);
	for (i = 0; i < 2; i++) {
		c8->ring_ctl[i] = c8->sd_ctrl[i];
		c8->ring_stat[i] = c8->sd_status[i];
		c8->ring_f32[i] = c8->sd_f32[i];
		c8->ring_rp[i] = c8->sd_rptr[i];
		c8->ring_wp[i] = c8->sd_wptr[i];
		adev->sdma.instance[i].ring.sched.ready = false;
	}
	xkpi_c8_halt(adev);
	c8_queue_sample(adev);
	for (i = 0; i < 2; i++)
		if (!(c8->sd_ctrl[i] & 1) && (c8->sd_f32[i] & 1) && !(c8_reg(adev, g + 0x600 * i + 0x8a) & 1))
			c8->ring_halted |= 1u << i;
	/* Do not unpin or expose a second attachment when quiescence cannot
	 * be proved. The whole binding stays alive until the VM is stopped. */
	if (c8->ring_halted != 3) return -EBUSY;
	adev->pcie_rreg = NULL;
	adev->pcie_wreg = NULL;
	amdgpu_device_wreg(adev, 0x14, idx, AMDGPU_REGS_NO_KIQ);
	if (c8_reg(adev, 0x14) != idx) return -EIO;
	for (i = 0; i < 2; i++)
		if ((c8->ring_started & (1u << i)) &&
		    (c8->ring_rp[i] != c8->ring_wp[i] || !(c8->ring_stat[i] & 1)))
			return rc ? rc : -EBUSY;

	adev->wb.wb = wb;
	adev->wb.gpu_addr = c8->wb_addr;
	for (i = 0; i < 2; i++) {
		struct amdgpu_ring *r = &adev->sdma.instance[i].ring;
		r->funcs = c8_orig[i];
		r->ring = prev[i];
		r->gpu_addr = c8->ring_addr[i];
		r->use_doorbell = true;
		r->wptr = r->wptr_old = 0;
		c8_ring_slots(adev, r);
	}
	adev->usec_timeout = timeout;
	adev->rmmio_remap.reg_offset = 0;
	adev->asic_funcs = NULL;
	adev->reg_offset[GC_HWIP][0] = NULL;
	c8->queues_live = 0;
	if (rc) return rc;
	return c8->ring_copy == 3 && !c8->ring_fault && c8_boot_owner(adev) ? 0 : -EIO;
}
