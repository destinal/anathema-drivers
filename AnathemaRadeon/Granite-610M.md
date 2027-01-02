<!-- SPDX-License-Identifier: MIT -->
# Accelerated WindowServer on one Radeon 610M

On 2 January 2027 an Anthem 0.3.0 guest used the physical Granite Ridge
iGPU for its desktop and for a Vulkan program. The Fedora host used
the RX 7900 XTX for its monitor. The 610M owns no active display pipe
in this measurement. Virtio carried the 1920 × 1080 picture to the
Anthem window with VirGL off and zero capsets.

## Hardware and boot

This build matches only AMD 1002:13c0, revision c2, ASUS subsystem
1043:8877. The GPU was alone in its IOMMU group. The guest received
that one function at 01:00.0 and its own ATOM image via ACPI VFCT.
The guest table used the guest PCI address, with the original image
bytes intact. The driver reported fetching the VBIOS from VFCT.
Keep the firmware local to the machine.

The APU reported GC 10.3.6, SDMA 5.2.6, DCN 3.1.5, MMHUB 2.4.1
and MP0/MP1 13.0.5. GMC 10 takes the frame buffer location and UMA
offset from GFXHUB. The display guard reads the aperture registers
using the MMHUB 2.3 layout. A 256 MiB BAR exposed part of the 512 MiB
of VRAM. The guest reported a 1024 MiB GTT.

Select the dedicated build for AnathemaRadeon, AnathemaFB and
AnathemaAccel. Use the [normal build prerequisites](README.md) with
drm-kmod at `a6dd136bda189c218af82fb446a7f3f7b1ae32ab` and
freebsd-src at `be7ed462ef97d6dc30c842169a634bacd1972f58`. With
Fedora's amd-gpu-firmware package installed, the Radeon step from
this directory is

```sh
export RADEON_CHIPS=granite_610m
export FIRMWARE=/usr/lib/firmware
export AMD_NOTICE=/usr/share/licenses/amd-gpu-firmware/LICENSE.amdgpu
python3 -IB build.py /path/to/fresh/output
```

The build checks the exact size and SHA-256 of six GC 10.3.6 images
(CE, PFP, ME, MEC, MEC2 and RLC),
PSP 13.0.5 TOC and TA, and SDMA 5.2.6. The APU supplies its SMU
firmware. The pins in `granite_pins()` cover the uncompressed images
from this run. The AMD notice goes in the local bundle. The compiler
dependency check covered 2,108 inputs with no GPL-only files. No
firmware, kernel collection or system volume is included here.

Build the display and accelerator from the same checkout with
`RADEON_CHIPS` still exported. Pair AnathemaAccel with the corresponding
Metal bundle containing RADV. The measured pair had mark
`06b7d139074ecc2e`. Use the mark from your build. The 26C62 guest had
8 vCPUs, 8 GiB RAM and the following graphics options.

```text
radeon=sdma radeonapps=1 radeonpresent=0 radeonprograms=1 anvgpu3d=0 anametal=2 anaiop=1
```

## Review revision

For the current branch, add `granitedesktop=1` to the measured options
above. The dedicated build requires the exact board, that opt-in and
the SDMA stage. Omit `r610display` for the windowed setup. A request
for physical output cannot opt the device in on its own.

The driver checks the MP1 register segment and uses the 13.0.5
mailbox at C2PMSG 2, 33 and 34. The list in `xkpi_smu_rules.h`
permits identification, readback, queries and keeping graphics awake.
It excludes resets, table uploads, clock changes and video power
commands. MP1 is shared with the processor.

The recorded `MMMC_VM_AGP_BOT` value changed from `0` to `0xffffff`
during initialization. A nonzero initial value now stops the driver
before it programs the memory hub. Shutting down a guest alone does
not prove a reset occurred.

The revised Radeon, framebuffer and accelerator cross-linked locally.
The board and queue checks use synthetic hardware. The measurements
below predate these changes. The revised build has not been booted.

## What ran

The stage selected blocks through SDMA (mask `0x7f`). PSP, SMU, GFX
and SDMA hardware initialization returned zero. Both graphics rings,
eight compute rings, KIQ and one SDMA ring reported ready. The guest
reported `radeon=sdma finished: 0` and accepted the change to an
accelerated, transactional WindowServer. Its Terminal window, Finder
desktop and Dock were visible.

| Observation | WindowServer PID | Graphics jobs for that PID | GPU time in µs |
| --- | ---: | ---: | ---: |
| First read | 146 | 1,948 | 2,168,548 |
| Desktop capture | 146 | 2,598 | 2,819,120 |
| After the Vulkan program | 146 | 2,915 | 3,164,463 |

The first two per-process counts matched the driver's graphics totals.
No abandoned jobs, hung jobs or resets were reported. Two early ioctl
calls returned errors (INFO -22 and CTX -13), as on the separate XTX
guest. The cause of those returns remains open.

The [Vulkan client](user/vktest/) ran with `--610m --library` followed
by the path to the bundle's `libvulkan_radeon.dylib`. It selected the
integrated 1002:13c0 device, RADV RAPHAEL_MENDOCINO, Vulkan 1.4. Its
fill, copy and compute shader passed data verification. Graphics jobs
totaled 2,918 afterward, three above WindowServer's count. Dedicated
compute jobs stayed at zero. These results establish rendering and
Vulkan readback. They do not measure frame rate or establish the use
of a dedicated SDMA queue for the Vulkan copy.

## Transfer queue

A second run requested a queue with the transfer bit and neither
the graphics nor the compute bit. The client fails if no such queue
is available. With the library from the same bundle, run

```sh
RADV_EXPERIMENTAL=transfer_queue ./vktest --610m --transfer-only --library "$lib"
```

RADV selected queue 0 of family 2 (one queue, flags `0xc`). Both the
fill and the copy passed readback over 65,536 words each (256 KiB).
The driver's graphics count stayed at 3,038 and its compute count
at zero. Mesa 26.3.1 maps this RADV transfer family to AMD_IP_SDMA.
The queue choice and data are observable here. The ring's hardware
pointers and fences were not sampled independently.

The serial log records WindowServer PID 146 ending after 448 seconds
and 510 frames, with PID 1180 taking over. The saved guest artifacts
contain no WindowServer crash report. The disposable session is gone,
so the reason for the exit remains unknown. The replacement rendered
on the same GPU. The final capture recorded 13,574 graphics jobs
in all, with no hangs, abandoned jobs or resets.

## Limits

The separate `r610display=1` path requires a single protected
firmware scanout already running on the 610M. The DCN 3.1.5
earliest-in-use pair begins at 0x625, one dword above DCN 3.2's.
This path has not driven a physical monitor here. The driver does
not train a new display link. Native boot, sleep, repeated assignment,
other boards and 144 Hz output are unverified.

A later HDMI experiment tried to initialize a display in guest UEFI.
It never reached Anathema. During this run the host reported losing
its discrete GPU from the PCI bus and had to be restarted. The cause
is unresolved. The firmware experiment is disabled and is not part
of this driver or the windowed setup.
