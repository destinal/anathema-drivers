// SPDX-License-Identifier: MIT
// Only in the dedicated aperture-only probe. This is a diagnostic of the
// observed C8 layout. It never grants ownership, starts the PSP, or requests
// a clock, a power state or a DMA transfer.
#include "../probe/xtx_runtime_db.h"

struct XtxDbFields {
	UInt32 header, count, type, location, status;
};

// The console can move independently of the XTX BARs. Pin its geometry
// for this observation and revalidate the live VGA provider at each step.
struct XtxDbOwner {
	PE_Video initial{};
	XtxDesktop observed{};
	xtx_pipe_controls refusal{};
	bool current(const XtxRanges &ranges) const
	{
		XtxDesktop desktop{};
		PE_Video &v = desktop.video;
		if (PE_current_console(&v) || !v.v_rowBytes || !v.v_height || !xtxSameVideo(v, initial))
			return false;
		uint64_t picture, bytes, end;
		if (__builtin_mul_overflow(v.v_rowBytes, v.v_height, &picture) ||
		    __builtin_add_overflow(v.v_offset, v.v_length > picture ? v.v_length : picture, &bytes))
			return false;
		uint64_t phys = uint64_t(v.v_baseAddr) & ~uint64_t(3);
		return !xtxBootOwner(phys, bytes, desktop, true) && observed.same(desktop) &&
		       !xtx_guard_within(ranges.aperture, 32ULL << 30, desktop.base, desktop.bytes, &end);
	}
};

// Lock the refusal to the exact DCN 3.2.0 segment-2 observation. These
// read-only dword offsets describe this fixture, not a power-on sequence.
enum { dbPipeDisable = 0xca, dbIpRequest = 0x95, dbDomainConfig = 0x80 };
bool xtxDbPower(const xtx_guard_regs &io)
{
	if (xtxPostPm(io)) return xtxDcnProfile(io);
	UInt32 v;
	if (!xtx_guard_read1(&io, xtxDcn, dbPipeDisable, &v) || v != 0x10000 ||
	    !xtx_guard_read1(&io, xtxDcn, dbIpRequest, &v) || v != 1)
		return false;
	for (unsigned n = 0; n < XTX_PIPES; ++n)
		if (!xtx_guard_read1(&io, xtxDcn, dbDomainConfig + n * XTX_DOMAIN_STRIDE, &v) || v) return false;
	xtx_power_sample power{};
	if (!xtx_power_observe(&io, &power)) return false;
	for (auto raw : power.raw)
		if (raw != 0x10000000u) return false;
	return true;
}

bool xtxDbCurrent(Regs &regs, const rp_result &res, const XtxRanges &ranges, UInt32 command,
                  const XtxDbOwner &owner)
{
	auto pci = OSDynamicCast(IOPCIDevice, ranges.pci);
	if (!pci || !ranges.vga || (command & 7) != 2 || !owner.current(ranges) || !ranges.current() ||
	    pci->configRead32(4) != command || !regs.bar0mem ||
	    regs.bar0mem->getPhysicalAddress() != ranges.aperture ||
	    regs.bar0mem->getLength() != (32ULL << 30) || rd(&regs, RP_mmRCC_CONFIG_MEMSIZE) != 24560 ||
	    rd(&regs, RP_mmMP0_SMN_C2PMSG_33) != regs.ready)
		return false;

	rp_mmio ops = {&regs, rd, nullptr, nullptr, nullptr, 0};
	rp_mp0 mp{};
#if ANATHEMA_SDMA6
	if (regs.warm) {
		if (regs.ready || !xtxSosActive(regs)) return false;
	} else
#endif
	    if (regs.ready != 0x80000000u || rp_xtx_mp0(&ops, regs.dwords, 0x1002, 0x744c, &res, &mp) ||
	        mp.boot != 0x80000000u || mp.counter)
		return false;
	// Preserve the exact refusing WideLab state. Bit 28 is an observation,
	// not evidence that a domain has its clocks or that a display is owned.
	xtx_guard_regs io{xtxRegister, &regs, uint64_t(regs.dwords) * 4, xtxDcn, xtxHub};
	if (!xtxDbPower(io)) return false;
	for (unsigned n = 0; n < XTX_PIPES; ++n) {
		UInt32 hubp, otg;
		if (!xtx_guard_read1(&io, xtxDcn, XTX_HUBP_CNTL + n * XTX_HUBP_STRIDE, &hubp) ||
		    hubp != owner.refusal.hubp[n] ||
		    !xtx_guard_read1(&io, xtxDcn, XTX_OTG_CONTROL + n * XTX_OTG_STRIDE, &otg) ||
		    otg != owner.refusal.otg[n])
			return false;
	}
	if (!xtxDbPower(io)) return false;
	return ranges.current() && pci->configRead32(4) == command;
}

const char *xtxDbCapture(Regs &regs, const rp_result &res, const XtxRanges &ranges, UInt32 command,
                         const XtxDbOwner &owner, XtxDbFields &fields)
{
	constexpr uint64_t pos = (24560ULL << 20) - (1ULL << 20);
	constexpr size_t bytes = XTX_RUNTIME_DB_DATA_OFFSET + 4;
	if (!xtxDbCurrent(regs, res, ranges, command, owner)) return "profile-changed";
	auto map = regs.bar0mem->createMappingInTask(
	    kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly, pos, bytes);
	if (!map) return "runtime-map-failed";
	const char *issue = "runtime-unreadable";
	auto words = (volatile const UInt32 *)map->getVirtualAddress();
	if (words && !(uintptr_t(words) & 3) && map->getLength() >= bytes &&
	    xtxDbCurrent(regs, res, ranges, command, owner)) {
		// Never follow an offset supplied by the table. Touch just the
		// header and the single expected descriptor before its status word.
		fields.header = words[0];
		fields.count = words[1];
		if (fields.header == 0x01000ed5 && (fields.count & 0xffff) == 1) {
			fields.type = words[2];
			fields.location = words[3];
			if (fields.type == XTX_RUNTIME_DB_SCPM &&
			    fields.location == ((4u << 16) | XTX_RUNTIME_DB_DATA_OFFSET)) {
				fields.status = words[XTX_RUNTIME_DB_DATA_OFFSET / 4];
				if (fields.status != ~0u) issue = nullptr;
			} else
				issue = "runtime-layout";
		} else
			issue = "runtime-layout";
	}
	map->release();
	if (!xtxDbCurrent(regs, res, ranges, command, owner)) return "profile-changed";
	return issue;
}

const char *xtxRuntime(Regs &regs, const rp_result &res, const XtxRanges &ranges, uint32_t mb,
                       uint32_t msg, const XtxDbOwner &owner, char (&text)[96])
{
	auto pci = OSDynamicCast(IOPCIDevice, ranges.pci);
	if (!pci || mb != 24560 || !ranges.vga) return "runtime-profile";
#if ANATHEMA_SDMA6
	if (regs.warm) {
		if (msg || !xtxSosActive(regs)) return "runtime-profile";
	} else
#endif
	    if (msg != 0x80000000u)
		return "runtime-profile";
	// The same refusal reason can describe different pipe controls.
	// Require the exact snapshot from the refusing pass before mapping.
	for (unsigned n = 0; n < XTX_PIPES; ++n)
		if (
#if ANATHEMA_SDMA6
		    regs.postPm ? (owner.refusal.hubp[n] != 0xf100bu || owner.refusal.otg[n] != 0x100) :
#endif
		                (owner.refusal.hubp[n] != (0xf000au | (n << 4)) || owner.refusal.otg[n] != 0x300))
			return "runtime-profile";
	const UInt32 command = pci->configRead32(4);
	for (int i = 0; i < res.count; ++i)
		if (res.block[i].hw_id == 255 && res.block[i].num_base != 5) return "runtime-profile";
	XtxDbFields a{}, b{};
	if (auto issue = xtxDbCapture(regs, res, ranges, command, owner, a)) return issue;
	if (auto issue = xtxDbCapture(regs, res, ranges, command, owner, b)) return issue;
	if (!owner.current(ranges)) return "profile-changed";
	if (a.header != b.header || a.count != b.count || a.type != b.type || a.location != b.location ||
	    a.status != b.status)
		return "runtime-changed";
	// Reconstruct only the observed fields. No unused descriptor was read.
	uint8_t data[XTX_RUNTIME_DB_DATA_OFFSET + 4]{};
	static_assert(sizeof(a) == 20, "five words");
	memcpy(data, &a, 16);
	memcpy(data + XTX_RUNTIME_DB_DATA_OFFSET, &a.status, 4);
	xtx_runtime_db db{};
	if (!xtx_runtime_db_parse(data, sizeof(data), &db) || !db.has_scpm || db.has_boot_config ||
	    !xtx_runtime_db_issue(&db))
		return "runtime-layout";
	const char *why = db.scpm_raw > XTX_RUNTIME_DB_SCPM_ERROR    ? "unknown"
	                  : db.scpm_raw == XTX_RUNTIME_DB_SCPM_ERROR ? "error"
	                                                             : "missing-boot";
	snprintf(text, sizeof(text), "scpm=%08x boot=absent issue=%s", db.scpm_raw, why);
	return text;
}
