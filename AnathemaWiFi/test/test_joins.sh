#!/bin/sh
# host test of ../../wifi-joins.sh: the joins are told, and no name, address, serial number or number of a network is (all made up here)
cd "$(dirname "$0")" || exit 1; set -- "$(basename "$0")"; o=$(mktemp); trap 'rm -f "$o"' EXIT; f=0; S=${SCRIPT:-../../wifi-joins.sh}
WIFI_JOINS_TEST=joins/log sh $S "$o" || f=1
has() { grep -qF -- "$1" "$o" && echo "ok   $1" || { echo "FAIL missing: $1"; f=1; }; }
has '+00:00:00  macOS: auto-join found a saved network'
has 'macOS: joins on channel 36, -61 dBm'
has 'driver: join 1: channel 36, -61 dBm; macOS offers 3 access points, 2 known with this name: channel 36 -61 dBm, channel 6 -48 dBm'
has 'driver: association refused (status 17)'; has 'driver: deauthenticated, reason 7'
has 'driver: join 1: ended by macOS, which calls the join off, reason 8, 412 ms after it began: associated, no keys yet'
has 'driver: join 2: first traffic 812 ms after the link came up'
has "driver: join 2: ended by the card, reason 4, 95012 ms after it began: link was up for 94000 ms, with traffic, -83 dBm"
has "driver: WCL_LEAVE_NETWORK (phase 2), macOS's reason 8"; has 'driver: 3 scans, the last heard 7 networks'
has 'macOS: the join failed, error -3900, tries again'; has 'macOS: auto-join does not take a saved network: it failed to join a moment ago, error 1'
has 'macOS: a join asked for by System Settings'; has 'macOS: left the network, reason 1'; has 'macOS: sees the link down'
has '+00:01:37  driver: join 2: ended'; has '-- joins macOS asked for: 2, links that came up: 1'; has '-- ended 1 times by the card, reason 4, after the link was up'
has 'driver: join 1: our list holds 37 of 128 networks, 0 thrown out since the start; this one had fallen out of it'
has 'driver: 30 s after joining: channel 36, 80 MHz wide, -61 dBm, sending at 433.3 Mbit/s'
has '-- times macOS looked for a saved network to join by itself and joined none: 1'
has 'driver lines: 24, of them not shown: 5'
grep -q 'joined (open)' "$o" && { echo "FAIL a network's name posed as one of our lines"; f=1; }
secret='[Pp][Ll][Aa][Nn][Tt][Ee][Dd]|[Cc]0:[Ff][Ff]|930627591|C02XX|[.][.]:a7'
[ "$(grep -cE "$secret" joins/log)" -ge 10 ] || { echo "FAIL the log has nothing planted in it"; f=1; }
if grep -nE "$secret" "$o"; then echo "FAIL a name, an address or a number of a network is in it"; f=1; else echo "ok   no name, no address, no serial number, no number of a network"; fi
# the kernel's own buffer, read again and again: each line of ours once, also when the old ones have fallen out of it, nothing of the others
if [ -z "${SCRIPT:-}" ]; then
	d=$(mktemp -d); : > "$d/run"; printf '[   10.500000]: AnxWiFi80211: one\n[   10.600000]: other: a\n' > "$d/buf"
	{ sed -n '/^kernel() {/,/^BEGIN { seen/p' $S; echo 'kernel "$1"'; } > "$d/k.sh"; (WIFI_JOINS_DMESG="cat $d/buf" sh "$d/k.sh" "$d/run" > "$d/out") &
	sleep 3; printf '[   13.000000]: AnathemaWiFi: two\n' >> "$d/buf"; sleep 3; printf '[   13.000000]: AnathemaWiFi: two\n[   16.100000]: other: AnxWiFi8021: b\n[   16.200000]: en1 by configd:135AnxWiFi80211: three\n' > "$d/buf"; rm "$d/run"; wait
	r=$(sed 's/^.* kernel.0:0. //' "$d/out" | tr '\n' ' '); [ "$r" = "AnxWiFi80211: one AnathemaWiFi: two AnxWiFi80211: three " ] && echo "ok   the kernel's buffer: each line of ours once" || { echo "FAIL the kernel's buffer gave: $r"; f=1; }
	rm -f "$d/buf" "$d/k.sh" "$d/out" "$d/run"; rmdir "$d"
fi
# the look back ends where the listening began
e=$(mktemp); WIFI_JOINS_TEST=joins/log WIFI_JOINS_END="2026-12-28 23:59:11" sh $S "$e"; grep -q 'auto-join found' "$e" && ! grep -q 'System Settings' "$e" && echo "ok   nothing of the listening again in the look back" || { echo "FAIL the look back goes on into the listening"; f=1; }; rm -f "$e"
# would the test notice? the same with the lines the script hides let through
if [ -z "${SCRIPT:-}" ]; then
	m=$(mktemp); sed 's/hidden++; next }/hidden++; out("driver: " s); next }/' $S > "$m"; cmp -s $S "$m" && { echo "FAIL the planted fault changes nothing"; f=1; }
	r=$(SCRIPT=$m sh "$1" | grep -c "FAIL a name"); [ "$r" = 1 ] && echo "ok   a script that lets lines through is caught" || { echo "FAIL a script that lets lines through is not caught"; f=1; }; rm -f "$m"
fi
exit $f
