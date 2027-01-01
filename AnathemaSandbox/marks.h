/* AnathemaSandbox: what a program made or was given stays its own after a restart (spec/24 C and D.1; what the marks look
 * like and how they behave was tried on genuine 27.3). Only where the questions are on (ansb_ask=2): else nothing here
 * reads or writes a byte.
 *
 * Two parts. The MARK is the file's extended attribute com.apple.macl: entries of 18 bytes, two flag bytes and a random
 * number of 16. Entry 00 C1 is who made the file, 08 00 (and 08 40) somebody it was given to; a picked folder has one mark
 * for all in it. The TABLE /private/var/db/Sandbox/translation says which program a number means: the same identity the
 * questions go by. The layout of the table is our own.
 *
 * It must never lock anybody out or hold anything up. Without the table, or with a number nobody knows, a mark means
 * nothing: the program is asked about as if there were none. Nobody waits longer than ANX_MK_WAIT_S for the disk, and then
 * goes on without a mark. The disk is touched by a thread of the kernel, never by the program that waits: the program could
 * not open the table, and its own sandbox would be asked.
 *
 * The folder of the table is closed to every program, root too (TIGHTENS): who writes there could say who he is. */

extern int mac_vnop_setxattr(struct vnode *vp, const char *name, char *buf, size_t len);
extern int mac_vnop_getxattr(struct vnode *vp, const char *name, char *buf, size_t len, size_t *attrlen);
extern vfs_context_t vfs_context_kernel(void);
extern int vnode_size(struct vnode *vp, off_t *size, vfs_context_t ctx);
extern int vnode_setsize(struct vnode *vp, off_t size, int ioflag, vfs_context_t ctx);
extern boolean_t vfs_nativexattrs(mount_t mp);
extern kern_return_t kernel_thread_start(void (*fn)(void *, int), void *arg, thread_t *t);
extern void thread_deallocate(thread_t t);
extern kern_return_t thread_terminate(thread_t t);

#define ANX_MK_NAME "com.apple.macl"
#define ANX_MK_ENT 18
#define ANX_MK_PLACES 4         /* as 27.3 writes them */
#define ANX_MK_MAX 32           /* entries read; a longer mark is none */
#define ANX_MK_WAIT_S 2
#define ANX_MK_PAUSE_S 60       /* after the disk said no: how long it isn't tried again */
#define ANX_MK_IDS 4096         /* programs; full: no new ones, so that nobody can push the others out */
#define ANX_MK_REC 64
#define ANX_MK_TABLE "/private/var/db/Sandbox/translation"
#define ANX_MK_BAD "/private/var/db/Sandbox/translation.damaged"

enum { ANX_MK_NEW, ANX_MK_SAVED };
struct anx_mk_id { uint8_t uuid[16], id[ANX_ASK_PID], state; };
/* one record of the file, the first one is its head (all but magic and sum zero) */
struct anx_mk_rec { uint32_t magic, format; uint8_t uuid[16], id[ANX_ASK_PID], zero[9]; uint64_t sum; };
_Static_assert(sizeof(struct anx_mk_rec) == ANX_MK_REC, "a record's size");
#define ANX_MK_HEAD 0x31544d41u  /* "AMT1" */
#define ANX_MK_ITEM 0x69544d41u  /* "AMTi" */

/* under anx_Al: the table as we know it. loaded: 0 not yet, 1 known */
static struct anx_mk_id *anx_mk_ids;
static uint32_t anx_mk_n;
static int anx_mk_loaded, anx_mk_busy; /* busy: the thread runs */
static uint64_t anx_mk_pause;
static int anx_mk_left = 50; /* lines in the log */

/* ---- the file; only the thread comes here ---- */
static uint64_t anx_mk_sum(const struct anx_mk_rec *r) { return anx_ask_hash(r, offsetof(struct anx_mk_rec, sum), 0xcbf29ce484222325ull); }
static int anx_mk_ok(const struct anx_mk_rec *r, uint32_t magic) { return r->magic == magic && r->format == 1 && r->sum == anx_mk_sum(r); }
static struct anx_mk_rec anx_mk_record(const struct anx_mk_id *i) {
    struct anx_mk_rec r = { .magic = i ? ANX_MK_ITEM : ANX_MK_HEAD, .format = 1 };
    if (i) __builtin_memcpy(r.uuid, i->uuid, 16), __builtin_memcpy(r.id, i->id, ANX_ASK_PID);
    r.sum = anx_mk_sum(&r);
    return r;
}
static int anx_mk_io(enum uio_rw rw, struct vnode *vp, void *b, uint32_t n, off_t at) {
    int left = 0;
    int e = vn_rdwr(rw, vp, (caddr_t)b, (int)n, at, UIO_SYSSPACE, IO_NODELOCKED | (rw == UIO_WRITE ? IO_SYNC : 0), vfs_context_ucred(vfs_context_kernel()), &left, current_proc());
    return e ? e : left ? EIO : 0;
}
static int anx_mk_open(const char *path, int how, struct vnode **vp) {
    int e = vnode_open(path, FREAD | FWRITE | O_CREAT | O_NOFOLLOW | O_NONBLOCK | how, 0600, 0, vp, vfs_context_kernel());
    if (e) return e;
    if (vnode_vtype(*vp) == VREG && vfs_nativexattrs(vnode_mount(*vp))) return 0;
    vnode_close(*vp, 0, vfs_context_kernel());
    *vp = 0;
    return EFTYPE;
}
/* the whole file into ids (room for ANX_MK_IDS). *n: how many. EBADMSG: damaged, and set aside already */
static int anx_mk_read(struct vnode *vp, struct anx_mk_id *ids, uint32_t *n) {
    const uint32_t cap = (ANX_MK_IDS + 1) * ANX_MK_REC;
    off_t size = 0;
    *n = 0;
    int e = vnode_size(vp, &size, vfs_context_kernel());
    if (e || size <= 0) return e;
    const uint32_t len = size > cap ? cap : (uint32_t)size, recs = len / ANX_MK_REC;
    struct anx_mk_rec *r = IOMallocData_external(len);
    if (!r) return ENOMEM;
    if ((e = anx_mk_io(UIO_READ, vp, r, len, 0))) goto out;
    int bad = size > cap || !recs || !anx_mk_ok(r, ANX_MK_HEAD);
    for (uint32_t i = 1; i < recs && !bad; i++) {
        if (anx_mk_ok(&r[i], ANX_MK_ITEM)) {
            __builtin_memcpy(ids[*n].uuid, r[i].uuid, 16), __builtin_memcpy(ids[*n].id, r[i].id, ANX_ASK_PID);
            ids[(*n)++].state = ANX_MK_SAVED;
        } else if (i != recs - 1) bad = 1; /* the last one: the power went away while it was written, it was never used */
    }
    if (!bad) goto out;
    *n = 0;
    struct vnode *b;
    if ((e = anx_mk_open(ANX_MK_BAD, O_TRUNC, &b))) goto out; /* nowhere to keep it: it stays as it is, and isn't used */
    e = anx_mk_io(UIO_WRITE, b, r, len, 0);
    vnode_close(b, FWASWRITTEN, vfs_context_kernel());
    if (!e) e = EBADMSG;
out:
    IOFreeData(r, len);
    return e;
}
/* the thread: loads the table if it isn't known, then writes what is new. It ends when there is nothing to do */
static void anx_mk_thread(void *arg, int wait) {
    struct vnode *vp = 0;
    int e = anx_mk_open(ANX_MK_TABLE, 0, &vp), damaged = 0;
    lck_mtx_lock(anx_Al);
    int loaded = anx_mk_loaded;
    lck_mtx_unlock(anx_Al);
    if (!e && !loaded) {
        uint32_t n = 0;
        struct anx_mk_id *ids = IOMallocZeroData_external(ANX_MK_IDS * sizeof *ids);
        e = ids ? anx_mk_read(vp, ids, &n) : ENOMEM;
        if (e == EBADMSG) damaged = 1, e = vnode_setsize(vp, 0, 0, vfs_context_kernel());
        if (e && ids) IOFreeData(ids, ANX_MK_IDS * sizeof *ids);
        lck_mtx_lock(anx_Al);
        if (!e) anx_mk_ids = ids, anx_mk_n = n, anx_mk_loaded = loaded = 1, anx_mk_pause = 0, wakeup(&anx_mk_ids);
        lck_mtx_unlock(anx_Al);
    }
    while (!e) {
        struct anx_mk_id i;
        uint32_t at = 0;
        lck_mtx_lock(anx_Al);
        while (at < anx_mk_n && anx_mk_ids[at].state != ANX_MK_NEW) at++;
        const int more = at < anx_mk_n;
        if (more) i = anx_mk_ids[at];
        else anx_mk_busy = 0; /* under the lock that new ones come in with */
        lck_mtx_unlock(anx_Al);
        if (!more) break;
        off_t size = 0;
        struct anx_mk_rec r = anx_mk_record(0);
        if ((e = vnode_size(vp, &size, vfs_context_kernel()))) break;
        /* shorter than what we know (new, or cut behind our back): all of it again. Longer: a record whose writing wasn't finished, written over now */
        if (size < (off_t)(at + 1) * ANX_MK_REC) {
            e = anx_mk_io(UIO_WRITE, vp, &r, sizeof r, 0);
            for (uint32_t k = 0; k < at && !e; k++) {
                lck_mtx_lock(anx_Al);
                r = anx_mk_record(&anx_mk_ids[k]);
                lck_mtx_unlock(anx_Al);
                e = anx_mk_io(UIO_WRITE, vp, &r, sizeof r, (off_t)(k + 1) * ANX_MK_REC);
            }
        }
        r = anx_mk_record(&i);
        if (!e) e = anx_mk_io(UIO_WRITE, vp, &r, sizeof r, (off_t)(at + 1) * ANX_MK_REC);
        if (e) break;
        lck_mtx_lock(anx_Al);
        anx_mk_ids[at].state = ANX_MK_SAVED, anx_mk_pause = 0;
        wakeup(&anx_mk_ids);
        lck_mtx_unlock(anx_Al);
    }
    if (vp) vnode_close(vp, FWASWRITTEN, vfs_context_kernel());
    if (e) {
        lck_mtx_lock(anx_Al);
        anx_mk_busy = 0, anx_mk_pause = anx_now() + ANX_MK_PAUSE_S;
        wakeup(&anx_mk_ids);
        lck_mtx_unlock(anx_Al);
    }
    if ((e || damaged) && anx_left(&anx_mk_left))
        printf(e ? "AnathemaSandbox: MARKS: %s can't be used (%d): what programs make or are given is remembered until the restart only; tried again after a minute\n"
                 : "AnathemaSandbox: MARKS: %s was damaged: set aside as translation.damaged, a new one begun; older marks on files mean nothing now\n", ANX_MK_TABLE, e);
    thread_terminate(current_thread());
}
/* anx_Al held, and let go on the way: lets the thread run and waits for it, while `want` (an index, -1: the table itself) isn't there */
static int anx_mk_there(int want) { return anx_mk_loaded && (want < 0 || anx_mk_ids[want].state == ANX_MK_SAVED); }
static int anx_mk_wait(int want) {
    const uint64_t until = anx_now_ms() + ANX_MK_WAIT_S * 1000;
    while (!anx_mk_there(want)) {
        if (anx_now() < anx_mk_pause) return 0; /* also while the thread hangs: one waits, not everybody in turn */
        if (!anx_mk_busy) {
            thread_t t = 0;
            anx_mk_busy = 1;
            lck_mtx_unlock(anx_Al);
            const int e = kernel_thread_start(anx_mk_thread, 0, &t);
            if (!e) thread_deallocate(t);
            lck_mtx_lock(anx_Al);
            if (e) return anx_mk_busy = 0, anx_mk_pause = anx_now() + ANX_MK_PAUSE_S, 0;
            continue;
        }
        if (anx_now_ms() >= until) return anx_mk_pause = anx_now() + ANX_MK_PAUSE_S, 0;
        struct timespec ts = { 1, 0 };
        const int s = msleep(&anx_mk_ids, anx_Al, 0x100 /* PCATCH */ | 32 /* PWAIT */, "anx_marks", &ts);
        if (s == EINTR || s == -1 /* ERESTART */) return anx_mk_there(want);
    }
    return 1;
}
/* the number of a program, a new one if it has none yet; 0: it gets none. Only who Quarantine knows: the other identity
 * (one process) means somebody else after the restart */
static int anx_mk_number(const struct anx_ask_who *w, uint8_t *uuid) {
    static const uint8_t none[ANX_ASK_PID];
    if (w->kind != 1 || !__builtin_memcmp(w->id, none, ANX_ASK_PID)) return 0;
    lck_mtx_lock(anx_Al);
    int r = anx_mk_wait(-1);
    if (r) {
        uint32_t i = 0;
        while (i < anx_mk_n && __builtin_memcmp(anx_mk_ids[i].id, w->id, ANX_ASK_PID)) i++;
        if (i == anx_mk_n && i < ANX_MK_IDS) {
            read_random(anx_mk_ids[i].uuid, 16);
            __builtin_memcpy(anx_mk_ids[i].id, w->id, ANX_ASK_PID);
            anx_mk_ids[i].state = ANX_MK_NEW, anx_mk_n++;
        }
        /* the table first, then the mark: a number on a file is always one the table has */
        r = i < ANX_MK_IDS && anx_mk_wait((int)i);
        if (r) __builtin_memcpy(uuid, anx_mk_ids[i].uuid, 16);
    }
    lck_mtx_unlock(anx_Al);
    return r;
}

/* ---- the marks ---- */
/* Programs may write marks by hand, as on a Mac, but the maker's entry stays what it was, and a mark that is deleted comes
 * back. The two hooks around such a call are in the same thread: the first one keeps the mark here for the second. `own`:
 * we write ourselves, the second hook lets it be. All under anx_Al */
#define ANX_MK_HOLDS 32
static struct anx_mk_hold { thread_t t; struct vnode *vp; uint32_t n; uint8_t own, b[ANX_MK_MAX * ANX_MK_ENT]; } anx_mk_holds[ANX_MK_HOLDS];
static struct anx_mk_hold *anx_mk_held(thread_t t) { /* this thread's, or (0) a free one; else the next one in turn that isn't writing */
    static uint32_t turn;
    for (int i = 0; i < ANX_MK_HOLDS; i++) if (anx_mk_holds[i].t == t) return &anx_mk_holds[i];
    for (int i = 0; !t && i < ANX_MK_HOLDS; i++) if (!anx_mk_holds[++turn % ANX_MK_HOLDS].own) return &anx_mk_holds[turn % ANX_MK_HOLDS];
    return 0;
}
static int anx_mk_isfile(struct vnode *vp) {
    const int t = vnode_vtype(vp);
    /* a disk without attributes would get a second file "._NAME" for each */
    return (t == VREG || t == VDIR) && vnode_mount(vp) && vfs_nativexattrs(vnode_mount(vp));
}
/* the mark of a file, n entries; 0: none; -1: there is one, but not one we can read */
static int anx_mk_get(struct vnode *vp, uint8_t *b) {
    size_t n = 0;
    if (!anx_mk_isfile(vp)) return 0;
    const int e = mac_vnop_getxattr(vp, ANX_MK_NAME, (char *)b, ANX_MK_MAX * ANX_MK_ENT, &n);
    if (e) return e == ERANGE || e == E2BIG || e == EIO ? -1 : 0;
    return n > ANX_MK_MAX * ANX_MK_ENT || n % ANX_MK_ENT ? -1 : (int)(n / ANX_MK_ENT);
}
static int anx_mk_put(struct vnode *vp, uint8_t *b, int n) {
    lck_mtx_lock(anx_Al);
    struct anx_mk_hold *h = anx_mk_held(current_thread());
    if (!h) h = anx_mk_held(0);
    if (h) h->t = current_thread(), h->vp = vp, h->own = 1;
    lck_mtx_unlock(anx_Al);
    if (!h) return EAGAIN;
    const int e = mac_vnop_setxattr(vp, ANX_MK_NAME, (char *)b, (size_t)n * ANX_MK_ENT);
    lck_mtx_lock(anx_Al);
    h->t = 0, h->own = 0;
    lck_mtx_unlock(anx_Al);
    return e;
}
static int anx_mk_is_maker(const uint8_t *e) { return e[0] == 0 && e[1] == 0xc1; }
static int anx_mk_is_given(const uint8_t *e) { return e[0] == 8 && (e[1] == 0 || e[1] == 0x40); }
static int anx_mk_empty(const uint8_t *e) { for (int i = 0; i < ANX_MK_ENT; i++) if (e[i]) return 0; return 1; }

/* vp is w's from now on: it made it (given 0), or it was given it */
static void anx_mk_write(struct vnode *vp, const struct anx_ask_who *w, int given) {
    uint8_t b[ANX_MK_MAX * ANX_MK_ENT] = { 0 }, e[ANX_MK_ENT] = { given ? 8 : 0, given ? 0 : 0xc1 };
    if (!anx_mk_isfile(vp) || (vfs_flags(vnode_mount(vp)) & 1 /* MNT_RDONLY */) || !anx_mk_number(w, e + 2)) return;
    int n = anx_mk_get(vp, b), at = given; /* the first place is the maker's */
    if (n < 0) __builtin_memset(b, 0, sizeof b), n = 0;
    for (int i = 0; i < n; i++) { /* has it already; a new file with a maker is a clone, which keeps its marks (27.3) */
        const uint8_t *o = b + i * ANX_MK_ENT;
        if (given ? anx_mk_is_given(o) && !__builtin_memcmp(o + 2, e + 2, 16) : anx_mk_is_maker(o)) return;
    }
    if (n < ANX_MK_PLACES) n = ANX_MK_PLACES;
    while (at < n && !anx_mk_empty(b + at * ANX_MK_ENT)) at++;
    if (at == n) { /* full: the oldest goes, but never who made it. STOPGAP: which one goes on a Mac was not seen */
        int out = anx_mk_is_maker(b) || anx_mk_empty(b) ? 1 : 0;
        for (at = n - 1; out < at; out++) __builtin_memcpy(b + out * ANX_MK_ENT, b + (out + 1) * ANX_MK_ENT, ANX_MK_ENT);
    }
    __builtin_memcpy(b + at * ANX_MK_ENT, e, ANX_MK_ENT);
    const int r = anx_mk_put(vp, b, n);
    if (!r) anx_ask_inc(marked);
    else if (anx_left(&anx_mk_left)) printf("AnathemaSandbox: MARKS: a file could not be marked (%d)\n", r);
}
static int anx_mk_look(struct vnode *vp, const struct anx_ask_who *w, int inside) {
    uint8_t b[ANX_MK_MAX * ANX_MK_ENT];
    int n = anx_mk_get(vp, b), r = n < 0 ? ANX_MK_LOST : ANX_MK_NO;
    if (n <= 0) return r;
    lck_mtx_lock(anx_Al);
    const int known = anx_mk_wait(-1);
    for (int i = 0; i < n && r != ANX_MK_MINE; i++) {
        const uint8_t *e = b + i * ANX_MK_ENT;
        /* what somebody else puts into a folder isn't the folder's maker's */
        if (!anx_mk_is_given(e) && (inside || !anx_mk_is_maker(e))) continue;
        uint32_t k = 0;
        while (known && k < anx_mk_n && (anx_mk_ids[k].state != ANX_MK_SAVED || __builtin_memcmp(anx_mk_ids[k].uuid, e + 2, 16))) k++;
        if (!known || k == anx_mk_n) r = ANX_MK_LOST;
        else if (w->kind == 1 && !__builtin_memcmp(anx_mk_ids[k].id, w->id, ANX_ASK_PID)) r = ANX_MK_MINE;
    }
    lck_mtx_unlock(anx_Al);
    return r;
}
/* vp at path (in a place): its own mark, then those of the folders around it, up to the place itself */
static int anx_mk_check(struct vnode *vp, const char *path, const struct anx_ask_who *w) {
    int up = -3, r = anx_mk_look(vp, w, 0), lost = r == ANX_MK_LOST;
    for (; *path; path++) up += *path == '/';
    struct vnode *d = vp;
    for (; up > 0 && r != ANX_MK_MINE; up--) {
        struct vnode *u = vnode_getparent(d);
        if (d != vp) vnode_put(d);
        if (!(d = u)) break;
        r = anx_mk_look(d, w, 1);
        lost |= r == ANX_MK_LOST;
    }
    if (d && d != vp) vnode_put(d);
    return r == ANX_MK_MINE ? r : lost ? ANX_MK_LOST : ANX_MK_NO;
}

/* a program changes or deletes a mark: before, and after */
static void anx_mk_before(struct vnode *vp, const char *name) {
    uint8_t b[ANX_MK_MAX * ANX_MK_ENT];
    if (anx_ask_mode != ANX_ASK_ON || !name || !anx_streq0(name, ANX_MK_NAME) || !anx_Al || !vp) return;
    const int n = anx_mk_get(vp, b);
    lck_mtx_lock(anx_Al);
    struct anx_mk_hold *h = anx_mk_held(current_thread());
    if (!h) h = anx_mk_held(0);
    if (h && !h->own) {
        h->t = current_thread(), h->vp = vp, h->n = n > 0 ? (uint32_t)n : 0;
        __builtin_memcpy(h->b, b, h->n * ANX_MK_ENT);
    }
    lck_mtx_unlock(anx_Al);
}
static void anx_mk_after(struct vnode *vp, const char *name, int deleted) {
    uint8_t old[ANX_MK_MAX * ANX_MK_ENT], b[ANX_MK_MAX * ANX_MK_ENT];
    if (anx_ask_mode != ANX_ASK_ON || !name || !anx_streq0(name, ANX_MK_NAME) || !anx_Al || !vp) return;
    int n = 0, own = 0;
    lck_mtx_lock(anx_Al);
    struct anx_mk_hold *h = anx_mk_held(current_thread());
    if (h && h->own) own = 1;
    else if (h) {
        if (h->vp == vp) n = (int)h->n, __builtin_memcpy(old, h->b, h->n * ANX_MK_ENT);
        h->t = 0;
    }
    lck_mtx_unlock(anx_Al);
    if (own) return;
    if (deleted) {
        if (n) anx_mk_put(vp, old, n);
        return;
    }
    const uint8_t *maker = 0;
    for (int i = 0; i < n && !maker; i++) if (anx_mk_is_maker(old + i * ANX_MK_ENT)) maker = old + i * ANX_MK_ENT;
    int m = anx_mk_get(vp, b), changed = 0;
    for (int i = 0; i < m; i++) {
        uint8_t *e = b + i * ANX_MK_ENT;
        if (!anx_mk_is_maker(e) || (maker && !__builtin_memcmp(e, maker, ANX_MK_ENT))) continue;
        if (maker) __builtin_memcpy(e, maker, ANX_MK_ENT);
        else __builtin_memset(e, 0, ANX_MK_ENT);
        changed = 1;
    }
    if (changed) anx_mk_put(vp, b, m);
}

/* The table's folder. path: without the data volume's prefix */
static int anx_mk_closed(const char *path, const char *who) {
    if (path[0] != '/' || !anx_ask_word(path + 1, "private/var/db/sandbox")) return 0;
    anx_ask_inc(closed);
    anx_say(printf, "AnathemaSandbox: MARKS: %s refused, %s is closed\n", who, path);
    return EPERM;
}
/* something new in folder dvp: a file, a link, a copy, what is moved there */
static int anx_mk_new_in(struct vnode *dvp) {
    if (anx_ask_mode != ANX_ASK_ON || !dvp || proc_pid(current_proc()) <= 1) return 0;
    const uint64_t vol = vnode_mount(dvp) ? vfs_flags(vnode_mount(dvp)) : 0;
    if ((vol & (MNT_ROOTFS | 1)) == (MNT_ROOTFS | 1)) return 0;
    char path[ANX_PATH_MAX], who[ANX_WHO];
    int n = anx_path_of(dvp, path, 0, 0);
    if (n < 7) return 0;
    path[anx_path_strip_data(path, (uint32_t)n)] = 0;
    proc_selfname(who, sizeof who);
    return anx_mk_closed(path, who);
}
/* p consumed an extension for file, a path as the issuer wrote it; want: the same one folded, as remembered (ask.h) */
static void anx_mk_handed(const char *file, const char *want, const struct anx_ask_who *w) {
    struct vnode *vp = 0;
    char path[ANX_PATH_MAX];
    if (vnode_lookup(file, VNODE_LOOKUP_NOFOLLOW, &vp, vfs_context_current())) return;
    int n = anx_path_of(vp, path, 0, 0);
    if (n > 0) {
        n = (int)anx_path_strip_data(path, (uint32_t)n), path[n] = 0;
        for (int i = 0; i < n; i++) if (path[i] >= 'A' && path[i] <= 'Z') path[i] = (char)(path[i] + 32);
        if (anx_streq0(path, want)) anx_mk_write(vp, w, 1); /* no link on the way to something else */
    }
    vnode_put(vp);
}
