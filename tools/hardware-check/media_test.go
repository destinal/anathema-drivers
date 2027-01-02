// SPDX-License-Identifier: MIT
package main

import (
	"context"
	"encoding/json"
	"errors"
	"net/http/httptest"
	"strings"
	"testing"
)

// Test-only backend. There is no executable, device access or elevation.
type sampleWriter struct {
	devices []flashDisk
	writes  int
	failure error
}

func (*sampleWriter) prepare(context.Context, releaseInfo, emit) error { return nil }
func (s *sampleWriter) disks(context.Context) ([]flashDisk, error)     { return s.devices, nil }
func (s *sampleWriter) write(d flashDisk, out emit) error              { s.writes++; return s.failure }
func (*sampleWriter) close()                                           {}

func sampleDisk(t *testing.T) flashDisk {
	t.Helper()
	var event flashEvent
	if err := json.Unmarshal([]byte(`{"event":"disk","bus":"usb","id":"PhysicalDrive3","model":"Sample USB","ok":true,"size":32000000000,"identity":"313233341f3635","removable":true,"system":false,"serial":"1234","volumes":["SPARE"],"partitions":1,"confirm":"Sample USB 1234"}`), &event); err != nil {
		t.Fatal(err)
	}
	if !event.eligible() {
		t.Fatal("eligible USB was not retained")
	}
	return event.flashDisk
}
func prepared(t *testing.T) (*wizard, *sampleWriter, mediaRequest) {
	t.Helper()
	d := sampleDisk(t)
	backend := &sampleWriter{devices: []flashDisk{d}}
	w := newWizard(backend)
	t.Cleanup(w.close)
	w.discover = func(context.Context) (releaseInfo, error) { return releaseInfo{Version: referenceVersion}, nil }
	for _, req := range []mediaRequest{{Command: "check"}, {Command: "prepare", Version: referenceVersion}} {
		if e := w.apply(req); e != nil {
			t.Fatal(e)
		}
		w.running.Wait()
	}
	v := w.status()
	if len(v.Options) != 1 || v.Phase != "choose" || v.Choice != nil || v.Options[0].Token == "" {
		t.Fatal("no automatic selection allowed")
	}
	if e := w.apply(mediaRequest{Command: "choose", Token: v.Options[0].Token}); e != nil {
		t.Fatal(e)
	}
	v = w.status()
	if v.Ticket == "" || v.Phase != "confirm" || v.Choice == nil || v.Choice.Confirm != d.Confirm {
		t.Fatal("incorrect confirmation")
	}
	b, _ := json.Marshal(v)
	if strings.Contains(string(b), d.Identity) {
		t.Fatal("opaque identity must stay on server")
	}
	return w, backend, mediaRequest{Command: "write", Typed: v.Choice.Confirm, Erase: true, Ticket: v.Ticket}
}
func TestConfirmOnce(t *testing.T) {
	w, s, yes := prepared(t)
	for _, bad := range []mediaRequest{{Command: "write", Erase: true, Ticket: yes.Ticket}, {Command: "write", Typed: yes.Typed, Ticket: yes.Ticket}, {Command: "write", Typed: yes.Typed, Erase: true, Ticket: "old"}} {
		if w.apply(bad) == nil {
			t.Fatal("incomplete or old request accepted")
		}
	}
	if e := w.apply(yes); e != nil {
		t.Fatal(e)
	}
	if w.apply(yes) == nil {
		t.Fatal("replay accepted")
	}
	w.running.Wait()
	if s.writes != 1 || w.status().Phase != "done" {
		t.Fatal("one write required")
	}
}
func TestChangedDrive(t *testing.T) {
	for _, change := range []func(*flashDisk){
		func(d *flashDisk) { d.Identity += "10" }, func(d *flashDisk) { d.Serial = "swapped" }, func(d *flashDisk) { d.Model = "new" },
		func(d *flashDisk) { d.Size++ }, func(d *flashDisk) { d.Confirm += "x" }, func(d *flashDisk) { d.ID = "other" },
		func(d *flashDisk) { d.Bus = "sata" }, func(d *flashDisk) { d.Removable = false }, func(d *flashDisk) { d.OK = false },
		func(d *flashDisk) { d.System = nil }, func(d *flashDisk) { d.System = new(bool); *d.System = true },
	} {
		w, s, req := prepared(t)
		change(&s.devices[0])
		if e := w.apply(req); e != nil {
			t.Fatal(e)
		}
		w.running.Wait()
		if s.writes != 0 || w.status().Phase != "error" {
			t.Fatal("drive changed and write was not blocked")
		}
	}
}
func TestRefusalAndFailure(t *testing.T) {
	w, s, req := prepared(t)
	s.failure = errors.New("verification failed")
	if err := w.apply(req); err != nil {
		t.Fatal(err)
	}
	w.running.Wait()
	if w.status().Phase != "error" || w.status().Message != "verification failed" {
		t.Fatal("false success")
	}
	d := sampleDisk(t)
	blocked := d
	blocked.Size = 1_999_999_999
	system := d
	system.System = new(bool)
	*system.System = true
	internal := d
	internal.Bus = "nvme"
	ambiguous := d
	ambiguous.OK = false
	ambiguous.Reason = "not-alone"
	ambiguous.Why = "Connect just one USB drive."
	w.offer([]flashDisk{system, blocked, internal, ambiguous})
	v := w.status()
	if len(v.Options) != 1 || v.Options[0].OK || v.Options[0].Token != "" {
		t.Fatal("unsafe drive offered")
	}
	res := httptest.NewRecorder()
	w.api(res, httptest.NewRequest("POST", "http://127.0.0.1/media", strings.NewReader(`{"Command":"write"}`)))
	if res.Code != 403 {
		t.Fatal("missing origin and action header")
	}
}
func TestUntrustedRelease(t *testing.T) {
	for _, tag := range []string{"v0.1.5", "installer-v../image", "installer-v0.1.5-beta", "installer-vx.y.z"} {
		if _, e := readRelease(strings.NewReader(`{"tag_name":"` + tag + `"}`)); e == nil {
			t.Fatal(tag)
		}
	}
	if _, e := (releaseInfo{Version: "0.1.5"}).verifiedSums([]byte("version: 0.1.5"), []byte("bad")); e == nil {
		t.Fatal("unsigned sums accepted")
	}
}
func TestGuidance(t *testing.T) {
	r := report{Machine: machine{Memory: "16 GiB", CPU: "AMD Ryzen", Arch: "amd64", SecureBoot: "On"}, Devices: []finding{{device: device{Bus: "PCI", ID: "1002:744c", Sub: "1eae:7901", Rev: "c8"}}}}
	text, _ := json.Marshal(outlook(r))
	for _, v := range []string{"software graphics", "60 Hz", "Secure Boot is enabled", "at least 8 GiB", "Ryzen support"} {
		if !strings.Contains(strings.ToLower(string(text)), strings.ToLower(v)) {
			t.Fatal(v)
		}
	}
	r.Devices[0].Sub = "0000:0000"
	text, _ = json.Marshal(outlook(r))
	if strings.Contains(string(text), "60 Hz") {
		t.Fatal("unrelated board should not inherit the VM result")
	}
}

// Opening another tab during a transfer reads the same job. It must
// never attempt a new download, invalidate the selection or hide a write.
func TestOpenSecondTab(t *testing.T) {
	for _, phase := range []string{"checking", "getting", "choose", "writing"} {
		t.Run(phase, func(t *testing.T) {
			w := newWizard(&sampleWriter{})
			w.view = mediaView{Phase: phase, Message: "in progress", Done: 7, Total: 11}
			canceled := false
			w.cancel = func() { canceled = true }
			req := httptest.NewRequest("POST", "http://127.0.0.1/media", strings.NewReader("{\"Command\":\"check\"}"))
			req.Header.Set("X-Hardware-Check", "media")
			req.Header.Set("Origin", "http://127.0.0.1")
			res := httptest.NewRecorder()
			w.api(res, req)
			var v mediaView
			if res.Code != 200 || json.Unmarshal(res.Body.Bytes(), &v) != nil || !v.Busy ||
				v.Phase != phase || v.Done != 7 || v.Total != 11 || canceled {
				t.Fatalf("lost the active %s job: %d %s", phase, res.Code, res.Body.String())
			}
			if err := w.apply(mediaRequest{Command: "write"}); err != errStep {
				t.Fatal("a second write must be blocked")
			}
		})
	}
}

type delayedList struct {
	sampleWriter
	resume chan struct{}
}

func (b *delayedList) disks(ctx context.Context) ([]flashDisk, error) {
	select {
	case <-b.resume:
		return b.devices, nil
	case <-ctx.Done():
		return nil, ctx.Err()
	}
}

func TestReselectAfterRefresh(t *testing.T) {
	backend := &delayedList{sampleWriter: sampleWriter{devices: []flashDisk{sampleDisk(t)}}, resume: make(chan struct{})}
	w := newWizard(backend)
	t.Cleanup(w.close)
	w.offer(backend.devices)
	token := w.status().Options[0].Token
	for i := 0; i < 2; i++ {
		if err := w.apply(mediaRequest{Command: "list"}); err != nil {
			t.Fatal(err)
		}
	}
	if err := w.apply(mediaRequest{Command: "choose", Token: token}); err != errStep {
		t.Fatal("selected while listing")
	}
	close(backend.resume)
	w.running.Wait()
	if err := w.apply(mediaRequest{Command: "choose", Token: token}); err != nil {
		t.Fatal(err)
	}
	backend.resume = make(chan struct{})
	backend.devices = nil
	if err := w.apply(mediaRequest{Command: "back"}); err != nil {
		t.Fatal(err)
	}
	if s := w.status(); s.Phase != "choose" || !s.Busy || s.Message == "" || s.Ticket != "" {
		t.Fatal("back did not show a scan in progress")
	}
	close(backend.resume)
	w.running.Wait()
	if err := w.apply(mediaRequest{Command: "choose", Token: token}); err != errStep {
		t.Fatal("stale selection carried over")
	}
}

func TestNetworkProfiles(t *testing.T) {
	for _, id := range []string{"14c3:7925", "14c3:0717"} {
		r := report{Devices: []finding{{device: device{Bus: "PCI", ID: id}}, {device: device{Bus: "PCI", ID: "8086:2725"}}}}
		b, _ := json.Marshal(outlook(r).Performance)
		for _, word := range []string{"MT7925", "AX210", "#182", "20 MHz"} {
			if !strings.Contains(string(b), word) {
				t.Fatalf("missing %s with %s", word, id)
			}
		}
	}
}
