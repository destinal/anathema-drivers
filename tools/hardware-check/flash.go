// SPDX-License-Identifier: MIT
package main

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"time"
	"unicode"
)

// Only public, displayable data is returned to the browser. The opaque
// identity, verified paths, hashes and process arguments stay in Go.
type driveInfo struct {
	ID, Model, Serial, Confirm string
	Volumes                    []string
	Partitions                 int
	Size                       int64
	OK                         bool
	Why                        string
}
type flashDisk struct {
	driveInfo
	Identity, Bus, Reason string
	Removable             bool
	System                *bool
}
type flashEvent struct {
	flashDisk
	Event, Title, Text, Hint, Path, SHA256, Version string
	Done, Total                                     int64
	Wrote                                           bool
	Steps                                           []string
}
type emit func(flashEvent)

var errAdmin = errors.New("Administrator access is needed to write the drive. Nothing was written.")
var errChanged = errors.New("That USB drive changed or is no longer eligible. Pick it again. Nothing was written.")
var errHelper = errors.New("The verified writer is missing or has changed. Get the installer again.")

func printable(s string) bool {
	return len(s) <= 512 && strings.IndexFunc(s, func(r rune) bool { return unicode.IsControl(r) || unicode.In(r, unicode.Cf) }) < 0
}
func (d flashDisk) external() bool {
	return d.Bus == "usb" && d.Removable && d.System != nil && !*d.System && d.Size >= 2_000_000_000 &&
		strings.TrimSpace(d.ID) != "" && printable(d.ID) && printable(d.Model) && printable(d.Serial)
}
func (d flashDisk) eligible() bool {
	return d.external() && d.OK && d.Reason == "" && d.Identity != "" && printable(d.Identity) &&
		strings.TrimSpace(d.Confirm) != "" && printable(d.Confirm)
}
func (d flashDisk) same(other flashDisk) bool {
	return d.eligible() && other.eligible() && d.ID == other.ID && d.Model == other.Model && d.Size == other.Size &&
		d.Identity == other.Identity && d.Serial == other.Serial && d.Confirm == other.Confirm
}

// Follow the official JSON-lines contract. Some released commands (e.g.
// disks on an empty machine) exit 0 without a "done" event. A write to an
// observable event stream must always end in "done".
func runEvents(cmd *exec.Cmd, send emit) error {
	out, err := cmd.StdoutPipe()
	if err != nil {
		return err
	}
	cmd.Stderr = io.Discard
	if err = cmd.Start(); err != nil {
		return fmt.Errorf("Could not start the Anathema writer. %w", err)
	}
	var failure error
	s := bufio.NewScanner(out)
	s.Buffer(make([]byte, 4096), 1<<20)
	for s.Scan() {
		var ev flashEvent
		if json.Unmarshal(s.Bytes(), &ev) != nil {
			continue
		}
		if ev.Event == "error" {
			msg := strings.TrimSpace(ev.Text + " " + ev.Hint)
			if msg == "" {
				msg = "The writer reported an error."
			}
			if ev.Wrote {
				msg += " The USB contents may be incomplete. Do not boot from it."
			}
			failure = errors.New(msg)
		}
		send(ev)
	}
	if s.Err() != nil {
		_, _ = io.Copy(io.Discard, out)
	}
	err = cmd.Wait()
	if failure != nil {
		return failure
	}
	if err != nil {
		return fmt.Errorf("Anathema writer stopped (%w). Check the download and try again.", err)
	}
	return s.Err()
}

type mediaBackend interface {
	prepare(context.Context, releaseInfo, emit) error
	disks(context.Context) ([]flashDisk, error)
	write(flashDisk, emit) error
	close()
}
type officialWriter struct {
	dir, program, programHash, image, imageHash string
	imageSize                                   int64
}

func (w *officialWriter) close() {
	if w.dir != "" {
		os.RemoveAll(w.dir)
	}
	*w = officialWriter{}
}
func (w *officialWriter) prepare(ctx context.Context, r releaseInfo, send emit) error {
	w.close()
	send(flashEvent{Event: "step", Title: "Checking the Anathema release signature"})
	root, err := os.UserCacheDir()
	if err != nil || !filepath.IsAbs(root) {
		return errors.New("A local cache folder is needed for the installer.")
	}
	cache := filepath.Join(root, "Anathema", "Hardware Check", "flash")
	if err = os.MkdirAll(cache, 0700); err != nil {
		return err
	}
	if w.dir, err = os.MkdirTemp(cache, "writer-"); err != nil {
		return err
	}
	sums, err := r.signatures(ctx, w.dir)
	if err != nil {
		return err
	}
	send(flashEvent{Event: "step", Title: "Getting the official USB writer"})
	w.program, w.programHash, err = r.getProgram(ctx, w.dir, sums[r.bundle()], func(n int64) { send(flashEvent{Event: "progress", Done: n, Total: r.BundleBytes}) })
	if err != nil {
		return err
	}
	if !matchesFile(w.program, w.programHash, maxProgram) {
		return errHelper
	}
	send(flashEvent{Event: "step", Title: "Downloading the online installer"})
	if err = r.stageImage(ctx, cache, sums[r.image()], func(n int64) { send(flashEvent{Event: "progress", Done: n, Total: r.ImageBytes}) }); err != nil {
		return err
	}
	// Pin the release displayed in the chooser, even if another release
	// appears while the user is reading the instructions.
	send(flashEvent{Event: "step", Title: "Checking the online installer"})
	var image flashEvent
	cmd := flashChild(ctx, w.program, []string{"fetch", "--json", "--cache", cache, "--version", r.Version, "--base", w.dir})
	err = runEvents(cmd, func(ev flashEvent) {
		if ev.Event == "fetched" {
			image = ev
		}
		send(ev)
	})
	if err != nil {
		return err
	}
	path := filepath.Join(cache, r.image())
	if image.Version != r.Version || filepath.Clean(image.Path) != path || image.SHA256 != sums[r.image()] || !matchesFile(path, image.SHA256, r.ImageBytes) {
		return errors.New("The downloaded image did not match the selected release. No USB drive has been touched.")
	}
	w.image, w.imageHash, w.imageSize = path, image.SHA256, r.ImageBytes
	return nil
}
func (w *officialWriter) disks(ctx context.Context) ([]flashDisk, error) {
	if !matchesFile(w.program, w.programHash, maxProgram) {
		return nil, errHelper
	}
	ctx, cancel := context.WithTimeout(ctx, 30*time.Second)
	defer cancel()
	var disks []flashDisk
	err := runEvents(flashChild(ctx, w.program, []string{"disks", "--json"}), func(ev flashEvent) {
		if ev.Event == "disk" && ev.external() && (ev.eligible() || (!ev.OK && ev.Reason == "not-alone")) {
			disks = append(disks, ev.flashDisk)
		}
	})
	return disks, err
}
func (w *officialWriter) write(d flashDisk, send emit) error {
	if !d.eligible() {
		return errChanged
	}
	if !matchesFile(w.image, w.imageHash, w.imageSize) {
		return errors.New("The installer image changed. Get the installer again. Nothing was written.")
	}
	if !matchesFile(w.program, w.programHash, maxProgram) {
		return errHelper
	}
	// Pass separate argument values directly to the verified executable.
	// No shell, user-provided path, fixed drive option or command override.
	return elevate(w.program, []string{"write", "--json", "--image", w.image, "--sha256", w.imageHash, "--disk", d.ID, "--model", d.Model,
		"--size", strconv.FormatInt(d.Size, 10), "--identity", d.Identity, "--confirm", d.Confirm}, send)
}
