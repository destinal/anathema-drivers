/* AnathemaSandbox: the entitlements of the program that answers for a process (sec-cleanroom spec/20).
 *
 * Quarantine keeps them with that program's identity, and tccd reads them there (call 182). Quarantine takes them from the
 * signature's entitlement object, which only Apple's AMFI makes: with ours every identity had none. So tccd refused, without
 * a question, what the user runs in the Terminal: a program of the system is only asked about when it holds
 * com.apple.private.tcc.allow-prompting, and the Terminal's was missing. Here the identity gets what the signature says,
 * the first time the program runs: from the same signature the kernel checked, only for programs of the system, only when
 * the entitlements name something of tccd's. Nobody else's keys are taken: tccd believes only Apple's, and those a program
 * may not claim without being Apple's end it at exec (AnathemaAMFI).
 *
 * The place in the identity is Quarantine's own (spec/20 §1, 27.3). It is written only when it is empty and Quarantine's
 * reader agrees, before and after; if the reader ever says something else the place is emptied again and never used. */
extern void *anx_unserialize(const char *xml, size_t n, void **err) __asm("__Z16OSUnserializeXMLPKcmPP8OSString");
extern void *anx_metacast(const void *obj, const void *cls) __asm("__ZN15OSMetaClassBase12safeMetaCastEPKS_PK11OSMetaClass");
extern const char anx_osdictionary[] __asm("__ZN12OSDictionary10gMetaClassE");
extern void osobject_release(void *obj);

#define ANX_RESP_ENTS 0x70 /* in the identity: the dictionary, one reference is the identity's */
#define ANX_RESP_XML_MAX 0x40000
static int anx_resp_ents_off;
static uint32_t anx_resp_given;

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
/* p has just become its program */
static void anx_resp_exec(struct proc *p) {
    void *id = 0;
    int (*of)(struct proc *, int, void **) = (int (*)(struct proc *, int, void **))anx_resp[ANX_RESP_GET_ATTRIBUTION_FOR_PROC];
    const anx_resp_ptr_fn ents = (anx_resp_ptr_fn)anx_resp[ANX_RESP_GET_BINARY_ENTITLEMENTS], path = (anx_resp_ptr_fn)anx_resp[ANX_RESP_GET_BINARY_PATH];
    if (anx_resp_ents_off || !of || !ents || !path || !anx_resp[ANX_RESP_RELEASE] || !csproc_get_platform_binary(p)) return;
    if (of(p, 0, &id) || !id) return;
    void **at = (void **)((char *)id + ANX_RESP_ENTS), *none = 0;
    const char *own = path(id);
    struct vnode *vp = 0;
    char *b = 0;
    /* only the program's own identity: of a child of the Terminal it is the Terminal's, which has been here before */
    if (!ents(id) && !__atomic_load_n(at, __ATOMIC_ACQUIRE) && own && (vp = proc_getexecutablevnode(p)) &&
        (b = IOMallocZeroData_external(ANX_PATH_MAX)) && anx_path_of(vp, b, 0, 0) > 0 && anx_streq0(b, own)) {
        void *d = anx_resp_dict(vp, p);
        if (d && !__atomic_compare_exchange_n(at, &none, d, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) osobject_release(d);
        else if (d && ents(id) != d) {
            anx_resp_ents_off = 1;
            void *was = d;
            if (__atomic_compare_exchange_n(at, &was, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) osobject_release(d);
            printf("AnathemaSandbox: Quarantine keeps a program's entitlements somewhere else: not given to it\n");
        } else if (d) __atomic_fetch_add(&anx_resp_given, 1, __ATOMIC_RELAXED);
    }
    if (b) IOFreeData(b, ANX_PATH_MAX);
    if (vp) vnode_put(vp);
    ((void (*)(void *))anx_resp[ANX_RESP_RELEASE])(id);
}
