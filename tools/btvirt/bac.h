/* SPDX-License-Identifier: MIT */
/*
 * bac.h: a headset's offer of wide-band speech, for an adapter that can't carry it. In the maker look macOS believes the headset and sets up a 16 kHz
 * call, which such an adapter refuses, and macOS never falls back. So here the headset offers telephone quality only.
 *
 * The offer is a line of text, "AT+BAC=1,2" (Hands-Free Profile 1.8, 4.34.1: 1 CVSD, 2 mSBC, 3 LC3-SWB), in an RFCOMM frame in an L2CAP channel in the packets
 * of a connection; encryption is the chip's work, here they are plain. Every codec but the first becomes a second "1". So no length changes, no
 * credit and no checksum (RFCOMM's covers a data frame's address and control bytes only), and it does not matter where the text is cut in pieces.
 *
 * Only what is surely that line is touched: in a channel both sides opened for RFCOMM, in a whole data frame, on a line that began with
 * "AT+BRSF=", as every hands-free connection does. All else passes as it is, also what isn't understood. One `struct bac` for each connection, zeroed when
 * it begins; every packet of it has to come by, both ways. Written from the Core specification (Vol 3 Part A), RFCOMM 1.2 and HFP 1.8.
 */
#ifndef ANX_BAC_H
#define ANX_BAC_H
#include <stdbool.h>
#include <stdint.h>

struct bac_way {
	uint16_t len, cid, at;          /* the L2CAP packet, and how much of it was seen, its 4 bytes of head included */
	uint16_t sig;                   /* the same within one signalling command */
	uint8_t head[12];
	uint8_t data, live;             /* where a frame's text begins (0: not one); in the middle of a packet */
};
struct bac_ch { uint16_t end[2]; uint8_t use; };        /* an RFCOMM channel: its numbers at the Mac and at the other side, 0: not known yet */
struct bac {
	struct bac_ch ch[2];
	struct bac_way way[2];          /* to the other side, and up from it */
	uint8_t line[64];               /* how far the text of each RFCOMM line is, see bac_text() */
};
enum { BAC_FREE, BAC_ASKED, BAC_OPEN };
enum { BAC_SKIP = 32, BAC_NUMBER, BAC_REST, BAC_HFP = 0x80 };

static inline uint16_t bac16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* one character of a line: below BAC_SKIP the number of characters of a command that fit so far, + 16 once it can only be AT+BRSF= */
static inline bool bac_text(uint8_t *line, uint8_t *p)
{
	static const char offer[] = "AT+BAC=", first[] = "AT+BRSF=";
	uint8_t hfp = *line & BAC_HFP, s = *line & 0x7f, c = *p;
	bool changed = false;
	if (c == '\r' || c == '\n')
		s = 0;
	else if (c == ' ')
		;                                               /* means nothing in a command, V.250 */
	else if (s == BAC_NUMBER || s == BAC_REST) {
		if (c == ',')
			s = BAC_NUMBER;
		else if (c < '0' || c > '9')
			s = BAC_SKIP;
		else if (s == BAC_NUMBER && c != '0') {
			if (c != '1' && hfp)
				*p = '1', changed = true;
			s = BAC_REST;
		}
	} else if (s < BAC_SKIP) {
		const char *want = s < 16 ? offer : first;
		uint8_t i = s & 15;
		if (c >= 'a' && c <= 'z')
			c -= 32;
		if (c == want[i])
			s++;
		else if (s == 4 && c == first[4])
			s = 16 + 5;
		else
			s = BAC_SKIP;
		if (s == 7)
			s = BAC_NUMBER;
		if (s == 16 + 8)
			s = BAC_SKIP, hfp = BAC_HFP;
	}
	*line = hfp | s;
	return changed;
}

/* one signalling command, its first 12 bytes in h. end[up] is the sender's side */
static inline void bac_signal(struct bac *b, bool up, const uint8_t *h, uint32_t n)
{
	uint16_t x = bac16(h + 4), y = bac16(h + 6);
	if (h[0] == 2 && n >= 4) {                              /* a channel is asked for: x what for, y the asking side's number */
		int free = -1;
		for (int i = 0; i < 2; i++) {
			if (b->ch[i].use && b->ch[i].end[up] == y)
				b->ch[i].use = BAC_FREE;        /* the number is used anew */
			if (!b->ch[i].use)
				free = i;
		}
		if (x != 3)
			return;
		if (free < 0)
			free = 0;
		b->ch[free].use = BAC_ASKED;
		b->ch[free].end[up] = y;
		b->ch[free].end[!up] = 0;
	} else if (h[0] == 3 && n >= 8) {                       /* the answer: x the answering side's number, y the asking side's, then the result: 0 yes, 1 wait */
		uint16_t result = bac16(h + 8);
		for (int i = 0; i < 2; i++) {
			if (b->ch[i].use == BAC_ASKED && b->ch[i].end[!up] == y) {
				if (result == 0) {
					b->ch[i].end[up] = x;
					b->ch[i].use = BAC_OPEN;
					for (int k = 0; k < 64; k++)
						b->line[k] = 0;
				} else if (result != 1)
					b->ch[i].use = BAC_FREE;
			} else if (b->ch[i].use == BAC_OPEN && !result && b->ch[i].end[up] == x)
				b->ch[i].use = BAC_FREE;        /* the number is another channel's now */
		}
	} else if (h[0] == 6 && n >= 4)                         /* the end of one: x the other side's number, y the sender's */
		for (int i = 0; i < 2; i++)
			if (b->ch[i].use == BAC_OPEN && b->ch[i].end[!up] == x && b->ch[i].end[up] == y)
				b->ch[i].use = BAC_FREE;
}

/* the head of an RFCOMM frame is there as far as byte i: where does its text begin? */
static inline void bac_frame(struct bac *b, struct bac_way *w, uint32_t i)
{
	const uint8_t *h = w->head;
	if (i == 1 && (h[1] & 0xef) != 0xef && h[0] & 1)
		b->line[h[0] >> 2] = 0;                         /* not data: this line begins or ends */
	if (i != (h[2] & 1 ? 2 : 3) || (h[1] & 0xef) != 0xef || !(h[0] & 1) || !(h[0] >> 2))
		return;
	uint32_t n = h[2] & 1 ? h[2] >> 1 : h[2] >> 1 | h[3] << 7;
	if (w->len == i + 1 + n + 1)
		w->data = (uint8_t)(i + 1);
	else if (w->len == i + 1 + 1 + n + 1 && h[1] == 0xff)
		w->data = (uint8_t)(i + 2);                     /* one byte of credit before the text */
}

/* one whole ACL packet of a BR/EDR connection, its 4 bytes of head included. How many codecs were taken out of an offer */
static inline uint32_t bac_acl(struct bac *b, bool up, uint8_t *p, uint32_t n)
{
	struct bac_way *w = &b->way[up];
	uint32_t taken = 0;
	if (n < 4 || p[1] >> 6)                                 /* a broadcast is no part of it */
		return 0;
	if ((p[1] >> 4 & 3) != 1) {
		w->at = w->sig = w->data = 0;
		w->live = 1;
	}
	for (uint32_t k = 4; k < n && w->live; k++) {
		if (w->at < 4) {
			w->head[w->at++] = p[k];
			if (w->at == 4) {
				w->len = bac16(w->head);
				w->cid = bac16(w->head + 2);
				w->live = w->len && w->len < 0xfff0;
				if (w->live && w->cid != 1) {
					w->live = 0;            /* only these are looked at */
					for (int i = 0; i < 2; i++)
						w->live |= up && b->ch[i].use == BAC_OPEN && b->ch[i].end[0] == w->cid;
				}
			}
			continue;
		}
		uint32_t i = w->at++ - 4u;
		if (w->cid == 1) {
			if (w->sig < sizeof w->head)
				w->head[w->sig] = p[k];
			w->sig++;
			if (w->sig >= 4 && w->sig == 4u + bac16(w->head + 2)) {
				bac_signal(b, up, w->head, w->sig - 4u);
				w->sig = 0;
			}
		} else if (i < 4 && !w->data) {
			w->head[i] = p[k];
			bac_frame(b, w, i);
		} else if (!w->data)
			w->live = 0;
		else if (i >= w->data && i + 1 < w->len)
			taken += bac_text(&b->line[w->head[0] >> 2], p + k);
		if (w->at == w->len + 4u)
			w->live = 0;
	}
	return taken;
}
#endif
