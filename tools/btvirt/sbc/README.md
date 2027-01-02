# SBC coder

The SBC encoder and decoder of Android's Bluetooth stack, used here for mSBC (calls in 16 kHz, see `../msbc.c`).

- Upstream: https://android.googlesource.com/platform/packages/modules/Bluetooth, `system/embdrv/sbc`
- Commit: `745ee92b87ed62b5a8a1bac47d5df8cad623bf59` (main, 2026-12-31)
- Licence: Apache-2.0, the head of every file here; copyright Broadcom Corporation (encoder), The Android Open Source Project and
  Open Interface North America, Inc. (decoder). `NOTICE` is the module's own file, licence text first, unchanged; it goes into the kext's bundle.
- Files: the 17 `.c` files the linker needs for mSBC and the headers they read, byte for byte as upstream. Nothing is changed, so no file says so.
  Not taken: `decoder/srce/sbcdecoder_fuzzer.c` (no licence head) and everything mSBC does not use.
- `kernel/stdlib.h` is ours (MIT): an empty stand-in.

Compile with `-fwrapv`: the code shifts negative numbers and wraps at full-scale noise. The parts with floating point are debug code and off.
The encoder keeps its history in static variables: one encoder at a time.
