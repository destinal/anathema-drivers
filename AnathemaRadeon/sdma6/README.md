<!-- SPDX-License-Identifier: MIT -->
# Physical SDMA6 copies on one RX 7900 XTX

**This lab build requests power calibration (`RunDcBtc`) and then
enables all firmware power features (`EnableAllSmuFeatures`) on the
dedicated XFX Navi 31 before starting either SDMA6 queue.** Stopping
the queues does not restore the previous power state.

This opt-in driver starts the two SDMA6 engines on that board.
It moves 2 MiB in 512 separate 4 KiB copies within local VRAM and stops both
queues. It has no rendering clients, scanout, user submission interface,
interrupt handling, suspend support or dynamic detach. The host display
stays on another GPU. Expect the guest desktop on standard VGA.

## Hardware and lifetime

The tested machine is a disposable x86-64 Anathema guest with the physical
1002:744c rev c8, subsystem 1eae:7901 at guest 01:00.0. Standard VGA owns
the console. The XTX has a 32 GiB BAR0 at 0x2000000000, a 256 MiB BAR2
at 0x2800000000 and a 1 MiB BAR5 at 0x81000000. The guest starts with
PCI memory decode off. The driver enables memory decode and requires
bus mastering to stay off. Do not use this on the host GPU or an active
display. One attachment lasts until the disposable guest exits.

The normal build keeps its personalities. The separate [LSDMA build](../C8.md)
uses no firmware. This variant uses the signed AMD runtime images from the
builder's local firmware installation. It changes device state, including
controller firmware, power features, a temporary MMHUB table and queue
registers. No VBIOS or power table is flashed.

## Build and select

Use the [Radeon build prerequisites](../README.md) and a fresh output
directory. The tested drm-kmod revision is
`a6dd136bda189c218af82fb446a7f3f7b1ae32ab`. These commands run from AnathemaRadeon on Fedora.

```sh
out=$(mktemp -d)
env -u RADEON_C8_LOCAL RADEON_CHIPS=navi31_c8 REQUIRE_FIRMWARE=1 \
  FIRMWARE=/usr/lib/firmware \
  XTX_AMD_NOTICE=/usr/share/licenses/amd-gpu-firmware/LICENSE.amdgpu \
  python3 build.py "$out"
cat "$out/firmware.txt"
```

The build checks the eleven names, sizes and digests against
[the existing pins](../probe/xtx_c8_pins.h) and carries AMD's notice in
the output bundle. This contribution contains source only. Original work
is MIT licensed. The build retains third-party notices and excludes the
nine inputs listed under `LOCAL_ABI` and `HELD_GLUE` in both C8 modes.

Only use the resulting bundle in a separate test kernel collection. Select
one Radeon personality. The recorded guest included the following options
as a single line in addition to its platform arguments.

```text
radeonprobe=xtx-wide-c8 c8localcopy=1 c8gartcopy=1 c8gartroot=1 c8tlb=1 c8vm=1 c8vramfw=1 c8km=1 c8psp=1 c8resume=1 c8toc=1 c8pmfw=1 c8sdmafw=1 c8gc=1 c8combo=1 c8power=1 c8rings=1
```

The option `c8resume=1` admits the known warm controller state on this
board. The driver also accepts its measured cold entry state. The existing
Radeon disable switches still apply. The attachment checks the board, BARs,
standard VGA console, display state, discovery data and firmware directory.

## What the driver does

1. Reserve pinned buffers. Use LSDMA to stage the separate MMHUB table.
   Check the table, both guards, the root and invalidation acknowledgement.
2. Bring up the signed PSP transport and power firmware. Check firmware
   replies, load the SDMA and graphics components and wait for graphics
   autoload. The live power table identified golden ID 3900 and returned
   5,424 bytes. The common header matched on both reads. Byte 2252 differed.
   The pinned driver's expected size is 4,804 bytes. The attachment uses
   only the known header for identification and never uploads this table.
3. Bind two 8 KiB command rings and writeback slots in unused space in the
   pinned graphics allocation. Publish pointers via MMIO after flushing
   posted writes. Run the pinned SDMA6 native writeback test on each ring.
4. Emit 256 linear copies per engine. Each submission uses a different
   pattern, starts with an inverted destination and gets its own fence
   slot. Reverse direction after 128 copies. Poll completion, compare
   every word and verify the three surrounding pages on each engine.
5. Halt both queues, check the hardware state, restore software bindings,
   release the firmware region, stop the command transport and restore
   MMHUB. If quiescence cannot be established, retain the binding and
   end the guest before any retry.

## Host checks

Run `bash tests/run_c8_lab.sh` from AnathemaRadeon. The harness compiles
the board and startup gates from both lab drivers. It checks each required
argument independently and verifies the PCI handoff before the worker runs.

A simulated controller records the order of the probe steps and the
graphics startup path through board readback, calibration, feature
enable, mask readback and queue entry. It supplies an error at each
stage and checks for early return. It also exercises stale board data,
bad acknowledgements, invalid masks and a graphics boot timeout. All
register reads, firmware calls and queue entry are simulated.

## Reading the results

```sh
ioreg -r -c AnathemaRadeonC8 -w0 -l
```

A successful run reports `Result=sdma6-copy-verified`.
`PhysicalSDMA` records run, test, copy and halt masks of 3, live and fault
values of zero and byte pointers of 0x4040 on both rings. The initial
writeback consumes 64 bytes and 256 more 64-byte submissions wrap an
8 KiB ring twice. `SDMACompletions` reports 256,256 and 2,097,152 bytes
with last tokens c8060100 and c8061100. `SDMARegisters` shows the state
after halt. `SDMABacking` describes the original software allocations.
`DelayedResult` describes display observation only.

The host independently read the two resident rings and all 512 writeback
tokens twice. The last 128 command slots per engine held the reversed
copies. Both final source and destination pairs matched the expected last
patterns and six guard pages were intact. The guest checked all 512
payloads as they were produced. The host could inspect only the final
contents of the reused pages. Zero GFXHUB faults were observed. This is
an offscreen copy result on one board. GPU translation of host data,
graphics rendering and a persistent queue service remain untested.


## Physical observations

The two successive boots of d5e43ec2 and 66ae4fc2 on the same XFX board
produced identical host readback reports. The final per-engine 4 KiB
payloads had these SHA-256 values on both boots.

| Engine | Final source and destination digest |
| --- | --- |
| SDMA0 | `ba3d241bc55f4132534ffe5d024159310d64148776127466fb5804d3c8a31f93` |
| SDMA1 | `8b09d0c219a15b47ac384358aafddc11dbcad8e0785f42636a9d2f215f3706f0` |

A development build panicked at the NBIO doorbell-range callback before
submission. The indirect PCIe callbacks are needed even for MMIO pointer
publication. These two boots both used the corrected bindings.

## Pitched 2D surfaces

Add `c8surface=1` to the above boot arguments to submit two more indirect
buffers on each engine before shutdown. Each engine clears its own target
with a hardware fill, waits for completion, then copies a 192 × 96 XRGB
image with a source pitch of 1024 bytes and a destination pitch of 896.
The blit has 96 seven-dword copy packets. Both operations use the native
polled fence, which reaches sequence 2 on each ring. These submissions
advance each ring from 0x4040 to 0x40c0, leaving 126 of the direct-copy
slots resident. The original 512 direct copies still run first.

On two XFX guest boots the host read back both destination images, their
padding, the indirect buffers and completion records. All 36,864 pixels
matched on both reads of each boot. The final guest reported
`SDMASurfaces` with `fill=3 blit=3 fence=2,2 dw=672,672 bad=ffffffff,ffffffff`.
The fill and blit values are engine bit masks. A further boot with the
option omitted finished at `sdma6-copy-verified` without the new property.
All surfaces are driver-owned and offscreen. No desktop renders through
this path.
