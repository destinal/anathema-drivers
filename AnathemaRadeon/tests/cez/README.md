# The pretend Cezanne

amdgpu as the kext has it, running as an ordinary Linux program on a model of the Vega in a Ryzen 5000 APU (1002:1638). No chip, no macOS, seconds
per try. It shows whether the driver does its part right: order, tables, rings, clean-up, what a program can and can't do. It doesn't show
shaders, timing, or whether the real chip agrees with the model.

    DRMKMOD=... FBSD_SYS=.../sys python3 -I build.py --chip-test OUT
    XB_FIRMWARE_DIR=FW radeontrace=0 OUT/cez STAGE[,unload]                     # FW: fetch_firmware.py FW green_sardine
    XB_FIRMWARE_DIR=FW radeontrace=0 radeonapps=1 OUT/cez sdma TEST

It ends with `cez ...: ok` and status 0. Every register and doorbell access traps (the BARs have no access rights), so nothing gets past the model.
Errors (`CHIP ERROR`, with the code places that led there; `llvm-symbolizer -e OUT/cez`): a register that doesn't exist or has no power, a write to the display that a flip, a CRC or the backlight doesn't need,
an address outside the driver's memory, a page table that points outside, a translation used after its page was given back or without an
invalidation, a ring entry read before it was written, a write pointer inside a packet, a queue without firmware, an SMU message sent too early.

| Test | What it shows |
|---|---|
| `prog`, `spaces` | programs' work on every queue; two programs don't meet, the driver's registers are out of reach |
| `compute` | a real shader (GCN 5 code) on the graphics and four compute rings; the model knows what this one does, a real chip runs it |
| `register`, `stray` | one program uses a register it may not set, or its shader an address it has not mapped: the others must go on. `register` needs the reset of the graphics block (xkpi_block.c) |
| `again` | the same 100 times, with another program's work before, behind and beside it. What stands behind it on the graphics ring runs again, and nobody waits for the time-out |
| `reggfx`, `regcomp`, `straygfx`, `straycomp` | one of these at a time, for a real chip |
| `alias`, `closed`, `length` | a buffer given back is nobody else's while the program or the GPU can still reach it; a wrong length or address is refused |
| `endless`, `stubborn`, `stuck`, `double`, `queue` | a job that never ends: ended by its waves, by a reset of the ring; two in a row; what others have on the same queue behind it runs after the reset |
| `sleepwait`, `offwait` | a job that has its VMID and waits for another program when the PC goes to sleep: it runs after waking, without a page fault, and no program is told of a reset |
| `sleeptwo`, `offtwo` | two programs' jobs behind each other on one ring when the PC goes to sleep (chip keeps its power, loses it): either, both or none hangs; and 24 programs whose jobs hang. What ends by itself is not put out, what hangs is, the PC sleeps and the GPU works after waking. CEZ_K: one case |
| `lost` | nothing helps: programs are told, nobody claims a reset |
| `counts` | the driver's count of finished jobs and of the time they took, in all and for each program |
| `exit`, `hog` | a program dies with work under way; one program's share of the memory |
| `exitlate` | the same with two endless jobs on one ring, the first freed 50 ms late (a busy PC): closing stays under a second. Without the look behind an ended job (`kill_heads`) it takes three, and the others wait five |
| `exitlive` | another program's running job is ahead of the hung one when its program closes: that one is not put out, the hung one goes as soon as it is through. Without asking again while closing (`xkpi_app_close`) it takes three seconds |
| `exitpair` | two programs with hung jobs on both kinds of ring close at the same moment, freed late: both are through in two seconds, a third one draws |
| `outlate` | as `exitlate`, but the program is out and keeps its connection: nobody is closing who could ask again |
| `behind` | a long job with more of its own program's work behind and beside it is left alone; one job of another program, and it is cut off, and the log names that other program |
| `vmid`, `reach`, `regread` | what one program's commands can name of another's: its address space, addresses nobody mapped for it, registers |
| `nonsense` | commands that are none, too long, not there, call themselves, or are the kernel's (`CEZ_K` 0 to 5) |
| `twinbuf` | whose buffer a twin may be: the same system program's, whole, mapped there now |
| `twincopy` | the program gives the buffer back, or dies, while the copy engine reads it, and others fill all the memory they get; then another buffer at the same address (`CEZ_K` 0 to 3: start there) |
| `twinlate` | the same for a copy that takes longer than anybody waits |
| `sleeptwin`, `offtwin` | twins over the PC's sleep, five times: the chip keeps its power, or loses it (`CEZ_TWINS=0`: the same without twins) |
| `leftover`, `wiped` | what a program finds of the one before it: in the shader units (the model plays the two shaders for this, only a real chip runs them), in memory |
| `apart` | the same while the other program's job is still at work, and that the units change hands only wiped. With `CEZ_NOWIPE=1` the driver leaves the wipe out: `leftover` and `apart` must fail |
| `seen` | whether a waiting job sees what the CPU writes: it must in uncached memory; in cached memory it is only said (the model: never) |
| `apart` | the driver's wipe between two programs: in place, complete, waited for, on both kinds of queue, after an end and a hang. That it empties the registers only `leftover` on a real chip shows |
| `flood`, `maps` | jobs without end; mappings without end, and lists of sync objects |
| `fuzz`, `work` | random calls, and calls that are nearly right (`CEZ_SEED`, `CEZ_CALLS`) |

`CEZ_DEVICE=15e7`: the chip says it is Barcelo, Cezanne's sister (`CEZ_DEVICE=15e7 tests/run.sh SRC OUT`: the whole list on it); `CEZ_VFCT`: the chip its BIOS table is for.

`CEZ_BREAK` (cez.h) sets from the start what the chip shall not do; 4 = the power controller never answers, 8 = the reset of the graphics block changes nothing.

| File | |
|---|---|
| `cez.c`, `cez_cp.c` | the chip: registers, page tables, interrupts, PSP, SMU; the command processors. No dependency on the test: a QEMU device uses the same files |
| `cez_dcn.c` | the display: one lit pipe with its frame count, flips, CRC, backlight and faults. Every rule names its place in AMD's code |
| `cez_out.c` | the second output: its plug sensor and the faults of one |
| `cez_i2c.c` | HDMI's i2c line and the monitor on it: EDID, SCDC, faults |
| `cez_two.c` | display pipe 1 (switch `two=1`): power, clocks, timing and the way to the memory; its flips, counts and faults run in cez_dcn.c |
| `cez_dig.c` | from pipe 1 to the HDMI socket: DIG1, PHY B and its PLL (pipe 1's pixel clock), what the monitor sees |
| `cez_bios.c` | a BIOS image with HDMI's tables (`cez_vfct_hdmi`), written for this model: what a vendor's tables do isn't known here |
| `cez_bios_test.c`, `atom_shim.h` | runs those tables with AMD's atom.c on the display alone |
| `cez_dcn_real.h` | what a real chip's display registers held after its firmware (2026-12-27): the panel's start values |
| `cez_dcn_test.c`, `cez_dcn_mutants.h` | its own test, without a driver, on a clock set by hand; then every rule broken on purpose and every switch dead: each must be noticed |
| `gen_regs.py` | the list of registers, from AMD's MIT-licensed headers, at build time |
| `cez_host.c` | the machine: memory, BARs, interrupt, programs' mappings. Pages the kernel or a program still maps make it panic as macOS does |
| `cez_vbios.c` | a BIOS image with nothing in it but what amdgpu asks for |
| `cez_progs.c`, `cez_test.c` | the programs, main |
| `cez_mac.c` | the same programs in macOS, against the kext, with the model as a QEMU device |
| `run_nochip.sh`, `nochip/` | `cez_mac.c` on a Linux host in a Mac without the chip: it has to say so |

## The panel

`CEZ_PANEL="name=value,..."` sets faults from the start, `cez_panel_set` at run time: `noflip=N` (-1 for good), `nocount=1|2`, `gone=1`, `goneflip=N`, `gonehalf=1`, `underflow=BITS`,
`dark=1|2|3`, `s3=0..3`, `s3bl=1`, `wake=1`, `nobl=1`, `inuse=0|1`, the odd answers and interrupt faults below, `clk=1|2` with `clkreg=MASK`, `clkpct=N`, `clkdrop=SECONDS` for the four running clocks (too slow, all ones; which; how slow; only after so long lit); `panel=0..4`, `hz=`, `vstartup=`, `fbbase=`, `count=`, `immediate=`, `blframe=`, `blaux=`, `blus=`, `pitch=` light it anew. A name it doesn't know is refused.
The last line of a run says what the panel did (`panel: lit=1 vram=... flips=... latched=... errors=0`). Flips may only go to the firmware's picture and to the driver's screens. The model
has to be told where those are: by the driver's log line `guard: N screens of ... bytes for flips at VRAM ...`, which the host test reads while it runs, or by the switch
`screens=FIRST:STEP[:COUNT]` (offsets in the card's memory; STEP from one screen to the next; COUNT 1 if left out), at any time and without lighting the panel anew. Each `screens=` adds a range,
`screens=0` forgets all, the log line takes the place of all. Until then flips are only counted (`unchecked=`), and they are checked once the screens are named; some left at the end are an error.
Errors are counted by kind, the same words with other numbers: the first of every kind are printed, and the end lists each kind with its count.

The picture's size, its address, the pitch (1920, with rows of 7680 bytes) and FB_LOCATION (0xf400/0xf41f) are as a real 1002:1638 showed them after its firmware: 1920x1200, format 8,
at the start of the card's memory, only pipe 0 lit. `pitch=1919` is the value AMD's driver would write; rows are 7680 bytes either way.

A driver should be run on all five panels, at least 0, 1 and 3. `panel=0`, the default, starts with the registers of that real laptop: 2080x1271 in all, 120 Hz, VSTARTUP 13, the CRC windows empty,
FLIP_CONTROL 0x04100000, the backlight at 34.8 %. `panel=1` is an invented one: 2200x1245, 60 Hz, VSTARTUP 30, FLIP_CONTROL 0, 80 %.
`panel=2`: 2560x1600 at 60 Hz, rows of 10240 bytes. `panel=3`: 1366x768 at 60 Hz, rows of 5632 bytes, so 42 pixels at the end of each row are not shown (`panel=3,hz=120` for a faster one).
`panel=4`: 2560x1600 at 120 Hz. These three are invented, too; their times are those of the DMT list. The picture's size is then in the registers, `cez_panel` and the boot framebuffer.
`panel=` brings its own rate and VSTARTUP, so it goes before `hz=` and
`vstartup=`. `inuse=0`, the default: SURFACE_INUSE and its high half always read 0, as they did on the real chip while the firmware's picture was shown. Whether they work after a flip isn't
known, so `inuse=1` makes them do so from the first flip on; a driver should bear both. EARLIEST_INUSE works in either case.

Some registers move by themselves, as on the real chip: DCHUBP_CNTL bits 1, 3 and 16, OTG_STATUS and the line counters. A driver that compares them with an earlier value will fail here.

A flip lands at VUPDATE, the frame count rises at the start of vsync: a count that went up doesn't say that the flip has landed.

The flip type (FLIP_CONTROL bit 1) may be written before each flip, as AMD's code does. An immediate flip lands at the next line, in the middle of the picture too; that frame's checksum is then
that of neither picture, and `torn=` counts it. Changing the type while a flip is pending, and an immediate flip on a blanked pipe, are errors.

All that AMD's function writes with a flip may be written: VMID_SETTINGS_0, SURFACE_CONTROL and the meta, secondary and chroma addresses, with the values of a plain RGB picture, which are 0.
Anything else there (DCC, protected memory, stereo, another VMID) is an error that says which.

### The second output

`two=1` adds display pipe 1 and the way to an HDMI socket; `pipe=1` makes the rest of a text pipe 1's. The panel's line then has `pipe1=lit` (the pipe sends a picture) and `hdmi=lit` (the monitor shows it), or `dark:` and the first missing
link. The pixel clock comes from PHY B as the driver's calls of the BIOS tables set it; `pipe=1 pixclk=HZ` puts another in its place. `hpd1=1` plugs the monitor in. Faults: `plllock=US` (-1 never), `digstuck=1`, `lanedeaf=MASK`,
`hdmipull=N` and `hdmicut=N` (plug or power gone at the Nth write). AMD's driver leaves this PHY to the BIOS, so its order, answers and times are assumed.

### Odd answers

`odd=1` all zero, `2` all ones, `3` random (the same row in every run), `4` a frame count that jumps 1000 back, `5` one far ahead; `odd=0` ends it. Only what is read is wrong: the panel goes on, and writes count.
`oddreg=MASK` says which: 1 frame count, 2 FLIP_CONTROL, 4 SURFACE_INUSE and EARLIEST_INUSE, 8 DCHUBP_CNTL (underflow), 16 PWRSEQ_STATE, 32 OTG_STATUS and the line counters, 64 the backlight's lock,
128 the two interrupt registers; 0 all of them. `oddn=N`: only the next N reads, -1 for good. `odd=` begins anew with all registers for good, so it goes first: `odd=2,oddreg=1,oddn=3`.
A driver that writes back what it read (FLIP_CONTROL = all ones) makes an error, as with a chip that would take it.

### Interrupts of the display

Three, all off until the driver sets their enable bit: VSTARTUP (what AMD uses as vblank), VUPDATE without lock, and flip done, in OTG_GLOBAL_SYNC_STATUS and DCSURF_SURFACE_FLIP_INTERRUPT. They come through
the interrupt ring like those of the engines, client 4, sources 0x3c, 0x57, 0x4f. Each has a mark that stands until the driver clears it, and while it stands no other comes.
Faults: `irqlost=N` (the next N never come, -1 all), `irqlate=US`, `irqtwice=1`, `irqflood=N` a second (of the first enabled kind), `irqunasked=1` (they come though nobody enabled them), `irqkind=MASK` for which (1 VSTARTUP, 2 flip,
4 VUPDATE, 0 all). A flood, seconds and unasked ones never fill more than half of the ring; `noirq=` counts what was lost or left out, `irqs=` what was sent.

### Only the panel, in a program of your own

No amdgpu, no firmware files, no threads, no timers: time is what your `now_ns` says, and the model catches up whenever it is asked something. All of it is in `cez.h`:

```c
struct cez *cez_new(const struct cez_ops *ops, void *ctx, uint8_t *vram, uint64_t fb_pa);  /* a lit chip. vram: your CEZ_VRAM (512 MB) bytes; fb_pa: only what FB_OFFSET shows (>> 24) */
uint32_t cez_mmio_read(struct cez *c, uint32_t off);              /* off in BYTES: the register's dword number * 4 */
void cez_mmio_write(struct cez *c, uint32_t off, uint32_t v);
int cez_panel_set(struct cez *c, const char *text);               /* the switches; -1: a name or a value it doesn't take */
void cez_panel_surfaces(struct cez *c, uint32_t first, uint32_t each, unsigned int n);  /* where flips may go: n places of `each` bytes from `first` on */
int cez_panel_screens(struct cez *c, const char *line);           /* the same from the driver's log line; 0: the line doesn't say it */
void cez_panel(struct cez *c, struct cez_panel *p);               /* what somebody in front of the panel sees */
void cez_panel_text(struct cez *c, char *buf, unsigned int len);  /* the same in one line */
unsigned int cez_complaint(struct cez *c, unsigned int i, const char **first);  /* the i-th kind of error: how often, and its first text; 0: no more */
void cez_firmware_picture(struct cez *c);                         /* eight bars where the firmware's picture lies */
uint64_t cez_panel_next(struct cez *c);                           /* when (now_ns) the display's next interrupt is due, ~0: none. Ask again after a kick */
void cez_panel_tick(struct cez *c);                               /* sends those that are due */
void cez_reset(struct cez *c, int slept);                         /* no power for a moment; 1: S3, and s3= and s3bl= count */
void cez_panel_end(struct cez *c);                                /* at the end: an error for flips never checked, or a backlight left locked */
const struct cez_stats *cez_stats(struct cez *c);                 /* ->errors: what the chip would not have forgiven */
```

`struct cez_ops` is yours: `dma` (memory of the machine: the display uses it for the interrupt ring only; without interrupts return -1), `irq`, `kick` (may do nothing; with the display's interrupts on: ask `cez_panel_next` anew), `error` (one text per error), `now_ns`.
Registers go by absolute dword number: a display register's number in the headers + 0x34c0 (all that are lit here lie in that segment). `struct cez` is given back with `free`.
Time never runs backwards. One thread at a time. Interrupts of the display come only from `cez_panel_tick`.

`example.c`, complete:

```c
#include "cez.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SEG = 0x34c0, FRAME_COUNT = SEG + 0x1b4c, ADDR_LOW = SEG + 0x60a, ADDR_HIGH = SEG + 0x60b, FLIP_CONTROL = SEG + 0x61b };
#define CARD 0xf400000000ull		/* the card's memory as the display names it */

static uint64_t now = 1000000000;

static int no_dma(void *ctx, uint64_t pa, void *buf, unsigned int len, int write) { return -1; }
static void nothing(void *ctx) { }
static void error(void *ctx, const char *text) { printf("CHIP ERROR %s\n", text); }
static uint64_t now_ns(void *ctx) { return now; }

static struct cez *chip;
static uint32_t rd(uint32_t dword) { return cez_mmio_read(chip, dword * 4); }
static void wr(uint32_t dword, uint32_t v) { cez_mmio_write(chip, dword * 4, v); }
static void wait_us(uint64_t us) { now += us * 1000; }

static void show(const char *when)
{
	struct cez_panel p;

	cez_panel(chip, &p);
	printf("%-10s lit %d, picture at %#x, %ux%u, rows of %u bytes, pending %d, count %u, errors %u\n", when, p.lit, p.offset, p.width, p.height, p.stride,
	    p.pending, rd(FRAME_COUNT), cez_stats(chip)->errors);
}

int main(void)
{
	static const struct cez_ops ops = { no_dma, nothing, error, nothing, now_ns };
	uint32_t size = 0x8d0000, first = size;		/* three surfaces behind the firmware's picture, 1920 * 1200 * 4 bytes rounded up */
	uint8_t *vram = calloc(1, CEZ_VRAM);
	int i;

	chip = cez_new(&ops, NULL, vram, 0x3f0000000ull);
	cez_firmware_picture(chip);
	cez_panel_surfaces(chip, first, size, 3);
	show("start");

	memset(vram + first, 0x55, size);		/* draw, then flip: high half, low half */
	wr(ADDR_HIGH, (uint32_t)((CARD + first) >> 32));
	wr(ADDR_LOW, (uint32_t)(CARD + first));
	show("armed");
	for (i = 0; (rd(FLIP_CONTROL) & 0x100) && i < 100; i++)
		wait_us(500);
	printf("landed after %d us\n", i * 500);
	show("landed");

	cez_panel_set(chip, "noflip=1");		/* the next one never lands */
	wr(ADDR_HIGH, (uint32_t)((CARD + first + size) >> 32));
	wr(ADDR_LOW, (uint32_t)(CARD + first + size));
	wait_us(100000);
	show("stuck");

	cez_panel_set(chip, "gone=1");
	printf("gone: %#x\n", rd(FRAME_COUNT));
	cez_panel_set(chip, "gone=0");
	cez_panel_end(chip);
	i = cez_stats(chip)->errors != 0;
	free(chip);
	free(vram);
	return i;
}
```

Built from four files and one generated header (`INC` = drm-kmod's `drivers/gpu/drm/amd/include`):

    mkdir regs && python3 -I gen_regs.py INC regs/cez_regs.h
    cc -O2 -I. -Iregs -o example example.c cez.c cez_cp.c cez_dcn.c cez_out.c cez_i2c.c cez_two.c cez_dig.c && ./example

The display's own test is built the same way, with `cez_dcn_test.c` in place of the example and `-DCEZ_MUTANTS`.

`cez_save` puts the whole chip into `cez_state_size()` bytes and `cez_load` into a new chip of the same build, or says why not (another build, another place of the memory).
Video memory and rings belong to whoever made the chip and are saved there. With `CEZ_SAVE_EVERY=N` in the environment the display's test saves, throws away and loads its chip
before every Nth access: nothing may change.

Block versions and register bases are those Linux shows for a real Ryzen 9 5900HX. Two things are deduced from what amdgpu expects, and not from a document: WAIT_REG_MEM
with a write compares under its mask, and WRITE_DATA to destination 8 (the save area) is ignored.
