// SPDX-License-Identifier: MIT
#pragma once
#if defined(ANATHEMA_C8_DESKTOP) && (defined(KERNEL) || defined(ANATHEMA_BOARD_TEST))
#ifdef KERNEL
#include <IOKit/pci/IOPCIDevice.h>
#endif

// Check the guest function before enabling memory or publishing a desktop.
static inline bool radeonC8Board(IOPCIDevice *pci)
{
	if (!pci || pci->getBusNumber() != 1 || pci->getDeviceNumber() || pci->getFunctionNumber() ||
	    pci->configRead32(0) != 0x744c1002 || pci->configRead32(8) != 0x030000c8 ||
	    pci->configRead32(0x2c) != 0x79011eae)
		return false;
	// Changing the virtual display relocates BAR5. Match the PCI resources
	// assigned to the card rather than the addresses from a previous boot.
	const struct {
		UInt8 reg;
		uint64_t size;
	} bars[] = {{0x10, 1ULL << 35}, {0x18, 1ULL << 28}, {0x24, 1ULL << 20}};
	for (const auto &bar : bars) {
		uint64_t addr = pci->configRead32(bar.reg);
		if ((addr & 7) != (bar.reg == 0x24 ? 0u : 4u))
			return false;
		if (bar.reg != 0x24)
			addr |= (uint64_t)pci->configRead32(bar.reg + 4) << 32;
		addr &= ~15ULL;
		IODeviceMemory *mem = pci->getDeviceMemoryWithRegister(bar.reg);
		if (!addr || addr % bar.size || !mem || mem->getPhysicalAddress() != addr || mem->getLength() != bar.size)
			return false;
	}
	return true;
}
#endif
