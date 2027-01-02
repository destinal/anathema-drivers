// SPDX-License-Identifier: MIT
package main

import (
	"context"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"syscall"
	"unsafe"

	"golang.org/x/sys/windows"
)

// Retain Internet Zone provenance on the downloaded helper. Windows decides
// whether to allow it. Never disable SmartScreen or request elevation to scan.
func recordOrigin(path, url string) error {
	return os.WriteFile(path+":Zone.Identifier", []byte("[ZoneTransfer]\r\nZoneId=3\r\nHostUrl="+url+"\r\n"), 0600)
}
func flashChild(ctx context.Context, program string, args []string) *exec.Cmd {
	cmd := exec.CommandContext(ctx, program, args...)
	cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true}
	return cmd
}

// SHELLEXECUTEINFOW from shellapi.h. Run the release executable directly.
// No command interpreter or temporary script handles drive names. The
// unelevated app keeps its own window and waits for the writer's exit code.
type shellExecuteInfo struct {
	Size, Mask                        uint32
	Window                            windows.Handle
	Verb, File, Parameters, Directory *uint16
	Show                              int32
	Instance                          windows.Handle
	IDList, Class, ClassKey           uintptr
	HotKey                            uint32
	Icon                              windows.Handle
	Process                           windows.Handle
}

func elevate(program string, args []string, events func(flashEvent)) error {
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	if err := windows.CoInitializeEx(0, windows.COINIT_APARTMENTTHREADED|windows.COINIT_DISABLE_OLE1DDE); err != nil && !errors.Is(err, syscall.Errno(1)) {
		return fmt.Errorf("Windows could not open the administrator prompt. %w", err)
	}
	defer windows.CoUninitialize()
	// The first word is always the literal "write". ComposeCommandLine
	// quotes each subsequent value using the Windows argv rules.
	params, err := windows.UTF16PtrFromString(windows.ComposeCommandLine(args))
	if err != nil {
		return err
	}
	info := shellExecuteInfo{
		Mask: 0x40 | 0x100, // SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC
		Verb: windows.StringToUTF16Ptr("runas"), File: windows.StringToUTF16Ptr(program),
		Parameters: params, Directory: windows.StringToUTF16Ptr(filepath.Dir(program)), Show: windows.SW_HIDE,
	}
	info.Size = uint32(unsafe.Sizeof(info))
	events(flashEvent{Event: "step", Title: "Waiting for Windows administrator approval"})
	execute := windows.NewLazySystemDLL("shell32.dll").NewProc("ShellExecuteExW")
	ok, _, e := execute.Call(uintptr(unsafe.Pointer(&info)))
	runtime.KeepAlive(&info)
	if ok == 0 {
		if errors.Is(e, windows.ERROR_CANCELLED) {
			return errAdmin
		}
		return fmt.Errorf("Windows could not launch the USB writer. %w", e)
	}
	if info.Process == 0 {
		return errors.New("Windows did not return a process handle. Completion cannot be confirmed.")
	}
	defer windows.CloseHandle(info.Process)
	events(flashEvent{Event: "step", Title: "Writing and checking the USB drive"})
	if s, e := windows.WaitForSingleObject(info.Process, windows.INFINITE); e != nil || s != windows.WAIT_OBJECT_0 {
		return errors.New("Windows lost contact with the writer. Completion cannot be confirmed.")
	}
	var exit uint32
	if err = windows.GetExitCodeProcess(info.Process, &exit); err != nil {
		return err
	}
	if exit != 0 {
		return fmt.Errorf("The USB writer stopped (exit %d). The drive may be incomplete. Check the drive and try again.", exit)
	}
	return nil
}
