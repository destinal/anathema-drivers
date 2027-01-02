/* SPDX-License-Identifier: MIT */
/* Compiled in amdgpu_ttm.c only in the isolated C8 build. Keep the normal
 * BO driver but create no GTT manager, page table, interrupts or rings. */
int xkpi_c8_ttm(struct amdgpu_device *);
int xkpi_c8_ttm(struct amdgpu_device *adev)
{
	if (adev->gmc.is_app_apu || adev->gart.ptr || adev->mman.initialized ||
	    !adev->ddev.vma_offset_manager)
		return -EINVAL;
	mutex_init(&adev->mman.gtt_window_lock);
	return ttm_device_init(&adev->mman.bdev, &amdgpu_bo_driver, adev->dev, NULL,
	                       adev->ddev.vma_offset_manager, false, false);
}
