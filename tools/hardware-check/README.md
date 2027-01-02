# Anathema Hardware Check

A portable PC inventory for people trying Anathema. It compares local hardware with device rules in [anathema-drivers](https://github.com/destinal/anathema-drivers/tree/agent/drivers-020). It does not install drivers, change device settings or require a shell for normal Windows use.

## For testers

1. On Windows 10 or 11 x64, double-click **Anathema-Hardware-Check.exe**. The scan opens in your browser on this computer. No installation or administrator access is needed.
2. Select a device to see what the driver currently covers and what to check next. **Needs work** narrows the list to likely gaps.
3. Choose **Export Text** to save **Anathema-Hardware.txt**. It includes system devices even if they were hidden in the window. Check the file before you share it. **File → Preview Text** also lets you copy the report.
4. Use the red **×** to stop the local session. Closing the browser tab instead leaves the process running for up to about three minutes.

If Windows blocks a download, verify its origin. Do not turn off security software. Someone who already has a short Anathema inventory or hwprobe text file can use **File → Open Report** on another PC that runs the app.

## Hand a report to a coding agent

Attach **Anathema-Hardware.txt** or press **Copy for AI** and paste the result into your coding agent. Both contain the same prompt and device list. The prompt identifies the repository, scan revision and branch, prioritizes up to six distinct device profiles and points to relevant source folders or PRs. It distinguishes unverified driver matches from physical results and requests MIT licensing for new work. Free-form machine and device names stay in the inventory section. The tool does not call an AI provider. Only share the file with a service you trust.

## How to read the results

| Status | Meaning |
| --- | --- |
| Matched | A default driver names this ID or supported range. Hardware operation still needs confirmation in Anathema. |
| In progress | A driver is optional, default-off, unshipped or under development. |
| Needs work | The checker could not identify a driver entry for a key function such as acceleration, networking or USB4. |
| Review | A generic match, an unidentified component or a possible base OS driver needs a closer look. |

There is no compatibility percentage. A class match alone cannot establish GPU acceleration. PCI subsystem and revision data separate the two experimental Radeon board profiles from other hardware sharing their IDs. The checker retains separate devices with identical IDs. Some PCI bridges and ACPI devices only appear when **Include system devices** is checked.

The list comes from driver Info.plist personalities and driver.json hardware declarations on `agent/drivers-020`. The checker cannot see the user's installed kernel collection, every system or third-party driver, firmware availability, driver probe logic, or every IOKit property. The research notes in match.go are tied to specific pull requests and ship with the tool. A list update does not refresh those notes.

The 0.2.0 development catalog uses both [compat.json](https://github.com/destinal/anathema/blob/agent/020-tree/crates/anathema-core/data/compat.json) and [kexts.json](https://github.com/destinal/anathema/blob/agent/020-tree/crates/anathema-core/data/kexts.json) from destinal/anathema at agent/020-tree. It recognizes NVClean's supported display ranges, explains the firmware requirement, and limits excluded, optional or default-off drivers to **In progress**. A result for the development branch does not guarantee inclusion in a published release. Check the two source revisions under About or in the text export.

Update List checks both branches and replaces the in-memory snapshots together only after validation. To regenerate the installer policy with a local checkout, set CORE to its path, check out the intended commit, and run the following from the tool directory.

    go run . --build-policy "$(git -C "$CORE" rev-parse HEAD)" "$CORE/crates/anathema-core/data" > new-policy.json

Review the diff before replacing policy.json. The policy contains module names, shipping states, disabled device IDs and PCI ranges. No upstream descriptive text is used to build the AI prompt.

## Privacy and portability

The app reads present-device IDs and descriptions through Windows SetupAPI or Linux sysfs. It reads system model, processor, memory, BIOS version and OS. Linux can also show PCI slot, USB link speed and GPU memory sizes. The app does not request account names, machine names, IP addresses, MAC addresses, serial number fields, product keys, wireless network names or device instance paths. Vendor names and imported free text may contain identifying information, so review the report first.

The embedded interface uses a temporary loopback address on 127.0.0.1. It has no external assets. Reports stay in memory unless you save them. Opening an existing report sends that file to this local process only. The browser may keep local history and downloads. **Update List** contacts GitHub for a public branch revision and, when it has changed, streams that revision's archive to read driver metadata. It sends no hardware report. Changes last for the session. External evidence links open GitHub when clicked.

**File → Save Web Report** saves a self-contained interactive HTML copy that can be viewed offline on a phone. It cannot rescan hardware. Share the simpler text file for driver work.

## Build and use

Use Go 1.25 or later. The only Go module dependency is golang.org/x/sys for the Windows APIs. From this directory on Linux, build a static executable or the Windows GUI.

```sh
CGO_ENABLED=0 go build -trimpath -buildvcs=false -ldflags '-s -w' -o anathema-hardware-check .
CGO_ENABLED=0 GOOS=windows GOARCH=amd64 go build -trimpath -buildvcs=false -ldflags '-s -w -H windowsgui' -o Anathema-Hardware-Check.exe .
go test ./...
```

For the Windows release build with the pixel icon, version information and asInvoker manifest, run `bash windows/build.sh` with Node, ImageMagick 7, LLVM windres and Clang on the build machine. Testers only need the resulting EXE. No runtime downloads are required.

On a Linux desktop, launch `./anathema-hardware-check`. A headless machine can export directly without a browser. Output paths must be new.

```sh
./anathema-hardware-check --text Anathema-Hardware.txt
./anathema-hardware-check --input Anathema-Hardware.txt --html Report.html
./anathema-hardware-check --serve
```

To reproduce the offline list, run the following from the tool directory with a full local checkout. Use the UTC commit date for the chosen revision. Check the diff before replacing catalog.json.

```sh
commit=$(git rev-parse HEAD)
day=$(git show -s --format=%ct "$commit" | xargs -I{} date -u -d @{} +%F)
git -C ../.. archive "$commit" | go run . --build-catalog "$commit" --date "$day" > new-catalog.json
```

## License

Original code, lettering, pixel artwork and instructions are MIT-licensed under [LICENSE](LICENSE). The Go runtime and x/sys retain their [Go](GO-LICENSE) and [x/sys](X-SYS-LICENSE) BSD notices, also available through the app's **Licenses** menu. No driver code, firmware or operating system components are bundled.
