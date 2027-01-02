/* SPDX-License-Identifier: MIT */
/* see msbc.h */
#include "msbc.h"
#include "sbc_encoder.h"
#include "oi_codec_sbc.h"
#include <string.h>

enum { STILL_MS = 60, THIN_MS = 5000, AHEAD = 4, FADE = 4 * MSBC_PCM, SETTLE = 36, BLEND = 32, LAG_MIN = 40, LAG_MAX = 240, MATCH = 64 };

struct coder {
	SBC_ENC_PARAMS enc;
	OI_CODEC_SBC_DECODER_CONTEXT dec;
	uint32_t room[CODEC_DATA_WORDS(1, SBC_CODEC_FAST_FILTER_BUFFERS)];
};
_Static_assert(sizeof(struct coder) <= sizeof(((struct msbc *)0)->coder), "coder[] in msbc.h is too small");
_Static_assert(MSBC_PAST >= LAG_MAX + MATCH, "too little past to look for a match in");

static const uint8_t kSeq[4] = { 0x08, 0x38, 0xc8, 0xf8 };      /* two bits, each of them twice */

static struct coder *coder(struct msbc *m) { return (struct coder *)(void *)m->coder; }

void msbc_start(struct msbc *m, uint32_t piece, uint64_t now, msbc_put put, void *ctx)
{
	memset(m, 0, sizeof *m);
	m->put = put;
	m->ctx = ctx;
	m->piece = piece && piece <= MSBC_AIR ? piece : MSBC_AIR;
	m->thin_down.at = m->thin_up.at = now;
	SBC_ENC_PARAMS *e = &coder(m)->enc;
	e->s16SamplingFreq = SBC_sf16000;
	e->s16ChannelMode = SBC_MONO;
	e->s16NumOfSubBands = 8;
	e->s16NumOfBlocks = 15;
	e->s16AllocationMethod = SBC_LOUDNESS;
	e->u16BitRate = 64;
	e->Format = SBC_FORMAT_MSBC;
	SBC_Encoder_Init(e);
	e->s16BitPool = 26;                             /* fixed for mSBC; Init works one out from the bit rate */
	OI_CODEC_SBC_DecoderReset(&coder(m)->dec, coder(m)->room, sizeof coder(m)->room, 1, 1, FALSE);
	OI_CODEC_SBC_DecoderConfigureMSbc(&coder(m)->dec);
}

static int16_t blend(int32_t from, int32_t to, int32_t i, int32_t n) { return (int16_t)((from * (n - i) + to * i) / n); }

/* The two clocks are not the same: when one side is AHEAD frames before the other, one of its frames is blended into the next. False: nothing
 * comes out this time. Without it the adapter's queue, or ours to macOS, fills up over a long call, and the delay with it */
static bool thin(struct msbc *m, struct msbc_thin *t, bool much, uint64_t now)
{
	if (t->due) {
		for (int i = 0; i < MSBC_PCM; i++)
			m->pcm[i] = blend(t->was[i], m->pcm[i], i, MSBC_PCM);
		t->due = 0;
		return true;
	}
	if (!much || now - t->at < THIN_MS)
		return true;
	memcpy(t->was, m->pcm, sizeof t->was);
	t->due = 1;
	t->at = now;
	m->n_thin++;
	return false;
}

/* counts only while both directions run */
static bool both(struct msbc *m, uint64_t now)
{
	if (m->up_at && m->down_at && now - m->up_at <= STILL_MS && now - m->down_at <= STILL_MS)
		return true;
	m->ahead = 0;
	return false;
}

/* ---- to the air ---- */
void msbc_down(struct msbc *m, const uint8_t *raw, uint32_t len, uint64_t now)
{
	while (len) {
		uint32_t n = MSBC_RAW - m->down_n < len ? MSBC_RAW - m->down_n : len;
		memcpy(m->down + m->down_n, raw, n);
		m->down_n += n; raw += n; len -= n;
		if (m->down_n < MSBC_RAW)
			return;
		m->down_n = 0;
		for (int i = 0; i < MSBC_PCM; i++)
			m->pcm[i] = (int16_t)(m->down[2 * i] | m->down[2 * i + 1] << 8);
		m->down_at = now ? now : 1;
		if (both(m, now))
			m->ahead++;
		if (!thin(m, &m->thin_down, m->ahead >= AHEAD, now)) {
			m->ahead--;
			continue;
		}
		uint8_t *f = m->coded + m->coded_n;     /* less than one piece is left over from before */
		memset(f, 0, MSBC_AIR);                 /* the encoder leaves bytes 1 and 2 as they are */
		f[0] = 0x01;
		f[1] = kSeq[m->seq++ & 3];
		SBC_Encode(&coder(m)->enc, m->pcm, f + 2);
		m->coded_n += MSBC_AIR;
		m->n_down++;
		uint32_t at = 0;
		for (; m->coded_n - at >= m->piece; at += m->piece)
			m->put(m->ctx, false, m->coded + at, m->piece);
		memmove(m->coded, m->coded + at, m->coded_n -= at);
	}
}

/* ---- from the air ---- */
static void give(struct msbc *m, uint64_t now)
{
	memmove(m->past, m->past + MSBC_PCM, sizeof m->past - sizeof m->pcm);
	memcpy(m->past + MSBC_PAST - MSBC_PCM, m->pcm, sizeof m->pcm);
	m->n_up++;
	m->up_at = now ? now : 1;
	if (both(m, now))
		m->ahead--;
	if (!thin(m, &m->thin_up, m->ahead <= -AHEAD, now)) {
		m->ahead++;
		return;
	}
	for (int i = 0; i < MSBC_PCM; i++) {
		m->up[m->up_n++] = (uint8_t)m->pcm[i];
		m->up[m->up_n++] = (uint8_t)((uint16_t)m->pcm[i] >> 8);
		if (m->up_n == MSBC_HOST) {
			m->put(m->ctx, true, m->up, MSBC_HOST);
			m->up_n = 0;
		}
	}
}

/* how far back the sound was most like its end: a period of the voice, or a few */
static uint32_t period(const int16_t *past)
{
	const int16_t *end = past + MSBC_PAST - MATCH;
	int64_t best = 0;
	uint32_t at = LAG_MAX;
	for (uint32_t lag = LAG_MIN; lag <= LAG_MAX; lag++) {
		int64_t c = 0, e = 1;
		for (int i = 0; i < MATCH; i++) {
			int32_t a = end[i] >> 4, b = end[i - (int32_t)lag] >> 4;
			c += a * b;
			e += b * b;
		}
		if (c > 0 && c * c / e > best) {
			best = c * c / e;
			at = lag;
		}
	}
	return at;
}
/* sample i of what is put into hole number n: that piece again and again, down to nothing in FADE samples */
static int32_t filling(const struct msbc *m, uint32_t n, uint32_t i)
{
	uint32_t t = (n - 1) * MSBC_PCM + i;
	return t >= FADE ? 0 : m->hole[t % m->lag] * (int32_t)(FADE - t) / FADE;
}
static void fill(struct msbc *m, uint64_t now)
{
	if (!m->lost) {
		m->lag = period(m->past);
		memcpy(m->hole, m->past + MSBC_PAST - m->lag, m->lag * sizeof m->hole[0]);
	}
	m->lost += m->lost < 1000;
	for (uint32_t i = 0; i < MSBC_PCM; i++)
		m->pcm[i] = (int16_t)filling(m, m->lost, i);
	m->n_filled++;
	m->next++;
	give(m, now);
}

/* 60 bytes with a head in front: to be played, or to be replaced */
static void frame(struct msbc *m, const uint8_t *f, bool marked, uint64_t now)
{
	uint8_t s = (uint8_t)((f[1] >> 4 & 1) | (f[1] >> 6 & 2));
	uint8_t gap = (uint8_t)(s - m->next) & 3;
	/* An adapter may mark everything, and a headset may count wrongly: neither is believed for long */
	m->marks = marked ? m->marks + (m->marks < 255) : 0;
	if (marked && m->marks <= 8) {
		fill(m, now);
		return;
	}
	if (!m->heard)
		gap = 0;
	if (gap) {
		m->n_odd++;
		m->odd += m->odd < 255;
	} else
		m->odd = 0;
	if (gap && m->odd <= 2) {
		if (gap == 3)
			return;                         /* the one before again, or one filled in too many */
		for (; gap; gap--)
			fill(m, now);
	}
	const OI_BYTE *p = f + 2;
	uint32_t n = MSBC_AIR - 2, out = sizeof m->pcm;
	if (OI_CODEC_SBC_DecodeFrame(&coder(m)->dec, &p, &n, m->pcm, &out) != OI_OK || out != sizeof m->pcm) {
		fill(m, now);
		return;
	}
	m->heard = 1;
	m->next = (uint8_t)(s + 1);
	if (m->lost) {                                  /* the decoder has to find in again: its first samples are not right */
		for (uint32_t i = 0; i < SETTLE + BLEND; i++) {
			int32_t old = filling(m, m->lost + 1, i);
			m->pcm[i] = i < SETTLE ? (int16_t)old : blend(old, m->pcm[i], (int32_t)i - SETTLE, BLEND);
		}
		m->lost = 0;
	}
	give(m, now);
}

static bool head(const uint8_t *b)
{
	return b[0] == 0x01 && (b[1] == kSeq[0] || b[1] == kSeq[1] || b[1] == kSeq[2] || b[1] == kSeq[3]) && b[2] == 0xad;
}
static void eat(struct msbc *m, uint32_t n)
{
	memmove(m->in, m->in + n, m->in_n - n);
	memmove(m->marked, m->marked + n, m->in_n - n);
	m->in_n -= n;
}
void msbc_up(struct msbc *m, const uint8_t *air, uint32_t len, uint8_t mark, uint64_t now)
{
	while (len) {
		m->in[m->in_n] = *air++;
		m->marked[m->in_n++] = mark != 0;
		len--;
		if (m->in_n < MSBC_AIR)
			continue;
		if (head(m->in)) {
			bool marked = false;
			for (int i = 0; i < MSBC_AIR; i++)
				marked |= m->marked[i];
			frame(m, m->in, marked, now);
			eat(m, MSBC_AIR);
			continue;
		}
		if (m->in_n < sizeof m->in)             /* a head may begin with its last bytes */
			continue;
		uint32_t at = 1;
		while (at < MSBC_AIR && !head(m->in + at))
			at++;
		if (at == MSBC_AIR)
			fill(m, now);                   /* else its number tells how much is missing */
		eat(m, at);
	}
}
