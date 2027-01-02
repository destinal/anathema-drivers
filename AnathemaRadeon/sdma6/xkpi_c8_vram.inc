/* SPDX-License-Identifier: MIT */
/* A PSP bootstrap needs contiguous card memory even before a client can
 * read system pages. Check every kernel virtual page against BAR0. */
enum { C8_PAYLOAD, C8_PRIMARY, C8_FENCE, C8_COMMAND, C8_KM, C8_FW_COUNT };
static int c8_check_vram(struct amdgpu_device *adev, unsigned n, struct amdgpu_bo *bo, u64 addr,
                         const void *cpu, unsigned size)
{
	static const unsigned sizes[] = {303104, PSP_1_MEG, PSP_FENCE_BUFFER_SIZE, PSP_CMD_BUFFER_SIZE,
	                                 PAGE_SIZE};
	const u64 reserved[] = {work.upload.addr, work.pad[0].addr, work.pad[1].addr, c8->table_addr};
	_Static_assert(ARRAY_SIZE(sizes) == C8_FW_COUNT && C8_FW_COUNT == ARRAY_SIZE(c8->fw_addr),
	               "boot objects");
	struct ttm_resource *r;
	u64 offset = addr - adev->gmc.vram_start;
	unsigned i;
	if (!c8->fw_local || n >= C8_FW_COUNT || n != c8->fw_objects || size != sizes[n] || !bo ||
	    !bo->tbo.pin_count || !(r = bo->tbo.resource) || !cpu || ((uintptr_t)cpu & (PAGE_SIZE - 1)) ||
	    ((size | addr) & (PAGE_SIZE - 1)) || !(bo->flags & AMDGPU_GEM_CREATE_VRAM_CONTIGUOUS) ||
	    r->mem_type != TTM_PL_VRAM || r->size != size || addr != amdgpu_bo_gpu_offset(bo) ||
	    r->start != offset / PAGE_SIZE || addr < adev->gmc.vram_start + (32ULL << 20) ||
	    addr > adev->gmc.vram_end + 1 - (4ULL << 20) - size || !work.upload.obj ||
	    adev->gmc.real_vram_size < (36ULL << 20) + size ||
	    offset > adev->gmc.real_vram_size - (4ULL << 20) - size || !c8->table_addr ||
	    adev->gmc.aper_base != 0x2000000000ULL || offset > adev->gmc.aper_size - size ||
	    (n == C8_PRIMARY && (addr & (PSP_1_MEG - 1))) || !c8_db_present(adev))
		return -EINVAL;
	for (i = 0; i < ARRAY_SIZE(reserved); i++) {
		u64 base = reserved[i];
		if (base < adev->gmc.vram_start || base > adev->gmc.vram_end + 1 - (1U << 20) ||
		    (addr < base + (1U << 20) && base < addr + size))
			return -EEXIST;
	}
	for (i = 0; i < n; i++)
		if (addr < c8->fw_addr[i] + sizes[i] && c8->fw_addr[i] < addr + size) return -EEXIST;
	for (i = 0; i < size; i += PAGE_SIZE) {
		if (xb_vtophys((const u8 *)cpu + i) != adev->gmc.aper_base + offset + i) return -EIO;
	}
	c8->fw_checks += size / PAGE_SIZE;
	c8->fw_addr[n] = addr;
	c8->fw_objects++;
	return 0;
}
