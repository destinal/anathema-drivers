// SPDX-License-Identifier: MIT
package main

import (
	"context"
	"os"
	"path/filepath"
	"testing"
	"time"
)

// Opt-in integration with the released program. No disk enumeration,
// administrator permission, drive path or physical destination.
func TestOfficialFile(t *testing.T) {
	if os.Getenv("HARDWARE_CHECK_FILE_TEST") != "1" {
		t.Skip("requires official downloads and a scratch file")
	}
	cache := t.TempDir()
	t.Setenv("XDG_CACHE_HOME", cache)
	t.Setenv("LocalAppData", cache)
	ctx, cancel := context.WithTimeout(context.Background(), 15*time.Minute)
	defer cancel()
	r, err := latestInstaller(ctx)
	if err != nil {
		t.Fatal(err)
	}
	t.Log("Stable release", r.Version, r.bundle())
	w := new(officialWriter)
	defer w.close()
	var done, readback bool
	events := func(ev flashEvent) {
		if ev.Event == "step" {
			t.Log(ev.ID, ev.Title)
			if ev.ID == "readback" {
				readback = true
			}
		}
		if ev.Event == "done" {
			done = true
		}
	}
	if err = w.prepare(ctx, r, events); err != nil {
		t.Fatal(err)
	}
	dst := filepath.Join(cache, "file-only.img")
	done, readback = false, false
	cmd := flashChild(ctx, w.program, []string{"write", "--json", "--image", w.image, "--sha256", w.imageHash, "--to-file", dst})
	if err = runEvents(cmd, events); err != nil {
		t.Fatal(err)
	}
	st, err := os.Lstat(dst)
	if err != nil || !st.Mode().IsRegular() || st.Size() == 0 || !done || !readback {
		t.Fatalf("file-only verification not complete: %v (%v %v)", err, done, readback)
	}
	t.Log("Verified scratch file bytes", st.Size())
}
