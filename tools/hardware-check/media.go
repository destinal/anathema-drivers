// SPDX-License-Identifier: MIT
package main

import (
	"context"
	"crypto/rand"
	"encoding/json"
	"errors"
	"net/http"
	"strings"
	"sync"
	"time"
)

// Each tab sees the same session. Token ties a choice to one observed
// attachment, Ticket ties a confirmation to one visit to the erase screen.
type driveOption struct {
	driveInfo
	Token string
}
type mediaView struct {
	Busy        bool
	Phase       string
	Release     releaseInfo
	Message     string
	Done, Total int64
	Options     []driveOption
	Choice      *driveInfo
	Ticket      string
	Steps       []string
}
type mediaRequest struct {
	Command, Version, Token, Ticket, Typed string
	Erase                                  bool
}
type wizard struct {
	sync.Mutex
	engine   mediaBackend
	view     mediaView
	drives   map[string]flashDisk
	selected flashDisk
	cancel   context.CancelFunc
	running  sync.WaitGroup
	closing  bool
	discover func(context.Context) (releaseInfo, error)
}

func newWizard(engine mediaBackend) *wizard {
	return &wizard{engine: engine, view: mediaView{Phase: "intro"}, discover: latestInstaller}
}
func (w *wizard) status() mediaView {
	w.Lock()
	defer w.Unlock()
	v := w.view
	v.Busy = w.cancel != nil
	return v
}
func (w *wizard) stop() bool {
	w.Lock()
	defer w.Unlock()
	if w.view.Phase == "writing" {
		return false
	}
	w.closing = true
	if w.cancel != nil {
		w.cancel()
	}
	return true
}
func (w *wizard) close() {
	w.stop()
	w.running.Wait()
	w.engine.close()
}
func (w *wizard) progress(e flashEvent) {
	w.Lock()
	defer w.Unlock()
	switch e.Event {
	case "step":
		w.view.Message = e.Title
		w.view.Done, w.view.Total = 0, 0
	case "progress":
		w.view.Done, w.view.Total = e.Done, e.Total
	case "next":
		w.view.Steps = e.Steps
	}
}
func (w *wizard) reset(phase string) {
	w.view = mediaView{Phase: phase, Release: w.view.Release}
	w.drives = nil
	w.selected = flashDisk{}
}
func (w *wizard) offer(disks []flashDisk) {
	previous := w.drives
	w.reset("choose")
	w.drives = map[string]flashDisk{}
	for _, d := range disks {
		if !d.external() {
			continue
		}
		opt := driveOption{driveInfo: d.driveInfo}
		if d.eligible() {
			for token, old := range previous {
				if d.same(old) {
					opt.Token = token
					break
				}
			}
			if opt.Token == "" {
				opt.Token = rand.Text()
			}
			w.drives[opt.Token] = d
		} else if d.OK || d.Reason != "not-alone" {
			continue
		}
		w.view.Options = append(w.view.Options, opt)
	}
}

var errStep = errors.New("The USB wizard changed. Review the current step before continuing.")

// Requests can start only these transitions. The page cannot supply paths,
// program arguments, URLs, disk IDs, drive metadata or a new verification key.
func (w *wizard) apply(req mediaRequest) error {
	w.Lock()
	defer w.Unlock()
	if w.closing {
		return errStep
	}
	phase := w.view.Phase
	// The startup check doubles as a status request when another tab
	// has already opened the shared wizard. Never restart its work.
	if req.Command == "check" && phase != "intro" && phase != "error" {
		return nil
	}
	if req.Command == "list" && phase == "choose" && w.cancel != nil {
		return nil
	}
	if req.Command == "cancel" && phase == "getting" && w.cancel != nil {
		w.cancel()
		w.view.Message = "Stopping the download…"
		return nil
	}
	if w.cancel != nil || phase == "writing" {
		return errStep
	}
	switch req.Command {
	case "check":
		w.reset("checking")
		w.view.Message = "Finding the latest stable release…"
	case "prepare":
		if phase != "intro" || !stableVersion.MatchString(req.Version) || req.Version != w.view.Release.Version {
			return errStep
		}
		w.reset("getting")
		w.view.Message = "Checking the selected release…"
	case "list":
		if phase != "choose" {
			return errStep
		}
	case "choose":
		d, ok := w.drives[req.Token]
		if phase != "choose" || !ok || !d.eligible() {
			return errStep
		}
		w.reset("confirm")
		w.selected = d
		w.view.Choice = &d.driveInfo
		w.view.Ticket = rand.Text()
		return nil
	case "back":
		if phase != "confirm" {
			return errStep
		}
		w.reset("choose")
		w.view.Message = "Looking for USB drives…"
	case "write":
		d := w.selected
		if phase != "confirm" || req.Ticket == "" || req.Ticket != w.view.Ticket || !d.eligible() {
			return errStep
		}
		if !req.Erase || !strings.EqualFold(strings.TrimSpace(req.Typed), strings.TrimSpace(d.Confirm)) {
			return errors.New("Type the confirmation from the selected drive and agree to erase it.")
		}
		w.view.Ticket = ""
		w.view.Phase = "writing"
		w.view.Message = "Checking the selected drive again…"
	case "reset":
		w.reset("intro")
		w.engine.close()
		return nil
	default:
		return errStep
	}
	timeout := 40 * time.Second
	if req.Command == "prepare" {
		timeout = 30 * time.Minute
	}
	if req.Command == "check" {
		timeout = 12 * time.Second
	}
	ctx, cancel := context.WithTimeout(context.Background(), timeout)
	w.cancel = cancel
	w.running.Add(1)
	go w.work(ctx, cancel, req.Command, w.view.Release, w.selected)
	return nil
}
func (w *wizard) work(ctx context.Context, cancel context.CancelFunc, cmd string, r releaseInfo, picked flashDisk) {
	defer w.running.Done()
	defer cancel()
	var disks []flashDisk
	var err error
	switch cmd {
	case "check":
		r, err = w.discover(ctx)
	case "prepare", "list", "back", "write":
		if cmd == "prepare" {
			err = w.engine.prepare(ctx, r, w.progress)
		}
		if err == nil && ctx.Err() == nil {
			disks, err = w.engine.disks(ctx)
		}
		if err == nil {
			err = ctx.Err()
		}
		if cmd == "write" && err == nil {
			matches, ids := 0, 0
			for _, current := range disks {
				if current.ID == picked.ID {
					ids++
				}
				if current.same(picked) {
					matches++
				}
			}
			if matches != 1 || ids != 1 {
				err = errChanged
			} else {
				// Do not pass the HTTP lifetime or listing deadline to a
				// write. Closing a tab must never interrupt the writer.
				err = w.engine.write(picked, w.progress)
			}
		}
	}
	w.Lock()
	defer w.Unlock()
	w.cancel = nil
	if cmd == "prepare" && ctx.Err() == context.Canceled {
		w.engine.close()
		w.reset("intro")
		return
	}
	if err != nil {
		w.engine.close()
		w.reset("error")
		w.view.Message = err.Error()
		if cmd == "check" {
			w.view.Release = releaseInfo{}
		}
		return
	}
	switch cmd {
	case "check":
		w.reset("intro")
		w.view.Release = r
	case "write":
		w.engine.close()
		w.view.Phase = "done"
		w.view.Message = "The installer was written and checked."
		w.view.Done, w.view.Total = 0, 0
		w.selected = flashDisk{}
	default:
		w.offer(disks)
	}
}

func (w *wizard) api(rw http.ResponseWriter, r *http.Request) {
	if r.Method == http.MethodPost {
		if r.Header.Get("X-Hardware-Check") != "media" || r.Header.Get("Origin") != "http://"+r.Host {
			http.Error(rw, "Open Make USB in Hardware Check.", http.StatusForbidden)
			return
		}
		var req mediaRequest
		decoder := json.NewDecoder(http.MaxBytesReader(rw, r.Body, 4096))
		decoder.DisallowUnknownFields()
		if decoder.Decode(&req) != nil {
			http.Error(rw, "Invalid USB request.", 400)
			return
		}
		if err := w.apply(req); err != nil {
			http.Error(rw, err.Error(), 409)
			return
		}
	}
	rw.Header().Set("Content-Type", "application/json")
	json.NewEncoder(rw).Encode(w.status())
}
