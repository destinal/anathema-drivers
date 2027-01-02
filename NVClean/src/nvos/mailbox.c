/*
 * mailbox.c: see mailbox.h. Tried by tools/mailboxcheck.c over NVIDIA's own pci_pbi.c and RmGetGpuUuidRaw.
 * SPDX-License-Identifier: MIT
 */
#include "mailbox.h"

enum { LIST_READS = 256 };      /* a capability list has at most 48 entries, and RM reads up to 4 bytes of each */

/* The start's thread alone writes these; nothing else of RM's runs when it asks. */
static struct { int on, stuck; NvU32 bytes, first, command, polls, word; } now;

#ifdef NVC_TEST_MAILBOX
/* ONLY in a build with NVC_TEST_MAILBOX=1, whose binary holds "TEST BUILD": a card whose mailbox works gives no UUID there. What is read of
 * the command keeps its interrupt bit, as from an rtx 3070 once its GSP runs; RM's own polling, time limit and way to the GSP's UUID are the
 * real ones, and nothing else is written to the card. nvc_testmailbox=1: from the first start on, 2: from the first wake on. */
static unsigned asked;
static int stuck(void)
{
    const unsigned how = (unsigned)mk_boot_arg("nvc_testmailbox", 0);
    const int yes = how == 1 || (how == 2 && asked);
    asked++;
    if (yes) mk_log("TEST BUILD: the mailbox is made to fail (nvc_testmailbox=%u)", how);
    return yes;
}
#else
static int stuck(void) { return 0; }
#endif

static int same(const nvc_card_marks *a, const nvc_card_marks *b)
{
    return a->id == b->id && a->revision == b->revision && a->subsystem == b->subsystem && a->boot0 == b->boot0 &&
           a->serial[0] == b->serial[0] && a->serial[1] == b->serial[1];
}

/* What tells this card from another without the mailbox. The serial number is there on some cards only; it is never logged. */
static void look(const nvc_gpu_desc *d, nvc_card_marks *m)
{
    NvU32 off = 0x100, n;
    mk_memset(m, 0, sizeof(*m));
    m->id = mk_pci_read(d->pci, 0x00, 4);
    m->revision = mk_pci_read(d->pci, 0x08, 4);
    m->subsystem = mk_pci_read(d->pci, 0x2c, 4);
    m->boot0 = nvc_card_ask();
    for (n = 0; off >= 0x100 && n < 48; n++) {
        const NvU32 head = mk_pci_read(d->pci, off, 4);
        if (!head || head == 0xffffffffu) break;
        if ((head & 0xffff) == 0x0003) {
            m->serial[0] = mk_pci_read_untold(d->pci, off + 4);
            m->serial[1] = mk_pci_read_untold(d->pci, off + 8);
            break;
        }
        off = (head >> 20) & 0xffc;
    }
}

/* A card that is gone reads all ones; one still in its reset may give 0x0001 for its vendor. */
static int there(const nvc_gpu_desc *d, const nvc_card_marks *m)
{
    return m->id == ((NvU32)d->device << 16 | d->vendor) && m->boot0 != 0xffffffffu;
}

void nvc_mailbox_forget(nvc_mailbox_keep *k, const char *why)
{
    if (k->kept) mk_log("mailbox: the kept answer is dropped: %s", why);
    k->kept = 0;
}

static void answered(nv_state_t *nv, NV_STATUS st)
{
    nv->nv_uuid_cache.pci_uuid_read_attempted = NV_TRUE;
    nv->nv_uuid_cache.pci_uuid_status = st;
}

NvU8 nvc_mailbox_byte(NvU8 v)
{
    /* RM walks the capability list without a limit: a card that is gone (0xff everywhere) or a list that bites its tail would hold it for good */
    return now.on && ++now.bytes > LIST_READS ? 0 : v;
}

NvU32 nvc_mailbox_dword(NvU32 off, NvU32 v)
{
    if (now.on && !now.first) { now.first = off; now.command = off - 0xc; }     /* RM begins with the mutex, 12 bytes after the command */
    if (off == now.command && off) { if (now.stuck) v |= 1u << 31; now.polls++; now.word = v; }
    return v;
}

void nvc_mailbox_ask(nv_state_t *nv, const nvc_gpu_desc *desc)
{
    nvc_mailbox_keep *k = desc->mailbox;
    nvc_card_marks m, after;
    NvU64 t;
    NvU32 ms;
    NV_STATUS st;
    mk_memset(&now, 0, sizeof(now));
    now.command = 0xb8;
    if (!k || !mk_boot_arg("nvc_mailbox", 1)) {
        mk_log("mailbox: not asked before the GSP starts (nvc_mailbox=0): RM asks it afterwards");
        return;
    }
    look(desc, &m);
    if (!there(desc, &m)) {
        nvc_mailbox_forget(k, "the card does not answer");
        answered(nv, NV_ERR_NOT_SUPPORTED);         /* for this start only: RM would wait its full time, or walk 0xff for good */
        mk_log("mailbox: the card does not answer as %04x:%04x (config 0x%08x, register 0x%08x): not asked", desc->vendor, desc->device, m.id, m.boot0);
        return;
    }
    if (k->kept && !same(&k->card, &m)) nvc_mailbox_forget(k, "this is another card");
    if (k->kept) {
        answered(nv, k->status);
        mk_log("mailbox: not asked, this card gave no UUID there before (0x%x): RM takes the GSP's", k->status);
        return;
    }
    nvc_stage("GPU mailbox");
    t = mk_now_ns();
    now.stuck = stuck();
    now.on = 1;
    rm_get_gpu_uuid_raw(NULL, nv);
    now.on = now.stuck = 0;
    ms = (NvU32)((mk_now_ns() - t) / 1000000);
    st = nv->nv_uuid_cache.pci_uuid_read_attempted ? nv->nv_uuid_cache.pci_uuid_status : NV_ERR_BUSY_RETRY;
    look(desc, &after);
    /* a mutex that somebody holds says nothing of the card, nor does a failure while the card went away */
    if (st != NV_OK && st != NV_ERR_IN_USE && st != NV_ERR_BUSY_RETRY && there(desc, &after) && same(&m, &after)) {
        k->card = m; k->status = st; k->kept = 1;
    }
    mk_log("mailbox: asked before the GSP starts: %s (0x%x) after %u ms, %u polls, last word 0x%08x%s%s", st == NV_OK ? "a UUID" : "no UUID", st, ms,
           now.polls, now.word, st == NV_OK ? "; RM does not ask again" : k->kept ? "; kept for this card" : "", st != NV_OK && ms >= 100 ? "; THE CARD GAVE NOTHING FOR THIS TIME" : "");
    now.polls = now.word = 0;
}

void nvc_mailbox_told(nv_state_t *nv, const nvc_gpu_desc *desc)
{
    nvc_mailbox_keep *k = desc->mailbox;
    const NvU64 t = mk_now_ns();
    const NvU8 *u = rm_get_gpu_uuid_raw(NULL, nv);
    const NvU32 ms = (NvU32)((mk_now_ns() - t) / 1000000);
    const int box = nv->nv_uuid_cache.pci_uuid_read_attempted && nv->nv_uuid_cache.pci_uuid_status == NV_OK;
    NvU32 i, differ = 0, sum = 0;
    if (!u) { mk_log("UUID: none, neither from the mailbox nor from the GSP"); return; }
    for (i = 0; i < 16; i++) { if (k) differ |= (NvU32)(u[i] ^ k->uuid[i]); sum = (sum * 31 + u[i]) & 0xffff; }
    mk_log("UUID: from the %s, %u ms, %s; mailbox polled %u times since the GSP started, last word 0x%08x", box ? "mailbox" : "GSP", ms,
           !k || !k->uuid_known ? "the first in this boot" : differ ? "NOT the one of the last start" : "the same as at the last start", now.polls, now.word);
    /* to compare over restarts: 16 bits, on request only, because the log goes into reports */
    if (mk_boot_arg("nvc_uuidsum", 0)) mk_log("UUID: sum %04x", sum);
    if (k) { mk_memcpy(k->uuid, u, 16); k->uuid_known = 1; }
}
