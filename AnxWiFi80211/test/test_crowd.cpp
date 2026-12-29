/* host test, built by test_crowd.sh. SPDX-License-Identifier: BSD-3-Clause */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <vector>
#include "wifi_backend.h"
#include "apple80211_types.h"

static int bad;
#define CHECK(c, ...) do { if (!(c)) { printf("crowd: line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); bad++; } } while (0)
#define ALOG(...) ((void)0)
using namespace anxwifi;
typedef int IOReturn;
enum { kIOReturnSuccess = 0 };
static uint64_t uptimeMs() { return 0; }
struct Backend { void getLinkInfo(WiFiLinkInfo *l) { bzero(l, sizeof *l); } };
struct Interface { void post(int, const void *, size_t) {} };
struct Back { void heard(const WiFiScanResult &, uint64_t) {} };
struct Plan { void result(const uint8_t *, uint8_t) {} };
struct AnxWiFiController {
	enum JoinPhase { kIdle, kJoining, kAssociated, kConnected } phase = kIdle;
	Backend card, *be = &card; Interface *iface = nullptr; Back back; Plan scanPlan; bool scanActive = false; uint8_t joinBssid[6] = {};
#include "crowd_list.inc"
	std::vector<Bss> places = std::vector<Bss>(kMaxBss); Bss *bss = places.data();
	Bss *findBss(const uint8_t *bssid);
	void onScanResult(const WiFiScanResult &r, const uint8_t *ies, size_t iesLen);
	IOReturn reqBssInfo(uint8_t *d);
	void hear(int n)
	{
		uint8_t ies[40]; memset(ies, n, sizeof ies);
		WiFiScanResult r; bzero(&r, sizeof r); r.bssid[0] = 2; r.bssid[4] = n >> 8; r.bssid[5] = n; r.channel = 11; r.rssi = -50; r.ssidLen = 4; memset(r.ssid, 'a' + n % 26, 4);
		onScanResult(r, ies, sizeof ies);
	}
	void join(int n) { bzero(joinBssid, 6); joinBssid[0] = 2; joinBssid[4] = n >> 8; joinBssid[5] = n; phase = kAssociated; }
	bool answers(int n)
	{
		static uint8_t d[sizeof(BeaconMetaData) + 0x800]; memset(d, 0xee, sizeof d);
		const BeaconMetaData *m = (const BeaconMetaData *)d;
		return !reqBssInfo(d) && !memcmp(m->bssid, joinBssid, 6) && m->ie_len == 40 && d[sizeof *m] == (uint8_t)n && d[sizeof *m + 39] == (uint8_t)n;
	}
};
#include "crowd.inc"

int main()
{
	/* one scan of N networks, then the join of any of them: every one macOS was told of must be there */
	for (int n : { 1, 24, 25, 60, 128 })
		for (int pick = 0; pick < n; pick++) {
			AnxWiFiController c;
			for (int i = 0; i < n; i++) c.hear(i);
			c.join(pick);
			CHECK(c.answers(pick), "%d networks, no answer for number %d", n, pick);
			if (bad) return 1;
		}
	/* joined, then scan after scan with ever new networks, the joined one never heard again */
	for (int pick : { 0, 1, 77, 127 }) {
		AnxWiFiController c;
		for (int i = 0; i < 128; i++) c.hear(i);
		c.join(pick);
		for (int i = 128; i < 1500; i++) { c.hear(i); CHECK(c.answers(pick), "number %d is lost after %d new networks", pick, i - 127); if (bad) return 1; }
	}
	/* not joined yet: what was heard in the latest scan stays, what is long gone goes */
	AnxWiFiController c;
	for (int i = 0; i < 128; i++) c.hear(i);
	for (int i = 0; i < 60; i++) c.hear(i);
	for (int i = 200; i < 260; i++) c.hear(i);
	for (int i = 0; i < 60; i++) { c.join(i); CHECK(c.answers(i), "number %d, heard just now, is lost", i); }
	c.phase = c.kIdle; CHECK(!c.answers(0), "an answer though no network is joined");
	printf("crowd: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
