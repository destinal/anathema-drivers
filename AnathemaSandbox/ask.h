/* AnathemaSandbox: asking before a program reads the user's Documents, Desktop and Downloads (sec-cleanroom spec/24; what
 * is asked and what isn't was tried on genuine 27.3 with a small test app).
 *
 * As on a Mac: the kext asks the daemon sandboxd (host special port 14, a one-way message), sandboxd asks tccd, tccd shows
 * the question, keeps the answer and shows it in System Settings. sandboxd's verdict comes back through Sandbox call 33,
 * which wakes the program that waits; call 41 says "the question is still on the screen", call 40 "answers have changed".
 *
 * THIS TIGHTENS A CHECK. Boot argument ansb_ask: 0 off, 1 report (says who would be asked, asks and refuses nobody), 2 on.
 * The argument alone is enough: it is read before the first program runs, so every program's right to have the user asked is recorded
 * (resp.h). With the sysctl, the programs already running have none recorded and are refused unasked until they start again.
 * It must never keep a PC from starting or a user from logging in:
 *  - nothing is asked before the first program of a user (uid 500 and up) reaches such a folder;
 *  - the programs the answer depends on are never asked (anx_ask_deps), nor are launchd and the kernel;
 *  - no answer means EPERM, which isn't remembered: a program could else get in by holding the answer up, or by stopping
 *    its user's tccd. Counted (sysctl security.mac.sandbox.ask): unproven= before sandboxd's first answer since the start,
 *    lost= after it. The first answer may take 60 s, as sandboxd and tccd are only being started then. When it still hasn't
 *    come, every program without a right of its own is refused, with a line in the log; ansb_ask=1 lets them in.
 *    The Finder and other holders of a right of their own (holds.h) never wait: their signature is looked at first;
 *  - the wait holds no lock of ours and ends with any signal, so a waiting program can be killed. */

typedef void *anx_ask_port;
extern int host_get_special_port(void *host, int node, int which, anx_ask_port *port);
extern void *host_priv_self(void);
extern int mach_msg_send_from_kernel_proper(void *msg, uint32_t size);
extern int vm_map_copyin(void *map, uint64_t addr, uint64_t len, int src_destroy, void **copy);
extern void vm_map_copy_discard(void *copy);
extern void *kernel_map;
extern int task_info(task_t task, uint32_t flavor, void *out, uint32_t *count);
extern int msleep(void *chan, lck_mtx_t *mtx, int pri, const char *wmesg, struct timespec *ts);
extern void wakeup(void *chan);

enum { ANX_ASK_OFF, ANX_ASK_REPORT, ANX_ASK_ON };
enum { ANX_ASK_ALLOW = 2, ANX_ASK_DENY = 1, ANX_ASK_WOULD = 3 }; /* a remembered answer; WOULD: nobody has decided yet */
#define ANX_ASK_PORT 14             /* sandboxd's host special port */
#define ANX_ASK_MSG 0x13392f78      /* its message "approve this", tried: any other number is refused or ends sandboxd */
#define ANX_ASK_R_WOULD 0x60        /* verdict: a question would be needed */
#define ANX_ASK_R_PENDING (-35)     /* no verdict yet; sandboxd may not say this one */
#define ANX_ASK_FIRST_S 60          /* seconds without a sign from sandboxd: before its first answer */
#define ANX_ASK_AGAIN_S 5           /* ... before it, when those 60 went by once: not every program waits so long in turn */
#define ANX_ASK_WAIT_S 30           /* ... and after it (call 41 starts them again) */
#define ANX_ASK_PAUSE_FIRST_S 60    /* after an answer that didn't come: how long it isn't tried again */
#define ANX_ASK_PAUSE_S 10
#define ANX_ASK_CACHE 512
#define ANX_ASK_GRANTS 1024
#define ANX_ASK_PID 23              /* Quarantine's persistent identifier of a program */

static int anx_ask_mode = ANX_ASK_REPORT;
static struct { uint32_t looked, asked, sent, allowed, denied, unproven, lost, interrupted, would, granted, waiting, quiet, marked, markok, marklost, closed; } anx_ask_st;
#define anx_ask_inc(f) __atomic_fetch_add(&anx_ask_st.f, 1, __ATOMIC_RELAXED)

/* ---- which place ---- */
static const struct { const char *dir, *service; } anx_ask_places[] = {
    { "documents", "kTCCServiceSystemPolicyDocumentsFolder" },
    { "desktop", "kTCCServiceSystemPolicyDesktopFolder" },
    { "downloads", "kTCCServiceSystemPolicyDownloadsFolder" },
    { 0, "kTCCServiceSystemPolicyAllFiles" }, /* Full Disk Access: no place, the right to all of them */
};
#define ANX_ASK_ALL (int)(sizeof anx_ask_places / sizeof anx_ask_places[0] - 1)
/* 1 when s begins with the (lower case) word w and goes on with '/' or ends */
static uint32_t anx_ask_word(const char *s, const char *w) {
    uint32_t i = 0;
    for (; w[i]; i++) {
        char c = s[i] >= 'A' && s[i] <= 'Z' ? (char)(s[i] + 32) : s[i];
        if (c != w[i]) return 0;
    }
    return s[i] == '/' || !s[i] ? i : 0;
}
/* the place of an absolute path (vn_getpath's, data volume prefix removed), -1: none. Homes are /Users/NAME, not Shared */
static int anx_ask_place(const char *p) {
    if (p[0] != '/' || !anx_ask_word(p + 1, "users") || !p[6]) return -1;
    p += 7;
    if (!*p || *p == '/' || anx_ask_word(p, "shared")) return -1;
    while (*p && *p != '/') p++;
    if (!*p) return -1;
    p++;
    for (int i = 0; i < ANX_ASK_ALL; i++) if (anx_ask_word(p, anx_ask_places[i].dir)) return i;
    return -1;
}

/* p, which lies in a place, is the place itself: /Users/NAME/WORD */
static int anx_ask_is_place(const char *p) {
    int slashes = 0;
    while (*p) slashes += *p++ == '/';
    return slashes == 3;
}

/* ---- who asks: the program that answers for this process, as tccd sees it ---- */
/* The key of an answer: the responsible program's persistent identifier and the user. A program of the system may hold
 * rights of its own (com.apple.private.tcc.allow), so its answers count for itself only, not for the Terminal it runs in,
 * nor the other way round: `self` is a hash of its signing identifier then. */
struct anx_ask_who { uint8_t id[ANX_ASK_PID]; uint8_t kind; uint32_t uid; uint64_t self; };
static uint64_t anx_ask_hash(const void *d, size_t n, uint64_t h) {
    const uint8_t *b = d;
    while (n--) h = (h ^ *b++) * 0x100000001b3ull;
    return h;
}
static void anx_ask_whois(struct proc *p, struct anx_ask_who *w) {
    void *id = 0;
    const uint8_t *b = 0;
    __builtin_memset(w, 0, sizeof *w);
    w->uid = anx_uid(p);
    if (anx_resp[ANX_RESP_GET_ATTRIBUTION_FOR_PROC] && anx_resp[ANX_RESP_GET_PERSISTENT_IDENTIFIER] &&
        !((int (*)(struct proc *, int, void **))anx_resp[ANX_RESP_GET_ATTRIBUTION_FOR_PROC])(p, 0, &id) && id) {
        b = ((const uint8_t *(*)(void *, int))anx_resp[ANX_RESP_GET_PERSISTENT_IDENTIFIER])(id, 0);
        if (b) __builtin_memcpy(w->id, b, ANX_ASK_PID), w->kind = 1;
        if (anx_resp[ANX_RESP_RELEASE]) ((void (*)(void *))anx_resp[ANX_RESP_RELEASE])(id);
    }
    const uint64_t u = proc_uniqueid(p);
    if (!w->kind) __builtin_memcpy(w->id, &u, sizeof u), w->kind = 2; /* nobody known: this process alone */
    if (csproc_get_platform_binary(p)) {
        const char *s = cs_identity_get(p);
        w->self = s ? anx_ask_hash(s, strlen(s), 0xcbf29ce484222325ull) | 1 : u << 1 | 1;
    }
}
/* who is never asked (spec/24 D.2): launchd, the 22 programs of the system an answer may depend on, which could wait for
 * themselves, and holders of an Apple entitlement. No exception for root; other programs of the system are asked about,
 * and tccd knows their rights */
static int anx_ask_deps(struct proc *p) {
    static const char *const names[] = {
        "com.apple.UserNotificationCenter", "com.apple.appinstalld", "com.apple.automountd", "com.apple.cfprefsd", "com.apple.coreservicesd",
        "com.apple.diagnosticd", "com.apple.dirhelper", "com.apple.distnoted", "com.apple.fileproviderd", "com.apple.logd", "com.apple.lsd",
        "com.apple.notifyd", "com.apple.ocspd", "com.apple.pluginkit.pkd", "com.apple.sandboxd", "com.apple.secd", "com.apple.securityd",
        "com.apple.syspolicyd", "com.apple.tccd", "com.apple.trustd", "com.apple.uncd", "com.apple.xpc.proxy",
    };
    if (proc_pid(p) <= 1 || proc_isinitproc(p)) return 1;
    if (!csproc_get_platform_binary(p)) return 0;
    const char *s = cs_identity_get(p);
    for (unsigned i = 0; s && i < sizeof names / sizeof names[0]; i++) if (anx_streq0(s, names[i])) return 1;
    return IOTaskHasEntitlement(proc_task(p), "com.apple.private.security.storage-exempt") ||
           IOTaskHasEntitlement(proc_task(p), "com.apple.private.security.storage-exempt.heritable");
}

/* ---- remembered answers, files somebody may have without being asked, questions on their way: all under anx_Al ---- */
static lck_mtx_t *anx_Al;
struct anx_ask_ans { struct anx_ask_who w; uint8_t place, v, quiet; }; /* quiet: a "denied" without a question */
static struct anx_ask_ans anx_ask_cache[ANX_ASK_CACHE];
static uint32_t anx_ask_gen; /* call 40 came: a question sent before it is answered, but the answer isn't kept */
struct anx_ask_grant { uint64_t who, path; int tree; /* a folder the user picked: with what is in it */ };
static struct anx_ask_grant anx_ask_grants[ANX_ASK_GRANTS];
static uint32_t anx_ask_gnext;
struct anx_ask_wait {
    struct anx_ask_wait *next;
    struct anx_ask_who w;
    uint32_t id, refs, gen;
    int32_t result;
    uint64_t seen; /* seconds: sent, or sandboxd's last sign */
    uint8_t place, ask, unsent, shown; /* shown: sandboxd said "the question is still on the screen" */
};
static struct anx_ask_wait *anx_ask_waits;
static uint32_t anx_ask_id;
static int anx_ask_proven, anx_ask_missed; /* sandboxd has answered since the start; its first answer once didn't come in time */
static uint64_t anx_ask_pause; /* until this second nothing is sent */
static uint64_t anx_ask_patience(void) { return anx_ask_proven ? ANX_ASK_WAIT_S : anx_ask_missed ? ANX_ASK_AGAIN_S : ANX_ASK_FIRST_S; }

static int anx_ask_same(const struct anx_ask_who *a, const struct anx_ask_who *b) {
    return a->uid == b->uid && a->self == b->self && a->kind == b->kind && !__builtin_memcmp(a->id, b->id, ANX_ASK_PID);
}
static uint64_t anx_ask_whash(const struct anx_ask_who *w) {
    uint64_t h = anx_ask_hash(w->id, ANX_ASK_PID, 0xcbf29ce484222325ull);
    h = anx_ask_hash(&w->uid, sizeof w->uid, h);
    return anx_ask_hash(&w->self, sizeof w->self, h);
}
#define ANX_ASK_WAYS 8
static struct anx_ask_ans *anx_ask_slot(const struct anx_ask_who *w, int place, int add) {
    const uint32_t at = (uint32_t)((anx_ask_whash(w) + (uint64_t)place * 0x9e3779b97f4a7c15ull) >> 7) & (ANX_ASK_CACHE - 1) & ~(uint32_t)(ANX_ASK_WAYS - 1);
    static uint32_t evict;
    struct anx_ask_ans *a = &anx_ask_cache[at];
    for (int i = 0; i < ANX_ASK_WAYS; i++) if (a[i].v && a[i].place == place && anx_ask_same(&a[i].w, w)) return &a[i];
    if (!add) return 0;
    for (int i = 0; i < ANX_ASK_WAYS; i++) if (!a[i].v) return &a[i];
    return &a[evict++ % ANX_ASK_WAYS];
}
static void anx_ask_keep(const struct anx_ask_who *w, int place, int v, int quiet) {
    struct anx_ask_ans *a = anx_ask_slot(w, place, 1);
    a->w = *w, a->place = (uint8_t)place, a->v = (uint8_t)v, a->quiet = (uint8_t)quiet;
}

/* Who was refused though no question was on the screen: by name, place and reason, with a count (sysctl
 * security.mac.sandbox.ask_refused; quiet= counts them all). A user sees nothing of such a refusal, so it must be found
 * here. An earlier "Don't Allow" and a switch in System Settings that is off look the same to us: tccd knows, we don't. */
enum { ANX_ASK_BY_TCC, ANX_ASK_BY_NOBODY, ANX_ASK_BY_SANDBOX, ANX_ASK_BY_SILENCE };
static const char *const anx_ask_by[] = { "tccd says no", "a question is needed, and nobody can be asked", "its own sandbox says no", "sandboxd gave no answer" };
#define ANX_ASK_REFS 64
static struct anx_ask_ref { char who[ANX_WHO]; uint8_t place, by, folder; uint32_t n, ms; } anx_ask_refs[ANX_ASK_REFS];
/* anx_Al held. folder: the place itself, not something in it. ms: how long the first one waited for its answer. 1: a new entry */
static int anx_ask_quiet(const char *who, int place, int by, int folder, uint32_t ms) {
    anx_ask_inc(quiet);
    for (int i = 0; i < ANX_ASK_REFS; i++) {
        struct anx_ask_ref *f = &anx_ask_refs[i];
        if (f->n && (f->place != place || f->by != by || f->folder != folder || strncmp(f->who, who, sizeof f->who))) continue;
        if (f->n++) return 0;
        anx_strlcpy(f->who, who, sizeof f->who);
        f->place = (uint8_t)place, f->by = (uint8_t)by, f->folder = (uint8_t)folder, f->ms = ms;
        return 1;
    }
    return 0; /* full: only counted */
}
/* A file belongs to the program that answers for whoever made it: what `touch` made in the Terminal, `cat` may read there. */
static uint64_t anx_ask_owner(const struct anx_ask_who *w) {
    struct anx_ask_who o = *w;
    o.self = 0, o.uid = 0; /* the program, not the user: a Mac's mark is the same for root in ada's Terminal */
    return anx_ask_whash(&o);
}
/* path (folded): the program may have this file without being asked: it made it, or the user picked it (a folder it made
 * itself counts alone: what somebody else puts there isn't its own). Kept until the restart, the oldest of 1024 goes first. */
static void anx_ask_grant(const struct anx_ask_who *w, const char *path, uint32_t n, int tree) {
    const struct anx_ask_grant g = { anx_ask_owner(w), anx_ask_hash(path, n, 0xcbf29ce484222325ull), tree };
    lck_mtx_lock(anx_Al);
    int have = 0;
    for (int i = 0; i < ANX_ASK_GRANTS && !have; i++) if (anx_ask_grants[i].path == g.path && anx_ask_grants[i].who == g.who) have = 1, anx_ask_grants[i].tree |= tree;
    if (!have) anx_ask_grants[anx_ask_gnext++ % ANX_ASK_GRANTS] = g;
    lck_mtx_unlock(anx_Al);
}
static int anx_ask_granted(const struct anx_ask_who *w, const char *path, uint32_t n) { /* anx_Al held */
    if (!anx_ask_gnext) return 0;
    const uint64_t who = anx_ask_owner(w);
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i <= n; i++) {
        if (i && (i == n || path[i] == '/'))
            for (int k = 0; k < ANX_ASK_GRANTS; k++) 
                if (anx_ask_grants[k].path == h && anx_ask_grants[k].who == who && (i == n || anx_ask_grants[k].tree)) return 1;
        if (i < n) h = anx_ask_hash(path + i, 1, h);
    }
    return 0;
}

/* ---- the message (spec/24 A.1; the 32 bytes at 0x3c are the subject's audit token, tried) ---- */
#define ANX_ASK_HEAD 0x68
static int anx_ask_send(struct proc *p, uint32_t id, const char *service, int ask) {
    uint8_t m[ANX_ASK_HEAD + 64 + 8] = { 0 };
    uint32_t tok[8] = { 0 }, n = 8, l = (uint32_t)strlen(service) + 1, L = (l + 3) & ~3u;
    if (L > 64 || task_info(proc_task(p), 15 /* TASK_AUDIT_TOKEN */, tok, &n)) return EINVAL;
    anx_ask_port port = 0;
    void *copy = 0;
    if (host_get_special_port(host_priv_self(), -1, ANX_ASK_PORT, &port) || !port) return ESRCH;
    /* what the question is about, as tagged items (spec/24 E.1): only sandboxd's own log reads them. 8 zero bytes end the
     * list; a list without that end is dropped without a word, and nobody answers (tried) */
    static const uint8_t ctx[16];
    const int e = vm_map_copyin(kernel_map, (uint64_t)(uintptr_t)ctx, sizeof ctx, 0, &copy);
    if (e) {
        extern void ipc_port_release_send(anx_ask_port);
        ipc_port_release_send(port);
        return ENOMEM;
    }
#define ANX_PUT(at, v) do { __typeof__(v) v_ = (v); __builtin_memcpy(m + (at), &v_, sizeof v_); } while (0)
    ANX_PUT(0x00, (uint32_t)0x80000011); /* complex, the send right moves with the message */
    ANX_PUT(0x04, ANX_ASK_HEAD + L + 8);
    ANX_PUT(0x08, port);
    ANX_PUT(0x1c, (uint32_t)ANX_ASK_MSG);
    ANX_PUT(0x20, (uint32_t)1);
    ANX_PUT(0x24, copy);
    ANX_PUT(0x2c, (uint32_t)0x01000100); /* out of line, virtual copy */
    ANX_PUT(0x30, (uint32_t)sizeof ctx);
    ANX_PUT(0x34, (uint64_t)0x0000000100000000ull); /* NDR: little endian integers */
    __builtin_memcpy(m + 0x3c, tok, sizeof tok);
    ANX_PUT(0x5c, id);
    ANX_PUT(0x64, l);
    __builtin_memcpy(m + 0x68, service, l);
    ANX_PUT(0x68 + L, (uint32_t)(ask ? 1 : 0)); /* 0: only look */
    ANX_PUT(0x6c + L, (uint32_t)sizeof ctx);
#undef ANX_PUT
    return mach_msg_send_from_kernel_proper(m, ANX_ASK_HEAD + L + 8) ? EIO : 0; /* a refused message is destroyed with what it carries */
}

/* the entry of a question, anx_Al held */
static void anx_ask_unref(struct anx_ask_wait *q) {
    if (--q->refs) return;
    for (struct anx_ask_wait **l = &anx_ask_waits; *l; l = &(*l)->next) if (*l == q) { *l = q->next; break; }
    IOFree(q, sizeof *q);
}

/* Asks sandboxd (ask 0: only whether it is decided) and waits. ANX_ASK_ALLOW/DENY/WOULD, 0 with *e: no answer */
struct anx_ask_how { int e, quiet; uint32_t ms; }; /* errno when there is no answer; refused without a question; how long it took */
static int anx_ask_solicit(struct proc *p, const char *who, const struct anx_ask_who *w, int place, int ask, struct anx_ask_how *h) {
    struct anx_ask_wait *q, *n = IOMallocZero_external(sizeof *n);
    int r = 0, sent = 0, *const e = &h->e;
    const uint64_t from = anx_now_ms();
    *e = EPERM, h->quiet = 1, h->ms = 0;
    if (!n) return *e = ENOMEM, 0;
    lck_mtx_lock(anx_Al);
    if (anx_now() < anx_ask_pause) {
        const int proven = anx_ask_proven;
        lck_mtx_unlock(anx_Al);
        IOFree(n, sizeof *n);
        return proven ? anx_ask_inc(lost) : anx_ask_inc(unproven), 0;
    }
    /* the same question on its way already (another thread or process of the program): one question, one answer */
    for (q = anx_ask_waits; q; q = q->next)
        if (q->result == ANX_ASK_R_PENDING && q->place == place && q->ask == ask && anx_ask_same(&q->w, w)) break;
    if (q) {
        q->refs++;
        IOFree(n, sizeof *n);
    } else {
        q = n;
        if (!++anx_ask_id) ++anx_ask_id;
        q->id = anx_ask_id, q->refs = 1, q->gen = anx_ask_gen, q->result = ANX_ASK_R_PENDING, q->seen = anx_now();
        q->w = *w, q->place = (uint8_t)place, q->ask = (uint8_t)ask;
        q->next = anx_ask_waits, anx_ask_waits = q;
        q->unsent = 1;
    }
    anx_ask_inc(waiting);
    while (q->result == ANX_ASK_R_PENDING) {
        if (q->unsent) {
            q->unsent = 0; /* our reference keeps q while it is sent without the lock */
            lck_mtx_unlock(anx_Al);
            sent = anx_ask_send(p, q->id, anx_ask_places[place].service, ask);
            anx_ask_inc(sent);
            lck_mtx_lock(anx_Al);
            if (q->result != ANX_ASK_R_PENDING) break;
            if (sent && anx_ask_proven) { q->result = -1, wakeup(q); break; }
            q->unsent = sent != 0; /* early in the start sandboxd's port isn't there yet: again in a second */
        }
        struct timespec ts = { 1, 0 };
        int s = msleep(q, anx_Al, 0x100 /* PCATCH */ | 32 /* PWAIT */, "anx_ask_the_user", &ts);
        if (q->result != ANX_ASK_R_PENDING) break;
        if (s == EINTR || s == -1 /* ERESTART */) {
            anx_ask_inc(interrupted);
            *e = EINTR;
            r = -1;
            break;
        }
        if (anx_now() - q->seen >= anx_ask_patience()) q->result = -1, wakeup(q);
    }
    __atomic_fetch_sub(&anx_ask_st.waiting, 1, __ATOMIC_RELAXED);
    const int32_t res = q->result;
    const int proven = anx_ask_proven, fresh = q->gen == anx_ask_gen;
    h->quiet = !q->shown, h->ms = (uint32_t)(anx_now_ms() - from);
    if (r < 0) r = 0;
    else if (!res) r = ANX_ASK_ALLOW;
    else if (res == 1) r = ANX_ASK_DENY;
    else if (res == ANX_ASK_R_WOULD) r = ANX_ASK_WOULD;
    else {
        if (res != -1) *e = res > 0 && res < 107 ? res : EPERM; /* sandboxd's own error: refused, not remembered */
        else if (!proven) anx_ask_inc(unproven), anx_ask_missed = 1;
        else anx_ask_inc(lost);
        if (res == -1) anx_ask_pause = anx_now() + (proven ? ANX_ASK_PAUSE_S : ANX_ASK_PAUSE_FIRST_S);
    }
    if (r && fresh) anx_ask_keep(w, place, r, h->quiet);
    anx_ask_unref(q);
    lck_mtx_unlock(anx_Al);
    if (!r && *e != EINTR) {
        static int left = 200;
        if (anx_left(&left))
            printf("AnathemaSandbox: ASK FAILED: the permission service (sandboxd) gave no answer for %s(%d), %s (send %d, verdict %d): refused, not remembered%s\n",
                   who, proc_pid(p), anx_ask_places[place].service, sent, res,
                   proven ? "" : ". It has not answered since the start: until it does, no program without a right of its own can read "
                                 "Documents, Desktop and Downloads. ansb_ask=1 in xargs.txt lets them in");
    }
    return r;
}

static int anx_ask_holds(struct proc *p, const char *service); /* holds.h */
/* marks.h: what outlasts a restart */
enum { ANX_MK_NO, ANX_MK_MINE, ANX_MK_LOST }; /* LOST: marked, but by a number nobody knows, or not readable */
static int anx_mk_check(struct vnode *vp, const char *path, const struct anx_ask_who *w);
static void anx_mk_write(struct vnode *vp, const struct anx_ask_who *w, int given);
static void anx_mk_handed(const char *file, const char *want, const struct anx_ask_who *w);
static int anx_mk_closed(const char *path, const char *who);
static int anx_ask_login; /* a user's program was here */
/* Refused by "Don't Allow", and a mark that might have said otherwise can't be read any more: for whoever looks for the reason */
static void anx_ask_lost_mark(const char *who, int place) {
    anx_ask_inc(marklost);
    anx_say(printf, "AnathemaSandbox: MARKS: %s refused, %s: the file is marked, but the mark's number isn't known or can't be read\n", who, anx_ask_places[place].service);
}
/* Whether w may have the place, as far as it is remembered, its own rights or sandboxd says: Full Disk Access first (only looked at, there is
 * no question for it: the Finder has it by its entitlement, an app or ssh by System Settings), then the place itself */
static int anx_ask_verdict(struct proc *p, const char *who, const struct anx_ask_who *w, int place, int ask, struct anx_ask_how *h) {
    lck_mtx_lock(anx_Al);
    const struct anx_ask_ans *a = anx_ask_slot(w, place, 0), *f = anx_ask_slot(w, ANX_ASK_ALL, 0);
    int v = a ? a->v : 0, all = f ? f->v : 0;
    *h = (struct anx_ask_how){ 0, a && a->quiet, 0 };
    lck_mtx_unlock(anx_Al);
    if (v == ANX_ASK_ALLOW || v == ANX_ASK_DENY || (v && !ask)) return v;
    for (int i = all ? 1 : 0; i < 2; i++) { /* w->self: the answer counts for this program alone, not for what it was run by */
        const int at = i ? place : ANX_ASK_ALL;
        if (!w->self || !anx_ask_holds(p, anx_ask_places[at].service)) continue;
        lck_mtx_lock(anx_Al);
        anx_ask_keep(w, at, ANX_ASK_ALLOW, 0);
        lck_mtx_unlock(anx_Al);
        return ANX_ASK_ALLOW;
    }
    if (!all && !(all = anx_ask_solicit(p, who, w, ANX_ASK_ALL, 0, h))) return 0;
    return all == ANX_ASK_ALLOW ? all : anx_ask_solicit(p, who, w, place, ask, h);
}

/* The question, after the program's own sandbox has allowed the access: ask 0 only looks (access(2)), 1 may ask the user.
 * vp is the file; its errno.
 * refused: what the program's own profile says though it is only reported so far (anx_file). A Mac refuses there without a
 * question, and so do we, in these places only: a program could else put itself in a sandbox to be let in unasked. Where
 * the evaluator isn't sure (-1) the user is asked. A file the user picked or the program made is its own before that. */
static int anx_ask_file(struct vnode *vp, int ask, int refused) {
    if (__builtin_expect(anx_ask_mode == ANX_ASK_OFF || !vp || !anx_Al, 1)) return 0;
    /* most opens are of the system's own files: its sealed volume holds nobody's folders, and needs no path lookup */
    const uint64_t vol = vnode_mount(vp) ? vfs_flags(vnode_mount(vp)) : 0;
    if ((vol & (MNT_ROOTFS | 1 /* MNT_RDONLY */)) == (MNT_ROOTFS | 1)) return 0;
    struct proc *p = current_proc();
    if (proc_pid(p) <= 1) return 0;
    char path[ANX_PATH_MAX], who[ANX_WHO];
    int n = anx_path_of(vp, path, 0, 0);
    if (n < 7) return 0;
    n = (int)anx_path_strip_data(path, (uint32_t)n);
    path[n] = 0;
    const int place = anx_ask_place(path);
    if (place < 0) {
        if (anx_ask_mode != ANX_ASK_ON) return 0;
        proc_selfname(who, sizeof who);
        return anx_mk_closed(path, who);
    }
    anx_ask_inc(looked);
    struct anx_ask_who w;
    if (anx_ask_deps(p)) return 0;
    anx_ask_whois(p, &w);
    if (w.uid >= 500) anx_ask_login = 1;
    if (!anx_ask_login) return 0;
    proc_selfname(who, sizeof who);
    lck_mtx_lock(anx_Al);
    struct anx_ask_ans *a = anx_ask_slot(&w, place, 0);
    int v = a ? a->v : 0, own = 0, mark = ANX_MK_NO;
    const int quiet = a && a->quiet, folder = anx_ask_is_place(path);
    if (!v && (a = anx_ask_slot(&w, ANX_ASK_ALL, 0)) && a->v == ANX_ASK_ALLOW) v = ANX_ASK_ALLOW;
    if (v != ANX_ASK_ALLOW || refused > 0) {
        for (int i = 0; i < n; i++) if (path[i] >= 'A' && path[i] <= 'Z') path[i] = (char)(path[i] + 32);
        if (anx_ask_granted(&w, path, (uint32_t)n)) v = ANX_ASK_ALLOW, own = 1, anx_ask_inc(granted);
        else if (anx_ask_mode == ANX_ASK_ON) {
            lck_mtx_unlock(anx_Al); /* the disk */
            mark = anx_mk_check(vp, path, &w);
            lck_mtx_lock(anx_Al);
            if (mark == ANX_MK_MINE) v = ANX_ASK_ALLOW, own = 1, anx_ask_inc(markok);
        }
    }
    if (anx_ask_mode == ANX_ASK_REPORT && !v) anx_ask_keep(&w, place, ANX_ASK_WOULD, 0);
    if (anx_ask_mode == ANX_ASK_ON && !own) {
        if (refused > 0) anx_ask_quiet(who, place, ANX_ASK_BY_SANDBOX, folder, 0);
        else if (v == ANX_ASK_DENY && quiet) anx_ask_quiet(who, place, ANX_ASK_BY_TCC, folder, 0);
    }
    lck_mtx_unlock(anx_Al);
    if (v == ANX_ASK_ALLOW && (own || refused <= 0)) return 0;
    if (anx_ask_mode == ANX_ASK_REPORT) {
        if (!v) {
            anx_ask_inc(would);
            anx_say(printf, "AnathemaSandbox: would ask about %s(%d), %s\n", who, proc_pid(p), anx_ask_places[place].service);
        }
        return 0;
    }
    if (v == ANX_ASK_DENY || refused > 0) {
        if (v == ANX_ASK_DENY && mark == ANX_MK_LOST) anx_ask_lost_mark(who, place);
        if (refused > 0) anx_say(printf, "AnathemaSandbox: %s(%d) refused, %s: its own sandbox says no\n", who, proc_pid(p), anx_ask_places[place].service);
        return anx_ask_inc(denied), refused > 0 ? refused : EPERM;
    }
    if (v == ANX_ASK_WOULD && !ask) return 0;
    struct anx_ask_how h;
    anx_ask_inc(asked);
    v = anx_ask_verdict(p, who, &w, place, ask, &h);
    if (!v) {
        if (h.e == EPERM) {
            lck_mtx_lock(anx_Al);
            const int first = anx_ask_quiet(who, place, ANX_ASK_BY_SILENCE, folder, h.ms);
            lck_mtx_unlock(anx_Al);
            if (first) printf("AnathemaSandbox: %s(%d) refused, %s: %s\n", who, proc_pid(p), anx_ask_places[place].service, anx_ask_by[ANX_ASK_BY_SILENCE]);
        }
        return h.e;
    }
    /* "a question would be needed" to a question that may be shown: there was nobody to show it to */
    if (v == ANX_ASK_ALLOW || (v == ANX_ASK_WOULD && !ask)) return anx_ask_inc(allowed), 0;
    anx_ask_inc(denied);
    if (v == ANX_ASK_DENY && mark == ANX_MK_LOST) anx_ask_lost_mark(who, place);
    int fresh = 1;
    const int by = v == ANX_ASK_DENY ? ANX_ASK_BY_TCC : ANX_ASK_BY_NOBODY;
    if (h.quiet) {
        lck_mtx_lock(anx_Al);
        fresh = anx_ask_quiet(who, place, by, folder, h.ms);
        lck_mtx_unlock(anx_Al);
    }
    if (fresh) printf("AnathemaSandbox: %s(%d) refused, %s%s: %s\n", who, proc_pid(p), anx_ask_places[place].service,
                      folder ? " (the folder itself)" : "", h.quiet ? anx_ask_by[by] : "the user said no");
    return EPERM;
}

/* process p (*w) may have the file at path (n bytes, changed here) without being asked, when it lies in one of the places.
 * 1: and it is to be marked for after the restart */
static int anx_ask_give(struct proc *p, char *path, uint32_t n, int tree, struct anx_ask_who *w) {
    n = anx_path_strip_data(path, n);
    path[n] = 0;
    if (anx_ask_place(path) < 0 || anx_ask_deps(p)) return 0;
    anx_ask_whois(p, w);
    for (uint32_t i = 0; i < n; i++) if (path[i] >= 'A' && path[i] <= 'Z') path[i] = (char)(path[i] + 32);
    anx_ask_grant(w, path, n, tree);
    if (w->uid >= 500) anx_ask_login = 1;
    return anx_ask_mode == ANX_ASK_ON && anx_ask_login; /* nothing waits for the disk before a user is there */
}
/* a file the program made itself is its own */
static void anx_ask_made(struct vnode *vp) {
    if (anx_ask_mode == ANX_ASK_OFF || !vp || !anx_Al) return;
    char path[ANX_PATH_MAX];
    int n = anx_path_of(vp, path, 0, 0);
    struct anx_ask_who w;
    if (n >= 7 && anx_ask_give(current_proc(), path, (uint32_t)n, 0, &w)) anx_mk_write(vp, &w, 0);
}

/* A file extension hands a file on: the open panel's and drag and drop's to the app the user picked the file for, the
 * Finder's to the app a document is opened with. Whoever consumes it is not asked about that file, but only when the
 * issuer could give what it has: the mark of the user's intent (only holders of an entitlement get it), or an answer
 * "allowed" of its own. A program could else make itself an extension and never be asked. The token is signed (ext.h). */
#define ANX_XT_VOUCHED 0x100000 /* ours, no flag of Apple's */
static uint32_t anx_ask_vouch(struct proc *p, const char *file, int intent) {
    char path[ANX_PATH_MAX];
    if (anx_ask_mode == ANX_ASK_OFF || !anx_Al || !file) return 0;
    uint32_t n = (uint32_t)anx_strlcpy(path, file, sizeof path);
    if (strlen(file) != n) return 0; /* cut */
    path[anx_path_strip_data(path, n)] = 0;
    const int place = anx_ask_place(path);
    if (place < 0) return 0;
    if (intent || anx_ask_mode == ANX_ASK_REPORT) return ANX_XT_VOUCHED;
    struct anx_ask_who w;
    struct anx_ask_how h;
    char who[ANX_WHO];
    anx_ask_whois(p, &w);
    proc_selfname(who, sizeof who);
    return anx_ask_verdict(p, who, &w, place, 0, &h) == ANX_ASK_ALLOW ? ANX_XT_VOUCHED : 0;
}
static void anx_ask_token(struct proc *p, const struct anx_token *k) {
    char path[ANX_PATH_MAX], file[ANX_PATH_MAX];
    struct anx_ask_who w;
    if (anx_ask_mode == ANX_ASK_OFF || !anx_Al || k->type != ANX_EXT_FILE || !(k->flags & ANX_XT_VOUCHED) || k->dl >= sizeof path) return;
    for (uint32_t i = 0; i < k->dl; i++) path[i] = file[i] = k->data[i];
    path[k->dl] = file[k->dl] = 0;
    if (anx_ask_give(p, path, k->dl, 1, &w)) anx_mk_handed(file, path, &w);
}

/* ---- sandboxd's calls ---- */
static int anx_ask_call(struct proc *p, int call, user_addr_t arg) {
    /* only sandboxd: the entitlement, and a program of the system besides */
    if (!csproc_get_platform_binary(p) || !IOTaskHasEntitlement(proc_task(p), "com.apple.private.security.sandbox-user-authority")) return EPERM;
    if (call == 40) {
        lck_mtx_lock(anx_Al);
        __builtin_memset(anx_ask_cache, 0, sizeof anx_ask_cache);
        anx_ask_gen++;
        lck_mtx_unlock(anx_Al);
        return 0;
    }
    int32_t a[4] = { 0 };
    int e = copyin(arg, a, call == 33 ? 16 : 8);
    if (e) return e;
    if (a[1]) return 84; /* EOVERFLOW */
    if (call == 33 && a[2] == ANX_ASK_R_PENDING) return EINVAL;
    lck_mtx_lock(anx_Al);
    struct anx_ask_wait *q = anx_ask_waits;
    while (q && q->id != (uint32_t)a[0]) q = q->next;
    if (q && call == 41) q->seen = anx_now(), q->shown = 1;
    else if (q && q->result == ANX_ASK_R_PENDING) {
        q->result = a[2] == -1 ? EPERM : a[2]; /* -1 is our own "no answer" */
        wakeup(q);
    }
    /* it answers, be it too late for the one who asked */
    if (call == 33 && (!a[2] || a[2] == 1 || a[2] == ANX_ASK_R_WOULD)) {
        if (!anx_ask_proven) for (struct anx_ask_wait *o = anx_ask_waits; o; o = o->next) o->seen = anx_now(); /* and comes to the others now */
        anx_ask_proven = 1, anx_ask_pause = 0;
    }
    lck_mtx_unlock(anx_Al);
    return !q && call == 33 ? ESRCH : 0;
}
