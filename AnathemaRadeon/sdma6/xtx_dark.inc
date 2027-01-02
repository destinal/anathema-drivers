// SPDX-License-Identifier: MIT
// Read-only P0 diagnostic. Never a substitute for checking the live driver
// binding and reset epoch on both sides of any later hardware operation.
#include "xtx_offscreen.h"

constexpr UInt32 xtxHub = 0x1a000, xtxDcn = 0x34c0;
constexpr UInt32 xtxGuardWords = xtxHub + XTX_FB_TOP + 1;

// Check addresses without probing BAR sizes or enabling memory decoding.
// The observed board has a 64-bit BAR0 and a 32-bit register BAR5.
constexpr UInt32 xtxVgaId = 0x11111234; // QEMU standard VGA, 32-bit BAR0
bool xtxPciRange(IOService *provider, UInt32 identity, unsigned offset, uint64_t expected,
                 UInt32 expectedCommand = ~0u, UInt32 *observed = nullptr)
{
	auto pci = OSDynamicCast(IOPCIDevice, provider);
	if (!pci || !expected || pci->configRead32(0) != identity) return false;
	if (identity == 0x744c1002 &&
	    (pci->configRead32(8) != 0x030000c8 || pci->configRead32(0x2c) != 0x79011eae))
		return false;
	UInt32 command = pci->configRead32(4);
	if ((command & 0xffff) == 0xffff || !(command & 2) ||
	    (identity == 0x744c1002 && (command & 0xffff) != expectedCommand))
		return false;
	UInt32 low = pci->configRead32(offset);
	if (observed) *observed = command & 0xffff;
	if (identity == xtxVgaId) {
		return offset == 0x10 && low == (expected | 8u) && !(expected & 15u) &&
		       pci->configRead32(offset) == low && pci->configRead32(0) == identity &&
		       pci->configRead32(4) == command;
	}
	if ((low & 7u) != (offset == 0x10 ? 4u : 0u)) return false;
	UInt32 high = offset == 0x10 ? pci->configRead32(offset + 4) : 0;
	if (high == ~0u || (uint64_t(high) << 32 | (low & ~15u)) != expected) return false;
	return pci->configRead32(offset) == low &&
	       (offset != 0x10 || pci->configRead32(offset + 4) == high) && pci->configRead32(0) == identity;
}

const char *xtxBars(IOService *pci, IODeviceMemory *&m0, IODeviceMemory *&m5)
{
	const UInt32 count = pci->getDeviceMemoryCount();
	for (UInt32 i = 0; i < count; ++i) {
		auto m = pci->getDeviceMemoryWithIndex(i);
		if (!m) continue;
		switch (m->getTag() & 0xff) {
		case 0x10:
			if (m0) return "duplicate-bar0";
			m0 = m;
			break;
		case 0x24:
			if (m5) return "duplicate-bar5";
			m5 = m;
			break;
		}
	}
	return pci->getDeviceMemoryCount() == count ? nullptr : "board-changed";
}

struct XtxRanges {
	IOService *pci;
	uint64_t aperture, registers;
	bool vga;
	IODeviceMemory *bar0, *bar5;
	uint64_t size0, size5;
	UInt32 command, location;

	// A descriptor can be replaced while mapping, even at the same
	// address. Match both descriptors and bracket the PCI range checks
	// with the original command word. The upper half is PCI status.
	bool current() const
	{
		auto dev = OSDynamicCast(IOPCIDevice, pci);
		UInt32 where;
		if (!dev || !xtxBoard(pci, &where) || where != location ||
		    (dev->configRead32(4) & 0xffff) != command)
			return false;
		IODeviceMemory *m0 = nullptr, *m5 = nullptr;
		return !xtxBars(pci, m0, m5) && m0 && m5 && m0 == bar0 && m5 == bar5 &&
		       m0->getPhysicalAddress() == aperture && m0->getLength() == size0 &&
		       m5->getPhysicalAddress() == registers && m5->getLength() == size5 &&
		       xtxPciRange(pci, 0x744c1002, 0x10, aperture, command) &&
		       xtxPciRange(pci, 0x744c1002, 0x24, registers, command) &&
		       (dev->configRead32(4) & 0xffff) == command;
	}
};

int xtxRegister(void *ctx, uint32_t word, uint32_t *out)
{
	if (word >= static_cast<Regs *>(ctx)->dwords) return 0;
	*out = rd(ctx, word);
	return 1;
}

// Check containment, not just non-overlap with the discrete card.
// This is evidence for the boot framebuffer, not ownership after handoff.
bool xtxSameVideo(const PE_Video &a, const PE_Video &b)
{
	return a.v_baseAddr == b.v_baseAddr && a.v_length == b.v_length && a.v_offset == b.v_offset &&
	       a.v_width == b.v_width && a.v_height == b.v_height && a.v_depth == b.v_depth &&
	       a.v_rowBytes == b.v_rowBytes;
}

struct XtxDesktop {
	uint64_t base, bytes, entry;
	UInt32 command;
	PE_Video video;

	bool same(const XtxDesktop &other) const
	{
		return entry && entry == other.entry && command == other.command && base == other.base &&
		       bytes == other.bytes && xtxSameVideo(video, other.video);
	}
};

const char *xtxBootOwner(uint64_t phys, uint64_t span, XtxDesktop &desktop, bool vga)
{
	auto matching = IOService::serviceMatching("IOPCIDevice");
	if (!matching) return "registry-unavailable";
	auto it = IOService::getMatchingServices(matching);
	matching->release();
	if (!it) return "registry-unavailable";
	unsigned devices = 0, bars = 0;
	bool live = false;
	while (auto object = it->getNextObject()) {
		auto gpu = OSDynamicCast(IOService, object);
		if (!gpu) continue;
		auto matches = [gpu](const char *key, UInt32 expected) {
			auto data = OSDynamicCast(OSData, gpu->getProperty(key));
			UInt32 value;
			if (!data || data->getLength() != sizeof(value)) return false;
			memcpy(&value, data->getBytesNoCopy(), sizeof(value));
			return value == expected;
		};
		const UInt32 id = vga ? xtxVgaId : 0x13c01002;
		if (!matches("vendor-id", id & 0xffff) || !matches("device-id", id >> 16) ||
		    !matches("class-code", 0x030000))
			continue;
		++devices;
		for (UInt32 i = 0; i < gpu->getDeviceMemoryCount(); ++i) {
			auto m = gpu->getDeviceMemoryWithIndex(i);
			if (!m || (m->getTag() & 0xff) != 0x10) continue;
			++bars;
			desktop.base = m->getPhysicalAddress();
			desktop.bytes = m->getLength();
			desktop.entry = gpu->getRegistryEntryID();
			live = desktop.entry && xtxPciRange(gpu, id, 0x10, desktop.base, ~0u, &desktop.command);
			// Match the observed WideLab BAR, not arbitrary emulated video.
			if (vga && (desktop.base != 0x80000000ULL || desktop.bytes != (16ULL << 20))) live = false;
		}
	}
	bool valid = it->isValid();
	it->release();
	uint64_t end;
	if (!valid) return "registry-changed";
	if (!devices) return vga ? "vga-absent" : "apu-absent";
	if (devices != 1 || bars != 1 || !desktop.base || !desktop.bytes)
		return vga ? "vga-ambiguous" : "apu-ambiguous";
	if (!live) return vga ? "vga-bar-stale" : "apu-bar-stale";
	if (!span || xtx_guard_within(desktop.base, desktop.bytes, phys, span, &end) != 1)
		return vga ? "picture-outside-vga" : "picture-outside-apu";
	return nullptr;
}

// Restrict dependent reads to the observed four-pipe DCN 3.2.0 profile.
// A matching status word is a filter, not a guarantee against a later power
// transition. In particular, don't assign a polarity to desired-state bit 28.
// Only the isolated C8 guest can select the measured post-PMFW reset
// state. A mixed or changing power profile is never admitted.
static bool xtxPostPm(const xtx_guard_regs &io)
{
#if ANATHEMA_SDMA6
	return io.read == xtxRegister && io.context && static_cast<Regs *>(io.context)->postPm;
#else
	(void)io;
	return false;
#endif
}
bool xtxDcnProfile(const xtx_guard_regs &io)
{
	uint32_t v;
	const bool post = xtxPostPm(io);
	if (!io.read || io.dcn_base != xtxDcn || !xtx_guard_read1(&io, xtxDcn, XTX_PIPE_DIS, &v) ||
	    (v & 0x100f) || (post && v != 0x10000) || !xtx_guard_read1(&io, xtxDcn, XTX_IP_REQUEST, &v) ||
	    v != (post ? 0u : 1u))
		return false;
	for (unsigned n = 0; n < XTX_PIPES; ++n)
		if (!xtx_guard_read1(&io, xtxDcn, XTX_DOMAIN_PG_CONFIG + n * XTX_DOMAIN_STRIDE, &v) ||
		    v != (post ? 1u : 0u))
			return false;
	xtx_power_sample power{};
	if (!xtx_power_observe(&io, &power)) return false;
	for (auto status : power.raw)
		if (status != 0x10000000) return false;
	return true;
}

struct XtxRequests {
	xtx_clock_sample hubp;
	unsigned dpp;
};

// Capture clock observations only to explain a blank-status-only refusal.
// The DPP control bit is distinct from the DPPCLK divider enable. Neither
// the requested clocks nor reported clock activity prove blanking.
const char *xtxCheckedDisplay(const xtx_guard_regs &io, const xtx_guard_memory &mem,
                              xtx_offscreen_sample &sample, XtxRequests &requests)
{
	sample.valid = 0;
	requests = {};
	if (!xtxDcnProfile(io)) return "dcn-power-unconfirmed";
	const char *issue = xtx_offscreen_issue(&sample, &io, &mem);
	if (!xtxDcnProfile(io)) {
		sample.valid = 0;
		return "dcn-power-changed";
	}
	if (xtxPostPm(io)) {
		if (issue) return issue;
		for (unsigned n = 0; n < XTX_PIPES; n++)
			if (sample.controls.hubp[n] != 0xf100bu || sample.controls.otg[n] != 0x100)
				return "post-pm-controls";
	} else if (!issue || strcmp(issue, "blank-status-only"))
		return issue;
	XtxRequests r{};
	if (!xtx_clock_observe(&io, &r.hubp)) return "clock-unreadable";
	for (unsigned n = 0; n < XTX_PIPES; ++n) {
		uint32_t v;
		if (!xtx_guard_read1(&io, xtxDcn, XTX_DPP_CONTROL + n * XTX_DPP_STRIDE, &v) || v == UINT32_MAX)
			return "clock-unreadable";
		if (v & XTX_DPP_CLOCK_ENABLE) r.dpp |= 1u << n;
	}
	if (!xtxDcnProfile(io)) return "dcn-power-changed";
	// Only pair clock masks with the original refusal if its raw controls
	// still agree. Equal endpoints cannot rule out an intervening change.
	for (unsigned n = 0; n < XTX_PIPES; ++n) {
		uint32_t h, t;
		if (!xtx_guard_read1(&io, xtxDcn, XTX_HUBP_CNTL + n * XTX_HUBP_STRIDE, &h) || h == UINT32_MAX)
			return "display-unreadable";
		if (h != sample.controls.hubp[n]) return "display-changed";
		if (!xtx_guard_read1(&io, xtxDcn, XTX_OTG_CONTROL + n * XTX_OTG_STRIDE, &t) || t == UINT32_MAX)
			return "display-unreadable";
		if (t != sample.controls.otg[n]) return "display-changed";
	}
	if (!xtxDcnProfile(io)) return "dcn-power-changed";
	requests = r;
	return issue;
}

const char *xtxSample(Regs &regs, const xtx_guard_regs &io, uint32_t mb, xtx_offscreen_sample &s,
                      XtxDesktop &desktop, bool vga, XtxRequests &requests)
{
	PE_Video &v = desktop.video;
	uint64_t picture, bytes;
	if (PE_current_console(&v) || !v.v_rowBytes || !v.v_height ||
	    __builtin_mul_overflow(v.v_rowBytes, v.v_height, &picture) ||
	    __builtin_add_overflow(v.v_offset, v.v_length > picture ? v.v_length : picture, &bytes))
		return "console-unknown";
	// The low bits are console flags. Refuse a kernel virtual address.
	uint64_t phys = uint64_t(v.v_baseAddr) & ~uint64_t(3);
	if (!phys || phys >= 0xffff800000000000ULL) return "console-unknown";
	xtx_guard_memory mem{uint64_t(mb) << 20, regs.bar0mem->getPhysicalAddress(),
	                     regs.bar0mem->getLength(), phys, bytes};
	uint64_t end;
	if (const char *issue = xtxBootOwner(phys, bytes, desktop, vga)) return issue;
	if (xtx_guard_within(mem.bar0, mem.bar0_bytes, desktop.base, desktop.bytes, &end) != 0)
		return "bars-overlap";
	// PCI identity can remain stable across a change in firmware status
	// or memory size. Bracket display reads even on a first-pass refusal.
	if (!regs.discoveryCurrent(xtxOffset(mb))) return regs.changed ? "board-changed" : "status-changed";
	const char *issue = xtxCheckedDisplay(io, mem, s, requests);
	// A refusal can still publish pipe and clock details. Recheck the
	// console and its PCI provider before publishing either observation.
	if (issue && strcmp(issue, "blank-status-only")) return issue;
	XtxDesktop after{};
	bool matched = !PE_current_console(&after.video) && xtxSameVideo(v, after.video) &&
	               !xtxBootOwner(phys, bytes, after, vga) && desktop.same(after);
	if (matched && regs.discoveryCurrent(xtxOffset(mb))) {
		if (issue) s.memory = mem; // retain the observation while s.valid remains false
		return issue;
	}
	s.valid = 0;
	requests = {};
	if (!regs.current()) return "board-changed";
	return matched ? "status-changed" : "console-changed";
}

// Publish only a complete control set from the sample that refused blanking.
// No additional reads here. Clock masks describe observations, not permission.
const char *xtxReportGuard(IOService *service, const char *issue, const xtx_offscreen_sample &sample,
                           const XtxRequests &requests, unsigned pass, xtx_pipe_controls &refusal)
{
	if (!strcmp(issue, "blank-status-only") || !strcmp(issue, "idle-samples-only")) {
		const auto &c = sample.controls;
		refusal = c;
		char text[128];
		snprintf(text, sizeof(text), "sample=%u hubp=%08x,%08x,%08x,%08x otg=%08x,%08x,%08x,%08x", pass,
		         c.hubp[0], c.hubp[1], c.hubp[2], c.hubp[3], c.otg[0], c.otg[1], c.otg[2], c.otg[3]);
		service->setProperty("BlankingSnapshot", text);
		const auto &h = requests.hubp;
		snprintf(text, sizeof(text),
		         "sample=%u hubp_en=%x dpp_en=%x disp_r=%x dpp_g=%x dcf_r=%x dcf_g=%x", pass, h.enabled,
		         requests.dpp, h.disp_r, h.dpp_g, h.dcf_r, h.dcf_g);
		service->setProperty("DisplayClocks", text);
	}
	return issue;
}

const char *xtxDark(IOService *service, Regs &regs, const rp_result &res, uint32_t mb, uint32_t msg,
                    const XtxRanges &ranges, XtxDesktop &first, xtx_pipe_controls &refusal,
                    xtx_guard_state *observed = nullptr, unsigned *idle = nullptr)
{
	// Require independently observed segment bases before the first display read.
	unsigned dcn = 0, hub = 0;
	for (int i = 0; i < res.count; ++i) {
		const auto &b = res.block[i];
		if (b.hw_id == 271 && (b.instance || b.num_base < 3 || b.base2 != xtxDcn || ++dcn > 1))
			return "unexpected-dcn";
		if (b.hw_id == 34 && (b.instance || !b.num_base || b.base0 != xtxHub || ++hub > 1))
			return "unexpected-mmhub";
	}
	if (!dcn || !hub || regs.dwords < xtxGuardWords) return "missing-segment";
	// Discovery v3 records exclusions separately. An absent table leaves
	// the per-block harvest flags clear even when availability is unknown.
	if (!res.has_harvest_table) return "missing-harvest";
	xtx_guard_regs io{xtxRegister, &regs, uint64_t(regs.dwords) * 4, xtxDcn, xtxHub};
	xtx_offscreen_sample a{}, b{};
	XtxDesktop last{};
	XtxRequests requests{};
	if (!regs.current()) return "board-changed";
	if (idle) *idle = 0;
	const char *firstIssue = xtxSample(regs, io, mb, a, first, ranges.vga, requests);
	if (firstIssue && (!idle || strcmp(firstIssue, "blank-status-only")))
		return xtxReportGuard(service, firstIssue, a, requests, 1, refusal);
	XtxRequests prior = requests;
	IOSleep(20);
	if (!regs.current()) return "board-changed";
	if (rd(&regs, RP_mmRCC_CONFIG_MEMSIZE) != mb || rd(&regs, RP_mmMP0_SMN_C2PMSG_33) != msg)
		return "status-changed";
	const char *issue = xtxSample(regs, io, mb, b, last, ranges.vga, requests);
	if (issue && strcmp(issue, "blank-status-only")) return issue;
	if (!first.same(last)) return "changed";
	if (firstIssue) {
		if (!issue || !regs.discoveryCurrent(xtxOffset(mb)) || !xtxSameVideo(first.video, last.video) ||
		    !xtx_guard_same(&a.state, &b.state) || a.valid || b.valid ||
		    memcmp(&a.controls, &b.controls, sizeof(a.controls)) ||
		    memcmp(&prior.hubp, &requests.hubp, sizeof(requests.hubp)) || prior.dpp != requests.dpp)
			return "idle-evidence-changed";
		if (!xtx_offscreen_empty_plan(&a.state, &a.memory) ||
		    !xtx_offscreen_empty_plan(&b.state, &b.memory))
			return "display-memory-in-use";
		if (prior.hubp.enabled || prior.dpp) return "idle-clocks-requested";
		// This is evidence for reserving memory only. Retain the refusal.
		*idle = 2;
		service->setProperty("IdlePipeObservation", "two-stable-samples empty-plan clocks-unrequested");
	}
	if (observed) *observed = b.state;
	if (issue) return xtxReportGuard(service, issue, b, requests, 2, refusal);
	if (rd(&regs, RP_mmRCC_CONFIG_MEMSIZE) != mb || rd(&regs, RP_mmMP0_SMN_C2PMSG_33) != msg ||
	    !xtx_offscreen_stable(&a, &b))
		return "changed";
	if (!regs.current()) return "board-changed";
	if (xtxPostPm(io) && idle) {
		if (!xtxSameVideo(first.video, last.video) || prior.dpp || requests.dpp ||
		    memcmp(&prior.hubp, &requests.hubp, sizeof(requests.hubp)) || prior.hubp.enabled ||
		    !xtxDcnProfile(io) || !regs.discoveryCurrent(xtxOffset(mb)))
			return "post-pm-changed";
		*idle = 2;
		service->setProperty("IdlePipeObservation",
		                     "two-stable-samples blank-requested empty-plan clocks-unrequested");
		return xtxReportGuard(service, "idle-samples-only", b, requests, 2, refusal);
	}
	return "idle-samples-only";
}
