/* SPDX-License-Identifier: BSD-2-Clause */
/* test_up.c: btv_up.c with a made-up btfw (every combination of what a chip does), or with the real one against AnathemaBTFirmware/test/model.c
 * (-DMODEL; argument: a folder with firmware files). The caller here does what the USB side has to do. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "btv_up.h"

static unsigned long checks;
static const char *test = "";
#define CHECK(x) do { checks++; if (!(x)) { fprintf(stderr, "%s:%d: %s: %s\n", __FILE__, __LINE__, test, #x); abort(); } } while (0)
static struct btfw b;
static struct btv_past past;
static int resets, leaves, calls;

#ifndef MODEL
static struct { enum btfw_state st, after; int load, settle, takes, loads, settles; bool files, first, stays, nameless; } chip;
void btfw_init(struct btfw *x, const struct btfw_ops *ops, void *ctx, enum btfw_maker maker, uint16_t product)
{ (void)product; memset(x, 0, sizeof *x); x->ops = ops; x->ctx = ctx; x->maker = maker; }
enum btfw_state btfw_identify(struct btfw *x) { CHECK(x->release == 0x1234); if (x->maker == BTFW_ANY && chip.st != BTFW_RUNNING) x->maker = BTFW_REALTEK; x->stays = chip.stays; x->reset_first = chip.first; x->nfiles = chip.st == BTFW_NEEDS && !chip.nameless ? 2 : 0; strcpy(x->files[0], "a"); strcpy(x->files[1], "b"); return chip.st; }
int btfw_load(struct btfw *x) { (void)x; CHECK(chip.st == BTFW_NEEDS && chip.files); chip.loads++; if (!chip.load && chip.loads >= chip.takes) chip.st = chip.after; return chip.load; }
bool btfw_files_there(struct btfw *x) { const uint8_t *d; size_t l; for (unsigned i = 0; i < x->nfiles; i++) if (!x->ops->file(x->ctx, x->files[i], &d, &l)) return false; return true; }
int btfw_settle(struct btfw *x) { (void)x; chip.settles++; return chip.settle; }
static bool file(void *c, const char *n, const uint8_t **d, size_t *len) { (void)c; *d = (const uint8_t *)n; *len = 1; return chip.files || *n == 'a'; }
static const struct btfw_ops ops = { .file = file };
static enum btv_up go(enum btfw_maker m)
{
	enum btv_up r;
	for (calls = resets = leaves = 0;;) {
		r = btv_bring_up(&b, &past, &ops, NULL, m, 1, 0x1234); calls++;
		CHECK(calls <= 4);                      /* never round and round */
		if (r == BTV_UP_RESET) resets++;
		else if (r == BTV_UP_LEAVES) leaves++;
		else return r;
	}
}
static void set(const char *t, enum btfw_state st, enum btfw_state after, int load, bool first) { test = t; memset(&chip, 0, sizeof chip); memset(&past, 0, sizeof past); chip.st = st; chip.after = after; chip.load = load; chip.first = first; chip.files = true; }
int main(void)
{
	for (int m = 0; m <= BTFW_ANY; m++) for (int first = 0; first < 2; first++) {
		bool bare = m == BTFW_MEDIATEK || m == BTFW_QUALCOMM || (m == BTFW_INTEL && !first);
		set("runs", BTFW_RUNNING, 0, 0, first); CHECK(go(m) == BTV_UP_READY && calls == 1 && chip.settles == 1 && !chip.loads);
		set("runs, but does not answer a reset", BTFW_RUNNING, 0, 0, first); chip.settle = -1; CHECK(go(m) == BTV_UP_FAILED && calls == 3 && resets == 2);
		CHECK(go(m) == BTV_UP_FAILED && calls == 3); chip.settle = 0; CHECK(go(m) == BTV_UP_READY && calls == 1);
		set("no firmware for it", BTFW_REFUSED, 0, 0, first); CHECK(go(m) == BTV_UP_NO_USE && calls == 1 && !chip.settles);
		set("silent", BTFW_FAILED, 0, 0, first); CHECK(go(m) == BTV_UP_FAILED && calls == 3 && !chip.loads);
		set("wants firmware", BTFW_NEEDS, BTFW_RUNNING, 0, first); CHECK(go(m) == BTV_UP_READY && chip.loads == 1 && chip.settles == 1);
		CHECK(resets == (m < 2 || m == BTFW_ANY) && leaves == (m == BTFW_QUALCOMM) && !past.loads && !past.fails);
		set("wants something, but not what", BTFW_NEEDS, 0, 0, first); chip.nameless = true; CHECK(go(m) == BTV_UP_FAILED && calls == 3 && !chip.loads);
		chip.nameless = false; chip.after = BTFW_RUNNING; CHECK(go(m) == BTV_UP_READY && chip.loads == 1);
		if (m == BTFW_QUALCOMM) {
			set("stays where it is", BTFW_NEEDS, BTFW_RUNNING, 0, first); chip.stays = true;
			CHECK(go(m) == BTV_UP_READY && calls == 1 && chip.loads == 1 && chip.settles == 1 && !past.loads && !past.fails);
			set("takes its patch, waits for other settings", BTFW_NEEDS, BTFW_NEEDS, BTFW_WAIT, first); chip.stays = true;
			CHECK(go(m) == BTV_UP_NO_FILES && calls == 1 && chip.loads == 1 && !chip.settles && !past.loads && !past.fails);
			chip.load = 0; chip.after = BTFW_RUNNING; CHECK(go(m) == BTV_UP_READY && calls == 1 && chip.loads == 2 && !past.loads && !past.fails);
			set("stays, but is silent then", BTFW_NEEDS, BTFW_RUNNING, 0, first); chip.stays = true; chip.settle = -1;
			CHECK(go(m) == BTV_UP_FAILED && calls == 3 && resets == 2 && !leaves);
		}
		set("has it already", BTFW_NEEDS, 0, BTFW_NOT_NEEDED, first); CHECK(go(m) == BTV_UP_READY && calls == 1);
		set("no files", BTFW_NEEDS, BTFW_RUNNING, 0, first); chip.files = false;
		for (int i = 0; i < 9; i++) CHECK(go(m) == BTV_UP_NO_FILES && calls == 1 && !chip.loads && b.nfiles == 2);
		chip.files = true; CHECK(go(m) == BTV_UP_READY && chip.loads == 1);
		set("looks the same with it", BTFW_NEEDS, BTFW_NEEDS, 0, first);
		if (m == BTFW_MEDIATEK) CHECK(go(m) == BTV_UP_READY && chip.loads == 1);
		else CHECK(go(m) == (bare ? BTV_UP_FAILED : BTV_UP_READY) && chip.loads == (bare ? 3 : 1));
		set("does not take it", BTFW_NEEDS, 0, -1, first); CHECK(go(m) == BTV_UP_FAILED && chip.loads == 3 && resets == 2);
		CHECK(go(m) == BTV_UP_FAILED && chip.loads == 6); chip.load = 0; chip.after = BTFW_RUNNING; CHECK(go(m) == BTV_UP_READY);
		if (m == BTFW_MEDIATEK) continue;
		set("takes it the second time", BTFW_NEEDS, BTFW_RUNNING, 0, first); chip.takes = 2; CHECK(go(m) == BTV_UP_READY && chip.loads == (bare ? 2 : 1));
	}
	printf("btv_up: %lu checks\n", checks);
	return 0;
}
#else
#include "model.h"
#include "btv.h"
static struct model m;
static const char *dir;
static uint8_t *data[8]; static size_t lens[8]; static char names[8][64]; static int nf;
static bool reset_told;         /* the model of a Realtek knows no reset, it is only for the loading */
static int control(void *c, const uint8_t *d, uint32_t n, uint32_t ms)
{
	(void)c; (void)ms;
	if (m.kind == M_RTL && n == 3 && d[0] == 3 && d[1] == 0x0c) { reset_told = true; return 3; }
	return model_control(&m, d, n);
}
static int event(void *c, uint8_t *d, uint32_t n, uint32_t ms) { (void)c; if (reset_told) { static const uint8_t e[6] = { 0x0e, 4, 1, 3, 0x0c, 0 }; reset_told = false; memcpy(d, e, 6); return 6; } int r = model_event(&m, d, n, ms); return r == M_TIMEOUT ? BTFW_TIMEOUT : r; }
static int out(void *c, const uint8_t *d, uint32_t n, uint32_t ms) { (void)c; int r = model_bulk_out(&m, d, n); if (r == M_TIMEOUT) m.now += ms; return r; }
static int in(void *c, uint8_t *d, uint32_t n, uint32_t ms) { (void)c; return model_bulk_in(&m, d, n, ms); }
static int setup(void *c, uint8_t t, uint8_t r, uint16_t v, uint16_t i, uint8_t *d, uint32_t n, uint32_t ms) { (void)c; int e = model_setup(&m, t, r, v, i, d, n); if (e == M_TIMEOUT) m.now += ms; return e; }
static uint64_t now(void *c) { (void)c; return m.now; }
static void nap(void *c, uint32_t ms) { (void)c; m.now += ms; }
static bool file(void *c, const char *n, const uint8_t **d, size_t *len)
{
	(void)c;
	for (int i = 0; i < nf; i++) if (!strcmp(names[i], n)) { *d = data[i]; *len = lens[i]; return true; }
	const char *s = strrchr(n, '/'); char p[512]; snprintf(p, sizeof p, "%s/%s", dir, s ? s + 1 : n);
	FILE *f = fopen(p, "rb"); if (!f || nf == 8) { if (f) fclose(f); return false; }
	data[nf] = malloc(4 << 20); lens[nf] = fread(data[nf], 1, 4 << 20, f); fclose(f); snprintf(names[nf], 64, "%s", n); *d = data[nf]; *len = lens[nf++]; return true;
}
static bool known(void *c, const char *n) { const uint8_t *d; size_t l; return file(c, n, &d, &l); }
static void *take(size_t n) { return malloc(n); }
static void give(void *p, size_t n) { (void)n; free(p); }
static void say(void *c, const char *t) { (void)c; if (getenv("SAY")) fprintf(stderr, "%s: %s\n", test, t); }
static const struct btfw_ops ops = { control, event, out, in, setup, now, nap, known, file, take, give, say };
static void one(const char *name, enum btfw_maker mk, const char *set[], const char *fw, const char *fw2, int lose)
{
	const uint8_t *d; size_t l; test = name;
	model_init(&m); memset(&past, 0, sizeof past);
	for (; *set; set += 2) CHECK(model_set(&m, set[0], set[1]));
	if (!known(NULL, fw)) { printf("btv_up: %s left out, no %s\n", name, fw); return; }
	file(NULL, fw, &d, &l); m.fw = d; m.fw_len = l;
	if (fw2 && file(NULL, fw2, &d, &l)) { m.fw2 = d; m.fw2_len = l; }
	m.lose = lose;
	enum btv_up r;
	for (calls = resets = leaves = 0;;) {
		r = btv_bring_up(&b, &past, &ops, NULL, mk, m.pid, (uint16_t)m.revision); CHECK(++calls < 6);
		if (r == BTV_UP_RESET || r == BTV_UP_LEAVES) { resets++; model_usb_reset(&m); m.lose = 0; m.away = false; m.now += 200; continue; }
		break;
	}
	if (r != BTV_UP_READY || m.violation[0]) fprintf(stderr, "%s: ended with %d after %d calls, %s\n", name, r, calls, m.violation);
	CHECK(r == BTV_UP_READY && m.running && !m.violation[0]);
	if (!lose) printf("btv_up: %s ready after %d reset(s), %llu ms\n", name, resets, (unsigned long long)m.now);
}
int main(int argc, char **argv)
{
	if (argc < 2) { printf("btv_up: no folder with firmware, nothing loaded\n"); return 0; }
	dir = argv[1];
	for (int lose = 0; lose < 12; lose++) {
		one("AX201", BTFW_INTEL, (const char *[]){ "kind", "8260", "vid", "0x8087", "pid", "0x0026", "version", "00371401060300000000", NULL }, "ibt-20-1-3.sfi", NULL, lose);
		one("RTL8761BU", BTFW_REALTEK, (const char *[]){ "kind", "rtl", "vid", "0x2357", "pid", "0x0604", "lmp", "0x8761", "hci_rev", "0xb", "hci_ver", "0xa", "rom", "1", NULL }, "rtl8761bu_fw.bin", NULL, lose);
		one("MT7922", BTFW_MEDIATEK, (const char *[]){ "kind", "mtk", "vid", "0x0489", "pid", "0xe0d8", "chip", "0x7922", "revision", "0", NULL }, "BT_RAM_CODE_MT7922_1_1_hdr.bin", NULL, lose);
		one("QCA6174", BTFW_QUALCOMM, (const char *[]){ "kind", "rome", "vid", "0x0cf3", "pid", "0xe300", "chip", "0x302", NULL }, "rampatch_usb_00000302.bin", "nvm_usb_00000302.bin", lose);
	}
	printf("btv_up: %lu checks with the real btfw\n", checks);
	return 0;
}
#endif
