// Somebody who wants to hear of an interrupt (vblank, hot plug), called from an interrupt or a thread while another CPU may take
// them off the list. Host test: glue_test.cpp.
#pragma once
#include <stdint.h>
#ifdef KERNEL
#include <kern/thread.h>
#endif

template <typename Proc, typename Target> struct FBIrqClient {
	Proc volatile proc;
	Target *target;
	void *ref;
	volatile bool on;
	bool kept;                     // somebody never came back from a call: not used again
	volatile int32_t running;      // calls on their way
	void *volatile who[8];         // their threads, for drop() from inside a call. A ninth is counted all the same

	void call()
	{
		if (!proc) return;                      // not counted: drop() would wait for calls that reach nobody
		__sync_fetch_and_add(&running, 1);      // before proc is read: who clears proc then sees either us or that we see it
		const Proc p = proc;                    // read once
		if (p && on) {
			int s = 0;
			while (s < 8 && !__sync_bool_compare_and_swap(&who[s], nullptr, (void *)current_thread())) s++;
			p(target, ref);
			if (s < 8) __sync_lock_release(&who[s]);
		}
		__sync_fetch_and_sub(&running, 1);
	}
	bool take(Proc p, Target *t, void *r)
	{
		if (proc || kept) return false;
		target = t;
		ref = r;
		on = true;
		__sync_synchronize();
		proc = p;
		return true;
	}
	// The target may be freed after this, so calls on their way are waited for; the thread of one may be off its CPU for long (a busy
	// machine, a virtual CPU). Not from an interrupt. From inside a call nothing is waited for, that call would never end.
	// wait(n) false: no more waiting. Who is still in a call then keeps the target: keep() holds it for good. Returns false
	template <typename Wait, typename Keep> bool drop(Wait wait, Keep keep)
	{
		on = false;
		proc = nullptr;
		__sync_synchronize();
		int32_t mine = 0;
		for (void *volatile &w : who) mine += w == (void *)current_thread();
		for (uint32_t n = 0; running > mine; n++)
			if (mine || !wait(n)) { kept = true; keep(target); return false; }
		return true;
	}
};
