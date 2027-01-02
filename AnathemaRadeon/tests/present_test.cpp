// SPDX-License-Identifier: MIT
// present_source_for() as it stands in AnathemaRadeon.cpp (run_present.sh cuts it out), against a descriptor that counts: whatever may be in
// GART after a contained panic stays wired and alive, and nothing else is left behind.
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define PAGE_SIZE 4096ull
#define IOLog(...) ((void)0)
#define IOMallocData malloc
#define IOFreeData(p, n) free(p)
typedef int IOReturn;
typedef uint64_t IOByteCount;
enum { kIOReturnSuccess = 0, kIODirectionOut = 2, kIOMemoryMapperNone = 0 };
static int bad;
#define CHECK(c) do { if (!(c)) { printf("FAILED line %d: %s\n", __LINE__, #c); bad = 1; } } while (0)

struct IOMemoryDescriptor {
	int refs = 1, wired = 0, hole = 0;
	uint64_t getLength() { return 16 * PAGE_SIZE; }
	IOReturn prepare(int) { wired++; return 0; }
	void complete(int) { wired--; }
	void retain() { refs++; }
	void release() { if (--refs == 0) wired = 0; }	// as macOS: the end of a descriptor lets go of its pages
	uint64_t getPhysicalSegment(IOByteCount at, IOByteCount *run, int) { *run = PAGE_SIZE; return hole ? 0 : 0x100000 + at; }
};

static int bindResult, bindDies, unbindDies, bound, binds;
static int xkpi_gate_open(int, int, void **) { return 0; }
static void xkpi_gate_close(void *) {}
static int xkpi_gate_ioctl(void *, unsigned, void *) { return 0; }
static int xkpi_gate_mmap(void *, void *, uint64_t, uint64_t, uint64_t, uint64_t *) { return 0; }
static int xkpi_gate_munmap(void *, uint64_t) { return 0; }
static int xkpi_present_bind(const uint64_t *, uint32_t, void **c) { binds++; if (bindResult == 0) { bound++; *c = &bound; } return bindResult; }
static void xkpi_present_unbind(void *) { bound--; }
static int xkpi_present_copy(void *, uint64_t, uint32_t, uint32_t, uint32_t, uint64_t) { return 0; }
static int xkpi_twin_get(void *, uint64_t, uint64_t, uint32_t, void **) { return ENXIO; }	// run_twins.sh has the twins
static void xkpi_twin_put(void *) {}
static int xkpi_twin_copy(void *, uint32_t, uint32_t, uint32_t, uint64_t) { return ENXIO; }
static void xkpi_thread_release() {}
static int xkpi_awake_call(int (*f)(void *), void *p, int) { return f(p); }
static int xb_guarded_call(int (*f)(void *), void *p, int *aborted);
#include "../present_pages.h"
#include "present_part.inc"
static int
xb_guarded_call(int (*f)(void *), void *p, int *aborted)
{
	gate_call *c = (gate_call *)p;

	*aborted = (c->what == gate_call::BIND && bindDies) || (c->what == gate_call::UNBIND && unbindDies);
	return *aborted ? 0 : f(p);
}

int
main()
{
	present_source *s = nullptr;
	IOMemoryDescriptor m[8], refused, holes, dies, later[3];

	for (int round = 0; round < 3; round++)		// eight surfaces for six places
		for (auto &d : m)
			CHECK(present_source_for(&d, 0, 5 * PAGE_SIZE, &s) == 0 && s->md == &d && d.refs == 2 && d.wired == 1);
	int kept = 0;
	for (auto &d : m) {
		kept += d.refs - 1;
		CHECK(d.wired == d.refs - 1);
	}
	CHECK(kept == 6 && bound == 6);
	bindResult = ENOMEM;
	CHECK(present_source_for(&refused, 0, 4096, &s) == ENOMEM && refused.refs == 1 && refused.wired == 0);
	bindResult = 0;
	holes.hole = 1;
	CHECK(present_source_for(&holes, 0, 4096, &s) == EINVAL && holes.refs == 1 && holes.wired == 0);
	bindDies = 1;
	CHECK(present_source_for(&dies, 0, 4096, &s) == EIO);
	dies.release();					// WindowServer's surface goes
	CHECK(dies.refs == 1 && dies.wired == 1);
	const int before = binds;
	for (auto &d : later) {				// the gate is dead already: nothing of these got into GART
		CHECK(present_source_for(&d, 0, 4096, &s) == EIO && d.refs == 1 && d.wired == 0);
		CHECK(present_source_for(&d, 0, 4096, &s) == EIO && d.refs == 1 && d.wired == 0);
	}
	CHECK(binds == before);
	puts(bad ? "present: FAILED" : "present: ok");
	return bad;
}
