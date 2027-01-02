// SPDX-License-Identifier: MIT
// Experimental WideLab C8 driver. The separate c8localcopy=1 argument permits
// one local GPU copy between driver-owned VRAM allocations on the exact
// observed XTX. No display, PCI bus master or graphics queue enable.
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>
#include "../../xb/aks.h"
#include "../../../shared/anx_off.h"
extern "C" {
#include "xkpi_c8.h"
void xb_xnu_init(void);
int xb_guarded_call(int (*)(void *), void *, int *);
void xkpi_thread_release(void);
}

extern "C" {
#include "../radeon_probe.h"
}

#include "../dcn32_log.h"
#include "../version_report.h"

#define LOG(fmt, ...) IOLog("AnathemaRadeonC8: " fmt "\n", ##__VA_ARGS__)

class AnathemaRadeonC8 : public IOService
{
	OSDeclareDefaultStructors(AnathemaRadeonC8);

  public:
	bool start(IOService *provider) override;
	IOService *target;
	aks_device device{};
	xkpi_c8_device copy{};
	void copyLocal();
	static void delayed(void *context, wait_result_t);
};

OSDefineMetaClassAndStructors(AnathemaRadeonC8, IOService);

namespace
{
struct XtxRanges;
struct Regs {
	volatile UInt32 *base;
	UInt32 dwords;
	IODeviceMemory *bar0mem; // not mapped as a whole; aper() maps the one window it needs
	const XtxRanges *ranges = nullptr;
	bool changed = false, unstable = false;
	UInt32 ready = ~0u;
	bool current();
	bool discoveryCurrent(uint64_t pos);
};

uint32_t rd(void *c, uint32_t reg)
{
	Regs *r = (Regs *)c;
	return reg < r->dwords ? r->base[reg] : ~0u;
}

void sleepms(void *, unsigned ms) { IOSleep(ms); }

int aper(void *c, uint64_t pos, uint8_t *buf, size_t len)
{
	Regs *r = (Regs *)c;
	if (!r->bar0mem) return -1;
	const uint64_t size = r->bar0mem->getLength();
	if (pos > size || len > size - pos) return -1;
	IOMemoryMap *m = r->bar0mem->createMappingInTask(
	    kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly, pos, len);
	if (!m) return -1;
	if (!r->discoveryCurrent(pos)) {
		m->release();
		return -1;
	}
	volatile UInt32 *p = (volatile UInt32 *)m->getVirtualAddress();
	if (!p || m->getLength() < len) {
		m->release();
		return -1;
	}
	for (size_t i = 0; i < len / 4; i++) {
		UInt32 v = p[i];
		memcpy(buf + 4 * i, &v, 4);
	}
	if (!r->discoveryCurrent(pos)) {
		m->release();
		return -1;
	}
	m->release();
	return 0;
}

#include "../xtx_probe.inc"

// Match the precise observed virtual placement before enabling MMIO decode.
// No fallback to a different board, adapter or guest layout.
bool c8Board(IOPCIDevice *card)
{
	UInt32 hi = 0;
	if (!card || !xtxBoard(card, &hi) || hi != 0x10000 || card->getBusNumber() != 1 ||
	    card->getDeviceNumber() || card->getFunctionNumber() || card->configRead32(0) != 0x744c1002 ||
	    card->configRead32(8) != 0x030000c8 || card->configRead32(0x2c) != 0x79011eae)
		return false;
	const struct {
		UInt8 tag;
		uint64_t start, size;
	} bars[] = {{0x10, 0x2000000000ULL, 1ULL << 35},
	            {0x18, 0x2800000000ULL, 1ULL << 28},
	            {0x24, 0x81000000ULL, 1ULL << 20}};
	for (const auto &bar : bars) {
		IODeviceMemory *found = nullptr;
		for (UInt32 n = 0; n < card->getDeviceMemoryCount(); ++n) {
			auto mem = card->getDeviceMemoryWithIndex(n);
			if (!mem || (mem->getTag() & 255) != bar.tag) continue;
			if (found) return false;
			found = mem;
		}
		uint64_t live = card->configRead32(bar.tag);
		if (live & 1 || (live & 6) != (bar.tag == 0x24 ? 0 : 4)) return false;
		if (bar.tag != 0x24) live |= uint64_t(card->configRead32(UInt8(bar.tag + 4))) << 32;
		if (!found || (live & ~15ULL) != bar.start || found->getPhysicalAddress() != bar.start ||
		    found->getLength() != bar.size)
			return false;
	}
	return true;
}

// The XTX reports the blank status without a blank request. Keep the full
// display refusal. For this local copy alone require an empty scanout plan,
// the same separate VGA owner twice, and unrequested HUBP and DPP clocks.
const char *c8Sample(IOService *service, Regs &regs, const XtxRanges &ranges,
                     xtx_offscreen_sample &sample, XtxDesktop &desktop, XtxRequests &requests,
                     unsigned pass)
{
	xtx_guard_regs io{xtxRegister, &regs, uint64_t(regs.dwords) * 4, xtxDcn, xtxHub};
	if (!regs.discoveryCurrent(xtxOffset(24560)) || !xtxDbPower(io)) return "profile-changed";
	const char *issue = xtxSample(regs, io, 24560, sample, desktop, true, requests);
	if (!issue) return "unrecognized-display-state";
	service->setProperty("OffscreenGuard", xtxReportGuard(service, issue, sample, requests, pass));
	if (strcmp(issue, "blank-status-only") || sample.valid) return issue;
	if (requests.hubp.enabled || requests.dpp) return "clocks-requested";
	for (unsigned n = 0; n < XTX_PIPES; n++)
		if (sample.controls.hubp[n] != (0xf000au | (n << 4)) || sample.controls.otg[n] != 0x300)
			return "display-profile-mismatch";
	const auto &v = desktop.video;
	// xtxSample checked both operations and the full VGA span before
	// returning this observation. Its refused sample has no saved memory.
	uint64_t picture = uint64_t(v.v_rowBytes) * v.v_height;
	uint64_t span = v.v_offset + (v.v_length > picture ? v.v_length : picture);
	xtx_guard_memory mem{24560ULL << 20, ranges.aperture, ranges.size0, uint64_t(v.v_baseAddr) & ~3ULL,
	                     span};
	xtx_guard_plan plan{};
	if (xtx_guard_make_plan(&sample.state, &mem, &plan) != XTX_GUARD_OK || plan.boot_fb_here ||
	    plan.lit || plan.keep_bytes || plan.training_overlap)
		return "display-memory-in-use";
	return regs.current() ? nullptr : "board-changed";
}

const char *c8Observe(AnathemaRadeonC8 *service, Regs &regs, const XtxRanges &ranges, uint8_t *bytes,
                      rp_result &res)
{
	const char *status = xtxRead(service, regs, bytes, res, nullptr, false);
	if (strcmp(status, "profile-match-only")) return status;
	if (!regs.discoveryCurrent(xtxOffset(24560)) || !res.has_harvest_table || res.count != 61)
		return "discovery-mismatch";
	unsigned dcn = 0, hub = 0, local = 0;
	auto &copy = service->copy;
	for (int i = 0; i < res.count; i++) {
		const auto &b = res.block[i];
		if (b.hw_id == 271 && (b.instance || b.num_base < 3 || b.base2 != xtxDcn || ++dcn > 1))
			return "unexpected-dcn";
		if (b.hw_id == 34 && (b.instance || !b.num_base || b.base0 != xtxHub || ++hub > 1))
			return "unexpected-mmhub";
		if (b.hw_id != LSDMA_HWID) continue;
		if (++local > 1 || b.die || b.instance || b.harvest || b.num_base != 2 || b.major != 6 ||
		    b.minor || b.revision || b.base0 != 0x11400 || b.base1 != 0x2456800)
			return "unexpected-lsdma";
		copy.ls_base[0] = b.base0;
		copy.ls_base[1] = b.base1;
	}
	if (!dcn || !hub || !local) return "missing-segment";
	xtxCopyBlock(service, res, LSDMA_HWID, "LSDMADiscovery");
	XtxDbOwner owner{};
	XtxDesktop last{};
	xtx_offscreen_sample a{}, b{};
	XtxRequests first{}, second{};
	if (PE_current_console(&owner.initial)) return "console-unknown";
	if (auto why = c8Sample(service, regs, ranges, a, owner.observed, first, 1)) return why;
	IOSleep(20);
	if (auto why = c8Sample(service, regs, ranges, b, last, second, 2)) return why;
	if (!owner.observed.same(last) || !owner.current(ranges) || !xtx_guard_same(&a.state, &b.state) ||
	    memcmp(&a.controls, &b.controls, sizeof(a.controls)) ||
	    memcmp(&first.hubp, &second.hubp, sizeof(second.hubp)))
		return "display-changed";
	// Match this board's runtime directory exactly. No SMU request or PSP boot.
	char text[96]{};
	auto result = xtxRuntime(regs, res, ranges, 24560, 0x80000000u, owner, text);
	service->setProperty("RuntimeDB", result);
	if (result != text || strcmp(text, "scpm=40000000 boot=absent issue=unknown"))
		return "runtime-mismatch";
	if (!regs.discoveryCurrent(xtxOffset(24560)) || !owner.current(ranges)) return "profile-changed";
	copy.fb_base = b.state.fb_base;
	copy.fb_top = b.state.fb_top;
	copy.fb_offset = b.state.fb_offset;
	copy.vram_mb = 24560;
	copy.lsdma = local;
	copy.idle = 2;
	service->setProperty("IdlePipeObservation", "two-stable-samples empty-plan clocks-unrequested");
	return nullptr;
}

const char *c8Inspect(AnathemaRadeonC8 *self, IOPCIDevice *pci)
{
	if (!c8Board(pci) || pci->configRead16(kIOPCIConfigCommand) != 2) return "provider-changed";
	IODeviceMemory *m0 = nullptr, *m5 = nullptr;
	if (const char *why = xtxBars(pci, m0, m5)) return why;
	if (!m0 || !m5) return "missing-bar";
	XtxRanges ranges{pci, 0x2000000000ULL, 0x81000000ULL, true, m0,
	                 m5,  1ULL << 35,      1ULL << 20,    2,    0x10000};
	if (!ranges.current()) return "board-changed";
	self->setProperty("BAR0Bytes", m0->getLength(), 64);
	const size_t length = xtxGuardWords * 4;
	auto map = m5->createMappingInTask(kernel_task, 0,
	                                   kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly, 0, length);
	if (!map) return "bar5-map-failed";
	Regs regs{(volatile UInt32 *)map->getVirtualAddress(), xtxGuardWords, m0, &ranges};
	const char *status = "invalid-mapping";
	if (regs.base && map->getLength() >= length && ranges.current()) {
		auto bytes = (uint8_t *)IOMalloc(RP_DISCOVERY_TMR_SIZE);
		auto res = (rp_result *)IOMalloc(sizeof(rp_result));
		status = bytes && res ? c8Observe(self, regs, ranges, bytes, *res) : "no-memory";
		if (res) IOFree(res, sizeof(*res));
		if (bytes) IOFree(bytes, RP_DISCOVERY_TMR_SIZE);
	}
	map->release();
	return status;
}
} // namespace

void AnathemaRadeonC8::copyLocal()
{
	auto pci = OSDynamicCast(IOPCIDevice, target);
	if (isInactive() || getProvider() != target || !c8Board(pci) || pci->isInactive() ||
	    pci->configRead16(kIOPCIConfigCommand) != 2) {
		setProperty("Result", "provider-changed");
		return;
	}
	IODeviceMemory *m0 = nullptr, *m5 = nullptr;
	if (xtxBars(pci, m0, m5) || !m0 || !m5) {
		setProperty("Result", "bar-changed");
		return;
	}
	constexpr size_t length = XTX_RUNTIME_DB_DATA_OFFSET + 4;
	auto runtime =
	    m0->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly,
	                            uint64_t(copy.vram_mb - 1) << 20, length);
	if (!runtime || runtime->getLength() < length || !runtime->getVirtualAddress() ||
	    (runtime->getVirtualAddress() & 3) || !c8Board(pci) ||
	    pci->configRead16(kIOPCIConfigCommand) != 2) {
		if (runtime) runtime->release();
		setProperty("Result", "runtime-unavailable");
		return;
	}
	device.pci = pci;
	device.workLoop = IOWorkLoop::workLoop();
	device.maps = OSArray::withCapacity(4);
	if (!device.maps || !device.workLoop) {
		runtime->release();
		OSSafeReleaseNULL(device.maps);
		OSSafeReleaseNULL(device.workLoop);
		setProperty("Result", "alloc-failed");
		return;
	}
	// One bound guest lifetime. Keep both the provider and kernel-owned
	// attachment alive even if the copy times out. No dynamic detach.
	retain();
	pci->retain();
	copy.xb = &device;
	copy.runtime = (const volatile unsigned *)runtime->getVirtualAddress();
	int aborted = 0;
	xb_xnu_init();
	int rc = xb_guarded_call(xkpi_c8_start, &copy, &aborted);
	copy.runtime = nullptr;
	runtime->release();
	if (!aborted) xkpi_thread_release();
	setProperty("PCIAttached", (uint64_t)copy.attached, 32);
	if (!aborted && !rc) rc = copy.attached ? copy.operation : -1;
	const char *stage = aborted ? "aborted" : (copy.stage ? copy.stage : "no-stage");
	const UInt16 command = pci->configRead16(kIOPCIConfigCommand);
	setProperty("Result", !aborted && !rc && command == 2 && copy.copied == 4096 && copy.attempts == 1
	                          ? "lsdma-vram-verified"
	                          : "copy-failed");
	setProperty("CopyStage", stage);
	setProperty("ReturnCode", (uint64_t)(uint32_t)rc, 32);
	char line[208];
	snprintf(line, sizeof(line),
	         "opt=%u found=%u src=%llx dst=%llx seed=%08x primed=%u issued=%u pre=%x post=%x cmd=%x "
	         "bad=%x bytes=%u pci=%x",
	         copy.local_opt, copy.lsdma, copy.ls_src, copy.ls_dst, copy.seed, copy.primed, copy.attempts,
	         copy.before, copy.after, copy.command, copy.bad, copy.copied, command);
	setProperty("LSDMACopy", line);
	LOG("%s rc=%d %s", stage, rc, line);
}

void AnathemaRadeonC8::delayed(void *context, wait_result_t)
{
	auto self = static_cast<AnathemaRadeonC8 *>(context);
	auto pci = OSDynamicCast(IOPCIDevice, self->target);
	unsigned elapsed = 0;
	while (elapsed < 4000 && !self->isInactive() && pci && !pci->isInactive()) {
		IOSleep(40);
		elapsed += 40;
		XtxDesktop vga{};
		const char *why = xtxBootOwner(0x80000000ULL, 1, vga, true);
		if (!why || strcmp(why, "vga-absent")) break;
	}
	self->setProperty("VGAWaitMs", (uint64_t)elapsed, 32);
	const char *issue = "provider-changed";
	if (!self->isInactive() && pci && !pci->isInactive() && self->getProvider() == pci)
		issue = c8Inspect(self, pci);
	if (issue) {
		self->setProperty("Result", issue);
		LOG("%s", issue);
	} else
		self->copyLocal();
	self->target->release();
	self->release();
}

bool AnathemaRadeonC8::start(IOService *provider)
{
	char arg[16] = "", mode[32] = "";
	if (anxOff("radeon") || (aks_boot_arg("radeon", mode, sizeof(mode)) > 0 && !strcmp(mode, "off"))) {
		LOG("C8 disabled before PCI access");
		return false;
	}
	UInt32 local = 0;
	if (aks_boot_arg("radeonprobe", arg, sizeof(arg)) <= 0 || strncmp(arg, "xtx-wide-c8", sizeof(arg)) ||
	    !PE_parse_boot_argn("c8localcopy", &local, sizeof(local)) || local != 1)
		return false;
	auto card = OSDynamicCast(IOPCIDevice, provider);
	if (!c8Board(card)) return false;
	const UInt16 command = card->configRead16(kIOPCIConfigCommand);
	if ((command & ~2U) || !IOService::start(provider)) return false;
	if (!command) card->IOPCIDevice::setMemoryEnable(true);
	if (card->configRead16(kIOPCIConfigCommand) != 2) {
		IOService::stop(provider);
		return false;
	}
	setProperty("ProbeMode", "wide-c8-native");
	setProperty("PCICommandBefore", (uint64_t)command, 32);
	setProperty("Result", "waiting-for-vga");
	target = provider;
	target->retain();
	retain();
	copy.local_opt = 1;
	thread_t thread;
	if (kernel_thread_start(delayed, this, &thread) == KERN_SUCCESS)
		thread_deallocate(thread);
	else {
		target->release();
		release();
		setProperty("Result", "thread-failed");
	}
	registerService();
	return true;
}
