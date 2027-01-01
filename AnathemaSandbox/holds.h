/* AnathemaSandbox: rights to the user's folders that a program of the system holds itself (sec-cleanroom spec/24 D.2, 5 and 8).
 *
 * com.apple.private.tcc.allow is a list of tccd's services the holder may use without a question. A Mac's kernel reads it
 * before it asks anybody: tccd refuses app extensions outright, so System Settings' own page of Privacy & Security, which
 * holds kTCCServiceSystemPolicyAllFiles, was refused here. Only for programs of the system (their hashes are in
 * AnathemaAMFI's list), and from the signature the kernel has checked, whatever another program claims. */
extern void *anx_dict_get(const void *dict, const char *key) __asm("__ZNK12OSDictionary9getObjectEPKc");
extern unsigned anx_array_count(const void *array) __asm("__ZNK7OSArray8getCountEv");
extern void *anx_array_at(const void *array, unsigned i) __asm("__ZNK7OSArray9getObjectEj");
extern bool anx_string_is(const void *string, const char *s) __asm("__ZNK8OSString9isEqualToEPKc");
extern const char anx_osarray[] __asm("__ZN7OSArray10gMetaClassE"), anx_osstring[] __asm("__ZN8OSString10gMetaClassE");

static int anx_ask_holds(struct proc *p, const char *service) {
    if (!csproc_get_platform_binary(p)) return 0;
    const char *own = cs_identity_get(p);
    if (own && anx_streq0(own, "com.apple.installer.osinstallersetupd")) return 0; /* a Mac asks tccd about it all the same */
    struct vnode *vp = proc_getexecutablevnode(p);
    if (!vp) return 0;
    int yes = 0;
    void *d = anx_resp_dict(vp, p);
    vnode_put(vp);
    if (!d) return 0;
    const void *a = anx_dict_get(d, "com.apple.private.tcc.allow");
    if (a && anx_metacast(a, anx_osarray)) {
        const unsigned n = anx_array_count(a);
        for (unsigned i = 0; i < n && !yes; i++) {
            const void *s = anx_array_at(a, i);
            if (s && anx_metacast(s, anx_osstring)) yes = anx_string_is(s, service) || anx_string_is(s, "kTCCServiceAll");
        }
    }
    osobject_release(d);
    return yes;
}
