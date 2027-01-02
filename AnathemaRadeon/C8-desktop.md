<!-- SPDX-License-Identifier: MIT -->
# WindowServer on a passed-through XFX Radeon RX 7900 XTX

On 2 January 2027, WindowServer composited a 1280 × 720 Anathema desktop
on a physical Navi 31 in a disposable Anthem 0.3.0 guest. One XFX board
was measured, 1002:744c rev c8, subsystem 1eae:7901 at guest 01:00.0.
The host used its separate Radeon 610M for the Fedora desktop.

## What ran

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
desktop. The VM window showed the result. Physical XTX outputs, direct
scanout and bare-metal operation remain unverified.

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
by the matching build. Only the latest desktop run used these options
together.

```text
radeon=sdma radeonapps=1 radeonpresent=0 c8desktop=1 radeonprograms=1 anvgpu3d=0 anametal=2 anaiop=1
```

The existing `radeonapps=1` access policy stands. Per-program reporting
is for an isolated measurement session and exposes job counts and PIDs
in the registry. Omit `radeonprograms=1` for ordinary use.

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
