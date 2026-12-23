"""Static call map of one game DOL: which functions call the given ones (game-derived output: not into git).
Usage: python -I tools/shaders/callscan.py MP3 LO HI        functions in LO..HI (hex): size, callers, what they call
"""
import bisect, collections, struct, sys
g, lo, hi = sys.argv[1], int(sys.argv[2], 16), int(sys.argv[3], 16)
R = "C:/phr/extract/"
d = open(R + f"files/rs5{g.lower()}_p.dol", "rb").read()
off = struct.unpack(">18I", d[:0x48]); adr = struct.unpack(">18I", d[0x48:0x90]); siz = struct.unpack(">18I", d[0x90:0xD8])
fn, name = {}, {}
for l in open(R + f"symbols/{g}_ghidra_functions.txt"):
    a, s, n = l.split(None, 2); fn[int(a, 16)] = int(s); name[int(a, 16)] = n.strip()
for l in open(R + f"symbols/{g}_symbols.txt"):
    p = l.split()
    if len(p) > 2 and p[1] == "func": name[int(p[0], 16)] = p[-1] if "__" in p[2] else p[2]
st = sorted(fn)
def owner(a):
    i = bisect.bisect_right(st, a) - 1
    return st[i] if i >= 0 else None
calls, callers = collections.defaultdict(collections.Counter), collections.defaultdict(collections.Counter)
for i in range(7):
    for k in range(0, siz[i] - 3, 4):
        w = struct.unpack_from(">I", d, off[i] + k)[0]; a = adr[i] + k
        if w >> 26 == 18 and w & 3 == 1:
            t = w & 0x3FFFFFC; t = a + (t - (1 << 26) if t >> 25 else t); o = owner(a)
            calls[o][t] += 1; callers[t][o] += 1
nm = lambda a: name.get(a, "%08x" % a).replace("FUN_", "")
for a in st:
    if lo <= a < hi:
        print("%08x %5d %s" % (a, fn[a], nm(a)))
        print("      from", ", ".join(nm(c) for c in list(callers[a])[:6]) or "-", "(%d)" % len(callers[a]))
        print("      to  ", ", ".join(nm(c) + ("x%d" % n if n > 1 else "") for c, n in calls[a].items())[:420])
