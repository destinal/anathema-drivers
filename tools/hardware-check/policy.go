// SPDX-License-Identifier: MIT
package main

import (
	"context"
	_ "embed"
	"encoding/json"
	"errors"
	"io"
	"os"
	"path/filepath"
	"regexp"
	"slices"
	"strings"
)

const coreRepo = "destinal/anathema"
const coreBranch = "agent/020-tree"
const corePath = "crates/anathema-core/data/"
const coreURL = "https://github.com/" + coreRepo

//go:embed policy.json
var embeddedPolicy []byte

type moduleRule struct {
	Kext, Ship string
	Off        []string `json:",omitempty"`
}
type installPolicy struct {
	Commit  string
	Modules []moduleRule
	NVIDIA  []string
}

var nvRange = regexp.MustCompile("^10de:([0-9a-f]{4})(?:-([0-9a-f]{4}))?$")
var pciKey = regexp.MustCompile("^[0-9a-f]{4}:[0-9a-f]{4}$")
var moduleName = regexp.MustCompile("^[A-Za-z0-9_.-]{1,96}$")
var errPolicy = errors.New("incomplete installer compatibility or shipping data")

// Read only the shipping fields and supported PCI ranges. The application
// never adds downloaded paragraphs to a device report or an AI prompt.
func parsePolicy(sha string, kexts, compat []byte) (installPolicy, error) {
	var k struct{ Kexts []moduleRule }
	var c struct {
		GPU []struct {
			Match          struct{ PCI []string }
			Detail, Status string
		}
	}
	if json.Unmarshal(kexts, &k) != nil || json.Unmarshal(compat, &c) != nil {
		return installPolicy{}, errPolicy
	}
	p := installPolicy{Commit: sha, Modules: k.Kexts}
	for _, r := range c.GPU {
		if (r.Status != "partial" && r.Status != "supported") || !strings.Contains(r.Detail, "NVClean") {
			continue
		}
		for _, v := range r.Match.PCI {
			if strings.HasPrefix(v, "10de:") {
				p.NVIDIA = append(p.NVIDIA, v)
			}
		}
	}
	return p, p.validate()
}
func (p installPolicy) validate() error {
	if !commitID.MatchString(p.Commit) || len(p.Modules) < 10 || len(p.Modules) > 512 || len(p.NVIDIA) == 0 || len(p.NVIDIA) > 256 {
		return errPolicy
	}
	seen := map[string]bool{}
	for _, m := range p.Modules {
		if seen[m.Kext] || !moduleName.MatchString(m.Kext) || !slices.Contains([]string{"no", "carried", "always", "required"}, m.Ship) {
			return errPolicy
		}
		seen[m.Kext] = true
		for _, id := range m.Off {
			if !pciKey.MatchString(id) {
				return errPolicy
			}
		}
	}
	if !seen["NVClean"] || !seen["AnathemaXe"] || !seen["AnathemaRadeon"] {
		return errPolicy
	}
	for _, v := range p.NVIDIA {
		pair := nvRange.FindStringSubmatch(v)
		if pair == nil || pair[2] != "" && pair[1] > pair[2] {
			return errPolicy
		}
	}
	return nil
}
func (p installPolicy) nvSupported(id string) bool {
	if !strings.HasPrefix(id, "10de:") || !pciKey.MatchString(id) {
		return false
	}
	for _, v := range p.NVIDIA {
		first, last, ok := strings.Cut(v, "-")
		if id == first || ok && first < id && id[5:] <= last {
			return true
		}
	}
	return false
}
func (p installPolicy) link(name string) string {
	return coreURL + "/blob/" + p.Commit + "/" + corePath + name
}
func (p installPolicy) limit(name string, d device) string {
	for _, m := range p.Modules {
		if m.Kext != name {
			continue
		}
		switch {
		case m.Ship == "no":
			return "The 0.2.0 installer list excludes this driver. It is still under development."
		case d.Bus == "PCI" && slices.Contains(m.Off, d.ID):
			return "The 0.2.0 driver is off by default for this PCI ID."
		case m.Ship == "carried":
			return "The 0.2.0 installer can carry this driver, but its inclusion depends on the bundle."
		default:
			return ""
		}
	}
	return "This driver has no entry in the 0.2.0 installer list. Inclusion is unconfirmed."
}
func (p installPolicy) nvidia(d device) (finding, bool) {
	if d.Bus != "PCI" || d.Code != "" && !strings.HasPrefix(d.Code, "03") || !p.nvSupported(d.ID) {
		return finding{}, false
	}
	d.Category = graphics
	f := finding{device: d, Status: matched, Driver: "NVClean", Link: p.link("compat.json"),
		Why:  "The 0.2.0 compatibility table lists partial NVClean support for this PCI range. Acceleration requires NVIDIA firmware.",
		Next: "Confirm the firmware is available and test desktop acceleration and display output separately."}
	if reason := p.limit(f.Driver, d); reason != "" {
		f.Status = progress
		f.Why = reason
		f.Link = p.link("kexts.json")
	} else if strings.HasPrefix(d.Code, "0302") {
		f.Next = "Check the render-only path and firmware. A second GPU may have no display connector."
		if d.ID >= "10de:2b80" {
			f.Status = progress
			f.Why = "The 0.2.0 graphics range includes this chip. Render-only Blackwell devices require separate opt-in testing."
		}
	}
	return f, true
}
func policyFromDir(sha, dir string) error {
	k, err := os.ReadFile(filepath.Join(dir, "kexts.json"))
	if err != nil {
		return err
	}
	c, err := os.ReadFile(filepath.Join(dir, "compat.json"))
	if err != nil {
		return err
	}
	p, err := parsePolicy(sha, k, c)
	if err != nil {
		return err
	}
	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	return enc.Encode(p)
}

func updatePolicy(ctx context.Context, old installPolicy) (installPolicy, error) {
	body, err := remote(ctx, "https://api.github.com/repos/"+coreRepo+"/commits/"+coreBranch)
	if err != nil {
		return old, err
	}
	defer body.Close()
	var h struct{ SHA string }
	if json.NewDecoder(io.LimitReader(body, 4<<20)).Decode(&h) != nil || !commitID.MatchString(h.SHA) {
		return old, errPolicy
	}
	if h.SHA == old.Commit {
		return old, nil
	}
	get := func(name string) ([]byte, error) {
		b, e := remote(ctx, "https://raw.githubusercontent.com/"+coreRepo+"/"+h.SHA+"/"+corePath+name)
		if e != nil {
			return nil, e
		}
		defer b.Close()
		return io.ReadAll(io.LimitReader(b, 1<<20))
	}
	k, err := get("kexts.json")
	if err != nil {
		return old, err
	}
	c, err := get("compat.json")
	if err != nil {
		return old, err
	}
	return parsePolicy(h.SHA, k, c)
}
