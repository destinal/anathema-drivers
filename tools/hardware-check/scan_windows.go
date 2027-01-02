// SPDX-License-Identifier: MIT
package main

import (
	"errors"
	"fmt"
	"runtime"
	"strings"
	"unsafe"

	"golang.org/x/sys/windows"
	"golang.org/x/sys/windows/registry"
)

func reg(sub, key string) string {
	h, e := registry.OpenKey(registry.LOCAL_MACHINE, sub, registry.QUERY_VALUE)
	if e != nil {
		return ""
	}
	defer h.Close()
	s, _, _ := h.GetStringValue(key)
	return clean(s)
}

func scan() (inventory, error) {
	var i inventory
	i.Arch = runtime.GOARCH
	var firmware uint32
	ft := windows.NewLazySystemDLL("kernel32.dll").NewProc("GetFirmwareType")
	if ft.Find() == nil {
		if ok, _, _ := ft.Call(uintptr(unsafe.Pointer(&firmware))); ok != 0 {
			i.Firmware = map[uint32]string{1: "Legacy", 2: "UEFI"}[firmware]
		}
	}
	if k, err := registry.OpenKey(registry.LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Control\\SecureBoot\\State", registry.QUERY_VALUE); err == nil {
		if v, _, e := k.GetIntegerValue("UEFISecureBootEnabled"); e == nil {
			i.SecureBoot = map[uint64]string{0: "Off", 1: "On"}[v]
		}
		k.Close()
	}
	get := func(k string) string { return reg("HARDWARE\\DESCRIPTION\\System\\BIOS", k) }
	i.Model = model(get("SystemManufacturer"), get("SystemProductName"), get("SystemVersion"), get("BaseBoardProduct"))
	i.CPU = reg("HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString")
	i.BIOS = get("BIOSVersion")
	ver := windows.RtlGetVersion()
	i.OS = fmt.Sprintf("Windows %d (build %d)", ver.MajorVersion, ver.BuildNumber)
	if ver.MajorVersion == 10 && ver.BuildNumber >= 22000 {
		i.OS = fmt.Sprintf("Windows 11 (build %d)", ver.BuildNumber)
	}
	var kib uint64
	fn := windows.NewLazySystemDLL("kernel32.dll").NewProc("GetPhysicallyInstalledSystemMemory")
	if fn.Find() == nil {
		ok, _, _ := fn.Call(uintptr(unsafe.Pointer(&kib)))
		if ok != 0 {
			i.Memory = memory(kib / 1024)
		}
	}
	devs, err := windows.SetupDiGetClassDevsEx(nil, "", 0, windows.DIGCF_ALLCLASSES|windows.DIGCF_PRESENT, 0, "")
	if err != nil {
		return i, err
	}
	defer devs.Close()
	// Some Bluetooth and integrated controls only appear as HID endpoints.
	// Prefer their physical USB parent when both are present.
	var hid []device
	usbParents := make(map[string]bool)
	for n := 0; ; n++ {
		di, e := devs.EnumDeviceInfo(n)
		if errors.Is(e, windows.ERROR_NO_MORE_ITEMS) {
			break
		}
		if e != nil {
			return i, e
		}
		property := func(k windows.SPDRP) []string {
			v, _ := devs.DeviceRegistryProperty(di, k)
			switch x := v.(type) {
			case []string:
				return x
			case string:
				return []string{x}
			}
			return nil
		}
		ids := property(windows.SPDRP_HARDWAREID)
		if len(ids) == 0 {
			continue
		}
		bus, _, _ := strings.Cut(strings.ToUpper(ids[0]), "\\")
		switch bus {
		case "PCI", "USB", "HDAUDIO", "INTELAUDIO", "ACPI", "HID":
		default:
			continue
		}
		group := first(property(windows.SPDRP_CLASS)...)
		desc := first(property(windows.SPDRP_DEVICEDESC)...)
		if bus == "PCI" {
			desc = first(first(property(windows.SPDRP_FRIENDLYNAME)...), desc)
		}
		compatibility := strings.Join(property(windows.SPDRP_COMPATIBLEIDS), " ")
		if d, ok := pnp(ids[0], compatibility, group, desc); ok {
			if d.Bus == "HID" {
				hid = append(hid, d)
				continue
			}
			if d.Bus == "USB" {
				usbParents[d.ID] = true
			}
			i.add(d)
		}
	}
	for _, d := range hid {
		if !usbParents[d.ID] {
			i.add(d)
		}
	}
	if len(i.Devices) == 0 {
		return i, errors.New("Windows reported no accessible hardware IDs")
	}
	return i, nil
}

func launch(url string) error {
	p, err := windows.UTF16PtrFromString(url)
	if err != nil {
		return err
	}
	return windows.ShellExecute(0, windows.StringToUTF16Ptr("open"), p, nil, nil, windows.SW_SHOWNORMAL)
}
func alert(text string) {
	windows.MessageBox(0, windows.StringToUTF16Ptr(text), windows.StringToUTF16Ptr("Anathema Hardware Check"), windows.MB_OK|windows.MB_ICONINFORMATION)
}
