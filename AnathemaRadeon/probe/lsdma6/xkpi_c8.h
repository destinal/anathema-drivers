/* SPDX-License-Identifier: MIT */
#ifndef ANATHEMA_C8_H
#define ANATHEMA_C8_H
struct xkpi_c8_device {
	void *xb;
	const volatile unsigned *runtime;
	unsigned fb_base, fb_top, fb_offset, vram_mb;
	unsigned idle, vram_ranges, local_opt, lsdma, ls_base[2];
	unsigned seed, bad, primed, attempts, before, after, command, copied;
	unsigned long long ls_src, ls_dst;
	unsigned attached;
	int operation;
	const char *stage;
};
/* The return code is for attachment. Inspect operation after attachment.
 * The caller holds xb and the device until shutdown, including on failure.
 * The read-only runtime pointer is borrowed only for the synchronous call. */
int xkpi_c8_start(void *);
#endif
