/* SPDX-License-Identifier: MIT */
/* bridge LISTEN CHIP [VENDOR]: TEST TOOL. btv between two unix sockets that speak H4: a VM's simulated Bluetooth adapter on the
 * one side, a simulated controller on the other. SIGUSR1: the chip is pulled, and is back 3 s later. SIGUSR2: another 5 s of
 * silence from it. Says numbers only, on stderr. */
#include "btv.h"
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static struct btv v;
static int host = -1, chip = -1;
static uint64_t t0, back_at, mute_until;
static uint16_t vendor = 0x8087;
static volatile sig_atomic_t pulled, muted;
static uint64_t now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000; }
static void on(int s) { if (s == SIGUSR1) pulled = 1; else muted = 1; }
static void put(int fd, int kind, const uint8_t *b, size_t n)
{
	uint8_t p[5000]; size_t at = 0;
	if (fd < 0 || n > sizeof p - 1) return;
	p[0] = (uint8_t)kind; memcpy(p + 1, b, n);
	while (at < n + 1) { ssize_t k = send(fd, p + at, n + 1 - at, MSG_NOSIGNAL); if (k <= 0) return; at += (size_t)k; }
}
static void to_host(void *x, int k, const uint8_t *b, size_t n) { (void)x; put(host, k, b, n); }
static void to_chip(void *x, int k, const uint8_t *b, size_t n) { (void)x; put(chip, k, b, n); }
static void again(void *x) { (void)x; back_at = now() + 100; }
static void rnd(void *x, uint8_t *b, size_t n) { (void)x; if (getrandom(b, n, 0) != (ssize_t)n) exit(1); }
static void note(void *x, int code, uint32_t val)
{
	static const char *w[] = { "", "ready after ms", "chip gone, connections ended", "no answer to", "chip error", "nonsense", "unasked answer to", "flood of",
	    "own address with", "setting refused", "another chip", "full", "service told of error", "restart, next in ms" };
	(void)x; fprintf(stderr, "%8.3f %s 0x%x (%u)\n", (double)(now() - t0) / 1000, w[code], val, val);
}
static const struct btv_ops ops = { to_host, to_chip, again, rnd, note };

struct in { uint8_t b[70000]; size_t n; };
/* false: the other side is gone */
static bool take(int fd, struct in *i, bool from_chip)
{
	ssize_t k = read(fd, i->b + i->n, sizeof i->b - i->n);
	if (k <= 0) return false;
	i->n += (size_t)k;
	for (;;) {
		static const size_t heads[] = { 0, 3, 4, 3, 2 };
		size_t kind = i->n ? i->b[0] : 0, head, all;
		if (!i->n) return true;
		if (kind < 1 || kind > 4) { fprintf(stderr, "not H4\n"); return false; }
		head = heads[kind];
		if (i->n < 1 + head) return true;
		all = 1 + head + (kind == 2 ? (size_t)(i->b[3] | i->b[4] << 8) : i->b[head]);
		if (i->n < all) return true;
		if (!from_chip) btv_host(&v, (int)kind, i->b + 1, all - 1, now());
		else if (!back_at && now() >= mute_until) btv_chip(&v, (int)kind, i->b + 1, all - 1, now());
		memmove(i->b, i->b + all, i->n -= all);
	}
}
static int un(const char *path, bool listening)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	int s = socket(AF_UNIX, SOCK_STREAM, 0);
	strncpy(a.sun_path, path, sizeof a.sun_path - 1);
	if (listening ? bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 1) : connect(s, (struct sockaddr *)&a, sizeof a)) { perror(path); exit(1); }
	return s;
}
int main(int argc, char **argv)
{
	static struct in h, c;
	int l = -1;
	if (argc < 3) return 2;
	if (argc > 3) vendor = (uint16_t)strtoul(argv[3], NULL, 16);
	signal(SIGUSR1, on); signal(SIGUSR2, on);
	t0 = now(); chip = un(argv[2], false);
	btv_init(&v, &ops, NULL); btv_chip_ready(&v, vendor, 0x25, now());
	for (;;) {
		uint32_t w = btv_tick(&v, now());
		struct pollfd p[3] = { { chip, POLLIN, 0 }, { host, POLLIN, 0 }, { host < 0 ? l : -1, POLLIN, 0 } };
		if (l < 0 && btv_known(&v)) { l = un(argv[1], true); fprintf(stderr, "listening\n"); continue; }
		if (pulled) { pulled = 0; btv_chip_lost(&v, now()); back_at = now() + 3000; }
		if (muted) { muted = 0; mute_until = now() + 5000; }
		if (back_at && now() >= back_at) { back_at = 0; btv_chip_lost(&v, now()); btv_chip_ready(&v, vendor, 0x25, now()); }
		poll(p, 3, w > 100 ? 100 : (int)w);
		if (p[0].revents && !take(chip, &c, true)) { fprintf(stderr, "the controller is gone\n"); return 1; }
		if (host >= 0 && p[1].revents && !take(host, &h, false)) { btv_host_close(&v, now()); close(host); host = -1; h.n = 0; fprintf(stderr, "%8.3f service side closed\n", (double)(now() - t0) / 1000); }
		if (host < 0 && p[2].revents) { host = accept(l, NULL, NULL); btv_host_open(&v, now()); fprintf(stderr, "%8.3f service side open\n", (double)(now() - t0) / 1000); }
	}
}
