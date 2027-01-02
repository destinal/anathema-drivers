// SPDX-License-Identifier: MIT
// Only IOKit and boot arguments are simulated. Compile the real lab predicates
// and start() up to the first property publication, before any thread runs.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using UInt8 = uint8_t;
using UInt16 = uint16_t;
using UInt32 = uint32_t;
enum { kIOPCIConfigCommand = 4 };
#define OSDynamicCast(t, x) dynamic_cast<t *>(x)
#define LOG(...) ((void)0)

struct OSData {
	UInt32 value, length = 4;
	UInt32 getLength() { return length; }
	const void *getBytesNoCopy() { return &value; }
};
struct IOService {
	std::map<std::string, OSData> props = {
	    {"vendor-id",{0x1002}}, {"device-id",{0x744c}}, {"revision-id",{0xc8}},
	    {"subsystem-vendor-id",{0x1eae}}, {"subsystem-id",{0x7901}},
	    {"class-code",{0x030000}}, {"reg",{0x10000,20}}};
	OSData *getProperty(const char *name) { return props.count(name) ? &props.at(name) : nullptr; }
	virtual ~IOService() = default;
	bool start(IOService *) { return true; }
	void stop(IOService *) {}
};
struct IODeviceMemory {
	UInt32 tag;
	uint64_t base, length;
	UInt32 getTag() { return tag; }
	uint64_t getPhysicalAddress() { return base; }
	uint64_t getLength() { return length; }
};
struct IOPCIDevice : IOService {
	unsigned bus = 1, slot = 0, fn = 0, writes = 0;
	UInt16 command = 0;
	bool stuck = false;
	std::map<unsigned, UInt32> regs = {{0,0x744c1002},{8,0x030000c8},{0x2c,0x79011eae},
	    {0x10,12},{0x14,32},{0x18,4},{0x1c,40},{0x24,0x81000000}};
	std::vector<IODeviceMemory> mem = {{0x10,32ull<<32,1ull<<35},{0x18,40ull<<32,1ull<<28},
	    {0x24,0x81000000,1ull<<20}};
	unsigned getBusNumber() { return bus; }
	unsigned getDeviceNumber() { return slot; }
	unsigned getFunctionNumber() { return fn; }
	UInt32 configRead32(unsigned reg) { return regs.at(reg); }
	UInt16 configRead16(unsigned reg) { assert(reg == 4); return command; }
	UInt32 getDeviceMemoryCount() { return mem.size(); }
	IODeviceMemory *getDeviceMemoryWithIndex(unsigned i) { return &mem.at(i); }
	void setMemoryEnable(bool on) { assert(on); ++writes; if (!stuck) command |= 2; }
};
static std::map<std::string,std::string> args;
static bool anxOff(const char *) { return args.count("off"); }
static int aks_boot_arg(const char *k, char *v, size_t n)
{
	if (!args.count(k)) return 0;
	return snprintf(v, n, "%s", args.at(k).c_str());
}
static bool PE_parse_boot_argn(const char *k, void *v, int n)
{
	if (!args.count(k)) return false;
	assert(n == sizeof(UInt32));
	*static_cast<UInt32 *>(v) = UInt32(atoi(args.at(k).c_str()));
	return true;
}
struct AnathemaRadeonC8 : IOService {
	bool start(IOService *);
};
#include "lab_gate.inc"

int main()
{
	IOPCIDevice p;
	AnathemaRadeonC8 driver;
	args["radeonprobe"] = "xtx-wide-c8";
	for (auto key : required) args[key] = "1";
	assert(!c8Board(nullptr) && c8Board(&p));
	auto reject = [&](IOPCIDevice b) {
		assert(!c8Board(&b));
		assert(!driver.start(&b) && !b.writes);
	};
	for (const auto &item : p.props) {
		auto b = p; b.props.erase(item.first); reject(b);
		b = p; b.props[item.first].value ^= 1; reject(b);
		b = p; b.props[item.first].length--; reject(b);
	}
	{ auto b=p; b.bus++; reject(b); }
	{ auto b=p; b.slot++; reject(b); }
	{ auto b=p; b.fn++; reject(b); }
	for (unsigned reg : {0,8,0x2c,0x10,0x14,0x18,0x1c,0x24}) {
		for (unsigned mask : {1,4,0x1000,0x10000}) {
			auto b=p; b.regs[reg] ^= mask; reject(b);
		}
	}
	for (unsigned i=0; i<p.mem.size(); i++) {
		auto b=p; b.mem.erase(b.mem.begin()+i); reject(b);
		b=p; b.mem.push_back(p.mem[i]); reject(b);
		b=p; b.mem[i].base++; reject(b);
		b=p; b.mem[i].length >>= 1; reject(b);
		b=p; b.mem[i].base += 4096; b.regs[b.mem[i].tag] += 4096; reject(b);
	}
	const auto good = args;
	for (const auto &item : good) {
		args.erase(item.first);
		assert(!driver.start(&p) && !p.writes);
		args[item.first]="2";
		assert(!driver.start(&p) && !p.writes);
		args=good;
	}
	for (auto key : {"off","radeon"}) {
		args[key]="off"; assert(!driver.start(&p) && !p.writes); args=good;
	}
	for (unsigned command : {0,1,2,3,4,6,0x400,0xffff}) {
		auto b=p; b.command=command;
		const bool allowed = command==0 || command==2;
		assert(driver.start(&b)==allowed);
		assert(b.writes==(command==0 ? 1u : 0u));
		assert(b.command==(allowed ? 2 : command));
	}
	p.stuck = true;
	assert(!driver.start(&p) && p.writes==1);
	puts("C8 lab: board, opt-in and PCI handoff passed");
}
