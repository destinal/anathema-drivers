/* SPDX-License-Identifier: MIT */
/* Offscreen, driver-owned linear 32-bit surfaces, local VRAM only.
 * Submit indirect work on the active SDMA queue with its native fence. */
enum {
	C8_SURF = 0x310000,
	C8_STRIDE = 0x34000,
	C8_IMAGE = 0x1000,
	C8_TARGET = 0x1a000,
	C8_FILL_IB = 0x30000,
	C8_BLIT_IB = 0x31000,
	C8_IB_BYTES = C8_BLIT_IB - C8_FILL_IB,
	C8_ROWS = 96,
	C8_COLUMNS = 192
};
_Static_assert(PAGE_SIZE == 4096 && C8_IB_BYTES == 4096 && C8_BLIT_IB + C8_IB_BYTES <= C8_STRIDE,
               "bounded command pages");
_Static_assert(C8_SURF >= C8_COMBO_AT + C8_COMBO_SIZE + PAGE_SIZE && C8_SURF + 2 * C8_STRIDE <= C8_WB,
               "surface space");
struct c8_surface_view {
	u32 offset, pitch, bytes;
};
static int c8_surface_submit(struct amdgpu_ring *r, unsigned i, struct amdgpu_ib *ib)
{
	struct amdgpu_device *adev = r->adev;
	u32 seq;
	int rc;
	if (!ib->length_dw || ib->length_dw > C8_IB_BYTES / 4 - 7 || !r->funcs->pad_ib ||
	    !r->funcs->emit_ib || !r->fence_drv.num_fences_mask ||
	    *r->fence_cpu_addr != r->fence_drv.sync_seq || !c8_boot_owner(adev) || (ib->gpu_addr & 31))
		return -EINVAL;
	amdgpu_ring_pad_ib(r, ib);
	c8->ib_dw[i] = ib->length_dw;
	mb();
	amdgpu_device_flush_hdp(adev, NULL);
	rc = amdgpu_ring_alloc(r, 16);
	if (rc) return rc;
	amdgpu_ring_emit_ib(r, NULL, ib, 0);
	rc = amdgpu_fence_emit_polling(r, &seq, 100000);
	if (rc) {
		amdgpu_ring_undo(r);
		return rc;
	}
	amdgpu_ring_commit(r);
	if (amdgpu_fence_wait_polling(r, seq, 100000) <= 0) return -ETIME;
	mb();
	c8->ib_seq[i] = *r->fence_cpu_addr;
	if (c8->ib_seq[i] != seq) return -EIO;
	rc = c8_ring_drain(adev, r, i);
	if (!rc && (c8->ring_fault = c8_reg(adev, c8->gc[0] + 0x15c8))) return -EIO;
	return rc;
}
/* Blit equal-sized rectangles with independent strides. The object has a
 * fixed per-engine source and target partition, separate from command data. */
static int c8_blit_rows(struct amdgpu_ring *r, unsigned i, struct c8_surface_view src,
                        struct c8_surface_view dst, u32 width, u32 height)
{
	if (i >= 2 || r->me != i) return -EINVAL;
	const struct amdgpu_buffer_funcs *ops = r->adev->mman.buffer_funcs;
	struct c8_allocation *a = &work.graphics;
	unsigned off = C8_SURF + i * C8_STRIDE;
	u64 gpu = a->addr + off;
	struct amdgpu_ib ib = {.gpu_addr = gpu + C8_BLIT_IB, .ptr = (u32 *)((u8 *)a->cpu + off + C8_BLIT_IB)};
	unsigned y;
	if (!height || !width || width > PAGE_SIZE / 4 || height > (C8_IB_BYTES / 4 - 7) / 7 || !ops ||
	    ops->copy_num_dw != 7 || !ops->emit_copy_buffer ||
	    (src.pitch | dst.pitch | src.offset | dst.offset) & 3 || src.offset < C8_IMAGE ||
	    (u64)src.offset + src.bytes > 0x19000 || dst.offset < C8_TARGET ||
	    (u64)dst.offset + dst.bytes > 0x2f000 || width * 4 > src.pitch || width * 4 > dst.pitch ||
	    (u64)(height - 1) * src.pitch + width * 4 > src.bytes ||
	    (u64)(height - 1) * dst.pitch + width * 4 > dst.bytes)
		return -EINVAL;
	for (y = 0; y < height; y++)
		ops->emit_copy_buffer(&ib, gpu + src.offset + y * src.pitch, gpu + dst.offset + y * dst.pitch,
		                      width * 4, 0);
	if (ib.length_dw != height * 7) return -EINVAL;
	return c8_surface_submit(r, i, &ib);
}
static u32 c8_pixel(unsigned i, unsigned x, unsigned y)
{
	return 0xff000000u | ((x + 32 * i) << 16) | ((y * 2 + i) << 8) | ((x ^ y ^ i) & 255);
}
static int c8_surface(struct amdgpu_device *adev, struct amdgpu_ring *r, unsigned i)
{
	struct c8_allocation *a = &work.graphics;
	if (i >= 2 || r->me != i || !(c8->ring_copy & (1u << i)) || c8->surface_bad[i] || c8->ib_seq[i] ||
	    r->fence_drv.sync_seq || *r->fence_cpu_addr)
		return -EINVAL;
	unsigned off = C8_SURF + i * C8_STRIDE, x, y;
	const struct amdgpu_buffer_funcs *ops = adev->mman.buffer_funcs;
	volatile u32 *p = (volatile u32 *)((u8 *)a->cpu + off);
	const struct c8_surface_view s = {C8_IMAGE, 1024, C8_ROWS * 1024},
	                             d = {C8_TARGET, 896, C8_ROWS * 896};
	volatile u32 *src = p + s.offset / 4, *dst = p + d.offset / 4;
	struct amdgpu_ib fill = {.gpu_addr = a->addr + off + C8_FILL_IB,
	                         .ptr = (u32 *)((u8 *)a->cpu + off + C8_FILL_IB)};
	int rc;
	c8->stage = "sdma-ib-fill";
	if (!ops || !ops->emit_fill_buffer || ops->fill_num_dw != 5 || !c8_boot_owner(adev) ||
	    !a->obj->tbo.pin_count)
		return -EINVAL;
	rc = c8_ring_drain(adev, r, i);
	if (rc) return rc;
	c8->surface_bad[i] = ~0u;
	for (x = 0; x < C8_STRIDE / 4; x++)
		p[x] = 0x79480000u ^ x;
	for (y = 0; y < C8_ROWS; y++)
		for (x = 0; x < C8_COLUMNS; x++)
			src[y * 256 + x] = c8_pixel(i, x, y);
	ops->emit_fill_buffer(&fill, 0, a->addr + off + d.offset, d.bytes);
	if (fill.length_dw != 5) return -EINVAL;
	rc = c8_surface_submit(r, i, &fill);
	if (rc) return rc;
	for (x = 0; x < d.bytes / 4; x++)
		if (dst[x]) {
			c8->surface_bad[i] = x;
			return -EIO;
		}
	c8->surface_fill |= 1u << i;
	c8->stage = "sdma-ib-blit";
	rc = c8_blit_rows(r, i, s, d, C8_COLUMNS, C8_ROWS);
	if (rc) return rc;
	for (x = 0; x < C8_STRIDE / 4; x++) {
		u32 want = 0x79480000u ^ x;
		if (x >= C8_FILL_IB / 4 && x < (C8_BLIT_IB + C8_IB_BYTES) / 4) continue;
		if (x >= s.offset / 4 && x < (s.offset + s.bytes) / 4) {
			unsigned pos = x - s.offset / 4;
			if (pos % 256 < C8_COLUMNS) want = c8_pixel(i, pos % 256, pos / 256);
		}
		if (x >= d.offset / 4 && x < (d.offset + d.bytes) / 4) {
			unsigned pos = x - d.offset / 4;
			want = pos % 224 < C8_COLUMNS ? c8_pixel(i, pos % 224, pos / 224) : 0;
		}
		if (p[x] != want) {
			c8->surface_bad[i] = x;
			return -EIO;
		}
	}
	c8->surface_blit |= 1u << i;
	return 0;
}
