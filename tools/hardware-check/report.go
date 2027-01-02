// SPDX-License-Identifier: MIT
package main

import (
	"encoding/binary"
	"errors"
	"fmt"
	"regexp"
	"strconv"
	"strings"
	"unicode/utf16"
)

func plaintext(r report) string {
	var b strings.Builder
	line := func(format string, v ...any) { fmt.Fprintf(&b, format+"\r\n", v...) }
	line("Anathema Hardware Check %s", version)
	handoff(r, line)
	line("System: %s", r.Machine.Model)
	for _, field := range [][2]string{{"CPU", r.Machine.CPU}, {"RAM", r.Machine.Memory}, {"OS", r.Machine.OS}, {"BIOS", r.Machine.BIOS}, {"Architecture", r.Machine.Arch}, {"Firmware", r.Machine.Firmware}, {"SecureBoot", r.Machine.SecureBoot}} {
		if field[1] != "" {
			line("%s: %s", field[0], field[1])
		}
	}
	writeAssessment(r.Assessment, line)
	line("")
	line("Driver list: %s/tree/%s (%s)", r.Repo, r.SHA, r.Date)
	line("Installer policy: %s/tree/%s/%s (0.2.0 development)", coreURL, r.PolicySHA, corePath)
	line("")
	counts := map[string]int{}
	for _, d := range r.Devices {
		counts[d.Status]++
	}
	line("Devices %d  |  Needs work %d  |  In progress %d  |  Matched %d  |  Review %d", len(r.Devices), counts[gap], counts[progress], counts[matched], counts[review])
	line("Matches reflect driver entries. Only a test in Anathema can confirm operation.")
	line("Review includes class drivers and devices the base OS may already handle.")
	last := ""
	for _, d := range r.Devices {
		if last != d.Category {
			line("")
			line("== %s ==", d.Category)
			last = d.Category
		}
		line("[%s] %s", d.Status, d.Name)
		info := []string{d.Bus + " " + d.ID}
		for _, v := range [][2]string{{"sub", d.Sub}, {"rev", d.Rev}, {"class", d.Code}, {"slot", d.Slot}} {
			if v[1] != "" {
				info = append(info, v[0]+" "+v[1])
			}
		}
		if d.Details != "" {
			info = append(info, d.Details)
		}
		line("  %s", strings.Join(info, " | "))
		if d.Driver != "" {
			line("  Driver: %s", d.Driver)
		}
		if d.Status == gap || d.Status == progress || strings.Contains(d.Link, "/pull/") || strings.HasPrefix(d.Link, coreURL+"/blob/") {
			line("  %s", d.Why)
			line("  Next: %s", d.Next)
			if strings.Contains(d.Link, "/pull/") || strings.HasPrefix(d.Link, coreURL+"/blob/") {
				line("  %s", d.Link)
			}
		}
	}
	return b.String()
}

const maxReport = 1 << 20

var linuxPCI = regexp.MustCompile("(?i)^([0-9a-f]{4}:[0-9a-f]{2}:[0-9a-f]{2}[.][0-7]) 0x([0-9a-f]{6}) 0x([0-9a-f]{4}):0x([0-9a-f]{4}) 0x([0-9a-f]{4}):0x([0-9a-f]{4}) 0x([0-9a-f]{2})(?: [a-z0-9_.-]+)?$")
var linuxUSB = regexp.MustCompile("(?i)^([0-9.-]+) ([0-9a-f]{4}:[0-9a-f]{4}) ([0-9a-f]{4}|[?]) ([0-9.]+|[?])$")
var reportRow = regexp.MustCompile("^\\[(?:Matched|Review|Needs work|In progress)\\] (.+)$")
var slotRE = regexp.MustCompile("(?i)^(?:[a-f0-9]{4}:[a-f0-9]{2}:[a-f0-9]{2}\\.[0-7]|[0-9.-]{1,24}|win-[0-9]+)$")

func parseRow(line, name, cat string) (device, bool) {
	values := strings.Split(line, " | ")
	p := strings.Fields(values[0])
	if len(p) != 2 {
		return device{}, false
	}
	switch p[0] {
	case "PCI", "USB", "ACPI", "HID", "Audio":
	default:
		return device{}, false
	}
	d := device{Name: name, Category: cat, Bus: p[0], ID: p[1]}
	for _, value := range values[1:] {
		k, v, _ := strings.Cut(value, " ")
		switch k {
		case "sub":
			d.Sub = v
		case "rev":
			d.Rev = v
		case "class":
			d.Code = v
		case "slot":
			if slotRE.MatchString(v) {
				d.Slot = v
			}
		default:
			d.Details = value
		}
	}
	return d, true
}
func decoded(data []byte) string {
	if len(data) > 1 && (data[0] == 0xff && data[1] == 0xfe || data[0] == 0xfe && data[1] == 0xff) {
		var order binary.ByteOrder = binary.LittleEndian
		if data[0] == 0xfe {
			order = binary.BigEndian
		}
		encoded := make([]uint16, 0, len(data)/2)
		for j := 2; j+1 < len(data); j += 2 {
			encoded = append(encoded, order.Uint16(data[j:]))
		}
		return string(utf16.Decode(encoded))
	}
	return strings.TrimPrefix(string(data), "\ufeff")
}

// Read only the recognized fields in our text reports, the short volunteer
// inventory and hwprobe v1. Imported driver verdicts are always recalculated.
func parseReport(data []byte) (inventory, error) {
	i := inventory{Imported: true}
	if len(data) > maxReport {
		return i, errors.New("choose a text report smaller than 1 MiB")
	}
	text := decoded(data)
	fields := map[string]string{}
	section := ""
	hwprobe := strings.HasPrefix(text, "# anathema hwprobe 1")
	own := strings.HasPrefix(text, "Anathema Hardware Check ")
	pending, cat := "", ""
	meta := map[string]string{}
	finish := func() {
		typ, pos, _ := strings.Cut(section, " ")
		if !slotRE.MatchString(pos) {
			pos = ""
		}
		switch typ {
		case "system":
			meta = fields
			i.CPU = clean(meta["cpu"])
			i.BIOS = clean(meta["bios_version"])
			i.OS = clean(meta["source"])
			kib, _ := strconv.ParseUint(meta["memory_kib"], 10, 64)
			i.Memory = memory(kib / 1024)
		case "pci":
			i.add(device{Bus: "PCI", Slot: pos, ID: pair(fields["vendor"], fields["device"]), Sub: pair(fields["subsystem_vendor"], fields["subsystem_device"]), Rev: fields["revision"], Code: fields["class"]})
		case "usb":
			i.add(device{Bus: "USB", Slot: pos, ID: pair(fields["vendor"], fields["product"]), Rev: fields["bcd_device"], Code: fields["class"]})
		}
	}
	for _, raw := range strings.Split(text, "\n") {
		line := strings.TrimSpace(raw)
		if len(line) > 1024 || line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		if len(i.Devices) >= 2048 {
			return i, errors.New("this report contains too many devices")
		}
		if hwprobe {
			if strings.HasPrefix(line, "[") && strings.HasSuffix(line, "]") {
				finish()
				section = line[1 : len(line)-1]
				fields = map[string]string{}
			} else if k, v, ok := strings.Cut(line, "="); ok {
				fields[k] = v
			}
			continue
		}
		if own {
			if strings.HasPrefix(line, "== ") {
				cat = strings.Trim(line, "= ")
				continue
			}
			if m := reportRow.FindStringSubmatch(line); m != nil {
				pending = m[1]
				continue
			}
			if pending != "" {
				if d, ok := parseRow(line, pending, cat); ok {
					i.add(d)
				}
				pending = ""
				continue
			}
		}
		key, v, _ := strings.Cut(line, " ")
		v = clean(v)
		switch key {
		case "System:":
			i.Model = v
		case "BIOS:", "bios_version":
			i.BIOS = v
		case "OS:":
			i.OS = v
		case "CPU:", "CPU":
			i.CPU = v
		case "Architecture:":
			i.Arch = v
		case "SecureBoot:":
			i.SecureBoot = v
		case "Firmware:":
			i.Firmware = v
		case "RAM:":
			i.Memory = v
		case "RAM":
			if t, ok := strings.CutPrefix(v, "MiB "); ok {
				m, _ := strconv.ParseUint(t, 10, 64)
				i.Memory = memory(m)
			}
		case "sys_vendor", "product_name", "product_version", "board_name":
			meta[key] = v
		}
		if own {
			continue
		}
		if m := linuxPCI.FindStringSubmatch(line); m != nil {
			i.add(device{Bus: "PCI", Slot: m[1], Code: m[2], ID: pair(m[3], m[4]), Sub: pair(m[5], m[6]), Rev: m[7]})
		} else if m := linuxUSB.FindStringSubmatch(line); m != nil {
			i.add(device{Bus: "USB", Slot: m[1], ID: m[2], Rev: m[3]})
		} else if d, ok := pnp(line, "", key, ""); ok {
			i.add(d)
		}
	}
	if hwprobe {
		finish()
	}
	if len(i.Devices) == 0 {
		return i, errors.New("no hardware IDs found. Open an Anathema Hardware Check, volunteer inventory or hwprobe text report")
	}
	if i.Model == "" {
		i.Model = model(meta["sys_vendor"], meta["product_name"], meta["product_version"], meta["board_name"])
	}
	return i, nil
}
