"""Renderer step 5.3, Prime 3: every distinct disc material (mp3mats.py) through the game's set-up code (mp3run.py) under the
model flags and engine modes seen in play. Output: pickle of the register settings ("overlays") each draw makes, with the
bits the set-up leaves to the scene marked.

Usage: python -I tools/shaders/mp3gen.py run MATS.pkl OUT.pkl [RAMNAME]
Game-derived data: extract/ only.
"""
import collections, glob, os, pickle, random, struct, sys
sys.path.insert(0, "C:/phr/tools/shaders"); sys.dont_write_bytecode = True
import mp3run as R
from multiprocessing import Pool
STATE = ((0x805C8000, 0x8000), (0x8066B000, 0x5000), (0x805F6580, 0x600))  # the engine's and GX's own state: put back before each run


def mode_of(m):
    """The 33 logged bytes with only what the set-up reads: shadow pass, the three switches of 8034cad8, the alpha buffer type
    and that buffer's state (the others' do not reach the GPU, nor does the constant write value)"""
    a = bytearray(13); t = m[20]; a[0] = t
    if t < 4: a[1 + 3 * t:3 + 3 * t] = m[21 + 3 * t:23 + 3 * t]
    return (bytes([0, 0, 1]) + bytes(17) if m[2] else bytes(12) + m[12:15] + bytes(5)) + bytes(a)


def combo_of(flags, mode):
    """Logged model flags (hex) and mode bytes -> (flags word 4..8, colour class, mode)"""
    return flags[8:16], "white" if flags[32:40] == "ffffffff" else "opaque" if flags[38:40] == "ff" else "clear", mode_of(mode)


def combos():
    """{combination seen in the logged calls: {(vertex flags, header and pass mask) of the materials drawn with it}}"""
    out = collections.defaultdict(set)
    for p in glob.glob(R.X + "*_cpu.txt"):
        for l in open(p):
            f = l.split()
            if len(f) < 19 or len(f[18]) != 66: continue
            out[combo_of(f[15], bytes.fromhex(f[18]))].add(kind_of(bytes.fromhex(f[16])))
    return dict(out)


def kind_of(rec): return rec[4:8].hex(), int.from_bytes(rec[0x10:0x14], "big") & ~7


def flags_bytes(word, colour):
    return bytes.fromhex("3f800000" + word + "00000000" * 2 + {"white": "ffffffff", "opaque": "808080ff", "clear": "80808080"}[colour] + "43300000")


def relevant(bp, xf):
    """The registers of a draw that can reach a pipeline: {(0 BP / 1 XF, register): value}"""
    g = bp.get(0)
    if g is None: return None
    n, gens, ind = (g >> 10 & 15) + 1, g & 15, g >> 16 & 7
    regs = [0, 0x40, 0x41, 0x42, 0x43, 0xF3] + ([0x27] + [0x10 + i for i in range(n)] if ind else [])
    regs += [0x28 + i for i in range((n + 1) // 2)] + [0xC0 + i for i in range(2 * n)] + [0xF6 + i for i in range(8)]
    o = {(0, r): bp[r] for r in regs if r in bp}
    for r in (0x1008, 0x1009, 0x100E, 0x100F, 0x1010, 0x1011, 0x1012, 0x103F, *range(0x1040, 0x1040 + gens), *range(0x1050, 0x1050 + gens)):
        if r in xf: o[1, r] = xf[r]
    return o


class Runner:
    def __init__(self, ram):
        self.m = R.machine(ram); self.ram = ram; self.bases = [self.snap()]

    def snap(self): return [self.m.bytes_at(a, n) for a, n in STATE], dict(self.m.gx.bp), dict(self.m.gx.xf)

    def back(self, b):
        for (a, n), d in zip(STATE, b[0]): self.m.put(a, d)
        self.m.gx.bp, self.m.gx.xf = dict(b[1]), dict(b[2]); self.m.gx.buf.clear(); self.m.gx.mask = 0xFFFFFF

    def once(self, mat, combo):
        return [relevant(bp, xf) for bp, xf, cp in R.run(self.m, flags_bytes(*combo[:2]), R.put_set(self.m, *mat), combo[2])]

    def find_bases(self, mats, cs, tries=500):
        """Starting states that between them differ in every register bit that ever differs"""
        rnd = random.Random(5); pool = []
        for _ in range(tries):
            try: self.once(rnd.choice(mats), rnd.choice(cs))
            except Exception: self.m = R.machine(self.ram); continue
            pool.append(self.snap())
        pool = pool[60:]
        def bits(s): return {(k, r): v for k, d in ((0, s[1]), (1, s[2])) for r, v in d.items()}
        B = [bits(s) for s in pool]; want = {}
        for b in B:
            for r, v in b.items():
                a, o = want.get(r, (v, v)); want[r] = (a & v, o | v)
        need = {(r, i) for r, (a, o) in want.items() for i in range(32) if (a ^ o) >> i & 1}
        chosen = [0]; have = set()
        while True:
            left = need - have
            if not left: break
            best = max(range(len(B)), key=lambda j: sum((B[j].get(r, 0) ^ B[chosen[0]].get(r, 0)) >> i & 1 for r, i in left))
            new = {(r, i) for r, i in left if (B[best].get(r, 0) ^ B[chosen[0]].get(r, 0)) >> i & 1}
            if not new: break
            have |= new; chosen.append(best)
        self.bases = [self.vary(pool[j], k) for k, j in enumerate(chosen)]
        return len(need)

    def vary(self, b, k):
        """Base state k with the scene's own settings changed: culling, alpha writes, swap tables (no material sets them all)"""
        self.back(b); m = self.m; G, C = 0x805F6580, 0x805CEEB0
        sw = [v ^ 15 * (k & 1) for v in (4, 14, 0, 12, 5, 10, 10, 15)]
        def change(reg, addrs, keep, v):
            for a in addrs: m.wr(a, m.rd(a, 4) & (0xFF000000 | keep) | v, 4)
            if reg in m.gx.bp: m.gx.bp[reg] = m.gx.bp[reg] & keep | v
        change(0, [G + 0x254], 0xFFFFFF ^ 0xC000, (k % 3) << 14)
        change(0x41, [G + 0x220, C], 0xFFFFFF ^ 0x1C, (k * 5 % 8) << 2)
        dst = k // 2 % 2; m.wr(0x805CEA64, dst, 1); m.wr(0x805CEA65, 0x55 << dst, 1); change(0x42, [G + 0x224], 0, dst << 8 | 0x55 << dst)
        for i in range(8): change(0xF6 + i, [G + 0x200 + 4 * i, C + 8 * (9 + i)], 0xFFFFF0, sw[i])
        return self.snap()

    def overlays(self, mat, combo):
        """[((kind, register), value, known bits) ...] per draw"""
        res = []
        for b in self.bases:
            self.back(b); res.append(self.once(mat, combo))
        if len({len(x) for x in res}) != 1: raise ValueError("the number of draws varies")
        out = []
        for ds in zip(*res):
            if None in ds: continue
            o = []
            for k in sorted(set().union(*ds)):
                # (missing: not written since the RAM dump, as it already held what the run set: says nothing)
                vs = [d[k] for d in ds if k in d]
                diff = 0
                for v in vs: diff |= v ^ vs[0]
                kn = ~diff & (0xFFFFFF if k[0] == 0 else 0xFFFFFFFF)
                if kn: o.append((k, vs[0] & kn, kn))
            out.append(tuple(o))
        return tuple(out)


W = None
def init(ram, mats, cs, use):
    global W
    W = Runner(ram); W.need = W.find_bases(mats, cs); W.mats, W.cs, W.use = mats, cs, use


def work(i):
    out = {}; err = collections.Counter()
    for j, c in enumerate(W.cs):
        if not W.use[i][j]: continue
        try: out[j] = W.overlays(W.mats[i], c)
        except Exception as e: err[repr(e)[:80]] += 1
    return i, out, err, (W.need, len(W.bases))


def main():
    M = pickle.load(open(sys.argv[2], "rb")); ram = sys.argv[4] if len(sys.argv) > 4 else "mp3"
    S = list(M.items()); seen = combos(); cs = sorted(seen); mats = [v[1:4] for k, v in S]
    use = [[kind_of(m[0])[0] in {v for v, h in seen[c]} for c in cs] for m in mats]  # the vertex flags that combination is drawn with
    print(len(S), "materials,", len(cs), "flag and mode combinations,", sum(map(sum, use)), "runs", flush=True)
    res = {}; errs = collections.Counter()
    with Pool(max(1, (os.cpu_count() or 4) - 2), init, (ram, mats, cs, use)) as p:
        for n, (i, out, err, info) in enumerate(p.imap_unordered(work, range(len(S)), 4)):
            if n == 0: print("bits, bases", info, flush=True)
            res[i] = out; errs += err
            if n % 400 == 0: print(n, flush=True)
    print("errors", errs.most_common(6))
    pickle.dump((S, cs, res, seen), open(sys.argv[3], "wb"))
    print("distinct draws", len({d for o in res.values() for ds in o.values() for d in ds}))


if __name__ == "__main__": main()
