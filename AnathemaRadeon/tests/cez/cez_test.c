/* SPDX-License-Identifier: MIT */
/* amdgpu, as the kext has it, on the pretend Cezanne: cez <stage>[,unload] [test]. README.md lists the tests. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "cez_host.h"
#include "cez_tests.h"

int xkpi_main(void *dev, const char *mode);
int xkpi_gpu_is_lost(void);
int xkpi_init(int verbose);
int xkpi_desk_state(uint64_t *off, uint64_t *room);
extern unsigned int cpu_feature2;
extern int xkpi_wipe_stuck, xkpi_wipe_nocheck;
extern void (*xkpi_wipe_play)(int code, int how, unsigned int number, unsigned int *here, unsigned int *found_s, unsigned int *found_v);
#include "../../xkpi_wipe_code.h"

/* CEZ_COVER=2 to 5: what the shaders would have written in 8 units. 2: all is well. 3: one scalar register stays. 4: one word of shared
 * memory. 5: one wave of the wipe is missing */
static void
play(int code, int how, unsigned int number, unsigned int *here, unsigned int *found_s, unsigned int *found_v)
{
	static int s[8][40], v[8], m[8];
	const int fault = atoi(getenv("CEZ_COVER"));
	int u, i;

	for (u = (how & 2) != 0; u < 8; u++) {
		const int at = u + 32 * (u & 1);	/* not one after another in the tables */

		v[u] = code == FILL_V ? 255 : code == WIPE_V ? 0 : v[u], m[u] = code == FILL_V ? 64 : code == WIPE_V ? (fault == 4 && u == 7) : m[u];
		for (i = 0; i < 40; i++) {
			const int slot = i / 10 * 16 + i % 10;

			if (code == FILL_S || (code == WIPE_S || code == LOOSE_S) & (!(how & 1) || i % 10 < 5))
				s[u][i] = code == FILL_S ? WIPE_SCALARS : fault == 3 && u == 5 && i == 39;
			if ((code == WIPE_S || code == FILL_S || code == READ_S) && !(fault == 5 && code == WIPE_S && u == 2 && i == 11))
				here[at * 128 + slot] = number;
			if (code == READ_S)
				found_s[at * 128 + slot] = s[u][i];
		}
		for (i = 0; i < 4 && code == WIPE_V; i++)
			here[at * 128 + 64 + i * 16 + 3] = number;
		for (i = 0; i < 256 && code == READ_V; i++)
			found_v[at * 256 + i] = v[u] | (m[u] == 1 ? i == 77 : m[u]) << 16;
	}
}


static void put(const char *s) { fputs(s, stdout); }

static void
report(void)
{
	const struct cez_stats *s = cez_stats(cez_host_chip());
	const char *first;
	unsigned int i, n;

	for (i = 0; (n = cez_complaint(cez_host_chip(), i, &first)) != 0; i++)
		printf("%u times: %s\n", n, first);
	printf("SMU messages:");
	for (i = 0; i < s->nsmu; i++)
		printf(" %02x%s", s->smu[i].msg, s->smu[i].way ? "(indirect)" : "");
	printf("\nchip: %u errors, %u page faults, %u privilege faults, %u interrupts, %u firmware images, waves killed %u, resets: queue %u "
	    "graphics %u whole %u; command buffers of VMID 0: %u\n", cez_host_errors(), s->vm_faults, s->priv_faults, s->irqs, s->fw_types,
	    s->waves_killed, s->queue_resets, s->gfx_resets, s->mode2_resets, s->ibs[0]);
	cez_dump(cez_host_chip(), put);
}

int
main(int argc, char **argv)
{
	int r, bad = 0;
	uint64_t off, room;
	char panel[800];

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc < 2)
		return (2);
	alarm(getenv("CEZ_ALARM") != NULL ? atoi(getenv("CEZ_ALARM")) : 300);
	cez_host_start();
	if (getenv("CEZ_BREAK") != NULL)	/* what the chip shall not do (cez.h), from the start on */
		cez_break(cez_host_chip(), (unsigned)atoi(getenv("CEZ_BREAK")));
	if (getenv("CEZ_VM") != NULL) {		/* the chip passed through: amdgpu then reaches VRAM by BAR 0 */
		xkpi_init(0);
		cpu_feature2 |= 1u << 31;
	}
	cez_open = getenv("CEZ_OPEN") != NULL;
	xkpi_wipe_nocheck = getenv("CEZ_COVER") == NULL;	/* this chip runs no shaders, so nothing proves the wipe: CEZ_COVER lets that count */
	if (getenv("CEZ_COVER") != NULL && atoi(getenv("CEZ_COVER")) > 1)
		xkpi_wipe_play = play;
	if (getenv("CEZ_WIPESTUCK") != NULL)	/* every wipe of the shader units hangs, from the start on */
		xkpi_wipe_stuck = 1;
	if (getenv("CEZ_PANEL") != NULL && cez_panel_set(cez_host_chip(), getenv("CEZ_PANEL")) == 0)
		cez_firmware_picture(cez_host_chip());	/* its size may be another one now */
	else if (getenv("CEZ_PANEL") != NULL) {	/* how the panel starts and fails */
		printf("CEZ_PANEL=%s: no such switch\n", getenv("CEZ_PANEL"));
		return (2);
	}
	r = xkpi_main(cez_host_pci(), argv[1]);
	printf("xkpi_main: %d\n", r);
	if (strcmp(argv[1], "discovery") == 0) {	/* it has to stop by itself, and only look */
		if (r != -EBUSY || cez_stats(cez_host_chip())->writes != 0) {
			printf("discovery: %d instead of -EBUSY, %u register writes\n", r, cez_stats(cez_host_chip())->writes);
			bad = 1;
		}
		r = 0;
	}
	if (strcmp(argv[1], "sdma") == 0 && r == 0 && !(xkpi_desk_state(&off, &room) & 1)) {
		printf("the panel's screens are not set aside\n");
		bad = 1;
	}
	if (argc > 2)
		bad += cez_test(argv[2]);
	/* The two prog reports are compared line for line. Other tests can
	 * deliberately leave work waiting or hung and need the live snapshot. */
	cez_host_lock();
	if (!r && !bad && argc > 2 && strcmp(argv[2], "prog") == 0) {
		if (!cez_host_wait_idle()) {
			printf("prog: chip did not go idle before the report\n");
			bad = 1;
		} else if (cez_stats(cez_host_chip())->hung) {
			printf("prog: a queue is hung\n");
			bad = 1;
		}
	}
	cez_panel_end(cez_host_chip());
	cez_panel_text(cez_host_chip(), panel, sizeof(panel));
	printf("panel: %s\n", panel);
	report();
	bad += cez_host_errors() != 0;
	cez_host_unlock();
	if (cez_host_software() != xkpi_gpu_is_lost()) {	/* software drawing exactly when the card is lost, and said once */
		printf("lost: %d, sent back to software: %d times\n", xkpi_gpu_is_lost(), cez_host_software());
		bad = 1;
	}
	printf("cez %s %s: %s\n", argv[1], argc > 2 ? argv[2] : "", r == 0 && !bad ? "ok" : "FAILED");
	cez_host_stalled();
	fflush(stdout);
	_exit(r != 0 || bad);
}
