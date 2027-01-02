<!-- SPDX-License-Identifier: MIT -->
# Navi 31 revision C8 firmware model

Run from `AnathemaRadeon` on a host with the Clang sanitizer runtimes.

```sh
CC=clang CXX=clang++ bash probe/host-tests/run_xtx_fw_intake.sh
CC=clang bash tests/run_xtx_fw_files.sh
```

The intake test uses a digest callback double. The file-provider test
uses the existing host SHA-256 implementation and synthetic files in a
temporary directory. It covers missing or changed files, partial reads,
link and ownership checks, bounded waits, concurrent lookups and teardown.
A lookup holds its bytes until the caller releases them exactly once.
The model rejects saturated borrow counts. A release at zero prevents
future lookups and unloads. Readiness and the number of active references
share one atomic state. An unload that finds a reference leaves that state
unchanged, and a lookup outside the manifest never takes a reference.
The counter cannot distinguish a duplicate release from another user's
release while other references are outstanding.

The reference profile for PCI `1002:744c` revision C8 assumes PSP loading,
GC 11.0.0, MES scheduler 2 and SDMA 6.0.0. Eleven names, sizes and hashes
in `probe/xtx_c8_pins.h` describe the selected PSP, SMU, graphics, MES
and SDMA images from linux-firmware revision
`6569e83cfaab540272bc7ae4a28957a00e9f8d1a`. No payloads are included.
The model requires the complete set and validates the two adjacent SDMA
thread images. It rejects an unlisted fallback scheduler.

No kernel provider is connected. Before integrating one, verify the
profile against live discovery, review the manifest independently and
enforce path ownership and link checks on every open. Keep downloads and
firmware embedding out of the driver build. A verified set alone cannot
authorize a GPU reset, firmware upload or SDMA submission.

## Optional offline comparison with linux-firmware

From `AnathemaRadeon`, use a local linux-firmware 20261224 tree at the
revision above. Pass the directory containing `amdgpu/`. The checker
expects regular, uncompressed `.bin` files and refuses symlinks for
`amdgpu` and the files inside it. Recompile after changing the pins.

```sh
(
    set -eu
    tmp=$(mktemp -d)
    trap 'rm -f "$tmp/check"; rmdir "$tmp"' EXIT
    cc -std=c11 -Wall -Wextra -Werror tests/check_xtx_c8_pins.c ../shared/fw_check.c -o "$tmp/check"
    "$tmp/check" /path/to/linux-firmware
)
```

The host program reads the 11 entries compiled from `probe/xtx_c8_pins.h`
and reports every missing file, size mismatch or SHA-256 mismatch. Exit
status 0 means all 11 matched, 1 means a file failed and 2 indicates an
invalid invocation, folder or manifest. This checks agreement with the
supplied files only. It does not authenticate the source, download files
or access the GPU.

To test the checker with temporary synthetic files and Python 3, run
`python3 -IB tests/test_xtx_c8_pins.py`. This test needs no firmware.

## Cooperative shutdown during C8 loading

The original load functions wait synchronously. For a cancellable worker,
call `xtx_c8_bridge_load_until` with a predicate that reads a synchronized
stop flag from the provider context. The loader checks before directory
polls, between files and before publishing the completed set. A detected
request returns `XTX_FILES_CANCELLED` and frees the partial set before
returning to idle. A fresh load can then retry.

A pending provider callback or poll sleep must return before cancellation
can take effect. A request after the final check can race with successful
publication. Stop new users, request cancellation, join the loading worker,
inspect its result, and drain any loans before exclusive finalization.
Keep the bridge, provider context and operations alive throughout.

## C8 firmware bridge on the host

Loading is synchronous. Directory discovery can wait up to 180 seconds.
This deadline does not bound individual provider callbacks. Run the load on
a sleepable worker that other startup or shutdown work does not depend on.
The default load has no cancellation hook. Unload can return busy. Stop new
requests and join the worker before exclusive finalization. Keep the bridge,
callbacks and provider context alive until finalization succeeds.

Run the C11 and C++17 synthetic loan tests with no firmware files.

    CC=clang CXX=clang++ SANITIZE=1 bash tests/run_xtx_c8_bridge.sh

For an additional C11 check, set XTX_C8_DIR to the absolute path of a
directory containing the eleven uncompressed .bin files named in
probe/xtx_c8_pins.h. Use the amdgpu directory itself.

    XTX_C8_DIR=/path/to/linux-firmware/amdgpu CC=clang CXX=clang++ SANITIZE=1 bash tests/run_xtx_c8_bridge.sh

The optional test reads local files into memory, then uses mock file
callbacks and the shared SHA-256 implementation. It checks every returned
loan against the input and its pin, parses SOS, SMU and SDMA layouts, then
changes one byte in each image in turn. Each failed intake must expose
zero loans and free every allocation. An unchanged reload must succeed.
The test does not modify the supplied files or contact a GPU.

The optional check compares three header fields with values recorded
from one RX 7900 XTX (1002:744c revision C8, subsystem 1eae:7901) on
Fedora. Two captures using AMDGPU_INFO_FW_VERSION on the render node
for that PCI function agreed. Both used IP instance 0. The names below
refer to the public amdgpu_drm.h interface.

| Firmware query | Fedora report | Pinned file field |
|---|---|---|
| AMDGPU_INFO_FW_SDMA, indices 0 and 1 | Version 0x1b | SDMA v2.0 byte 16 |
| AMDGPU_INFO_FW_SDMA, indices 0 and 1 | Feature 0x3c | SDMA v2.0 byte 32 |
| AMDGPU_INFO_FW_SMC, index 0 | Version 0x4e8700 | SMU 2.1 parsed version |

AMDGPU_INFO_HW_IP_COUNT reported two DMA instances. The IP info query for
instance 0 reported SDMA 6.0, available ring mask 0x3 and indirect buffer
alignments of 256 bytes for the start and 4 bytes for the size. Querying
instance 1 separately returned EINVAL. A ring bit and a firmware index
do not establish an independently queryable IP instance.

These are comparisons with one host. Matching version fields cannot
identify the exact bytes running on a GPU, prove a power table response
or establish that an Anathema ring works. The checks apply only to the
pinned files in this optional test. They impose no driver version policy.

Overlapping loans have distinct addresses. Release each loan exactly once
with its original name, address and size. The interface cannot distinguish
a stale release after an address has been reused. The test covers the
pinned set only. It cannot establish that the driver requests precisely
these files or that PSP accepted them.

The local test also holds simultaneous SOS and SMU loans while replaying
a synthetic in-place LOAD_TOC reply. It checks the C8 TOC descriptor
(ID 4, 2304 bytes), checks that the returned TMR size fits without touching
the command, fence, ring or staging allocation, and compares the hashes
again before release. The standalone probe suite repeats the layout checks
with synthetic images, including stale fences, truncated replies and
overlapping ranges. The mock addresses and 19 MiB example are test inputs.
This does not reserve memory, establish a reset epoch or submit a command.
