/* SPDX-License-Identifier: MIT */
#ifndef ANATHEMA_AMDGPU_TRACE_FREEBSD_H
#define ANATHEMA_AMDGPU_TRACE_FREEBSD_H

/* The Anathema build has no event consumer. Leave trace-only expressions
 * unevaluated, including the page-table walk arguments. Match the arities
 * published by the MIT amdgpu_trace.h so API drift is visible at compile time. */
#define trace_amdgpu_device_rreg(dev, reg, value) ((void)0)
#define trace_amdgpu_device_wreg(dev, reg, value) ((void)0)
#define trace_amdgpu_reset_reg_dumps(reg, value) ((void)0)
#define trace_amdgpu_iv(index, entry) ((void)0)

#define trace_amdgpu_bo_create(bo) ((void)0)
#define trace_amdgpu_bo_move(bo, dest, src) ((void)0)
#define trace_amdgpu_bo_list_set(list, bo) ((void)0)
#define trace_amdgpu_cs_bo_status(count, bytes) ((void)0)
#define trace_amdgpu_cs(parser, job, ib) ((void)0)
#define trace_amdgpu_cs_ioctl(job) ((void)0)
#define trace_amdgpu_sched_run_job(job) ((void)0)
#define trace_amdgpu_ib_pipe_sync(job, fence) ((void)0)
#define trace_amdgpu_cs_enabled() 0

#define trace_amdgpu_pasid_allocated(id) ((void)0)
#define trace_amdgpu_pasid_freed(id) ((void)0)
#define trace_amdgpu_vm_grab_id(vm, ring, job) ((void)0)
#define trace_amdgpu_vm_bo_map(va, mapping) ((void)0)
#define trace_amdgpu_vm_bo_unmap(va, mapping) ((void)0)
#define trace_amdgpu_vm_bo_update(mapping) ((void)0)
#define trace_amdgpu_vm_bo_cs(mapping) ((void)0)
#define trace_amdgpu_vm_bo_cs_enabled() 0
#define trace_amdgpu_vm_bo_mapping(mapping) ((void)0)
#define trace_amdgpu_vm_bo_mapping_enabled() 0
#define trace_amdgpu_vm_flush(ring, id, address) ((void)0)
#define trace_amdgpu_vm_copy_ptes(dst, src, count, immediate) ((void)0)
#define trace_amdgpu_vm_set_ptes(dst, base, count, step, flags, immediate) ((void)0)
#define trace_amdgpu_vm_update_ptes(ctx, start, end, count, dst, step, flags, pid, fence) ((void)0)

#endif
