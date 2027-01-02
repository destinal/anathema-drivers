/* SPDX-License-Identifier: MIT */
/* The way from user space to amdgpu (radeonapps=1, only after a stage that brought up graphics and copy engines): the kext's
 * IOUserClient (AnathemaRadeon.cpp) calls these functions on the client's own thread. Each connection is a drm_file on the render
 * minor, and the ioctls are amdgpu's own (amdgpu_drm_ioctl), so nothing of the driver is written again here. What differs from
 * Linux:
 *  - the argument is a kernel copy, reached through linuxkpi's ioctl buffer (bsd_ioctl_data), so what the rules checked
 *    (xkpi_gate.h) is what amdgpu reads; pointers inside it go through copyin/copyout to the calling task;
 *  - there are no page faults on mapped buffers, so a buffer object stays pinned while user space has it mapped.
 *    Programs map system memory only (pin_pages);
 *  - what a program takes is counted, and a program whose job hangs is out (xkpi_apps.c). */
#include "amdgpu.h"
#include "amdgpu_bo_list.h"
#include "amdgpu_object.h"
#include "amdgpu_ring.h"
#include "amdgpu_ttm.h"
#include <drm/drm_drv.h>
#include <drm/drm_file.h>
#include <drm/drm_ioctl.h>
#include <drm/drm_vma_manager.h>
#include <drm/ttm/ttm_tt.h>
#include "xb/xb.h"
#include "lkpi/xkpi_buffer.h"
#include "xkpi_apps.h"
#include "xkpi_gate.h"
#include "user/AnathemaRadeonUser.h"

/* the rules' numbers against the headers */
/* linux_compat.c's: a "user" pointer from here on is an offset into bsd_ioctl_data */
#define LINUX_IOCTL_MIN_PTR 0x10000UL

#define NR(cmd) ((cmd) & 0xff)
CTASSERT(NR(DRM_IOCTL_AMDGPU_GEM_WAIT_IDLE) == 0x47 && offsetof(union drm_amdgpu_gem_wait_idle, in.timeout) == 8);
CTASSERT(NR(DRM_IOCTL_AMDGPU_WAIT_CS) == 0x49 && offsetof(union drm_amdgpu_wait_cs, in.timeout) == 8);
CTASSERT(NR(DRM_IOCTL_AMDGPU_WAIT_FENCES) == 0x52 && offsetof(union drm_amdgpu_wait_fences, in.timeout_ns) == 16);
CTASSERT(NR(DRM_IOCTL_AMDGPU_FENCE_TO_HANDLE) == 0x54 && offsetof(union drm_amdgpu_fence_to_handle, in.what) == 24);
CTASSERT(NR(DRM_IOCTL_AMDGPU_GEM_CREATE) == 0x40 && offsetof(union drm_amdgpu_gem_create, in.domain_flags) == 24 &&
    XKG_ALWAYS_VALID == AMDGPU_GEM_CREATE_VM_ALWAYS_VALID && XKG_IB_CE == AMDGPU_IB_FLAG_CE);
CTASSERT(NR(DRM_IOCTL_AMDGPU_BO_LIST) == 0x43 && offsetof(union drm_amdgpu_bo_list, in.bo_number) == 8);
CTASSERT(AMDGPU_FENCE_TO_HANDLE_GET_SYNCOBJ == 0);
CTASSERT(NR(DRM_IOCTL_SYNCOBJ_WAIT) == 0xc3 && offsetof(struct drm_syncobj_wait, timeout_nsec) == 8);
CTASSERT(NR(DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT) == 0xca && offsetof(struct drm_syncobj_timeline_wait, timeout_nsec) == 16);
CTASSERT(offsetof(struct drm_syncobj_wait, count_handles) == 16 && offsetof(struct drm_syncobj_timeline_wait, count_handles) == 24 &&
    offsetof(struct drm_syncobj_array, count_handles) == 8 && offsetof(struct drm_syncobj_timeline_array, count_handles) == 16);
CTASSERT(NR(DRM_IOCTL_SYNCOBJ_RESET) == 0xc4 && NR(DRM_IOCTL_SYNCOBJ_SIGNAL) == 0xc5 && NR(DRM_IOCTL_SYNCOBJ_QUERY) == 0xcb &&
    NR(DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL) == 0xcd && XKG_FENCES == XKPI_SYNCS);
CTASSERT(sizeof(struct amdgpu_bo_va_mapping) <= XKPI_MAP_BYTES);
CTASSERT(NR(DRM_IOCTL_GET_CAP) == 0x0c && NR(DRM_IOCTL_GEM_CLOSE) == 0x09);
CTASSERT(NR(DRM_IOCTL_AMDGPU_VM) == 0x53 && NR(DRM_IOCTL_AMDGPU_GEM_OP) == 0x50 && NR(DRM_IOCTL_AMDGPU_GEM_VA) == 0x48);

struct umap {
	struct list_head link;
	struct amdgpu_bo *bo;	/* a reference, and a pin */
	uint64_t addr;
	void *handle;		/* the IOMemoryMap */
};

struct client {
	struct file filp;	/* private_data: the drm_file */
	struct drm_device *ddev;
	struct mutex lock;	/* maps */
	struct list_head maps;
	struct xkpi_app *app;
	struct list_head all;	/* in clients */
	int pid, system;
};

static DEFINE_MUTEX(clients_lock);	/* outside every reservation */
static LIST_HEAD(clients);

int xkpi_vm_setup(struct amdgpu_vm *vm);	/* xkpi_bomem.c */
int drm_open_helper(struct file *filp, struct drm_minor *minor);	/* drm_file.c, declared in DRM's own drm_internal.h */

static struct drm_device *gate_dev;

void xkpi_thread_release(void);

/* after the stage: 1 when the gate is open. Graphics, compute and copy rings must have passed their tests. */
int xkpi_gate_enable(struct amdgpu_device *adev);
int
xkpi_gate_enable(struct amdgpu_device *adev)
{
	struct drm_device *ddev = adev_to_drm(adev);
	int i, gfx = 0, sdma = 0;

	for (i = 0; i < adev->num_rings; i++) {
		struct amdgpu_ring *r = adev->rings[i];

		if (r == NULL || !r->sched.ready)
			continue;
		gfx += r->funcs->type == AMDGPU_RING_TYPE_GFX;
		sdma += r->funcs->type == AMDGPU_RING_TYPE_SDMA;
	}
	if (!adev->accel_working || gfx == 0 || sdma == 0 || ddev->render == NULL) {
		printf("AnathemaRadeon: gate stays shut: accel %d, graphics rings ready %d, copy rings ready %d, render node %d\n",
		    adev->accel_working, gfx, sdma, ddev->render != NULL);
		return (0);
	}
	i = xkpi_wipe_init(adev);
	if (i != 0) {
		printf("AnathemaRadeon: gate stays shut: the shader units can't be wiped between programs: %d\n", i);
		return (0);
	}
	smp_store_release(&gate_dev, ddev);
	printf("AnathemaRadeon: gate open for programs (ABI %d)\n", ANRADEON_ABI);
	return (1);
}

void
xkpi_gate_shut(void)
{
	WRITE_ONCE(gate_dev, NULL);
}

/* pid: the program; system: root or WindowServer */
int xkpi_gate_open(int pid, int system, void **out);
int
xkpi_gate_open(int pid, int system, void **out)
{
	struct drm_device *ddev = smp_load_acquire(&gate_dev);
	struct client *c;
	int r;

	if (ddev == NULL)
		return (ENXIO);
	c = kzalloc(sizeof(*c), GFP_KERNEL);
	if (c == NULL)
		return (ENOMEM);
	c->ddev = ddev;
	mutex_init(&c->lock);
	INIT_LIST_HEAD(&c->maps);
	c->filp.f_op = ddev->driver->fops;
	c->filp.f_flags = O_RDWR;
	/* drm_open without the device node: what drm_release undoes */
	drm_dev_get(ddev);
	atomic_inc(&ddev->open_count);
	r = drm_open_helper(&c->filp, ddev->render);
	if (r != 0) {
		atomic_dec(&ddev->open_count);
		drm_dev_put(ddev);
		mutex_destroy(&c->lock);
		kfree(c);
		return (-r);
	}
	r = xkpi_vm_setup(&((struct amdgpu_fpriv *)((struct drm_file *)c->filp.private_data)->driver_priv)->vm);
	if (r != 0) {
		printf("AnathemaRadeon: gate: no way to update page tables safely: %d\n", r);
		drm_release(NULL, &c->filp);
		mutex_destroy(&c->lock);
		kfree(c);
		return (-r);
	}
	c->app = xkpi_app_new(((struct drm_file *)c->filp.private_data)->driver_priv, pid, system);
	if (c->app == NULL) {
		static unsigned int logged;

		if (logged++ < 64)
			printf("AnathemaRadeon: gate: process %d gets no connection: too many, or its jobs hung too often\n", pid);
		drm_release(NULL, &c->filp);
		mutex_destroy(&c->lock);
		kfree(c);
		return (EAGAIN);
	}
	/* drm_file_update_pid would take every change of the calling thread (a pid in linuxkpi) for a new owner, and wait for a grace
	 * period each time. A render client has no master, so this flag does nothing else. */
	((struct drm_file *)c->filp.private_data)->was_master = true;
	c->pid = pid;
	c->system = system;
	mutex_lock(&clients_lock);
	list_add_tail(&c->all, &clients);
	mutex_unlock(&clients_lock);
	*out = c;
	return (0);
}

static void
umap_drop(struct client *c, struct umap *m)
{
	xkpi_app_pay(c->app, -XKPI_UMAP_BYTES);
	xb_user_unmap(m->handle);	/* first: nothing may reach the pages once they can move */
	if (amdgpu_bo_reserve(m->bo, true) == 0) {
		amdgpu_bo_unpin(m->bo);
		amdgpu_bo_unreserve(m->bo);
	} else
		printf("AnathemaRadeon: a mapped buffer stays pinned: no reservation\n");
	drm_gem_object_put(&m->bo->tbo.base);
	kfree(m);
}

void xkpi_gate_close(void *cookie);
void
xkpi_gate_close(void *cookie)
{
	struct client *c = cookie;
	struct umap *m, *n;
	u32 pasid;

	mutex_lock(&clients_lock);
	list_del(&c->all);
	mutex_unlock(&clients_lock);
	list_for_each_entry_safe(m, n, &c->maps, link) {
		list_del(&m->link);
		umap_drop(c, m);
	}
	xkpi_app_close(drm_to_adev(c->ddev), c->app);
	pasid = ((struct amdgpu_fpriv *)((struct drm_file *)c->filp.private_data)->driver_priv)->vm.pasid;
	drm_release(NULL, &c->filp);
	xkpi_wipe_gone(pasid);
	xkpi_app_gone(c->app);
	mutex_destroy(&c->lock);
	kfree(c);
}

/* contexts, buffer lists and synchronization objects are the kernel's memory, too. Before the call: -1 when the program has its share;
 * after it: counts what it made (n 1) or gave back (-1). Sync objects also come from FENCE_TO_HANDLE. */
static int *
counter(struct xkpi_app *a, unsigned int cmd, const void *data, int *n, int *most)
{
	unsigned int op = *(const unsigned int *)data;

	*n = 0;
	switch (cmd & 0xff) {
	case 0x42:
		*n = op == AMDGPU_CTX_OP_ALLOC_CTX ? 1 : op == AMDGPU_CTX_OP_FREE_CTX ? -1 : 0;
		*most = XKPI_CTXS;
		return (&a->ctxs);
	case 0x43:
		*n = op == AMDGPU_BO_LIST_OP_CREATE ? 1 : op == AMDGPU_BO_LIST_OP_DESTROY ? -1 : 0;
		*most = XKPI_LISTS;
		return (&a->lists);
	case 0xbf: case 0x54:
		*n = 1;
		*most = XKPI_SYNCS;
		return (&a->syncs);
	case 0xc0:
		*n = -1;
		*most = XKPI_SYNCS;
		return (&a->syncs);
	}
	return (NULL);
}


/* amdgpu_cs.c: a buffer list inside a submission; the ioctl's own has its rule in xkpi_gate.h */
int xkpi_bo_list_entries(struct drm_amdgpu_bo_list_in *in, struct drm_amdgpu_bo_list_entry **info);
int
xkpi_bo_list_entries(struct drm_amdgpu_bo_list_in *in, struct drm_amdgpu_bo_list_entry **info)
{
	if (in->bo_number > XKG_ENTRIES)	/* in: amdgpu's own copy */
		return (-EINVAL);
	return (amdgpu_bo_create_list_entry_array(in, info));
}

/* data: a kernel copy of the argument, IOCPARM_LEN(cmd) bytes, written back by the caller. Returns a positive errno. */
int xkpi_gate_ioctl(void *cookie, unsigned int cmd, void *data);
static unsigned int refused_logged;

/* true the first time this command fails this way */
static int
first_time(unsigned int cmd, long r)
{
	static struct xkg_seen seen;

	return (xkg_first(&seen, cmd, r));
}

/* A command submission is a tree: a list of pointers to pieces, each with a length and a pointer to its data. amdgpu reads it with the
 * lengths the program gives, before it checks anything. So the list and the pieces' heads are copied here once, checked, and amdgpu gets the
 * copy (it lies behind the argument in the buffer linuxkpi reads in place of the program's memory).
 * The pieces that name a command buffer are copied, too, as amdgpu believes two things in them: an address that is no multiple of four ends in
 * a BUG_ON on the scheduler's thread, a panic; and the length goes into the ring's packet as it is, where bits above its field say whose address
 * space the commands run in. */
struct submission {
	union drm_amdgpu_cs cs;
	uint64_t at[XKG_CHUNKS];
	struct drm_amdgpu_cs_chunk head[XKG_CHUNKS];
	struct drm_amdgpu_cs_chunk_ib ib[XKG_CHUNKS];
};
CTASSERT(sizeof(struct submission) <= IOCPARM_MAX);

static struct submission *
submission_get(const void *data, int *error)
{
	struct submission *s = kzalloc(sizeof(*s), GFP_KERNEL);
	uint64_t dwords = 0;
	uint32_t i, n;

	*error = ENOMEM;
	if (s == NULL)
		return (NULL);
	memcpy(&s->cs, data, sizeof(s->cs));
	n = s->cs.in.num_chunks;
	*error = EINVAL;
	if (n == 0 || n > XKG_CHUNKS)
		goto no;
	*error = EFAULT;
	if (xb_copyin((const void *)(uintptr_t)s->cs.in.chunks, s->at, n * sizeof(s->at[0])) != 0)
		goto no;
	for (i = 0; i < n; i++) {
		if (xb_copyin((const void *)(uintptr_t)s->at[i], &s->head[i], sizeof(s->head[i])) != 0)
			goto no;
		dwords += s->head[i].length_dw;
		if (s->head[i].chunk_id == AMDGPU_CHUNK_ID_IB) {
			*error = EINVAL;
			if (s->head[i].length_dw < sizeof(s->ib[i]) / 4)
				goto no;
			*error = EFAULT;
			if (xb_copyin((const void *)(uintptr_t)s->head[i].chunk_data, &s->ib[i], sizeof(s->ib[i])) != 0)
				goto no;
			*error = EINVAL;
			if (!xkg_ib_ok(s->ib[i].va_start, s->ib[i].ib_bytes, s->ib[i].flags))
				goto no;
			*error = EFAULT;
			s->head[i].length_dw = sizeof(s->ib[i]) / 4;
			s->head[i].chunk_data = LINUX_IOCTL_MIN_PTR + offsetof(struct submission, ib[i]);
		}
		s->at[i] = LINUX_IOCTL_MIN_PTR + offsetof(struct submission, head[i]);
	}
	s->cs.in.chunks = LINUX_IOCTL_MIN_PTR + offsetof(struct submission, at);
	*error = EINVAL;
	if (dwords > XKG_CHUNK_DWORDS)
		goto no;
	*error = 0;
	return (s);
no:
	kfree(s);
	return (NULL);
}

int
xkpi_gate_ioctl(void *cookie, unsigned int cmd, void *data)
{
	struct client *c = cookie;
	struct task_struct *t = current;
	struct submission *s = NULL;
	struct xkpi_app_call call;
	int *count, n = 0, most = 0;
	long r;

	if (!xkg_check(cmd, data, IOCPARM_LEN(cmd), xb_uptime_ns(), ANRADEON_WAIT_NS)) {
		if (refused_logged++ < 16)
			printf("AnathemaRadeon: gate: ioctl %#x refused\n", cmd);
		return (EOPNOTSUPP);
	}
	count = IOCPARM_LEN(cmd) >= 4 ? counter(c->app, cmd, data, &n, &most) : NULL;
	if (n > 0) {
		if (c->app->out)
			return (ECANCELED);
		if (atomic_add_return(1, (atomic_t *)count) > most) {
			atomic_dec((atomic_t *)count);
			return (ENOSPC);
		}
	}
	if ((cmd & 0xff) == 0x44 && xkpi_gpu_is_lost())
		return (ENODEV);
	if ((cmd & 0xff) == 0x44 && c->app->out)
		return (ECANCELED);
	if ((cmd & 0xff) == 0x44) {
		if (IOCPARM_LEN(cmd) != sizeof(s->cs))
			return (EINVAL);
		s = submission_get(data, &n);
		if (s == NULL)
			return (n);
	}
	if ((cmd & 0xff) == 0x48) {	/* CLEAR splits a mapping in two, REPLACE does that and makes one */
		mutex_lock(&c->lock);
		r = IOCPARM_LEN(cmd) == sizeof(struct drm_amdgpu_gem_va) && ((struct drm_amdgpu_gem_va *)data)->operation == AMDGPU_VA_OP_UNMAP ?
		    0 : xkpi_app_maps(c->app, 2);
		if (r == -ENOMEM && IOCPARM_LEN(cmd) == sizeof(struct drm_amdgpu_gem_va) && xkpi_app_only_frees(c->app, data))
			r = 0;
		mutex_unlock(&c->lock);
		if (r != 0)
			return ((int)-r);
	}
	xkpi_app_enter(&call, c->app);
	t->bsd_ioctl_data = s != NULL ? (void *)s : data;
	t->bsd_ioctl_len = s != NULL ? sizeof(*s) : IOCPARM_LEN(cmd);
	r = c->filp.f_op->unlocked_ioctl(&c->filp, cmd, LINUX_IOCTL_MIN_PTR);
	t->bsd_ioctl_data = NULL;
	t->bsd_ioctl_len = 0;
	xkpi_app_leave(&call);
	if (s != NULL) {
		memcpy(data, &s->cs, sizeof(s->cs));
		kfree(s);
	}
	if (r == 0 && (cmd & 0xff) == 0x42 && n > 0 && c->app->system) {
		/* the desktop's jobs come first in every queue. A queue is chosen with the context's first job, so this is in time */
		struct amdgpu_ctx *ctx = amdgpu_ctx_get(c->app->fpriv, ((union drm_amdgpu_ctx *)data)->out.alloc.ctx_id);

		if (ctx != NULL) {
			ctx->init_priority = AMDGPU_CTX_PRIORITY_HIGH;
			amdgpu_ctx_put(ctx);
		}
	}
	if ((n > 0 && r < 0) || (n < 0 && r == 0))
		atomic_dec((atomic_t *)count);
	if (r == -ERESTARTSYS)
		return (EINTR);
	if (r < 0 && r != -ETIME && first_time(cmd, r))	/* each way of failing once: repeats must not hide a new one */
		printf("AnathemaRadeon: gate: ioctl %#x failed: %ld\n", cmd, r);
	return (r < 0 ? (int)-r : 0);
}

static struct amdgpu_bo *
bo_at(struct client *c, uint64_t offset, uint64_t size)
{
	struct drm_vma_offset_manager *mgr = c->ddev->vma_offset_manager;
	struct drm_gem_object *obj = NULL;
	struct drm_vma_offset_node *node;

	drm_vma_offset_lock_lookup(mgr);
	node = drm_vma_offset_exact_lookup_locked(mgr, offset >> PAGE_SHIFT, size >> PAGE_SHIFT);
	if (node != NULL) {
		obj = container_of(node, struct drm_gem_object, vma_node);
		if (!kref_get_unless_zero(&obj->refcount))
			obj = NULL;
	}
	drm_vma_offset_unlock_lookup(mgr);
	if (obj == NULL)
		return (NULL);
	if (!drm_vma_node_is_allowed(&obj->vma_node, c->filp.private_data)) {
		drm_gem_object_put(obj);
		return (NULL);
	}
	return (gem_to_amdgpu_bo(obj));
}

/* The buffer whose size bytes from va on the program of this connection sees in one piece, in any of its connections (the Vulkan
 * driver has one of its own) and in no other program's. Takes a reference, which keeps the memory, not its place. System programs
 * only. Returns a positive errno. */
int xkpi_gate_buffer(void *cookie, uint64_t va, uint64_t size, struct amdgpu_bo **out, uint64_t *off);
int
xkpi_gate_buffer(void *cookie, uint64_t va, uint64_t size, struct amdgpu_bo **out, uint64_t *off)
{
	struct client *c = cookie, *o;
	int r = ENOENT;

	if (!c->system)
		return (EPERM);
	if (size == 0 || va + size < va)
		return (EINVAL);
	mutex_lock(&clients_lock);
	list_for_each_entry(o, &clients, all) {
		struct amdgpu_vm *vm = &((struct amdgpu_fpriv *)((struct drm_file *)o->filp.private_data)->driver_priv)->vm;
		struct amdgpu_bo_va_mapping *m;

		if (o->pid != c->pid || !o->system)
			continue;
		if (amdgpu_bo_reserve(vm->root.bo, true) != 0)
			continue;
		m = amdgpu_vm_bo_lookup_mapping(vm, va / AMDGPU_GPU_PAGE_SIZE);
		if (m != NULL && m->bo_va != NULL && m->bo_va->base.bo != NULL && (va + size - 1) / AMDGPU_GPU_PAGE_SIZE <= m->last) {
			struct amdgpu_bo *bo = m->bo_va->base.bo;
			const uint64_t at = m->offset + va - m->start * AMDGPU_GPU_PAGE_SIZE;

			if (at <= amdgpu_bo_size(bo) && size <= amdgpu_bo_size(bo) - at) {
				drm_gem_object_get(&bo->tbo.base);
				*out = bo;
				*off = at;
				r = 0;
			}
		}
		amdgpu_bo_unreserve(vm->root.bo);
		if (r == 0)
			break;
	}
	mutex_unlock(&clients_lock);
	return (r);
}

/* pins bo in system memory and names the allocation its pages are. Never the carve-out: a program could keep a mapping of its own of
 * that for good (xb.h, xb_user_map), and the next buffer there is somebody else's. On an APU both are the same memory chips, and a
 * buffer that lies in the carve-out moves. The bo is reserved. Returns a negative errno. */
static int
pin_pages(struct amdgpu_bo *bo, size_t n, void **handle)
{
	size_t have = 0;
	long w;
	int r;

	if (!(bo->preferred_domains & (AMDGPU_GEM_DOMAIN_VRAM | AMDGPU_GEM_DOMAIN_GTT | AMDGPU_GEM_DOMAIN_CPU)))
		return (-EINVAL);	/* doorbells, GDS etc. are not mapped */
	r = amdgpu_bo_pin(bo, AMDGPU_GEM_DOMAIN_GTT);
	if (r != 0)
		return (r);
	/* a move the pin started must be over before the CPU looks */
	w = dma_resv_wait_timeout(bo->tbo.base.resv, DMA_RESV_USAGE_KERNEL, false, 10 * HZ);
	r = w < 0 ? (int)w : w == 0 ? -EBUSY : 0;
	*handle = NULL;
	if (r == 0 && bo->tbo.resource->mem_type == TTM_PL_TT && bo->tbo.ttm != NULL && bo->tbo.ttm->pages != NULL)
		*handle = xkpi_buffer_handle(bo->tbo.ttm->pages[0], &have);
	if (r == 0 && (*handle == NULL || have < n))
		r = -EINVAL;
	if (r != 0)
		amdgpu_bo_unpin(bo);
	return (r);
}

/* task: the caller's task_t, for the bridge. Returns a positive errno. */
int xkpi_gate_mmap(void *cookie, void *task, uint64_t offset, uint64_t size, uint64_t fixed, uint64_t *addr);
int
xkpi_gate_mmap(void *cookie, void *task, uint64_t offset, uint64_t size, uint64_t fixed, uint64_t *addr)
{
	struct client *c = cookie;
	struct amdgpu_bo *bo;
	struct umap *m;
	void *handle = NULL;
	size_t n = size >> PAGE_SHIFT;
	const char *what = "allocating";	/* for the log, when it fails */
	struct xkpi_app_call call;
	int r;

	if (size == 0 || ((offset | size | fixed) & (PAGE_SIZE - 1)) != 0) {	/* linuxkpi's PAGE_MASK is Linux's, the inverse */
		if (first_time(1, 0))	/* no command has these small numbers */
			printf("AnathemaRadeon: gate: mmap: bad request: %#llx bytes at %#llx, address %#llx\n",
			    (unsigned long long)size, (unsigned long long)offset, (unsigned long long)fixed);
		return (EINVAL);
	}
	bo = bo_at(c, offset, size);
	if (bo == NULL) {
		if (first_time(2, 0))
			printf("AnathemaRadeon: gate: mmap: no buffer of %#llx bytes at %#llx\n", (unsigned long long)size,
			    (unsigned long long)offset);
		return (EINVAL);
	}
	if (size > bo->tbo.base.size || (bo->flags & AMDGPU_GEM_CREATE_NO_CPU_ACCESS) || amdgpu_ttm_tt_get_usermm(bo->tbo.ttm)) {
		if (first_time(3, 0))
			printf("AnathemaRadeon: gate: mmap: buffer of %#llx bytes (flags %#llx) is not for the processor\n",
			    (unsigned long long)bo->tbo.base.size, (unsigned long long)bo->flags);
		drm_gem_object_put(&bo->tbo.base);
		return (EPERM);
	}
	r = xkpi_app_pay(c->app, XKPI_UMAP_BYTES);
	if (r != 0) {
		drm_gem_object_put(&bo->tbo.base);
		return (-r);
	}
	m = kzalloc(sizeof(*m), GFP_KERNEL);
	if (m == NULL) {
		r = -ENOMEM;
		goto out;
	}
	what = "reserving";
	r = amdgpu_bo_reserve(bo, true);
	if (r != 0)
		goto out;
	what = "pinning";
	xkpi_app_enter(&call, c->app);
	r = pin_pages(bo, n, &handle);
	xkpi_app_leave(&call);
	amdgpu_bo_unreserve(bo);
	if (r != 0)
		goto out;
	what = "mapping into the program";
	m->bo = bo;
	m->handle = xb_user_map(task, handle, size, fixed, &m->addr);
	if (m->handle == NULL) {
		if (amdgpu_bo_reserve(bo, true) == 0) {
			amdgpu_bo_unpin(bo);
			amdgpu_bo_unreserve(bo);
		}
		r = -ENOMEM;
		goto out;
	}
	mutex_lock(&c->lock);
	list_add(&m->link, &c->maps);
	mutex_unlock(&c->lock);
	*addr = m->addr;
	{
		static int logged;

		if (logged++ < 4)
			printf("AnathemaRadeon: gate: mmap: %zu pages mapped\n", n);
	}
	return (0);
out:
	if (first_time(4 + (unsigned char)what[0], r))
		printf("AnathemaRadeon: gate: mmap: %s failed: %d (%zu pages, domains %#x of %#x)\n", what, r, n,
		    bo->preferred_domains, bo->allowed_domains);
	xkpi_app_pay(c->app, -XKPI_UMAP_BYTES);
	kfree(m);
	drm_gem_object_put(&bo->tbo.base);
	return (r < 0 ? -r : r);
}

int xkpi_gate_munmap(void *cookie, uint64_t addr);
int
xkpi_gate_munmap(void *cookie, uint64_t addr)
{
	struct client *c = cookie;
	struct umap *m, *found = NULL;

	mutex_lock(&c->lock);
	list_for_each_entry(m, &c->maps, link)
		if (m->addr == addr) {
			found = m;
			list_del(&m->link);
			break;
		}
	mutex_unlock(&c->lock);
	if (found == NULL)
		return (EINVAL);
	umap_drop(c, found);
	return (0);
}
