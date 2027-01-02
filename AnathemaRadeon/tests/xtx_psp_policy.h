/* SPDX-License-Identifier: MIT */
#pragma once
/* Values before sw_init and at the controlled allocation refusal. */
struct xtx_policy_sample {
	uint32_t before_mask, status, mask;
	unsigned before_training, reads, enabled, training;
};

int xtx_sample_policy(const void *, size_t, struct xtx_policy_sample *);
