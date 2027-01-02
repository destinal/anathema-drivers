/* SPDX-License-Identifier: MIT */
/* Compare candidate offsets only. The invented reservation here is
 * independent of the difference between the reported and window sizes. */
#include "probe/xtx_vram.h"

void xtx_ttm_training(uint64_t, uint32_t, uint64_t *, uint64_t *, uint64_t *);

static struct xtx_vbios_info training_info(uint32_t kib)
{
	struct xtx_vbios_info v;
	xtx_vbios_info_reset(&v, XTX_VBIOS_OK);
	v.fwinfo_frev = 3;
	v.fwinfo_crev = 4;
	v.fwinfo_size = 88;
	v.fw_reserved_present = 1;
	v.fw_reserved_kib = kib;
	v.firmware_capability = XTX_VBIOS_CAP_2STAGE_MEM_TRAINING;
	v.mem_training = XTX_VBIOS_SET;
	return v;
}

/* Return only the linked results. The independent calculation also
 * refuses incomplete pages before entering the linked helper. */
static int training_pages(const struct xtx_vbios_info *v, uint64_t bytes,
                          uint64_t *c2p, uint64_t *p2c, uint64_t *count)
{
	struct xtx_vram_map m;
	*c2p = *p2c = *count = 0;
	if (!xtx_vram_layout(v, bytes, &m) || !m.training_bytes) return 0;
	uint64_t a = 0, b = 0, page = 0;
	xtx_ttm_training(bytes, v->fw_reserved_kib * 1024u, &a, &b, &page);
	assert(a == m.c2p_start && b == m.p2c_start && page == m.training_bytes);
	assert(a >= m.low_end && a + page <= m.reserved_start);
	assert(m.reserved_start <= m.runtime_start && m.runtime_start + 65536 <= m.discovery_start);
	assert(m.discovery_start + RP_DISCOVERY_TMR_SIZE + 22 * 1024 == b && b + page <= bytes);
	*c2p = a;
	*p2c = b;
	*count = page;
	return 1;
}

static int training_comparison(void)
{
	const uint64_t bytes = 0x5ff000000ULL;
	const unsigned bands[] = {1, 16, 2047};
	unsigned valid = 0, short_page = 0;
	uint64_t a, b, n;
	for (unsigned i = 0; i < sizeof bands / sizeof bands[0]; ++i) {
		for (unsigned r = 0; r < 1024; ++r) {
			struct xtx_vbios_info v = training_info(bands[i] * 1024 + r);
			int ok = training_pages(&v, bytes, &a, &b, &n);
			if (r > 1020) {
				assert(!ok && !a && !b && !n);
				++short_page;
				continue;
			}
			assert(ok && n == 4096 && b == 0x5feff8000ULL);
			assert(a == (24559ULL - bands[i]) * 1048576);
			assert(bytes - v.fw_reserved_kib * 1024ULL - a == (1024 - r) * 1024);
			++valid;
		}
	}
	assert(valid == 3063 && short_page == 9);
	struct xtx_vbios_info v = training_info(1u << 21);
	assert(!training_pages(&v, bytes, &a, &b, &n));
	/* 1023 KiB leaves too little space for a complete page and so
	 * cannot by itself pin the minimum reservation. At 1020 KiB a
	 * page fits exactly. The 1 MiB reservation check must still win. */
	struct xtx_vram_map under;
	v.fw_reserved_kib = 1020;
	assert(!xtx_vram_layout(&v, bytes, &under));
	v.fw_reserved_kib = 1023;
	assert(!training_pages(&v, bytes, &a, &b, &n));
	v.fw_reserved_kib = 16384;
	assert(!training_pages(&v, 0x600000000ULL, &a, &b, &n));
	v.fw_reserved_present = 0;
	assert(!training_pages(&v, bytes, &a, &b, &n));
	v.fw_reserved_present = 1;
	v.fwinfo_size = 87;
	assert(!training_pages(&v, bytes, &a, &b, &n));
	v.fwinfo_size = 88;
	v.firmware_capability = 0;
	assert(!training_pages(&v, bytes, &a, &b, &n));
	v.mem_training = XTX_VBIOS_CLEAR;
	assert(!training_pages(&v, bytes, &a, &b, &n));
	assert(!a && !b && !n);
	puts("CPU training layout: 3063 linked matches, 9 short pages refused, 8 controls, no reservation");
	return 0;
}
