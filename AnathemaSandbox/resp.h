/* AnathemaSandbox: the entitlements of the program that answers for a process (sec-cleanroom spec/20).
 *
 * Quarantine keeps them with that program's identity, and tccd reads them there (call 182). Quarantine takes them from the
 * signature's entitlement object, which only Apple's AMFI makes: with ours every identity had none. So tccd refused, without
 * a question, what the user runs in the Terminal: a program of the system is only asked about when it holds
 * com.apple.private.tcc.allow-prompting, and the Terminal's was missing. Here the identity gets this one entitlement, as the
 * signature has it, the first time the program runs: from the same signature the kernel checked, only for programs of the
 * system. It lets tccd ask the user and allows nothing by itself. On a Mac the identity holds all entitlements; the others
 * stay out on purpose: com.apple.private.tcc.allow there would open files, camera or screen, without a question, to
 * everything the program starts.
 *
 * The place in the identity is Quarantine's own (spec/20 §1). It was looked up in one build of macOS, so on any other nothing
 * is written. There it is written only when it is empty and Quarantine's reader agrees, before and after; if the reader says
 * something else the place is emptied again and never used. */
extern void *anx_unserialize(const char *xml, size_t n, void **err) __asm("__Z16OSUnserializeXMLPKcmPP8OSString");
extern void *anx_metacast(const void *obj, const void *cls) __asm("__ZN15OSMetaClassBase12safeMetaCastEPKS_PK11OSMetaClass");
extern const char anx_osdictionary[] __asm("__ZN12OSDictionary10gMetaClassE");
extern void *anx_dict_get(const void *dict, const char *key) __asm("__ZNK12OSDictionary9getObjectEPKc");
extern void *anx_dict_new(unsigned capacity) __asm("__ZN12OSDictionary12withCapacityEj");
extern bool anx_dict_set(void *dict, const char *key, const void *value) __asm("__ZN12OSDictionary9setObjectEPKcPK15OSMetaClassBase");
extern void osobject_release(void *obj);

extern int kernel_sysctlbyname(const char *name, void *old, size_t *oldlen, void *new, size_t newlen);

#define ANX_RESP_BUILD "26C62" /* 27.3, where ANX_RESP_ENTS was looked up */
#define ANX_RESP_ENTS 0x70 /* in the identity: the dictionary, one reference is the identity's */
#define ANX_RESP_XML_MAX 0x40000
static int anx_resp_ents_off;
static uint32_t anx_resp_given;

/* is this the macOS whose Quarantine we know? launchd tells the kernel the build; before that nobody can say, and no is the answer */
static int anx_resp_build(void) {
    static int known; /* 1 this one, -1 another */
    int k = __atomic_load_n(&known, __ATOMIC_RELAXED);
    char b[32] = { 0 };
    size_t l = sizeof b - 1;
    if (k || kernel_sysctlbyname("kern.osversion", b, &l, 0, 0) || !b[0]) return k > 0;
    k = anx_streq0(b, ANX_RESP_BUILD) ? 1 : -1;
    if (!__atomic_exchange_n(&known, k, __ATOMIC_RELAXED) && k < 0)
        printf("AnathemaSandbox: macOS build %s is not " ANX_RESP_BUILD ": the Terminal and other programs of macOS are refused the user's folders without a question\n", b);
    return k > 0;
}
static int anx_find_str(const char *b, size_t n, const char *s) {
    const size_t l = strlen(s);
    for (size_t i = 0; i + l <= n; i++) if (b[i] == s[0] && !__builtin_memcmp(b + i, s, l)) return 1;
    return 0;
}
/* the entitlements of p's program as a dictionary, NULL when they don't matter to tccd */
static void *anx_resp_dict(struct vnode *vp, struct proc *p) {
    struct cs_blob *csb = csvnode_get_blob(vp, proc_getexecutableoffset(p));
    void *b = 0, *d = 0;
    size_t l = 0;
    if (!csb || csblob_get_entitlements(csb, &b, &l) || !b || l <= 8 || l > ANX_RESP_XML_MAX) return 0;
    const size_t n = l - 8; /* the blob's magic and length come first */
    if (!anx_find_str((const char *)b + 8, n, "com.apple.private.tcc.")) return 0;
    char *x = IOMallocZeroData_external(n + 1);
    if (!x) return 0;
    __builtin_memcpy(x, (const char *)b + 8, n);
    d = anx_unserialize(x, n + 1, 0);
    IOFreeData(x, n + 1);
    if (d && !anx_metacast(d, anx_osdictionary)) osobject_release(d), d = 0;
    return d;
}
/* of those only the right to have the user asked; NULL when there is none */
static void *anx_resp_asks(struct vnode *vp, struct proc *p) {
    static const char key[] = "com.apple.private.tcc.allow-prompting";
    void *all = anx_resp_dict(vp, p), *d = 0;
    if (!all) return 0;
    const void *v = anx_dict_get(all, key);
    if (v && (d = anx_dict_new(1)) && !anx_dict_set(d, key, v)) osobject_release(d), d = 0;
    osobject_release(all);
    return d;
}
/* p has just become its program */
static void anx_resp_exec(struct proc *p) {
    void *id = 0;
    int (*of)(struct proc *, int, void **) = (int (*)(struct proc *, int, void **))anx_resp[ANX_RESP_GET_ATTRIBUTION_FOR_PROC];
    const anx_resp_ptr_fn ents = (anx_resp_ptr_fn)anx_resp[ANX_RESP_GET_BINARY_ENTITLEMENTS], path = (anx_resp_ptr_fn)anx_resp[ANX_RESP_GET_BINARY_PATH];
    if (anx_resp_ents_off || !of || !ents || !path || !anx_resp[ANX_RESP_RELEASE] || !csproc_get_platform_binary(p) || !anx_resp_build()) return;
    if (of(p, 0, &id) || !id) return;
    void **at = (void **)((char *)id + ANX_RESP_ENTS), *none = 0;
    const char *own = path(id);
    struct vnode *vp = 0;
    char *b = 0;
    /* only the program's own identity: of a child of the Terminal it is the Terminal's, which has been here before */
    if (!ents(id) && !__atomic_load_n(at, __ATOMIC_ACQUIRE) && own && (vp = proc_getexecutablevnode(p)) &&
        (b = IOMallocZeroData_external(ANX_PATH_MAX)) && anx_path_of(vp, b, 0, 0) > 0 && anx_streq0(b, own)) {
        void *d = anx_resp_asks(vp, p), *ours = d; /* one reference, ours until it is in the place */
        if (d && !__atomic_compare_exchange_n(at, &none, d, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) osobject_release(d); /* never was in it */
        else if (d && ents(id) == d) __atomic_fetch_add(&anx_resp_given, 1, __ATOMIC_RELAXED); /* the identity's now: freed with it */
        else if (d) {
            /* Taken out, but not released: since the write another CPU may have read the pointer and still use it. A few
             * bytes stay behind; nothing is written from here on. */
            anx_resp_ents_off = 1;
            __atomic_compare_exchange_n(at, &ours, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
            printf("AnathemaSandbox: Quarantine keeps a program's entitlements somewhere else: not given to it\n");
        }
    }
    if (b) IOFreeData(b, ANX_PATH_MAX);
    if (vp) vnode_put(vp);
    ((void (*)(void *))anx_resp[ANX_RESP_RELEASE])(id);
}
