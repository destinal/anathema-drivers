/*
 * mailboxcheck.c: src/nvos/mailbox.c over NVIDIA's own pci_pbi.c and RmGetGpuUuidRaw (osapi.c), with a made-up card behind config space. The
 * card does what the RTX 3070 was seen to do: with the GSP running it answers after 2 ms and never clears the command's interrupt bit.
 * What it does before the GSP runs was not known when this was written, so all the answers are tried.
 * SPDX-License-Identifier: MIT
 */
#include "core/core.h"
#include "gpu/gpu.h"
#include "gpu_mgr/gpu_mgr.h"
#include "os/os.h"
#include "nv-priv.h"
#include "osapi.h"
#include "../src/nvos/mailbox.c"

int printf(const char *, ...); int vsnprintf(char *, unsigned long, const char *, __builtin_va_list); void *calloc(unsigned long, unsigned long);
void free(void *); void exit(int); unsigned alarm(unsigned); char *strstr(const char *, const char *);

enum { NO_UUID, UUID, STUCK, BUSY };
typedef struct {
    NvU8 cfg[4096];
    NvU8 uuid[16];
    NvU32 boot0;
    int early;              /* how the mailbox answers before the GSP runs; afterwards it is STUCK */
    int gone, gsp;
    NvU32 gone_after;       /* config reads until it goes, 0: it stays */
    NvU32 commands, polls;
    NvU64 sent;
    NvU32 slow;             /* ms for each answer, 0: 2 */
} card_t;
typedef struct { card_t *c; nvc_gpu_desc desc; nvc_mailbox_keep keep; nv_state_t nv; nv_priv_t priv; OBJGPU *gpu; } drv_t;

static NvU64 clock_ns = 1000000000;
static char logs[16384]; static NvU32 logged;
static int asserted, bad, checks, uuid_off, no_lock, sums; static const char *row;
static card_t *cur; static drv_t *curdrv;
#define CHECK(c) do { checks++; if (!(c)) { bad++; printf("FAILED %s: %s (line %d)\n", row, #c, __LINE__); } } while (0)

static void put(NvU8 *p, NvU32 off, NvU32 v) { int i; for (i = 0; i < 4; i++) p[off + i] = (NvU8)(v >> 8 * i); }
static NvU32 get(const NvU8 *p, NvU32 off) { return p[off] | p[off + 1] << 8 | p[off + 2] << 16 | (NvU32)p[off + 3] << 24; }
static NvU32 rd(card_t *c, NvU32 off, int w)
{
    NvU32 v;
    if (c->gone_after && !--c->gone_after) c->gone = 1;
    if (c->gone) return 0xffffffffu >> (32 - 8 * w);
    if (off == 0xb8 && w == 4) {
        const int how = c->gsp ? STUCK : c->early;
        v = get(c->cfg, 0xb8);
        c->polls++;
        if (clock_ns - c->sent >= (c->slow ? c->slow : 2) * 1000000ull) {
            if (how == STUCK) v = (v & ~0xffu) | 1;
            else if (how != BUSY) v = (v & 0x7fffff00u) | 1;
            put(c->cfg, 0xb8, v);
        }
        return v;
    }
    v = get(c->cfg, off & ~3u) >> 8 * (off & 3);
    return v & (0xffffffffu >> (32 - 8 * w));
}
static void wr(card_t *c, NvU32 off, NvU32 v)
{
    if (c->gone) return;
    put(c->cfg, off, v);
    if (off != 0xb8) return;
    c->commands++; c->sent = clock_ns;
    /* data out: what it can do (bit 11: routines, and so the UUID), or a quarter of the UUID */
    if ((v >> 24 & 15) == 11 && get(c->cfg, 0xbc) == 0x80) put(c->cfg, 0xc0, get(c->uuid, 4 * (v >> 16 & 3)));
    else if (!(v >> 24 & 15)) put(c->cfg, 0xc0, c->early == UUID ? 0x6863 : 0x6063);
}

/* what mailbox.c and RM's two files ask for */
uint32_t mk_pci_read(mk_pci *p, uint32_t off, int w) { return rd((card_t *)p, off, w); }
uint32_t mk_pci_read_untold(mk_pci *p, uint32_t off) { return rd((card_t *)p, off, 4); }
NvU8 osPciReadByte(void *h, NvU32 off) { return nvc_mailbox_byte((NvU8)rd(h, off, 1)); }
NvU16 osPciReadWord(void *h, NvU32 off) { return (NvU16)rd(h, off, 2); }
NvU32 osPciReadDword(void *h, NvU32 off) { return nvc_mailbox_dword(off, rd(h, off, 4)); }
void osPciWriteDword(void *h, NvU32 off, NvU32 v) { wr(h, off, v); }
NV_STATUS osDelay(NvU32 ms) { clock_ns += ms * 1000000ull; return NV_OK; }
uint64_t mk_now_ns(void) { return clock_ns; }
void *mk_memset(void *d, int c, size_t n) { return __builtin_memset(d, c, n); }
void *mk_memcpy(void *d, const void *s, size_t n) { return __builtin_memcpy(d, s, n); }
NvU32 nvc_card_ask(void) { return cur->gone ? 0xffffffffu : cur->boot0; }
void nvc_stage(const char *s) {}
static unsigned made_fail;
uint64_t mk_boot_arg(const char *n, uint64_t def) { return strstr(n, "uuidsum") ? sums : strstr(n, "testmailbox") ? made_fail : uuid_off ? 0 : def; }
void mk_log(const char *f, ...)
{
    __builtin_va_list a;
    __builtin_va_start(a, f);
    if (logged < sizeof(logs) - 400) logged += vsnprintf(logs + logged, 400, f, a);
    logs[logged++] = '\n'; logs[logged] = 0;
    __builtin_va_end(a);
}
void *os_mem_copy(void *d, const void *s, NvU32 n) { return __builtin_memcpy(d, s, n); }
void *portMemCopy(void *d, NvLength dn, const void *s, NvLength n) { return __builtin_memcpy(d, s, n); }
void nvAssertFailedNoLog(NV_ASSERT_FAILED_FUNC_TYPE) { asserted++; }
void nvDbg_Printf(const char *f, int l, const char *fn, int lev, const char *fmt, ...) {}
int nv_printf(NvU32 l, const char *f, ...) { return 0; }
NV_STATUS nvGenerateGpuUuid(NvU16 c, NvU64 p, NvUuid *u) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS nv_pci_read_gpu_pdi_from_dvsec(nv_state_t *nv, NvU64 *p) { return NV_ERR_NOT_SUPPORTED; }
NvBool rmapiLockIsOwner(void) { return NV_FALSE; }
NV_STATUS rmapiLockAcquire(NvU32 f, NvU32 m) { return no_lock ? NV_ERR_TIMEOUT_RETRY : NV_OK; }
void rmapiLockRelease(void) {}
void threadStateInit(THREAD_STATE_NODE *t, NvU32 f) {}
void threadStateFree(THREAD_STATE_NODE *t, NvU32 f) {}
static int set_uuids;
NV_STATUS gpumgrSetUuid(NvU32 id, NvU8 *u) { set_uuids++; return NV_OK; }
NV_STATUS gpuGetGidInfo_IMPL(OBJGPU *g, NvU8 **s, NvU32 *n, NvU32 f)
{
    if (cur->gone || !cur->gsp) return NV_ERR_GPU_IS_LOST;
    __builtin_memcpy(g->gpuUuid.uuid, cur->uuid, 16); g->gpuUuid.isInitialized = NV_TRUE;
    return NV_OK;
}

static card_t *card(int early, NvU8 seed)
{
    card_t *c = calloc(1, sizeof(*c));
    int i;
    put(c->cfg, 0, 0x248410de); put(c->cfg, 0x08, 0x030000a1); put(c->cfg, 0x2c, 0x14531043);
    c->cfg[0x34] = 0x60; put(c->cfg, 0x60, 0x00036801); put(c->cfg, 0x68, 0x00807805); put(c->cfg, 0x78, 0x0002b410); c->cfg[0x69] = 0x78; c->cfg[0x79] = 0xb4;
    put(c->cfg, 0xb4, 0x01140009);
    put(c->cfg, 0x100, 0x25010002); put(c->cfg, 0x250, 0x00010003); put(c->cfg, 0x254, 0xabcd0000u | seed); put(c->cfg, 0x258, 0x7e57ab1e);
    for (i = 0; i < 16; i++) c->uuid[i] = (NvU8)(seed * 17 + i * 29 + 3);
    c->boot0 = 0xb74000a1; c->early = early;
    return c;
}
static drv_t *attach(card_t *c)
{
    drv_t *d = calloc(1, sizeof(*d));
    d->c = c; d->desc.pci = (mk_pci *)c; d->desc.vendor = 0x10de; d->desc.device = 0x2484; d->desc.mailbox = &d->keep;
    d->gpu = calloc(1, sizeof(OBJGPU));
    return d;
}

static struct { NvU32 before, after; int ok, same; } last;     /* ms in the mailbox before and after the GSP's start */
/* one start and stop in gpu.c's order; a wake is the next one */
static int start(drv_t *d)
{
    NvU64 t = clock_ns;
    const NvU8 *u;
    cur = d->c; curdrv = d; cur->gsp = 0; cur->polls = cur->commands = 0; logged = 0; logs[0] = 0;
    put(cur->cfg, 0xb8, 0);
    __builtin_memset(&d->nv, 0, sizeof(d->nv)); __builtin_memset(&d->priv, 0, sizeof(d->priv)); __builtin_memset(&d->gpu->gpuUuid, 0, sizeof(d->gpu->gpuUuid));
    d->nv.priv = &d->priv; d->nv.handle = cur; last.same = 0;
    nvc_mailbox_ask(&d->nv, &d->desc);
    last.before = (NvU32)((clock_ns - t) / 1000000); t = clock_ns;
    cur->gsp = !cur->gone;
    if (cur->gone) { last.after = 0; return last.ok = 0; }      /* RM's start fails */
    d->priv.pGpu = d->gpu;
    u = RmGetGpuUuidRaw(&d->nv);                                /* RmRegisterGpudb, in rm_init_adapter */
    nvc_mailbox_told(&d->nv, &d->desc);
    last.after = (NvU32)((clock_ns - t) / 1000000);
    last.same = u && !__builtin_memcmp(u, cur->uuid, 16);
    return last.ok = u != 0;
}
static int says(const char *s) { return strstr(logs, s) != 0; }
#define FREE(c) (get((c)->cfg, 0xc4) == 0)

static int away_ms;
void mc_stop(void) { if (away_ms) cur->gone = 1; }
int mc_answers(void) { return !cur->gone; }
int mc_start(void) { return start(curdrv); }
void mc_away(void) { nvc_mailbox_forget(&curdrv->keep, "the card was away"); }     /* kext.h wasAway */
void mc_ms(unsigned n) { clock_ns += n * 1000000ull; if (away_ms && (away_ms -= n) <= 0) { away_ms = 0; cur->gone = 0; } }
int mc_sleep_wake(void);

int main(void)
{
    card_t *c, *c2; drv_t *d, *d2; int i;
    alarm(20);              /* a walk without an end */

    row = "without the cure"; uuid_off = 1; d = attach(c = card(NO_UUID, 1));
    for (i = 0; i < 3; i++) { start(d); CHECK(last.ok && last.same && last.before == 0 && last.after == 1300 && c->polls == 1300); }
    CHECK(says("RM asks it afterwards") && says("from the GSP") && says("polled 1300 times since"));
    uuid_off = 0;

    row = "no UUID there, said at once"; d = attach(c = card(NO_UUID, 1));
    start(d); CHECK(last.ok && last.same && last.before <= 3 && last.after == 0 && d->keep.kept && FREE(c)); CHECK(says("no UUID") && says("the first in this boot") && !says("GAVE NOTHING"));
    for (i = 0; i < 6; i++) { start(d); CHECK(last.ok && last.same && !last.before && !last.after && !c->commands && says("not asked") && says("from the GSP") && says("the same as")); }

    row = "stuck before the GSP too"; d = attach(c = card(STUCK, 1));
    start(d); CHECK(last.ok && last.same && last.before == 1300 && last.after == 0 && says("after 1300 ms") && says("0x80100001") && says("THE CARD GAVE NOTHING FOR THIS TIME") && says("kept for this card"));
    for (i = 0; i < 6; i++) { start(d); CHECK(last.ok && last.same && !last.before && !last.after && !c->commands); }

    row = "the answer never comes"; d = attach(c = card(BUSY, 1));
    start(d); CHECK(last.ok && last.same && last.before == 1300 && !last.after && d->keep.kept && FREE(c)); start(d); CHECK(last.ok && last.same && !last.before);

    row = "the UUID is there"; d = attach(c = card(UUID, 1)); set_uuids = 0;
    for (i = 0; i < 3; i++) { start(d); CHECK(last.ok && last.same && last.before < 20 && !last.after && c->commands == 5 && !d->keep.kept && says("from the mailbox") && FREE(c)); }
    CHECK(set_uuids == 3);
    /* an rtx 3070 took 169 to 191 ms at its wakes, which were 1.45 s shorter all the same: no word of a loss */
    c->slow = 40; start(d); CHECK(last.ok && last.same && last.before >= 160 && !last.after && !says("LONGER") && !says("GAVE NOTHING") && says("RM does not ask again")); c->slow = 0;
    row = "the UUID was there, stuck at a wake";
    c->early = STUCK; start(d); CHECK(last.ok && last.same && last.before == 1300 && says("from the GSP") && says("the same as")); start(d); CHECK(last.ok && last.same && !last.before);

    CHECK(!asserted);
    row = "gone before it is asked"; c->early = NO_UUID; CHECK(d->keep.kept); c->gone = 1;
    start(d); CHECK(!last.ok && !last.before && !d->keep.kept && says("is dropped") && says("does not answer")); c->gone = 0; start(d); CHECK(last.ok && last.same && c->commands == 1);
    for (i = 1; i < 1310; i += i < 60 ? 1 : 97) {
        row = "gone while it is asked"; d = attach(c = card(STUCK, 1)); c->gone_after = i;
        start(d); CHECK(!last.ok && last.before <= 1300 && !d->keep.kept);
    }
    CHECK(asserted); asserted = 0;      /* RM's own word that the mutex it took is not its any more; in no other row */
    row = "a list without an end"; d = attach(c = card(NO_UUID, 1)); c->cfg[0x79] = 0x60; start(d); CHECK(last.ok && last.same && !c->commands);
    /* the card answers, but its list reads all ones: RM goes round in the last four bytes, which point to themselves */
    row = "a list of all ones"; d = attach(c = card(NO_UUID, 1)); for (i = 0x34; i < 256; i++) c->cfg[i] = 0xff; start(d); CHECK(last.ok && last.same && !c->commands);
    row = "still in its reset"; d = attach(c = card(NO_UUID, 1)); put(c->cfg, 0, 0xffff0001); start(d); CHECK(!last.before && !c->commands && !d->keep.kept && says("not asked"));
    put(c->cfg, 0, 0x248410de); start(d); CHECK(c->commands == 1 && d->keep.kept);
    row = "somebody holds the mutex"; d = attach(c = card(NO_UUID, 1)); put(c->cfg, 0xc4, 7);
    start(d); CHECK(last.ok && last.same && !last.before && !c->commands && !d->keep.kept && get(c->cfg, 0xc4) == 7); put(c->cfg, 0xc4, 0); start(d); CHECK(c->commands == 1 && d->keep.kept);
    row = "RM's lock is not to be had"; d = attach(c = card(NO_UUID, 1)); no_lock = 1;
    cur = c; nvc_mailbox_ask(&d->nv, &d->desc); no_lock = 0; CHECK(!d->keep.kept && !d->nv.nv_uuid_cache.pci_uuid_read_attempted);

    row = "another card in the slot";
    for (i = 0; i < 4; i++) {
        d = attach(c = card(NO_UUID, 1)); start(d); start(d); CHECK(!c->commands);
        c2 = card(NO_UUID, 2); put(c2->cfg, 0x254, 0xabcd0001);       /* alike but for one thing */
        if (i == 0) put(c2->cfg, 0x254, 0xabcd0002);
        if (i == 1) put(c2->cfg, 0x2c, 0x14531044);
        if (i == 2) put(c2->cfg, 0x08, 0x030000a2);
        if (i == 3) c2->boot0++;
        d->c = c2; d->desc.pci = (mk_pci *)c2;
        start(d); CHECK(last.ok && last.same && c2->commands == 1 && says("another card") && says("NOT the one")); start(d); CHECK(!c2->commands && last.same && says("the same as"));
    }
    row = "the same model without a serial number in the slot";        /* not to be told apart: the kept answer stays, the UUID is the new card's all the same */
    d = attach(c = card(NO_UUID, 1)); put(c->cfg, 0x100, 0); start(d); c2 = card(NO_UUID, 2); put(c2->cfg, 0x100, 0); d->c = c2; d->desc.pci = (mk_pci *)c2;
    start(d); CHECK(last.ok && last.same && !c2->commands && says("NOT the one"));

    row = "two cards"; d = attach(c = card(NO_UUID, 1)); d2 = attach(c2 = card(NO_UUID, 1));
    start(d); CHECK(d->keep.kept && !d2->keep.kept); start(d2); CHECK(c2->commands == 1); start(d); CHECK(!c->commands); c2->gone = 1; start(d2); start(d); CHECK(!c->commands && !d2->keep.kept && d->keep.kept);
    row = "attached anew"; d = attach(c); start(d); CHECK(c->commands == 1);

    row = "a sleep"; c->polls = 0; CHECK(mc_sleep_wake() && !c->commands && last.same);
    row = "away for 2.5 s in a sleep"; away_ms = 2500; CHECK(mc_sleep_wake() && c->commands == 1 && last.same && d->keep.kept);
    row = "later than macOS, but in time"; away_ms = 300; CHECK(mc_sleep_wake() && !c->commands && last.same);

    row = "the log"; d = attach(c = card(UUID, 9)); start(d);
    CHECK(!says("abcd0009") && !says("7e57ab1e") && !says("sum")); { char h[9]; int n; for (i = 0; i < 4; i++) { void mk_hex(char *, NvU32); mk_hex(h, get(c->uuid, 4 * i)); n = says(h); CHECK(!n); } }
    CHECK(!asserted); sums = 1; start(d); CHECK(says("UUID: sum "));
    sums = 0;
#ifdef NVC_TEST_MAILBOX
    row = "a working mailbox made to fail"; d = attach(c = card(UUID, 1)); made_fail = 1; start(d);
    CHECK(last.ok && last.same && last.before == 1300 && !last.after && d->keep.kept && FREE(c) && says("TEST BUILD") && says("no UUID") && says("from the GSP") && says("the first in this boot"));
    for (i = 0; i < 3; i++) { start(d); CHECK(last.ok && last.same && !last.before && !c->commands && says("not asked") && says("from the GSP") && says("the same as")); }
    row = "from the first wake on"; d = attach(c = card(UUID, 1)); made_fail = 2; asked = 0; start(d); CHECK(says("from the mailbox") && !says("TEST BUILD") && !d->keep.kept);
    CHECK(mc_sleep_wake() && last.same && last.before == 1300 && says("TEST BUILD") && says("from the GSP") && says("the same as") && d->keep.kept && FREE(c));
    CHECK(mc_sleep_wake() && last.same && !c->commands && !last.before);
    made_fail = 0; d = attach(c = card(UUID, 1)); start(d); CHECK(says("from the mailbox") && !says("TEST BUILD"));
#else
    row = "what is shipped has no such switch"; d = attach(c = card(UUID, 1));
    for (made_fail = 1; made_fail < 3; made_fail++) { start(d); start(d); CHECK(last.ok && last.same && last.before < 20 && says("from the mailbox") && !says("TEST BUILD")); }
#endif
    printf("mailboxcheck: %d checks, %d failed\n", checks, bad);
    return bad != 0;
}
void mk_hex(char *to, NvU32 v) { int i; for (i = 0; i < 8; i++) to[i] = "0123456789abcdef"[v >> (28 - 4 * i) & 15]; to[8] = 0; }
