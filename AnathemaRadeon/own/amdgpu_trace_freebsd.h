/* SPDX-License-Identifier: MIT */
/*
 * Stands where drm-kmod has a header of this name (it carries no licence). Written from the prototypes in amdgpu's
 * amdgpu_trace.h (TP_PROTO, MIT) and from the callers, not from that file. Linux's trace points: there is nobody to
 * listen here, so every one is an empty function (the arguments stay checked and count as used).
 */
#pragma once

#include <linux/types.h>

struct amdgpu_bo;
struct amdgpu_bo_list;
struct amdgpu_bo_va;
struct amdgpu_bo_va_mapping;
struct amdgpu_cs_parser;
struct amdgpu_ib;
struct amdgpu_iv_entry;
struct amdgpu_job;
struct amdgpu_ring;
struct amdgpu_vm;
struct amdgpu_vm_update_params;
struct dma_fence;

#define AMDGPU_NO_TRACE(name, ...) static inline void trace_##name(__VA_ARGS__) {}

AMDGPU_NO_TRACE(amdgpu_device_rreg, unsigned did, uint32_t reg, uint32_t value)
AMDGPU_NO_TRACE(amdgpu_device_wreg, unsigned did, uint32_t reg, uint32_t value)
AMDGPU_NO_TRACE(amdgpu_iv, unsigned ih, struct amdgpu_iv_entry *iv)
AMDGPU_NO_TRACE(amdgpu_bo_create, struct amdgpu_bo *bo)
AMDGPU_NO_TRACE(amdgpu_bo_list_set, struct amdgpu_bo_list *list, struct amdgpu_bo *bo)
AMDGPU_NO_TRACE(amdgpu_bo_move, struct amdgpu_bo *bo, uint32_t new_placement, uint32_t old_placement)
AMDGPU_NO_TRACE(amdgpu_cs, struct amdgpu_cs_parser *p, struct amdgpu_job *job, struct amdgpu_ib *ib)
AMDGPU_NO_TRACE(amdgpu_cs_bo_status, uint64_t total_bo, uint64_t total_size)
AMDGPU_NO_TRACE(amdgpu_cs_ioctl, struct amdgpu_job *job)
AMDGPU_NO_TRACE(amdgpu_sched_run_job, struct amdgpu_job *job)
AMDGPU_NO_TRACE(amdgpu_ib_pipe_sync, struct amdgpu_job *job, struct dma_fence *fence)
AMDGPU_NO_TRACE(amdgpu_vm_grab_id, struct amdgpu_vm *vm, struct amdgpu_ring *ring, struct amdgpu_job *job)
AMDGPU_NO_TRACE(amdgpu_vm_bo_map, struct amdgpu_bo_va *bo_va, struct amdgpu_bo_va_mapping *mapping)
AMDGPU_NO_TRACE(amdgpu_vm_bo_unmap, struct amdgpu_bo_va *bo_va, struct amdgpu_bo_va_mapping *mapping)
AMDGPU_NO_TRACE(amdgpu_vm_bo_update, struct amdgpu_bo_va_mapping *mapping)
AMDGPU_NO_TRACE(amdgpu_vm_bo_mapping, struct amdgpu_bo_va_mapping *mapping)
AMDGPU_NO_TRACE(amdgpu_vm_bo_cs, struct amdgpu_bo_va_mapping *mapping)
AMDGPU_NO_TRACE(amdgpu_vm_update_ptes, struct amdgpu_vm_update_params *p, uint64_t start, uint64_t end,
    unsigned int nptes, uint64_t dst, uint64_t incr, uint64_t flags, pid_t pid, uint64_t vm_ctx)
AMDGPU_NO_TRACE(amdgpu_vm_set_ptes, uint64_t pe, uint64_t addr, unsigned count, uint32_t incr, uint64_t flags,
    bool immediate)
AMDGPU_NO_TRACE(amdgpu_vm_copy_ptes, uint64_t pe, uint64_t src, unsigned count, bool immediate)
AMDGPU_NO_TRACE(amdgpu_vm_flush, struct amdgpu_ring *ring, unsigned vmid, uint64_t pd_addr)
AMDGPU_NO_TRACE(amdgpu_pasid_allocated, unsigned pasid)
AMDGPU_NO_TRACE(amdgpu_pasid_freed, unsigned pasid)
AMDGPU_NO_TRACE(amdgpu_reset_reg_dumps, uint32_t address, uint32_t value)

#undef AMDGPU_NO_TRACE

/* amdgpu_vm.c walks a job's mappings only for these two */
static inline bool
trace_amdgpu_vm_bo_mapping_enabled(void)
{
	return false;
}

static inline bool
trace_amdgpu_vm_bo_cs_enabled(void)
{
	return false;
}
