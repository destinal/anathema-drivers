<!-- SPDX-License-Identifier: MIT -->
# WindowServer on a passed-through XFX Radeon RX 7900 XTX

On 2 January 2027, WindowServer composited a 1280 × 720 Anathema desktop
on a physical Navi 31 in a disposable Anthem 0.3.0 guest. One XFX board
was measured, 1002:744c rev c8, subsystem 1eae:7901 at guest 01:00.0.
The host used its separate Radeon 610M for the Fedora desktop.

## First run with virtual output

The normal AnathemaRadeon application path ran with DC disabled, DCN 3.2
display observation, IH6, PSP, SMU, GFX11, SDMA6 and MES. The kernel
reported 24,560 MiB VRAM, a 32 GiB BAR and a 512 MiB GART. One graphics
queue, eight compute queues, two SDMA queues and the MES scheduler
reported ready. The separate MES KIQ entry reported ready 0. The IH
read and write positions both reached 0x1e0 after 12 interrupts.

An initial application run with a VGA console selected the discrete
1002:744c through RADV NAVI31 (Vulkan 1.4). The submitted fill, copy
and compute shader each returned the expected data. The shader used
a graphics-capable queue. The driver's count on that run was three
graphics jobs and zero jobs on dedicated compute queues.

For the desktop, AnathemaMetal loaded a bundle containing only
`libvulkan_radeon.dylib`. AnathemaFB used a 2D VirtIO display with
VIRGL off, zero capsets and host GL disabled. The XTX rendered the
desktop. The VM window showed the result. The physical display run is
described below. Both runs used a guest.

| Sample | WindowServer PID | Graphics jobs | Accumulated GPU time |
| --- | ---: | ---: | ---: |
| First registry read | 151 | 2,310 | 1,421,891 µs |
| Desktop capture | 151 | 2,567 | 1,633,193 µs |
| Later read | 151 | 2,709 | 1,752,343 µs |

The driver client identified its creator as PID 151, WindowServer. The
per-process counts matched the global graphics totals. The framebuffer
accepted transactional acceleration and delivered frames on changing
surfaces. Finder, the Dock and a Terminal window were visible. No GPU
hangs, abandoned jobs or resets were reported in these samples. A job
is not a frame and these counts do not measure frame rate.

## Reproduce the setup

Use a fresh output directory and the prerequisites in the [SDMA6
build notes](sdma6/README.md). With the same pinned drm-kmod and firmware
inputs, set `RADEON_C8_DESKTOP=1` alongside `RADEON_CHIPS=navi31_c8`.
This selects the full driver instead of the one-shot queue personality.
Only one Radeon driver may own the card. Keep the board off the host
desktop. This path uses the GPU's normal DMA and interrupt support.

The measured desktop used 27.3 build 26C62, 8 vCPUs and 8 GiB RAM,
engine revision `9d982f3` of the 0.2.0 tree, matching AnathemaFB,
AnathemaAccel and Metal sources, IOPresentment enabled and the
`user/build-radv.sh` driver in the bundle's `Contents/Resources/Vulkan/lib`.
The Metal source mark was `84ce938e2e234028`. Use the mark produced
by the matching build. These were the desktop options for
the virtual display.

```text
radeon=sdma radeonapps=1 radeonpresent=0 c8desktop=1 radeonprograms=1 anvgpu3d=0 anametal=2 anaiop=1
```

The existing `radeonapps=1` access policy stands. Per-program reporting
is for an isolated measurement session and exposes job counts and PIDs
in the registry. Omit `radeonprograms=1` for ordinary use.

## Physical DisplayPort on the XFX board

On 2 January 2027, a second disposable guest used the XTX as its only
display adapter. The user saw a working desktop on a monitor connected
by a DisplayPort to HDMI cable. Fedora stayed on the 610M. A separate
monitor on the motherboard is important for recovery.

The firmware offered 2560×1440 and the lab loader explicitly selected
1920×1080. The display controller scaled the linear 1920×1080 image
(7,680 bytes per row) to 2560×1440 at about 60 Hz. Anathema offered
only that one desktop size. Native 1440p rendering and 144 Hz are
unverified. The driver inherits an already trained link and routing.
There is no new link training, connector selection or mode setting.

| Observation | Result |
| --- | --- |
| State after the SMU finished late initialization | DCF, DPP and DISP each measured 145,762 kHz |
| After the display clock request | All three measured 260,606 kHz, with the original timing |
| Timing generator 0 | 183 frames in 3,040,322 µs, about 60.19 Hz |
| First aligned observation | WindowServer PID 151, 2,972 graphics jobs and 484 framebuffer presentations |
| Later observation with input working | Same PID, 73,884 graphics jobs, 15,540 presentations, zero hung jobs and zero resets |

The timing generator measures refresh. It cannot tell how often the
desktop produced new frames. The XTX rendered through Metal and RADV.
With `radeonpresent=0`, the CPU copied the final image to VRAM and
the driver flipped the scanout surface. The copy counter for the GPU
remained zero. The final sample recorded 139,152,162 µs in CPU copies,
about 8.95 ms per presented frame. Both SDMA rings reported ready.

### Reproduction and limits

Build AnathemaRadeon, AnathemaFB and AnathemaAccel from the same checkout.
Export both variables for all three builds and rebuild the Metal bundle
from that tree. The build script itself contributes to the Metal mark.

```sh
export RADEON_CHIPS=navi31_c8 RADEON_C8_DESKTOP=1
```

Use the desktop arguments above plus `c8dp=1 c8clocks=1`. The measured
guest placed the XFX at 01:00.0 with its 32 GiB BAR and no virtual GPU.
The driver reserves the firmware image and three additional surfaces.
It requests minimum display clocks only after successful driver attachment
on the matching board, firmware, memory layout, stream and timing. Check
the console for the GOP selection, SMU result, clock response and SDMA
stage. Compare the WindowServer PID, `AnathemaRadeonPrograms` and
`AnathemaRadeonFlips` over time, and check the physical picture too.

* Initially the desktop wrapped even with a clean display error count.
  Turning just the monitor off and on aligned it. A separate experimental
  stream restart once left the display black. Its revised version did
  not trigger on the successful run. That experiment is excluded here.
* An earlier clock request during startup preceded a power notification
  timeout and the host became unresponsive. The version here waits until
  after attachment. Save host work before testing. Twice, VFIO lost the
  PCIe link at guest shutdown. Recovery required a full host power-off.
* A moving window disappeared on the physical display and in a separate
  guest using standard VGA without the XTX. Rebuilding only WindowManager
  locally with m27aot from engine `9d982f3` corrected it. The original
  translator lacked the newer SkyLight transform signatures. In the VGA
  comparison, 120 of 126 moving-window samples lost most of the window
  area with the original build. All 210 samples with the rebuild retained
  the window. Restoring the original reproduced the fault. The user also
  confirmed the fix on the physical display. This is a separate guest
  application change. Dock and Finder crashes were observed as well.
* The lab image used the original matched accelerator and Metal mark
  `84ce938e2e234028`. The build scripts here yield `ead3a3c7748ce54f`
  on the same engine sources. The submitted combination was compiled
  and linked separately. It has not had a fresh hardware boot.

## Findings during bring-up

* A full 25,753,026,560-byte VRAM mapping panicked the guest in
  `kmem_alloc`. Limiting CPU-visible VRAM to 512 MiB through the driver's
  existing limit retained all reported VRAM and the physical BAR.
* The MMHUB offset of zero was mistaken for a CPU aperture, reserving
  memory for a separate VGA console. Use the discrete card's BAR0.
* Changing from standard VGA to VirtIO moved BAR5 from 0x81000000 to
  0x80800000. A fixed address prevented attachment and WindowServer
  chose software. Match each live BAR against its assigned memory.
* The driver logged a write-combining memtype warning. Two ioctl calls
  returned errors, 0x80206445 (-22) and 0xc0106442 (-13). Desktop jobs
  continued. The guest also logged application crashes including
  NotificationCenter. Their causes are undetermined.
* This is a single-board result. Suspend, recovery, sustained workloads
  and other layouts remain unverified. No change to host GPU ownership,
  firmware files or default boot selection is required by this source change.

Original contributions are MIT licensed. The build retains the upstream
notices and uses separately provided firmware. No firmware or OS binaries
are included.

## Review changes after the guest measurements

The C8 desktop now rechecks the XFX board and all three BAR resources
at start, before memory enable. A refused PCI handoff clears the wait
flag. The host test compiles the probe and PCI portion of start from
AnathemaRadeon.cpp and changes the slot, PCI IDs, resources, and PCI
command readback. It touches no card.

The MP1 13.0.0 list in xkpi_smu_rules.h uses the public message IDs in
AMD's MIT-licensed smu_v13_0_0_ppsmc.h at drm-kmod a6dd136. It permits
version, feature, clock and power queries, driver table readback and
keeping graphics awake. The amdgpu mailbox filter acknowledges other
requests without sending them, including table uploads, clock limits,
feature mask changes and reset. The separate display mailbox is outside
this list. A host test checks every 8-bit command and rejects high-bit
aliases. These changes still need a cold guest run. The measurements
above predate the filter and cannot establish that startup still works.

### Display follow-up from the saved guest and host logs

The early display clock experiment (d4) reached the requested clock
readback. The next power source notification (MP1 0x35) stalled during
late SMU initialization, and attachment failed with -60. A host request
to sample the guest framebuffer after the failure also stalled. The
Fedora lock screen appeared on the motherboard output. Its authentication
worker had already reported trouble before launch. KWin subsequently lost
outputs and reported a 1,764 ms delayed display update. No GPU reset,
IOMMU fault or out-of-memory kill was recorded in that interval. These
observations do not establish what froze the host. Later runs moved the
clock request after attachment and used guest counters for observation.
The new MP1 list also withholds 0x35. This change has not run on a board.

The shutdown failures were different. Twice, after an orderly shutdown,
the downstream port at 02:00.0 lost link during VFIO reset. The port
attempted retraining at 2.5 GT/s and reported failure. The GPU and audio
functions were inaccessible from the host, including failed transitions
from D3cold to D0. A subsequent launch reported an invalid interrupt pin
of 255. A cold power cycle recovered the card. No warm reset remedy has
been demonstrated.

The host suite exercises the actual framebuffer probe gate, the DCN 3.2
idle and all-ones rules on all four pipes, OTG selection, format and
scanout address, and refusal of the older CRC route. The synthetic DAL
mailbox checks each of 17 messages, including a refusal and a timeout at
each position. Physical confirmation of this exact revision is pending.
