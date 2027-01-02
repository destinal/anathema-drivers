// SPDX-License-Identifier: MIT
package main

import (
	"context"
	"errors"
	"os"
	"os/exec"
)

func recordOrigin(string, string) error { return nil }
func flashChild(ctx context.Context, program string, args []string) *exec.Cmd {
	return exec.CommandContext(ctx, program, args...)
}
func elevate(program string, args []string, events func(flashEvent)) error {
	cmd := exec.Command(program, args...)
	if os.Geteuid() != 0 {
		// Don't look up a privileged launcher in the current directory.
		const broker = "/usr/bin/pkexec"
		if _, err := os.Stat(broker); err != nil {
			return errors.New("Install your distribution’s polkit package to authorize USB writes. No data was written.")
		}
		cmd = exec.Command(broker, append([]string{program}, args...)...)
	}
	done := false
	err := runEvents(cmd, func(ev flashEvent) {
		if ev.Event == "done" {
			done = true
		}
		events(ev)
	})
	if err != nil {
		var exit *exec.ExitError
		if errors.As(err, &exit) && (exit.ExitCode() == 126 || exit.ExitCode() == 127) {
			return errAdmin
		}
		return err
	}
	if !done {
		return errors.New("The writer did not confirm completion. Do not boot from this drive.")
	}
	return nil
}
