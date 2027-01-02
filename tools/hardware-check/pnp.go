// SPDX-License-Identifier: MIT
package main

import (
	"regexp"
	"strings"
)

var pciRE = regexp.MustCompile("(?i)\\bPCI\\\\VEN_([0-9A-F]{4})&DEV_([0-9A-F]{4})(?:&SUBSYS_([0-9A-F]{4})([0-9A-F]{4}))?(?:&REV_([0-9A-F]{2}))?")
var classRE = regexp.MustCompile("(?i)\\bCC_([0-9A-F]{6})")
var usbRE = regexp.MustCompile("(?i)\\b(USB|HID)\\\\VID_([0-9A-F]{4})&PID_([0-9A-F]{4})(?:&REV_([0-9A-F]{4}))?")
var usbClassRE = regexp.MustCompile("(?i)USB\\\\Class_([0-9a-f]{2})")
var soundRE = regexp.MustCompile("(?i)\\b(?:HDAUDIO|INTELAUDIO)\\\\FUNC_[0-9A-F]{2}&VEN_([0-9A-F]{4})&DEV_([0-9A-F]{4})")
var powerRE = regexp.MustCompile("(?i)\\bACPI\\\\(?:VEN_([0-9A-Z]{3,4})&DEV_([0-9A-F]{4})|([A-Z][0-9A-Z]{5,8}))(?:\\s|$|&)")

func usefulACPI(id string) bool {
	if _, ok := hints["ACPI "+id]; ok {
		return true
	}
	for _, prefix := range []string{"AMDI", "AMD0", "ELAN", "SYNA", "PNP03", "PNP0F", "PNP0C50", "INT34", "INTC10", "TPD0"} {
		if strings.HasPrefix(id, prefix) {
			return true
		}
	}
	return false
}
func pnp(id, compat, group, name string) (device, bool) {
	d := device{Name: name}
	switch strings.ToLower(group) {
	case "display":
		d.Category = graphics
	case "net", "bluetooth":
		d.Category = network
	case "media", "audioendpoint":
		d.Category = audio
	case "usb", "usbdevice":
		d.Category = usb
	case "keyboard", "mouse", "hidclass":
		d.Category = input
	case "scsiadapter", "hdc", "diskdrive", "sdhost":
		d.Category = storage
	}
	if m := pciRE.FindStringSubmatch(id); m != nil {
		d.Bus = "PCI"
		d.ID = pair(m[1], m[2])
		d.Sub = pair(m[4], m[3])
		d.Rev = m[5]
		if c := classRE.FindStringSubmatch(id + " " + compat); c != nil {
			d.Code = c[1]
		}
	} else if m := usbRE.FindStringSubmatch(id); m != nil {
		if strings.Contains(strings.ToUpper(id), "&MI_") {
			return d, false
		}
		d.Bus = strings.ToUpper(m[1])
		d.ID = pair(m[2], m[3])
		d.Rev = m[4]
		if c := usbClassRE.FindStringSubmatch(compat); c != nil {
			d.Code = c[1]
		}
	} else if m := soundRE.FindStringSubmatch(id); m != nil {
		d.Bus = "Audio"
		d.ID = pair(m[1], m[2])
		d.Name = first(name, "HD Audio codec")
	} else if m := powerRE.FindStringSubmatch(id); m != nil {
		d.Bus = "ACPI"
		d.ID = strings.ToUpper(m[1] + m[2] + m[3])
		if !usefulACPI(d.ID) {
			return d, false
		}
	} else {
		return d, false
	}
	return d, true
}
