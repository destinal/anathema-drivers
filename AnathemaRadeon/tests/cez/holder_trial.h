/* SPDX-License-Identifier: MIT */

/* No other jobs run in this host process. Fill every eligible place
 * before asking the scheduler for another job's actual dependency.
 * With pauses off, before_vmid never consults the ring. */
static struct dma_fence *
holder_before(struct dma_fence **input, int n)
{
	struct amdgpu_job job = {0};
	struct drm_sched_fence *sf;
	struct dma_fence *dep = NULL;
	unsigned long flags;
	int third = xkpi_wipe_third, pauses = xkpi_wipe_pauses;

	job.vm = kzalloc(sizeof(*job.vm), GFP_KERNEL);
	if (job.vm == NULL)
		return (NULL);
	sf = kzalloc(sizeof(*sf), GFP_KERNEL);
	if (sf == NULL) {
		kfree(job.vm);
		return (NULL);
	}
	/* line_ops frees the allocation at the address of the fence. */
	_Static_assert(offsetof(struct drm_sched_fence, scheduled) == 0, "first member");
	dma_fence_init(&sf->scheduled, &line_ops, &pause_lock, dma_fence_context_alloc(1), 1);
	job.vm->pasid = job.pasid = 123;
	job.base.s_fence = sf;
	spin_lock_irqsave(&lock, flags);
	if (holds[0] != NULL || holds[1] != NULL || holds[2] != NULL || open_yet(turn)) {
		spin_unlock_irqrestore(&lock, flags);
		goto out;
	}
	for (int i = 0; i < n; i++)
		keep(&holds[i], input[i]);
	/* A returning holder keeps just one place after a change of
	 * eligibility. A newcomer still cannot claim the extra one. */
	if (holder_place(&sf->scheduled, HOLDERS) != -1 ||
	    (n == 3 && holder_place(input[2], HOLDERS) != -2))
		goto clear;
	spin_unlock_irqrestore(&lock, flags);

	xkpi_wipe_pauses = 0;
	xkpi_wipe_third = n == 3;
	dep = before_vmid(&job.base, NULL);
	xkpi_wipe_third = third;
	xkpi_wipe_pauses = pauses;
	spin_lock_irqsave(&lock, flags);
clear:
	for (int i = 0; i < n; i++)
		keep(&holds[i], NULL);
	spin_unlock_irqrestore(&lock, flags);
out:
	dma_fence_signal(&sf->scheduled);
	dma_fence_put(&sf->scheduled);
	kfree(job.vm);
	return (dep);
}

enum holder_path { DIRECT, VIA_VMID, NO_PAIR, NO_ARRAY };

static int
holder_trial(int n, int winner, int ready, enum holder_path path)
{
	struct dma_fence *input[3] = {0}, *dep = NULL;
	int i, r = -ENOMEM;

	for (i = 0; i < n; i++) {
		input[i] = kzalloc(sizeof(*input[i]), GFP_ATOMIC);
		if (input[i] == NULL)
			goto out;
		dma_fence_init(input[i], &line_ops, &pause_lock, dma_fence_context_alloc(1), 1);
	}
	if (ready == 1)
		dma_fence_signal(input[winner]);
	r = -EIO;
	if (path == DIRECT)
		dep = any_holder(dma_fence_get(input[0]), dma_fence_get(input[1]), NULL);
	else {
		holder_fail_at = path == NO_PAIR ? 1 : path == NO_ARRAY ? 2 : 0;
		dep = holder_before(input, n);
		if (path == VIA_VMID) {
			/* One reference in the test and one per array input.
			 * Check before arming or signaling any of the holders. */
			for (int j = 0; j < n; j++)
				if (kref_read(&input[j]->refcount) != 2)
					goto out;
		} else {
			/* Keep exactly one extra reference to the original
			 * fallback, even when it was the third place. */
			int k = n == 3 ? 2 : 0;
			int ok = !holder_fail_at && dep == input[k];

			for (int j = 0; j < n; j++)
				ok &= kref_read(&input[j]->refcount) == (j == k ? 2u : 1u);
			holder_fail_at = 0;
			r = ok ? 0 : -EIO;
			goto out;
		}
	}
	if (dep == NULL || dep == input[0] || dep == input[1] || dep == input[2])
		goto out;
	/* Exercise the callback route used by a waiting entity, too. */
	if (ready == 2)
		dma_fence_enable_sw_signaling(dep);
	if (ready != 1) {
		if (dma_fence_is_signaled(dep))
			goto out;
		dma_fence_signal(input[winner]);
	}
	if (dma_fence_wait_timeout(dep, false, HZ) <= 0)
		goto out;
	for (int j = 0; j < n; j++)
		if (!!dma_fence_is_signaled(input[j]) != (j == winner))
			goto out;
	r = 0;
out:
	while (i > 0) {
		struct dma_fence *f = input[--i];

		if (!dma_fence_is_signaled(f))
			dma_fence_signal(f);
		dma_fence_put(f);
	}
	dma_fence_put(dep);
	return (r);
}

/* Ask both scheduler paths while an ordinary job, then a system
 * job, has the turn. The waiting job never goes on the ring. */
static int
turn_routes(struct dma_fence *expected)
{
	struct amdgpu_job job = {0};
	struct drm_sched_rq rq = {0};
	struct drm_sched_entity entity = { .rq = &rq };
	struct drm_sched_fence *sf;
	struct dma_fence *pre, *post;
	struct amdgpu_ring *ring;
	unsigned long flags;
	int ok;

	if (the_adev == NULL || bo == NULL)
		return (0);
	ring = &the_adev->gfx.gfx_ring[0];
	rq.sched = &ring->sched;
	job.vm = kzalloc(sizeof(*job.vm), GFP_KERNEL);
	if (job.vm == NULL)
		return (0);
	sf = kzalloc(sizeof(*sf), GFP_KERNEL);
	if (sf == NULL) {
		kfree(job.vm);
		return (0);
	}
	dma_fence_init(&sf->scheduled, &line_ops, &pause_lock, dma_fence_context_alloc(1), 1);
	job.vm->pasid = job.pasid = 123;
	job.base.s_fence = sf;
	pre = before_vmid(&job.base, ring);
	kfree(job.vm);
	job.vm = NULL;
	job.vmid = 1;
	post = xkpi_wipe_prepare(&job.base, &entity);
	spin_lock_irqsave(&lock, flags);
	ok = pre == expected && post == expected && passed[ring->idx] != &sf->scheduled &&
	    holds[0] != &sf->scheduled && holds[1] != &sf->scheduled && holds[2] != &sf->scheduled;
	spin_unlock_irqrestore(&lock, flags);
	dma_fence_put(pre);
	dma_fence_put(post);
	dma_fence_signal(&sf->scheduled);
	dma_fence_put(&sf->scheduled);
	return (ok);
}

/* Drive the displacement through prepare itself. A synthetic system
 * connection takes the turn while the old job is still unscheduled.
 * There are no other jobs here and nothing is submitted. */
static int
turn_prepare(struct dma_fence *mine)
{
	struct amdgpu_job job = {0};
	struct drm_sched_rq rq = {0};
	struct drm_sched_entity entity = { .rq = &rq };
	struct amdgpu_fpriv *file;
	struct xkpi_app *app;
	struct amdgpu_ring *ring;
	struct dma_fence *saved, *dep;
	unsigned long flags;
	u32 prior;
	int ok = 0;

	if (the_adev == NULL || bo == NULL)
		return (0);
	ring = &the_adev->gfx.gfx_ring[0];
	rq.sched = &ring->sched;
	file = kzalloc(sizeof(*file), GFP_KERNEL);
	if (file == NULL)
		return (0);
	file->vm.pasid = job.pasid = 456;
	job.vmid = 1;
	job.base.s_fence = container_of(mine, struct drm_sched_fence, scheduled);
	app = xkpi_app_new(file, 456, 1);
	if (app == NULL)
		goto out;
	spin_lock_irqsave(&lock, flags);
	prior = owner;
	saved = dma_fence_get(passed[ring->idx]);
	spin_unlock_irqrestore(&lock, flags);

	dep = xkpi_wipe_prepare(&job.base, &entity);
	spin_lock_irqsave(&lock, flags);
	ok = !dep && turn == mine && turn_system && owner == job.pasid && passed[ring->idx] == mine;
	owner = prior;
	dma_fence_put(passed[ring->idx]);
	passed[ring->idx] = saved;
	spin_unlock_irqrestore(&lock, flags);
	dma_fence_put(dep);
	xkpi_app_gone(app);
out:
	kfree(file);
	return (ok);
}

/* Only holderwake runs here. Start from an idle scheduler and restore
 * the old turn, including its reference, after both signal orders. */
static int
turn_trial(int scheduled_first)
{
	struct dma_fence *job[2], *a = NULL, *b = NULL, *next = NULL, *plain = NULL, *saved;
	struct turn_wait *old;
	unsigned long flags;
	int saved_system, routes, i, r = -ENOMEM;

	for (i = 0; i < 2; i++) {
		job[i] = kzalloc(sizeof(struct drm_sched_fence), GFP_ATOMIC);
		if (job[i] == NULL)
			goto out;
		dma_fence_init(job[i], &line_ops, &pause_lock, dma_fence_context_alloc(1), 1);
	}
	r = -EIO;
	spin_lock_irqsave(&lock, flags);
	if (watch != NULL || open_yet(turn) || !xkpi_wipe_system_first) {
		spin_unlock_irqrestore(&lock, flags);
		goto out;
	}
	saved = turn;
	saved_system = turn_system;
	turn = dma_fence_get(job[0]);
	turn_system = 0;
	holder_fail_at = 3;
	plain = wait_turn(1);
	if (holder_fail_at || watch != NULL || plain != job[0])
		goto restore;
	dma_fence_put(plain);
	a = wait_turn(1);
	b = wait_turn(1);
	plain = wait_turn(0);
	if (plain != job[0] || a != b || a == job[0] || !watch || dma_fence_is_signaled(a))
		goto restore;
	spin_unlock_irqrestore(&lock, flags);

	routes = turn_routes(a);
	if (scheduled_first)
		dma_fence_signal(job[0]);
	spin_lock_irqsave(&lock, flags);
	if (!!dma_fence_is_signaled(a) != scheduled_first)
		goto restore;
	if (scheduled_first) {
		old = take_turn(job[1], 1);
		spin_unlock_irqrestore(&lock, flags);
		turn_changed(old);
		spin_lock_irqsave(&lock, flags);
	} else {
		if (list_empty(&job[0]->cb_list))
			goto restore;
		spin_unlock_irqrestore(&lock, flags);
		routes &= turn_prepare(job[1]);
		spin_lock_irqsave(&lock, flags);
		if (dma_fence_is_signaled(job[0]) || !list_empty(&job[0]->cb_list) ||
		    !dma_fence_is_signaled(a))
			goto restore;
	}
	next = wait_turn(1);
	spin_unlock_irqrestore(&lock, flags);
	routes &= turn_routes(job[1]);

	spin_lock_irqsave(&lock, flags);
	/* Rechecking must find the desktop's own pending fence. Only the
	 * surrogate wakes when a system job replaces a pending turn. */
	if (routes && watch == NULL && next == job[1] && !dma_fence_is_signaled(next) && dma_fence_is_signaled(a) &&
	    !!dma_fence_is_signaled(job[0]) == scheduled_first && kref_read(&a->refcount) == 2 &&
	    kref_read(&job[0]->refcount) == 2)
		r = 0;
restore:
	holder_fail_at = 0;
	old = watch;
	watch = NULL;
	dma_fence_put(turn);
	turn = saved;
	turn_system = saved_system;
	spin_unlock_irqrestore(&lock, flags);
	turn_changed(old);
out:
	dma_fence_put(plain);
	dma_fence_put(next);
	/* Retain the wake through cleanup even if a callback check failed. */
	while (i > 0) {
		struct dma_fence *f = job[--i];

		if (!dma_fence_is_signaled(f))
			dma_fence_signal(f);
		dma_fence_put(f);
	}
	dma_fence_put(a);
	dma_fence_put(b);
	return (r);
}

int xkpi_test_holders(void);
int
xkpi_test_holders(void)
{
	int r;

	if ((r = turn_trial(0)) != 0 || (r = turn_trial(1)) != 0)
		return (r);
	for (int n = 2; n <= 3; n++) {
		if ((r = holder_trial(n, 0, 0, NO_PAIR)) != 0 || (r = holder_trial(n, 0, 0, NO_ARRAY)) != 0)
			return (r);
		for (int j = 0; j < n; j++)
			if ((r = holder_trial(n, j, 2, VIA_VMID)) != 0)
				return (r);
	}
	for (int ready = 0; ready <= 2; ready++)
		for (int j = 0; j < 2; j++)
			if ((r = holder_trial(2, j, ready, DIRECT)) != 0)
				return (r);
	return (0);
}

/* Who may go on, asked step by step (cez_progs.c, t_newcomers). Two places held by jobs that stand back are a matter of two queues'
 * threads meeting: left to chance that came about in few runs, and a missing rule passed unseen in two of three. So the test takes
 * the places itself, with jobs that never reach a ring, and a pause lasts until the test ends it. What it asks is before_vmid, as the
 * scheduler does, about real programs; real jobs of theirs go by meanwhile. */
enum { GOES, FOR_PAUSE, FOR_LINE, FOR_PLACE, FOR_TURN, NO_ANSWER };	/* as in cez_progs.c */
static const char *seat_name(struct dma_fence *f) { return ("seat"); }
static const struct dma_fence_ops seat_ops = { .get_driver_name = seat_name, .get_timeline_name = seat_name };
static struct dma_fence *seats[HOLDERS + 1];	/* the asked jobs that went on, and stay before the ring */

/* Trouble, once there, is over ten seconds after the last long job. Not because the test was kept from the processor */
static void
trouble_lasts(void)
{
	unsigned long flags;

	spin_lock_irqsave(&lock, flags);
	if (trouble_last != 0)
		trouble_last = xb_uptime_ns();
	spin_unlock_irqrestore(&lock, flags);
}

/* what a job of this program would be told now. One that goes on keeps its place if it is to stay */
int xkpi_test_ask(int pid, int stay);
int
xkpi_test_ask(int pid, int stay)
{
	struct amdgpu_job job = {0};
	struct drm_sched_fence *sf;
	struct xkpi_app *a;
	struct dma_fence *dep;
	unsigned long flags;
	int i, r;

	if (the_adev == NULL || bo == NULL)
		return (NO_ANSWER);
	spin_lock_irqsave(&xkpi_apps_lock, flags);
	list_for_each_entry(a, &xkpi_apps, link)
		if (a->fpriv != NULL && a->pid == pid)
			job.pasid = a->fpriv->vm.pasid;
	spin_unlock_irqrestore(&xkpi_apps_lock, flags);
	for (i = 0; i < ARRAY_SIZE(seats) && seats[i] != NULL; i++)
		;
	if (job.pasid == 0 || i == ARRAY_SIZE(seats))
		return (NO_ANSWER);
	job.vm = kzalloc(sizeof(*job.vm), GFP_KERNEL);
	sf = kzalloc(sizeof(*sf), GFP_KERNEL);
	if (job.vm == NULL || sf == NULL) {
		kfree(job.vm);
		kfree(sf);
		return (NO_ANSWER);
	}
	dma_fence_init(&sf->scheduled, &seat_ops, &pause_lock, dma_fence_context_alloc(1), 1);
	job.vm->pasid = job.pasid;
	job.base.s_fence = sf;
	trouble_lasts();
	dep = before_vmid(&job.base, &the_adev->gfx.gfx_ring[0]);
	if (dep == NULL)
		r = GOES;
	else if (dep->ops == &pause_ops)
		r = FOR_PAUSE;
	else if (dep->ops == &line_ops)
		r = FOR_LINE;
	else if (dep->ops == &seat_ops || dma_fence_is_array(dep))
		r = FOR_PLACE;
	else
		r = FOR_TURN;	/* or for what is on the chip: nothing should be */
	dma_fence_put(dep);
	if (r == GOES && stay)
		seats[i] = &sf->scheduled;
	else {
		dma_fence_signal(&sf->scheduled);
		dma_fence_put(&sf->scheduled);
	}
	kfree(job.vm);
	return (r);
}

/* those that stayed are on their way: their places are free */
void xkpi_test_leave(void);
void
xkpi_test_leave(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(seats); i++)
		if (seats[i] != NULL) {
			dma_fence_signal(seats[i]);
			dma_fence_put(seats[i]);
			seats[i] = NULL;
		}
}

/* a job of this program took long while others waited, as xkpi_sched.c reports it. The pause for it ends with xkpi_test_pause_ends */
int xkpi_test_long(int pid);
int
xkpi_test_long(int pid)
{
	struct xkpi_app *a;
	unsigned long flags;
	u32 pasid = 0;
	int r;

	spin_lock_irqsave(&xkpi_apps_lock, flags);
	list_for_each_entry(a, &xkpi_apps, link)
		if (a->fpriv != NULL && a->pid == pid)
			pasid = a->fpriv->vm.pasid;
	spin_unlock_irqrestore(&xkpi_apps_lock, flags);
	if (pasid == 0)
		return (0);
	trouble_lasts();
	xkpi_wipe_long(pasid, 2000);	/* eight seconds, six at most: the next lines come long before */
	spin_lock_irqsave(&lock, flags);
	r = pause_now != NULL;
	pause_until = xb_uptime_ns() + 3600000000000ull;
	spin_unlock_irqrestore(&lock, flags);
	return (r);
}

int xkpi_test_paused(void);
int
xkpi_test_paused(void)
{
	unsigned long flags;
	int r;

	spin_lock_irqsave(&lock, flags);
	r = pause_now != NULL;
	spin_unlock_irqrestore(&lock, flags);
	return (r);
}

void xkpi_test_pause_ends(void);
void
xkpi_test_pause_ends(void)
{
	unsigned long flags;

	spin_lock_irqsave(&lock, flags);
	pause_until = 0;
	spin_unlock_irqrestore(&lock, flags);
	pause_over(NULL);
}
