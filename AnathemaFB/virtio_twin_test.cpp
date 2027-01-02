// Host test of virtio-gpu's table of surface twins: virtgpu3d.cpp's own lookup and call (glue_parts.sh cuts them out), with the Metal
// layer's side of it (texture.mm): it keeps four images with a twin and gives the oldest one up after the driver took the next.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <algorithm>
#include <vector>
#define CHECK(x) do { if (!(x)) { printf("virtio_twin_test.cpp:%d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef int IOReturn;
typedef const void *task_t;
enum { kIOReturnSuccess, kIOReturnBadArgument, kIOReturnNotPrivileged, kIOReturnNotFound, kIOReturnNotReady, kIOReturnNoResources };
struct IOLock { bool held; };
static void IOLockLock(IOLock *l) { CHECK(!l->held); l->held = true; }
static void IOLockUnlock(IOLock *l) { CHECK(l->held); l->held = false; }
static uint64_t clockNs = 1000000000000ull;
#define mach_absolute_time() clockNs
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
#define FB_LOG(...) ((void)0)
#if __has_include("../shared/twin_room.h")
#include "../shared/twin_room.h"
#endif
#define KERNEL
#include "AnathemaVirtGPU.h"
#undef KERNEL
enum { TWIN_NONE, TWIN_SHOW, TWIN_STALE };
struct VScanout { uint32_t res, width, height, format, stride, offset; };
struct VPipeFrame { uint64_t pa, need; uint32_t sid, w, h; };
struct VGPU {
	IOLock *lock; task_t server; int serverPid; bool usable = true; uint32_t blobAtN = 64; struct { uint64_t off, len; uint32_t res; } blobAt[64];
#include "vg_table.inc"
	uint32_t shownNext;
	struct { void reset() {} } busy;
};
struct FBHW { void *virt; };
static bool twinsUsable(VGPU *g) { return g->usable; }
static IOReturn vgBusy(VGPU *, uint32_t, uint64_t, bool, uint64_t, uint64_t *) { return 0; }
static IOReturn vgFeeds(VGPU *, uint32_t, uint32_t) { return 0; }
static IOReturn feedsAsked(const anvgpu_surface_twin *) { return 0; }
static uint64_t hostVisibleAt(VGPU *, task_t, uint64_t va, uint64_t) { return va; }
static bool vgPipeLookup(VGPU *, const VPipeFrame &f, VScanout *s) { s->res = (uint32_t)(f.pa >> 24); return true; }
#include "vg_twin.inc"

static VGPU g;
static const int kServers[8] = {};
static const int *server = kServers;
static int sets, pid = 100;
static uint32_t ask(uint32_t op, uint32_t sid)
{
	anvgpu_surface_twin t = {sid, op, op == ANVGPU_TWIN_SET ? (uint64_t)sid << 24 : 0, op == ANVGPU_TWIN_SET ? 7680u * 1080 : 0, op == ANVGPU_TWIN_SET ? 7680u : 0, 0};
	uint64_t state = 0;
	sets += op == ANVGPU_TWIN_SET;
	return vgTwin(&g, server, &t, &state) ? 0 : (uint32_t)state;
}
struct Surface { uint32_t sid; bool twinSet; int evicted; };
static std::vector<Surface *> kept;
static void frame(Surface &s)
{
	const uint32_t state = ask(ANVGPU_TWIN_QUERY, s.sid);
	if (s.twinSet && !(state & 2)) s.twinSet = false;
	if (!s.twinSet && state && (s.twinSet = ask(ANVGPU_TWIN_SET, s.sid) & 2)) {
		kept.erase(std::remove(kept.begin(), kept.end(), &s), kept.end());
		kept.push_back(&s);
		if (kept.size() > 4) {
			Surface *old = kept.front();
			kept.erase(kept.begin());
			if (old->twinSet) ask(ANVGPU_TWIN_CLEAR, old->sid), old->twinSet = false, old->evicted++;
		}
	}
	clockNs += 16000000;
	VPipeFrame f = {0, 0, s.sid, 1920, 1080};
	VScanout out = {};
	CHECK((vgTwinLookup(&g, f, &out) == TWIN_SHOW) == s.twinSet && (!s.twinSet || out.res == s.sid));
}

int main()
{
	g.lock = new IOLock();
	FBHW h = {&g};
	virtioServer(&h, server, pid);
	for (uint32_t i = 0; i < 64; i++) g.blobAt[i].res = i;
	static Surface s[64] = {};
	for (uint32_t i = 0; i < 64; i++) s[i].sid = i + 1;
	// a change of the resolution: always new surfaces
	for (int round = 0; round < 12; round++) {
		for (int i = 0; i < 10; i++) for (int k = 0; k < 3; k++) frame(s[round * 3 + k]);
		for (int k = 0; k < 3; k++) CHECK(s[round * 3 + k].twinSet);
		clockNs += 1500000000;
	}
	// two screens with three each: four have a twin and keep it, the others are not asked for again
	for (int i = 0; i < 10; i++) for (int k = 40; k < 46; k++) frame(s[k]);
	int twins = 0;
	const int before = sets;
	for (int i = 0; i < 10; i++) for (int k = 40; k < 46; k++) frame(s[k]);
	for (int k = 40; k < 46; k++) { twins += s[k].twinSet; CHECK(!s[k].evicted); }
	CHECK(twins == 4 && sets == before);
	// the display server dies with four twins, several times; each of its screens says who the next one is
	for (int round = 0; round < 7; round++) {
		kept.clear();
		for (auto &x : s) x.twinSet = false;
		server++;
		for (int screen = 0; screen < 2; screen++) {
			virtioServer(&h, server, pid);
			for (int i = 0; i < 5; i++) for (int k = 0; k < 4; k++) frame(s[round * 4 + k]);
			for (int k = 0; k < 4; k++) CHECK(s[round * 4 + k].twinSet);
		}
	}
	// the same, and each new server's task lies where the old one's was: the old twins are nobody's all the same
	for (int round = 0; round < 7; round++) {
		kept.clear();
		for (auto &x : s) x.twinSet = false;
		pid++;
		virtioServer(&h, server, pid);
		for (int i = 0; i < 5; i++) for (int k = 0; k < 4; k++) frame(s[round * 4 + k]);
		for (int k = 0; k < 4; k++) CHECK(s[round * 4 + k].twinSet);
	}
	delete g.lock;
	printf("virtio twins: ok\n");
}
