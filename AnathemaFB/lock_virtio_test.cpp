// lock_watch.h for virtio-gpu: hw_virtio.cpp against virtio_fault_test.cpp's pretend host, with the picture shared (blob) and copied (2D)
#define main virtio_main
#include "virtio_fault_test.cpp"
#undef main
#define LOCK_VIRTIO
#include "lock_watch.h"
static uint64_t lockNow() { return kit::now; }
static void lockPass(uint64_t t) { kit::pass(t); }

static std::vector<uint32_t> frame;            // what came through the display pipe last
static const uint32_t *scanned()
{
	const Screen s = screen[0];
	if (s.id == 77) return frame.data();
	if (!kept.count(s.id)) return nullptr;
	return kept[s.id].blob ? (const uint32_t *)kept[s.id].back : kept[s.id].px.data();
}

static int one(bool b)
{
	blobs = b; scanouts = 1; plug();
	kit::args["anapipeflip"] = 1;
	CHECK(beginServed(fb.hw) && virtioStart(&fb.hw) && virtioSetMode(&fb.hw, 2), "start");
	VHead *v = headOf(&fb.hw);
	fb.fFrameBuffer = v->fbva;
	lock = LockScreen{};
	lock.name = b ? "virtio-gpu, shared picture" : "virtio-gpu, copied picture";
	lock.lit = [] { return screen[0].id != 0; };
	lock.scan = scanned;
	lock.stride = v->stride / 4; lock.width = v->modeW; lock.rows = v->modeH;
	frame.assign((size_t)lock.stride * lock.rows, 0);
	// with the kernel's cached mapping (hw.picture) nothing here is slow. Without the cure's use of it all of it is
	if (!fb.hw.picture) { lock.card = (const uint8_t *)fb.fFrameBuffer; lock.cardLen = (uint64_t)v->stride * v->modeH; }
	LockPath p = {};
	p.plain = true;
	p.draw = [](uint32_t c) { lockFill(fb.fFrameBuffer, c); };
	p.flip = [](uint32_t c) {
		VHead *v = headOf(&fb.hw);
		VPipeFrame f = {};
		f.w = v->modeW; f.h = v->modeH; f.stride = v->stride;
		if (virtioPipeShow(&fb.hw, &f) != kIOReturnSuccess) return false;
		for (uint32_t &x : frame) x = c;
		return true;
	};
	p.home = [] { virtioPipeRelease(&fb.hw); };
	p.frames = [] { for (int i = 0; i < 4; i++) { virtioRefresh(&fb.hw, nullptr); kit::pass(17000000); } };
	p.slept = [] { forget(); powerUp(); };
	const int r = lockRun(p, 100000, kLockNoGap);          // 4 MB in 0.4 s without the cache, the quickest seen (hw.h, picture)
	end(fb.hw);
	fb = AnathemaFB{};
	return r;
}

int main()
{
	(void)virtio_main;
	int r = one(true);
	r |= one(false);
	return r || kit::bad;
}
