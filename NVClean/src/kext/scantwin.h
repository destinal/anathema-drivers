// scantwin.h: surfaces the display shows from video memory (AGPU_SURFACE_TWIN): what the GPU user client and the framebuffer
// call in scanpipe.cpp.
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_SCANTWIN_H
#define NVCLEAN_SCANTWIN_H
#include <stdint.h>
#include <IOKit/IOReturn.h>

// The task that has the framebuffer open as its server (fb.cpp). Only it may give surfaces twins.
void scan_server(const void *task);
struct nvc_accel_conn;
// AGPU_SURFACE_TWIN of the GPU user client. from: the connection that has va mapped (set only), kept as it is by the caller.
IOReturn scan_twin(const void *task, uint32_t sid, uint32_t op, nvc_accel_conn *from, uint64_t va, uint64_t size, uint32_t pitch,
                   uint64_t *state);
void scan_twin_gone(const void *task);              // a GPU connection of the task closes: its twins go
// AGPU_TWIN_BUSY / IDLE of the GPU user client: seq is the command buffer's submission number (not 0).
// how, state: the command's size and answer (AGPU_TWIN_KNOWS, AGPU_TWIN_SOURCE)
IOReturn scan_busy(const void *task, uint32_t sid, uint64_t seq, bool start, uint64_t how = 0, uint64_t *state = nullptr);
// AGPU_TWIN_FEEDS: a command buffer of the task reads sid and draws target
IOReturn scan_feeds(const void *task, uint32_t sid, uint32_t target);
#endif
