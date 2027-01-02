/* SPDX-License-Identifier: MIT */
/* scanout/xtx_guard.h on a synthetic register BAR and made-up addresses. Builds as C and as C++. */
#include "../scanout/xtx_guard.h"
#include "../scanout/xtx_console.h"
#include "../scanout/xtx_offscreen.h"
#include "../scanout/xtx_blank.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define MIB ((uint64_t)1 << 20)
#define DCN 0x34c0u
#define HUB 0x1a000u
#define DWORDS 0x20000u
#define LOW_BAR 0x90000000u
#define HIGH_BAR ((uint64_t)0x40 << 32)
#define UHD ((uint64_t)3840 * 2160 * 4)

static uint32_t bar[DWORDS];
static uint32_t reads, fail_at;
static struct xtx_guard_regs io;
static struct xtx_guard_state state;
static struct xtx_guard_memory memory;
static struct xtx_guard_plan plan;

static int
rd(void *context, uint32_t dword, uint32_t *value)
{
	assert(context == bar && dword < DWORDS);
	if (++reads == fail_at)
		return (0);
	*value = bar[dword];
	return (1);
}

static uint32_t *hubp(uint32_t n, uint32_t reg) { return (&bar[DCN + reg + n * XTX_HUBP_STRIDE]); }
static uint32_t *otg(uint32_t n) { return (&bar[DCN + XTX_OTG_CONTROL + n * XTX_OTG_STRIDE]); }

/* Construct a settled primary. Tests below also change each copy separately. */
static void
settle(uint32_t n)
{
	*hubp(n, XTX_EARLIEST) = *hubp(n, XTX_INUSE) = *hubp(n, XTX_SURFACE_ADDR);
	*hubp(n, XTX_EARLIEST_HIGH) = *hubp(n, XTX_INUSE_HIGH) = *hubp(n, XTX_SURFACE_ADDR_HIGH);
}

static void
light(uint32_t n, uint32_t width, uint32_t height, uint32_t pitch, uint64_t offset)
{
	const uint64_t address = ((uint64_t)0x8000 << 24) + offset;

	*hubp(n, XTX_HUBP_CNTL) = n << 4;
	*otg(n) = 1;
	*hubp(n, XTX_SURFACE_CONFIG) = 8;
	*hubp(n, XTX_VIEWPORT_SIZE) = height << 16 | width;
	*hubp(n, XTX_SURFACE_PITCH) = pitch - 1;
	*hubp(n, XTX_SURFACE_ADDR) = (uint32_t)address;
	*hubp(n, XTX_SURFACE_ADDR_HIGH) = (uint32_t)(address >> 32);
	settle(n);
}

/* 24 GiB behind a 256 MiB BAR0, the boot picture at its start and on pipe 0 */
static void
card(uint64_t bar0)
{
	uint32_t n;

	memset(bar, 0, sizeof(bar));
	bar[HUB + XTX_FB_BASE] = 0x8000;
	bar[HUB + XTX_FB_TOP] = 0x85ff;
	for (n = 0; n < XTX_PIPES; n++)
		*hubp(n, XTX_HUBP_CNTL) = 1;
	light(0, 3840, 2160, 3840, 0);
	io.read = rd;
	io.context = bar;
	io.bar_bytes = sizeof(bar);
	io.dcn_base = DCN;
	io.mmhub_base = HUB;
	memory.vram_bytes = 24576 * MIB;
	memory.bar0 = bar0;
	memory.bar0_bytes = 256 * MIB;
	memory.boot_fb = bar0;
	memory.boot_fb_bytes = UHD;
	reads = fail_at = 0;
}

static enum xtx_guard_result
run(void)
{
	static const struct xtx_guard_state zero_state = { 0, 0, 0, { { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
	    { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
	    { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } } };
	enum xtx_guard_result r;

	memset(&state, 0xa5, sizeof(state));
	memset(&plan, 0xa5, sizeof(plan));
	r = xtx_guard_sample(&io, &state);
	if (r != XTX_GUARD_OK) {
		assert(memcmp(&state, &zero_state, sizeof(state)) == 0);
		return (r);
	}
	r = xtx_guard_make_plan(&state, &memory, &plan);
	if (r != XTX_GUARD_OK)
		assert(!plan.keep_bytes && !plan.lit && !plan.boot_fb_here && !plan.training_overlap);
	return (r);
}

static int
kept(uint64_t bytes, uint32_t lit, int here)
{
	return (run() == XTX_GUARD_OK && plan.keep_bytes == ((bytes + 4095) & ~(uint64_t)4095) && plan.lit == lit &&
	    plan.boot_fb_here == here);
}

static void
boot_fb(uint64_t bar0)
{
	static const uint32_t offsets[] = { 0, 0x90, 0x4000, 0xffffff };
	uint32_t i;

	for (i = 0; i < 4; i++) {
		card(bar0);
		bar[HUB + XTX_FB_OFFSET] = offsets[i];	/* no CPU address, must not matter */
		assert(kept(UHD, 1, 1));
		memory.boot_fb = bar0 + 64 * MIB;
		assert(kept(64 * MIB + UHD, 1, 1));
		memory.boot_fb = bar0 + 224 * MIB;
		memory.boot_fb_bytes = 32 * MIB;
		assert(kept(256 * MIB, 1, 1));
		memory.boot_fb_bytes++;
		assert(run() == XTX_GUARD_PARTIAL_BOOT_FB);
		memory.boot_fb = bar0 - 4096;
		assert(run() == XTX_GUARD_PARTIAL_BOOT_FB);
		memory.boot_fb_bytes = 512 * MIB;
		assert(run() == XTX_GUARD_PARTIAL_BOOT_FB);
		memory.boot_fb = UINT64_MAX - 100;
		assert(run() == XTX_GUARD_PARTIAL_BOOT_FB);
		/* a second GPU's, touching the window on either side */
		memory.boot_fb = bar0 + 256 * MIB;
		memory.boot_fb_bytes = UHD;
		assert(kept(UHD, 1, 0));
		memory.boot_fb = bar0 - UHD;
		assert(kept(UHD, 1, 0));
	}
	/* BAR0 larger than VRAM: the tail of the window is no memory */
	card(HIGH_BAR);
	memory.bar0_bytes = 32768 * MIB;
	memory.boot_fb += 24576 * MIB - 4096;
	assert(run() == XTX_GUARD_PARTIAL_BOOT_FB);
}

static void
surfaces(void)
{
	uint32_t n, i;

	for (n = 0; n < XTX_PIPES; n++) {
		card(LOW_BAR);
		*hubp(0, XTX_HUBP_CNTL) = 1;
		*otg(0) = 0;
		light(n, 1920, 1080, 2048, 1024 * MIB + 8192);	/* past BAR0 is fine, a pipe reads VRAM itself */
		assert(kept(1024 * MIB + 8192 + 2048 * 1080 * 4, 1, 1));
		*hubp(n, XTX_VIEWPORT_START) = 1080u << 16 | 128;	/* the lower of two pictures */
		assert(kept(1024 * MIB + 8192 + 2048 * 2160 * 4, 1, 1));
		*hubp(n, XTX_VIEWPORT_START) = 129;	/* past the end of the row */
		assert(run() == XTX_GUARD_BAD_SURFACE);
		*hubp(n, XTX_VIEWPORT_START) = 0;
		*hubp(n, XTX_SURFACE_CONFIG) = 24;
		assert(kept(1024 * MIB + 8192 + 2048 * 1080 * 8, 1, 1));
		for (i = 0; i < 0x800; i++) {
			const uint32_t bytes = xtx_guard_pixel_bytes(i & 0x7f);

			*hubp(n, XTX_SURFACE_CONFIG) = i;
			assert((run() == XTX_GUARD_OK) == (!(i & 0x700) && bytes != 0));
		}
		*hubp(n, XTX_SURFACE_CONFIG) = 8;
		*hubp(n, XTX_TILING_CONFIG) = 27;
		assert(run() == XTX_GUARD_BAD_SURFACE);
		*hubp(n, XTX_TILING_CONFIG) = 0;
		*hubp(n, XTX_SURFACE_CONTROL) = 2;
		assert(run() == XTX_GUARD_BAD_SURFACE);
		*hubp(n, XTX_SURFACE_CONTROL) = 0;
		*hubp(n, XTX_VIEWPORT_SIZE) = 1920;
		assert(run() == XTX_GUARD_BAD_SURFACE);
		*hubp(n, XTX_VIEWPORT_SIZE) = 1080u << 16;
		assert(run() == XTX_GUARD_BAD_SURFACE);
		/* the largest that the registers can say, in a card too small for it */
		*hubp(n, XTX_SURFACE_CONFIG) = 26;
		*hubp(n, XTX_VIEWPORT_START) = 0x3fff0000;
		*hubp(n, XTX_VIEWPORT_SIZE) = 0x3fff3fff;
		*hubp(n, XTX_SURFACE_PITCH) = 0x3fff;
		assert(kept(1024 * MIB + 8192 + (uint64_t)16384 * 32766 * 8, 1, 1));
		memory.vram_bytes = 4096 * MIB;
		assert(run() == XTX_GUARD_OUTSIDE_VRAM);
	}
	/* wholly or partly outside VRAM, at both ends, to the byte */
	card(LOW_BAR);
	light(0, 1024, 1024, 1024, 24576 * MIB - 4 * MIB);
	assert(kept(24576 * MIB, 1, 1));
	*hubp(0, XTX_SURFACE_ADDR) += 256;
	settle(0);
	assert(run() == XTX_GUARD_OUTSIDE_VRAM);
	light(0, 1024, 1024, 1024, 24576 * MIB);
	assert(run() == XTX_GUARD_OUTSIDE_VRAM);
	light(0, 1024, 1024, 1024, (uint64_t)0 - 256);
	assert(run() == XTX_GUARD_OUTSIDE_VRAM);
	*hubp(0, XTX_SURFACE_ADDR) = 0x1000;	/* system memory */
	*hubp(0, XTX_SURFACE_ADDR_HIGH) = 0;
	settle(0);
	assert(run() == XTX_GUARD_OUTSIDE_VRAM);
}

static void
point(uint32_t n, uint32_t mode, uint32_t pitch, uint32_t width, uint32_t height, uint64_t offset)
{
	const uint64_t address = ((uint64_t)0x8000 << 24) + offset;

	*hubp(n, XTX_CURSOR_CONTROL) = 0x5000014 | pitch << 16 | mode << 8 | 1;	/* the other fields don't matter */
	*hubp(n, XTX_CURSOR_SIZE) = width << 16 | height;
	*hubp(n, XTX_CURSOR_ADDR) = (uint32_t)address;
	*hubp(n, XTX_CURSOR_ADDR_HIGH) = (uint32_t)(address >> 32);
}

static void
dark_only(void)
{
	struct xtx_offscreen_sample a, b;
	card(HIGH_BAR);
	memory.bar0_bytes = 32768 * MIB;
	memory.boot_fb = LOW_BAR;
	assert(!xtx_offscreen_capture(&a, &io, &memory)); /* lit */
	*hubp(0, XTX_HUBP_CNTL) = 1;
	assert(!xtx_offscreen_capture(&a, &io, &memory)); /* timing still on */
	*otg(0) = 0;
	assert(!xtx_offscreen_capture(&a, &io, &memory)); /* request alone */
	for (unsigned n = 0; n < XTX_PIPES; ++n)
		*hubp(n, XTX_HUBP_CNTL) = 0xf000b | (n << 4);
	assert(xtx_offscreen_capture(&a, &io, &memory));
	assert(xtx_offscreen_capture(&b, &io, &memory));
	assert(xtx_offscreen_stable(&a, &b) && !xtx_offscreen_stable(&a, &a));
	/* A failed second read must invalidate the earlier good sample. */
	fail_at = reads + 1;
	assert(!xtx_offscreen_capture(&b, &io, &memory) && !xtx_offscreen_stable(&a, &b));
	*otg(2) = UINT32_MAX;
	assert(!xtx_offscreen_capture(&b, &io, &memory));
	*otg(2) = 0;
	*hubp(1, XTX_HUBP_CNTL) = 0;
	assert(!xtx_offscreen_capture(&b, &io, &memory));
	*hubp(1, XTX_HUBP_CNTL) = 0xf001b;
	bar[HUB + XTX_FB_OFFSET]++;
	assert(xtx_offscreen_capture(&b, &io, &memory) && !xtx_offscreen_stable(&a, &b));
	bar[HUB + XTX_FB_OFFSET]--;
	memory.bar0 += memory.bar0_bytes;
	assert(xtx_offscreen_capture(&b, &io, &memory) && !xtx_offscreen_stable(&a, &b));
	memory.bar0 = HIGH_BAR;
	memory.bar0_bytes = 256 * MIB;
	assert(!xtx_offscreen_capture(&b, &io, &memory));
	memory.bar0_bytes = 32768 * MIB;
	memory.boot_fb = HIGH_BAR;
	assert(!xtx_offscreen_capture(&b, &io, &memory));
	memory.boot_fb = memory.boot_fb_bytes = 0;
	assert(!xtx_offscreen_capture(&b, &io, &memory));
}

/* Start with the boot console on another adapter and all Navi pipes idle.
 * A wide BAR and a larger MMHUB window do not extend the reported VRAM. */
static void
offscreen(void)
{
	struct xtx_guard_efi hint;
	const uint64_t vram = 24560 * MIB, picture = 3 * MIB;

	card(HIGH_BAR);
	memory.vram_bytes = vram;
	memory.bar0_bytes = 32768 * MIB;
	memory.boot_fb = LOW_BAR;
	memory.boot_fb_bytes = picture;
	*hubp(0, XTX_HUBP_CNTL) = 1;
	*otg(0) = 0;
	assert(kept(0, 0, 0) && !plan.training_overlap);
	assert(xtx_guard_make_efi(&state, &memory, &hint) == XTX_GUARD_OK);
	assert(!hint.base && !hint.bytes && !hint.display.boot_fb_here);

	/* A lit pipe would still count even with the boot console elsewhere. */
	light(0, 1024, 768, 1024, vram - picture);
	assert(kept(vram, 1, 0));
	light(0, 1024, 768, 1024, vram - picture + 256);
	assert(run() == XTX_GUARD_OUTSIDE_VRAM);
	light(0, 1024, 768, 1024, 64 * MIB);
	point(0, 2, 0, 64, 64, vram - 16384);
	assert(kept(vram, 1, 0));
	*hubp(0, XTX_CURSOR_ADDR) += 256;
	assert(run() == XTX_GUARD_OUTSIDE_VRAM);
	*hubp(0, XTX_HUBP_CNTL) = 1;
	*otg(0) = 0;
	assert(kept(0, 0, 0));

	/* A local console ending exactly at the limit fits the footprint,
	 * but not the 32-bit EFI hint. One byte farther is outside VRAM. */
	memory.boot_fb = HIGH_BAR + vram - picture;
	assert(kept(vram, 0, 1));
	assert(xtx_guard_make_efi(&state, &memory, &hint) == XTX_GUARD_EFI_RANGE);
	memory.boot_fb++;
	assert(run() == XTX_GUARD_PARTIAL_BOOT_FB);
	memory.boot_fb = HIGH_BAR + vram;
	assert(run() == XTX_GUARD_PARTIAL_BOOT_FB);
}

/* Separate the GPU memory-controller address from the CPU window. The second GPU's
 * display lies outside the relocated BAR. Never count its address as XTX storage. */
static void
training(void)
{
	const uint64_t bar0 = 0x1000000000ULL;
	const uint64_t boundary = 32 * MIB;
	card(bar0);
	memory.bar0_bytes = 32768 * MIB;
	memory.boot_fb = bar0 + memory.bar0_bytes;
	assert(kept(UHD, 1, 0) && plan.training_overlap);
	light(0, 1024, 768, 1024, boundary);
	assert(kept(boundary + 3 * MIB, 1, 0) && !plan.training_overlap);
	point(0, 2, 0, 64, 64, boundary - 256);
	assert(run() == XTX_GUARD_OK && plan.training_overlap);
	point(0, 2, 0, 64, 64, boundary);
	assert(run() == XTX_GUARD_OK && !plan.training_overlap);
	memory.boot_fb = bar0 + boundary - 1;
	assert(run() == XTX_GUARD_OK && plan.training_overlap);
	memory.boot_fb++;
	assert(run() == XTX_GUARD_OK && !plan.training_overlap);
	memory.boot_fb = bar0 + memory.vram_bytes;
	assert(run() == XTX_GUARD_PARTIAL_BOOT_FB);
}

/* A generous allocation hides changes to the first pixel, pitch and dimensions from the reservation. */
static void
console_picture(void)
{
	static const uint32_t pitches[] = { 1985, 2000 };
	const struct xtx_guard_console c = { 4096, 1920, 1080, 8192, 32 };
	struct xtx_guard_console other;
	uint32_t i, n;
	const uint64_t start = 40 * MIB, pixel = start + c.offset, span = 10 * MIB;

	for (n = 0; n < XTX_PIPES; n++) {
		card(HIGH_BAR);
		*hubp(0, XTX_HUBP_CNTL) = 1;
		*otg(0) = 0;
		if (n & 1)
			memory.bar0_bytes = 32 * 1024 * MIB;
		memory.boot_fb += start;
		memory.boot_fb_bytes = span;
		light(n, 1920, 1080, 2048, pixel);
		assert(kept(start + span, 1, 1));
		assert(xtx_guard_matches_console(&state, &memory, &c));
		other = c;
		other.offset += 4;
		assert(!xtx_guard_matches_console(&state, &memory, &other));
		other = c;
		other.width += (uint64_t)1 << 32;
		assert(!xtx_guard_matches_console(&state, &memory, &other));
		other = c;
		other.depth = 24;
		assert(!xtx_guard_matches_console(&state, &memory, &other));
		light(n, 1920, 1080, 2048, pixel - 4);
		assert(kept(start + span, 1, 1) && !xtx_guard_matches_console(&state, &memory, &c));
		light(n, 1920, 1080, 1920, pixel);
		assert(kept(start + span, 1, 1) && !xtx_guard_matches_console(&state, &memory, &c));
		/* Both decoded pitches would round down to 1984 on the APU path.
		 * This comparison and the footprint use the full Navi 31 pitch. */
		for (i = 0; i < sizeof(pitches) / sizeof(*pitches); i++) {
			const uint64_t row = 4 * pitches[i];
			light(n, 1920, 1080, pitches[i], pixel);
			other = c;
			other.row_bytes = row;
			assert(kept(start + span, 1, 1) && xtx_guard_matches_console(&state, &memory, &other));
			other.row_bytes = 7936;
			assert(!xtx_guard_matches_console(&state, &memory, &other));
			/* Now let the primary determine the end, past the smaller console. */
			memory.boot_fb_bytes = c.offset + other.row_bytes * c.height;
			assert(kept(pixel + row * c.height, 1, 1));
			memory.boot_fb_bytes = span;
		}
		light(n, 1919, 1080, 2048, pixel);
		assert(kept(start + span, 1, 1) && !xtx_guard_matches_console(&state, &memory, &c));
		light(n, 1920, 1079, 2048, pixel);
		assert(kept(start + span, 1, 1) && !xtx_guard_matches_console(&state, &memory, &c));
		light(n, 1920, 1080, 2048, pixel);
		*hubp(n, XTX_SURFACE_CONFIG) = 10;	/* same bytes per pixel, different format */
		assert(kept(start + span, 1, 1) && !xtx_guard_matches_console(&state, &memory, &c));
		*hubp(n, XTX_SURFACE_CONFIG) = 8;
		memory.boot_fb_bytes = c.offset + c.row_bytes * c.height;
		assert(run() == XTX_GUARD_OK && xtx_guard_matches_console(&state, &memory, &c));
		memory.boot_fb_bytes--;
		assert(run() == XTX_GUARD_OK && !xtx_guard_matches_console(&state, &memory, &c));
	}
	/* Tight, unpadded console. No picture and two identical pictures are both ambiguous. */
	card(LOW_BAR);
	other = c;
	other.offset = 0;
	other.row_bytes = 7680;
	memory.boot_fb_bytes = other.row_bytes * other.height;
	light(0, 1920, 1080, 1920, 0);
	assert(run() == XTX_GUARD_OK && xtx_guard_matches_console(&state, &memory, &other));
	point(0, 1, 0, 32, 32, 128 * MIB);
	assert(run() == XTX_GUARD_OK && !xtx_guard_matches_console(&state, &memory, &other));
	*hubp(0, XTX_CURSOR_CONTROL) = 0;
	light(1, 1920, 1080, 1920, 0);
	assert(run() == XTX_GUARD_OK && plan.lit == 2 && !xtx_guard_matches_console(&state, &memory, &other));
	*hubp(1, XTX_HUBP_CNTL) = 1;
	assert(run() == XTX_GUARD_OK && plan.lit == 1 && !xtx_guard_matches_console(&state, &memory, &other));
	*otg(0) = *otg(1) = 0;
	*hubp(0, XTX_HUBP_CNTL) = 1;
	assert(run() == XTX_GUARD_OK && !plan.lit && !xtx_guard_matches_console(&state, &memory, &other));
	/* Same relative offset, but the CPU allocation lies beyond the current BAR0. */
	memory.boot_fb += 300 * MIB;
	light(0, 1920, 1080, 1920, 300 * MIB);
	assert(run() == XTX_GUARD_OK && !plan.boot_fb_here && !xtx_guard_matches_console(&state, &memory, &other));
	/* At 14 bits, 16383 is a width and 16383 encodes a pitch of 16384 pixels. */
	card(HIGH_BAR);
	memory.bar0_bytes = 32 * 1024 * MIB;
	other.width = other.height = 16383;
	other.row_bytes = 65536;
	memory.boot_fb_bytes = other.row_bytes * other.height;
	light(0, 16383, 16383, 16384, 0);
	assert(run() == XTX_GUARD_OK && xtx_guard_matches_console(&state, &memory, &other));
	assert(!xtx_guard_matches_console(NULL, &memory, &c));
	assert(!xtx_guard_matches_console(&state, NULL, &c));
	assert(!xtx_guard_matches_console(&state, &memory, NULL));
}

static void
cursors(void)
{
	static const uint32_t regs[] = { XTX_CURSOR_SIZE, XTX_CURSOR_ADDR, XTX_CURSOR_ADDR_HIGH };
	struct xtx_guard_state before;
	uint32_t n, i, mode, pitch, was;

	for (n = 0; n < XTX_PIPES; n++) {
		card(LOW_BAR);
		*hubp(0, XTX_HUBP_CNTL) = 1;
		*otg(0) = 0;
		light(n, 3840, 2160, 3840, 0);
		for (mode = 0; mode < 8; mode++)
			for (pitch = 0; pitch < 4; pitch++) {
				point(n, mode, pitch, 64, 48, 1024 * MIB);
				if (mode > 5 || pitch == 3)
					assert(run() == XTX_GUARD_BAD_CURSOR);
				else
					assert(kept(1024 * MIB + ((uint64_t)64 << pitch) * 48 * (mode < 4 ? 4 : 8), 1, 1));
			}
		point(n, 2, 0, 65, 64, 1024 * MIB);	/* wider than its rows */
		assert(run() == XTX_GUARD_BAD_CURSOR);
		point(n, 2, 0, 0, 64, 1024 * MIB);
		assert(run() == XTX_GUARD_BAD_CURSOR);
		point(n, 2, 0, 64, 0, 1024 * MIB);
		assert(run() == XTX_GUARD_BAD_CURSOR);
		point(n, 5, 2, 256, 511, 1024 * MIB);	/* the largest */
		assert(kept(1024 * MIB + 256 * 511 * 8, 1, 1));
		point(n, 2, 0, 64, 64, 4096);	/* inside the picture's memory */
		assert(kept(UHD, 1, 1));
		point(n, 2, 0, 64, 64, 24576 * MIB - 16384);
		assert(kept(24576 * MIB, 1, 1));
		*hubp(n, XTX_CURSOR_ADDR) += 256;
		assert(run() == XTX_GUARD_OUTSIDE_VRAM);
		*hubp(n, XTX_CURSOR_ADDR_HIGH) = 0;	/* system memory */
		assert(run() == XTX_GUARD_OUTSIDE_VRAM);

		/* unreadable: always with the control register, with the others only when they count */
		point(n, 2, 0, 64, 64, 1024 * MIB);
		for (i = 0; i < 3; i++) {
			was = *hubp(n, regs[i]);
			*hubp(n, regs[i]) = UINT32_MAX;
			assert(run() == XTX_GUARD_UNREADABLE);
			*hubp(n, XTX_CURSOR_CONTROL) &= ~1u;
			assert(kept(UHD, 1, 1));
			*hubp(n, XTX_CURSOR_CONTROL) |= 1;
			*hubp(n, regs[i]) = was;
		}
		was = *hubp(n, XTX_CURSOR_CONTROL);
		*hubp(n, XTX_CURSOR_CONTROL) = UINT32_MAX;
		assert(run() == XTX_GUARD_UNREADABLE);
		*hubp(n, XTX_CURSOR_CONTROL) = was;

		/* the comparison: the image, not the place */
		assert(run() == XTX_GUARD_OK);
		before = state;
		*hubp(n, XTX_CURSOR_CONTROL) ^= 1u << 24;
		assert(run() == XTX_GUARD_OK && xtx_guard_same(&before, &state));
		*hubp(n, XTX_CURSOR_ADDR) += 4096;
		assert(run() == XTX_GUARD_OK && !xtx_guard_same(&before, &state));
		point(n, 2, 0, 64, 32, 1024 * MIB);
		assert(run() == XTX_GUARD_OK && !xtx_guard_same(&before, &state));
		point(n, 3, 0, 64, 64, 1024 * MIB);
		assert(run() == XTX_GUARD_OK && !xtx_guard_same(&before, &state));
		*hubp(n, XTX_CURSOR_CONTROL) = 0;
		assert(run() == XTX_GUARD_OK && !xtx_guard_same(&before, &state));
		before = state;
		*hubp(n, XTX_CURSOR_ADDR) ^= 4096;
		assert(run() == XTX_GUARD_OK && xtx_guard_same(&before, &state));

		/* a pipe that shows nothing fetches no cursor */
		point(n, 7, 3, 0, 0, 0);
		*hubp(n, XTX_HUBP_CNTL) = 1;
		assert(kept(UHD, 0, 1));
	}
}

static void
pairing(void)
{
	struct xtx_guard_state before;
	uint32_t n, m, k;

	for (n = 0; n < XTX_PIPES; n++)
		for (m = 0; m < XTX_PIPES; m++) {
			if (n == m)
				continue;
			card(LOW_BAR);
			*hubp(0, XTX_HUBP_CNTL) = 1;
			*otg(0) = 0;
			light(n, 1920, 2160, 3840, 0);
			assert(kept(UHD, 1, 1));
			light(m, 1920, 2160, 3840, 64 * MIB);
			*otg(m) = 0;
			*hubp(m, XTX_HUBP_CNTL) = n << 4;	/* fed to pipe n's timing generator */
			assert(run() == XTX_GUARD_UNPAIRED_PIPE);
			for (k = 0x5e0; k < 0x620; k++)
				*hubp(m, k) = 0;
			assert(run() == XTX_GUARD_UNPAIRED_PIPE);
			/* two pairs are two pictures; a blanked pipe under a running generator shows nothing */
			light(m, 1920, 2160, 3840, 64 * MIB);
			assert(kept(64 * MIB + UHD, 2, 1));
			before = state;
			/* Both generators keep running. A different selection can be another live generator or out of range. */
			for (k = 0; k < 16; k++) {
				if (k == m)
					continue;
				*hubp(m, XTX_HUBP_CNTL) = k << 4;
				assert(run() == XTX_GUARD_UNPAIRED_PIPE);
				assert(!xtx_guard_same(&before, &state));
			}
			*hubp(m, XTX_HUBP_CNTL) = 1;
			assert(kept(UHD, 1, 1));
			before = state;
			*hubp(m, XTX_HUBP_CNTL) |= 15 << 4;
			assert(kept(UHD, 1, 1) && xtx_guard_same(&before, &state));
		}
	/* all idle: blanked, reset or with leftovers. Only the boot framebuffer counts */
	for (k = 0; k < 3; k++) {
		card(LOW_BAR);
		for (n = 0; n < XTX_PIPES; n++) {
			light(n, 3840, 2160, k == 2 ? 7 : 3840, 0);
			if (k == 2)
				*hubp(n, XTX_SURFACE_ADDR) = UINT32_MAX;
			*hubp(n, XTX_HUBP_CNTL) = k == 0;
			*otg(n) = 0;
		}
		assert(kept(UHD, 0, 1));
		memory.boot_fb = memory.boot_fb_bytes = 0;
		assert(kept(0, 0, 0));
	}
}

static void
flips(void)
{
	static const struct { uint32_t reg, mask; } checks[] = {
		{ XTX_FLIP_CONTROL, 0x100 }, { XTX_VMID, 0xf },
		{ XTX_EARLIEST, UINT32_MAX }, { XTX_EARLIEST_HIGH, 0xf000ffff },
		{ XTX_INUSE, UINT32_MAX }, { XTX_INUSE_HIGH, 0xf000ffff }
	};
	uint32_t n, i, b;

	for (n = 0; n < XTX_PIPES; n++) {
		card(HIGH_BAR);
		light(n, 1024, 768, 1280, 8192 * MIB + 0x12000);
		assert(run() == XTX_GUARD_OK && plan.keep_bytes < 12288 * MIB);
		for (i = 0; i < sizeof(checks) / sizeof(checks[0]); i++) {
			uint32_t *word = hubp(n, checks[i].reg), was = *word;

			for (b = 0; b < 32; b++) {
				uint32_t bit = 1u << b;

				*word = was ^ bit;
				assert(run() == ((checks[i].mask & bit) ? XTX_GUARD_BAD_SURFACE : XTX_GUARD_OK));
			}
			*word = UINT32_MAX;
			assert(run() == XTX_GUARD_UNREADABLE);
			*word = was;
		}
		/* The old surface is outside the requested reservation. Both in-use words agree with
		 * each other and flip pending is clear, but they still disagree with the request. */
		*hubp(n, XTX_INUSE_HIGH) += 1;
		*hubp(n, XTX_EARLIEST_HIGH) += 1;
		assert(run() == XTX_GUARD_BAD_SURFACE);
		/* Even matching addresses in the same nonzero context are outside this model. */
		for (i = 1; i <= 15; i++) {
			*hubp(n, XTX_VMID) = i;
			*hubp(n, XTX_INUSE_HIGH) = *hubp(n, XTX_EARLIEST_HIGH) = *hubp(n, XTX_SURFACE_ADDR_HIGH) | (i << 28);
			assert(run() == XTX_GUARD_BAD_SURFACE);
		}
		*hubp(n, XTX_VMID) = 0;
		settle(n);
		assert(run() == XTX_GUARD_OK);
		*hubp(n, XTX_HUBP_CNTL) |= 1;
		for (i = 0; i < sizeof(checks) / sizeof(checks[0]); i++)
			*hubp(n, checks[i].reg) = UINT32_MAX;
		assert(run() == XTX_GUARD_OK);
		*otg(n) = 0;
		assert(run() == XTX_GUARD_OK);
	}
}

static void
unreadable(void)
{
	static const uint32_t surface[] = { XTX_SURFACE_CONFIG, XTX_TILING_CONFIG, XTX_VIEWPORT_START, XTX_VIEWPORT_SIZE,
	    XTX_SURFACE_PITCH, XTX_SURFACE_CONTROL, XTX_SURFACE_ADDR, XTX_SURFACE_ADDR_HIGH };
	uint32_t n, i, total, was;

	card(LOW_BAR);
	assert(run() == XTX_GUARD_OK);
	total = reads;
	assert(total == 3 + XTX_PIPES * 14 + 6);	/* one lit pipe */
	for (n = 1; n <= total; n++) {	/* each read failing in turn */
		reads = 0;
		fail_at = n;
		assert(run() == XTX_GUARD_UNREADABLE && reads == n);
	}
	card(LOW_BAR);
	for (i = 0; i < 3; i++) {
		static const uint32_t hub[] = { XTX_FB_BASE, XTX_FB_TOP, XTX_FB_OFFSET };

		was = bar[HUB + hub[i]];
		bar[HUB + hub[i]] = UINT32_MAX;
		assert(run() == XTX_GUARD_UNREADABLE);
		bar[HUB + hub[i]] = was;
	}
	for (n = 0; n < XTX_PIPES; n++) {
		was = *hubp(n, XTX_HUBP_CNTL);
		*hubp(n, XTX_HUBP_CNTL) = UINT32_MAX;
		assert(run() == XTX_GUARD_UNREADABLE);
		*hubp(n, XTX_HUBP_CNTL) = was;
		was = *otg(n);
		*otg(n) = UINT32_MAX;
		assert(run() == XTX_GUARD_UNREADABLE);
		*otg(n) = was;
		for (i = 0; i < 8; i++) {	/* a lit pipe's surface; a blanked one's leftovers don't matter */
			was = *hubp(n, surface[i]);
			*hubp(n, surface[i]) = UINT32_MAX;
			assert(run() == (n == 0 ? XTX_GUARD_UNREADABLE : XTX_GUARD_OK));
			*hubp(n, surface[i]) = was;
		}
	}
	memset(bar, 0xff, sizeof(bar));
	assert(run() == XTX_GUARD_UNREADABLE);

	/* registers past the end of the BAR, or around the end of the numbers, never reach the callback */
	card(LOW_BAR);
	io.bar_bytes = 4 * (uint64_t)(HUB + XTX_FB_BASE) + 3;
	assert(run() == XTX_GUARD_UNREADABLE && reads == 0);
	card(LOW_BAR);
	io.dcn_base = UINT32_MAX - XTX_HUBP_CNTL + 1;
	io.bar_bytes = UINT64_MAX;
	assert(run() == XTX_GUARD_UNREADABLE && reads == 3);
}

static void
inputs(void)
{
	card(LOW_BAR);
	assert(xtx_guard_sample(&io, NULL) == XTX_GUARD_BAD_INPUT && xtx_guard_sample(NULL, &state) == XTX_GUARD_BAD_INPUT);
	io.read = NULL;
	assert(run() == XTX_GUARD_BAD_INPUT);
	card(LOW_BAR);
	io.dcn_base = 0;
	assert(run() == XTX_GUARD_BAD_INPUT);
	card(LOW_BAR);
	io.mmhub_base = 0;
	assert(run() == XTX_GUARD_BAD_INPUT);
	card(LOW_BAR);
	assert(run() == XTX_GUARD_OK && xtx_guard_make_plan(&state, &memory, NULL) == XTX_GUARD_BAD_INPUT &&
	    xtx_guard_make_plan(NULL, &memory, &plan) == XTX_GUARD_BAD_INPUT &&
	    xtx_guard_make_plan(&state, NULL, &plan) == XTX_GUARD_BAD_INPUT);
#define BAD(field, value) do { card(LOW_BAR); memory.field = (value); assert(run() == XTX_GUARD_BAD_INPUT); } while (0)
	BAD(vram_bytes, 0);
	BAD(vram_bytes, 24576 * MIB - 1);
	BAD(bar0, 0);
	BAD(bar0, LOW_BAR + 4096);
	BAD(bar0_bytes, 0);
	BAD(bar0_bytes, 192 * MIB);
	BAD(boot_fb, 0);
	BAD(boot_fb_bytes, 0);

	/* the hub's window must hold all of VRAM */
	card(LOW_BAR);
	bar[HUB + XTX_FB_TOP]--;
	assert(run() == XTX_GUARD_BAD_FB_LOCATION);
	bar[HUB + XTX_FB_TOP] = 0x7fff;
	assert(run() == XTX_GUARD_BAD_FB_LOCATION);
}

/* Compare distinct records that agree on the same inconsistent data.
 * An edit to valid alone also tests each endpoint independently. */
static void
saved_idle(const struct xtx_offscreen_sample *sample)
{
	struct xtx_offscreen_sample a = *sample, b = *sample;
	const uint32_t before = reads;

	a.valid = 2;
	assert(!xtx_offscreen_stable(&a, sample));
	assert(!xtx_offscreen_stable(sample, &a));
#define REFUSE_PAIR(change) do { \
	a = *sample; \
	change; \
	b = a; \
	assert(!xtx_offscreen_stable(&a, &b)); \
} while (0)
	REFUSE_PAIR(a.valid = -1);
	REFUSE_PAIR(a.memory.boot_fb_bytes = 0);
	REFUSE_PAIR(a.memory.bar0_bytes = 256 * MIB);
	REFUSE_PAIR(a.memory.boot_fb = a.memory.bar0);
	REFUSE_PAIR(a.state.fb_top |= 1u << 24);
	REFUSE_PAIR(a.state.fb_top = a.state.fb_base);
	for (unsigned n = 0; n < XTX_PIPES; ++n) {
		REFUSE_PAIR(a.controls.hubp[n] &= ~1u);
		REFUSE_PAIR(a.controls.otg[n] |= XTX_OTG_CURRENT);
		REFUSE_PAIR(a.state.pipe[n].blank = 2);
		REFUSE_PAIR(a.state.pipe[n].running = 1);
		REFUSE_PAIR(a.state.pipe[n].timing ^= 1);
		/* The same TTU setting may persist across two idle captures. */
		a = *sample;
		a.controls.hubp[n] ^= XTX_HUBP_TTU_DISABLE;
		b = a;
		assert(xtx_offscreen_stable(&a, &b));
	}
#undef REFUSE_PAIR
	assert(reads == before);
}

/* Replay the C8 memory geometry independently of the display decision.
 * The console here is synthetic and lives on a different adapter. */
static void
wide_window(void)
{
	struct xtx_offscreen_sample a, b;
	const char *issue;
	unsigned n;

	card(0x2000000000ULL);
	memory.bar0_bytes = 32768 * MIB;
	memory.vram_bytes = 24560 * MIB;
	memory.boot_fb = LOW_BAR;
	for (n = 0; n < XTX_PIPES; ++n) {
		*otg(n) = 0x300;
		*hubp(n, XTX_HUBP_CNTL) = 0xf000b | (n << 4);
	}
	assert(kept(0, 0, 0));
	assert(state.fb_base == 0x8000 && state.fb_top == 0x85ff && !state.fb_offset);
	assert(xtx_offscreen_capture(&a, &io, &memory));

	assert(xtx_offscreen_capture(&b, &io, &memory));
	assert(xtx_offscreen_stable(&a, &b));
	saved_idle(&a);
	for (n = 0; n < XTX_PIPES; ++n) {
		/* Both captures can be idle despite a changed pipe control. */
		*hubp(n, XTX_HUBP_CNTL) ^= XTX_HUBP_TTU_DISABLE;
		assert(xtx_offscreen_capture(&b, &io, &memory));
		assert(!xtx_offscreen_stable(&a, &b));
		*hubp(n, XTX_HUBP_CNTL) ^= XTX_HUBP_TTU_DISABLE;
		*otg(n) = 0;
		assert(xtx_offscreen_capture(&b, &io, &memory));
		assert(!xtx_offscreen_stable(&a, &b));
		*otg(n) = 0x300;
		/* Leftover surface addresses on a blanked pipe may still vary. */
		*hubp(n, XTX_SURFACE_ADDR) ^= 256;
		assert(xtx_offscreen_capture(&b, &io, &memory));
		assert(xtx_offscreen_stable(&a, &b));
		*hubp(n, XTX_SURFACE_ADDR) ^= 256;
		*hubp(n, XTX_HUBP_CNTL) ^= 1u << 4;
		assert(xtx_offscreen_capture(&b, &io, &memory));
		assert(!xtx_offscreen_stable(&a, &b));
		*hubp(n, XTX_HUBP_CNTL) ^= 1u << 4;
	}

	/* The top is inclusive, in 16 MiB units. A single page more
	 * than an exact fit must fail even though BAR0 is much larger. */
	bar[HUB + XTX_FB_TOP] = 0x85fe;
	assert(kept(0, 0, 0));
	assert(xtx_offscreen_capture(&b, &io, &memory));
	assert(!xtx_offscreen_stable(&a, &b));
	memory.vram_bytes += 4096;
	assert(run() == XTX_GUARD_BAD_FB_LOCATION);
	memory.vram_bytes -= 4096;
	bar[HUB + XTX_FB_TOP] = 0x85fd;
	assert(run() == XTX_GUARD_BAD_FB_LOCATION);
	issue = xtx_offscreen_issue(&b, &io, &memory);
	assert(issue && !strcmp(issue, "unsafe-memory") && !b.valid);

	/* Actual pipe controls take precedence over a second memory
	 * refusal. Restoring the measured window cannot clear that guard. */
	for (n = 0; n < XTX_PIPES; ++n)
		*hubp(n, XTX_HUBP_CNTL) = 0xf000a + (n << 4);
	issue = xtx_offscreen_issue(&a, &io, &memory);
	assert(issue && !strcmp(issue, "blank-status-only") && !a.valid);
	assert(xtx_guard_make_plan(&a.state, &memory, &plan) == XTX_GUARD_BAD_FB_LOCATION);
	bar[HUB + XTX_FB_TOP] = 0x85ff;
	issue = xtx_offscreen_issue(&b, &io, &memory);
	assert(issue && !strcmp(issue, "blank-status-only") && !b.valid);
	assert(!xtx_offscreen_stable(&a, &b));

	/* Check both endpoints with pipes blanked. A 24-bit top must
	 * widen before byte conversion, even at the last address. */
	for (n = 0; n < XTX_PIPES; ++n)
		*hubp(n, XTX_HUBP_CNTL) = 1;
	bar[HUB + XTX_FB_BASE] = 0x8001;
	assert(kept(0, 0, 0));
	bar[HUB + XTX_FB_BASE]++;
	assert(run() == XTX_GUARD_BAD_FB_LOCATION);
	bar[HUB + XTX_FB_BASE] = 0;
	bar[HUB + XTX_FB_TOP] = 0xffffff;
	assert(kept(0, 0, 0));
	bar[HUB + XTX_FB_BASE] = 0xffffff;
	assert(run() == XTX_GUARD_BAD_FB_LOCATION);
}

static void
comparison(void)
{
	struct xtx_guard_state before;
	uint32_t *change[8], i;

	card(LOW_BAR);
	assert(run() == XTX_GUARD_OK);
	before = state;
	assert(run() == XTX_GUARD_OK && xtx_guard_same(&before, &state));
	change[0] = hubp(0, XTX_SURFACE_ADDR);
	change[1] = hubp(0, XTX_VIEWPORT_START);
	change[2] = hubp(0, XTX_SURFACE_PITCH);
	change[3] = otg(3);
	change[4] = &bar[HUB + XTX_FB_BASE];
	change[5] = &bar[HUB + XTX_FB_TOP];
	change[6] = &bar[HUB + XTX_FB_OFFSET];
	change[7] = hubp(2, XTX_SURFACE_ADDR);	/* blanked: no change */
	for (i = 0; i < 8; i++) {
		*change[i] ^= 1;
		if (i == 0) settle(0);
		assert(xtx_guard_sample(&io, &state) == XTX_GUARD_OK && xtx_guard_same(&before, &state) == (i == 7));
		*change[i] ^= 1;
		if (i == 0) settle(0);
	}
}

static void
efi(void)
{
	struct xtx_guard_efi hint;
	const uint64_t limit = (uint64_t)1 << 32;

	card(LOW_BAR);
	bar[HUB + XTX_FB_OFFSET] = 0;
	memory.boot_fb += 224 * MIB;
	memory.boot_fb_bytes = 32 * MIB;
	assert(run() == XTX_GUARD_OK);
	assert(xtx_guard_make_efi(&state, &memory, &hint) == XTX_GUARD_OK);
	assert(hint.base == LOW_BAR && hint.bytes == 256 * MIB);
	assert(hint.display.lit == 1 && hint.display.boot_fb_here && hint.display.training_overlap);

	/* A valid surface can be out of reach of the small CPU window. */
	light(0, 1024, 768, 1024, 256 * MIB);
	assert(kept(259 * MIB, 1, 1));
	assert(xtx_guard_make_efi(&state, &memory, &hint) == XTX_GUARD_EFI_RANGE);
	assert(!hint.base && !hint.bytes && !hint.display.keep_bytes && !hint.display.lit &&
	    !hint.display.boot_fb_here && !hint.display.training_overlap);

	/* The cursor alone can extend a prefix one page beyond BAR0. */
	card(LOW_BAR);
	point(0, 1, 0, 32, 16, 256 * MIB);
	assert(kept(256 * MIB + 4096, 1, 1));
	assert(xtx_guard_make_efi(&state, &memory, &hint) == XTX_GUARD_EFI_RANGE && !hint.bytes);
	memory.bar0 = HIGH_BAR;
	memory.bar0_bytes = 32768 * MIB;
	memory.boot_fb = 0;
	memory.boot_fb_bytes = 0;
	assert(xtx_guard_make_efi(&state, &memory, &hint) == XTX_GUARD_OK);
	assert(hint.base == HIGH_BAR && hint.bytes == 256 * MIB + 4096 && !hint.display.boot_fb_here);
	memory.bar0 = UINT64_MAX - memory.bar0_bytes + 1;
	assert(xtx_guard_make_efi(&state, &memory, &hint) == XTX_GUARD_EFI_RANGE && !hint.base && !hint.bytes);

	card(HIGH_BAR);
	memory.bar0_bytes = 32768 * MIB;
	light(0, 1024, 768, 1024, limit - 3 * MIB - 4096);
	assert(kept(limit - 4096, 1, 1));
	assert(xtx_guard_make_efi(&state, &memory, &hint) == XTX_GUARD_OK);
	assert(hint.base == HIGH_BAR && hint.bytes == limit - 4096);
	light(0, 1024, 768, 1024, limit - 3 * MIB);
	assert(kept(limit, 1, 1));
	assert(xtx_guard_make_efi(&state, &memory, &hint) == XTX_GUARD_EFI_RANGE && !hint.bytes);

	card(LOW_BAR);
	memory.vram_bytes = 64 * MIB;
	light(0, 1024, 768, 1024, 53 * MIB);
	assert(kept(56 * MIB, 1, 1));
	assert(xtx_guard_make_efi(&state, &memory, &hint) == XTX_GUARD_OK && hint.bytes == 56 * MIB);
	memory.vram_bytes -= 4096;
	assert(xtx_guard_make_efi(&state, &memory, &hint) == XTX_GUARD_EFI_RANGE && !hint.bytes);
	memory.boot_fb = 0;
	assert(xtx_guard_make_efi(&state, &memory, &hint) == XTX_GUARD_BAD_INPUT && !hint.base && !hint.bytes);
	memory.boot_fb_bytes = 0;
	state.pipe[0].blank = 1;
	assert(xtx_guard_make_efi(&state, &memory, &hint) == XTX_GUARD_OK && !hint.base && !hint.bytes);
	assert(xtx_guard_make_efi(&state, &memory, NULL) == XTX_GUARD_BAD_INPUT);
	assert(xtx_guard_make_efi(NULL, &memory, &hint) == XTX_GUARD_BAD_INPUT && !hint.bytes);
	assert(xtx_guard_make_efi(&state, NULL, &hint) == XTX_GUARD_BAD_INPUT && !hint.bytes);
}

static void
power_readback(void)
{
	struct xtx_power_sample s;
	card(HIGH_BAR);
	/* Three guarded physical observations on WideLab. All four domains
	 * reported this value while the clock and blank requests were clear. */
	for (unsigned n = 0; n < 4; ++n) bar[DCN + 0x81 + 2*n] = 0x10000000u;
	assert(xtx_power_observe(&io, &s) && reads == 4);
	assert(s.desired == 15 && s.code_zero == 15 && !s.code_two && !s.unknown);
	for (unsigned n = 0; n < 4; ++n) {
		assert(s.raw[n] == 0x10000000u);
		bar[DCN + 0x81 + 2*n] = (n << 30) | ((n & 1u) << 28);
	}
	assert(xtx_power_observe(&io, &s));
	assert(s.desired == 10 && s.code_zero == 1 && s.code_two == 4 && s.unknown == 10);
	for (unsigned n = 0; n < 4; ++n) {
		fail_at = reads + n + 1;
		assert(!xtx_power_observe(&io, &s) && reads == fail_at);
		assert(!(s.desired | s.code_zero | s.code_two | s.unknown));
		for (unsigned j = 0; j < 4; ++j) assert(!s.raw[j]);
		assert(xtx_power_observe(&io, &s));
	}
	bar[DCN + 0x87] = UINT32_MAX;
	assert(!xtx_power_observe(&io, &s) && !s.unknown && !s.raw[1]);
	bar[DCN + 0x87] = 0;
	io.bar_bytes = (DCN + 0x88) * 4;
	assert(xtx_power_observe(&io, &s));
	uint32_t before = reads;
	--io.bar_bytes;
	assert(!xtx_power_observe(&io, &s) && reads == before);
	++io.bar_bytes;
	--io.dcn_base;
	assert(!xtx_power_observe(&io, &s) && reads == before);
}

static void
clock_readback(void)
{
	struct xtx_clock_sample s;
	struct xtx_offscreen_sample a;
	const char *issue;
	card(HIGH_BAR);
	memory.bar0_bytes = 32768 * MIB;
	memory.boot_fb = LOW_BAR;
	for (unsigned n = 0; n < XTX_PIPES; ++n) {
		*hubp(n, XTX_HUBP_CLK_CNTL) = 0x500000;
		*hubp(n, XTX_HUBP_CNTL) = 0xf000a | (n << 4);
		*otg(n) = 0x300;
	}
	assert(xtx_clock_observe(&io, &s) && reads == 4);
	assert(!s.enabled && s.disp_r == 15 && !s.dpp_g && s.dcf_r == 15 && !s.dcf_g);
	issue = xtx_offscreen_issue(&a, &io, &memory);
	assert(issue && !strcmp(issue, "blank-status-only") && !a.valid);
	for (unsigned n = 0; n < XTX_PIPES; ++n) {
		assert(a.controls.hubp[n] == (0xf000au | (n << 4)) && a.controls.otg[n] == 0x300);
	}
	/* Same output object, partial second observation. No stale or partial data. */
	*otg(2) = UINT32_MAX;
	issue = xtx_offscreen_issue(&a, &io, &memory);
	assert(issue && !strcmp(issue, "display-unreadable") && !a.valid);
	*otg(2) = 0x300;
	for (unsigned n = 0; n < XTX_PIPES; ++n) {
		assert(!a.controls.hubp[n] && !a.controls.otg[n]);
		*hubp(n, XTX_HUBP_CLK_CNTL) = (1u << (20 + n)) | (n & 1);
		fail_at = reads + n + 1;
		assert(!xtx_clock_observe(&io, &s) && reads == fail_at);
		assert(!(s.enabled | s.disp_r | s.dpp_g | s.dcf_r | s.dcf_g));
	}
	assert(xtx_clock_observe(&io, &s));
	assert(s.enabled == 10 && s.disp_r == 1 && s.dpp_g == 2 && s.dcf_r == 4 && s.dcf_g == 8);
	*hubp(3, XTX_HUBP_CLK_CNTL) = UINT32_MAX;
	assert(!xtx_clock_observe(&io, &s));
	assert(!(s.enabled | s.disp_r | s.dpp_g | s.dcf_r | s.dcf_g));
	*hubp(3, XTX_HUBP_CLK_CNTL) = 0;
	io.bar_bytes = (DCN + XTX_HUBP_CLK_CNTL + 3 * XTX_HUBP_STRIDE + 1) * 4;
	assert(xtx_clock_observe(&io, &s));
	--io.bar_bytes;
	assert(!xtx_clock_observe(&io, &s));
}

static void
blank_refused(const struct xtx_blank_snapshot *a, const struct xtx_blank_snapshot *b,
    enum xtx_blank_result reason)
{
	struct xtx_blank_snapshot c = *b;

	assert(xtx_blank_compare(a, b, 1) == reason);
	assert(xtx_blank_compare(b, &c, 0) == reason);
	assert(!xtx_blank_recheck(a, b, &c));
}

static void
blank_recheck_changes(struct xtx_blank_snapshot b)
{
	struct xtx_blank_snapshot a = b, c = b;

	a.controls.hubp[0] &= ~1u;
	assert(xtx_blank_recheck(&a, &b, &c));
	assert(xtx_blank_compare(&a, &b, 2) == XTX_BLANK_UNKNOWN);
	assert(xtx_blank_compare(&a, &b, 0) == XTX_BLANK_CHANGED);
	assert(!xtx_blank_recheck(NULL, &b, &c));
	assert(!xtx_blank_recheck(&a, NULL, &c));
	assert(!xtx_blank_recheck(&a, &b, NULL));
	assert(!xtx_blank_recheck(&a, &a, &c));
	assert(!xtx_blank_recheck(&a, &b, &a));
	assert(!xtx_blank_recheck(&a, &b, &b));

	/* The same bad word in both samples, then drift in just the second or third. */
#define PROFILE(field, value, reason) do { \
	struct xtx_blank_snapshot x = a, y = b; \
	x.field = y.field = (value); \
	blank_refused(&x, &y, reason); \
	assert(xtx_blank_compare(&a, &y, 1) == XTX_BLANK_CHANGED); \
	assert(!xtx_blank_recheck(&a, &b, &y)); \
} while (0)
	PROFILE(desktop_owner, a.owner, XTX_BLANK_UNKNOWN);
	PROFILE(ip_request, 0, XTX_BLANK_UNSAFE);
	PROFILE(ip_request, 3, XTX_BLANK_UNSAFE); /* enable unchanged */
	PROFILE(pipe_dis, 0, XTX_BLANK_UNSAFE); /* disable bits unchanged */
	PROFILE(pipe_dis, b.pipe_dis | 0x1000u, XTX_BLANK_UNSAFE);
	for (unsigned n = 0; n < XTX_PIPES; ++n) {
		PROFILE(pipe_dis, b.pipe_dis | (1u << n), XTX_BLANK_UNSAFE);
		PROFILE(pg[n], 0, XTX_BLANK_UNSAFE);
		PROFILE(pg[n], b.pg[n] | 0x80000000u, XTX_BLANK_UNSAFE);
		PROFILE(pg[n], b.pg[n] ^ 1u, XTX_BLANK_UNSAFE);
		PROFILE(pg_config[n], 1, XTX_BLANK_UNSAFE);
		PROFILE(pg_config[n], 0x100, XTX_BLANK_UNSAFE);
		PROFILE(pg_config[n], 2, XTX_BLANK_UNSAFE);
		PROFILE(dpp[n], UINT32_MAX, XTX_BLANK_UNSAFE);
		PROFILE(dpp[n], b.dpp[n] ^ 1u, XTX_BLANK_UNSAFE);
		PROFILE(clocks[n], b.clocks[n] ^ 2u, XTX_BLANK_UNSAFE);
		PROFILE(controls.otg[n], 0x200, XTX_BLANK_UNSAFE);
	}
#undef PROFILE

#define STALE(field, value) do { c = b; c.field = (value); assert(!xtx_blank_recheck(&a, &b, &c)); } while (0)
	STALE(owner, 0);
	STALE(desktop_owner, 0);
	STALE(epoch, 0);
	STALE(owner, b.owner + 1);
	STALE(desktop_owner, b.desktop_owner + 1);
	STALE(epoch, b.epoch + 1);
	STALE(bar_bytes, b.bar_bytes - 4);
	STALE(dcn, b.dcn + 1);
	for (unsigned n = 0; n < XTX_PIPES; ++n) {
		STALE(dpp[n], b.dpp[n] & ~(uint32_t)XTX_DPP_CLOCK_ENABLE);
		STALE(clocks[n], b.clocks[n] ^ 1u);
		STALE(clocks[n], b.clocks[n] ^ (1u << 20));
		STALE(controls.hubp[n], b.controls.hubp[n] & ~1u);
		STALE(controls.hubp[n], b.controls.hubp[n] ^ (1u << 4));
		STALE(controls.hubp[n], b.controls.hubp[n] ^ XTX_HUBP_IN_BLANK);
		STALE(controls.otg[n], b.controls.otg[n] ^ 1u);
	}
#undef STALE

	/* Stable post samples cannot repair a stale or unknown initial proof. */
	c = b;
	a.epoch++;
	assert(!xtx_blank_recheck(&a, &b, &c));
	a.epoch = b.epoch = c.epoch = 0;
	assert(!xtx_blank_recheck(&a, &b, &c));
}

/* Check continuity after the first paired observation. Even individually
 * valid later records can belong to a different card or reset epoch. */
static void
series_test(struct xtx_blank_record a, struct xtx_blank_record b, struct xtx_blank_record c,
    struct xtx_memory_record second, struct xtx_memory_record third)
{
	struct xtx_blank_series fresh, seed, s;
	struct xtx_blank_record r = c;
	struct xtx_memory_record m = third;
	++r.sequence;
	++m.sequence;
	memset(&fresh, 0, sizeof fresh);
	seed = fresh;
	assert(xtx_blank_begin(&seed, &a, &b, &c, &second, &third));
	assert(!xtx_blank_begin(NULL, &a, &b, &c, &second, &third));
	assert(!xtx_blank_advance(NULL, &r, &m));
	s = fresh;
	assert(!xtx_blank_advance(&s, &r, &m));
	assert(!xtx_blank_begin(&s, &a, &b, &c, &second, &third));
	s = fresh;
	assert(!xtx_blank_begin(&s, &a, &b, &c, &third, &second));
	assert(!xtx_blank_advance(&s, &r, &m));
	s = seed;
	assert(!xtx_blank_begin(&s, &a, &b, &c, &second, &third));
	assert(!xtx_blank_advance(&s, &r, &m));
	s = seed;
	assert(!xtx_blank_advance(&s, NULL, &m));
	s = seed;
	assert(!xtx_blank_advance(&s, &r, NULL));

	/* Check the accepted pair before use, without waiting for another
	 * sample. Matching tags on the two halves are not enough. */
	struct xtx_blank_series saved = seed;
	assert(xtx_blank_advance(&saved, &r, &m));
	assert(!xtx_blank_revalidate(NULL, &seed));
	s = saved;
	assert(xtx_blank_revalidate(&s, &seed));
	assert(xtx_blank_revalidate(&s, &seed));
	assert(seed.last.sequence == c.sequence && s.last.sequence == r.sequence);
	struct xtx_blank_record later = r;
	struct xtx_memory_record later_mem = m;
	++later.sequence;
	++later_mem.sequence;
	assert(xtx_blank_advance(&s, &later, &later_mem));
	assert(xtx_blank_revalidate(&s, &saved));
	assert(!xtx_blank_revalidate(&s, &seed) && s.tracking == -1);
	s = saved;
	assert(!xtx_blank_revalidate(&s, NULL) && s.tracking == -1);
	s = saved;
	assert(!xtx_blank_revalidate(&s, &s) && s.tracking == -1);
	s = saved;
	assert(!xtx_blank_revalidate(&s, &fresh) && s.tracking == -1);
	struct xtx_blank_series earlier = seed;
	earlier.last.display.pg_config[1] = 1;
	s = saved;
	assert(!xtx_blank_revalidate(&s, &earlier) && s.tracking == -1);
	s = saved;
	s.tracking = 0;
	assert(!xtx_blank_revalidate(&s, &seed) && s.tracking == -1);
	s = saved;
	s.memory.sample.valid = 0;
	assert(!xtx_blank_revalidate(&s, &seed) && s.tracking == -1);

#define BREAK_RETAINED(change) do { \
	s = saved; \
	change; \
	assert(xtx_blank_matches(&s.last, &s.memory)); \
	assert(!xtx_blank_revalidate(&s, &seed) && s.tracking == -1); \
	s.last = saved.last; s.memory = saved.memory; \
	assert(!xtx_blank_revalidate(&s, &seed)); \
	assert(!xtx_blank_advance(&s, &later, &later_mem)); \
} while (0)
	BREAK_RETAINED(++s.last.session; ++s.memory.session);
	BREAK_RETAINED(++s.last.device; ++s.memory.device);
	BREAK_RETAINED(++s.last.sequence; ++s.memory.sequence);
	BREAK_RETAINED(++s.last.display.owner; ++s.memory.owner);
	BREAK_RETAINED(++s.last.display.epoch; ++s.memory.epoch);
	BREAK_RETAINED(++s.last.display.desktop_owner; ++s.memory.desktop_owner);
	BREAK_RETAINED(s.memory.sample.memory.boot_fb += MIB);
	for (unsigned n = 0; n < XTX_PIPES; ++n) {
		BREAK_RETAINED(s.last.display.clocks[n] &= ~1u);
		BREAK_RETAINED(s.last.display.pg[n] = 0);
		BREAK_RETAINED(s.last.display.dpp[n] &= ~(uint32_t)XTX_DPP_CLOCK_ENABLE);
		/* The old surface of a blank pipe is outside the comparison. */
		s = saved;
		s.memory.sample.state.pipe[n].address ^= 4096;
		assert(xtx_blank_revalidate(&s, &seed));
	}
#undef BREAK_RETAINED

	/* Two cards of one model keep a trace each. The other card's
	 * predecessor never confirms a pair, also with equal register values. */
	struct xtx_blank_series other = seed, other_saved;
	++other.last.device;
	++other.memory.device;
	struct xtx_blank_record other_r = r;
	struct xtx_memory_record other_m = m;
	++other_r.device;
	++other_m.device;
	other_saved = other;
	assert(xtx_blank_advance(&other_saved, &other_r, &other_m));
	s = other_saved;
	assert(xtx_blank_revalidate(&s, &other));
	assert(!xtx_blank_revalidate(&s, &seed) && s.tracking == -1);
	s = saved;
	assert(!xtx_blank_revalidate(&s, &other) && s.tracking == -1);

	/* Sleep, a reset or a removed card between the pair and its use:
	 * the predecessor is of another session or epoch, or its trace ended. */
	earlier = seed;
	++earlier.last.session;
	++earlier.memory.session;
	s = saved;
	assert(!xtx_blank_revalidate(&s, &earlier) && s.tracking == -1);
	earlier = seed;
	++earlier.last.display.epoch;
	++earlier.memory.epoch;
	s = saved;
	assert(!xtx_blank_revalidate(&s, &earlier) && s.tracking == -1);
	earlier = seed;
	earlier.tracking = -1;
	s = saved;
	assert(!xtx_blank_revalidate(&s, &earlier) && s.tracking == -1);
	s = saved;
	s.last.display.pg[0] = UINT32_MAX; /* the card no longer answers */
	assert(!xtx_blank_revalidate(&s, &seed) && s.tracking == -1);

	/* The cursor owns a copy. Reusing input storage must not change
	 * the previous sample that a later one is checked against. */
	s = seed;
	struct xtx_blank_record next = r;
	struct xtx_memory_record mem = m;
	for (unsigned i = 0; i < 8; ++i) {
		assert(xtx_blank_advance(&s, &next, &mem));
		++next.sequence;
		++mem.sequence;
	}
	assert(!xtx_blank_advance(&s, &r, &m));
	assert(!xtx_blank_advance(&s, &next, &mem));

#define BREAK_SERIES(change) do { \
	s = seed; next = r; mem = m; \
	change; \
	assert(!xtx_blank_advance(&s, &next, &mem)); \
	assert(!xtx_blank_advance(&s, &r, &m)); \
	assert(!xtx_blank_begin(&s, &a, &b, &c, &second, &third)); \
} while (0)
	BREAK_SERIES(++next.session; ++mem.session);
	BREAK_SERIES(++next.device; ++mem.device);
	BREAK_SERIES(++next.sequence; ++mem.sequence);
	BREAK_SERIES(--next.sequence; --mem.sequence);
	BREAK_SERIES(++next.display.owner; ++mem.owner);
	BREAK_SERIES(++next.display.epoch; ++mem.epoch);
	BREAK_SERIES(++next.display.desktop_owner; ++mem.desktop_owner);
	BREAK_SERIES(mem.sample.memory.boot_fb += MIB; assert(xtx_blank_matches(&next, &mem)));
	BREAK_SERIES(mem.sample.memory.bar0 += 32768 * MIB; assert(xtx_blank_matches(&next, &mem)));
	BREAK_SERIES(--mem.sequence);
	BREAK_SERIES(--next.sequence);
	BREAK_SERIES(mem.sample.valid = 0);
	BREAK_SERIES(s.memory.sample.valid = 0);
	BREAK_SERIES(++s.memory.epoch);
	BREAK_SERIES(++s.memory.sequence);
	BREAK_SERIES(s.last.sequence = s.memory.sequence = 2; next.sequence = mem.sequence = 3);
	BREAK_SERIES(s.last.session = s.memory.session = next.session = mem.session = 0);
	BREAK_SERIES(s.last.device = s.memory.device = next.device = mem.device = 0);
	BREAK_SERIES(s.last.sequence = s.memory.sequence = UINT64_MAX; next.sequence = mem.sequence = 0);
	for (unsigned n = 0; n < XTX_PIPES; ++n) {
		BREAK_SERIES(next.display.clocks[n] &= ~1u);
		BREAK_SERIES(next.display.dpp[n] &= ~(uint32_t)XTX_DPP_CLOCK_ENABLE);
		BREAK_SERIES(next.display.controls.hubp[n] &= ~1u; mem.sample.controls.hubp[n] &= ~1u);
		BREAK_SERIES(next.display.controls.otg[n] |= 1u; mem.sample.controls.otg[n] |= 1u);
	}
#undef BREAK_SERIES
}

/* Two independent successful offscreen captures must match the two
 * post-transition display records. Never infer a match from validity. */
static void
paired_records(struct xtx_blank_snapshot after)
{
	struct xtx_blank_record a, b, c, r;
	struct xtx_memory_record second, third, x, y;
	card(HIGH_BAR);
	memory.bar0_bytes = 32768 * MIB;
	memory.boot_fb = LOW_BAR;
	b.session = 4; b.device = 5; b.sequence = 6; b.display = after;
	a = b; --a.sequence;
	a.display.controls.hubp[1] &= ~1u;
	c = b; ++c.sequence;
	for (unsigned i = 0; i < XTX_PIPES; ++i) {
		*hubp(i, XTX_HUBP_CNTL) = after.controls.hubp[i];
		*otg(i) = after.controls.otg[i];
	}
	memset(&second, 0, sizeof second);
	second.session = 4; second.device = 5; second.sequence = 6;
	second.owner = after.owner; second.epoch = after.epoch; second.desktop_owner = after.desktop_owner;
	third = second; ++third.sequence;
	assert(xtx_offscreen_capture(&second.sample, &io, &memory));
	assert(xtx_offscreen_capture(&third.sample, &io, &memory));
	/* Include the all-four transition. With all requests already set,
	 * there is no newly observed transition to pair with the captures. */
	const unsigned all = (1u << XTX_PIPES) - 1;
	for (unsigned before = 0; before <= all; ++before) {
		r = a;
		for (unsigned i = 0; i < XTX_PIPES; ++i)
			r.display.controls.hubp[i] = (after.controls.hubp[i] & ~1u) | ((before >> i) & 1u);
		assert(xtx_blank_correlated(&r, &b, &c, &second, &third) == (before != all));
		for (unsigned i = 0; i < XTX_PIPES; ++i) {
			struct xtx_blank_record late = c;
			y = third;
			late.display.controls.hubp[i] &= ~1u;
			y.sample.controls.hubp[i] &= ~1u;
			assert(!xtx_blank_correlated(&r, &b, &late, &second, &y));

			struct xtx_blank_record early = r;
			early.display.controls.hubp[i] = UINT32_MAX;
			assert(xtx_blank_compare(&early.display, &b.display, 1) == XTX_BLANK_UNSAFE);
			assert(!xtx_blank_correlated(&early, &b, &c, &second, &third));
			early = r;
			early.display.controls.hubp[i] |= XTX_HUBP_SEG_ERR;
			assert(!strcmp(xtx_control_issue(&early.display.controls), "display-fault"));
			assert(!xtx_blank_correlated(&early, &b, &c, &second, &third));
		}
	}
	assert(xtx_blank_correlated(&a, &b, &c, &second, &third));
	series_test(a, b, c, second, third);
	assert(!xtx_blank_correlated(&a, &b, &c, &third, &second));
	assert(!xtx_blank_correlated(&a, &b, &c, &second, &second));
	x = second;
	assert(!xtx_blank_correlated(&a, &b, &c, &second, &x));
	assert(!xtx_blank_correlated(NULL, &b, &c, &second, &third));
	assert(!xtx_blank_correlated(&a, NULL, &c, &second, &third));
	assert(!xtx_blank_correlated(&a, &b, NULL, &second, &third));
	assert(!xtx_blank_correlated(&a, &b, &c, NULL, &third));
	assert(!xtx_blank_correlated(&a, &b, &c, &second, NULL));

#define OTHER(field) do { \
	x = second; y = third; ++x.field; ++y.field; \
	assert(!xtx_blank_correlated(&a, &b, &c, &x, &third)); \
	assert(!xtx_blank_correlated(&a, &b, &c, &second, &y)); \
	assert(!xtx_blank_correlated(&a, &b, &c, &x, &y)); \
} while (0)
	OTHER(session); OTHER(device); OTHER(sequence);
	OTHER(owner); OTHER(epoch); OTHER(desktop_owner);
	OTHER(sample.valid);
	for (unsigned n = 0; n < XTX_PIPES; ++n) {
		OTHER(sample.controls.hubp[n]); OTHER(sample.controls.otg[n]);
		OTHER(sample.state.pipe[n].blank); OTHER(sample.state.pipe[n].timing);
		OTHER(sample.state.pipe[n].running);
		/* Changes ignored by the individual offscreen predicate still
		 * contradict the display record taken at that instant. */
		x = second; y = third;
		x.sample.controls.hubp[n] ^= 0x100u;
		y.sample.controls.hubp[n] ^= 0x100u;
		assert(!xtx_control_issue(&x.sample.controls) && !xtx_control_issue(&y.sample.controls));
		assert(!xtx_blank_correlated(&a, &b, &c, &x, &y));
		x = second; y = third;
		x.sample.controls.otg[n] ^= 2u;
		y.sample.controls.otg[n] ^= 2u;
		assert(!xtx_control_issue(&x.sample.controls) && !xtx_control_issue(&y.sample.controls));
		assert(!xtx_blank_correlated(&a, &b, &c, &x, &y));
	}
#undef OTHER
	/* Both streams agree on the changed tags. The first display record
	 * still belongs to a different device, boot or sequence. */
	r = a; r.display = b.display;
	assert(!xtx_blank_correlated(&r, &b, &c, &second, &third));
	r = b; ++r.device; x = second; ++x.device;
	assert(!xtx_blank_correlated(&a, &r, &c, &x, &third));
	r = b; ++r.session; x = second; ++x.session;
	assert(!xtx_blank_correlated(&a, &r, &c, &x, &third));
	r = b; ++r.sequence; x = second; ++x.sequence;
	assert(!xtx_blank_correlated(&a, &r, &c, &x, &third));
	r = a; ++r.device;
	assert(!xtx_blank_correlated(&r, &b, &c, &second, &third));
	r = a; ++r.session;
	assert(!xtx_blank_correlated(&r, &b, &c, &second, &third));
	r = a; --r.sequence;
	assert(!xtx_blank_correlated(&r, &b, &c, &second, &third));
	r = c; ++r.sequence; y = third; ++y.sequence;
	assert(!xtx_blank_correlated(&a, &b, &r, &second, &y));
	r = c; ++r.device; y = third; ++y.device;
	assert(!xtx_blank_correlated(&a, &b, &r, &second, &y));
	r = c; ++r.session; y = third; ++y.session;
	assert(!xtx_blank_correlated(&a, &b, &r, &second, &y));
	/* Equal invalid memory views must not survive by agreeing. */
#define UNSAFE(field, value) do { \
	x = second; y = third; x.sample.field = y.sample.field = (value); \
	assert(!xtx_blank_correlated(&a, &b, &c, &x, &y)); \
} while (0)
	x = second; y = third;
	x.sample.memory.boot_fb = y.sample.memory.boot_fb = 0;
	x.sample.memory.boot_fb_bytes = y.sample.memory.boot_fb_bytes = 0;
	assert(!xtx_blank_correlated(&a, &b, &c, &x, &y));
	UNSAFE(memory.boot_fb, HIGH_BAR);
	UNSAFE(memory.bar0_bytes, 256 * MIB);
	UNSAFE(memory.boot_fb_bytes, 0);
	UNSAFE(memory.vram_bytes, 0);
	UNSAFE(state.fb_base, 0x8600);
	UNSAFE(state.fb_top, 0xfffffffeu);
	UNSAFE(state.fb_offset, UINT32_MAX);
#undef UNSAFE
	x = second; x.sample.memory.boot_fb += 4096;
	assert(xtx_blank_matches(&b, &x));
	assert(!xtx_blank_correlated(&a, &b, &c, &x, &third));
	x = second; x.sample.state.fb_offset++;
	assert(xtx_blank_matches(&b, &x));
	assert(!xtx_blank_correlated(&a, &b, &c, &x, &third));
	a.sequence = UINT64_MAX - 2; b.sequence = second.sequence = UINT64_MAX - 1;
	c.sequence = third.sequence = UINT64_MAX;
	assert(xtx_blank_correlated(&a, &b, &c, &second, &third));
	++a.sequence; ++b.sequence; ++second.sequence;
	c.sequence = third.sequence = 0;
	assert(!xtx_blank_correlated(&a, &b, &c, &second, &third));
	a.sequence = 0; b.sequence = second.sequence = 1; c.sequence = third.sequence = 2;
	assert(!xtx_blank_correlated(&a, &b, &c, &second, &third));
	a.sequence = 5; b.sequence = second.sequence = 6; c.sequence = third.sequence = 7;
	a.session = b.session = c.session = second.session = third.session = 0;
	assert(!xtx_blank_correlated(&a, &b, &c, &second, &third));
	a.session = b.session = c.session = second.session = third.session = 4;
	a.device = b.device = c.device = second.device = third.device = 0;
	assert(!xtx_blank_correlated(&a, &b, &c, &second, &third));
}

static void
blank_contract(void)
{
	struct xtx_blank_snapshot a, b, c;
	memset(&a, 0, sizeof a);
	a.owner = 1; a.epoch = 2; a.desktop_owner = 3;
	a.bar_bytes = sizeof bar; a.dcn = DCN;
	a.ip_request = 1;
	a.pipe_dis = 0x10000;
	for (unsigned n = 0; n < XTX_PIPES; ++n) {
		a.controls.hubp[n] = 0xf000au | (n << 4);
		a.controls.otg[n] = 0x300;
		a.clocks[n] = 0x500000;
		a.pg[n] = 0x10000000;
		a.pg_config[n] = 0;
		a.dpp[n] = 0x70000010; /* synthetic clock request */
	}
	b = a;
	assert(xtx_blank_compare(&a, &b, 0) == XTX_BLANK_CLOCK_UNREQUESTED);
	assert(xtx_blank_compare(&a, &a, 0) == XTX_BLANK_UNKNOWN);
	for (unsigned n = 0; n < XTX_PIPES; ++n) a.clocks[n] |= 1;
	for (unsigned mask = 0; mask < 16; ++mask) {
		for (unsigned n = 0; n < XTX_PIPES; ++n)
			a.controls.hubp[n] = 0xf000au | (n << 4) | ((mask >> n) & 1);
		b = a;
		assert(xtx_blank_compare(&a, &b, 0) ==
		    (mask == 15 ? XTX_BLANK_OBSERVED : XTX_BLANK_NO_REQUEST));
		for (unsigned n = 0; n < XTX_PIPES; ++n) b.controls.hubp[n] |= 1;
		assert(xtx_blank_compare(&a, &b, 1) ==
		    (mask == 15 ? XTX_BLANK_ALREADY : XTX_BLANK_OBSERVED));
		c = b;
		assert(xtx_blank_recheck(&a, &b, &c) == (mask != 15));
		for (unsigned clock_mask = 0; clock_mask <= 15; ++clock_mask) {
			struct xtx_blank_snapshot x = a, y = b;
			for (unsigned n = 0; n < XTX_PIPES; ++n)
				x.clocks[n] = y.clocks[n] = 0x500000u | ((clock_mask >> n) & 1);
			if (clock_mask != 15)
				blank_refused(&x, &y, XTX_BLANK_CLOCK_UNREQUESTED);
			for (unsigned n = 0; n < XTX_PIPES; ++n) {
				x.dpp[n] = y.dpp[n] = 0x70000000;
				blank_refused(&x, &y, XTX_BLANK_CLOCK_UNREQUESTED);
				x.dpp[n] = y.dpp[n] = a.dpp[n];
			}
		}
		for (unsigned n = 0; n < XTX_PIPES; ++n) {
			b.controls.hubp[n] ^= 1;
			assert(xtx_blank_compare(&a, &b, 1) == XTX_BLANK_CHANGED);
			b.controls.hubp[n] ^= 1;
			b.controls.otg[n] ^= 1;
			assert(xtx_blank_compare(&a, &b, 1) == XTX_BLANK_CHANGED);
			b.controls.otg[n] ^= 1;
			b.clocks[n] ^= 1;
			assert(xtx_blank_compare(&a, &b, 1) == XTX_BLANK_CHANGED);
			b.clocks[n] ^= 1;
			b.dpp[n] ^= XTX_DPP_CLOCK_ENABLE;
			assert(xtx_blank_compare(&a, &b, 1) == XTX_BLANK_CHANGED);
			b.dpp[n] ^= XTX_DPP_CLOCK_ENABLE;
		}
	}
	blank_recheck_changes(b);
	paired_records(b);
	for (unsigned bit = 1; bit < 32; ++bit) {
		a.clocks[0] ^= 1u << bit;
		b = a;
		assert(xtx_blank_compare(&a, &b, 1) == XTX_BLANK_UNSAFE);
		a.clocks[0] ^= 1u << bit;
		a.controls.hubp[0] ^= 1u << bit;
		b = a;
		assert(xtx_blank_compare(&a, &b, 1) ==
		    (bit == 12 ? XTX_BLANK_TTU_DISABLED : XTX_BLANK_UNSAFE));
		a.controls.hubp[0] ^= 1u << bit;
	}
	b = a;
	b.epoch++;
	assert(xtx_blank_compare(&a, &b, 1) == XTX_BLANK_CHANGED);
	b = a; b.desktop_owner++;
	assert(xtx_blank_compare(&a, &b, 1) == XTX_BLANK_CHANGED);
	b = a; b.owner++;
	assert(xtx_blank_compare(&a, &b, 1) == XTX_BLANK_CHANGED);
	a.bar_bytes = (DCN + XTX_OTG_CONTROL + 3 * XTX_OTG_STRIDE) * 4 + 3;
	assert(xtx_blank_compare(&a, &b, 1) == XTX_BLANK_UNKNOWN);
}

int
main(void)
{
	boot_fb(LOW_BAR);
	boot_fb(HIGH_BAR);
	dark_only();
	offscreen();
	console_picture();
	surfaces();
	cursors();
	training();
	pairing();
	flips();
	unreadable();
	inputs();
	wide_window();
	power_readback();
	clock_readback();
	blank_contract();
	comparison();
	efi();
	puts("Standalone Navi 31 display guard passed");
	return (0);
}
