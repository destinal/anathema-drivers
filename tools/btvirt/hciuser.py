#!/usr/bin/env python3
"""hciuser.py SOCK [N]: TEST TOOL, Linux, root. A real adapter of this PC (hciN), started by Linux and used by nobody, as H4 on a
unix socket, one client at a time: `bridge` and play.py then talk to a real chip without a VM. Nothing of what passes is kept or
shown. It ends when its standard input ends, at a signal, or after 5 minutes; whenever a client goes and before the end the chip is
told to stop searching and is reset, and has to have said so, before Linux gets it back. test_hciuser.py tests that."""
import ctypes, os, select, signal, socket, struct, sys, time

class End(Exception): pass
def end(*_): raise End
def cut(b):
	"""the first whole packet of b, or nothing"""
	if len(b) < 5 and not (len(b) == 4 and b[0] in (1, 3)): return b""
	k = 4 + b[3] if b[0] in (1, 3) else 5 + (b[3] | b[4] << 8)
	return b[:k] if len(b) >= k else b""
def heard(h):
	"""what the chip says; None: it is gone"""
	try: return h.recv(4096) or None
	except OSError: return None
def quiet(h):
	"""what is under way comes to its end, search off, reset. True: both answered, the reset with 'done'"""
	ok = True; t = time.time() + .3
	while select.select([h], [], [], max(0, t - time.time()))[0]:
		if heard(h) is None: return False
		if time.time() > t: break
	for op, p in ((0x200c, b"\0\0"), (0x0c03, b"")):
		t = time.time() + 3; st = None
		try: h.send(b"\1" + struct.pack("<HB", op, len(p)) + p)
		except OSError: return False                            # the chip is gone
		while st is None and time.time() < t:
			if not select.select([h], [], [], max(0, t - time.time()))[0]: break
			e = heard(h)
			if e is None: return False
			if len(e) > 6 and e[:2] == b"\4\x0e" and e[4:6] == struct.pack("<H", op): st = e[6]
		ok = ok and st is not None and (st == 0 or op != 0x0c03)
	return ok
def serve(l, h, hold):
	while True:
		r = select.select([l, h, hold], [], [])[0]
		if hold in r and not os.read(hold.fileno(), 64): return
		if h in r and heard(h) is None: return print("THE CHIP IS GONE", flush=True)   # else: nobody listens
		if l not in r: continue
		c, _ = l.accept(); buf = b""
		try:
			while True:
				r = select.select([c, h, hold], [], [])[0]
				if hold in r and not os.read(hold.fileno(), 64): return
				if h in r:
					d = heard(h)
					if d is None: return print("THE CHIP IS GONE", flush=True)
					c.sendall(d)
				if c in r:
					d = c.recv(4096)
					if not d: break
					buf += d
					while p := cut(buf): h.send(p); buf = buf[len(p):]
		except OSError: pass
		finally: c.close()
		if not quiet(h): return print("the chip did not answer when the client had gone: no more clients", flush=True)
def run(l, h, hold):
	for s in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP, signal.SIGALRM): signal.signal(s, end)
	signal.alarm(300)
	try: serve(l, h, hold)
	except End: pass
	except OSError as e: print("the chip or the client: %s" % e.strerror, flush=True)
	finally:
		for s in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP, signal.SIGALRM): signal.signal(s, signal.SIG_IGN)
		ok = quiet(h); print("ended, chip reset" if ok else "ENDED WITHOUT AN ANSWER OF THE CHIP", flush=True)
	return ok

if __name__ == "__main__":
	path, n = sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 0
	libc = ctypes.CDLL(None, use_errno=True)
	h = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_RAW | socket.SOCK_CLOEXEC, 1)
	a = struct.pack("<HHH", 31, n, 1)                               # AF_BLUETOOTH, hciN, HCI_CHANNEL_USER: only if it is off
	if libc.bind(h.fileno(), a, len(a)): sys.exit("hci%d: %s" % (n, os.strerror(ctypes.get_errno())))
	l = socket.socket(socket.AF_UNIX); l.bind(path); os.chmod(path, 0o666); l.listen(1); print("ready", flush=True)
	ok = run(l, h, sys.stdin); h.close(); print("given back", flush=True)
	sys.exit(not ok)
