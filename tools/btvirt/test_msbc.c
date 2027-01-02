/* SPDX-License-Identifier: MIT */
/* test_msbc.c: calls in 16 kHz without a kernel, an adapter or a headset. What goes in as sound has to come out as sound, and nothing that arrives may
 * become noise. Numbers are printed, limits are checked. */
#include "msbc.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { printf("test_msbc.c:%d: %s\n", __LINE__, #x); exit(1); } } while (0)
enum { RATE = 16000, FRAMES = 800, N = FRAMES * MSBC_PCM };     /* 6 s */
static int16_t in[N], out[2 * N];
static uint8_t air[2 * FRAMES * MSBC_AIR];
static uint32_t nair, nout, piece, wrong_size;
static struct msbc a, b;

static void put(void *ctx, bool up, const uint8_t *p, uint32_t n)
{
	(void)ctx;
	if (n != (up ? MSBC_HOST : piece))
		wrong_size++;
	if (up) {
		CHECK(nout + n / 2 <= 2 * N);
		for (uint32_t i = 0; i < n / 2; i++)
			out[nout++] = (int16_t)(p[2 * i] | p[2 * i + 1] << 8);
	} else {
		CHECK(nair + n <= sizeof air);
		memcpy(air + nair, p, n);
		nair += n;
	}
}
static uint32_t rnd(void) { static uint32_t s = 12345; s ^= s << 13; s ^= s >> 17; return s ^= s << 5; }

/* a voice: pulses of a pitch that moves, through three resonances, in syllables; with a little breath */
static void voice(int16_t *p)
{
	static const double F[3][3] = { { 700, 1200, 2600 }, { 300, 2300, 3000 }, { 450, 900, 5200 } };
	double y[3][2] = { { 0 } }, ph = 0;
	for (int i = 0; i < N; i++) {
		double t = (double)i / RATE, x, s = 0, loud = fabs(sin(M_PI * 2.2 * t));
		ph += (120 + 35 * sin(2 * M_PI * 0.7 * t)) / RATE;
		x = ph >= 1 ? (ph -= 1, 1.0) : 0;
		x += 0.01 * ((int)(rnd() % 2001) - 1000) / 1000;
		for (int k = 0; k < 3; k++) {
			double f = F[(int)(t * 2.2) % 3][k], r = exp(-M_PI * 90 / RATE), z = x + 2 * r * cos(2 * M_PI * f / RATE) * y[k][0] - r * r * y[k][1];
			y[k][1] = y[k][0]; y[k][0] = z; s += z / (k + 1);
		}
		p[i] = (int16_t)fmax(-30000, fmin(30000, 3500 * loud * s));
	}
}
static void tone(int16_t *p, double hz, double level) { for (int i = 0; i < N; i++) p[i] = (int16_t)lrint(level * sin(2 * M_PI * hz * i / RATE)); }

static void code(uint32_t with)
{
	nair = 0;
	piece = with;
	msbc_start(&a, with, 0, put, NULL);
	for (uint32_t at = 0; at < sizeof in; ) {
		uint32_t n = 1 + rnd() % 200;
		n = n < sizeof in - at ? n : (uint32_t)sizeof in - at;
		msbc_down(&a, (uint8_t *)in + at, n, at / 32);
		at += n;
	}
	CHECK(nair + with > FRAMES * MSBC_AIR && nair <= FRAMES * MSBC_AIR && a.n_down == FRAMES && !a.n_thin);
}
static void hear(const uint8_t *p, uint32_t len)
{
	nout = 0;
	msbc_start(&b, 60, 0, put, NULL);
	for (uint32_t at = 0; at < len; ) {
		uint32_t n = 1 + rnd() % 70;
		n = n < len - at ? n : len - at;
		msbc_up(&b, p + at, n, 0, at / 8);
		at += n;
	}
}
static double db(int delay, uint32_t from, uint32_t to)
{
	double s = 1, e = 1;
	for (uint32_t i = from; i < to && i + (uint32_t)delay < nout; i++) {
		double x = in[i], d = x - out[i + (uint32_t)delay];
		s += x * x; e += d * d;
	}
	return 10 * log10(s / e);
}
static double level(const int16_t *p, uint32_t n) { double s = 0; for (uint32_t i = 0; i < n; i++) s += (double)p[i] * p[i]; return sqrt(s / n); }
static int step(const int16_t *p, uint32_t n) { int m = 0; for (uint32_t i = 1; i < n; i++) m = abs(p[i] - p[i - 1]) > m ? abs(p[i] - p[i - 1]) : m; return m; }

enum { DELAY = 73 };
static void quality(const char *what, double least)
{
	static const uint32_t pieces[] = { 60, 24, 48 };
	for (int k = 0; k < 3; k++) {
		code(pieces[k]);
		hear(air, nair);
		double best = -99; int at = 0;
		for (int d = 0; d < 200; d++) { double r = db(d, 3200, N - 400); if (r > best) best = r, at = d; }
		if (!k)
			printf("msbc %-12s signal to noise %.1f dB, delay %d samples, level %.3f\n", what, best, at, level(out + 3200, N - 6400) / level(in + 3200, N - 6400));
		CHECK(best >= least && fabs(level(out + 3200, N - 6400) / level(in + 3200, N - 6400) - 1) < 0.02);
		CHECK(db(DELAY, 3200, N - 400) >= least);
		CHECK(!b.n_filled && !b.n_odd && b.n_up == nair / 60);
	}
}

static void bits(void)
{
	static const uint8_t seq[4] = { 0x08, 0x38, 0xc8, 0xf8 };
	/* the frame for silence, as it is quoted wherever mSBC is captured */
	static const uint8_t silence[57] = { 0xad, 0, 0, 0xc5, 0, 0, 0, 0, 0x77, 0x6d, 0xb6, 0xdd, 0xdb, 0x6d, 0xb7, 0x76, 0xdb, 0x6d, 0xdd, 0xb6, 0xdb, 0x77, 0x6d,
		0xb6, 0xdd, 0xdb, 0x6d, 0xb7, 0x76, 0xdb, 0x6d, 0xdd, 0xb6, 0xdb, 0x77, 0x6d, 0xb6, 0xdd, 0xdb, 0x6d, 0xb7, 0x76, 0xdb, 0x6d, 0xdd, 0xb6, 0xdb, 0x77,
		0x6d, 0xb6, 0xdd, 0xdb, 0x6d, 0xb7, 0x76, 0xdb, 0x6c };
	memset(in, 0, sizeof in);
	code(60);
	for (int f = 0; f < FRAMES; f++) {
		uint8_t *p = air + f * 60;
		CHECK(p[0] == 1 && p[1] == seq[f & 3] && !p[59] && !memcmp(p + 2, silence, 57));
	}
	hear(air, nair);
	CHECK(level(out, nout) < 2);
	voice(in);
	for (int with = 24; with <= 60; with += 12) {   /* where a frame begins in the packets changes with some of the sizes */
		code((uint32_t)with);
		for (uint32_t f = 0; f < nair / 60; f++) {
			uint8_t *p = air + f * 60;
			CHECK(p[0] == 1 && p[1] == seq[f & 3] && p[2] == 0xad && !p[3] && !p[4] && !p[59]);
		}
	}
}

/* what is broken on the way: the sound has to stay near what it was, never louder, and be right again afterwards */
static uint8_t bad[2 * sizeof air];
static uint32_t nbad;
static void add(const uint8_t *p, uint32_t n) { memcpy(bad + nbad, p, n); nbad += n; }
static void heals(const char *what, uint32_t frame, uint32_t frames, uint32_t missing)
{
	static int16_t clean[2 * N];
	hear(air, nair);
	memcpy(clean, out, sizeof clean);
	uint32_t cn = nout;
	hear(bad, nbad);
	double most = 0;
	for (uint32_t i = 0; i < cn; i++) most = fmax(most, abs(clean[i]));
	for (uint32_t i = 0; i < nout; i++) CHECK(abs(out[i]) <= most * 1.05 + 50);
	double r = db(DELAY - (int)(missing * 120), (frame + frames + 2) * 120 + 200, N - 1200);
	printf("msbc %-34s after it %.1f dB, %u filled in, largest step %d (whole: %d), %d samples more\n", what, r, b.n_filled, step(out, nout), step(clean, cn), (int)nout - (int)cn);
	CHECK(r > 14 && step(out, nout) < 1.5 * step(clean, cn) && abs((int)nout - (int)cn) <= 240);
}
static void damage(void)
{
	voice(in);
	code(60);
	const uint8_t *f = air + 300 * 60;
	uint32_t rest = nair - 301 * 60;
#define CASE(what, frames, missing, ...) nbad = 0; add(air, 300 * 60); __VA_ARGS__; heals(what, 300, frames, missing)
	uint8_t t[600];
	CASE("one frame gone", 1, 0, add(f + 60, rest)); CHECK(b.n_filled == 1);
	CASE("two frames gone", 2, 0, add(f + 120, rest - 60)); CHECK(b.n_filled == 2);
	CASE("one frame zeros", 1, 0, memset(t, 0, 60); add(t, 60); add(f + 60, rest)); CHECK(b.n_filled == 1);
	CASE("ten frames zeros", 10, 0, memset(t, 0, 600); add(t, 600); add(f + 600, rest - 540)); CHECK(b.n_filled == 10);
	CASE("ten frames noise", 10, 0, for (int i = 0; i < 600; i++) t[i] = (uint8_t)rnd(); add(t, 600); add(f + 600, rest - 540));
	CASE("a frame twice", 1, 0, add(f, 60); add(f, 60); add(f + 60, rest)); CHECK(b.n_filled == 0);
	CASE("a frame cut short, 24 bytes gone", 1, 0, add(f, 36); add(f + 60, rest)); CHECK(b.n_filled >= 1);
	CASE("24 bytes too many", 1, 0, add(f, 60); add(f, 24); add(f + 60, rest));
	CASE("checksum wrong", 1, 0, memcpy(t, f, 60); t[5] ^= 0x40; add(t, 60); add(f + 60, rest)); CHECK(b.n_filled == 1);
	CASE("scale factors wrong", 1, 0, memcpy(t, f, 60); t[7] ^= 0xf0; add(t, 60); add(f + 60, rest)); CHECK(b.n_filled == 1);
	CASE("other start", 1, 0, add(f + 31, 29); add(f + 60, rest));
#undef CASE
	/* where the sound comes back, there is no click: a tone, in the frame after the hole */
	double worst = 0;
	tone(in, 440, 12000);
	code(60);
	for (uint32_t at = 300; at < 340; at++) {
		nbad = 0; add(air, at * 60); add(air + (at + 1) * 60, nair - (at + 1) * 60);
		hear(bad, nbad);
		for (uint32_t i = (at + 1) * 120; i < (at + 2) * 120; i++) worst = fmax(worst, abs(out[i] - in[i - DELAY]));
	}
	printf("msbc a tone after a hole: at most %.0f of 12000 off\n", worst);
	CHECK(worst < 7000);
	voice(in);
	code(60);
	/* every tenth frame gone: words can still be understood */
	nbad = 0;
	for (int i = 0; i < FRAMES; i++) if (i % 10 != 5) add(air + i * 60, 60);
	hear(bad, nbad);
	printf("msbc every tenth frame gone: %.1f dB, %u filled in\n", db(DELAY, 3200, N - 1200), b.n_filled);
	CHECK(b.n_filled == FRAMES / 10 && db(DELAY, 3200, N - 1200) > 8);
	/* a hole fades to silence and stays there */
	nbad = 0; add(air, 330 * 60); memset(bad + nbad, 0, 100 * 60); nbad += 100 * 60;
	hear(bad, nbad);
	CHECK(level(out + 325 * 120, 120) > 100 && level(out + 336 * 120, 90 * 120) == 0);
	/* the adapter says that bytes are wrong: they are not played; it says so of everything: they are */
	for (int all = 0; all < 2; all++) {
		nout = 0;
		msbc_start(&b, 60, 0, put, NULL);
		for (int i = 0; i < FRAMES; i++) msbc_up(&b, air + i * 60, 60, all || i == 300 ? 1 : 0, (uint64_t)i * 15 / 2);
		CHECK(all ? b.n_filled == 8 : b.n_filled == 1);
		CHECK(db(DELAY, 3200, N - 1200) > 14);
	}
	/* a headset that always sends the same number, or one that counts backwards, is heard all the same */
	for (int how = 0; how < 2; how++) {
		static const uint8_t seq[4] = { 0x08, 0x38, 0xc8, 0xf8 };
		memcpy(bad, air, nbad = nair);
		for (int i = 0; i < FRAMES; i++) bad[i * 60 + 1] = how ? seq[3 - (i & 3)] : 0x08;
		hear(bad, nbad);
		if (!how) CHECK(b.n_filled <= 4 && b.n_up >= FRAMES - 4 && level(out + 3200, N - 6400) > 0.95 * level(in + 3200, N - 6400));
		else CHECK(level(out + 3200, nout - 6400) > 0.7 * level(in + 3200, N - 6400));
	}
	/* a head that is no head, inside a frame */
	nbad = 0; add(air, 300 * 60); memcpy(t, f, 60); t[20] = 1; t[21] = 0x38; t[22] = 0xad; add(t, 60); add(f + 60, rest);
	hear(bad, nbad);
	CHECK(!b.n_filled);
}

/* anything at all may arrive: nothing breaks, as much comes out as went in, and a right stream after it is heard */
static void rubbish(int rounds)
{
	voice(in);
	code(60);
	for (int r = 0; r < rounds; r++) {
		nout = 0;
		msbc_start(&b, 60, 0, put, NULL);
		uint32_t fed = 0, now = 0;
		for (int i = 0; i < 40; i++) {
			uint8_t t[255];
			uint32_t n = rnd() % 256;
			for (uint32_t k = 0; k < n; k++) t[k] = (uint8_t)rnd();
			if (n > 62 && r & 1) { uint32_t f = rnd() % FRAMES; memcpy(t, air + f * 60, 60); if (r & 2) t[2 + rnd() % 58] ^= (uint8_t)(1u << rnd() % 8); }
			msbc_up(&b, t, n, rnd() % 8 == 0, now += n / 8);
			fed += n;
		}
		CHECK(b.n_up <= 3 * (fed / 60 + 1) && b.in_n < 62 && b.up_n < 96);
		uint32_t before = nout, was = b.n_filled;
		for (int i = 200; i < 400; i++) msbc_up(&b, air + i * 60, 60, 0, now += 8);
		CHECK(b.n_filled - was <= 14 && nout - before > 185 * 120);
	}
}

/* the adapter's clock and macOS's are not the same: 200 in a million, ten times what is allowed, for half an hour */
static void clocks(void)
{
	static uint8_t four[240];
	voice(in);
	code(60);
	memcpy(four, air, 240);                 /* air is written over below */
	for (int way = 0; way < 2; way++) {
		uint8_t raw[240] = { 0 };
		uint32_t down = 0, up = 0;
		double td = 0, tu = 3, end = 1800e3;
		msbc_start(&a, 60, 0, put, NULL);
		int least = 0, most = 0;
		uint64_t now = 0;
		while (td < end || tu < end) {
			nair = nout = 0;
			uint64_t at = (uint64_t)(td < tu ? td : tu) + rnd() % 8;        /* up to 8 ms late */
			now = at > now ? at : now;
			if (td <= tu) { msbc_down(&a, raw, 240, now); td += way ? 7.5 : 7.5015; down++; }
			else { msbc_up(&a, four + (up & 3) * 60, 60, 0, now); tu += way ? 7.5015 : 7.5; up++; }
			least = a.ahead < least ? a.ahead : least; most = a.ahead > most ? a.ahead : most;
		}
		int off = (int)up - (int)down;
		printf("msbc clocks 200 ppm apart, 30 min: %+d frames, %u taken out, never more than %d to %d apart\n", off, a.n_thin, least, most);
		CHECK((int)a.n_thin >= abs(off) - 5 && (int)a.n_thin <= abs(off) && least >= -4 && most <= 4);
		CHECK(way ? a.n_down < down : a.n_up < up + 1);
	}
	/* only one direction, or none for a while: nothing is taken out */
	uint8_t raw[240] = { 0 };
	msbc_start(&a, 60, 0, put, NULL);
	for (int i = 0; i < 20000; i++) { nair = 0; msbc_down(&a, raw, 240, (uint64_t)i * 15 / 2); }
	CHECK(!a.n_thin && a.n_down == 20000);
	/* one frame less, and no step in the sound where it was */
	tone(in, 440, 10000);
	nair = 0; piece = 60;
	msbc_start(&a, 60, 0, put, NULL);
	for (int i = 0; i < 780; i++) { if (i == 750) a.up_at = 1, a.ahead = 9; if (i >= 750) a.up_at = (uint64_t)i * 15 / 2; msbc_down(&a, (uint8_t *)(in + i * 120), 240, (uint64_t)i * 15 / 2); }
	hear(air, nair);
	CHECK(a.n_thin == 1 && a.n_down == 779 && step(out + 3200, nout - 3200) < 3600);
}

int main(int argc, char **argv)
{
	int rounds = argc > 1 ? atoi(argv[1]) : 300;
	bits();
	tone(in, 440, 10000); quality("440 Hz", 55);
	tone(in, 1000, 30000); quality("1000 Hz loud", 50);
	tone(in, 3000, 10000); quality("3000 Hz", 55);
	tone(in, 6500, 3000); quality("6500 Hz", 45);           /* telephone quality ends at 3400 */
	voice(in); quality("voice", 15);
	damage();
	rubbish(rounds);
	clocks();
	CHECK(!wrong_size);
	printf("msbc: all right\n");
	return 0;
}
