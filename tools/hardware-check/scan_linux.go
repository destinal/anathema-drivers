// SPDX-License-Identifier: MIT
package main

import (
	"bufio"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
)

func read(root, file string) string {
	b, e := os.ReadFile(filepath.Join(root, file))
	if e != nil {
		return ""
	}
	return strings.TrimSpace(string(b))
}

func scan() (inventory, error) {
	get := func(key string) string { return read("/sys/class/dmi/id", key) }
	var i inventory
	i.Arch = runtime.GOARCH
	if st, err := os.Stat("/sys/firmware/efi"); err == nil && st.IsDir() {
		i.Firmware = "UEFI"
		if b, e := os.ReadFile("/sys/firmware/efi/efivars/SecureBoot-8be4df61-93ca-11d2-aa0d-00e098032b8c"); e == nil && len(b) == 5 {
			i.SecureBoot = map[byte]string{0: "Off", 1: "On"}[b[4]]
		}
	}
	i.Model = model(get("sys_vendor"), get("product_name"), get("product_version"), get("board_name"))
	i.BIOS = clean(get("bios_version"))
	i.OS = "Linux"
	for _, line := range strings.Split(read("/etc", "os-release"), "\n") {
		if v, ok := strings.CutPrefix(line, "PRETTY_NAME="); ok {
			i.OS = clean(strings.Trim(v, "\""))
			break
		}
	}
	for _, line := range strings.Split(read("/proc", "cpuinfo"), "\n") {
		k, v, _ := strings.Cut(line, ":")
		if strings.TrimSpace(k) == "model name" {
			i.CPU = clean(v)
			break
		}
	}
	for _, line := range strings.Split(read("/proc", "meminfo"), "\n") {
		if f := strings.Fields(line); len(f) > 1 && f[0] == "MemTotal:" {
			kib, _ := strconv.ParseUint(f[1], 10, 64)
			i.Memory = memory(kib / 1024)
			break
		}
	}
	for _, bus := range []string{"pci", "usb", "hdaudio", "acpi"} {
		base := "/sys/bus/" + bus + "/devices"
		entries, _ := os.ReadDir(base)
		for _, item := range entries {
			slot := item.Name()
			path := filepath.Join(base, slot)
			field := func(s string) string { return read(path, s) }
			var d device
			switch bus {
			case "pci":
				d = device{Bus: "PCI", Slot: slot, ID: pair(field("vendor"), field("device")), Sub: pair(field("subsystem_vendor"), field("subsystem_device")), Rev: field("revision"), Code: field("class")}
				if strings.HasPrefix(d.Code, "0x03") {
					if total, _ := strconv.ParseUint(field("mem_info_vram_total"), 10, 64); total != 0 {
						d.Details = memory(total>>20) + " VRAM"
					}
					if f := strings.Fields(field("resource")); len(f) >= 3 {
						start, _ := strconv.ParseUint(f[0], 0, 64)
						end, _ := strconv.ParseUint(f[1], 0, 64)
						if start > 0 && end > start && end-start >= 1<<20-1 {
							if d.Details != "" {
								d.Details += "  /  "
							}
							d.Details += fmt.Sprintf("%d MiB BAR0", (end-start+1)>>20)
						}
					}
				}
			case "usb":
				if strings.HasPrefix(slot, "usb") || strings.Contains(slot, ":") {
					continue
				}
				d = device{Bus: "USB", Slot: slot, ID: pair(field("idVendor"), field("idProduct")), Rev: field("bcdDevice"), Code: field("bDeviceClass")}
				if d.Code == "00" || d.Code == "ef" {
					set, _ := filepath.Glob(path + "/" + slot + ":*")
					if len(set) > 0 {
						d.Code = read(set[0], "bInterfaceClass")
					}
				}
				if s := field("speed"); s != "" {
					d.Details = s + " Mb/s"
				}
			case "hdaudio":
				id := hexID(field("vendor_id"), 8)
				if id == "" {
					continue
				}
				d = device{Bus: "Audio", ID: pair(id[:4], id[4:]), Name: first(field("vendor_name")+" "+field("chip_name"), "HD Audio codec")}
			case "acpi":
				d = device{Bus: "ACPI", ID: field("hid")}
				if !usefulACPI(d.ID) {
					continue
				}
			}
			i.add(d)
		}
	}
	if len(i.Devices) == 0 {
		return i, errors.New("no PCI or USB devices were visible in sysfs")
	}
	labels(&i, "PCI")
	labels(&i, "USB")
	return i, nil
}

// Use only the operating system's public device name tables. Reading
// arbitrary per-unit USB product strings could expose personalized names.
func labels(i *inventory, bus string) {
	need := map[string]bool{}
	for _, d := range i.Devices {
		if d.Bus == bus {
			need[d.ID] = true
		}
	}
	file := strings.ToLower(bus) + ".ids"
	for _, dir := range []string{"/usr/share/hwdata", "/usr/share/misc", "/usr/share/usb.ids.d", "/usr/share"} {
		f, err := os.Open(filepath.Join(dir, file))
		if err != nil {
			continue
		}
		defer f.Close()
		names := map[string]string{}
		vendor := ""
		brand := ""
		s := bufio.NewScanner(f)
		for s.Scan() {
			line := s.Text()
			if len(line) < 6 || line[0] == '#' || strings.HasPrefix(line, "\t\t") {
				continue
			}
			if line[0] != '\t' {
				vendor = hexID(line[:4], 4)
				brand = clean(line[4:])
				for _, t := range []string{" Corporation", " Co., Ltd.", " Inc.", " Semiconductor", " Technology", " ["} {
					brand, _, _ = strings.Cut(brand, t)
				}
				switch vendor {
				case "1002", "1022":
					brand = "AMD"
				case "10de":
					brand = "NVIDIA"
				case "8086":
					brand = "Intel"
				case "14c3":
					brand = "MediaTek"
				case "0bda", "10ec":
					brand = "Realtek"
				case "1b21":
					brand = "ASMedia"
				}
			} else if vendor != "" {
				k := vendor + ":" + line[1:5]
				if !need[k] {
					continue
				}
				v := clean(line[5:])
				if !strings.HasPrefix(strings.ToLower(v), strings.ToLower(brand)) {
					v = brand + " " + v
				}
				names[k] = clean(v)
			}
		}
		for n, d := range i.Devices {
			if _, known := hints[d.Bus+" "+d.ID]; known || d.Bus != bus {
				continue
			}
			if name := names[d.ID]; name != "" {
				i.Devices[n].Name = name
			}
		}
		return
	}
}
func launch(url string) error {
	if os.Getenv("DISPLAY") == "" && os.Getenv("WAYLAND_DISPLAY") == "" {
		return errors.New("no graphical session")
	}
	return exec.Command("xdg-open", url).Start()
}
func alert(text string) { fmt.Fprintln(os.Stderr, text) }
