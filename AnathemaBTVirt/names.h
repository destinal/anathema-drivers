// SPDX-License-Identifier: MIT
// names.h: what Apple's user-space USB library looks for on a node (IOCFPlugIn.h and IOUSBLib.h name the types), included by virt.cpp
#pragma once
static void plugin(OSDictionary *d, const char *type)
{
	if (OSDictionary *t = OSDictionary::withCapacity(1)) {
		str(t, type, "IOUSBHostFamily.kext/Contents/PlugIns/IOUSBLib.bundle");
		d->setObject("IOCFPlugInTypes", t);
		t->release();
	}
}
static void dressDevice(OSDictionary *d) 
{
	plugin(d, "9dc7b780-9ec0-11d4-a54f-000a27052861");      /* kIOUSBDeviceUserClientTypeID */
	str(d, "IOUserClientClass", "AppleUSBHostDeviceUserClient");    /* IOService::newUserClient makes one of these */
	num(d, "USBSpeed", 1, 8);
	num(d, "UsbLinkSpeed", 12000000, 64);
	num(d, "kUSBAddress", 1, 16);
	num(d, "USBPortType", 0, 32);
}
static void dressInterface(OSDictionary *d) 
{
	plugin(d, "2d9786c6-9ef3-11d4-ad51-000a27052861");      /* kIOUSBInterfaceUserClientTypeID */
	str(d, "IOUserClientClass", "AppleUSBHostInterfaceUserClient");
	num(d, "USBSpeed", 1, 8);
}
