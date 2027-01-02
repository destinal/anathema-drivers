// SPDX-License-Identifier: MIT
// Included in P0's private namespace only in the dedicated board diagnostic.
// A matching profile is informational. No path from here to driver admission.
bool xtxBoard(IOService *pci, UInt32 *location = nullptr)
{
	const struct { const char *key; UInt32 value; } ids[] = {
		{"vendor-id", 0x1002}, {"device-id", 0x744c}, {"revision-id", 0xc8},
		{"subsystem-vendor-id", 0x1eae}, {"subsystem-id", 0x7901}, {"class-code", 0x030000}
	};
	for (const auto &id : ids) {
		auto d = OSDynamicCast(OSData, pci->getProperty(id.key));
		UInt32 v;
		if (!d || d->getLength() != sizeof(v)) return false;
		memcpy(&v, d->getBytesNoCopy(), sizeof(v));
		if (v != id.value) return false;
	}
	auto reg = OSDynamicCast(OSData, pci->getProperty("reg"));
	UInt32 hi;
	if (!reg || reg->getLength() < 20 || reg->getLength() % 20) return false;
	memcpy(&hi, reg->getBytesNoCopy(), sizeof(hi));
	if (hi & 0xff0007ffu) return false; // first OF tuple config space, function zero
	if (location) *location = hi;
	return true;
}

const char *xtxProfileIssue(const rp_result &r, unsigned &hwid)
{
	hwid = 0;
	if (r.num_dies != 1 || r.ip_version != 3 || r.count < 6 || r.count >= RP_MAX_BLOCKS)
		return "table-shape";
	const struct { unsigned id, major, minor; } expected[] = {
		{11,11,0}, {42,6,0}, {255,13,0}, {1,13,0}, {271,3,2}, {34,3,0} // observed on Fedora, verify independently on Anathema
	};
	for (const auto &e : expected) {
		hwid = e.id;
		bool seen = false;
		for (int i = 0; i < r.count; ++i) {
			const auto &b = r.block[i];
			if (b.hw_id != e.id || b.instance) continue;
			if (seen) return "duplicate";
			if (b.die) return "wrong-die";
			if (b.harvest) return "harvested";
			if (!b.num_base) return "missing-base";
			if (b.major != e.major || b.minor != e.minor || b.revision) return "version";
			seen = true;
		}
		if (!seen) return "absent";
	}
	return nullptr;
}

// Diagnostic policy for a nominal 24 GiB board. Never substitute the nominal
// capacity for the measured register or derive an offset from a Linux log.
constexpr uint64_t xtxOffset(uint32_t mb)
{
	return (uint64_t(mb) << 20) - RP_DISCOVERY_TMR_OFFSET;
}

bool xtxPosition(uint64_t pos)
{
	return pos >= xtxOffset(24512) && pos <= xtxOffset(24576) &&
	       !((pos - xtxOffset(24512)) % (16u << 20));
}

int xtxAper(void *ctx, uint64_t pos, uint8_t *buf, size_t len)
{
	if (!xtxPosition(pos) || len != RP_DISCOVERY_TMR_SIZE || !static_cast<Regs *>(ctx)->current())
		return -1;
	return aper(ctx, pos, buf, len);
}

// Report each copy block separately. Neither implies an initialized ring.
void xtxCopyBlock(IOService *service, const rp_result &res, unsigned id, const char *key)
{
	const rp_block *found = nullptr;
	for (int i = 0; i < res.count; ++i) {
		const rp_block &b = res.block[i];
		if (b.hw_id != id || b.instance || b.die) continue;
		if (found) {
			service->setProperty(key, "ambiguous");
			return;
		}
		found = &b;
	}
	if (!found) {
		service->setProperty(key, "absent");
		return;
	}
	char text[80];
	snprintf(text, sizeof(text), "%u.%u.%u bases %u harvest %u", found->major, found->minor,
	         found->revision, found->num_base, found->harvest);
	service->setProperty(key, text);
}

#include "xtx_dark.inc"
#include "xtx_runtime.inc"

// Only the display opt-ins have a live PCI range contract. Once it
// breaks, a subsequent successful check cannot revive this observation.
bool Regs::current()
{
	if (!changed && ranges && !ranges->current()) changed = true;
	return !changed;
}

uint32_t xtxStatus(void *ctx, uint32_t word)
{
	auto r = static_cast<Regs *>(ctx);
	if (!r->current()) return ~0u;
	UInt32 value = rd(ctx, word);
	if (word == RP_mmMP0_SMN_C2PMSG_33) r->ready = value;
	return value;
}

// The discovery offset came from the initial size. The PCI mapping
// can remain stable while either status word changes during map creation.
// Check on both sides of the copy. Remember a change that is visible
// at either endpoint, even if it disappears on release.
bool Regs::discoveryCurrent(uint64_t pos)
{
	if (!ranges) return true;
	const UInt32 expected = ready;
	if (xtxStatus(this, RP_mmMP0_SMN_C2PMSG_33) != expected ||
	    xtxOffset(xtxStatus(this, RP_mmRCC_CONFIG_MEMSIZE)) != pos) unstable = true;
	return !unstable && current();
}

const char *xtxRead(IOService *service, Regs &regs, uint8_t *bytes, rp_result &res, const XtxRanges *guardProvider, bool runtime)
{
	rp_mmio ops = {&regs, xtxStatus, nullptr, xtxAper, sleepms, 0};
	uint32_t mb = 0, msg = 0;
	int src = rp_read_discovery(&ops, bytes, RP_DISCOVERY_TMR_SIZE, &mb, &msg, nullptr, 0);
	// Recheck after the discovery window has been released, before
	// rereading either status word or publishing the source.
	if (!regs.current()) return "board-changed";
	if (regs.unstable) return "unstable-status";
	const char *source = src == RP_SRC_APERTURE ? "BAR0" : "none";
	// Keep raw diagnostic fields for an unavailable window. After a
	// display-mode copy, publish them only after status is stable.
	const bool defer = guardProvider && src == RP_SRC_APERTURE;
	if (!defer) service->setProperty("DiscoverySource", source);
	if (mb == ~0u || msg == ~0u) return "status-unreadable";
	if (!(msg & 0x80000000u)) return "firmware-timeout";
	if (!defer) service->setProperty("VRAMMiB", mb, 32);
	if (!mb || !xtxPosition(xtxOffset(mb))) return "unexpected-vram";
	if (xtxStatus(&regs, RP_mmMP0_SMN_C2PMSG_33) != msg || xtxStatus(&regs, RP_mmRCC_CONFIG_MEMSIZE) != mb)
		return regs.changed ? "board-changed" : "unstable-status";
	if (defer) {
		if (!regs.current()) return "board-changed";
		service->setProperty("DiscoverySource", source);
		service->setProperty("VRAMMiB", mb, 32);
	}
	if (regs.bar0mem->getLength() < xtxOffset(mb) + RP_DISCOVERY_TMR_SIZE) return "outside-bar0";
	if (src != RP_SRC_APERTURE) return "aperture-failed";
	if (rp_parse_discovery(bytes, RP_DISCOVERY_TMR_SIZE, &res, nullptr, 0)) return "invalid-table";
	service->setProperty("DiscoveryTableVersion", (uint64_t)res.ip_version, 32);
	service->setProperty("DiscoveryDies", (uint64_t)res.num_dies, 32);
	service->setProperty("HarvestTable", res.has_harvest_table ? "parsed" : "none");
	service->setProperty("DiscoveryBlocks", (uint64_t)res.count, 32);
	xtxCopyBlock(service, res, SDMA0_HWID, "SDMA0Discovery");
	xtxCopyBlock(service, res, SDMA1_HWID, "SDMA1Discovery");
	char versions[256];
	rp_format_versions(&res, versions, sizeof(versions), snprintf);
	service->setProperty("Versions", versions);
	if (rp_format_ip_summary(&res, versions, sizeof(versions), snprintf))
		service->setProperty("IPSummary", versions);
	unsigned hwid;
	if (const char *issue = xtxProfileIssue(res, hwid)) {
		service->setProperty("ProfileIssue", issue);
		if (hwid) service->setProperty("ProfileHWID", (uint64_t)hwid, 32);
		return "profile-mismatch";
	}
	if (guardProvider) {
		XtxDbOwner owner{};
		bool captured = runtime && !PE_current_console(&owner.initial);
		const char *guard = xtxDark(service, regs, res, mb, msg, *guardProvider, owner.observed, owner.refusal);
		service->setProperty("OffscreenGuard", guard);
		if (runtime) {
			char text[96]{};
			const char *observation = !captured ? "console-unknown" :
			    !strcmp(guard, "blank-status-only") ?
			    xtxRuntime(regs, res, *guardProvider, mb, msg, owner, text) : "guard-not-matched";
			service->setProperty("RuntimeDB", observation);
		}
		return !strcmp(guard, "idle-samples-only") ? "offscreen-observed-only" : "offscreen-refused";
	}
	return "profile-match-only";
}

const char *xtxInspect(IOService *service, IOService *pci, bool dark, bool vga, bool runtime)
{
	// Never wait for mapper attachment. This property cannot establish DMA safety.
	service->setProperty("IOMMUParentProperty", pci->getProperty("iommu-parent") ? "present" : "absent");
	IODeviceMemory *m0 = nullptr, *m5 = nullptr;
	if (const char *issue = xtxBars(pci, m0, m5)) return issue;
	if (!m0 || !m0->getLength()) return "missing-bar0";
	service->setProperty("BAR0Bytes", m0->getLength(), 64);
	const UInt32 needed = dark ? xtxGuardWords : RP_mmMP0_SMN_C2PMSG_33 + 1;
	if (!m5 || m5->getLength() < needed * 4) return "short-or-missing-bar5";
	XtxRanges ranges{pci, m0->getPhysicalAddress(), m5->getPhysicalAddress(), vga,
	                 m0, m5, m0->getLength(), m5->getLength(), 0, 0};
	if (dark) {
		auto dev = OSDynamicCast(IOPCIDevice, pci);
		if (!dev || !xtxBoard(pci, &ranges.location)) return "xtx-bar-stale";
		ranges.command = dev->configRead32(4) & 0xffff;
		if (ranges.command == 0xffff || !ranges.current()) return "xtx-bar-stale";
	}
	auto map = m5->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly,
	                                   0, needed * 4);
	if (!map) return "bar5-map-failed";
	if (dark && !ranges.current()) { map->release(); return "board-changed"; }
	Regs regs = {(volatile UInt32 *)map->getVirtualAddress(), needed, m0, dark ? &ranges : nullptr};
	const char *status = "invalid-bar5-map";
	if (regs.base && map->getLength() >= needed * 4) {
		auto bytes = (uint8_t *)IOMalloc(RP_DISCOVERY_TMR_SIZE);
		auto res = (rp_result *)IOMalloc(sizeof(rp_result));
		status = bytes && res ? xtxRead(service, regs, bytes, *res, dark ? &ranges : nullptr, runtime) : "no-memory";
		if (res) IOFree(res, sizeof(rp_result));
		if (bytes) IOFree(bytes, RP_DISCOVERY_TMR_SIZE);
	}
	map->release();
	return status;
}
