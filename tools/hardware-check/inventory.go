// SPDX-License-Identifier: MIT
package main

import (
	"fmt"
	"regexp"
	"slices"
	"strings"
	"unicode"
)

type machine struct {
	Model, CPU, Memory, OS, BIOS, Arch, Firmware, SecureBoot string
}
type inventory struct {
	machine
	Devices  []device
	Imported bool
}
type device struct {
	Bus, ID, Sub, Rev, Code       string
	Name, Category, Slot, Details string
}
type finding struct {
	device
	Status, Driver, Why, Next, Link string
}
type report struct {
	Machine                                           machine
	Devices                                           []finding
	SHA, Date, Branch, Repo, Version, Text, PolicySHA string
	Imported, Static, Offline                         bool
	Assessment                                        assessment
}

const (
	graphics = "Graphics"
	network  = "Network"
	audio    = "Audio"
	storage  = "Storage"
	usb      = "USB & docks"
	input    = "Input"
	system   = "System"
)

var categories = []string{graphics, network, usb, storage, audio, input, system}

var sensitive = regexp.MustCompile("(?i)(8S[0-9A-Z]{18,}|[0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12}|([0-9a-f]{2}[:-]){5}[0-9a-f]{2}|[[:alnum:]._%+-]+@[[:alnum:].-]+[.][a-z]{2,}|[0-9]{12,})")

func clean(s string) string {
	s = strings.Map(func(r rune) rune {
		if unicode.IsControl(r) || unicode.Is(unicode.Cf, r) {
			return ' '
		}
		return r
	}, s)
	s = strings.Join(strings.Fields(s), " ")
	s = sensitive.ReplaceAllString(s, "[omitted]")
	if len([]rune(s)) > 135 {
		s = string([]rune(s)[:135])
	}
	switch strings.ToLower(s) {
	case "to be filled by o.e.m.", "system version", "system product name", "default string", "not specified", "none", "unknown", "system manufacturer", "n/a", "oem", "base board product name":
		return ""
	}
	return s
}
func first(values ...string) string {
	for _, v := range values {
		if s := clean(v); s != "" {
			return s
		}
	}
	return ""
}
func model(maker, product, ver, board string) string {
	maker, product, ver, board = clean(maker), clean(product), clean(ver), clean(board)
	if strings.EqualFold(maker, "ASUSTeK COMPUTER INC.") {
		maker = "ASUS"
	}
	if strings.EqualFold(maker, "LENOVO") && ver != "" && strings.Contains(strings.ToLower(ver), "think") {
		product = ver
	}
	if product == "TUF GAMING X870-PLUS WIFI" || product == "" && board == "TUF GAMING X870-PLUS WIFI" {
		product = "TUF Gaming X870-Plus WiFi"
	}
	x := first(product, board, ver)
	if strings.HasPrefix(strings.ToLower(x), strings.ToLower(maker)) {
		return x
	}
	return first(maker+" "+x, "Computer")
}
func memory(mib uint64) string {
	if mib == 0 {
		return ""
	}
	return strings.TrimSuffix(fmt.Sprintf("%.1f", float64(mib)/1024), ".0") + " GiB"
}
func hexID(v string, n int) string {
	s := strings.TrimPrefix(strings.ToLower(strings.TrimSpace(v)), "0x")
	if len(s) != n || strings.Trim(s, "0123456789abcdef") != "" {
		return ""
	}
	return s
}
func pair(a, b string) string {
	a, b = hexID(a, 4), hexID(b, 4)
	if a == "" || b == "" || a == "0000" && b == "0000" {
		return ""
	}
	return a + ":" + b
}
func prefix(s string, n int) string {
	if len(s) < n {
		return ""
	}
	return s[:n]
}
func kind(d device) string {
	if d.Bus == "PCI" {
		switch prefix(d.Code, 4) {
		case "0c03":
			return usb
		case "0805":
			return storage
		}
		switch prefix(d.Code, 2) {
		case "01":
			return storage
		case "02":
			return network
		case "03":
			return graphics
		case "04":
			return audio
		case "09":
			return input
		}
	}
	if slices.Contains(categories, d.Category) {
		return d.Category
	}
	switch d.Bus {
	case "Audio":
		return audio
	case "HID":
		return input
	case "USB":
		switch d.Code {
		case "01":
			return audio
		case "03":
			return input
		case "02", "0a", "e0":
			return network
		case "08":
			return storage
		}
		return usb
	}
	return system
}

// Human-readable fallbacks for common IDs in short reports. They do not
// determine driver status. Shared PCI IDs intentionally use a family name.
var hints = map[string][2]string{
	"PCI 10de:2484": {"NVIDIA GeForce RTX 3070", graphics},
	"PCI 10de:2d04": {"NVIDIA GeForce RTX 5060 Ti", graphics},
	"PCI 8086:a7a8": {"Intel Raptor Lake laptop graphics", graphics},
	"PCI 1002:744c": {"AMD Navi 31 · Radeon RX 7900 series", graphics},
	"PCI 1002:13c0": {"AMD Radeon 610M", graphics},
	"PCI 1002:ab30": {"AMD Navi 31 HDMI / DisplayPort audio", audio},
	"PCI 1002:1640": {"AMD Radeon HD Audio", audio},
	"PCI 1022:15e3": {"AMD Ryzen HD Audio", audio},
	"PCI 10ec:8125": {"Realtek RTL8125 2.5Gb Ethernet", network},
	"PCI 14c3:7925": {"MediaTek MT7925 Wi-Fi 7", network},
	"PCI 14c3:0717": {"MediaTek MT7925 family Wi-Fi", network},
	"PCI 1b21:2426": {"ASMedia ASM4242 USB 3.2 controller", usb},
	"PCI 1b21:2425": {"ASMedia ASM4242 USB4 router", usb},
	"PCI 8086:9a49": {"Intel Iris Xe · Tiger Lake", graphics},
	"PCI 8086:15fb": {"Intel I219-LM Gigabit Ethernet", network},
	"PCI 8086:15fc": {"Intel I219-V Gigabit Ethernet", network},
	"PCI 8086:15f9": {"Intel 500 Series Gigabit Ethernet", network},
	"PCI 8086:a0f0": {"Intel Tiger Lake Wi-Fi 6", network},
	"PCI 8086:2725": {"Intel Wi-Fi 6E AX210", network},
	"PCI 8086:2723": {"Intel Wi-Fi 6 AX200", network},
	"PCI 15b7:5030": {"WD Black SN850X NVMe SSD", storage},
	"USB 0b05:19af": {"ASUS Aura LED controller", usb},
	"USB 0781:55b1": {"SanDisk USB 3.2 flash drive", storage},
	"USB 1532:00b9": {"Razer Basilisk V3 X HyperSpeed", input},
	"USB 2109:2822": {"VIA Labs USB 2.0 hub", usb},
	"USB 2109:8822": {"VIA Labs USB Billboard device", usb},
	"USB 31b2:0111": {"KT USB Audio", audio},
	"USB 3554:fa09": {"Compx wireless receiver", input},
	"ACPI AMDI0010": {"AMD I²C controller", system},
	"ACPI AMDI0030": {"AMD GPIO controller", system},
	"USB 0bda:8153": {"Realtek RTL8153 USB Ethernet", network},
	"USB 13d3:3602": {"MediaTek Bluetooth adapter", network},
	"ACPI PNP0C50":  {"I²C input device", input},
	"ACPI PNP0C09":  {"Embedded controller", system},
	"ACPI PNP0C0A":  {"Control method battery", system},
	"ACPI PNP0A08":  {"PCI Express root bus", system},
	"ACPI PNP0A03":  {"PCI root bus", system},
}
var fallbackNames = map[string]string{"0600": "Host bridge", "0604": "PCI Express bridge", "0601": "ISA bridge", "0806": "IOMMU", "0300": "Display controller", "0302": "3D controller", "0200": "Ethernet controller", "0280": "Network adapter", "0403": "HD Audio controller", "0c03": "USB controller", "0c05": "SMBus controller", "0108": "NVMe controller", "0106": "SATA controller", "0805": "SD card controller"}
var acpiID = regexp.MustCompile("^[A-Z][A-Z0-9]{5,8}$")

func (i *inventory) add(d device) {
	if d.Bus == "ACPI" {
		d.ID = strings.ToUpper(d.ID)
		if !acpiID.MatchString(d.ID) {
			return
		}
	} else {
		a, b, _ := strings.Cut(d.ID, ":")
		d.ID = pair(a, b)
		if d.ID == "" {
			return
		}
	}
	if d.Bus == "PCI" {
		d.Rev = hexID(d.Rev, 2)
		d.Code = hexID(d.Code, 6)
		a, b, _ := strings.Cut(d.Sub, ":")
		d.Sub = pair(a, b)
	} else {
		d.Sub = ""
		d.Rev = hexID(d.Rev, 4)
		d.Code = hexID(d.Code, 2)
	}
	if h, ok := hints[d.Bus+" "+d.ID]; ok {
		if !i.Imported || d.Name == "" {
			d.Name = h[0]
		}
		d.Category = h[1]
	}
	if d.Bus == "PCI" && d.ID == "1002:744c" && d.Sub == "1eae:7901" && d.Rev == "c8" {
		d.Name = "AMD Radeon RX 7900 XTX"
	}
	if d.Bus == "PCI" && d.Name == "" {
		d.Name = fallbackNames[prefix(d.Code, 4)]
	}
	if d.Name == "" && d.Bus == "USB" {
		d.Name = map[string]string{"01": "USB audio device", "02": "USB communications device", "03": "USB input device", "08": "USB storage device", "09": "USB hub", "0e": "USB video device", "11": "USB Billboard device", "e0": "USB wireless controller"}[d.Code]
	}
	d.Name = first(d.Name, d.Bus+" device "+d.ID)
	d.Details = clean(d.Details)
	d.Slot = clean(d.Slot)
	d.Category = kind(d)
	i.Devices = append(i.Devices, d)
}
func analyze(i inventory, c catalog) report {
	r := report{Machine: i.machine, PolicySHA: c.Policy.Commit, Devices: []finding{}, SHA: c.SHA, Date: c.Date, Repo: repoURL, Branch: branch, Version: version, Imported: i.Imported}
	for _, d := range i.Devices {
		r.Devices = append(r.Devices, c.check(d))
	}
	slices.SortStableFunc(r.Devices, func(a, b finding) int {
		if a.Category != b.Category {
			return slices.Index(categories, a.Category) - slices.Index(categories, b.Category)
		}
		if a.Bus != b.Bus {
			return strings.Compare(a.Bus, b.Bus)
		}
		return 0
	})
	r.Assessment = outlook(r)
	r.Text = plaintext(r)
	return r
}
