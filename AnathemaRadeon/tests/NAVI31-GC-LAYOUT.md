<!-- SPDX-License-Identifier: MIT -->
# C8 discovery layout

Run `bash tests/run_xtx_gc_layout.sh` from AnathemaRadeon.
Set `CC=clang CXX=clang++ SANITIZE=1` to add AddressSanitizer and
UndefinedBehaviorSanitizer. The test needs no GPU, ROM, firmware or SDK.

## Observations on one RX 7900 XTX

Two groups of three reads of the existing discovery window agreed.
The table reported one die, IP discovery v3 and 61 records. GC v1.2
occupied 132 bytes. Its six shader engines, two arrays per engine and
four workgroup processors per array imply 96 compute units at two CUs
per workgroup processor. Four render backends per engine imply 24.
These limits do not establish which units are active.

| Block | Version | Segment bases in dwords |
| --- | --- | --- |
| GC | 11.0.0 | 0x1260, 0xa000, 0x1c000, 0x2402c00 |
| SDMA0 and SDMA1 | 6.0.0 | Same as GC |
| MMHUB | 3.0.0 | 0x1a000, 0x2408800 |
| DCN | 3.2.0 | 0x12, 0xc0, 0x34c0, 0x9000, 0x2403c00 |

The last segment in each row is outside the direct 1 MiB register
aperture. Range checks take dwords and reject an addition that would
cross the end of the window. No segment is used to access hardware.

## What the test verifies

The fixture builds five records and a separate, empty harvest table.
It uses only selected scalar values. The remaining fields are synthetic.
It verifies P0's parsed versions, base slots and harvest flags. Since
`rp_block` exposes only the first three bases and GC metadata is optional,
the test also checks the raw fourth GC and SDMA slots and the last two
DCN slots. It locates the GC payload through its directory entry. C
assertions pin offsets against the project's AMD discovery header.

Two more groups of three reads of the same discovery window agreed on all five
DCN bases. The display test takes DCN segment 2 and MMHUB segment 0 from
the parsed records. The same check verifies the GC and two SDMA records,
including their secondary bases and version fields. Both display indices
are cleared together if a required block is missing, duplicated, excluded
or inconsistent with this board.
A parsed harvest table is required even when it lists no exclusions.
An entry for instance 1 leaves instance 0 available. A later entry for
instance 0 excludes it, including when another entry comes first.

The test flips each bit of the 16-bit outer checksum with every inner
record intact. It checks a nonzero last byte beyond the inner tables,
then changes just that byte. It also changes one padding byte before the
relocated GC table. Correcting just the outer checksum must restore a
successful parse.

The F32 observation uses two distinct replies in RAM. The short aperture
case must return no sample and make no reads. This is a host test. It
cannot establish power state, ring readiness, or permission to submit work.
