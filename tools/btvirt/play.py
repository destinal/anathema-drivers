#!/usr/bin/env python3
"""play.py SOCK [TABLE]: sends the start sequence of the real service (the table in test_btv.c) over H4 to SOCK, one command at a
time, and says like the service would whether it could live with the answers. TEST TOOL. Exit 0 = it could"""
import os, re, socket, struct, sys, time, collections
table = open(sys.argv[2] if len(sys.argv) > 2 else os.path.dirname(os.path.abspath(__file__)) + "/test_btv.c").read()
table = table[table.index("} start[] = {"):]; table = table[:table.index("\n};")]
start = [(int(a, 16), bytes.fromhex(b), int(c or 0)) for a, b, c in re.findall(r'\{ 0x([0-9a-f]{4}), "([0-9a-f]*)"(?:, (\d))? \}', table)]
assert len(start) > 40
s = socket.socket(socket.AF_UNIX); s.settimeout(10); s.connect(sys.argv[1]); f = s.makefile("rb")
orphans = 0; refused = []; ev = collections.Counter()
def event():
	k = f.read(1)
	if k in (b"\2",): h = f.read(4); f.read(h[2] | h[3] << 8); return None
	assert k == b"\4", k
	e = f.read(2); return e + f.read(e[1])
def do(op, p):
	global orphans
	if op == 0x0c13: p = p.ljust(248, b"\0")
	if op == 0x0c52: p = p.ljust(241, b"\0")
	s.sendall(b"\1" + struct.pack("<HB", op, len(p)) + p)
	while True:
		e = event()
		if not e: continue
		if e[0] in (0x0e, 0x0f):
			o, st = (e[3] | e[4] << 8, e[5]) if e[0] == 0x0e else (e[4] | e[5] << 8, e[2])
			if o == op: return st
			orphans += 1
		else: ev[e[0]] += 1
t = time.time()
for op, p, st in start:
	got = do(op, p)
	if got and got != st: refused.append("%04x: %02x" % (op, got))
ms = (time.time() - t) * 1000; s.settimeout(3); end = time.time() + 3
try:
	while time.time() < end:
		e = event()
		if e and e[0] in (0x0e, 0x0f): orphans += 1
		elif e: ev[e[0]] += 1
except TimeoutError: pass
ok = not orphans and "200c: 12" not in refused
print("start in %d ms, %d answers nobody asked for, refused: %s, search results in 3 s: %d -> %s" % (ms, orphans, ", ".join(refused) or "none", ev[0x3e], "the service goes on" if ok else "THE SERVICE WOULD END"))
sys.exit(not ok)
