#!/bin/sh
# SPDX-License-Identifier: MIT
# Mock the Vulkan loader, compile the actual argument parsing and selection code.
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -f "$tmp/check.c" "$tmp/check"; rmdir "$tmp"' EXIT
cat > "$tmp/check.c" <<'C'
// SPDX-License-Identifier: MIT
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int VkResult;
typedef char VkPhysicalDevice;
enum { VK_SUCCESS=0, VK_INCOMPLETE=5, VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU=1, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU=2, inst=0 };
#define VK_API_VERSION_MAJOR(x) 1u
#define VK_API_VERSION_MINOR(x) 3u
typedef struct { unsigned vendorID, deviceID, deviceType; const char *deviceName; } VkPhysicalDeviceProperties;
static VkResult vkEnumeratePhysicalDevices(int unused, uint32_t *n, VkPhysicalDevice *out)
{
    (void)unused;
    const char *s=getenv("CARDS");
    size_t len=strlen(s);
    if (len < *n) *n=(uint32_t)len;
    memcpy(out,s,*n);
    return len > *n ? VK_INCOMPLETE : VK_SUCCESS;
}
// X: 744c discrete, S: 744c integrated, I: 13c0 integrated, D: 13c0 discrete, C: 13c0 CPU, A: other AMD, N/V: another vendor
static void vkGetPhysicalDeviceProperties(char id, VkPhysicalDeviceProperties *p)
{
    p->deviceName="mock";
    p->vendorID=(id=='N'||id=='V')?0x10de:0x1002;
    p->deviceID=id=='A'?0x1638:(id=='I'||id=='D'||id=='C'||id=='V')?0x13c0:0x744c;
    p->deviceType=(id=='I'||id=='S'||id=='V')?1:id=='C'?4:2;
}
typedef unsigned VkQueueFlags;
typedef struct { VkQueueFlags queueFlags; uint32_t queueCount; } VkQueueFamilyProperties;
enum { VK_QUEUE_GRAPHICS_BIT=1, VK_QUEUE_COMPUTE_BIT=2, VK_QUEUE_TRANSFER_BIT=4 };
static void vkGetPhysicalDeviceQueueFamilyProperties(char id, uint32_t *n, VkQueueFamilyProperties *q)
{
    const char *s=getenv("QUEUES");
    if (id!='I') exit(3);
    if (strlen(s)<*n) *n=(uint32_t)strlen(s);
    for (uint32_t i=0; i<*n; i++) {
        char f[]={s[i],0};
        /* Each hex digit is a family. Zero models a transfer family with no queues. */
        q[i].queueFlags=s[i]=='0'?4:(unsigned)strtoul(f,NULL,16);
        q[i].queueCount=s[i]!='0';
    }
}
C
sed -n '/^static void check(/,/^}/p; /^int main(/,/step("loading Vulkan");/{ /step("loading Vulkan");/!p; }' vktest.c >> "$tmp/check.c"
echo '(void)lib; (void)stop_after; (void)h;' >> "$tmp/check.c"
sed -n '/VkPhysicalDevice pds\[/,/stop("list", stop_after);/{ /stop("list", stop_after);/!p; }' vktest.c >> "$tmp/check.c"
echo 'if (getenv("QUEUES")) {' >> "$tmp/check.c"
sed -n '/VkQueueFamilyProperties q\[/,/float prio =/{ /float prio =/!p; }' vktest.c >> "$tmp/check.c"
echo '}' >> "$tmp/check.c"
unset QUEUES
printf '%s\n' 'printf("selected=%u\n", pick); return 0; }' >> "$tmp/check.c"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror "$tmp/check.c" -o "$tmp/check"
cases=0
run() {
    cases=$((cases+1))
    cards=$1 expected=$2
    shift 2
    status=0
    result=$(CARDS="$cards" "$tmp/check" "$@") || status=$?
    said=$(printf '%s\n' "$result" | grep '^vktest: selected device ' || true)
    if [ "$expected" = reject ] || [ "$expected" = usage ]; then
        code=1
        [ "$expected" = reject ] || code=2
        if [ "$status" -eq "$code" ] && [ -z "$said" ] &&
            printf '%s\n' "$result" | grep -Eq '^(vktest: FAIL:|usage: vktest )'; then
            return 0
        fi
        want="exit $code with a diagnostic, no device selected"
    else
        case $(printf '%s' "$cards" | cut -c$((expected + 1))) in
            A) id=1002:1638 ;;
            N) id=10de:744c ;;
            V) id=10de:13c0 ;;
            X|S) id=1002:744c ;;
            *) id=1002:13c0 ;;
        esac
        if [ "$status" -eq 0 ] && [ "$said" = "vktest: selected device $expected ($id)" ] &&
            printf '%s\n' "$result" | grep -qx "selected=$expected"; then
            return 0
        fi
        want="exit 0, selected=$expected ($id)"
    fi
    printf 'vktest cards="%s" args="%s": expected %s, got exit %s (%s)\n' \
        "$cards" "$*" "$want" "$status" "${result:-no output}" >&2
    exit 1
}
run XIN 0 --xtx
run NIX 2 --xtx --stop-after list
run IXN 1 --library mock --xtx
run X 0 --xtx
run XIN 1
run XIN 1 --610m
run IXN 0 --610m
run NIX 1 --610m --stop-after list
run I 0 --library mock --610m
run VI 1 --610m
run IXA 2
run IXA 0 --610m
run IXA 1 --xtx
run IX 0 --library --vendor/loader.so --610m
run NNNNNNNI 7 --610m
run NNNNNNNX 7 --xtx
run I 0 --610m --610m
run X 0 --xtx --xtx
# without a selector: the last AMD device, else the first; a cut list is no error
run IX 1
run N 0
run XNNNNNNNI 0
for cards in '' I N S XX XIX XNNNNNNNX; do run "$cards" reject --xtx; done
for cards in '' X N V D C XD DI ID II IXI INNNNNNNN INNNNNNNI; do run "$cards" reject --610m; done
run '' reject
run XI usage --xtx --610m
run XI usage --610m --library mock --xtx
run IX usage --stop-after --610m
run XI usage --library --xtx
run IX usage --library --610m
run IX usage --library '' --610m
run IX usage --library --stop-after list
run XI usage --610m --stop-after nowhere
run XI usage --xtx --library
run IX usage --610m --stop-after
run IX 0 --610m --transfer-only
run XI 1 --transfer-only --610m --stop-after copy
run XI usage --610m --transfer-only --stop-after compute
run XI usage --610m --library --transfer-only
run XI usage --610m --stop-after --transfer-only

# Run the actual queue-family selection with the integrated device second.
queues() {
    cases=$((cases+1))
    flags=$1 code=$2 pattern=$3
    shift 3
    status=0
    result=$(CARDS=XI QUEUES="$flags" "$tmp/check" --610m "$@") || status=$?
    if [ "$status" -ne "$code" ] || ! printf '%s\n' "$result" | grep -Fxq "vktest: $pattern"; then
        printf 'vktest families %s, args %s, status %s\n%s\n' "$flags" "$*" "$status" "$result" >&2
        exit 1
    fi
}
queues 7650c 0 'queue family 4, flags 0xc, queue 0 of 1' --transfer-only
queues 44 0 'queue family 0, flags 0x4, queue 0 of 1' --transfer-only
queues 7650 1 'FAIL: no transfer-only queue' --transfer-only
queues '' 1 'FAIL: no transfer-only queue' --transfer-only
queues 47 0 'queue family 1, flags 0x7, queue 0 of 1'
queues c 1 'FAIL: no compute queue'
echo "vktest selector passed $cases synthetic cases"
