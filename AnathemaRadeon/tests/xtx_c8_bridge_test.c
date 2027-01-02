/* SPDX-License-Identifier: MIT */
/* In-memory provider. Synthetic by default. The opt-in host check
 * uses local uncompressed files and the shared SHA-256 implementation. */
#ifdef XTX_LOCAL_PINS
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../../shared/fw_file.h"
#include "../probe/host-tests/xtx_toc_replay.h"
const char anx_fw_dir[] = "";
const struct anx_fw_pin anx_fw_pins[] = {{0, 0, {0}}};
#endif
#include "../xb/xtx_c8_bridge.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

static struct xtx_c8_bridge bridge;
static int allocations, locks, fail_alloc, fail_digest, fail_lock;
static struct release_try *before_lock;
static void *release_once(void *arg);
static char directory;
static const char *const image = "amdgpu/sdma_6_0_0.bin";
#ifdef __cplusplus
static thread_local int held;
#else
static _Thread_local int held;
#endif

void *xb_spin_new(void)
{
    if (fail_lock) return NULL;
    pthread_mutex_t *m = (pthread_mutex_t *)malloc(sizeof(*m));
    assert(m && !pthread_mutex_init(m, NULL));
    ++locks;
    return m;
}
void xb_spin_free(void *m)
{
    assert(!pthread_mutex_destroy((pthread_mutex_t *)m));
    free(m);
    --locks;
}
unsigned long xb_spin_lock(void *m)
{
    /* Single-threaded interleaving before any pthread workers start. */
    if (before_lock) {
        struct release_try *pending = before_lock;
        before_lock = NULL;
        release_once(pending);
    }
    assert(!held && !pthread_mutex_lock((pthread_mutex_t *)m));
    held = 1;
    return 17;
}
void xb_spin_unlock(void *m, unsigned long irq)
{
    assert(held && irq == 17);
    held = 0;
    assert(!pthread_mutex_unlock((pthread_mutex_t *)m));
}
void *xb_alloc(size_t size, int zero)
{
    assert(!held && !zero);
    if (fail_alloc) return NULL;
    size_t *p = (size_t *)malloc(sizeof(*p) + size);
    assert(p);
    *p = size;
    __atomic_add_fetch(&allocations, 1, __ATOMIC_SEQ_CST);
    return p + 1;
}
void xb_free(void *p, size_t size)
{
    size_t *base = (size_t *)p - 1;
    assert(!held && *base == size);
    free(base);
    __atomic_sub_fetch(&allocations, 1, __ATOMIC_SEQ_CST);
}

static int ready(void *c) { (void)c; return 1; }
static uint64_t now(void *c) { (void)c; return 1; }
static void sleep_mock(void *c, uint64_t n) { (void)c; (void)n; abort(); }
static size_t indices[XTX_C8_COUNT];
static int open_mock(void *c, const char *path, int dir, void **f)
{
    (void)c;
    if (dir) { *f = &directory; return XTX_OPEN_OK; }
    assert(!strncmp(path, XTX_FILES_DIR "/", sizeof(XTX_FILES_DIR)));
    for (size_t i = 0; i < XTX_C8_COUNT; ++i)
        if (!strcmp(path + sizeof(XTX_FILES_DIR), xtx_c8_pins[i].name + 7)) {
            indices[i] = i;
            *f = &indices[i];
            return XTX_OPEN_OK;
        }
    return XTX_OPEN_MISSING;
}
static int stat_mock(void *c, void *f, struct xtx_files_stat *s)
{
    (void)c;
    memset(s, 0, sizeof(*s));
    s->kind = f == &directory ? XTX_KIND_DIR : XTX_KIND_FILE;
    s->links = 1;
    if (f != &directory) s->size = xtx_c8_pins[*(size_t *)f].size;
    return 0;
}
static void word(uint8_t *p, size_t n)
{
    for (unsigned j = 0; j < 4; ++j) p[j] = (uint8_t)(n >> (8*j));
}
static int read_mock(void *c, void *f, uint64_t off, void *dst, size_t n, size_t *got)
{
    (void)c;
    size_t i = *(size_t *)f;
    if (off) { assert(off == xtx_c8_pins[i].size); *got = 0; return 0; }
    assert(n == xtx_c8_pins[i].size && n > 128);
    uint8_t *p = (uint8_t *)dst;
    memset(p, (int)i + 1, n);
    if (!strcmp(xtx_c8_pins[i].name, image)) {
        memset(p, 0, 64);
        word(p, n); word(p+4, 64); word(p+8, 2); word(p+12, 6);
        word(p+20, n-64); word(p+24, 64); word(p+36, 64);
        word(p+48, 128); word(p+52, n-128);
    }
    *got = n;
    return 0;
}
static void close_mock(void *c, void *f, int dir) { (void)c; assert(dir == (f == &directory)); }
static void *allocate(void *c, size_t n) { (void)c; return xb_alloc(n, 0); }
static void discard(void *c, void *p, size_t n) { (void)c; xb_free(p, n); }
static int digest_double(void *c, const void *p, size_t n, uint8_t out[32])
{
    (void)c;
    size_t i = ((const uint8_t *)p)[n-1] - 1;
    assert(i < XTX_C8_COUNT && n == xtx_c8_pins[i].size);
    memcpy(out, xtx_c8_pins[i].sha256, 32);
    if (fail_digest && i == XTX_C8_COUNT - 1) out[0] ^= 1;
    return 0;
}
static void message(void *c, const char *a, const char *b) { (void)c; (void)a; (void)b; }
static const struct xtx_files_ops ops = {NULL, ready, now, sleep_mock, open_mock, stat_mock,
    read_mock, close_mock, allocate, discard, digest_double, message};

struct cancel_test { int sleeps, after, rolling_back, discarded; };
static int poll_root(void *ctx)
{
    int after = ((struct cancel_test *)ctx)->after;
    assert(after != 0); /* Cancelled before the first poll. */
    return after > 0;
}
static void *during_rollback(void *unused)
{
    (void)unused;
    assert(!xtx_c8_bridge_count(&bridge));
    assert(xtx_c8_bridge_unload(&bridge) == XTX_FILES_BUSY);
    assert(xtx_c8_bridge_load(&bridge, &ops) == XTX_FILES_BUSY);
    return NULL;
}
static void cancel_discard(void *ctx, void *p, size_t n)
{
    struct cancel_test *t = (struct cancel_test *)ctx;
    if (t->rolling_back) {
        /* This callback still owns a retained copy. No other loader may enter. */
        assert(__atomic_load_n(&bridge.files.state, __ATOMIC_SEQ_CST) == XTX_FILES_CLOSED);
        if (!t->discarded && t->after == (int)XTX_C8_COUNT) {
            pthread_t other;
            assert(!pthread_create(&other, NULL, during_rollback, NULL));
            assert(!pthread_join(other, NULL));
        }
        ++t->discarded;
    }
    discard(ctx, p, n);
}
static void poll_sleep(void *ctx, uint64_t ns)
{
    assert(ns == XTX_FILES_POLL_NS && xtx_c8_bridge_unload(&bridge) == XTX_FILES_BUSY);
    assert(++((struct cancel_test *)ctx)->sleeps == 1);
}
static int cancelled(void *ctx)
{
    struct cancel_test *t = (struct cancel_test *)ctx;
    t->rolling_back = t->sleeps || allocations == t->after;
    return t->rolling_back;
}
static void cancel_cases(void)
{
    struct xtx_files_ops trial = ops;
    struct cancel_test t = {0, -1, 0, 0};
    trial.context = &t;
    trial.root_ready = poll_root;
    trial.discard = cancel_discard;
    trial.sleep_ns = poll_sleep;
    assert(xtx_c8_bridge_load_until(&bridge, &trial, cancelled) == XTX_FILES_CANCELLED);
    assert(t.sleeps == 1 && !allocations && bridge.files.state == XTX_FILES_IDLE);
    t.sleeps = 0;
    for (t.after = 0; t.after <= (int)XTX_C8_COUNT; ++t.after) {
        t.rolling_back = t.discarded = 0;
        assert(xtx_c8_bridge_load_until(&bridge, &trial, cancelled) == XTX_FILES_CANCELLED);
        assert(t.discarded == t.after);
        assert(!allocations && !t.sleeps && bridge.files.state == XTX_FILES_IDLE);
        assert(!xtx_c8_bridge_count(&bridge));
    }
}

static void miss(const char *name)
{
    const void *p = &bridge;
    size_t n = 1;
    assert(xtx_c8_bridge_lookup(&bridge, name, &p, &n) && !p && !n);
}
struct release_try { const char *name; const void *p; size_t n; int result; };
static void *release_once(void *arg)
{
    struct release_try *a = (struct release_try *)arg;
    a->result = xtx_c8_bridge_release(&bridge, a->name, a->p, a->n);
    return NULL;
}
static void *borrow(void *unused)
{
    (void)unused;
    for (unsigned i = 0; i < 100; ++i) {
        const void *p;
        size_t n;
        assert(!xtx_c8_bridge_lookup(&bridge, image, &p, &n));
        assert(xtx_c8_sdma_layout(p, n));
        assert(xtx_c8_bridge_unload(&bridge) == XTX_FILES_BUSY);
        assert(!xtx_c8_bridge_release(&bridge, image, p, n));
    }
    return NULL;
}
#ifdef XTX_LOCAL_PINS
static uint8_t *local[XTX_C8_COUNT];
static size_t changed = XTX_C8_COUNT;

static int read_local(void *c, void *f, uint64_t off, void *dst, size_t n, size_t *got)
{
    (void)c;
    const size_t i = *(size_t *)f;
    assert(off <= xtx_c8_pins[i].size);
    size_t left = xtx_c8_pins[i].size - off;
    *got = n < left ? n : left;
    memcpy(dst, local[i] + off, *got);
    if (i == changed && !off && *got) ((uint8_t *)dst)[0] ^= 1;
    return 0;
}

static int digest_local(void *c, const void *p, size_t n, uint8_t out[32])
{
    (void)c;
    anx_fw_sha256(p, n, out);
    return 0;
}

static int read_pin(int dir, size_t i)
{
    const struct xtx_fw_pin *pin = &xtx_c8_pins[i];
    int fd = openat(dir, pin->name + sizeof("amdgpu/") - 1, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat st;
    size_t done = 0;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size == (off_t)pin->size) {
        local[i] = malloc(pin->size);
        while (local[i] && done < pin->size) {
            ssize_t n = read(fd, local[i] + done, pin->size - done);
            if (n <= 0) break;
            done += (size_t)n;
        }
    }
    close(fd);
    return done == pin->size ? 0 : -1;
}

static int check_local(const char *path)
{
    int dir = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (dir < 0) return 1;
    int rc = 1;
    struct xtx_files_ops real = ops;
    real.read = read_local;
    real.sha256 = digest_local;
    for (size_t i = 0; i < XTX_C8_COUNT; ++i) {
        if (read_pin(dir, i)) {
            fprintf(stderr, "Cannot read exact local image %s\n", xtx_c8_pins[i].name);
            goto done;
        }
    }
    assert(!xtx_c8_bridge_init(&bridge));
    if (xtx_c8_bridge_load(&bridge, &real)) {
        fprintf(stderr, "Local C8 pin set refused\n");
        assert(!xtx_c8_bridge_fini(&bridge) && !locks && !allocations);
        goto done;
    }
    unsigned sdma_checked = 0, smu_checked = 0;
    assert(xtx_c8_bridge_count(&bridge) == XTX_C8_COUNT);
    for (size_t i = 0; i < XTX_C8_COUNT; ++i) {
        const struct xtx_fw_pin *pin = &xtx_c8_pins[i];
        const void *p;
        size_t n;
        assert(!xtx_c8_bridge_lookup(&bridge, pin->name, &p, &n));
        assert(n == pin->size && p != local[i] && !memcmp(p, local[i], n));
        uint8_t hash[32];
        anx_fw_sha256(p, n, hash);
        assert(!memcmp(hash, pin->sha256, sizeof(hash)));
        if (!strcmp(pin->name, image)) {
            const uint8_t *sdma = p;
            assert(xtx_c8_sdma_layout(sdma, n));
            /* The v2.0 layout check requires the full 64-byte header.
             * Compare this pin with the C8 observation in XTX-FIRMWARE.md. */
            assert(xtx_c8_le32(sdma + 16) == 0x1b);
            assert(xtx_c8_le32(sdma + 32) == 0x3c);
            ++sdma_checked;
        }
        if (!strcmp(pin->name, "amdgpu/psp_13_0_0_sos.bin") ||
            !strcmp(pin->name, "amdgpu/smu_13_0_0.bin")) {
            struct rp_xtx_layout l;
            enum rp_xtx_kind kind = !strcmp(pin->name, "amdgpu/psp_13_0_0_sos.bin") ? RP_XTX_SOS : RP_XTX_SMU;
            assert(!rp_xtx_layout_read(kind, p, n, &l));
            if (kind == RP_XTX_SMU) {
                assert(l.version == 0x4e8700);
                ++smu_checked;
            }
            printf("%s: %u parts\n", pin->name, l.count);
        }
        assert(!xtx_c8_bridge_release(&bridge, pin->name, p, n));
    }
    assert(sdma_checked == 1 && smu_checked == 1);
    {
        const char *sos = "amdgpu/psp_13_0_0_sos.bin", *smu = "amdgpu/smu_13_0_0.bin";
        const void *a, *b;
        size_t na, nb;
        uint8_t before[2][32], after[32];
        assert(!xtx_c8_bridge_lookup(&bridge,sos,&a,&na));
        assert(!xtx_c8_bridge_lookup(&bridge,smu,&b,&nb) && a != b);
        anx_fw_sha256(a,na,before[0]); anx_fw_sha256(b,nb,before[1]);
        check_transition(a,na,b,nb);
        assert(xtx_c8_bridge_unload(&bridge) == XTX_FILES_BUSY);
        anx_fw_sha256(a,na,after); assert(!memcmp(before[0],after,32));
        assert(!xtx_c8_bridge_release(&bridge,sos,a,na));
        assert(xtx_c8_bridge_unload(&bridge) == XTX_FILES_BUSY);
        anx_fw_sha256(b,nb,after); assert(!memcmp(before[1],after,32));
        assert(!xtx_c8_bridge_release(&bridge,smu,b,nb));
        puts("Host-only C8 transition: pinned SOS and SMU, simulated TOC reply, no submission");
    }
    assert(!xtx_c8_bridge_unload(&bridge) && !allocations);
    for (changed = 0; changed < XTX_C8_COUNT; ++changed) {
        assert(xtx_c8_bridge_load(&bridge, &real) == XTX_FILES_HASH);
        assert(!xtx_c8_bridge_count(&bridge) && !allocations);
        for (size_t i = 0; i < XTX_C8_COUNT; ++i) miss(xtx_c8_pins[i].name);
    }
    assert(!xtx_c8_bridge_load(&bridge, &real));
    assert(!xtx_c8_bridge_fini(&bridge) && !locks && !allocations);
    printf("Host bridge: %d local pins, %d changed images refused, clean reload passed\n",
        (int)XTX_C8_COUNT, (int)XTX_C8_COUNT);
    rc = 0;
done:
    close(dir);
    for (size_t i = 0; i < XTX_C8_COUNT; ++i) free(local[i]);
    return rc;
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    int result = check_local(argv[1]);
    if (result) return result;
#else
int main(void)
{
#endif
    const void *p, *q, *r;
    size_t n, m;
    char name[64];
    strcpy(name, image);
    miss(image);
    assert(xtx_c8_bridge_load(&bridge, &ops) == XTX_FILES_BAD_CALL);
    const size_t limit = SIZE_MAX - sizeof(struct xtx_c8_extra);
    assert(xtx_c8_extra_bytes(limit) == SIZE_MAX);
    assert(!xtx_c8_extra_bytes(limit + 1) && !xtx_c8_extra_bytes(SIZE_MAX));
    fail_lock = 1;
    assert(xtx_c8_bridge_init(&bridge) && !bridge.lock && !locks && !allocations);
    assert(xtx_c8_bridge_load(&bridge, &ops) == XTX_FILES_BAD_CALL);
    fail_lock = 0;
    assert(!xtx_c8_bridge_init(&bridge) && xtx_c8_bridge_init(&bridge));
    /* Inject the permanent refusal into an isolated fixture, never clear it. */
    struct xtx_c8_bridge lost;
    memset(&lost, 0, sizeof lost);
    lost.lock = bridge.lock;
    lost.files.lost = 1;
    assert(xtx_c8_bridge_load(&lost, &ops) == XTX_FILES_BUSY && !allocations);
    assert(!xtx_c8_bridge_count(&bridge));
    miss(image);
    fail_digest = 1;
    assert(xtx_c8_bridge_load(&bridge, &ops) == XTX_FILES_HASH && !allocations);
    miss(image);
    fail_digest = 0;
    cancel_cases();
    assert(!xtx_c8_bridge_load(&bridge, &ops));
    assert(xtx_c8_bridge_count(&bridge) == XTX_C8_COUNT && allocations == XTX_C8_COUNT);
    miss(NULL);
    miss("amdgpu/gc_11_0_0_mes.bin");
    miss("amdgpu/dcn_3_2_0.bin");
    miss("sdma_6_0_0.bin");
    n = 1;
    assert(xtx_c8_bridge_lookup(&bridge, image, NULL, &n) && !n);
    for (size_t i = 0; i < XTX_C8_COUNT; ++i) {
        const char *key = xtx_c8_pins[i].name;
        assert(!xtx_c8_bridge_lookup(&bridge, key, &p, &n));
        assert(n == xtx_c8_pins[i].size && p == bridge.files.set.slot[i].data);
        assert(!xtx_c8_bridge_release(&bridge, key, p, n));
    }
    assert(!xtx_c8_bridge_lookup(&bridge, image, &p, &n));
    fail_alloc = 1;
    miss(image);
    fail_alloc = 0;
    assert(!xtx_c8_bridge_lookup(&bridge, image, &q, &m));
    assert(!xtx_c8_bridge_lookup(&bridge, image, &r, &m));
    assert(p != q && q != r && p != r && m == n && !memcmp(p,q,n) && !memcmp(p,r,n));
    assert(xtx_c8_bridge_fini(&bridge) == XTX_FILES_BUSY && locks == 1);
    assert(xtx_c8_bridge_release(&bridge, image, p, n-1));
    assert(xtx_c8_bridge_release(&bridge, image, &bridge, n));
    assert(xtx_c8_bridge_release(&bridge, xtx_c8_pins[0].name, q, xtx_c8_pins[0].size));
    assert(xtx_c8_bridge_release(&bridge, NULL, p, n));
    assert(xtx_c8_bridge_release(&bridge, image, NULL, n));
    assert(bridge.files.state == XTX_FILES_READY + 3);
    /* Another release wins immediately before the outer one acquires the
     * lock. A match cached before locking would consume two references. */
    struct release_try inner = {name, p, n, 99};
    before_lock = &inner;
    assert(xtx_c8_bridge_release(&bridge, name, p, n) == -1);
    assert(!before_lock && !inner.result && bridge.files.state == XTX_FILES_READY + 2);
    assert(!xtx_c8_bridge_lookup(&bridge, image, &p, &n));
    assert(bridge.files.state == XTX_FILES_READY + 3);
    pthread_t threads[4];
    struct release_try tries[2] = {{name, p, n, 0}, {name, p, n, 0}};
    for (unsigned i = 0; i < 2; ++i)
        assert(!pthread_create(&threads[i], NULL, release_once, &tries[i]));
    for (unsigned i = 0; i < 2; ++i) assert(!pthread_join(threads[i], NULL));
    assert(tries[0].result + tries[1].result == -1);
    assert(bridge.files.state == XTX_FILES_READY + 2);
    assert(xtx_c8_bridge_release(&bridge, name, p, n));
    assert(!xtx_c8_bridge_release(&bridge, image, q, n));
    assert(xtx_c8_bridge_unload(&bridge) == XTX_FILES_BUSY && xtx_c8_sdma_layout(r, n));
    assert(!xtx_c8_bridge_release(&bridge, image, r, n));
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_create(&threads[i], NULL, borrow, NULL));
    for (unsigned i = 0; i < 4; ++i) assert(!pthread_join(threads[i], NULL));
    assert(!xtx_c8_bridge_unload(&bridge) && !allocations);
    miss(image);
    assert(!xtx_c8_bridge_load(&bridge, &ops));
    assert(!xtx_c8_bridge_fini(&bridge) && !locks && !allocations);
    miss(image);
    puts("C8 bridge: synthetic intake, exact releases, overlapping loans, 400 threaded borrows and teardown passed");
    return 0;
}
