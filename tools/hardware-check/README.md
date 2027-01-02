# Anathema Hardware Check

A portable PC inventory, boot checklist and USB installer for people trying Anathema. It compares local hardware with device rules in [anathema-drivers](https://github.com/destinal/anathema-drivers/tree/agent/drivers-020). It does not install drivers, change device settings or require a shell for normal Windows use.

## For testers

1. On Windows 10 or 11 x64, double-click **Anathema-Hardware-Check.exe**. The scan opens in your browser on this computer. Scanning requires no installation or administrator access.
2. Select a device to see what the driver currently covers and what to check next. **Needs work** narrows the list to likely gaps.
3. Choose **Export Text** to save **Anathema-Hardware.txt**. It includes system devices even if they were hidden in the window. Check the file before you share it. **File → Preview Text** also lets you copy the report.
4. Use **Performance** for the release limits and **Boot Check** for setup requirements. **Make USB** is optional.
5. Use the red **×** to stop the local session. An idle session expires after about three minutes without a tab. A write in progress continues until the writer exits.

If Windows blocks a download, verify its origin. Do not turn off security software. Someone who already has a short Anathema inventory or hwprobe text file can use **File → Open Report** on another PC that runs the app.

## What to expect

At launch, the app checks the development branches of both the driver repository and the Anathema installer for hardware matches. It separately checks [the newest stable installer](https://github.com/summythq/anathema/releases/latest) for USB creation. **Update List** repeats the checks. Development changes are never injected into the installer.

The assessment in the window and exported report is based on [installer 0.1.5](https://github.com/summythq/anathema/releases/tag/installer-v0.1.5). It covers graphics, available memory, network options, installation time, x86-64, UEFI, Secure Boot, Resize BAR, USB 3 and disk requirements. It identifies what must be checked manually. The checker does not read free space, run a benchmark or change firmware. Estimates stay labeled with the reviewed version if a new installer appears. Review the new release notes before booting.

## Make a USB installer

1. Back up a spare USB drive of **at least 2 GB**. Run Hardware Check from your computer. Disconnect other external drives.
2. Click **Make USB → Get Installer**. This downloads a verified official writer and the online image. It does not download a full operating system. The target PC needs internet access.
3. Choose the drive by model, capacity, system ID, serial number and volumes. Only USB media the writer identifies as eligible can be selected. Some ambiguous devices appear disabled. Nothing is preselected. If you imported a report, the wizard still uses drives on the computer running the app.
4. **Everything on the selected drive will be lost.** Type the displayed confirmation, select the erase checkbox and choose **Erase and Write**. Only this step can request administrator permission. On Linux the desktop needs polkit with /usr/bin/pkexec.
5. Leave the drive connected until verification completes. Writing cannot be cancelled. On Windows the final stage shows an activity bar while the elevated writer runs. An error or missing success confirmation means the drive may be incomplete. After success, safely eject and use the target computer’s one-time UEFI boot menu.

### Verification and access

The wizard uses the [official MIT writer](https://github.com/summythq/anathema/tree/main/crates/anathema-flash) and its [event contract](https://github.com/summythq/anathema/blob/main/apps/shared/FLASHER.md). The app constructs GitHub asset names from a numeric stable release tag. It checks the Ed25519 signature on SHA256SUMS against the project key in release.go, the exact release version and the package, manifest and image hashes. It extracts only anathema-flash into a fresh private folder. The writer verifies the signed local release again. Hardware Check keeps the verified image under Anathema/Hardware Check/flash in the user cache for reuse. It removes the temporary writer on normal completion or close.

The browser can request a new listing, select a session token and confirm that selection. It cannot supply a file path, executable, download URL, disk ID or arguments. The server rechecks identity, model, capacity, confirmation and eligibility just before launch. The writer checks the image and target again and verifies the result by reading it back. Windows uses ShellExecuteExW on the verified writer directly. A successful exit is required. Linux also requires its completion event. There is no fixed-disk mode, automatic erase option or admin-level web server.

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

The app reads present-device IDs and descriptions through Windows SetupAPI or Linux sysfs. It reads system model, processor, architecture, memory, BIOS and OS. It includes UEFI and Secure Boot status where available. Linux can also show PCI slot, USB link speed and GPU memory sizes. The inventory does not request account names, machine names, IP addresses, MAC addresses, serial number fields, product keys, wireless network names or device instance paths. Vendor names and imported free text may contain identifying information, so review the report first. Separately, the USB chooser uses serial numbers and volume labels for local identification. These fields are excluded from the inventory and exports.

The embedded interface uses a temporary loopback address on 127.0.0.1. It has no external assets. Reports stay in memory unless you save them. Opening an existing report sends that file to this local process only. The browser may keep local history and downloads. At launch and on **Update List**, the interface contacts GitHub for public release metadata and the branch revision and, when it has changed, streams that revision's archive to read driver metadata. It sends no hardware report. Metadata updates last for the session. If GitHub is unavailable the built-in catalog still works. Launch with --offline to avoid automatic network checks and disable USB creation. Command-line text and HTML exports work offline by default. Use --refresh to update their driver list explicitly. External evidence links open GitHub when clicked.

**File → Save Web Report** saves a self-contained interactive HTML copy that can be viewed offline on a phone. It cannot rescan, update or create installation media. Share the simpler text file for driver work.

## Build and use

Use Go 1.25 or later. The only Go module dependency is golang.org/x/sys for the Windows APIs. From this directory on Linux, build a static executable or the Windows GUI.

```sh
CGO_ENABLED=0 go build -trimpath -buildvcs=false -ldflags '-s -w' -o anathema-hardware-check .
CGO_ENABLED=0 GOOS=windows GOARCH=amd64 go build -trimpath -buildvcs=false -ldflags '-s -w -H windowsgui' -o Anathema-Hardware-Check.exe .
go test ./...
```

For the Windows release build with the pixel icon, version information and asInvoker manifest, run `bash windows/build.sh` with Node, ImageMagick 7, LLVM windres and Clang on the build machine. Testers only need the resulting EXE. No additional runtime is required for the checker.

On a Linux desktop, launch `./anathema-hardware-check`. A headless machine can export directly without a browser. Output paths must be new.

```sh
./anathema-hardware-check --text Anathema-Hardware.txt
./anathema-hardware-check --input Anathema-Hardware.txt --html Report.html
./anathema-hardware-check --serve
```

Run the ordinary unit tests with go test ./... for mocked drives and matching. The optional file-only exercise below fetches the official bundle and image, verifies both and uses the released writer’s --to-file mode inside a temporary folder. It needs network access and several hundred MB of temporary space. It never lists or writes physical drives or requests elevation.

    HARDWARE_CHECK_FILE_TEST=1 go test -run TestOfficialFile -count=1 -v

To reproduce the offline list, run the following from the tool directory with a full local checkout. Use the UTC commit date for the chosen revision. Check the diff before replacing catalog.json.

```sh
commit=$(git rev-parse HEAD)
day=$(git show -s --format=%ct "$commit" | xargs -I{} date -u -d @{} +%F)
git -C ../.. archive "$commit" | go run . --build-catalog "$commit" --date "$day" > new-catalog.json
```

## License

Original code, lettering, pixel artwork and instructions are MIT-licensed under [LICENSE](LICENSE). The Go runtime and x/sys retain their [Go](GO-LICENSE) and [x/sys](X-SYS-LICENSE) BSD notices, also available through the app's **Licenses** menu. The downloaded installer and its third-party components retain their original licenses. No writer executable, driver code, firmware or operating system components are bundled.
