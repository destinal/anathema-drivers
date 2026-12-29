/* A scan for the networks macOS has saved, as auto-join asks for it: a list of names. The controller's own capability list, scan
 * request and end of a scan, taken out of the source by test_saved_names.sh, before a made-up card on which one access point
 * answers only when it is called by its name. SPDX-License-Identifier: BSD-3-Clause */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "apple80211_types.h"
#include "wifi_backend.h"
#include "anx_scan_plan.h"
using namespace anxwifi;

typedef int IOReturn;
enum { kIOReturnSuccess = 0 };
struct IO80211SkywalkInterface;
#define bzero(p, n) memset(p, 0, n)
#define ALOG(...) ((void)0)
static uint64_t uptimeMs() { return 0; }

struct Card {
	bool running = false, everybody = false; int n = 0; char name[16][33];
	void reset() { running = everybody = false; n = 0; }
	int startScan(const WiFiScanRequest &q)
	{
		if (running || n == 16) return kWiFiErrBusy;
		running = true;
		if (!q.ssidLen) everybody = true;
		memset(name[n], 0, 33); memcpy(name[n++], q.ssid, q.ssidLen);
		return 0;
	}
	bool called(const char *s) { for (int i = 0; i < n; i++) if (!strcmp(name[i], s)) return true; return false; }
};
struct Interface { void post(int, void *, size_t) {} };
/* the rules beside it (back to the stronger one, the address): not asked here, they say nothing */
struct Back { int best = 0; void lead(WiFiScanRequest *, uint64_t) {} void begin() {} void cut() {} bool ended(bool, uint64_t) { return false; } int signal() { return 0; } };
struct StationMac { void give(Card *) {} };
struct AnxWiFiController {
	Card *be; Interface i, *iface = &i; WiFiCapabilities caps{};
	bool radioOn = true, scanActive = false, scanWaits = false, looking = false;
	enum { kIdle } phase = kIdle;
	AnxScanPlan scanPlan{}; WiFiScanRequest scanReq{}; Back back; StationMac stationMac;
	AnxWiFiController(Card *c) : be(c) {}
	void backMove() {} void stopScan() {}
	IOReturn getCARD_CAPABILITIES(IO80211SkywalkInterface *, apple80211_capability_data *);
	IOReturn reqScan(const uint8_t *); void onScanDone(int);
};
#include "saved.inc"

static int bad;
#define CHECK(c, what) do { if (!(c)) { printf("saved names: FAIL %s\n", what); bad++; } } while (0)

static void put(uint8_t *d, int i, const char *s)
{
	uint8_t *e = d + kSR_SSIDList + i * 0x38;
	uint32_t l = (uint32_t)strlen(s);
	memcpy(e + 4, &l, 4); memcpy(e + 8, s, l);
}

static void ask(AnxWiFiController &c, Card &card, int names)
{
	uint8_t d[kSR_Size];
	memset(d, 0, sizeof d);
	uint32_t n = (uint32_t)names;
	memcpy(d + kSR_SSIDCount, &n, 4);
	put(d, 0, "saved-one");
	if (names > 1) put(d, 1, "saved-two");
	if (names > 2) put(d, 2, "");
	card.reset();
	CHECK(c.reqScan(d) == 0, "the scan was refused");
	for (int i = 0; i < 16 && card.running; i++) {
		card.running = false;
		c.onScanDone(0);
	}
	CHECK(!c.scanActive, "the scan never ended");
}

int main()
{
	Card card;
	AnxWiFiController c(&card);
	apple80211_capability_data cap;
	c.getCARD_CAPABILITIES(nullptr, &cap);
	CHECK(cap.caps[73 / 8] & (1 << (73 % 8)), "macOS is not told that we take a list of names (bit 73)");
	ask(c, card, 1);
	CHECK(card.called("saved-one"), "one name: not called");
	ask(c, card, 2);
	CHECK(card.called("saved-one"), "two names: the first is not called");
	CHECK(card.called("saved-two"), "two names: the second is not called");
	ask(c, card, 3);
	CHECK(card.called("saved-one") && card.called("saved-two"), "two names and everybody: a name is not called");
	CHECK(card.everybody, "two names and everybody: nobody asked for everybody");
	if (!bad) printf("saved names: every name of the list is called, macOS is told that it may ask\n");
	return bad != 0;
}
