/* SPDX-License-Identifier: MIT */
/*
 * btv: between the Bluetooth service and whatever chip is there. The service talks to an adapter that is always there and
 * always answers; behind it chips come, go, get reset, and have their oddities. Bytes in, bytes out: no kernel call, no
 * allocation, no lock. Written from the Bluetooth Core specification (Vol 4 Parts A, B and E).
 *
 * All calls under ONE lock. The ops only queue: they never fail, block, or call back into btv_*. Pointers are good during the
 * call only. `now` is in ms, monotonic, and stands still while the PC sleeps.
 */
#ifndef ANX_BTV_H
#define ANX_BTV_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "bac.h"
#include "msbc.h"

#ifdef __cplusplus
extern "C" {
#endif

enum btv_kind { BTV_COMMAND = 1, BTV_ACL = 2, BTV_SCO = 3, BTV_EVENT = 4 };

/* note(): numbers only, never a name, an address or a key */
enum btv_note {
	BTV_N_READY = 1,        /* the chip is set up; value: ms it took */
	BTV_N_LOST,             /* it went; value: connections ended with it */
	BTV_N_SILENT,           /* no answer; value: opcode */
	BTV_N_CHIP_ERROR,       /* it reported a Hardware Error; value: its code */
	BTV_N_NONSENSE,         /* bytes no chip should send; value: event code, or 0x100 | kind */
	BTV_N_UNASKED,          /* an answer nobody waits for; value: opcode */
	BTV_N_FLOOD,            /* too many events in a second; value: event code */
	BTV_N_OWN_ADDRESS,      /* the chip gets a random address of ours; value: opcode */
	BTV_N_SETTING,          /* the chip refused a setting it got from us; value: status << 16 | opcode */
	BTV_N_OTHER_CHIP,       /* another one than the service was told about */
	BTV_N_FULL,             /* a setting or command more than we can keep; value: opcode */
	BTV_N_TOLD,             /* the service was sent a Hardware Error; value: its code */
	BTV_N_RESTART,          /* restart() was asked for; value: ms until the next try */
	BTV_N_NARROW,           /* a headset's offer of 16 kHz kept from the service; value: codecs taken out */
};

/* A voice connection, counted at the service's side: what it got and gave, and who ended it. ms since the start; `_pause` is the longest time without a
 * packet, `_at` when that was over, `_last` when the last one came */
enum btv_by { BTV_BY_SERVICE = 1, BTV_BY_AIR, BTV_BY_LOST, BTV_BY_CLOSE };       /* it asked for the end; the other end or the chip by itself; no chip any more; the service let go */
struct btv_way { uint32_t packets, bytes, pause, at, last; };
struct btv_voice {
	uint64_t from;
	uint32_t ms;
	struct btv_way up, down;
	uint32_t got, bad;              /* packets from the chip, and those it marked as wrong or missing */
	uint8_t coded, by, reason;      /* coded: here. reason: the service's own when it asked, else the event's */
	uint8_t asked, why;             /* the service wanted the end, and why */
};

struct btv_ops {
	void (*to_host)(void *ctx, int kind, const uint8_t *bytes, size_t len);  /* one whole event or packet */
	void (*to_chip)(void *ctx, int kind, const uint8_t *bytes, size_t len);  /* one whole command or packet */
	void (*restart)(void *ctx);     /* the chip is of no use as it is: USB reset, btv_bring_up(), btv_chip_ready() */
	void (*random)(void *ctx, uint8_t *bytes, size_t len);
	void (*note)(void *ctx, int code, uint32_t value);      /* may be NULL */
	void (*over)(void *ctx, const struct btv_voice *voice);         /* may be NULL */
};

#define BTV_CMD         258     /* a command: opcode, length, up to 255 */
#define BTV_EVT         257
#define BTV_DATA        4100    /* an ACL packet */
#define BTV_QUEUE       8       /* commands the service may have waiting */
#define BTV_CONNS       24
#define BTV_PENDS       8
#define BTV_MUTE        8
#define BTV_ADVERTS     8       /* adverts the service may have in the maker look */

struct btv_store { uint8_t *b; uint32_t cap, n; };
struct btv_asm { uint8_t *b; uint32_t cap, n; uint64_t at; };

struct btv {
	const struct btv_ops *ops;
	void *ctx;
	uint64_t now, up_at, ready_at, restart_at, credit_at, second_at, bad_at;
	uint64_t addr_at, set_at[64];   /* when the chip was given a random address of ours, and each advertising set (0: never) */
	uint32_t vendor;                /* vendor << 16 | product */
	uint32_t backoff, events, reports, bads;
	uint8_t state, phase, page;
	uint16_t step;
	uint8_t credit;                 /* the chip takes a command */
	uint8_t open, told;             /* the service has us; it has asked something since */
	uint8_t changed, unkept, refused;/* why it has to start over once the chip is there */
	uint8_t fetch;                  /* the constant answers have to be asked for */
	uint8_t addr_set, own;          /* the chip was given a random address of ours; the next step of doing so, or 0 */
	uint8_t known;
	uint8_t no_wide, narrow;        /* no USB setting for a call in 16 kHz; the chip can't carry one, and headsets don't offer it */
	uint16_t silent, mute[BTV_MUTE]; uint8_t mute_at;       /* the command it fell silent over last; those that are not sent any more */
	uint64_t clean_at;              /* its last reset, when it was told nothing since that a reset would undo (0: it was) */
	uint64_t doubt;                 /* it left a command without an answer and showed no life since: when to ask it (0: no doubt) */
	uint8_t air;                    /* searches that are on at the chip, whoever asked: 1 200c, 2 2042, 4 0401 */
	struct { uint8_t event, addr[6]; } said[4]; uint8_t said_at;    /* questions of a pairing that were answered */
	uint32_t rp;                    /* where the replay is in `set` */
	struct { uint8_t cmd[BTV_CMD]; uint16_t n; uint8_t mine, ended, again; uint64_t until; } fl;   /* sent, not answered */
	struct { uint8_t cmd[BTV_CMD]; uint16_t n; uint64_t at; } q[BTV_QUEUE];
	uint8_t qat, qn;
	struct btv_conn { uint16_t handle; uint8_t type, addr[6]; uint16_t out; uint8_t wide, secret, anew; struct btv_voice voice; struct bac bac; } conn[BTV_CONNS];  /* wide: a call in 16 kHz: 1 coded here, 2 the coder is taken; secret: encrypted, as the chip said it (1, 2); anew: and the service asked for it again */
	struct btv_pend { uint16_t op; uint8_t addr[6], type, real; uint64_t at, until; } pend[BTV_PENDS];
	uint8_t le_create[BTV_CMD];     /* the LE connection asked for, to ask a chip that comes back again */
	uint16_t le_create_n;
	struct btv_store set, told_c;   /* what the service set; what does not change in a chip */
	struct btv_asm ev, up_acl, up_sco, dn_acl, dn_sco;
	uint8_t set_b[12288], told_b[2048], ev_b[BTV_EVT], ua_b[BTV_DATA], us_b[258], da_b[BTV_DATA], ds_b[258];
	/* the maker look: what the service wants on the air, see btv_maker() */
	struct btv_advert { uint8_t on, params[6], len, data[31]; } advert[BTV_ADVERTS], was;
	uint8_t maker, ours;            /* that look; the old advertiser is on, or there are sets, and by us */
	uint8_t shown, busy, busy_st, hold;     /* the one the old advertiser shows; the service's command is being done, see advert_done(); why nothing may be on the air */
	uint64_t turn_at, advert_at;    /* when the next one gets its turn; not before this after the chip refused (0: now) */
	uint64_t no_at;                 /* the next start waits until then: the chip refused the last ones, noes of them in a row */
	uint8_t noes;
	uint8_t piece;                  /* bytes of a coded call in one packet to the chip, see btv_piece() */
	uint16_t call_h;                /* the connection the coder works for */
	uint8_t call_b[3 + MSBC_HOST];
	struct msbc call;
	uint8_t out[BTV_CMD], ret[260]; /* scratch: a kernel's stack is small */
};

void btv_init(struct btv *v, const struct btv_ops *ops, void *ctx);
/* The look of the maker whose own commands Apple's service has uses for: with it the service advertises through them, and they become standard
 * commands here. From the revision (0: not this look) the service knows the kind: 66 is the one of the USB numbers; b8, a7, af get a mouse with
 * Bluetooth LE a report every 7.5 ms where 66 gets 15. The USB side has to show that maker's numbers and names too. Before btv_host_open(), and never changed while it is open */
void btv_maker(struct btv *v, uint8_t revision);
/* Calls in 16 kHz. In the maker look the service hands over raw samples and leaves the coding to the chip, as that maker's chips do it; other chips
 * want them coded. Such a connection (its air mode is "transparent") is coded here, one at a time. The packets to the chip carry `bytes` then: 60, a
 * frame, for a USB setting with 63 bytes a frame; 24 (also without this call) for the one with 9. While btv_wide() the chip wants that setting, whatever
 * the service has chosen at our device. Calls in telephone quality pass as they are */
void btv_piece(struct btv *v, uint8_t bytes);
bool btv_wide(const struct btv *v);
/* which setting of a chip's sound interface (number 1) such a call goes over, from its configuration descriptor, and the bytes for btv_piece().
 * 0: none is of use */
uint8_t btv_voice_setting(const uint8_t *config, uint32_t len, uint8_t *bytes);
/* Can the adapter carry calls in 16 kHz? In the maker look macOS asks for nothing else once a headset offers them, and never falls back (12-31). With an adapter that
 * can't, no headset offers them, see bac.h: then macOS makes an ordinary call in telephone quality, which every adapter carries. None of this outside the maker look.
 * It can if it says so itself, all of: the command Setup Synchronous Connection, and the features transparent synchronous data (19), EV3 packets (31) and
 * eSCO at 2 Mb/s (45: macOS allows 2-EV3 only), and a USB setting that carries it, which only the caller knows: `none`, before btv_chip_ready(), if
 * btv_voice_setting() found none. An adapter that says yes and then refuses such a call is not noticed here */
void btv_no_wide(struct btv *v, bool none);
/* the service took our device, or let it go. After close nothing goes to_host, and nothing from before shows after open */
void btv_host_open(struct btv *v, uint64_t now);
void btv_host_close(struct btv *v, uint64_t now);
void btv_host(struct btv *v, int kind, const uint8_t *bytes, size_t len, uint64_t now);
/* one USB transfer each, empty ones too */
void btv_chip(struct btv *v, int kind, const uint8_t *bytes, size_t len, uint64_t now);
/* there is a chip that speaks standard HCI, its firmware loaded */
void btv_chip_ready(struct btv *v, uint16_t vendor, uint16_t product, uint64_t now);
void btv_chip_lost(struct btv *v, uint64_t now);        /* unplugged, asleep, reset: whatever the reason; twice is fine */
/* ms until it wants to be called again. Ask after every other call too, or call it every 200 ms */
uint32_t btv_tick(struct btv *v, uint64_t now);
/* a chip has told who it is, so there is something to answer the service with: show the adapter from now on */
bool btv_known(const struct btv *v);

#ifdef __cplusplus
}
#endif
#endif
