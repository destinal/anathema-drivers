// SPDX-License-Identifier: MIT
// Only the provider and boot environment are synthetic. Both entry points
// come from the driver. No host device is opened or mapped.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#define ANATHEMA_BOARD_TEST 1
using SInt32 = int32_t;
using UInt8 = uint8_t;
using thread_t = int;
static std::map<std::string, std::string> args;

static int aks_boot_arg(const char *key, char *v, size_t n)
{
	auto it = args.find(key);
	if (it == args.end()) return 0;
	snprintf(v, n, "%s", it->second.c_str());
	return 1;
}
static bool PE_parse_boot_argn(const char *key, void *v, int n)
{
	auto it = args.find(key);
	if (it == args.end()) return false;
	assert(n == sizeof(uint32_t));
	*static_cast<uint32_t *>(v) = uint32_t(atoi(it->second.c_str()));
	return true;
}
#include "../../shared/radeon_desk.h"
static bool anxOff(const char *) { return false; }
#ifndef __APPLE__
#define strlcpy(d, s, n) snprintf(d, n, "%s", s)
#endif
#define OSDynamicCast(t, o) dynamic_cast<t *>(o)
#define IOLog(...) ((void)0)
enum { kIOPCIConfigVendorID = 0, kIOPCIConfigDeviceID = 2, kIOPCIConfigCommand = 4 };
struct IOService {
	bool waits = false;
	virtual ~IOService() = default;
	IOService *probe(IOService *, SInt32 *) { return this; }
	bool start(IOService *) { return true; }
	void setProperty(const char *k, bool v) { if (!strcmp(k, kRadeonDeskWait)) waits = v; }
};
struct IODeviceMemory {
	uint64_t base, size;
	uint64_t getPhysicalAddress() { return base; }
	uint64_t getLength() { return size; }
};
struct IOPCIDevice : IOService {
	unsigned bus = 1, slot = 0, fn = 0, writes = 0;
	uint16_t command = 0;
	bool stuck = false;
	std::map<unsigned, uint32_t> cfg = {{0,0x744c1002}, {8,0x030000c8}, {0x2c,0x79011eae},
	    {0x10,12}, {0x14,32}, {0x18,4}, {0x1c,40}, {0x24,0x81000000}};
	std::map<unsigned, IODeviceMemory> mem = {{0x10,{32ull<<32,1ull<<35}},
	    {0x18,{40ull<<32,1ull<<28}}, {0x24,{0x81000000,1ull<<20}}};
	unsigned getBusNumber() { return bus; }
	unsigned getDeviceNumber() { return slot; }
	unsigned getFunctionNumber() { return fn; }
	uint32_t configRead32(unsigned r) { return cfg.at(r); }
	uint16_t configRead16(unsigned r) { return r == 4 ? command : (cfg.at(0) >> (r*8)); }
	IODeviceMemory *getDeviceMemoryWithRegister(unsigned r) { return mem.count(r) ? &mem.at(r) : nullptr; }
	void setMemoryEnable(bool on) { assert(on); ++writes; if (!stuck) command |= 2; }
	void setBusMasterEnable(bool on) { assert(!on); ++writes; if (!stuck) command &= ~4; }
};
#include "../../shared/radeon_c8.h"
#include "../../shared/radeon_granite.h"
static int xkpi_apps_default;
struct AnathemaRadeon : IOService {
	char mode[64] = {};
	struct { IOPCIDevice *pci; } device;
	IOService *probe(IOService *, SInt32 *);
	bool start(IOService *);
};
IOService *
#include "board_probe.inc"
bool
#include "board_start.inc"

struct AnathemaFB : IOService {
	IOService *probe(IOService *, SInt32 *);
};
#define KERNEL 1
#include "board_fb.inc"
#undef KERNEL

static bool frame(IOPCIDevice &p)
{
	AnathemaFB fb;
	const unsigned before = p.writes;
	SInt32 score = 0;
	bool took = fb.probe(&p, &score) != nullptr;
	assert(p.writes == before);
	return took;
}

static bool probe(IOPCIDevice &p)
{
	AnathemaRadeon r;
	SInt32 score = 0;
	p.waits = false;
	bool took = r.probe(&p, &score) != nullptr;
	assert(took == p.waits && !p.writes);
	return took;
}

#ifdef ANATHEMA_C8_DESKTOP
int main()
{
	IOPCIDevice p;
	args = {{"radeon","sdma"},{"radeonapps","1"}};
	assert(!probe(p));
	args["c8desktop"] = "2";
	assert(!probe(p));
	args["c8desktop"] = "1";
	assert(probe(p) && radeonC8Board(&p) && !radeonC8Board(nullptr));
	args["radeon"] = "gmc";
	assert(!probe(p));
	args["radeon"] = "sdma";
	auto reject = [](IOPCIDevice bad) {
		assert(!radeonC8Board(&bad) && !probe(bad));
		bad.waits = true;
		AnathemaRadeon r;
		assert(!r.start(&bad) && !bad.writes && !bad.waits);
	};
	{ auto b=p; b.bus++; reject(b); }
	{ auto b=p; b.slot++; reject(b); }
	{ auto b=p; b.fn++; reject(b); }
	for (auto reg : {0,8,0x2c,0x10,0x14,0x18,0x1c,0x24}) {
		auto b = p;
		b.cfg[reg] ^= 1;
		reject(b);
	}
	for (auto reg : {0x10,0x18,0x24}) {
		auto b=p; b.mem.erase(reg); reject(b);
		b=p; b.mem[reg].base++; reject(b);
		b=p; b.mem[reg].size>>=1; reject(b);
		b=p; b.cfg[reg]+=0x1000; b.mem[reg].base+=0x1000; reject(b);
	}
	{ auto b=p; b.cfg[0x24]=0; b.mem[0x24].base=0; reject(b); }
	p.cfg[0x24]=0x91000000; p.mem[0x24].base=0x91000000;
	assert(probe(p));
	for (auto cmd : {0,1,2,3,4,6,7,0x400,0xffff}) {
		auto b=p;
		b.command=cmd;
		AnathemaRadeon r;
		bool allowed = cmd == 0 || cmd == 2;
		assert(r.start(&b) == allowed);
		assert(allowed ? b.command == 2 && b.writes == 1 : b.writes == 0 && !b.waits);
	}
	p.stuck=true;
	AnathemaRadeon r;
	assert(!r.start(&p) && !p.waits);
	// Only the explicitly requested physical display may arrive with bus
	// mastering already enabled. It has to turn off before memory enable.
	assert(!frame(p));
	args["c8dp"] = "2";
	assert(!frame(p));
	args["c8dp"] = "1";
	args["c8desktop"] = "0";
	assert(!frame(p));
	args["c8desktop"] = "1";
	assert(frame(p));
	{ auto b=p; b.fn++; assert(!frame(b)); }
	{ auto b=p; b.bus++; assert(!frame(b)); }
	{ auto b=p; b.slot++; assert(!frame(b)); }
	for (auto reg : {8,0x2c,0x10,0x14,0x18,0x1c,0x24}) {
		auto b=p; b.cfg[reg] ^= 1; assert(!frame(b));
	}
	for (auto reg : {0x10,0x18,0x24}) {
		auto b=p; b.mem.erase(reg); assert(!frame(b));
		b=p; b.mem[reg].size >>= 1; assert(!frame(b));
	}
	for (unsigned cmd : {4u,6u}) {
		IOPCIDevice direct;
		direct.command=cmd;
		assert(probe(direct) && r.start(&direct) && direct.command==2 && direct.writes==2);
		IOPCIDevice stuck;
		stuck.command=cmd;
		stuck.stuck=true;
		assert(probe(stuck) && !r.start(&stuck) && !stuck.waits && stuck.writes==1);
	}
	puts("C8 desktop board: probe and PCI handoff ok");
}
#elif defined(ANATHEMA_GRANITE)
int main()
{
	IOPCIDevice p;
	p.cfg[0] = 0x13c01002;
	p.cfg[8] = 0x030000c2;
	p.cfg[0x2c] = 0x88771043;
	assert(radeonGraniteBoard(&p) && !radeonGraniteBoard(nullptr));
	args = {{"radeon","sdma"},{"radeonapps","1"}};
	AnathemaRadeon r;
	assert(!probe(p) && !frame(p));
	args["r610display"] = "1";
	for (auto value : {"0", "2"}) {
		args["granitedesktop"] = value;
		assert(!probe(p) && !frame(p));
		p.waits = true;
		assert(!r.start(&p) && !p.waits && !p.writes);
	}
	args["granitedesktop"] = "1";
	args.erase("r610display");
	assert(probe(p) && !frame(p));
	assert(r.start(&p) && !p.writes);
	args["radeon"] = "gmc";
	assert(!probe(p));
	args["radeon"] = "sdma";
	args["r610display"] = "1";
	assert(frame(p));
	for (auto reg : {0, 8, 0x2c}) {
		for (auto mask : {1u, 0x10000u}) {
			auto b = p;
			b.cfg[reg] ^= mask;
			assert(!radeonGraniteBoard(&b) && !probe(b));
			b.waits = true;
			assert(!r.start(&b) && !b.waits && !b.writes);
			if (reg != 0) assert(!frame(b));
		}
	}
	puts("Granite 610M desktop: board, opt-in and display gates ok");
}
#endif
