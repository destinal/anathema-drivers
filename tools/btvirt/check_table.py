#!/usr/bin/env python3
"""check_table.py [PDL]: compares btv_table.h with the packet definitions of rootcanal (Apache-2.0; only read, nothing taken from them).
PDL is its packets/hci_packets.pdl, as the argument or in the environment variable HCI_PDL (test.sh and mutants.py pass that on).
Without that file there is nothing to compare: says so and is content."""
import os, re, sys
here = os.path.dirname(os.path.abspath(__file__))
pdl = sys.argv[1] if len(sys.argv) > 1 else os.environ.get("HCI_PDL", "")
if not os.path.exists(pdl): print("no packet definitions here, table not compared"); sys.exit()
s = re.sub(r"/\*.*?\*/", "", re.sub(r"//.*", "", open(pdl).read()), flags=re.S)
def enum(n): i = s.index("enum %s " % n); return {a: int(b, 0) for a, b in re.findall(r"(\w+) = (0x[0-9A-Fa-f]+|\d+)", s[i:s.index("\n}", i)])}
ops, evs, subs, idx = enum("OpCode"), enum("EventCode"), enum("SubeventCode"), enum("OpCodeIndex")
width = {a: int(b) for a, b in re.findall(r"(?:enum|custom_field) (\w+)\s*:\s*(\d+)", s)}
def size(body):
    n, var = 0, False
    for f in re.split(r",(?![^\[{]*[\]}])", body or ""):
        f = f.strip()
        if not f: continue
        m = re.match(r"(?:(\w+)\s*:\s*)?(.+)$", f, re.S); t = m.group(2).strip(); k = 1
        if re.match(r"_(reserved|count|size)_", f): n += int(re.search(r":\s*(\d+)", f).group(1)); continue
        if f.startswith("_fixed_"):
            m = re.search(r"=\s*\w+\s*:\s*(\w+)", f); n += int(m.group(1)) if m.group(1).isdigit() else width[m.group(1)]; continue
        if f.startswith("_"): var = True; continue
        a = re.match(r"(\w+)\s*\[\s*(\w*)\s*\]", t)
        if a:
            t = a.group(1)
            if not a.group(2).isdigit(): var = True; continue
            k = int(a.group(2))
        t = t.split()[0]
        if t.isdigit(): n += k * int(t)
        elif t in width: n += k * width[t]
        elif t in bodies: a = size(bodies[t]); n += k * 8 * a[0]; var |= a[1]
        else: raise SystemExit("cannot size " + f)
    return n // 8, var
bodies = dict(re.findall(r"(?:struct|group) (\w+)\s*\{(.*?)\n\}", s, re.S))
want, ewant = {}, {}
for name, par, c, b in re.findall(r"packet (\w+)\s*:\s*(\w+)\s*\(([^)]*)\)\s*(?:\{(.*?)\n?\}|;)", s, re.S):
    o, e = re.search(r"op_code\s*=\s*(\w+)", c), re.search(r"(subevent_code|event_code)\s*=\s*(\w+)", c)
    if o and o.group(1) in ops: want.setdefault(ops[o.group(1)], {"n": o.group(1)})[par if par in ("CommandComplete", "CommandStatus") else "cmd"] = size(b)
    elif e and (e.group(2) in subs or e.group(2) in evs): ewant[(0x3e, subs[e.group(2)]) if e.group(1)[0] == "s" else (evs[e.group(2)], 0)] = size(b)
t = open(os.environ.get("TABLE") or os.path.join(here, "btv_table.h")).read(); bad = seen = missing = 0
# the description takes the unused rest of 2008/2009 as variable, and forgot the handle of 2015
odd = {0x2008, 0x2009, 0x2015}
def num(x): return sum(int(p, 0) if p.strip() != "VAR" else 256 for p in x.split("|"))
cm = re.findall(r"\{ (0x[0-9a-f]{4}), (\w+), ([^,}]+)(?:, ([^,}]+))?([^}]*)\}", t)
if len(cm) < 200: raise SystemExit("only %d commands read from the table" % len(cm))
for op, kind, pl, rl, rest in cm:
    op, pl, rl = int(op, 16), num(pl), num(rl); w = want.get(op)
    if not w: missing += 1; continue
    seen += 1; err = []; n, v = w["cmd"]
    if (pl & 255) != n and not (pl & 256 and (pl & 255) >= n) or bool(pl & 256) != v: err.append("parameters %d%s, there %d %s" % (pl & 255, "+" if pl & 256 else "", n, v))
    if (kind == "STATUS") != ("CommandComplete" not in w): err.append("answered by the other event")
    if "CommandComplete" in w:
        n, v = w["CommandComplete"]
        if (rl & 255) != n or bool(rl & 256) != v: err.append("answer %d%s, there %d %s" % (rl & 255, "+" if rl & 256 else "", n, v))
    b = re.search(r"\.bit = (\d+)", rest)
    if (int(b.group(1)) if b else 0) != idx.get(w["n"], 0): err.append("bit %s, there %s" % (b and b.group(1), idx.get(w["n"])))
    if err and op not in odd: bad += 1; print("%04x %s: %s" % (op, w["n"], "; ".join(err)))
em = re.findall(r"\{ (0x[0-9a-f]{2}), (\w+), (\d+), (\w+) \}", t)
if len(em) < 70: raise SystemExit("only %d events read from the table" % len(em))
for c, sub, mn, at in em:
    k = (int(c, 16), int(sub, 0)); w = ewant.get(k)
    if not w: missing += 1; print("event %02x/%02x is not described there" % k); continue
    seen += 1; n = w[0] + (k[0] == 0x3e)
    if n != int(mn) and not (w[1] and int(mn) >= n): bad += 1; print("event %02x/%02x: %s, there %d %s" % (k + (mn, n, w[1])))
print("%d entries compared, %d differ, %d not described there" % (seen, bad, missing)); sys.exit(bool(bad))
