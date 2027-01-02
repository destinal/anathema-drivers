<!-- SPDX-License-Identifier: MIT -->
# RX 7900 XTX offscreen SDMA check

This optional client asks an initialized driver to copy 57,344 bytes between
two private buffers in GPU-accessible system memory. It tests one known
board (PCI 1002:744c, revision c8, subsystem 1eae:7901). It does not change
driver matching, load a driver, initialize hardware or access the display.

## Results to date

| Environment | Observation |
| --- | --- |
| Fedora, physical card with amdgpu | The original XTX-04 client completed one SDMA copy. The fence signaled and the payload, source and both guards passed verification. Linux reported GC 11.0.0 and SDMA 6.0.0. |
| Native Anathema, same board | The original client exited with status 2 before submission. No AnathemaRadeon service was available. A firmware framebuffer alone cannot run the test. |
| Payload-only data mappings | Host tests check the requested ranges and offsets. Physical execution remains unverified on both systems. |

The Fedora result establishes a system-memory copy under Linux. Native
driver initialization, VRAM bandwidth, graphics rendering and Metal remain
untested by this check. The program rechecks identity and capability on
each connection. It never consumes saved device state.

## Host checks

From the repository root, use Bash, a C11 and C++17 toolchain and the
libdrm development headers. Set `LIBDRM_INC` to the directory containing
`amdgpu_drm.h` if libdrm is unavailable through pkg-config. Headers are
external dependencies. The host suite ran with versions 2.4.124 and 2.4.134.

```sh
bash AnathemaRadeon/tests/run_xtx_sdma.sh
CC=clang CXX=clang++ SANITIZE=1 bash AnathemaRadeon/tests/run_xtx_sdma.sh
```

The host suite never opens a GPU. It uses the repository's encoder,
submission-copy function, gate rules and andrm library with test doubles.

- Check 52 encoder plans and 160 refusals across SDMA 5.2 and 6.0.
- Exercise 10 valid and 14 rejected submission copies. Count all 23 frees.
- Exercise 37 mock transports, including rejected VM alignments of 0,
  3,072 and 8,192 bytes, failed queries, all-zero IP replies,
  an aliased mapping, a missing command-buffer mapping, invalid fence
  values, a reset, an unmap failure and corrupted bytes. A timeout must
  fail both with an untouched destination and with all 56 KiB visible.
- During the last context query, prefill the destination with the source
  payload or just its last byte. A no-op or a short copy could then
  pass readback. Neither case may submit. Separately change each end
  of every data page, including the guards, before submission.
- Replay 35 cases through andrm with simulated IOKit calls. The two direct
  pointer failures stay in the transport test. The replay separately
  checks 11 service or identity refusals and fails each of the three
  mappings before any submission. Both timeout cases require a busy
  final poll, a clean close and exit status 3.
- Exercise four more fence cases through andrm. A final poll can report
  completion, but a one-byte short copy must still fail verification.
  A transport error ends the wait immediately. A timeout remains the
  reported error even if the first CPU unmap fails. All four cases
  check that the client attempts every unmap and closes once. If a
  simulated close error follows the timeout, both diagnostics must appear.
- Replay three waits with repeated busy replies. Advance the client and
  kernel clocks at different rates and check each deadline before and
  after the 250 ms limit. The third call has 100 ms left. Complete the
  copy there, complete it on the final zero-time poll, or stay busy
  through that poll. Each reply overwrites the request so every retry
  must restore the original context, fence and engine fields.

## Read-only inventory

To collect a report without opening a render service, run this from the
repository root on Linux or Anathema. The script is also self-contained
if copied to another machine. No elevated privileges are needed.

```sh
sh AnathemaRadeon/user/xtx/xtx-inventory.sh
```

On Linux, compare the PCI function, driver and display connector state.
The report lists BAR sizes and selected versions for die 0, instance 0.
An absent driver link can indicate an unbound function.
A device bound to vfio-pci may have no amdgpu discovery files. A missing
field or IP record gives no evidence about availability of that block.

On Anathema, the script uses ioreg. It numbers PCI displays in this
report only. A service gets a display number only for a direct PCI
display parent. Repeated names and device IDs cannot identify which
card produced a report. Keep the parent numbers with the rest of the
capture. Do not use them to select a device or across boots.

P0 properties can be cached at startup. An early refusal and a later
result describe different checks. A queue read marked unknown remains
inconclusive even if all four words are zero. The presence of P0 alone
does not establish a render service, a blank request or a working ring.

The inventory also recognizes optional fields from an experimental XTX
diagnostic build. `EarlyResult`, `EarlyGuard`, `DelayedResult` and
`VGAWaitMs` describe two observations around the wait for the VGA service.
`QueueRead` and `QueueControls` describe the queue sample. `EarlyMP0`
and `MP0Observation` describe processor status. The standard probe in
this branch does not publish these eight fields. An absent field gives
no information about its value.

Run the synthetic inventory tests with
`python3 -IB AnathemaRadeon/tests/test_xtx_inventory.py`. They use
invented registry and sysfs trees, including two identical cards.

## Optional client

```sh
out=$(mktemp -d)
bash AnathemaRadeon/user/xtx/build.sh "$out"
```

The build never runs the client. On Linux it uses a single matching
amdgpu render node. On macOS it requires exactly one accessible
AnathemaRadeon service. The client uses its own IOKit binding to count
services before opening one and the repository's andrm code for requests.
Before reporting success, the standalone native client requires both a
successful descriptor close and a successful `IOServiceClose` on that
call. A service error or a reference that defers the final close gives
exit status 4. The client still reports an earlier copy or wait error.
This checks the host-side close results only. It cannot prove GPU idle.

On Anathema, a successful `andrm_info` reply prints the connected function
to stderr before the board check. For example, if the only service belongs
to a 610M, the line shows `1002:13c0` and the XTX check stops. Compare the
bus, slot and function with the PCI inventory from the same boot. The line
alone says nothing about the display owner or whether a copy ran.

Run `"$out/xtx" --probe` as a regular user on an initialized driver.
This is the default mode. When both hardware IP queries succeed, stderr
shows each block version and discovery value separately, the advertised
SDMA ring mask, and the start and size alignments for its command buffer
in bytes. A zero mask means no SDMA ring was advertised. A successful query
can return all zeros for an unavailable block. If either query fails the
client omits this line. Even a nonzero mask cannot establish that a copy
completed.

The client checks the board, GC 11.0, SDMA 6.0, ring 0 and address and
packet alignment without allocating buffers or submitting.
The reported VM alignment must divide 4 KiB so the data mappings can
start one page into each object. Stop if the probe fails. A successful
probe alone cannot prove execution.

Only `--copy` requests hardware work. Reserve that option for a known
supported driver and save work first. It repeats the probe, allocates
three private 64 KiB GTT objects and submits one COPY_LINEAR packet with
a trailing NOP. The CPU maps each whole object. The GPU virtual address
space gets just the middle 56 KiB of the source and destination, leaving
both 4 KiB guards on each object outside the requested mappings. The
command buffer stays mapped from byte zero for all 64 KiB. Only the
first 32 bytes are submitted. The client clears the remaining 65,504
bytes and checks the full command object immediately before submission
and after a successful wait and context check. After the final context
query before submission, the client also checks that the source still
matches its seed and that every destination byte still has the inverse
value. This catches stale data at that checkpoint. It cannot rule out
a later change or a write that leaves the same bytes.

The client sets a two-second fence deadline. Driver calls can
still stall beyond that deadline. Success requires a healthy context,
the full payload, unchanged 4 KiB guards at each end, an intact source
and command, and successful mapping cleanup. Check exit status as well
as the result text. If the client cannot open a matching connection, it
exits with status 2. Once connected, a probe or copy error gives status 3.
If closing the connection fails, status 4 takes precedence and any
earlier error is also printed.
