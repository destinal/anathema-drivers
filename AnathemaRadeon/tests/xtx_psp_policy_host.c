/* SPDX-License-Identifier: MIT */
/* Decode the same bytes on the host and in the linked PSP test. */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "../probe/xtx_runtime_db.h"
#include "xtx_psp_policy.h"

#define CHECK(c) do { if (!(c)) { printf("PSP policy failed at %d: %s\n", __LINE__, #c); return 1; } } while (0)

static const struct policy {
	const char *name;
	uint32_t status, mask;
	bool present, enabled, training;
	const char *issue;
} cases[] = {
	/* Status and boot presence vary independently. The first row
	 * replays two scalar observations from one C8. */
	{ "unknown",      0x40000000, 0, false, true,  true,  "unknown SCPM validation value" },
	{ "unknown-gecc", 0x40000000, 1, true,  true,  false, "unknown SCPM validation value" },
	{ "no-boot",      1,          0, false, true,  true,  "missing boot config" },
	{ "zero-boot",    1,          0, true,  true,  false, NULL },
	{ "gecc",         1,          1, true,  true,  false, NULL },
	{ "two-stage",    1,          3, true,  true,  true,  NULL },
	{ "disabled",     0,          1, true,  false, false, NULL },
	{ "unknown-boot", 1, 0x80000001, true, true, false, "unknown boot config flags" },
	{ "error",        2,          1, true,  true,  false, "SCPM validation error" },
};

static void put32(uint8_t *p, uint32_t word)
{
	for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(word >> (i * 8));
}

static int observe(const char *name, uint32_t prior_mask, bool prior_training)
{
	uint8_t db[532] = {
		0xd5, 0x0e, 0, 1, 1, 0, 0, 0,    /* v1, one entry initially */
		6, 0, 0, 0, 0x08, 2, 4, 0,       /* SCPM at 520 */
	};
	const struct policy *test = NULL;
	for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i)
		if (!strcmp(name, cases[i].name)) test = &cases[i];
	if (!test) return 2;

	put32(db + 520, test->status);
	if (test->present) {
		const uint8_t entry[] = {5, 0, 0, 0, 0x0c, 2, 8, 0}; /* boot config at 524 */
		db[4] = 2;
		memcpy(db + 16, entry, sizeof entry);
		put32(db + 524, test->mask);
	}
	size_t length = test->present ? sizeof db : 524;
	struct xtx_runtime_db decoded;
	CHECK(xtx_runtime_db_parse(db, length, &decoded));
	CHECK(decoded.has_scpm && decoded.scpm_raw == test->status &&
	    decoded.has_boot_config == test->present && decoded.boot_config_raw == test->mask);
	const char *issue = xtx_runtime_db_issue(&decoded);
	CHECK(test->issue ? issue && !strcmp(issue, test->issue) : !issue);

	struct xtx_policy_sample sample;
	memset(&sample, 0xff, sizeof sample);
	CHECK(!xtx_sample_policy(db, length, &sample));
	CHECK(sample.before_mask == prior_mask && sample.before_training == prior_training);
	CHECK(sample.reads == (test->present ? 6u : 5u));
	CHECK(sample.status == decoded.scpm_raw && sample.enabled == test->enabled);
	CHECK(sample.mask == (test->present ? decoded.boot_config_raw : prior_mask));
	CHECK(sample.training == (test->training || prior_training));
	printf("CPU PSP policy [%s] reads=%u status=%08x enabled=%u boot=%s linked_mask=%08x training_request=%u diagnostic=%s\n",
	    test->name, sample.reads, sample.status, sample.enabled, decoded.has_boot_config ? "present" : "absent",
	    sample.mask, sample.training, issue ? issue : "none");
	return 0;
}

int main(int argc, char **argv)
{
	if (argc != 2) return 2;
	if (strcmp(argv[1], "replay")) return observe(argv[1], 0, false);
	/* Characterize this revision only. In a reused context the missing
	 * boot record leaves the first mask intact. The third call reads a
	 * new zero mask but retains the second call's training request. */
	CHECK(!observe("gecc", 0, false));
	CHECK(!observe("unknown", 1, false));
	return observe("zero-boot", 1, true);
}
