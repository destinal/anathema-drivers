/* SPDX-License-Identifier: MIT */
/* A pretend Cezanne (Ryzen 5000 APU, 1002:1638): what AMD's driver needs to see of the chip, and nothing it would forgive that the
 * chip would not. No AMD code in it; facts are read from the MIT-licensed amdgpu files named beside them. One thread at a time: the
 * user of the model holds a lock around every call. The same file serves the host test (cez_host.c) and the QEMU device. */
#ifndef CEZ_H
#define CEZ_H
#include <stdint.h>
#include <stddef.h>

struct cez;

struct cez_ops {
	/* memory of the machine, by the address the chip puts on the bus; -1: nothing there the chip may touch */
	int (*dma)(void *ctx, uint64_t pa, void *buf, unsigned int len, int write);
	void (*irq)(void *ctx);				/* the message-signalled interrupt */
	void (*error)(void *ctx, const char *text);	/* the driver did what the chip would not accept */
	void (*kick)(void *ctx);			/* a ring may have work: call cez_run soon */
	uint64_t (*now_ns)(void *ctx);
	void (*note)(void *ctx, const char *text);	/* worth a line in the log, but no error; may be NULL */
};

enum { CEZ_VRAM = 512 << 20, CEZ_BAR0 = 256 << 20, CEZ_DOORBELL = 2 << 20, CEZ_MMIO = 512 << 10 };

/* faults to act out, for the tests */
enum {
	CEZ_SOFT_FAILS = 1,	/* killing a shader's waves (SQ_CMD) does not help */
	CEZ_RING_FAILS = 2,	/* nor does resetting its queue */
	CEZ_SMU_DEAD = 4,	/* the power controller never answers */
	CEZ_BLOCK_FAILS = 8,	/* the graphics block's own reset (GRBM_SOFT_RESET) changes nothing */
	CEZ_GONE = 16,		/* the chip answers nothing: every read is all ones */
	CEZ_DEAF = 32,		/* no ring starts work any more */
	CEZ_PSP_DEAD = 128,	/* the security processor answers nothing */
	CEZ_PSP_STUCK = 256,	/* it sets up its ring, but takes no command from it: no firmware is loaded */
	CEZ_NO_POST = 512,	/* the PC's firmware has not set the chip up: cez_power_lost with it */
	CEZ_KILL_NEXT = 1024,	/* the kill of a shader's waves also takes the shader right behind on that ring, of the same address space (real 5900HS, 2026-12-30) */
	CEZ_COPY_WAITS = 2048,	/* the copy engine stands before its next copy until this is taken back */
	CEZ_NO_IRQ = 64,	/* the interrupt doesn't arrive, though the chip notes it in memory */
};

/* vram: CEZ_VRAM bytes the chip and the BARs share; fb_pa: where the processor sees that memory (the carve-out) */
struct cez *cez_new(const struct cez_ops *ops, void *ctx, uint8_t *vram, uint64_t fb_pa);
uint32_t cez_mmio_read(struct cez *c, uint32_t off);
void cez_mmio_write(struct cez *c, uint32_t off, uint32_t v);
void cez_doorbell(struct cez *c, uint32_t off, uint64_t v, int size);
/* runs the rings a little; 1: more to do at once, 2: something waits (call again after a moment), 0: idle */
int cez_run(struct cez *c);
extern int cez_lull;		/* ns from the end of killed waves to the ring's next program's commands: no more than a moment, and the next job is not hit by the same kill */
extern int cez_open;		/* CEZ_OPEN: see cez.c */
/* the machine took this page back: an error if the chip still has a translation to it */
void cez_page_freed(struct cez *c, uint64_t pa);
void cez_break(struct cez *c, unsigned int how);
/* the PC slept and the chip had no power: as after the PC's start, with the firmware's part done again. Its memory (the carve-out) stays */
void cez_power_lost(struct cez *c);
/* All that the chip keeps, but not its memory: cez_state_size() bytes, for the very same build of the model in the same machine (the same fb_pa). Between two
 * calls of this file nothing is half done, so every such moment will do. cez_load wants a chip from cez_new and says NULL, or what does not fit; the chip
 * is of no use then. now_ns has to go on from where it stood at the save. */
size_t cez_state_size(void);
void cez_save(const struct cez *c, void *to);
const char *cez_load(struct cez *c, const void *from);

struct cez_smu_msg { uint8_t msg, way; uint32_t arg; };	/* way 0: the register itself, 1: through an index/data pair */
struct cez_stats {
	unsigned int errors, vm_faults, priv_faults, irqs, waves_killed, queue_resets, gfx_resets, mode2_resets, writes;
	unsigned int ibs[16];	/* by VMID */
	unsigned int nsmu;
	struct cez_smu_msg smu[1024];
	unsigned int fw_types;	/* images the PSP took */
	unsigned int wipes;	/* of every register and all shared memory of every unit, by the driver, with no program at work */
	unsigned int found;	/* shaders of a program that began with something of another's in the units, or beside it, and command buffers that began with
				 * another's start values */
	int hung;		/* rings standing in an endless shader now */
	unsigned int kinds;	/* of errors: the same words with other numbers are one kind */
	unsigned int same;	/* inside ops.error: how many of this kind there have been, this one included */
};
const struct cez_stats *cez_stats(struct cez *c);
/* the i-th kind of error, in the order they came first: how often, and its first text. 0: there are no more */
unsigned int cez_complaint(struct cez *c, unsigned int i, const char **first);
void cez_dump(struct cez *c, void (*print)(const char *));	/* the rings' state */

/* ---- the panel (cez_dcn.c) ---- */
/* faults and the way the firmware left the panel, "name=value,name=value", at any time; README.md lists them. -1: a name that is not known */
int cez_panel_set(struct cez *c, const char *text);
/* the driver's own line "guard: 3 screens of 0x... bytes for flips at VRAM 0x...": where it may flip to. 0: this line says nothing of it */
int cez_panel_screens(struct cez *c, const char *line);
/* the same said directly: n pictures' places of `each` bytes, one behind the other from `first` on (offsets in the card's memory). Both take the place of
 * all that was said before; cez_panel_set("screens=FIRST:EACH:N") adds to it, "screens=0" forgets it */
void cez_panel_surfaces(struct cez *c, uint32_t first, uint32_t each, unsigned int n);
struct cez_panel {		/* what somebody in front of it sees */
	int lit;		/* 0: black, whatever the memory holds */
	uint32_t offset;	/* of the picture in the carve-out */
	uint32_t width, height, stride, format;	/* stride in bytes; format 8: ARGB8888 */
	uint32_t level;		/* of the backlight, 0 to 65536; 0 if the lamp is off */
	uint32_t frames, flips, latched;
	int pending, lamp, gone;
	uint32_t torn;		/* frames so far that began with one picture and ended with another: an immediate flip while they were drawn */
	uint32_t unchecked;	/* flips that wait for somebody to say where the driver's screens are */
};
void cez_panel(struct cez *c, struct cez_panel *p);
void cez_panel_text(struct cez *c, char *buf, unsigned int len);	/* the same in one line */
/* all switches as they stand, "NAME=VALUE " each, in a fixed order: to compare two chips by; 6000 bytes are enough */
void cez_panel_switches(struct cez *c, char *text, size_t size);
int cez_panel2(struct cez *c, struct cez_panel *p);	/* what the second monitor shows (with pixclk=: what display pipe 1 sends out); 0: there is none (switch two=1) */
/* The display's interrupts, only for who wants them: _next says at what now_ns the next message is due (~0: none; ask again after a kick), _tick sends what is due */
uint64_t cez_panel_next(struct cez *c);
void cez_panel_tick(struct cez *c);
/* the chip had no power: everything the driver set is lost, the firmware has set it up again. slept: S3, and the switches s3 and s3bl count */
void cez_reset(struct cez *c, int slept);
int cez_gone(struct cez *c);
void cez_firmware_picture(struct cez *c);	/* eight coloured bars where the firmware's picture lies */
void cez_panel_end(struct cez *c);	/* at the end of a test: an error if flips could not be checked */
#endif
