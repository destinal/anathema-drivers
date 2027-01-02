/*
 * pagescheck.c: the system memory of src/nvos/nv.c (build.sh runs it) over a made-up kernel in which, after a while, no two pages lie side by
 * side: the card is stopped before a sleep, started after it, and RM asks for its buffers as it does in kgspCreateRadix3. It gives the largest
 * one (pExternalBindata) back itself as soon as the card has started, so that one is never there to be kept; pageswake.cpp is the wake around it.
 * SPDX-License-Identifier: MIT
 */
#include "../src/nvos/nv.c"
int printf(const char *, ...);
int vsnprintf(char *, unsigned long, const char *, __builtin_va_list);
char *strstr(const char *, const char *);
void *calloc(unsigned long, unsigned long);
void free(void *);

static int fails;
static const char *now = "";
#define CHECK(c) do { if (!(c)) { printf("pagescheck: FAILED %s (line %d, %s)\n", #c, __LINE__, now); fails++; } } while (0)

/* ---- the kernel ---- */
struct mk_dma { NvU64 pages; int contig; NvU64 first; NvU8 *va; struct mk_dma *next; };
static mk_dma *all_dma;
static NvU64 taken, most, next_page = 0x100000;       /* pages */
static NvU64 room = ~0ull;                      /* pages free for single ones */
static int fragmented, empty, searches, aliases, dmas, refused;
static NvU64 clock;                             /* ns */
enum { SEARCH_MS = 300 };                      /* what a search in vain costs */
static mk_dma *dma(NvU64 size, int contig, NvU64 align)
{
    mk_dma *d;
    if (contig && size > 4096) { searches++; if (fragmented) { clock += SEARCH_MS * 1000000ull; return NULL; } }
    if (empty || size / 4096 > room) { refused++; return NULL; }
    d = calloc(1, sizeof(*d));
    d->pages = size / 4096; d->contig = contig; d->va = calloc(1, size);
    next_page = (next_page + align / 4096 - 1) & ~(align / 4096 - 1);
    d->first = next_page; next_page += 2 * d->pages + 1;
    taken += d->pages; dmas++; if (taken > most) most = taken;
    d->next = all_dma; all_dma = d;
    return d;
}
mk_dma *mk_dma_alloc(uint64_t size, int contig, int cache, unsigned bits) { return dma(size, contig, 4096); }
mk_dma *mk_dma_alloc_aligned(uint64_t size, uint64_t align, int cache, unsigned bits) { return dma(size, 1, align); }
void mk_dma_free(mk_dma *d) { mk_dma **p = &all_dma; while (*p != d) p = &(*p)->next; *p = d->next; taken -= d->pages; dmas--; free(d->va); free(d); }
void *mk_dma_va(mk_dma *d) { return d->va; }
/* what the card reads at a device address: the memory that lies there, whatever mapping the processor wrote through */
static const NvU32 *card_reads(NvU64 at)
{
    const mk_dma *d;
    for (d = all_dma; d; d = d->next) {
        const NvU64 o = at / 4096 - d->first;
        if (at / 4096 >= d->first && o < (d->contig ? d->pages : 2 * d->pages) && (d->contig || !(o & 1))) return (const NvU32 *)(d->va + (d->contig ? o : o / 2) * 4096);
    }
    return NULL;
}
uint64_t mk_dma_page(mk_dma *d, uint64_t i) { CHECK(i < d->pages); return (d->first + (d->contig ? i : 2 * i)) * 4096; }
void *mk_map_pages(const uint64_t *phys, uint64_t n, int cache) { aliases += (int)n; return calloc(n, 4096); }
void mk_unmap(void *va) { free(va); }
static int small;       /* nv.c's own notes of its buffers */
void *mk_alloc(size_t n) { small++; return calloc(1, n); }
void mk_free(void *p, size_t n) { if (p) small--; free(p); }
void *mk_memset(void *d, int c, size_t n) { return __builtin_memset(d, c, n); }
static int locked;
mk_mutex *mk_mutex_alloc(void) { return (mk_mutex *)&locked; }
void mk_mutex_lock(mk_mutex *m) { CHECK(!locked); locked = 1; }
void mk_mutex_unlock(mk_mutex *m) { CHECK(locked); locked = 0; }
static char said[4096];  /* since the test emptied it */
void mk_log(const char *f, ...)
{
    const unsigned long n = __builtin_strlen(said);
    __builtin_va_list a; __builtin_va_start(a, f); vsnprintf(said + n, sizeof(said) - n, f, a); __builtin_va_end(a);
}
uint64_t mk_now_ns(void) { return clock; }
static int onepage;     /* nvc_onepage */
uint64_t mk_boot_arg(const char *name, uint64_t def) { return onepage && strstr(name, "nvc_onepage") ? (uint64_t)onepage : def; }
void mk_trace(const char *f, ...) {}
void mk_trace_error(const char *f, ...) {}
nvc_dev *nvc_the_dev;

/* ---- RM ---- */
enum { HUGE = 2 << 20 };
typedef struct { NvU32 pages, cache; NvU64 page_size; int contig, whole; void *priv, *va, *map; NvU64 *pte; } buf;
/* what the card needs at a start: count, asked with 2 MB pages and single ones after NV_ERR_NO_MEMORY, or as one piece */
static const buf wanted[] = {
    { 4458, NV_MEMORY_CACHED, HUGE, 0, 1 }, { 13733, NV_MEMORY_CACHED, HUGE, 0, 1 }, { 130, NV_MEMORY_CACHED, HUGE, 0, 1 },
    { 16, NV_MEMORY_CACHED, 4096, 1, 1 }, { 64, NV_MEMORY_UNCACHED, 4096, 1, 1 }, { 1, NV_MEMORY_CACHED, 4096, 1, 1 }, { 64, NV_MEMORY_CACHED, 4096, 0, 1 },
};
enum { N = sizeof(wanted) / sizeof(wanted[0]) };
static buf has[N];
enum { BINDATA = 1 };
static NvU32 written;         /* different at every start: what a sleep left behind is not taken for it */
static int fell[N], late;     /* asked again with single pages; late: starts that fail after all memory was there */

static void give_back(buf *b)
{
    if (b->va) nv_free_kernel_mapping(NULL, b->priv, b->va, b->map);
    if (b->priv) nv_free_pages(NULL, b->pages, b->contig, b->cache, b->priv);
    free(b->pte);
    __builtin_memset(b, 0, sizeof(*b));
}

static int get(buf *b, const buf *w)
{
    NvU64 i;
    NV_STATUS st;
    *b = *w;
    b->pte = calloc(b->pages, sizeof(NvU64));
    st = nv_alloc_pages(NULL, b->pages, b->page_size, b->contig, b->cache, NV_TRUE, NV_FALSE, -1, b->pte, &b->priv);
    if (st == NV_ERR_NO_MEMORY && b->page_size > 4096) {
        b->page_size = 4096;
        if (w >= wanted && w < wanted + N) fell[w - wanted]++;
        st = nv_alloc_pages(NULL, b->pages, 4096, b->contig, b->cache, NV_TRUE, NV_FALSE, -1, b->pte, &b->priv);
    }
    if (st != NV_OK) { b->priv = NULL; return 0; }
    b->va = nv_alloc_kernel_mapping(NULL, b->priv, 0, 0, (NvU64)b->pages * 4096, &b->map);
    if (!b->va) return 0;
    for (i = 0; i < (NvU64)b->pages * 512; i++) if (((NvU64 *)b->va)[i]) { CHECK(!"memory of before"); break; }
    for (i = 0; i < (b->contig ? 1 : b->pages); i++) CHECK(b->pte[i] && !(b->pte[i] & 4095));
    if (b->page_size > 4096)        /* one piece inside every 2 MB */
        for (i = 1; i < b->pages; i++) if (i % 512 && b->pte[i] != b->pte[i - 1] + 4096) { CHECK(!"a hole in a large page"); break; }
    for (i = 0; i < (NvU64)b->pages * 1024; i++) ((NvU32 *)b->va)[i] = (NvU32)i * 2654435761u + written;
    if (b->page_size == HUGE || w->page_size == HUGE) {     /* kgspCreateRadix3: written once, and the mapping goes before the card reads it */
        nv_free_kernel_mapping(NULL, b->priv, b->va, b->map); b->va = b->map = NULL;
        for (i = 0; i < (NvU64)b->pages * 1024; i++) { const NvU32 *c = card_reads(b->pte[i / 1024]); if (!c || c[i % 1024] != (NvU32)i * 2654435761u + written) { CHECK(!"the card reads something else"); break; } }
    }
    written++;
    return 1;
}
static void stop(void) { int i; for (i = N - 1; i >= 0; i--) give_back(&has[i]); }
static int start(void)
{
    int i;
    for (i = 0; i < N; i++) if (!get(&has[i], &wanted[i])) { stop(); return 0; }
    if (late) { late--; stop(); return 0; }
    give_back(&has[BINDATA]);
    return 1;
}
static void fresh(void) { stop(); nvc_pages_keep(0); nvc_pages_hold(0); CHECK(!taken && !dmas && !small && !held && held_taken == held_back); fragmented = empty = searches = aliases = refused = late = 0; most = 0; wakes = 0; room = ~0ull; __builtin_memset(fell, 0, sizeof(fell)); }
/* only the largest one had to be asked for again, n times */
static int fell_back(int n) { int i; for (i = 0; i < N; i++) if (fell[i] != (i == BINDATA ? n : 0)) return 0; return 1; }

/* ---- the wake (pageswake.cpp) ---- */
int pc_start(void) { return start(); }
void pc_stop(void) { stop(); }
void pc_bad(const char *what) { printf("pagescheck: FAILED %s (pageswake.cpp, %s)\n", what, now); fails++; }
int pc_wake(void (*pause)(unsigned tried), unsigned *ms, int *starts); int pc_part(char what); void pc_anew(void);
static NvU64 before;
static void still(unsigned tried) { CHECK(taken + 1 >= before && taken <= before); }      /* a failed start leaves nothing and loses nothing */
static void third(unsigned tried) { still(tried); if (tried == 2) room = ~0ull; }

int main(void)
{
    NvU64 full;
    int i;

    now = "boot";
    CHECK(start() && !aliases); full = taken;
    stop(); CHECK(!taken);
    now = "boot, nothing large in one piece";       /* the two large ones only */
    fragmented = 1;
    CHECK(get(&has[0], &wanted[0]) && get(&has[1], &wanted[1]) && !aliases && has[1].page_size == 4096);
    fresh();

    now = "sleeps";
    CHECK(start());
    for (i = 0; i < 5; i++) {
        fragmented = 1; nvc_pages_keep(1); stop(); CHECK(taken <= full && taken + 1 >= full);
        searches = 0; __builtin_memset(fell, 0, sizeof(fell));
        said[0] = 0;
        CHECK(start() && fell_back(1) && !searches && !aliases);        /* the largest one in single pages at once */
        CHECK(strstr(said, "13733 pages: at a wake without a search, RM asks for single pages"));
        said[0] = 0; nvc_pages_keep(0); CHECK(taken == full && strstr(said, "given back: 13733 pages that only this start needed, 0 pages kept"));
    }
    fresh();

    now = "nothing is held without nvc_sleep=1";
    CHECK(!held && !held_taken);
    now = "the firmware's largest buffer stays, from the first start on";
    nvc_pages_hold(1); said[0] = 0; CHECK(start() && taken == full + 13733 && strstr(said, "13733 pages in one piece stay held for the wakes"));
    { const NvU64 all = taken; const int had = dmas; fragmented = 1; searches = 0;
      for (i = 0; i < 5; i++) {
          most = 0; nvc_pages_keep(1); CHECK(taken == all && !searches); stop(); CHECK(taken + 1 >= all && dmas + 1 >= had);
          said[0] = 0; __builtin_memset(fell, 0, sizeof(fell)); room = 1;                 /* there is only the single page to be had */
          CHECK(start() && fell_back(0) && !searches && !aliases && !refused && most <= all && strstr(said, "13733 pages for the firmware in 1 pieces (held since the first start)"));
          room = ~0ull; said[0] = 0; nvc_pages_keep(0); CHECK(taken == all && dmas == had && !said[0]);
      }
      now = "a sleep broken off before the card was stopped";
      nvc_pages_keep(1); nvc_pages_keep(0); CHECK(taken == all && held);
      now = "the next sleep before the wake is over";
      nvc_pages_keep(1); stop(); CHECK(start()); nvc_pages_keep(1); stop(); CHECK(start() && !searches && fell_back(0)); nvc_pages_keep(0); CHECK(taken == all);
      now = "starts at a wake that fail late with it";
      nvc_pages_keep(1); stop(); late = 3; for (i = 0; i < 3; i++) CHECK(!start() && taken + 1 >= all && taken <= all); CHECK(start() && !searches && fell_back(0)); nvc_pages_keep(0); CHECK(taken == all);
      now = "no memory at all at a wake, with it";
      nvc_pages_keep(1); stop(); empty = 1; for (i = 0; i < 20; i++) CHECK(!start() && taken + 1 >= all && taken <= all); empty = 0; CHECK(start() && !searches && fell_back(0)); nvc_pages_keep(0); CHECK(taken == all);
      now = "one that only looks like it is not given it";
      { buf a; CHECK(get(&a, &(buf){ 13733, NV_MEMORY_UNCACHED, HUGE, 0, 1 }) && held); give_back(&a); CHECK(get(&a, &(buf){ 13732, NV_MEMORY_CACHED, HUGE, 0, 1 }) && held); give_back(&a); CHECK(get(&a, &(buf){ 13733, NV_MEMORY_CACHED, 4096, 0, 1 }) && held); give_back(&a);
        CHECK(get(&a, &(buf){ 13732, NV_MEMORY_CACHED, 4096, 0, 1 }) && held); give_back(&a); CHECK(taken == all); }
      now = "the driver is stopped";
      stop(); CHECK(taken == 13733); said[0] = 0; nvc_pages_hold(0); CHECK(!taken && !dmas && !small && held_taken == 1 && held_back == 1 && strstr(said, "13733 pages held for the wakes given back"));
      nvc_pages_hold(0); CHECK(held_back == 1);
      fragmented = 0; CHECK(start() && taken == full); }                  /* nothing is held any more */
    fresh();
    now = "the driver is stopped while the card has it";
    { const NvU32 was = held_back; nvc_pages_hold(1); CHECK(get(&has[BINDATA], &wanted[BINDATA])); nvc_pages_hold(0); CHECK(taken == 13733 && held_back == was); give_back(&has[BINDATA]); CHECK(!taken && held_back == was + 1); }
    fresh();
    now = "two of them wanted at once: one is held";
    { buf a, b; nvc_pages_hold(1); CHECK(get(&a, &wanted[BINDATA]) && get(&b, &wanted[BINDATA])); give_back(&b); CHECK(held); give_back(&a); CHECK(held && taken == 13733 && held_taken == held_back + 1); nvc_pages_hold(0); CHECK(!taken); }
    fresh();
    now = "the driver is stopped while asleep";
    nvc_pages_hold(1); CHECK(start()); nvc_pages_keep(1); stop(); nvc_pages_keep(0); CHECK(taken == 13733); nvc_pages_hold(0); CHECK(!taken); fresh();
    now = "the first start fails late: tried again with it, or given up";
    nvc_pages_hold(1); late = 1; CHECK(!start() && taken == 13733); fragmented = 1; searches = 0; CHECK(!late && get(&has[BINDATA], &wanted[BINDATA]) && !searches); give_back(&has[BINDATA]);
    nvc_pages_hold(0); CHECK(!taken); fresh();
    now = "the first start found none in one piece: nothing is held, and a wake is as without";
    { const NvU32 was = held_taken; fragmented = 1; nvc_pages_hold(1); CHECK(get(&has[BINDATA], &wanted[BINDATA]) && has[BINDATA].page_size == 4096); give_back(&has[BINDATA]); CHECK(!taken && !held && held_taken == was);
      nvc_pages_keep(1); said[0] = 0; searches = 0; CHECK(get(&has[BINDATA], &wanted[BINDATA]) && !searches && strstr(said, "RM asks for single pages (none is held from the first start)")); give_back(&has[BINDATA]);
      fragmented = 0; nvc_pages_keep(0); CHECK(!taken); CHECK(start() && !held && held_taken == was); }                  /* only the first start's */
    fresh();
    now = "no memory for its notes at the first start";
    nvc_pages_hold(1); empty = 1; CHECK(!start() && !taken && !held); empty = 0; CHECK(start() && held); fresh();
    now = "to compare: not at every second wake, and never";
    onepage = 3; nvc_pages_hold(1); CHECK(start()); { const NvU64 all = taken; int last = -1, had = 0; fragmented = 1;
      for (i = 0; i < 6; i++) { int h; nvc_pages_keep(1); stop(); said[0] = 0; searches = 0; CHECK(start() && !searches); h = !!strstr(said, "held since the first start"); CHECK(h != last && (h || strstr(said, "what is held is left out, to compare")));
          last = h; had += h; nvc_pages_keep(0); CHECK(taken == all && held); } CHECK(had == 3); } fresh();
    onepage = 2; nvc_pages_hold(1); CHECK(start() && !held && taken == full); nvc_pages_keep(1); stop(); CHECK(start()); nvc_pages_keep(0); CHECK(taken == full); onepage = 0; fresh();

    now = "started with single pages, then sleeps";
    fragmented = 1;
    CHECK(get(&has[0], &wanted[0]));
    nvc_pages_keep(1); give_back(&has[0]); searches = 0;
    CHECK(get(&has[0], &wanted[0]) && !searches && taken == wanted[0].pages);
    fresh();

    now = "failed starts after a wake";
    CHECK(start()); nvc_pages_keep(1); stop(); fragmented = empty = 1;
    for (i = 0; i < 20; i++) { CHECK(!start()); CHECK(taken + 1 >= full && taken <= full); }        /* the single page is missing */
    empty = 0; CHECK(start()); nvc_pages_keep(0); CHECK(taken == full);
    fresh();

    now = "a start fails late: the next one has the largest one too";
    CHECK(start()); fragmented = 1; nvc_pages_keep(1); stop(); late = 1; CHECK(!start()); searches = 0; room = 0;
    { const int n = refused; CHECK(taken + 1 >= full + wanted[BINDATA].pages); room = 1; CHECK(start() && !searches && refused == n); }
    nvc_pages_keep(0); CHECK(taken == full);
    fresh();

    { unsigned ms; int n;
      now = "wakes with single pages";
      CHECK(start()); fragmented = 1;
      for (i = 0; i < 5; i++) { __builtin_memset(fell, 0, sizeof(fell)); CHECK(pc_wake(NULL, &ms, &n) && n == 1 && !ms && fell_back(1) && taken == full && !aliases); }
      now = "a wake without single pages, free again after a while";
      before = full; room = wanted[BINDATA].pages - 1; refused = 0;
      CHECK(pc_wake(third, &ms, &n) && n > 2 && refused == n - 1 && taken == full);
      now = "a wake without single pages: given up";
      room = wanted[BINDATA].pages - 1; refused = 0;
      CHECK(!pc_wake(still, &ms, &n) && refused == n && n == 22 && ms > 300000 && ms < 600000); still(0);
      printf("pagescheck: no single pages: given up after %d starts in %u s, %llu of %llu pages still kept for the next wake\n", n, ms / 1000, (unsigned long long)taken, (unsigned long long)full);
      now = "the wake after that"; room = ~0ull;
      CHECK(pc_wake(still, &ms, &n) && n == 1 && taken == full);
    }
    fresh();

    now = "what is held comes back, however the sleeps end";
#define OPEN (held_taken - held_back)
    { NvU64 all;
      pc_anew(); nvc_pages_hold(1); CHECK(start()); all = taken; fragmented = 1; CHECK(all == full + 13733 && OPEN == 1);
      for (i = 0; i < 4; i++) { CHECK(pc_part('d') && !pc_part('d') && taken + 1 >= all); CHECK(pc_part('u') && taken == all && OPEN == 1); }      /* one after the other, asked twice */
      CHECK(pc_part('d')); late = 1; CHECK(pc_part('u') && !late && taken == all && OPEN == 1);                 /* the first of the wake's two tries fails */
      CHECK(pc_part('d')); late = 2; CHECK(!pc_part('u') && !pc_part('d') && pc_part('u') && taken == all);    /* the wake fails; the next sleep finds the card stopped, and its wake lights it */
      CHECK(pc_part('d')); pc_part('e'); CHECK(!taken && !OPEN); fragmented = 0; CHECK(!pc_part('u') && !pc_part('d') && !taken);      /* the driver is stopped while asleep; a wake and a sleep after that */
      fresh(); pc_anew(); nvc_pages_hold(1); CHECK(start() && OPEN == 1); CHECK(pc_part('d')); late = 2; CHECK(!pc_part('u') && taken); pc_part('e'); CHECK(!taken && !OPEN);      /* and after a failed wake */
      fresh(); pc_anew(); nvc_pages_hold(1); CHECK(start() && OPEN == 1); CHECK(pc_part('d')); late = 1; CHECK(!pc_part('l') && !taken && !OPEN);      /* lost for good */
      fresh(); pc_anew(); nvc_pages_hold(1); CHECK(start() && OPEN == 1); stop(); pc_part('e'); CHECK(!taken && !OPEN);      /* stopped while awake: fb.cpp stop() */
      fresh(); pc_anew(); }
    now = "the first start searches, and so does one after the card was lit again";
    fragmented = 1; __builtin_memset(fell, 0, sizeof(fell)); CHECK(get(&has[1], &wanted[1]) && searches == 2 && fell[1] == 1); fresh();
    CHECK(get(&has[1], &wanted[1]) && searches == 1 && !fell[1] && has[1].page_size == HUGE); fresh();
    CHECK(start()); nvc_pages_keep(1); stop(); CHECK(start()); nvc_pages_keep(0); stop(); searches = 0; CHECK(get(&has[1], &wanted[1]) && searches == 1); fresh();
    now = "a wake with memory in one piece";        /* single pages all the same: nothing is tried first */
    CHECK(start()); nvc_pages_keep(1); stop(); searches = 0; CHECK(start() && !searches && fell_back(1)); nvc_pages_keep(0); CHECK(taken == full);
    fresh();

    now = "in how many pieces";
    said[0] = 0; CHECK(start() && strstr(said, "4458 pages for the firmware in 1 pieces") && strstr(said, "13733 pages for the firmware in 1 pieces") && !strstr(said, " 130 pages"));
    fragmented = 1; nvc_pages_keep(1); stop(); said[0] = 0; CHECK(start() && strstr(said, "4458 pages for the firmware in 1 pieces") && strstr(said, "13733 pages for the firmware in 13733 pieces"));
    fresh();
    now = "single pages at the first start, when asked to";
    onepage = 1; said[0] = 0;
    CHECK(start() && fell_back(1) && !aliases && strstr(said, "4458 pages for the firmware in 1 pieces") && strstr(said, "13733 pages: nvc_onepage=1") && !strstr(said, "at a wake"));
    full = taken; nvc_pages_keep(1); stop(); said[0] = 0; CHECK(start() && strstr(said, "13733 pages: at a wake") && !strstr(said, "nvc_onepage")); nvc_pages_keep(0); CHECK(taken == full);
    onepage = 0; fresh();

    now = "where the time goes";
    fragmented = 1; said[0] = 0; nvc_times_begin();
    nvc_times_wait(clock, 5000);                                    /* before the large buffers: not the firmware's */
    clock += 200 * 1000000ull; CHECK(get(&has[1], &wanted[1]));
    clock += 90 * 1000000ull;
    for (i = 0; i < 80; i++) { const NvU64 t = clock; clock += 1000000; nvc_times_wait(t, 5000); if (i < 79) clock += 9000000; }
    for (i = 0; i < 3; i++) { nvc_times_config(0x9c); clock += 1000000; }
    clock += 50 * 1000000ull;
    for (i = 0; i < 1300; i++) { const NvU64 t = clock; nvc_times_config(0xb8); clock += i == 7 ? 21000000 : 1000000; nvc_times_wait(t, 1000000); }
    { const NvU64 t = clock; nvc_times_wait(t, 5000); }             /* after the first long wait: not the firmware's either */
    nvc_times_config(0xc4); nvc_times_end();
    CHECK(strstr(said, "start times: 3054 ms: 200 before the large buffers, 600 for their memory (2 requests), 791 until the firmware runs (80 waits, 80 ms inside them), "
                       "1319 reading config 0xb8 (1300 times), 144 other"));
    CHECK(strstr(said, "waits of 1300 ms took 1320 ms, one of them 20 ms too long"));
    said[0] = 0; nvc_times_wait(clock, 1000000); nvc_times_config(0xb8); nvc_times_end(); CHECK(!said[0]);      /* between two starts nothing is counted */
    nvc_times_begin(); clock += 7000000; nvc_times_end(); CHECK(strstr(said, "start times: 7 ms: 0 before the large buffers, 0 for their memory (0 requests), 0 until") && strstr(said, "7 other"));
    fresh();

    now = "not asked for again";
    CHECK(start()); nvc_pages_keep(1); stop(); CHECK(taken); said[0] = 0; nvc_pages_keep(0); CHECK(!taken && strstr(said, "given back: 0 pages that only this start needed, ") && !strstr(said, " 0 pages kept"));
    CHECK(start()); nvc_pages_keep(1); stop(); nvc_pages_keep(1); CHECK(start()); nvc_pages_keep(0); CHECK(taken == full); stop(); CHECK(!taken);
    now = "never the wrong one";
    { buf a, b; fresh(); CHECK(get(&a, &wanted[4])); nvc_pages_keep(1); give_back(&a); CHECK(get(&b, &(buf){ 64, NV_MEMORY_CACHED, 4096, 1, 1 }));
      CHECK(taken == 128); give_back(&b); nvc_pages_keep(0); CHECK(!taken); }
    { buf a; const buf apart = { 64, NV_MEMORY_CACHED, 4096, 0, 1 }, whole = { 64, NV_MEMORY_CACHED, 4096, 1, 1 }; fresh(); CHECK(get(&a, &apart)); nvc_pages_keep(1); give_back(&a);
      fragmented = 1; CHECK(!get(&a, &whole)); give_back(&a); fragmented = 0; CHECK(get(&a, &whole) && ((nvc_alloc *)a.priv)->chunks[0]->contig); give_back(&a); nvc_pages_keep(0); CHECK(!taken); }

    if (fails) return 1;
    printf("pagescheck: all ok\n");
    return 0;
}
