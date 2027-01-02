/* SPDX-License-Identifier: MIT */
/* Standalone Linux host test. All device reads and writes are intercepted.
 * No image files, live MMIO, device addresses or GPU memory. */
#include "amdgpu.h"
#include "amdgpu_smu.h"
#include "atomfirmware.h"
#include "smu13_driver_if_v13_0_0.h"
#include "smu_v13_0_0_pptable.h"

int xkpi_init(int);
extern void smu_v13_0_0_set_ppt_funcs(struct smu_context *);
#define CHECK(c) do { if (!(c)) { printf("PMFW model failed at %d: %s\n", __LINE__, #c); return 1; } } while (0)

static struct smu_context combo_smu;
static struct smu_13_0_0_powerplay_table reply;
static struct device dev;
static unsigned unexpected;

enum { PM_BYTES = 0x4000, PM_MSG = 0x16282, PM_ARG = 0x16292, PM_RESP = 0x1629a };
struct pm_buffer {
	u8 before[64], data[PM_BYTES], after[64];
};
static struct {
	struct amdgpu_device device;
	struct pm_buffer driver, combo, incoming, sentinels;
	/* Last staging contents expected from the CPU mock, independent
	 * of both the next input and the destination under test. */
	u8 staged[PM_BYTES];
	struct {
		u8 before[64];
		PPTable_t table;
		u8 after[64];
	} parsed;
	unsigned before, after, writes, invalidations, diagnostics, fresh;
	u32 reply, previous;
} pm;

#include "xtx_pmfw_profile.h"

/* The driver buffer's MC address is a token in this CPU fixture. It must
 * never be used as a pointer. Each half has a separate command and reply. */
static const u64 table_token = 0x8123456000ULL;
static struct {
	bool active;
	unsigned before[2], writes[2], after[2], diagnostics;
	unsigned index;
	u32 previous[2], reply[2];
	u64 observed, accepted;
} location;

static u32 place_read(u32 reg)
{
	unsigned n = location.index;
	if (reg == PM_RESP) {
		if (n == 0 && location.after[0] == 2 && location.reply[0] == 1) {
			n = ++location.index;
		}
		if (!location.writes[n] && ++location.before[n] <= 20)
			return location.previous[n];
		if (location.writes[n] == 3 && ++location.after[n] <= 20)
			return location.after[n] == 1 ? 0 : location.reply[n];
	} else if ((reg == PM_ARG || reg == PM_MSG) &&
	           (location.before[n] == 20 || location.after[n] == 20)) {
		unsigned bit = reg == PM_MSG ? 1 : 2;
		if (location.diagnostics & bit) unexpected++;
		location.diagnostics |= bit;
		return reg == PM_MSG ? 0xe + n : (u32)(table_token >> (n ? 0 : 32));
	}
	unexpected++;
	return 0;
}

static void place_write(u32 reg, u32 value)
{
	unsigned n = location.index, w = location.writes[n];
	const unsigned shift = n ? 0 : 32;
	const u32 ports[] = {PM_RESP, PM_ARG, PM_MSG};
	const u32 values[] = {0, (u32)(table_token >> shift), 0xe + n};
	if (location.before[n] != 1 || location.after[n] || w >= 3 ||
	    reg != ports[w] || value != values[w]) {
		unexpected++;
		return;
	}
	if (w == 1) location.observed |= (u64)value << shift;
	location.writes[n]++;
}

static bool pm_placed(void)
{
	return !location.active && location.accepted == table_token &&
	    combo_smu.smu_table.driver_table.mc_address == location.accepted;
}

/* An empty address and suppressed access can both return zero with no
 * traffic. Only a complete, successful high-then-low pair qualifies. */
static int pm_place(u64 address, bool suppressed, unsigned fault, u32 prior, u32 status, int expected)
{
	struct smu_context *smu = &combo_smu;
	struct smu_table_context *t = &smu->smu_table;
	memset(&location, 0, sizeof(location));
	for (unsigned n = 0; n < 2; ++n) {
		location.previous[n] = n == fault ? prior : 1;
		location.reply[n] = n == fault ? status : 1;
	}
	t->driver_table.mc_address = address;
	pm.device.no_hw_access = suppressed;
	location.active = true;
	int rc = smu->ppt_funcs->set_driver_table_location(smu);
	location.active = false;
	pm.device.no_hw_access = false;
	CHECK(rc == expected && !unexpected && t->driver_table.mc_address == address);
	bool silent = suppressed || !address || smu->smc_fw_state == SMU_FW_HANG;
	for (unsigned n = 0; n < 2; ++n) {
		bool skip = silent || (n && expected && !fault);
		bool busy = n == fault && !prior;
		CHECK(location.before[n] == (skip ? 0 : busy ? 20 : 1));
		CHECK(location.writes[n] == (skip || busy ? 0 : 3));
		CHECK(location.after[n] == (skip || busy ? 0 : location.reply[n] ? 2 : 20));
	}
	CHECK(location.diagnostics == (!silent && (!prior || !status) ? 3u : 0u));
	if (!rc && !silent && location.observed == address) location.accepted = address;
	CHECK(pm_placed() == (!rc && !silent));
	return 0;
}

static int pm_placement_tests(void)
{
	/* Start with a completed placement so the first refusal and a
	 * later failure on the second half both have stale state to clear. */
	CHECK(!pm_place(table_token, false, 2, 1, 1, 0));
	combo_smu.smu_table.driver_table.mc_address ^= 1ULL << 32;
	CHECK(!pm_placed());
	combo_smu.smu_table.driver_table.mc_address = table_token;
	CHECK(pm_placed());
	CHECK(!pm_place(0, false, 2, 1, 1, 0));
	CHECK(!pm_place(table_token, true, 2, 1, 1, 0));
	for (unsigned n = 0; n < 2; ++n) {
		CHECK(!pm_place(table_token, false, n, 0, 1, -ETIME));
		CHECK(!pm_place(table_token, false, 2, 1, 1, 0));
		CHECK(!pm_place(table_token, false, n, 1, 0, -ETIME));
		CHECK(!pm_place(table_token, false, n, 1, 0xfc, -EBUSY));
		CHECK(!pm_place(table_token, false, n, 1, 0xfd, -EINVAL));
		CHECK(!pm_place(table_token, false, n, 1, 0xfe, -EOPNOTSUPP));
	}
	CHECK(!pm_place(table_token, false, 2, 1, 1, 0));
	CHECK(location.accepted == table_token && !pm.writes && !pm.invalidations && !pm.fresh);
	CHECK(!memcmp(&pm.combo, &pm.sentinels, sizeof(pm.combo)));
	CHECK(!memcmp(&pm.driver, &pm.sentinels, sizeof(pm.driver)));
	printf("CPU PMFW: driver table high/low acknowledged, 12 refused placements, no transfer yet\n");
	return 0;
}

u32 __wrap_amdgpu_device_rreg(struct amdgpu_device *adev, u32 reg, u32 flags)
{
	if (adev != &pm.device || flags) goto bad;
	if (location.active) return place_read(reg);
	if (reg == PM_RESP) {
		if (!pm.writes && ++pm.before <= 20) return pm.previous;
		if (pm.writes == 3 && ++pm.after <= 20)
			return pm.after == 1 ? 0 : pm.reply;
	} else if ((reg == PM_MSG || reg == PM_ARG) && (pm.before == 20 || pm.after == 20)) {
		unsigned bit = reg == PM_MSG ? 1 : 2;
		if (pm.diagnostics & bit) unexpected++;
		pm.diagnostics |= bit;
		return reg == PM_MSG ? 0x12 : 1;
	}
bad:
	unexpected++;
	return 0;
}

void __wrap_amdgpu_device_wreg(struct amdgpu_device *adev, u32 reg, u32 value, u32 flags)
{
	if (location.active) {
		if (adev != &pm.device || flags) unexpected++;
		else place_write(reg, value);
		return;
	}
	/* First acknowledge the old result. Table 1, zero argument, then
	 * TransferTableSmu2Dram. Selector 3900 is not a mailbox argument. */
	const u32 port[] = {PM_RESP, PM_ARG, PM_MSG}, data[] = {0, 1, 0x12};
	if (adev != &pm.device || flags || pm.before != 1 || pm.after || pm.writes >= 3 ||
	    reg != port[pm.writes] || value != data[pm.writes]) {
		unexpected++;
		return;
	}
	pm.writes++;
}

static void pm_invalidate(struct amdgpu_device *adev, struct amdgpu_ring *ring)
{
	if (!pm_placed() ||
	    adev != &pm.device || ring || pm.invalidations++ ||
	    memcmp(&pm.combo, &pm.sentinels, sizeof(pm.combo))) {
		unexpected++;
		return;
	}
	if (adev->no_hw_access) return;
	/* The bytes become visible only after the new message completes. */
	if (pm.writes == 3 && pm.after == 2 && pm.reply == 1) {
		memcpy(pm.driver.data, pm.incoming.data, PM_BYTES);
		pm.fresh++;
	} else unexpected++;
}

static bool pm_parsed(bool updated)
{
	for (size_t i = 0; i < sizeof(pm.parsed.before); ++i)
		if (pm.parsed.before[i] != 0xa5 || pm.parsed.after[i] != 0xa5) return false;
	if (updated) return !memcmp(&pm.parsed.table, &reply.smc_pptable, sizeof(PPTable_t));
	for (size_t i = 0; i < sizeof(PPTable_t); ++i)
		if (((const u8 *)&pm.parsed.table)[i] != 0xa5) return false;
	return true;
}

static bool pm_transferred(void)
{
	return !pm.device.no_hw_access && !unexpected && pm.before == 1 &&
	    pm.writes == 3 && pm.after == 2 && pm.reply == 1 &&
	    pm.invalidations == 1 && pm.fresh == 1;
}

static bool pm_complete(int rc)
{
	return !rc && pm_transferred();
}

static struct pm_buffer board_input;
static unsigned board_calls;
static bool expect_board;

static bool pm_raw_ready(void)
{
	const struct smu_table_context *t = &combo_smu.smu_table;
	return pm_placed() && pm_transferred() && !pm.diagnostics &&
	    t->boot_values.pp_table_id == 3900 && t->driver_pptable == &pm.parsed.table &&
	    t->driver_table.cpu_addr == pm.driver.data && t->driver_table.size == PM_BYTES &&
	    t->combo_pptable == pm.combo.data &&
	    t->power_play_table == pm.combo.data && t->power_play_table_size == sizeof(reply) &&
	    !memcmp(&pm.incoming, &board_input, sizeof(board_input)) &&
	    !memcmp(&pm.driver, &board_input, sizeof(pm.driver)) &&
	    !memcmp(&pm.combo, &board_input, sizeof(pm.combo)) && pm_parsed(true);
}

/* Refuse the board lookup only after the linked setup has received and
 * parsed the PMFW bytes. No ROM data is supplied by this test. */
int __wrap_amdgpu_atombios_get_data_table(struct amdgpu_device *adev, uint32_t index,
    uint16_t *size, uint8_t *frev, uint8_t *crev, uint8_t **addr)
{
	++board_calls;
	if (!expect_board || board_calls != 1 || adev != &pm.device || adev->scpm_enabled ||
	    index != 2 || size || frev || crev || !addr || !pm_raw_ready() || !pm_metadata_seeded())
		unexpected++;
	return -EINVAL;
}

/* Two fresh processes offer identical mock data. A successful transfer
 * does not guarantee a successful setup or published overdrive settings. */
static int pm_board_case(bool scpm)
{
	struct smu_context *smu = &combo_smu;
	pm.device.scpm_enabled = scpm;
	pm_make_reply(1);
	board_input = pm.incoming;
	pm_seed_metadata();
	memset(&pm.parsed, 0xa5, sizeof(pm.parsed));
	pm.previous = pm.reply = 1;
	CHECK(!unexpected && !board_calls && pm_placed() && pm_metadata(false));
	expect_board = !scpm;
	int rc = smu->ppt_funcs->setup_pptable(smu);
	expect_board = false;
	CHECK(!unexpected && pm.device.scpm_enabled == scpm && board_calls == !scpm);
	CHECK(rc == (scpm ? 0 : -EINVAL) && pm_raw_ready());
	CHECK(scpm ? pm_metadata(true) : pm_metadata_seeded());
	printf("CPU PMFW: scpm=%u fresh=%u board_calls=%u setup=%d\n",
	    (unsigned)scpm, pm.fresh, board_calls, rc);
	return 0;
}

/* Exercise the low-level API's no-access behavior separately. Some
 * revisions can report success and copy the old staging bytes without
 * issuing a mailbox request. Neither that return nor those bytes suffice. */
static int pm_suppressed(void)
{
	struct smu_context *smu = &combo_smu;
	struct smu_table_context *t = &smu->smu_table;
	pm.before = pm.after = pm.writes = pm.invalidations = pm.diagnostics = pm.fresh = 0;
	pm_seed_metadata();
	pm.combo = pm.sentinels;
	memset(&pm.parsed, 0xa5, sizeof(pm.parsed));
	pm.device.no_hw_access = true;
	int rc = smu->ppt_funcs->setup_pptable(smu);
	CHECK(!pm.before && !pm.after && !pm.writes && !pm.fresh && !unexpected);
	CHECK(!memcmp(&pm.driver, &pm.incoming, sizeof(pm.driver)));
	CHECK(!pm_complete(rc) && pm_parsed(!rc) && pm_metadata(!rc));
	if (!rc) {
		CHECK(t->power_play_table == pm.combo.data);
		CHECK(!memcmp(&pm.combo, &pm.driver, sizeof(pm.combo)));
		printf("CPU PMFW: suppressed transport returned stale staging bytes, refused\n");
	} else {
		CHECK(!t->power_play_table && !t->power_play_table_size);
		CHECK(!memcmp(&pm.combo, &pm.sentinels, sizeof(pm.combo)));
	}
	pm.device.no_hw_access = false;
	return 0;
}

static bool pm_staging_matches(void)
{
	return !memcmp(pm.driver.data, pm.staged, sizeof(pm.staged)) &&
	    !memcmp(pm.driver.before, pm.sentinels.before, sizeof(pm.driver.before)) &&
	    !memcmp(pm.driver.after, pm.sentinels.after, sizeof(pm.driver.after));
}

static int pm_transfer(u32 previous, u32 reply_code, int expected)
{
	struct smu_context *smu = &combo_smu;
	struct smu_table_context *t = &smu->smu_table;
	pm.before = pm.after = pm.writes = pm.invalidations = pm.diagnostics = pm.fresh = 0;
	CHECK(pm_placed());
	/* Only a successful mock transfer should replace the last payload.
	 * Take the expected bytes from the input before calling setup. */
	if (!expected) memcpy(pm.staged, pm.incoming.data, sizeof(pm.staged));
	pm.reply = reply_code;
	pm.previous = previous;
	pm_seed_metadata();
	pm.combo = pm.sentinels;
	memset(&pm.parsed, 0xa5, sizeof(pm.parsed));
	CHECK(!unexpected && smu->smc_fw_state == SMU_FW_RUNTIME && !pm.device.no_hw_access);
	int rc = smu->ppt_funcs->setup_pptable(smu);
	printf("CPU PMFW: old=%#x next=%#x rc=%d polls=%u/%u writes=%u invalidates=%u fresh=%u unexpected=%u\n",
	    previous, reply_code, rc, pm.before, pm.after, pm.writes, pm.invalidations, pm.fresh, unexpected);
	CHECK(rc == expected && !unexpected && pm_complete(rc) == !expected);
	CHECK(pm_parsed(!expected) && pm_metadata(!expected));
	CHECK(pm.before == (previous ? 1 : 20) && pm.writes == (previous ? 3 : 0));
	CHECK(pm.after == (!previous ? 0 : reply_code ? 2 : 20));
	CHECK(pm.diagnostics == ((!previous || !reply_code) ? 3u : 0u));
	CHECK(pm.invalidations == !expected && pm.fresh == !expected);
	CHECK(pm_staging_matches());
	if (expected) {
		CHECK(!t->power_play_table && !t->power_play_table_size);
		CHECK(!memcmp(&pm.combo, &pm.sentinels, sizeof(pm.combo)));
	} else {
		CHECK(t->power_play_table == pm.combo.data && t->power_play_table_size == sizeof(reply));
		CHECK(!memcmp(&pm.combo, &pm.incoming, sizeof(pm.combo)));
	}
	return 0;
}

int main(int argc, char **argv)
{
	const bool explicit_failure = argc == 2 && !strcmp(argv[1], "command-failed");
	const bool refused = argc == 2 && !strcmp(argv[1], "board-refused");
	const bool skip = argc == 2 && !strcmp(argv[1], "board-skip");
	if (argc != 1 && !explicit_failure && !refused && !skip) return 2;
	static u32 segments[8] = {0x16000};
	static const struct amdgpu_asic_funcs ops = { .invalidate_hdp = pm_invalidate };
	struct smu_context *smu = &combo_smu;
	struct smu_table_context *t = &smu->smu_table;
	_Static_assert(sizeof(reply) < PM_BYTES, "packed table is smaller than the transport");
	CHECK(!xkpi_init(0) && !unexpected && !smu->adev);
	pm.device.reg_offset[MP1_HWIP][0] = segments;
	pm.device.dev = &dev;
	pm.device.asic_funcs = &ops;
	pm.device.scpm_enabled = true; /* isolate the path without a ROM overlay */
	pm.device.usec_timeout = 1;
	smu->adev = &pm.device;
	smu_v13_0_0_set_ppt_funcs(smu);
	CHECK(smu->ppt_funcs && smu->ppt_funcs->setup_pptable &&
	    smu->ppt_funcs->set_driver_table_location);
	CHECK(smu->msg_reg == PM_MSG && smu->param_reg == PM_ARG && smu->resp_reg == PM_RESP);
	CHECK(smu->ppt_funcs->init_smc_tables && smu->ppt_funcs->fini_smc_tables);
	CHECK(!smu->ppt_funcs->init_smc_tables(smu));
	CHECK(t->tables[SMU_TABLE_COMBO_PPTABLE].size == PM_BYTES);
	CHECK(t->tables[SMU_TABLE_PPTABLE].size == sizeof(PPTable_t));
	CHECK(t->combo_pptable && t->driver_pptable);
	void *allocation = t->combo_pptable;
	void *parsed = t->driver_pptable;
	t->driver_pptable = &pm.parsed.table;
	t->combo_pptable = pm.combo.data;
	t->driver_table.cpu_addr = pm.driver.data;
	t->driver_table.size = PM_BYTES;
	t->boot_values.pp_table_id = 3900;
	mutex_init(&smu->message_lock);
	smu->smc_fw_state = SMU_FW_RUNTIME;
	memset(&pm.sentinels, 0x69, sizeof(pm.sentinels));
	pm.incoming = pm.driver = pm.combo = pm.sentinels;
	memcpy(pm.staged, pm.sentinels.data, sizeof(pm.staged));
	CHECK(!pm_placement_tests());
	memset(&reply.smc_pptable.SkuTable, 0x37, sizeof(reply.smc_pptable.SkuTable));
	memset(&reply.smc_pptable.BoardTable, 0x51, sizeof(reply.smc_pptable.BoardTable));
	pm_make_reply(0);
	for (size_t i = sizeof(reply); i < PM_BYTES; ++i) pm.incoming.data[i] = (u8)(i ^ 0x73);
	if (refused || skip) {
		CHECK(!pm_board_case(skip));
		goto cleanup;
	}
	CHECK(!pm_transfer(1, 1, 0));
	CHECK(!pm_suppressed());
	/* The same bytes are valid again only after a fresh transaction. */
	CHECK(!pm_transfer(1, 1, 0));
	pm_make_reply(1);
	CHECK(memcmp(pm.driver.data, pm.incoming.data, sizeof(reply)));
	/* Reuse the successful staging buffer. A stale ready word and a
	 * previously valid payload cannot answer a second command. */
	CHECK(!pm_transfer(1, 0, -ETIME));
	CHECK(!pm_transfer(0, 1, -ETIME));
	CHECK(!pm_transfer(1, 0xfc, -EBUSY));
	CHECK(!pm_transfer(1, 0xfd, -EINVAL));
	CHECK(!pm_transfer(1, 0xfe, -EOPNOTSUPP));
	pm.incoming.data[PM_BYTES-1] ^= 1;
	CHECK(!pm_transfer(1, 1, 0));
	for (unsigned i = 2; i < 4; ++i) {
		pm_make_reply(i);
		CHECK(!pm_transfer(1, 1, 0));
	}
	printf("CPU PMFW: four metadata profiles, separate borrowed views and stale reply refusal\n");
	/* The common SMU code latches a hang on -EREMOTEIO. Some
	 * compatibility headers give -EIO this same value. Exercise the
	 * two final statuses in fresh processes, never clear a latched fault. */
	printf("CPU PMFW: final=%#x EIO=%d EREMOTEIO=%d\n",
	    explicit_failure ? 0xff : 0xffffffffu, EIO, EREMOTEIO);
	if (explicit_failure) CHECK(!pm_transfer(1, 0xff, -EIO));
	else CHECK(!pm_transfer(1, 0xffffffff, -EREMOTEIO));
	if (explicit_failure && EIO != EREMOTEIO) {
		CHECK(smu->smc_fw_state == SMU_FW_RUNTIME);
		CHECK(!pm_transfer(1, 1, 0));
	} else {
		CHECK(smu->smc_fw_state == SMU_FW_HANG);
		/* A latched failure must not issue another command or publish cached bytes. */
		pm.before = pm.after = pm.writes = pm.invalidations = pm.diagnostics = pm.fresh = 0;
		CHECK(smu->ppt_funcs->setup_pptable(smu) == -EREMOTEIO);
		CHECK(!pm.before && !pm.after && !pm.writes && !pm.invalidations && !pm.fresh);
		CHECK(pm_metadata(false) && pm_parsed(false));
		CHECK(pm_staging_matches());
		CHECK(!memcmp(&pm.combo, &pm.sentinels, sizeof(pm.combo)));
	}
	if (smu->smc_fw_state == SMU_FW_HANG) {
		CHECK(!pm_place(table_token, false, 2, 1, 1, -EREMOTEIO));
		CHECK(!location.accepted);
		CHECK(pm_staging_matches());
	}
cleanup:
	mutex_destroy(&smu->message_lock);
	t->driver_table.mc_address = 0;
	t->driver_table.cpu_addr = NULL;
	pm_drop_views();
	t->driver_pptable = parsed;
	t->combo_pptable = allocation;
	CHECK(!smu->ppt_funcs->fini_smc_tables(smu));
	CHECK(!t->driver_pptable && !t->combo_pptable && !smu->od_settings && !t->power_play_table && !unexpected);
	printf("CPU PMFW: linked %u-byte combo transfer, no device or firmware\n", PM_BYTES);
	return 0;
}
