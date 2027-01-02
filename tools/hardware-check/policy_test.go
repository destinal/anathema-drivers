// SPDX-License-Identifier: MIT
package main

import (
	"strings"
	"testing"
)

func TestInstallerGPUAnswers(t *testing.T) {
	c, err := loadCatalog()
	if err != nil {
		t.Fatal(err)
	}
	for _, tc := range []struct{ id, status string }{
		{"10de:2484", matched}, {"10de:2d04", matched}, {"10de:25a0", matched}, {"10de:2f04", matched},
		{"10de:2684", gap}, {"10de:2206", gap}, {"10de:247f", gap}, {"10de:2500", gap},
		{"10de:2c7f", matched}, {"10de:2c80", gap}, {"8086:a7a8", progress},
	} {
		for _, code := range []string{"", "030000"} {
			f := c.check(device{Bus: "PCI", ID: tc.id, Code: code, Category: graphics})
			if f.Status != tc.status {
				t.Fatalf("%s class %s: %s, %s", tc.id, code, f.Status, f.Why)
			}
			if tc.status == matched && (f.Driver != "NVClean" || !strings.HasSuffix(f.Link, "/compat.json") || !strings.Contains(f.Why, "firmware")) {
				t.Fatal("lost firmware qualification")
			}
			if tc.id == "8086:a7a8" && (f.Driver != "AnathemaXe" || !strings.HasSuffix(f.Link, "/kexts.json") || !strings.Contains(f.Why, "excludes")) {
				t.Fatal("unshipped Xe driver")
			}
		}
	}
	if c.check(device{Bus: "PCI", ID: "10de:2484", Code: "040300", Category: audio}).Status == matched {
		t.Fatal("GPU range must not claim an audio function")
	}
	for _, id := range []string{"10de:2484", "10de:2d04"} {
		f := c.check(device{Bus: "PCI", ID: id, Code: "030000"})
		if f.Category != graphics {
			t.Fatal("GPU class missing")
		}
	}
}
func TestPolicyOverrides(t *testing.T) {
	c, err := loadCatalog()
	if err != nil {
		t.Fatal(err)
	}
	if c.Policy.limit("AnathemaHSW", device{Bus: "PCI", ID: "8086:0416"}) == "" {
		t.Fatal("default-off ID")
	}
	for i, m := range c.Policy.Modules {
		if m.Kext == "NVClean" {
			c.Policy.Modules[i].Ship = "no"
		}
		if m.Kext == "AnathemaXe" {
			c.Policy.Modules[i].Ship = "always"
			c.Policy.Modules[i].Off = nil
		}
	}
	if f := c.check(device{Bus: "PCI", ID: "10de:2484"}); f.Status != progress {
		t.Fatal("future policy excludes NVClean")
	}
	if f := c.check(device{Bus: "PCI", ID: "8086:a7a8"}); f.Status != matched {
		t.Fatal("future policy enables Xe")
	}
	c.Policy.NVIDIA = []string{"10de:2fff-2e00"}
	if c.Policy.validate() == nil {
		t.Fatal("reversed PCI range")
	}
}
