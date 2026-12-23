"""Renderer step 5.3: what a PHR_LISTGEN_CAPTURE file (format 4) says about the list it was made with.
Usage: python -I tools/shaders/capstat.py CAPTURE [PCLIST|CAPTURE ...]
Prints drawn / listed over the order of appearance, and for the pipelines that were not listed how they differ from the
nearest one of the other files (hex key lists or captures). Game-derived data: outputs under extract/ only."""
import collections, sys
sys.path.insert(0, "C:/phr/tools/shaders")
import uidconv as c

rows = [l.split() for l in open(sys.argv[1]) if l.endswith("\n")]
p = [w for w in rows if w[0] == "P" and len(w) == 8]
print(collections.Counter(w[0] for w in rows), "listed", sum(w[2] == "1" for w in p), "of", len(p))
n = max(1, len(p) // 10)
print("listed / drawn by order:", " ".join(f"{sum(w[2] == '1' for w in p[i:i + n])}/{len(p[i:i + n])}" for i in range(0, len(p), n)))
if len(sys.argv) > 2:
    pc = {}
    for f in sys.argv[2:]:
        pc.update((c.key(u), u) for u in c.load_pc(f))
    miss = [c.normalise(c.decode(bytes.fromhex(w[1]))) for w in p if w[2] == "0"]
    print("unlisted but in the other files:", sum(c.key(u) in pc for u in miss), "of", len(miss))
    names = list(miss[0]); d, k = collections.Counter(), collections.Counter()
    for u in miss:
        a = c.key(u)
        b = min(pc, key=lambda b: sum(x != y for x, y in zip(a, b)))
        diff = [(n, y, x) for n, x, y in zip(names, a, b) if x != y]
        k[min(len(diff), 10)] += 1
        d[" ".join(n + ("" if n == "decl" else f":{y}->{x}") for n, y, x in diff)[:170]] += 1
    print("fields different from the nearest:", sorted(k.items()))
    for t, n in d.most_common(30):
        print(n, t)
