#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Add the optional PCI match to a private copy of the Ethernet bundle's plist."""
import plistlib
from pathlib import Path
import sys


def add_host(info):
    personalities = info["IOKitPersonalities"]
    match = dict(IOProviderClass="IOPCIDevice", IOPCIPrimaryMatch="0x24261b21",
                 IOPCISecondaryMatch="0x24211b21", IOPCIClassMatch="0x0c033000")
    if "X870ASM4242" in personalities:
        raise ValueError("ASM4242 controller profile already installed")
    # 27.3's ASMedia family match has score 1000. Use the stock generic
    # PCI driver for this controller and leave every other controller alone.
    personalities["X870ASM4242"] = dict(
        match, CFBundleIdentifier="com.apple.driver.usb.AppleUSBXHCIPCI",
        IOClass="AppleUSBXHCIPCI", IOProbeScore=2000, IOPCIPauseCompatible=True,
        IOPCITunnelCompatible=True, IOPCIUseDeviceMapper=True)


if __name__ == "__main__":
    src, dst = map(Path, sys.argv[1:])
    info = plistlib.loads(src.read_bytes())
    add_host(info)
    with dst.open("xb") as output:
        plistlib.dump(info, output)
