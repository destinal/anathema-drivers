/* host test for sandbox.c itself, on a small fake kernel (fake/): processes, files, code signatures, an allocator that
 * stops the test when something is freed with another size than it was made with (kfree panics there), locks that notice
 * a second lock or a missing one, and copyin/copyout on host pointers. AddressSanitizer sees every use after a free. */
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* sandbox.c declares the kernel's own of these */
#define printf fk_printf
#define proc_name fk_proc_name
#include "../sandbox.c"
#undef printf
#include "../unimpl.c"

/* ---- memory ---- */
static struct { void *p; size_t n; } mem[8192];
static int nmem, locked, fail_at = -1; /* fail_at: this many more allocations work, then none does */
static void *fk_alloc(size_t n) {
    if (fail_at == 0) return 0;
    if (fail_at > 0) fail_at--;
    void *p = calloc(1, n);
    assert(p && nmem < 8192);
    mem[nmem].p = p, mem[nmem++].n = n;
    return p;
}
static void fk_free(void *p, size_t n, const char *how) {
    if (!p) return;
    for (int i = nmem; i--;)
        if (mem[i].p == p) {
            if (mem[i].n != n) fprintf(stderr, "PANIC: %s: %zu bytes allocated, %zu freed\n", how, mem[i].n, n), abort();
            mem[i] = mem[--nmem];
            free(p);
            return;
        }
    fprintf(stderr, "PANIC: %s of an address nobody allocated\n", how), abort();
}
void *IOMallocZero_external(vm_size_t n) { return fk_alloc(n); }
void *IOMallocZeroData_external(vm_size_t n) { return fk_alloc(n); }
void *IOMallocData_external(vm_size_t n) { return fk_alloc(n); }
void IOFree(void *p, vm_size_t n) { fk_free(p, n, "IOFree"); }
void IOFreeData(void *p, vm_size_t n) { fk_free(p, n, "IOFreeData"); }
void kfree_data_external(void *p, vm_size_t n) { fk_free(p, n, "kfree_data"); }

/* ---- processes and their signatures ---- */
struct cs_blob { const char *xml; size_t len; int err; const char *der; size_t dlen; int derr; };
struct vnode { char path[256]; int type, refs, getattrs, nameless /* loaded by its number: its folder is not in memory */; struct cs_blob *csb;
    uint8_t *data; size_t size; int opens; /* what is in it */ uint8_t mark[2000]; int nmark; /* com.apple.macl, its bytes */ struct fmount *on; };
struct proc { const char *csid; /* its signing identifier, when it is not the name */ int pid, ppid, pgrp, ver, uid, ruid1, svuid1 /* + 1; 0: as uid */, refs, platform, tc; const char *ident; uint64_t uniq; char name[33]; const char *ents[8]; /* held as true, or "key=string" */ struct vnode *exe; };
static struct proc P[600];
static int nproc_;
static struct proc *cur;
struct fcred { int uid, ruid, svuid; };
static struct proc *mkproc(const char *name, int uid) {
    struct proc *p = &P[nproc_];
    *p = (struct proc){ .pid = 100 + nproc_, .ver = 1000 + nproc_, .uid = uid, .uniq = 5000 + (uint64_t)nproc_, .platform = 1 };
    nproc_++;
    strncpy(p->name, name, 32);
    return p;
}
static struct proc *execs_; /* it execs just before somebody looks it up for the second time */
static int finds_;
struct proc *proc_find(int pid) {
    for (int i = 0; i < nproc_; i++)
        if (P[i].pid == pid) {
            if (&P[i] == execs_ && ++finds_ == 2) P[i].ver++;
            return P[i].refs++, &P[i];
        }
    return 0;
}
int proc_rele(struct proc *p) { assert(p->refs > 0); return p->refs--, 0; }
int proc_pid(struct proc *p) { return p->pid; }
int proc_selfpid(void) { return cur->pid; }
void proc_selfname(char *b, int n) { snprintf(b, (size_t)n, "%s", cur->name); }
char *proc_best_name(struct proc *p) { return p->name; }
void fk_proc_name(int pid, char *b, int n) { struct proc *p = proc_find(pid); snprintf(b, n > 17 ? 17 : (size_t)n, "%s", p ? p->name : ""); if (p) proc_rele(p); }
uint64_t proc_uniqueid(struct proc *p) { return p->uniq; }
int proc_pidversion(struct proc *p) { return p->ver; }
static struct proc *exits_; /* a process that ends while the call runs */
int proc_exiting(struct proc *p) { return p == exits_; }
static int killed;
int proc_issignal(int pid, sigset_t m) { return killed; }
struct proc *current_proc(void) { return cur; }
int proc_suser(struct proc *p) { return p->uid ? EPERM : 0; }
uint32_t proc_platform(struct proc *p) { return (uint32_t)p->platform; }
static struct proc *setuid_; /* it execs a setuid-root program just before somebody reads its user; setuid_ver: what that does to the pid version */
static int setuid_ver, creds_;
kauth_cred_t kauth_cred_proc_ref(struct proc *p) { if (p == setuid_) creds_++, p->uid = 0, p->ver += setuid_ver, setuid_ = 0; struct fcred *c = malloc(sizeof *c); c->uid = p->uid, c->ruid = p->ruid1 ? p->ruid1 - 1 : p->uid, c->svuid = p->svuid1 ? p->svuid1 - 1 : p->uid; return c; }
void kauth_cred_unref(kauth_cred_t *c) { free(*c); *c = 0; }
uid_t kauth_cred_getuid(kauth_cred_t c) { return (uid_t)c->uid; }
uid_t kauth_cred_getruid(kauth_cred_t c) { return (uid_t)c->ruid; }
uid_t kauth_cred_getsvuid(kauth_cred_t c) { return (uid_t)c->svuid; }
pid_t proc_pgrpid(struct proc *p) { return p->pgrp ? p->pgrp : p->pid; }
task_t proc_task(struct proc *p) { return (task_t)p; }
static int ent_calls;
boolean_t IOTaskHasEntitlement(task_t t, const char *e) {
    ent_calls++;
    for (int i = 0; i < 8 && ((struct proc *)t)->ents[i]; i++) if (!strcmp(((struct proc *)t)->ents[i], e)) return 1;
    return 0;
}
char *IOTaskGetEntitlement(task_t t, const char *e) {
    size_t l = strlen(e);
    ent_calls++;
    for (int i = 0; i < 8 && ((struct proc *)t)->ents[i]; i++) {
        const char *s = ((struct proc *)t)->ents[i];
        if (!strncmp(s, e, l) && s[l] == '=') { char *v = fk_alloc(strlen(s + l + 1) + 1); if (v) strcpy(v, s + l + 1); return v; }
    }
    return 0;
}
uint32_t cs_entitlement_flags(struct proc *p) { return 0; }
int cs_restricted(struct proc *p) { return 0; }
int proc_ppid(struct proc *p) { return p->ppid; }
int proc_isinitproc(struct proc *p) { return p->pid == 1; }
static struct proc *platform_;
/* tc: 1 platform code by the trust list, 2 by Apple's certificate (CS_ENTITLEMENTS_VALIDATED) */
int csproc_get_platform_binary(struct proc *p) { return p == platform_ || p->tc || p->platform == 2; }
struct cs_blob *csproc_get_blob(struct proc *p) { static struct cs_blob b[3]; return p->tc ? &b[p->tc] : 0; }
unsigned int csblob_get_flags(struct cs_blob *b) { return b == csproc_get_blob(&(struct proc){ .tc = 2 }) ? 0x24004300 : 0x24000300; }
boolean_t proc_is_translated(struct proc *p) { return 0; }
bool proc_is_rsr(struct proc *p) { return 0; }
const char *cs_identity_get(struct proc *p) { return p->platform == 2 ? p->csid ? p->csid : p->name : p->ident; } /* platform 2: a program of the system, its name its identifier */
static struct proc *swaps_; /* it execs another program just before somebody asks which one it runs */
static struct vnode *swaps_to;
struct vnode *proc_getexecutablevnode(struct proc *p) { if (p == swaps_) p->exe = swaps_to, p->ver++, swaps_ = 0; if (p->exe) p->exe->refs++; return p->exe; }
off_t proc_getexecutableoffset(struct proc *p) { return 0; }
int csr_check(uint32_t m) { return EPERM; }
bool developer_mode_state(void) { return 0; }
bool research_mode_state(void) { return 0; }
bool extended_research_mode_state(void) { return 0; }
int restricted_execution_mode_state(void) { return 0; }
struct fileglob { struct vnode *vp; };
struct vnode *fg_get_vnode(struct fileglob *fg) { return fg->vp; }
struct cs_blob *csvnode_get_blob(struct vnode *vp, off_t o) { return vp->csb; }
unsigned int csblob_get_size(struct cs_blob *b) { return (unsigned int)b->len + 100; }
int csblob_get_entitlements(struct cs_blob *b, void **s, size_t *n) {
    *s = 0, *n = 0;
    if (b->err) return b->err;
    if (b->xml) *s = (void *)(uintptr_t)b->xml, *n = b->len;
    return 0;
}

int csblob_get_der_entitlements(struct cs_blob *b, const void **s, size_t *n) {
    *s = 0, *n = 0;
    if (b->derr) return b->derr;
    *s = b->der, *n = b->dlen;
    return 0;
}

/* ---- files: a list of what exists ---- */
static struct vnode V[300];
static int nv;
static struct vnode *mkfile(const char *path, int type) { assert(nv < 300); struct vnode *v = &V[nv++]; strcpy(v->path, path); v->type = type; return v; }
static struct vnode *vfind(const char *p, size_t n) {
    for (int i = 0; i < nv; i++) if (strlen(V[i].path) == n && !memcmp(V[i].path, p, n)) return &V[i];
    return 0;
}
vfs_context_t vfs_context_current(void) { return 0; }
int vnode_lookup(const char *path, int fl, struct vnode **vpp, vfs_context_t ctx) {
    size_t n = strlen(path), k;
    if (!n || path[0] != '/') return ENOENT;
    int dir = n > 1 && path[n - 1] == '/';
    while (n > 1 && path[n - 1] == '/') n--;
    for (k = n; k > 1 && path[k - 1] != '/'; k--) ;
    if (n > 1) { /* every parent must be there and a directory */
        struct vnode *d = vfind(path, k > 1 ? k - 1 : 1);
        if (!d) return ENOENT;
        if (d->type != VDIR) return ENOTDIR;
    }
    struct vnode *v = vfind(path, n);
    if (!v) return ENOENT;
    if (dir && v->type != VDIR) return ENOTDIR;
    v->refs++;
    return *vpp = v, 0;
}
int vnode_put(struct vnode *v) { assert(v->refs > 0); return v->refs--, 0; }
int vnode_getfromfd(vfs_context_t c, int fd, struct vnode **v) { return EBADF; }
int vnode_vtype(struct vnode *v) { return v->type; }
static struct fmount { int ro, nox; } M, Mro = { 1, 0 }, Mnox = { 0, 1 };
static struct vfsstatfs MS = { "/" };
mount_t vnode_mount(struct vnode *v) { return v->on ? v->on : &M; }
dev_t vnode_specrdev(struct vnode *v) { return 0; }
boolean_t vnode_is_rsr(struct vnode *v) { return 0; }
int vnode_getattr(struct vnode *v, struct vnode_attr *a, vfs_context_t c) { v->getattrs++; a->supported = a->active; a->va_mode = 0644; a->va_nlink = 1; a->va_flags = 0; a->va_extflags = 0; a->va_dirlinkcount = 1; return 0; }
int getpaths;
int vn_getpath(struct vnode *v, char *b, int *n) { getpaths++; if (v->nameless) return ENOENT; if ((size_t)*n <= strlen(v->path)) return ENOSPC; strcpy(b, v->path); *n = (int)strlen(b) + 1; return 0; }
/* file ids: the place in V plus 10, all on volume 9 */
int vfs_getbyid(fsid_t *fs, ino64_t id, vnode_t *vpp, vfs_context_t c) {
    if (fs->val[0] != 9) return EINVAL;
    if (id < 10 || id >= 10 + (uint64_t)nv || !V[id - 10].path[0]) return ENOENT;
    return V[id - 10].refs++, V[id - 10].nameless = 1, *vpp = &V[id - 10], 0;
}
static int no_path_;
int vn_getpath_fsenter(struct vnode *v, char *b, int *n) { if (no_path_) return ENOENT; v->nameless = 0; return vn_getpath(v, b, n); }
int VNOP_IOCTL(struct vnode *v, unsigned long c, void *d, int f, vfs_context_t x) { v->getattrs++; return 0; }
uint64_t vfs_flags(mount_t m) { return m->ro ? MNT_LOCAL | 1 : MNT_LOCAL | MNT_ROOTFS; }
struct vfsstatfs *vfs_statfs(mount_t m) { return &MS; }
void vfs_name(mount_t m, char *b) { strcpy(b, "apfs"); }
int utf8_normalizeOptCaseFoldToUTF8ForPath(const char *s, size_t n, bool cs, char *o, size_t cap, size_t *ol) {
    if (n >= cap) return ENAMETOOLONG;
    for (size_t i = 0; i < n; i++) o[i] = s[i] >= 'A' && s[i] <= 'Z' ? (char)(s[i] + 32) : s[i];
    return *ol = n, 0;
}

/* ---- sandboxd at the other end of host special port 14 ---- */
static int no_port, send_error, nsent, ncopies, nall; /* nall: the looks for Full Disk Access, which come before; nsent: the others */
static uint8_t sent[512], *ctx_; /* the last message about a place, and what it carries */
static uint32_t ctx_n;
static int32_t last_id;
static int last_all;
static uint32_t sent_n;
void *kernel_map = &no_port;
int host_get_special_port(void *h, int node, int which, void **port) { assert(node == -1 && which == 14); *port = no_port ? 0 : &no_port; return no_port ? 5 : 0; }
void *host_priv_self(void) { return &no_port; }
void ipc_port_release_send(void *p) { assert(p == &no_port); }
int vm_map_copyin(void *m, uint64_t at, uint64_t n, int destroy, void **copy) { assert(m == kernel_map && !destroy && at && n); ncopies++; *copy = memcpy(malloc(n), (void *)at, n); return 0; }
int mach_msg_send_from_kernel_proper(void *m, uint32_t n) {
    void *c;
    assert(!locked && n <= sizeof sent); /* never while a lock is held */
    memcpy(&last_id, (char *)m + 0x5c, 4), memcpy(&c, (char *)m + 0x24, 8), ncopies--;
    if ((last_all = !strcmp((char *)m + 0x68, "kTCCServiceSystemPolicyAllFiles"))) {
        uint32_t ask;
        memcpy(&ask, (char *)m + n - 8, 4), assert(!ask), nall++, free(c); /* never a question */
        return send_error;
    }
    memcpy(sent, m, sent_n = n), nsent++, free(ctx_), ctx_ = c, memcpy(&ctx_n, sent + 0x30, 4);
    return send_error;
}
int task_info(task_t t, uint32_t f, void *o, uint32_t *n) {
    struct proc *p = (struct proc *)t;
    assert(f == 15 && *n == 8);
    uint32_t a[8] = { (uint32_t)p->uid, (uint32_t)p->uid, 20, (uint32_t)p->uid, 20, (uint32_t)p->pid, 7, (uint32_t)p->ver };
    return memcpy(o, a, sizeof a), 0;
}
static uint64_t clock_;
static int (*while_asleep)(void); /* what happens meanwhile; its value is the sleep's */
static int wakes;
int msleep(void *c, lck_mtx_t *l, int pri, const char *w, struct timespec *ts) {
    assert(l->held && (pri & 0x100) && ts && ts->tv_sec); /* a signal ends it, and it looks at the clock */
    lck_mtx_unlock(l);
    int e = while_asleep ? while_asleep() : 35;
    lck_mtx_lock(l);
    return e;
}
void wakeup(void *c) { wakes++; }

/* ---- files with contents, attributes and the kernel's own threads ---- */
static int disk_error, disk_short, disk_after = -1, disk_ops, marks_error, parents; /* disk_after: this many reads and writes work, then none does */
static int thread_how; /* 0: runs at once, 1: at the next sleep, 2: never gets to it, 3: can't be started */
static void (*thread_fn)(void *, int);
static struct proc kernel_ = { .name = "kernel_task" };
static int disk_no(void) { assert(!locked && cur == &kernel_); disk_ops++; return disk_error ? disk_error : disk_after < 0 ? 0 : disk_after ? disk_after--, 0 : EIO; }
vfs_context_t vfs_context_kernel(void) { return 0; }
kauth_cred_t vfs_context_ucred(vfs_context_t c) { return 0; }
thread_t current_thread(void) { return (thread_t)cur; }
int vnode_open(const char *path, int how, int mode, int fl, struct vnode **vpp, vfs_context_t c) {
    int e = disk_no();
    if (e) return e;
    assert((how & O_NOFOLLOW) && (how & O_NONBLOCK) && mode == 0600);
    struct vnode *v = vfind(path, strlen(path));
    if (!v) {
        const size_t k = (size_t)(strrchr(path, '/') - path);
        struct vnode *d = vfind(path, k);
        if (!d || !(how & O_CREAT)) return ENOENT;
        v = mkfile(path, VREG);
    }
    if (v->type == VLNK) return ELOOP;
    if (v->type == VDIR) return EISDIR;
    if (how & O_TRUNC) v->size = 0;
    return v->refs++, v->opens++, *vpp = v, 0;
}
int vnode_close(struct vnode *v, int fl, vfs_context_t c) { assert(!locked && v->opens > 0); return v->opens--, vnode_put(v); }
int vnode_size(struct vnode *v, off_t *n, vfs_context_t c) { assert(!locked && v->opens); return *n = (off_t)v->size, 0; }
static void fsize(struct vnode *v, size_t n) { v->data = realloc(v->data, n + 1); if (n > v->size) memset(v->data + v->size, 0, n - v->size); v->size = n; }
int vnode_setsize(struct vnode *v, off_t n, int fl, vfs_context_t c) { assert(v->opens); int e = disk_no(); if (!e) fsize(v, (size_t)n); return e; }
int vn_rdwr(enum uio_rw rw, struct vnode *v, char *b, int n, off_t at, int seg, int fl, kauth_cred_t cr, int *left, struct proc *p) {
    assert(v->opens && seg == UIO_SYSSPACE && n > 0 && at >= 0 && p == &kernel_ && (rw == UIO_READ || (fl & IO_SYNC)));
    int e = disk_no();
    if (e) return e;
    if (rw == UIO_WRITE && (size_t)(at + n) > v->size) fsize(v, (size_t)(at + n));
    const size_t can = (size_t)at >= v->size ? 0 : v->size - (size_t)at < (size_t)n ? v->size - (size_t)at : (size_t)n;
    if (rw == UIO_WRITE) memcpy(v->data + at, b, can);
    else memcpy(b, v->data + at, can);
    return *left = n - (int)can + disk_short, 0;
}
struct vnode *vnode_getparent(struct vnode *v) {
    const char *s = strrchr(v->path, '/');
    struct vnode *d = vfind(v->path, s == v->path ? 1 : (size_t)(s - v->path));
    assert(!locked && v->refs >= 0);
    parents++;
    if (d) d->refs++;
    return d;
}
boolean_t vfs_nativexattrs(mount_t m) { return !m->nox; }
int mac_vnop_getxattr(struct vnode *v, const char *name, char *b, size_t n, size_t *got) {
    assert(!locked && !strcmp(name, "com.apple.macl") && !vnode_mount(v)->nox);
    if (marks_error) return marks_error;
    if (!v->nmark) return 93; /* ENOATTR */
    if ((size_t)v->nmark > n) return ERANGE;
    return memcpy(b, v->mark, (size_t)v->nmark), *got = (size_t)v->nmark, 0;
}
static int notifies; /* the kernel would call the hook for its own writes too */
int mac_vnop_setxattr(struct vnode *v, const char *name, char *b, size_t n) {
    assert(!locked && !strcmp(name, "com.apple.macl") && !vnode_mount(v)->nox && !vnode_mount(v)->ro && n <= sizeof v->mark);
    if (marks_error) return marks_error;
    memcpy(v->mark, b, n), v->nmark = (int)n;
    if (notifies) anx_k_vnode_notify_setextattr(0, (uintptr_t)v, 0, (uintptr_t)name, 0, 0);
    return 0;
}
static int threads;
static void thread_runs(void) { void (*f)(void *, int) = thread_fn; struct proc *o = cur; thread_fn = 0; assert(!locked); cur = &kernel_; if (f) f(0, 0); cur = o; }
kern_return_t kernel_thread_start(void (*f)(void *, int), void *a, thread_t *t) {
    assert(!locked && !thread_fn);
    if (thread_how == 3) return KERN_FAILURE;
    thread_fn = f, *t = (thread_t)&threads, threads++;
    if (!thread_how) thread_runs();
    return 0;
}
void thread_deallocate(thread_t t) { assert(t == (thread_t)&threads); threads--; }
kern_return_t thread_terminate(thread_t t) { assert(t == (thread_t)&kernel_ && !locked); return 0; }
static int thread_wakes(void) { clock_ += 1000000000ull; if (thread_how == 1) thread_runs(); return 35; }

/* ---- the kernel's dictionaries: here the XML itself ---- */
static int ndict, nunser;
static const char cls_ __asm("__ZN12OSDictionary10gMetaClassE") __attribute__((used)) = 1;
void *fk_unser(const char *x, size_t n, void **e) __asm("__Z16OSUnserializeXMLPKcmPP8OSString");
void *fk_unser(const char *x, size_t n, void **e) { assert(!x[n - 1]); nunser++, ndict++; return strcpy(malloc(n), x); }
void *fk_cast(void *o, const void *c) __asm("__ZN15OSMetaClassBase12safeMetaCastEPKS_PK11OSMetaClass");
static const char cls_a_ __asm("__ZN7OSArray10gMetaClassE") __attribute__((used)) = 1, cls_s_ __asm("__ZN8OSString10gMetaClassE") __attribute__((used)) = 1;
void *fk_cast(void *o, const void *c) { const char *t = c == &cls_a_ ? "<array>" : c == &cls_s_ ? "<string>" : "<dict>"; return !strncmp(o, t, strlen(t)) ? o : 0; }
void *fk_get(const char *d, const char *k) __asm("__ZNK12OSDictionary9getObjectEPKc");
void *fk_get(const char *d, const char *k) { assert(!strncmp(d, "<dict>", 6)); char b[200]; sprintf(b, "<key>%s</key>", k); const char *v = strstr(d, b); return v ? (void *)(uintptr_t)(v + strlen(b)) : 0; }
static int nodict; /* 1: no memory for a new one, 2: nothing can be put in */
void *fk_new(unsigned n) __asm("__ZN12OSDictionary12withCapacityEj");
static void **taken; static char others_own[8]; /* somebody else fills the place while ours is made */
void *fk_new(unsigned n) { if (taken) *taken = others_own, taken = 0; if (nodict == 1) return 0; ndict++; return strcpy(malloc(400), "<dict>"); }
bool fk_set(char *d, const char *k, const char *v) __asm("__ZN12OSDictionary9setObjectEPKcPK15OSMetaClassBase");
bool fk_set(char *d, const char *k, const char *v) {
    const char *e = strncmp(v, "<array>", 7) ? strstr(v, "/>") + 2 : strstr(v, "</array>") + 8;
    return nodict != 2 && sprintf(d + strlen(d), "<key>%s</key>%.*s", k, (int)(e - v), v);
}
void *fk_at(const char *a, unsigned i) __asm("__ZNK7OSArray9getObjectEj");
void *fk_at(const char *a, unsigned i) { const char *e = strstr(a, "</array>"); for (a += 7;; a = strchr(a, '/') + 1, a = strchr(a, '>') + 1) if (a >= e) return 0; else if (!i--) return (void *)(uintptr_t)a; }
unsigned fk_count(const char *a) __asm("__ZNK7OSArray8getCountEv");
unsigned fk_count(const char *a) { unsigned n = 0; while (fk_at(a, n)) n++; return n; }
bool fk_is(const char *o, const char *s) __asm("__ZNK8OSString9isEqualToEPKc");
bool fk_is(const char *o, const char *s) { return !strncmp(o + 8, s, strlen(s)) && o[8 + strlen(s)] == '<'; }
void osobject_release(void *o) { ndict--, free(o); }

/* ---- the rest ---- */
static void (*in_copyin)(void); /* runs in the middle of the copyin of in_copyin_at */
static const void *in_copyin_at;
static size_t readable_; /* not 0: a read of more bytes than this fails */
int copyin(const user_addr_t u, void *k, size_t n) {
    if (readable_ && n > readable_) return EFAULT;
    if (in_copyin && (const void *)u == in_copyin_at) { void (*f)(void) = in_copyin; in_copyin = 0; assert(!locked); f(); }
    return u ? memcpy(k, (void *)u, n), 0 : EFAULT;
}
int copyout(const void *k, user_addr_t u, size_t n) { return u ? memcpy((void *)u, k, n), 0 : EFAULT; }
int copyinstr(const user_addr_t u, void *k, size_t n, size_t *d) {
    if (!u) return EFAULT;
    for (size_t i = 0; i < n; i++) if (!(((char *)k)[i] = ((const char *)u)[i])) return *d = i + 1, 0;
    return *d = n, ENAMETOOLONG; /* as the kernel leaves it */
}
int copyoutstr(const void *k, user_addr_t u, size_t n, size_t *d) { size_t l = strlen(k) + 1; if (l > n) return ENAMETOOLONG; memcpy((void *)u, k, l); return *d = l, 0; }
uint64_t mach_absolute_time(void) { return clock_ += 1000000; }
static char out_[1 << 20];
static size_t outn;
static int plines;
int fk_printf(const char *f, ...) { plines++; va_list a; va_start(a, f); int n = vsnprintf(out_ + outn, sizeof out_ - outn, f, a); va_end(a); if (outn + (size_t)n < sizeof out_) outn += (size_t)n; return n; }
void kprintf(const char *f, ...) { static char b[20000]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); }
static unsigned randoms;
void read_random(void *b, unsigned n) { if (n == 16) randoms++; for (unsigned i = 0; i < n; i++) ((uint8_t *)b)[i] = (uint8_t)(i * 37 + 11 + (n == 16) * randoms); }
static const char *bootargs = "";
boolean_t PE_parse_boot_argn(const char *a, void *p, int n) {
    size_t l = strlen(a);
    for (const char *s = bootargs; (s = strstr(s, a)); s += l)
        if ((s == bootargs || s[-1] == ' ') && s[l] == '=') {
            char *e;
            long v = strtol(s + l + 1, &e, 0);
            if (e != s + l + 1 && (*e == ' ' || !*e)) *(int *)p = (int)v;
            else snprintf(p, (size_t)n, "%.*s", (int)strcspn(s + l + 1, " "), s + l + 1);
            return 1;
        }
    return 0;
}
static const void *const *reg;
static int reg_error;
int mac_policy_register(struct anx_policy_conf *c, unsigned *h, void *x) { if (!reg_error) reg = c->ops; return reg_error; }
static jmp_buf panicked;
static unsigned slept;
static int on_screen;
int switch_to_video_console(void) { assert(!slept); on_screen = 1; return 0; }
void IOSleep(unsigned ms) { slept += ms; }
static char panic_text[400];
void panic(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(panic_text, sizeof panic_text, f, a); va_end(a); longjmp(panicked, 1); }
void sysctl_register_oid(struct sysctl_oid *o) { (void)o; }
int fk_out(struct sysctl_req *r, const void *p, size_t n) { if (r->len + n <= r->cap) memcpy(r->out + r->len, p, n); r->len += n; return 0; }
lck_grp_t *lck_grp_alloc_init(const char *n, int a) { static lck_grp_t g; return &g; }
lck_mtx_t *lck_mtx_alloc_init(lck_grp_t *g, int a) { static lck_mtx_t l[32]; static int n; assert(n < 32); return &l[n++]; }
lck_spin_t *lck_spin_alloc_init(lck_grp_t *g, int a) { static lck_spin_t l[8]; static int n; assert(n < 8); return &l[n++]; }
void lck_mtx_lock(lck_mtx_t *l) { assert(!l->held); l->held = 1; locked++; }
void lck_mtx_unlock(lck_mtx_t *l) { assert(l->held); l->held = 0; locked--; }
void lck_spin_lock(lck_spin_t *l) { assert(!l->held); l->held = 1; locked++; }
void lck_spin_unlock(lck_spin_t *l) { assert(l->held); l->held = 0; locked--; }

/* ---- a compiled profile (spec/14 §1): NODES of up to 65535 filters, the file and mach operations start at
 * node 0, the others are allowed ---- */
static uint8_t prof[600000];
static uint32_t prof_len;
static void w16(uint32_t at, unsigned v) { prof[at] = (uint8_t)v, prof[at + 1] = (uint8_t)(v >> 8); }
/* n filters of kind id (argument: the string s, or the number arg when s is NULL), no match goes on to the next; the last
 * node returns flags (0 allow, 5 deny + report). match: where a match goes, flags2 */
static void mkprof(unsigned n, int id, const char *s, unsigned arg, unsigned flags, unsigned flags2) {
    memset(prof, 0, sizeof prof);
    unsigned nodes = n + 3;
    w16(2, nodes), prof[4] = ANX_SB_OPS;
    uint32_t t = ANX_SB_HDR + 2 * ANX_SB_OPS, node0 = (t + 7) & ~7u, data0 = node0 + 8 * nodes;
    for (unsigned i = 0; i < n; i++) {
        uint32_t o = node0 + 8 * i;
        prof[o] = 0, prof[o + 1] = (uint8_t)id, w16(o + 2, s ? 0 : arg), w16(o + 4, n + 1), w16(o + 6, i + 1);
    }
    prof[node0 + 8 * n] = 1, prof[node0 + 8 * n + 1] = (uint8_t)flags;
    prof[node0 + 8 * n + 8] = 1, prof[node0 + 8 * n + 9] = (uint8_t)flags2;
    prof_len = data0;
    prof[node0 + 8 * n + 16] = 1;
    for (unsigned op = 0; op < ANX_SB_OPS; op++)
        if (op != ANX_OP_MACH_LOOKUP && op != ANX_OP_FILE_MAP_EXECUTABLE && (op < ANX_OP_FILE_READ_DATA || op > ANX_OP_FILE_WRITE_UNLINK)) w16(ANX_SB_HDR + 2 * op, n + 2);
    if (s) { w16(data0, (unsigned)strlen(s) + 1); strcpy((char *)prof + data0 + 2, s); prof_len = data0 + 2 + (uint32_t)strlen(s) + 1; }
}
static int call(struct proc *p, int n, void *arg) { struct proc *o = cur; cur = p; int e = anx_sbx_syscall(p, n, (user_addr_t)(uintptr_t)arg); cur = o; assert(!locked); return e; }
static int apply(struct proc *p, const char *ctr) { uint64_t r[4] = { (uintptr_t)prof, prof_len, (uintptr_t)ctr, ctr ? strlen(ctr) + 1 : 0 }; return call(p, 0, r); }
static char tok[ANX_TOKEN_MAX + 1];
static int issue(struct proc *p, int type, const char *path, uint64_t fl, int pid, int ver) {
    uint64_t r[7] = { (uintptr_t)"my.class", (uint64_t)type, (uintptr_t)path, fl, (uintptr_t)tok, (uint64_t)pid, (uint64_t)ver };
    memset(tok, 0, sizeof tok);
    return call(p, 5, r);
}
static int consume(struct proc *p, uint64_t *h) { uint64_t r[3] = { (uintptr_t)tok, strlen(tok) + 1, (uintptr_t)h }; *h = 99; return call(p, 6, r); }
static int opens(struct proc *p, struct vnode *v) { struct proc *o = cur; cur = p; int e = anx_v_open(0, v, 0, ANX_FREAD); cur = o; assert(!locked); return !e; }
static int maps(struct proc *p, struct vnode *v, int prot) {
    struct proc *o = cur; struct fileglob fg = { v }; int mp = 7; cur = p;
    int (*h)(kauth_cred_t, struct fileglob *, void *, int, int, uint64_t, int *) = (int (*)(kauth_cred_t, struct fileglob *, void *, int, int, uint64_t, int *))(uintptr_t)anx_ops[36];
    int e = h(0, &fg, 0, prot, 2, 0, &mp); cur = o; assert(!locked && mp == 7); return !e;
}
static int forks(struct proc *p, struct proc *c) { struct proc *o = cur; cur = p; int e = anx_fork_check(0, p); if (!e) anx_fork(0, c); cur = o; assert(!locked); return e; }
static void exits(struct proc *p) { anx_exit(p); }

/* the exec hook with the "Sandbox" attribute name / container */
static const char *exec_path = "/x/prog";
static int exec_(struct proc *p, struct cs_blob *csb, const char *name, const char *ctr) {
    static uint8_t a[ANX_SA_LEN];
    static struct vnode v = { .type = VREG };
    assert(strlen(exec_path) < sizeof v.path), strcpy(v.path, exec_path);
    memset(a, 0, sizeof a);
    a[4] = 0x50, a[5] = 4, a[8] = (uint8_t)strlen(name), a[12] = (uint8_t)strlen(ctr);
    memcpy(a + ANX_SA_NAME, name, strlen(name)), memcpy(a + ANX_SA_CTR, ctr, strlen(ctr));
    v.csb = csb;
    struct proc *o = cur;
    cur = p;
    int dis = 0, e = anx_c_update_execve(0, 0, p, &v, 0, 0, 0, 0, 0, 0, a, sizeof a, &dis);
    cur = o;
    assert(!locked);
    return e;
}
/* The line of an exec names the program however deep it lies. Every start refused Voice Memos' Spotlight extension (a
 * Catalyst plugin without app-sandbox, name "plugin": no built-in, so EINVAL as on a Mac) and called it "?". */
static void test_exec_line(void) {
#define DEEP "/System/Applications/VoiceMemos.app/Contents/PlugIns/com.apple.VoiceMemos.SpotlightIndexExtension.appex/Contents/MacOS/com.apple.VoiceMemos."
    static const char deep[] = DEEP "SpotlightIndexExtension", other[] = DEEP "AnotherIndexExtension__";
    _Static_assert(sizeof deep > 160 && sizeof deep == sizeof other, "longer than the buffer was");
    static const char ent[] = "\0\0\0\0\0\0\0\0<dict><key>com.apple.security.hardened-process</key><true/></dict>";
    struct cs_blob c = { ent, sizeof ent - 1, 0 };
    struct proc *p = mkproc("xpcproxy", 501);
    p->platform = 6;
    exec_path = deep;
    size_t at = outn;
    assert(exec_(p, &c, "plugin", "") == EINVAL);
    assert(strstr(out_ + at, "MacOS/com.apple.VoiceMemos.SpotlightIndexExtension: spawn attribute name \"plugin\"") && strstr(out_ + at, "exec killed (EINVAL)"));
    /* two such programs that start are two programs: the first one's lines do not hide the other's */
    for (int i = 0; i < 100; i++) assert(!exec_(p, &c, "", ""));
    at = outn;
    assert(!exec_(p, &c, "", "") && outn == at);
    exec_path = other;
    assert(!exec_(p, &c, "", "") && strstr(out_ + at, "AnotherIndexExtension__: spawn"));
    /* no memory for the path: the decision stays, the line says "?" */
    exec_path = deep, at = outn;
    struct cs_blob none = { 0, 0, 0 };
    fail_at = 0;
    assert(exec_(p, &none, "plugin", "") == EINVAL);
    fail_at = -1;
    assert(strstr(out_ + at, " ?: spawn attribute name \"plugin\""));
    exec_path = "/x/prog";
    exits(p);
    /* the hooks' lines, the end of the path in 40 characters */
    struct vnode v = { .type = VREG };
    strcpy(v.path, deep);
    char b[72];
    uint64_t a[6] = { (uintptr_t)&v, 0 };
    anx_hook_args("vv", a, b, sizeof b);
    assert(strlen(b) == 42);
    assert(strstr(b, "SpotlightIndexExtension -"));
}
static int q51(struct proc *asker, struct proc *t, int sel, char *b, uint64_t cap) { uint64_t sz = cap, r[5] = { (uint64_t)sel, (uint64_t)t->pid, (uint64_t)t->ver, (uintptr_t)b, (uintptr_t)&sz }; return call(asker, 51, r); }

static struct cs_blob mkents(char *b, const char *profile, size_t n) {
    static const char h[] = "<dict><key>com.apple.security.app-sandbox</key><true/><key>com.apple.private.sandbox.profile</key><string>";
    size_t at = 8;
    memset(b, 0, 8);
    memcpy(b + at, h, sizeof h - 1), at += sizeof h - 1;
    memcpy(b + at, profile, n), at += n;
    memcpy(b + at, "</string></dict>", 16), at += 16;
    return (struct cs_blob){ b, at, 0 };
}

static void test_exec_names(void) {
    static char x[70000], big[60000], b[ANX_SA_CTR_MAX];
    struct proc *p = mkproc("names", 501);
    struct cs_blob c = mkents(x, "plugin", 6);
    assert(!exec_(p, &c, "application", "com.ex.a") && !q51(p, p, 0, b, sizeof b) && !strcmp(b, "plugin"));
    /* who may ask: root, the same user, a program of the system; another user learns neither name nor container */
    struct proc *root = mkproc("root", 0), *same = mkproc("same", 501), *other = mkproc("other", 502);
    for (int sel = 0; sel < 2; sel++) {
        const char *want = sel ? "com.ex.a" : "plugin";
        assert(!q51(root, p, sel, b, sizeof b) && !strcmp(b, want));
        assert(!q51(same, p, sel, b, sizeof b) && !strcmp(b, want));
        strcpy(b, "untouched");
        assert(q51(other, p, sel, b, sizeof b) == EPERM && !strcmp(b, "untouched"));
        platform_ = other;
        assert(!q51(other, p, sel, b, sizeof b) && !strcmp(b, want));
        platform_ = 0;
    }
    assert(p->refs == 0);
    exits(root), exits(same), exits(other);
    /* not a name: the exec is refused, nothing is kept */
    memset(big, 'a', sizeof big);
    big[1] = 0;
    c = mkents(x, big, 20002);
    assert(exec_(p, &c, "application", "com.ex.a") == EINVAL && q51(p, p, 0, b, sizeof b) == ANX_ENODATA);
    exits(p);
    /* the longest name call 51 can answer, and one byte more */
    memset(big, 'a', sizeof big);
    c = mkents(x, big, ANX_SA_CTR_MAX - 1);
    assert(!exec_(p, &c, "", "") && !q51(p, p, 0, b, sizeof b) && strlen(b) == ANX_SA_CTR_MAX - 1);
    c = mkents(x, big, ANX_SA_CTR_MAX);
    assert(exec_(p, &c, "", "") == EINVAL);
    c = mkents(x, big, 50000);
    assert(exec_(p, &c, "", "") == EINVAL);
    /* entitlements the kernel cannot vouch for are not "none" */
    c = (struct cs_blob){ 0, 0, 85 };
    assert(exec_(p, &c, "", "") == EINVAL);
    c = (struct cs_blob){ 0, 0, 0 };
    assert(!exec_(p, &c, "", ""));
    exits(p);
}

static void test_reinit(void) {
    struct proc *p = mkproc("reinit", 501);
    uint64_t want;
    char hex[24];
    mkprof(1, ANX_F_PATH, "/a", 0, 0, 0);
    assert(!apply(p, 0));
    /* a second, different profile in report mode: the first is kept, the log names the second */
    mkprof(1, ANX_F_PATH, "/b", 0, 0, 0);
    want = anx_prof_hash(prof, prof_len);
    struct proc *q = mkproc("other", 501);
    /* anx_last holds the last one loaded: load it, then another */
    assert(!apply(p, "/Users/a/Library/Containers/x"));
    mkprof(1, ANX_F_PATH, "/c", 0, 0, 0);
    assert(!apply(q, 0));
    mkprof(1, ANX_F_PATH, "/b", 0, 0, 0);
    assert(!apply(p, 0));
    anx_fmt_x(hex, sizeof hex, want);
    int seen = 0;
    for (int i = 0; i < ANX_LOG_SLOTS; i++) seen += anx_L.ent[i].key && !strcmp(anx_L.ent[i].who, "reinit") && strstr(anx_L.ent[i].args, hex);
    assert(seen);
    exits(p), exits(q);
}
/* the same with another load during the call */
static struct proc *loader_;
static void load_other(void) { mkprof(1, ANX_F_PATH, "/d", 0, 0, 0); assert(!apply(loader_, 0)); }
static void test_reinit_during_load(void) {
    static const char ctr[] = "/Users/a/Library/Containers/y";
    struct proc *p = mkproc("reinit2", 501);
    loader_ = mkproc("loader", 501);
    mkprof(1, ANX_F_PATH, "/a", 0, 0, 0);
    assert(!apply(p, 0));
    mkprof(1, ANX_F_PATH, "/b", 0, 0, 0);
    in_copyin = load_other, in_copyin_at = ctr;
    assert(!apply(p, ctr) && !in_copyin);
    exits(p), exits(loader_);
}

/* what a user's programs make the kext keep has a limit, and what they make it write too */
static void test_user_limits(void) {
    struct proc *p = mkproc("Enforced", 501), *r = mkproc("Enforced", 0), *o = mkproc("Enforced", 502), *loop = mkproc("loop", 501);
    const size_t before = anx_users_total;
    int a = anx_acct_open(501);
    const size_t rest = ANX_USER_MAX - anx_accts[a].n;
    assert(!anx_acct_take(a, rest));
    mkprof(1, ANX_F_PATH, "/limit", 0, 0, 0);
    assert(apply(p, 0) == ENOMEM);
    assert(!apply(r, 0) && !apply(o, 0)); /* root and another user load theirs */
    anx_acct_give(a, rest), anx_acct_close(a);
    assert(!apply(p, 0));
    exits(p), exits(r), exits(o);
    /* a refused profile costs nothing afterwards */
    const size_t now = anx_users_total;
    memset(prof, 0xff, prof_len);
    for (int i = 0; i < 100; i++) apply(loop, 0);
    assert(anx_users_total == now);
    /* the same line again and again */
    mkprof(1, ANX_F_PATH, "/x", 0, 0, 0);
    assert(!apply(loop, 0));
    plines = 0;
    for (int i = 0; i < 5000; i++) {
        mkprof(1, ANX_F_PATH, i & 1 ? "/y" : "/z", 0, 0, 0);
        assert(!apply(loop, 0));
    }
    if (plines > 3 * ANX_SAY) fprintf(stderr, "%d lines\n", plines);
    assert(plines && plines <= 3 * ANX_SAY);
    exits(loop);
    mkprof(1, ANX_F_PATH, "/last", 0, 0, 0);
    struct proc *l = mkproc("last", 0);
    assert(!apply(l, 0));
    exits(l);
    assert(anx_users_total <= before + sizeof(struct anx_prof) + ANX_PROFILE_MAX);
}

/* cfprefsd asks whether an app may use a settings domain outside its container (the approval form of call 2: 0xa8 bytes);
 * "no" sends it to the container. The profile's answer for these questions about a program with a container, in report mode
 * too, and for no other */
static int asks(struct proc *asker, struct proc *t, const char *op, const char *dom) {
    uint64_t ans = 7, len = 128, r[ANX_CALL2_REQ_LEN / 8] = { (uintptr_t)&ans, (uint64_t)t->pid, (uintptr_t)op, ANX_F_GLOBAL_NAME, (uintptr_t)dom, ANX_CALL2_APPROVAL | 1 };
    r[ANX_CALL2_LEN_PTR_WORD] = (uintptr_t)&len;
    assert(!call(asker, 2, r) && ans <= 1 && !len); /* never a category */
    return ans != 0;
}
static void test_settings_place(void) {
    struct proc *d = mkproc("cfprefsd", 501), *box = mkproc("boxed", 501), *none = mkproc("nobox", 501), *may = mkproc("may", 501);
    static const char *const ops[] = { "user-preference-read", "managed-preference-read", "user-preference-write" };
    /* a profile that refuses everything, and one that allows it */
    mkprof(1, ANX_F_PATH, "/x", 0, 5, 5);
    for (int op = 0; op < ANX_SB_OPS; op++) w16(ANX_SB_HDR + 2 * op, 0);
    assert(!apply(box, "/Users/a/Library/Containers/com.ex.boxed/Data") && !apply(none, 0));
    mkprof(1, ANX_F_PATH, "/x", 0, 0, 0);
    assert(!apply(may, "/Users/a/Library/Containers/com.ex.may/Data"));
    for (int i = 0; i < 3; i++) {
        assert(asks(d, box, ops[i], "com.ex.boxed"));   /* its own: into the container */
        assert(!asks(d, may, ops[i], "com.ex.shared")); /* allowed: stays where everybody's is */
        assert(!asks(d, none, ops[i], "com.ex.boxed")); /* no container to go to: as before */
        assert(!asks(d, d, ops[i], "com.ex.boxed"));    /* no sandbox at all */
    }
    assert(!asks(d, box, "file-read-data", "com.ex.boxed") && !asks(d, box, "mach-lookup", "com.ex.boxed")); /* reported only */
    exits(d), exits(box), exits(none), exits(may);
}

static void test_missing_files(void) {
    struct proc *p = mkproc("issuer", 501), *c = mkproc("holder2", 501);
    struct vnode *closed = vfind("/etc/closed", 11), *f;
    uint64_t h;
    static const struct { const char *path; int e; const char *data; } t[] = {
        { "/new", 0, "/new" }, { "//new", 0, "/new" }, { "/", 0, "/" }, { "/etc/new", 0, "/etc/new" }, { "/etc//new", 0, "/etc/new" },
        { "/etc/", 0, "/etc" }, { "/etc/new/", ENOENT, 0 }, { "/no/new", ENOENT, 0 }, { "/etc/no/new", ENOENT, 0 }, { "/no/..", ENOENT, 0 },
        { "/no/.", ENOENT, 0 }, { "", ENOENT, 0 }, { "new", ENOENT, 0 }, { "/etc/closed/new", ENOTDIR, 0 },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        int e = issue(p, 0, t[i].path, 0, 0, 0);
        const char *d = e ? 0 : tok + 0x70 + strlen("my.class;");
        if (e != t[i].e || (d && strcmp(d, t[i].data))) fprintf(stderr, "issue for %s: %d \"%s\"\n", t[i].path, e, d ? d : "");
        assert(e == t[i].e && (!d || !strcmp(d, t[i].data)) && (!e || !tok[0]));
    }
    /* what the holder of the extension for a file missing under "/" gets: that file, nothing else */
    mkprof(1, ANX_F_EXTENSION, "my.class", 0, 5, 0);
    strcpy(c->name, "Enforced");
    assert(!apply(c, 0) && !opens(c, closed));
    assert(!issue(p, 0, "/new", 0, 0, 0) && !consume(c, &h) && h == 1);
    assert(!opens(c, closed));
    f = mkfile("/new", VREG);
    assert(opens(c, f));
    f->path[0] = 0;
    exits(c), exits(p);
}

static void test_binding(void) {
    struct proc *a = mkproc("sender", 501), *b = mkproc("meant", 501), *c = mkproc("other", 501);
    struct vnode *closed = vfind("/etc/closed", 11);
    uint64_t h;
    mkprof(1, ANX_F_EXTENSION, "my.class", 0, 5, 0);
    for (int boxed = 0; boxed < 2; boxed++) { /* neither is enforced: report mode */
        if (boxed) assert(!apply(b, 0) && !apply(c, 0));
        assert(!issue(a, 0, "/etc/closed", ANX_XI_PID, b->pid, 0) && consume(c, &h) == EPERM && h == 99);
        assert(!issue(a, 0, "/etc/closed", ANX_XI_PID | ANX_XI_PIDVER, b->pid, b->ver) && consume(c, &h) == EPERM);
        assert(!consume(b, &h) && h == (boxed ? 1 : ANX_EXT_HANDLE_NONE));
        /* no token for a process that is not there, or is another one by now */
        assert(issue(a, 0, "/etc/closed", ANX_XI_PID | ANX_XI_PIDVER, b->pid, b->ver + 1) == ESRCH && !tok[0]);
        assert(issue(a, 0, "/etc/closed", ANX_XI_PID, 99999, 0) == ESRCH && !tok[0]);
        /* no token at all */
        strcpy(tok, "made up");
        assert(consume(c, &h) == EINVAL && h == 99);
    }
    /* enforced from here on: only b holds the extension */
    strcpy(c->name, "Enforced");
    assert(!opens(c, closed));
    strcpy(b->name, "Enforced");
    assert(opens(b, closed));
    exits(a), exits(b), exits(c);
    /* a process without a sandbox keeps no extension (27.3) */
    b = mkproc("Enforced", 501);
    assert(!issue(a, 0, "/etc/closed", 0, 0, 0) && !consume(b, &h) && h == ANX_EXT_HANDLE_NONE);
    assert(!issue(a, 3, 0, ANX_XI_PID, c->pid, 0) && !consume(b, &h) && h == ANX_EXT_HANDLE_NONE);
    uint64_t rel[3] = { h, 0, 0 };
    assert(!call(b, 7, rel)); /* giving it back is no error */
    assert(!apply(b, 0) && !opens(b, closed));
    exits(b);
}

static void test_temp_files(void) {
    struct proc *p = mkproc("Enforced", 501);
    char n[200];
    uint64_t h;
    struct vnode *f = mkfile("/etc/doc", VREG), *t = mkfile("/t", VREG);
    mkprof(1, ANX_F_EXTENSION, "my.class", 0, 5, 0);
    assert(!apply(p, 0) && !issue(p, 0, "/etc/doc", 0, 0, 0) && !consume(p, &h) && opens(p, f));
    static const struct { const char *f; int yes; } c[] = { { "%s", 1 }, { "%s-ABCDEF", 1 }, { "%sX", 1 }, { "%s-dir/in", 1 }, { ".sb-00000000-ABCDEF", 0 },
        { ".sb-1234567890", 0 }, { ".sb-", 0 }, { ".txt", 0 }, { "%.11s", 0 }, { "x%s", 0 } };
    for (unsigned i = 0; i < sizeof c / sizeof c[0]; i++) {
        strcpy(t->path, "/etc/doc");
        snprintf(n, sizeof n, c[i].f, anx_sentinel_val);
        strcat(t->path, n);
        if (opens(p, t) != c[i].yes) fprintf(stderr, "%s: %d\n", t->path, !c[i].yes);
        assert(opens(p, t) == c[i].yes);
    }
    t->path[0] = f->path[0] = 0;
    exits(p);
}

static void test_fork(void) {
    struct proc *p = mkproc("Enforced", 501), *c = mkproc("Enforced", 501), *d = mkproc("Enforced", 501);
    struct vnode *closed = vfind("/etc/closed", 11);
    mkprof(1, ANX_F_PATH, "/x", 0, 5, 0);
    assert(!apply(p, "/Users/a/Library/Containers/x") && !opens(p, closed));
    assert(!forks(p, c) && !opens(c, closed));
    /* the child's entry is there before the fork */
    cur = p;
    assert(!anx_fork_check(0, p));
    fail_at = 0;
    anx_fork(0, d);
    fail_at = -1;
    assert(anx_sbx_is_sandboxed(d) && !opens(d, closed));
    /* no memory for it: no fork */
    fail_at = 0;
    assert(forks(p, mkproc("Enforced", 501)) == ENOMEM);
    fail_at = -1;
    /* an unsandboxed process forks without memory for us */
    fail_at = 0;
    assert(!forks(mkproc("free", 501), mkproc("free2", 501)));
    fail_at = -1;
    exits(p), exits(c), exits(d);
}

static size_t rd(struct proc *p, int (*f)(struct sysctl_oid *, void *, int, struct sysctl_req *), int *e) {
    static char b[1 << 20];
    struct sysctl_req r = { b, sizeof b, 0 };
    struct proc *o = cur;
    cur = p;
    *e = f(0, 0, 0, &r);
    cur = o;
    return r.len;
}
/* call 21: a search hit is shown exactly when the program could open the file */
static int bulk_ver(struct proc *t, int ver, const char *op, uint8_t *b) {
    static struct anx_bulk_item it[4];
    int ids[4] = { (int)(vfind("/etc/closed", 11) - V), (int)(vfind("/etc/open", 9) - V), 60, (int)(vfind("/etc/open", 9) - V) };
    for (int i = 0; i < 4; i++) it[i].oid = 10 + (uint64_t)ids[i], it[i].fsid[0] = i == 3 ? 8 : 9;
    struct anx_bulk_req r = { (uint64_t)t->pid, (uint64_t)ver, (uintptr_t)op, 0, 4, (uintptr_t)it, (uintptr_t)b };
    static struct proc *mds;
    if (!mds) mds = mkproc("mds_stores", 0);
    memset(b, 1, 5);
    int e = call(mds, 21, &r);
    assert(b[4] == 1 && !t->refs);
    for (int i = 0; i < nv; i++) assert(!V[i].refs);
    return e;
}
static int bulk(struct proc *t, const char *op, uint8_t *b) { return bulk_ver(t, t->ver, op, b); }
static int ans(const uint8_t *b, int c, int o, int none, int vol) { return b[0] == c && b[1] == o && b[2] == none && b[3] == vol; }
/* everything allowed but the file operations on /etc/closed: a path is a packed pattern (sbeval_test.c), not a string */
static void mkclosed(void) {
    static const uint8_t lit[] = { 0x4a, '/', 'e', 't', 'c', '/', 'c', 'l', 'o', 's', 'e', 'd', 0x0f, 0x00, 0x0f, 0x0a };
    mkprof(1, ANX_F_PATH, "0123456789abcdef", 0, 0, 5);
    w16(prof_len - 19, sizeof lit), memcpy(prof + prof_len - 17, lit, sizeof lit);
}
static void test_bulk(void) {
    struct proc *none = mkproc("plain", 501), *rep = mkproc("Reported", 501), *enf = mkproc("Enforced", 501);
    struct vnode *closed = vfind("/etc/closed", 11), *open = mkfile("/etc/open", VREG);
    uint8_t b[5];
    /* no sandbox, and one that is only reported: every byte is written, nothing is refused or looked up */
    mkclosed();
    assert(!apply(rep, 0) && !apply(enf, 0));
    int g = getpaths;
    assert(!bulk(none, "file-read-data", b) && ans(b, 0, 0, 0, 0));
    assert(!bulk(rep, "file-read-data", b) && ans(b, 0, 0, 0, 0) && opens(rep, closed) && !bulk(rep, "forbidden-x", b) && ans(b, 0, 0, 0, 0));
    assert(getpaths == g + 1);
    /* an enforced one: as opening them */
    assert(!bulk(enf, "file-read-data", b) && ans(b, EPERM, 0, ENOENT, EINVAL));
    assert(!opens(enf, closed) && opens(enf, open));
    assert(!bulk(enf, "forbidden-x", b) && ans(b, EPERM, EPERM, EPERM, EPERM));
    /* a path nobody knows is refused, as in the hooks */
    no_path_ = 1;
    assert(!bulk(enf, "file-read-data", b) && ans(b, ENOENT, ENOENT, ENOENT, EINVAL));
    no_path_ = 0, closed->nameless = open->nameless = 0;
    /* no answer at all rather than a wrong one */
    assert(bulk(enf, "no-such-operation", b) == EINVAL && ans(b, 1, 1, 1, 1));
    assert(bulk_ver(enf, enf->ver + 1, "file-read-data", b) == ESRCH && ans(b, 1, 1, 1, 1));
    assert(bulk_ver(enf, enf->ver + 1, "no-such-operation", b) == ESRCH); /* found out before the rest is looked at */
    exits_ = enf;
    assert(bulk(enf, "file-read-data", b) == ESRCH && ans(b, 1, 1, 1, 1));
    exits_ = 0, killed = 1;
    assert(bulk(none, "file-read-data", b) == EINTR && ans(b, 1, 1, 1, 1));
    killed = 0;
    for (int i = 0; i < 3; i++) {
        fail_at = i;
        assert(bulk(enf, "file-read-data", b) == ENOMEM && ans(b, 1, 1, 1, 1));
    }
    fail_at = -1;
    /* a caller whose own enforced sandbox forbids asking */
    mkclosed();
    w16(ANX_SB_HDR + 2 * (uint32_t)anx_op_number("sandbox-check"), 2);
    struct proc *ask = mkproc("Enforced", 501);
    assert(!apply(ask, 0));
    struct anx_bulk_item it = { 10 + (uint64_t)(open - V), { 9, 0 } };
    struct anx_bulk_req r = { (uint64_t)none->pid, (uint64_t)none->ver, (uintptr_t)"file-read-data", 0, 1, (uintptr_t)&it, (uintptr_t)b };
    b[0] = 1;
    assert(call(ask, 21, &r) == EPERM && b[0] == 1);
    strcpy(ask->name, "Reported");
    assert(!call(ask, 21, &r) && b[0] == 0);
    open->path[0] = 0;
    exits(ask), exits(none), exits(rep), exits(enf);
}

/* ansb_enforce_own: who is held to the profile it put on itself */
static void test_own(void) {
    struct vnode *f = mkfile("/own", VREG);
    struct proc *init = mkproc("launchd", 0), *app = mkproc("Browser Helper", 501), *kid = mkproc("kid", 501), *sys = mkproc("mdworker", 501),
                *boxed = mkproc("boxed", 501), *ent = mkproc("entitled", 501), *late = mkproc("late", 501);
    init->pid = 1;
    ent->ents[0] = "com.apple.security.app-sandbox", sys->tc = 1;
    mkprof(1, ANX_F_PATH, "/other", 0, 5, 0); /* everything but /other is denied */
    /* off: reported only */
    assert(!apply(late, 0) && opens(late, f));
    exits(late);
    anx_enforce_own = 1;
    /* no trust list, so launchd is no platform code: nobody is held, the system's programs could not be told apart */
    assert(!apply(late, 0) && opens(late, f));
    init->tc = 1;
    /* what already ran stays as it was; what applies one now is held, and so are its children and what they exec */
    assert(opens(late, f));
    assert(opens(app, f) && !apply(app, 0) && !opens(app, f));
    /* and the log says so, once for each program */
    const char *line = strstr(out_, "Browser Helper (no identifier) puts a sandbox on itself: held to it");
    assert(line && !strstr(line + 1, "Browser Helper (no identifier) puts"));
    struct proc *again = mkproc("Browser Helper", 501);
    assert(!apply(again, 0) && !strstr(line + 1, "Browser Helper (no identifier) puts") && strstr(out_, "late (no identifier) puts a sandbox on itself: reported only\n"));
    exits(again);
    assert(!forks(app, kid) && !opens(kid, f));
    exits(app);
    assert(!opens(kid, f));
    /* another profile on top is refused and changes nothing, the same one again is fine */
    assert(!apply(kid, 0));
    mkprof(1, ANX_F_PATH, "/own", 0, 5, 0);
    assert(apply(kid, 0) == EPERM && !opens(kid, f));
    mkprof(1, ANX_F_PATH, "/other", 0, 5, 0);
    /* never: the system's own programs, whatever their name, and apps whose sandbox the system set up */
    strcpy(sys->name, "Browser Helper");
    assert(!apply(sys, 0) && opens(sys, f));
    assert(!apply(boxed, "/Users/a/Library/Containers/z") && opens(boxed, f));
    assert(!apply(ent, 0) && opens(ent, f));
    /* Apple's own, but not in the trust list: held as before its certificate counted; not when it is an app with a container */
    struct proc *tool = mkproc("tool", 501), *toolbox = mkproc("toolbox", 501);
    tool->tc = toolbox->tc = 2, tool->ident = toolbox->ident = "com.apple.dt.tool";
    assert(!apply(tool, 0) && !opens(tool, f));
    assert(!apply(toolbox, "/Users/a/Library/Containers/t") && opens(toolbox, f));
    exits(tool), exits(toolbox);
    /* rule 2: the system's page process, known by its signature; not a program that only claims the identifier, and not with rule 1 */
    struct proc *web = mkproc("web", 501), *web1 = mkproc("web1", 501), *fake = mkproc("fake", 501);
    web->tc = web1->tc = 1, web->ident = web1->ident = fake->ident = "com.apple.WebKit.WebContent", sys->ident = "com.apple.mdworker";
    assert(!apply(web1, 0) && opens(web1, f));
    anx_enforce_own = 2;
    assert(!apply(web, "/Users/a/Library/Containers/s") && !opens(web, f) && !apply(fake, 0) && opens(fake, f));
    exits(sys);
    assert(!apply(sys, 0) && opens(sys, f));
    anx_enforce_own = 1;
    exits(web), exits(web1), exits(fake);
    /* a profile that can't be read is refused, not waved through */
    prof[4] ^= 0x55;
    struct proc *bad = mkproc("bad", 501);
    assert(apply(bad, 0) == EINVAL);
    anx_enforce_own = 0;
    exits(kid), exits(sys), exits(boxed), exits(ent), exits(late), exits(bad);
    init->pid = 9999;
}
/* rule 4: sandbox-exec, known by its signature, is held to the profile it was given, and so are what it execs and all children */
static void test_given(void) {
    struct vnode *f = mkfile("/own", VREG), *ok = mkfile("/other", VREG);
    struct proc *sx = mkproc("sandbox-exec", 501), *kid = mkproc("touch", 501), *grand = mkproc("cat", 501), *fake = mkproc("sandbox-exec", 501),
                *off = mkproc("sandbox-exec", 501), *sys = mkproc("sandbox-exec", 501);
    sx->tc = off->tc = sys->tc = 1, sx->ident = off->ident = fake->ident = "com.apple.sandbox-exec", sys->ident = "com.apple.mdworker";
    mkprof(1, ANX_F_PATH, "\x45/other\x0f\x0a", 0, 5, 0);
    anx_enforce_own = 3;
    assert(!apply(off, 0) && opens(off, f));
    anx_enforce_own = 4;
    assert(opens(off, f)); /* what already ran stays as it was */
    assert(!apply(sx, 0) && !opens(sx, f) && opens(sx, ok));
    assert(strstr(out_, "sandbox-exec (com.apple.sandbox-exec) puts a sandbox on itself: held to it, and what it starts"));
    strcpy(sx->name, "sh"), sx->ident = "com.apple.sh"; /* it execs the program: the same process */
    assert(!opens(sx, f));
    assert(!forks(sx, kid) && !opens(kid, f) && !forks(kid, grand));
    exits(sx), exits(kid);
    assert(!opens(grand, f) && opens(grand, ok));
    /* a second sandbox from inside doesn't get it out */
    grand->tc = 1, grand->ident = "com.apple.sandbox-exec";
    mkprof(1, ANX_F_PATH, "\x43/own\x0f\x0a", 0, 5, 0);
    assert(apply(grand, 0) == EPERM && !opens(grand, f));
    /* not by the name, nor by the identifier alone */
    mkprof(1, ANX_F_PATH, "\x45/other\x0f\x0a", 0, 5, 0);
    assert(!apply(sys, 0) && opens(sys, f) && !apply(fake, 0) && opens(fake, f));
    anx_enforce_own = 0;
    exits(grand), exits(fake), exits(off), exits(sys);
}
/* ---- the hooks of given.h: asked only for what sandbox-exec started ---- */
struct fsock { int dom, type, proto; struct sockaddr_storage me, peer; int err; };
int sock_gettype(socket_t s, int *d, int *t, int *p) { if (s->err) return s->err; return *d = s->dom, *t = s->type, *p = s->proto, 0; }
int sock_getsockname(socket_t s, struct sockaddr *a, int n) { assert(!locked); return memcpy(a, &s->me, (size_t)n), 0; }
int sock_getpeername(socket_t s, struct sockaddr *a, int n) { assert(!locked); return s->peer.ss_len ? (memcpy(a, &s->peer, (size_t)n), 0) : ENOTCONN; }
static int ifrefs;
/* this computer is 10.0.0.5 and fe80::5; the search compares the whole address, so port and rest must be cleared */
ifaddr_t ifaddr_withaddr(const struct sockaddr *a) {
    static const uint8_t v4[16] = { 16, 2, 0, 0, 10, 0, 0, 5 }, v6[28] = { 28, 30, 0, 0, 0, 0, 0, 0, 0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5 };
    if (memcmp(a, v4, 16) && (a->sa_len != 28 || memcmp(a, v6, 28))) return 0;
    return ifrefs++, (ifaddr_t)&ifrefs;
}
void ifaddr_release(ifaddr_t i) { assert(i); ifrefs--; }
static struct sockaddr *sa(int fam, const char *addr, int port) { /* addr: the raw bytes, 4 or 16 */
    static struct sockaddr_storage s[4];
    static int k;
    uint8_t *b = (uint8_t *)&s[k = (k + 1) % 4];
    memset(b, 0, 128), b[0] = fam == AF_INET ? 16 : 28, b[1] = (uint8_t)fam, b[2] = (uint8_t)(port >> 8), b[3] = (uint8_t)port;
    memcpy(b + (fam == AF_INET ? 4 : 8), addr, fam == AF_INET ? 4 : 16);
    return (struct sockaddr *)b;
}
/* everything allowed; the operations of ops (ended by -1) start at the profile's first node */
static void mkops(const int *ops, unsigned n, int id, const char *s, unsigned arg, unsigned flags, unsigned flags2) {
    mkprof(n, id, s, arg, flags, flags2);
    for (int op = 0; op < ANX_SB_OPS; op++) w16(ANX_SB_HDR + 2 * (uint32_t)op, n + 2);
    for (; *ops >= 0; ops++) w16(ANX_SB_HDR + 2 * (uint32_t)*ops, 0);
}
static void netdata(int kind, int host, int port) { uint32_t o = prof_len; prof[o] = (uint8_t)kind, prof[o + 1] = (uint8_t)host, w16(o + 2, (unsigned)port), prof_len += 8; }
static struct proc *given(void) {
    struct proc *p = mkproc("sandbox-exec", 501);
    p->tc = 1, p->ident = "com.apple.sandbox-exec", p->pgrp = p->pid;
    assert(!apply(p, 0));
    return p;
}
static void trusted_launchd(int on) { struct proc *i = proc_find(1); if (!i) i = mkproc("launchd", 0), i->pid = 1, i->refs++; i->tc = on; proc_rele(i); }
/* an app launchd put under the same profile: held by the old hooks, and the new ones have no business with it */
static struct proc *boxed(void) {
    struct proc *p = mkproc("app", 501);
    trusted_launchd(1);
    assert(!apply(p, 0));
    trusted_launchd(0);
    return p;
}
/* by its slot, so a wrong one fails; integers and pointers go in the same places with and without the ... on x86-64 */
#define HOOK(slot, ...) (((int (*)(kauth_cred_t, ...))(uintptr_t)anx_ops[slot])(__VA_ARGS__))
#define AS(p, expr) ({ struct proc *o_ = cur; cur = (p); int e_ = (expr); cur = o_; assert(!locked); for (int i_ = 0; i_ < nproc_; i_++) assert(P[i_].pid == 1 || !P[i_].refs); e_; })
static struct vnode *G_f, *G_d, *G_f2;
static struct componentname G_cn = { "new/rest", 3 };
static int file_case(int k) {
    struct attrlist finder = { 5, 0, 0x4000 }, mode = { 5, 0, 0x20000 }, both = { 5, 0, 0x24000 };
    struct timespec t = { 1, 2 };
    typedef int st(kauth_cred_t, struct vnode *, void *, struct timespec, struct timespec);
    switch (k) {
    case 0: return HOOK(281, (kauth_cred_t)0, (kauth_cred_t)0, G_f, (void *)0);
    case 1: return HOOK(270, (kauth_cred_t)0, G_f, (void *)0);
    case 2: return HOOK(259, (kauth_cred_t)0, G_f, (void *)0, &mode, (uint64_t)0);
    case 3: return HOOK(265, (kauth_cred_t)0, G_f, (void *)0);
    /* access(2): the MAC framework hands the policy the mode moved up by 6 (ACCESS_MODE_TO_VNODE_MASK, security/mac_vfs.c) */
    case 4: return HOOK(252, (kauth_cred_t)0, G_f, (void *)0, 4 << 6);
    case 5: return HOOK(252, (kauth_cred_t)0, G_f, (void *)0, 2 << 6);
    case 6: return HOOK(252, (kauth_cred_t)0, G_f, (void *)0, 1 << 6);
    case 7: return HOOK(260, (kauth_cred_t)0, G_f, (void *)0, "user.a", (void *)0);
    case 8: return HOOK(276, (kauth_cred_t)0, G_f, (void *)0, "user.a", (void *)0);
    case 9: return HOOK(256, (kauth_cred_t)0, G_f, (void *)0, "user.a");
    case 10: return HOOK(278, (kauth_cred_t)0, G_f, (void *)0, (mode_t)0644);
    case 11: return HOOK(278, (kauth_cred_t)0, G_f, (void *)0, (mode_t)04755);
    case 12: return HOOK(279, (kauth_cred_t)0, G_f, (void *)0, 1u, 1u);
    case 13: return HOOK(277, (kauth_cred_t)0, G_f, (void *)0, 2ul);
    case 14: return ((st *)(uintptr_t)anx_ops[280])(0, G_f, 0, t, t);
    case 15: return HOOK(320, (kauth_cred_t)0, G_f, (void *)0, (void *)0);
    case 16: return HOOK(275, (kauth_cred_t)0, G_f, (void *)0, &finder);
    case 17: return HOOK(275, (kauth_cred_t)0, G_f, (void *)0, &mode);
    case 18: return HOOK(275, (kauth_cred_t)0, G_f, (void *)0, &both);
    case 19: return HOOK(264, (kauth_cred_t)0, G_d, (void *)0, G_f, (void *)0, &G_cn);
    case 20: return HOOK(248, (kauth_cred_t)0, G_d, (void *)0, G_f, (void *)0, &G_cn);
    case 21: return HOOK(82, (kauth_cred_t)0, G_d, (void *)0, (void *)0, (void *)0, G_f, (void *)0, &G_cn, 0644, 0);
    case 22: return HOOK(257, (kauth_cred_t)0, G_f, (void *)0, G_f2, (void *)0);
    case 23: return HOOK(78, (kauth_cred_t)0, G_f, (void *)0, G_f2, (void *)0);
    case 24: return HOOK(305, (kauth_cred_t)0, G_d, (void *)0, &G_cn, (void *)0);
    case 25: return HOOK(306, (kauth_cred_t)0, G_f, (void *)0, (socket_t)0);
    case 26: return HOOK(273, (kauth_cred_t)0, G_f, (void *)0);
    case 27: return HOOK(254, (kauth_cred_t)0, G_d, (void *)0, &G_cn);
    case 28: return HOOK(312, (kauth_cred_t)0, G_f, (void *)0, (void *)0, (void *)0);
    }
    return -1;
}
static void test_given_files(void) {
    /* what each asks, by the operation's number in spec/14 */
    static const int want[29][5] = { { 27, -1 }, { 27, -1 }, { 27, -1 }, { 27, -1 }, { 26, -1 }, { 37, -1 }, { 125, -1 }, { 28, -1 }, { 45, -1 }, { 45, -1 },
        { 40, -1 }, { 40, 42, -1 }, { 41, -1 }, { 39, -1 }, { 43, -1 }, { 35, -1 }, { 38, -1 }, { 34, -1 }, { 38, 34, -1 }, { 19, 36, -1 }, { 15, 26, 36, -1 },
        { 26, 36, -1 }, { 25, 34, -1 }, { 44, 36, -1 }, { 116, -1 }, { 117, -1 }, { 29, -1 }, { 14, -1 }, { 30, -1 } };
    G_d = mkfile("/gd", VDIR), G_f = mkfile("/gd/f", VREG), G_f2 = mkfile("/gd/g", VREG);
    struct proc *app = mkproc("app", 501);
    for (int k = 0; k < 29; k++) {
        /* everything but what it asks is denied: it goes through */
        int rest[ANX_SB_OPS + 1], n = 0;
        for (int op = 0; op < ANX_SB_OPS; op++) { int in = 0; for (int j = 0; want[k][j] >= 0; j++) in |= want[k][j] == op; if (!in) rest[n++] = op; }
        rest[n] = -1;
        mkops(rest, 0, 0, 0, 0, 5, 0);
        struct proc *p = given();
        if (AS(p, file_case(k))) fprintf(stderr, "file hook case %d asks something else\n", k), abort();
        exits(p);
        for (int j = 0; want[k][j] >= 0; j++) { /* each one alone refuses it */
            int one[2] = { want[k][j], -1 };
            mkops(one, 0, 0, 0, 0, 5, 0);
            p = given();
            if (AS(p, file_case(k)) != EPERM) fprintf(stderr, "file hook case %d doesn't ask %d\n", k, want[k][j]), abort();
            struct proc *box = boxed();
            assert(!AS(app, file_case(k)) && !AS(box, file_case(k))); /* somebody else, while it runs */
            exits(box);
            exits(p);
            anx_enforce_own = 3; /* the way back: attached, reported by the old hooks alone */
            p = given();
            assert(!AS(p, file_case(k)));
            exits(p), anx_enforce_own = 7;
        }
    }
    /* the new name is what a link is asked about, not the folder */
    static const int create[] = { 36, -1 }, xw[] = { 45, -1 };
    mkops(create, 1, ANX_F_PATH, "\x46/gd/new\x0f\x0a", 0, 0, 5);
    struct proc *p = given();
    assert(AS(p, file_case(19)) == EPERM);
    G_cn.cn_nameptr = "old/rest";
    assert(!AS(p, file_case(19)));
    G_cn.cn_nameptr = "new/rest", exits(p);
    /* an extended attribute by name */
    mkops(xw, 1, 3, "\x45user.a\x0f\x0a", 0, 5, 0);
    p = given();
    assert(!AS(p, file_case(8)) && AS(p, HOOK(276, (kauth_cred_t)0, G_f, (void *)0, "user.b", (void *)0)) == EPERM);
    exits(p), exits(app);
}
static void test_given_sockets(void) {
    static const int out[] = { 117, -1 }, in[] = { 115, -1 }, bind_[] = { 116, -1 }, sys[] = { 194, -1 };
    static const char lo[] = "\x7f\0\0\1", me[] = "\x0a\0\0\5", far[] = "\1\2\3\4", any[16] = "", lo6[16] = { [15] = 1 }, far6[16] = { 0x20, 1, [15] = 9 }, me6[16] = { (char)0xfe, (char)0x80, [15] = 5 },
                      map_lo[16] = { [10] = (char)0xff, [11] = (char)0xff, 127, 0, 0, 1 }, map_far[16] = { [10] = (char)0xff, [11] = (char)0xff, 1, 2, 3, 4 };
    struct fsock t4 = { AF_INET, 1, 6 }, t6 = { AF_INET6, 1, 6 }, un = { AF_UNIX, 1, 0 }, bad = { .err = EINVAL };
    struct proc *app = mkproc("app", 501);
#define CON(s, a) AS(p, HOOK(176, (kauth_cred_t)0, &(s), (void *)0, a))
#define SND(s, a) AS(p, HOOK(185, (kauth_cred_t)0, &(s), (void *)0, a))
#define BND(s, a) AS(p, HOOK(175, (kauth_cred_t)0, &(s), (void *)0, a))
#define LSN(s) AS(p, HOOK(181, (kauth_cred_t)0, &(s), (void *)0))
#define RCV(s) AS(p, HOOK(182, (kauth_cred_t)0, &(s), (void *)0))
#define FLO(slot, a) AS(p, HOOK(slot, (kauth_cred_t)0, (void *)0, a, 1, 6))
    mkops(out, 0, 0, 0, 0, 5, 0);
    struct proc *p = given();
    assert(CON(t4, sa(AF_INET, lo, 80)) == EPERM && SND(t4, sa(AF_INET, far, 80)) == EPERM && FLO(138, sa(AF_INET, far, 80)) == EPERM);
    assert(!CON(un, sa(AF_INET, lo, 80)) && !BND(t4, sa(AF_INET, any, 80)) && !LSN(t4) && !RCV(t4) && !FLO(139, sa(AF_INET, any, 80)));
    struct proc *box = boxed();
    assert(!AS(app, HOOK(176, (kauth_cred_t)0, &t4, (void *)0, sa(AF_INET, far, 80))) && !AS(box, HOOK(176, (kauth_cred_t)0, &t4, (void *)0, sa(AF_INET, far, 80))));
    exits(box);
    assert(CON(bad, sa(AF_INET, lo, 80)) == EPERM);
    exits(p);
    mkops(in, 0, 0, 0, 0, 5, 0), p = given();
    assert(LSN(t4) == EPERM && RCV(t4) == EPERM && FLO(139, sa(AF_INET, any, 80)) == EPERM && !CON(t4, sa(AF_INET, far, 80)) && !BND(t4, sa(AF_INET, any, 80)));
    exits(p);
    mkops(bind_, 0, 0, 0, 0, 5, 0), p = given();
    assert(BND(t4, sa(AF_INET, any, 80)) == EPERM && FLO(139, sa(AF_INET, any, 80)) == EPERM && !LSN(t4));
    exits(p);
    /* only to this computer: (allow network-outbound (remote ip "localhost:*")) */
    struct fsock u4 = { AF_INET, 2, 17 }, i4 = { AF_INET, 2, 1 };
    mkops(out, 1, 9, 0, 0, 5, 0), netdata(0x3, 1, 0), p = given(); /* 03 01 00 00: what 27.3's compiler writes for it */
    assert(!CON(u4, sa(AF_INET, lo, 80)) && !CON(i4, sa(AF_INET, lo, 0)));
    assert(!CON(t4, sa(AF_INET, lo, 80)) && !CON(t4, sa(AF_INET, me, 80)) && !CON(t4, sa(AF_INET, any, 80)) && CON(t4, sa(AF_INET, far, 80)) == EPERM);
    assert(!CON(t6, sa(AF_INET6, lo6, 80)) && !CON(t6, sa(AF_INET6, me6, 80)) && !CON(t6, sa(AF_INET6, map_lo, 80)) && CON(t6, sa(AF_INET6, far6, 80)) == EPERM && CON(t6, sa(AF_INET6, map_far, 80)) == EPERM);
    /* connected: the address isn't given again, the peer's counts; not connected and cut short: refused */
    memcpy(&t4.peer, sa(AF_INET, far, 80), 16);
    assert(SND(t4, (struct sockaddr *)0) == EPERM);
    memcpy(&t4.peer, sa(AF_INET, lo, 80), 16);
    assert(!SND(t4, (struct sockaddr *)0) && SND(t6, (struct sockaddr *)0));
    struct sockaddr *cut = sa(AF_INET, lo, 80);
    cut->sa_len = 4;
    assert(CON(t4, cut) && !ifrefs);
    exits(p);
    /* (remote tcp "*:9") is 07 00 09 00, (remote udp "*:9") 0b 00 09 00: TCP only, UDP only */
    mkops(out, 1, 9, 0, 0, 5, 0), netdata(0x7, 0, 9), p = given();
    assert(!CON(t4, sa(AF_INET, far, 9)) && !CON(t6, sa(AF_INET6, far6, 9)) && CON(t4, sa(AF_INET, far, 10)) == EPERM && CON(u4, sa(AF_INET, far, 9)) == EPERM);
    exits(p);
    mkops(out, 1, 9, 0, 0, 5, 0), netdata(0xb, 0, 9), p = given();
    assert(!CON(u4, sa(AF_INET, far, 9)) && CON(t4, sa(AF_INET, far, 9)) == EPERM && CON(i4, sa(AF_INET, far, 9)) == EPERM);
    exits(p);
    /* one port, IPv4 only */
    mkops(out, 1, 9, 0, 0, 5, 0), netdata(0x1, 0, 443), p = given();
    assert(!CON(t4, sa(AF_INET, far, 443)) && CON(t4, sa(AF_INET, far, 80)) == EPERM && CON(t6, sa(AF_INET6, far6, 443)) == EPERM);
    exits(p);
    /* a listener on every address isn't "localhost" */
    mkops(bind_, 1, 8, 0, 0, 5, 0), netdata(0x3, 1, 0), p = given();
    assert(!BND(t4, sa(AF_INET, lo, 80)) && BND(t4, sa(AF_INET, any, 80)) == EPERM);
    exits(p);
    /* the ordinary domains aren't asked at creation, the others are, by domain */
    mkops(sys, 1, 0x0b, 0, AF_ROUTE, 5, 0), p = given();
#define NEW(d) AS(p, HOOK(177, (kauth_cred_t)0, d, 3, 0))
    assert(!NEW(AF_UNIX) && !NEW(AF_INET) && !NEW(AF_INET6) && !NEW(AF_ROUTE) && NEW(AF_SYSTEM) == EPERM);
    exits(p), exits(app);
}
static void test_given_calls(void) {
    static const int fork_[] = { 127, -1 }, sig[] = { 158, -1 }, rd[] = { 168, -1 }, wr[] = { 169, -1 };
    struct proc *p, *kid = mkproc("kid", 501), *other = mkproc("other", 501), *grand = mkproc("grand", 501);
    mkops(fork_, 0, 0, 0, 0, 5, 0), p = given();
    assert(forks(p, kid) == EPERM && !forks(other, kid));
    exits(p), exits(kid);
    /* (allow signal (target self)), then (target children), (target same-sandbox) */
#define ID(q) ((uint64_t[2]){ (q)->uniq, (uint64_t)(q)->pid << 4 | (uint64_t)(q)->ver << 32 })
#define KILL(q) AS(p, HOOK(169, (kauth_cred_t)0, ID(p), ID(q), 15))
    static const int can[][4] = { { 1, 1, 0, 0 }, { 2, 1, 0, 1 }, { 3, 0, 1, 1 }, { 4, 0, 0, 1 }, { 5, 1, 0, 1 } }; /* target: self, other, kid */
    for (int i = 0; i < 5; i++) {
        mkops(sig, 1, 0x0e, 0, (unsigned)can[i][0], 5, 0), p = given();
        kid->ppid = p->pid, kid->pgrp = p->pid, other->pgrp = 77;
        assert(!forks(p, kid));
        int got[3] = { !KILL(p), !KILL(other), !KILL(kid) };
        if (got[0] != can[i][1] || got[1] != can[i][2] || got[2] != can[i][3]) fprintf(stderr, "signal target %d: %d %d %d\n", can[i][0], got[0], got[1], got[2]), abort();
        /* the number belongs to somebody new: that one is not asked about as the old one */
        uint64_t stale[2] = { p->uniq + 5000, (uint64_t)p->pid << 4 };
        assert(AS(p, HOOK(169, (kauth_cred_t)0, ID(p), stale, 15)) == (can[i][0] == 3 ? 0 : EPERM));
        exits(p), exits(kid);
    }
    /* another sandbox of the same profile is not the same sandbox */
    mkops(sig, 1, 0x0e, 0, 5, 5, 0), p = given();
    struct proc *q = given();
    assert(KILL(q) == EPERM && !KILL(p));
    exits(q);
    assert(!forks(p, kid) && !forks(kid, grand) && !KILL(grand));
    exits(p), exits(kid), exits(grand);
    mkops(sig, 1, 0x34, 0, 15, 5, 0), p = given();
    assert(!KILL(other) && AS(p, HOOK(169, (kauth_cred_t)0, ID(p), ID(other), 9)) == EPERM);
    exits(p);
#define CTL(name, o, n) AS(p, HOOK(118, (kauth_cred_t)0, name, (int *)0, (size_t)0, (user_addr_t)(o), (size_t)(o), (user_addr_t)(n), (size_t)(n)))
    mkops(rd, 1, 0x26, "\x46hw.ncpu\x0f\x0a", 0, 5, 0), p = given();
    assert(!CTL("hw.ncpu", 8, 0) && CTL("kern.osversion", 8, 0) == EPERM && CTL("sysctl.name2oid", 8, 8) == EPERM && !CTL("kern.x", 0, 8) && CTL("kern.x", 8, 8) == EPERM);
    exits(p);
    mkops(wr, 0, 0, 0, 0, 5, 0), p = given();
    assert(!CTL("kern.x", 8, 0) && CTL("kern.x", 0, 8) == EPERM);
    /* looking up a name's number passes the name as the new value and sets nothing: a read */
    assert(!CTL("sysctl.name2oid", 8, 8) && CTL("sysctl.name2oidx", 8, 8) == EPERM);
    exits(p), exits(other);
}
#define OK(e) ((e) == 0)
static int named(struct proc *p, const char *name) { uint64_t r[3] = { (uintptr_t)name }; return call(p, 1, r); }
static void test_given_names(void) {
    struct fsock t4 = { AF_INET, 1, 6 }, t6 = { AF_INET6, 1, 6 }, sys = { AF_SYSTEM, 2, 2 };
    static const char one6[16] = { 0x20, 1, [15] = 1 };
    static const struct { const char *name; int inet, other, write, read, fork; } c[] = { /* 1: allowed */
        { "no-internet", 0, 1, 1, 1, 1 }, { "no-network", 0, 0, 1, 1, 1 }, { "no-write", 1, 1, 0, 1, 1 }, { "pure-computation", 0, 0, 0, 0, 0 } };
    for (int i = 0; i < 4; i++) {
        struct proc *p = mkproc("sandbox-exec", 501), *kid = mkproc("kid", 501);
        p->tc = 1, p->ident = "com.apple.sandbox-exec";
        assert(!named(p, c[i].name));
        assert(OK(CON(t4, sa(AF_INET, "\1\2\3\4", 80))) == c[i].inet && OK(CON(sys, (struct sockaddr *)0)) == c[i].other && OK(AS(p, file_case(25))) == (i == 0 || i == 2));
        /* the older and the newer internet alike: a profile that shut only one of them would shut nothing */
        assert(OK(CON(t6, sa(AF_INET6, one6, 80))) == c[i].inet && OK(SND(t6, sa(AF_INET6, one6, 80))) == c[i].inet && OK(NEW(AF_INET6)) == OK(NEW(AF_INET)));
        assert(OK(AS(p, file_case(10))) == c[i].write && OK(AS(p, file_case(19))) == c[i].write && OK(AS(p, file_case(0))) == c[i].read && opens(p, G_f) == c[i].read);
        assert(OK(forks(p, kid)) == c[i].fork);
        if (c[i].fork) assert(OK(CON(t4, sa(AF_INET, "\1\2\3\4", 80))) == c[i].inet), exits(kid);
        assert(named(p, i ? "no-internet" : "no-write") == EPERM && !named(p, c[i].name)); /* no second one; the same again is no change */
        exits(p);
    }
    /* what we have no profile for doesn't run */
    struct proc *p = mkproc("sandbox-exec", 501), *app = mkproc("app", 501);
    p->tc = 1, p->ident = "com.apple.sandbox-exec";
    outn = 0, memset(out_, 0, sizeof out_);
    assert(named(p, "no-write-except-temporary") && strstr(out_, "sandbox-exec -n no-write-except-temporary: REFUSED, the program was not started"));
    fail_at = 0;
    assert(named(p, "no-internet") == ENOMEM);
    fail_at = 1;
    assert(named(p, "no-internet"));
    fail_at = -1;
    /* one that already has the very same profile, but only reported, isn't taken for held */
    static const int st[] = { 27, -1 };
    struct proc *rep = mkproc("rep", 501);
    mkops(st, 0, 0, 0, 0, 5, 0);
    anx_enforce_own = 4;
    assert(!apply(rep, 0) && !AS(rep, file_case(0)));
    rep->tc = 1, rep->ident = "com.apple.sandbox-exec";
    assert(apply(rep, 0) == EPERM);
    exits(rep), anx_enforce_own = 7;
    /* everybody else, and the way back: as it was */
    assert(!named(app, "no-write-except-temporary"));
    anx_enforce_own = 0;
    assert(!named(p, "no-internet") && !AS(p, file_case(10)));
    anx_enforce_own = 7;
    exits(p), exits(app);
}
static void test_given_open(void) {
    static const int ops[] = { 17, 26, 100, -1 }, none[] = { 26, 27, 158, -1 };
    outn = 0, memset(out_, 0, sizeof out_);
    mkops(none, 0, 0, 0, 0, 5, 0);
    struct proc *p = given();
    assert(!strstr(out_, "NOT HELD"));
    exits(p);
    mkops(ops, 0, 0, 0, 0, 5, 0), p = given();
    assert(strstr(out_, "sandbox-exec: NOT HELD, the profile limits these and nothing here asks: file-ioctl\n"));
    exits(p);
    /* a longer list than the line */
    int all[ANX_SB_OPS + 1];
    for (int i = 0; i < ANX_SB_OPS; i++) all[i] = i;
    all[ANX_SB_OPS] = -1;
    outn = 0, memset(out_, 0, sizeof out_);
    mkops(all, 0, 0, 0, 0, 5, 0), p = given();
    const char *l = strstr(out_, "NOT HELD");
    assert(l && strchr(l, '\n') - l < 800 && strstr(l, " and more\n"));
    exits(p);
    assert(!anx_P.given);
}
/* launchd as platform code: the trust list is there, so ansb_enforce_own holds somebody */
/* a library may be mapped as code only from where the profile says so; as data, or when nothing is held, from anywhere */
static void test_map(void) {
    struct vnode *in = mkfile("/lib", VREG), *out = mkfile("/evil", VREG);
    struct proc *app = mkproc("Map Helper", 501), *free_ = mkproc("free", 501), *rep = mkproc("reported", 501);
    mkprof(1, ANX_F_PATH, "\x43/lib\x0f\x0a", 0, 5, 0); /* the compiled form of: starts with /lib */
    assert(maps(free_, out, 5));
    trusted_launchd(1);
    anx_enforce_own = 0;
    assert(!apply(rep, 0) && maps(rep, out, 5));
    anx_enforce_own = 1;
    assert(!apply(app, 0) && maps(app, in, 5) && !maps(app, out, 5) && !maps(app, out, 4) && maps(app, out, 1) && maps(app, out, 3));
    assert(maps(app, 0, 5)); /* no file */
    exits(app), exits(rep);
    trusted_launchd(0), anx_enforce_own = 0;
}
static void test_sysctls(void) {
    struct proc *u = mkproc("sysctl", 501), *r = mkproc("sysctl", 0);
    int e;
    assert(!rd(u, anx_sysctl_unimpl, &e) && e == EPERM && !rd(u, anx_sysctl_denies, &e) && e == EPERM);
    assert(rd(r, anx_sysctl_unimpl, &e) > 100 && !e && rd(r, anx_sysctl_denies, &e) > 100 && !e);
    assert(rd(u, anx_sysctl_eval, &e) > 100 && !e); /* counters only */
}

/* ansb_enforce_proc goes by the whole name, in the hooks and in call 2 */
static void test_long_name(void) {
    struct proc *p = mkproc("com.apple.WebKit.WebContent.x", 501), *l = mkproc("launchd", 0);
    mkprof(1, ANX_F_PATH, "/x", 0, 5, 0);
    assert(!apply(p, 0) && !opens(p, vfind("/etc/closed", 11)));
    uint64_t ans = 0, r[7] = { (uintptr_t)&ans, (uint64_t)p->pid, (uintptr_t)"mach-lookup", 2, (uintptr_t)"com.x", 0, 0 };
    assert(!call(l, 2, r) && ans == 1);
    exits(p);
}

/* what a question costs is bounded, also in filters the kext answers */
static void test_budget(void) {
    static char x[200000];
    struct proc *p = mkproc("Enforced", 501);
    struct vnode *exe = mkfile("/x/prog", VREG), *f = vfind("/etc/closed", 11);
    struct cs_blob b = { x, sizeof x, 0 };
    p->exe = exe, exe->csb = &b;
    mkprof(65000, 0x57, "com.x.none", 0, 0, 5);
    assert(!apply(p, 0));
    ent_calls = 0;
    assert(!opens(p, f) && ent_calls <= (int)(2 * (ANX_SB_WORK / sizeof x)) + 2); /* denied: out of steps */
    exits(p);
    /* one it holds costs more: its XML is parsed */
    p = mkproc("Enforced", 501), p->exe = exe, p->ents[0] = "com.x.held=v";
    mkprof(1000, 0x58, "com.x.held", 0, 5, 5);
    for (uint32_t i = 0, node0 = (ANX_SB_HDR + 2 * ANX_SB_OPS + 7) & ~7u; i < 1000; i++) w16(node0 + 8 * i + 4, i + 1); /* matches go on */
    ent_calls = 0;
    assert(!apply(p, 0) && !opens(p, f) && ent_calls <= 24);
    exits(p);
    /* a program of the usual kind: 2 KB of entitlements, 40 such filters a question */
    p = mkproc("Enforced", 501), p->exe = exe, b.len = 2000;
    mkprof(40, 0x57, "com.x.none", 0, 0, 5);
    assert(!apply(p, 0) && opens(p, f));
    exits(p);
    p = mkproc("Enforced", 501);
    mkprof(5000, 0x39, 0, 1, 0, 5); /* file-attribute datavault */
    f->getattrs = 0;
    assert(!apply(p, 0) && opens(p, f) && f->getattrs == 1);
    exits(p);
    p = mkproc("Enforced", 501), p->exe = exe;
    mkprof(65000, 0x27, "/nothing", 0, 0, 5); /* process-path */
    getpaths = 0;
    assert(!apply(p, 0) && !opens(p, f) && getpaths <= (int)(ANX_SB_WORK / 500) + 1);
    exits(p);
    exe->path[0] = 0;
}

/* a container path that is too long is refused and not printed */
static void test_long_container(void) {
    static char big[ANX_CTR_PATH_MAX + 10];
    struct proc *m = mkproc("containermanagerd", 0), *q = mkproc("app", 501);
    m->ents[0] = anx_ent_manager;
    memset(big, 'p', sizeof big - 1);
    uint64_t r[3] = { (uint64_t)q->pid, q->uniq, (uintptr_t)big };
    outn = 0;
    assert(call(m, 66, r) == ENAMETOOLONG && !strstr(out_, "pppp"));
}

/* the log is full: a new pair of program and hook costs no path lookup and no lock */
static void test_full_log(void) {
    struct proc *p = mkproc("late", 501);
    cur = p;
    struct vnode *v = vfind("/etc/closed", 11);
    getpaths = 0;
    anx_h_vnode_check_access(0, (uint64_t)(uintptr_t)v, 0, 0, 0, 0);
    assert(getpaths == 1);
    uint32_t used = anx_L.used, over = anx_L.overflow;
    anx_L.used = ANX_LOG_HOOK_MAX;
    strcpy(p->name, "later");
    lck_spin_t *l = anx_lock;
    static lck_spin_t held = { 1 }; /* taking it would stop the test */
    anx_lock = &held;
    anx_h_vnode_check_access(0, (uint64_t)(uintptr_t)v, 0, 0, 0, 0);
    assert(getpaths == 1 && anx_L.overflow == over + 1);
    anx_lock = l, anx_L.used = used;
}

/* ---- launchd's question before it stops or restarts a job: every no for its own reason ---- */
static uint64_t sq[ANX_CALL2_REQ_LEN / 8], sq_ans;
static struct vnode *asker_ = V; /* the program of requesters that have none of their own; 0: not known */
static void sigreq(struct proc *r, struct proc *t, int sig) {
    if (r != t && !r->exe) r->exe = asker_;
    memset(sq, 0, sizeof sq);
    sq_ans = 0;
    sq[0] = (uintptr_t)&sq_ans, sq[1] = (uint64_t)r->pid, sq[2] = (uintptr_t)"signal", sq[3] = 0x34, sq[4] = (uint64_t)sig;
    sq[5] = 0x41000000, sq[6] = (uint64_t)r->ver, sq[14] = (uint64_t)t->pid, sq[15] = (uint64_t)t->ver;
}
static struct proc *sq_launchd;
static int sq_ask(void) { int e = call(sq_launchd, 2, sq); assert(!e); return !sq_ans; } /* 1: yes */
static int may(struct proc *r, struct proc *t, int sig) { sigreq(r, t, sig); int y = sq_ask(); assert(!r->refs && !t->refs); return y; }
/* a profile whose answer to "signal" hangs on one filter: match -> flags2, else flags */
static void sigprof(int id, unsigned arg, unsigned flags, unsigned flags2) {
    mkprof(1, id, 0, arg, flags, flags2);
    w16(ANX_SB_HDR + 2 * (uint32_t)anx_op_number("signal"), 0);
}
static void test_signal_target(void) {
    struct vnode *sh = mkfile("/bin/sh", VREG), *own = mkfile("/opt/homebrew/opt/x/bin/x", VREG), *finder = mkfile("/System/Library/CoreServices/Finder.app/Contents/MacOS/Finder", VREG),
                 *cfp = mkfile("/usr/sbin/cfprefsd", VREG), *local = mkfile("/usr/local/bin/x", VREG);
    struct proc *l = mkproc("launchd", 0), *u = mkproc("launchctl", 501), *su = mkproc("launchctl", 0), *o = mkproc("launchctl", 502);
    struct proc *agent = mkproc("sh", 501), *daemon = mkproc("sh", 0), *f = mkproc("Finder", 501), *c = mkproc("cfprefsd", 0), *b = mkproc("x", 501);
    int realpid = l->pid;
    l->pid = 1, sq_launchd = l;
    l->exe = own /* not by its path */, agent->exe = daemon->exe = sh, f->exe = finder, c->exe = cfp, b->exe = own;
    const int was = anx_enforce, ev = anx_eval_on;
    /* the table of genuine 27.3, in both modes; "root's job as its user" is what report mode answered yes to before */
    for (anx_enforce = 0; anx_enforce < 2; anx_enforce++)
        for (int s = 1; s < 32; s++) {
            assert(may(u, agent, s) && may(su, agent, s) && may(su, daemon, s) && may(u, b, s));
            assert(!may(u, daemon, s) && !may(o, agent, s) && !may(o, daemon, s));
            assert(!may(u, f, s) && !may(su, f, s) && !may(u, c, s) && !may(su, c, s) && !may(su, l, s) && !may(u, l, s));
        }
    anx_enforce = 0;
    assert(!may(u, agent, 0) && !may(u, agent, 32) && !may(su, daemon, -1));
    b->exe = local; assert(may(u, b, 15));
    b->exe = 0; assert(!may(u, b, 15)); /* its program is not known */
    b->exe = own, own->nameless = 1; assert(!may(u, b, 15)); own->nameless = 0;
    /* xnu's rule: real or effective user of the one, real or saved user of the other */
    b->svuid1 = 503; assert(may(u, b, 15)); /* real 501 */
    b->ruid1 = 503; assert(!may(u, b, 15)); /* effective 501 alone does not count for the target */
    b->svuid1 = 502; assert(may(u, b, 15)); b->ruid1 = b->svuid1 = 0;
    o->ruid1 = 502; assert(may(o, b, 15)); o->ruid1 = 0;
    /* a process that is gone, or whose pid somebody else has now */
    sigreq(u, agent, 15), sq[6]++; assert(!sq_ask());
    sigreq(u, agent, 15), sq[15]++; assert(!sq_ask());
    sigreq(u, agent, 15), sq[15] = agent->uniq; assert(!sq_ask());
    sigreq(u, agent, 15), sq[14] = 99999; assert(!sq_ask());
    sigreq(u, agent, 15), sq[1] = 99999; assert(!sq_ask());
    exits_ = agent; assert(!may(u, agent, 15)); exits_ = u; assert(!may(u, agent, 15)); exits_ = 0;
    /* a form nobody has seen */
    sigreq(su, daemon, 15), sq[3] = 0x45; assert(!sq_ask());
    sigreq(su, daemon, 15), sq[5] = 0x01000000; assert(!sq_ask());
    sigreq(su, daemon, 15), sq[5] |= 0x80000000; assert(!sq_ask());
    sigreq(su, daemon, 15), sq[4] |= 1ull << 32; assert(!sq_ask());
    sigreq(su, daemon, 15), sq[0] = 0; assert(call(l, 2, sq) == 0); /* a yes writes nothing, so a bad address is no error */
    sigreq(u, daemon, 15), sq[0] = 0; assert(call(l, 2, sq) == EFAULT); /* nowhere to put the no: an error, which is a no too */
    sigreq(su, f, 15), sq[0] = 0; assert(call(l, 2, sq) == EFAULT);
    /* no memory */
    fail_at = 0; assert(!may(su, daemon, 15)); fail_at = -1;
    /* the evaluator is off (ansb_eval=0, ansb_off=1): profiles are not known */
    anx_eval_on = 0; assert(!may(u, agent, 15) && !may(su, daemon, 15)); anx_eval_on = ev;
    /* the requester's profile counts in report mode too: denied, by number, by who the target is */
    struct proc *d = mkproc("launchctl", 501);
    sigprof(0x34, 9, 0, 5); assert(!apply(d, 0) && may(d, agent, 15) && !may(d, agent, 9) && !may(d, daemon, 15)); exits(d);
    d = mkproc("launchctl", 501), sigprof(0x34, 99, 5, 5); assert(!apply(d, 0)); for (int s = 1; s < 32; s++) assert(!may(d, agent, s)); exits(d);
    d = mkproc("launchctl", 0), sigprof(0x34, 99, 5, 5); assert(!apply(d, 0) && !may(d, daemon, 15)); exits(d);
    d = mkproc("sh", 501), sigprof(ANX_F_TARGET, 1, 5, 0); d->exe = sh; assert(!apply(d, 0) && !may(d, agent, 15) && !may(d, d, 15)); exits(d); /* (allow signal (target self)): the same as a plain (deny signal) once compiled */
    d = mkproc("sh", 501), sigprof(ANX_F_TARGET, 3, 0, 5); assert(!apply(d, 0) && !may(d, agent, 15)); exits(d); /* (deny signal (target others)) */
    d = mkproc("sh", 501), sigprof(ANX_F_TARGET, 2, 5, 0); assert(!apply(d, 0) && !may(d, agent, 15)); d->pgrp = agent->pid; assert(may(d, agent, 15)); exits(d);
    /* child or same sandbox: not worked out, so neither an allow nor a deny that hangs on it gives a yes */
    for (int v = 4; v < 6; v++) for (int n = 0; n < 2; n++) { d = mkproc("sh", 501), sigprof(ANX_F_TARGET, (unsigned)v, n ? 5 : 0, n ? 0 : 5); assert(!apply(d, 0) && !may(d, agent, 15)); exits(d); }
    /* a filter this kext does not compute, on the way to an allow */
    int k = 0;
    for (int id = 1; id <= ANX_SB_FILTER_MAX; id++)
        if (anx_sb_subject(id) == 'T' && id != ANX_F_TARGET && anx_sb_type(id) == 3) { d = mkproc("sh", 501), sigprof(id, 1, 0, 5); if (!apply(d, 0)) k++, assert(!may(d, agent, 15)); exits(d); }
    printf("signal target: %d filters about the target that are not computed\n", k);
    assert(k > 0);
    /* sandboxed by a built-in: only its name is known */
    d = mkproc("sh", 501); uint64_t r1[4] = { (uintptr_t)"no-network", 0, 0, 0 };
    assert(!call(d, 1, r1) && !may(d, agent, 15)); exits(d);
    anx_enforce = was, l->pid = realpid;
    /* every other question of call 2 is answered as before */
    uint64_t ans = 7, r[7] = { (uintptr_t)&ans, (uint64_t)u->pid, (uintptr_t)"signal", 0, 0, 0, 0 };
    assert(!call(l, 2, r) && ans == 7);
}

/* review of the signal question: what may not turn into a yes on the way in, and who counts as sandboxed */
static void test_signal_target_review(void) {
    struct proc *u = mkproc("launchctl", 501), *root = mkproc("sh", 0), *own = mkproc("sh", 501);
    root->exe = own->exe = mkfile("/bin/sh", VREG);
    assert(may(u, own, 15) && !may(u, root, 15));
    /* the request can't be read: an error, not "0, answer left as is" */
    int e = call(sq_launchd, 2, 0);
    printf("signal target: unreadable request -> %d\n", e);
    assert(e == EFAULT);
    /* the operation's name can't be read, or is too long, in a question about two processes */
    static char longop[100];
    memset(longop, 's', sizeof longop - 1);
    sigreq(u, root, 15), sq[2] = (uintptr_t)longop;
    assert(call(sq_launchd, 2, sq) || sq_ans);
    /* an app that has the App Sandbox entitlement and did not enter its sandbox: its rules are not known */
    struct proc *app = mkproc("App", 501);
    app->ents[0] = "com.apple.security.app-sandbox";
    assert(!may(app, own, 15));
    /* rules this kext does not hold (a built-in's name, bytes it can't parse) stay a no when a readable profile that
     * allows everything is put on top, which report mode lets through; also for a child */
    for (int bad = 0; bad < 2; bad++) {
        struct proc *b = mkproc("sh", 501), *kid = mkproc("launchctl", 501);
        uint64_t r1[4] = { (uintptr_t)"pure-computation", 0, 0, 0 };
        mkprof(1, 0x34, 0, 99, 0, 0), prof[0] ^= 0xff, prof[2] = prof[3] = 0xff;
        assert(bad ? !apply(b, 0) : !call(b, 1, r1));
        assert(!may(b, own, 15));
        sigprof(0x34, 99, 0, 0);
        assert(!apply(b, 0));
        assert(!may(b, own, 15));
        forks(b, kid);
        assert(!may(kid, own, 15));
        exits(kid), exits(b);
    }
    /* started with a profile registered earlier (call 59), which is not held here: a no, and no more than that */
    struct proc *rt = mkproc("tool", 501), *rkid = mkproc("launchctl", 501);
    assert(!exec_(rt, 0, "uuid:00112233-4455-6677-8899-aabbccddeeff", ""));
    assert(!may(rt, own, 15));
    assert(!anx_sbx_is_sandboxed(rt));
    forks(rt, rkid);
    assert(!may(rkid, own, 15));
    assert(!anx_sbx_is_sandboxed(rkid));
    sigprof(0x34, 99, 0, 0);
    assert(!apply(rkid, 0) && !may(rkid, own, 15));
    exits(rkid), exits(rt);
    /* another spelling of an Apple path (the volume does not tell case apart) */
    struct proc *d = mkproc("iostat", 501);
    d->exe = mkfile("/usr/SBIN/iostat", VREG);
    assert(!may(u, d, 15));
    d->exe = mkfile("/usr/sbinx/iostat", VREG);
    assert(may(u, d, 15));
}

/* every folder whose programs count as Apple's, and the nearest names that do not */
static void test_signal_folders(void) {
    static const char *const apple[] = { "/System/x/y", "/usr/libexec/y", "/usr/sbin/y", "/usr/lib/x/y", "/usr/share/x/y", "/usr/standalone/x/y", "/sbin/y", "/Library/Apple/x/y", "/SBIN/y", "/library/APPLE/y" };
    static const char *const others[] = { "/Systemx/y", "/usr/libexecx/y", "/usr/sbinx/y", "/usr/libx/y", "/usr/sharex/y", "/usr/standalonex/y", "/sbinx/y", "/Library/Applex/y", "/Library/y", "/bin/y", "/usr/bin/y",
                                          "/usr/local/sbin/y", "/opt/usr/lib/y", "/Users/ada/System/y" };
    struct proc *u = mkproc("launchctl", 501), *su = mkproc("launchctl", 0), *t = mkproc("y", 501);
    for (size_t i = 0; i < sizeof apple / sizeof *apple; i++) {
        t->exe = mkfile(apple[i], VREG);
        if (may(u, t, 15) || may(su, t, 15) || !may(t, t, 15)) printf("signal target: wrong for %s\n", apple[i]), assert(0);
    }
    for (size_t i = 0; i < sizeof others / sizeof *others; i++) {
        t->exe = mkfile(others[i], VREG);
        if (!may(u, t, 15) || !may(su, t, 15)) printf("signal target: wrong for %s\n", others[i]), assert(0);
    }
}

/* root in one of the two user ids only, as xnu's cansignal has it: the effective one counts, the real one alone is no root */
static void test_signal_half_root(void) {
    struct vnode *sh = mkfile("/bin/sh", VREG);
    struct proc *eff = mkproc("sudo", 0), *real = mkproc("dropped", 501), *ada = mkproc("sh", 501), *bob = mkproc("sh", 502), *root = mkproc("sh", 0);
    eff->exe = real->exe = ada->exe = bob->exe = root->exe = sh;
    eff->ruid1 = eff->svuid1 = 501 + 1, real->ruid1 = 0 + 1;
    assert(may(eff, ada, 15) && may(eff, bob, 15) && may(eff, root, 15));
    assert(may(real, ada, 15) && !may(real, bob, 15));
    assert(may(real, root, 15)); /* its real user is the target's real one: kill(2) allows that */
    root->ruid1 = root->svuid1 = 502 + 1; assert(!may(real, root, 15)); /* effective root alone does not make a target root's */
    real->ruid1 = 0, real->svuid1 = 0 + 1; root->ruid1 = root->svuid1 = 0;
    assert(!may(real, root, 15) && !may(real, bob, 15)); /* the requester's saved user does not count */
}

/* a requester or target that execs after it was looked up: what is read then belongs to another program */
static void test_signal_exec_meanwhile(void) {
    struct vnode *sh = mkfile("/bin/sh", VREG), *fin = mkfile("/System/Library/CoreServices/Finder.app/Contents/MacOS/Finder", VREG);
    struct proc *u = mkproc("launchctl", 501), *bob = mkproc("sh", 502), *own = mkproc("sh", 501), *root = mkproc("sh", 0);
    u->exe = bob->exe = own->exe = root->exe = sh;
    assert(!may(u, bob, 15));
    sigreq(u, bob, 15), creds_ = 0, setuid_ver = 1, setuid_ = u; assert(!sq_ask() && creds_ == 1); u->uid = 501;
    assert(!may(u, bob, 15) && may(u, own, 15));
    sigreq(u, root, 15), setuid_ = u; assert(!sq_ask() && !setuid_); u->uid = 501;
    sigreq(root, bob, 15), setuid_ = bob; assert(!sq_ask() && !setuid_); bob->uid = 502; /* the target: root may stop either, but it was not asked about this one */
    /* the same without a new version: the test's own proof that the user read was root's, and that only the version tells */
    sigreq(u, bob, 15), setuid_ver = 0, setuid_ = u; assert(sq_ask()); u->uid = 501;
    /* the target was Apple's and becomes the user's own, and the other way round */
    own->exe = fin; assert(!may(u, own, 15));
    sigreq(u, own, 15), swaps_to = sh, swaps_ = own; assert(!sq_ask() && !swaps_);
    assert(may(u, own, 15));
    sigreq(u, own, 15), swaps_to = fin, swaps_ = own; assert(!sq_ask() && !swaps_);
}

/* a program whose signature names a profile, started without the spawn attribute: nothing is recorded for it on that way */
static int exec_plain(struct proc *p, struct vnode *v) { int e = anx_c_check_execve(0, v, 0, 0, 0, 0, 0, p, 0, 0); assert(!locked); return e; }
static int exec_attr(struct proc *p, struct vnode *v) { static uint8_t a[ANX_SA_LEN]; int e = anx_c_check_execve(0, v, 0, 0, 0, 0, 0, p, a, sizeof a); assert(!locked); return e; }
static void test_signal_named_profile(void) {
#define ENTS(k, v) "\xfa\xde\x71\x71\0\0\0\0<?xml version=\"1.0\" encoding=\"UTF-8\"?><plist version=\"1.0\"><dict><key>" k "</key>" v "</dict></plist>"
    static const struct { const char *x; size_t n; int err, yes; const char *d; size_t dn; int de; } B[] = {
        { ENTS("com.apple.private.sandbox.profile", "<string>x</string>"), sizeof ENTS("com.apple.private.sandbox.profile", "<string>x</string>") - 1, 0, 0 },
        { ENTS("com.apple.private.sandbox.profile:macos", "<string>x</string>"), sizeof ENTS("com.apple.private.sandbox.profile:macos", "<string>x</string>") - 1, 0, 0 },
        { ENTS("com.apple.private.sandbox.profile:embedded", "<true/>"), sizeof ENTS("com.apple.private.sandbox.profile:embedded", "<true/>") - 1, 0, 0 },
        { ENTS("com.apple.private.sandbox.profile", "<array><string>x</string></array>"), sizeof ENTS("com.apple.private.sandbox.profile", "<array><string>x</string></array>") - 1, 0, 0 },
#define NAMED(k, v) ENTS(k, v), sizeof ENTS(k, v) - 1
        { NAMED("seatbelt-profiles", "<array><string>temporary-sandbox</string></array>"), 0, 0 }, /* the older key, a list */
        { NAMED("seatbelt-profiles", "<array/>"), 0, 0 },
        { NAMED("seatbelt-profiles", "<string>no-such-profile</string>"), 0, 0 },
        { NAMED("seatbelt-profile", "<array><string>x</string></array>"), 0, 1 },
        { ENTS("com.apple.private.sandbox.profil", "<string>x</string>"), sizeof ENTS("com.apple.private.sandbox.profil", "<string>x</string>") - 1, 0, 1 },
        { ENTS("com.apple.security.network.client", "<true/>"), sizeof ENTS("com.apple.security.network.client", "<true/>") - 1, 0, 1 },
        { 0, 0, 0, 1 }, /* signed, no entitlements */
        { 0, 0, 80, 0 }, /* they can't be read */
#define DER(k) "p\x40\x02\x01\x01\xb0\x3b\x30\x39\x0c\x21" k "\x0c\x01x"
        { 0, 0, 0, 0, DER("com.apple.private.sandbox.profile"), sizeof DER("com.apple.private.sandbox.profile") - 1, 0 }, /* only in the DER copy */
        { 0, 0, 0, 0, DER("seatbelt-profiles"), sizeof DER("seatbelt-profiles") - 1, 0 },
        { 0, 0, 0, 1, DER("seatbelt-profile"), sizeof DER("seatbelt-profile") - 1, 0 },
        { 0, 0, 0, 1, DER("com.apple.private.sandbox.profil"), sizeof DER("com.apple.private.sandbox.profil") - 1, 0 },
        { 0, 0, 0, 0, 0, 0, 80 }, /* only the DER copy can't be read */
    };
    struct vnode *sh = mkfile("/bin/sh", VREG), *v = mkfile("/opt/named", VREG); /* one file for all of them */
    struct proc *own = mkproc("sh", 501);
    own->exe = sh;
    for (size_t i = 0; i < sizeof B / sizeof *B; i++) {
        struct cs_blob c = { .xml = B[i].x, .len = B[i].n, .err = B[i].err, .der = B[i].d, .dlen = B[i].dn, .derr = B[i].de };
        v->csb = &c;
        struct proc *p = mkproc("named", 501), *q = mkproc("named", 501), *kid = mkproc("launchctl", 501);
        /* it was running before this kext saw an exec */
        p->exe = v; assert(may(p, own, 15) == B[i].yes);
        /* started: its child and what it execs next stay unknown, though their own signatures say nothing */
        q->exe = v; exec_plain(q, v); assert(may(q, own, 15) == B[i].yes);
        assert(!forks(q, kid)), kid->exe = sh; exec_plain(kid, sh); assert(may(kid, own, 15) == B[i].yes);
        q->exe = sh; exec_plain(q, sh); assert(may(q, own, 15) == B[i].yes);
        sigprof(0x34, 99, 0, 0); assert(!apply(q, 0) && may(q, own, 15) == B[i].yes); /* nor with a readable profile on top */
        assert(!anx_sbx_is_sandboxed(q) || B[i].yes || anx_proc_get(&anx_P, q->uniq)->prof); /* for nobody else it counts as sandboxed by that */
        exits(kid), exits(q), exits(p);
        /* the same start with the spawn attribute, which names nothing or only a container (xpcproxy, for a job that has one): the
         * kernel is told that the label changes, and the program, what it starts and what it execs next stay unknown all the same */
        struct proc *a = mkproc("named", 501), *akid = mkproc("launchctl", 501);
        a->exe = v;
        assert(exec_attr(a, v) == 1);
        int e = exec_(a, &c, "", "com.x.y"), killed = B[i].err || i < 2 || i == 3; /* unreadable, or :macos and the plain key with no built-in's name */
        assert(e == (killed ? EINVAL : 0));
        if (!killed) {
            assert(may(a, own, 15) == B[i].yes);
            assert(!forks(a, akid)), akid->exe = sh; exec_plain(akid, sh); assert(may(akid, own, 15) == B[i].yes);
            a->exe = sh; exec_plain(a, sh); assert(may(a, own, 15) == B[i].yes);
            sigprof(0x34, 99, 0, 0); assert(!apply(a, 0) && may(a, own, 15) == B[i].yes);
        }
        exits(akid), exits(a), v->csb = 0;
    }
    /* the requester's program is not known */
    struct proc *lost = mkproc("launchctl", 501);
    asker_ = 0; assert(!may(lost, own, 15)); asker_ = V; assert(may(lost, own, 15));
    /* no memory to remember it: then nobody without a held profile gets a yes */
    struct cs_blob c = { B[0].x, B[0].n, 0 };
    v->csb = &c;
    struct proc *p = mkproc("named", 501);
    assert(may(own, own, 15));
    fail_at = 0; exec_plain(p, v); fail_at = -1;
    assert(anx_blind_lost && !may(own, own, 15));
    anx_blind_lost = 0;
    struct proc *pa = mkproc("named", 501);
    fail_at = 0; assert(exec_attr(pa, v) == 1); fail_at = -1;
    assert(anx_blind_lost && !may(own, own, 15));
    anx_blind_lost = 0, v->csb = 0; assert(may(own, own, 15));
    /* a rule that hangs on a state flag: on a Mac it could be set, so neither an allow nor a deny by it gives a yes */
    for (int n = 0; n < 2; n++) {
        struct proc *d = mkproc("sh", 501); d->exe = sh;
        sigprof(ANX_F_STATE_FLAG, 1, n ? 5 : 0, n ? 0 : 5);
        memmove(prof + ANX_SB_HDR + 8, prof + ANX_SB_HDR, prof_len - ANX_SB_HDR); /* room for a table of four flags, all of one name */
        memset(prof + ANX_SB_HDR, 0, 8), prof[6] = 4, prof_len += 8;
        w16(prof_len, 5), memcpy(prof + prof_len + 2, "flag", 5), prof_len += 7;
        assert(!apply(d, 0) && anx_proc_get(&anx_P, d->uniq)->prof && !anx_sbx_is_blind(d)); /* it is a profile this kext can read */
        assert(!may(d, own, 15) && !may(d, d, 15)); exits(d);
    }
}

/* a process may stop its own job, also one of Apple's: both tokens name the same pid and the same pid version */
static void test_signal_self(void) {
    struct vnode *disp = mkfile("/System/Library/CoreServices/Folder Actions Dispatcher.app/Contents/MacOS/Folder Actions Dispatcher", VREG), *sh = mkfile("/bin/sh", VREG);
    struct proc *me = mkproc("FolderActionsDi", 501), *kid = mkproc("helper", 501), *job = mkproc("submitted", 501), *kidsh = mkproc("sh", 501), *root = mkproc("sysd", 0), *u = mkproc("launchctl", 501), *su = mkproc("launchctl", 0);
    me->exe = kid->exe = job->exe = root->exe = disp, kidsh->exe = u->exe = su->exe = sh;
    const int was = anx_enforce, ev = anx_eval_on;
    /* a child, a job it submitted and another job of its user, all with Apple's program. Their pid versions are made the same as
     * its own: the pid alone has to tell them apart */
    kid->ppid = me->pid, kid->pgrp = me->pid, kid->ver = job->ver = root->ver = me->ver;
    for (anx_enforce = 0; anx_enforce < 2; anx_enforce++)
        for (int s = 1; s < 32; s++) {
            assert(may(me, me, s) && may(root, root, s));
            assert(!may(me, kid, s) && !may(kid, me, s) && !may(me, job, s) && !may(job, me, s) && !may(me, root, s) && !may(root, me, s));
            assert(!may(u, me, s) && !may(su, me, s) && !may(su, root, s));
        }
    anx_enforce = 0;
    assert(may(me, kidsh, 15)); /* the user's own job: rule as before */
    assert(!may(me, me, 0) && !may(me, me, 32));
    /* the pid is somebody else's now: one token old, the other old, both old and equal */
    sigreq(me, me, 15), sq[6]++; assert(!sq_ask());
    sigreq(me, me, 15), sq[15]++; assert(!sq_ask());
    sigreq(me, me, 15), sq[6]++, sq[15]++; assert(!sq_ask());
    sigreq(me, me, 15), sq[6] = sq[15] = me->uniq; assert(!sq_ask());
    /* it execs between the two lookups: each token was right when it was looked at, but they name two programs */
    sigreq(me, me, 15), sq[15]++, execs_ = me, finds_ = 0; assert(!sq_ask()); assert(finds_ == 2 && sq[15] == (uint64_t)me->ver); execs_ = 0;
    assert(may(me, me, 15));
    /* leaving, or its program is not known */
    exits_ = me; assert(!may(me, me, 15)); exits_ = 0;
    me->exe = 0; assert(!may(me, me, 15)); me->exe = disp;
    disp->nameless = 1; assert(!may(me, me, 15)); disp->nameless = 0;
    /* tokens or request that can't be read: an error, and no yes */
    sigreq(me, me, 15), sq[0] = 0; assert(call(sq_launchd, 2, sq) == 0); /* a yes writes nothing */
    sigreq(me, me, 9), sq[6]++, sq[0] = 0; assert(call(sq_launchd, 2, sq) == EFAULT);
    assert(call(sq_launchd, 2, 0) == EFAULT);
    sigreq(me, me, 9), readable_ = 0x38; assert(call(sq_launchd, 2, sq) == EFAULT); /* the target's token lies behind what can be read */
    sigreq(me, me, 9), readable_ = 8; assert(call(sq_launchd, 2, sq) == EFAULT); readable_ = 0;
    /* its own profile still wins, in report mode too: every signal, this one, to itself, only to others */
    struct proc *d = mkproc("FolderActionsDi", 501); d->exe = disp;
    sigprof(0x34, 99, 5, 5); assert(may(d, d, 15) && !apply(d, 0)); for (int s = 1; s < 32; s++) assert(!may(d, d, s)); exits(d);
    d = mkproc("FolderActionsDi", 501), d->exe = disp, sigprof(0x34, 9, 0, 5); assert(!apply(d, 0) && may(d, d, 15) && !may(d, d, 9)); exits(d);
    d = mkproc("FolderActionsDi", 501), d->exe = disp, sigprof(ANX_F_TARGET, 1, 0, 5); assert(!apply(d, 0) && !may(d, d, 9)); exits(d);
    d = mkproc("FolderActionsDi", 501), d->exe = disp, sigprof(ANX_F_TARGET, 1, 5, 0); assert(!apply(d, 0) && !may(d, d, 9)); exits(d); /* what (deny signal) is compiled to */
    d = mkproc("FolderActionsDi", 501), d->exe = disp, sigprof(0x34, 99, 0, 5); assert(!apply(d, 0) && may(d, d, 9)); exits(d); /* one that allows signals */
    /* rules not held here, an app that didn't enter its App Sandbox, evaluator off */
    uint64_t r1[4] = { (uintptr_t)"pure-computation", 0, 0, 0 };
    d = mkproc("FolderActionsDi", 501), d->exe = disp; assert(!call(d, 1, r1) && !may(d, d, 9));
    sigprof(0x34, 99, 0, 0); assert(!apply(d, 0) && !may(d, d, 9)); exits(d); /* nor with a second profile on top that allows all */
    d = mkproc("FolderActionsDi", 501), d->exe = disp, d->ents[0] = "com.apple.security.app-sandbox"; assert(!may(d, d, 9));
    anx_eval_on = 0; assert(!may(me, me, 15)); anx_eval_on = ev;
    anx_enforce = was;
}

/* ---- asking before Documents, Desktop, Downloads (ask.h) ---- */
static struct proc *sbd;
static int answer_, all_answer = 1, tickles;
static int32_t sent_id(void) { return last_id; }
static uint32_t at32(uint32_t o) { uint32_t v; memcpy(&v, sent + o, 4); return v; }
static int verdict(struct proc *p, int32_t id, int32_t v) { int32_t a[4] = { id, 0, v, 0 }; return call(p, 33, a); }
static int says(void) { assert(!verdict(sbd, sent_id(), last_all ? all_answer : answer_)); return 0; }
static int silent(void) { clock_ += 1000000000ull; return 35; } /* a second goes by */
static int thinks(void) { /* the question stands on the screen for 100 s, then the answer */
    int32_t a[2] = { sent_id(), 0 };
    clock_ += 1000000000ull;
    if (!last_all && tickles++ < 100) { if (tickles % 10 == 0) assert(!call(sbd, 41, a)); return 35; }
    return says();
}
static int signalled(void) { return EINTR; }
static int changes_then_says(void) { assert(!call(sbd, 40, 0)); return says(); }
static int open_e(struct proc *p, struct vnode *v);
#define SECS(t) ((clock_ - (t)) / 1000000000ull)
static struct proc *finder; static struct vnode *finder_f; static int finder_opened;
static int silent_finder_opens(void) { /* somebody waits; the Finder opens a file: at once, without a message */
    const uint64_t t = clock_; const int n = nall;
    assert(!open_e(finder, finder_f) && clock_ == t && nall == n && anx_ask_st.waiting == 1);
    return finder_opened++, silent();
}
static int port_after_20(void) { clock_ += 1000000000ull; if (!no_port) { clock_ -= 1000000000ull; return says(); } static int n; if (++n == 20) no_port = 0; return 35; }
static int others_first_after_40(void) { static int n; silent(); if (++n == 40) assert(verdict(sbd, 77777777, 0) == ESRCH); return 35; }
static int accesses(struct proc *p, struct vnode *v) { struct proc *o = cur; cur = p; int e = anx_k_vnode_check_access(0, v, 0, 2 << 6); cur = o; assert(!locked); return e; }
/* copyfile(2), clonefile(2), link(2): src is read, old is what the copy writes over */
static int copies(struct proc *p, struct vnode *src, struct vnode *old) { struct proc *o = cur; cur = p; int e = anx_k_vnode_check_copyfile(0, V, 0, old, 0, src, 0, 0, 0, 0); cur = o; assert(!locked); return e; }
static int clones(struct proc *p, struct vnode *src) { struct proc *o = cur; cur = p; int e = anx_k_vnode_check_clone(0, V, 0, src, 0, 0); cur = o; assert(!locked); return e; }
static int links(struct proc *p, struct vnode *src) { struct proc *o = cur; cur = p; int e = anx_k_vnode_check_link(0, V, 0, src, 0, 0); cur = o; assert(!locked); return e; }
static int open_as(struct proc *p, struct vnode *v, int acc) { struct proc *o = cur; cur = p; int e = anx_v_open(0, v, 0, acc); cur = o; assert(!locked); return e; }
static int open_e(struct proc *p, struct vnode *v) { return open_as(p, v, ANX_FREAD); }
/* Quarantine: the program that answers for a process is the one its `exe` name says, else itself */
struct resp { uint8_t id[23]; int refs; };
static struct resp resp_[4];
static struct proc *resp_p[16]; static int resp_i[16], nresp;
static int resp_for(struct proc *p, int fl, void **out) { for (int i = 0; i < nresp; i++) if (resp_p[i] == p) return resp_[resp_i[i]].refs++, *out = &resp_[resp_i[i]], 0; return ENOMEM; }
static void resp_release(void *r) { ((struct resp *)r)->refs--; }
static void *resp_pid(void *r, int which) { return which ? 0 : ((struct resp *)r)->id; }
static void runs_for(struct proc *p, int i) { resp_p[nresp] = p, resp_i[nresp++] = i, resp_[i].id[0] = (uint8_t)(i + 1); }

struct ident { int refs; char path[64]; char pad[0x70 - 68]; void *ents; void *elsewhere; };
static struct ident id_;
static int reader; /* 1: Quarantine's reader looks at another place, 2: and another program has put its own there meanwhile */
static void *other_cpu; /* what another CPU has read from the place while it was there */
static const char *build_ = ""; static int nbuild;
int kernel_sysctlbyname(const char *n, void *o, size_t *l, void *nw, size_t nl) {
    assert(!strcmp(n, "kern.osversion") && !nw && !nl), nbuild++;
    if (strlen(build_) + 1 > *l) return ENOMEM;
    return *l = strlen(build_) + 1, memcpy(o, build_, *l), 0;
}
static int id_for(struct proc *p, int fl, void **out) { return id_.refs++, *out = &id_, 0; }
static void id_release(void *i) { ((struct ident *)i)->refs--; }
static void *id_path(void *i) { return ((struct ident *)i)->path; }
static void *id_ents(void *i) {
    struct ident *d = i;
    if (!reader) return d->ents;
    if (d->ents) other_cpu = d->ents;
    if (reader == 2 && d->ents) d->ents = others_own;
    return d->elsewhere;
}
static void test_resp(void) {
    void *was[ANX_RESP_SLOTS];
    memcpy(was, anx_resp, sizeof was);
    _Static_assert(offsetof(struct ident, ents) == 0x70, "as in spec/20");
    anx_resp[0] = id_for, anx_resp[2] = id_release, anx_resp[4] = id_path, anx_resp[9] = id_ents;
    static struct vnode v = { "/A/Terminal", VREG }, v2 = { "/bin/ls", VREG };
    char x[] = "\0\0\0\0\0\0\0\0<dict><key>com.apple.private.tcc.allow</key><array><string>kTCCServiceAll</string></array><key>other</key><true/>"
               "<key>com.apple.private.tcc.allow-prompting</key><array><string>kTCCServiceAll</string></array><key>more</key><true/></dict>";
    char allows[] = "12345678<dict><key>com.apple.private.tcc.allow</key><array><string>kTCCServiceAll</string></array></dict>";
    struct cs_blob good = { x, sizeof x - 1, 0 }, plain = { "12345678<dict><key>other</key><true/></dict>", 44, 0 }, bad = { "12345678<array>com.apple.private.tcc.</array>", 45, 0 },
                   silent = { allows, sizeof allows - 1, 0 };
    struct proc *t = mkproc("Terminal", 501), *l = mkproc("ls", 501), *a = mkproc("app", 501);
    t->platform = l->platform = 2, t->exe = a->exe = &v, l->exe = &v2, v.csb = v2.csb = &good;
    strcpy(id_.path, "/A/Terminal");
    const int mode = anx_ask_mode;
    anx_ask_mode = ANX_ASK_ON;
    /* The place is known for one build of macOS. Before launchd has said which one this is: nothing written, asked again. On another: nothing
     * written, said once. The tests below are the third case, so this runs in a child: what was found out is kept */
    static const char *const builds[] = { "26C63", "26C6", "26C622", "27A1", "a build's name that is far too long for it" };
    for (unsigned i = 0; i < sizeof builds / sizeof builds[0]; i++) {
        const pid_t c = fork();
        if (!c) {
            anx_k_proc_notify_exec_complete(t);
            assert(nbuild == 1 && !id_.ents && !id_.refs);
            outn = 0, out_[0] = 0, build_ = builds[i];
            for (int n = 0; n < 3; n++) anx_k_proc_notify_exec_complete(t);
            assert(!id_.ents && !id_.refs && !ndict && !anx_resp_given);
            const char *line = strstr(out_, "is not 26C62");
            assert(i == 4 ? !line : line && strstr(out_, builds[i]) && !strstr(line + 1, "is not 26C62") && nbuild == 2);
            build_ = "26C62", anx_k_proc_notify_exec_complete(t);
            assert(i == 4 ? !!id_.ents : !id_.ents); /* what it once was, it stays until the next start */
            _exit(0);
        }
        int st; assert(waitpid(c, &st, 0) == c && !st);
    }
    build_ = "26C62";
    anx_k_proc_notify_exec_complete(l); /* not its own identity */
    anx_k_proc_notify_exec_complete(a); /* no program of the system */
    const int nun = nunser;
    v.csb = &plain, anx_k_proc_notify_exec_complete(t);
    assert(nunser == nun); /* most programs: nothing of tccd's in the text, so it isn't even parsed */
    v.csb = &bad, anx_k_proc_notify_exec_complete(t);
    v.csb = &silent, anx_k_proc_notify_exec_complete(t); /* may do things without a question: not handed on to its children */
    const size_t big = ANX_RESP_XML_MAX + 1;
    char *huge_x = calloc(1, big + 1);
    memcpy(huge_x, x, sizeof x - 1);
    struct cs_blob huge = { huge_x, big, 0 };
    v.csb = &huge, anx_k_proc_notify_exec_complete(t); /* longer than any real one: not read */
    assert(!id_.ents && !ndict);
    free(huge_x), v.csb = &good;
    for (anx_ask_mode = ANX_ASK_OFF; anx_ask_mode < ANX_ASK_ON; anx_ask_mode++) { /* questions not on: nobody gets anything */
        anx_k_proc_notify_exec_complete(t);
        assert(!id_.ents && !ndict && !id_.refs);
    }
    for (nodict = 1; nodict < 3; nodict++) {
        anx_k_proc_notify_exec_complete(t);
        assert(!id_.ents && !ndict && !id_.refs && !anx_resp_given && !anx_resp_ents_off);
    }
    nodict = 0, anx_k_proc_notify_exec_complete(t);
    void *d = id_.ents; /* this one entitlement and nothing else */
    assert(d && ndict == 1 && !strcmp(d, "<dict><key>com.apple.private.tcc.allow-prompting</key><array><string>kTCCServiceAll</string></array>") && anx_resp_given == 1);
    anx_k_proc_notify_exec_complete(t);
    assert(id_.ents == d && ndict == 1); /* once */
    osobject_release(d), id_.ents = 0; /* as Quarantine does when the identity goes */
    assert(!ndict);
    /* the place is taken while we make ours: ours is released, once, and the other stays */
    taken = &id_.ents, anx_k_proc_notify_exec_complete(t);
    assert(id_.ents == others_own && !ndict && !anx_resp_ents_off && anx_resp_given == 1 && !id_.refs);
    /* The reader says something else: taken out again. Another CPU may have read it in between, so it must still be whole
     * (the address checker sees a use after free) and it is never released. Nor if somebody else's is there by then */
    for (reader = 1; reader < 3; reader++) {
        id_.ents = 0, anx_resp_ents_off = 0, ndict = 0;
        anx_k_proc_notify_exec_complete(t);
        assert(id_.ents == (reader == 2 ? others_own : 0) && anx_resp_ents_off && !id_.refs && !v.refs && !v2.refs && anx_resp_given == 1);
        assert(other_cpu && !strncmp(other_cpu, "<dict><key>com.apple.private.tcc.allow-prompting", 48) && ndict == 1);
        free(other_cpu), other_cpu = 0;
    }
    id_.ents = 0, ndict = 0;
    reader = 0, anx_k_proc_notify_exec_complete(t);
    assert(!id_.ents);
    anx_resp_ents_off = 0, anx_ask_mode = mode;
    memcpy(anx_resp, was, sizeof was);
    exits(t), exits(l), exits(a);
}

static void test_ask(void) {
    int n0;
    struct vnode *d = mkfile("/Users/u/Documents", VDIR), *f = mkfile("/Users/u/Documents/a.txt", VREG), *big = mkfile("/USERS/u/DOCUMENTS/B.txt", VREG),
                 *desk = mkfile("/Users/u/Desktop/x", VREG), *home = mkfile("/Users/u/DocumentsX/x", VREG), *own = mkfile("/Users/u/Documents/Own.txt", VREG),
                 *data = mkfile("/System/Volumes/Data/Users/u/Downloads/z", VREG), *shared = mkfile("/Users/Shared/Documents/x", VREG);
    void *was0 = anx_resp[0], *was2 = anx_resp[2], *was8 = anx_resp[8];
    anx_resp[0] = resp_for, anx_resp[2] = resp_release, anx_resp[8] = resp_pid;
    anx_ask_mode = ANX_ASK_ON;
    sbd = mkproc("com.apple.sandboxd", 0);
    sbd->platform = 2, sbd->ents[0] = "com.apple.private.security.sandbox-user-authority";
    struct proc *app = mkproc("app", 501), *child = mkproc("ls", 501), *other = mkproc("other", 501), *u2 = mkproc("app", 502), *root = mkproc("daemon", 0);
    runs_for(app, 0), runs_for(child, 0), runs_for(other, 1), runs_for(u2, 0), runs_for(root, 2);
    child->platform = 1;

    /* before any user is logged in nobody is asked */
    while_asleep = says, answer_ = 1, nsent = 0;
    assert(!open_e(root, f) && !nsent);

    /* sandboxd has never answered: refused after 60 s, said in the log and in the list; meanwhile no lock is held and the
     * holder of a right of its own (the Finder) isn't kept waiting. Then a minute without trying, then 5 s each */
    char holds_x[] = "12345678<dict><key>com.apple.private.tcc.allow</key><array><string>kTCCServiceSystemPolicyAllFiles</string></array></dict>";
    struct cs_blob holds_b = { holds_x, sizeof holds_x - 1, 0 };
    static struct vnode finder_v = { "/A/Finder", VREG };
    finder = mkproc("Finder", 501), finder_f = f, finder->platform = 2, finder->exe = &finder_v, finder_v.csb = &holds_b;
    while_asleep = silent_finder_opens;
    uint64_t t0 = clock_;
    outn = 0, memset(anx_ask_refs, 0, sizeof anx_ask_refs);
    assert(open_e(app, f) == EPERM && !nsent && nall == 1 && SECS(t0) == 60 && finder_opened == 60 && !anx_ask_waits);
    assert(strstr(out_, "ASK FAILED") && strstr(out_, "It has not answered since the start") && strstr(out_, "ansb_ask=1") && anx_ask_refs[0].n == 1 && anx_ask_refs[0].by == ANX_ASK_BY_SILENCE);
    while_asleep = silent, t0 = clock_, outn = 0;
    assert(open_e(app, f) == EPERM && open_e(other, d) == EPERM && accesses(app, f) == EPERM && nall == 1 && SECS(t0) == 0 && anx_ask_st.unproven == 4);
    assert(strstr(out_, "other(") && strstr(out_, "sandboxd gave no answer") && !strstr(out_, "app("));
    clock_ += 61000000000ull, t0 = clock_;
    assert(open_e(app, f) == EPERM && nall == 2 && SECS(t0) == 5);
    /* a signal ends that wait too, and it is no yes */
    clock_ += 61000000000ull, anx_ask_missed = 0, while_asleep = signalled, t0 = clock_;
    assert(open_e(app, f) == EINTR && SECS(t0) == 0 && nall == 3 && !anx_ask_waits);
    /* sandboxd's port isn't there, or takes nothing: tried each second, as long as the wait lasts */
    while_asleep = silent, no_port = 1, t0 = clock_;
    assert(open_e(app, f) == EPERM && nall == 3 && SECS(t0) == 60 && !anx_ask_waits && !ncopies);
    no_port = 0, clock_ += 61000000000ull, anx_ask_missed = 0, send_error = 1, t0 = clock_;
    assert(open_e(app, f) == EPERM && nall == 63 && SECS(t0) == 60 && !nsent && !anx_ask_waits && !ncopies);
    /* the answer comes too late for the program that asked: no yes for it, but the next one needn't wait for the minute to end */
    send_error = 0, answer_ = 0;
    assert(verdict(app, last_id, 1) == EPERM && anx_now() < anx_ask_pause && verdict(sbd, last_id, 12) == ESRCH && anx_now() < anx_ask_pause && !anx_ask_proven);
    assert(verdict(sbd, last_id, 1) == ESRCH && anx_ask_proven);
    while_asleep = says;
    assert(!open_e(app, f) && nsent == 1 && !call(sbd, 40, 0));
    /* the port comes up after 20 s: asked then, and the answer counts. Somebody else's first answer starts a waiting question's time anew */
    anx_ask_proven = anx_ask_missed = 0, no_port = 1, while_asleep = port_after_20, t0 = clock_;
    assert(!open_e(app, f) && nsent == 2 && SECS(t0) == 20 && !call(sbd, 40, 0));
    anx_ask_proven = 0, while_asleep = others_first_after_40, t0 = clock_;
    assert(open_e(app, f) == EPERM && anx_ask_proven && SECS(t0) == 40 + 30);
    clock_ += 61000000000ull, answer_ = 1, anx_ask_st.lost = 0;
    exits(finder), finder_v.csb = 0;

    /* a folder opened only to search it (a save panel's file is written that way), a program only to run it: no question, not even
       after a no (27.3); O_EVTONLY and anything that reads, writes or makes a file does ask */
    while_asleep = says, nsent = 0;
    assert(!open_as(app, d, 0x40100000) && !open_as(app, f, 0x40000000) && !nsent);
    /* the question, answered with no: refused; remembered for the program with all it starts, not for other programs and users */
    assert(open_e(app, f) == EPERM && nsent == 1 && !anx_ask_waits);
    assert(at32(0) == 0x80000011 && at32(4) == sent_n && at32(0x1c) == 0x13392f78 && at32(0x20) == 1 && at32(0x30) == at32(sent_n - 4) && ctx_n == 16 && !memcmp(ctx_ + 8, "\0\0\0\0\0\0\0", 8)); /* its end mark */
    assert(at32(0x3c) == 501 && at32(0x3c + 20) == (uint32_t)app->pid && at32(0x3c + 28) == (uint32_t)app->ver);
    assert(at32(0x64) == 39 && !strcmp((char *)sent + 0x68, "kTCCServiceSystemPolicyDocumentsFolder") && sent_n == 0x68 + 40 + 8 && at32(sent_n - 8) == 1);
    assert(open_e(app, d) == EPERM && open_e(app, big) == EPERM && open_e(child, f) == EPERM && accesses(app, f) == EPERM && nsent == 1);
    assert(!open_as(app, d, 0x40100000) && !open_as(app, f, 0x40000000) && nsent == 1);
    assert(open_as(app, d, 0x8001) == EPERM && open_as(app, d, 0x40108000) == EPERM && open_as(app, f, 0x40000000 | ANX_FREAD) == EPERM &&
           open_as(app, f, 0x40000000 | ANX_FWRITE) == EPERM && open_as(app, f, 0x40000000 | ANX_O_TRUNC) == EPERM && open_as(app, f, 0x40000000 | ANX_O_CREAT) == EPERM && nsent == 1);
    answer_ = 0;
    assert(!open_e(app, desk) && nsent == 2 && !strcmp((char *)sent + 0x68, "kTCCServiceSystemPolicyDesktopFolder")); /* a place of its own */
    assert(!open_e(other, f) && nsent == 3 && !open_e(u2, f) && nsent == 4 && !open_e(other, d) && nsent == 4);
    assert(!open_e(other, data) && nsent == 5 && !strcmp((char *)sent + 0x68, "kTCCServiceSystemPolicyDownloadsFolder"));
    assert(!open_e(app, home) && !open_e(app, shared) && nsent == 5);
    /* a program of the system counts for itself: the Terminal's no isn't its no, its yes not the Terminal's yes */
    child->platform = 2;
    assert(!open_e(child, f) && nsent == 6 && open_e(app, f) == EPERM && nsent == 6);

    /* a program of the system that holds the right itself (System Settings' privacy page): nobody is asked */
    {
        char all_x[] = "12345678<dict><key>com.apple.private.tcc.allow</key><array><string>kTCCServiceCalendar</string><string>kTCCServiceSystemPolicyAllFiles</string></array></dict>",
             one_x[] = "12345678<dict><key>com.apple.private.tcc.allow</key><array><true/><string>kTCCServiceSystemPolicyDownloadsFolder</string></array></dict>";
        struct cs_blob all_b = { all_x, sizeof all_x - 1, 0 }, one_b = { one_x, sizeof one_x - 1, 0 };
        static struct vnode ve = { "/A/Settings", VREG };
        struct proc *s = mkproc("Settings", 501), *i = mkproc("osinstallersetupd", 501);
        const int n1 = nsent, dicts = ndict;
        runs_for(s, 3), runs_for(i, 3);
        i->csid = "com.apple.installer.osinstallersetupd";
        s->exe = i->exe = &ve, ve.csb = &all_b, answer_ = 1;
        assert(open_e(s, f) == EPERM && nsent == n1 + 1); /* not of the system: its claim counts for nothing */
        assert(!call(sbd, 40, 0));
        s->platform = i->platform = 2;
        assert(!open_e(s, f) && !accesses(s, data) && nsent == n1 + 1);
        assert(open_e(i, f) == EPERM && nsent == n1 + 2);
        assert(!call(sbd, 40, 0));
        ve.csb = &one_b;
        assert(open_e(s, f) == EPERM && nsent == n1 + 3 && !open_e(s, data) && nsent == n1 + 3 && ndict == dicts && !ve.refs);
        assert(!call(sbd, 40, 0));
        /* each condition by itself: the claim of a program not of the system, all services at once, things of another kind */
        char every_x[] = "12345678<dict><key>com.apple.private.tcc.allow</key><array><string>kTCCServiceAll</string></array></dict>",
             noarray_x[] = "12345678<dict><key>com.apple.private.tcc.allow</key><dict> <string>kTCCServiceAll</string></dict><array></array></dict>",
             nostring_x[] = "12345678<dict><key>com.apple.private.tcc.allow</key><array><number>kTCCServiceAll</number></array></dict>";
        struct cs_blob every_b = { every_x, sizeof every_x - 1, 0 }, noarray_b = { noarray_x, sizeof noarray_x - 1, 0 }, nostring_b = { nostring_x, sizeof nostring_x - 1, 0 };
        ve.csb = &every_b;
        assert(anx_ask_holds(s, "kTCCServiceSystemPolicyAllFiles") == 1);
        s->platform = 0; assert(!anx_ask_holds(s, "kTCCServiceSystemPolicyAllFiles")); s->platform = 2;
        ve.csb = &noarray_b; assert(!anx_ask_holds(s, "kTCCServiceSystemPolicyAllFiles"));
        ve.csb = &nostring_b; assert(!anx_ask_holds(s, "kTCCServiceSystemPolicyAllFiles"));
        assert(ndict == dicts && !ve.refs);
        answer_ = 0, nsent = 6, nresp -= 2;
    }

    /* System Settings changed something: all is asked again */
    assert(!call(sbd, 40, 0) && !open_e(app, f) && nsent == 7 && !open_e(app, f) && nsent == 7);
    /* ... also while a question is on its way: its answer holds once, but isn't kept */
    assert(!call(sbd, 40, 0));
    while_asleep = changes_then_says;
    assert(!open_e(app, f) && nsent == 8);
    while_asleep = says, answer_ = 1;
    assert(open_e(app, f) == EPERM && nsent == 9);

    /* access(2) only looks: no question; undecided is yes and stays so, but isn't taken for an answer to an open */
    assert(!call(sbd, 40, 0));
    answer_ = 0x60;
    assert(!accesses(app, f) && nsent == 10 && at32(sent_n - 8) == 0 && !accesses(app, f) && nsent == 10);
    answer_ = 1;
    assert(open_e(app, f) == EPERM && nsent == 11 && at32(sent_n - 8) == 1 && accesses(app, f) == EPERM && nsent == 11);

    /* what the program makes is its own, its folder with what is in it; not another program's */
    struct proc *o = cur;
    cur = app;
    anx_k_vnode_notify_create(0, 0, 0, 0, 0, (uintptr_t)own);
    cur = o;
    assert(!open_e(app, own) && open_e(app, f) == EPERM && nsent == 11);
    assert(open_e(root, own) == EPERM && nsent == 12); /* after a login root is asked about like the rest */

    assert(!open_e(child, own)); /* a program of the system run by it (the Terminal's cat) reads it too */
    n0 = nsent;

    /* a question that stands for 100 s: sandboxd says so every 10, the program waits on */
    assert(!call(sbd, 40, 0));
    while_asleep = thinks, tickles = 0, answer_ = 0, t0 = clock_;
    assert(!open_e(app, f) && nsent == n0 + 1 && clock_ - t0 > 99000000000ull);

    /* no answer once it has answered before: refused after 30 s, not remembered, and not everybody waits 30 s in turn */
    assert(!call(sbd, 40, 0));
    while_asleep = silent, t0 = clock_, outn = 0;
    memset(anx_ask_refs, 0, sizeof anx_ask_refs), anx_ask_st.quiet = 0;
    assert(open_e(app, f) == EPERM && anx_ask_st.quiet == 1 && anx_ask_refs[0].by == ANX_ASK_BY_SILENCE && anx_ask_refs[0].ms >= 30000);
    assert(nsent == n0 + 1 && clock_ - t0 >= 30000000000ull && clock_ - t0 < 33000000000ull && strstr(out_, "ASK FAILED"));
    t0 = clock_;
    assert(open_e(app, f) == EPERM && nsent == n0 + 1 && clock_ - t0 < 1000000000ull && anx_ask_st.lost == 2 && !anx_ask_waits);
    clock_ += 11000000000ull, while_asleep = says;
    assert(!open_e(app, f) && nsent == n0 + 2);

    /* a file handed on in an extension (open panel, drag and drop, a document's app): the one who consumes it isn't asked.
     * The user's intent counts, and an issuer that has the place itself; an app cannot help itself or another that way */
    {
        struct vnode *pick = mkfile("/Users/u/Documents/Pick.txt", VREG), *help = mkfile("/Users/u/Documents/help.txt", VREG);
        struct proc *panel = mkproc("panel", 501), *finder = mkproc("finder", 501), *evil = mkproc("evil", 501);
        uint64_t h;
        panel->platform = finder->platform = 2, panel->ents[0] = "com.apple.private.security.user-intent-authority";
        runs_for(evil, 3);
        const int asks = nsent;
        answer_ = 1;
        assert(open_e(evil, pick) == EPERM);
        assert(!issue(panel, ANX_EXT_FILE, pick->path, ANX_XI_INTENT | ANX_XI_PID | ANX_XI_PIDVER, evil->pid, evil->ver) && !consume(evil, &h));
        assert(!open_e(evil, pick) && open_e(evil, f) == EPERM); /* this file only */
        struct vnode *dir = mkfile("/Users/u/Documents/made", VDIR), *in = mkfile("/Users/u/Documents/made/other.txt", VREG);
        o = cur, cur = evil;
        anx_k_vnode_notify_create(0, 0, 0, 0, 0, (uintptr_t)dir);
        cur = o;
        assert(!open_e(evil, dir) && open_e(evil, in) == EPERM); /* its own folder, not what others put there */
        assert(!issue(panel, ANX_EXT_FILE, dir->path, ANX_XI_INTENT | ANX_XI_PID, evil->pid, 0) && !consume(evil, &h) && !open_e(evil, in)); /* a picked one is */
        /* no answer of its own that says yes (here: refused, then undecided): no use to anybody */
        assert(!issue(evil, ANX_EXT_FILE, help->path, 0, 0, 0) && !consume(evil, &h) && open_e(evil, help) == EPERM);
        assert(!call(sbd, 40, 0)), answer_ = 0x60;
        assert(!issue(evil, ANX_EXT_FILE, help->path, 0, 0, 0) && at32(sent_n - 8) == 0 && !consume(evil, &h));
        answer_ = 1;
        assert(open_e(evil, help) == EPERM);
        /* the Finder may read there, so what it opens an app with is that app's */
        answer_ = 0;
        assert(!issue(finder, ANX_EXT_FILE, help->path, 0, 0, 0) && !consume(evil, &h) && !open_e(evil, help) && open_e(evil, f) == EPERM);
        assert(nsent == asks + 4);
        /* a program in a sandbox whose profile says no there: refused without a question, though such refusals are only
         * reported elsewhere; what the user picked is let through; a profile that allows leaves it to the user */
        struct proc *box = mkproc("boxed", 501), *box2 = mkproc("boxed2", 501);
        runs_for(box, 3), runs_for(box2, 1);
        mkprof(0, 0, 0, 0, 5, 5);
        assert(!apply(box, 0) && !anx_enforcing(box, "boxed"));
        answer_ = 0;
        const int b0 = nsent;
        assert(!call(sbd, 40, 0));
        outn = 0;
        assert(open_e(box, f) == EPERM && nsent == b0 && strstr(out_, "its own sandbox says no"));
        assert(!open_e(box, home));
        assert(!open_e(evil, f) && open_e(box, f) == EPERM); /* the same program without a sandbox may */
        assert(!issue(panel, ANX_EXT_FILE, pick->path, ANX_XI_INTENT | ANX_XI_PID, box->pid, 0) && !consume(box, &h) && !open_e(box, pick));
        mkprof(0, 0, 0, 0, 0, 0);
        assert(!apply(box2, 0) && !open_e(box2, f));
        exits(box), exits(box2);
        nsent = asks, answer_ = 0;
        exits(panel), exits(finder), exits(evil);
    }

    /* Full Disk Access (the Finder's entitlement, System Settings): all places without a question, asked once; taken away, all is as before */
    assert(!call(sbd, 40, 0));
    all_answer = 0, answer_ = 1;
    {
        const int a0 = nall, s0 = nsent;
        assert(!open_e(app, f) && !open_e(app, desk) && !accesses(app, f) && nsent == s0 && nall == a0 + 1);
        all_answer = 1;
        assert(!call(sbd, 40, 0) && open_e(app, f) == EPERM && nsent == s0 + 1 && nall == a0 + 2);
        nsent = s0, answer_ = 0;
    }

    /* a signal ends the wait, nothing is remembered; the late verdict finds nobody */
    assert(!call(sbd, 40, 0));
    while_asleep = signalled;
    assert(open_e(app, f) == EINTR && nsent == n0 + 2 && !anx_ask_waits && verdict(sbd, sent_id(), 0) == ESRCH);
    while_asleep = says, answer_ = 1;
    assert(open_e(app, f) == EPERM && nsent == n0 + 3);
    /* a copy, a clone or a link of the file is no way around the no, nor is writing over it with a copy */
    assert(copies(app, f, 0) == EPERM && copies(app, V, f) == EPERM && clones(app, f) == EPERM && links(app, f) == EPERM);
    assert(!copies(app, V, 0) && !clones(app, V) && !links(app, V) && nsent == n0 + 3);

    /* who may answer: sandboxd. Not another program of the system, not one that only says it has the right */
    int32_t a[4] = { 1, 1, 0, 0 };
    assert(verdict(app, 1, 0) == EPERM && call(app, 40, 0) == EPERM && call(app, 41, a) == EPERM);
    other->ents[0] = "com.apple.private.security.sandbox-user-authority";
    assert(verdict(other, 1, 0) == EPERM && verdict(child, 1, 0) == EPERM);
    other->ents[0] = 0;
    assert(call(sbd, 33, a) == 84 && verdict(sbd, 1, -35) == EINVAL && verdict(sbd, 99999, 0) == ESRCH);

    /* nobody asks about sandboxd itself, launchd, and what the answer depends on */
    sbd->uid = 501;
    assert(!open_e(sbd, f) && nsent == n0 + 3);
    sbd->uid = 0;

    /* report: says it once, asks nobody, refuses nobody */
    anx_ask_mode = ANX_ASK_REPORT, memset(anx_ask_cache, 0, sizeof anx_ask_cache);
    outn = 0, anx_ask_st.would = 0;
    assert(!open_e(app, f) && !open_e(app, f) && nsent == n0 + 3 && strstr(out_, "would ask about app") && anx_ask_st.would == 1);
    char m[2] = "0", b[500];
    struct sysctl_req q = { b, sizeof b, 0, m };
    cur = root;
    assert(anx_sysctl_ask(0, 0, 0, &q) == EPERM); /* not looser while macOS runs */
    m[0] = '2';
    assert(!anx_sysctl_ask(0, 0, 0, &q) && anx_ask_mode == ANX_ASK_ON);
    cur = o, q.newptr = 0;
    assert(!anx_sysctl_ask(0, 0, 0, &q) && strstr(b, "on service=answers looked="));

    /* refused without a question: counted by name, place and reason, also when the answer was remembered, one line in the log.
     * Refused by the user, whose question stood on the screen: not in the list, now or later */
    char list[1500];
    struct sysctl_req lq = { list, sizeof list, 0, 0 };
    assert(!call(sbd, 40, 0));
    memset(anx_ask_refs, 0, sizeof anx_ask_refs), anx_ask_st.quiet = 0, outn = 0;
    while_asleep = says, answer_ = 1;
    assert(open_e(app, f) == EPERM && open_e(app, f) == EPERM && open_e(app, d) == EPERM && anx_ask_st.quiet == 3);
    assert(strstr(out_, "app(") && strstr(out_, "refused, kTCCServiceSystemPolicyDocumentsFolder: tccd says no"));
    while_asleep = thinks, tickles = 0;
    assert(open_e(other, f) == EPERM && open_e(other, d) == EPERM && anx_ask_st.quiet == 3 && strstr(out_, "the user said no"));
    while_asleep = says, answer_ = 0x60;
    assert(open_e(u2, d) == EPERM && anx_ask_st.quiet == 4);
    cur = root;
    assert(!anx_sysctl_ask_refused(0, 0, 0, &lq));
    cur = o;
    assert(!strncmp(list, "2x app | kTCCServiceSystemPolicyDocumentsFolder something in it | tccd says no", 78) && !strstr(list, "other"));
    assert(strstr(list, "1x app | kTCCServiceSystemPolicyDocumentsFolder the folder itself | tccd says no"));
    assert(strstr(list, "the folder itself | a question is needed, and nobody can be asked"));
    assert(anx_sysctl_ask_refused(0, 0, 0, &lq) == EPERM);
    n0 = nsent - 3;
    anx_ask_mode = ANX_ASK_OFF;
    assert(!open_e(app, f) && nsent == n0 + 3);
    for (int i = 0; i < 4; i++) assert(!resp_[i].refs);
    assert(!ncopies);
    free(ctx_), ctx_ = 0;
    anx_resp[0] = was0, anx_resp[2] = was2, anx_resp[8] = was8, while_asleep = 0;
    for (int i = 0; i < nproc_; i++) assert(!P[i].refs);
    exits(sbd), exits(app), exits(child), exits(other), exits(u2), exits(root);
}

/* ---- marks.h: what outlasts a restart ---- */
#define TABLE "/private/var/db/Sandbox/translation"
static struct vnode *table(void) { return vfind(TABLE, strlen(TABLE)); }
static void makes(struct proc *p, struct vnode *v) { struct proc *o = cur; cur = p; anx_k_vnode_notify_create(0, 0, 0, 0, 0, (uintptr_t)v); cur = o; assert(!locked); }
/* a program writes or deletes a file's mark, with the hooks around it as the kernel calls them */
static int xwrite(struct proc *p, struct vnode *v, const void *b, int n) {
    struct proc *o = cur;
    cur = p;
    int e = anx_k_vnode_check_setextattr(0, v, 0, "com.apple.macl", 0);
    if (!e) memcpy(v->mark, b, (size_t)n), v->nmark = n, anx_k_vnode_notify_setextattr(0, (uintptr_t)v, 0, (uintptr_t)"com.apple.macl", 0, 0);
    cur = o;
    return assert(!locked), e;
}
static int xdelete(struct proc *p, struct vnode *v) {
    struct proc *o = cur;
    cur = p;
    int e = anx_k_vnode_check_deleteextattr(0, v, 0, "com.apple.macl");
    if (!e) v->nmark = 0, anx_k_vnode_notify_deleteextattr(0, (uintptr_t)v, 0, (uintptr_t)"com.apple.macl", 0, 0);
    cur = o;
    return assert(!locked), e;
}
/* the PC starts again: what was in memory is gone, every process is a new one; files and marks stay */
static void restart(void) {
    assert(!locked && !thread_fn && !anx_mk_busy && !threads);
    if (anx_mk_ids) IOFreeData(anx_mk_ids, ANX_MK_IDS * sizeof *anx_mk_ids);
    anx_mk_ids = 0, anx_mk_n = 0, anx_mk_loaded = 0, anx_mk_pause = 0, anx_ask_login = 0, anx_mk_left = 50;
    memset(anx_mk_holds, 0, sizeof anx_mk_holds), memset(anx_ask_grants, 0, sizeof anx_ask_grants), anx_ask_gnext = 0;
    memset(anx_ask_cache, 0, sizeof anx_ask_cache), memset(&anx_ask_st, 0, sizeof anx_ask_st), memset(anx_ask_refs, 0, sizeof anx_ask_refs);
    for (int i = 0; i < nproc_; i++) P[i].uniq += 10000;
    disk_error = marks_error = disk_short = 0, disk_after = -1, thread_how = 0, disk_ops = 0, nsent = 0;
}
static uint8_t *ent(struct vnode *v, int i) { return v->mark + i * 18; }
static int flags(struct vnode *v, int i, int a, int b) { return ent(v, i)[0] == a && ent(v, i)[1] == b; }
static int free_place(struct vnode *v, int i) { static const uint8_t no[18]; return !memcmp(ent(v, i), no, 18); }

/* for a while another program, with this first byte of its id, answers for p (nresp--: no more) */
static void runs_as(struct proc *p, int id) { runs_for(p, 3), resp_[3].id[0] = (uint8_t)id; }

static void test_marks(void) {
    void *was0 = anx_resp[0], *was2 = anx_resp[2], *was8 = anx_resp[8];
    const int nresp0 = nresp, mode0 = anx_ask_mode, refs0 = V[0].refs;
    static const char *const dirs[] = { "/private", "/private/var", "/private/var/db", "/private/var/db/Sandbox", "/Users", "/Users/m", "/Users/m/Documents", "/Users/m/Documents/Work", "/Users/m/Documents/Work/In" };
    struct vnode *dv[9];
    for (int i = 0; i < 9; i++) if (!(dv[i] = vfind(dirs[i], strlen(dirs[i])))) dv[i] = mkfile(dirs[i], VDIR);
    struct vnode *box = dv[3], *docs = dv[6], *work = dv[7], *mine = mkfile("/Users/m/Documents/mine.txt", VREG), *theirs = mkfile("/Users/m/Documents/theirs.txt", VREG),
                 *deep = mkfile("/Users/m/Documents/Work/In/deep.txt", VREG), *out = mkfile("/Users/m/notes.txt", VREG);
    anx_resp[0] = resp_for, anx_resp[2] = resp_release, anx_resp[8] = resp_pid;
    free(ctx_), ctx_ = 0;
    sbd = mkproc("com.apple.sandboxd", 0);
    sbd->platform = 2, sbd->ents[0] = "com.apple.private.security.sandbox-user-authority";
    struct proc *app = mkproc("app", 501), *other = mkproc("other", 501), *panel = mkproc("panel", 501), *lone = mkproc("lone", 501), *root = mkproc("rootsh", 0), *init = mkproc("launchd", 0);
    init->pid = 1;
    panel->platform = 2, panel->ents[0] = "com.apple.private.security.user-intent-authority";
    runs_for(app, 0), runs_for(other, 1), runs_for(root, 2); /* lone: nobody answers for it */
    while_asleep = says, answer_ = 1, all_answer = 1;
    uint64_t h;

    /* off and report only: not a byte is read or written, nothing is closed */
    for (anx_ask_mode = ANX_ASK_OFF; anx_ask_mode < ANX_ASK_ON; anx_ask_mode++) {
        restart(), parents = 0, mine->nmark = 0;
        makes(app, mine), open_e(other, mine);
        assert(!issue(panel, ANX_EXT_FILE, theirs->path, ANX_XI_INTENT | ANX_XI_PID, app->pid, 0) && !consume(app, &h));
        assert(!open_e(root, box) && !xwrite(app, mine, "x", 1) && mine->nmark == 1 && !xdelete(app, mine) && !mine->nmark);
        uint8_t byhand[72] = { 0, 0xc1, 7 };
        cur = root;
        assert(!anx_v_create(0, box, 0, &(struct componentname){ "f", 1 }, 0) && !xwrite(app, mine, byhand, 72) && mine->nmark == 72 && flags(mine, 0, 0, 0xc1));
        cur = &P[0], mine->nmark = 0;
        assert(!theirs->nmark && !disk_ops && !parents && !table() && !anx_mk_ids && !anx_ask_st.closed);
    }
    anx_ask_mode = ANX_ASK_ON;

    /* before a user is there nothing waits for the disk */
    restart();
    makes(root, mine);
    assert(!disk_ops && !mine->nmark);

    /* made, picked, a picked folder: the program's own after a restart, in spite of "Don't Allow"; nobody else's */
    restart();
    makes(app, mine);
    assert(mine->nmark == 72 && flags(mine, 0, 0, 0xc1) && free_place(mine, 1) && free_place(mine, 2) && free_place(mine, 3) && table() && table()->size == 128 && anx_ask_st.marked == 1);
    assert(!issue(panel, ANX_EXT_FILE, theirs->path, ANX_XI_INTENT | ANX_XI_PID, app->pid, 0) && !consume(app, &h));
    assert(theirs->nmark == 72 && free_place(theirs, 0) && flags(theirs, 1, 8, 0) && !memcmp(ent(theirs, 1) + 2, ent(mine, 0) + 2, 16) && table()->size == 128);
    assert(!issue(panel, ANX_EXT_FILE, work->path, ANX_XI_INTENT | ANX_XI_PID, app->pid, 0) && !consume(app, &h) && work->nmark == 72 && !deep->nmark);
    makes(app, out);
    assert(!out->nmark && !docs->nmark); /* only in the three places */
    const int asked = nsent;
    assert(!open_e(app, mine) && !open_e(app, theirs) && !open_e(app, deep) && nsent == asked);
    for (int again = 0; again < 2; again++) {
        restart();
        assert(!open_e(app, mine) && !open_e(app, theirs) && !open_e(app, deep) && !nsent && anx_ask_st.markok == 3);
        assert(open_e(app, docs) == EPERM && nsent == 1 && !open_e(app, mine) && !open_e(app, deep)); /* after the no as well */
        assert(open_e(other, mine) == EPERM && open_e(other, theirs) == EPERM && open_e(other, deep) == EPERM && !anx_ask_st.marklost);
        assert(open_e(root, mine) == EPERM && open_e(lone, mine) == EPERM && table()->size == 128);
    }
    /* a folder it made itself counts alone: what others put there isn't its own */
    makes(app, dv[8]);
    assert(flags(dv[8], 0, 0, 0xc1));
    { uint8_t keep[72]; memcpy(keep, work->mark, 72); work->nmark = 0; restart();
      assert(!open_e(app, dv[8]) && open_e(app, deep) == EPERM);
      work->nmark = 72, memcpy(work->mark, keep, 72), dv[8]->nmark = 0; }
    /* only looking is answered by the mark too */
    restart();
    assert(!accesses(app, mine) && !nsent);
    /* a process nobody answers for isn't the program, whatever its number looks like */
    { struct anx_ask_who w; anx_ask_whois(app, &w);
      assert(w.kind == 1 && anx_mk_look(mine, &w, 0) == ANX_MK_MINE);
      w.kind = 2;
      assert(anx_mk_look(mine, &w, 0) == ANX_MK_NO); }
    /* picked: the place itself counts for all in it; the home folder doesn't open the places in it */
    { uint8_t keep[72]; memcpy(keep, work->mark, 72);
      for (int i = 0; i < 2; i++) {
          struct vnode *d = i ? dv[5] : docs;
          work->nmark = 0, memcpy(d->mark, keep, 72), d->nmark = 72, restart(), answer_ = 1;
          assert(open_e(app, deep) == (i ? EPERM : 0) && open_e(app, docs) == (i ? EPERM : 0) && nsent == i);
          d->nmark = 0;
      }
      work->nmark = 72; }

    /* who can't be named after the restart gets no number and no mark */
    struct vnode *l = mkfile("/Users/m/Documents/lone.txt", VREG);
    makes(lone, l);
    assert(!l->nmark && table()->size == 128 && !open_e(lone, l));
    runs_as(lone, 0);
    makes(lone, l);
    assert(!l->nmark && table()->size == 128);
    nresp--, resp_[3].id[0] = 4;

    /* a second program: a number of its own, behind the first */
    struct vnode *o2 = mkfile("/Users/m/Documents/o2.txt", VREG);
    makes(other, o2);
    assert(table()->size == 192 && memcmp(ent(o2, 0) + 2, ent(mine, 0) + 2, 16));
    restart();
    assert(!open_e(other, o2) && open_e(app, o2) == EPERM && !open_e(app, mine));

    /* ---- the table gone, cut, damaged ---- */
    uint8_t good[192];
    struct vnode *t = table(), *bad;
    memcpy(good, t->data, 192);
#define BACK() (fsize(t, 192), memcpy(t->data, good, 192), t->type = VREG, strcpy(t->path, TABLE), restart())
    for (int n = 0; n <= 192; n++) { /* cut anywhere */
        BACK(), fsize(t, (size_t)n), answer_ = 1;
        const int have = n / 64 - 1;
        assert(open_e(app, docs) == EPERM); /* a recorded no */
        assert(open_e(app, mine) == (have >= 1 ? 0 : EPERM) && open_e(other, o2) == (have >= 2 ? 0 : EPERM) && nsent == 1 + (have < 2));
        assert(anx_ask_st.marklost == (have < 1) + (have < 2));
        /* and goes on working: a new number, which holds after the next restart */
        mine->nmark = o2->nmark = 0, makes(app, mine), makes(other, o2);
        restart();
        assert(!open_e(app, mine) && !open_e(other, o2) && !nsent && t->size == 192);
        memcpy(good, t->data, 192);
    }
    for (int i = 0; i < 192; i++) { /* any byte wrong */
        BACK(), t->data[i] ^= 0x40, outn = 0, answer_ = 1;
        bad = vfind(TABLE ".damaged", strlen(TABLE ".damaged"));
        if (bad) bad->size = 0;
        assert(open_e(app, docs) == EPERM);
        assert(open_e(app, mine) == (i < 128 ? EPERM : 0) && open_e(other, o2) == EPERM);
        bad = vfind(TABLE ".damaged", strlen(TABLE ".damaged"));
        if (i < 128) assert(bad && bad->size == 192 && bad->data[i] == (good[i] ^ 0x40) && !t->size && strstr(out_, "was damaged"));
        else assert((!bad || !bad->size) && !strstr(out_, "was damaged"));
    }
    /* a format of later, and more programs than there is room for */
    for (int k = 0; k < 2; k++) {
        BACK(), answer_ = 0;
        struct anx_mk_rec r;
        if (k) for (fsize(t, (ANX_MK_IDS + 2) * 64); (size_t)nsent < ANX_MK_IDS + 2; nsent++) memcpy(t->data + nsent * 64, good + (nsent ? 64 : 0), 64);
        else memcpy(&r, good, 64), r.format = 2, r.sum = anx_mk_sum(&r), memcpy(t->data, &r, 64);
        nsent = 0;
        assert(!open_e(app, mine) && nsent == 1 && !t->size);
    }
    for (int k = 0; k < 4; k++) { /* zeros, rubbish, far too long, a head and then rubbish: without a recorded no the user is asked as ever */
        BACK();
        fsize(t, k == 2 ? 10000000 : 5000);
        memset(t->data, k ? 0xa5 : 0, t->size);
        if (k > 1) memcpy(t->data, good, 192);
        answer_ = 0;
        assert(!open_e(app, mine) && nsent == 1 && !anx_ask_st.marklost && !t->size);
        bad = vfind(TABLE ".damaged", strlen(TABLE ".damaged"));
        assert(bad->size == (k == 2 ? (size_t)(ANX_MK_IDS + 1) * 64 : 5000));
    }
    /* not a file, or its folder isn't there: what is made is remembered until the restart; everybody is asked as ever, nobody waits */
    for (int k = 0; k < 4; k++) {
        BACK();
        if (k < 2) t->type = k ? VLNK : VDIR;
        else if (k == 2) strcpy(t->path, "/gone"), strcpy(box->path, "/gone2");
        else t->type = VFIFO;
        struct vnode *n = mkfile("/Users/m/Documents/new.txt", VREG);
        uint64_t t0 = clock_;
        answer_ = 1, outn = 0;
        makes(app, n);
        assert(!n->nmark && !open_e(app, n) && open_e(app, mine) == EPERM && anx_ask_st.marklost == 1 && strstr(out_, "can't be used"));
        answer_ = 0;
        assert(!call(sbd, 40, 0) && !open_e(app, mine) && !open_e(other, docs) && clock_ - t0 < 1000000000ull);
        strcpy(box->path, "/private/var/db/Sandbox");
        /* when it is back the marks count again, after a minute and without a restart */
        strcpy(t->path, TABLE), t->type = VREG, clock_ += 61000000000ull, answer_ = 1;
        assert(!call(sbd, 40, 0) && !open_e(app, mine));
        nv--, n->nmark = 0;
    }
    /* the disk fails after any number of steps: never a mark the table doesn't know, never a lock kept, never a wait */
    for (int k = 0; k < 14; k++) {
        BACK(), fsize(t, k & 1 ? 192 : 100), disk_after = k / 2;
        mine->nmark = 0;
        uint64_t t0 = clock_;
        makes(app, mine);
        assert(!locked && !open_e(app, mine) && clock_ - t0 < 1000000000ull && !t->opens && !t->refs);
        const int marked = mine->nmark != 0;
        restart(), answer_ = 1;
        assert(open_e(app, mine) == (marked ? 0 : EPERM) && !anx_ask_st.marklost);
        fsize(t, 192), memcpy(t->data, good, 192);
        if (!marked) restart(), makes(app, mine), assert(mine->nmark);
    }
    BACK(), disk_short = 1, mine->nmark = 0, makes(app, mine), assert(!mine->nmark); /* half of it only */
    BACK(), makes(app, mine), assert(mine->nmark), fsize(t, 128), disk_short = 1, runs_as(lone, 78), makes(lone, l), nresp--, assert(!l->nmark);
    /* no memory */
    for (int k = 0; k < 3; k++) {
        BACK(), fail_at = k, answer_ = 1;
        struct vnode *n = mkfile("/Users/m/Documents/new.txt", VREG);
        makes(app, n);
        fail_at = -1;
        assert(!open_e(app, n) && !t->opens && !locked);
        nv--, n->nmark = 0;
    }
    /* the thread can't be started; it comes late; it never comes back from the disk: one waits 2 s, the others don't */
    BACK(), thread_how = 3, mine->nmark = 0;
    makes(app, mine);
    assert(!mine->nmark && !anx_mk_busy && !open_e(app, mine));
    BACK(), thread_how = 1, while_asleep = thread_wakes;
    makes(app, mine);
    assert(mine->nmark == 72);
    BACK(), thread_how = 2, mine->nmark = 0;
    uint64_t t0 = clock_;
    makes(app, mine);
    assert(clock_ - t0 >= 2000000000ull && clock_ - t0 < 4000000000ull && !mine->nmark);
    t0 = clock_;
    makes(other, mine), assert(!open_e(app, mine) && clock_ - t0 < 1000000000ull);
    thread_runs(), thread_how = 0, assert(!anx_mk_busy); /* it comes back after all: from then on all is as it should be */
    makes(app, mine);
    assert(mine->nmark == 72);
    runs_as(lone, 78), makes(lone, l), nresp--, assert(l->nmark == 72), l->nmark = 0; /* new ones too, at once */
    BACK(), thread_how = 1, while_asleep = signalled, mine->nmark = 0; /* a signal ends the wait */
    t0 = clock_;
    makes(app, mine);
    assert(clock_ - t0 < 1000000000ull && !mine->nmark && anx_mk_busy), thread_runs(), assert(!anx_mk_busy && anx_mk_loaded);
    while_asleep = says, thread_how = 0;
    /* the file is cut while macOS runs: written again as a whole */
    BACK(), mine->nmark = 0, makes(app, mine), fsize(t, 70);
    runs_as(lone, 77), l->nmark = 0;
    makes(lone, l);
    assert(t->size == 256 && !memcmp(t->data, good, 192));
    restart();
    assert(!open_e(lone, l) && !open_e(app, mine) && !open_e(other, o2));
    /* full: no new number, nobody is pushed out */
    BACK(), makes(app, mine), l->nmark = 0;
    { const uint32_t n = anx_mk_n; anx_mk_n = ANX_MK_IDS;
      for (uint32_t i = n; i < ANX_MK_IDS; i++) anx_mk_ids[i].state = ANX_MK_SAVED, anx_mk_ids[i].id[1] = 1;
      makes(lone, l);
      assert(!l->nmark && !open_e(lone, l) && t->size == 192 && !open_e(other, o2));
      anx_mk_n = n; }
    nresp--, resp_[3].id[0] = 4;

    /* ---- marks that can't be read or written ---- */
    BACK(), answer_ = 1, mine->nmark = 71;
    assert(open_e(app, docs) == EPERM && open_e(app, mine) == EPERM && anx_ask_st.marklost == 1 && nsent == 1);
    mine->nmark = 33 * 18;
    assert(open_e(app, mine) == EPERM && anx_ask_st.marklost == 2);
    mine->nmark = 72, marks_error = EIO;
    assert(open_e(app, mine) == EPERM && anx_ask_st.marklost == 3);
    marks_error = 0;
    assert(!open_e(app, mine));
    struct vnode *n = mkfile("/Users/m/Documents/n.txt", VREG);
    n->on = &Mnox, makes(app, n), assert(!n->nmark && !open_e(app, n));
    n->on = &Mro, makes(app, n), assert(!n->nmark);
    n->on = 0, n->type = VLNK, makes(app, n), assert(!n->nmark);
    n->type = VREG, marks_error = ENOSPC, makes(app, n), marks_error = 0, assert(!n->nmark && !open_e(app, n));
    for (int i = 0; i < ANX_MK_HOLDS; i++) assert(!anx_mk_holds[i].own);

    /* four places: the maker stays, the oldest other goes; the same program twice takes one */
    restart(), makes(app, n);
    for (int i = 0; i < 5; i++) {
        runs_as(lone, 100 + i);
        for (int twice = 0; twice < 2; twice++) assert(!issue(panel, ANX_EXT_FILE, n->path, ANX_XI_INTENT | ANX_XI_PID, lone->pid, 0) && !consume(lone, &h) &&
            n->nmark == 72 && flags(n, 0, 0, 0xc1) && flags(n, i < 3 ? i + 1 : 3, 8, 0) && (i >= 2 || free_place(n, i + 2)));
        nresp--;
    }
    restart();
    for (int i = 0; i < 5; i++) {
        runs_as(lone, 100 + i), answer_ = 1;
        assert(open_e(lone, n) == (i < 2 ? EPERM : 0));
        nresp--;
    }
    resp_[3].id[0] = 4;
    /* the same without a maker: the first place stays free for one */
    n->nmark = 0;
    assert(!issue(panel, ANX_EXT_FILE, n->path, ANX_XI_INTENT | ANX_XI_PID, app->pid, 0) && !consume(app, &h) && free_place(n, 0) && flags(n, 1, 8, 0));
    /* a token whose path leads elsewhere marks nothing: through a link, or the file is gone */
    struct vnode *way = mkfile("/Users/m/Documents/way", VDIR), *via = mkfile("/Users/m/Documents/way/x", VREG);
    assert(!issue(panel, ANX_EXT_FILE, via->path, ANX_XI_INTENT | ANX_XI_PID, app->pid, 0) && !consume(app, &h) && via->nmark == 72);
    via->nmark = 0;
    anx_mk_handed("/Users/m/Documents/way/x", "/users/m/documents/other", &(struct anx_ask_who){ .kind = 1, .id = { 1 } });
    anx_mk_handed("/Users/m/Documents/nothing", "/users/m/documents/nothing", &(struct anx_ask_who){ .kind = 1, .id = { 1 } });
    assert(!via->nmark && !via->refs && way->refs == 0);

    /* ---- programs at the mark ---- */
    for (notifies = 0; notifies < 2; notifies++) { /* the kernel calls the hook for its own writes, or not */
        restart(), answer_ = 0, n->nmark = 0;
        makes(app, n);
        assert(n->nmark == 72 && flags(n, 0, 0, 0xc1));
        uint8_t was[72], forged[72] = { 0 };
        memcpy(was, n->mark, 72);
        assert(!open_e(other, docs) && !xdelete(other, n) && n->nmark == 72 && !memcmp(n->mark, was, 72)); /* deleted: back again */
        assert(!xdelete(root, n) && !memcmp(n->mark, was, 72));
        /* "other made it" isn't believed; what is given by hand is, as on a Mac */
        memcpy(forged, ent(o2, 0), 18), memcpy(forged + 18, ent(o2, 0), 18), forged[18] = 8, forged[19] = 0;
        assert(!xwrite(other, n, forged, 72) && !memcmp(ent(n, 0), was, 18) && flags(n, 1, 8, 0));
        n->nmark = 0;
        assert(!xwrite(other, n, forged, 72) && free_place(n, 0) && flags(n, 1, 8, 0)); /* no maker known: none */
        restart(), answer_ = 1;
        assert(open_e(other, docs) == EPERM && !open_e(other, n) && open_e(app, n) == EPERM);
        memset(forged + 18, 0, 18), n->nmark = 0, answer_ = 0, restart();
        assert(!xwrite(other, n, forged, 72)), restart(), answer_ = 1;
        assert(open_e(other, n) == EPERM);
        /* who may not touch the file may not touch its mark; another attribute is nobody's business */
        assert(xwrite(other, n, forged, 72) == EPERM && xdelete(other, n) == EPERM);
        for (int i = 0; i < ANX_MK_HOLDS; i++) assert(!anx_mk_holds[i].own && !anx_mk_holds[i].t);
        cur = app;
        anx_mk_before(mine, "com.apple.quarantine");
        for (int i = 0; i < ANX_MK_HOLDS; i++) assert(!anx_mk_holds[i].t);
        anx_mk_after(mine, "com.apple.quarantine", 1), assert(mine->nmark == 72);
        for (int i = 0; i < ANX_MK_HOLDS; i++) assert(!anx_mk_holds[i].t);
        cur = &P[0];
    }
    notifies = 0;
    /* the second hook without the first, as where the kernel copies attributes: another file's mark doesn't come here */
    restart(), n->nmark = 0, makes(app, mine), cur = app, anx_mk_before(mine, "com.apple.macl"), anx_mk_after(n, "com.apple.macl", 1), cur = &P[0];
    assert(mine->nmark == 72 && !n->nmark);
    /* a call that fails between the two hooks leaves a note behind; 100 of them are no harm */
    restart(), makes(app, n);
    for (int i = 0; i < 100; i++) cur = &P[i], anx_mk_before(mine, "com.apple.macl");
    cur = &P[0], answer_ = 0;
    assert(!xdelete(app, n) && n->nmark == 72);
    /* flags we don't know mean nothing */
    BACK(), answer_ = 1, n->nmark = 0, makes(app, n), ent(n, 0)[1] = 0xc2, restart();
    assert(open_e(app, n) == EPERM && !anx_ask_st.marklost);
    ent(n, 0)[0] = 8, ent(n, 0)[1] = 0x40; /* what `open` leaves on a Mac */
    assert(!open_e(app, n));
    /* a clone keeps the mark it came with */
    memcpy(n->mark, o2->mark, 72), makes(app, n), assert(!memcmp(n->mark, o2->mark, 72));

    /* ---- the folder is closed, to root too; launchd and the kernel come in ---- */
    restart();
    struct proc *o = cur;
    struct vnode *odd = mkfile("/System/Volumes/Data/private/VAR/db/sandbox/x", VREG), *near = mkfile("/private/var/db/SandboxX", VREG);
    struct componentname cn = { "f", 1 };
    assert(open_e(root, t) == EPERM && open_e(root, box) == EPERM && open_e(root, odd) == EPERM && open_e(app, t) == EPERM && anx_ask_st.closed == 4 && !open_e(root, near) && !open_e(root, dv[2]));
    assert(!open_e(init, t) && !nsent);
    cur = root;
    assert(anx_v_unlink(0, box, 0, t, 0, &cn) == EPERM && anx_v_rename(0, box, 0, t, 0, &cn, docs, 0, 0, 0, &cn) == EPERM && anx_v_rename(0, dv[2], 0, box, 0, &cn, dv[2], 0, 0, 0, &cn) == EPERM);
    assert(anx_v_rename(0, dv[2], 0, near, 0, &cn, box, 0, 0, 0, &cn) == EPERM && anx_v_create(0, box, 0, &cn, 0) == EPERM && anx_v_truncate(0, 0, t, 0) == EPERM);
    assert(anx_k_vnode_check_link(0, box, 0, near, 0, &cn) == EPERM && anx_k_vnode_check_clone(0, box, 0, near, 0, &cn) == EPERM && anx_k_vnode_check_uipc_bind(0, box, 0, &cn, 0) == EPERM);
    assert(anx_k_vnode_check_copyfile(0, box, 0, 0, 0, near, 0, &cn, 0, 0) == EPERM && anx_k_vnode_check_setmode(0, box, 0, 0777) == EPERM);
    assert(!anx_v_rename(0, dv[2], 0, near, 0, &cn, dv[2], 0, 0, 0, &cn) && !anx_v_create(0, dv[2], 0, &cn, 0) && !anx_k_vnode_check_link(0, dv[2], 0, near, 0, &cn) &&
           !anx_k_vnode_check_clone(0, dv[2], 0, near, 0, &cn) && !anx_k_vnode_check_uipc_bind(0, dv[2], 0, &cn, 0) && !anx_k_vnode_check_copyfile(0, dv[2], 0, 0, 0, near, 0, &cn, 0, 0));
    cur = init;
    assert(!anx_v_create(0, box, 0, &cn, 0));
    cur = o;

    /* nothing is held, nothing is left */
    restart();
    for (int i = 0; i < nv; i++) { assert(!V[i].opens && (V + i == V || !V[i].refs)); if (V[i].data) free(V[i].data), V[i].data = 0, V[i].size = 0; }
    for (int i = 0; i < 4; i++) assert(!resp_[i].refs);
    assert(!anx_ask_waits && !ncopies && V[0].refs == refs0);
    free(ctx_), ctx_ = 0;
    nresp = nresp0, anx_ask_mode = mode0, anx_resp[0] = was0, anx_resp[2] = was2, anx_resp[8] = was8, while_asleep = 0;
    exits(sbd), exits(app), exits(other), exits(panel), exits(lone), exits(root), exits(init);
}

int main(void) {
    const int own_default = anx_enforce_own;
    cur = mkproc("kernel_task", 0);
    mkfile("/", VDIR), mkfile("/etc", VDIR), mkfile("/etc/closed", VREG);
    /* the rescue argument: the sysctls and the calls only */
    bootargs = "ansb_off=1 ansb_enforce=1";
    assert(!anx_sbx_start(0, 0));
    int n = 0;
    for (int i = 0; i < 512; i++) n += reg[i] != 0;
    assert(n == 2 && reg[ANX_SLOT_POLICY_INITBSD] && reg[ANX_SLOT_POLICY_SYSCALL] && !anx_eval_on && !anx_enforcing(cur, "x") && !anx_enforcing(cur, "siriactionsd"));
    assert(!strcmp(anx_sentinel_val, anx_sentinel_off) && strstr(out_, "PROTECTION IS OFF"));
    mkprof(1, ANX_F_PATH, "/a", 0, 5, 5);
    struct proc *p = mkproc("app", 501);
    char b[64] = "";
    uint64_t r4[5] = { (uint64_t)p->pid, 0, (uintptr_t)b, sizeof b, 0 };
    assert(!apply(p, "/Users/a/c") && !call(p, 4, r4) && !strcmp(b, "/Users/a/c")); /* containers are still told */
    exits(p);
    /* the kernel refuses the policy: the start ends there and says why */
    reg_error = EEXIST;
    if (!setjmp(panicked)) anx_sbx_start(0, 0), assert(!"no panic");
    assert(strstr(panic_text, "AnathemaSandbox") && strstr(panic_text, "error 17"));
    /* it was on the screen first, long enough to read or photograph */
    assert(on_screen && slept >= 30000 && strstr(out_, "app protection (AnathemaSandbox) did not start, error 17") && strstr(out_, "anathema.summyt.net/help"));
    reg_error = 0;
    /* the real one; two programs are enforced */
    bootargs = "ansb_enforce=1 ansb_ask=2 ansb_enforce_proc=Enforced,com.apple.WebKit.WebContent.x";
    anx_off = 0, anx_eval_on = anx_enforce_self = 1, anx_conf.ops = anx_ops, anx_L = (struct anx_log){ 0 };
    /* the sum arrives as it was given: 2 is not 1 */
    static const char *const sums[] = { "ansb_enforce_own=0", "ansb_enforce_own=1", "ansb_enforce_own=2", "ansb_enforce_own=3", "ansb_enforce_own=2" /* with ansb_eval=0 */, "ansb_enforce_own=7" };
    static const int want[] = { 0, 1, 2, 3, 0, 7 };
    const char *real = bootargs;
    bootargs = "keepsyms=1", anx_enforce_own = own_default;
    anx_read_enforce_own();
    assert(anx_enforce_own == 7); /* a PC as the installer sets it up: on */
    for (int i = 0; i < 6; i++) {
        bootargs = sums[i], anx_enforce_own = 0, anx_eval_on = i != 4;
        anx_read_enforce_own();
        assert(anx_enforce_own == want[i]);
    }
    bootargs = real, anx_enforce_own = 0, anx_eval_on = 1;
    assert(!anx_sbx_start(0, 0) && reg == anx_ops && anx_eval_on && reg[158] == (const void *)anx_fork_check);
    assert(anx_ask_mode == ANX_ASK_ON);
    anx_ask_mode = ANX_ASK_OFF; /* until test_ask */
#ifndef ONLY_ASK /* the list of faults of ask.h and marks.h needs the rest only for what these two don't catch */
    test_exec_names();
    test_exec_line();
    test_reinit();
    test_reinit_during_load();
    test_missing_files();
    test_user_limits();
    test_settings_place();
    test_binding();
    test_temp_files();
    test_fork();
    test_long_name();
    test_signal_target();
    test_signal_target_review();
    test_signal_self();
    test_signal_folders();
    test_signal_half_root();
    test_signal_exec_meanwhile();
    test_signal_named_profile();
    test_budget();
    test_bulk();
    test_own();
    test_given();
    anx_enforce_own = 7;
    test_given_files(), test_given_sockets(), test_given_calls(), test_given_names(), test_given_open();
    anx_enforce_own = 0;
    test_map();
    test_sysctls();
    test_long_container();
#else
    cur = mkproc("somebody", 501);
#endif
    test_resp();
    test_ask();
    test_marks();
    test_full_log();
    /* nothing is left but the last profile, the entries put by for forks and the shared buffers */
    while (anx_P.spare) { struct anx_proc *e = anx_P.spare; anx_P.spare = e->next; anx_mem_free(e, sizeof *e); }
    lck_mtx_lock(anx_Pl), anx_prof_drop(&anx_P, anx_last), lck_mtx_unlock(anx_Pl);
    if (nmem || anx_P.count) fprintf(stderr, "%d allocations, %d processes left\n", nmem, anx_P.count);
    assert(!nmem && !anx_P.count && !anx_users_total);
    puts("kext_test: ok");
    return 0;
}
