// SPDX-License-Identifier: MIT
package main

import (
	"regexp"
	"strconv"
	"strings"
)

// This is versioned release guidance, not a benchmark. Never infer shipped
// performance from the tip of the development tree. Review these statements
// against the linked installer release before updating referenceVersion.
type observation struct{ Label, Level, Text string }
type assessment struct {
	Version, Source   string
	Performance, Boot []observation
}

var memSize = regexp.MustCompile("(?i)^([0-9]{1,6}(?:[.][0-9]+)?) *(GiB|GB|MiB|MB)$")

func ramGB(s string) float64 {
	p := memSize.FindStringSubmatch(strings.TrimSpace(s))
	if p == nil {
		return 0
	}
	n, _ := strconv.ParseFloat(p[1], 64)
	if strings.HasPrefix(strings.ToUpper(p[2]), "M") {
		n /= 1024
	}
	return n
}
func outlook(r report) assessment {
	a := assessment{Version: referenceVersion, Source: releaseHome + "/tag/installer-v" + referenceVersion}
	add := func(label, level, text string) {
		a.Performance = append(a.Performance, observation{label, level, text})
	}
	check := func(label, level, text string) { a.Boot = append(a.Boot, observation{label, level, text}) }
	cpu := strings.ToLower(r.Machine.CPU)
	ram := ramGB(r.Machine.Memory)
	var xhci, xtx, granite, mt7925, ax210, wired, storageSeen, displaySeen bool
	for _, d := range r.Devices {
		displaySeen = displaySeen || d.Category == graphics
		storageSeen = storageSeen || d.Category == storage
		if d.Bus != "PCI" {
			continue
		}
		xhci = xhci || d.Code == "0c0330"
		wired = wired || d.Code == "020000" || d.ID == "10ec:8125" || d.ID == "8086:15fb"
		xtx = xtx || d.ID == "1002:744c" && d.Sub == "1eae:7901" && d.Rev == "c8"
		granite = granite || d.ID == "1002:13c0" && d.Sub == "1043:8877" && d.Rev == "c2"
		mt7925 = mt7925 || d.ID == "14c3:7925" || d.ID == "14c3:0717"
		ax210 = ax210 || d.ID == "8086:2725"
	}
	add("Desktop", "Limited", "The release uses software graphics. Expect slower window movement, video and games. Apps that require GPU acceleration may fail.")
	if !displaySeen {
		add("Display", "Check", "This report does not identify a graphics adapter. Confirm the display connection before testing.")
	}
	if xtx {
		add("RX 7900 XTX", "Experimental", "PR #179 tested this board in a VM at about 60 Hz. Native output, 144 Hz and game performance remain unverified.")
	}
	if granite {
		add("Radeon 610M", "Experimental", "PR #180 demonstrated accelerated drawing in a VM on this board. Physical monitor output still needs confirmation.")
	}
	switch {
	case ram == 0:
		add("Memory", "Check", "RAM was not reported. Check for at least 4 GB, preferably 8 GB or more.")
	case ram < 4:
		add("Memory", "Check", "Less than 4 GiB is visible. Confirm installed memory before booting. Reserved memory may reduce this reading.")
	case ram < 8:
		add("Memory", "Limited", "At least 4 GiB is visible. Leave room for the OS and keep fewer apps open.")
	default:
		add("Memory", "Ready", "At least 8 GiB is visible, meeting the recommended amount.")
	}
	if mt7925 {
		add("MT7925 Wi-Fi", "Limited", "Installer 0.1.5 omits this adapter. PR #182 targets 2.4 or 5 GHz at 20 MHz with separate firmware. Have Ethernet or USB tethering ready.")
	}
	if ax210 {
		add("AX210 Wi-Fi", "Check", "This adapter is listed. Network speed and router compatibility vary. Keep a wired option for installation.")
	}
	if !mt7925 && !ax210 {
		add("Network", "Check", "Wi-Fi can be slow during setup. Have Ethernet or USB tethering available.")
	}
	add("Setup time", "Estimate", "Allow one to three hours for installation. Plan for about 10 GB of downloads on the target PC.")
	switch r.Machine.Arch {
	case "amd64", "x86_64":
		check("Architecture", "Ready", "64-bit x86 detected.")
	case "":
		check("Architecture", "Check", "Confirm a 64-bit x86 processor.")
	default:
		check("Architecture", "Blocked", "This image requires an x86-64 PC. Check the intended target.")
	}
	switch {
	case strings.Contains(cpu, "ryzen"):
		check("Processor", "Experimental", "Ryzen support is experimental. Keep a fallback boot option.")
	case strings.Contains(cpu, "atom") || strings.Contains(cpu, "celeron") || strings.Contains(cpu, "pentium"):
		check("Processor", "Limited", "The release notes flag low-power Intel processors as unlikely to boot.")
	default:
		check("Processor", "Check", "Intel generations 4 through 10 have the strongest results. Check your specific CPU in the release notes.")
	}
	switch r.Machine.Firmware {
	case "UEFI":
		check("Boot mode", "Ready", "This system started in UEFI mode.")
	case "Legacy":
		check("Boot mode", "Check", "The current session used legacy BIOS. Confirm UEFI support on the target PC.")
	default:
		check("Boot mode", "Check", "Confirm the target PC supports UEFI startup.")
	}
	switch r.Machine.SecureBoot {
	case "On":
		check("Secure Boot", "Blocked", "Secure Boot is enabled. This release requires it off. Review recovery options before changing any firmware settings.")
	case "Off":
		check("Secure Boot", "Ready", "Secure Boot was reported off.")
	default:
		check("Secure Boot", "Check", "This release requires Secure Boot off. Check your recovery options before changing firmware settings.")
	}
	check("Resize BAR", "Check", "The release requires Resize BAR off. Verify the firmware setting manually.")
	if ram >= 4 {
		check("Memory", "Ready", "At least 4 GiB is visible.")
	} else {
		check("Memory", "Check", "Confirm the 4 GB minimum. The OS may report less than installed RAM.")
	}
	if xhci {
		check("USB 3", "Detected", "An xHCI controller is present. Bring a wired keyboard and mouse.")
	} else {
		check("USB 3", "Check", "Confirm USB 3 support for input devices. A report can omit the controller class.")
	}
	if wired {
		check("Ethernet", "Detected", "An Ethernet controller is visible. Test connectivity in the installer.")
	} else {
		check("Internet", "Check", "Arrange a supported network connection for the online installer.")
	}
	disk := "Confirm a separate target drive. "
	if storageSeen {
		disk = "A storage controller is listed. Free space has not been checked. "
	}
	check("Install target", "Check", disk+"Use a spare 120 GB drive or at least 114 GB of unused space. Back up important data first.")
	return a
}

func writeAssessment(a assessment, line func(string, ...any)) {
	line("")
	line("PERFORMANCE AND BOOT CHECK | Anathema %s", a.Version)
	line("Reference: %s", a.Source)
	line("Estimates only. Development drivers can differ from the released installer.")
	for _, o := range a.Performance {
		line("- %s (%s) %s", o.Label, o.Level, o.Text)
	}
	line("Before booting")
	for _, o := range a.Boot {
		line("- %s (%s) %s", o.Label, o.Level, o.Text)
	}
}
