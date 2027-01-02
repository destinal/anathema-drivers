/* SPDX-License-Identifier: MIT */
/* Synthetic metadata for the RAM transport test. No physical power policy. */
#pragma once

static unsigned pm_profile;

static void pm_make_reply(unsigned profile)
{
	/* Independent cases include MACO without BACO and each missing limit. */
	static const unsigned caps[] = {0x10, 0x1c, 0x08, 0x04};
	pm_profile = profile;
	reply.header.structuresize = sizeof(reply);
	reply.header.format_revision = SMU_13_0_0_TABLE_FORMAT_REVISION;
	reply.header.content_revision = 0;
	reply.table_revision = 2;
	reply.table_size = offsetof(struct smu_13_0_0_powerplay_table, smc_pptable);
	reply.format_id = 0x80;
	reply.platform_caps = caps[profile];
	reply.thermal_controller_type = profile & 1 ? 28 : 0;
	/* Distinct invented revisions identify a stale record. */
	reply.smc_pptable.SkuTable.Version = 0x12340000u + profile;
	reply.smc_pptable.BoardTable.Version = 0x56780000u + profile;
	reply.smc_pptable.SkuTable.FeaturesToRun[0] = profile & 1 ? 0x40000000u : 0;
	reply.smc_pptable.SkuTable.OverDriveLimitsMin.FeatureCtrlMask = profile != 1;
	reply.smc_pptable.SkuTable.OverDriveLimitsBasicMax.FeatureCtrlMask = profile != 2;
	memcpy(pm.incoming.data, &reply, sizeof(reply));
}

/* The published table and the overdrive view both borrow combo storage.
 * Drop them before reuse or teardown, even for a suppressed transfer. */
static void pm_drop_views(void)
{
	combo_smu.smu_table.power_play_table = NULL;
	combo_smu.smu_table.power_play_table_size = 0;
	combo_smu.od_settings = NULL;
}

static void pm_seed_metadata(void)
{
	pm_drop_views();
	combo_smu.dc_controlled_by_gpio = false;
	combo_smu.smu_baco.platform_support = false;
	combo_smu.smu_baco.maco_support = false;
	combo_smu.od_enabled = pm_profile != 3;
	combo_smu.smu_table.thermal_controller_type = 0xff;
	pm.device.pm.no_fan = !!(pm_profile & 1);
}

/* A raw table can already be visible when the board lookup fails. */
static bool pm_metadata_seeded(void)
{
	const struct smu_context *s = &combo_smu;
	return !s->od_settings && !s->dc_controlled_by_gpio && !s->smu_baco.platform_support &&
	    !s->smu_baco.maco_support && s->od_enabled == (pm_profile != 3) &&
	    s->smu_table.thermal_controller_type == 0xff && !!pm.device.pm.no_fan == !!(pm_profile & 1);
}

static bool pm_metadata(bool published)
{
	const struct smu_context *s = &combo_smu;
	const struct smu_table_context *t = &s->smu_table;
	if (!published)
		return !t->power_play_table && !t->power_play_table_size && pm_metadata_seeded();
	const size_t od = offsetof(struct smu_13_0_0_powerplay_table, overdrive_table);
	return t->power_play_table == pm.combo.data && t->power_play_table_size == sizeof(reply) &&
	    s->od_settings == pm.combo.data + od &&
	    s->dc_controlled_by_gpio == (pm_profile == 1 || pm_profile == 3) &&
	    s->smu_baco.platform_support == (pm_profile == 1 || pm_profile == 2) &&
	    s->smu_baco.maco_support == (pm_profile == 1) && s->od_enabled == (pm_profile == 0) &&
	    t->thermal_controller_type == (pm_profile & 1 ? 28 : 0) &&
	    !!pm.device.pm.no_fan == !(pm_profile & 1);
}
