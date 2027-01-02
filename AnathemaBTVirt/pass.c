// SPDX-License-Identifier: MIT
// pass.c: the calls of btv.h with nothing in between: what the adapter says goes to macOS and back, only put together from USB packets.
// For tests of the USB side, and to tell a fault of the translation from one of the adapter.
#include "btv.h"

static void puts_(struct btv_asm *a, uint8_t *b, uint32_t cap) { a->b = b; a->cap = cap; a->n = 0; }
void btv_init(struct btv *v, const struct btv_ops *ops, void *ctx)
{
	__builtin_memset(v, 0, sizeof *v);
	v->ops = ops;
	v->ctx = ctx;
	puts_(&v->ev, v->ev_b, sizeof v->ev_b);
	puts_(&v->up_acl, v->ua_b, sizeof v->ua_b);
	puts_(&v->dn_acl, v->da_b, sizeof v->da_b);
}
void btv_piece(struct btv *v, uint8_t bytes) { }
void btv_no_wide(struct btv *v, bool none) { }
bool btv_wide(const struct btv *v) { return false; }
uint8_t btv_voice_setting(const uint8_t *config, uint32_t len, uint8_t *bytes) { *bytes = 24; return 0; }
void btv_host_open(struct btv *v, uint64_t now) { v->open = 1; }
void btv_host_close(struct btv *v, uint64_t now) { v->open = 0; }

/* bytes of one USB transfer into packets: `head` bytes tell how long one is */
static void whole(struct btv *v, struct btv_asm *a, int kind, const uint8_t *p, size_t len, void (*to)(void *, int, const uint8_t *, size_t))
{
	uint32_t head = kind == BTV_EVENT ? 2 : 4;
	while (len) {
		uint32_t want = a->n < head ? head : kind == BTV_EVENT ? 2u + a->b[1] : 4u + (a->b[2] | a->b[3] << 8);
		if (want > a->cap) {            /* no packet is as long */
			a->n = 0;
			return;
		}
		uint32_t k = want - a->n < len ? want - a->n : (uint32_t)len;
		__builtin_memcpy(a->b + a->n, p, k);
		a->n += k; p += k; len -= k;
		if (a->n < head)
			return;
		want = kind == BTV_EVENT ? 2u + a->b[1] : 4u + (a->b[2] | a->b[3] << 8);
		if (a->n == want) {
			a->n = 0;
			to(v->ctx, kind, a->b, want);
		}
	}
}
void btv_host(struct btv *v, int kind, const uint8_t *p, size_t len, uint64_t now)
{
	if (kind == BTV_ACL)
		whole(v, &v->dn_acl, kind, p, len, v->ops->to_chip);
	else
		v->ops->to_chip(v->ctx, kind, p, len);
}
void btv_chip(struct btv *v, int kind, const uint8_t *p, size_t len, uint64_t now)
{
	if (kind == BTV_SCO) {
		if (v->open)
			v->ops->to_host(v->ctx, kind, p, len);
	} else if (v->open)
		whole(v, kind == BTV_EVENT ? &v->ev : &v->up_acl, kind, p, len, v->ops->to_host);
}
void btv_chip_ready(struct btv *v, uint16_t vendor, uint16_t product, uint64_t now)
{
	v->known = 1;
	v->ev.n = v->up_acl.n = v->dn_acl.n = 0;
	v->ops->note(v->ctx, BTV_N_READY, 0);
}
void btv_chip_lost(struct btv *v, uint64_t now) { v->ev.n = v->up_acl.n = v->dn_acl.n = 0; v->ops->note(v->ctx, BTV_N_LOST, 0); }
uint32_t btv_tick(struct btv *v, uint64_t now) { return 1000; }
bool btv_known(const struct btv *v) { return v->known; }
