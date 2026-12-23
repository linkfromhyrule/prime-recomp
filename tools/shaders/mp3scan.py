"""Prime 3's Scan Visor probe out of a RAM dump (savram.py): the 32x32 target numbers around the reticle, the target list and what the
game's own choice (FUN_8017fb9c) makes of it. usage: python -I tools/shaders/mp3scan.py extract/ram/NAME   (NAME_mem1/2.bin)
Notes: notes/2026-12-16-scan-shelbug.md. Output is game state: do not commit it."""
import struct, sys
from collections import Counter
m1, m2 = (open(sys.argv[1] + "_mem%d.bin" % i, "rb").read() for i in (1, 2))
def at(a, n):
    b, o = (m1, a - 0x80000000) if a < 0x90000000 else (m2, a - 0x90000000)
    return b[o:o + n]
def W(a): return struct.unpack(">I", at(a, 4))[0]
def F(a): return struct.unpack(">f", at(a, 4))[0]
def ok(a): return 0x80000000 <= a < 0x81800000 or 0x90000000 <= a < 0x94000000
pl = None
for o in range(0, len(m1) - 16, 4):
    a, b, c, d = struct.unpack_from(">4I", m1, o)
    if ok(a) and a % 32 == 0 and b == a + 0x400 and c == a + 0x800 and d == a + 0xC00:
        l = W(0x80000000 + o - 0x35B8 + 0x285C) if o > 0x35B8 else 0
        if not ok(l) or not ok(l + 0x14) or W(l + 0x14) > 62: continue
        pl = 0x80000000 + o - 0x35B8; print("player %08x buffers %08x" % (pl, a)); break
if pl is None: sys.exit("no player found")
ids, z = at(W(pl + 0x35B8), 1024), [at(W(pl + 0x35B8 + 4 * i), 1024) for i in (1, 2, 3)]
# (A8 is stored in 8x4 blocks; the game reads it as a plain byte row order: its weights are for pixel = x + 32 y of the buffer)
def tile(b): return [[b[(y // 4 * 4 + x // 8) * 32 + y % 4 * 8 + x % 8] for x in range(32)] for y in range(32)]
T = tile(ids)
print("picture (numbers, . = 0):")
for r in T: print(" ".join(" ." if v == 0 else "%2d" % (v >> 2) for v in r))
print("raw values", Counter(ids).most_common(12), "not a multiple of 4:", sum(v & 3 != 0 for v in ids))
lst = W(pl + 0x285C); n = W(lst + 0x14); print("target list %08x: %d entries; current %08x, seconds %.2f" % (lst, n, W(lst), F(lst + 0xC)))
# object list: uid -> pointer, found by the id stored at +8 of objects of plausible shape
want = {W(lst + 0x18 + 12 * i): i + 2 for i in range(n)}; obj = {}
for o in range(0, len(m1) - 0x160, 4):
    u = struct.unpack_from(">I", m1, o + 8)[0]
    if u in want and u not in obj and 0x80560000 <= struct.unpack_from(">I", m1, o)[0] < 0x81800000 and struct.unpack_from(">I", m1, o + 0x78)[0] & 0x80 and struct.unpack_from(">I", m1, o + 0x38)[0] >> 8 & 2: obj[u] = 0x80000000 + o
cnt = Counter(v >> 2 for v in ids)
for u, k in want.items():
    a = obj.get(u); w = 0
    for i, v in enumerate(ids):
        if v >> 2 != k: continue
        y, x = divmod(i, 32)
        f = lambda t: (2 if 8 < t < 24 else 1) + (100 if 12 < t < 20 else 0) + (200 if t == 16 else 0)
        w += f(x) * f(y) + 1
    nm = b""
    if a and ok(W(a + 0x10)): nm = at(W(a + 0x10), 40).split(b"\0")[0]
    print("no %2d uid %08x obj %s vt %s prio %s pixels %4d weight %7d  %s" % (k, u, "%08x" % a if a else "?", "%08x" % W(a) if a else "?", struct.unpack(">i", at(a + 0x148, 4))[0] if a else "?", cnt[k], w, nm))
