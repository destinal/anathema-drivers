// hgt: the 3D engine of Intel's Haswell graphics (Gen7.5 GT2), portable core: bring-up, GGTT, separate address spaces,
// ring submission, hang detection and reset. No IOKit in here: the kext (hw glue in backend.cpp), the simulated chip
// (tests/sim.h) and the vfio harness (tests/hgt_vfio.cpp) supply registers, memory and time through HgtOps.
//
// One client's work is on the ring at a time. A change of client waits until the engine is idle and stops it, saves the
// old client's registers while its own page directory is still loaded, loads the new directory with the ring disabled,
// and starts again (docs in README.md). Linux switched directories from inside a running ring, found that unstable on
// Gen7 and gave up separate spaces; one space for everybody would let any program read any other's pictures.
//
// The caller serialises all calls (one lock). hgtPump() does the work; call it on an interrupt and from a timer.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>
#ifndef HGT_GEN
#define HGT_GEN 7                      // 8: Broadwell, see hgt_regs.h
#endif

struct HgtMem {                         // DMA memory, zeroed, write-back cached (the chip shares the CPU's last level cache)
	void *cpu;
	uint64_t *bus;                      // address of each 4 KB page as the chip sees it
	uint32_t pages;
	void *handle;                       // the supplier's
};

struct HgtOps {
	void *ctx;
	uint32_t (*rd)(void *ctx, uint32_t reg);
	void (*wr)(void *ctx, uint32_t reg, uint32_t v);
	uint64_t (*now)(void *ctx);         // ns
	void (*delay)(void *ctx, uint32_t us);
	bool (*alloc)(void *ctx, uint32_t pages, HgtMem *out);
	void (*free)(void *ctx, HgtMem *m);
	bool (*read)(void *ctx, uint64_t bus, void *to);    // copies a client's 4 KB page into the kernel's memory
	uint64_t (*random)(void *ctx);
	void (*log)(void *ctx, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
	bool (*step)(void *ctx, uint32_t stage, const char *what) = nullptr;    // first starts on a new chip: asked before each stage, false = not this one. None: all of them
	void (*name)(void *ctx, uint32_t pid, char *to, uint32_t n) = nullptr;      // a program's, for the log
};

enum {
	HGT_GUARD = 128,                    // entries above the display's range that we leave alone: it reads ahead
	HGT_GGTT_END = 524288,
	HGT_SPACES = 128,                   // clients at once; [0] is the kernel's own
	HGT_RING_PAGES = 64,
#if HGT_GEN == 8
	HGT_CTX_PAGES = 18,                 // GEN8_CXT_TOTAL_SIZE
	HGT_PTS = 1024,                     // page tables for a client's 2 GB
	HGT_COPY_PTS = 24,                  // and for the window behind them, where its jobs' checked copies are read-only
	HGT_DIR_PLACES = 16,
#else
	HGT_CTX_PAGES = 17,                 // HSW_CXT_TOTAL_SIZE
	HGT_PTS = 512,
	HGT_DIR_PLACES = 4,
#endif
	HGT_JOBS = 256,                     // jobs waiting or running
	HGT_JOB_BATCHES = 16,               // batches in one job
	HGT_COPY_PAGES = 12288,             // 48 MB for the copies of all jobs' batches, in pieces of 1 MB, each taken when first needed
	HGT_CHECKS = 4,                     // batches being checked at once
	// What one process and what one user's processes together may have of each: something is always left for other users
	HGT_OWN_SPACES = 8, HGT_OWN_JOBS = 64, HGT_OWN_COPY = 2304,
	HGT_USER_SPACES = HGT_SPACES * 3 / 4, HGT_USER_JOBS = HGT_JOBS * 3 / 4, HGT_USER_COPY = HGT_COPY_PAGES * 3 / 4, HGT_USER_CHECKS = HGT_CHECKS - 1,
};
static const uint64_t HGT_VA_SIZE = 1ull << 31;       // addresses a client has
#if HGT_GEN == 8
static const uint32_t HGT_COPY_VA = 1u << 31;         // there it sees the copies of its own waiting and running jobs, and nobody can write them: page n of the copies' memory is page n of the window
#endif

enum { HGT_OK = 0, HGT_EINVAL = -1, HGT_ENOMEM = -2, HGT_EFULL = -3, HGT_EDEAD = -4, HGT_ELOST = -5, HGT_EREFUSED = -6, HGT_EAGAIN = -7, HGT_ESTAGE = -8 };     // ESTAGE: ended where HgtOps::step said so, nothing is wrong

// The program behind a connection. A number is used again and a program can start itself anew: what stays is whose it is and its code
struct HgtOwner { uint32_t pid, uid; uint8_t code[20]; };       // pid 0: nobody's. code: the signature's hash of the code

// The engine is shared between users first and then between a user's processes: else whoever starts more processes gets more. WindowServer is a user of its own
struct HgtUser {
	uint32_t uid, refs, jobs;           // refs: its processes. With none it is remembered until the place is needed, so that leaving pays no debts
	uint64_t used, floor;               // time on the engine and for checking batches; HgtProgram.used of its process that had the engine last
	uint64_t endedAt;                   // when its last job ended: from then on what it had more than others wears off
	uint64_t lost, lostAt;              // what its programs' accounts took (HGT_LOST_*); right for this time
	uint32_t spent;                     // as in HgtAccount
};
// What is held against a program: kept when it is gone, until the place is needed, or whoever starts again would begin anew
struct HgtAccount {
	HgtOwner who;                       // its user and code count, not its number
	uint32_t refs;                      // processes that run it
	uint64_t lost, lostAt;              // time that others lost to its jobs; right for this time
	uint64_t knownNs, knownUntil;       // how long those of its long jobs take that come to an end
	uint32_t spent;                     // jobs that were given more time for that since it owes, and had to be stopped all the same: HGT_SPENT_MOST, or one that ends now and then would pay for any number that don't
};
// A process and what it has of the engine, through all its connections
struct HgtProgram {
	HgtOwner who;
	HgtUser *user;
	HgtAccount *account;
	uint32_t refs, jobs, copy, checks;  // connections; jobs waiting or running; pages of copies; batches being checked
	bool ran;                           // one of its jobs has ended
	uint64_t used, given;               // time on the engine and for checking its batches, to share it out evenly; what of that it only started with, not to be ahead of the others
	uint64_t longUntil, longNs;         // now + ten times what its long jobs took lately: the tenth of the time that they may take wears it off. How long one of them takes
	uint64_t endedAt, since;            // when its last job ended; since when it has had a job waiting or running, or its last one's end
};
static const uint64_t HGT_PICTURE_NS = 16000000;       // a job or part of one that took longer than a picture of the desktop's may: the engine is kept for short ones for as long afterwards
static const uint64_t HGT_LONG_NS = 50000000, HGT_LONG_FEW_NS = 100000000, HGT_LONG_FOR_NS = 30ull * 1000000000;     // a long job; a program with no more of them lately isn't held back; so long it is known for them at most
static const uint64_t HGT_NEXT_NS = 20000000, HGT_KEEP_NS = 6ull * 1000000000, HGT_HOLD_NS = 500000000, HGT_IDLE_NS = 20000000;       // so soon after a job the next one of its program is expected; so long the engine is kept for short jobs at most, for those of the same user and before new programs, and so long idle
enum { HGT_IDLE_PER_USE = 8, HGT_KEEP_PER_JOB = 4 };    // idle also for so many times what the short jobs used; nobody is held back for more than so many of its own long jobs
static const uint32_t HGT_ANY_USER = ~0u, HGT_DESKTOP = 88;      // _windowserver: never held back, as nobody sees anything without it

struct HgtSpace {
	bool open, dead;                    // dead: it hung the engine; nothing more is taken from it
	uint32_t idx;
	uint32_t pdPage;                    // GGTT entry where its 512 directory entries sit
	uint32_t ctxGGTT;                   // its register image
	HgtMem kept;                        // its image as it once went in, HGT_KEPT_NS before it last did at most: what counts if the next saving is cut off
	uint64_t keptNs, keptJob;           // when that was, behind which of its jobs
	bool torn;                          // that happened: what lies in ctx is no image any more
	uint64_t odd[2];                    // when the engine last had to be reset for it though no job of it hung: see tooOften()
	HgtMem ctx, scratch, scratchPT;     // a scratch page of its own: a shared one would be a window between clients
	HgtMem pt[HGT_PTS];
#if HGT_GEN == 8
	HgtMem pd;                          // four directories: 0 and 1 the client's, 2 the copies, 3 leads nowhere
	HgtMem copyPT[HGT_COPY_PTS];
#endif
	bool stale;                         // its directory has entries that the chip hasn't read: load it again before its next job
	uint64_t leftNs;                    // when it left
	bool hold, leaving;                 // hold: nothing more goes on the ring, someone waits for its end. leaving: nobody waits for its results
	uint32_t hangs;
	HgtOwner owner;
	HgtProgram *prog;
	bool compute;                       // it has set up the compute pipeline: from then on it may dispatch
	bool checking;                      // a job of it is between hgtCheckBegin and hgtCheckEnd
	uint32_t room;                      // pages that its next copy needs, after it has run out of them
	uint64_t wantedAt;                  // when it was last turned away because of others: it waits, though it has nothing in the queue
	uint64_t jobNs;                     // how long its jobs take, or the parts of long ones
	uint32_t pieces;                    // so many pieces of a job go on the ring as one part (HGT_PART_NS)
	uint64_t fineUntil;                 // a single piece took longer than a part should: until then its jobs are cut finer
	uint64_t submitted, completed;      // its own job numbers. completed: nothing of it runs any more, also after a hang
	uint64_t good;                      // the last one that the chip finished
};

// How long a job may take while others wait: HGT_JOB_MS. But each program of a user has an account of the time that others lost to its jobs that were stopped, or that
// nobody could expect: longer than twice what its long jobs that came to an end have taken lately, or than HGT_USUAL_NS if it had none. A second of it wears off in HGT_LOST_WEARS. With more than HGT_LOST_FREE
// on it, its jobs are stopped when they take longer than that. Its user's other programs don't pay for it, unless several have run up twice as much between them: a program chooses its code
// itself. A job that was stopped sooner because of its program's own account isn't counted, or a program that goes on trying would never be forgiven. Nobody is refused, and WindowServer has no such account
static const uint64_t HGT_SLOW_NS = 50000000;                 // idle for so long: the lowest clock step
static const uint64_t HGT_ASK_NS = 100000000;                 // nothing comes of what is on the ring for so long: does the chip answer at all?
static const uint64_t HGT_ODD_NS = 120ull * 1000000000;        // i915 takes a context off for the third hang within 120 s (CONTEXT_FAST_HANG_JIFFIES); so do resets for a client none of whose jobs hung
// The copy of a client's registers costs 15 to 80 us when it isn't in the cache. Vulkan's command buffers set what they need; only what the device's creation set has to live on. So the copy follows each
// of the first jobs and then once a second, which no longer shows at any number of changes. i915 has no copy and runs on with what is there
static const uint64_t HGT_KEPT_NS = 1000000000, HGT_KEPT_JOBS = 16;
enum { HGT_GONE = 16, HGT_SPENT_MOST = 2, HGT_LOST_WEARS = 30, HGT_JOB_MS = HGT_GEN == 8 ? 3000 : 2200, HGT_JOB_ALONE_MS = 10000, HGT_LEAVE_MS = 3000, HGT_RING_MS = 3000, HGT_RING_JOBS = 4,
	HGT_BACK_MS = 20000, HGT_BACK_POWER_MS = 5000 };          // an engine that doesn't come back from a reset is asked for so long       // of a job alone; of one whose program is gone, alone; what is on the ring can't be taken back
static const uint64_t HGT_USUAL_NS = 100000000, HGT_LOST_FREE = HGT_JOB_MS * 2250000ull, HGT_LOST_OVER = 1500000000;       // two jobs stopped at the limit and what else is unexpected; no account holds more than so much over what is free, and that is gone after 45 s

// A job of several dispatches or many draws goes on the ring in parts, and between two of them other programs may have the engine: nothing can be stopped inside of a command. A part has as many
// pieces (hgt_parse.h, HP_MARK) as took so long the last time, at most four times as many as the last one, and at first a single one
static const uint64_t HGT_PART_NS = 5000000, HGT_FINE_NS = 30ull * 1000000000;
static const uint64_t HGT_DESK_SLICE_NS = 200000;       // so long a client may go on with its own jobs while WindowServer waits (else sliceUs): two changes of client
#ifdef HGT_MARKS_TEST_NEVER_SHIP
// SECURITY: a build for one test (tools/bdw-marks.cpp): a second program gets the engine before a chip has shown that the clearing works, and root can even take the clearing out. It has a name and a
// bundle identifier of its own that say so (AnathemaBDW/build.sh, MARKS_TEST=never-ship), wants the boot argument anbdwmarks=1, and doesn't start after the day it was built for
#if HGT_GEN != 8 || !defined(HGT_MARKS_UNTIL)
#error "only for Broadwell, and only with a day on which it ends"
#endif
extern bool hgtMarksKept;               // no clearing and no reset between two programs
#endif
enum { HGT_COARSE = 64 };               // so many pieces in a part: they are tiny, and fewer marks will do

struct HgtBatch { uint32_t va, bytes; };
struct HgtJob {
	HgtSpace *s;
	uint64_t seq;                       // of the space
	uint32_t n;
	HgtBatch b[HGT_JOB_BATCHES];        // only if unchecked
	uint32_t copyPage, copyPages;       // the checked copy of its batches, and behind it what the ring does
#if HGT_GEN == 8
	uint32_t shown;                     // pages of the copy that its client's own space has, without the ring's part
#endif
	uint32_t progAt, progLen, progDone; // in dwords. progDone: that went on the ring
	uint64_t partNs;                    // when its last part went there
	bool open;                          // what went last there ended without waiting for its groups: `shut` comes before anybody else gets the engine
	bool bound;                         // what went last there didn't end with a mark: the rest follows at once, whoever waits
};
struct HgtPart {                        // of a job, on the ring
	HgtJob *j;
	uint32_t crumb, ringEnd, pieces;    // breadcrumb value
	uint32_t dirs;                      // status page: the directory that the chip used before it, and after it
	bool last;                          // the job's last
};

// parts of a change of client: old one off the ring; engine stopped; started for the clearing; clearing; stopped; started; new one's registers
enum { HGT_PARTS = 7 };
struct HgtStats { uint64_t desk[6], between, jobs, switches, switchNs, switchNsMax, resets, hangs, badDir, asleep, clears, clearNs, reclears, partNs[HGT_PARTS], reined, wrongRuns, oddDir, parts, cuts, spawns, spawnWaits, kept, refused, copied, parseNs, parks, unparkNs, unparkNsMax, unparkFails, noIdle, headAgain, headStuck, noEnd, endedFor, outKept, putBack, loadAgain, secondImages; };     // between: resets of Gen8 before another client comes in, none of them a fault. desk: WindowServer's jobs by the time from the end of its last one, below 0.1, 0.3, 1, 4 ms, more; and those sent while it had others; parts: of jobs; cuts: jobs that others came in between of, or a sleep; reined: jobs stopped sooner because of their user's account; wrongRuns: jobs that ran, or may have, with a wrong directory; oddDir: only its lowest bits read differently; spawns: changes of client at which a thread was still to start, and the engine was reset; spawnWaits: at which that had to be asked more than once; asleep: refused register accesses; reclears: clears that had missed a thread or a half slice; kept: jobs taken before older ones of others

// How the engine stood when it was last asked to stop, read before anything was written to it, and how far that got (atRest)
struct HgtStand { bool came, empty, idle, zero, told, thread, quiet, saved; uint32_t head, tail, want, mode, ctl, ipehr, acthd, tries; };     // came: the last number. quiet, saved: how far its way out got without that (HGT_HWS_QUIET). thread: one that was asked for hasn't started (Gen7)

// A job's batches being copied and checked, which needs no lock: the parser reads only the client's pages, which stay while its space is `checking`
struct HgtCheck {
	HgtSpace *s;                        // nullptr: free
	HgtBatch b[HGT_JOB_BATCHES];
	uint32_t n, at, pages;              // its part of the copies' memory
	HgtMem prog, page;                  // the parser's ring part and page
	bool compute, fine, coarse;
	uint32_t end, progAt, progLen, badVa, badCmd;
	const char *why;
	int e;
	uint64_t ns;
};

struct Hgt {
	HgtOps ops;
	bool closing;                       // set by the caller before hgtStop: nothing new is checked. Then it waits until checks is 0
	uint32_t checks;
	HgtCheck check[HGT_CHECKS];
	HgtProgram program[HGT_SPACES];
	HgtUser user[HGT_SPACES];
	HgtAccount account[HGT_SPACES + HGT_GONE];
	uint64_t shortUntil, strictUntil;   // the engine has done long jobs: until then those with short ones go first; and until then also before programs nobody knows yet,
	uint32_t strictUser;                // of this user, whose last new one had a long job
	uint64_t keepFrom, keepBusy, keepShort;     // the last long job's end; what the engine has worked since, and of that for programs with short jobs
	bool up, lost;                      // lost: the engine no longer works; nothing runs until the next hgtStart
	bool awake;                         // the chip has acknowledged forcewake: only then registers below 0x40000 are touched
	bool parked;                        // nothing to do: forcewake is released and the engine may sleep. The next register access takes it again, see asleep()
	bool released;                      // forcewake was given back, its old acknowledgement may still stand
	bool ringOn;                        // when it was let sleep. leave() turns the ring off itself
	bool forgot;                        // its ring was off after a sleep: a reset is due before the next job
	bool noPark;                        // boot argument, or it didn't answer once after being parked: stays awake as long as the driver runs
	bool slow;                          // the lowest clock step is asked for
	bool rcSet;                         // the firmware had left the engine's sleep off: RC_CONTROL is ours, rcWas goes back
	bool rcKnown;                       // looked at since the start or the last wake of the PC
	uint32_t rcWas, top;                // top: the clock step while there is work
	bool swizzled;                      // TILECTL's swizzle bit was on when we came: put back when we go
	bool noClock;                       // HgtOps::step kept the clock step out
	bool power;                         // from the start of the engine, or the way into sleep, until it is in use (again)
	bool toSleep;                       // in hgtSleep: what runs has to end soon
	bool slept;                         // between hgtSleep and hgtWake: the chip isn't touched, jobs wait
	bool stuck;                         // it didn't even answer the reset: it may still use its memory, so none is given back
	uint32_t border;                    // first GGTT entry above the CPU's aperture. Below it is the display's (AnathemaFB)
	HgtMem empty;                       // a page table of nothing but `scratch`: where the directory of a place without a client leads
	HgtMem ring, hws, scratch, golden, eu, euBatch;     // eu, euBatch: the job that clears what a client left in the execution units; its commands
	uint32_t euPde, euVa;                   // where it is now in the kernel's own space: at another place each time
	uint32_t tail;                      // bytes, where we write next
	uint32_t ringDone;                  // the chip has read up to here
	HgtMem chunk[HGT_COPY_PAGES / 256];                 // copies of batches
	uint8_t copyUsed[HGT_COPY_PAGES];
#if HGT_GEN == 8
	HgtSpace *chunkOf[HGT_COPY_PAGES / 256];            // whose copies lie there: never two clients', so an entry that the chip still remembers shows nobody another's
	uint64_t patWas;                    // the caching table before us
	bool roGood;                        // hgtReadOnly has seen all four on this chip in this start: else hgtOpen lets nobody in
	bool marksRO;                       // hgtReadOnly: the clearing job's marks can't be written
	bool taken;                         // since the start somebody has opened a client: this program
	HgtOwner only;
#endif
	bool noSplit;                       // the level 3 cache didn't take its split: atomics stay out of it
	bool irq;                           // the engine says when a job is done: set with hgtIrq
	bool everyCut;                      // tests only: a job stops behind each dispatch and draw, dispatches are split in four, and the engine goes through a whole change of client there: what doesn't survive that shows
	bool onePiece;                      // tests only: the same without the change, so that others who wait get their turn at each
	bool unchecked;                     // tests only: clients' batches run as they are
	uint32_t crumb;                     // last breadcrumb handed out
	HgtSpace space[HGT_SPACES];
	HgtSpace *cur;                      // whose directory and registers are loaded
	HgtJob job[HGT_JOBS];
	uint8_t order[HGT_JOBS];            // which job is where in the queue: [done, put) in order; [done, issued) are on the hardware. Of the last of these a rest may be missing there; once nothing of it is there any more, it waits again as the first one
	uint32_t done, issued, put;
	HgtPart part[HGT_RING_JOBS];        // what is on the ring: [partDone, partPut)
	uint32_t partDone, partPut;
	uint32_t jobMs, jobAloneMs, leaveMs;        // when a job is stopped: running for so long, counted from when somebody else began to wait; when nobody does; when nobody waits and its program is gone, counted from then
	uint64_t startNs, issueNs, waitNs;  // of the oldest part on the ring; when something last went there; since when somebody else waits (0: nobody)
	uint64_t usedFloor;                 // HgtUser.used of whoever had the engine last: nobody saves up time while idle
	uint64_t silentNs;                  // the chip hasn't answered since then, with something on the ring
	uint64_t deafNs;                    // it doesn't wake from its rest, since then
	uint32_t silences, again;           // how often it was silent or a write to it was lost; how often it was told of what is on the ring once more
	uint64_t againNs;                   // since when it has been told of the same again
	bool unbound;                       // entries of the chip's address table were written and didn't get there
	HgtSpace *twice;                    // its directory wasn't loaded right: it gets one more try
	HgtSpace *residue;                  // whose data may still be in the execution units; HGT_NOBODY: of someone who is gone
	bool keepResidue;                   // tests only: shows that there is something to clear
	uint32_t mark, looks, rest;         // of the clearing job
	uint32_t sliceUs;                   // so long a client may go on with its own jobs while another waits
	uint64_t sliceNs;                   // when the current one got the engine
	uint64_t resetNs, wakeNs;           // the last reset and the last wake from a system sleep, 0: none
	uint64_t wokeNs;                    // when it was last taken out of its rest
	HgtStand stand;
	bool clearOdd;                      // the last clearing failed, but not by anything that a client can do
	uint64_t partAt;
	uint32_t goldenDirs, goldenDir[HGT_DIR_PLACES];  // where the register image holds the directory's address
	HgtStats st;
};

#define HGT_NOBODY ((HgtSpace *)1)

bool hgtProbe(uint16_t device);                         // a chip we know
int hgtStart(Hgt *h, const HgtOps *ops, uint64_t aperture);     // h zeroed by the caller; aperture: length of BAR 2
void hgtStop(Hgt *h);                                   // engine stopped, our GGTT entries empty, memory given back
// Around a system sleep, in which the chip loses every register and GGTT entry. What runs is finished first (or stopped after the usual
// time), what waits runs after hgtWake; the clients notice nothing. In between only these two and hgtStop may be called
void hgtSleep(Hgt *h);
int hgtWake(Hgt *h);
void hgtPump(Hgt *h);                                   // retires, detects hangs, feeds the ring
// What the engine does right now, for one measurement by hand. It wakes a sleeping engine for some microseconds (slept says so); false: nobody may ask it now
struct HgtLook { uint32_t mode, instdone, acthd, acthd2, head, tail, ipehr, rpstat, asked, rc, rc6; bool slept; };
bool hgtLook(Hgt *h, HgtLook *l);
void hgtRest(Hgt *h, bool may);         // it may sleep and clock down with nothing to do, or stays awake at the top clock as before 2026-12-31
void hgtLose(Hgt *h);                   // a test's: the engine is given up as after a reset that didn't help
void hgtIrq(Hgt *h, bool on);                           // GTIMR, GTIER, GTIIR and the master bit are the caller's: whoever owns the device's interrupt
bool hgtIdle(const Hgt *h);
uint32_t hgtNextLook(const Hgt *h, uint64_t now, bool irqs);   // us until the worker should pump again if nobody wakes it

int hgtMayOpen(Hgt *h, const HgtOwner &owner);          // HGT_OK, or why this program gets no address space whether there is room or not
HgtSpace *hgtOpen(Hgt *h, int *err, const HgtOwner &owner = {});
bool hgtClose(Hgt *h, HgtSpace *s);                     // drops what waits, waits for what runs (or resets the engine); returns as hgtQuiesce
int hgtMap(Hgt *h, HgtSpace *s, uint64_t va, const uint64_t *bus, uint32_t pages);
int hgtUnmap(Hgt *h, HgtSpace *s, uint64_t va, uint32_t pages);
// After it returns true nothing of s is in the chip, until the caller gives up its lock. In that time hgtUnmap: a job that runs, or lies on the ring, needs its program's pages.
// Then they can be given back. False: keep them for good
bool hgtQuiesce(Hgt *h, HgtSpace *s);
bool hgtTryQuiesce(Hgt *h, HgtSpace *s);                // the same without waiting. False: not yet, call again soon; until then nothing more of s starts
void hgtLeave(Hgt *h, HgtSpace *s);                     // before hgtClose: drops what waits; what runs is stopped soon
// A job in three steps, the middle one without the caller's lock, so that a long batch keeps nobody else waiting. Begin: HGT_EFULL: later
// again. End, always after a Begin that went well: HGT_EAGAIN: at once again from Begin, with more room. HGT_OK: wake whoever calls hgtPump
int hgtCheckBegin(Hgt *h, HgtSpace *s, const HgtBatch *b, uint32_t n, HgtCheck **out);
void hgtCheck(Hgt *h, HgtCheck *c);
int hgtCheckEnd(Hgt *h, HgtCheck *c, uint64_t *seq);
int hgtSubmit(Hgt *h, HgtSpace *s, const HgtBatch *b, uint32_t n, uint64_t *seq);      // the three in one

bool hgtReset(Hgt *h);                                  // for tests: resets the idle engine
// for tests: runs dwords on the ring itself (privileged), in the kernel's own context
enum { HGT_RO_COMMAND = 1, HGT_RO_COMMAND_RW = 2, HGT_RO_UNITS = 4, HGT_RO_UNITS_RW = 8, HGT_RO_GOOD = 15 };
uint32_t hgtReadOnly(Hgt *h);               // Broadwell: are read-only pages read-only? HGT_RO_GOOD, or nobody may have the engine
int hgtRunRing(Hgt *h, const uint32_t *dw, uint32_t n);
uint32_t hgtHwsRead(Hgt *h, uint32_t dword);
enum { HGT_HWS_CRUMB = 0x40, HGT_HWS_DIR = 0x42, HGT_HWS_QUIET = 0x44, HGT_HWS_SAVED = 0x46, HGT_HWS_TEST = 0x80, HGT_HWS_JOBS = 0x100 };    // dwords in the status page
uint32_t hgtHwsGGTT(const Hgt *h);
uint32_t hgtLeftovers(Hgt *h);                          // GGTT entries and memory that belong to no client but are in use: 0
