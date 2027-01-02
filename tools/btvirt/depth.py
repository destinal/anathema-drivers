#!/usr/bin/env python3
"""depth.py OBJECT.o LIMIT: the deepest stack of the btv_* calls, from clang -fstack-usage and the calls in the object. It runs in the kernel."""
import re,subprocess,sys
o=sys.argv[1]; su={}
for l in open(o[:-1]+"su"): a=l.split("\t"); su[a[0].split(":")[-1]]=int(a[1])
g={};f=last=None
for l in subprocess.run(["objdump","-dr",o],capture_output=True,text=True).stdout.splitlines():
    m=re.match(r"[0-9a-f]+ <(.+)>:",l)
    if m: f=m[1]; g[f]=set(); continue
    r=re.search(r"R_X86_64_\w+\s+([\w.]+)",l)
    if r: g[f].discard(last); last=None      # not linked yet: the line before named whatever comes next in the file
    m=r or re.search(r"\b(?:call|jmp)\s+[0-9a-f]+ <([^>+]+)>",l)
    if m and m[1]!=f:
        if not r: last=m[1] if m[1] not in g[f] else None
        g[f].add(m[1])
    elif not r: last=None
def d(f,seen=()):
    if f in seen: return (10**6,["LOOP "+f])
    r=max((d(c,seen+(f,)) for c in g.get(f,()) if c in su),default=(0,[]))
    return (su[f]+8+r[0],[f"{f}:{su[f]}"]+r[1])
most = max(d(f) for f in g if f in su and f.startswith("btv_"))
print("deepest stack %d bytes: %s" % (most[0], " ".join(most[1]))); sys.exit(most[0] >= int(sys.argv[2]))
