#!/usr/bin/env python3
"""test_hciuser.py: whatever ends hciuser.py, in the middle of a search with results pouring in, the chip is not searching any more and was reset last"""
import os, signal, socket, sys, tempfile, threading, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__))); import hciuser
bad = 0
for how in ("input ends", "TERM", "ALRM", "client goes", "client goes, then input ends", "chip is dead", "chip goes", "chip goes, nobody there"):
	d = tempfile.mkdtemp(); a, b = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET); r, w = os.pipe()
	l = socket.socket(socket.AF_UNIX); l.bind(d + "/s"); l.listen(1); pid = os.fork()
	if not pid:
		b.close(); os.close(w); os.dup2(os.open("/dev/null", 1), 1); os._exit(0 if hciuser.run(l, a, os.fdopen(r)) else 3)
	a.close(); os.close(r); chip = dict(scan=0, last=0, resets=0, dead=how == "chip is dead", stop=False); b.settimeout(.002)
	def life():
		while not chip["stop"]:
			try: c = b.recv(300)
			except TimeoutError:
				if chip["scan"]: b.send(bytes.fromhex("043e0c0201000001020304050600c0"))
				continue
			except OSError: return
			if not c: return
			op = c[1] | c[2] << 8; chip["last"] = op
			if op == 0x200c: chip["scan"] = c[4]
			if op == 0x0c03: chip["scan"] = 0; chip["resets"] += 1
			if not chip["dead"] or op == 0x200c and c[4]: b.send(b"\4\x0e\4\1" + c[1:3] + b"\0")
	t = threading.Thread(target=life); t.start()
	s = socket.socket(socket.AF_UNIX); s.connect(d + "/s"); s.sendall(b"\1\x0c\x20\2\1"); time.sleep(.02); s.sendall(b"\1"); s.recv(300); time.sleep(.1)
	on = chip["scan"]
	if how.startswith("client goes") or how.endswith("nobody there"): s.close(); time.sleep(.6)
	mid = chip["scan"], chip["resets"]
	if how.startswith("chip goes"): chip["stop"] = True; t.join(); b.close(); how.endswith("goes") and (s.settimeout(3), all(iter(lambda: s.recv(300), b"")))
	elif how in ("TERM", "ALRM"): os.kill(pid, getattr(signal, "SIG" + how))
	else: os.close(w)
	rc = os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]); chip["stop"] = True; t.join()
	good = on == 1 and (how == "chip goes" or chip["last"] == 0x0c03 and not chip["scan"]) and rc == (3 if chip["dead"] or how.startswith("chip goes") else 0) and (not how.startswith("client") or mid == (0, 1))
	print("%-30s %s" % (how, "ok" if good else "WRONG %s rc %d" % (chip, rc))); bad += not good
	os.unlink(d + "/s"); os.rmdir(d)
sys.exit(bad > 0)
