// SPDX-License-Identifier: MIT
// Dedicated Navi 31 guest attachment. One transaction, no display clients.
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
#include "../xb/aks.h"
#include "../../shared/anx_off.h"
extern "C" {
#include "../sdma6/xkpi_c8.h"
void xb_xnu_init(void);
int xb_guarded_call(int (*)(void *), void *, int *);
void xkpi_thread_release(void);
}

extern "C" {
#include "radeon_probe.h"
}

#include "dcn32_log.h"
#include "version_report.h"

#define LOG(fmt, ...) IOLog("AnathemaRadeonC8: " fmt "\n", ##__VA_ARGS__)

class AnathemaRadeonC8 : public IOService
{
	OSDeclareDefaultStructors(AnathemaRadeonC8);

  public:
	bool start(IOService *provider) override;
	IOService *target;
	aks_device device{};
	xkpi_c8_device sdma{};
	bool finished = false;
	void prepareSDMA();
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
	bool changed = false, unstable = false, warm = false, postPm = false;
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

#define ANATHEMA_SDMA6 1
#include "../sdma6/xtx_probe.inc"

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
} // namespace

void AnathemaRadeonC8::prepareSDMA()
{
	auto pci = OSDynamicCast(IOPCIDevice, target);
	if (!pci || isInactive() || pci->isInactive() || getProvider() != pci || !c8Board(pci) ||
	    pci->configRead16(kIOPCIConfigCommand) != 2 ||
	    !xtxPciRange(pci, 0x744c1002, 0x10, 0x2000000000ULL, 2) ||
	    !xtxPciRange(pci, 0x744c1002, 0x24, 0x81000000ULL, 2))
		return;
	device.pci = pci;
	device.workLoop = IOWorkLoop::workLoop();
	device.maps = OSArray::withCapacity(4);
	if (!device.maps || !device.workLoop) {
		OSSafeReleaseNULL(device.maps);
		OSSafeReleaseNULL(device.workLoop);
		setProperty("NativeSDMA", "alloc-failed");
		return;
	}
	// Lifetime matches the attached hardware. There is no dynamic removal on WideLab.
	retain();
	device.pci->retain();
	sdma.xb = &device;
	int aborted = 0;
	xb_xnu_init();
	LOG("C8 driver attaching on %02x:%02x.%x", pci->getBusNumber(), pci->getDeviceNumber(),
	    pci->getFunctionNumber());
	IOMemoryMap *runtime = nullptr;
	IODeviceMemory *m0 = nullptr, *m5 = nullptr;
	constexpr size_t length = XTX_RUNTIME_DB_DATA_OFFSET + 4;
	if (sdma.idle == 2 && sdma.runtime_seen && sdma.vram_mb == 24560 && !xtxBars(pci, m0, m5) && m0 &&
	    m5 && m0->getLength() == (32ULL << 30) && m0->getPhysicalAddress() == 0x2000000000ULL &&
	    m5->getPhysicalAddress() == 0x81000000ULL) {
		runtime =
		    m0->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly,
		                            (uint64_t(sdma.vram_mb - 1) << 20), length);
		if (runtime && runtime->getLength() >= length && !(runtime->getVirtualAddress() & 3))
			sdma.runtime = (const volatile unsigned *)runtime->getVirtualAddress();
	}
	UInt32 localCopy = 0;
	sdma.local_opt = PE_parse_boot_argn("c8localcopy", &localCopy, sizeof(localCopy)) && localCopy == 1;
	UInt32 tableCopy = 0;
	sdma.table_opt = sdma.local_opt && PE_parse_boot_argn("c8gartcopy", &tableCopy, sizeof(tableCopy)) &&
	                 tableCopy == 1;
	UInt32 root = 0;
	sdma.root_opt = sdma.table_opt && PE_parse_boot_argn("c8gartroot", &root, sizeof(root)) && root == 1;
	UInt32 tlb = 0;
	sdma.tlb_opt = sdma.root_opt && PE_parse_boot_argn("c8tlb", &tlb, sizeof(tlb)) && tlb == 1;
	UInt32 vm = 0;
	sdma.vm_opt = sdma.tlb_opt && PE_parse_boot_argn("c8vm", &vm, sizeof(vm)) && vm == 1;
	UInt32 fw = 0;
	sdma.fw_local = sdma.vm_opt && PE_parse_boot_argn("c8vramfw", &fw, sizeof(fw)) && fw == 1;
	UInt32 km = 0;
	sdma.km_opt = sdma.fw_local && PE_parse_boot_argn("c8km", &km, sizeof(km)) && km == 1;
	UInt32 boot = 0;
	sdma.signed_opt = sdma.km_opt && PE_parse_boot_argn("c8psp", &boot, sizeof(boot)) && boot == 1;
	UInt32 toc = 0;
	sdma.toc_opt = sdma.signed_opt && PE_parse_boot_argn("c8toc", &toc, sizeof(toc)) && toc == 1;
	UInt32 pm = 0;
	sdma.pm_opt = sdma.toc_opt && PE_parse_boot_argn("c8pmfw", &pm, sizeof(pm)) && pm == 1;
	UInt32 region = 0;
	sdma.region_opt =
	    sdma.pm_opt && PE_parse_boot_argn("c8sdmafw", &region, sizeof(region)) && region == 1;
	UInt32 gc = 0;
	sdma.gc_opt = sdma.region_opt && PE_parse_boot_argn("c8gc", &gc, sizeof(gc)) && gc == 1;
	UInt32 boardOpt = 0;
	sdma.board_opt =
	    sdma.gc_opt && PE_parse_boot_argn("c8combo", &boardOpt, sizeof(boardOpt)) && boardOpt == 1;
	UInt32 powerOpt = 0;
	sdma.power_opt =
	    sdma.board_opt && PE_parse_boot_argn("c8power", &powerOpt, sizeof(powerOpt)) && powerOpt == 1;
	UInt32 rings = 0;
	sdma.ring_opt = sdma.power_opt && PE_parse_boot_argn("c8rings", &rings, sizeof(rings)) && rings == 1;
	UInt32 surface = 0;
	sdma.surface_opt =
	    sdma.ring_opt && PE_parse_boot_argn("c8surface", &surface, sizeof(surface)) && surface == 1;
	int rc = xb_guarded_call(xkpi_c8_start, &sdma, &aborted);
	if (!sdma.mp_pending) {
		sdma.runtime = nullptr;
		if (runtime) runtime->release();
	}
	if (!aborted) xkpi_thread_release();
	finished = !aborted && !rc && c8Board(pci) && pci->configRead16(kIOPCIConfigCommand) == 2;
	char line[208];
	snprintf(line, sizeof(line),
	         "%s rc=%d files=%u mask=%x fw=%x feature=%x bytes=%u image=%u copy_dw=%u pte_schedulers=%u "
	         "rings=%u",
	         aborted ? "aborted" : (sdma.stage ? sdma.stage : "no-stage"), rc, sdma.files, sdma.callbacks,
	         sdma.version, sdma.feature, sdma.bytes, sdma.image_bytes, sdma.copy_dw, sdma.scheds,
	         sdma.rings);
	setProperty("NativeSDMA", line);
	LOG("C8 native %s", line);
	snprintf(line, sizeof(line),
	         "mask=%x sizes=%u,%u wb=%u db=%x,%x gtt=%llx wbaddr=%llx addr=%llx,%llx hw=%x", sdma.backing,
	         sdma.ring_bytes[0], sdma.ring_bytes[1], sdma.wb_slots, sdma.db[0], sdma.db[1], sdma.gtt_base,
	         sdma.wb_addr, sdma.ring_addr[0], sdma.ring_addr[1], sdma.hw_mask);
	setProperty("SDMABacking", line);
	LOG("C8 backing %s", line);
	if (sdma.backing == 3) {
		snprintf(line, sizeof(line), "sdma0=%u sdma1=%u gfxhub=0", sdma.ring_hub[0], sdma.ring_hub[1]);
		setProperty("SDMARingHubs", line);
		LOG("C8 queue hubs %s", line);
	}
	snprintf(line, sizeof(line),
	         "sos=%u ta=%u parts=%u smu=%x sections=%u bytes=%u ptes=%u copy_dw=%u cmd=%x",
	         sdma.sos_bytes, sdma.ta_bytes, sdma.psp_parts, sdma.smu_version, sdma.payloads, sdma.staged,
	         sdma.ptes, sdma.emitted, pci->configRead16(kIOPCIConfigCommand));
	setProperty("SDMAStaging", line);
	LOG("C8 staging %s", line);
	snprintf(line, sizeof(line),
	         "idle=%u reservations=%u table=%llx reads=%u err=%u scpm=%x train=%x sw=%u vram=%u gtt=%u",
	         sdma.idle, sdma.vram_ranges, sdma.table_addr, sdma.reads, sdma.db_error, sdma.scpm,
	         sdma.training, sdma.psp_sw, sdma.vram_bos, sdma.gtt_bos);
	setProperty("NativePSP", line);
	LOG("C8 PSP %s", line);
	if (sdma.fw_local) {
		snprintf(line, sizeof(line),
		         "bos=%u pages=%u payload=%llx primary=%llx fence=%llx cmd=%llx pci=%x", sdma.fw_objects,
		         sdma.fw_checks, sdma.fw_addr[0], sdma.fw_addr[1], sdma.fw_addr[2], sdma.fw_addr[3],
		         pci->configRead16(kIOPCIConfigCommand));
		setProperty("LocalFirmware", line);
		LOG("C8 LocalFW %s", line);
	}
	if (sdma.km_opt) {
		snprintf(line, sizeof(line),
		         "bases=%u ring=%llx cleared=%u parts=%u ready=%u boot=%x addr=%x version=%x counter=%x "
		         "pci=%x",
		         sdma.mp_bases, sdma.fw_addr[4], sdma.km_clear, sdma.mp_parts, sdma.mp_ready,
		         sdma.mp_before, sdma.mp_addr, sdma.mp_ver, sdma.mp_tick,
		         pci->configRead16(kIOPCIConfigCommand));
		setProperty("PSPQueue", line);
		LOG("C8 MP0 %s", line);
	}
	if (sdma.signed_opt) {
		char state[320];
		snprintf(state, sizeof(state),
		         "attempts=%u done=%u status=%x page=%x ticks=%x,%x version=%x ring=%x created=%u "
		         "matched=%u stop=%x stopped=%u pending=%u pci=%x",
		         sdma.mp_steps, sdma.mp_done, sdma.mp_status, sdma.mp_page, sdma.sos_a, sdma.sos_b,
		         sdma.sos_version, sdma.km_status, sdma.km_created, sdma.km_match, sdma.km_stop,
		         sdma.km_stopped, sdma.mp_pending, pci->configRead16(kIOPCIConfigCommand));
		setProperty("PSPStartup", state);
		LOG("C8 Signed %s", state);
		snprintf(state, sizeof(state), "warm=%u live=%u", sdma.warm, sdma.live);
		setProperty("PSPEntry", state);
		LOG("C8 Entry %s", state);
		if (sdma.toc_opt) {
			snprintf(state, sizeof(state),
			         "submitted=%u wp=%u sequence=%u fence=%u status=%x bytes=%u base=%llx frame=%u "
			         "pinned=%u pci=%x",
			         sdma.toc_issued, sdma.toc_wp, sdma.toc_seq, sdma.toc_fence, sdma.toc_status,
			         sdma.toc_size, sdma.toc_addr, sdma.toc_frame, sdma.toc_pinned,
			         pci->configRead16(kIOPCIConfigCommand));
			setProperty("PSPTable", state);
			LOG("C8 TOC %s", state);
		}
		if (sdma.pm_opt) {
			snprintf(state, sizeof(state),
			         "initial=%u before=%x after=%x load=%u wp=%u fence=%u status=%x frame=%u ask=%u "
			         "if=%x version=%x msg=%x arg=%x resp=%x ok=%u pci=%x",
			         sdma.pm_initial, sdma.pm_before, sdma.pm_after, sdma.pm_load, sdma.pm_wp,
			         sdma.pm_fence, sdma.pm_status, sdma.pm_frame, sdma.pm_asked, sdma.pm_if, sdma.pm_ver,
			         sdma.pm_msg, sdma.pm_arg, sdma.pm_resp, sdma.pm_ok,
			         pci->configRead16(kIOPCIConfigCommand));
			setProperty("PowerFirmware", state);
			LOG("C8 PMFW %s", state);
		}
		if (sdma.region_opt) {
			snprintf(state, sizeof(state),
			         "setup=%u active=%u exit=%u pending=%u issued=%u done=%u status=%x,%x,%x,%x "
			         "fence=%u wp=%u frames=%x mask=%x meta=%u loc=%llx,%llx pci=%x",
			         sdma.region_enter, sdma.region_open, sdma.region_exit, sdma.region_pending,
			         sdma.region_count, sdma.region_done, sdma.region_status[0], sdma.region_status[1],
			         sdma.region_status[2], sdma.region_status[3], sdma.region_fence, sdma.region_wp,
			         sdma.region_frames, sdma.region_mask, sdma.region_meta, sdma.ip_return[0],
			         sdma.ip_return[1], pci->configRead16(kIOPCIConfigCommand));
			setProperty("SDMAFirmware", state);
			LOG("C8 Region %s", state);
		}
		if (sdma.gc_opt) {
			snprintf(state, sizeof(state),
			         "found=%u local=%llx bytes=%u count=%u sent=%u done=%u fence=%u wp=%u id=%u tag=%u "
			         "status=%x before=%x after=%x cp=%x boot=%u wait=%u pending=%u pci=%x",
			         sdma.gc_found, sdma.gc_addr, sdma.gc_bytes, sdma.gc_items, sdma.gc_sent,
			         sdma.gc_done, sdma.gc_fence, sdma.gc_wp, sdma.gc_type, sdma.gc_tag, sdma.gc_status,
			         sdma.gc_before, sdma.gc_after, sdma.gc_cp, sdma.gc_boot, sdma.gc_wait,
			         sdma.gc_pending, pci->configRead16(kIOPCIConfigCommand));
			setProperty("GraphicsFirmware", state);
			LOG("C8 Graphics %s", state);
			snprintf(state, sizeof(state), "status=%x,%x f32=%x,%x queue=%x,%x read=%x,%x write=%x,%x",
			         sdma.sd_status[0], sdma.sd_status[1], sdma.sd_f32[0], sdma.sd_f32[1],
			         sdma.sd_ctrl[0], sdma.sd_ctrl[1], sdma.sd_rptr[0], sdma.sd_rptr[1], sdma.sd_wptr[0],
			         sdma.sd_wptr[1]);
			setProperty("SDMARegisters", state);
			LOG("C8 Queues %s", state);
		}
		if (sdma.board_opt) {
			const unsigned *b = sdma.board_summary;
			snprintf(state, sizeof(state),
			         "addr=%llx set=%u msg=%x arg=%x resp=%x changed=%u compare=%u guards=%u size=%u "
			         "format=%u.%u revision=%u offset=%u fmtid=%x golden=%u rev=%u expected=%u/%u",
			         sdma.board_addr, sdma.board_set, sdma.board_msg, sdma.board_arg, sdma.board_resp,
			         sdma.board_fresh, sdma.board_match, sdma.board_guard, b[0], b[1], b[2], b[3], b[4],
			         b[5], b[6], b[7], b[10], b[11]);
			setProperty("PowerTable", state);
			LOG("C8 Board %s", state);
			snprintf(state, sizeof(state),
			         "repeat=%u diff=%u first=%u last=%u stale=%u btc=%u features=%u enabled=%llx msg=%x "
			         "resp=%x",
			         sdma.board_repeat, sdma.board_diff, sdma.board_first, sdma.board_last,
			         sdma.board_stale, sdma.btc, sdma.features, sdma.enabled, sdma.pm_last,
			         sdma.pm_reply);
			setProperty("ControllerPower", state);
			LOG("C8 Power %s", state);
		}
		if (sdma.ring_opt) {
			snprintf(state, sizeof(state),
			         "run=%x test=%x copy=%x halt=%x live=%u fault=%x status=%x,%x f32=%x,%x ctrl=%x,%x "
			         "rp=%x,%x wp=%x,%x bad=%x,%x pci=%x",
			         sdma.ring_started, sdma.ring_pass, sdma.ring_copy, sdma.ring_halted,
			         sdma.queues_live, sdma.ring_fault, sdma.ring_stat[0], sdma.ring_stat[1],
			         sdma.ring_f32[0], sdma.ring_f32[1], sdma.ring_ctl[0], sdma.ring_ctl[1],
			         sdma.ring_rp[0], sdma.ring_rp[1], sdma.ring_wp[0], sdma.ring_wp[1], sdma.ring_bad[0],
			         sdma.ring_bad[1], pci->configRead16(kIOPCIConfigCommand));
			setProperty("PhysicalSDMA", state);
			LOG("C8 Rings %s", state);
			snprintf(state, sizeof(state), "completed=%u,%u last=%x,%x bytes=%u", sdma.ring_done[0],
			         sdma.ring_done[1], sdma.ring_sequence[0], sdma.ring_sequence[1],
			         (sdma.ring_done[0] + sdma.ring_done[1]) * 4096);
			setProperty("SDMACompletions", state);
			LOG("C8 Fences %s", state);
			if (sdma.surface_opt) {
				snprintf(state, sizeof(state),
				         "fill=%x blit=%x fence=%u,%u dw=%u,%u bad=%x,%x width=192 height=96 "
				         "srcPitch=1024 dstPitch=896",
				         sdma.surface_fill, sdma.surface_blit, sdma.ib_seq[0], sdma.ib_seq[1],
				         sdma.ib_dw[0], sdma.ib_dw[1], sdma.surface_bad[0], sdma.surface_bad[1]);
				setProperty("SDMASurfaces", state);
				LOG("C8 Surfaces %s", state);
			}
		}
	}
	snprintf(line, sizeof(line),
	         "opt=%u found=%u src=%llx dst=%llx seed=%08x primed=%u issued=%u pre=%x post=%x cmd=%x "
	         "bad=%x bytes=%u pci=%x",
	         sdma.local_opt, sdma.lsdma, sdma.ls_src, sdma.ls_dst, sdma.seed, sdma.primed, sdma.attempts,
	         sdma.before, sdma.after, sdma.command, sdma.bad, sdma.copied,
	         pci->configRead16(kIOPCIConfigCommand));
	setProperty("LSDMACopy", line);
	LOG("C8 LSDMA %s", line);
	if (sdma.table_opt) {
		char detail[288];
		snprintf(detail, sizeof(detail),
		         "bos=%u pages=%u sealed=%u primed=%u issued=%u pre=%x post=%x command=%x bytes=%u "
		         "matched=%u zeros=%u guards=%u bad=%x installed=0 pci=%x",
		         sdma.table_bos, sdma.page_checks, sdma.table_sealed, sdma.table_primed,
		         sdma.table_attempts, sdma.table_before, sdma.table_after, sdma.table_cmd,
		         sdma.table_bytes, sdma.table_matches, sdma.verified_zeros, sdma.table_guards,
		         sdma.table_bad, pci->configRead16(kIOPCIConfigCommand));
		setProperty("LSDMAGART", detail);
		LOG("C8 GART %s", detail);
	}
	if (sdma.root_opt) {
		const unsigned *v = sdma.initial;
		char detail[320];
		snprintf(detail, sizeof(detail),
		         "blocks=%u stable=%u remap=%x,%x ctx=%x base=%x,%x start=%x,%x end=%x,%x l1=%x l2=%x "
		         "lo=%x hi=%x status=%x mode=%x",
		         sdma.root_blocks, sdma.sampled, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8],
		         v[9], v[10], v[11], v[12], v[13], v[14]);
		setProperty("MMHubBefore", detail);
		LOG("C8 MMHub %s", detail);
		snprintf(
		    detail, sizeof(detail),
		    "native=%u flush_issued=%u attempted=%u root=%x,%x match=%u restored=%u rollback=%u pci=%x",
		    sdma.hdp_active, sdma.hdp_flush_issued, sdma.root_attempts, sdma.root_lo, sdma.root_hi,
		    sdma.root_match, sdma.root_restored, sdma.hub_rollback,
		    pci->configRead16(kIOPCIConfigCommand));
		setProperty("MMHubRoot", detail);
		LOG("C8 Root %s", detail);
		if (sdma.tlb_opt) {
			snprintf(detail, sizeof(detail),
			         "engine=17 before=%x sem=%u request=%x reads=%u raw=%x ack=%u edge=%u release=%u "
			         "private=%u after=%x bad=%u restored=%u pci=%x",
			         sdma.tlb_before, sdma.tlb_sem, sdma.tlb_req, sdma.tlb_reads, sdma.tlb_raw,
			         sdma.tlb_acked, sdma.tlb_edge, sdma.tlb_release, sdma.tlb_priv, sdma.tlb_after,
			         sdma.tlb_bad, sdma.tlb_restore, pci->configRead16(kIOPCIConfigCommand));
			setProperty("MMHubTLB", detail);
			LOG("C8 TLB %s", detail);
		}
		if (sdma.vm_opt) {
			snprintf(detail, sizeof(detail),
			         "dummy=%u prepared=%u changed=%u samples=%u ctx=%x l1=%x l2=%x fault=%x mismatch=%x "
			         "got=%x expected=%x disabled=%u restored=%u pci=%x",
			         sdma.vm_dummy, sdma.vm_prepared, sdma.vm_changed, sdma.vm_samples, sdma.vm_ctx,
			         sdma.vm_l1, sdma.vm_l2, sdma.vm_fault, sdma.vm_mismatch, sdma.vm_got,
			         sdma.vm_expected, sdma.vm_disabled, sdma.vm_restored,
			         pci->configRead16(kIOPCIConfigCommand));
			setProperty("MMHubSystem", detail);
			LOG("C8 VMID0 %s", detail);
		}
	}
}

// WideLab-only observation. Never repeat the PCI memory-enable step.
void AnathemaRadeonC8::delayed(void *context, wait_result_t)
{
	auto self = static_cast<AnathemaRadeonC8 *>(context);
	auto dev = self->target;
	// Wait only for the expected guest VGA to publish. Do not hold a BAR mapping.
	unsigned elapsed = 0;
	for (; elapsed < 4000; elapsed += 40) {
		IOSleep(40);
		if (self->isInactive() || dev->isInactive()) break;
		XtxDesktop vga{};
		const char *why = xtxBootOwner(0x80000000ULL, 1, vga, true);
		if (!why || strcmp(why, "vga-absent")) break;
	}
	self->setProperty("VGAWaitMs", (uint64_t)(elapsed < 4000 ? elapsed + 40 : elapsed), 32);
	const char *result = "provider-changed";
	if (!self->isInactive() && !dev->isInactive() && self->getProvider() == dev && xtxBoard(dev)) {
		auto pci = OSDynamicCast(IOPCIDevice, dev);
		if (pci && (pci->configRead32(4) & 0xffff) == 2 &&
		    xtxPciRange(dev, 0x744c1002, 0x10, 0x2000000000ULL, 2) &&
		    xtxPciRange(dev, 0x744c1002, 0x24, 0x81000000ULL, 2)) {
			self->setProperty("OffscreenGuard", "not-sampled");
			self->setProperty("RuntimeDB", "not-sampled");
			result = xtxInspect(self, dev, true, true, true, &self->sdma);
			auto guard = OSDynamicCast(OSString, self->getProperty("OffscreenGuard"));
			if (guard && self->sdma.bases[0] && self->sdma.bases[1] &&
			    ((!strcmp(result, "offscreen-refused") && guard->isEqualTo("blank-status-only")) ||
			     (!strcmp(result, "offscreen-observed-only") && guard->isEqualTo("idle-samples-only"))))
				self->prepareSDMA();
		}
	}
	const auto &state = self->sdma;
	const bool completed =
	    self->finished && (!state.surface_opt || (state.surface_blit == 3 && state.surface_fill == 3)) &&
	    state.ring_started == 3 && state.ring_pass == 3 && state.ring_bad[0] == ~0u &&
	    state.ring_bad[1] == ~0u && state.region_exit && !state.region_pending && !state.gc_pending &&
	    state.km_stopped && state.ring_copy == 3 && state.ring_done[0] == C8_COPIES_PER_RING &&
	    state.ring_done[1] == C8_COPIES_PER_RING && !state.ring_fault && state.ring_halted == 3 &&
	    !state.queues_live && !state.region_open && !state.mp_pending && !state.sw_error && state.stage &&
	    !strcmp(state.stage, "psp-ring-stopped");
	self->setProperty("Result", completed ? "sdma6-copy-verified" : "sdma6-incomplete");
	self->setProperty("DelayedResult", result);
	LOG("Late VGA observation: %s", result);
	dev->release();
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
	// An image built with firmware still requires explicit queue opt-in.
	const char *steps[] = {"c8gartcopy", "c8gartroot", "c8tlb",   "c8vm",   "c8vramfw",
	                       "c8km",       "c8psp",      "c8toc",   "c8pmfw", "c8sdmafw",
	                       "c8gc",       "c8combo",    "c8power", "c8rings"};
	for (auto name : steps) {
		UInt32 enabled = 0;
		if (!PE_parse_boot_argn(name, &enabled, sizeof(enabled)) || enabled != 1) return false;
	}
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
	sdma.local_opt = 1;
	thread_t thread;
	if (kernel_thread_start(delayed, this, &thread) == KERN_SUCCESS)
		thread_deallocate(thread);
	else {
		setProperty("Result", "thread-failed");
		if (!command && c8Board(card) && card->configRead16(kIOPCIConfigCommand) == 2)
			card->IOPCIDevice::setMemoryEnable(false);
		target->release();
		target = nullptr;
		IOService::stop(provider);
		release();
		return false;
	}
	registerService();
	return true;
}
