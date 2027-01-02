/* SPDX-License-Identifier: MIT */
#ifndef CEZ_INT_H
#define CEZ_INT_H
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cez.h"
#include "cez_regs.h"

enum { NREG = CEZ_MMIO / 4, HQD_FIRST = GC_CP_MQD_BASE_ADDR, HQD_LAST = 0x32a0, NHQD = HQD_LAST - HQD_FIRST, SH_FIRST = 0x2c00, NSH = 0x400 };
enum { HUB_GFX, HUB_MM };
enum { R_GFX, R_COMPUTE, R_SDMA };
enum { TLB = 4096, IBDEPTH = 3 };

struct hub { uint32_t fb_base, fb_top, fb_off, sys_lo, sys_hi, l1, ctx0, ctx0_base, ctx0_start, ctx0_end, sem, req, ack, f_stat, f_lo, f_hi; };

struct queue {			/* a compute queue's registers, by me, pipe and queue */
	uint32_t hqd[NHQD];
};

struct ib { uint64_t va; uint32_t len, pos; int vmid; };

struct ring {
	const char *name;
	int type, hub, on, me, pipe, q;
	uint64_t base, rptr, wptr, rptr_va;
	uint32_t size;		/* dwords */
	uint32_t db;		/* doorbell, bytes */
	int depth;
	struct ib ib[IBDEPTH];
	uint32_t sh[NSH];	/* SET_SH_REG */
	uint64_t sh_by[NSH];	/* and whose command it was: a program's address space, 0 the driver */
	int kill_next;		/* CEZ_KILL_NEXT: 1 + the VMID whose next shader is lost */
	int hung, hung_vmid;	/* 1 in an endless shader, 2 the processor stopped, 3 the same at a refused register: only a reset of the graphics block helps */
	int waiting;
	uint32_t wait[7];	/* the packet it stands at */
	uint64_t seen_pa;	/* a program's wait for a word in cached memory: where it is, 0 for none, and what the cache holds of it */
	uint32_t seen;
	uint32_t skip;		/* COND_EXEC: dwords to pass over */
	int dropping;		/* after CP_VMID_RESET: passes over whatever stands in the ring, up to a fence with EXECUTE */
	uint64_t lull;		/* cez_lull: no program's commands before this time */
	int no_report;		/* the next RELEASE_MEM does nothing */
	struct queue *hq;
	uint32_t last_op;
};

struct tlb { uint64_t vpn, pte; uint8_t hub, vmid, valid; };

enum { NRING = 11 };		/* graphics, the kernel's own queue, eight compute, the copy engine */

/* the display (cez_dcn.c): pipe 0. Times are in pixels since the timing generator started, line 0 of a frame is the start of its vsync */
enum { P_NOFLIP, P_NOCOUNT, P_GONE, P_GONEFLIP, P_GONEHALF, P_UNDERFLOW, P_NOBL, P_INUSE, P_S3, P_S3BL, P_WAKE, P_SCREENS,
	P_ODD, P_ODDREG, P_ODDN, P_IRQLOST, P_IRQLATE, P_IRQTWICE, P_IRQFLOOD, P_IRQUNASKED, P_IRQKIND, P_CLK, P_CLKREG, P_CLKPCT, P_CLKDROP,
	P_HPD0, P_HPD1, P_HPD2, P_HPD3, P_HPD4, P_HPDBOUNCE, P_HPDBOUNCEMS, P_HPDDEAF, P_HPDONES, P_HPDSTART,
	P_EDID, P_EDIDFILE, P_EDIDSUM, P_SCDC, P_I2CNONE, P_I2CSTUCK, P_I2CNACK, P_I2CSLOW, P_I2CPULL, P_I2CTIMES, P_PLLLOCK, P_DIGSTUCK, P_LANEDEAF, P_HDMIPULL, P_HDMICUT, P_PIXCLK, P_DARK,
	/* from here on: how the firmware left it; setting one lights the panel anew */
	P_HZ, P_VSTARTUP, P_FBBASE, P_COUNT, P_IMMEDIATE, P_BLFRAME, P_BLAUX, P_BLUS, P_PITCH, P_TWO, P_PANEL, P_N };

/* at most one flip lands per line, and the checksum looks back two frames at most */
enum { SHOWN = 4096 };
enum { NPLUG = 5 };

enum { RANGES = 16, DOUBTS = 64, KINDS = 512, QUEUE = 1024 };
struct range { uint32_t first, each, n; };	/* n places of `each` bytes, one behind the other */

enum { CEZ_I2C_BUFFER = 538 };	/* dce_i2c_hw.h: I2C_HW_BUFFER_SIZE_DCE100 */
struct dcn {
	uint64_t t0, froze;		/* ns it started; pixels at which it hung */
	uint32_t count0, froze_count;
	uint64_t base, fw;		/* the carve-out and the firmware's picture, as the display addresses them */
	uint64_t inuse, earliest;	/* scanned now; the oldest still held */
	uint64_t armed, latch, armed_at;	/* armed_at: ns */
	int pending, stuck, high_fresh, dark, armed_now;	/* armed_now: the pending flip is an immediate one */
	struct shown {			/* what was taken over: address, when, and when the one before it is let go */
		uint64_t addr, from, settle;
	} shown[SHOWN];
	uint32_t nshown, nsettled, torn;	/* entries ever; of these the ones let go of; frames with two pictures in them */
	uint64_t torn_frame;
	uint16_t hi[2];			/* high halves kept by the last read of the low ones: INUSE, EARLIEST_INUSE */
	uint64_t crc_from, crc_frame;
	uint32_t crc[2];
	uint32_t flips, latched, nrange, ndoubt;
	struct range range[RANGES];	/* where the driver's screens are, as far as somebody has said */
	struct { uint32_t off, n; } doubt[DOUBTS];	/* while nobody has: where flips went, and how many */
	uint32_t unchecked, lost;	/* flips nobody could check yet; of these the ones to more places than fit above, which nobody ever can */
	int said;			/* that they are not checked */
	uint64_t uf_frame, bl_due;	/* bl_due: ns the lamp takes the written level over; 0: it has */
	uint32_t second;		/* the high half of the secondary address the firmware left */
	uint32_t bl_cntl, bl_period, bl_boot[4];	/* what the lamp gets; the firmware's CNTL, CNTL2, PERIOD_CNTL, REF_DIV */
	uint64_t rnd, clk_t;		/* clk_t: ns clkdrop= counts from */
	uint32_t clk_reads, clk_bad;	/* reads of the four clocks; of these the ones answered wrong */
	uint64_t nev[3], flood_at;	/* how often VSTARTUP and VUPDATE have come; ns of the flood's next message, 0: it has not begun */
	struct { uint64_t due; uint32_t kind, n; } q[QUEUE];	/* messages on their way, ns */
	uint32_t nq, irq_sent, irq_lost;
	/* the sockets (cez_out.c), HPD0 to HPD4, ns: the last hand on the plug, how it bounces, how far the filter has got, since when the sensor is on */
	struct plug {
		uint64_t t, phases, len, done, on;
		int in, seen;		/* the plug is in; what the filter lets through */
		uint32_t reads;		/* of its status register */
	} plug[NPLUG];
	/* HDMI's i2c line and the monitor on it (cez_i2c.c) */
	struct i2c {
		uint8_t buf[CEZ_I2C_BUFFER], rx[CEZ_I2C_BUFFER];	/* the engine's; what the running transfer will have brought */
		uint32_t index, fill, have, got, status, result, trans[4], ntrans;	/* bytes: to send, readable, brought */
		int owned, rd, running, faulty, plugged;
		uint64_t from, until, bit, gone_at, pull_at;	/* ns */
		int64_t left;		/* transfers i2ctimes= still spoils */
		struct monitor {
			uint8_t scdc[256], edid_at, scdc_at;
		} mon, before;		/* now; when the transfer began */
		uint8_t edid[256];
		uint32_t nedid, gos, bad, bytes;
	} i2c;
	int64_t set[P_N];
};

struct cez {
	struct cez_ops op;
	void *ctx;
	uint8_t *vram;
	uint64_t fb_pa;
	uint32_t r[NREG];
	uint8_t blk[NREG];	/* block + 1; 0: no such register */
	uint8_t off[B_COUNT];	/* the block has no power */
	struct queue hq[4][4][8];
	uint32_t sh_mem[16][2], smu_table[2];
	uint32_t mm_index, mm_index_hi, pcie_index;
	struct ring ring[NRING];
	struct tlb tlb[TLB];
	int smu_busy;
	uint32_t psp_rptr;
	uint64_t psp_ring;
	uint32_t psp_size;
	int tmr;
	uint8_t fw[128];	/* by gfx_fw_type: loaded */
	uint32_t ih_wptr;
	int ih_masked;
	uint64_t left_by;	/* the address space whose shaders used the units last (its page directory); 0: wiped since */
	uint32_t wiped[2], wiping[2];	/* units: vector registers and shared memory, scalar registers; begun and not waited for yet */
	uint64_t marked_by;	/* whose leave shader (cez_progs.c) filled the units; 0: wiped since */
	int waves_left;		/* the processors were reset under running waves, but not the shader units */
	unsigned int how;
	struct cez_stats st;
	int quiet;		/* inside a fault's own report */
	int gone;		/* the card has left the bus */
	struct dcn dcn;
	struct kind {			/* complaints that differ only in their numbers are one kind */
		uint32_t n;
		char key[300], first[320];
	} kind[KINDS];
	/* display pipe 1 is a second struct cez right behind the first, of which only dcn and pipe 0's display registers are used (cez_two.c). In that one: */
	struct cez *main;	/* the first; NULL in the first itself */
	/* DIG1 and PHY B (cez_dig.c), in the first chip: the PLL has locked, or will (ns); lanes that have answered and those awake; writes since the last switch */
	struct dig { int locked, cut, moved; uint64_t due, ack_due[4]; uint8_t ack, awake; int64_t count; } dig;
	struct { int on, locked; uint64_t hz; } two;	/* the timing generator runs; the driver holds the update lock; its pixel clock */
};
static inline struct cez *cez_second(struct cez *c) { return (c->main == NULL && c->dcn.set[P_TWO] ? c + 1 : NULL); }

extern const struct hub cez_hubs[2];
void cez_err(struct cez *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
const char *cez_reg_name(uint32_t reg);
/* who: 0 the processor, 1 a ring in VMID 0 */
uint32_t cez_rreg(struct cez *c, uint32_t reg);
void cez_wreg(struct cez *c, uint32_t reg, uint32_t v);
/* memory as a client of the hub sees it. 0, or -1 after reporting a fault */
int cez_vm(struct cez *c, int hub, int vmid, uint64_t va, void *buf, uint32_t len, int write, const char *who);
/* the page's place in memory if the graphics block keeps it in its cache, 0 if it is mapped uncached or not there */
uint64_t cez_cached(struct cez *c, int vmid, uint64_t va);
void cez_flush(struct cez *c, int hub, int vmid);
void cez_iv(struct cez *c, int client, int src, int ringid, int vmid, const uint32_t *data);
/* cez_dcn.c */
void cez_dcn_start(struct cez *c, int dark);	/* the firmware lights the panel; dark: 1 no timing, 2 the plane blank, 3 the output blank */
void cez_dcn_woke(struct cez *c);
uint32_t cez_dcn_read(struct cez *c, uint32_t reg);
uint32_t cez_clk_read(struct cez *c, uint32_t reg);
int cez_dcn_write(struct cez *c, uint32_t reg, uint32_t v);	/* 0: refused */
/* the same for pipe 1's chip; registers are pipe 0's numbers */
uint64_t cez_pipe_advance(struct cez *k);
int cez_pipe_write(struct cez *k, uint32_t reg, uint32_t v);
uint32_t cez_pipe_row(struct cez *k);
void cez_pipe_new(struct cez *k, uint64_t base);
void cez_pipe_clock(struct cez *k, int on, uint64_t hz);
void cez_pipe_rearm(struct cez *k);	/* a waiting flip, after the lock */
void cez_pipe_forget(struct cez *k);	/* events of the past do not come again under another timing */
/* cez_two.c; c is the first chip */
void cez_two_start(struct cez *c);
void cez_two_settle(struct cez *c);
const char *cez_two_missing(struct cez *c);
void cez_two_text(struct cez *c, char *buf, unsigned int len);
int cez_two_read(struct cez *c, uint32_t reg, uint32_t *v);	/* as below */
int cez_two_write(struct cez *c, uint32_t reg, uint32_t v);
uint32_t cez_two_reg(struct cez *c, uint32_t reg);	/* as stored */
/* cez.c */
void cez_phy_there(struct cez *c, int there);
/* cez_dig.c */
int cez_dig_mine(uint32_t reg);
void cez_dig_start(struct cez *c);
void cez_dig_set(struct cez *c, int which);
void cez_dig_now(struct cez *c);
uint64_t cez_dig_next(struct cez *c);
uint64_t cez_dig_clock(struct cez *c);	/* pipe 1's pixel clock from PHY B, Hz; 0: none */
const char *cez_dig_missing(struct cez *c);
void cez_dig_text(struct cez *c, char *buf, unsigned int len);
int cez_dig_read(struct cez *c, uint32_t reg, uint32_t *v);	/* as below */
int cez_dig_write(struct cez *c, uint32_t reg, uint32_t v);
/* cez_i2c.c */
void cez_i2c_start(struct cez *c);
void cez_i2c_now(struct cez *c);
void cez_i2c_hand(struct cez *c);
void cez_i2c_set(struct cez *c, int which);
const char *cez_i2c_file(struct cez *c, const char *s, int take);	/* the text after the file's name; NULL: no EDID */
int cez_i2c_read(struct cez *c, uint32_t reg, uint32_t *v);	/* as below */
int cez_i2c_write(struct cez *c, uint32_t reg, uint32_t v);
/* cez_out.c */
void cez_out_start(struct cez *c);
void cez_out_new(struct cez *c);
void cez_hpd_hand(struct cez *c, int n);
int cez_out_read(struct cez *c, uint32_t reg, uint32_t *v);	/* 0: not its register */
int cez_out_write(struct cez *c, uint32_t reg, uint32_t v);	/* -1: not its register */
/* cez_cp.c */
void cez_ring_doorbell(struct cez *c, uint32_t off, uint64_t v);
void cez_queue_map(struct cez *c, int me, int pipe, int q, int on);
void cez_kill_vmid(struct cez *c, int vmid);
void cez_vmid_reset(struct cez *c, uint32_t mask);
int cez_queue_reset(struct cez *c, int me, int pipe, int q);
void cez_grbm_reset(struct cez *c, uint32_t bits);
void cez_gfx_setup(struct cez *c);
void cez_sdma_setup(struct cez *c);
const struct ring *cez_vmid_busy(struct cez *c, int vmid);
struct ring *cez_ring_of(struct cez *c, int me, int pipe, int q);
#endif
