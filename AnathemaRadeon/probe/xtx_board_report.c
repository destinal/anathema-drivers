// SPDX-License-Identifier: MIT
// Offline single-ROM report. Print selected FirmwareInfo fields and table headers only.
#include "xtx_vbios.h"
#include <inttypes.h>
#include <stdio.h>

// Zero-based slots in atom_master_list_of_data_tables_v2_1 (atomfirmware.h).
enum { SMC_DPM = 2, SMU_INFO = 8, POWERPLAY = 15, HEADER = 4 };
struct table {
	size_t start, bytes;
};

static int fail(const char *message)
{
	fprintf(stderr, "xtx_board_report: %s\n", message);
	return 1;
}

static int report(const uint8_t *rom, size_t len)
{
	if (len < 3 || !rom[2] || len != (size_t)rom[2] * 512)
		return fail("expected one image of the length declared at byte 2");
	uint8_t sum = 0;
	for (size_t i = 0; i < len; ++i)
		sum = (uint8_t)(sum + rom[i]);
	if (sum) return fail("ROM checksum mismatch");

	// The existing parser checks the ROM header, master 2.1 and FirmwareInfo.
	struct xtx_vbios_info v;
	enum xtx_vbios_status status = xtx_vbios_parse_image(rom, len, &v);
	if (status != XTX_VBIOS_OK) return fail(xtx_vbios_status_str(status));
	size_t header = xtx_vbios_rd16(rom + XTX_VBIOS_ROM_TABLE_PTR);
	size_t master = xtx_vbios_rd16(rom + header + XTX_VBIOS_ROM_DATA_PTR_OFF);
	size_t fw = xtx_vbios_rd16(rom + master + XTX_VBIOS_MASTER_DATA_FWI_OFF);
	static const struct { unsigned slot; const char *name; } wanted[] = {
		{ SMC_DPM, "SMC DPM" }, { SMU_INFO, "SMU Info" }, { POWERPLAY, "PowerPlay Info" }
	};
	enum { COUNT = sizeof wanted / sizeof wanted[0] };
	struct table tables[3 + COUNT] = {
		{ header, xtx_vbios_rd16(rom + header) },
		{ master, xtx_vbios_rd16(rom + master) },
		{ fw, v.fwinfo_size }
	};
	// A missing slot cannot establish absence. Only a zero offset can.
	if (tables[1].bytes < HEADER + 2 * (POWERPLAY + 1))
		return fail("master table does not cover all requested slots");

	// Validate every reported span before emitting any board metadata.
	for (unsigned i = 0; i < COUNT; ++i) {
		struct table *t = &tables[3 + i];
		t->start = xtx_vbios_rd16(rom + master + HEADER + 2 * wanted[i].slot);
		if (!t->start) continue;
		if (t->start < XTX_VBIOS_ROM_PTR_END || t->start > len || len - t->start < HEADER)
			return fail("invalid table offset");
		t->bytes = xtx_vbios_rd16(rom + t->start);
		if (t->bytes < HEADER || t->bytes > len - t->start)
			return fail("invalid table length");
		for (unsigned j = 0; j < 3 + i; ++j)
			if (tables[j].bytes && xtx_vbios_ranges_overlap(
			        tables[j].start, tables[j].bytes, t->start, t->bytes))
				return fail("overlapping reported tables");
	}

	printf("ROM bytes=%zu subsystem=%04x:%04x master=2.1 master_bytes=%zu\n",
	       len, (unsigned)v.rom_subsystem_vendor_id, (unsigned)v.rom_subsystem_id, tables[1].bytes);
	printf("FirmwareInfo %u.%u bytes=%u selector=", (unsigned)v.fwinfo_frev,
	       (unsigned)v.fwinfo_crev, (unsigned)v.fwinfo_size);
	if (v.pptable_id) printf("%" PRIu32 "\n", v.pptable_id);
	else puts("unknown");
	printf("revision=%08" PRIx32 " capability=%08" PRIx32 " two_stage_bit=%s reserved_kib=",
	       v.firmware_revision, v.firmware_capability, xtx_vbios_tri_str(v.mem_training));
	if (v.fw_reserved_present) printf("%" PRIu32 "\n", v.fw_reserved_kib);
	else puts("unknown");
	for (unsigned i = 0; i < COUNT; ++i) {
		const struct table *t = &tables[3 + i];
		printf("entry=%u %s ", wanted[i].slot, wanted[i].name);
		if (!t->start) puts("absent");
		else printf("%u.%u bytes=%zu payload_bytes=%zu\n",
		            (unsigned)rom[t->start + 2], (unsigned)rom[t->start + 3],
		            t->bytes, t->bytes - HEADER);
	}
	puts("Offline metadata only. Active power table and policy unknown.");
	return fflush(stdout) || ferror(stdout) ? 1 : 0;
}

int main(int argc, char **argv)
{
	if (argc != 1) {
		fprintf(stderr, "usage: %s < single-image.rom\n", argv[0]);
		return 2;
	}
	// Byte 2 counts 512-byte blocks. Read one extra byte to detect trailing data.
	static uint8_t rom[255 * 512 + 1];
	size_t len = fread(rom, 1, sizeof rom, stdin);
	if (ferror(stdin)) return fail("input read failed");
	return report(rom, len);
}
