/* SPDX-License-Identifier: MIT */
/* Real probe sequence, c8_power_start() and c8_graphics_start(). The fake
 * callbacks below only record order. No BAR, driver, firmware or GPU needed. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../sdma6/xkpi_c8.h"

enum { MP1_HWIP, SMU_FW_RUNTIME, C8_MSG, C8_RESP };
struct smu_context;
struct ops {
	int (*run_btc)(struct smu_context *);
	int (*system_features_control)(struct smu_context *, bool);
	int (*get_enabled_mask)(struct smu_context *, uint64_t *);
};
struct smu_context { const struct ops *ppt_funcs; unsigned smc_fw_state; };
struct amdgpu_device {
	unsigned usec_timeout, scpm_enabled, scpm_status;
	unsigned *reg_offset[1][1];
};
static struct { struct smu_context smu; } work;
static struct amdgpu_device dev;
static struct xkpi_c8_device state, *c8 = &state;
static char logbuf[32];
static unsigned count, fail, msg, reply, polls, bad_reply;
static bool ready;
static uint64_t mask;

static int event(char name)
{
	assert(count + 1 < sizeof(logbuf));
	logbuf[count++] = name;
	logbuf[count] = 0;
	return count == fail ? -EIO : 0;
}

/* The expected strings below are independent of the included driver code. */
#define STEP(name, ch) static int name(struct amdgpu_device *d) { assert(d == &dev); return event(ch); }
STEP(c8_entry, 'E')
STEP(c8_psp_images, 'I')
STEP(c8_vram, 'V')
STEP(c8_fw_payloads, 'F')
STEP(c8_copy_prepare, 'C')
STEP(c8_psp_software, 'P')
STEP(c8_km_alloc, 'K')
STEP(c8_local_start, 'L')
static int c8_backing(struct amdgpu_device *d, int ip)
{
	assert(d == &dev && ip == 1);
	return event('B');
}
static int early(struct amdgpu_device *adev, int ip)
{
	int rc;
#include "lab_early.inc"
	return c8->sw_error;
}

static int transaction(struct smu_context *s, unsigned id, char step)
{
	assert(s == &work.smu && dev.reg_offset[0][0] == c8->mp && dev.usec_timeout == 100000);
	msg = id;
	reply = id != bad_reply;
	return event(step);
}
static int calibrate(struct smu_context *s) { return transaction(s, 0x36, 'C'); }
static int features(struct smu_context *s, bool enable)
{
	assert(enable && c8->btc);
	return transaction(s, 6, 'F');
}
static int read_mask(struct smu_context *s, uint64_t *value)
{
	assert(c8->features);
	*value = mask;
	return transaction(s, 0xd, 'M');
}
static const struct ops funcs = { calibrate, features, read_mask };
struct amdgpu_firmware_info { unsigned index; };
static struct amdgpu_firmware_info images[] = {{0}, {1}};
static struct amdgpu_firmware_info *gc_images[] = {&images[0], &images[1]};
static int c8_graphics_command(struct amdgpu_device *d, struct amdgpu_firmware_info *image)
{
	assert(d == &dev);
	if (!image) return event('A');
	assert(count < 2 && image == gc_images[count]);
	return event('G');
}
static bool c8_boot_owner(struct amdgpu_device *d) { return d == &dev; }
static bool c8_vm_owns(struct amdgpu_device *d) { return d == &dev; }
static unsigned c8_reg(struct amdgpu_device *d, unsigned reg)
{
	assert(d == &dev);
	if (reg == C8_MSG) return msg;
	if (reg == C8_RESP) return reply;
	if (reg == 0xf40) return 0;
	assert(reg == 0x4e82);
	return ready && c8->features ? 0x80000000u : 0;
}
static int c8_board_read(struct amdgpu_device *d)
{
	assert(d == &dev);
	msg = 0x12;
	return event('B');
}
static void xb_sleep_ns(uint64_t ns) { assert(ns == 1000000); ++polls; }
static void c8_queue_sample(struct amdgpu_device *d) { assert(d == &dev); event('S'); }
static int c8_ring_run(struct amdgpu_device *d)
{
	assert(d == &dev && c8->gc_boot && c8->features && c8->btc && c8->enabled == mask);
	return event('R');
}

/* Keep real-device status lines out of host-only test output. */
#define printf(...) ((void)0)
#include "lab_power.inc"
#undef printf

static void reset(unsigned stop)
{
	count = msg = polls = bad_reply = 0;
	logbuf[0] = 0;
	mask = reply = 1;
	ready = true;
	fail = stop;
	work.smu = (struct smu_context){&funcs, SMU_FW_RUNTIME};
	dev = (struct amdgpu_device){.usec_timeout=42, .scpm_enabled=1, .scpm_status=0x40000000};
	state = (struct xkpi_c8_device){
	    .signed_opt=1, .km_opt=1, .local_opt=1, .board_opt=1, .power_opt=1, .ring_opt=1,
	    .board_match=1, .board_repeat=18, .board_guard=2, .pm_load=1, .pm_ok=1,
	    .pm_if=0x41, .region_open=1, .gc_done=1, .gc_items=2};
}
static void graphics(int result, const char *sequence)
{
	assert(c8_graphics_start(&dev) == result);
	assert(!strcmp(logbuf, sequence));
	assert(dev.usec_timeout == 42 && !dev.reg_offset[0][0]);
}
int main(void)
{
	/* entry, backing, images, VRAM, payloads, copy prep, PSP, KM, local */
	for (unsigned local=0; local<=1; ++local) {
		const char *order = local ? "EBIVFCPKL" : "EBIFCVPKL";
		for (unsigned i=0; i<=strlen(order); ++i) {
			reset(i);
			state.fw_local = local;
			assert(early(&dev, 1) == (i ? -EIO : 0));
			assert(count == (i ? i : strlen(order)) && !strncmp(logbuf, order, count));
		}
	}
	/* images, autoload, board, calibration, enable, mask, sample, rings */
	reset(0); graphics(0, "GGABCFMSR");
	for (unsigned i=1; i<=7; i++) {
		char expect[] = "GGABCFM";
		expect[i] = 0;
		reset(i); graphics(-EIO, expect);
	}
	reset(9); graphics(-EIO, "GGABCFMSR");
	reset(0); state.board_stale=1; graphics(-EBUSY, "GGAB");
	reset(0); state.board_match=0; graphics(-EBUSY, "GGAB");
	reset(0); state.board_guard=1; graphics(-EBUSY, "GGAB");
	reset(0); state.pm_ok=0; graphics(-EBUSY, "GGAB");
	reset(0); bad_reply=0x36; graphics(-EIO, "GGABC");
	reset(0); bad_reply=6; graphics(-EIO, "GGABCF");
	reset(0); bad_reply=0xd; graphics(-EIO, "GGABCFM");
	reset(0); mask=0; graphics(-EIO, "GGABCFM");
	reset(0); mask=UINT64_MAX; graphics(-EIO, "GGABCFM");
	reset(0); ready=false; graphics(-ETIME, "GGABCFMS"); assert(polls == 500);
	puts("C8 SDMA6: startup order, power exchanges and early stops passed");
}
