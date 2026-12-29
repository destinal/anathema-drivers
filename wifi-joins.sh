#!/bin/sh
# Why does the Wi-Fi drop, or not join? Writes wifi-joins.txt next to this script: each join and each end of one, as our driver and macOS tell it.
#   sudo sh wifi-joins.sh       then use the Wi-Fi as usual until it goes wrong, and press Return (ends by itself after two hours)
# Start it BEFORE the Wi-Fi goes wrong: our driver's lines are only in the kernel's own buffer, which holds a minute or two while much is said,
# and not in the system's log (seen on 27.3 in a virtual machine: 0 of 291 lines). So the buffer is read every second.
# It copies nothing: every line is made here from fixed sentences and numbers. No network name, no address of an access point, of this
# computer or of its card, no serial number, no password and no user name can get in, also not hashed. The system's own log lines are
# never written to the disk. Nothing is sent anywhere. Read the file before you give it to someone.
# For a test: WIFI_JOINS_TEST=FILE takes the lines of a log from FILE instead of the system.
set -u
d=$(cd "$(dirname "$0")" && pwd); out=${1:-$d/wifi-joins.txt}; t=${WIFI_JOINS_TEST:-}
[ -n "$t" ] || [ "$(id -u)" = 0 ] || { echo "wifi-joins: start it with sudo"; exit 1; }
P='process == "airportd" AND (eventMessage CONTAINS "AUTO-JOIN: " OR eventMessage CONTAINS "ssociat" OR eventMessage CONTAINS "ASSOC" OR eventMessage CONTAINS "stopped joining" OR eventMessage CONTAINS "Received link change event")'

# the kernel's buffer, once a second while $1 is there: each new line of ours once, in the form of the system's log. The buffer has the time since the
# start of the PC; what that is by the clock is the smallest difference seen (right to a second or two), found anew after a sleep
kernel() { awk -v run="$1" -v dmesg="${WIFI_JOINS_DMESG:-dmesg}" '
function poll(  t, h, l, u, n, i, c, new, at) { "date +%H:%M:%S" | getline t; close("date +%H:%M:%S"); split(t, h, ":"); t = h[1] * 3600 + h[2] * 60 + h[3]
	if (polled && (gap = (t - polled + 86400) % 86400) > 8 && gap < 80000) print "2000-01-01 " hms(t) " Df slept[0:0] " gap
	polled = t; n = 0
	while ((dmesg | getline l) > 0) { if (l !~ /^\[ *[0-9]+[.][0-9]+\]: /) continue; u = substr(l, 2) + 0; if (u <= seen) continue; new[++n] = l; at[n] = u }
	close(dmesg); if (!n) return
	seen = at[n]; c = t - seen; if (!known || c < off || c > off + 3) off = c; known = 1
	# (the buffer runs lines of several writers together: ours may begin in the middle of a line. What it says is still checked as a whole)
	for (i = 1; i <= n; i++) if (match(new[i], /(AnxWiFi80211|AnathemaWiFi): .*$/)) { l = substr(new[i], RSTART); print "2000-01-01 " hms(at[i] + off) " Df kernel[0:0] " l }
	fflush() }
function hms(x) { while (x < 0) x += 86400; x -= int(x / 86400) * 86400; return sprintf("%02d:%02d:%05.2f", int(x / 3600), int(x / 60) % 60, int(x % 60 * 100) / 100) }
BEGIN { seen = -1; do poll(); while (system("sleep 1; test -e " run) == 0); poll() }'; }

# (`log show --end` gives some of what came after it, too: seen on 27.3)
facts() { awk -v end="${1:-}" '
end != "" && /^[0-9-]+ [0-9:.]+/ && substr($0, 1, 19) >= end { next }

function out(s) { if (s ~ /[0-9a-fA-F][0-9a-fA-F]:[0-9a-fA-F][0-9a-fA-F]:/) return   # an address: cannot happen, and if it does it stays out
	if (scans) { x = scans; scans = 0; say("driver: " x " scans, the last heard " heard " networks") }
	say(s) }
function say(s) { if (s == before) { again++; return } if (again) line("        (and " again " more of the same)"); again = 0; before = s; line(sprintf("%s  %s", when, s)) }
function line(s) { if (++lines <= 5000) print s; fflush() }
# the number behind a name in the line, or ""
function num(name,  s) { if (!match($0, name "-?[0-9]+")) return ""; s = substr($0, RSTART, RLENGTH); sub("^" name, "", s); return s }
function clock(  h, s) { if (!match($0, /[0-9][0-9]:[0-9][0-9]:[0-9][0-9][.][0-9]+/)) return
	split(substr($0, RSTART, RLENGTH), h, ":"); s = h[1] * 3600 + h[2] * 60 + h[3]
	if (!any) { any = 1; first = s } while (s + day < last - 43200) day += 86400
	last = s + day; s = last - first; if (s < 0) s = 0; when = sprintf("+%02d:%02d:%02d", int(s / 3600), int(s / 60) % 60, s % 60) }
BEGIN {
	n = split("backend fatal error #|backend join refused (#)|backend link state # reason # (phase #)|backend power on failed (#)|joined (open)|joined (WPA#-PSK)|joined (WPA#)|join failed (reason #)|join timed out|look for a stronger access point: ours # dBm, the best other one # dBm (#: none)|no join: the card does not take the station address (#)|radio on|radio off|scan done (#)|that was the link before this join: the join goes on|the card does not take the address (#)|the radio is switched off|WCL_LEAVE_NETWORK (phase #), macOS\047s reason #|WCL_JOIN_ABORT (phase #), macOS\047s reason #|WCL_LEAVE_NETWORK (phase #, reason #)|WCL_JOIN_ABORT (phase #, reason #)|WCL_LEAVE_NETWORK (phase #)|WCL_JOIN_ABORT (phase #)|setPOWER # (was #)|restart of the backend: #|the card failed again soon after its restart (# in a row): next start in # s", a, "|")
	for (i = 1; i <= n; i++) front[a[i]] = 1
	n = split("#-way handshake: message # does not repeat the RSN element of the AP\047s beacon: refused|#-way handshake: MIC check failed (wrong password?)|#-way handshake timed out|a key message from the access point: the scan ends early|associated, AID #|association refused (status #)|association timed out|authenticated|authentication refused (algorithm #, status #)|authentication timed out|deauthenticated, reason #|disassociated, reason #|every frame from the access point counts as sent before: the link is made anew|external supplicant: no pairwise key after # ms|firmware error: the device is stopped|frames left in the card on leaving: it starts anew|join: called off|join: called off during the #-way handshake|join: channel or network refused (#)|join: network not found|join: no association request (#)|join: the driver did not take the association (#)|link up (open network)|link up (WPA#-PSK, CCMP keys in the card)|link up (WPA#, CCMP keys in the card)|link up (WPA#-PSK, CCMP keys in the card, protected management frames)|link up (WPA#, CCMP keys in the card, protected management frames)|message # does not repeat the RSN element of the AP\047s beacon: leaving|nothing heard any more where there were networks: the card starts anew (#)|pairwise rekey: the card does not let go of its frames, leaving|so far # frames received, # not taken: # sent twice, # replayed, # unencrypted, # in pieces, # ahead of the keys|the access point does not know us any more: leaving|the access point still holds our last association: again in # ms|the AP sends no beacons and does not answer: link lost|the card answered wrongly for a time and is right again: it starts anew (#)|the card did not start (#)|the card did not start (#): once more from its reset", a, "|")
	for (i = 1; i <= n; i++) back[a[i]] = 1 }
{ gsub(/\r/, "") }
# who speaks is read at the start of the line only: a network can be called anything, also like one of our lines
/^[0-9-]+ [0-9:.]+[-+0-9]* +[A-Za-z]+ +kernel\[[0-9a-f:]+\] (\([^()]*\) )?(AnxWiFi80211|AnathemaWiFi): / { clock(); ours++
	f = match($0, /AnxWiFi80211: |AnathemaWiFi: /); isfront = substr($0, f, 7) == "AnxWiFi"; s = substr($0, f + RLENGTH); sub(/ +$/, "", s)
	if (!isfront && match(s, /^scan: [0-9]+ networks/)) { scans++; split(s, w, " "); heard = w[2]; next }
	if (!isfront && s == "scan: no network") { scans++; heard = 0; next }
	if (isfront && s ~ /^scan done \(0\)$/) next
	if (isfront && s ~ /^WCL_ASSOCIATE name [0-9]+ bytes, /) { asked++; out("driver: macOS asks for a join"); next }
	if (!isfront && s ~ /^rtw[0-9a-z]+_fw[-0-9.a-z]* [0-9. ]+ up in [0-9]+ ms, /) { out("driver: the card has started"); next }
	if (!isfront && s ~ /^joining a network on channel [0-9]+/) { split(s, w, " "); out("driver: joining on channel " (w[6] + 0)); next }
	if (!isfront && s ~ /^after 30 s: channel [0-9]+, [0-9]+ MHz wide, -?[0-9]+ dBm, sending at [0-9.]+ Mbit\/s/) { split(s, w, " "); out("driver: 30 s after joining: channel " (w[5] + 0) ", " w[6] " MHz wide, " w[9] " dBm, sending at " (w[13] + 0) " Mbit/s"); next }
	if (isfront && s ~ /^join [0-9]+: channel [0-9]+, -?[0-9]+ dBm; macOS offers [0-9]+ access points, -?[0-9]+ known with this name:( channel [0-9]+ -?[0-9]+ dBm,?)*$/) { told++; out("driver: " s); next }
	if (isfront && s ~ /^join [0-9]+: (associated|link up) after [0-9]+ ms$/) { if (s ~ /link up/) up++; out("driver: " s); next }
	if (isfront && s ~ /^join [0-9]+: our list holds [0-9]+ of [0-9]+ networks, [0-9]+ thrown out since the start; this one (is in it|had fallen out of it)$/) { out("driver: " s); next }
	if (isfront && s ~ /^join [0-9]+: first traffic [0-9]+ ms after the link came up$/) { out("driver: " s); next }
	if (isfront && s ~ /^join [0-9]+: ended by (macOS|macOS, which calls the join off|the card|the driver|the front end\047s time limit), reason -?[0-9]+, [0-9]+ ms after it began: (not associated yet|associated, no keys yet|link was up for [0-9]+ ms, (with traffic|no traffic yet), -?[0-9]+ dBm)$/) {
		who = s; sub(/^join [0-9]+: ended by /, "", who); sub(/, reason .*/, "", who); why = s; sub(/.*, reason /, "", why); sub(/,.*/, "", why)
		how = s ~ /link was up/ ? "after the link was up" : "before the link was up"; ends[who ", reason " why ", " how]++; out("driver: " s); next }
	k = s; gsub(/-?[0-9]+/, "#", k); if (isfront ? k in front : k in back) { out("driver: " s); next }
	hidden++; next }
/^2000-01-01 [0-9:.]+ Df slept\[0:0\] [0-9]+$/ { clock(); out("the PC slept or stood still, about " $NF " s"); next }
/^[0-9-]+ [0-9:.]+[-+0-9]* +[A-Za-z]+ +airportd\[[0-9a-f:]+\] / {
	if (/AUTO-JOIN: Join SUCCEEDED /) { clock(); out("macOS: auto-join joined after " num("duration=") " ms"); next }
	if (/AUTO-JOIN: Join FAILED /) { clock(); out("macOS: auto-join failed after " num("duration=") " ms, error " num("error=\\(")); next }
	if (/AUTO-JOIN: Join candidate .* is not allowed /) { clock(); out("macOS: auto-join does not take a saved network: " (/, reason=RecentlyFailedToJoin[,)]/ ? "it failed to join a moment ago" : "another reason") ", error " num("error=\\(")); next }
	if (/AUTO-JOIN: Joining network /) { clock(); out("macOS: auto-join joins a saved network"); next }
	if (/AUTO-JOIN: Found matching network /) { clock(); out("macOS: auto-join found a saved network"); next }
	if (/AUTO-JOIN: Reset failed join list /) { clock(); out("macOS: auto-join forgets earlier failures, trigger " num("trigger=")); next }
	if (/AUTO-JOIN: Auto-join COMPLETED /) { clock(); if (num("result=") == 1) out("macOS: auto-join ends, joined"); else idle++; next }
	if (/ASSOC request received from pid /) { clock(); by = "a program"; if (/\(System Settings\)/) by = "System Settings"; if (/\(ControlCenter\)|\(Control Center\)/) by = "the menu bar"; if (/\(networksetup\)/) by = "networksetup"; out("macOS: a join asked for by " by); next }
	if (/ Will associate to \[/) { clock(); out("macOS: joins on channel " num("channel=\\(channel=") ", " num("rssi=") " dBm"); next }
	if (/Failed to associate to Wi-Fi network /) { clock(); out("macOS: the join failed, error " num("returned error code ") (/, retrying$/ ? ", tries again" : /, no more attempts$/ ? ", no more tries" : "")); next }
	if (/ Received link change event - linkDown \([01]\), debounce \([01]\)$/) { clock(); out("macOS: sees the link " (/linkDown \(1\)/ ? "down" : "up")); next }
	if (/\[DISASSOC\] Will disassociate due to /) { clock(); out("macOS: will leave the network, because of " (/due to failed association request/ ? "a failed join" : "another reason than a failed join")); next }
	if (/\[DISASSOC\] Disassociate succeeded /) { clock(); out("macOS: left the network, reason " num("reason=")); next }
	if (/Apple80211DisassociateExt: disassocReason:[0-9]+$/) { clock(); out("macOS: leaves the network, reason " num("disassocReason:")); next }
	next }
END { when = "        "; if (scans) { x = scans; scans = 0; say("driver: " x " scans, the last heard " heard " networks") } if (again) line("        (and " again " more of the same)")
	lines = 0; print "-- joins macOS asked for: " asked + 0 ", links that came up: " up + 0; for (e in ends) print "-- ended " ends[e] " times by " e
	print "-- times macOS looked for a saved network to join by itself and joined none: " idle + 0
	print "-- driver lines: " ours + 0 ", of them not shown: " hidden + 0
	if (asked && !told) print "-- this driver is an older one: it does not tell signal, times and who ended a join" }'; }

head() {
    echo "== system"; sw_vers -buildVersion
    kmutil showloaded 2>/dev/null | grep -oE 'net\.summyt\.anathema\.(wifi|io80211)( \([0-9.]+\))?' | sort -u | grep . || echo "our Wi-Fi driver is not loaded"
    ioreg -r -c IOPCIDevice -d 1 -l -w0 | awk '/\+-o / { flush() } { n = split($0, q, "\""); if (n < 3) next }
	q[2] ~ /^(vendor-id|device-id|revision-id|class-code)$/ && match($0, /<[0-9a-f]+>/) { v[q[2]] = substr($0, RSTART + 1, 6) }
	function le(x) { return substr(x, 3, 2) substr(x, 1, 2) }
	function flush() { if (v["class-code"] == "008002") print "Wi-Fi card " le(v["vendor-id"]) ":" le(v["device-id"]) " rev " substr(v["revision-id"], 1, 2); split("", v) }
	END { flush() }'; }

if [ -n "$t" ]; then { echo "== from now on"; facts "${WIFI_JOINS_END:-}" < "$t"; } > "$out"; exit; fi
w=$(mktemp -d /tmp/wifi-joins.XXXXXX) || exit 1; mkfifo -m 600 "$w/p" || exit 1; : > "$w/run"; L=
end() { [ -z "$L" ] || kill "$L" 2>/dev/null; rm -f "$w/p" "$w/run"; rmdir "$w" 2>/dev/null; }
trap end EXIT; trap : INT
from=$(date -v-6H '+%Y-%m-%d %H:%M:%S'); now=$(date '+%Y-%m-%d %H:%M:%S')
echo "== from now on (driver and macOS each in their own order; between the two a second or two may be wrong)" > "$out"
(trap '' INT; facts < "$w/p" >> "$out") & A=$!      # Control-C ends the listening, not the writing
(trap '' INT; kernel "$w/run" > "$w/p" 2>/dev/null) & K=$!
(trap '' INT; exec /usr/bin/log stream --level info --style compact --predicate "$P" > "$w/p" 2>/dev/null) & L=$!
echo "wifi-joins: listening. Use the Wi-Fi as usual; when it has gone wrong (or after your test), press Return here."
read -r -t "${WIFI_JOINS_SECONDS:-7200}" _
rm -f "$w/run"; wait "$K"; { kill "$L"; wait "$L"; } 2>/dev/null; L=; wait "$A"
echo "wifi-joins: looking at the last six hours before that, a few minutes at most"
{ echo "== the six hours before, as far as macOS wrote it down (nothing of the driver)"; /usr/bin/log show --start "$from" --end "$now" --info --style compact --predicate "$P" 2>/dev/null | facts "$now" | grep -v "^-- "; head; } >> "$out" 2>/dev/null
[ -z "${SUDO_UID:-}" ] || chown "$SUDO_UID" "$out"
echo "wifi-joins: wrote $out. Nothing was sent; read it before you pass it on"
