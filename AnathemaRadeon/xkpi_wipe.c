/* SPDX-License-Identifier: MIT */
/* The shader units change hands clean (GC 9). Vector registers, scalar registers and the shared memory of the compute units keep what a shader
 * left in them, and a shader may read them before it writes. So on the queues that run shaders (graphics, compute), which share the units:
 *
 * - the units belong to one address space at a time. A job of another one waits until nothing runs or stands on the other queues; on its own
 *   queue the pipeline sync does that. While it waits, no other job gets past it, so nobody can keep it out by sending more.
 * - before its commands, outside of them and in the kernel's address space, the driver's shaders overwrite all three in every unit, and the
 *   queue waits for their end. The number of the wipe goes to memory then; the other queues' jobs of the same program wait for that number.
 * - on each queue the first commands of a program are preceded by zeros for the start values of all kinds of shaders (SPI_SHADER_USER_DATA_*,
 *   COMPUTE_USER_DATA_*): registers of the queue that keep what was set last, and a shader may ask for more of them than its program has set.
 *   Mesa puts addresses and a program's small constants there.
 * - after a reset of a queue or of the block, and when a program has ended (its number is given to the next one), the units count as unknown:
 *   the next job wipes, whoever sends it.
 * - the wipe is tried by itself on both kinds of queue before the first program is let in, and its cover is measured there: the driver fills
 *   all three in every unit with a pattern, wipes, and reads them back by the same units (cover()). The readers must find everything without
 *   the wipe and nothing after it. One that doesn't end says so in memory (BEGUN and
 *   SEQ): the time-out finds that, blames no program, and after the reset of the block the wipe has to pass that trial again, or the card is
 *   lost for programs (xkpi_block_reset). On a real Cezanne (2026-12-28) a wipe hung, and the driver put nine more on the queues.
 *
 * No unit is left out: each dispatch is allowed on one unit only (COMPUTE_STATIC_THREAD_MGMT), for every active one by amdgpu's own list
 * (cu_info, from the chip's registers). In a unit, four waves with 256 vector registers each fill the four SIMDs, and as they are one group
 * with 64 KiB of shared memory they are all there at once; then 40 waves with 80 scalar registers each, all that a unit has (the sizes
 * are those of gfx_v9_0_do_edc_gpr_workarounds). They wait for each other in memory, as s_barrier never opens for more than 16 waves: that was
 * the hang (xkpi_wipe_code.h). The trap handler's registers are not wiped: no trap handler is loaded, and they are only for privileged code.
 * A program's commands can't change any of that: every register a dispatch reads is set anew. */
#include "amdgpu.h"
#include "amdgpu_ids.h"
#include "amdgpu_job.h"
#include "amdgpu_ring.h"
#include "amdgpu_vm.h"
#include "soc15d.h"
#include <drm/gpu_scheduler.h>
#include <linux/dma-fence-array.h>
#include "xb/xb.h"
#include "xkpi_apps.h"
#include "xkpi_chip.h"
#include "xkpi_wipe_code.h"

enum { NOBODY = 0, UNKNOWN = ~0u };	/* beside the pasids */
/* the buffer's parts, bytes. IBS: the wipe for each kind of queue, and one of a test */
enum { SEQ = 0, BEGUN = 64, STUCK = 1024, VALUES = 2048, VALUES_BYTES = 1024, CODE = 4096, CODE_BYTES = 4096, IBS = CODE + WIPE_CODES * CODE_BYTES, IB_BYTES = 12288,
    HERE = IBS + 3 * IB_BYTES, FOUND_S = HERE + (WIPE_UNITS << HERE_UNIT), FOUND_V = FOUND_S + (WIPE_UNITS << HERE_UNIT),
    SIZE = FOUND_V + (WIPE_UNITS << FOUND_UNIT) };
enum { COMPUTE = 1 << 1 };		/* a packet header's bit: this is for a compute shader. The graphics queue wants it */
enum { MORE = 48 };			/* dwords on a ring: sync, two numbers, two command buffers, wait */
enum { TIME = 200 };			/* ms a wipe may take. It is far below one */
enum { HANGS = 3 };			/* so many wipes that hung, and the card is not used any more */

static DEFINE_SPINLOCK(lock);
static struct amdgpu_bo *bo;
static u64 bo_gpu;
static u32 *bo_cpu;
static u32 ib_len[2], values_len[2];
static u32 owner = UNKNOWN;		/* who may send jobs */
static u32 on_chip = UNKNOWN;		/* whose job went to a queue last */
static u32 number;			/* of the last wipe that went to a queue */
static struct dma_fence *turn;		/* the job the units go over to: its "scheduled" */
static int turn_system;			/* it is WindowServer's or root's */
int xkpi_wipe_system_first = 1;		/* the tests switch it off */
static struct dma_fence *before;	/* what stood in front of the last wipe on its queue */
static struct dma_fence *passed[AMDGPU_MAX_RINGS];	/* "scheduled" of each queue's last job that was let through: it may be on its way */
static u32 seen[AMDGPU_MAX_RINGS];	/* the wipe a queue has waited for */
static unsigned long halted;		/* queues that a reset of the block has emptied, and that take no jobs yet */
static struct amdgpu_job *now[AMDGPU_MAX_RINGS];
unsigned int xkpi_wipes;		/* how many so far */
static int tried = 1;			/* the trial's result: 1 none yet, 0 good */
static int hangs;			/* wipes that did not end */
static const struct amdgpu_ring_funcs *own[2];	/* the queues' tables as amdgpu has them */
#ifdef XKPI_WIPE_TRIAL
int xkpi_wipe_stuck;			/* the tests switch it on: 1 every wipe hangs, 2 the next one, 3 from the next reset's trial on, 4 the next one on a compute queue, 5 the next of all, tests too */
int xkpi_wipe_off;			/* the tests switch it on, no boot argument does: programs change hands without a wipe */
int xkpi_wipe_blind;			/* as before 2026-12-28: nobody notices that it was the wipe */
/* the tests play the units' part: what a shader would have written. how: 1 one group only, 2 not the first unit */
void (*xkpi_wipe_play)(int code, int how, u32 number, u32 *here, u32 *found_s, u32 *found_v);
int xkpi_wipe_nocheck;			/* radeonwipenocheck=1: what cover() finds doesn't count. For a simulated chip, which runs no shaders */
#endif

int
xkpi_shares_units(struct amdgpu_ring *ring)
{
	return (ring != NULL && !ring->no_scheduler && (ring->funcs->type == AMDGPU_RING_TYPE_GFX || ring->funcs->type == AMDGPU_RING_TYPE_COMPUTE));
}

static int open_yet(struct dma_fence *f) { return (f != NULL && !dma_fence_is_signaled(f)); }

static void
keep(struct dma_fence **slot, struct dma_fence *f)
{
	struct dma_fence *old = *slot;

	*slot = dma_fence_get(f);
	dma_fence_put(old);
}

/* the newest job on the ring, or NULL when it has ended (as amdgpu_fence_wait_empty) */
static struct dma_fence *
newest(struct amdgpu_ring *ring)
{
	struct dma_fence *f;

	if (amdgpu_fence_count_emitted(ring) == 0)
		return (NULL);
	rcu_read_lock();
	f = rcu_dereference(ring->fence_drv.fences[READ_ONCE(ring->fence_drv.sync_seq) & ring->fence_drv.num_fences_mask]);
	if (f != NULL && !dma_fence_get_rcu(f))
		f = NULL;
	rcu_read_unlock();
	if (f != NULL && dma_fence_is_signaled(f)) {
		dma_fence_put(f);
		f = NULL;
	}
	return (f);
}

/* what a job still has to wait for on the other queues, or NULL */
static struct dma_fence *
others_work(struct amdgpu_ring *ring)
{
	struct amdgpu_device *adev = ring->adev;
	struct dma_fence *f;
	int i;

	for (i = 0; i < adev->num_rings; i++) {
		if (adev->rings[i] == ring || !xkpi_shares_units(adev->rings[i]))
			continue;
		if (open_yet(passed[i]))
			return (dma_fence_get(passed[i]));
		if ((f = newest(adev->rings[i])) != NULL)
			return (f);
	}
	return (NULL);
}

/* ---- a pause after long jobs ----
 * The time limit (xkpi_sched.c) bounds one wait, not how often: a program whose jobs end just before it would leave the others a moment
 * between two of them. So after a job that ran for W while others waited, its program gets nothing onto the units for 4 x W (several that
 * follow each other add up, six seconds at most), and then one job
 * at a time, when nobody else has them. A submission for both queues at once waits for the pause's end, too, but takes normal turns then.
 * Programs opened since the trouble began count as such too, once more than two programs (FREE), old or new, have had a long job: else one
 * would just come back as another for ever. Not before: the program somebody opens after one or two others hung has done nothing, and amdgpu
 * too refuses the guilty context only (amdgpu_cs_parser_init). What that costs the desktop: one that does come back as another for ever takes
 * 36 % of the first ten seconds rather than 26, over half a minute 24 rather than 22 (made-up chip). And only until a job of theirs has gone by that wasn't long: else a harmless program opened
 * beside a hostile one would draw one picture per pause for as long as that one runs.
 * A program is a process, with all its connections (xkpi_app_new). Many that were there before, or have shown a short job, could take a
 * long one each, one after another: from the fourth on, all but the desktop stand back. It is over ten seconds after the last such job. */
#define TROUBLE		10000000000ull	/* ns */
#define SHARE		4
#define LONGEST		6000000000ull
#define MANY		4
#define FREE		2		/* each costs the desktop up to a second: the next one makes it three in a row; with four it stood still for 43 % of ten seconds */
#define SHOWN		300000000ull	/* ns, by then xkpi_sched.c has reported a long job (LONG, and its look every 50 ms) */
#define STARVED		2000000000ull	/* held back for so long after a pause, by programs that never leave the units free: it takes turns again */
int xkpi_wipe_shown = 1;		/* the tests switch it off */
int xkpi_wipe_pauses = 1;		/* the tests switch it off */
int xkpi_wipe_new = FREE;		/* so many programs may have had a long job before newcomers stand back; the tests change it */
static u64 trouble_from, trouble_last, pause_until;	/* under lock */
static u64 paid_to;				/* the time up to here is in pause_until: jobs side by side count once */
static int trouble_by;				/* so many programs from before it had long jobs. Under xkpi_apps_lock */
static int trouble_new;				/* and so many that came since. Under xkpi_apps_lock */
static struct dma_fence *pause_now;		/* signaled when it is over */
static DEFINE_SPINLOCK(pause_lock);
static const char *pause_name(struct dma_fence *f) { return ("pause"); }
static const struct dma_fence_ops pause_ops = { .get_driver_name = pause_name, .get_timeline_name = pause_name };
static void pause_over(struct work_struct *w);
static DECLARE_DELAYED_WORK(pause_work, pause_over);

static void
pause_over(struct work_struct *w)
{
	struct dma_fence *f = NULL;
	u64 now_ns = xb_uptime_ns(), left = 0;
	unsigned long flags;

	spin_lock_irqsave(&lock, flags);
	if (now_ns < pause_until)
		left = pause_until - now_ns;
	else
		f = pause_now, pause_now = NULL;
	spin_unlock_irqrestore(&lock, flags);
	if (left != 0)
		schedule_delayed_work(&pause_work, msecs_to_jiffies(left / 1000000 + 1));
	else if (f != NULL) {
		dma_fence_signal(f);
		dma_fence_put(f);
	}
}

void
xkpi_wipe_long(u32 pasid, u64 ms)
{
	struct dma_fence *f;
	struct xkpi_app *a;
	unsigned long flags;
	u64 t = xb_uptime_ns(), from;
	int pid = 0, found = 0, first = 0, old = 0, begins;

	if (!xkpi_wipe_pauses || bo == NULL || (f = kzalloc(sizeof(*f), GFP_KERNEL)) == NULL)
		return;
	dma_fence_init(f, &pause_ops, &pause_lock, dma_fence_context_alloc(1), 1);
	spin_lock_irqsave(&lock, flags);
	begins = trouble_last == 0 || t - trouble_last > TROUBLE;
	if (begins)
		trouble_from = t;
	from = trouble_from;
	spin_unlock_irqrestore(&lock, flags);
	spin_lock_irqsave(&xkpi_apps_lock, flags);
	if (begins)
		trouble_by = trouble_new = 0;
	list_for_each_entry(a, &xkpi_apps, link)
		if (a->fpriv != NULL && a->fpriv->vm.pasid == pasid)
			found = 1, pid = a->pid, first = a->long_at < from, old = a->born < from || a->shown;
	list_for_each_entry(a, &xkpi_apps, link)
		if (found && !a->system && a->pid == pid)
			a->long_at = t;
	trouble_by += first && old;
	trouble_new += first && !old;
	spin_unlock_irqrestore(&xkpi_apps_lock, flags);
	spin_lock_irqsave(&lock, flags);
	trouble_last = t;
	from = max(paid_to, t - ms * 1000000);
	pause_until = min(max(pause_until, from) + (SHARE + 1) * (t - from), t + LONGEST);
	paid_to = t;
	if (pause_now == NULL)
		pause_now = f, f = NULL;
	spin_unlock_irqrestore(&lock, flags);
	if (f != NULL) {
		dma_fence_signal(f);
		dma_fence_put(f);
	} else
		schedule_delayed_work(&pause_work, msecs_to_jiffies(SHARE * ms + 1));
}

/* must this program stand back? *starved: it has for long enough */
static int
stands_back(u32 pasid, int *starved)
{
	struct xkpi_app *a;
	unsigned long flags;
	u64 t, from, last, until;
	int r = 0;

	*starved = 0;
	spin_lock_irqsave(&lock, flags);
	from = trouble_from, last = trouble_last, until = pause_until;
	spin_unlock_irqrestore(&lock, flags);
	t = xb_uptime_ns();
	if (!xkpi_wipe_pauses || last == 0 || (t > last && t - last > TROUBLE))
		return (0);
	spin_lock_irqsave(&xkpi_apps_lock, flags);
	list_for_each_entry(a, &xkpi_apps, link)
		if (a->fpriv != NULL && a->fpriv->vm.pasid == pasid) {
			if (xkpi_wipe_shown && a->went != 0 && t > a->went + SHOWN && a->long_at < a->went)
				a->shown = 1;
			r = !a->system && (a->long_at >= from || (a->born >= from && !a->shown && trouble_by + trouble_new > xkpi_wipe_new) || trouble_by >= MANY);
			if (r && a->asked == 0)
				a->asked = t;
			a->called = 0;
			*starved = r && t > max(a->asked, until) + STARVED;
			break;
		}
	spin_unlock_irqrestore(&xkpi_apps_lock, flags);
	return (r);
}

static void
let_through(u32 pasid)
{
	struct xkpi_app *a;
	unsigned long flags;

	spin_lock_irqsave(&xkpi_apps_lock, flags);
	list_for_each_entry(a, &xkpi_apps, link)
		if (a->fpriv != NULL && a->fpriv->vm.pasid == pasid)
			a->asked = 0, a->went = a->went != 0 ? a->went : xb_uptime_ns();
	spin_unlock_irqrestore(&xkpi_apps_lock, flags);
}

/* When the pause is over, those who stand back would race for the units, and one could win every time. So they stand in line: a program
 * whose jobs haven't been long comes first, then a new one of which nothing is known, then the one whose last long job is the longest ago;
 * among equals, who asked first.
 * One that is called and doesn't come (its context has gone, its job waits for something else) holds up the line for NO_SHOW at most, so
 * nobody can wait for one that waits for him. The others look again when somebody has gone, and every AGAIN */
#define NO_SHOW		100000000ull	/* ns */
#define AGAIN		20		/* ms */
int xkpi_wipe_line = 1;			/* the tests switch it off */
static struct dma_fence *line_now;	/* under lock */
static const void *gang_goes;		/* the submission for more queues whose first part has gone. Only compared */
static const char *line_name(struct dma_fence *f) { return ("line"); }
static const struct dma_fence_ops line_ops = { .get_driver_name = line_name, .get_timeline_name = line_name };

static void
line_moves(struct work_struct *w)
{
	struct dma_fence *f;
	unsigned long flags;

	spin_lock_irqsave(&lock, flags);
	f = line_now, line_now = NULL;
	spin_unlock_irqrestore(&lock, flags);
	if (f != NULL) {
		dma_fence_signal(f);
		dma_fence_put(f);
	}
}
static DECLARE_DELAYED_WORK(line_work, line_moves);

static u64
place(const struct xkpi_app *a, u64 from)
{
	return (a->long_at >= from ? a->long_at : a->born >= from && !a->shown);
}

/* what one waits for who isn't the first in line, or NULL. Under lock */
static struct dma_fence *
line_waits(u32 pasid)
{
	struct xkpi_app *a, *me = NULL;
	struct dma_fence *f;
	unsigned long flags;
	const u64 t = xb_uptime_ns(), from = trouble_from;
	int others = 0;

	if (!xkpi_wipe_line)
		return (NULL);
	spin_lock_irqsave(&xkpi_apps_lock, flags);
	list_for_each_entry(a, &xkpi_apps, link)
		if (a->fpriv != NULL && a->fpriv->vm.pasid == pasid)
			me = a;
	if (me != NULL)
		list_for_each_entry(a, &xkpi_apps, link) {
			const u64 his = place(a, from), mine = place(me, from);

			if (a == me || a->fpriv == NULL || a->system || a->out || a->asked == 0 || his > mine || (his == mine && a->asked >= me->asked))
				continue;
			if (a->called == 0)
				a->called = t;
			others |= t <= a->called + NO_SHOW;
		}
	spin_unlock_irqrestore(&xkpi_apps_lock, flags);
	if (!others)
		return (NULL);
	if (line_now == NULL) {
		if ((f = kzalloc(sizeof(*f), GFP_ATOMIC)) == NULL)
			return (NULL);
		dma_fence_init(f, &line_ops, &pause_lock, dma_fence_context_alloc(1), 1);
		line_now = f;
		schedule_delayed_work(&line_work, msecs_to_jiffies(AGAIN));
	}
	return (dma_fence_get(line_now));
}

/* what a program that stands back has to wait for, or NULL. Under lock */
static struct dma_fence *
back_waits(struct amdgpu_ring *ring, struct amdgpu_job *job, u32 pasid, int starved)
{
	struct dma_fence *f;

	if (pause_now != NULL)
		return (dma_fence_get(pause_now));
	if (job->gang_submit != NULL)	/* its parts run side by side: one that waited for the others' end would never go. They take normal turns, */
		return (job->gang_submit == gang_goes || starved ? NULL : line_waits(pasid));	/* but its first part stands in line */
	if (open_yet(turn))
		return (dma_fence_get(turn));
	if (open_yet(passed[ring->idx]))
		return (dma_fence_get(passed[ring->idx]));
	if ((f = newest(ring)) == NULL && !starved && (f = others_work(ring)) == NULL)
		f = line_waits(pasid);
	return (f);
}

/* A job gets one of the chip's seven address spaces (VMID) in amdgpu's prepare_job, and keeps it while it waits here. Seven waiting programs
 * would have them all, and the desktop would get none before one of them had run, after the pause. So a program's job that has none yet does
 * its waiting before that, and HOLDERS of them at most go on to get one; when one of those is on its way the next one follows. Two and the
 * parts of a submission for more queues (four at most; amdgpu lets one such submission at a time get theirs) leave one free. Those are not
 * counted: they wait for each other, and a place taken by one could be what the other needs. Those who stand back can sit in both places for
 * a whole pause, so there is one more for a job that needn't stand back: that one goes at its next turn, and is soon out of it */
enum { HOLDERS = 2 };
int xkpi_wipe_third = 1;		/* the tests switch it off */
int xkpi_wipe_holders = 1;		/* the tests switch it off */
static struct dma_fence *holds[HOLDERS + 1];

#ifdef XKPI_WIPE_TRIAL
/* A single allocation in the isolated holderwake test. */
static int holder_fail_at;
#define HOLDER_ALLOC(n, call) (holder_fail_at == (n) ? (holder_fail_at = 0, NULL) : (call))
#else
#define HOLDER_ALLOC(n, call) (call)
#endif

/* A job can start waiting for a pause after taking the extra place.
 * If every eligible place is taken, ask again when any of those jobs
 * is scheduled. Take the references under lock and build the wait after
 * dropping it. On allocation failure keep the old one-place wait. */
static struct dma_fence *
any_holder(struct dma_fence *first, struct dma_fence *second, struct dma_fence *third)
{
	struct dma_fence_array *any;
	struct dma_fence **list;
	const int n = third != NULL ? 3 : 2;

	/* The imported create helper uses M_WAITOK, which panics on
	 * failure here. Use fallible storage for both lists. */
	list = HOLDER_ALLOC(1, kmalloc(n * sizeof(*list), GFP_ATOMIC));
	if (list != NULL) {
		list[0] = first;
		list[1] = second;
		if (third != NULL)
			list[2] = third;
		any = HOLDER_ALLOC(2, kzalloc(sizeof(*any) + n * sizeof(any->callbacks[0]), GFP_ATOMIC));
		if (any != NULL) {
			dma_fence_array_init(any, n, list, dma_fence_context_alloc(1), 1, true);
			return (&any->base);
		}
		kfree(list);
	}
	dma_fence_put(second);
	dma_fence_put(third);
	return (first);
}

/* A job that has to stand back on a later pass may already hold
 * the extra place. Never count it twice or make it wait for a new
 * place. Only consider free places that it may take on this pass. */
static int
holder_place(struct dma_fence *mine, int places)
{
	int i, free_at = -1;

	for (i = 0; i <= HOLDERS; i++) {
		if (holds[i] == mine)
			return (-2);
		if (i < places && !open_yet(holds[i]))
			free_at = i;
	}
	return (free_at);
}

/* The desktop can take the turn before a job gets onto its queue.
 * A program that needn't stand back should then ask again, not wait
 * through the old job's next pause. Share one wakeup among all such
 * waiters. Neither a wakeup nor a change of turn schedules the job. */
struct turn_wait {
	struct dma_fence wake;
	struct dma_fence_cb cb;
	struct dma_fence *job;
};
_Static_assert(offsetof(struct turn_wait, wake) == 0, "fence release frees the enclosing wait");
static struct turn_wait *watch;
static DEFINE_SPINLOCK(turn_lock);
static const char *turn_name(struct dma_fence *f) { return ("turn"); }
static const struct dma_fence_ops turn_ops = { .get_driver_name = turn_name, .get_timeline_name = turn_name };

static void
turn_scheduled(struct dma_fence *job, struct dma_fence_cb *cb)
{
	struct turn_wait *w = container_of(cb, struct turn_wait, cb);

	dma_fence_signal(&w->wake);
}

/* Under lock. If the job is already on its way, or storage runs out,
 * use its scheduled fence as before. */
static struct dma_fence *
wait_turn(int eligible)
{
	struct turn_wait *w;

	if (!eligible || turn_system || !xkpi_wipe_system_first)
		return (dma_fence_get(turn));
	if (watch == NULL) {
		w = HOLDER_ALLOC(3, kzalloc(sizeof(*w), GFP_ATOMIC));
		if (w == NULL)
			return (dma_fence_get(turn));
		dma_fence_init(&w->wake, &turn_ops, &turn_lock, dma_fence_context_alloc(1), 1);
		if (dma_fence_add_callback(turn, &w->cb, turn_scheduled)) {
			dma_fence_put(&w->wake);
			return (dma_fence_get(turn));
		}
		w->job = dma_fence_get(turn);
		watch = w;
	}
	return (dma_fence_get(&watch->wake));
}

#undef HOLDER_ALLOC

static struct turn_wait *
take_turn(struct dma_fence *mine, int system)
{
	struct turn_wait *old = watch;

	watch = NULL;
	keep(&turn, mine);
	turn_system = system;
	return (old);
}

/* After dropping lock. The callback and its removal take the same
 * job lock: one or the other signals the wakeup before we drop it. */
static void
turn_changed(struct turn_wait *old)
{
	if (old == NULL)
		return;
	if (dma_fence_remove_callback(old->job, &old->cb))
		dma_fence_signal(&old->wake);
	dma_fence_put(old->job);
	dma_fence_put(&old->wake);
}

static struct dma_fence *
before_vmid(struct drm_sched_job *sj, struct amdgpu_ring *ring)
{
	struct amdgpu_job *job = to_amdgpu_job(sj);
	struct dma_fence *mine = &sj->s_fence->scheduled, *dep = NULL;
	const u32 pasid = job->vm->pasid;
	struct dma_fence *other = NULL, *third = NULL;
	unsigned long f;
	int back, starved, k, places;

	if (!xkpi_wipe_holders || xkpi_is_system(pasid))
		return (NULL);
	back = stands_back(pasid, &starved);
	places = HOLDERS + (!back && xkpi_wipe_third);
	spin_lock_irqsave(&lock, f);
	if (turn != mine) {
		if (back)
			dep = back_waits(ring, job, pasid, starved);
		if (dep == NULL && job->gang_submit == NULL && open_yet(turn))
			dep = wait_turn(!back);
	}
	if (dep == NULL && job->gang_submit == NULL) {
		k = holder_place(mine, places);
		if (k >= 0)
			keep(&holds[k], mine);
		else if (k == -1 && places == HOLDERS) {
			dep = dma_fence_get(holds[0]);
			other = dma_fence_get(holds[1]);
		} else if (k == -1) {
			dep = dma_fence_get(holds[HOLDERS]);
			other = dma_fence_get(holds[0]);
			third = dma_fence_get(holds[1]);
		}
	}
	spin_unlock_irqrestore(&lock, f);
	return (other != NULL ? any_holder(dep, other, third) : dep);
}

#ifdef XKPI_WIPE_TRIAL
static struct amdgpu_device *the_adev;
#include "tests/cez/holder_trial.h"
#endif

/* A ring takes two jobs, and the scheduler looks at the next one when the first of them has ended. A job of the desktop that stands before a
 * full ring can't take the turn, so the program that has the units could go on filling its other queue all the while: the desktop then waited
 * for three jobs in a row, not two. So nothing more of that program goes on while such a job stands there: it waits for the end of what is on
 * that ring now. That is on the chip already and needs nothing from the one held back; the parts of a submission for more queues do need each
 * other, and aren't held. A job of the desktop that waits for something itself isn't "ready", and holds up nobody. NULL: no such job */
int xkpi_wipe_yields = 1;		/* the tests switch it off */
static struct dma_fence *
desktop_waits(struct amdgpu_ring *ring)
{
	struct amdgpu_device *adev = ring->adev;
	struct drm_sched_entity *e;
	struct drm_sched_rq *rq;
	struct dma_fence *f;
	int i, ready;

	for (i = 0; i < adev->num_rings; i++) {
		if (adev->rings[i] == ring || !xkpi_shares_units(adev->rings[i]) || !adev->rings[i]->sched.ready ||
		    adev->rings[i]->sched.num_rqs <= DRM_SCHED_PRIORITY_HIGH)
			continue;
		rq = adev->rings[i]->sched.sched_rq[DRM_SCHED_PRIORITY_HIGH];	/* only the system's contexts: xkpi_gate.c */
		ready = 0;
		spin_lock(&rq->lock);
		list_for_each_entry(e, &rq->entities, list)
			ready |= spsc_queue_count(&e->job_queue) != 0 && READ_ONCE(e->dependency) == NULL;
		spin_unlock(&rq->lock);
		if (ready && (f = newest(adev->rings[i])) != NULL)
			return (f);
	}
	return (NULL);
}

/* the scheduler asks again and again until there is nothing to wait for; then the job goes to the ring at once */
struct dma_fence *
xkpi_wipe_prepare(struct drm_sched_job *sj, struct drm_sched_entity *entity)
{
	struct dma_fence *dep = NULL, *mine = &sj->s_fence->scheduled;
	struct turn_wait *old = NULL;
	struct amdgpu_ring *ring = to_amdgpu_ring(entity->rq->sched);
	struct amdgpu_job *job = to_amdgpu_job(sj);
	const int ours = bo != NULL && xkpi_shares_units(ring);
	unsigned long f;
	int system, back, starved;

	if (ours && job->vm != NULL && job->vmid == 0 && sj->s_fence->finished.error == 0 && drm_sched_entity_error(entity) == 0 &&
	    (dep = before_vmid(sj, ring)) != NULL)
		return (dep);
	dep = amdgpu_sched_ops.prepare_job(sj, entity);
	if (dep != NULL || !ours || job->vmid == 0 || sj->s_fence->finished.error != 0)
		return (dep);
	system = xkpi_is_system(job->pasid);
	back = !system && stands_back(job->pasid, &starved);
	if (!system && xkpi_wipe_yields && job->gang_submit == NULL && READ_ONCE(turn) != mine && (dep = desktop_waits(ring)) != NULL)
		return (dep);
	spin_lock_irqsave(&lock, f);
	if (back && turn != mine && (dep = back_waits(ring, job, job->pasid, starved)) != NULL) {	/* who has the turn goes on: others wait for that job to go */
		spin_unlock_irqrestore(&lock, f);
		return (dep);
	}
	/* The desktop goes before all who only wait: many programs in line would hold it up for as long as all their jobs take. The one it goes
	 * before is asked again, and waits for the desktop's then. One already let through (passed) is waited for as before */
	if (turn != mine && open_yet(turn) && !(system && !turn_system && xkpi_wipe_system_first))
		dep = wait_turn(!back && !system && job->gang_submit == NULL);
	else if (turn == mine || owner != job->pasid || on_chip != job->pasid) {
		if (turn != mine)
			old = take_turn(mine, system);
		owner = job->pasid;
		dep = others_work(ring);
	} else if (seen[ring->idx] != number && open_yet(before))
		dep = dma_fence_get(before);	/* its time on the ring must not begin while another program's job holds up the wipe */
	if (dep == NULL) {
		keep(&passed[ring->idx], mine);
		if (back)
			gang_goes = job->gang_submit;
	}
	spin_unlock_irqrestore(&lock, f);
	turn_changed(old);
	if (back && dep == NULL) {
		let_through(job->pasid);
		line_moves(NULL);
	}
	return (dep);
}

static void
tell(struct amdgpu_ring *ring, u32 place)
{
	const u64 at = bo_gpu + place;

	amdgpu_ring_write(ring, PACKET3(PACKET3_WRITE_DATA, 3));
	amdgpu_ring_write(ring, WRITE_DATA_DST_SEL(5) | WR_CONFIRM);
	amdgpu_ring_write(ring, lower_32_bits(at));
	amdgpu_ring_write(ring, upper_32_bits(at));
	amdgpu_ring_write(ring, number);
}

/* the driver's own commands, between two numbers. The shaders take the first from memory (xkpi_wipe_code.h), so each time needs a new one.
 * sync: after what the ring still has to do. Right after a reset its last fence never came, and nothing is on it */
static void
put(struct amdgpu_ring *ring, int sync, struct amdgpu_ib *ib)
{
	if (sync)
		ring->funcs->emit_pipeline_sync(ring);
	number++;
	tell(ring, BEGUN);
#ifdef XKPI_WIPE_TRIAL
	if (xkpi_wipe_stuck == 5)
		xkpi_wipe_stuck = 0, ib->gpu_addr = bo_gpu + STUCK, ib->length_dw = 8;
#endif
	ring->funcs->emit_ib(ring, NULL, ib, 0);
	tell(ring, SEQ);
	seen[ring->idx] = number;
}

/* the packets, for the job that amdgpu_ib_schedule puts on the ring: the first thing it writes, in front of all it could leave out */
static void
wipe(struct amdgpu_ring *ring, int sync)
{
	const int comp = ring->funcs->type == AMDGPU_RING_TYPE_COMPUTE;
	struct amdgpu_ib ib = { .gpu_addr = bo_gpu + IBS + comp * IB_BYTES, .length_dw = ib_len[comp] };

#ifdef XKPI_WIPE_TRIAL
	if (xkpi_wipe_stuck == 1 || xkpi_wipe_stuck == 2 || (xkpi_wipe_stuck == 4 && comp)) {
		ib.gpu_addr = bo_gpu + STUCK, ib.length_dw = 8;
		if (xkpi_wipe_stuck != 1)
			xkpi_wipe_stuck = 0;
	}
#endif
	put(ring, sync, &ib);
	xkpi_wipes++;
}

/* the start values to 0, in front of a program's first commands on this queue since another one had the units */
static void
no_values(struct amdgpu_ring *ring)
{
	const int comp = ring->funcs->type == AMDGPU_RING_TYPE_COMPUTE;
	struct amdgpu_ib ib = { .gpu_addr = bo_gpu + VALUES + comp * VALUES_BYTES, .length_dw = values_len[comp] };

	ring->funcs->emit_ib(ring, NULL, &ib, 0);
}

static void
start(struct amdgpu_ring *ring)
{
	struct amdgpu_job *job = now[ring->idx];
	struct dma_fence *f;
	unsigned long flags;
	u64 at = bo_gpu + SEQ;

	if (job == NULL || job->vmid == 0 || bo == NULL)
		return;
	f = newest(ring);
	spin_lock_irqsave(&lock, flags);
	if (on_chip != job->pasid) {
#ifdef XKPI_WIPE_TRIAL
		if (!xkpi_wipe_off)
#endif
		{
			wipe(ring, 1);
			no_values(ring);
		}
		on_chip = job->pasid;
		keep(&before, f);
	} else if (seen[ring->idx] != number) {
		amdgpu_ring_write(ring, PACKET3(PACKET3_WAIT_REG_MEM, 5));
		amdgpu_ring_write(ring, WAIT_REG_MEM_MEM_SPACE(1) | WAIT_REG_MEM_FUNCTION(5));	/* until it is as high */
		amdgpu_ring_write(ring, lower_32_bits(at));
		amdgpu_ring_write(ring, upper_32_bits(at));
		amdgpu_ring_write(ring, number);
		amdgpu_ring_write(ring, 0xffffffff);
		amdgpu_ring_write(ring, 4);
		no_values(ring);
		seen[ring->idx] = number;
	}
	spin_unlock_irqrestore(&lock, flags);
	dma_fence_put(f);
}

struct dma_fence *
xkpi_wipe_run(struct drm_sched_job *sj)
{
	struct amdgpu_ring *ring = to_amdgpu_ring(sj->sched);
	struct amdgpu_job *job = to_amdgpu_job(sj);
	struct dma_fence *f;
	unsigned long flags;
	int i, refuse = 0;

	if (xkpi_shares_units(ring) && job->vmid != 0)
		xkpi_look(ring->adev);
	if (!xkpi_shares_units(ring) || bo == NULL || job->vmid == 0)
		return (amdgpu_sched_ops.run_job(sj));
	/* the rule once more, where it counts: jobs that run again after a reset come here without having been asked */
	if (READ_ONCE(on_chip) != job->pasid)
		for (i = 0; i < ring->adev->num_rings; i++)
			refuse |= !test_bit(i, &halted) && ring->adev->rings[i] != ring && xkpi_shares_units(ring->adev->rings[i]) && amdgpu_fence_count_emitted(ring->adev->rings[i]) != 0;
	if (refuse && sj->s_fence->finished.error == 0) {
		printf("AnathemaRadeon: %s: a job is dropped: another program's work is on the shader units\n", ring->name);
		dma_fence_set_error(&sj->s_fence->finished, -ECANCELED);
	}
	now[ring->idx] = job;
	f = amdgpu_sched_ops.run_job(sj);
	now[ring->idx] = NULL;
	if (IS_ERR(f)) {		/* what was written may have been taken back */
		spin_lock_irqsave(&lock, flags);
		on_chip = UNKNOWN;
		seen[ring->idx] = 0;
		spin_unlock_irqrestore(&lock, flags);
	}
	return (f);
}

/* The ring was reset and is empty: nobody knows how far a wipe came. NULL: the whole block was, and xkpi_wipe_back() says which ring is in use again */
void
xkpi_wipe_unknown(struct amdgpu_ring *ring)
{
	unsigned long f;

	spin_lock_irqsave(&lock, f);
	on_chip = UNKNOWN;
	if (ring != NULL)
		seen[ring->idx] = 0;
	else {
		memset(seen, 0, sizeof(seen));
		halted = ~0ul;
	}
	if (bo != NULL)
		WRITE_ONCE(bo_cpu[BEGUN / 4], READ_ONCE(bo_cpu[SEQ / 4]));	/* one that the reset cut off doesn't run any more */
	spin_unlock_irqrestore(&lock, f);
}

void xkpi_wipe_back(struct amdgpu_ring *ring) { clear_bit(ring->idx, &halted); }

/* after what runs again is on the ring: a wipe that got lost and that the owner's jobs on other queues stand waiting for is made up for */
void
xkpi_wipe_made_up(struct amdgpu_ring *ring)
{
	unsigned long f;

	if (bo == NULL || !xkpi_shares_units(ring) || !ring->sched.ready || READ_ONCE(on_chip) != UNKNOWN || READ_ONCE(bo_cpu[SEQ]) == READ_ONCE(number))
		return;
	if (amdgpu_ring_alloc(ring, MORE) != 0)
		return;
	spin_lock_irqsave(&lock, f);
	wipe(ring, 1);
	spin_unlock_irqrestore(&lock, f);
	amdgpu_ring_commit(ring);
}

/* 1: the wipe that began last has not ended in TIME, whoever's job stands behind it. Only one can be under way: it begins when nothing else
 * is on the queues. May sleep */
int
xkpi_wipe_hung(void)
{
	const uint64_t t0 = xb_uptime_ns();
	u32 n;

	if (bo == NULL)
		return (0);
#ifdef XKPI_WIPE_TRIAL
	if (xkpi_wipe_blind)
		return (0);
#endif
	n = READ_ONCE(bo_cpu[BEGUN / 4]);
	while ((s32)(READ_ONCE(bo_cpu[SEQ / 4]) - n) < 0) {
		if (xb_uptime_ns() - t0 > TIME * 1000000ull)
			return (1);
		xb_sleep_ns(1000000);
	}
	return (0);
}

/* the queue's own reset frees nobody from a wipe: that is the kernel's work, and all units stand in it. The block's reset is next */
static int
queue_reset(struct amdgpu_ring *ring, unsigned int vmid)
{
	if (xkpi_wipe_hung())
		return (-EIO);
	return (own[ring->funcs->type == AMDGPU_RING_TYPE_COMPUTE]->reset(ring, vmid));
}

/* ---- the command buffers, and what the shaders do on this chip ---- */

static u32
set(u32 *ib, u32 n, int comp, u32 reg, const u32 *v, int count)
{
	int i;

	ib[n++] = PACKET3(PACKET3_SET_SH_REG, count) | (comp ? 0 : COMPUTE);
	ib[n++] = reg;
	for (i = 0; i < count; i++)
		ib[n++] = v[i];
	return (n);
}

static u32
zero_values(u32 *ib, int comp)
{
	static const u16 stage[][2] = { { 0x0c, 32 }, { 0x4c, 32 }, { 0x82, 2 }, { 0xcc, 32 }, { 0x102, 2 }, { 0x10c, 32 } };	/* PS, VS, GS, ES, HS, LS */
	static const u32 zero[32];
	u32 n = 0;
	int i;

	for (i = 0; !comp && i < ARRAY_SIZE(stage); i++)
		n = set(ib, n, 1, stage[i][0], zero, stage[i][1]);	/* 1: these are not for a compute shader, on whatever queue */
	n = set(ib, n, comp, 0x240, zero, 16);
	while (n & 7)
		ib[n++] = PACKET3(PACKET3_NOP, 0x3fff);
	return (n);
}

/* what the shaders read isn't an old copy, and what they wrote is in memory (gfx_v9_0_emit_mem_sync) */
static u32
sync_memory(u32 *ib, u32 n)
{
	ib[n++] = PACKET3(PACKET3_ACQUIRE_MEM, 5);
	ib[n++] = PACKET3_ACQUIRE_MEM_CP_COHER_CNTL_SH_ICACHE_ACTION_ENA(1) | PACKET3_ACQUIRE_MEM_CP_COHER_CNTL_SH_KCACHE_ACTION_ENA(1) |
	    PACKET3_ACQUIRE_MEM_CP_COHER_CNTL_TC_ACTION_ENA(1) | PACKET3_ACQUIRE_MEM_CP_COHER_CNTL_TCL1_ACTION_ENA(1) |
	    PACKET3_ACQUIRE_MEM_CP_COHER_CNTL_TC_WB_ACTION_ENA(1);
	ib[n++] = 0xffffffff, ib[n++] = 0xffffff, ib[n++] = 0, ib[n++] = 0, ib[n++] = 0xa;
	return (n);
}

/* one shader on every unit, or on all but the first, and the wait for its end */
struct job { u8 code, one_group, not_first; };

static u32
commands(struct amdgpu_device *adev, u32 *ib, int comp, const struct job *jobs, int count)
{
	const u32 zero[4] = { 0 };
	u32 n = 0, unit;
	int k, se, sh, i;

	n = sync_memory(ib, n);
	n = set(ib, n, comp, 0x204, zero, 3);				/* COMPUTE_START_X, Y, Z */
	n = set(ib, n, comp, 0x218, zero, 1);				/* TMPRING_SIZE: no scratch */
	for (k = 0; k < count; k++) {
		const int code = jobs[k].code, v = code == WIPE_V || code == FILL_V || code == READ_V;
		const u64 at = (bo_gpu + CODE + code * CODE_BYTES) >> 8;
		/* 4 waves with 256 vector registers and 64 KiB shared, or 20 with 80 scalar registers. The tests' get none set by the hardware */
		const u32 threads = v ? 4 * 64 : 20 * 64, groups = v || jobs[k].one_group ? 1 : 2;
		const u32 rsrc[2] = { v ? 0x002c033f : 0x002c0240, (code == WIPE_V || code == WIPE_S ? 0x84 : 0) | (v ? 128 << 15 : 0) };
		int left_out = jobs[k].not_first;

		n = set(ib, n, comp, 0x207, (u32[]){ threads, 1, 1 }, 3);			/* NUM_THREAD */
		n = set(ib, n, comp, 0x20c, (u32[]){ lower_32_bits(at), upper_32_bits(at) }, 2);	/* PGM */
		n = set(ib, n, comp, 0x212, rsrc, 2);
		for (se = 0; se < adev->gfx.config.max_shader_engines; se++)
			for (sh = 0; sh < adev->gfx.config.max_sh_per_se; sh++)
				for (i = 0; i < 16; i++) {
					if (!(adev->gfx.cu_info.bitmap[0][se][sh] >> i & 1) || left_out-- > 0)
						continue;
					unit = 1u << (i + 16 * sh);
					n = set(ib, n, comp, 0x215, (u32[]){ 0, se == 0 ? unit : 0, se == 1 ? unit : 0 }, 3);	/* LIMITS, SE0, SE1 */
					n = set(ib, n, comp, 0x219, (u32[]){ se == 2 ? unit : 0, se == 3 ? unit : 0 }, 2);
					ib[n++] = PACKET3(PACKET3_DISPATCH_DIRECT, 3) | (comp ? 0 : COMPUTE);
					ib[n++] = groups, ib[n++] = 1, ib[n++] = 1, ib[n++] = 1;
				}
		/* CS_PARTIAL_FLUSH. After the first kind as well: a wave still there would keep the 40 of the second from standing side by side */
		ib[n++] = PACKET3(PACKET3_EVENT_WRITE, 0), ib[n++] = EVENT_TYPE(7) | EVENT_INDEX(4);
	}
	n = sync_memory(ib, n);
	while (n & 7)
		ib[n++] = PACKET3(PACKET3_NOP, 0x3fff);
	return (n);
}

/* the end of what put() or wipe() has just put on the ring. The schedulers stand still */
static int
ends(struct amdgpu_ring *ring, const char *what)
{
	const u64 t0 = xb_uptime_ns();

	/* BEGUN may not have come either */
	while (READ_ONCE(bo_cpu[SEQ / 4]) != number && xb_uptime_ns() - t0 < TIME * 1000000ull)
		xb_sleep_ns(20000);
	if (READ_ONCE(bo_cpu[SEQ / 4]) == number)
		return (0);
	printf("AnathemaRadeon: %s: %s does not end (%s)\n", ring->name, what, READ_ONCE(bo_cpu[BEGUN / 4]) == number ? "it began" : "it did not begin");
	return (-ETIME);
}

static int all_there(struct amdgpu_device *adev);

/* wipes, or runs a test's shaders, by itself, and waits for the end */
static int
alone(struct amdgpu_ring *ring, int sync, const struct job *jobs, int count)
{
	const int comp = ring->funcs->type == AMDGPU_RING_TYPE_COMPUTE;
	struct amdgpu_ib ib = { .gpu_addr = bo_gpu + IBS + 2 * IB_BYTES };
	unsigned long f;
	int r;

	if (jobs != NULL)
		ib.length_dw = commands(ring->adev, bo_cpu + (IBS + 2 * IB_BYTES) / 4, comp, jobs, count);
	wmb();
	r = amdgpu_ring_alloc(ring, MORE);
	if (r != 0)
		return (r);
	spin_lock_irqsave(&lock, f);
	on_chip = UNKNOWN;
	if (jobs == NULL)
		wipe(ring, sync);
	else
		put(ring, sync, &ib);
	spin_unlock_irqrestore(&lock, f);
	amdgpu_ring_commit(ring);
	r = ends(ring, jobs == NULL ? "the wipe of the shader units" : "a test of the wipe of the shader units");
	if (r != 0) {
		if (jobs == NULL)
			all_there(ring->adev);		/* says who has come */
		xkpi_units_stand(ring->adev, bo_gpu + CODE + (jobs == NULL ? 0 : jobs[0].code * CODE_BYTES));
	}
#ifdef XKPI_WIPE_TRIAL
	if (r == 0 && xkpi_wipe_play != NULL) {
		static const struct job shipped[2] = { { WIPE_V }, { WIPE_S } };
		int k;

		for (k = 0; k < (jobs == NULL ? 2 : count); k++) {
			const struct job *j = (jobs == NULL ? shipped : jobs) + k;

			xkpi_wipe_play(j->code, j->one_group | j->not_first << 1, number, bo_cpu + HERE / 4, bo_cpu + FOUND_S / 4, bo_cpu + FOUND_V / 4);
		}
	}
#endif
	return (r);
}

/* 0: all waves of the wipe that has just ended were in every unit, by what they wrote: 40 for the scalar registers, one on each SIMD for the rest */
static int
all_there(struct amdgpu_device *adev)
{
	const u32 *here = bo_cpu + HERE / 4;
	int unit, i, s, v, units = 0, bad = 0;

	for (unit = 0; unit < WIPE_UNITS; unit++, here += 128) {
		for (i = s = v = 0; i < 64; i++)
			s += READ_ONCE(here[i]) == number, v |= (READ_ONCE(here[64 + i]) == number) << (i >> 4);
		units += s == 40 && v == 15;
		bad += (s != 0 || v != 0) && !(s == 40 && v == 15);
	}
	if (units == adev->gfx.cu_info.number && bad == 0)
		return (0);
	printf("AnathemaRadeon: the wipe was in %d of %u shader units, and in %d not with all its waves\n", units, adev->gfx.cu_info.number, bad);
	return (-EIO);
}

struct left { u32 scalars, vectors, words, readers; };
static int left_at[2];	/* unit << 8 | place of the first reader of each kind that found something, or -1 */

/* fills every unit, wipes by these jobs (NULL: as between programs; none: not at all), and has the units count what isn't zero */
static int
measure(struct amdgpu_ring *ring, int sync, const struct job *jobs, int count, struct left *l)
{
	static const struct job fill[2] = { { FILL_S }, { FILL_V } }, reader[2] = { { READ_S }, { READ_V } };
	const u32 *found;
	int k, i, r;

	memset(l, 0, sizeof(*l));
	left_at[0] = left_at[1] = -1;
	for (k = 0; k < 2; k++) {	/* each reader changes what the other one reads */
		for (i = 0; i < 2; i++)
			if ((r = alone(ring, sync, &fill[i], 1)) != 0)
				return (r);
		if (jobs == NULL || count != 0)
			if ((r = alone(ring, sync, jobs, count)) != 0 || (jobs == NULL && (r = all_there(ring->adev)) != 0))
				return (r);
		memset(bo_cpu + FOUND_S / 4, 0xff, SIZE - FOUND_S);
		if ((r = alone(ring, sync, &reader[k], 1)) != 0)
			return (r);
		found = bo_cpu + (k == 0 ? FOUND_S : FOUND_V) / 4;
		for (i = 0; i < (k == 0 ? WIPE_UNITS << HERE_UNIT : WIPE_UNITS << FOUND_UNIT) / 4; i++) {
			const u32 x = READ_ONCE(found[i]);

			if (x == ~0u)
				continue;
			l->readers++;
			if (x != 0 && left_at[k] < 0)
				left_at[k] = i >> (k == 0 ? HERE_UNIT - 2 : FOUND_UNIT - 2) << 8 | (i & (k == 0 ? 127 : 255));
			if (k == 0)
				l->scalars += x;
			else
				l->vectors += x & 0xffff, l->words += x >> 16;
		}
	}
	return (0);
}

/* what the readers must find when nothing is wiped */
static struct left
everything(struct amdgpu_device *adev)
{
	const u32 units = adev->gfx.cu_info.number;

	return ((struct left){ units * 40 * WIPE_SCALARS, units * 4 * 64 * 255, units * 16384, units * (40 + 4 * 64) });
}

/* The proof that the wipe reaches everything: 0, or programs may not go on */
static int
cover(struct amdgpu_ring *ring, int sync)
{
	static const struct job none[1];
	const struct left all = everything(ring->adev);
	struct left before_it, after;
	int r;

	if ((r = measure(ring, sync, none, 0, &before_it)) != 0 || (r = measure(ring, sync, NULL, 0, &after)) != 0)
		return (r);
	if (memcmp(&before_it, &all, sizeof(all)) == 0 && after.readers == all.readers && (after.scalars | after.vectors | after.words) == 0)
		return (0);
	printf("AnathemaRadeon: %s: the wipe of the shader units is not proven: of %u scalar registers, %u vector registers, %u shared words (%u readers) "
	    "there were %u, %u, %u (%u) without it and %u, %u, %u (%u) after it, first at %#x, %#x\n", ring->name, all.scalars, all.vectors, all.words, all.readers,
	    before_it.scalars, before_it.vectors, before_it.words, before_it.readers, after.scalars, after.vectors, after.words, after.readers, left_at[0], left_at[1]);
	return (-EIO);
}

static int
counts(int r)
{
#ifdef XKPI_WIPE_TRIAL
	if (r == -EIO && xkpi_wipe_nocheck) {
		printf("AnathemaRadeon: radeonwipenocheck: PROGRAMS ARE LET IN WITHOUT PROOF OF THE WIPE\n");
		return (0);
	}
#endif
	return (r);
}

/* A wipe by itself on each kind of queue, and the proof of its cover. Nothing else may be on the queues, and their schedulers stand still */
static int
trial(struct amdgpu_device *adev, int sync)
{
	int comp, i, r;

	for (comp = 0; comp < 2; comp++)
		for (i = 0; i < adev->num_rings; i++) {
			struct amdgpu_ring *ring = adev->rings[i];
			unsigned int w;

			if (!xkpi_shares_units(ring) || !ring->sched.ready || (ring->funcs->type == AMDGPU_RING_TYPE_COMPUTE) != comp)
				continue;
			if ((r = alone(ring, sync, NULL, 0)) != 0 || (r = counts(all_there(adev))) != 0)
				return (r);
			w = xkpi_wipes;
			r = counts(cover(ring, sync));
			xkpi_wipes = w;		/* those between programs, and one for each trial */
			if (r != 0)
				return (r);
			break;
		}
	return (0);
}

/* a wipe hung: what the chip says about it, before anything is reset */
void
xkpi_wipe_note(struct amdgpu_ring *ring)
{
	hangs++;
	printf("AnathemaRadeon: THE WIPE OF THE SHADER UNITS HANGS (number %u, seen from %s, %d since the start). No program is to blame, and none "
	    "goes on before a wipe has ended\n", READ_ONCE(bo_cpu[BEGUN / 4]), ring->name, hangs);
	xkpi_units_stand(ring->adev, bo_gpu + CODE);
}

/* the block was reset, and no job is on it yet. 0: programs may go on; else not one of them may */
int
xkpi_wipe_again(struct amdgpu_device *adev)
{
	if (bo == NULL)
		return (0);
	if (hangs >= HANGS)
		return (-EIO);
#ifdef XKPI_WIPE_TRIAL
	if (xkpi_wipe_stuck == 3)
		xkpi_wipe_stuck = 1;
#endif
	return (trial(adev, 0));
}

/* a program has gone; amdgpu gives its number to the next one */
void
xkpi_wipe_gone(u32 pasid)
{
	unsigned long f;

	spin_lock_irqsave(&lock, f);
	if (on_chip == pasid)
		on_chip = UNKNOWN;
	if (owner == pasid)
		owner = UNKNOWN;
	spin_unlock_irqrestore(&lock, f);
}

#ifdef XKPI_WIPE_TRIAL
/* radeonwipetry=1, for a round on a real chip only, never in a build that is given away. First the wipe as it is between programs, then what it
 * and what deliberately incomplete ones leave behind, then the parts of it that have not run on a compute queue yet. TIME for each step. The
 * first that hangs ends it: the chip is read out, nothing is reset, and no program is let in. radeonwipehang=N lets the N-th hang, to see that
 * this works. s_barrier with 20 waves is not among them: it hung on 2026-12-29. */
enum { GFX = 1, COMP = 2, BOTH = 3 };
enum { WIPES, LEAVES, RUNS };
static const struct { int rings, what; const char *name; struct job jobs[2]; } form[] = {
	{ BOTH, WIPES, "as it is between programs" },
	{ BOTH, LEAVES, "what is left without a wipe", { { WIPE_CODES }, { WIPE_CODES } } },
	{ BOTH, LEAVES, "what is left after the wipe", { { WIPE_V }, { WIPE_S } } },
	{ BOTH, LEAVES, "what is left when one unit is left out", { { WIPE_V, 0, 1 }, { WIPE_S, 0, 1 } } },
	{ BOTH, LEAVES, "what is left after half the scalar waves", { { WIPE_V }, { LOOSE_S, 1 } } },
	{ BOTH, LEAVES, "what is left when the scalar waves don't wait for each other", { { WIPE_V }, { LOOSE_S } } },
	{ COMP, RUNS, "vector registers alone", { { FILL_V }, { WIPE_CODES } } },
	{ COMP, RUNS, "scalar registers without waiting for each other", { { LOOSE_S }, { WIPE_CODES } } },
};

static int
try_form(struct amdgpu_ring *ring, int k)
{
	const struct left all = everything(ring->adev);
	const int count = (form[k].jobs[0].code != WIPE_CODES) + (form[k].jobs[1].code != WIPE_CODES);
	struct left l;
	int r;

	if (form[k].what == WIPES)
		return ((r = alone(ring, 1, NULL, 0)) != 0 ? r : counts(all_there(ring->adev)));
	if (form[k].what == RUNS)
		return (alone(ring, 1, form[k].jobs, count));
	r = measure(ring, 1, form[k].jobs, count, &l);
	if (r == 0)
		printf("AnathemaRadeon: wipe trial: left %u of %u scalar registers, %u of %u vector registers, %u of %u shared words (%u of %u readers), first at %#x, %#x\n",
		    l.scalars, all.scalars, l.vectors, all.vectors, l.words, all.words, l.readers, all.readers, left_at[0], left_at[1]);
	return (r);
}

static int
try_all(struct amdgpu_device *adev)
{
	struct amdgpu_ring *ring;
	const unsigned int w = xkpi_wipes;
	u32 nr = 0, hang = 0, k;
	char arg[8];
	u64 t;
	int comp, i, r, bad = 0;

	if (xb_boot_arg("radeonwipehang", arg, sizeof(arg)) > 0)
		for (i = 0; arg[i] >= '0' && arg[i] <= '9'; i++)
			hang = hang * 10 + arg[i] - '0';
	for (k = 0; k < ARRAY_SIZE(form); k++)
		for (comp = 0; comp < 2; comp++) {
			if (!(form[k].rings >> comp & 1))
				continue;
			for (i = 0, ring = NULL; i < adev->num_rings && ring == NULL; i++)
				if (xkpi_shares_units(adev->rings[i]) && adev->rings[i]->sched.ready && (adev->rings[i]->funcs->type == AMDGPU_RING_TYPE_COMPUTE) == comp)
					ring = adev->rings[i];
			if (ring == NULL)
				continue;
			nr++;
			printf("AnathemaRadeon: wipe trial %u, %s: %s\n", nr, ring->name, form[k].name);
			if (nr == hang)
				xkpi_wipe_stuck = 5;
			t = xb_uptime_ns();
			r = try_form(ring, k);
			t = xb_uptime_ns() - t;
			if (r == -ETIME) {
				printf("AnathemaRadeon: wipe trial %u HANGS after %u that ended. Its shaders are at %#llx, its commands at %#llx\n", nr, nr - 1,
				    (unsigned long long)bo_gpu + CODE, (unsigned long long)bo_gpu + IBS);
				xkpi_standing(ring);
			}
			if (r != 0 && r != -EIO)
				return (r);
			bad |= r != 0;		/* the others say more about it. The gate stays shut */
			printf("AnathemaRadeon: wipe trial %u ended after %llu us\n", nr, (unsigned long long)t / 1000);
		}
	xkpi_wipes = w;
	printf("AnathemaRadeon: wipe trial: all %u ended\n", nr);
	return (bad ? -EIO : 0);
}
#endif

#ifdef XKPI_WIPE_TRIAL
/* the tests: the gate asks to open once more */
int xkpi_gate_enable(struct amdgpu_device *adev);
int xkpi_wipe_reopen(void);
int xkpi_wipe_reopen(void) { return (xkpi_gate_enable(the_adev)); }
#endif

/* before the first program. 0, or why not */
int
xkpi_wipe_init(struct amdgpu_device *adev)
{
	static struct amdgpu_ring_funcs funcs[2];
	int i, r;

	if (xkpi_chip->gc != XKPI_GC9)
		return (0);
	if (bo != NULL)
		return (tried);
	/* a unit takes 12 dwords for each kind */
	if (adev->gfx.config.max_shader_engines > 4 || adev->gfx.config.max_sh_per_se > 2 || adev->gfx.cu_info.number == 0 ||
	    adev->gfx.cu_info.number * 44 + 100 > IB_BYTES / 4)
		return (-EINVAL);
	for (i = 0; i < adev->num_rings; i++) {		/* one table for the graphics queue, one for the compute queues */
		struct amdgpu_ring *ring = adev->rings[i];
		int comp;

		if (!xkpi_shares_units(ring))
			continue;
		comp = ring->funcs->type == AMDGPU_RING_TYPE_COMPUTE;
		if (ring->funcs->insert_start != NULL)
			return (-EEXIST);
		if (funcs[comp].emit_ib == NULL) {
			own[comp] = ring->funcs;
			funcs[comp] = *ring->funcs;
			if (funcs[comp].reset != NULL)
				funcs[comp].reset = queue_reset;
			funcs[comp].insert_start = start;
			funcs[comp].emit_frame_size += MORE;
		}
	}
#ifdef XKPI_WIPE_TRIAL
	{
		char arg[4];

		the_adev = adev;
		if (xb_boot_arg("radeonwipenocheck", arg, sizeof(arg)) > 0 && arg[0] == '1')
			xkpi_wipe_nocheck = 1;
	}
#endif
	r = amdgpu_bo_create_kernel(adev, SIZE, PAGE_SIZE, AMDGPU_GEM_DOMAIN_GTT, &bo, &bo_gpu, (void **)&bo_cpu);
	if (r != 0)
		return (r);
	memset(bo_cpu, 0, SIZE);
	for (i = 0; i < WIPE_CODES; i++)
		wipe_code(i, bo_cpu + (CODE + i * CODE_BYTES) / 4,
		    &(struct wipe_at){ .number = bo_gpu + BEGUN, .here = bo_gpu + HERE, .found_s = bo_gpu + FOUND_S, .found_v = bo_gpu + FOUND_V });
	for (i = 0; i < 2; i++)
		ib_len[i] = commands(adev, bo_cpu + (IBS + i * IB_BYTES) / 4, i, (const struct job[]){ { WIPE_V }, { WIPE_S } }, 2);
	for (i = 0; i < 2; i++)
		values_len[i] = zero_values(bo_cpu + (VALUES + i * VALUES_BYTES) / 4, i);
#ifdef XKPI_WIPE_TRIAL
	{
		const u64 never = bo_gpu + STUCK + 32;
		const u32 w[8] = { PACKET3(PACKET3_WAIT_REG_MEM, 5), WAIT_REG_MEM_MEM_SPACE(1) | WAIT_REG_MEM_FUNCTION(3), lower_32_bits(never),
		    upper_32_bits(never), 1, 0xffffffff, 4, PACKET3(PACKET3_NOP, 0x3fff) };

		memcpy(bo_cpu + STUCK / 4, w, sizeof(w));
	}
#endif
	wmb();
	for (i = 0; i < adev->num_rings; i++)
		if (xkpi_shares_units(adev->rings[i]))
			adev->rings[i]->funcs = &funcs[adev->rings[i]->funcs->type == AMDGPU_RING_TYPE_COMPUTE];
#ifdef XKPI_WIPE_TRIAL
	{
		char arg[4];

		if (xb_boot_arg("radeonwipetry", arg, sizeof(arg)) > 0 && arg[0] == '1' && (tried = try_all(adev)) != 0)
			return (tried);
	}
#endif
	tried = trial(adev, 1);
	if (tried == 0)
		printf("AnathemaRadeon: the %u shader units are wiped between programs\n", adev->gfx.cu_info.number);
#ifdef XKPI_WIPE_TRIAL
	/* radeonwipestuck=1 to 4: xkpi_wipe_stuck from here on, after a trial that went well. 2: the next change of hands hangs, and all is well after the reset */
	{
		char arg[8];

		if (tried == 0 && xb_boot_arg("radeonwipestuck", arg, sizeof(arg)) > 0 && arg[0] >= '1' && arg[0] <= '4')
			xkpi_wipe_stuck = arg[0] - '0';
	}
#endif
	return (tried);
}
