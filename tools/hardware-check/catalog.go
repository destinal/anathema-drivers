// SPDX-License-Identifier: MIT
package main

import (
	"archive/tar"
	"compress/gzip"
	"context"
	_ "embed"
	"encoding/json"
	"encoding/xml"
	"errors"
	"fmt"
	"io"
	"net/http"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"time"
)

const repo = "destinal/anathema-drivers"
const branch = "agent/drivers-020"
const repoURL = "https://github.com/" + repo
const version = "1.1.1"

//go:embed catalog.json
var builtin []byte

type rule struct {
	Driver string   `json:"driver"`
	Path   string   `json:"source"`
	Class  string   `json:"service,omitempty"`
	PCI    string   `json:"pci,omitempty"`
	Sub    string   `json:"sub,omitempty"`
	Code   string   `json:"code,omitempty"`
	USB    []string `json:"usb,omitempty"`
	ACPI   []string `json:"acpi,omitempty"`
	Rev    string   `json:"rev,omitempty"`
	Kind   string   `json:"kind,omitempty"`
}
type catalog struct {
	Policy installPolicy `json:"-"`
	SHA    string        `json:"commit"`
	Date   string        `json:"date"`
	Rules  []rule        `json:"rules"`
}

var commitID = regexp.MustCompile("^[0-9a-f]{40}$")
var catalogFile = regexp.MustCompile("^(Anathema[A-Za-z0-9]+(/probe)?/Info[.]plist|AnxWiFi80211/Info[.]plist|NVClean/src/kext/Info[.]plist|drivers/[a-zA-Z0-9_-]+/(driver[.]json|src/Info[.]plist))$")

func (c *catalog) validate() error {
	if !commitID.MatchString(c.SHA) || len(c.Rules) < 25 || len(c.Rules) > 4000 {
		return errors.New("incomplete driver list")
	}
	if _, err := time.Parse(time.DateOnly, c.Date); err != nil {
		return err
	}
	drivers := map[string]bool{}
	for _, r := range c.Rules {
		if !catalogFile.MatchString(r.Path) || r.Driver == "" {
			return errors.New("invalid driver entry")
		}
		drivers[r.Driver] = true
	}
	if !drivers["AnathemaRadeon"] || !drivers["AnathemaEM"] || !drivers["AnxWiFi80211"] {
		return errors.New("missing core driver lists")
	}
	return nil
}
func loadCatalog() (catalog, error) {
	var c catalog
	if err := json.Unmarshal(builtin, &c); err != nil {
		return c, err
	}
	if err := json.Unmarshal(embeddedPolicy, &c.Policy); err != nil {
		return c, err
	}
	if err := c.Policy.validate(); err != nil {
		return c, err
	}
	return c, c.validate()
}

// Read-only requests for public repository metadata. No redirects here.
// Inventory fields never enter the URL, request body, or headers.
func remote(ctx context.Context, path string) (io.ReadCloser, error) {
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, path, nil)
	if err != nil {
		return nil, err
	}
	req.Header.Set("User-Agent", "Anathema-Hardware-Check/"+version)
	client := &http.Client{CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}
	res, err := client.Do(req)
	if err != nil {
		return nil, err
	}
	if res.StatusCode != 200 {
		res.Body.Close()
		return nil, fmt.Errorf("GitHub returned %s", res.Status)
	}
	return res.Body, nil
}

// Swap in a pair of complete revisions together, even when only the
// installation policy has changed. Keep the last good pair on failure.
func updateCatalog(ctx context.Context, old catalog) (catalog, error) {
	policy, err := updatePolicy(ctx, old.Policy)
	if err != nil {
		return old, err
	}
	fresh, err := updateRules(ctx, old)
	if err != nil {
		return old, err
	}
	fresh.Policy = policy
	return fresh, nil
}
func updateRules(ctx context.Context, old catalog) (catalog, error) {
	body, err := remote(ctx, "https://api.github.com/repos/"+repo+"/commits/"+branch)
	if err != nil {
		return old, err
	}
	var h struct {
		SHA    string
		Commit struct{ Committer struct{ Date time.Time } }
	}
	err = json.NewDecoder(io.LimitReader(body, 4<<20)).Decode(&h)
	body.Close()
	if err != nil || !commitID.MatchString(h.SHA) || h.Commit.Committer.Date.IsZero() {
		return old, errors.New("no valid branch revision")
	}
	if old.SHA == h.SHA {
		return old, nil
	}
	stream, err := remote(ctx, "https://codeload.github.com/"+repo+"/tar.gz/"+h.SHA)
	if err != nil {
		return old, err
	}
	defer stream.Close()
	gz, err := gzip.NewReader(io.LimitReader(stream, 90<<20))
	if err != nil {
		return old, err
	}
	defer gz.Close()
	return parseArchive(gz, h.SHA, h.Commit.Committer.Date.UTC().Format(time.DateOnly))
}

// The archive remains a stream. Only metadata is parsed. No source file
// is installed or executed. Both git archive and GitHub tarballs work.
func parseArchive(reader io.Reader, hash, day string) (catalog, error) {
	c := catalog{SHA: hash, Date: day}
	ar := tar.NewReader(io.LimitReader(reader, 300<<20))
	for {
		h, err := ar.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return c, err
		}
		name := strings.TrimPrefix(h.Name, "anathema-drivers-"+hash+"/")
		if h.Typeflag != tar.TypeReg || !catalogFile.MatchString(name) {
			continue
		}
		if h.Size > 2<<20 {
			return c, errors.New("unexpected metadata size")
		}
		var rules []rule
		if strings.HasSuffix(name, ".plist") {
			rules, err = plistRules(name, ar)
		} else {
			rules, err = manifestRules(name, ar)
		}
		if err != nil {
			return c, fmt.Errorf("%s: %w", name, err)
		}
		c.Rules = append(c.Rules, rules...)
	}
	sort.SliceStable(c.Rules, func(i, j int) bool {
		a, b := c.Rules[i], c.Rules[j]
		if a.Path == b.Path {
			return a.Class < b.Class
		}
		return a.Path < b.Path
	})
	return c, c.validate()
}

func manifestRules(path string, r io.Reader) ([]rule, error) {
	var meta struct {
		Name     string
		Hardware []string
	}
	if err := json.NewDecoder(r).Decode(&meta); err != nil {
		return nil, err
	}
	var out []rule
	for _, id := range meta.Hardware {
		fields := strings.Split(strings.ToLower(id), ":")
		q := rule{Driver: meta.Name, Path: path, Kind: "optional"}
		if len(fields) == 3 && fields[0] == "pci" {
			q.PCI = "0x" + fields[2] + fields[1]
		} else if len(fields) == 3 && fields[0] == "usb" {
			q.USB = []string{fields[1] + ":" + fields[2]}
		} else if len(fields) == 2 && fields[0] == "acpi" {
			q.ACPI = []string{strings.ToUpper(fields[1])}
		} else {
			continue
		}
		out = append(out, q)
	}
	return out, nil
}

// Minimal XML plist reader for the dictionaries, arrays and scalars used
// in IOKitPersonalities. XML external references are never resolved.
type dict map[string]any

func value(d *xml.Decoder, start xml.StartElement, depth int) (any, error) {
	if depth > 32 {
		return nil, errors.New("plist nesting too deep")
	}
	kind := start.Name.Local
	if kind != "dict" && kind != "plist" && kind != "array" {
		var s string
		if err := d.DecodeElement(&s, &start); err != nil {
			return nil, err
		}
		return strings.TrimSpace(s), nil
	}
	obj := dict{}
	var arr []any
	key := ""
	for {
		tok, err := d.Token()
		if err != nil {
			return nil, err
		}
		switch t := tok.(type) {
		case xml.StartElement:
			v, e := value(d, t, depth+1)
			if e != nil {
				return nil, e
			}
			if kind == "plist" {
				return v, nil
			}
			if kind == "array" {
				arr = append(arr, v)
				continue
			}
			if t.Name.Local == "key" {
				key, _ = v.(string)
			} else if key != "" {
				obj[key] = v
				key = ""
			}
		case xml.EndElement:
			if kind == "array" {
				return arr, nil
			}
			return obj, nil
		}
	}
}
func list(v any) []string {
	var values []string
	switch x := v.(type) {
	case string:
		if x != "" {
			values = append(values, x)
		}
	case []any:
		for _, item := range x {
			if s, ok := item.(string); ok {
				values = append(values, s)
			}
		}
	}
	return values
}
func number(v any) string {
	s, ok := v.(string)
	if !ok {
		return ""
	}
	n, err := strconv.ParseUint(s, 0, 16)
	if err != nil {
		return ""
	}
	return fmt.Sprintf("%04x", n)
}
func plistRules(path string, r io.Reader) ([]rule, error) {
	d := xml.NewDecoder(r)
	var root dict
	for root == nil {
		tok, err := d.Token()
		if err != nil {
			return nil, err
		}
		if start, ok := tok.(xml.StartElement); ok {
			v, e := value(d, start, 0)
			if e != nil {
				return nil, e
			}
			root, _ = v.(dict)
			if root == nil {
				return nil, errors.New("no plist root dictionary")
			}
		}
	}
	pp, _ := root["IOKitPersonalities"].(dict)
	names := make([]string, 0, len(pp))
	for k := range pp {
		names = append(names, k)
	}
	sort.Strings(names)
	var out []rule
	for _, n := range names {
		p, ok := pp[n].(dict)
		if !ok {
			continue
		}
		service, _ := p["IOClass"].(string)
		if strings.Contains(service, "Readback") || service == "AnathemaRadeonP0" {
			continue
		}
		q := rule{Driver: strings.Split(path, "/")[0], Path: path, Class: service}
		if q.Driver == "drivers" {
			q.Kind = "optional"
			q.Driver = service
		}
		words := func(k string) string { return strings.Join(strings.Fields(strings.Join(list(p[k]), " ")), " ") }
		q.PCI = words("IOPCIPrimaryMatch")
		if q.PCI == "" {
			q.PCI = words("IOPCIMatch")
		}
		q.Sub = words("IOPCISecondaryMatch")
		q.Code = words("IOPCIClassMatch")
		q.ACPI = list(p["IONameMatch"])
		if vid := number(p["idVendor"]); vid != "" {
			for _, k := range []string{"idProduct", "idProductArray"} {
				for _, item := range list(p[k]) {
					if pid := number(item); pid != "" {
						q.USB = append(q.USB, vid+":"+pid)
					}
				}
			}
			q.Rev = number(p["bcdDevice"])
		}
		if q.PCI != "" || q.Code != "" || len(q.ACPI) > 0 || len(q.USB) > 0 {
			out = append(out, q)
		}
	}
	return out, nil
}
