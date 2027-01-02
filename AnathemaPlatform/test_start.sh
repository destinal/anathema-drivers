#!/bin/bash
# test_start.sh: test_start.cpp with AnathemaPlatform.cpp itself, then once more with a deliberate mistake for each cure:
# every one has to be noticed. SRC=DIR: the driver in another folder (then without the mistakes); QUICK=1: without them too
set -euo pipefail
cd "$(dirname "$0")"
S=$(cd "${SRC:-.}" && pwd); O=$(mktemp -d); trap 'rm -rf -- "$O"' EXIT
mkdir -p "$O/IOKit/pwr_mgt" "$O/IOKit/graphics" "$O/IOKit/hid" "$O/IOKit/acpi" "$O/pexpert" "$O/kern"
for h in $(sed -n 's/^#include <\(.*\)>/\1/p' "$S/AnathemaPlatform.cpp"); do : > "$O/$h"; done
build() {       # the driver, the program
    sed -e '/storage_trace.h"/d' -e 's/^private:/public:/' -e '/^static inline .* \(inb_\|outb_\|inw_\|outw_\)(/d' -e "s|#include \"\(.*\)\"|#include \"$S/\1\"|" \
        -e '0,/^static IOACPIPlatformDevice/s//static uint8_t inb_(uint16_t p) { return ecIn(p); }\nstatic void outb_(uint16_t p, uint8_t v) { ecOut(p, v); }\nstatic uint16_t inw_(uint16_t p) { return p == 0x600 ? pm1 : p == 0x602 ? pm1on : 0xffff; }\nstatic void outw_(uint16_t p, uint16_t v) { if (p == 0x600) pm1 \&= ~v; else if (p == 0x602) pm1on = v; }\n&/' "$1" > "$O/driver.inc"
    ${CXX:-clang++} -std=gnu++17 -g -w -fpermissive -fno-access-control -fsanitize=address,undefined -fno-sanitize=vptr -I"$O" -o "$2" test_start.cpp
}
export ASAN_OPTIONS=detect_leaks=0
build "$S/AnathemaPlatform.cpp" "$O/t"; timeout 60 "$O/t"
[ -z "${SRC:-}${QUICK:-}" ] || exit 0
while IFS= read -r line; do
    FROM="${line%% =>*}" TO="${line#*=>}" python3 -I -c 'import os,sys; s=open(sys.argv[1]).read(); f,t=(os.environ[k].replace("\\n","\n") for k in ("FROM","TO")); assert f in s, f; open(sys.argv[2],"w").write(s.replace(f,t,1))' "$S/AnathemaPlatform.cpp" "$O/wrong.cpp"
    build "$O/wrong.cpp" "$O/w"
    if timeout 60 "$O/w" >/dev/null 2>&1; then echo "NOT NOTICED: $line"; exit 1; fi
done <<'M'
queryPeriod = ec_query_period(given, ms) => queryPeriod = given ? ms : 0
        startQueries(); =>
if (!queryPeriod) { => if (0) {
            ec->runQuery(query); =>
        loop = IOWorkLoop::workLoop();\n =>        PMinit();\n        loop = IOWorkLoop::workLoop();\n
        OSSafeReleaseNULL(made); =>
        if (lock) IOLockFree(lock); =>
        OSSafeReleaseNULL(brightnessKey); =>
        OSSafeReleaseNULL(output); =>
{linearKey, value}, {askKey, asked}, {answerKey, asked} => 
if (name == askKey) { => if (name == askKey) { set(v);
s.levels[i] < least) continue; => false) continue;
|| !macSets => 
            panel->release();\n =>
{ OSSafeReleaseNULL(panel); return false; } => return false;
        if (asleep) return; =>
        if (state && asleep) fresh = true; =>
 || *(UInt32 *)argument != 0x80) => )
        if (b->held.down) return kIOReturnSuccess; =>
        OSBitOrAtomic((UInt32)(uintptr_t)button, &b->notified); =>
        listen([](IOACPIPlatformDevice *d) { return named(d, "PNP0C0C"); }, kButtonPower); =>
"PNP0C0E"); }, kButtonSleep => "PNP0C0E"); }, kButtonPower
(uint16_t)OSBitAndAtomic(0, &notified) => (uint16_t)notified
rest.counts(raw, uptime()) => raw
            rest.begin(uptime()); =>
if (root && !held.down => if (!held.down
pressed && locked() => false
getProperty("IOConsoleLocked") == kOSBooleanTrue => getProperty("IOConsoleLocked")
            rest.begin(uptime());       // the =>            // the
        hurry = held.down ? (held.left < kEvery ? held.left : kEvery) : 0; =>
held.left < kEvery ? held.left : kEvery => kEvery
pressed && dark(), can => false, can
getPowerState() < 3 => getPowerState() < 4
getPowerState() < 3 => getPowerState() < 2
        OSSafeReleaseNULL(e);\n        return off; =>        return off;
if (root && root->getProperty("SleepDisabled") == kOSBooleanTrue) return false; =>
root->getProperty("SleepDisabled") == kOSBooleanTrue => root->getProperty("SleepDisabled")
run(1000, buttons.has ? kEvery : 0, buttons.has ? kEvery : 0) => run(1000, kEvery, kEvery)
        fresh = true;\n => 
if (v > kBrightnessRange) return kIOReturnBadArgument; =>
if (chosen) return kIOReturnBusy; =>
v < kBrightnessAtLogin ? (uint32_t)kBrightnessAtLogin : v => v
        messageClients(kIOMessageServicePropertyChange); =>
        OSSafeReleaseNULL(light); =>
        if (timer) loop->removeEventSource(timer);\n =>
        OSSafeReleaseNULL(timer); =>
if (!self->open) return; =>
        self->set(self->asked);\n => 
        self->open = false;\n => 
        self->macSets = true; =>
if (timer && !open) { open = true; => if (timer) { open = false;
if (v == asked) open = false; =>
if (v == asked) open = false; => open = false;
        if (!open) asked = v; =>
if (!open) asked = v; => asked = v;
        is((uint32_t)(((now => value = ((uint32_t)(((now
if (firmware) return startLending(provider); =>
if (!apple) return false; =>
if (!moves && IOService => if (IOService
moves(l, max, before) || moves => moves
 || moves(l, other, before); => ;
if (levels[i] < max && levels[i] <= (min + max) / 2 && => if (
else if (known) firmwareSet(was); =>
if (yes) apply(); => if (yes) firmwareSet(was);
if (chosen) apply();\n        else read(); => read();
        if (lent) lent->backlight->lend(nullptr); =>
                lent->backlight->lend(provider); =>
if (!ok) provider->release();\n        else ok = => ok =
if (power == kIODisplayPowerStateOff) best = kPanelLightOff; =>
if (light && power == kIODisplayPowerStateOn) read(); =>
        OSSafeReleaseNULL(keys);\n        if (lock) IOLockFree(lock); =>        OSSafeReleaseNULL(keys);
if (!said || => if (
i < 2 ? 100 : i - 2 => i
                product->setProperty("builtin-battery", &yes, sizeof(yes)); =>
                product->release(); =>
        if (first) {\n            // IOPS =>        if (true) {\n            // IOPS
uint32_t yes = 1; => uint32_t yes = 0;
        if (asleep) return;\n        if (woken) =>        if (woken)
if (state && asleep) { woken = true; asleep = false; again(); } => asleep = false;
lift = mode == 1; => lift = 1;
if (!mode ||  => if (
lift && latch.may => latch.may
 || muteReads == before) => )
return now == (named ? MUTE_ON : MUTE_OFF); => return true;
!integer(device, "HMUT", &named) => false
if (!ec_quiet(&health, now())) { => {
    void pace(unsigned ms) { hurry = ms; }\n    bool batteryEmpty() => void pace(unsigned) {}\n    bool batteryEmpty()
        waitForLock(); =>
        if (news) news->remove();           // waits =>        // waits
        if (due) between(answered); =>
        if (due) between(answered); => if (due) answered(this, nullptr, nullptr, nullptr, nullptr);
        thread_call_cancel_wait(me->due);\n        for => for
!me->glue.late.answer(*me); i++) IOSleep(100); => false; i++) IOSleep(100);
i++) IOSleep(100); => i++) break;
IOSleep(100);\n        thread_call_cancel_wait(me->due); => IOSleep(100);
        thread_call_free(me->due); =>
        me->due = nullptr; =>
        news = nullptr;\n =>
type != kIOMessageSystemWillSleep || =>
|| !argument || => ||
|| size < sizeof(IOPowerStateChangeNotification)) => )
n->returnValue = me->glue.late.asked => me->glue.late.asked
clock_interval_to_deadline(ms, => clock_interval_to_deadline(1,
return r == kIOReturnSuccess; => return true;
return ns / 1000000 + 1; => return ns / 1000 + 1;
return ns / 1000000 + 1; => return 1;
if (power == kIODisplayPowerStateOff) wipeScreen(); => wipeScreen();
if (power == kIODisplayPowerStateOff) wipeScreen(); =>
v.v_rowBytes * v.v_height; => v.v_rowBytes * (v.v_height + 1);
map && done < bytes && us < 300000 => map && done < bytes
at && bytes && bytes <= => bytes && bytes <=
bytes, kIODirectionInOut) => bytes, kIODirectionOut)
uint64_t at = v.v_baseAddr & ~3UL; => uint64_t at = v.v_baseAddr;
if (bytes && !(v.v_baseAddr & 1)) { => if (false) {
at = first && last - first == => at = first && true || last - first ==
at = first && last - first == => at = last - first ==
        OSSafeReleaseNULL(map); =>
        OSSafeReleaseNULL(d);\n    }\n    // A built-in => }\n    // A built-in
if (type == kAnathemaMessageWipe) { => if (0) {
glue.late.begin(*this, due != nullptr); =>
news = due ? registerSleepWakeInterest(hears, this) : nullptr; => news = registerSleepWakeInterest(hears, this);
M
echo "every mistake noticed"
