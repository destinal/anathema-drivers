/* SPDX-License-Identifier: MIT */
/* This mode has no queued fences. Keep the real SDMA source operations,
 * but send the two control words to fresh values in RAM for each case.
 * Neither an IRQ reference nor a zero return proves the modeled bit. */
enum trap_fault {
	NO_FAULT, REFUSE_ON, LOSE_ON, LATE_ON, REFUSE_OFF, LOSE_OFF, LATE_OFF, HOLD_OFF
};
static struct {
	const struct amdgpu_irq_src_funcs *real;
	u32 control[2];
	unsigned calls[2], reads[2], writes[2], target;
	int result[2];
	enum trap_fault fault;
	bool active, enabling;
} arm;

static u32 initial_control(unsigned i)
{
	return i ? 0x14000000u : 0x10000000u;
}

/* Same synthetic GC segment and dword layout as xtx_sdma_model.h.
 * One read, then one write of just the trap bit, for each real setter. */
static bool trap_io(struct amdgpu_device *d, u32 reg, u32 flags, u32 *word, bool write)
{
	if (!arm.active || d != &card || !d->no_hw_access || d->pdev || d->rmmio || flags)
		return false;
	for (unsigned i = 0; i < 2; ++i) {
		if (reg != 0x1260 + 0x600*i + 0x1c) continue;
		if (arm.calls[i] != 1) return false;
		if (!write) {
			if (arm.reads[i]++ || arm.writes[i]) return false;
			*word = arm.control[i];
		} else {
			if (arm.reads[i] != 1 || arm.writes[i]++ ||
			    *word != (initial_control(i) | (u32)arm.enabling)) return false;
			if (i != arm.target || arm.fault != (arm.enabling ? LOSE_ON : LOSE_OFF))
				arm.control[i] = *word;
		}
		return true;
	}
	return false;
}

static int trap_set(struct amdgpu_device *d, struct amdgpu_irq_src *s, unsigned i,
    enum amdgpu_interrupt_state state)
{
	if (d != &card || s != &card.sdma.trap_irq || i >= 2 || !arm.active ||
	    state != (arm.enabling ? AMDGPU_IRQ_STATE_ENABLE : AMDGPU_IRQ_STATE_DISABLE) ||
	    arm.calls[i]++) {
		++errors;
		return -EINVAL;
	}
	int rc = i == arm.target && arm.fault == (arm.enabling ? REFUSE_ON : REFUSE_OFF) ?
	    -EIO : arm.real->set(d, s, i, state);
	/* A reported error need not mean no control change took place. */
	if (!rc && i == arm.target && arm.fault == (arm.enabling ? LATE_ON : LATE_OFF))
		rc = -EIO;
	arm.result[i] = rc;
	return rc;
}

static int check_traps(unsigned refs0, unsigned refs1, unsigned mask)
{
	struct amdgpu_irq_src *s = &card.sdma.trap_irq;
	for (unsigned i = 0; i < 2; ++i) {
		struct amdgpu_ring *r = card.rings[i];
		unsigned refs = i ? refs1 : refs0;
		bool held = !arm.enabling && refs;
		bool refused = i == arm.target && arm.fault == (arm.enabling ? REFUSE_ON : REFUSE_OFF);
		bool late = i == arm.target && arm.fault == (arm.enabling ? LATE_ON : LATE_OFF);
		unsigned accesses = !held && !refused;
		CHECK(arm.calls[i] == !held);
		CHECK(arm.result[i] == (held ? 1 : (refused || late) ? -EIO : 0));
		CHECK(arm.reads[i] == accesses && arm.writes[i] == accesses);
		CHECK(arm.control[i] == (initial_control(i) | ((mask >> i) & 1)));
		CHECK(atomic_read(&s->enabled_types[i]) == (int)refs);
		CHECK(!!amdgpu_irq_enabled(&card, s, i) == !!refs);
		CHECK(r == &card.sdma.instance[i].ring && r->fence_drv.irq_src == s);
		CHECK(r->fence_drv.irq_type == AMDGPU_SDMA_IRQ_INSTANCE0 + i);
		CHECK(!wb[i] && !pending[i] && !r->wptr && !r->fence_drv.sync_seq);
	}
	CHECK(!errors);
	return 0;
}

static void new_phase(bool enabling)
{
	arm.enabling = enabling;
	for (unsigned i = 0; i < 2; ++i) {
		arm.calls[i] = arm.reads[i] = arm.writes[i] = 0;
		arm.result[i] = 1; /* Never a valid result in this fixture. */
	}
}

static int exercise_traps(enum trap_fault fault, unsigned target)
{
	struct amdgpu_irq_src *s = &card.sdma.trap_irq;
	unsigned on = fault == REFUSE_ON || fault == LOSE_ON ? 3 ^ (1u << target) : 3;
	bool hold = fault == HOLD_OFF;
	unsigned off = hold || fault == REFUSE_OFF || fault == LOSE_OFF ? 1u << target : 0;
	arm.fault = fault;
	arm.target = target;
	for (unsigned i = 0; i < 2; ++i) {
		CHECK(!atomic_read(&s->enabled_types[i]));
		arm.control[i] = initial_control(i);
	}
	new_phase(true);
	amdgpu_fence_driver_hw_init(&card);
	CHECK(!check_traps(1, 1, on));
	/* The pinned helper still owns a reference after a failed setter.
	 * Another get can succeed without another attempt on either source. */
	CHECK(!amdgpu_irq_get(&card, s, 0) && !check_traps(2, 1, on));
	CHECK(!amdgpu_irq_get(&card, s, 1) && !check_traps(2, 2, on));
	CHECK(!amdgpu_irq_put(&card, s, 0) && !check_traps(1, 2, on));
	CHECK(!amdgpu_irq_put(&card, s, 1) && !check_traps(1, 1, on));
	if (hold) {
		CHECK(!amdgpu_irq_get(&card, s, target));
		CHECK(!check_traps(target ? 1 : 2, target ? 2 : 1, on));
	}
	new_phase(false);
	amdgpu_fence_driver_hw_fini(&card);
	/* Even a zero count can coexist with a control still set in RAM. */
	CHECK(!check_traps(hold && !target, hold && target, off));
	if (hold) {
		CHECK(!amdgpu_irq_put(&card, s, target));
		CHECK(!check_traps(0, 0, 0));
	}
	return 0;
}

/* Fence setup and shutdown return void. Use the first get and final
 * put directly as well, so losing the setter error is observable even
 * when the reference counts and both control words look right. */
static int trap_errors(unsigned target, bool late)
{
	struct amdgpu_irq_src *s = &card.sdma.trap_irq;
	arm.target = target;
	arm.fault = late ? LATE_ON : REFUSE_ON;
	new_phase(true);
	for (unsigned i = 0; i < 2; ++i) {
		arm.control[i] = initial_control(i);
		CHECK(amdgpu_irq_get(&card, s, i) == (i == target ? -EIO : 0));
	}
	CHECK(!check_traps(1, 1, late ? 3 : 3 ^ (1u << target)));
	arm.fault = late ? LATE_OFF : REFUSE_OFF;
	new_phase(false);
	for (unsigned i = 0; i < 2; ++i)
		CHECK(amdgpu_irq_put(&card, s, i) == (i == target ? -EIO : 0));
	CHECK(!check_traps(0, 0, 0));
	return 0;
}

static int test_traps(void)
{
	static u32 gc[8] = {0x1260};
	struct amdgpu_irq_src *s = &card.sdma.trap_irq;
	CHECK(!card.rmmio && !card.pdev && card.no_hw_access && !card.irq.installed);
	CHECK(!amdgpu_irq_add_id(&card, CLIENT, TRAP_ID, s));
	CHECK(s->num_types == 2 && s->enabled_types && s->funcs && s->funcs->set);
	card.reg_offset[GC_HWIP][0] = gc;
	CHECK(!init_ring(0) && !init_ring(1));
	card.num_rings = 2;
	spin_lock_init(&card.irq.lock);
	struct amdgpu_irq_src_funcs ops = *s->funcs;
	arm.real = s->funcs;
	ops.set = trap_set;
	s->funcs = &ops;
	arm.active = true;
	amdgpu_fence_driver_hw_init(&card);
	CHECK(!errors && !arm.calls[0] && !arm.calls[1]);
	card.irq.installed = true; /* In-memory flag only. */
	CHECK(!exercise_traps(NO_FAULT, 0));
	for (unsigned i = 0; i < 2; ++i) {
		CHECK(!trap_errors(i, false) && !trap_errors(i, true));
		for (unsigned f = REFUSE_ON; f <= HOLD_OFF; ++f)
			CHECK(!exercise_traps(f, i));
	}
	/* Require one more clean baseline after testing both faulty peers. */
	CHECK(!exercise_traps(NO_FAULT, 0));
	card.irq.installed = false;
	arm.active = false;
	s->funcs = arm.real;
	amdgpu_fence_driver_sw_fini(&card);
	amdgpu_irq_fini_sw(&card);
	CHECK(!errors && !card.irq.client[CLIENT].sources);
	printf("SDMA traps: both sources, held references and twelve enable/disable faults, RAM only\n");
	return 0;
}
