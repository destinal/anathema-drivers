// SPDX-License-Identifier: MIT
// Compiled only for the single-board SDMA6 experiment. Collect the display,
// placement and discovery evidence used by the attachment and driver checks.
bool xtxBoard(IOService *pci, UInt32 *location = nullptr)
{
	const struct {
		const char *key;
		UInt32 value;
	} ids[] = {{"vendor-id", 0x1002},           {"device-id", 0x744c},    {"revision-id", 0xc8},
	           {"subsystem-vendor-id", 0x1eae}, {"subsystem-id", 0x7901}, {"class-code", 0x030000}};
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
	const struct {
		unsigned id, major, minor;
	} expected[] = {
	    {11, 11, 0}, {42, 6, 0},  {255, 13, 0},
	    {1, 13, 0},  {271, 3, 2}, {34, 3, 0} // observed on Fedora, verify independently on Anathema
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
constexpr uint64_t xtxOffset(uint32_t mb) { return (uint64_t(mb) << 20) - RP_DISCOVERY_TMR_OFFSET; }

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
#if ANATHEMA_SDMA6
// A running PSP clears the early IFWI flag. Accept this distinct state
// only for this board with two live counter reads and an idle transport.
static bool xtxTransportIdle(Regs &regs)
{
	const UInt32 state = rd(&regs, 0x16080);
	const UInt32 lo = rd(&regs, 0x16085), hi = rd(&regs, 0x16086), size = rd(&regs, 0x16087);
	const UInt32 wp = rd(&regs, 0x16083);
	if (state == 0x80000000) return !wp && !lo && !hi && !size;
	return state == 0x80030000 && (wp == 0 || wp == 16 || wp == 32 || wp == 96) && lo == 0xfe7cf000 &&
	       hi == 0x85 && size == 4096;
}
static bool xtxSosActive(Regs &regs)
{
	if (!regs.ranges || !regs.ranges->vga || regs.dwords <= 0x16091 || !regs.current()) return false;
	UInt32 tick = rd(&regs, 0x16091);
	if (!tick || tick == ~0u || rd(&regs, 0x16061) || rd(&regs, 0x16063) != 0x80000000 ||
	    rd(&regs, 0x16064) || rd(&regs, 0x1607a) != 0x00310036 || !xtxTransportIdle(regs))
		return false;
	// This board batches its idle heartbeat about every 108 ms.
	// Require progress during admission and both discovery reads.
	UInt32 end = tick;
	if (!regs.warm) {
		for (unsigned i = 0; i < 100 && end == tick; ++i) {
			IOSleep(5);
			if (!regs.current() || rd(&regs, 0x1607a) != 0x00310036 || !xtxTransportIdle(regs))
				return false;
			end = rd(&regs, 0x16091);
		}
		if (end == tick) return false;
	}
	return end && end != ~0u && !rd(&regs, 0x16061) && rd(&regs, 0x1607a) == 0x00310036 &&
	       xtxTransportIdle(regs) && regs.current();
}
#endif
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
	    xtxOffset(xtxStatus(this, RP_mmRCC_CONFIG_MEMSIZE)) != pos)
		unstable = true;
	return !unstable && current();
}

const char *xtxRead(IOService *service, Regs &regs, uint8_t *bytes, rp_result &res,
                    const XtxRanges *guardProvider, bool runtime, xkpi_c8_device *client = nullptr)
{
	rp_mmio ops = {&regs, xtxStatus, nullptr, xtxAper, sleepms, 0};
	uint32_t mb = 0, msg = 0;
	int src;
#if ANATHEMA_SDMA6
	UInt32 resume = 0;
	if (guardProvider && guardProvider->vga && PE_parse_boot_argn("c8resume", &resume, sizeof(resume)) &&
	    resume == 1 && xtxStatus(&regs, RP_mmMP0_SMN_C2PMSG_33) == 0 && xtxSosActive(regs)) {
		mb = xtxStatus(&regs, RP_mmRCC_CONFIG_MEMSIZE);
		if (mb != 24560 || !regs.current()) return "running-psp-size";
		auto second = (uint8_t *)IOMalloc(RP_DISCOVERY_TMR_SIZE);
		if (!second) return "no-memory";
		bool stable = !xtxAper(&regs, xtxOffset(mb), bytes, RP_DISCOVERY_TMR_SIZE) &&
		              xtxSosActive(regs) &&
		              !xtxAper(&regs, xtxOffset(mb), second, RP_DISCOVERY_TMR_SIZE) &&
		              xtxSosActive(regs) && !memcmp(bytes, second, RP_DISCOVERY_TMR_SIZE);
		IOFree(second, RP_DISCOVERY_TMR_SIZE);
		if (!stable) return "running-psp-discovery";
		regs.warm = true;
		if (client) client->warm = 1;
		src = RP_SRC_APERTURE;
	} else
#endif
		src = rp_read_discovery(&ops, bytes, RP_DISCOVERY_TMR_SIZE, &mb, &msg, nullptr, 0);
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
#if ANATHEMA_SDMA6
	if (regs.warm) {
		if (msg || !xtxSosActive(regs)) return "running-psp-changed";
	} else
#endif
	    if (!(msg & 0x80000000u))
		return "firmware-timeout";
	if (!defer) service->setProperty("VRAMMiB", mb, 32);
	if (!mb || !xtxPosition(xtxOffset(mb))) return "unexpected-vram";
	if (xtxStatus(&regs, RP_mmMP0_SMN_C2PMSG_33) != msg ||
	    xtxStatus(&regs, RP_mmRCC_CONFIG_MEMSIZE) != mb)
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
	if (client) xtxCopyBlock(service, res, LSDMA_HWID, "LSDMADiscovery");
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
		xtx_guard_state fb{};
#if ANATHEMA_SDMA6
		UInt32 pmLab = 0;
		if (client && guardProvider->vga && mb == 24560 && regs.current() &&
		    PE_parse_boot_argn("c8sdmafw", &pmLab, sizeof(pmLab)) && pmLab == 1 &&
		    (msg == 0x80000000u || regs.warm)) {
			regs.postPm = true;
			client->post_pm = 1;
		}
#endif
		const char *guard = xtxDark(service, regs, res, mb, msg, *guardProvider, owner.observed,
		                            owner.refusal, &fb, client ? &client->idle : nullptr);
		if (client && (!strcmp(guard, "blank-status-only") || !strcmp(guard, "idle-samples-only"))) {
			client->fb_base = fb.fb_base;
			client->fb_top = fb.fb_top;
			client->fb_offset = fb.fb_offset;
			client->vram_mb = mb;
		}
		service->setProperty("OffscreenGuard", guard);
		if (runtime) {
			char text[96]{};
			const char *observation =
			    !captured ? "console-unknown"
			    : (!strcmp(guard, "blank-status-only")
#if ANATHEMA_SDMA6
			       || (regs.postPm && client && client->idle == 2 && !strcmp(guard, "idle-samples-only"))
#endif
			           )
			        ? xtxRuntime(regs, res, *guardProvider, mb, msg, owner, text)
			        : "guard-not-matched";
			service->setProperty("RuntimeDB", observation);
			if (client && observation == text && !strcmp(text, "scpm=40000000 boot=absent issue=unknown"))
				client->runtime_seen = 1;
		}
		return !strcmp(guard, "idle-samples-only") ? "offscreen-observed-only" : "offscreen-refused";
	}
	return "profile-match-only";
}

const char *xtxInspect(IOService *service, IOService *pci, bool dark, bool vga, bool runtime,
                       xkpi_c8_device *client = nullptr)
{
	// Never wait for mapper attachment. This property cannot establish DMA safety.
	service->setProperty("IOMMUParentProperty", pci->getProperty("iommu-parent") ? "present" : "absent");
	IODeviceMemory *m0 = nullptr, *m5 = nullptr;
	if (const char *issue = xtxBars(pci, m0, m5)) return issue;
	if (!m0 || !m0->getLength()) return "missing-bar0";
	service->setProperty("BAR0Bytes", m0->getLength(), 64);
	const UInt32 needed = dark ? xtxGuardWords : RP_mmMP0_SMN_C2PMSG_33 + 1;
	if (!m5 || m5->getLength() < needed * 4) return "short-or-missing-bar5";
	XtxRanges ranges{pci, m0->getPhysicalAddress(), m5->getPhysicalAddress(), vga, m0,
	                 m5,  m0->getLength(),          m5->getLength(),          0,   0};
	if (dark) {
		auto dev = OSDynamicCast(IOPCIDevice, pci);
		if (!dev || !xtxBoard(pci, &ranges.location)) return "xtx-bar-stale";
		ranges.command = dev->configRead32(4) & 0xffff;
		if (ranges.command == 0xffff || !ranges.current()) return "xtx-bar-stale";
	}
	auto map = m5->createMappingInTask(
	    kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly, 0, needed * 4);
	if (!map) return "bar5-map-failed";
	if (dark && !ranges.current()) {
		map->release();
		return "board-changed";
	}
	Regs regs = {(volatile UInt32 *)map->getVirtualAddress(), needed, m0, dark ? &ranges : nullptr};
	const char *status = "invalid-bar5-map";
	if (regs.base && map->getLength() >= needed * 4) {
		auto bytes = (uint8_t *)IOMalloc(RP_DISCOVERY_TMR_SIZE);
		auto res = (rp_result *)IOMalloc(sizeof(rp_result));
		status = bytes && res
		             ? xtxRead(service, regs, bytes, *res, dark ? &ranges : nullptr, runtime, client)
		             : "no-memory";
		if (client && res &&
		    (!strcmp(status, "offscreen-refused") || !strcmp(status, "offscreen-observed-only")) &&
		    res->has_harvest_table && res->count == 61 && regs.current()) {
			unsigned local = 0;
			for (int i = 0; i < res->count; ++i) {
				const rp_block &b = res->block[i];
				if (b.hw_id != LSDMA_HWID) continue;
				if (++local > 1 || b.die || b.instance || b.harvest || b.num_base != 2 || b.major != 6 ||
				    b.minor || b.revision || b.base0 != 0x11400 || b.base1 != 0x2456800) {
					local = 0;
					break;
				}
				client->ls_base[0] = b.base0;
				client->ls_base[1] = b.base1;
			}
			client->lsdma = local;
			unsigned found = 0;
			for (int i = 0; i < res->count; ++i) {
				const rp_block &b = res->block[i];
				unsigned bit = b.hw_id == NBIF_HWID    ? 1
				               : b.hw_id == MMHUB_HWID ? 2
				               : b.hw_id == HDP_HWID   ? 4
				                                       : 0;
				if (!bit) continue;
				if ((found & bit) || b.die || b.instance || b.harvest || b.revision) {
					found = 0;
					break;
				}
				if (bit == 1) {
					if (b.major != 4 || b.minor != 3 || b.num_base != 6 || b.base0 || b.base1 != 0x14 ||
					    b.base2 != 0xd20) {
						found = 0;
						break;
					}
					client->nb[0] = b.base0;
					client->nb[1] = b.base1;
					client->nb[2] = b.base2;
				} else if (bit == 2) {
					if (b.major != 3 || b.minor || b.num_base != 2 || b.base0 != 0x1a000 ||
					    b.base1 != 0x2408800) {
						found = 0;
						break;
					}
					client->mm[0] = b.base0;
					client->mm[1] = b.base1;
				} else {
					if (b.major != 6 || b.minor || b.num_base != 2 || b.base0 != 0xf20 ||
					    b.base1 != 0x240a400) {
						found = 0;
						break;
					}
					client->hdp[0] = b.base0;
					client->hdp[1] = b.base1;
				}
				found |= bit;
			}
			client->root_blocks = found;
			unsigned mp = 0;
			for (int i = 0; i < res->count; ++i) {
				const rp_block &b = res->block[i];
				if (b.hw_id != MP0_HWID && b.hw_id != MP1_HWID) continue;
				unsigned bit = b.hw_id == MP0_HWID ? 1U : 2U;
				if ((mp & bit) || b.die || b.instance || b.harvest || b.num_base != 5 || b.major != 13 ||
				    b.minor || b.revision || b.base0 != 0x16000 || b.base1 != 0xdc0000 ||
				    b.base2 != 0xe00000) {
					mp = 0;
					break;
				}
				mp |= bit;
				client->mp[0] = b.base0;
				client->mp[1] = b.base1;
				client->mp[2] = b.base2;
			}
			client->mp_bases = mp;
			unsigned gcCount = 0;
			for (int i = 0; i < res->count; i++) {
				const rp_block &g = res->block[i];
				if (g.hw_id != GC_HWID) continue;
				if (++gcCount != 1 || g.die || g.instance || g.harvest || g.num_base != 4 ||
				    g.major != 11 || g.minor || g.revision || g.base0 != 0x1260 || g.base1 != 0xa000 ||
				    g.base2 != 0x1c000) {
					gcCount = 0;
					break;
				}
				client->gc[0] = g.base0;
				client->gc[1] = g.base1;
				client->gc[2] = g.base2;
			}
			client->gc_found = gcCount;
			unsigned seen = 0;
			for (int i = 0; i < res->count; ++i) {
				const rp_block &b = res->block[i];
				if (b.hw_id != SDMA0_HWID && b.hw_id != SDMA1_HWID) continue;
				unsigned n = b.hw_id == SDMA1_HWID;
				if ((seen & (1u << n)) || b.die || b.instance || b.harvest || b.num_base != 4 ||
				    b.base0 != 0x1260 || b.base1 != 0xa000 || b.base2 != 0x1c000) {
					seen = 0;
					break;
				}
				seen |= 1u << n;
				client->major[n] = b.major;
				client->minor[n] = b.minor;
				client->revision[n] = b.revision;
				client->bases[n] = b.num_base;
				client->reg0[n] = b.base0;
			}
			if (seen != 3) client->bases[0] = client->bases[1] = 0;
			service->setProperty("SDMACandidates", (uint64_t)seen, 32);
		}
		if (res) IOFree(res, sizeof(rp_result));
		if (bytes) IOFree(bytes, RP_DISCOVERY_TMR_SIZE);
	}
	map->release();
	return status;
}
