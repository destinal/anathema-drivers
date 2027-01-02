// SPDX-License-Identifier: MIT
package main

import (
	"strings"
	"testing"
)

func TestShortReportsAndExport(t *testing.T) {
	c, err := loadCatalog()
	if err != nil {
		t.Fatal(err)
	}
	// Deliberately leave out the Windows PCI class code on the first GPU.
	input := "\ufeffSystem: Example PC\r\nDisplay PCI\\VEN_8086&DEV_9A49&SUBSYS_123417AA&REV_01\r\n" +
		"Net PCI\\VEN_10EC&DEV_8125&REV_0C CC_020000\r\n" +
		"USB USB\\VID_0BDA&PID_8153&REV_3100\r\nUSB USB\\VID_0BDA&PID_8153&REV_3100&MI_01\r\n" +
		"0000:03:00.0 0x030000 0x1002:0x744c 0x1eae:0x7901 0xc8 amdgpu\n" +
		"0000:04:00.0 0x030000 0x1002:0x744c 0x0000:0x0000 0xc8 amdgpu\n" +
		"0000:74:00.0 0x0c0340 0x1b21:0x2425 0x1b21:0x2421 0x01 thunderbolt\n"
	i, err := parseReport([]byte(input))
	if err != nil {
		t.Fatal(err)
	}
	if len(i.Devices) != 6 || i.Devices[0].Sub != "17aa:1234" || i.Devices[1].Code != "020000" {
		t.Fatal("bad class, duplicate interface or subsystem order")
	}
	r := analyze(i, c)
	for n, want := range []string{gap, progress, review, matched, progress, gap} {
		if r.Devices[n].Status != want {
			t.Errorf("row %d: got %s, want %s", n, r.Devices[n].Status, want)
		}
	}
	if strings.Count(r.Text, "RX 7900 XTX\r\n") != 1 {
		t.Error("two Navi 31 devices must not inherit one board's model")
	}
	copy, err := parseReport([]byte(r.Text))
	if err != nil {
		t.Fatal(err)
	}
	if analyze(copy, c).Text != r.Text {
		t.Fatal("text round trip changed the inventory")
	}
}

func TestRules(t *testing.T) {
	d := device{Bus: "PCI", ID: "10de:2f04", Code: "030000", Rev: "a1"}
	q := rule{PCI: "0x10de&0x0000ffff", Code: "0x03000000&0xff000000"}
	if q.weight(d) != 1 {
		t.Fatal("vendor mask cannot confirm acceleration")
	}
	q.Code = "0x02000000&0xff000000"
	if q.weight(d) != 0 {
		t.Fatal("incorrect class")
	}
	q = rule{PCI: "0x2f0410de", Sub: "0x79011eae"}
	if q.weight(d) != 0 {
		t.Fatal("missing subsystem cannot match a restricted profile")
	}
	q = rule{USB: []string{"0bda:8153"}, Rev: "3100"}
	if q.weight(device{Bus: "USB", ID: "0bda:8153", Rev: "3000"}) != 0 {
		t.Fatal("wrong USB revision")
	}
}

func TestWindowsIDs(t *testing.T) {
	d, ok := pnp("PCI\\VEN_1002&DEV_744C&SUBSYS_79011EAE&REV_C8", "PCI\\VEN_1002&DEV_744C&CC_030000 PCI\\CC_0300", "Display", "Example")
	if !ok || d.Code != "030000" || d.Sub != "1eae:7901" {
		t.Fatal("full Windows compatible IDs")
	}
	d, ok = pnp("USB\\VID_0BDA&PID_8153&REV_3100", "USB\\Class_02&SubClass_06", "USB", "Adapter")
	if !ok || d.Code != "02" || d.Rev != "3100" {
		t.Fatal("USB class and revision")
	}
}

func TestAgentHandoff(t *testing.T) {
	c, err := loadCatalog()
	if err != nil {
		t.Fatal(err)
	}
	i := inventory{Imported: true}
	i.Model = "Untrusted device description"
	d := device{Bus: "PCI", ID: "1b21:2425", Code: "0c0340", Name: "Untrusted manufacturer text"}
	i.add(d)
	i.add(d)
	r := analyze(i, c)
	task, data, ok := strings.Cut(r.Text, "HARDWARE INVENTORY")
	if !ok || strings.Contains(task, "Untrusted") || strings.Count(task, "1b21:2425") != 1 || !strings.Contains(task, branch) || !strings.Contains(task, "MIT") || !strings.Contains(task, "USB4.md") || strings.Count(data, "PCI 1b21:2425") != 2 {
		t.Fatal("agent instructions or repeated hardware were lost")
	}
}
