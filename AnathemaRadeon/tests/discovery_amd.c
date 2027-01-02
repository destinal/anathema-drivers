/* SPDX-License-Identifier: MIT */
/* Compiled with amdgpu's flags for the Linux host test only. */
#include "amdgpu.h"
#include "xtx_tt_trial.h"
#include "amdgpu_smu.h"
#include "atomfirmware.h"
#include "xtx_coherent_trial.h"
#include "smu13_driver_if_v13_0_0.h"
#include "smu_v13_0_0_pptable.h"
extern void smu_v13_0_0_set_ppt_funcs(struct smu_context *);
#include "amdgpu_discovery.h"
#include "gfxhub_v2_1.h"
#include "mmhub_v2_3.h"
#include "mmhub_v3_0.h"
#include "amdgpu_job.h"
#include "xtx_model_cases.h"

extern int discovery_requests;
static struct amdgpu_device gpu;
static struct pci_dev pci;
static struct device dev;
static const uint8_t *table;
static unsigned int ready, size_reads, copies, unexpected, fb_reads;
enum { VRAM_MB = 512 };
#include "xtx_sdma_model.h"

#define CHECK(c) do { if (!(c)) { printf("discovery comparison failed at %d: %s\n", __LINE__, #c); return 1; } } while (0)
#include "xtx_idle_trial.h"

void __wrap_amdgpu_device_wreg(struct amdgpu_device *adev, uint32_t reg, uint32_t value, uint32_t flags)
{
	if (sim.active) model_io(adev, reg, flags, true, value);
	else unexpected++;
}

/* Discovery, idle and framebuffer callbacks read only synthetic words. */
uint32_t __wrap_amdgpu_device_rreg(struct amdgpu_device *adev, uint32_t reg, uint32_t flags)
{
	if (idle_sample.test) return sample_status(adev, reg, flags);
	if (sim.active) return model_io(adev, reg, flags, false, 0);
	if (adev == &gpu && !flags) {
		if (reg == 0x16061) { ready++; return 0x80000000; } /* MP0_SMN_C2PMSG_33 */
		if (reg == 0xde3) { size_reads++; return VRAM_MB; } /* RCC_CONFIG_MEMSIZE */
		/* Segment 0 of the fixture's GC and MMHUB blocks, in dwords.
		 * gc_10_3_0 GCMC_VM_FB_LOCATION_BASE and _OFFSET, mmhub_3_0_0 MMMC_VM_FB_LOCATION_BASE. */
		if (reg == 0x1000 + 0x16fc) { fb_reads++; return 0xab012345; }
		if (reg == 0x1000 + 0x16e7) { fb_reads++; return 0x6789a; }
		if (reg == 0x7000 + 0x08ec) { fb_reads++; return 0xcd045678; }
	}
	unexpected++;
	return 0;
}

void __wrap_amdgpu_device_vram_access(struct amdgpu_device *adev, loff_t pos, void *data, size_t n, bool write)
{
	if (adev != &gpu || write || pos != (VRAM_MB << 20) - DISCOVERY_TMR_OFFSET || n != DISCOVERY_TMR_SIZE) {
		unexpected++;
		return;
	}
	copies++;
	memcpy(data, table, n);
}

static unsigned int triple(unsigned int v)
{
	return (IP_VERSION_MAJ(v) << 16) | (IP_VERSION_MIN(v) << 8) | IP_VERSION_REV(v);
}

/* GMC early_init selects the hub callbacks. No sw_init or hw_init. The
 * address words come from independent test data, never a BAR. */
static int framebuffer(int apu)
{
	struct amdgpu_ip_block *gmc = &gpu.ip_blocks[1];
	CHECK(gmc->adev == &gpu && gmc->version->type == AMD_IP_BLOCK_TYPE_GMC);
	CHECK(!strcmp(gmc->version->funcs->name, apu ? "gmc_v10_0" : "gmc_v11_0"));
	CHECK(amdgpu_ip_version(&gpu, MMHUB_HWIP, 0) == (apu ? IP_VERSION(2, 3, 0) : IP_VERSION(3, 0, 0)));
	CHECK(gmc->version->funcs->early_init && !gmc->version->funcs->early_init(gmc));
	CHECK(!gmc->status.sw && !gmc->status.hw && gpu.mmhub.funcs);
	CHECK(!unexpected && !fb_reads);
	if (apu) {
		/* For this non-passthrough x86-64 APU model, GMC takes the CPU aperture base from GFXHUB. */
		CHECK(gpu.gfxhub.funcs == &gfxhub_v2_1_funcs && gpu.mmhub.funcs == &mmhub_v2_3_funcs);
		CHECK(!gpu.mmhub.funcs->get_fb_location);
		CHECK(gpu.gfxhub.funcs->get_fb_location && gpu.gfxhub.funcs->get_mc_fb_offset);
		CHECK(gpu.gfxhub.funcs->get_fb_location(&gpu) == 0x12345000000ULL && fb_reads == 1);
		CHECK(gpu.gfxhub.funcs->get_mc_fb_offset(&gpu) == 0x6789a000000ULL);
	} else {
		/* gmc_v11_0 gets the discrete MC base from MMHUB. The CPU aperture is a separate PCI resource. */
		CHECK(gpu.mmhub.funcs == &mmhub_v3_0_funcs && gpu.mmhub.funcs->get_fb_location);
		CHECK(gpu.mmhub.funcs->get_fb_location(&gpu) == 0x45678000000ULL);
	}
	CHECK(fb_reads == (apu ? 2 : 1) && !unexpected);
	printf("GMC framebuffer location from %s (simulated register reads)\n", apu ? "GFXHUB 2.1" : "MMHUB 3.0");
	return 0;
}

/* CPU fixture only. Exercise the linked Navi 31 setup callback with a
 * synthetic PMFW reply. Never send a mailbox command or read a device. */
static struct smu_context combo_smu;
static struct smu_13_0_0_powerplay_table reply;
static unsigned combo_calls;
static int combo_error;
static unsigned board_calls;
static int board_error;
static unsigned board_supplied;
static size_t board_available;
static struct mock_atom_board {
	struct atom_common_table_header header;
	BoardTable_t board;
} board_fixture;

/* Distinguish adjacent words and the two halves of the synthetic input.
 * Keep the expected bytes separate from the provider's writable buffer. */
static void pattern_board(u8 tag)
{
	u8 *p = (u8 *)&board_fixture.board;
	for (size_t i = 0; i < sizeof(board_fixture.board); ++i)
		p[i] = (u8)(tag ^ i ^ (i >> 8));
}

int __wrap_amdgpu_atombios_get_data_table(struct amdgpu_device *adev, uint32_t index,
    uint16_t *size, uint8_t *frev, uint8_t *crev, uint8_t **addr)
{
	if (adev != combo_smu.adev || index != 2 || !addr || size || frev || crev) {
		unexpected++;
		return -EINVAL;
	}
	++board_calls;
	if (board_error) return board_error;
	/* The mock can supply only the complete synthetic object below.
	 * A header, a matching prefix or one good length is insufficient. */
	if (board_available != sizeof(board_fixture) ||
	    le16_to_cpu(board_fixture.header.structuresize) != board_available ||
	    board_fixture.header.format_revision != 5 || board_fixture.header.content_revision)
		return -EINVAL;
	++board_supplied;
	*addr = (uint8_t *)&board_fixture;
	return 0;
}

int __wrap_smu_cmn_get_combo_pptable(struct smu_context *smu)
{
	if (smu != &combo_smu) return -EINVAL;
	++combo_calls;
	if (combo_error) return combo_error;
	if (!smu->smu_table.combo_pptable) return -EINVAL;
	memcpy(smu->smu_table.combo_pptable, &reply, sizeof(reply));
	return 0;
}

static int check_combo_path(void)
{
	static struct amdgpu_device model;
	static uint32_t segments[8];
	static struct smu_13_0_0_powerplay_table fixture;
	static PPTable_t extracted;
	struct smu_context *smu = &combo_smu;
	struct smu_table_context *t = &smu->smu_table;

	/* One C8 ROM had a 460-byte SMC DPM 5.0 table including the
	 * header. Its payload ends at the offset of the MMHUB padding.
	 * Equal lengths alone tell us nothing about field compatibility. */
	enum { observed = 460, full = sizeof(board_fixture) };
	CHECK(sizeof(board_fixture.header) == 4 && sizeof(BoardTable_t) == 488 && full == 492);
	CHECK(offsetof(BoardTable_t, MmHubPadding) == observed - sizeof(board_fixture.header));
	CHECK(sizeof(board_fixture.board.MmHubPadding) == full - observed);
	board_available = observed;
	board_fixture.header.structuresize = cpu_to_le16(observed);
	board_fixture.header.format_revision = 5;
	board_fixture.header.content_revision = 0;
	/* Exercise both paths without assigning a security mode to the card. */
	model.reg_offset[MP1_HWIP][0] = segments;
	model.scpm_enabled = true;
	smu->adev = &model;
	smu_v13_0_0_set_ppt_funcs(smu);
	CHECK(smu->ppt_funcs && smu->ppt_funcs->setup_pptable);
	t->boot_values.pp_table_id = 3900;
	t->combo_pptable = &fixture;
	t->driver_pptable = &extracted;
	memset(&reply.smc_pptable.SkuTable, 0x35, sizeof(reply.smc_pptable.SkuTable));
	memset(&reply.smc_pptable.BoardTable, 0x69, sizeof(reply.smc_pptable.BoardTable));
	memset(&extracted, 0xa5, sizeof(extracted));
	combo_error = -EIO;
	CHECK(smu->ppt_funcs->setup_pptable(smu) == -EIO);
	CHECK(combo_calls == 1 && !t->power_play_table && !t->power_play_table_size);
	CHECK(extracted.SkuTable.Version == 0xa5a5a5a5u && extracted.BoardTable.Version == 0xa5a5a5a5u);
	combo_error = 0;
	CHECK(!smu->ppt_funcs->setup_pptable(smu));
	CHECK(combo_calls == 2 && t->power_play_table == &fixture);
	CHECK(t->power_play_table_size == sizeof(fixture));
	CHECK(!memcmp(&extracted, &reply.smc_pptable, sizeof(extracted)));
	CHECK(!board_calls);
	model.scpm_enabled = false;
	memset(&board_fixture.board, 0x47, sizeof(board_fixture.board));
	t->power_play_table = NULL;
	t->power_play_table_size = 0;
	memset(&extracted, 0xa5, sizeof(extracted));
	board_error = -ENOENT;
	CHECK(smu->ppt_funcs->setup_pptable(smu) == -ENOENT);
	CHECK(combo_calls == 3 && board_calls == 1);
	/* Our mock rejects these shapes. The linked setup must propagate
	 * that refusal even if PMFW bytes remain in the destination.
	 * This tests error handling, not validation by the driver. The
	 * complete fixture stays allocated for every short-input case. */
	static const struct { unsigned available, declared, format, content; } refused[] = {
		{observed, observed, 5, 0}, {observed-1, observed-1, 5, 0},
		{observed+1, observed+1, 5, 0}, {full-1, full-1, 5, 0},
		{observed, full, 5, 0}, {full, observed, 5, 0},
		{full-1, full, 5, 0}, {full, full+1, 5, 0},
		{full, full, 4, 0}, {full, full, 5, 1}
	};
	board_error = 0;
	const unsigned n = sizeof(refused) / sizeof(refused[0]);
	for (unsigned i = 0; i < n; ++i) {
		board_available = refused[i].available;
		board_fixture.header.structuresize = cpu_to_le16(refused[i].declared);
		board_fixture.header.format_revision = refused[i].format;
		board_fixture.header.content_revision = refused[i].content;
		t->power_play_table = NULL;
		t->power_play_table_size = 0;
		memset(&extracted, 0xa5, sizeof(extracted));
		memset(&fixture, 0, sizeof(fixture));
		CHECK(smu->ppt_funcs->setup_pptable(smu) == -EINVAL);
		CHECK(combo_calls == 4 + i && board_calls == 2 + i && !board_supplied && !unexpected);
		CHECK(t->boot_values.pp_table_id == 3900);
	}
	/* Only the invented, full-size control is eligible for this test. */
	board_available = full;
	board_fixture.header.structuresize = cpu_to_le16(full);
	board_fixture.header.format_revision = 5;
	board_fixture.header.content_revision = 0;
	memset(&extracted, 0xa5, sizeof(extracted));
	memset(&fixture, 0, sizeof(fixture));
	t->power_play_table = NULL;
	t->power_play_table_size = 0;
	reply.smc_pptable.SkuTable.Version = 123;
	pattern_board(0x47);
	struct mock_atom_board expected = board_fixture;
	CHECK(!smu->ppt_funcs->setup_pptable(smu));
	CHECK(!memcmp(&board_fixture, &expected, sizeof(expected)));
	CHECK(combo_calls == 4 + n && board_calls == 2 + n && board_supplied == 1);
	CHECK(t->boot_values.pp_table_id == 3900);
	CHECK(!memcmp(&extracted.SkuTable, &reply.smc_pptable.SkuTable, sizeof(extracted.SkuTable)));
	CHECK(!memcmp(&extracted.BoardTable, &expected.board, sizeof(extracted.BoardTable)));
	CHECK(!memcmp(&fixture, &reply, sizeof(reply)) && !unexpected);

	/* Keep the previous result and all its storage live across a failed
	 * lookup and a retry. A failed setup can already have copied PMFW
	 * bytes. Only the return code tells us whether setup succeeded. */
	const unsigned combos = combo_calls, lookups = board_calls, supplied = board_supplied;
	board_available = observed;
	board_fixture.header.structuresize = cpu_to_le16(observed);
	memset(&reply.smc_pptable.SkuTable, 0x26, sizeof(reply.smc_pptable.SkuTable));
	memset(&reply.smc_pptable.BoardTable, 0x37, sizeof(reply.smc_pptable.BoardTable));
	expected = board_fixture;
	CHECK(smu->ppt_funcs->setup_pptable(smu) == -EINVAL);
	CHECK(!memcmp(&board_fixture, &expected, sizeof(expected)));
	CHECK(combo_calls == combos + 1 && board_calls == lookups + 1 && board_supplied == supplied);
	CHECK(t->boot_values.pp_table_id == 3900 && !unexpected);

	/* Distinct patterns throughout each input expose stale tails as
	 * well as a PMFW board left in place of the synthetic ATOM board. */
	board_available = full;
	board_fixture.header.structuresize = cpu_to_le16(full);
	memset(&reply.smc_pptable.SkuTable, 0x53, sizeof(reply.smc_pptable.SkuTable));
	memset(&reply.smc_pptable.BoardTable, 0x64, sizeof(reply.smc_pptable.BoardTable));
	pattern_board(0x75);
	expected = board_fixture;
	CHECK(!smu->ppt_funcs->setup_pptable(smu));
	CHECK(!memcmp(&board_fixture, &expected, sizeof(expected)));
	CHECK(combo_calls == combos + 2 && board_calls == lookups + 2 && board_supplied == supplied + 1);
	CHECK(t->boot_values.pp_table_id == 3900 && !unexpected);
	CHECK(t->power_play_table == &fixture && t->power_play_table_size == sizeof(fixture));
	CHECK(!memcmp(&fixture, &reply, sizeof(reply)));
	CHECK(!memcmp(&extracted.SkuTable, &reply.smc_pptable.SkuTable, sizeof(extracted.SkuTable)));
	CHECK(!memcmp(&extracted.BoardTable, &expected.board, sizeof(extracted.BoardTable)));
	printf("CPU C8: SMU retry after board refusal matched fresh PMFW and ATOM inputs\n");
	printf("CPU C8: mock refused %u board records including the 460-byte profile, setup propagated all errors\n", n);
	printf("CPU C8: linked SMU setup, combo error, board error and both synthetic board paths passed\n");
	return 0;
}

#include "xtx_model_amd.h"
#include "xtx_model_order.h"

int amd_discovery_test(const uint8_t *input, size_t n, unsigned int gc, unsigned int sdma, int apu, unsigned int slot)
{
	struct amdgpu_ip_block *copy = &gpu.ip_blocks[6], *selected;

	CHECK(n == DISCOVERY_TMR_SIZE);
	table = input;
	gpu.dev = &dev;
	gpu.pdev = &pci;
	gpu.asic_type = CHIP_IP_DISCOVERY;
	gpu.firmware.load_type = AMDGPU_FW_LOAD_PSP;
	amdgpu_dc = 0;
	CHECK(!amdgpu_discovery_set_ip_blocks(&gpu));
	CHECK(!!(gpu.flags & AMD_IS_APU) == apu);
	CHECK(triple(amdgpu_ip_version(&gpu, GC_HWIP, 0)) == gc);
	CHECK(triple(amdgpu_ip_version(&gpu, SDMA0_HWIP, 0)) == sdma);

	/* Slots used by the stage masks. Descriptor versions can differ from IP revisions. */
	CHECK(gpu.num_ip_blocks == (apu ? 9 : 10));
	CHECK(gpu.ip_blocks[3].version->type == AMD_IP_BLOCK_TYPE_PSP);
	CHECK(gpu.ip_blocks[4].version->type == AMD_IP_BLOCK_TYPE_SMC);
	CHECK(gpu.ip_blocks[5].version->type == AMD_IP_BLOCK_TYPE_GFX);
	CHECK(!strcmp(gpu.ip_blocks[5].version->funcs->name, apu ? "gfx_v10_0" : "gfx_v11_0"));
	CHECK(copy->version->type == AMD_IP_BLOCK_TYPE_SDMA);
	CHECK(!strcmp(copy->version->funcs->name, apu ? "sdma_v5_2" : "sdma_v6_0"));
	CHECK(apu || gpu.ip_blocks[9].version->type == AMD_IP_BLOCK_TYPE_MES);

	CHECK(!framebuffer(apu));
	if (discovery_model) {
		CHECK(!apu && slot == 6);
		return test_model(copy);
	}

	/* One firmware trial per process. The APU SMU requests no image. */
	CHECK(slot < gpu.num_ip_blocks && ((slot >= 3 && slot <= 6) || slot == 9));
	selected = &gpu.ip_blocks[slot];
	if (!apu && selected->version->type == AMD_IP_BLOCK_TYPE_SMC) CHECK(!check_combo_path());
	CHECK(!discovery_requests && selected->adev == &gpu && selected->version->funcs->early_init);
	const int no_file = apu && selected->version->type == AMD_IP_BLOCK_TYPE_SMC;
	CHECK(selected->version->funcs->early_init(selected) == (no_file ? 0 : -ENODEV));
	CHECK(!selected->status.sw && !selected->status.hw);
	CHECK(!gpu.psp.toc_fw && !gpu.psp.sos_fw && !gpu.gfx.pfp_fw && !gpu.pm.fw);
	CHECK(!gpu.sdma.instance[0].fw && !gpu.mes.fw[AMDGPU_MES_SCHED_PIPE]);
	CHECK(ready == 1 && size_reads == 1 && copies == 1 && fb_reads == (apu ? 2 : 1) && !unexpected);
	return 0;
}
