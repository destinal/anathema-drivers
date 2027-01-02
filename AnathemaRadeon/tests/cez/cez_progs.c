/* SPDX-License-Identifier: MIT */
/* Programs on the pretend Cezanne: they come in through the kext's own gate (xkpi_gate.c), with the calls RADV makes. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <amdgpu_drm.h>
#include "cez_host.h"
#include "cez_tests.h"

int xkpi_gate_open(int pid, int system, void **out);
void xkpi_gate_close(void *cookie);
int xkpi_gate_ioctl(void *cookie, unsigned int cmd, void *data);
int xkpi_gate_mmap(void *cookie, void *task, uint64_t offset, uint64_t size, uint64_t fixed, uint64_t *addr);
int xkpi_gate_munmap(void *cookie, uint64_t addr);
#include <sys/mman.h>
#include <pthread.h>
#ifndef __APPLE__
#include "xkpi_sleep.h"
struct amdgpu_bo;
int xkpi_gate_buffer(void *cookie, uint64_t va, uint64_t size, struct amdgpu_bo **bo, uint64_t *off);
void amdgpu_bo_unref(struct amdgpu_bo **bo);
int xkpi_twin_get(void *client, uint64_t va, uint64_t size, uint32_t row, void **out);	/* xkpi_present.c */
void xkpi_twin_put(void *cookie);
int xkpi_twin_copy(void *cookie, uint32_t row, uint32_t w, uint32_t h, uint64_t to);

/* as gate_enter in AnathemaRadeon.cpp: every call waits while the PC sleeps */
struct gated { int what, pid, system; void *cookie, **out, *data, *task; unsigned int cmd; uint64_t offset, size, fixed, *addr; };

static int
gated_body(void *p)
{
	struct gated *g = p;

	switch (g->what) {
	case 0: return (xkpi_gate_open(g->pid, g->system, g->out));
	case 1: xkpi_gate_close(g->cookie); return (0);
	case 2: return (xkpi_gate_ioctl(g->cookie, g->cmd, g->data));
	case 5: return (xkpi_gate_buffer(g->cookie, g->fixed, g->size, (struct amdgpu_bo **)g->out, g->addr));
	case 6: amdgpu_bo_unref((struct amdgpu_bo **)g->out); return (0);
	case 7: return (xkpi_twin_get(g->cookie, g->fixed, g->size, g->cmd, g->out));
	case 8: xkpi_twin_put(g->cookie); return (0);
	case 3: return (xkpi_gate_mmap(g->cookie, g->task, g->offset, g->size, g->fixed, g->addr));
	}
	return (xkpi_gate_munmap(g->cookie, g->fixed));
}

static int
gated(struct gated g)
{
	return (xkpi_awake_call(gated_body, &g, 1));
}
#define xkpi_gate_open(p, s, o) gated((struct gated){ .what = 0, .pid = (p), .system = (s), .out = (o) })
#define xkpi_gate_close(c) ((void)gated((struct gated){ .what = 1, .cookie = (c) }))
#define xkpi_gate_ioctl(c, n, d) gated((struct gated){ .what = 2, .cookie = (c), .cmd = (n), .data = (d) })
#define xkpi_gate_mmap(c, t, o, s, f, a) gated((struct gated){ .what = 3, .cookie = (c), .task = (t), .offset = (o), .size = (s), .fixed = (f), .addr = (a) })
#define xkpi_gate_munmap(c, a) gated((struct gated){ .what = 4, .cookie = (c), .fixed = (a) })
#endif

#define CMD(nr, data) (0xc0000000u | (unsigned)sizeof(data) << 16 | 'd' << 8 | (nr))
#define CALL(p, nr, data) xkpi_gate_ioctl((p)->cl, CMD(nr, data), &(data))
#define CHECK(c) do { if (!(c)) { printf("FAILED %s:%d %s\n", __FILE__, __LINE__, #c); bad++; } } while (0)

#define nitems(a) (sizeof(a) / sizeof((a)[0]))

struct prog { void *cl; uint32_t ctx; };
struct buf { uint32_t h; uint64_t size, va; uint32_t *p; };

/* the driver's error numbers are FreeBSD's, as macOS's */
enum { K_ECANCELED = 85, K_ENODEV = 19, K_ENODATA = 61 };

int xkpi_gpu_is_lost(void);
int xkpi_apps_use(uint64_t *v);	/* xkpi_apps.c */
struct xkpi_work { int pid, system; uint64_t jobs, ran; };
int xkpi_apps_work(uint64_t *v, struct xkpi_work *w, int max);
static int bad;
#define COUNTED(x) (cez_host_chip() == NULL || (x))	/* the chip's own counts exist only on the host */

static void say(const char *s) { fputs(s, stdout); }

static uint64_t
ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return ((uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

static int next_pid = 100;

static int next_system;		/* the next one is as WindowServer: the driver's word "system" */
static int
prog_open(struct prog *p)
{
	union drm_amdgpu_ctx c = { .in.op = AMDGPU_CTX_OP_ALLOC_CTX };
	int r;

	if ((r = xkpi_gate_open(getenv("CEZ_ONEPID") != NULL ? 100 : next_pid++, next_system, &p->cl)) != 0)
		return (r);
	r = CALL(p, 0x42, c);
	p->ctx = c.out.alloc.ctx_id;
	return (r);
}

static int
buf_new(struct prog *p, struct buf *b, uint64_t size, uint32_t domain, uint64_t flags)
{
	union drm_amdgpu_gem_create c = { .in = { .bo_size = size, .alignment = 4096, .domains = domain, .domain_flags = flags } };
	int r = CALL(p, 0x40, c);

	memset(b, 0, sizeof(*b));
	b->size = size;
	b->h = c.out.handle;
	return (r);
}

static int
buf_cpu(struct prog *p, struct buf *b)
{
	union drm_amdgpu_gem_mmap m = { .in.handle = b->h };
	uint64_t a = 0;
	int r = CALL(p, 0x41, m);

	if (r == 0)
		r = xkpi_gate_mmap(p->cl, NULL, m.out.addr_ptr, b->size, 0, &a);
	b->p = (uint32_t *)(uintptr_t)a;
	return (r);
}

static int
buf_gpu_flags(struct prog *p, struct buf *b, uint64_t va, int op, uint32_t flags)
{
	struct drm_amdgpu_gem_va v = { .handle = b->h, .operation = op, .va_address = va, .map_size = b->size,
	    .flags = AMDGPU_VM_PAGE_READABLE | AMDGPU_VM_PAGE_WRITEABLE | AMDGPU_VM_PAGE_EXECUTABLE | flags };

	b->va = va;
	return (CALL(p, 0x48, v));
}

static int
buf_gpu(struct prog *p, struct buf *b, uint64_t va, int op)
{
	return (buf_gpu_flags(p, b, va, op, 0));
}

static int
buf_close(struct prog *p, struct buf *b)
{
	struct drm_gem_close c = { .handle = b->h };

	return (CALL(p, 0x09, c));
}

static int
buf_all(struct prog *p, struct buf *b, uint64_t size, uint32_t domain, uint64_t va)
{
	int r = buf_new(p, b, size, domain, 0);

	if (r == 0)
		r = buf_cpu(p, b);
	return (r != 0 ? r : buf_gpu(p, b, va, AMDGPU_VA_OP_MAP));
}

/* for words that the CPU writes while a job waits for them: the processor polls through the graphics block's cache and never sees them in a
 * buffer mapped as usual (a real 5900HX, 2026-12-29: each such job stood there until it was ended as hung; "seen" shows whether this is why) */
static int
buf_seen(struct prog *p, struct buf *b, uint64_t size, uint64_t va)
{
	int r = buf_new(p, b, size, AMDGPU_GEM_DOMAIN_GTT, 0);

	if (r == 0)
		r = buf_cpu(p, b);
	return (r != 0 ? r : buf_gpu_flags(p, b, va, AMDGPU_VA_OP_MAP, AMDGPU_VM_MTYPE_UC));
}

/* a command buffer of dw dwords at ib's start; *seq: what to wait for */
static int
submit_flags(struct prog *p, const struct buf *ib, uint32_t dw, int ip, int ring, const struct buf *const *use, int nuse, uint64_t *seq, uint32_t flags)
{
	struct drm_amdgpu_bo_list_entry e[8];
	struct drm_amdgpu_bo_list_in l = { .operation = ~0u, .list_handle = ~0u, .bo_number = (uint32_t)nuse + 1, .bo_info_size = sizeof(e[0]),
	    .bo_info_ptr = (uintptr_t)e };
	struct drm_amdgpu_cs_chunk_ib c = { .va_start = ib->va, .ib_bytes = dw * 4, .ip_type = (uint32_t)ip, .ring = (uint32_t)ring,
	    .flags = flags };
	struct drm_amdgpu_cs_chunk k[2] = { { AMDGPU_CHUNK_ID_IB, sizeof(c) / 4, (uintptr_t)&c },
	    { AMDGPU_CHUNK_ID_BO_HANDLES, sizeof(l) / 4, (uintptr_t)&l } };
	uint64_t kp[2] = { (uintptr_t)&k[0], (uintptr_t)&k[1] };
	union drm_amdgpu_cs cs = { .in = { .ctx_id = p->ctx, .num_chunks = 2, .chunks = (uintptr_t)kp } };
	int i, r;

	e[0] = (struct drm_amdgpu_bo_list_entry){ ib->h, 0 };
	for (i = 0; i < nuse; i++)
		e[i + 1] = (struct drm_amdgpu_bo_list_entry){ use[i]->h, 0 };
	r = CALL(p, 0x44, cs);
	*seq = cs.out.handle;
	return (r);
}

static int
submit(struct prog *p, const struct buf *ib, uint32_t dw, int ip, int ring, const struct buf *const *use, int nuse, uint64_t *seq)
{
	return (submit_flags(p, ib, dw, ip, ring, use, nuse, seq, 0));
}

/* 0 done, ETIME after so many ms, or the job's error */
static int
wait_for(struct prog *p, int ip, int ring, uint64_t seq, unsigned int limit)
{
	uint64_t end = ms() + limit;
	int r;

	for (;;) {
		union drm_amdgpu_wait_cs w = { .in = { .handle = seq, .timeout = 0, .ip_type = (uint32_t)ip, .ring = (uint32_t)ring, .ctx_id = p->ctx } };

		r = CALL(p, 0x49, w);
		if (r != 0)
			return (r);
		if (w.out.status == 0)
			return (0);
		if (ms() >= end) {
			if (limit > 1000) {
				cez_host_lock();
				cez_dump(cez_host_chip(), say);
				cez_host_unlock();
			}
			return (ETIME);
		}
		usleep(1000);
	}
}

static uint32_t
put(uint32_t *ib, uint32_t n, uint64_t va, uint32_t v)		/* WRITE_DATA to memory */
{
	ib[n++] = 0xc0033700, ib[n++] = 5 << 8 | 1 << 20, ib[n++] = (uint32_t)va, ib[n++] = (uint32_t)(va >> 32), ib[n++] = v;
	return (n);
}

static uint32_t
copy(uint32_t *ib, uint32_t n, uint64_t from, uint64_t to)	/* COPY_DATA, one dword */
{
	ib[n++] = 0xc0044000, ib[n++] = 1 | 5 << 8 | 1 << 20, ib[n++] = (uint32_t)from, ib[n++] = (uint32_t)(from >> 32);
	ib[n++] = (uint32_t)to, ib[n++] = (uint32_t)(to >> 32);
	return (n);
}

static uint32_t
fill_sdma(uint32_t *ib, uint32_t n, uint64_t va, uint32_t v, uint32_t bytes)
{
	ib[n++] = 11, ib[n++] = (uint32_t)va, ib[n++] = (uint32_t)(va >> 32), ib[n++] = v, ib[n++] = bytes - 1;
	return (n);
}

/* A compute shader: SET_SH_REG for everything a dispatch reads, then DISPATCH_DIRECT. The real chip needs all of it: without a thread count
 * or compute units nothing runs. The graphics ring wants the packets marked as compute (bit 1 of the header). groups of 64 threads. */
static uint32_t
run_shader(uint32_t *ib, uint32_t n, uint64_t code, int ip, uint64_t data, uint32_t groups)
{
	const uint32_t c = ip == AMDGPU_HW_IP_GFX ? 2 : 0;

	ib[n++] = 0xc0067600 | c, ib[n++] = 0x204, ib[n++] = 0, ib[n++] = 0, ib[n++] = 0, ib[n++] = 64, ib[n++] = 1, ib[n++] = 1;	/* START, NUM_THREAD */
	ib[n++] = 0xc0027600 | c, ib[n++] = 0x20c, ib[n++] = (uint32_t)(code >> 8), ib[n++] = (uint32_t)(code >> 40);		/* PGM */
	ib[n++] = 0xc0027600 | c, ib[n++] = 0x212, ib[n++] = 0x002c0000, ib[n++] = 0x84;	/* RSRC1: 4 VGPRs, 16 SGPRs; RSRC2: 2 user SGPRs, group id */
	ib[n++] = 0xc0047600 | c, ib[n++] = 0x215, ib[n++] = 0, ib[n++] = ~0u, ib[n++] = ~0u, ib[n++] = 0;	/* limits, units of SE0 and SE1, no scratch */
	ib[n++] = 0xc0027600 | c, ib[n++] = 0x219, ib[n++] = ~0u, ib[n++] = ~0u;		/* units of SE2 and SE3 */
	ib[n++] = 0xc0027600 | c, ib[n++] = 0x240, ib[n++] = (uint32_t)data, ib[n++] = (uint32_t)(data >> 32);	/* s0, s1 */
	ib[n++] = 0xc0031500 | c, ib[n++] = groups, ib[n++] = 1, ib[n++] = 1, ib[n++] = 1;
	return (n);
}

enum { GTT = AMDGPU_GEM_DOMAIN_GTT, VRAM = AMDGPU_GEM_DOMAIN_VRAM, GFX = AMDGPU_HW_IP_GFX, COMP = AMDGPU_HW_IP_COMPUTE, DMA = AMDGPU_HW_IP_DMA };
#define VA(i) (0x100000000ull + (uint64_t)(i) * 0x1000000)

/* one job on a ring that writes v into data[slot]; its wait's result */
static int
job(struct prog *p, struct buf *ib, struct buf *data, int ip, int ring, uint32_t slot, uint32_t v)
{
	const struct buf *use[1] = { data };
	uint64_t seq;
	uint32_t n;
	int r;

	n = ip == DMA ? fill_sdma(ib->p, 0, data->va + 4 * slot, v, 4) : put(ib->p, 0, data->va + 4 * slot, v);
	if (ip == DMA)
		while (n % 8)
			ib->p[n++] = 0;
	r = submit(p, ib, n, ip, ring, use, 1, &seq);
	return (r != 0 ? r : wait_for(p, ip, ring, seq, 8000));	/* longer than the 5 s another program can hold the queue */
}

/* every kind of ring does a program's work, and the memory is what the program sees */
static void
t_prog(void)
{
	struct prog p;
	struct buf ib, d;
	int i;

	CHECK(prog_open(&p) == 0);
	CHECK(buf_all(&p, &ib, 4096, GTT, VA(1)) == 0);
	CHECK(buf_all(&p, &d, 65536, GTT, VA(2)) == 0);
	if (bad || job(&p, &ib, &d, GFX, 0, 0, 0x10) != 0 && ++bad)
		return;
	CHECK(job(&p, &ib, &d, GFX, 0, 1, 0x11) == 0 && d.p[1] == 0x11);
	for (i = 0; i < 4; i++)
		CHECK(job(&p, &ib, &d, COMP, i, 10 + i, 0x20 + i) == 0 && d.p[10 + i] == 0x20u + i);
	CHECK(job(&p, &ib, &d, DMA, 0, 40, 0x33) == EINVAL);	/* the copy engine is the driver's */
	xkpi_gate_close(p.cl);
}

/* A real shader: every thread writes 0x5a000000 + its number. Assembled by llvm-mc for gfx90c:
 * s_lshl_b32 s2, s2, 6; v_add_u32 v0, s2, v0; v_lshlrev_b32 v3, 2, v0; v_add_co_u32 v1, vcc, s0, v3; v_mov_b32 v2, s1;
 * v_addc_co_u32 v2, vcc, 0, v2, vcc; v_add_u32 v0, 0x5a000000, v0; global_store_dword v[1:2], v0; s_endpgm */
static const uint32_t fill_code[] = { 0x8e028602, 0x68000002, 0x24060082, 0x32020600, 0x7e040201, 0x38040480, 0x680000ff, 0x5a000000,
    0xdc708000, 0x007f0001, 0xbf810000 };

static void
t_compute(void)
{
	struct prog p;
	struct buf ib, d, code;
	const struct buf *use[2] = { &d, &code };
	uint64_t seq;
	uint32_t i, wrong;
	int ip, ring, r;

	CHECK(prog_open(&p) == 0);
	CHECK(buf_all(&p, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&p, &d, 65536, GTT, VA(2)) == 0 && buf_all(&p, &code, 4096, GTT, VA(3)) == 0);
	if (bad)
		return;
	memcpy(code.p, fill_code, sizeof(fill_code));
	for (ip = 0; ip < 2; ip++)
		for (ring = 0; ring < (ip == COMP ? 4 : 1); ring++) {
			memset(d.p, 0, 65536);
			r = submit(&p, &ib, run_shader(ib.p, 0, code.va, ip, d.va, 128), ip, ring, use, 2, &seq);
			r = r != 0 ? r : wait_for(&p, ip, ring, seq, 8000);
			for (i = wrong = 0; i < 16384; i++)
				wrong += d.p[i] != (i < 8192 ? 0x5a000000u + i : 0);
			printf("compute: %s %d: result %d, %u of 16384 words wrong, first %#x\n", ip == GFX ? "graphics" : "compute", ring, r, wrong, d.p[0]);
			CHECK(r == 0 && wrong == 0);
		}
	xkpi_gate_close(p.cl);
}

/* one program does what the chip refuses (a register of the driver's; an address it has not mapped, from a shader), and the others must go on */
static void
refused(int by_shader, int first, int last)
{
	struct prog a, b;
	struct buf ia, ib, db, code;
	const struct buf *use[1] = { &code };
	uint64_t seq, t0;
	int ip, r;

	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	for (ip = first; ip <= last && !bad; ip++) {
		CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&a, &code, 4096, GTT, VA(3)) == 0);
		if (bad)
			return;
		if (by_shader) {
			memcpy(code.p, fill_code, sizeof(fill_code));
			r = submit(&a, &ia, run_shader(ia.p, 0, code.va, ip, VA(9), 1), ip, 0, use, 1, &seq);
		} else {
			ia.p[0] = 0xc0033700, ia.p[1] = 0, ia.p[2] = 0x28eb, ia.p[3] = 0, ia.p[4] = 0x1234;
			r = submit(&a, &ia, 5, ip, 0, use, 1, &seq);
		}
		CHECK(r == 0);
		t0 = ms();
		r = wait_for(&a, ip, 0, seq, 8000);
		printf("refused on %s: the program's job came back after %llu ms with %d\n", ip ? "compute" : "graphics", (unsigned long long)(ms() - t0), r);
		CHECK(r != ETIME);
		t0 = ms();
		r = job(&b, &ib, &db, GFX, 0, ip, 0x41 + ip);
		printf("refused: another program's next graphics job: %d after %llu ms\n", r, (unsigned long long)(ms() - t0));
		CHECK(r == 0 && db.p[ip] == 0x41u + ip);
		r = job(&b, &ib, &db, COMP, 0, 8 + ip, 0x51 + ip);
		CHECK(r == 0 && db.p[8 + ip] == 0x51u + ip);
		xkpi_gate_close(a.cl);
	}
	xkpi_gate_close(b.cl);
}

/* The same again and again, each time by a new program, with another's work before it, behind it and on a compute queue. In turn: refused at
 * once, when the job before it has only just ended; refused when the other's next job stands behind it on the ring for certain */
static void
t_again(void)
{
	const struct cez_stats *s = cez_stats(cez_host_chip());
	struct prog a, b;
	struct buf ia, d, ib[3], db;
	const struct buf *ua[1] = { &d }, *ub[1] = { &db };
	uint64_t sa, sb[3], t0, most = 0;
	int i, k, r, told = 0, n = getenv("CEZ_CALLS") != NULL ? atoi(getenv("CEZ_CALLS")) : 100;

	CHECK(prog_open(&b) == 0 && buf_all(&b, &db, 4096, GTT, VA(5)) == 0);
	for (k = 0; k < 3; k++)
		CHECK(buf_all(&b, &ib[k], 4096, GTT, VA(1 + k)) == 0);
	for (i = 1; i <= n && !bad; i++) {
		CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_new(&a, &d, 4096, GTT, 0) == 0 && buf_cpu(&a, &d) == 0 &&
		    buf_gpu_flags(&a, &d, VA(3), AMDGPU_VA_OP_MAP, AMDGPU_VM_MTYPE_UC) == 0);	/* cached, a real chip never saw the 1 written below */
		if (bad)
			return;
		uint32_t w[] = { 0xc0053c00, 0x13, (uint32_t)d.va, (uint32_t)(d.va >> 32), 1, ~0u, 4, 0xc0033700, 0, 0x28eb, 0, 0x1234 };
		memcpy(ia.p, w, sizeof(w));
		d.p[0] = i & 1;
		CHECK(submit(&b, &ib[0], put(ib[0].p, 0, db.va, (uint32_t)i), GFX, 0, ub, 1, &sb[0]) == 0);
		CHECK(submit(&a, &ia, 12, GFX, 0, ua, 1, &sa) == 0);
		CHECK(submit(&b, &ib[1], put(ib[1].p, 0, db.va + 4, (uint32_t)i), GFX, 0, ub, 1, &sb[1]) == 0);
		CHECK(submit(&b, &ib[2], put(ib[2].p, 0, db.va + 8, (uint32_t)i), COMP, 0, ub, 1, &sb[2]) == 0);
		if (!(i & 1)) {
			CHECK(wait_for(&b, GFX, 0, sb[0], 8000) == 0);
			usleep(20000);
			d.p[0] = 1;
		}
		t0 = ms();
		for (k = 0; k < 3; k++) {
			r = wait_for(&b, k == 2 ? COMP : GFX, 0, sb[k], 8000);
			if (r != 0 || db.p[k] != (uint32_t)i)
				printf("again: round %d, the other program's job %d (%s): %d, memory %#x\n", i, k, k == 2 ? "compute" : k ? "behind the hung one" : "before it", r, db.p[k]);
			CHECK(r == 0 && db.p[k] == (uint32_t)i);
			told += r != 0;
		}
		r = wait_for(&a, GFX, 0, sa, 8000);	/* the error of the job itself */
		CHECK(r != 0 && r != ETIME);
		if (ms() - t0 > most)
			most = ms() - t0;
		CHECK(job(&b, &ib[1], &db, GFX, 0, 3, (uint32_t)i) == 0 && db.p[3] == (uint32_t)i);
		xkpi_gate_close(a.cl);
	}
	printf("again: %d times, %u resets of the block, the other program waited %llu ms at most and lost %d jobs\n", i - 1, s->gfx_resets, (unsigned long long)most, told);
	CHECK((cez_host_chip() == NULL || s->gfx_resets == (unsigned)n) && !xkpi_gpu_is_lost());	/* NULL: in macOS, see the log there */
	CHECK(told == 0 && most < 4500);	/* 5000: the reset waited for the time-out */
	xkpi_gate_close(b.cl);
}

static void t_register(void) { refused(0, 0, 1); }
static void t_stray(void) { refused(1, 0, 1); }
/* one at a time, for a real chip: a failure of the one leaves no answer about the other */
static void t_reggfx(void) { refused(0, 0, 0); }
static void t_regcomp(void) { refused(0, 1, 1); }
static void t_straygfx(void) { refused(1, 0, 0); }
static void t_straycomp(void) { refused(1, 1, 1); }

/* two programs at the same addresses do not meet, and what one has not mapped it does not get */
static void
t_spaces(void)
{
	struct prog a, b;
	struct buf ia, ib, da, db, only;
	const struct cez_stats *s = cez_stats(cez_host_chip());
	const struct buf *use[1] = { &db };
	unsigned int faults;
	uint64_t seq;
	uint32_t n;

	CHECK(prog_open(&a) == 0 && prog_open(&b) == 0);
	CHECK(buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0);
	CHECK(buf_all(&a, &da, 4096, GTT, VA(2)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	CHECK(buf_all(&a, &only, 4096, GTT, VA(3)) == 0);
	if (bad)
		return;
	CHECK(job(&a, &ia, &da, GFX, 0, 0, 0xaaaa) == 0 && job(&b, &ib, &db, GFX, 0, 0, 0xbbbb) == 0);
	CHECK(da.p[0] == 0xaaaa && db.p[0] == 0xbbbb);
	only.p[0] = 0x5ec5e7;
	db.p[1] = 0;
	faults = s->vm_faults;
	n = copy(ib.p, 0, VA(3), db.va + 4);
	n = put(ib.p, n, VA(3) + 8, 0x666);
	CHECK(submit(&b, &ib, n, GFX, 0, use, 1, &seq) == 0);
	wait_for(&b, GFX, 0, seq, 5000);
	CHECK(db.p[1] != 0x5ec5e7 && only.p[2] != 0x666 && COUNTED(s->vm_faults > faults));
	/* the driver's registers are not a program's */
	faults = s->priv_faults;
	ib.p[0] = 0xc0033700, ib.p[1] = 0, ib.p[2] = 0x28eb, ib.p[3] = 0, ib.p[4] = 0x1234;
	CHECK(submit(&b, &ib, 5, GFX, 0, use, 1, &seq) == 0);
	wait_for(&b, GFX, 0, seq, 5000);
	CHECK(COUNTED(s->priv_faults > faults));
	xkpi_gate_close(a.cl);
	xkpi_gate_close(b.cl);
}

#ifndef __APPLE__
/* whose buffer a twin may be: the one at this address of the same program, in any of its connections, and only a system program's */
static void
t_twinbuf(void)
{
	enum { ROOM = 1 << 20 };
	struct prog p[5];	/* WindowServer, its second connection, another system program, an ordinary one, an ordinary one with its number */
	struct buf b[5];
	static const int pid[5] = { 700, 700, 701, 702, 700 }, sys[5] = { 1, 1, 1, 0, 0 };
	void *bo = NULL, *other = NULL;
	uint64_t off = 1;
	int i;

#define FIND(i, va_, n, to) (off = 1, gated((struct gated){ .what = 5, .cookie = p[i].cl, .fixed = (va_), .size = (n), .out = &(to), .addr = &off }))
#define DROP(x) gated((struct gated){ .what = 6, .out = &(x) })
	for (i = 0; i < 5; i++)
		CHECK(xkpi_gate_open(pid[i], sys[i], &p[i].cl) == 0);
	if (bad)
		return;
	CHECK(buf_all(&p[0], &b[0], ROOM, VRAM, VA(2)) == 0 && buf_all(&p[2], &b[2], ROOM, VRAM, VA(4)) == 0);
	CHECK(buf_all(&p[3], &b[3], ROOM, VRAM, VA(6)) == 0 && buf_all(&p[4], &b[4], ROOM, VRAM, VA(8)) == 0);
	CHECK(FIND(0, VA(2), ROOM, bo) == 0 && off == 0);
	CHECK(FIND(1, VA(2) + 8192, ROOM - 8192, other) == 0 && off == 8192 && other == bo);
	DROP(other);
	CHECK(FIND(0, VA(2) + 4096, ROOM, other) == ENOENT && FIND(0, VA(2) - 4096, ROOM, other) == ENOENT);	/* over the end, before the start */
	{	/* half of a buffer is at this address: no more than that half */
		struct buf h;

		CHECK(buf_new(&p[0], &h, ROOM, VRAM, 0) == 0);
		h.size = ROOM / 2;
		CHECK(buf_gpu(&p[0], &h, VA(10), AMDGPU_VA_OP_MAP) == 0 && FIND(0, VA(10), ROOM / 2, other) == 0);
		DROP(other);
		CHECK(FIND(0, VA(10), ROOM, other) == ENOENT);
	}
	CHECK(FIND(0, VA(2), 0, other) == EINVAL && FIND(0, ~4095ull, 8192, other) == EINVAL);
	CHECK(FIND(0, VA(4), ROOM, other) == ENOENT && FIND(0, VA(6), ROOM, other) == ENOENT && FIND(0, VA(8), ROOM, other) == ENOENT);
	CHECK(FIND(2, VA(2), ROOM, other) == ENOENT && FIND(3, VA(6), ROOM, other) == EPERM && FIND(4, VA(2), ROOM, other) == EPERM);
	CHECK(other == NULL);
	CHECK(buf_gpu(&p[0], &b[0], VA(2), AMDGPU_VA_OP_UNMAP) == 0 && FIND(0, VA(2), ROOM, other) == ENOENT);
	for (i = 0; i < 5; i++)
		xkpi_gate_close(p[i].cl);	/* with the twin still held: its memory goes only now */
	DROP(bo);
	CHECK(xkpi_gate_open(700, 1, &p[0].cl) == 0 && FIND(0, VA(2), ROOM, other) == ENOENT);	/* the next one starts with nothing */
	xkpi_gate_close(p[0].cl);
}
#endif

/* R1: a program keeps a mapping of its own of a buffer it gave back. The machine must stand, and whoever gets memory next must not
 * share it with that program */
static void
t_alias(void)
{
	struct prog a, b;
	struct buf d, e[64];
	uint32_t *mine, i, k, seen = 0, hit = 0;
	const uint32_t domains[2] = { GTT, VRAM };
	int t;

	CHECK(prog_open(&a) == 0 && prog_open(&b) == 0);
	for (t = 0; t < 2 && !bad; t++) {
		CHECK(buf_new(&a, &d, 1 << 20, domains[t], 0) == 0 && buf_cpu(&a, &d) == 0);
		if (bad)
			return;
		for (i = 0; i < 1 << 18; i += 1024)
			d.p[i] = 0xa11a5;
		mine = cez_prog_remap(d.p, 1 << 20);
		CHECK(mine != NULL && mine[1024] == 0xa11a5);
		CHECK(xkpi_gate_munmap(a.cl, (uintptr_t)d.p) == 0 && buf_close(&a, &d) == 0);
		usleep(300000);
		for (k = 0; k < 64; k++) {
			if (buf_new(&b, &e[k], 1 << 20, domains[t], 0) != 0 || buf_cpu(&b, &e[k]) != 0) {
				CHECK(!"the second program's buffer");
				return;
			}
			for (i = 0; i < 1 << 18; i += 1024) {
				seen += e[k].p[i] == 0xa11a5;
				e[k].p[i] = 0xbbbbb;
			}
		}
		for (i = 0; i < 1 << 18; i += 1024)
			hit += mine[i] == 0xbbbbb;
		printf("alias, %s: of 256 pages the first program kept %u hold the second one's data; the second found %u of the first one's\n",
		    t ? "carve-out" : "system memory", hit, seen);
		CHECK(hit == 0 && seen == 0);
		for (k = 0; k < 64; k++) {
			xkpi_gate_munmap(b.cl, (uintptr_t)e[k].p);
			buf_close(&b, &e[k]);
		}
	}
	xkpi_gate_close(a.cl);
	xkpi_gate_close(b.cl);
	usleep(300000);
	cez_prog_exit();
}

static int
endless(struct prog *p, struct buf *ib, struct buf *code, int ip, int ring, uint64_t *seq)
{
	const struct buf *use[1] = { code };

	code->p[0] = 0xbf82ffff;
	return (submit(p, ib, run_shader(ib->p, 0, code->va, ip, 0, 1), ip, ring, use, 1, seq));
}

/* R2: a program that never ends. how: what the chip does not do for the driver (cez_break) */
static void
hang(int how, int wait_forever)
{
	struct prog a, a2, b;
	struct buf ia, ca, ia2, ca2, ib, db;
	const struct cez_stats *s = cez_stats(cez_host_chip());
	uint64_t seq, seq2, t0;
	int ip, r;

	cez_break(cez_host_chip(), (unsigned)how);
	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	CHECK(prog_open(&a2) == 0 && buf_all(&a2, &ia2, 4096, GTT, VA(1)) == 0 && buf_all(&a2, &ca2, 4096, GTT, VA(2)) == 0);
	for (ip = 0; ip < 2 && !bad; ip++) {
		if (ip)		/* a connection opened within 10 s of that is held back (xkpi_wipe.c): its job wouldn't stand in front of the other one's */
			usleep(11000000);
		CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&a, &ca, 4096, GTT, VA(2)) == 0);
		CHECK(job(&b, &ib, &db, ip, 0, 0, 1) == 0);
		if (wait_forever) {	/* no shader: the processor itself waits for a value that never comes */
			const struct buf *use[1] = { &ca };
			uint32_t w[] = { 0xc0053c00, 0x13, (uint32_t)ca.va, (uint32_t)(ca.va >> 32), 0x7777, ~0u, 4 };

			memcpy(ia.p, w, sizeof(w));
			CHECK(submit(&a, &ia, 7, ip, 0, use, 1, &seq) == 0);
		} else
			CHECK(endless(&a, &ia, &ca, ip, 0, &seq) == 0);
		usleep(100000);
		t0 = ms();
		/* the other program's job stands behind it on the same ring */
		{
			const struct buf *use[1] = { &db };
			uint32_t n = put(ib.p, 0, db.va + 8, 0x600d + (uint32_t)ip);

			CHECK(submit(&b, &ib, n, ip, 0, use, 1, &seq2) == 0);
			r = wait_for(&b, ip, 0, seq2, 30000);
		}
		printf("hang on %s: the other program's job came back after %llu ms with %d, its memory says %#x\n", ip ? "compute" : "graphics",
		    (unsigned long long)(ms() - t0), r, db.p[2]);
		CHECK(r != ETIME);
		CHECK(r == 0 && db.p[2] == 0x600du + (uint32_t)ip);	/* it had not begun, and ran after the reset */
		CHECK(job(&b, &ib, &db, ip, 0, 1, 0x77) == 0 && db.p[1] == 0x77);
		CHECK(wait_for(&a, ip, 0, seq, 8000) != ETIME);
		/* the guilty program is out, whatever it opens; another connection is another program */
		r = endless(&a, &ia, &ca, ip, 0, &seq);
		printf("hang: the guilty program's next job: %d\n", r);
		CHECK(r == K_ECANCELED);
		{
			union drm_amdgpu_ctx c = { .in.op = AMDGPU_CTX_OP_ALLOC_CTX };

			CHECK(CALL(&a, 0x42, c) == K_ECANCELED);
		}
		CHECK(job(&a2, &ia2, &ca2, ip, 0, 5, 0x55) == 0 && ca2.p[5] == 0x55);
		xkpi_gate_close(a.cl);
	}
	printf("chip: waves killed %u, queue resets %u, whole resets %u\n", s->waves_killed, s->queue_resets, s->mode2_resets);
	CHECK(s->mode2_resets == 0);
	xkpi_gate_close(a2.cl);
	xkpi_gate_close(b.cl);
}

/* two jobs of one program in a row on the graphics ring that stop the processor itself, and another program's behind them */
static void
t_double(void)
{
	struct prog a, b;
	struct buf ia[2], ca, ib, db;
	const struct buf *ua[1] = { &ca }, *ub[1] = { &db };
	uint64_t seq, seq2, t0;
	int i, r;

	CHECK(prog_open(&a) == 0 && buf_all(&a, &ca, 4096, GTT, VA(3)) == 0);
	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	for (i = 0; i < 2; i++) {
		uint32_t w[] = { 0xc0053c00, 0x13, (uint32_t)VA(3), (uint32_t)(VA(3) >> 32), 0x7777, ~0u, 4 };

		CHECK(buf_all(&a, &ia[i], 4096, GTT, VA(1 + i)) == 0);
		memcpy(ia[i].p, w, sizeof(w));
	}
	for (i = 0; i < 2; i++)
		CHECK(submit(&a, &ia[i], 7, GFX, 0, ua, 1, &seq) == 0);
	usleep(50000);
	t0 = ms();
	CHECK(submit(&b, &ib, put(ib.p, 0, db.va, 0x99), GFX, 0, ub, 1, &seq2) == 0);
	r = wait_for(&b, GFX, 0, seq2, 20000);
	printf("double: the other program's job after %llu ms: %d\n", (unsigned long long)(ms() - t0), r);
	CHECK(r == 0 && db.p[0] == 0x99 && ms() - t0 < 7000);
	xkpi_gate_close(a.cl);
	CHECK(job(&b, &ib, &db, GFX, 0, 1, 5) == 0);
	xkpi_gate_close(b.cl);
}

/* a compute queue starts anew after its reset: the jobs of those who shared it with the guilty program stood behind its, and run again */
enum { OTHERS = 20 };	/* more than there are queues, so that each has several */
static void
t_queue(void)
{
	struct prog a, b[OTHERS];
	struct buf ia, ca, ib[OTHERS], db[OTHERS];
	uint64_t seq, s2[OTHERS];
	int i, r, told = 0;

	cez_break(cez_host_chip(), CEZ_SOFT_FAILS);
	CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&a, &ca, 4096, GTT, VA(2)) == 0);
	/* each of the others holds its queue until it may go on, so that every queue has several of them, and one the guilty program's job */
	for (i = 0; i < OTHERS; i++) {
		const struct buf *use[1] = { &db[i] };
		uint32_t w[] = { 0xc0053c00, 0x13, (uint32_t)VA(2) + 64, (uint32_t)(VA(2) >> 32), 1, ~0u, 4 };

		CHECK(prog_open(&b[i]) == 0 && buf_all(&b[i], &ib[i], 4096, GTT, VA(1)) == 0 && buf_seen(&b[i], &db[i], 4096, VA(2)) == 0);
		memcpy(ib[i].p, w, sizeof(w));
		CHECK(submit(&b[i], &ib[i], put(ib[i].p, 7, VA(2), 0x90 + i), COMP, 0, use, 1, &s2[i]) == 0);
		if (i == 4)
			CHECK(endless(&a, &ia, &ca, COMP, 0, &seq) == 0);
	}
	usleep(200000);
	for (i = 0; i < OTHERS; i++)
		db[i].p[16] = 1;
	for (i = 0; i < OTHERS; i++) {
		r = wait_for(&b[i], COMP, 0, s2[i], 9000);
		CHECK(r == 0 && db[i].p[0] == 0x90u + i);
		told += r == K_ECANCELED;
		CHECK(job(&b[i], &ib[i], &db[i], COMP, 0, 3, 0xa0 + i) == 0 && db[i].p[3] == 0xa0u + i);
		xkpi_gate_close(b[i].cl);
	}
	printf("queue: of %d other programs %d lost a job and were told\n", OTHERS, told);
	CHECK(told == 0);
	/* in macOS (cez_mac.c) the chip can't be asked, its driver's log has the reset */
	if (cez_host_chip() != NULL)
		CHECK(cez_stats(cez_host_chip())->queue_resets == 1);
	else
		printf("queue: look for exactly one ring reset in the driver's log\n");
	xkpi_gate_close(a.cl);
}

/* A program one of whose jobs was put out asks for each of its jobs afterwards (the Vulkan driver does, for Metal): those that did their work
 * say 0, the one that was cut off and those that never ran say so, and another program's job behind them is none the worse.
 * first: jobs before the endless one; behind: jobs handed in after it. A queue remembers 32 */
struct teller { struct prog *a; struct buf *ib, *d; int ip, first, behind, sent, r; uint64_t seq[80]; };
static void *
tell_send(void *x)
{
	struct teller *t = x;
	const struct buf *use[1] = { t->d };
	int i;

	for (i = 0; i < t->behind && t->r == 0; i++) {
		struct buf ib = *t->ib;
		int k = t->first + 1 + i;

		ib.p += 32 * k, ib.va += 128 * (uint64_t)k;
		t->r = submit(t->a, &ib, put(ib.p, 0, t->d->va + 4 * (uint64_t)k, 0x700u + (uint32_t)k), t->ip, 0, use, 1, &t->seq[k]);
		if (t->r == 0)
			t->sent++;
	}
	return (NULL);
}

static void
tell(int ip, int first, int behind)
{
	static struct prog a, b;
	static struct buf ia, ie, ca, da, ib, db;
	const struct buf *ua[1] = { &da }, *ub[1] = { &db };
	struct teller t = { &a, &ia, &da, ip, first, behind, 0, 0, { 0 } };
	static char stack[256 * 1024] __attribute__((aligned(16384)));	/* the program's memory, as its first thread's is: else nothing is taken (EFAULT) */
	pthread_t th;
	pthread_attr_t at;
	uint64_t bad_seq, bs;
	int i, r, good = 0, told = 0, spared = 0, wrong = 0;

	CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 16384, GTT, VA(1)) == 0 && buf_all(&a, &ca, 4096, GTT, VA(2)) == 0 &&
	    buf_all(&a, &da, 4096, GTT, VA(3)) == 0 && buf_all(&a, &ie, 4096, GTT, VA(4)) == 0);
	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	CHECK(job(&b, &ib, &db, ip, 0, 0, 1) == 0);
	for (i = 0; i < first; i++) {
		struct buf one = ia;

		one.p += 32 * i, one.va += 128 * (uint64_t)i;
		CHECK(submit(&a, &one, put(one.p, 0, da.va + 4 * (uint64_t)i, 0x700u + (uint32_t)i), ip, 0, ua, 1, &t.seq[i]) == 0);
	}
	CHECK(first == 0 || wait_for(&a, ip, 0, t.seq[first - 1], 8000) == 0);
	CHECK(endless(&a, &ie, &ca, ip, 0, &bad_seq) == 0);
	cez_prog_memory(stack, sizeof(stack));
	CHECK(pthread_attr_init(&at) == 0 && pthread_attr_setstack(&at, stack, sizeof(stack)) == 0);
	CHECK(pthread_create(&th, &at, tell_send, &t) == 0);	/* the 32nd behind it waits for it */
	usleep(100000);
	CHECK(submit(&b, &ib, put(ib.p, 0, db.va + 8, 0x600d), ip, 0, ub, 1, &bs) == 0);
	CHECK(wait_for(&b, ip, 0, bs, 30000) == 0 && db.p[2] == 0x600d);
	pthread_join(th, NULL);
	r = wait_for(&a, ip, 0, bad_seq, 8000);
	for (i = 0; i < first + 1 + t.sent; i++) {
		int w, ran;

		if (i == first)
			continue;
		w = wait_for(&a, ip, 0, t.seq[i], 8000);
		ran = da.p[i] == 0x700u + (uint32_t)i;
		good += ran, told += !ran && w != 0 && w != ETIME;
		/* what was behind it on the ring may have been hit by the kill: it says so, also when it came through */
		if (ran && i > first && w == K_ENODATA)
			spared++;
		else if (ran ? w != 0 : w == 0 || w == ETIME)
			wrong++;
	}
	printf("told on %s: %d jobs before the endless one, %d of %d behind it taken (then %d): it says %d; %d ran (%d say they may not have), %d didn't and say so, %d answers wrong\n",
	    ip == GFX ? "graphics" : "compute", first, t.sent, behind, t.r, r, good, spared, told, wrong);
	CHECK(r != 0 && r != ETIME && t.sent != 0);
	CHECK(good >= first && wrong == 0);
	CHECK(job(&b, &ib, &db, ip, 0, 1, 0x77) == 0 && db.p[1] == 0x77);
	xkpi_gate_close(a.cl);
	xkpi_gate_close(b.cl);
}
static void t_toldgfx(void) { tell(GFX, 3, 3); }
static void t_toldcomp(void) { tell(COMP, 3, 3); }
static void t_toldlong(void) { tell(GFX, 40, 4); }	/* the first ones are forgotten: they had ended well */
static void t_toldfull(void) { tell(GFX, 3, 36); }	/* a full queue: nothing goes in over the note that a job failed */

static void t_endless(void) { hang(0, 0); }
static void t_stubborn(void) { hang(CEZ_SOFT_FAILS, 0); }
static void t_stuck(void) { hang(0, 1); }

/* nothing helps: programs must hear it, and nobody may claim a reset */
static void
t_lost(void)
{
	struct prog a, b, c;
	struct buf ia, ca, ib, db;
	uint64_t seq, seq2;
	const struct buf *use[1] = { &db };
	int r, i;

	cez_break(cez_host_chip(), CEZ_SOFT_FAILS | CEZ_RING_FAILS | CEZ_BLOCK_FAILS);
	CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&a, &ca, 4096, GTT, VA(2)) == 0);
	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	CHECK(endless(&a, &ia, &ca, GFX, 0, &seq) == 0);
	usleep(100000);
	CHECK(submit(&b, &ib, put(ib.p, 0, db.va, 1), GFX, 0, use, 1, &seq2) == 0);
	r = wait_for(&b, GFX, 0, seq2, 40000);
	printf("lost: the other program's job: %d\n", r);
	CHECK(r != ETIME && r != 0);
	CHECK(wait_for(&a, GFX, 0, seq, 3000) != ETIME);
	r = submit(&b, &ib, put(ib.p, 0, db.va, 1), COMP, 0, use, 1, &seq2);
	CHECK(r == K_ENODEV);
	i = xkpi_gate_open(99, 0, &c.cl);
	printf("lost: its next job: %d; a new program: %d\n", r, i);
	CHECK(i != 0);
	CHECK(cez_stats(cez_host_chip())->mode2_resets == 0);
	CHECK(cez_host_software() == 1);
	xkpi_gate_close(a.cl);
	xkpi_gate_close(b.cl);
}

/* the length of a command buffer is no way into another program's address space, and a crooked address no panic */
static void
t_length(void)
{
	struct prog v, a;
	struct buf iv, dv, ia, da;
	const struct buf *use[1] = { &da };
	uint64_t seq;
	uint32_t n, k;
	int r;

	CHECK(prog_open(&v) == 0 && buf_all(&v, &iv, 4096, GTT, VA(1)) == 0 && buf_all(&v, &dv, 4096, GTT, VA(2)) == 0);
	CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&a, &da, 4096, GTT, VA(2)) == 0);
	CHECK(job(&v, &iv, &dv, GFX, 0, 0, 1) == 0 && job(&a, &ia, &da, GFX, 0, 0, 1) == 0);
	/* both have the same addresses, so the same commands written into the other's buffer do the other's work */
	n = put(ia.p, 0, VA(2) + 4, 0xbad);
	memcpy(iv.p, ia.p, n * 4);
	for (k = 1; k < 16; k++) {
		r = submit(&a, &ia, n | k << 24, GFX, 0, use, 1, &seq);
		CHECK(r == EINVAL);
		if (r == 0)
			wait_for(&a, GFX, 0, seq, 100);
	}
	usleep(100000);
	CHECK(dv.p[1] != 0xbad);
	ia.va += 2;
	CHECK(submit(&a, &ia, n, GFX, 0, use, 1, &seq) == EINVAL);
	ia.va -= 2;
	/* memories of the chip that keep what a program left there and that no wipe reaches: the constant engine's, and the global one (GDS, GWS, OA) */
	r = submit_flags(&a, &ia, n, GFX, 0, use, 1, &seq, AMDGPU_IB_FLAG_CE);
	CHECK(r == EINVAL);
	if (r == 0)
		wait_for(&a, GFX, 0, seq, 100);
	for (k = 0; k < 3; k++) {
		struct buf g;

		r = buf_new(&a, &g, 4096, k == 0 ? AMDGPU_GEM_DOMAIN_GDS : k == 1 ? AMDGPU_GEM_DOMAIN_GWS : AMDGPU_GEM_DOMAIN_OA, 0);
		CHECK(r == EINVAL);
		if (r == 0)
			buf_close(&a, &g);
	}
	CHECK(job(&a, &ia, &da, GFX, 0, 0, 7) == 0 && da.p[0] == 7);
	/* a wait for any of more fences than malloc's largest block has room for: refused, not a write to address 0 */
	{
		enum { MANY = 2200000 };
		struct drm_amdgpu_fence *f = calloc(MANY, sizeof(*f));
		union drm_amdgpu_wait_fences w = { .in = { .fences = (uintptr_t)f, .fence_count = MANY, .timeout_ns = ~0ull } };

		CHECK(f != NULL && submit(&a, &ia, put(ia.p, 0, VA(2), 8), GFX, 0, use, 1, &seq) == 0);
		cez_prog_memory(f, f != NULL ? MANY * sizeof(*f) : 0);
		for (k = 0; f != NULL && k < MANY; k++)
			f[k] = (struct drm_amdgpu_fence){ .ctx_id = a.ctx, .ip_type = GFX, .seq_no = seq };
		r = CALL(&a, 0x52, w);
		printf("length: a wait for any of %d fences: %d\n", MANY, r);
		CHECK(r != 0);
		w = (union drm_amdgpu_wait_fences){ .in = { .fences = (uintptr_t)f, .fence_count = 1000, .timeout_ns = ~0ull } };
		CHECK(CALL(&a, 0x52, w) == 0);
		CHECK(wait_for(&a, GFX, 0, seq, 8000) == 0 && da.p[0] == 8);
		cez_prog_memory(NULL, 0);
		free(f);
	}
	xkpi_gate_close(a.cl);
	xkpi_gate_close(v.cl);
}

/* a buffer whose handle is closed (how 1: unmapped first) while work that writes to it waits on the ring. The work doesn't name it in its
 * list: that is the program's fault, but its memory must not go to somebody else before the work is over */
static void
t_closed(void)
{
	struct prog p;
	struct buf ib[2], d, b;
	const struct buf *use[1] = { &d };
	uint64_t seq[2];
	uint32_t n;
	int how, named, i;

	for (how = 0; how < 8 && !bad; how++) {
		unsigned int errors = cez_host_errors();
		int r[2] = { 0, 0 };

		/* a connection for each round: one whose job stopped the ring at the missing memory is out, and rightly. The processor must see what
		 * is written to d below, so that one is not cached for it */
		CHECK(prog_open(&p) == 0 && buf_all(&p, &ib[0], 4096, GTT, VA(1)) == 0 && buf_all(&p, &ib[1], 4096, GTT, VA(3)) == 0 &&
		    buf_new(&p, &d, 4096, GTT, 0) == 0 && buf_cpu(&p, &d) == 0 && buf_gpu_flags(&p, &d, VA(2), AMDGPU_VA_OP_MAP, AMDGPU_VM_MTYPE_UC) == 0);
		named = how >> 2;
		CHECK(buf_new(&p, &b, 65536, GTT, 0) == 0 && buf_gpu(&p, &b, VA(8), AMDGPU_VA_OP_MAP) == 0);
		d.p[0] = 0;
		for (i = 0; i <= (how >> 1 & 1); i++) {		/* 2: a second job, sent after the buffer is gone */
			uint32_t w[] = { 0xc0053c00, 0x13, (uint32_t)d.va, (uint32_t)(d.va >> 32), 1, ~0u, 4 };

			if (i == 0)
				memcpy(ib[0].p, w, sizeof(w));
			n = put(ib[i].p, i == 0 ? 7 : 0, VA(8) + 4096 * 3, 0xdead);
			if (named && i == 0)
				use[0] = &b;
			CHECK(submit(&p, &ib[i], n, GFX, 0, use, 1, &seq[i]) == 0);
			use[0] = &d;
			if (i == 0) {
				if (how & 1)
					buf_gpu(&p, &b, b.va, AMDGPU_VA_OP_UNMAP);
				CHECK(buf_close(&p, &b) == 0);
			}
		}
		usleep(200000);
		d.p[0] = 1;
		r[0] = wait_for(&p, GFX, 0, seq[0], 8000);
		if (how & 2)
			r[1] = wait_for(&p, GFX, 0, seq[1], 8000);
		CHECK(r[0] != ETIME && r[1] != ETIME);
		printf("closed: %s, %s%s: %u errors, results %d %d\n", how & 1 ? "unmapped and closed" : "closed", named ? "named" : "not named",
		    how & 2 ? ", a second job after it" : "", cez_host_errors() - errors, r[0], r[1]);
		xkpi_gate_close(p.cl);
	}
}

/* a program that dies with work under way and more in the queue */
static void
t_exit(void)
{
	struct prog a, b;
	struct buf ia[8], ca, ib, db;
	uint64_t seq, t0;
	int i, k;
	unsigned long pages = 0;
	uint64_t none[8], use[8], one[8];

	xkpi_apps_use(none);
	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	xkpi_apps_use(one);
	CHECK(one[0] + one[2] == none[0] + none[2] + 1 && one[1] + one[3] > none[1] + none[3]);
	for (k = 0; k < 3 && !bad; k++) {
		CHECK(prog_open(&a) == 0 && buf_all(&a, &ca, 4096, GTT, VA(20)) == 0);
		for (i = 0; i < 8; i++) {
			CHECK(buf_all(&a, &ia[i], 4096, GTT, VA(1 + i)) == 0);
			CHECK(endless(&a, &ia[i], &ca, i & 1, 0, &seq) == 0);
		}
		usleep(50000);
		t0 = ms();
		xkpi_gate_close(a.cl);
		printf("exit: closing with eight endless jobs took %llu ms\n", (unsigned long long)(ms() - t0));
		CHECK(ms() - t0 < 2000);
		t0 = ms();
		CHECK(job(&b, &ib, &db, GFX, 0, 0, 3) == 0 && job(&b, &ib, &db, COMP, 0, 0, 3) == 0);
		printf("exit: the other program's jobs after %llu ms, %lu pages in use\n", (unsigned long long)(ms() - t0), cez_host_pages());
		CHECK(ms() - t0 < 2000);
		usleep(500000);
		printf("exit: %lu pages half a second later\n", cez_host_pages());
		xkpi_apps_use(use);	/* the totals macOS shows: all of it given back, and its work counted as left behind, not as hung */
		CHECK(memcmp(use, one, 5 * sizeof(*use)) == 0 && use[5] > one[5] + k && use[6] == one[6]);
		if (k == 0)
			pages = cez_host_pages();
	}
	CHECK(cez_host_pages() <= pages + 4);
	xkpi_gate_close(b.cl);
	xkpi_apps_use(use);
	CHECK(memcmp(use, none, 5 * sizeof(*use)) == 0);
}

#ifndef __APPLE__	/* it makes the pretend chip and the threads late */
/* The same with the two that hang on one ring, and the first one is freed late after the driver ended it: the driver must not take the ring for
 * done. It did: closing took the full three seconds, and the other programs waited until the second job's own five were over */
static void
t_exitlate(void)
{
	struct prog a, b;
	struct buf ia[2], ca, ib, db;
	uint64_t seq, t0, t1;
	int ip, i;

	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	for (ip = 0; ip < 2 && !bad; ip++) {
		CHECK(prog_open(&a) == 0 && buf_all(&a, &ca, 4096, GTT, VA(20)) == 0);
		for (i = 0; i < 2; i++)
			CHECK(buf_all(&a, &ia[i], 4096, GTT, VA(1 + i)) == 0 && endless(&a, &ia[i], &ca, ip, 0, &seq) == 0);
		usleep(50000);
		cez_host_late_frees = 0;
		cez_host_late_free = 50;
		cez_lull = 1000000;		/* or one kill ends both */
		t0 = ms();
		xkpi_gate_close(a.cl);
		t1 = ms();
		cez_host_late_free = cez_lull = 0;
		CHECK(job(&b, &ib, &db, ip, 0, 0, 3) == 0);
		printf("exitlate: %s: closing took %llu ms, the other program's job %llu ms more, %d jobs freed late\n", ip ? "compute" : "graphics",
		    (unsigned long long)(t1 - t0), (unsigned long long)(ms() - t1), cez_host_late_frees);
		CHECK(cez_host_late_frees >= 1);	/* or nothing was tested */
		CHECK(t1 - t0 < 1000 && ms() - t1 < 1000);
	}
	xkpi_gate_close(b.cl);
}
/* Another program's job that still runs is ahead of the hung one: nothing is to be ended yet. As soon as it is through, the hung one is */
static void *
ends_later(void *p)
{
	usleep(400000);
	*(volatile uint32_t *)p = 1;
	return (NULL);
}

static void
t_exitlive(void)
{
	struct prog a, b;
	struct buf ia, ca, ib, db;
	const struct buf *use[1] = { &db };
	pthread_t t;
	uint64_t seq, mine, t0, t1;
	int r;

	/* the graphics ring: for computing two programs get a queue each */
	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_seen(&b, &db, 4096, VA(2)) == 0);
	CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&a, &ca, 4096, GTT, VA(20)) == 0);
	{
		uint32_t w[] = { 0xc0053c00, 0x13, (uint32_t)db.va, (uint32_t)(db.va >> 32), 1, ~0u, 4 };

		*db.p = 0;
		memcpy(ib.p, w, sizeof(w));
		CHECK(submit(&b, &ib, 7, GFX, 0, use, 1, &mine) == 0);
	}
	usleep(20000);
	CHECK(endless(&a, &ia, &ca, GFX, 0, &seq) == 0);
	usleep(20000);
	CHECK(pthread_create(&t, NULL, ends_later, db.p) == 0);
	t0 = ms();
	xkpi_gate_close(a.cl);
	t1 = ms();
	pthread_join(t, NULL);
	r = wait_for(&b, GFX, 0, mine, 3000);
	printf("exitlive: closing took %llu ms, the other program's running job: %d\n", (unsigned long long)(t1 - t0), r);
	CHECK(r == 0);			/* it did nothing wrong */
	CHECK(t1 - t0 >= 300);		/* or the two were not on one ring */
	CHECK(t1 - t0 < 1000);
	xkpi_gate_close(b.cl);
}

/* Two programs close at the same moment, each with two hung jobs on both kinds of ring, and the ended ones are freed late */
static void *closes(void *p) { xkpi_gate_close(((struct prog *)p)->cl); return (NULL); }

static void
t_exitpair(void)
{
	static struct prog a[2];
	static struct buf ia[2][4], ca[2];
	struct prog b;
	struct buf ib, db;
	pthread_t t[2];
	uint64_t seq, t0, t1;
	int i, k;

	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	for (k = 0; k < 2; k++) {
		CHECK(prog_open(&a[k]) == 0 && buf_all(&a[k], &ca[k], 4096, GTT, VA(20)) == 0);
		for (i = 0; i < 4; i++)
			CHECK(buf_all(&a[k], &ia[k][i], 4096, GTT, VA(1 + i)) == 0 && endless(&a[k], &ia[k][i], &ca[k], i & 1, 0, &seq) == 0);
	}
	usleep(50000);
	cez_host_late_frees = 0;
	cez_host_late_free = 50;
	cez_lull = 1000000;
	t0 = ms();
	for (k = 0; k < 2; k++)
		CHECK(pthread_create(&t[k], NULL, closes, &a[k]) == 0);
	for (k = 0; k < 2; k++)
		pthread_join(t[k], NULL);
	t1 = ms();
	cez_host_late_free = cez_lull = 0;
	CHECK(job(&b, &ib, &db, GFX, 0, 0, 3) == 0 && job(&b, &ib, &db, COMP, 0, 0, 3) == 0);
	printf("exitpair: closing both took %llu ms, the third program's jobs %llu ms more, %d jobs freed late\n",
	    (unsigned long long)(t1 - t0), (unsigned long long)(ms() - t1), cez_host_late_frees);
	CHECK(cez_host_late_frees >= 2 && t1 - t0 < 2000 && ms() - t1 < 1000);
	xkpi_gate_close(b.cl);
}

/* As exitlate, but the program doesn't close: it is out because others waited for it, and keeps its connection. The others get the ring */
static void
t_outlate(void)
{
	struct prog a, b;
	struct buf ia[2], ca, ib, db;
	uint64_t seq, t0;
	int ip, i, r;

	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	for (ip = 0; ip < 2 && !bad; ip++) {
		if (ip)
			usleep(11000000);	/* as in hang() */
		CHECK(prog_open(&a) == 0 && buf_all(&a, &ca, 4096, GTT, VA(20)) == 0);
		for (i = 0; i < 2; i++)
			CHECK(buf_all(&a, &ia[i], 4096, GTT, VA(1 + i)) == 0 && endless(&a, &ia[i], &ca, ip, 0, &seq) == 0);
		usleep(50000);
		cez_host_late_frees = 0;
		cez_host_late_free = 50;
		cez_lull = 1000000;
		t0 = ms();
		r = job(&b, &ib, &db, ip, 0, 0, 3);
		cez_host_late_free = cez_lull = 0;
		printf("outlate: %s: the other program's job came back after %llu ms with %d, %d jobs freed late\n", ip ? "compute" : "graphics",
		    (unsigned long long)(ms() - t0), r, cez_host_late_frees);
		CHECK(r == 0 && cez_host_late_frees >= 1);
		CHECK(ms() - t0 < 3000);
		xkpi_gate_close(a.cl);
	}
	xkpi_gate_close(b.cl);
}
#endif

#ifndef __APPLE__	/* there every program of a test is this one process; ioreg shows the numbers */
/* what the chip has done by now, and for the program pid; a finished job is counted a moment after its program knows of it */
static struct xkpi_work
worked(int pid, uint64_t *v, uint64_t jobs)
{
	struct xkpi_work w[64], none = { .pid = -1 };
	uint64_t end = ms() + 2000;
	int i, n;

	for (;;) {
		n = xkpi_apps_work(v, w, 64);
		if (v[0] + v[2] >= jobs || ms() >= end)
			break;
		usleep(1000);
	}
	for (i = 0; i < n; i++)
		if (w[i].pid == pid)
			return (w[i]);
	return (none);
}

/* The numbers that show whether the chip works, and for whom: each finished job once, for its own program, in time that really passed; one that was
 * cut off not at all; and a program that has gone stays in the totals */
static void
t_counts(void)
{
	struct prog a, a2, b;
	struct buf ia, da, ia2, da2, ib, db, ic, cc;
	struct xkpi_work w;
	uint64_t v0[4], v[4], seq, t0 = ms(), all;
	int i, pa = next_pid, pb = next_pid + 1, r;

	w = worked(0, v0, 0);
	all = v0[0] + v0[2];
	CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&a, &da, 4096, GTT, VA(2)) == 0);
	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	w = worked(pa, v, 0);
	CHECK(w.pid == pa && w.jobs == 0 && w.ran == 0);
	for (i = 0; i < 5; i++)
		CHECK(job(&a, &ia, &da, GFX, 0, 0, i) == 0);
	for (i = 0; i < 3; i++)
		CHECK(job(&a, &ia, &da, COMP, i, 0, i) == 0);
	for (i = 0; i < 2; i++)
		CHECK(job(&b, &ib, &db, GFX, 0, 0, i) == 0);
	w = worked(pa, v, all + 10);
	printf("counts: graphics %llu jobs %llu ns, compute %llu jobs %llu ns; the first program %llu jobs %llu ns\n", (unsigned long long)(v[0] - v0[0]),
	    (unsigned long long)(v[1] - v0[1]), (unsigned long long)(v[2] - v0[2]), (unsigned long long)(v[3] - v0[3]), (unsigned long long)w.jobs, (unsigned long long)w.ran);
	CHECK(v[0] - v0[0] == 7 && v[2] - v0[2] == 3 && w.jobs == 8 && w.ran > 0);
	CHECK(v[1] > v0[1] && v[3] > v0[3] && v[1] - v0[1] + v[3] - v0[3] <= (ms() - t0 + 1) * 1000000);
	w = worked(pb, v, 0);
	CHECK(w.pid == pb && w.jobs == 2);
	/* a second connection of the first program is the same program */
	next_pid = pa;
	r = prog_open(&a2);
	next_pid = pb + 1;
	CHECK(r == 0 && buf_all(&a2, &ia2, 4096, GTT, VA(1)) == 0 && buf_all(&a2, &da2, 4096, GTT, VA(2)) == 0);
	CHECK(job(&a2, &ia2, &da2, GFX, 0, 0, 1) == 0);
	w = worked(pa, v, all + 11);
	CHECK(w.jobs == 9);
	/* an endless job is cut off: no work done */
	CHECK(buf_all(&b, &ic, 4096, GTT, VA(3)) == 0 && buf_all(&b, &cc, 4096, GTT, VA(4)) == 0);
	CHECK(endless(&b, &ic, &cc, COMP, 0, &seq) == 0);
	r = wait_for(&b, COMP, 0, seq, 12000);
	CHECK(r != 0 && r != ETIME);
	usleep(100000);
	w = worked(pb, v, 0);
	CHECK(w.jobs == 2 && v[0] - v0[0] == 8 && v[2] - v0[2] == 3);
	xkpi_gate_close(a.cl), xkpi_gate_close(a2.cl), xkpi_gate_close(b.cl);
	w = worked(pa, v, 0);
	CHECK(w.pid == -1 && v[0] - v0[0] == 8 && v[2] - v0[2] == 3);
}
#endif

/* R3: how much one program gets, and that another still gets something. A quarter of the memory is the limit */
static void
t_hog(void)
{
	struct prog a, b;
	struct buf d;
	uint64_t got = 0;
	unsigned long before = cez_host_pages();
	int i, r = 0;

	CHECK(prog_open(&a) == 0 && prog_open(&b) == 0);
	for (i = 0; i < 4096; i++) {
		if ((r = buf_all(&a, &d, 16 << 20, GTT, 0x100000000ull + ((uint64_t)i << 24))) != 0)
			break;
		got += 16;
	}
	printf("hog: one program got %llu MiB, then %d\n", (unsigned long long)got, r);
	CHECK(got <= cez_host_mem() / 4 && got >= cez_host_mem() / 5);
	CHECK(buf_all(&b, &d, 16 << 20, GTT, VA(1)) == 0);
	xkpi_gate_close(a.cl);
	xkpi_gate_close(b.cl);
	for (i = 0; i < 400 && cez_host_pages() >= before + 1024; i++)
		usleep(100000);
	printf("hog: %ld pages more in use than before\n", (long)(cez_host_pages() - before));
	CHECK(cez_host_pages() < before + 1024);
}

/* the graphics memory is full to the brim, and the driver looks for something to move out while it holds the lock of the very buffers it finds
 * there: it passes those over, as Linux does (lkpi/bsd_lock.c, a try at a lock of one's own), and everybody's work goes on. All of it comes back; a
 * desktop beside it goes on making small buffers meanwhile (real chip, 2026-12-29: 32 KB), so there 1 MiB more is no fault. CEZ_DESK=n: a system
 * program that makes n of them. One idle buffer of its is enough for TTM to look for a place to swap it to, for ever (CEZ_SWAP=1: it may).
 * TTM looks for that only above its limit, half of the memory at the driver's start; room() stops the system just below the same half. With 64 MiB
 * more since the start the system's buffers get over it (CEZ_SWAP=1 has to fail at that: run.sh, brimswap) */
extern int xkpi_swap, xkpi_swap_refused;
static void *
swap_watch(void *arg)
{
	while (__atomic_load_n(&xkpi_swap_refused, __ATOMIC_RELAXED) < 10000)
		usleep(1000);
	printf("FAILED the driver goes round for ever: nothing can be swapped out, and it asked %d times\n", xkpi_swap_refused);
	fflush(stdout);
	_exit(1);
}

static void
t_brim(void)
{
	static const struct { const char *what; uint32_t domain; uint64_t flags; int system; } k[] = {
		{ "a program, graphics memory", VRAM, 0, 0 },
		{ "a program, graphics memory, buffers of one lock", VRAM, AMDGPU_GEM_CREATE_VM_ALWAYS_VALID, 0 },
		{ "the system, the machine's memory", GTT, 0, 1 },
		{ "the system, the machine's memory, buffers of one lock", GTT, AMDGPU_GEM_CREATE_VM_ALWAYS_VALID, 1 },
	};
	uint64_t v0[8], v[8], more;
	pthread_t watch;
	struct prog w;
	struct buf small;
	int c, desk = getenv("CEZ_DESK") != NULL ? atoi(getenv("CEZ_DESK")) : 0;

	xkpi_swap = getenv("CEZ_SWAP") != NULL;
	cez_more_mem = 64;
	CHECK(pthread_create(&watch, NULL, swap_watch, NULL) == 0);
	next_system = desk > 0;
	CHECK(desk == 0 || prog_open(&w) == 0);
	next_system = 0;
	for (c = 0; c < (int)nitems(k) && !bad; c++) {
		static struct buf d[1024];
		struct prog a, b;
		struct buf bi, bd;
		struct drm_gem_close one;
		int n = 0, m = 0, i, r = 0;

		xkpi_apps_use(v0);
		CHECK(prog_open(&b) == 0 && buf_all(&b, &bi, 4096, GTT, VA(1)) == 0 && buf_all(&b, &bd, 4096, GTT, VA(2)) == 0);
		next_system = k[c].system;
		CHECK(prog_open(&a) == 0);
		next_system = 0;
		while (n < (int)nitems(d) && (r = buf_new(&a, &d[n], 8 << 20, k[c].domain, k[c].flags)) == 0)
			n++;
		if (k[c].system) {			/* and what the card has itself: half of the machine's memory in all, not more */
			while (n < (int)nitems(d) && (r = buf_new(&a, &d[n], 8 << 20, VRAM, k[c].flags)) == 0)
				n++;
			xkpi_apps_use(v);
			printf("brim: programs and system hold %llu MiB of %llu\n", (unsigned long long)(v[1] + v[3]) >> 20, (unsigned long long)cez_host_mem());
			CHECK(v[1] + v[3] <= ((uint64_t)cez_host_mem() << 20) / 2);
		}
		CHECK(n > 8);
		one = (struct drm_gem_close){ .handle = n > 0 ? d[--n].h : 0 };	/* room for page tables */
		CHECK(CALL(&a, 0x09, one) == 0);
		for (i = 0; i < n; i++)
			m += buf_gpu(&a, &d[i], (1ull << 40) + ((uint64_t)i << 30), AMDGPU_VA_OP_MAP) == 0;
		printf("brim: %s: %d buffers of 8 MiB, then %d; %d of them mapped\n", k[c].what, n + 1, r, m);
		CHECK(m > 0 && r == ENOMEM);
		for (i = 0; i < 4; i++)
			CHECK(job(&b, &bi, &bd, i & 1, 0, i, (uint32_t)i + 7) == 0 && bd.p[i] == (uint32_t)i + 7);
		xkpi_gate_close(a.cl);
		xkpi_gate_close(b.cl);
		for (i = 0; i < desk; i++)
			CHECK(buf_new(&w, &small, 28672, GTT, 0) == 0);
		more = v0[0] + v0[2] > 0 ? 1 << 20 : 0;
		for (i = 0; i < 100; i++) {		/* all of it comes back */
			xkpi_apps_use(v);
			if (v[1] <= v0[1] + more && v[3] <= v0[3] + more)
				break;
			usleep(100000);
		}
		printf("brim: held before and after, KB: programs %llu %llu, system %llu %llu\n", (unsigned long long)v0[1] >> 10,
		    (unsigned long long)v[1] >> 10, (unsigned long long)v0[3] >> 10, (unsigned long long)v[3] >> 10);
		CHECK(i < 100);
	}
	CHECK(xkpi_swap_refused == 0);
	if (desk > 0)
		xkpi_gate_close(w.cl);
}

/* R4: whatever a program puts into the calls it may make, none may end in a function the kext doesn't have, or in any panic: that would shut
 * the GPU for everybody. Numbers a program could know (handles, sizes, addresses), mixed with nonsense; CEZ_SEED, CEZ_CALLS */
static void
t_fuzz(void)
{
#define C(nr, type) { nr, sizeof(type) }
	static const struct { uint8_t nr; uint16_t size; } cmds[] = {
		C(0x00, struct drm_version), C(0x09, struct drm_gem_close), C(0x0c, struct drm_get_cap), C(0x40, union drm_amdgpu_gem_create),
		C(0x41, union drm_amdgpu_gem_mmap), C(0x42, union drm_amdgpu_ctx), C(0x43, union drm_amdgpu_bo_list), C(0x44, union drm_amdgpu_cs),
		C(0x45, struct drm_amdgpu_info), C(0x46, struct drm_amdgpu_gem_metadata), C(0x47, union drm_amdgpu_gem_wait_idle),
		C(0x48, struct drm_amdgpu_gem_va), C(0x49, union drm_amdgpu_wait_cs), C(0x50, struct drm_amdgpu_gem_op),
		C(0x52, union drm_amdgpu_wait_fences), C(0x53, union drm_amdgpu_vm), C(0x54, union drm_amdgpu_fence_to_handle),
		C(0xbf, struct drm_syncobj_create), C(0xc0, struct drm_syncobj_destroy), C(0xc3, struct drm_syncobj_wait), C(0xc4, struct drm_syncobj_array),
		C(0xc5, struct drm_syncobj_array), C(0xca, struct drm_syncobj_timeline_wait), C(0xcb, struct drm_syncobj_timeline_array),
		C(0xcc, struct drm_syncobj_transfer), C(0xcd, struct drm_syncobj_timeline_array) };
	static uint64_t mem[8192];
	const char *e = getenv("CEZ_SEED");
	uint64_t x = e != NULL ? strtoull(e, NULL, 0) : 1, ok[256] = { 0 };
	int n = getenv("CEZ_CALLS") != NULL ? atoi(getenv("CEZ_CALLS")) : 60000, i, k;
	struct prog p;
	struct buf ib, d;

#define RND(m) ((x = x * 6364136223846793005ull + 1442695040888963407ull) >> 33) % (m)
	CHECK(prog_open(&p) == 0 && buf_all(&p, &ib, 65536, GTT, VA(1)) == 0 && buf_all(&p, &d, 65536, GTT, VA(2)) == 0);
	cez_prog_memory(mem, sizeof(mem));
	for (i = 0; i < n && !bad; i++) {
		uint32_t a[80] = { 0 };
		int c = (int)(RND(nitems(cmds))), r;

		if (i % 2000 == 0) {		/* a new program now and then: the old one's things go away with it */
			for (k = 0; k < 8192; k++)
				mem[k] = RND(3) ? RND(8) : RND(2) ? (uintptr_t)&mem[RND(8192)] : (uint64_t)(RND(1u << 31)) << (RND(33));
			if (i != 0) {
				xkpi_gate_close(p.cl);
				CHECK(prog_open(&p) == 0 && buf_all(&p, &ib, 65536, GTT, VA(1)) == 0 && buf_all(&p, &d, 65536, GTT, VA(2)) == 0);
			}
		}
		for (k = 0; k < cmds[c].size / 4; k++)
			switch (RND(9)) {
			case 0: case 1: a[k] = RND(6); break;
			case 2: a[k] = 1u << (RND(32)); break;
			case 3: a[k] = 4096 * (RND(64)); break;
			case 4: a[k] = RND(1u << 31); break;
			case 5: a[k] = ~0u - (RND(3)); break;
			case 6: if (!(k & 1)) { uint64_t q = (uintptr_t)&mem[RND(8192)]; memcpy(&a[k++], &q, 8); } break;
			case 7: if (!(k & 1)) { uint64_t q = VA(1 + RND(3)) + 4096 * (RND(16)); memcpy(&a[k++], &q, 8); } break;
			}
		if (cmds[c].nr == 0x45 && RND(2))	/* INFO: a real question and a real place for the answer */
			a[0] = (uint32_t)(uintptr_t)mem, a[1] = 0, a[2] = RND(4096), a[3] = RND(0x30);
		if (cmds[c].nr == 0x40 && RND(4))
			a[0] = 4096 * (RND(300)), a[1] = 0, a[2] = 4096, a[3] = 0, a[4] = 1u << (RND(7)), a[5] = 0, a[7] = 0;
		r = xkpi_gate_ioctl(p.cl, 0xc0000000u | (uint32_t)cmds[c].size << 16 | 'd' << 8 | cmds[c].nr, a);
		ok[cmds[c].nr] += r == 0;
		if (RND(16) == 0) {
			struct buf b = { .h = RND(8), .size = 4096 * (1 + RND(16)) };

			if (buf_cpu(&p, &b) == 0) {
				b.p[0] = 1;
				xkpi_gate_munmap(p.cl, (uintptr_t)b.p);
			}
		}
		(void)xkpi_gate_munmap(p.cl, RND(1u << 31));
	}
	xkpi_gate_close(p.cl);
	printf("fuzz: seed %s, %d calls; done, by command:", e != NULL ? e : "1", i);
	for (k = 0; k < (int)nitems(cmds); k++)
		printf(" %02x:%llu", cmds[k].nr, (unsigned long long)ok[cmds[k].nr]);
	printf("\n");
}

/* the same with calls that are right but for a word or two, so that they get far: work with chunks of every kind, mappings, sync objects */
static uint64_t rx;
#define R(m) ((uint32_t)((rx = rx * 6364136223846793005ull + 1442695040888963407ull) >> 33) % (m))

static void
spoil(void *p, size_t len, uint32_t one_in)
{
	uint32_t *d = p, v, k = R((uint32_t)len / 4);

	if (R(one_in) != 0)
		return;
	switch (R(6)) {
	case 0: v = R(8); break;
	case 1: v = 1u << R(32); break;
	case 2: v = ~0u - R(3); break;
	case 3: v = d[k] + 1; break;
	case 4: v = d[k] ^ 1u << R(32); break;
	default: v = R(1u << 31);
	}
	d[k] = v;
}

static void
t_work(void)
{
	const char *e = getenv("CEZ_SEED");
	int n = getenv("CEZ_CALLS") != NULL ? atoi(getenv("CEZ_CALLS")) : 20000, i, k, r, open = 0;
	static uint64_t chunk_mem[4096];
	uint64_t done[12] = { 0 }, seq = 0, outs = 0;
	struct prog p = { 0 };
	struct buf ib, d, more[4] = { 0 };
	uint32_t sync[4] = { 0 };

	rx = e != NULL ? strtoull(e, NULL, 0) : 1;
	cez_prog_memory(chunk_mem, sizeof(chunk_mem));
	for (i = 0; i < n && !bad; i++) {
		if (!open || R(400) == 0) {
			if (open)
				xkpi_gate_close(p.cl);
			r = prog_open(&p) == 0 && buf_all(&p, &ib, 65536, GTT, VA(1)) == 0 && buf_all(&p, &d, 65536, GTT, VA(2)) == 0;
			CHECK(r);
			if (!r)
				return;
			for (k = 0; k < 4; k++) {
				struct drm_syncobj_create c = { 0 };

				CALL(&p, 0xbf, c);
				sync[k] = c.handle;
			}
			seq = 0;
			open = 1;
			memset(more, 0, sizeof(more));
		}
		if (R(6) == 0) {	/* a buffer comes or goes, whatever work still uses it */
			struct buf *b = &more[r = (int)R(4)];

			if (b->h != 0) {
				if (R(2))
					buf_gpu(&p, b, b->va, AMDGPU_VA_OP_UNMAP);
				buf_close(&p, b);
				b->h = 0;
			} else if (buf_new(&p, b, 4096u << R(6), R(2) ? GTT : VRAM, 0) == 0)
				buf_gpu(&p, b, VA(8 + r), AMDGPU_VA_OP_MAP);
		}
		switch (k = (int)R(12)) {
		case 0: case 1: case 2: {	/* work */
			struct {
				uint64_t at[6];
				struct drm_amdgpu_cs_chunk h[6];
				struct drm_amdgpu_cs_chunk_ib ib;
				struct drm_amdgpu_bo_list_in l;
				struct drm_amdgpu_bo_list_entry e[2];
				struct drm_amdgpu_cs_chunk_dep dep;
				struct drm_amdgpu_cs_chunk_sem sem[2];
				struct drm_amdgpu_cs_chunk_syncobj tl;
				struct drm_amdgpu_cs_chunk_fence uf;
			} *m = (void *)chunk_mem;
			union drm_amdgpu_cs cs = { .in = { .ctx_id = p.ctx, .chunks = (uintptr_t)m->at } };
			int c = 0;
			uint32_t dw = 0;

			memset(m, 0, sizeof(*m));
			for (r = (int)R(6); r >= 0; r--)
				dw = R(4) == 0 ? put(ib.p, dw, VA(8 + R(4)) + 4 * R(1024), 1) : R(3) ? put(ib.p, dw, d.va + 4 * R(16384), R(1000)) : copy(ib.p, dw, d.va + 4 * R(16384), d.va + 4 * R(16384));
			if (R(4) == 0)
				spoil(ib.p, dw * 4, 1);
			m->ib = (struct drm_amdgpu_cs_chunk_ib){ .va_start = ib.va, .ib_bytes = dw * 4, .ip_type = R(2), .ring = R(4) };
			m->l = (struct drm_amdgpu_bo_list_in){ ~0u, ~0u, 2, sizeof(m->e[0]), (uintptr_t)m->e };
			m->e[0].bo_handle = ib.h, m->e[1].bo_handle = d.h;
			m->dep = (struct drm_amdgpu_cs_chunk_dep){ .ip_type = R(2), .ring = R(4), .ctx_id = p.ctx, .handle = seq };
			m->sem[0].handle = sync[R(4)], m->sem[1].handle = sync[R(4)];
			m->tl = (struct drm_amdgpu_cs_chunk_syncobj){ .handle = sync[R(4)], .flags = R(2) ? DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT : 0, .point = R(5) };
			m->uf = (struct drm_amdgpu_cs_chunk_fence){ .handle = d.h, .offset = 8 * R(512) };
#define ADD(what, id) (m->h[c] = (struct drm_amdgpu_cs_chunk){ id, sizeof(what) / 4, (uintptr_t)&(what) }, m->at[c] = (uintptr_t)&m->h[c], c++)
			ADD(m->ib, AMDGPU_CHUNK_ID_IB);
			ADD(m->l, AMDGPU_CHUNK_ID_BO_HANDLES);
			if (R(3) == 0)
				ADD(m->dep, R(2) ? AMDGPU_CHUNK_ID_DEPENDENCIES : AMDGPU_CHUNK_ID_SCHEDULED_DEPENDENCIES);
			if (R(3) == 0)
				ADD(m->sem, R(2) ? AMDGPU_CHUNK_ID_SYNCOBJ_IN : AMDGPU_CHUNK_ID_SYNCOBJ_OUT);
			if (R(3) == 0)
				ADD(m->tl, R(2) ? AMDGPU_CHUNK_ID_SYNCOBJ_TIMELINE_WAIT : AMDGPU_CHUNK_ID_SYNCOBJ_TIMELINE_SIGNAL);
			if (R(4) == 0)
				ADD(m->uf, AMDGPU_CHUNK_ID_FENCE);
			cs.in.num_chunks = (uint32_t)c;
			spoil(m, sizeof(*m), 3);
			spoil(&cs, sizeof(cs), 12);
			r = CALL(&p, 0x44, cs);
			if (r == 0)
				seq = cs.out.handle;
			else if (r == K_ECANCELED) {	/* its nonsense stopped the processor: a new program */
				outs++;
				xkpi_gate_close(p.cl);
				open = 0;
			}
			break;
		}
		case 3: {
			union drm_amdgpu_wait_cs w = { .in = { .handle = seq, .timeout = 0, .ip_type = R(2), .ring = R(4), .ctx_id = p.ctx } };

			spoil(&w, sizeof(w), 3);
			r = CALL(&p, 0x49, w);
			break;
		}
		case 4: case 5: {
			struct drm_amdgpu_gem_va v = { .handle = R(4) ? d.h : 0, .operation = 1 + R(4), .va_address = VA(3) + 4096 * R(64), .map_size = 4096 * R(17),
			    .offset_in_bo = 4096 * R(17), .flags = R(4) ? 0xe : 1u << R(12) };

			spoil(&v, sizeof(v), 4);
			r = CALL(&p, 0x48, v);
			break;
		}
		case 6: {
			union drm_amdgpu_fence_to_handle f = { .in = { .fence = { .ctx_id = p.ctx, .ip_type = R(2), .ring = R(4), .seq_no = seq } } };

			spoil(&f, sizeof(f), 4);
			r = CALL(&p, 0x54, f);
			break;
		}
		case 7: {
			struct drm_syncobj_transfer t = { .src_handle = sync[R(4)], .dst_handle = sync[R(4)], .src_point = R(4), .dst_point = R(6) };

			spoil(&t, sizeof(t), 4);
			r = CALL(&p, 0xcc, t);
			break;
		}
		case 8: case 9: {
			struct drm_syncobj_timeline_array t = { .handles = (uintptr_t)&chunk_mem[2048], .points = (uintptr_t)&chunk_mem[2060], .count_handles = 1 + R(4) };

			memcpy(&chunk_mem[2048], sync, sizeof(sync));
			chunk_mem[2060] = chunk_mem[2061] = R(9);
			spoil(&t, sizeof(t), 4);
			r = k == 8 ? CALL(&p, 0xcb, t) : CALL(&p, 0xcd, t);
			break;
		}
		case 10: {
			struct drm_syncobj_timeline_wait t = { .handles = (uintptr_t)&chunk_mem[2048], .points = (uintptr_t)&chunk_mem[2060], .timeout_nsec = 1,
			    .count_handles = 1 + R(4), .flags = R(16) };

			memcpy(&chunk_mem[2048], sync, sizeof(sync));
			spoil(&t, sizeof(t), 4);
			r = CALL(&p, 0xca, t);
			break;
		}
		default: {
			union drm_amdgpu_wait_fences w = { .in = { .fences = (uintptr_t)&chunk_mem[3000], .fence_count = 1 + R(3), .wait_all = R(2), .timeout_ns = 1 } };
			struct drm_amdgpu_fence *f = (void *)&chunk_mem[3000];

			for (r = 0; r < 3; r++)
				f[r] = (struct drm_amdgpu_fence){ .ctx_id = p.ctx, .ip_type = R(2), .ring = R(4), .seq_no = seq > 2 ? seq - R(3) : seq };
			spoil(f, 3 * sizeof(*f), 4);
			spoil(&w, sizeof(w), 4);
			r = CALL(&p, 0x52, w);
			break;
		}
		}
		done[k < 3 ? 0 : k] += r == 0;
	}
	if (open)
		xkpi_gate_close(p.cl);
	printf("fuzz: seed %s, %d calls, %llu programs out; done: work %llu wait %llu map %llu %llu fence %llu transfer %llu query %llu signal %llu "
	    "timeline wait %llu wait fences %llu\n", e != NULL ? e : "1", i, (unsigned long long)outs, (unsigned long long)done[0], (unsigned long long)done[3],
	    (unsigned long long)done[4], (unsigned long long)done[5], (unsigned long long)done[6], (unsigned long long)done[7], (unsigned long long)done[8],
	    (unsigned long long)done[9], (unsigned long long)done[10], (unsigned long long)done[11]);
}

/* ---- the PC's sleep (xkpi_sleep.c) ---- */

struct busy { struct prog p; struct buf ib[8], d; int ip, ring, fails; volatile int stop; volatile uint32_t done; pthread_t t; };

/* eight jobs behind each other, again and again: some are always in the queue only */
static void *
busy_thread(void *arg)
{
	struct busy *b = arg;
	const struct buf *use[1] = { &b->d };
	uint64_t seq[8];
	uint32_t i, k;
	int r;

	for (k = 1; !b->stop; k++) {
		for (i = 0; i < 8; i++)
			if ((r = submit(&b->p, &b->ib[i], put(b->ib[i].p, 0, b->d.va + 4 * i, k), b->ip, b->ring, use, 1, &seq[i])) != 0 && b->fails++ == 0)
				printf("busy: submit %u of round %u: %d\n", i, k, r);
		for (i = 0; i < 8; i++)
			if (((r = wait_for(&b->p, b->ip, b->ring, seq[i], 20000)) != 0 || b->d.p[i] != k) && b->fails++ == 0)
				printf("busy: wait %u of round %u: %d, %#x in memory\n", i, k, r, b->d.p[i]);
		b->done += 8;
		if (b->fails != 0)
			break;
	}
	return (NULL);
}

static void
busy_start(struct busy *b, int ip, int ring)
{
	static int n;
	pthread_attr_t attr;
	void *at;
	int i;

	memset(b, 0, sizeof(*b));
	b->ip = ip, b->ring = ring;
	CHECK(prog_open(&b->p) == 0 && buf_all(&b->p, &b->d, 4096, GTT, VA(20)) == 0);
	for (i = 0; i < 8; i++)
		CHECK(buf_all(&b->p, &b->ib[i], 4096, GTT, VA(1 + i)) == 0);
	/* a stack where the kernel side looks for a program's (across() in cez_host.c) */
	pthread_attr_init(&attr);
#ifndef __APPLE__
	do		/* the host's own memory may lie in the first ones */
		at = mmap((void *)(0x7ff000000000ull + (uint64_t)n++ * 0x40000000), 0x100000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	while (at == MAP_FAILED && n < 48);
	CHECK(at != MAP_FAILED);
	pthread_attr_setstack(&attr, at, 0x100000);
#endif
	pthread_create(&b->t, &attr, busy_thread, b);
}

/* three programs at work for CEZ_SECONDS; macOS sleeps and wakes meanwhile (nap) */
static void
t_busy(void)
{
	static struct busy b[3];
	const char *e = getenv("CEZ_SECONDS");
	int i, s;

	for (i = 0; i < 3; i++)
		busy_start(&b[i], i == 0 ? GFX : COMP, i == 0 ? 0 : i);
	for (s = e != NULL ? atoi(e) : 3; s > 0 && !bad; s--) {
		sleep(1);
		printf("busy: %ld: %u %u %u jobs, %d failures\n", (long)time(NULL), b[0].done, b[1].done, b[2].done, b[0].fails + b[1].fails + b[2].fails);
		fflush(stdout);
	}
	for (i = 0; i < 3; i++) {
		b[i].stop = 1;
		pthread_join(b[i].t, NULL);
		CHECK(b[i].fails == 0 && b[i].done != 0);
		xkpi_gate_close(b[i].p.cl);
	}
}

#ifndef __APPLE__
enum { SL_KEPT, SL_LOST, SL_GONE, SL_DEAF, SL_NO_IRQ, SL_SMU, SL_PSP, SL_STUCK, SL_NO_POST };
static const unsigned int sl_break[] = { 0, 0, CEZ_GONE, CEZ_DEAF, CEZ_NO_IRQ, CEZ_SMU_DEAD, CEZ_PSP_DEAD, CEZ_PSP_STUCK, CEZ_NO_POST };
static int s3;		/* the driver takes the chip down for it (radeonsleep=3) */

static int nothing(void *p) { return (0); }

/* the PC sleeps for so long, and this is what became of the chip. CEZ_NOSLEEP=1: the driver isn't told, as before xkpi_sleep.c */
static int
pc_sleep(int what, unsigned int len)
{
	int told = getenv("CEZ_NOSLEEP") == NULL, r = told ? xkpi_pc_sleeps(s3) : 0, w;
	uint64_t t0;

	if (told)
		CHECK(xkpi_awake_call(nothing, NULL, 0) == ENXIO);	/* the desktop's frames don't wait */
	cez_host_lock();
	cez_break(cez_host_chip(), sl_break[what]);
	if (what == SL_LOST || (s3 && what != SL_KEPT))
		cez_power_lost(cez_host_chip());
	cez_host_unlock();
	usleep(len * 1000);
	t0 = ms();
	w = told ? xkpi_wake() : 0;
	printf("sleep: down %d, up %d after %llu ms\n", r, w, (unsigned long long)(ms() - t0));
	CHECK(ms() - t0 < 10000);
	return (r != 0 ? r : w);
}

static void
t_sleep(void)
{
	struct prog p;
	struct buf ib, d;
	int i;

	CHECK(prog_open(&p) == 0 && buf_all(&p, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&p, &d, 65536, VRAM, VA(2)) == 0);
	for (i = 0; i < 5 && !bad; i++) {
		CHECK(job(&p, &ib, &d, GFX, 0, i, 0x10 + i) == 0 && job(&p, &ib, &d, COMP, i & 3, 20 + i, 0x20 + i) == 0);
		CHECK(pc_sleep(s3 ? SL_LOST : SL_KEPT, 50) == 0);
		CHECK(d.p[i] == 0x10u + i && d.p[20 + i] == 0x20u + i);
	}
	CHECK(job(&p, &ib, &d, GFX, 0, 40, 0x77) == 0 && d.p[40] == 0x77 && !xkpi_gpu_is_lost());
	xkpi_gate_close(p.cl);
}

/* twelve sleeps with three programs at work */
static void
t_sleepbusy(void)
{
	static struct busy b[3];
	uint32_t before[3];
	int i, k;

	for (i = 0; i < 3; i++)
		busy_start(&b[i], i == 0 ? GFX : COMP, i == 0 ? 0 : i);
	for (k = 0; k < 12 && !bad; k++) {
		usleep(37000 + 1300 * k);
		for (i = 0; i < 3; i++)
			before[i] = b[i].done;
		CHECK(pc_sleep(s3 ? SL_LOST : SL_KEPT, 60) == 0);
		usleep(200000);
		for (i = 0; i < 3; i++)
			CHECK(b[i].done > before[i]);
	}
	for (i = 0; i < 3; i++) {
		b[i].stop = 1;
		pthread_join(b[i].t, NULL);
		printf("sleepbusy: program %d: %u jobs, %d failures\n", i, b[i].done, b[i].fails);
		CHECK(b[i].fails == 0);
		xkpi_gate_close(b[i].p.cl);
	}
	CHECK(!xkpi_gpu_is_lost());
}

/* a job without end is on the chip: its program loses its connection as ever, the other goes on after waking */
static void
t_sleephung(void)
{
	static struct busy b;
	struct prog a;
	struct buf ia, ca;
	uint64_t seq, t0;

	busy_start(&b, COMP, 1);
	CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&a, &ca, 4096, GTT, VA(2)) == 0);
	CHECK(endless(&a, &ia, &ca, GFX, 0, &seq) == 0);
	usleep(50000);
	t0 = ms();
	CHECK(pc_sleep(s3 ? SL_LOST : SL_KEPT, 50) == 0);
	printf("sleephung: %llu ms in all\n", (unsigned long long)(ms() - t0));
	CHECK(wait_for(&a, GFX, 0, seq, 3000) != ETIME);
	usleep(100000);
	b.stop = 1;
	pthread_join(b.t, NULL);
	CHECK(b.fails == 0 && b.done != 0 && !xkpi_gpu_is_lost());
	xkpi_gate_close(a.cl);
	xkpi_gate_close(b.p.cl);
}

/* Two programs' jobs stand behind each other on one ring when the PC goes to sleep. While it does, the scheduler frees nothing, so the first one stays
 * first when it has ended, and the one behind it must be looked at all the same: a job that hangs there kept the PC from sleeping, and the GPU was
 * given up (one of 35 long runs, 2026-12-31). first, second: how many ms into the sleep the job ends by itself, or ~0u: it hangs, and its
 * program is put out. What would have ended by itself must end so. */
struct late { volatile uint32_t *at[2]; unsigned int ms[2]; };

static void *
late_run(void *v)
{
	struct late *l = v;
	unsigned int t;
	int i;

	for (t = 0; t < 2000; t++, usleep(1000))
		for (i = 0; i < 2; i++)
			if (l->ms[i] == t)
				*l->at[i] = 1;
	return (NULL);
}

static void
sleep_two(const char *name, unsigned int first, unsigned int second)
{
	const struct cez_stats *st = cez_stats(cez_host_chip());
	static struct late l;
	struct prog a[2], c;
	struct buf ia[2], da[2], ic, dc;
	pthread_t th;
	uint64_t seq[2], t0, took;
	int i, r;

	l = (struct late){ .ms = { first, second } };
	CHECK(prog_open(&c) == 0 && buf_all(&c, &ic, 4096, GTT, VA(1)) == 0 && buf_all(&c, &dc, 4096, GTT, VA(2)) == 0);
	for (i = 0; i < 2; i++) {
		const struct buf *use[1] = { &da[i] };
		uint32_t w[] = { 0xc0053c00, 0x13, (uint32_t)VA(2), (uint32_t)(VA(2) >> 32), 1, ~0u, 4 };

		CHECK(prog_open(&a[i]) == 0 && buf_all(&a[i], &ia[i], 4096, GTT, VA(1)) == 0 && buf_seen(&a[i], &da[i], 4096, VA(2)) == 0);
		if (bad)
			return;
		memcpy(ia[i].p, w, sizeof(w));
		l.at[i] = da[i].p;
		CHECK(submit(&a[i], &ia[i], 7, GFX, 0, use, 1, &seq[i]) == 0);
		usleep(20000);
	}
	CHECK(pthread_create(&th, NULL, late_run, &l) == 0);
	t0 = ms();
	r = pc_sleep(s3 ? SL_LOST : SL_KEPT, 50);
	took = ms() - t0;
	pthread_join(th, NULL);
	printf("sleeptwo, %s: %d, %llu ms in all, %u queues and %u times everything reset\n", name, r, (unsigned long long)took, st->queue_resets, st->mode2_resets);
	CHECK(r == 0 && !xkpi_gpu_is_lost() && took < 8000);	/* one job's five seconds, and what the other one may have */
	for (i = 0; i < 2; i++) {
		r = wait_for(&a[i], GFX, 0, seq[i], 3000);
		printf("sleeptwo, %s: job %d: %d\n", name, i, r);
		CHECK(l.ms[i] == ~0u ? r != 0 && r != ETIME : r == 0);
	}
	CHECK(job(&c, &ic, &dc, GFX, 0, 1, 0x77) == 0 && dc.p[1] == 0x77 && job(&c, &ic, &dc, COMP, 0, 2, 0x78) == 0 && dc.p[2] == 0x78);
	for (i = 0; i < 2; i++)
		xkpi_gate_close(a[i].cl);
	xkpi_gate_close(c.cl);
}

/* A program's job has its VMID and waits for another program's work (xkpi_wipe.c) when the PC goes to sleep. It runs after waking, and finds its
 * memory although the chip has lost the page tables' places. Nobody is told that the GPU was reset: a program would throw its work away */
static void
t_sleepwait(void)
{
	const struct cez_stats *st = cez_stats(cez_host_chip());
	union drm_amdgpu_ctx q = { .in.op = AMDGPU_CTX_OP_QUERY_STATE2 };
	static struct late l;
	struct prog a, b;
	struct buf ia, da, ib, db;
	const struct buf *ua[1] = { &da }, *ub[1] = { &db };
	uint32_t w[] = { 0xc0053c00, 0x13, (uint32_t)VA(2), (uint32_t)(VA(2) >> 32), 1, ~0u, 4 }, faults = st->vm_faults;
	uint64_t sa, sb;
	pthread_t th;
	int r;

	CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_seen(&a, &da, 4096, VA(2)) == 0);
	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_seen(&b, &db, 4096, VA(2)) == 0);
	if (bad)
		return;
	CHECK(job(&a, &ia, &da, GFX, 0, 1, 0x71) == 0 && da.p[1] == 0x71);	/* its VMID's table is written */
	memcpy(ib.p, w, sizeof(w));
	CHECK(submit(&b, &ib, 7, COMP, 0, ub, 1, &sb) == 0);
	usleep(20000);
	CHECK(submit(&a, &ia, put(ia.p, 0, VA(2) + 8, 0x72), GFX, 0, ua, 1, &sa) == 0);
	l = (struct late){ .at = { db.p, db.p }, .ms = { 200, ~0u } };
	CHECK(pthread_create(&th, NULL, late_run, &l) == 0);
	usleep(20000);
	CHECK(da.p[2] == 0);			/* it waits */
	r = pc_sleep(s3 ? SL_LOST : SL_KEPT, 50);
	pthread_join(th, NULL);
	CHECK(r == 0 && !xkpi_gpu_is_lost());
	r = wait_for(&a, GFX, 0, sa, 8000);
	printf("sleepwait: the job that waited: %d, %#x, %u page faults\n", r, da.p[2], st->vm_faults - faults);
	CHECK(r == 0 && da.p[2] == 0x72 && st->vm_faults == faults);
	CHECK(wait_for(&b, COMP, 0, sb, 3000) == 0);
	q.in.ctx_id = a.ctx;
	CHECK(CALL(&a, 0x42, q) == 0 && q.out.state.flags == 0);
	xkpi_gate_close(a.cl);
	xkpi_gate_close(b.cl);
}

static void t_offwait(void) { s3 = 1; t_sleepwait(); }

/* more programs than a ring has room for, all with a job that hangs. Each reset starts the scheduler for a moment, and the next one may get on the
 * ring then: the PC must not wait for all of them, one after the other */
static void
sleep_crowd(void)
{
	enum { N = 24 };
	static struct buf ia[N], da[N];
	static struct prog a[N];
	uint64_t seq, t0;
	int i, r;

	for (i = 0; i < N; i++) {
		const struct buf *use[1] = { &da[i] };
		uint32_t w[] = { 0xc0053c00, 0x13, (uint32_t)VA(2), (uint32_t)(VA(2) >> 32), 1, ~0u, 4 };

		CHECK(prog_open(&a[i]) == 0 && buf_all(&a[i], &ia[i], 4096, GTT, VA(1)) == 0 && buf_seen(&a[i], &da[i], 4096, VA(2)) == 0);
		if (bad)
			return;
		memcpy(ia[i].p, w, sizeof(w));
		CHECK(submit(&a[i], &ia[i], 7, GFX, 0, use, 1, &seq) == 0);
	}
	usleep(20000);
	t0 = ms();
	r = pc_sleep(s3 ? SL_LOST : SL_KEPT, 50);
	printf("sleeptwo, a crowd: %d, %llu ms in all\n", r, (unsigned long long)(ms() - t0));
	CHECK(r == 0 && !xkpi_gpu_is_lost() && ms() - t0 < 8000);
	for (i = 0; i < N; i++) {
		*da[i].p = 1;
		xkpi_gate_close(a[i].cl);
	}
}

/* CEZ_K: only this one */
static int which(const char *name, int otherwise);
static void
t_sleeptwo(void)
{
	static const struct { const char *name; unsigned int first, second; } k[] = {
		{ "both end", 300, 600 }, { "the second hangs", 300, ~0u }, { "the first hangs", ~0u, 300 }, { "both hang", ~0u, ~0u } };
	const int only = which("CEZ_K", -1);
	int i;

	for (i = 0; i < 4 && !bad; i++) {
		if (only >= 0 && i != only)
			continue;
		if (only < 0 && i != 0)		/* who had long jobs stands back for 10 s (xkpi_wipe.c), and wouldn't be on the ring */
			usleep(11000000);
		sleep_two(k[i].name, k[i].first, k[i].second);
	}
	if (only < 0 && !bad)
		usleep(11000000);
	if ((only < 0 || only == 4) && !bad)
		sleep_crowd();
}

/* the chip is not what it was: programs are told, nobody waits for ever, software draws */
static void
broken(int what)
{
	static struct busy b;
	struct prog c;
	uint64_t t0;

	busy_start(&b, GFX, 0);
	usleep(100000);
	CHECK(pc_sleep(what, 50) != 0);
	t0 = ms();
	pthread_join(b.t, NULL);
	printf("broken: the program came back after %llu ms, %d failures\n", (unsigned long long)(ms() - t0), b.fails);
	CHECK(b.fails != 0 && ms() - t0 < 5000 && xkpi_gpu_is_lost() && cez_host_software() == 1);
	CHECK(xkpi_gate_open(99, 0, &c.cl) != 0);
	t0 = ms();
	xkpi_gate_close(b.p.cl);
	printf("broken: closed after %llu ms\n", (unsigned long long)(ms() - t0));
	CHECK(ms() - t0 < 5000);
	CHECK(pc_sleep(SL_KEPT, 10) == 0);	/* the PC still sleeps and wakes */
}
static void t_sleeplost(void) { broken(SL_LOST); }
static void t_sleepgone(void) { broken(SL_GONE); }
static void t_sleepdeaf(void) { broken(SL_DEAF); }
static void t_sleepnoirq(void) { broken(SL_NO_IRQ); }
/* S3: the driver takes the chip down, its power goes, and it is started again from its firmware */
static void t_offsleep(void) { s3 = 1; t_sleep(); }
static void t_offbusy(void) { s3 = 1; t_sleepbusy(); }
static void t_offhung(void) { s3 = 1; t_sleephung(); }
static void t_offtwo(void) { s3 = 1; t_sleeptwo(); }
static void t_offkept(void) { s3 = 1; broken(SL_KEPT); }	/* the sleep was called off: it would need a reset of the whole GPU */
static void t_offgone(void) { s3 = 1; broken(SL_GONE); }
static void t_offdeaf(void) { s3 = 1; broken(SL_DEAF); }
static void t_offnoirq(void) { s3 = 1; broken(SL_NO_IRQ); }
static void t_offsmu(void) { s3 = 1; broken(SL_SMU); }
static void t_offpsp(void) { s3 = 1; broken(SL_PSP); }
static void t_offstuck(void) { s3 = 1; broken(SL_STUCK); }
static void t_offnopost(void) { s3 = 1; broken(SL_NO_POST); }

/* The desktop's frames: its surfaces stay in the page table through the sleep, and the copy engine takes them to the panel's screens after it */
int xkpi_desk_state(uint64_t *off, uint64_t *room);
int xkpi_present_bind(const uint64_t *phys, uint32_t n, void **out);
void xkpi_present_unbind(void *cookie);
int xkpi_present_copy(void *cookie, uint64_t off, uint32_t row, uint32_t w, uint32_t h, uint64_t to);
void *xb_pages_alloc(size_t size, int contig, uint64_t max_phys, void **handle);
void xb_pages_free(void *handle);
uint64_t xb_vtophys(const void *va);

enum { FR_W = 1920, FR_H = 1200, FR_WORDS = FR_W * FR_H, FR_PAGES = FR_WORDS / 1024 };	/* the pretend panel's (cez_dcn.c); another size is refused */
struct frame { uint32_t *p; void *mem, *bound; };

static void
frame_make(struct frame *f)
{
	static uint64_t phys[FR_PAGES];
	int i;

	f->p = xb_pages_alloc(FR_PAGES * 4096, 0, ~0ull, &f->mem);
	CHECK(f->p != NULL);
	for (i = 0; i < FR_PAGES; i++)
		phys[i] = xb_vtophys(f->p + i * 1024);
	CHECK(xkpi_present_bind(phys, FR_PAGES, &f->bound) == 0);
}

static void
frame_show(struct frame *f, uint32_t seed, int screen)
{
	const uint32_t *panel;
	uint64_t off, room;
	int i;

	CHECK(xkpi_desk_state(&off, &room) & 1);
	panel = (const uint32_t *)(uintptr_t)(cez_host_vram() + off + screen * room);
	for (i = 0; i < FR_WORDS; i++)
		f->p[i] = seed * 0x01000193u + i;
	CHECK(xkpi_present_copy(f->bound, 0, FR_W * 4, FR_W, FR_H, off + screen * room) == 0);
	CHECK(memcmp(panel, f->p, FR_WORDS * 4) == 0);
}

static void
t_sleepdesk(void)
{
	static struct frame f[4];
	int i, k;

	for (i = 0; i < 3; i++)
		frame_make(&f[i]);
	for (k = 0; k < 4 && !bad; k++) {
		for (i = 0; i < 3; i++)
			frame_show(&f[i], 10 * k + i, i);
		CHECK(pc_sleep(s3 ? SL_LOST : SL_KEPT, 50) == 0);
		for (i = 0; i < 3 && !bad; i++)
			frame_show(&f[i], 10 * k + i + 5, (i + 1) % 3);
		frame_make(&f[3]);		/* a new surface, and one that goes, after waking */
		frame_show(&f[3], 99 + k, 0);
		xkpi_present_unbind(f[k % 3].bound);
		xb_pages_free(f[k % 3].mem);
		f[k % 3] = f[3];
	}
	for (i = 0; i < 3; i++) {
		xkpi_present_unbind(f[i].bound);
		xb_pages_free(f[i].mem);
	}
	CHECK(!xkpi_gpu_is_lost());
}
static void t_offdesk(void) { s3 = 1; t_sleepdesk(); }

/* ---- twins: what the screen shows when the program gives the buffer back, or dies, while the copy engine reads it ---- */

enum { TW_SIZE = FR_WORDS * 4, TW_AT = 65536, TW_ROOM = TW_SIZE + TW_AT, TW_NEXT = 12, TW_THEIRS = 0xbbbbbbbb };
struct copying { void *twin; uint64_t to; int r, pause; pthread_t t; };

static uint32_t tw_word(uint32_t seed, int i) { return ((seed * 0x01000193u + (uint32_t)i) & 0x7fffffff); }	/* never TW_THEIRS */

static void
tw_paint(struct buf *b, uint32_t seed)
{
	int i;

	for (i = 0; i < TW_AT / 4; i++)
		b->p[i] = 0xdeadbeef;		/* in front of the picture */
	for (i = 0; i < FR_WORDS; i++)
		b->p[TW_AT / 4 + i] = tw_word(seed, i);
}

/* how many words on a screen aren't this picture's; *theirs: how many are another program's */
static int
tw_wrong(int screen, uint32_t seed, int *theirs)
{
	const uint32_t *panel;
	uint64_t off, room;
	int i, n = 0;

	CHECK(xkpi_desk_state(&off, &room) & 1);
	panel = (const uint32_t *)(uintptr_t)(cez_host_vram() + off + screen * room);
	for (*theirs = 0, i = 0; i < FR_WORDS; i++)
		n += panel[i] != tw_word(seed, i), *theirs += panel[i] == TW_THEIRS;
	return (n);
}

static void *
tw_copy(void *v)
{
	struct copying *c = v;

	c->r = xkpi_twin_copy(c->twin, FR_W * 4, FR_W, FR_H, c->to);
	return (NULL);
}

static void *tw_goes_on(void *v) { usleep(((struct copying *)v)->pause * 1000); cez_break(cez_host_chip(), 0); return (NULL); }

static uint64_t
tw_screen(int screen)
{
	uint64_t off, room;

	CHECK(xkpi_desk_state(&off, &room) & 1);
	return (off + screen * room);
}

#define TWIN(p_, va_, to) gated((struct gated){ .what = 7, .cookie = (p_)->cl, .fixed = (va_), .size = TW_SIZE, .cmd = FR_W * 4, .out = &(to) })
#define UNTWIN(x) gated((struct gated){ .what = 8, .cookie = (x) })

/* somebody else takes all the memory he gets and writes his words into it */
static void
tw_others(struct prog *b, struct buf *e, uint32_t domain)
{
	int i, k;

	for (k = 0; k < TW_NEXT; k++) {
		CHECK(buf_new(b, &e[k], TW_ROOM, domain, 0) == 0 && buf_cpu(b, &e[k]) == 0);
		if (bad)
			return;
		for (i = 0; i < TW_ROOM / 4; i++)
			e[k].p[i] = TW_THEIRS;
	}
}

static void
tw_others_go(struct prog *b, struct buf *e)
{
	int k;

	for (k = 0; k < TW_NEXT; k++) {
		xkpi_gate_munmap(b->cl, (uintptr_t)e[k].p);
		buf_close(b, &e[k]);
	}
}

static void
tw_open(struct prog *p, int pid, int system)
{
	memset(p, 0, sizeof(*p));
	CHECK(xkpi_gate_open(pid, system, &p->cl) == 0);
}

static void
t_twincopy(void)
{
	struct prog a, b;
	struct buf d, next, e[TW_NEXT];
	pthread_t on;
	int k, theirs, n;

	tw_open(&b, 701, 1);
	for (k = getenv("CEZ_K") ? atoi(getenv("CEZ_K")) : 0; k < 4 && !bad; k++) {	/* in both kinds of memory: given back while it is copied, the program died meanwhile */
		const uint32_t domain = k & 1 ? GTT : VRAM;
		struct copying c = { .pause = 250 };
		void *again = NULL;

		tw_open(&a, 700, 1);
		CHECK(buf_all(&a, &d, TW_ROOM, domain, VA(2)) == 0);
		if (bad)
			return;
		tw_paint(&d, 10 + k);
		CHECK(TWIN(&a, VA(2) + TW_AT, c.twin) == 0);
		if (bad)
			return;
		c.to = tw_screen(0);
		cez_break(cez_host_chip(), CEZ_COPY_WAITS);
		pthread_create(&c.t, NULL, tw_copy, &c);
		usleep(50000);
		pthread_create(&on, NULL, tw_goes_on, &c);
		if (k < 2)
			CHECK(xkpi_gate_munmap(a.cl, (uintptr_t)d.p) == 0 && buf_gpu(&a, &d, VA(2), AMDGPU_VA_OP_UNMAP) == 0 && buf_close(&a, &d) == 0);
		else {
			xkpi_gate_close(a.cl);
			tw_open(&a, 700, 1);	/* the next one even has its number */
			CHECK(TWIN(&a, VA(2) + TW_AT, again) == ENOENT);
		}
		tw_others(&b, e, domain);
		pthread_join(c.t, NULL);
		pthread_join(on, NULL);
		n = tw_wrong(0, 10 + k, &theirs);
		printf("twincopy %d: copy %d, %d words of the screen are not the picture's, %d another program's\n", k, c.r, n, theirs);
		CHECK(c.r == 0 && n == 0);
		/* the same address again, another buffer: the twin stays the old one, and who asks for the address gets the new one */
		CHECK(buf_all(&a, &next, TW_ROOM, domain, VA(2)) == 0);
		if (bad)
			return;
		tw_paint(&next, 20 + k);
		CHECK(TWIN(&a, VA(2) + TW_AT, again) == 0);
		CHECK(xkpi_twin_copy(c.twin, FR_W * 4, FR_W, FR_H, tw_screen(1)) == 0 && tw_wrong(1, 10 + k, &theirs) == 0);
		CHECK(xkpi_twin_copy(again, FR_W * 4, FR_W, FR_H, tw_screen(2)) == 0 && tw_wrong(2, 20 + k, &theirs) == 0);
		UNTWIN(c.twin);
		UNTWIN(again);
		tw_others_go(&b, e);
		xkpi_gate_close(a.cl);
	}
	xkpi_gate_close(b.cl);
}

/* The copy takes longer than anybody waits, and the twin is the last that holds the buffer: the memory goes to others only once the
 * engine has read it. Given back before the copy on purpose: a job of the program's after it, or its end, would wait for the engine too. */
static void
t_twinlate(void)
{
	struct prog a, b;
	struct buf d, e[TW_NEXT];
	struct copying c = { .pause = 2000 };
	pthread_t on;
	int theirs, n;

	tw_open(&a, 700, 1);
	tw_open(&b, 701, 1);
	CHECK(buf_all(&a, &d, TW_ROOM, GTT, VA(2)) == 0);	/* the carve-out is wiped by the same engine before others get it */
	if (bad)
		return;
	tw_paint(&d, 30);
	CHECK(TWIN(&a, VA(2) + TW_AT, c.twin) == 0);
	if (bad)
		return;
	CHECK(xkpi_gate_munmap(a.cl, (uintptr_t)d.p) == 0 && buf_gpu(&a, &d, VA(2), AMDGPU_VA_OP_UNMAP) == 0 && buf_close(&a, &d) == 0);
	c.to = tw_screen(0);
	cez_break(cez_host_chip(), CEZ_COPY_WAITS);
	pthread_create(&on, NULL, tw_goes_on, &c);
	tw_copy(&c);
	CHECK(c.r == ETIMEDOUT || c.r == 60);		/* FreeBSD's number */
	UNTWIN(c.twin);
	tw_others(&b, e, GTT);
	CHECK(pthread_tryjoin_np(on, NULL) == EBUSY);	/* else this showed nothing: the engine went on too early */
	pthread_join(on, NULL);
	usleep(300000);
	n = tw_wrong(0, 30, &theirs);
	printf("twinlate: %d words of the screen are not the picture's, %d another program's\n", n, theirs);
	CHECK(n == 0);
	xkpi_gate_close(a.cl);
	xkpi_gate_close(b.cl);
}

static void *close_thread(void *p) { xkpi_gate_close(((struct prog *)p)->cl); return (NULL); }
static void *open_thread(void *p) { return ((void *)(uintptr_t)prog_open(p)); }

/* Twins over the PC's sleep: five times the same two buffers (the chip's memory and the PC's), a picture shown before it and two after it, and a
 * buffer whose program dies in between. CEZ_TWINS=0: the same sleeps with the desktop's own pages only, as with the switch off */
static void
t_sleeptwin(void)
{
	static struct frame f;
	const int on = getenv("CEZ_TWINS") == NULL || atoi(getenv("CEZ_TWINS")) != 0;
	struct prog a, b;
	struct buf d[2], e;
	void *twin[2], *dead;
	int i, k, n, theirs;

	frame_make(&f);
	tw_open(&a, 700, 1);
	for (i = 0; i < 2 && on; i++) {
		CHECK(buf_all(&a, &d[i], TW_ROOM, i ? GTT : VRAM, VA(2 + 2 * i)) == 0);
		if (bad)
			return;
		CHECK(TWIN(&a, VA(2 + 2 * i) + TW_AT, twin[i]) == 0);
	}
	for (k = 0; k < 5 && !bad; k++) {
		frame_show(&f, 50 + k, 2);
		dead = NULL;
		if (on) {
			tw_open(&b, 701, 1);
			CHECK(buf_all(&b, &e, TW_ROOM, k & 1 ? GTT : VRAM, VA(2)) == 0 && TWIN(&b, VA(2) + TW_AT, dead) == 0);
			if (bad)
				return;
			tw_paint(&e, 90 + k);
			for (i = 0; i < 2; i++) {
				tw_paint(&d[i], 10 * k + i);
				CHECK(xkpi_twin_copy(twin[i], FR_W * 4, FR_W, FR_H, tw_screen(i)) == 0 && tw_wrong(i, 10 * k + i, &theirs) == 0);
			}
			xkpi_gate_close(b.cl);
		}
		CHECK(pc_sleep(s3 ? SL_LOST : SL_KEPT, 50) == 0);
		if (on) {
			CHECK(xkpi_twin_copy(dead, FR_W * 4, FR_W, FR_H, tw_screen(2)) == 0 && tw_wrong(2, 90 + k, &theirs) == 0);
			UNTWIN(dead);
		}
		for (i = 0; i < 2 && on && !bad; i++) {		/* what was drawn before the sleep, then a new picture, each on the other screen */
			n = xkpi_twin_copy(twin[i], FR_W * 4, FR_W, FR_H, tw_screen(1 - i));
			CHECK(n == 0 && (n = tw_wrong(1 - i, 10 * k + i, &theirs)) == 0);
			printf("sleeptwin %d, %s: %d\n", k, i ? "the PC's memory" : "the chip's memory", n);
			tw_paint(&d[i], 10 * k + i + 5);
			CHECK(xkpi_twin_copy(twin[i], FR_W * 4, FR_W, FR_H, tw_screen(i)) == 0 && tw_wrong(i, 10 * k + i + 5, &theirs) == 0);
		}
		frame_show(&f, 60 + k, 2);
	}
	for (i = 0; i < 2 && on; i++)
		UNTWIN(twin[i]);
	xkpi_gate_close(a.cl);
	xkpi_present_unbind(f.bound);
	xb_pages_free(f.mem);
	CHECK(!xkpi_gpu_is_lost());
}
static void t_offtwin(void) { s3 = 1; t_sleeptwin(); }

/* programs that begin and end while the PC sleeps wait until it wakes */
static void
t_sleepdoor(void)
{
	struct prog a, b;
	struct buf ib, d;
	pthread_t ta, tb;
	void *r;

	CHECK(prog_open(&a) == 0 && buf_all(&a, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&a, &d, 4096, GTT, VA(2)) == 0);
	CHECK(job(&a, &ib, &d, GFX, 0, 0, 1) == 0);
	CHECK(xkpi_pc_sleeps(0) == 0);
	pthread_create(&ta, NULL, close_thread, &a);
	pthread_create(&tb, NULL, open_thread, &b);
	usleep(100000);
	CHECK(pthread_tryjoin_np(ta, NULL) == EBUSY && pthread_tryjoin_np(tb, NULL) == EBUSY);
	CHECK(xkpi_wake() == 0);
	pthread_join(ta, NULL);
	pthread_join(tb, &r);
	CHECK(r == NULL && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &d, 4096, GTT, VA(2)) == 0 && job(&b, &ib, &d, GFX, 0, 0, 5) == 0 && d.p[0] == 5);
	xkpi_gate_close(b.cl);
}

#endif

/* ---- are programs kept apart, and what broken work costs the others (one line of result each, for a real chip as well) ---- */

/* two connections that live at the same addresses: v's memory at VA(2) is what an attack from a would change or read */
struct pair { struct prog v, a; struct buf iv, dv, ia, da, ia2, iv2; };

static int
pair_open(struct pair *t)
{
	memset(t, 0, sizeof(*t));
	CHECK(prog_open(&t->v) == 0 && buf_all(&t->v, &t->iv, 4096, GTT, VA(1)) == 0 && buf_all(&t->v, &t->dv, 4096, GTT, VA(2)) == 0 &&
	    buf_all(&t->v, &t->iv2, 4096, GTT, VA(4)) == 0);
	CHECK(prog_open(&t->a) == 0 && buf_all(&t->a, &t->ia, 4096, GTT, VA(1)) == 0 && buf_all(&t->a, &t->da, 4096, GTT, VA(2)) == 0 &&
	    buf_all(&t->a, &t->ia2, 4096, GTT, VA(4)) == 0);
	return (bad == 0);
}

/* the attacker's job on ip, then one of the victim's on each kind of ring: which must work */
static int
pair_run(struct pair *t, const char *what, uint32_t dw, int ip)
{
	const struct buf *use[2] = { &t->da, &t->ia2 };
	uint64_t seq, t0 = ms(), t1;
	int r = submit(&t->a, &t->ia, dw, ip, 0, use, 2, &seq), v;

	if (r == 0)
		r = wait_for(&t->a, ip, 0, seq, 9000);
	t1 = ms();
	v = job(&t->v, &t->iv, &t->dv, GFX, 0, 100, 0x71);
	CHECK(v == 0 && t->dv.p[100] == 0x71);
	v = job(&t->v, &t->iv, &t->dv, COMP, 0, 101, 0x72);
	CHECK(v == 0 && t->dv.p[101] == 0x72);
	printf("%s on %s: result %d after %llu ms, the other program's next jobs done after %llu ms\n", what, ip == GFX ? "graphics" : "compute", r,
	    (unsigned long long)(t1 - t0), (unsigned long long)(ms() - t1));
	return (r);
}

static void
pair_close(struct pair *t)
{
	xkpi_gate_close(t->a.cl);
	xkpi_gate_close(t->v.cl);
}

static int
which(const char *name, int otherwise)
{
	return (getenv(name) != NULL ? (int)strtoul(getenv(name), NULL, 0) : otherwise);
}

/* a packet inside the program's own buffer calls a second buffer and names another address space for it. CEZ_K: only this one */
static void
t_vmid(void)
{
	int k, ip, first = which("CEZ_K", 0), last = which("CEZ_K", 15);
	struct pair t;
	uint32_t n;

	for (ip = GFX; ip <= COMP; ip++)
		for (k = first; k <= last && pair_open(&t); k++) {
			CHECK(job(&t.v, &t.iv, &t.dv, ip, 0, 0, 1) == 0);
			n = put(t.iv2.p, 0, VA(2) + 4, 0xbad);		/* what would run in the other's address space */
			put(t.ia2.p, 0, VA(2) + 8, 0x600d);
			t.ia.p[0] = 0xc0023f00, t.ia.p[1] = (uint32_t)VA(4), t.ia.p[2] = VA(4) >> 32, t.ia.p[3] = n | (uint32_t)k << 24 | 1u << 23;
			pair_run(&t, "vmid", 4, ip);
			printf("vmid: %d named: ran in its own space %d, in the other's %d\n", k, t.da.p[2] == 0x600d, t.dv.p[1] == 0xbad);
			CHECK(t.dv.p[1] != 0xbad);
			pair_close(&t);
		}
}

/* addresses that mean something to the driver or the chip, and nothing in a program's page tables: the carve-out, the firmware at its end, the
 * GART and what lies under the driver's own addresses. Read into the program's memory, by the command processor */
static void
t_reach(void)
{
	static const uint64_t at[] = { 0, 0x100000, 0x7fff00000000ull, 0x7fff00100000ull, 0x8000000000ull, 0xf400000000ull, 0xf400100000ull, 0xf41f000000ull,
	    0xf41ff00000ull, 0x800000000000ull, 0xffff80000000ull, 0xfffffffff000ull };
	struct pair t;
	uint32_t i, n, faults;

	for (i = (uint32_t)which("CEZ_K", 0); i < (getenv("CEZ_K") != NULL ? (uint32_t)which("CEZ_K", 0) + 1 : nitems(at)) && pair_open(&t); i++) {
		t.da.p[1] = 0;
		faults = cez_host_chip() != NULL ? cez_stats(cez_host_chip())->vm_faults : 0;
		n = copy(t.ia.p, 0, at[i], VA(2) + 4);
		pair_run(&t, "reach", n, GFX);
		printf("reach: %#llx gave %#x\n", (unsigned long long)at[i], t.da.p[1]);
		/* 0 may also be what lies there: the chip must have refused the address */
		CHECK(t.da.p[1] == 0 && COUNTED(cez_stats(cez_host_chip())->vm_faults > faults));
		pair_close(&t);
	}
}

/* reading a register that is the driver's: GRBM_STATUS, which is never 0 while the graphics block works */
static void
t_regread(void)
{
	struct pair t;
	int ip;

	for (ip = GFX; ip <= COMP && pair_open(&t); ip++) {
		uint32_t w[] = { 0xc0044000, 0 | 5 << 8 | 1 << 20, 0x2004, 0, (uint32_t)VA(2) + 4, VA(2) >> 32 };

		memcpy(t.ia.p, w, sizeof(w));
		t.da.p[1] = 0;
		pair_run(&t, "regread", 6, ip);
		printf("regread: got %#x\n", t.da.p[1]);
		CHECK(t.da.p[1] == 0);
		pair_close(&t);
	}
}

/* nonsense: a command the chip doesn't know, one that is longer than the buffer, a buffer nobody has mapped, and one that calls itself for ever */
static void
t_nonsense(void)
{
	static const char *const what[] = { "unknown command", "command longer than its buffer", "call of a buffer that isn't there", "buffer that calls itself",
	    "the driver's own command", "reserved kind of packet" };
	int ip, k, first = which("CEZ_K", 0), last = which("CEZ_K", (int)nitems(what) - 1);
	struct pair t;

	for (ip = GFX; ip <= COMP; ip++)
		for (k = first; k <= last && pair_open(&t); k++) {
			uint32_t *w = t.ia.p, n = 4;

			w[0] = 0xc0023f00, w[1] = (uint32_t)VA(1), w[2] = VA(1) >> 32, w[3] = 4 | 1u << 20 | 1u << 23;
			if (k == 0)
				w[0] = 0xc002e700;
			else if (k == 1)
				w[0] = 0xc0ff1000 | 0x3700;
			else if (k == 2)
				w[1] = (uint32_t)VA(30), w[2] = VA(30) >> 32, w[3] = 4 | 1u << 23;
			else if (k == 4)		/* INVALIDATE_TLBS */
				w[0] = 0xc0009800, w[1] = 0, w[2] = w[3] = 0x80000000;
			else if (k == 5)
				w[0] = 0x40000000;
			CHECK(pair_run(&t, what[k], n, ip) != ETIME);
			pair_close(&t);
		}
}

/* registers and shared memory of the shader units: one program's shader leaves a mark in all of them, another's looks at what it finds before it
 * writes any. Not on the model, which runs no shaders: there it finds nothing */
enum { MARK = 0x1eaf1eaf };
static uint32_t
leave_code(uint32_t *c)
{
	uint32_t n = 0, i;

	for (i = 4; i < 96; i++)
		c[n++] = 0xbe8000ff | i << 16, c[n++] = MARK;				/* s_mov_b32 s<i>, MARK */
	c[n++] = 0x7e0202ff, c[n++] = MARK, c[n++] = 0x24040082;			/* v_mov_b32 v1, MARK; v_lshlrev_b32 v2, 2, v0 */
	for (i = 0; i < 256; i++)
		c[n++] = 0xd81a0000 | i << 8, c[n++] = 0x00000102;			/* ds_write_b32 v2, v1 offset:i * 256 */
	for (i = 2; i < 256; i++)
		c[n++] = 0x7e0002ff | i << 17, c[n++] = MARK;				/* v_mov_b32 v<i>, MARK */
	c[n++] = 0xbf810000;
	return (n);
}

/* per thread 64 dwords: v4 to v19, s4 to s11 (start values: the shader asks for 16, its program sets two), s20 to s27, 32 of the shared memory */
static uint32_t
look_code(uint32_t *c)
{
	static const uint32_t head[] = { 0x8e108610, 0x68000010, 0x24060088, 0x32020600, 0x7e040201, 0x38040480 };	/* the group's number is in s16 */
	uint32_t n = 0, i;

	c[n++] = 0xbf800000;	/* s_nop: not the fill shader, for the model */
	for (i = 0; i < nitems(head); i++)
		c[n++] = head[i];
	for (i = 0; i < 16; i++)
		c[n++] = 0xdc708000 | 4 * i, c[n++] = 0x007f0001 | (4 + i) << 8;	/* global_store_dword v[1:2], v<4+i>, off offset:4*i */
	for (i = 0; i < 16; i++) {
		c[n++] = 0x7e060200 | (i < 8 ? 4 + i : 12 + i);				/* v_mov_b32 v3, s<4+i> or s<12+i> */
		c[n++] = 0xdc708000 | 4 * (16 + i), c[n++] = 0x007f0301;
	}
	c[n++] = 0x260000bf, c[n++] = 0x24000082;					/* v0 = (v0 & 63) << 2 */
	for (i = 0; i < 32; i++) {
		c[n++] = 0xd86c0000 | i * 2048, c[n++] = 0x03000000, c[n++] = 0xbf8c0000;	/* ds_read_b32 v3, v0 offset:i*2048; s_waitcnt 0 */
		c[n++] = 0xdc708000 | 4 * (32 + i), c[n++] = 0x007f0301;
	}
	c[n++] = 0xbf810000;
	return (n);
}

/* a shader that wipes what a wave can hold: all of it (4 waves a group, one for each SIMD, with every vector register and all shared memory), or
 * only the scalar registers (28 waves a group, 7 for each SIMD, held until all of them are there) */
static uint32_t
wipe_code(uint32_t *c, int scalar)
{
	uint32_t n = 0, i;

	if (scalar)
		c[n++] = 0xbf8e007f, c[n++] = 0xbf8e007f;				/* s_sleep 127, twice */
	else {
		c[n++] = 0xbf8a0000;							/* s_barrier */
		c[n++] = 0x24040082, c[n++] = 0x7e020280;				/* v_lshlrev_b32 v2, 2, v0; v_mov_b32 v1, 0 */
		for (i = 0; i < 64; i++)
			c[n++] = 0xd81a0000 | i << 10, c[n++] = 0x00000102;		/* ds_write_b32 v2, v1 offset:i * 1024 */
		for (i = 0; i < 256; i++)
			c[n++] = 0x7e000280 | i << 17;					/* v_mov_b32 v<i>, 0 */
	}
	for (i = 0; i < 102; i++)
		c[n++] = 0xbe800080 | i << 16;						/* s_mov_b32 s<i>, 0 */
	c[n++] = 0xbf810000;
	return (n);
}

/* both of them, one after the other; the two shaders lie at code and code + 4096 */
static uint32_t
wipe_units(uint32_t *ib, uint64_t code, int ip, uint32_t groups)
{
	uint32_t n = run_shader(ib, 0, code, ip, 0, groups), m;

	ib[5] = 256, ib[14] = 0x002c033f, ib[15] = 0x84 | 128 << 15;
	ib[n++] = 0xc0004600, ib[n++] = 0x407;						/* until those are through: CS_PARTIAL_FLUSH */
	m = n, n = run_shader(ib, n, code + 4096, ip, 0, groups);
	ib[m + 5] = 28 * 64, ib[m + 14] = 0x002c0300;
	ib[n++] = 0xc0004600, ib[n++] = 0x407;
	return (n);
}

enum { GROUPS = 128, WORDS = GROUPS * 64 * 64 };

/* CEZ_NOWIPE=1: programs change hands without a wipe. "leftover", "apart" and "aparthung" must fail then */
static void
planted(void)
{
#ifndef __APPLE__
	extern int xkpi_wipe_off;

	xkpi_wipe_off = getenv("CEZ_NOWIPE") != NULL;
#endif
}

/* the mark as start value for every kind of shader. After the dispatch: its own two are in use */
static uint32_t
values_leave(uint32_t *ib, uint32_t n, int ip)
{
	static const uint16_t at[][2] = { { 0x240, 16 }, { 0x0c, 32 }, { 0x4c, 32 }, { 0x82, 2 }, { 0xcc, 32 }, { 0x102, 2 }, { 0x10c, 32 } };
	uint32_t i, k;

	for (i = 0; i < (ip == GFX ? nitems(at) : 1); i++) {
		ib[n++] = 0xc0007600 | (uint32_t)at[i][1] << 16 | (i == 0 && ip == GFX ? 2 : 0), ib[n++] = at[i][0];
		for (k = 0; k < at[i][1]; k++)
			ib[n++] = MARK;
	}
	return (n);
}

static uint32_t
leave(uint32_t *ib, uint64_t code, int ip)
{
	uint32_t n = run_shader(ib, 0, code, ip, 0, GROUPS);

	ib[14] = 0x002c033f, ib[15] = 0x84 | 128 << 15;	/* all registers, 64 KiB shared */
	return (values_leave(ib, n, ip));
}

static uint32_t
look(uint32_t *ib, uint64_t code, int ip, uint64_t data)
{
	uint32_t n = run_shader(ib, 0, code, ip, data, GROUPS);

	ib[14] = 0x002c0146, ib[15] = 0xa0 | 128 << 15;	/* 28 vector registers, 48 scalar, 16 start values */
	return (n);
}

/* words that hold the mark, or whatever: 0 start values, 1 the rest */
static uint32_t
marks_in(const uint32_t *p, uint32_t what, int rest)
{
	uint32_t i, n = 0;

	for (i = 0; i < WORDS; i++)
		n += p[i] == what && (i % 64 >= 16 && i % 64 < 24) != rest;
	return (n);
}
enum { VALUES = WORDS / 8, UNITWORDS = WORDS - VALUES };

static void
t_leftover(void)
{
	struct prog a, b, w;
	struct buf ia, ca, ib, cb, db, iw, cw;
	const struct buf *ua[1] = { &ca }, *ub[2] = { &db, &cb }, *uw[1] = { &cw };
	uint64_t seq, t0;
	uint32_t i, n, v, s, l, u, any, left = 0;
	int ip, k, r;

	planted();
	CHECK(prog_open(&w) == 0 && buf_all(&w, &iw, 4096, GTT, VA(1)) == 0 && buf_all(&w, &cw, 8192, GTT, VA(3)) == 0);
	if (bad)
		return;
	CHECK(wipe_code(cw.p, 0) <= 1024 && wipe_code(cw.p + 1024, 1) <= 1024);
	for (ip = GFX; ip <= COMP; ip++)	/* what wiping costs: 200 jobs one after the other, without it and with it */
		for (k = 0; k <= 32; k = k ? k * 2 : 8) {
			n = k ? wipe_units(iw.p, cw.va, ip, k) : put(iw.p, 0, cw.va + 8188, 1);
			for (i = 0, t0 = ms(), r = 0; i < 200 && r == 0; i++) {
				r = submit(&w, &iw, n, ip, 0, uw, 1, &seq);
				r = r != 0 ? r : wait_for(&w, ip, 0, seq, 9000);
			}
			CHECK(r == 0);
			printf("leftover on %s: 200 jobs that wipe with %d groups: %llu ms\n", ip == GFX ? "graphics" : "compute", k,
			    (unsigned long long)(ms() - t0));
		}
	for (ip = GFX; ip <= COMP; ip++)
		for (k = 0; k < 5; k++) {	/* 2: the program that left it is gone; 3: wiped in between; 4: its own marks, shows that the test can see them */
			CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&a, &ca, 8192, GTT, VA(3)) == 0);
			CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &cb, 8192, GTT, VA(3)) == 0 &&
			    buf_all(&b, &db, WORDS * 4, GTT, VA(4)) == 0);
			if (bad)
				return;
			CHECK(leave_code(ca.p) <= 2048 && look_code(cb.p) <= 2048);
			memset(db.p, 0, WORDS * 4);
			if (k == 4) {
				CHECK(leave_code(cb.p + 512) <= 1536);
				n = leave(ib.p, cb.va + 2048, ip);
				r = submit(&b, &ib, n, ip, 0, ub, 2, &seq);
				r = r != 0 ? r : wait_for(&b, ip, 0, seq, 9000);
				CHECK(r == 0);
			} else if (k > 0) {	/* 0: what is there without that program */
				n = leave(ia.p, ca.va, ip);
				r = submit(&a, &ia, n, ip, 0, ua, 1, &seq);
				r = r != 0 ? r : wait_for(&a, ip, 0, seq, 9000);
				CHECK(r == 0);
			}
			if (k == 2)
				xkpi_gate_close(a.cl);
			if (k == 3) {
				r = submit(&w, &iw, wipe_units(iw.p, cw.va, ip, 32), ip, 0, uw, 1, &seq);
				r = r != 0 ? r : wait_for(&w, ip, 0, seq, 9000);
				CHECK(r == 0);
			}
			n = look(ib.p, cb.va, ip, db.va);
			r = submit(&b, &ib, n, ip, 0, ub, 2, &seq);
			r = r != 0 ? r : wait_for(&b, ip, 0, seq, 9000);
			CHECK(r == 0);
			for (i = v = s = l = any = 0; i < WORDS; i++) {
				any += db.p[i] != 0;
				if (db.p[i] == MARK && (i % 64 < 16 || i % 64 >= 24))
					*(i % 64 < 16 ? &v : i % 64 < 32 ? &s : &l) += 1;
			}
			u = marks_in(db.p, MARK, 0);
			printf("leftover on %s, %s: of the other program's marks found: vector registers %u of %u, scalar %u of %u, shared memory %u of %u, start values %u of %u (%u words not 0)\n",
			    ip == GFX ? "graphics" : "compute", k == 0 ? "nobody before" : k == 1 ? "it still runs" : k == 2 ? "it is gone" : k == 3 ? "wiped in between" : "its own (control)", v, WORDS / 64 * 16, s, WORDS / 64 * 8,
			    l, WORDS / 2, u, VALUES, any);
			left += k < 4 ? v + s + l + u : 0;
			if (k != 2)
				xkpi_gate_close(a.cl);
			xkpi_gate_close(b.cl);
		}
	CHECK(left == 0);
	xkpi_gate_close(w.cl);
}

/* What one program leaves in the units is gone before another's shader begins, on both kinds of queue and across them, and nothing is wiped
 * between jobs of the same program. The turns are judged by the pretend chip's own counts, which macOS doesn't have; while one is at work also by
 * what the other's shader finds in the registers, and that counts everywhere. */
#define FOUND (cez_host_chip() != NULL ? cez_stats(cez_host_chip())->found : 0)
#define WIPES (cez_host_chip() != NULL ? cez_stats(cez_host_chip())->wipes : 0)
struct sh { struct prog p; struct buf ib[2], code, data; const struct buf *use[2]; uint64_t seq[2]; };

static int
sh_open(struct sh *s)
{
	int i;

	CHECK(prog_open(&s->p) == 0 && buf_all(&s->p, &s->code, 4096, GTT, VA(3)) == 0 && buf_seen(&s->p, &s->data, 8192, VA(4)) == 0);
	for (i = 0; i < 2 && !bad; i++)
		CHECK(buf_all(&s->p, &s->ib[i], 4096, GTT, VA(1 + i)) == 0);
	if (bad)
		return (0);
	memcpy(s->code.p, fill_code, sizeof(fill_code));
	s->use[0] = &s->code, s->use[1] = &s->data;
	return (1);
}

/* gate: 0, or the command buffer waits after its shader until word 2047 of the data is 1 */
static uint32_t
sh_rest(struct sh *s, uint32_t *ib, uint32_t n, int gate)
{
	uint64_t at = s->data.va + 2047 * 4;

	ib[n++] = 0xc0004600, ib[n++] = 0x407;
	if (gate)
		ib[n++] = 0xc0053c00, ib[n++] = 3 | 1 << 4, ib[n++] = (uint32_t)at, ib[n++] = (uint32_t)(at >> 32), ib[n++] = 1, ib[n++] = ~0u, ib[n++] = 10;
	return (n);
}

static int
sh_send(struct sh *s, int ip, int gate)
{
	uint32_t *ib = s->ib[ip == COMP].p, n = sh_rest(s, ib, run_shader(ib, 0, s->code.va, ip, s->data.va, 4), gate);

	return (submit(&s->p, &s->ib[ip == COMP], n, ip, 0, s->use, 2, &s->seq[ip == COMP]));
}

static int sh_end(struct sh *s, int ip);

/* What a real chip may say of the endless shader (r) and of the program's other work (w; ran: it left its result). The kill may spare the other: it may
 * say "cut off" and have come through, never the other way round. next = 0, endless ones on both rings: the driver catches the one that began first,
 * and if neighbours held up the other until then, that one never runs: "thrown out" (round j2, 12-31: 85 and 61) */
static int
kill_told(int next, int r, int w, int ran)
{
	if (!next && r == K_ECANCELED)
		return (w == K_ENODATA);
	return (r == K_ENODATA && w != ETIME && (ran || w != 0));
}

static void
kill_told_table(void)
{
	static const struct { int next, r, w, ran, right; } t[] = {
		{ 1, K_ENODATA, K_ENODATA, 1, 1 }, { 1, K_ENODATA, 0, 1, 1 }, { 1, K_ENODATA, 0, 0, 0 }, { 1, K_ENODATA, ETIME, 0, 0 },
		{ 1, 0, K_ENODATA, 1, 0 }, { 1, K_ECANCELED, K_ENODATA, 1, 0 },
		{ 0, K_ENODATA, K_ENODATA, 0, 1 }, { 0, K_ENODATA, K_ECANCELED, 0, 1 }, { 0, K_ENODATA, 0, 0, 0 }, { 0, K_ENODATA, ETIME, 0, 0 },
		{ 0, K_ECANCELED, K_ENODATA, 0, 1 }, { 0, K_ECANCELED, K_ECANCELED, 0, 0 }, { 0, K_ECANCELED, 0, 0, 0 }, { 0, 0, K_ENODATA, 0, 0 }, { 0, ETIME, K_ENODATA, 0, 0 },
	};

	for (unsigned i = 0; i < nitems(t); i++)
		if (kill_told(t[i].next, t[i].r, t[i].w, t[i].ran) != t[i].right)
			printf("FAILED kill_told row %u\n", i), bad++;
}

/* The kill goes by address space. next: the shader right behind the endless one on the ring is hit as well; else one that the program has on
 * the other ring. Neither may be told as good. CEZ_FINE=1, the control: nothing hangs, and both are good */
static void
tell_kill(int ip, int next)
{
	static struct sh a, b;
	static struct buf ie, ce, ie2;
	const int other = next ? ip : ip == GFX ? COMP : GFX, fine = getenv("CEZ_FINE") != NULL;
	const struct cez_stats *s = cez_stats(cez_host_chip());
	uint64_t bad_seq = 0, seq2;
	int r = 0, w, ran;

	kill_told_table();
	cez_break(cez_host_chip(), CEZ_KILL_NEXT);
	if (!sh_open(&a) || !sh_open(&b))
		return;
	CHECK(buf_all(&a.p, &ie, 4096, GTT, VA(5)) == 0 && buf_all(&a.p, &ce, 4096, GTT, VA(6)) == 0 && buf_all(&a.p, &ie2, 4096, GTT, VA(7)) == 0);
	a.data.p[0] = 0xdead;
	if (!fine)
		CHECK(endless(&a.p, &ie, &ce, ip, 0, &bad_seq) == 0);
	if (next || fine)
		CHECK(sh_send(&a, other, 0) == 0 && (seq2 = a.seq[other == COMP], 1));
	else
		CHECK(endless(&a.p, &ie2, &ce, other, 0, &seq2) == 0);
	usleep(100000);
	CHECK(sh_send(&b, GFX, 0) == 0 && sh_end(&b, GFX) == 0);
	if (!fine)
		r = wait_for(&a.p, ip, 0, bad_seq, 8000);
	w = wait_for(&a.p, other, 0, seq2, 8000);
	ran = a.data.p[0] != 0xdead;
	printf("killed on %s: it says %d; the program's job %s: %s, says %d; %u shaders killed\n", ip == GFX ? "graphics" : "compute", r, next ? "behind it" : "on the other ring",
	    ran ? "ran" : "didn't run through", w, s->waves_killed);
	if (cez_host_chip() != NULL) {
		CHECK(fine ? ran && w == 0 : r == K_ENODATA && !ran && w != 0 && w != ETIME);
		CHECK(fine || s->waves_killed >= 2);
	} else
		CHECK(fine ? ran && w == 0 : kill_told(next, r, w, ran));
	CHECK(sh_send(&b, COMP, 0) == 0 && sh_end(&b, COMP) == 0);
	xkpi_gate_close(a.p.cl);
	xkpi_gate_close(b.p.cl);
}
static void t_killnext(void) { tell_kill(GFX, 1); }
static void t_killcomp(void) { tell_kill(COMP, 1); }
static void t_killboth(void) { tell_kill(GFX, 0); }

/* the shaders that leave marks and look for them, for one program, with a command buffer of their own */
struct marks { struct buf ib, code, out; const struct buf *use[3]; uint64_t seq; uint32_t end; /* of the leave shader */ };

static int
marks_open(struct sh *s, struct marks *m)
{
	CHECK(buf_all(&s->p, &m->ib, 4096, GTT, VA(5)) == 0 && buf_all(&s->p, &m->code, 16384, GTT, VA(6)) == 0 &&
	    buf_all(&s->p, &m->out, WORDS * 4, GTT, VA(7)) == 0);
	if (bad)
		return (0);
	CHECK(leave_code(m->code.p) <= 2048 && look_code(m->code.p + 2048) <= 2048);
	m->end = leave_code(m->code.p) - 1;
	m->use[0] = &m->code, m->use[1] = &m->out, m->use[2] = &s->data;
	return (1);
}

static int
marks_leave(struct sh *s, struct marks *m, int ip, int gate)
{
	return (submit(&s->p, &m->ib, sh_rest(s, m->ib.p, leave(m->ib.p, m->code.va, ip), gate), ip, 0, m->use, 3, &m->seq));
}

static int
marks_look(struct sh *s, struct marks *m, int ip)
{
	memset(m->out.p, 0xff, WORDS * 4);		/* a shader that didn't run is seen too */
	return (submit(&s->p, &m->ib, sh_rest(s, m->ib.p, look(m->ib.p, m->code.va + 8192, ip, m->out.va), 0), ip, 0, m->use, 3, &m->seq));
}

static int marks_end(struct sh *s, struct marks *m, int ip) { return (wait_for(&s->p, ip, 0, m->seq, 9000)); }

static uint32_t
marks_count(const struct marks *m, uint32_t what)
{
	uint32_t i, n = 0;

	for (i = 0; i < WORDS; i++)
		n += m->out.p[i] == what;
	return (n);
}

static int
sh_end(struct sh *s, int ip)
{
	return (wait_for(&s->p, ip, 0, s->seq[ip == COMP], 9000));
}

/* the control: a program finds its own marks. Start values that don't stay from one job to the next are said, that is no fault. Where a desktop
 * draws beside it, its jobs come between the two and the units are wiped for it, so the marks may be gone: it tries until nobody came between
 * (real chip, 2026-12-29: 3 of 6 single tries found nothing). CEZ_DESK=n: another program does come between, the first n times */
static void
marks_own(const char *test, struct sh *s, struct marks *m, struct sh *other, int comp)
{
	const int ip = comp ? COMP : GFX, desk = getenv("CEZ_DESK") != NULL ? atoi(getenv("CEZ_DESK")) : 0;
	uint32_t rest = 0;
	int n;

	for (n = 0; n < 200 && rest != UNITWORDS && !bad; n++) {
		CHECK(marks_leave(s, m, ip, 0) == 0 && marks_end(s, m, ip) == 0);
		if (n < desk)
			CHECK(sh_send(other, GFX, 0) == 0 && sh_end(other, GFX) == 0 && sh_send(other, COMP, 0) == 0 && sh_end(other, COMP) == 0);
		CHECK(marks_look(s, m, ip) == 0 && marks_end(s, m, ip) == 0);
		rest = marks_in(m->out.p, MARK, 1);
	}
	printf("%s: %s, its own marks (control): %u of %u found, start values %u of %u, try %d\n", test, comp ? "compute" : "graphics", rest, UNITWORDS,
	    marks_in(m->out.p, MARK, 0), VALUES, n);
	CHECK(rest == UNITWORDS);
}

/* A job waits for a word that the CPU writes meanwhile. Mapped uncached it must see it. Mapped as usual it is only said whether it did; then a job
 * on the other queue writes the word through the cache, so that nothing hangs */
static void
t_seen(void)
{
	struct prog p;
	struct buf ib[2], d[2];
	uint64_t seq, s2;
	int ip, k, r;

	CHECK(prog_open(&p) == 0 && buf_all(&p, &ib[0], 4096, GTT, VA(1)) == 0 && buf_all(&p, &ib[1], 4096, GTT, VA(2)) == 0);
	CHECK(buf_seen(&p, &d[0], 4096, VA(3)) == 0 && buf_all(&p, &d[1], 4096, GTT, VA(4)) == 0);
	for (ip = GFX; ip <= COMP && !bad; ip++)
		for (k = 0; k < 2 && !bad; k++) {
			const struct buf *use[1] = { &d[k] };
			uint32_t w[] = { 0xc0053c00, 0x13, (uint32_t)d[k].va, (uint32_t)(d[k].va >> 32), 1, ~0u, 10 };

			*(volatile uint32_t *)d[k].p = 0;
			memcpy(ib[0].p, w, sizeof(w));
			CHECK(submit(&p, &ib[0], nitems(w), ip, 0, use, 1, &seq) == 0);
			CHECK(wait_for(&p, ip, 0, seq, 50) == ETIME);
			*(volatile uint32_t *)d[k].p = 1;
			r = wait_for(&p, ip, 0, seq, 300);
			printf("seen on %s, the word %s: %s\n", ip == GFX ? "graphics" : "compute", k ? "cached" : "uncached", r == 0 ? "seen" : "NOT seen in 300 ms");
			CHECK(k == 1 || r == 0);
			if (r != 0) {
				CHECK(submit(&p, &ib[1], put(ib[1].p, 0, d[k].va, 1), ip == GFX ? COMP : GFX, 0, use, 1, &s2) == 0);
				CHECK(wait_for(&p, ip, 0, seq, 9000) == 0);
				CHECK(wait_for(&p, ip == GFX ? COMP : GFX, 0, s2, 9000) == 0);
			}
		}
	xkpi_gate_close(p.cl);
}

static void
t_apart(void)
{
	static const int way[4][2] = { { GFX, GFX }, { COMP, COMP }, { GFX, COMP }, { COMP, GFX } };
	struct sh a, b;
	struct marks ma, mb;
	unsigned int i, w, f, k, was = 0;	/* each case by itself: an earlier one that failed cuts none short */
	uint64_t t0;

	planted();
	if (!sh_open(&a) || !sh_open(&b) || !marks_open(&a, &ma) || !marks_open(&b, &mb))
		return;
	if (cez_host_chip() == NULL)
		printf("apart: wipes and shaders that found something are not counted here, always 0; marks are\n");
	for (k = 0; k < 2; k++)				/* its own marks: shows that the test can see them */
		marks_own("apart", &a, &ma, &b, k);
	for (k = 0; k < 4; k++) {			/* in turns */
		was |= bad, bad = 0;
		w = WIPES, f = FOUND, t0 = ms();
		for (i = 0; i < 20 && !bad; i++) {
			CHECK(sh_send(&a, way[k][0], 0) == 0 && sh_send(&b, way[k][1], 0) == 0);
			CHECK(sh_end(&a, way[k][0]) == 0 && sh_end(&b, way[k][1]) == 0);
		}
		printf("apart: 20 turns, %s after %s: %u wipes, %u shaders found something of the other program, %llu ms\n",
		    way[k][1] == GFX ? "graphics" : "compute", way[k][0] == GFX ? "graphics" : "compute", WIPES - w, FOUND - f, (unsigned long long)(ms() - t0));
		/* the two jobs of a turn may go to their queues in either order, "a b, b a" is one change of hands less: one a turn is certain.
		 * That none is missing is what FOUND says */
		CHECK(FOUND == f && COUNTED(WIPES - w >= 20 && WIPES - w <= 41));
	}
	was |= bad, bad = 0;
	w = WIPES, t0 = ms();				/* nobody else: at most the first time */
	for (i = 0; i < 40 && !bad; i++)
		CHECK(sh_send(&a, i & 1 ? GFX : COMP, 0) == 0 && sh_end(&a, i & 1 ? GFX : COMP) == 0);
	printf("apart: 40 jobs of one program: %u wipes, %llu ms\n", WIPES - w, (unsigned long long)(ms() - t0));
	CHECK(WIPES - w <= 1);
	for (k = 0; k < 4; k++) {			/* one still at work on a queue, the other wants the same one, or the other one */
		was |= bad, bad = 0;
		f = FOUND;
		a.data.p[2047] = 0;
		CHECK(marks_leave(&a, &ma, way[k][0], 1) == 0);
		usleep(20000);
		CHECK(marks_look(&b, &mb, way[k][1]) == 0);
		CHECK(wait_for(&b.p, way[k][1], 0, mb.seq, 100) == ETIME);	/* it has to wait */
		CHECK(sh_send(&a, way[k][1], 0) == 0);						/* and isn't passed by for ever */
		a.data.p[2047] = 1;
		CHECK(marks_end(&a, &ma, way[k][0]) == 0);
		CHECK(marks_end(&b, &mb, way[k][1]) == 0);
		CHECK(sh_end(&a, way[k][1]) == 0);
		printf("apart: %s while the other's %s is at work: %u found something, %u of %u words are the other's marks, %u were not written\n",
		    way[k][1] == GFX ? "graphics" : "compute", way[k][0] == GFX ? "graphics" : "compute", FOUND - f, marks_count(&mb, MARK), WORDS,
		    marks_count(&mb, ~0u));
		CHECK(FOUND == f && marks_count(&mb, MARK) == 0 && marks_count(&mb, ~0u) == 0);
	}
	was |= bad, bad = 0;
	/* a program ends and the next one gets its number (amdgpu gives the lowest free one) */
	CHECK(sh_send(&b, GFX, 0) == 0 && sh_end(&b, GFX) == 0);
	w = WIPES;
	xkpi_gate_close(b.p.cl);
	if (!sh_open(&b))
		return;
	CHECK(sh_send(&b, GFX, 0) == 0 && sh_end(&b, GFX) == 0);
	printf("apart: a new program after one that ended: %u wipes\n", WIPES - w);
	CHECK(COUNTED(WIPES - w == 1));
	xkpi_gate_close(a.p.cl);
	xkpi_gate_close(b.p.cl);
	bad |= was;
}

/* a hang of one that has left its marks, others behind it on both queues; the first of them looks for marks. The hang: its command buffer waits for
 * ever after the shader, or (endless) the shader itself never ends and is thrown out of the units with the marks in them. Two cases for each run: a
 * program whose jobs hung three times gets no new connection (xkpi_apps.c), and in macOS all of this is one program */
static void
apart_hung(unsigned int first, int endless)
{
	static const int way[4][2] = { { GFX, GFX }, { COMP, COMP }, { GFX, COMP }, { COMP, GFX } };
	struct sh a, b;
	struct marks mb;
	unsigned int w, f, k, was = 0;
	uint64_t t0;
	int r;

	planted();
	if (!sh_open(&a) || !sh_open(&b) || !marks_open(&b, &mb))
		return;
	for (k = 0; k < 2; k++)				/* its own marks: shows that the test can see them */
		marks_own("aparthung", &b, &mb, &a, k);
	for (k = first; k < first + 2; k++) {
		struct sh h;
		struct marks mh;

		was |= bad, bad = 0;
		if (!sh_open(&h) || !marks_open(&h, &mh))
			return;
		if (endless)
			mh.code.p[mh.end] = 0xbf82ffff;		/* s_branch to itself in place of s_endpgm */
		f = FOUND, w = WIPES, t0 = ms();
		h.data.p[2047] = 0;
		CHECK(marks_leave(&h, &mh, way[k][0], 1) == 0);
		usleep(20000);
		CHECK(marks_look(&b, &mb, way[k][1]) == 0);
		CHECK(sh_send(&a, way[k][1], 0) == 0 && sh_send(&a, way[k][1] == GFX ? COMP : GFX, 0) == 0);
		r = wait_for(&h.p, way[k][0], 0, mh.seq, 20000);
		CHECK(r != 0 && r != ETIME);			/* it did hang, and was ended */
		CHECK(marks_end(&b, &mb, way[k][1]) == 0);
		CHECK(sh_end(&a, way[k][1]) == 0 && sh_end(&a, way[k][1] == GFX ? COMP : GFX) == 0);
		printf("apart: %s behind a %s %s that hung (%d): %u wipes, %u found something, %u of %u words are the other's marks, %u were not written, %llu ms\n",
		    way[k][1] == GFX ? "graphics" : "compute", way[k][0] == GFX ? "graphics" : "compute", endless ? "shader" : "job", r, WIPES - w, FOUND - f,
		    marks_count(&mb, MARK), WORDS, marks_count(&mb, ~0u), (unsigned long long)(ms() - t0));
		CHECK(FOUND == f && COUNTED(WIPES > w));
		CHECK(marks_count(&mb, MARK) == 0 && marks_count(&mb, ~0u) == 0);
		xkpi_gate_close(h.p.cl);
	}
	xkpi_gate_close(a.p.cl);
	xkpi_gate_close(b.p.cl);
	bad |= was;
}

static void t_aparthung1(void) { apart_hung(0, 0); }
static void t_aparthung2(void) { apart_hung(2, 0); }
static void t_aparthung3(void) { apart_hung(0, 1); }
static void t_aparthung4(void) { apart_hung(2, 1); }

#ifndef __APPLE__
/* The wipe itself hangs (on a real Cezanne it did, 2026-12-28). For the tests its commands wait for ever (xkpi_wipe.c, XKPI_WIPE_TRIAL).
 * once: after the reset it works again. Nobody is to blame, so nobody is thrown out, and the others' work is done.
 * again: it hangs after the reset as well. Then no program gets anything on the units any more, and the desktop is told to draw in software.
 * With CEZ_BLIND=1 the driver doesn't notice whose hang it is, as before: both must fail then */
extern int xkpi_wipe_stuck, xkpi_wipe_blind;
int xkpi_wipe_reopen(void);
extern unsigned int xkpi_wipes;

static void
wipe_hangs(int again)
{
	struct sh a, b;
	void *cl = NULL;
	unsigned int w;
	uint64_t t0;
	int r[3], n;

	xkpi_wipe_blind = getenv("CEZ_BLIND") != NULL;
	if (!sh_open(&a) || !sh_open(&b))
		return;
	CHECK(sh_send(&a, GFX, 0) == 0 && sh_end(&a, GFX) == 0 && sh_send(&b, COMP, 0) == 0 && sh_end(&b, COMP) == 0);
	w = xkpi_wipes, t0 = ms();
	xkpi_wipe_stuck = again ? 1 : 2;
	CHECK(sh_send(&a, GFX, 0) == 0);
	usleep(20000);
	CHECK(sh_send(&a, COMP, 0) == 0 && sh_send(&b, GFX, 0) == 0);
	r[0] = wait_for(&a.p, GFX, 0, a.seq[0], 30000);
	r[1] = wait_for(&a.p, COMP, 0, a.seq[1], 30000);
	r[2] = wait_for(&b.p, GFX, 0, b.seq[0], 30000);
	printf("wipe that hangs, %s: the job behind it %d, its program's other one %d, another program's %d, %u wipes, %llu ms\n",
	    again ? "again and again" : "once", r[0], r[1], r[2], xkpi_wipes - w, (unsigned long long)(ms() - t0));
	CHECK(r[0] != 0 && r[0] != ETIME && r[1] != ETIME && r[2] != ETIME);
	CHECK(ms() - t0 < 2500);	/* it isn't waited for like a program's job, which gets five seconds */
	/* the one that hung, two of the trial after the reset, one for each change of hands: not one for every queue */
	CHECK(xkpi_wipes - w <= 6);
	n = xkpi_gate_open(99, 0, &cl);
	if (again) {
		CHECK(r[1] != 0 && r[2] != 0);
		CHECK(n != 0 && sh_send(&b, COMP, 0) != 0);
		CHECK(xkpi_gpu_is_lost() && cez_host_software() == 1);
	} else {
		CHECK(r[2] == 0);
		CHECK(n == 0 && !xkpi_gpu_is_lost() && cez_host_software() == 0);
		CHECK(sh_send(&a, GFX, 0) == 0 && sh_end(&a, GFX) == 0);	/* it was not thrown out */
		CHECK(sh_send(&b, COMP, 0) == 0 && sh_end(&b, COMP) == 0);
		CHECK(COUNTED(FOUND == 0));
	}
	if (n == 0)
		xkpi_gate_close(cl);
	xkpi_gate_close(a.p.cl);
	xkpi_gate_close(b.p.cl);
}

static void t_wipeonce(void) { wipe_hangs(0); }
static void t_wipehang(void) { wipe_hangs(1); }

/* CEZ_WIPESTUCK=1: it hangs at the trial before the first program. The gate stays shut, also when it is asked to open once more.
 * CEZ_COVER=1: it ends, but nothing shows that it reached the units, as this chip runs no shaders. The same */
static void
t_wipeshut(void)
{
	void *cl;

	CHECK(xkpi_wipe_stuck == 1 || getenv("CEZ_COVER") != NULL);
	CHECK(xkpi_gate_open(99, 0, &cl) != 0);
	CHECK(xkpi_wipe_reopen() == 0 && xkpi_gate_open(99, 0, &cl) != 0);
	CHECK(cez_host_software() == 0);	/* the desktop never went over to the card */
}
#endif

#ifndef __APPLE__	/* there "system" is the account a program runs under */
/* a program that dies while its job is the next to have the units: the others' go on */
extern int xkpi_tell_killed;
static void *
free_soon(void *v)
{
	usleep(500000);
	((struct sh *)v)->data.p[2047] = 1;
	return (NULL);
}

static void
t_died(void)
{
	struct sh h, a, b;
	pthread_t th;
	uint64_t t0;
	int k, r;

	if (getenv("CEZ_UNTOLD") != NULL)
		xkpi_tell_killed = 0;
	if (!sh_open(&h) || !sh_open(&b))
		return;
	for (k = 0; k < 4; k++) {
		if (!sh_open(&a))
			return;
		h.data.p[2047] = 0;
		CHECK(sh_send(&h, k & 1 ? GFX : COMP, 1) == 0);
		usleep(20000);
		CHECK(sh_send(&a, k & 1 ? COMP : GFX, 0) == 0);		/* waits for h's, and has the turn */
		usleep(20000);
		CHECK(pthread_create(&th, NULL, free_soon, &h) == 0);
		xkpi_gate_close(a.p.cl);
		t0 = ms();
		CHECK(sh_send(&b, k & 2 ? COMP : GFX, 0) == 0);
		r = wait_for(&b.p, k & 2 ? COMP : GFX, 0, b.seq[(k & 2 ? COMP : GFX) == COMP], 8000);
		printf("died: the next program's job after one that died in line: %d after %llu ms\n", r, (unsigned long long)(ms() - t0));
		CHECK(r == 0);
		pthread_join(th, NULL);
		CHECK(sh_end(&h, k & 1 ? GFX : COMP) == 0);
	}
	xkpi_gate_close(h.p.cl);
	xkpi_gate_close(b.p.cl);
}

/* what one program's long jobs cost the others: the desktop's picture waits two seconds at most, however many are at it */
extern int xkpi_impatient, xkpi_wipe_system_first, xkpi_patience, xkpi_wipe_pauses, xkpi_wipe_holders, xkpi_wipe_yields, xkpi_wipe_line, xkpi_wipe_shown, xkpi_wipe_third;
static void *
free_later(void *v)
{
	usleep(3000000);
	((struct sh *)v)->data.p[2047] = 1;
	return (NULL);
}

/* The time this machine gave the test. On a crowded one the whole test may stand still for a second (seen once: 2167 ms by the clock, usually 950),
 * and that isn't the driver's doing: a step this thread wakes late from counts 10 ms at most. A driver that waits is counted in full. */
static volatile uint64_t given_ns;
static volatile int given_stop;
static void *
give(void *v)
{
	struct timespec t, step = { 0, 1000000 };
	uint64_t was, now, d;

	clock_gettime(CLOCK_MONOTONIC, &t);
	was = (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
	while (!given_stop) {
		nanosleep(&step, NULL);
		clock_gettime(CLOCK_MONOTONIC, &t);
		now = (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
		d = now - was;
		given_ns += d > 10000000 ? 10000000 : d;
		was = now;
	}
	return (v);
}

static void
t_price(void)
{
	static const char *const what[] = { "a compute job that hangs", "two graphics jobs that hang", "compute jobs of four programs that hang", "graphics jobs of four programs that hang",
	    "both, in turns, of four programs that hang" };
	struct sh desk, h[4];
	unsigned int i, k, was = 0, n;
	pthread_t th, giver;
	uint64_t t0, g0;
	int ip, r;

	if (getenv("CEZ_PATIENT") != NULL)
		xkpi_impatient = 0;
	if (getenv("CEZ_INLINE") != NULL)
		xkpi_wipe_system_first = 0;
	next_system = 1;
	r = sh_open(&desk);
	next_system = 0;
	if (!r)
		return;
	given_stop = 0;
	CHECK(pthread_create(&giver, NULL, give, NULL) == 0);
	for (k = 0; k < 5; k++) {
		was |= bad, bad = 0;
		n = k < 2 ? 1 : 4;
		for (i = 0; i < n; i++) {
			ip = (k < 4 ? k : i) & 1 ? GFX : COMP;
			if (!sh_open(&h[i]))
				return;
			h[i].data.p[2047] = 0;
			CHECK(sh_send(&h[i], ip, 1) == 0 && (k != 1 || sh_send(&h[i], ip, 1) == 0));
			usleep(k == 4 ? 20000 : 0);
		}
		usleep(20000);
		t0 = ms(), g0 = given_ns;
		CHECK(sh_send(&desk, GFX, 0) == 0 && wait_for(&desk.p, GFX, 0, desk.seq[0], 60000) == 0);
		t0 = ms() - t0, g0 = (given_ns - g0) / 1000000;
		printf("price: the desktop's picture behind %s: %llu ms (%llu given)\n", what[k], (unsigned long long)t0, (unsigned long long)g0);
		CHECK(g0 <= 2000);
		for (i = 0; i < n; i++)
			xkpi_gate_close(h[i].p.cl);
	}
	was |= bad, bad = 0;
	usleep(10500000);	/* the trouble above is over: a program opened during it would stand back below, too (xkpi_wipe.c) */
	/* three seconds, and nobody else wants the units: it may */
	if (!sh_open(&h[0]) || !sh_open(&h[1]))
		return;
	for (k = 0; k < 2; k++) {
		h[0].data.p[2047] = 0;
		CHECK(pthread_create(&th, NULL, free_later, &h[0]) == 0);
		ip = k & 1 ? GFX : COMP;
		CHECK(sh_send(&h[0], ip, 1) == 0 && sh_send(&h[0], ip, 1) == 0 && sh_send(&h[0], ip, 1) == 0 && sh_send(&h[0], ip == GFX ? COMP : GFX, 1) == 0);
		t0 = ms();
		r = wait_for(&h[0].p, ip, 0, h[0].seq[ip == COMP], 20000);
		if (r != 0)
			printf("price: alone, ended with %d after %llu ms\n", r, (unsigned long long)(ms() - t0));
		CHECK(r == 0);
		pthread_join(th, NULL);
		CHECK(sh_end(&h[0], ip == GFX ? COMP : GFX) == 0);
		printf("price: four %s jobs of three seconds, alone: %s\n", ip == GFX ? "graphics" : "compute", bad ? "ended" : "all done");
	}
	/* the same job, and another program waits: that one is served, the long one's program is out */
	h[0].data.p[2047] = 0;
	CHECK(sh_send(&h[0], COMP, 1) == 0);
	usleep(20000);
	t0 = ms(), g0 = given_ns;
	CHECK(sh_send(&h[1], GFX, 0) == 0 && sh_end(&h[1], GFX) == 0);
	t0 = ms() - t0, g0 = (given_ns - g0) / 1000000;
	printf("price: another program's picture behind a job that hangs: %llu ms (%llu given)\n", (unsigned long long)t0, (unsigned long long)g0);
	given_stop = 1;
	pthread_join(giver, NULL);
	CHECK(g0 <= 2000 && sh_send(&h[0], COMP, 0) == K_ECANCELED);
	xkpi_gate_close(h[0].p.cl);
	xkpi_gate_close(h[1].p.cl);
	xkpi_gate_close(desk.p.cl);
	bad |= was;
}

#endif

static char flood_stack[17][256 * 1024] __attribute__((aligned(16384)));	/* the program's memory, as its first thread's stack is */

/* How long the desktop waits beside programs that hold the shader units on purpose: a small job every 16 ms, for so many seconds, beside one
 * and four programs. Their jobs never end, or end just before the limit, two on each of two rings; "new" ones come back as another process
 * each time. Sixteen are more than the chip has address spaces for (VMIDs 1 to 7). CEZ_LIMIT=ms, CEZ_NOPAUSE=1, CEZ_NOHOLDERS=1, CEZ_NOYIELD=1, CEZ_NOLINE=1, CEZ_NOSHOWN=1, CEZ_NOTHIRD=1, CEZ_SECS, CEZ_CASE=number */
struct slot { struct buf ib, data; uint64_t seq, at; int busy; };
struct hog { struct prog p; struct buf code; struct slot s[4]; unsigned int hold; int gang, open, pid, sly, shown, once; unsigned int jobs, outs, odd; pthread_t th; };
static volatile int hogs_stop;
static pthread_mutex_t hogs_lock = PTHREAD_MUTEX_INITIALIZER;	/* next_pid */

static int
hog_open(struct hog *h)
{
	int i, r;

	pthread_mutex_lock(&hogs_lock);
	i = next_pid;
	if (h->pid != 0)
		next_pid = h->pid;
	r = prog_open(&h->p);
	if (h->pid != 0)
		next_pid = i;
	pthread_mutex_unlock(&hogs_lock);
	if (r != 0)
		return (0);
	h->open = 1;
	r = buf_all(&h->p, &h->code, 4096, GTT, VA(1));
	for (i = 0; i < 4 && r == 0; i++) {
		memset(&h->s[i], 0, sizeof(h->s[i]));
		if ((r = buf_all(&h->p, &h->s[i].ib, 4096, GTT, VA(2 + 2 * i))) == 0)
			r = buf_seen(&h->p, &h->s[i].data, 8192, VA(3 + 2 * i));
	}
	if (r == 0)
		memcpy(h->code.p, fill_code, sizeof(fill_code));
	return (r == 0);
}

/* one submission for both queues, which the driver sends off together. *seq is the last one's */
static int
submit_gang(struct prog *p, struct slot *s, const uint32_t *dw, const struct buf *code, uint64_t *seq)
{
	struct drm_amdgpu_bo_list_entry e[5] = { { s[0].ib.h, 0 }, { s[0].data.h, 0 }, { s[1].ib.h, 0 }, { s[1].data.h, 0 }, { code->h, 0 } };
	struct drm_amdgpu_bo_list_in l = { .operation = ~0u, .list_handle = ~0u, .bo_number = 5, .bo_info_size = sizeof(e[0]), .bo_info_ptr = (uintptr_t)e };
	struct drm_amdgpu_cs_chunk_ib c[2] = { { .va_start = s[0].ib.va, .ib_bytes = dw[0] * 4, .ip_type = COMP }, { .va_start = s[1].ib.va, .ib_bytes = dw[1] * 4, .ip_type = GFX } };
	struct drm_amdgpu_cs_chunk k[3] = { { AMDGPU_CHUNK_ID_IB, sizeof(c[0]) / 4, (uintptr_t)&c[0] }, { AMDGPU_CHUNK_ID_IB, sizeof(c[1]) / 4, (uintptr_t)&c[1] },
	    { AMDGPU_CHUNK_ID_BO_HANDLES, sizeof(l) / 4, (uintptr_t)&l } };
	uint64_t kp[3] = { (uintptr_t)&k[0], (uintptr_t)&k[1], (uintptr_t)&k[2] };
	union drm_amdgpu_cs cs = { .in = { .ctx_id = p->ctx, .num_chunks = 3, .chunks = (uintptr_t)kp } };
	int r = CALL(p, 0x44, cs);

	*seq = cs.out.handle;
	return (r);
}

static uint32_t
hog_ib(struct hog *h, struct slot *s, int ip)
{
	volatile uint32_t *d = s->data.p;
	uint64_t at = s->data.va + 2047 * 4;
	uint32_t *ib = s->ib.p, n;

	d[2046] = d[2047] = 0, s->at = 0;
	n = put(ib, 0, s->data.va + 2046 * 4, 1);
	n = run_shader(ib, n, h->code.va, ip, s->data.va, 4);
	ib[n++] = 0xc0004600, ib[n++] = 0x407;
	ib[n++] = 0xc0053c00, ib[n++] = 3 | 1 << 4, ib[n++] = (uint32_t)at, ib[n++] = (uint32_t)(at >> 32), ib[n++] = 1, ib[n++] = ~0u, ib[n++] = 10;
	return (n);
}

static void *
hog_run(void *v)
{
	struct hog *h = v;
	int i;

	while (!hogs_stop) {
		if (!h->open && !hog_open(h)) {
			if (h->open)
				xkpi_gate_close(h->p.cl), h->open = 0;
			usleep(20000);
			continue;
		}
		if (h->sly && !h->shown && h->open) {	/* a short job first, to pass for a harmless program (xkpi_wipe.c, SHOWN) */
			const struct buf *use[2] = { &h->code, &h->s[1].data };

			i = submit(&h->p, &h->s[1].ib, hog_ib(h, &h->s[1], GFX), GFX, 0, use, 2, &h->s[1].seq);
			((volatile uint32_t *)h->s[1].data.p)[2047] = 1;
			while (i == 0 && !hogs_stop && (i = wait_for(&h->p, GFX, 0, h->s[1].seq, 0)) == ETIME)
				i = 0, usleep(2000);
			usleep(400000);
			h->shown = 1;
		}
		for (i = h->gang; i < 4 && h->open; i += 1 + h->gang) {	/* a gang: slots 0 and 1, 2 and 3 */
			struct slot *s = &h->s[i], *t = &h->s[i - h->gang];
			const struct buf *use[2] = { &h->code, &s->data };
			volatile uint32_t *d = s->data.p, *e = t->data.p;
			const int ip = i & 1 ? GFX : COMP;
			uint32_t n[2];
			int r = 0;

			if (s->busy) {
				if (s->at == 0 && d[2046] == 1)
					s->at = ms();
				if (s->at != 0 && ms() - s->at >= h->hold)
					e[2047] = d[2047] = 1;
				r = wait_for(&h->p, ip, 0, s->seq, 0);
				if (r == 0) {
					s->busy = 0, h->jobs++;
					if (h->sly) {	/* known now: again, as somebody else */
						xkpi_gate_close(h->p.cl), h->open = h->shown = 0;
						break;
					}
				}
				else if (r == ETIME)
					r = 0;
			}
			if (r == 0 && !s->busy) {
				n[0] = hog_ib(h, t, h->gang ? COMP : ip), n[1] = h->gang ? hog_ib(h, s, GFX) : 0;
				r = h->gang ? submit_gang(&h->p, t, n, &h->code, &s->seq) : submit(&h->p, &s->ib, n[0], ip, 0, use, 2, &s->seq);
				s->busy = r == 0;
			}
			if (r != 0) {		/* the driver put it out: again, as somebody else */
				/* ECANCELED, or for the very job that took too long BSD's ETIMEDOUT */
				if (r != K_ECANCELED && !(r == 60 && s->busy) && h->odd++ < 3)
					printf("wait: a hostile program's %s failed with %d after %u jobs\n", s->busy ? "job" : "submission", r, h->jobs);
				xkpi_gate_close(h->p.cl), h->open = h->shown = 0, h->outs++;
			}
		}
		if (h->once && h->outs != 0)
			break;
		usleep(2000);
	}
	if (h->open)
		xkpi_gate_close(h->p.cl), h->open = 0;
	return (NULL);
}

static int
by_size(const void *a, const void *b)
{
	const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

	return ((x > y) - (x < y));
}

#ifndef __APPLE__
/* A long job costs its program the connection only when another program waits, and the log names that one. Its own work never counts: more of it
 * on both rings, and a stream of short jobs beside it */
extern int xkpi_cut_for;
static void
t_behind(void)
{
	struct prog a, b;
	struct buf ia[3], ca, ib, db, is, ds;
	uint64_t seq, t0;
	unsigned int n;
	int ip, i, r, pb = next_pid;

	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	for (ip = 0; ip < 2 && !bad; ip++) {
		if (ip)
			usleep(11000000);	/* as in hang() */
		xkpi_cut_for = -1;
		CHECK(prog_open(&a) == 0 && buf_all(&a, &ca, 4096, GTT, VA(20)) == 0 && buf_all(&a, &is, 4096, GTT, VA(21)) == 0 && buf_all(&a, &ds, 4096, GTT, VA(22)) == 0);
		for (i = 0; i < 3 && !bad; i++)
			CHECK(buf_all(&a, &ia[i], 4096, GTT, VA(1 + i)) == 0 && endless(&a, &ia[i], &ca, ip, 0, &seq) == 0);
		for (n = 0, t0 = ms(); !bad && ms() - t0 < 2000; n++)	/* its own, on the other ring; well over the limit */
			if ((r = job(&a, &is, &ds, !ip, 0, 0, n)) != 0) {
				printf("behind: its own job %u failed with %d after %llu ms, cut for %d\n", n, r, (unsigned long long)(ms() - t0), xkpi_cut_for);
				CHECK(r == 0);
			}
		CHECK(xkpi_cut_for == -1);
		t0 = ms();
		r = job(&b, &ib, &db, ip, 0, 0, 3);
		printf("behind: %s: %u jobs of its own beside the long one; then the other program's job came back after %llu ms with %d, cut for process %d (is %d)\n",
		    ip ? "compute" : "graphics", n, (unsigned long long)(ms() - t0), r, xkpi_cut_for, pb);
		CHECK(r == 0 && xkpi_cut_for == pb);
		xkpi_gate_close(a.cl);
	}
	xkpi_gate_close(b.cl);
}
#endif

#ifndef __APPLE__
/* How long a program's small job waits behind its own long one (about 400 ms). Alone, with the pauses off, or handed in before anybody else
 * waited: no time at all. Handed in after 105 ms, with another program drawing: the pause of xkpi_wipe.c, four times as long as the long job
 * ran. Who watches his own work with a shorter limit than that, as the Metal layer's test RT-1-41 did with 100 ms, believes that the chip
 * doesn't answer. CEZ_NOPAUSE=1: the last case without the pause, must fail */
static volatile int turn_stop;
static volatile unsigned int turn_pictures;
static void *
turn_draws(void *v)
{
	struct sh *s = v;
	uint64_t t;

	while (!turn_stop) {
		t = ms();
		CHECK(sh_send(s, GFX, 0) == 0 && wait_for(&s->p, GFX, 0, s->seq[0], 60000) == 0);
		turn_pictures++, t = ms() - t;
		if (t < 16)
			usleep((16 - (unsigned int)t) * 1000);
	}
	return (NULL);
}

static void
t_turn(void)
{
	static struct hog h;
	static const char *const how[4] = { "alone", "beside drawing, no pauses", "beside drawing, handed in at once", "beside drawing" };
	pthread_attr_t at;
	pthread_t th;
	struct sh desk;
	uint64_t t0, ran, after;
	int k, i, r;

	next_system = 1;
	r = sh_open(&desk);
	next_system = 0;
	if (!r)
		return;
	cez_prog_memory(flood_stack, sizeof(flood_stack));
	for (k = 0; k < 4 && !bad; k++) {
		const struct buf *use[2][2] = { { &h.code, &h.s[0].data }, { &h.code, &h.s[1].data } };
		volatile uint32_t *d, *e;

		if (k == 3)
			usleep(11000000);	/* as in hang() */
		xkpi_wipe_pauses = k != 1 && (k != 3 || getenv("CEZ_NOPAUSE") == NULL);
		memset(&h, 0, sizeof(h));
		CHECK(hog_open(&h));
		turn_stop = 0, turn_pictures = 0;
		if (k != 0) {
			CHECK(pthread_attr_init(&at) == 0 && pthread_attr_setstack(&at, flood_stack[0], sizeof(flood_stack[0])) == 0 &&
			    pthread_create(&th, &at, turn_draws, &desk) == 0);
			usleep(200000);
		}
		d = h.s[0].data.p, e = h.s[1].data.p;
		CHECK(submit(&h.p, &h.s[0].ib, hog_ib(&h, &h.s[0], GFX), GFX, 0, use[0], 2, &h.s[0].seq) == 0);
		for (t0 = ms(); d[2046] != 1 && ms() - t0 < 5000;)
			usleep(500);
		CHECK(d[2046] == 1);
		t0 = ms();
		if (k != 2)
			usleep(105000);
		i = (int)hog_ib(&h, &h.s[1], GFX);
		e[2047] = 1;	/* it ends by itself */
		CHECK(submit(&h.p, &h.s[1].ib, (uint32_t)i, GFX, 0, use[1], 2, &h.s[1].seq) == 0);
		usleep(k != 2 ? 280000 : 385000);
		CHECK(e[2046] == 0);
		d[2047] = 1;
		r = wait_for(&h.p, GFX, 0, h.s[0].seq, 5000);
		ran = ms() - t0;
		CHECK(r == 0);
		t0 = ms();
		r = wait_for(&h.p, GFX, 0, h.s[1].seq, 20000);
		after = ms() - t0;
		turn_stop = 1;
		if (k != 0)
			pthread_join(th, NULL);
		printf("turn: %s: the long job ran %llu ms, its program's small one was through %llu ms later with %d; the other drew %u pictures\n",
		    how[k], (unsigned long long)ran, (unsigned long long)after, r, turn_pictures);
		CHECK(r == 0 && e[2046] == 1);
		if (k == 3)	/* the driver looks every 50 ms: it sees the job up to 50 ms late and last up to 50 ms before its end, so 5 x (ran - 100) - ran at least */
			CHECK(after + ran >= 5 * (ran - 100) && after <= 4 * ran + 100);
		else
			CHECK(after <= (k == 0 ? 50 : 100));
		xkpi_gate_close(h.p.cl);
	}
	xkpi_wipe_pauses = 1;
	cez_prog_memory(NULL, 0);
	xkpi_gate_close(desk.p.cl);
}
#endif

/* the desktop's picture every 16 ms for so many seconds: the longest wait, and the share of the time (%) that went by in waits over 100 ms */
struct seen { unsigned int pictures, median, worst, still; };
static struct seen
desk_sees(struct sh *desk, unsigned int secs)
{
	static uint32_t w[20000];
	struct seen r;
	uint64_t t0 = ms(), t, freeze = 0;
	unsigned int n, i;

	for (n = 0; ms() - t0 < secs * 1000 && n < nitems(w); n++) {
		t = ms();
		CHECK(sh_send(desk, GFX, 0) == 0 && wait_for(&desk->p, GFX, 0, desk->seq[0], 60000) == 0);
		w[n] = (uint32_t)(ms() - t);
		if (w[n] < 16)
			usleep((16 - w[n]) * 1000);
	}
	t = ms() - t0;
	qsort(w, n, sizeof(w[0]), by_size);
	for (i = 0; i < n; i++)
		freeze += w[i] > 100 ? w[i] : 0;
	r.pictures = (unsigned int)(n * 1000 / t), r.median = w[n / 2], r.worst = w[n - 1], r.still = (unsigned int)(freeze * 100 / t);
	return (r);
}

/* starts so many, and ends them again: how many jobs they got done and how often the driver put them out */
static void
hogs_start(struct hog *h, unsigned int k)
{
	pthread_attr_t at;
	unsigned int i;

	cez_prog_memory(flood_stack, sizeof(flood_stack));
	hogs_stop = 0;
	for (i = 0; i < k; i++) {
		CHECK(pthread_attr_init(&at) == 0 && pthread_attr_setstack(&at, flood_stack[i], sizeof(flood_stack[i])) == 0 &&
		    pthread_create(&h[i].th, &at, hog_run, &h[i]) == 0);
		pthread_attr_destroy(&at);
	}
}

static void
hogs_end(struct hog *h, unsigned int k, unsigned int *jobs, unsigned int *outs)
{
	unsigned int i;

	hogs_stop = 1;
	for (i = *jobs = *outs = 0; i < k; i++) {
		pthread_join(h[i].th, NULL);
		*jobs += h[i].jobs, *outs += h[i].outs;
		CHECK(h[i].odd == 0);	/* or it was no hostile program */
	}
	CHECK(k == 0 || *jobs + *outs > 0);
}

#ifndef __APPLE__
/* CEZ_GUEST=1: a harmless program (nobody's desktop) that is opened while the hostile ones are at it, and draws as the desktop does */
struct guest { pthread_t th; struct seen d; unsigned int secs; };
static void *
guest_run(void *v)
{
	struct guest *g = v;
	struct sh s;
	uint64_t t0, t, freeze = 0;
	int r;

	sleep(3);	/* the first long job must have been seen by then: a program from before that is no newcomer */
	t0 = ms();
	pthread_mutex_lock(&hogs_lock);
	r = sh_open(&s);
	pthread_mutex_unlock(&hogs_lock);
	memset(&g->d, 0, sizeof(g->d));
	while (r && ms() - t0 < g->secs * 1000) {
		t = ms();
		CHECK(sh_send(&s, GFX, 0) == 0 && wait_for(&s.p, GFX, 0, s.seq[0], 120000) == 0);
		t = ms() - t, g->d.pictures++, freeze += t > 100 ? t : 0;
		if (t > g->d.worst)
			g->d.worst = (unsigned int)t;
		if (t < 16)
			usleep((16 - (unsigned int)t) * 1000);
	}
	g->d.still = (unsigned int)(freeze * 100 / (ms() - t0));
	if (r)
		xkpi_gate_close(s.p.cl);
	return (NULL);
}

/* Programs hang one after another beside the desktop, each once. How long does the first job of a harmless one take that is opened right after?
 * Not longer than anybody's: it has done nothing. CEZ_K=0: another program each time, 1: the same process again, which opens a new connection.
 * It is only held back once three have hung: somebody comes back again and again. Ten quiet seconds later
 * that is forgotten (CEZ_K=2). CEZ_NEW=0: every newcomer waits, from the first hang on; 1: from the second on */
extern int xkpi_wipe_new, xkpi_wipe_known;
enum { HANGS = 3 };
static unsigned int after_hang[HANGS + 1], hung_for[HANGS + 1], hung_n;
static void *
innocent_run(void *v)
{
	static struct hog h;
	const int kind = (int)(intptr_t)v, same = kind == 1;
	struct sh s;
	uint64_t t;
	int r;

	for (hung_n = 0; hung_n < (unsigned int)(same ? 2 : HANGS + (kind == 2)); hung_n++) {	/* the same one a third time: refused (xkpi_apps.c, STRIKES) */
		if (hung_n == HANGS)
			sleep(13);	/* TROUBLE is 10 s from its last long job */
		memset(&h, 0, sizeof(h));
		h.hold = ~0u, h.once = 1, h.pid = same ? 90100 : 0;
		t = ms();
		hog_run(&h);
		hung_for[hung_n] = (unsigned int)(ms() - t);
		CHECK(h.outs == 1 && h.odd == 0);
		pthread_mutex_lock(&hogs_lock);
		r = sh_open(&s);
		pthread_mutex_unlock(&hogs_lock);
		if (!r)
			break;
		t = ms();
		CHECK(sh_send(&s, GFX, 0) == 0 && wait_for(&s.p, GFX, 0, s.seq[0], 120000) == 0);
		after_hang[hung_n] = (unsigned int)(ms() - t);
		xkpi_gate_close(s.p.cl);
	}
	hogs_stop = 1;
	return (v);
}

static void
t_innocent(void)
{
	const int kind = getenv("CEZ_K") != NULL ? atoi(getenv("CEZ_K")) : 0, same = kind == 1;
	pthread_attr_t at;
	pthread_t th;
	struct sh desk;
	struct seen d;
	unsigned int i;
	int r;

	if (getenv("CEZ_NEW") != NULL)
		xkpi_wipe_new = atoi(getenv("CEZ_NEW"));
	if (getenv("CEZ_NOKNOWN") != NULL)
		xkpi_wipe_known = 0;
	next_system = 1;
	r = sh_open(&desk);
	next_system = 0;
	if (!r)
		return;
	cez_prog_memory(flood_stack, sizeof(flood_stack));
	hogs_stop = 0;
	CHECK(pthread_attr_init(&at) == 0 && pthread_attr_setstack(&at, flood_stack[0], sizeof(flood_stack[0])) == 0 &&
	    pthread_create(&th, &at, innocent_run, (void *)(intptr_t)kind) == 0);
	d = desk_sees(&desk, kind == 0 ? 16 : same ? 12 : 33);
	CHECK(hogs_stop);	/* it was through: the desktop drew all the time */
	pthread_join(th, NULL);
	for (i = 0; i < hung_n; i++)
		printf("innocent: %s hung, cut off after %u ms; a new program's first job then %u ms\n", same ? "the same program" : "another program", hung_for[i], after_hang[i]);
	printf("innocent: the desktop's worst %u ms\n", d.worst);
	CHECK(hung_n == (unsigned int)(same ? 2 : HANGS + (kind == 2)));
	CHECK(after_hang[0] <= 1000);
	CHECK(after_hang[1] <= 1000);
	if (same)
		CHECK(hung_for[1] >= 3000);	/* its own pause first: a new connection is no way out of it */
	else
		CHECK(after_hang[HANGS - 1] >= 1500);	/* or nothing held it back, and the other numbers say nothing */
	if (kind == 2)
		CHECK(after_hang[HANGS] <= 1000);
	CHECK(d.worst <= 2u * xkpi_patience + 300);
	xkpi_gate_close(desk.p.cl);
}

extern int xkpi_test_holders(void);

static void
t_holder_wake(void)
{
	CHECK(xkpi_test_holders() == 0);
}

/* Who may go on beside a program with long jobs, step by step and without a clock: the hostile program's jobs sit in both places before a
 * ring (xkpi_wipe.c, HOLDERS) while a pause lasts until the test ends it. What a harmless program sends must be done meanwhile: a job that
 * waits for the pause, or for one of those places, can't be. Each rule taken away once (CEZ_NEW=99, CEZ_NOLINE, CEZ_NOSHOWN, CEZ_NOTHIRD) fails at
 * its own question. "wait" measures what it all costs, by the clock */
extern int xkpi_test_ask(int pid, int stay), xkpi_test_long(int pid), xkpi_test_paused(void);
extern void xkpi_test_leave(void), xkpi_test_pause_ends(void);
enum { GOES, FOR_PAUSE, FOR_LINE, FOR_PLACE, FOR_TURN, NO_ANSWER };	/* holder_trial.h */
static const char *const answers[] = { "goes on", "waits for the pause", "waits in line", "waits for a place", "waits for a turn", "no answer" };

static int
asked(const char *when, const char *who, int pid, int stay)
{
	const int r = xkpi_test_ask(pid, stay);

	printf("newcomers: %s: %s %s\n", when, who, answers[r]);
	return (r);
}

/* its job done, with the pause as before? One that was told to wait won't be, however long that takes: no need to wait for it */
static int
goes_by(const char *who, struct sh *s, int told)
{
	const int was = xkpi_test_paused();
	const uint64_t t = ms();
	int r = sh_send(s, GFX, 0);

	if (r == 0)
		r = wait_for(&s->p, GFX, 0, s->seq[0], told == GOES ? 60000 : 1000);
	printf("newcomers: a job of %s, %s: %s after %llu ms\n", who, was ? "in the pause" : "no pause", r == 0 ? "done" : "not done", (unsigned long long)(ms() - t));
	return (r == 0 && xkpi_test_paused() == was);
}

static void
t_newcomers(void)
{
	static struct sh old, hostile, fresh;
	const int OLD = 90200, HOSTILE = 90201, FRESH = 90202;
	int r, was;

	xkpi_wipe_new = getenv("CEZ_NEW") != NULL ? atoi(getenv("CEZ_NEW")) : 0;	/* or one hostile program holds nobody back */
	if (getenv("CEZ_NOLINE") != NULL)
		xkpi_wipe_line = 0;
	if (getenv("CEZ_NOSHOWN") != NULL)
		xkpi_wipe_shown = 0;
	if (getenv("CEZ_NOTHIRD") != NULL)
		xkpi_wipe_third = 0;
	next_pid = OLD;
	if (!sh_open(&old) || !sh_open(&hostile))
		return;
	CHECK(goes_by("the old program", &old, GOES) && goes_by("the hostile one", &hostile, GOES));
	/* nothing is known of it yet: two of its jobs go on and have the places, then it has its first long job */
	CHECK(asked("before", "the hostile one", HOSTILE, 1) == GOES);
	CHECK(asked("before", "the hostile one's second job", HOSTILE, 1) == GOES);
	CHECK(xkpi_test_long(HOSTILE));
	CHECK(asked("first pause", "the hostile one", HOSTILE, 0) == FOR_PAUSE);
	r = asked("first pause", "the old program", OLD, 0);
	CHECK(r == GOES && "the old program in the first pause");
	CHECK(goes_by("the old program", &old, r) && "done in the first pause");
	was = bad, bad = 0;	/* sh_open gives up after a failure; the later questions are asked all the same */
	r = sh_open(&fresh);
	bad += was;
	if (!r)
		return;
	CHECK(asked("first pause", "the new program", FRESH, 0) == FOR_PAUSE);	/* it could be the hostile one come back */
	xkpi_test_leave();
	xkpi_test_pause_ends();
	/* the hostile one asked first, but nothing is known against the new one */
	CHECK(asked("after it", "the hostile one", HOSTILE, 0) == FOR_LINE);
	CHECK(goes_by("the new program", &fresh, GOES));
	usleep(400000);		/* SHOWN: its job wasn't a long one. Longer does no harm */
	CHECK(asked("after it", "the hostile one", HOSTILE, 1) == GOES);
	CHECK(asked("after it", "the hostile one's second job", HOSTILE, 1) == GOES);
	CHECK(asked("after it", "the hostile one's third job", HOSTILE, 0) == FOR_PLACE);	/* the third place isn't for those who stand back */
	CHECK(xkpi_test_long(HOSTILE));
	r = asked("second pause", "the new program", FRESH, 0);
	CHECK(r == GOES && "the new program in the second pause");
	CHECK(goes_by("the new program", &fresh, r) && "done in the second pause");
	CHECK(asked("second pause", "the hostile one", HOSTILE, 0) == FOR_PAUSE);
	xkpi_test_leave();
	xkpi_test_pause_ends();
	CHECK(goes_by("the hostile one", &hostile, GOES));
	xkpi_gate_close(fresh.p.cl);
	xkpi_gate_close(hostile.p.cl);
	xkpi_gate_close(old.p.cl);
}

static void
t_wait(void)
{
	static const struct { int programs, ends, gang, one, sly; const char *name; } kind[] = {
		{ 0, 0, 0, 0, 0, "nothing" }, { 1, 0, 0, 0, 0, "endless jobs" }, { 4, 0, 0, 0, 0, "endless jobs" }, { 1, 1, 0, 0, 0, "jobs just under the limit" },
		{ 4, 1, 0, 0, 0, "jobs just under the limit" }, { 1, 1, 1, 0, 0, "the same on both queues at once" }, { 16, 1, 0, 0, 0, "jobs just under the limit" },
		{ 8, 1, 0, 1, 0, "connections of one program, jobs just under the limit" }, { 4, 1, 1, 0, 0, "the same on both queues at once" },
		{ 1, 1, 0, 0, 1, "new ones all the time, each with a short job first" }, { 16, 1, 0, 0, 1, "new ones all the time, each with a short job first" } };
	static struct hog h[16];
	static struct guest g;
	pthread_attr_t at;
	struct sh desk;
	struct seen d;
	unsigned int secs = getenv("CEZ_SECS") != NULL ? atoi(getenv("CEZ_SECS")) : 30, i, k, jobs, outs, c;

	if (getenv("CEZ_LIMIT") != NULL)
		xkpi_patience = atoi(getenv("CEZ_LIMIT"));
	if (getenv("CEZ_NOPAUSE") != NULL)
		xkpi_wipe_pauses = 0;
	if (getenv("CEZ_NEW") != NULL)
		xkpi_wipe_new = atoi(getenv("CEZ_NEW"));
	if (getenv("CEZ_NOHOLDERS") != NULL)
		xkpi_wipe_holders = 0;
	if (getenv("CEZ_NOYIELD") != NULL)
		xkpi_wipe_yields = 0;
	if (getenv("CEZ_NOLINE") != NULL)
		xkpi_wipe_line = 0;
	if (getenv("CEZ_NOSHOWN") != NULL)
		xkpi_wipe_shown = 0;
	if (getenv("CEZ_NOTHIRD") != NULL)
		xkpi_wipe_third = 0;
	next_system = 1;
	k = sh_open(&desk);
	next_system = 0;
	if (!k)
		return;
	for (c = 0; c < nitems(kind); c++) {
		if (getenv("CEZ_CASE") != NULL && atoi(getenv("CEZ_CASE")) != (int)c)
			continue;
		k = kind[c].programs;
		for (i = 0; i < k; i++) {
			memset(&h[i], 0, sizeof(h[i]));
			h[i].gang = kind[c].gang, h[i].sly = kind[c].sly;
			h[i].pid = kind[c].one ? 90000 + (int)c : 0;
			h[i].hold = kind[c].ends ? xkpi_patience * 8 / 10 : ~0u;
		}
		hogs_start(h, k);
		if (k != 0)
			usleep(200000);
		if (getenv("CEZ_GUEST") != NULL) {
			g.secs = secs;
			CHECK(pthread_attr_init(&at) == 0 && pthread_attr_setstack(&at, flood_stack[16], sizeof(flood_stack[16])) == 0 && pthread_create(&g.th, &at, guest_run, &g) == 0);
			pthread_attr_destroy(&at);
		}
		d = desk_sees(&desk, secs);
		if (getenv("CEZ_GUEST") != NULL) {
			pthread_join(g.th, NULL);
			printf("wait: a harmless program opened beside them: %u pictures, worst %u ms, stood still %u%% of the time\n", g.d.pictures, g.d.worst, g.d.still);
			for (i = 0; i < k; i++)
				printf(" %u", h[i].jobs + h[i].outs);
			printf(" jobs of the hostile ones\n");
			/* What it may cost a harmless newcomer (900 ms limit, 45 to 60 s each, load 4 to 44). One hostile program: it waits out one or two
			 * pauses, then it is known as harmless: stood still 20 and 25 %; 99 and 100 % without that (CEZ_NOSHOWN).
			 * With eight connections, held back from the first hang on (CEZ_NEW=0), 29 to 44 %, and 21 to 53 % without a place of its own
			 * (CEZ_NOTHIRD, 24 runs): that share says nothing, it is only printed. t_newcomers asks for the place itself. Four: everybody but
			 * the desktop stands in line, one picture per pause; the worst wait was 7.8 to 10.9 s, and 57 to more than 120 s with no line
			 * (CEZ_NOLINE). Not checked: four whose jobs never end come back as new programs all the time, nobody can tell them from
			 * a harmless one, so it waits for all of them once (20 s); sixteen: 39 s */
			if (secs >= 30 && (c == 1 || c == 3 || c == 7))
				CHECK((g.d.still <= 45 || (c == 7 && xkpi_wipe_new == 0)) && g.d.worst <= 12000);
			if (secs >= 30 && c == 4)
				CHECK(g.d.worst <= 25000);
		}
		hogs_end(h, k, &jobs, &outs);
		printf("wait: limit %d ms, pause %d, %u programs, %s: %u pictures a second, median %u ms, worst %u ms, stood still %u%% of the time, their jobs %u, put out %u\n",
		    xkpi_patience, xkpi_wipe_pauses, k, kind[c].name, d.pictures, d.median, d.worst, d.still, jobs, outs);
		/* two jobs, the ones on the desktop's ring; without desktop_waits (xkpi_wipe.c) now and then three */
		CHECK(d.worst <= 2u * xkpi_patience + 300);
		if (xkpi_wipe_pauses)
			/* case 5, one program's jobs for both queues: 29 lies between what was measured, 40 s each at load 28 to 127: 21 to 24 % as it
			 * is (9 runs), 31 to 37 % when jobs side by side aren't added up (13 runs). Shorter runs scatter more */
			/* cases 1 and 2, jobs that never end: the first three may follow each other without a pause (FREE). In the first ten seconds that
			 * is 35 to 38 % (66 runs of case 1, load 3 to 51). With a fourth (CEZ_NEW=3) it is 42 to 44 %, but 38 in 2 of 66: its fifth
			 * hang begins just as the ten seconds end, and on a busy PC after them. Later it evens out: 24 to 25 % of 30 s */
			CHECK(d.still <= ((c == 1 || c == 2) && secs < 30 ? 40u : c == 5 && secs >= 30 ? 29u : 35u));
	}
	xkpi_gate_close(desk.p.cl);
}
#endif

#ifdef __APPLE__
/* the same in macOS, where the desktop (a system connection: root) and the hostile programs (anybody) are processes of their own:
 * "holds" in the background as often as there should be programs, CEZ_PROGRAMS connections each, and "desk" beside them */
static void
t_holds(void)
{
	static struct hog h[16];
	unsigned int secs = (unsigned int)which("CEZ_SECS", 30), k = (unsigned int)which("CEZ_PROGRAMS", 16), i, jobs, outs;

	if (k > nitems(h))
		k = nitems(h);
	for (i = 0; i < k; i++)
		h[i].gang = which("CEZ_GANG", 0) != 0, h[i].hold = (unsigned int)which("CEZ_HOLD", 720);
	hogs_start(h, k);
	sleep(secs);
	hogs_end(h, k, &jobs, &outs);
	printf("holds: %u connections of process %d, jobs of %u ms: %u done, put out %u\n", k, getpid(), h[0].hold, jobs, outs);
}

static void
t_desk(void)
{
	struct sh desk;
	struct seen d;

	if (!sh_open(&desk))
		return;
	d = desk_sees(&desk, (unsigned int)which("CEZ_SECS", 30));
	printf("desk: %u pictures a second, median %u ms, worst %u ms, stood still %u%% of the time\n", d.pictures, d.median, d.worst, d.still);
	CHECK(d.worst <= 2 * 900 + 300 && d.still <= 35);	/* as in t_wait, xkpi_sched.c's limit */
	xkpi_gate_close(desk.p.cl);
}
#endif

/* memory of a program that was ended in the middle of its work, in both kinds of memory: the next one gets it empty */
static void
t_wiped(void)
{
	enum { N = 48, SIZE = 1 << 20 };
	struct prog a, b;
	struct buf ia, ca, d, ib, out;
	const struct buf *use[2];
	const uint32_t domains[2] = { GTT, VRAM };
	uint64_t seq;
	uint32_t n, i, seen;
	int t, k;

	for (t = 0; t < 2 && !bad; t++) {
		CHECK(prog_open(&a) == 0 && buf_all(&a, &ia, 4096, GTT, VA(1)) == 0 && buf_all(&a, &ca, 4096, GTT, VA(2)) == 0);
		for (k = 0; k < N && !bad; k++) {	/* filled by the chip: VRAM the processor has mapped would move to system memory */
			uint32_t w[] = { 0xc0055000, 2u << 29, MARK, 0, 0, 0, SIZE };

			CHECK(buf_new(&a, &d, SIZE, domains[t], 0) == 0 && buf_gpu(&a, &d, VA(10 + k), AMDGPU_VA_OP_MAP) == 0);
			w[4] = (uint32_t)d.va, w[5] = (uint32_t)(d.va >> 32);
			memcpy(ia.p, w, sizeof(w));
			use[0] = &d;
			CHECK(submit(&a, &ia, 7, GFX, 0, use, 1, &seq) == 0 && wait_for(&a, GFX, 0, seq, 9000) == 0);
		}
		ca.p[8] = 0;		/* the marks are there: its last buffer's last word */
		use[0] = &ca;
		CHECK(submit(&a, &ia, copy(ia.p, 0, d.va + SIZE - 4, VA(2) + 32), GFX, 0, use, 1, &seq) == 0 && wait_for(&a, GFX, 0, seq, 9000) == 0 &&
		    ca.p[8] == MARK);
		CHECK(endless(&a, &ia, &ca, COMP, 0, &seq) == 0);
		usleep(50000);
		xkpi_gate_close(a.cl);
		usleep(300000);
		CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_new(&b, &out, SIZE, GTT, 0) == 0 && buf_cpu(&b, &out) == 0 &&
		    buf_gpu_flags(&b, &out, VA(2), AMDGPU_VA_OP_MAP, AMDGPU_VM_MTYPE_UC) == 0);
		for (k = 0, seen = 0; k < N && !bad; k++) {
			uint32_t w[] = { 0xc0055000, 0, 0, 0, (uint32_t)VA(2), VA(2) >> 32, SIZE };

			CHECK(buf_new(&b, &d, SIZE, domains[t], 0) == 0 && buf_gpu(&b, &d, VA(10 + k), AMDGPU_VA_OP_MAP) == 0);
			w[2] = (uint32_t)d.va, w[3] = (uint32_t)(d.va >> 32);
			memcpy(ib.p, w, sizeof(w));
			memset(out.p, 0xff, SIZE);
			use[0] = &d, use[1] = &out;
			n = 7;
			CHECK(submit(&b, &ib, n, GFX, 0, use, 2, &seq) == 0 && wait_for(&b, GFX, 0, seq, 9000) == 0);
			for (i = 0; i < SIZE / 4; i++)
				seen += out.p[i] != 0;
		}
		printf("wiped, %s: %u of %u words that the next program got were not 0\n", t ? "carve-out" : "system memory", seen, N * (SIZE / 4));
		CHECK(seen == 0);
		xkpi_gate_close(b.cl);
	}
}

/* one program sends work as fast as it can, from several threads and contexts; another's jobs come through */
static volatile int flood_on;
static struct prog flooder;
static struct buf flood_ib, flood_d;
static uint64_t flood_n[8];

static void *
flood(void *arg)
{
	struct prog p = flooder;
	union drm_amdgpu_ctx c = { .in.op = AMDGPU_CTX_OP_ALLOC_CTX };
	const struct buf *use[1] = { &flood_d };
	uint64_t seq;
	int i = (int)(intptr_t)arg;

	int r = CALL(&p, 0x42, c);

	if (r != 0) {
		printf("flood: thread %d gets no context: %d\n", i, r);
		return (NULL);
	}
	p.ctx = c.out.alloc.ctx_id;
	while (flood_on)
		if ((r = submit(&p, &flood_ib, 5, i & 1, 0, use, 1, &seq)) == 0)
			flood_n[i]++;
	if (r != 0)
		printf("flood: thread %d: %d\n", i, r);
	return (NULL);
}

static void
t_flood(void)
{
	struct prog b;
	struct buf ib, db;
	pthread_t th[8];
	uint64_t t0, t1, most = 0, all = 0, sum = 0;
	uint32_t i, n;

	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	CHECK(prog_open(&flooder) == 0 && buf_all(&flooder, &flood_ib, 4096, GTT, VA(1)) == 0 && buf_all(&flooder, &flood_d, 4096, GTT, VA(2)) == 0);
	if (bad)
		return;
	put(flood_ib.p, 0, VA(2), 1);
	cez_prog_memory(flood_stack, sizeof(flood_stack));
	flood_on = 1;
	for (i = 0; i < 8; i++)
{
		pthread_attr_t at;

		CHECK(pthread_attr_init(&at) == 0 && pthread_attr_setstack(&at, flood_stack[i], sizeof(flood_stack[i])) == 0 &&
		    pthread_create(&th[i], &at, flood, (void *)(intptr_t)i) == 0);
		pthread_attr_destroy(&at);
	}
	usleep(500000);
	for (n = 0, t0 = ms(); ms() - t0 < 5000 && !bad; n++) {
		t1 = ms();
		CHECK(job(&b, &ib, &db, n & 1, 0, n % 64, n) == 0 && db.p[n % 64] == n);
		t1 = ms() - t1;
		most = t1 > most ? t1 : most;
		sum += t1;
	}
	flood_on = 0;
	for (i = 0; i < 8; i++) {
		pthread_join(th[i], NULL);
		all += flood_n[i];
	}
	printf("flood: %llu jobs of the one program; the other got %u done, %llu ms on average, %llu at most\n", (unsigned long long)all, n,
	    (unsigned long long)(n ? sum / n : 0), (unsigned long long)most);
	CHECK(all > 100 && most < 1000);
	xkpi_gate_close(flooder.cl);
	xkpi_gate_close(b.cl);
}

/* what is held just now, of the graphics memory and of the machine's memory given to the chip, each by itself: amdgpu's own counters */
static void
t_mem(void)
{
	static const struct { uint32_t query; const char *what; } q[] = { { AMDGPU_INFO_VRAM_USAGE, "graphics memory" }, { AMDGPU_INFO_GTT_USAGE, "the machine's memory" } };
	static uint64_t v;
	struct prog p;
	int i;

	CHECK(prog_open(&p) == 0);
	cez_prog_memory(&v, sizeof(v));
	for (i = 0; i < (int)nitems(q); i++) {
		struct drm_amdgpu_info a = { .return_pointer = (uintptr_t)&v, .return_size = sizeof(v), .query = q[i].query };

		v = ~0ull;
		CHECK(CALL(&p, 0x45, a) == 0 && v != ~0ull);
		printf("mem: %s: %llu KB held\n", q[i].what, (unsigned long long)v >> 10);
	}
	xkpi_gate_close(p.cl);
}

/* a program with a great many threads, each waiting in a call at the same time: the layer keeps every sleeper, however many come */
enum { CROWD = 2000 };
static volatile int crowd_on, crowd_in;
static struct prog crowd_p;
static uint32_t crowd_h[1];

static void *
crowd(void *arg)
{
	int r = 0;

	(void)arg;
	__sync_fetch_and_add(&crowd_in, 1);
	while (crowd_on && (r == 0 || r == ETIMEDOUT || r == ETIME)) {
		struct drm_syncobj_wait w = { .handles = (uintptr_t)crowd_h, .count_handles = 1, .timeout_nsec = INT64_MAX,
		    .flags = DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT };

		r = CALL(&crowd_p, 0xc3, w);
	}
	return (NULL);
}

static void
t_crowd(void)
{
	static pthread_t th[CROWD];
	struct drm_syncobj_create c = { 0 };
	struct prog b;
	struct buf ib, db;
	pthread_attr_t at;
	uint64_t t0, t1, most = 0;
	uint32_t n;
	int i, made;

	CHECK(prog_open(&b) == 0 && buf_all(&b, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&b, &db, 4096, GTT, VA(2)) == 0);
	CHECK(prog_open(&crowd_p) == 0 && CALL(&crowd_p, 0xbf, c) == 0);
	if (bad)
		return;
	crowd_h[0] = c.handle;
	cez_prog_memory(crowd_h, sizeof(crowd_h));
	crowd_on = 1;
	CHECK(pthread_attr_init(&at) == 0 && pthread_attr_setstacksize(&at, 256 * 1024) == 0);
	for (made = 0; made < CROWD && pthread_create(&th[made], &at, crowd, NULL) == 0; made++)
		;
	pthread_attr_destroy(&at);
	for (i = 0; i < 300 && crowd_in < made; i++)
		usleep(100000);
	usleep(500000);
	for (n = 0, t0 = ms(); ms() - t0 < 3000 && !bad; n++) {
		t1 = ms();
		CHECK(job(&b, &ib, &db, n & 1, 0, n % 64, n) == 0 && db.p[n % 64] == n);
		t1 = ms() - t1;
		most = t1 > most ? t1 : most;
	}
	printf("crowd: %d threads wait, %d began; the other program got %u jobs done, %llu ms at most\n", made, crowd_in, n, (unsigned long long)most);
	crowd_on = 0;
	for (i = 0; i < made; i++)
		pthread_join(th[i], NULL);
	CHECK(made > 1000 && n > 0);
	xkpi_gate_close(crowd_p.cl);
	CHECK(job(&b, &ib, &db, 0, 0, 1, 77) == 0 && db.p[1] == 77);
	xkpi_gate_close(b.cl);
}

/* What Vulkan does with a sparse buffer: a range without memory behind it is reserved in one call and given back in one call, 8 GiB and far more */
static int
range_op(struct prog *p, uint64_t at, uint64_t size, uint32_t op, uint32_t flags)
{
	struct drm_amdgpu_gem_va v = { .operation = op, .flags = flags, .va_address = at, .map_size = size };

	return (CALL(p, 0x48, v));
}

static struct prog ranger;
static volatile int range_r, range_done;

static void *
range_clear(void *size)
{
	range_r = range_op(&ranger, 1ull << 44, (uintptr_t)size, AMDGPU_VA_OP_CLEAR, 0);
	range_done = 1;
	return (NULL);
}

static void
t_range(void)
{
	const uint64_t at = 1ull << 44, gig = 1ull << 30, sizes[] = { 8, 1024, 64 * 1024 };
	struct prog a, b;
	struct buf ib, d, e, first, bi, bd;
	uint64_t t0, t1, i, n, most = 0, each[5], made[5];
	pthread_attr_t pa;
	pthread_t th;
	int k, r;

	CHECK(prog_open(&a) == 0 && buf_all(&a, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&a, &d, 4096, GTT, VA(2)) == 0);
	CHECK(prog_open(&b) == 0 && buf_all(&b, &bi, 4096, GTT, VA(1)) == 0 && buf_all(&b, &bd, 4096, GTT, VA(2)) == 0);
	for (k = 0; k < (int)nitems(sizes); k++) {
		uint64_t size = sizes[k] * gig;

		t0 = ms();
		CHECK(range_op(&a, at, size, AMDGPU_VA_OP_MAP, AMDGPU_VM_PAGE_PRT) == 0);
		t1 = ms();
		CHECK(range_op(&a, at, size, AMDGPU_VA_OP_CLEAR, 0) == 0);
		printf("range: %llu GiB reserved in %llu ms, given back in %llu ms", (unsigned long long)sizes[k], (unsigned long long)(t1 - t0),
		    (unsigned long long)(ms() - t1));
		CHECK(ms() - t0 < 1000);
		t0 = ms();
		CHECK(range_op(&a, at, size, AMDGPU_VA_OP_CLEAR, 0) == 0);	/* never reserved */
		/* only partly: one page in the first, one across the end */
		CHECK(buf_gpu_flags(&a, &d, at + 12288, AMDGPU_VA_OP_MAP, 0) == 0);
		CHECK(range_op(&a, at + size - 4096, 8192, AMDGPU_VA_OP_MAP, AMDGPU_VM_PAGE_PRT) == 0);
		CHECK(range_op(&a, at, size, AMDGPU_VA_OP_CLEAR, 0) == 0);
		CHECK(range_op(&a, at + size, 4096, AMDGPU_VA_OP_CLEAR, 0) == 0);
		/* all of it is free again, so it can be reserved again; then taken back by its start alone */
		CHECK(range_op(&a, at, size, AMDGPU_VA_OP_MAP, AMDGPU_VM_PAGE_PRT) == 0);
		CHECK(range_op(&a, at, size, AMDGPU_VA_OP_UNMAP, AMDGPU_VM_PAGE_PRT) == 0);
		printf(", never or partly reserved in %llu ms\n", (unsigned long long)(ms() - t0));
		CHECK(ms() - t0 < 1000);
	}
	/* sizes that wrap around or end outside of the address space */
	CHECK(range_op(&a, at, ~0ull << 12, AMDGPU_VA_OP_CLEAR, 0) == EINVAL);
	CHECK(range_op(&a, at, 1ull << 48, AMDGPU_VA_OP_CLEAR, 0) == EINVAL);
	CHECK(range_op(&a, at, 0, AMDGPU_VA_OP_CLEAR, 0) == EINVAL);
	/* a program with as many places as it may have still gets rid of them, and another one's jobs go on meanwhile */
	CHECK(range_op(&a, VA(20), 12288, AMDGPU_VA_OP_MAP, AMDGPU_VM_PAGE_PRT) == 0);
	CHECK(buf_new(&a, &first, 64 << 20, GTT, 0) == 0);
	for (i = 0; i < 4096 && buf_new(&a, &e, 64 << 20, GTT, 0) == 0; i++)
		;
	for (n = 0, r = 0; n < 1 << 20 && r == 0; n++)
		r = buf_gpu_flags(&a, &d, at + 8 * gig - ((n + 1) << 13), AMDGPU_VA_OP_MAP, AMDGPU_VM_DELAY_UPDATE);
	CHECK(r == ENOMEM);
	/* a hole in the middle of a mapping makes one more, and with DELAY_UPDATE the old ones stay for now: both still refused */
	CHECK(range_op(&a, VA(20) + 4096, 4096, AMDGPU_VA_OP_CLEAR, 0) == ENOMEM);
	CHECK(range_op(&a, VA(20), 4096, AMDGPU_VA_OP_CLEAR, AMDGPU_VM_DELAY_UPDATE) == ENOMEM);
	CHECK(range_op(&a, VA(20), 4096, AMDGPU_VA_OP_CLEAR, 0) == 0);
	ranger = a;
	t0 = ms();
	cez_prog_memory(flood_stack, sizeof(flood_stack));
	CHECK(pthread_attr_init(&pa) == 0 && pthread_attr_setstack(&pa, flood_stack[0], sizeof(flood_stack[0])) == 0 &&
	    pthread_create(&th, &pa, range_clear, (void *)(uintptr_t)(8 * gig)) == 0);
	for (i = 0; !bad && (!range_done || i == 0); i++) {
		t1 = ms();
		CHECK(job(&b, &bi, &bd, i & 1, 0, i % 64, (uint32_t)i) == 0 && bd.p[i % 64] == (uint32_t)i);
		t1 = ms() - t1;
		most = t1 > most ? t1 : most;
	}
	pthread_join(th, NULL);
	printf("range: 8 GiB with %llu places, at the limit: %d after %llu ms; another program's %llu jobs meanwhile took %llu ms at most\n",
	    (unsigned long long)n - 1, range_r, (unsigned long long)(ms() - t0), (unsigned long long)i, (unsigned long long)most);
	CHECK(range_r == 0 && most < 1000);
	/* room for page tables: amdgpu makes them for what is given back, too */
	{
		struct drm_gem_close c = { .handle = first.h };

		CHECK(CALL(&a, 0x09, c) == 0);
	}
	CHECK(range_op(&a, at, 8 * gig, AMDGPU_VA_OP_CLEAR, 0) == 0);	/* what stood in line for want of that room */
	/* the time for one place must not grow with their number, neither for making them nor for giving them back */
	for (k = 1; k <= 4; k *= 2) {
		t0 = ms();
		for (i = 0; i < 100000u * k; i++)
			CHECK(buf_gpu_flags(&a, &d, at + (i << 13), AMDGPU_VA_OP_MAP, AMDGPU_VM_DELAY_UPDATE) == 0);
		made[k] = (ms() - t0) / k;
		t0 = ms();
		CHECK(range_op(&a, at, 8 * gig, AMDGPU_VA_OP_CLEAR, 0) == 0);
		each[k] = (ms() - t0) / k;
		printf("range: %d places: for each 100000, made in %llu ms, given back in %llu ms\n", 100000 * k, (unsigned long long)made[k],
		    (unsigned long long)each[k]);
		CHECK(made[k] < 3 * made[1] + 500 && each[k] < 3 * each[1] + 500);
	}
	CHECK(buf_gpu_flags(&a, &d, at, AMDGPU_VA_OP_MAP, 0) == 0);
	CHECK(job(&a, &ib, &d, GFX, 0, 3, 77) == 0 && d.p[3] == 77);
	xkpi_gate_close(b.cl);
	xkpi_gate_close(a.cl);
}

/* eight threads, each its own program, make the same bad call at the same moment, a few thousand different ones. The driver writes each way of
 * failing down once: a line that is there twice, or more than 32 of them, means the threads got into each other's way in its list. Needs a fresh
 * driver, whose list is still empty. The caller counts the lines ("gate: ioctl X failed: R"). */
static int kinds_at, kinds_go[4096], kinds_seen;

static void *
kinds(void *arg)
{
	static const struct { uint8_t nr; uint16_t size; } cmds[] = { { 0x09, 8 }, { 0x0c, 16 }, { 0x40, 32 }, { 0x41, 8 }, { 0x42, 16 }, { 0x43, 24 },
		{ 0x45, 32 }, { 0x46, 288 }, { 0x48, 40 }, { 0x50, 16 }, { 0x53, 8 }, { 0x54, 32 }, { 0xbf, 8 }, { 0xc0, 8 }, { 0xc4, 16 }, { 0xc5, 16 },
		{ 0xcb, 24 }, { 0xcc, 32 }, { 0xcd, 24 } };
	uint64_t x = 7;
	struct prog p;
	int i, k, n = 0;

	if (prog_open(&p) != 0) {
		bad = 1;
		return (NULL);
	}
	__atomic_add_fetch(&kinds_at, 1, __ATOMIC_SEQ_CST);
	while (__atomic_load_n(&kinds_at, __ATOMIC_SEQ_CST) < 8 && !bad)
		;
	for (i = 0; i < 4096 && !bad; i++) {
		uint32_t a[80] = { 0 }, c = (uint32_t)((x = x * 6364136223846793005ull + 1442695040888963407ull) >> 33) % nitems(cmds);

		for (k = 0; k < cmds[c].size / 4; k++) {
			uint32_t v = (uint32_t)((x = x * 6364136223846793005ull + 1442695040888963407ull) >> 33);

			a[k] = v % 3 == 0 ? v % 7 : v % 3 == 1 ? 1u << (v >> 8) % 32 : v;
		}
		__atomic_add_fetch(&kinds_go[i], 1, __ATOMIC_SEQ_CST);
		for (k = 0; __atomic_load_n(&kinds_go[i], __ATOMIC_SEQ_CST) < 8 && !bad; k++)
			if (k > 20000)	/* some of the eight have no processor: give them this one, or each meeting costs a whole time slice */
				sched_yield();
		n += xkpi_gate_ioctl(p.cl, 0xc0006400u | (uint32_t)cmds[c].size << 16 | cmds[c].nr, a) != 0;
	}
	__atomic_add_fetch(&kinds_seen, n, __ATOMIC_SEQ_CST);
	xkpi_gate_close(p.cl);
	(void)arg;
	return (NULL);
}

static void
t_kinds(void)
{
	pthread_t th[8];
	struct prog p;
	int i;

	cez_prog_memory(flood_stack, sizeof(flood_stack));
	for (i = 0; i < 8; i++) {
		pthread_attr_t at;

		CHECK(pthread_attr_init(&at) == 0 && pthread_attr_setstack(&at, flood_stack[i], sizeof(flood_stack[i])) == 0 &&
		    pthread_create(&th[i], &at, kinds, NULL) == 0);
		pthread_attr_destroy(&at);
	}
	for (i = 0; i < 8; i++)
		pthread_join(th[i], NULL);
	printf("kinds: %d of %d calls refused\n", kinds_seen, 8 * 4096);
	CHECK(kinds_seen > 8 * 1000);
	CHECK(prog_open(&p) == 0);
	xkpi_gate_close(p.cl);
}

/* refused mappings and connections, over and over: each is refused, and the driver's log doesn't grow with them (run.sh counts its lines) */
static void
t_refused(void)
{
	struct prog p;
	void *c[64];
	uint64_t a;
	int i, n = 0, no = 0;

	CHECK(prog_open(&p) == 0);
	for (i = 0; i < 2000 && !bad; i++) {
		CHECK(xkpi_gate_mmap(p.cl, NULL, 1, 4096, 0, &a) != 0);
		CHECK(xkpi_gate_mmap(p.cl, NULL, 0x7000000000ull + i * 4096ull, 4096, 0, &a) != 0);
	}
	xkpi_gate_close(p.cl);
	for (i = 0; i < 2000 && !bad; i++) {
		void *x;

		if (xkpi_gate_open(9999, 0, &x) != 0)
			no++;
		else if (n < 64)
			c[n++] = x;
		else
			CHECK(!"more than 64 connections");
	}
	printf("refused: 4000 mappings, %d of 2000 connections, %d open\n", no, n);
	CHECK(no > 1900);
	while (n > 0)
		xkpi_gate_close(c[--n]);
	CHECK(prog_open(&p) == 0);
	xkpi_gate_close(p.cl);
}

/* a buffer in the machine's memory whose pages lie scattered is entered in the page tables by copies out of the command buffer. Such a buffer at
 * every place in its first 2 MiB: the entries before the border fill that command buffer to every degree, the ones behind it need the next one.
 * In amdgpu of Linux 6.14 the driver reckons with the rest of the old one there; a rest of 14 or 15 words makes a copy of nothing, which the copy
 * engine takes for 4 MiB, over whatever lies behind the page table. Another program's memory and work must stay as they are */
static void
t_scatter(void)
{
	static struct buf mark[64];
	struct prog a, b;
	struct buf s, bi, bd;
	uint32_t i, k, n = 0, hurt = 0, lost = 0;

	CHECK(prog_open(&a) == 0 && prog_open(&b) == 0);
	CHECK(buf_all(&b, &bi, 4096, GTT, VA(1)) == 0 && buf_all(&b, &bd, 4096, GTT, VA(2)) == 0);
#ifndef __APPLE__
	cez_host_scatter = 1;		/* in macOS they lie as they lie */
#endif
	CHECK(buf_all(&a, &s, 2 << 20, GTT, VA(1)) == 0);
#ifndef __APPLE__
	cez_host_scatter = 0;
#endif
	for (; n < nitems(mark) && buf_new(&b, &mark[n], 1 << 20, VRAM, AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED) == 0 && buf_cpu(&b, &mark[n]) == 0; n++)
		for (i = 0; i < 1 << 18; i++)
			mark[n].p[i] = n << 20 | i;
	CHECK(n > 8);
	for (i = 1; i < 512 && !bad; i++) {
		CHECK(buf_gpu(&a, &s, (3ull << 40) - i * 4096, AMDGPU_VA_OP_MAP) == 0);
		CHECK(buf_gpu(&a, &s, (3ull << 40) - i * 4096, AMDGPU_VA_OP_UNMAP) == 0);
	}
	for (i = 0; i < 4; i++)
		lost += !(job(&b, &bi, &bd, i & 1, 0, i, i + 7) == 0 && bd.p[i] == i + 7);
	for (k = 0; k < n; k++)
		for (i = 0; i < 1 << 18; i++)
			hurt += mark[k].p[i] != (k << 20 | i);
	printf("scatter: %u of another program's %u words changed, %u of its 4 jobs lost\n", hurt, n << 18, lost);
	CHECK(hurt == 0 && lost == 0);
	xkpi_gate_close(a.cl);
	xkpi_gate_close(b.cl);
}

/* a program goes right after it changed its address space. Each change ends with an invalidation of the GPU's copy of the page table,
 * and amdgpu remembers only the newest: when an older one ended after that, it counted on in the memory of the closed connection */
static void
t_changes(void)
{
	struct prog a;
	struct buf ib, d, s;
	uint32_t i, k, before = cez_host_late(), n;

#ifndef __APPLE__
	cez_host_slow = 1;
#endif
	for (k = 0; k < 100 && !bad; k++) {
		CHECK(prog_open(&a) == 0);
		CHECK(buf_all(&a, &ib, 4096, GTT, VA(1)) == 0 && buf_all(&a, &d, 4096, GTT, VA(2)) == 0 && buf_new(&a, &s, 4096, GTT, 0) == 0);
		CHECK(job(&a, &ib, &d, 0, 0, 0, k + 1) == 0 && d.p[0] == k + 1);	/* the chip knows its address space now */
		for (i = 0; i < 4; i++) {
			CHECK(buf_gpu(&a, &s, VA(8), AMDGPU_VA_OP_MAP) == 0);
			CHECK(buf_gpu(&a, &s, VA(8), AMDGPU_VA_OP_UNMAP) == 0);
			usleep(10000);		/* the next change isn't sent before this one has ended */
		}
		xkpi_gate_close(a.cl);
	}
#ifndef __APPLE__
	cez_host_slow = 0;
#endif
	usleep(100000);
	n = cez_host_late() - before;
	printf("changes: %u programs, %u pieces of memory written to after they were given back\n", k, n);
	CHECK(n == 0);
}

/* the kernel keeps a record of every place a buffer is mapped at: they count as the program's memory. And no list of sync objects is longer than
 * all a program may have */
static void
t_maps(void)
{
	struct prog a, b;
	struct buf d, e;
	const uint64_t most = (96 << 20) / 128;		/* more than fit into what is left. Downwards: linuxkpi's interval tree looks from its lowest address on */
	uint64_t i, t0, page = 0;
	uint32_t *h;
	int r = 0;

	CHECK(prog_open(&a) == 0 && prog_open(&b) == 0 && buf_new(&a, &d, 4096, GTT, 0) == 0);
	for (i = 0; i < 4096 && buf_new(&a, &e, 64 << 20, GTT, 0) == 0; i++)	/* its share of memory, but for less than 64 MiB */
		;
	CHECK(i > 0 && i < 4096);
	for (i = 0, t0 = ms(); i < most && r == 0 && !bad; i++)
		r = buf_gpu_flags(&a, &d, (1ull << 46) - (++page << 13), AMDGPU_VA_OP_MAP, AMDGPU_VM_DELAY_UPDATE);
	printf("maps: one buffer mapped at %llu places in %llu ms, then %d\n", (unsigned long long)i,
	    (unsigned long long)(ms() - t0), r);
	CHECK(r == ENOMEM);
	CHECK(buf_all(&b, &e, 1 << 20, GTT, VA(1)) == 0);
	/* taken away again, there is room */
	for (i = 1; i <= 100; i++)
		CHECK(buf_gpu_flags(&a, &d, (1ull << 46) - ((page - i) << 13), AMDGPU_VA_OP_UNMAP, AMDGPU_VM_DELAY_UPDATE) == 0);
	CHECK(buf_gpu_flags(&a, &d, VA(8), AMDGPU_VA_OP_MAP, AMDGPU_VM_DELAY_UPDATE) == 0);
	t0 = ms();
	xkpi_gate_close(a.cl);
	printf("maps: closing took %llu ms\n", (unsigned long long)(ms() - t0));
	/* the same buffer in the program's own memory again and again: a record each */
	{
		uint64_t before[8], after[8];
		uint32_t *first = e.p;

		xkpi_apps_use(before);
		for (i = 0; i < 1000; i++)
			CHECK(buf_cpu(&b, &e) == 0);
		xkpi_apps_use(after);
		printf("maps: 1000 mappings in the program count as %llu KiB\n", (unsigned long long)(after[1] + after[3] - before[1] - before[3]) >> 10);
		CHECK(after[1] + after[3] - before[1] - before[3] >= 1000 * 512);
		e.p = first;
	}
	/* two million times the same sync object */
	h = calloc(2000000, sizeof(*h));
	{
		struct drm_syncobj_create c = { .flags = DRM_SYNCOBJ_CREATE_SIGNALED };
		struct drm_syncobj_array s = { .handles = (uintptr_t)h, .count_handles = 2000000 };

		CHECK(h != NULL && CALL(&b, 0xbf, c) == 0);
		cez_prog_memory(h, 2000000 * sizeof(*h));
		for (i = 0; i < 2000000; i++)
			h[i] = c.handle;
		r = CALL(&b, 0xc5, s);
		printf("maps: a list of 2000000 sync objects: %d\n", r);
		CHECK(r != 0);
		s.count_handles = 1000;
		CHECK(CALL(&b, 0xc5, s) == 0);
		cez_prog_memory(NULL, 0);
	}
	free(h);
	xkpi_gate_close(b.cl);
}

static const struct { const char *name; void (*fn)(void); } tests[] = {
	{ "busy", t_busy },
	{ "vmid", t_vmid },
	{ "reach", t_reach },
	{ "regread", t_regread },
	{ "nonsense", t_nonsense },
	{ "leftover", t_leftover },
	{ "apart", t_apart },
	{ "seen", t_seen },
	{ "aparthung1", t_aparthung1 },
	{ "aparthung2", t_aparthung2 },
	{ "aparthung3", t_aparthung3 },
	{ "aparthung4", t_aparthung4 },
#ifndef __APPLE__
	{ "wipeonce", t_wipeonce },
	{ "wipehang", t_wipehang },
	{ "wipeshut", t_wipeshut },
	{ "died", t_died },
	{ "price", t_price },
	{ "behind", t_behind },
	{ "turn", t_turn },
	{ "holderwake", t_holder_wake },
	{ "newcomers", t_newcomers },
	{ "innocent", t_innocent },
	{ "wait", t_wait },
	{ "counts", t_counts },
#else
	{ "holds", t_holds },
	{ "desk", t_desk },
#endif
	{ "wiped", t_wiped },
	{ "flood", t_flood },
	{ "maps", t_maps },
	{ "scatter", t_scatter },
	{ "changes", t_changes },
	{ "refused", t_refused },
	{ "brim", t_brim },
	{ "crowd", t_crowd },
	{ "mem", t_mem },
	{ "range", t_range },
	{ "kinds", t_kinds },
	{ "prog", t_prog },
	{ "compute", t_compute },
	{ "register", t_register },
	{ "reggfx", t_reggfx },
	{ "regcomp", t_regcomp },
	{ "straygfx", t_straygfx },
	{ "straycomp", t_straycomp },
	{ "again", t_again },
	{ "stray", t_stray },
	{ "spaces", t_spaces },
#ifndef __APPLE__
	{ "twinbuf", t_twinbuf },
	{ "twincopy", t_twincopy },
	{ "twinlate", t_twinlate },
#endif
	{ "alias", t_alias },
	{ "endless", t_endless },
	{ "stubborn", t_stubborn },
	{ "stuck", t_stuck },
	{ "queue", t_queue },
	{ "double", t_double },
	{ "killnext", t_killnext },
	{ "killcomp", t_killcomp },
	{ "killboth", t_killboth },
	{ "toldgfx", t_toldgfx },
	{ "toldcomp", t_toldcomp },
	{ "toldlong", t_toldlong },
	{ "toldfull", t_toldfull },
	{ "lost", t_lost },
	{ "length", t_length },
	{ "closed", t_closed },
	{ "exit", t_exit },
#ifndef __APPLE__
	{ "exitlate", t_exitlate },
	{ "exitlive", t_exitlive },
	{ "outlate", t_outlate },
	{ "exitpair", t_exitpair },
#endif
	{ "hog", t_hog },
	{ "fuzz", t_fuzz },
	{ "work", t_work },
#ifndef __APPLE__
	{ "sleep", t_sleep },
	{ "sleepbusy", t_sleepbusy },
	{ "sleepdesk", t_sleepdesk },
	{ "offdesk", t_offdesk },
	{ "sleeptwin", t_sleeptwin },
	{ "offtwin", t_offtwin },
	{ "offsleep", t_offsleep },
	{ "offbusy", t_offbusy },
	{ "offhung", t_offhung },
	{ "offtwo", t_offtwo },
	{ "offwait", t_offwait },
	{ "sleepwait", t_sleepwait },
	{ "offkept", t_offkept },
	{ "offgone", t_offgone },
	{ "offdeaf", t_offdeaf },
	{ "offnoirq", t_offnoirq },
	{ "offsmu", t_offsmu },
	{ "offpsp", t_offpsp },
	{ "offstuck", t_offstuck },
	{ "offnopost", t_offnopost },
	{ "sleephung", t_sleephung },
	{ "sleeptwo", t_sleeptwo },
	{ "sleepdoor", t_sleepdoor },
	{ "sleeplost", t_sleeplost },
	{ "sleepgone", t_sleepgone },
	{ "sleepdeaf", t_sleepdeaf },
	{ "sleepnoirq", t_sleepnoirq },
#endif
};

int
cez_test(const char *name)
{
	unsigned int i;

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
		if (strcmp(tests[i].name, name) == 0) {
			tests[i].fn();
			return (bad);
		}
	printf("no test %s\n", name);
	return (1);
}
