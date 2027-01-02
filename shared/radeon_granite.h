// SPDX-License-Identifier: MIT
#pragma once
#if defined(ANATHEMA_GRANITE) && (defined(KERNEL) || defined(ANATHEMA_BOARD_TEST))
#ifdef KERNEL
#include <IOKit/pci/IOPCIDevice.h>
#endif

// One ASUS Granite Ridge board measured in an Anthem guest.
static inline bool radeonGraniteBoard(IOPCIDevice *pci)
{
	return pci && pci->configRead32(0) == 0x13c01002 && pci->configRead32(8) == 0x030000c2 &&
	    pci->configRead32(0x2c) == 0x88771043;
}
#endif
