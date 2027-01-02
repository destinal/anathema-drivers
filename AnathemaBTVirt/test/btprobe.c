// SPDX-License-Identifier: MIT
// btprobe [ROUNDS]: uses the Bluetooth adapter 0a12:0001 as a program would, through IOUSBLib: commands and their events, reads that wait and are
// aborted, data out, a second of sound each way in every setting. Prints what each call said; the last line is PROBE-OK or PROBE-BAD.
#include <IOKit/IOKitLib.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/usb/IOUSBLib.h>
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static IOUSBDeviceInterface300 **d; static IOUSBInterfaceInterface300 **n[2]; static int bad, got, aborted;
static uint8_t ev[64]; static CFAbsoluteTime t0;
#define CHECK(what, r) do { IOReturn x = (r); if (x) { printf("%s: 0x%x\n", what, x); bad++; } } while (0)
static void *plug(io_service_t s, CFUUIDRef type, CFUUIDRef id) {
	IOCFPlugInInterface **p = 0; SInt32 sc; void *o = 0; IOReturn e = IOCreatePlugInInterfaceForService(s, type, kIOCFPlugInInterfaceID, &p, &sc);
	if (e || !p) { printf("plug-in: 0x%x\n", e); exit(3); }
	(*p)->QueryInterface(p, CFUUIDGetUUIDBytes(id), &o); (*p)->Release(p); return o;
}
static void onEvent(void *c, IOReturn r, void *len) {
	if (r == kIOReturnAborted) { aborted++; CFRunLoopStop(CFRunLoopGetCurrent()); return; }
	if (r) { printf("event read: 0x%x\n", r); bad++; }
	got = (int)(uintptr_t)len; CFRunLoopStop(CFRunLoopGetCurrent());
}
struct snd { int in, left; uint8_t *b; IOUSBIsocFrame f[16]; uint64_t at; int ok, err; };
static int pipeOf(int i, int in, int type) { UInt8 e = 0; (*n[i])->GetNumEndpoints(n[i], &e); for (int p = 1; p <= e; p++) { UInt8 dir, num, t, iv; UInt16 m; (*n[i])->GetPipeProperties(n[i], p, &dir, &num, &t, &m, &iv); if (t == type && dir == (in ? kUSBIn : kUSBOut)) return p; } return 0; }
static int size;
static void onSound(void *c, IOReturn r, void *a);
static void sound(struct snd *s) {
	for (int i = 0; i < 16; i++) { s->f[i].frReqCount = size; s->f[i].frActCount = 0; s->f[i].frStatus = 0; }
	IOReturn e = s->in ? (*n[1])->ReadIsochPipeAsync(n[1], pipeOf(1, 1, kUSBIsoc), s->b, s->at, 16, s->f, onSound, s) : (*n[1])->WriteIsochPipeAsync(n[1], pipeOf(1, 0, kUSBIsoc), s->b, s->at, 16, s->f, onSound, s);
	s->at += 32; if (e) { if (!s->err++) printf("sound %s: 0x%x\n", s->in ? "in" : "out", e); bad++; } else s->left++;
}
static void onSound(void *c, IOReturn r, void *a) { struct snd *s = c; s->left--; if (r) { if (!s->err++) printf("sound %s ended: 0x%x\n", s->in ? "in" : "out", r); bad++; } else s->ok++; if (CFAbsoluteTimeGetCurrent() < t0 + 1) sound(s); }
int main(int c, char **v) {
	setvbuf(stdout, 0, _IOLBF, 0); int rounds = c > 1 ? atoi(v[1]) : 200, vid = 0x0a12, pid = 1;
	CFMutableDictionaryRef m = IOServiceMatching("IOUSBHostDevice"); CFDictionarySetValue(m, CFSTR("idVendor"), CFNumberCreate(0, kCFNumberIntType, &vid)); CFDictionarySetValue(m, CFSTR("idProduct"), CFNumberCreate(0, kCFNumberIntType, &pid));
	io_service_t s = IOServiceGetMatchingService(0, m); if (!s) { printf("no adapter\n"); return 2; }
	d = plug(s, kIOUSBDeviceUserClientTypeID, kIOUSBDeviceInterfaceID300); CHECK("open", (*d)->USBDeviceOpenSeize(d)); CHECK("configuration", (*d)->SetConfiguration(d, 1));
	IOUSBFindInterfaceRequest q = { kIOUSBFindInterfaceDontCare, kIOUSBFindInterfaceDontCare, kIOUSBFindInterfaceDontCare, kIOUSBFindInterfaceDontCare };
	for (int k = 0; k < 20 && !(n[0] && n[1]); k++) { io_iterator_t it = 0; io_service_t i; (*d)->CreateInterfaceIterator(d, &q, &it); while ((i = IOIteratorNext(it))) { IOUSBInterfaceInterface300 **x = plug(i, kIOUSBInterfaceUserClientTypeID, kIOUSBInterfaceInterfaceID300); UInt8 no = 9; (*x)->GetInterfaceNumber(x, &no); if (no < 2 && !n[no]) n[no] = x; } usleep(50000); }
	if (!n[0] || !n[1]) { printf("interfaces missing\n"); return 3; }
	for (int i = 0; i < 2; i++) { CFRunLoopSourceRef r; CHECK("open interface", (*n[i])->USBInterfaceOpenSeize(n[i])); CHECK("event source", (*n[i])->CreateInterfaceAsyncEventSource(n[i], &r)); CFRunLoopAddSource(CFRunLoopGetCurrent(), r, kCFRunLoopDefaultMode); }
	int in = pipeOf(0, 1, kUSBInterrupt), din = pipeOf(0, 1, kUSBBulk), out = pipeOf(0, 0, kUSBBulk); printf("pipes: event %d data in %d data out %d\n", in, din, out);
	/* commands: the read waits first, then the command goes out, then its event comes */
	int right = 0; double most = 0; for (int k = 0; k < rounds; k++) {
		uint8_t cmd[3] = { 3, 0x0c, 0 }; IOUSBDevRequest r = { 0x20, 0, 0, 0, 3, cmd, 0 }; got = 0; memset(ev, 0, sizeof ev); CHECK("event read", (*n[0])->ReadPipeAsync(n[0], in, ev, 16, onEvent, 0));
		double a = CFAbsoluteTimeGetCurrent(); CHECK("command", (*d)->DeviceRequest(d, &r)); CFRunLoopRunInMode(kCFRunLoopDefaultMode, 2, false); a = CFAbsoluteTimeGetCurrent() - a; if (a > most) most = a;
		if (got >= 6 && ev[0] == 0x0e && ev[3] == 3 && ev[4] == 0x0c) right++; }
	printf("commands %d, right events %d, slowest %.1f ms, last length %d\n", rounds, right, most * 1000, got); if (right != rounds) bad++;
	/* a read nobody answers, aborted */
	CHECK("event read", (*n[0])->ReadPipeAsync(n[0], in, ev, 16, onEvent, 0)); usleep(100000); CHECK("abort", (*n[0])->AbortPipe(n[0], in)); CFRunLoopRunInMode(kCFRunLoopDefaultMode, 2, false); printf("aborted reads %d\n", aborted); if (aborted != 1) bad++;
	uint8_t data[64] = { 1, 0, 8, 0 }; CHECK("data out", (*n[0])->WritePipe(n[0], out, data, 12)); UInt32 len = 64; IOReturn e = (*n[0])->ReadPipeTO(n[0], din, data, &len, 200, 200); printf("data in with a time limit of 200 ms: 0x%x (a time-out is right)\n", e); (*n[0])->ClearPipeStallBothEnds(n[0], din);
	for (int alt = 1; alt < 6; alt++) { static const int sz[] = { 0, 9, 17, 25, 33, 49 }; size = sz[alt]; CHECK("setting", (*n[1])->SetAlternateInterface(n[1], alt)); UInt64 fr = 0; AbsoluteTime at; (*n[1])->GetBusFrameNumber(n[1], &fr, &at);
		static struct snd z[4]; memset(z, 0, sizeof z); t0 = CFAbsoluteTimeGetCurrent(); for (int k = 0; k < 4; k++) { z[k].in = k & 1; z[k].b = valloc(4096); memset(z[k].b, 0, 4096); z[k].at = fr + 20 + (k >> 1) * 16; sound(&z[k]); }
		while (CFAbsoluteTimeGetCurrent() < t0 + 2 && (z[0].left || z[1].left || z[2].left || z[3].left)) CFRunLoopRunInMode(kCFRunLoopDefaultMode, .05, false);
		printf("setting %d: lists of 16 ms in one second: in %d, out %d, errors %d, never ended %d\n", alt, z[1].ok + z[3].ok, z[0].ok + z[2].ok, z[0].err + z[1].err + z[2].err + z[3].err, z[0].left + z[1].left + z[2].left + z[3].left); if (z[1].ok + z[3].ok < 50 || z[0].ok + z[2].ok < 50) bad++; }
	CHECK("setting 0", (*n[1])->SetAlternateInterface(n[1], 0)); for (int i = 0; i < 2; i++) CHECK("close interface", (*n[i])->USBInterfaceClose(n[i])); CHECK("close", (*d)->USBDeviceClose(d));
	printf("%s\n", bad ? "PROBE-BAD" : "PROBE-OK"); return bad != 0;
}
