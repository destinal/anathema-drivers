/* policy.c's vnode_check_signature hook, called as the kernel does, on the signatures of mkdevid.py. A refusal is an
 * error and a fatal description: with the error alone xnu runs the program on as unsigned code. xnu frees the
 * description with kfree_data(desc, len), so it has to come from kalloc_data with exactly that length. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/errno.h>
typedef void *thread_t;
typedef int boolean_t;
static int sysctl_register_oid(int *oid) { return !oid; }
#include "../policy.c"

/* ---- the kernel, as far as the hook goes */
struct cs_blob { const uint8_t *sb, *cd; size_t len; unsigned int flags, category; };
int anx_screen_check_open_service(void *c, void *s, unsigned int t) { (void)c; (void)s; (void)t; return 0; }      /* screen.cpp: screen_test.c has its rules */
int anx_screen_check_open(void *c, void *s, unsigned int t) { (void)c; (void)s; (void)t; return 0; }
static uint8_t no_hash[20], listed_hash[20] = {1};
static struct cs_blob *bound_blob;
static uint8_t bound_hash[20];
const uint8_t *csblob_get_cdhash(struct cs_blob *b) {
    return b == bound_blob ? bound_hash : b->len == 1 ? listed_hash : no_hash; /* length 1: the made-up listed program */
}
int csblob_get_platform_binary(struct cs_blob *b) { return !!(b->flags & 0x04000000u); }
static struct cs_blob *self_blob, *file_blob;
static uint64_t file_at;
static struct proc *me;
struct proc *current_proc(void) { return me; }
static struct proc *tp_target;
static int tp_rele, tp_restricted, tp_uid;
static uint64_t tp_now;
static const char *tp_key;
struct proc *proc_find_ident(struct proc_ident *i) { (void)i; return tp_target; }
int proc_rele(struct proc *p) { (void)p; return ++tp_rele; }
char *proc_best_name(struct proc *p) { (void)p; return (char *)"someone"; }
int cs_restricted(struct proc *p) { (void)p; return tp_restricted; }
unsigned int kauth_cred_getuid(void *c) { (void)c; return tp_uid; }
void clock_get_uptime(uint64_t *t) { *t = tp_now; }
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
int anx_ent_bool(struct proc *p, const char *key) { (void)p; return !(tp_key && !strcmp(key, tp_key)); }
struct cs_blob *csproc_get_blob(struct proc *p) { (void)p; return self_blob; }
struct cs_blob *csfg_get_csblob(struct fileglob *f, uint64_t at) { (void)f; return at == file_at ? file_blob : 0; }
unsigned int csblob_get_flags(struct cs_blob *b) { return b->flags; }
const char *csblob_get_identity(struct cs_blob *b) { (void)b; return "test.program"; }
int csblob_set_validation_category(struct cs_blob *b, unsigned int c) { b->category = c; return 0; }
const uint8_t *csblob_get_addr(struct cs_blob *b) { return b->sb; }
unsigned long csblob_get_size(struct cs_blob *b) { return b->len; }
const uint8_t *csblob_get_code_directory(struct cs_blob *b) { return b->cd; }
static int no_memory, no_data;
void *IOMallocData(unsigned long n) { return no_memory ? 0 : malloc(n); }
void IOFreeData(void *p, unsigned long n) { (void)n; free(p); }
static void *data;
static unsigned long data_len;
void *kalloc_data_external(unsigned long n, int flags) {
    (void)flags;
    return no_data ? 0 : (data_len = n, data = calloc(1, n));
}
/* no bundle, so no profile */
int vn_getpath(struct vnode *v, char *p, int *n) { (void)v, (void)p, (void)n; return ENOENT; }
int vnode_lookup(const char *p, int f, struct vnode **v, struct vfs_context *c) { (void)p, (void)f, (void)v, (void)c; return ENOENT; }
int vnode_put(struct vnode *v) { (void)v; return 0; }
int vnode_isreg(struct vnode *v) { (void)v; return 0; }
struct vfs_context *vfs_context_kernel(void) { return 0; }
struct ucred *vfs_context_ucred(struct vfs_context *c) { (void)c; return 0; }
struct proc *vfs_context_proc(struct vfs_context *c) { (void)c; return 0; }
int vn_rdwr(int rw, struct vnode *v, char *b, int n, long long o, int s, int f, struct ucred *c, int *r, struct proc *p) {
    (void)rw, (void)v, (void)b, (void)n, (void)o, (void)s, (void)f, (void)c, (void)r, (void)p;
    return EIO;
}
void clock_get_calendar_microtime(unsigned long *s, unsigned int *u) { *s = 1766000000, *u = 0; }
/* ---- what else policy.c refers to */
const unsigned char anx_apple_roots[1];
const unsigned int anx_apple_roots_len;
const struct anx_tc_room anx_tc_room;
int anx_rules_platform_mark, anx_rules_ents_object = 1;
uint64_t anx_ents_filled, anx_ents_malformed;
int anx_amfi_take_over(void) { return 0; }
static int screen_told, screen_error, told_first, expected_first, policy_error, thread_error;
void anx_launchd_go(void) { told_first = screen_told; }
void anx_screen_expect_policy(void) { expected_first = !screen_told; }
void anx_screen_policy(int e) { screen_told++, screen_error = e; }
int copyin(const user_addr_t u, void *k, size_t n) { (void)u, (void)k, (void)n; return EFAULT; }
int copyout(const void *k, user_addr_t u, size_t n) { (void)u, (void)k, (void)n; return EFAULT; }
int proc_issetugid(struct proc *p) { (void)p; return 0; }
int csproc_hardened_runtime(struct proc *p) { (void)p; return 0; }
int csproc_get_platform_binary(struct proc *p) { (void)p; return 0; }
int proc_pid(struct proc *p) { (void)p; return 0; }
void proc_name(int pid, char *b, int n) { (void)pid; if (n) b[0] = 0; }
/* with_arg: the kernel was started with anx_tc_bound=0 */
static int asked_bound, with_arg;
boolean_t PE_parse_boot_argn(const char *a, void *p, int n) {
    if (strcmp(a, "anx_tc_bound") || n != sizeof(int)) return 0;
    asked_bound++;
    if (with_arg) *(int *)p = 0;
    return with_arg;
}
int mac_policy_register(struct anx_policy_conf *c, unsigned int *h, void *x) { (void)c, (void)h, (void)x; return policy_error; }
kern_return_t kernel_thread_start(void (*f)(void *, int), void *a, thread_t *o) { (void)o; if (!thread_error) f(a, 0); return thread_error; }
void thread_deallocate(thread_t t) { (void)t; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL policy_test.c:%d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint8_t *slurp(const char *dir, const char *name, size_t *n) {
    char path[1024];
    FILE *f;
    uint8_t *b;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    if (!(f = fopen(path, "rb"))) { printf("cannot open %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END), *n = (size_t)ftell(f), fseek(f, 0, SEEK_SET);
    b = malloc(*n + 1);
    if (fread(b, 1, *n, f) != *n) exit(2);
    b[*n] = 0;
    fclose(f);
    return b;
}

/* the hook's answer for one signature; `says`: what its fatal description has to name, 0 = none may be there */
static unsigned int got_flags;
static void hook(const char *dir, const char *cases, const char *name, int want, unsigned int category, const char *says) {
    char file[160], key[160];
    const char *line = cases;
    struct cs_blob b = {0, 0, 0, 0x2, 0};
    unsigned int flags = b.flags, signer = 0;
    char *desc = 0;
    size_t desc_len = 0, at;
    int e;
    snprintf(key, sizeof key, "%s ", name);
    while (strncmp(line, key, strlen(key))) {
        if (!(line = strchr(line, '\n'))) { printf("no case %s\n", name); exit(2); }
        line++;
    }
    at = strtoul(line + strlen(key), 0, 10);
    snprintf(file, sizeof file, "%s.sig", name);
    b.sb = slurp(dir, file, &b.len), b.cd = b.sb + at;
    data = 0, data_len = 0;
    e = anx_vnode_check_signature(0, 0, ANX_CPU_TYPE_X86_64, &b, &flags, &signer, 0, 0, &desc, &desc_len);
    got_flags = flags;
    CHECK(e == want, "%s: error %d, want %d", name, e, want);
    CHECK(!!(flags & 0x04000000u) == (category == 1), "%s: platform flag, flags %x", name, flags);
    CHECK(b.category == category, "%s: category %u, want %u", name, b.category, category);
    if (says) {
        CHECK(desc && desc == data && desc_len == data_len && desc_len == strlen(desc) + 1, "%s: fatal description missing, or not kalloc_data's", name);
        CHECK(desc && strstr(desc, "test.program") && strstr(desc, says), "%s: fatal description '%s'", name, desc ? desc : "");
    } else CHECK(!desc && !desc_len && !data, "%s: a fatal description", name); /* with error 0 the kernel panics on one */
    free(data);
    free((void *)b.sb);
}

/* the screen's guard hears what came of the registration, before launchd is let go on, and that it is on its way */
static void screen_hears(const char *what, int thread, int policy, int want) {
    screen_told = told_first = expected_first = 0, screen_error = -1, thread_error = thread, policy_error = policy;
    anx_amfi_register();
    CHECK(expected_first && screen_told == 1 && screen_error == want && told_first == !thread, "%s: told %d times, error %d", what, screen_told, screen_error);
}

/* A program of the trust list with its entitlements in both forms, made here: the CodeDirectory (and so the cdhash that is
 * listed) has the hashes of `xml` and `der`; the signature then carries `xml2` and `der2`, as a changed copy would. */
static uint32_t put32(uint8_t *p, uint32_t v) { p[0] = v >> 24, p[1] = v >> 16, p[2] = v >> 8, p[3] = v; return v; }
static size_t put_xml(uint8_t *b, const char *key, const char *value) {
    int n = sprintf((char *)b + 8, "<plist version=\"1.0\"><dict><key>%s</key><%s/></dict></plist>", key, value);
    put32(b, 0xfade7171);
    return put32(b + 4, 8 + (uint32_t)n);
}
static size_t put_der(uint8_t *b, const char *key, int value) {
    size_t k = strlen(key), n = 8;
    put32(b, 0xfade7172);
    b[n++] = 0x70, b[n++] = (uint8_t)(k + 12);          /* [APPLICATION 16] { 1, dict } */
    b[n++] = 2, b[n++] = 1, b[n++] = 1;
    b[n++] = 0xb0, b[n++] = (uint8_t)(k + 7);
    b[n++] = 0x30, b[n++] = (uint8_t)(k + 5);
    b[n++] = 0x0c, b[n++] = (uint8_t)k;
    memcpy(b + n, key, k), n += k;
    b[n++] = 1, b[n++] = 1, b[n++] = value ? 0xff : 0;
    return put32(b + 4, (uint32_t)n);
}
enum { LISTED = 1, TWICE = 2, NO_SLOTS = 4, OTHER_CD = 8, PLATFORM = 16,
       SX = 32, SD = 64,   /* the CodeDirectory has the hash of an XML, of a DER copy */
       HX = 128, HD = 256, /* the signature carries one */
       BOTH = SX | SD | HX | HD, EMPTY = 512, CUT = 1024 };
static void bound(const char *what, int how, const char *key, const char *xv, int dv, const char *xv2, int dv2, int want) {
    static uint8_t sb[4096], entry[ANX_TC_ENTRY];
    const struct anx_tc was = anx_tc;
    uint8_t x[512], d[512], x2[512], d2[512], full[32], *cd = sb + 12 + 4 * 8;
    size_t xn = put_xml(x, key, xv), dn = put_der(d, key, dv), x2n = put_xml(x2, key, xv2), d2n = put_der(d2, key, dv2), at;
    struct cs_blob b = {sb, cd, 0, 0x2, 0};
    unsigned int flags = 2, signer = 0, count = 0;
    int unbound = anx_tc_unbound, e;
    char *desc = 0;
    size_t desc_len = 0, cd_n = 44 + 7 * 32;
    if (how & EMPTY) { /* a blob with nothing in it: 8 bytes of header */
        xn = x2n = put32(x + 4, 8), put32(x2 + 4, 8);
    }
    memset(sb, 0, sizeof sb), memset(entry, 0, sizeof entry);
    put32(cd, 0xfade0c02), put32(cd + 4, (uint32_t)cd_n), put32(cd + 8, 0x20001), put32(cd + 16, (uint32_t)cd_n);
    put32(cd + 24, how & NO_SLOTS ? 2 : 7), cd[36] = 32, cd[37] = 2;
    if (how & SX) anx_sha256(x, xn, cd + cd_n - 5 * 32);
    if (how & SD) anx_sha256(d, dn, cd + cd_n - 7 * 32);
    at = 12 + 4 * 8 + cd_n;
#define SLOT(type, off) (put32(sb + 12 + count * 8, type), put32(sb + 16 + count * 8, (uint32_t)(off)), count++)
    SLOT(0, cd - sb);
    if (how & HX) memcpy(sb + at, x2, x2n), SLOT(5, at), at += x2n;
    if (how & HD) memcpy(sb + at, d2, d2n), SLOT(7, at), at += d2n;
    if (how & TWICE) memcpy(sb + at, x, xn), SLOT(5, at), at += xn;
    put32(sb, 0xfade0cc0), put32(sb + 4, (uint32_t)at), put32(sb + 8, count), b.len = at;
    anx_sha256(cd, cd_n, full), memcpy(bound_hash, full, 20), bound_blob = &b;
    if (how & CUT) put32(sb + at - d2n + 4, (uint32_t)d2n + 64); /* the last copy says it is longer than the signature */
    if (how & OTHER_CD) bound_hash[3] ^= 1;
    memcpy(entry, bound_hash, 20), entry[21] = ANX_TC_FLAG_M27AOT;
    if (how & LISTED) anx_tc.entries = entry, anx_tc.count = 1;
    e = anx_vnode_check_signature(0, 0, ANX_CPU_TYPE_X86_64, &b, &flags, &signer, 0, 0, &desc, &desc_len);
    CHECK(!!(flags & 0x04000000u) == want, "%s: flags %x, error %d", what, flags, e);
    CHECK(!want || !e, "%s: error %d", what, e);
    CHECK(anx_tc_unbound - unbound == (!want && (how & LISTED)), "%s: counted %d", what, anx_tc_unbound - unbound);
    if (how & PLATFORM) CHECK(e == (want ? 0 : EPERM), "%s: claims a platform key, error %d", what, e);
    free(desc), desc = 0, data = 0;
    bound_blob = 0, anx_tc = was;
}
static void bound_all(void) {
    static const char K[] = "com.apple.private.tcc.allow", O[] = "com.apple.security.app-sandbox";
    const int was = anx_rules_platform_mark;
    anx_rules_platform_mark = 1;
    bound("listed, both copies as signed", LISTED | BOTH, K, "true", 1, "true", 1, 1);
    bound("not in the list", BOTH | PLATFORM, K, "true", 1, "true", 1, 0);
    bound("listed, no entitlements at all", LISTED, K, "true", 1, "true", 1, 1);
    bound("listed, no entitlements, no slots for them", LISTED | NO_SLOTS, K, "true", 1, "true", 1, 1);
    bound("listed, XML only, as signed", LISTED | SX | HX, K, "true", 1, "true", 1, 1);
    bound("listed, DER only, as signed", LISTED | SD | HD, K, "true", 1, "true", 1, 1);
    bound("listed, an empty XML copy as signed", LISTED | BOTH | EMPTY, K, "true", 1, "true", 1, 1);
    bound("listed, an empty XML copy nobody signed", LISTED | HX | SD | HD | EMPTY, O, "true", 1, "true", 1, 0);
    bound("XML altered", LISTED | BOTH | PLATFORM, K, "false", 0, "true", 0, 0);
    bound("DER altered", LISTED | BOTH, O, "true", 1, "true", 0, 0);
    bound("both altered", LISTED | BOTH | PLATFORM, K, "false", 0, "true", 1, 0);
    bound("XML put in", LISTED | HX | SD | HD | PLATFORM, K, "true", 1, "true", 1, 0);
    bound("DER put in", LISTED | SX | HX | HD, O, "true", 1, "true", 1, 0);
    bound("XML put in, no slot for it", LISTED | HX | NO_SLOTS, O, "true", 1, "true", 1, 0);
    bound("XML taken out", LISTED | SX | SD | HD, O, "true", 1, "true", 1, 0);
    bound("DER taken out", LISTED | SX | HX | SD, O, "true", 1, "true", 1, 0);
    bound("XML twice", LISTED | BOTH | TWICE, O, "true", 1, "true", 1, 0);
    bound("DER longer than the signature", LISTED | BOTH | CUT, O, "true", 1, "true", 1, 0);
    bound("listed hash isn't this CodeDirectory's", LISTED | BOTH | OTHER_CD, O, "true", 1, "true", 1, 0);
    /* the boot argument that turns the check off: heard by the build made for comparing, unknown to the one users get */
    with_arg = 1, anx_amfi_register(), with_arg = 0;
    anx_rules_platform_mark = 1;
#ifdef ANX_TEST_TC_BOUND
    CHECK(asked_bound, "the test build did not ask for anx_tc_bound");
    bound("anx_tc_bound=0, test build: an altered copy keeps the mark", LISTED | HX | SD | HD, O, "true", 1, "true", 1, 1);
    anx_tc_bound = 1;
#else
    CHECK(!asked_bound, "the build for users asks for anx_tc_bound");
    bound("anx_tc_bound=0, build for users: an altered copy loses the mark", LISTED | HX | SD | HD, O, "true", 1, "true", 1, 0);
#endif
    anx_rules_platform_mark = was;
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : ".";
    size_t n;
    uint8_t *r = slurp(dir, "roots.der", &n);
    char *cases;
    screen_hears("registered", 0, 0, 0);
    screen_hears("the name is taken", 0, EEXIST, EEXIST);
    screen_hears("no thread", 5, 0, 5);
    anx_roots.count = 0;
    if (anx_roots_load(&anx_roots, r, (int)n) != 1) return 2;
    cases = (char *)slurp(dir, "cases.txt", &n);
    hook(dir, cases, "devid_ok", 0, 6, 0);
    hook(dir, cases, "adhoc", 0, 0, 0);
    hook(dir, cases, "devid_private", EPERM, 0, "com.apple.private.tcc.allow");
    hook(dir, cases, "devid_restricted", EPERM, 0, "com.apple.developer.web-browser");
    hook(dir, cases, "devid_signing_identifier", 0, 6, 0);
    hook(dir, cases, "apple_ok", 0, 0, 0); /* no mark for the list: none by certificate either */
    /* no platform mark (no list, or a damaged one): Apple's own daemons hold these keys too, so nobody is refused */
    hook(dir, cases, "adhoc_private", 0, 0, 0);
    hook(dir, cases, "adhoc_keychain_groups", 0, 0, 0);
    anx_rules_platform_mark = 1;
    hook(dir, cases, "adhoc", 0, 0, 0);
    hook(dir, cases, "adhoc_unrestricted", 0, 0, 0);
    hook(dir, cases, "adhoc_private", EPERM, 0, "claims the platform-only entitlement com.apple.private.tcc.allow");
    hook(dir, cases, "devid_private", EPERM, 0, "claims the platform-only entitlement com.apple.private.tcc.allow");
    hook(dir, cases, "devid_restricted", EPERM, 0, "com.apple.developer.web-browser");
    hook(dir, cases, "devid_signing_identifier", 0, 6, 0);
    hook(dir, cases, "devid_ok", 0, 6, 0);
    /* Apple's own certificate: platform code with its private entitlements; everything near it refused as before */
    CHECK(!anx_file_check_mmap(0, 0, 0, 5, 0, 0, 0), "a map refused before any program was marked");
    hook(dir, cases, "apple_ok", 0, 1, 0);
    CHECK((got_flags & 0x24004300u) == 0x24004300u, "apple_ok: flags %x", got_flags);
    hook(dir, cases, "apple_no_ents", 0, 1, 0);
    hook(dir, cases, "apple_ents_taken_out", 0, 0, 0); /* claims nothing any more: starts, but as ordinary code */
    hook(dir, cases, "marked_devid", 0, 6, 0);
    CHECK(anx_apple_marked == 2, "marked %d", (int)anx_apple_marked);
    hook(dir, cases, "marked_devid_private", EPERM, 0, "claims the platform-only entitlement com.apple.private.tcc.allow");
    static const char *const near[] = {"apple_old_tampered_cd", "apple_old_other_root", "apple_old_name_differs", "apple_old_no_marker", "apple_old_sha1_cms", "apple_old_adhoc_flag", "apple_old_qa", "apple_qa", "apple_names_only", "apple_other_root", "apple_leaf_by_wrong_key",
        "apple_leaf_wwdr", "apple_leaf_devid_ca", "apple_devid_leaf", "apple_no_ca", "apple_self_signed", "apple_tampered_cd", "apple_other_cms",
        "apple_tampered_sig", "apple_wrong_signer_key", "apple_adhoc_flag", "apple_linker_flag", "apple_platform_id", "apple_other_ents", "apple_ents_twice",
        "apple_xml_ents_taken_out", "apple_unknown_slot", "apple_added_requirements", "apple_requirements_taken_out"};
    for (size_t i = 0; i < sizeof near / sizeof near[0]; i++) hook(dir, cases, near[i], EPERM, 0, "claims the platform-only entitlement com.apple.private.tcc.allow");
    hook(dir, cases, "apple_old_ca", 0, 1, 0);
    hook(dir, cases, "apple_old_sha1_certs", 0, 1, 0);
    anx_devid_ready_to_roll = 1; /* then only the new chain counts */
    hook(dir, cases, "apple_old_ca", EPERM, 0, "claims the platform-only entitlement com.apple.private.tcc.allow");
    hook(dir, cases, "apple_old_ca_no_ents", 0, 0, 0);
    hook(dir, cases, "apple_ok", 0, 1, 0);
    anx_devid_ready_to_roll = 0;
    {   /* the list says it is not platform: the certificate does not overrule that */
        static uint8_t entry[ANX_TC_ENTRY];
        const struct anx_tc was = anx_tc;
        entry[ANX_TC_CDHASH + 1] = ANX_TC_FLAG_NO_PLATFORM;
        anx_tc.entries = entry, anx_tc.count = 1;
        hook(dir, cases, "apple_ok", EPERM, 0, "claims the platform-only entitlement");
        anx_tc = was;
    }
    anx_apple = 0;
    hook(dir, cases, "apple_ok", EPERM, 0, "claims the platform-only entitlement");
    hook(dir, cases, "apple_no_ents", 0, 0, 0);
    CHECK(!(got_flags & ~2u), "switched off, still adds %x", got_flags);
    anx_apple = 1;
    {   /* what such a program may map: platform code only, at the offset that is mapped */
        struct cs_blob own = {0, 0, 0, 0x04002000u, 1}, python = {0, 0, 0, 0x04000000u, 1}, asks = {0, 0, 0, 0x2000u, 0}, plain = {0, 0, 0, 0, 0}, lib = {0, 0, 0, 0x04000000u, 1}, listed = {0, 0, 1, 0x04002000u, 1};
        struct fileglob *fg = (struct fileglob *)&own;
        static uint8_t entry[ANX_TC_ENTRY];
        const struct anx_tc was = anx_tc;
        int mp = 7;
        memcpy(entry + 0, listed_hash, 20);
        self_blob = &own, file_blob = &lib;
        CHECK(!anx_file_check_mmap(0, fg, 0, 5, 2, 0, &mp) && mp == 7, "platform library refused");
        CHECK(anx_file_check_mmap(0, fg, 0, 5, 2, 4096, &mp) == EPERM, "a slice without a signature allowed");
        file_blob = &plain;
        CHECK(anx_file_check_mmap(0, fg, 0, 5, 2, 0, &mp) == EPERM && mp == 7, "a foreign library allowed");
        file_blob = 0;
        CHECK(anx_file_check_mmap(0, fg, 0, 5, 2, 0, &mp) == EPERM, "an unsigned library allowed");
        CHECK(!anx_file_check_mmap(0, fg, 0, 1, 2, 0, &mp) && mp == 3, "a data map keeps exec: maxprot %d", mp);
        self_blob = &plain, mp = 7;
        CHECK(!anx_file_check_mmap(0, fg, 0, 5, 2, 0, &mp) && mp == 7, "an ordinary program is judged");
        self_blob = &python;
        CHECK(!anx_file_check_mmap(0, fg, 0, 5, 2, 0, &mp) && mp == 7, "a program without library validation is judged");
        self_blob = &asks;
        CHECK(!anx_file_check_mmap(0, fg, 0, 5, 2, 0, &mp), "other people's library validation is judged here");
        self_blob = 0;
        CHECK(!anx_file_check_mmap(0, fg, 0, 5, 2, 0, &mp), "an unsigned program is judged");
        self_blob = &listed, anx_tc.entries = entry, anx_tc.count = 1;
        CHECK(!anx_file_check_mmap(0, fg, 0, 5, 2, 0, &mp), "a program of the list is judged");
        self_blob = 0, anx_tc = was;
    }
    /* restricted keys that aren't platform-only: only a certificate that allows them helps, a made-up one doesn't */
    hook(dir, cases, "adhoc_keychain_groups", EPERM, 0, "claims the restricted entitlement keychain-access-groups");
    hook(dir, cases, "self_signed_keychain_groups", EPERM, 0, "claims the restricted entitlement keychain-access-groups");
    hook(dir, cases, "mas_restricted", 0, 4, 0);
    /* and what a Mac lets anybody claim still runs */
    hook(dir, cases, "adhoc_app_identifier", 0, 0, 0);
    hook(dir, cases, "self_signed_debug", 0, 0, 0);
    /* nobody can judge a certificate: signed code is left alone, ad-hoc code is still refused */
    anx_devid = 0;
    hook(dir, cases, "mas_restricted", 0, 0, 0);
    hook(dir, cases, "adhoc_keychain_groups", EPERM, 0, "keychain-access-groups");
    anx_devid = 1;
    no_memory = 1; /* code whose entitlements nobody could read does not run */
    hook(dir, cases, "adhoc_unrestricted", ENOMEM, 0, "no memory");
    hook(dir, cases, "adhoc", 0, 0, 0);
    no_memory = 0;
    no_data = 1;
    hook(dir, cases, "adhoc_private", EPERM, 0, 0);
    no_data = 0;
    anx_ent_refuse = 0; /* only logs */
    hook(dir, cases, "adhoc_private", 0, 0, 0);
    hook(dir, cases, "adhoc_keychain_groups", 0, 0, 0);
    anx_ent_refuse = 1;
    anx_rules_platform_mark = 0;
    no_memory = 1;
    hook(dir, cases, "devid_ok", ENOMEM, 0, "no memory");
    hook(dir, cases, "adhoc", 0, 0, 0);
    no_memory = 0;
    /* no memory for the description: the signature is refused all the same */
    no_data = 1;
    hook(dir, cases, "devid_private", EPERM, 0, 0);
    no_data = 0;
    anx_devid_refuse = 0;
    hook(dir, cases, "devid_private", 0, 0, 0);
    free(cases);
    free(r);
    /* the task port hook decides nothing, whatever it sees; it counts only when switched on, and gives back the process */
    {
        static char procs[2];
        static struct cs_blob sys = {.flags = 0x04000000u};
        me = (struct proc *)&procs[0], tp_target = (struct proc *)&procs[1], self_blob = &sys;
        CHECK(!anx_proc_check_get_task(0, 0, 0) && !anx_taskport_seen && !tp_rele, "switched off, but at work");
        anx_taskport_log = 1;
        for (int i = 0; i < 20; i++) CHECK(!anx_proc_check_get_task(0, 0, (unsigned)i % 3), "the log refused something");
        CHECK(anx_taskport_seen == 20 && anx_taskport_quiet == 12 && tp_rele == 20, "seen %d, not logged %d, given back %d", anx_taskport_seen, anx_taskport_quiet, tp_rele);
        CHECK(!anx_proc_check_get_task(0, 0, 3) && anx_taskport_seen == 20, "a name port counted");
        tp_key = "com.apple.system-task-ports";
        CHECK(!anx_proc_check_get_task(0, 0, 0) && anx_taskport_seen == 20 && tp_rele == 21, "the entitlement is not read");
        tp_key = 0, tp_target = 0;
        CHECK(!anx_proc_check_get_task(0, 0, 0) && anx_taskport_seen == 20 && tp_rele == 21, "a process that is gone");
        anx_taskport_log = 0, self_blob = 0, me = 0;
    }
    bound_all();
    printf("policy: exec hook, %d failures\n", fails);
    return fails != 0;
}
