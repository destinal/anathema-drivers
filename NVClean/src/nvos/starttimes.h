/*
 * starttimes.h: where the time of a start of the card goes. RM's start (rm_init_adapter) is one call of several seconds; the OS layer sees
 * its requests for memory, its waits and its reads of config space, and that is enough to split it without a change to RM. One line in the
 * log for each start, so that the first one and every wake can be laid side by side. Included by nv.c alone, tried by tools/pagescheck.c.
 * SPDX-License-Identifier: MIT
 */
typedef struct { NvU64 first, last; NvU32 n; } times_run;
static struct {
    int on;
    NvU64 begin, large_at, large;       /* large_at: the first request for a large buffer; large: the time inside all of them */
    NvU32 larges;
    times_run fw;                       /* waits of microseconds after the large buffers and before the first one of milliseconds: the GSP boots */
    NvU64 fw_inside;                    /* the time in the waits themselves. The rest of the run is RM's own work between them */
    times_run cfg, cfg_most;            /* reads of one config register with no other register between them: now, and the longest run */
    NvU32 cfg_off, cfg_most_off;
    NvU64 nap_asked, nap_took, nap_worst;   /* waits of milliseconds: how much later than asked we run again */
} times;
/* RM's queue thread waits and reads too, beside the thread in rm_init_adapter. Waits may come with a spinlock held: no mutex here. A count
 * that two threads raise at once may lose one, which these figures can stand. */

void nvc_times_begin(void)
{
    mk_memset(&times, 0, sizeof(times));
    times.begin = mk_now_ns();
    __atomic_store_n(&times.on, 1, __ATOMIC_RELEASE);
}

static int times_on(void) { return __atomic_load_n(&times.on, __ATOMIC_ACQUIRE); }

static void times_large(NvU64 from)
{
    if (!times_on()) return;
    if (!times.larges++) times.large_at = from;
    times.large += mk_now_ns() - from;
}

void nvc_times_wait(NvU64 from, NvU64 asked_ns)
{
    NvU64 now, took;
    if (!times_on()) return;
    now = mk_now_ns(); took = now - from;
    if (asked_ns >= 1000000) {
        times.nap_asked += asked_ns; times.nap_took += took;
        if (took > asked_ns && took - asked_ns > times.nap_worst) times.nap_worst = took - asked_ns;
    } else if (times.larges && !times.nap_asked) {
        if (!times.fw.n++) times.fw.first = from;
        times.fw.last = now; times.fw_inside += took;
    }
}

void nvc_times_config(NvU32 off)
{
    const NvU64 now = times_on() ? mk_now_ns() : 0;
    if (!now) return;
    if (!times.cfg.n || times.cfg_off != off) { times.cfg.first = now; times.cfg.n = 0; times.cfg_off = off; }
    times.cfg.n++; times.cfg.last = now;
    if (times.cfg.last - times.cfg.first >= times.cfg_most.last - times.cfg_most.first) { times.cfg_most = times.cfg; times.cfg_most_off = off; }
}

void nvc_times_end(void)
{
    const NvU64 all = mk_now_ns() - times.begin, fw = times.fw.last - times.fw.first, cfg = times.cfg_most.last - times.cfg_most.first;
    const NvU64 before = times.larges ? times.large_at - times.begin : 0, known = before + times.large + fw + cfg;
    if (!times_on()) return;
    __atomic_store_n(&times.on, 0, __ATOMIC_RELEASE);
#define MS(ns) (unsigned)((ns) / 1000000)
    mk_log("start times: %u ms: %u before the large buffers, %u for their memory (%u requests), %u until the firmware runs (%u waits, %u ms inside them), "
           "%u reading config 0x%x (%u times), %u other", MS(all), MS(before), MS(times.large), times.larges, MS(fw), times.fw.n, MS(times.fw_inside), MS(cfg),
           times.cfg_most_off, times.cfg_most.n, all > known ? MS(all - known) : 0);
    if (times.nap_asked) mk_log("start times: waits of %u ms took %u ms, one of them %u ms too long", MS(times.nap_asked), MS(times.nap_took), MS(times.nap_worst));
#undef MS
}
