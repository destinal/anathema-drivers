// SPDX-License-Identifier: MIT
package main

import (
	"slices"
	"strconv"
	"strings"
)

const (
	matched  = "Matched"
	progress = "In progress"
	gap      = "Needs work"
	review   = "Review"
)

func asHex(s string) uint64 { v, _ := strconv.ParseUint(s, 16, 32); return v }
func packed(id string) uint64 {
	vendor, product, _ := strings.Cut(id, ":")
	return asHex(product)<<16 | asHex(vendor)
}

// IOKit packs PCI IDs in little-endian register order. A vendor mask or
// class mask may select a generic service. Neither singles out a device.
func matchWords(words string, id uint64, defaultMask uint64) (ok, exact bool) {
	if words == "" {
		return true, false
	}
	for _, item := range strings.Fields(words) {
		val, mask, hasMask := strings.Cut(item, "&")
		num, e := strconv.ParseUint(val, 0, 32)
		if e != nil {
			continue
		}
		m := defaultMask
		if hasMask {
			m, e = strconv.ParseUint(mask, 0, 32)
			if e != nil {
				continue
			}
		}
		if id&m == num&m {
			ok = true
			if m == 0xffffffff {
				return true, true
			}
		}
	}
	return
}
func (q rule) weight(d device) int {
	switch d.Bus {
	case "PCI":
		if q.PCI == "" && q.Code == "" {
			return 0
		}
		if q.Code != "" && d.Code == "" {
			return 0
		}
		if q.Sub != "" && d.Sub == "" {
			return 0
		}
		if yes, _ := matchWords(q.Code, asHex(d.Code)<<8|asHex(d.Rev), 0xffffff00); !yes {
			return 0
		}
		if yes, _ := matchWords(q.Sub, packed(d.Sub), 0xffffffff); !yes {
			return 0
		}
		yes, exact := matchWords(q.PCI, packed(d.ID), 0xffffffff)
		if !yes {
			return 0
		}
		if !exact {
			return 1
		}
	case "USB":
		if !slices.Contains(q.USB, d.ID) || q.Rev != "" && q.Rev != d.Rev {
			return 0
		}
		// Its manifest lists the family, but the dock kext also gates on bcdDevice.
		if q.Path == "drivers/x870-dock/driver.json" {
			return 0
		}
	case "ACPI":
		if !slices.Contains(q.ACPI, d.ID) {
			return 0
		}
	default:
		return 0
	}
	if q.Kind == "optional" {
		return 2
	}
	if q.Driver == "AnathemaAccel" || q.Driver == "AnathemaFB" {
		return 1
	}
	return 3
}

func (c catalog) check(d device) finding {
	if f, ok := c.Policy.nvidia(d); ok {
		return f
	}
	f := finding{device: d, Status: review, Link: repoURL + "/tree/" + c.SHA}
	var candidates []rule
	best := 0
	for _, q := range c.Rules {
		score := q.weight(d)
		if score == 3 && c.Policy.limit(q.Driver, d) != "" {
			score = 2
		}
		if score == 0 || score < best {
			continue
		}
		if score > best {
			candidates = nil
			best = score
		}
		candidates = append(candidates, q)
	}
	var names []string
	for _, q := range candidates {
		if !slices.Contains(names, q.Driver) {
			names = append(names, q.Driver)
		}
	}
	if best > 0 {
		f.Link = repoURL + "/blob/" + c.SHA + "/" + candidates[0].Path
		f.Driver = names[0]
	}
	switch best {
	case 3:
		f.Status = matched
		f.Why = "The driver lists this hardware ID. A matching ID alone cannot confirm that the device works."
		if len(names) > 1 {
			f.Why = "These drivers list this ID: " + strings.Join(names, ", ") + ". The installed build determines which one can load."
		}
		f.Next = "Check that Anathema loads the driver and the device works on this machine."
		switch d.Category {
		case network:
			f.Next = "Check the firmware, then confirm that the adapter can connect and transfer data."
		case graphics:
			f.Next = "Verify display output and accelerated drawing separately on this GPU."
		}
		if f.Driver == "AnathemaBTFirmware" {
			f.Next = "This driver loads firmware. Check Bluetooth discovery and pairing separately."
		}
		return f
	case 2:
		f.Status = progress
		if candidates[0].Kind != "optional" {
			if reason := c.Policy.limit(f.Driver, d); reason != "" {
				f.Why = reason
				f.Link = c.Policy.link("kexts.json")
				f.Next = "Check the installer’s driver list and confirm support in the exact build you plan to use."
				return f
			}
		}
		f.Why = "The repository lists an optional driver or probe for this hardware."
		f.Next = "Check the build requirements and what the optional driver actually implements."
		if d.Bus == "USB" && d.ID == "0bda:8153" {
			f.Why = "The dock driver can select Ethernet mode on revision 3100 at USB high speed."
			f.Next = "Verify USB enumeration, the CDC ECM interface and a wired transfer on the dock."
		}
		return f
	case 1:
		f.Why = "Only a broad class or family rule matched: " + strings.Join(names, ", ") + "."
		f.Next = "Confirm that this model attaches and functions in Anathema."
	default:
		f.Why = "No specific entry appeared in the checked driver files."
		f.Next = "Check the base operating system for a built-in driver before requesting a new one."
	}
	if f, ok := research(d, f); ok {
		return f
	}
	switch d.Category {
	case graphics:
		f.Status = gap
		f.Why += " No device-specific accelerator was identified."
		f.Next = "Check the GPU revision against the accelerator driver. A framebuffer alone does not confirm acceleration."
	case network:
		if d.Bus == "PCI" && best == 0 {
			f.Status = gap
			f.Next = "Check the exact chipset and firmware requirements. Share this ID with the network driver team."
		}
		if d.Bus == "USB" && d.ID == "0bda:8153" {
			f.Next = "The optional X870 Ethernet mode switch requires revision 3100. Check the adapter revision and USB mode."
		}
	case usb:
		if d.Bus == "PCI" && d.Code == "0c0340" {
			f.Status = gap
			f.Next = "Verify router power and USB4 tunneling. A working USB 3 controller does not establish USB4 support."
		} else if d.Bus == "PCI" {
			f.Next = "Check the host controller and whether a device appears when plugged in. A port map alone cannot drive USB."
		}
	case audio:
		f.Next = "Confirm playback, the correct audio output and microphone input on this board."
	case storage:
		f.Next = "Check whether the base system detects this controller and its drives."
	case input:
		f.Next = "Check basic input first, then the extra buttons or gestures you use."
	}
	return f
}

// These opt-in results describe separate public work. They never turn a
// family ID into an exact driver match. New catalog entries win above.
func research(d device, f finding) (finding, bool) {
	if d.Bus != "PCI" {
		return f, false
	}
	issue := ""
	switch d.ID {
	case "1002:744c":
		issue = "179"
		f.Driver = "AnathemaRadeon"
		f.Why = "The Radeon research covers a specific Navi 31 board. Several RX 7900 models share this PCI ID."
		f.Next = "Confirm the board and revision before using the XTX display work."
		if d.Sub == "1eae:7901" && d.Rev == "c8" {
			f.Why = "This board matches the RX 7900 XTX used for accelerated desktop output in a passthrough VM."
			f.Next = "Verify native boot, monitor resolution and refresh rate on this board."
			f.Status = progress
		}
	case "1002:13c0":
		issue = "180"
		f.Driver = "AnathemaRadeon"
		f.Why = "The 610M work covers a specific integrated GPU profile."
		f.Next = "Confirm this board and revision against the 610M profile."
		if d.Sub == "1043:8877" && d.Rev == "c2" {
			f.Why = "This board matches the 610M used for accelerated drawing in a VM."
			f.Next = "Verify physical display output and acceleration during a native boot."
			f.Status = progress
		}
	case "14c3:7925", "14c3:0717":
		issue = "182"
		f.Driver = "AnathemaWiFi"
		f.Status = progress
		f.Why = "The MT7925 work uses optional firmware and initially targets 2.4 and 5 GHz at 20 MHz."
		f.Next = "Verify firmware startup, a scan, a connection and real traffic on this adapter."
	case "1b21:2426":
		issue = "181"
		f.Driver = "X870 dock"
		f.Why = "The optional xHCI profile targets subsystem 1b21:2421, class 0c0330. The USB4 router is separate."
		f.Next = "Confirm the exact controller profile, then check hub and dock enumeration."
		if d.Sub == "1b21:2421" && d.Code == "0c0330" {
			f.Status = progress
		}
	case "1b21:2425":
		issue = "181"
		f.Status = gap
		f.Driver = ""
		f.Why = "The X870 change targets the USB 3.2 controller. This USB4 router still lacks a matching driver entry."
		f.Next = "Check router power and USB4 tunneling separately from the dock’s USB ports."
	default:
		return f, false
	}
	f.Link = repoURL + "/pull/" + issue
	return f, true
}
