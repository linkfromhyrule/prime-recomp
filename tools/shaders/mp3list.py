"""Renderer step 5.3, Prime 3: the list file for the app (dolphin/Data/Sys/PrimeRecomp/mp3_listgen.txt) from the enumerated
material set-ups (mp3gen.py) and the drawing settings of played scenes (mp3cap.sh).

Usage: python -I tools/shaders/mp3list.py OVER.pkl OUT RAMNAME:NAME...     (NAME: a capture, RAMNAME: the scene's RAM dump)
       python -I tools/shaders/mp3list.py OVER.pkl check RAMNAME:NAME...   each scene (first letter) against the others' list
       +NAME: a capture without logged calls: only its draws that nothing else makes, as engine draws
Lines (PhrListGen.cpp GenerateKeys): "F TYPE..." fog types, "V VTXFLAGS COMPONENTS DECL", "B BP XF" a scene's GX state,
"S VTXFLAGS PRIM FOGTYPES BASES REGISTERS" one material set-up to be written over those states, "E STATE" drawn otherwise.
Only register numbers go in, no assets or code (CLAUDE.md). Still git-ignored: all its inputs are under extract/.
"""
import collections, pickle, struct, sys
from multiprocessing import Pool
sys.path.insert(0, "C:/phr/tools/shaders"); sys.dont_write_bytecode = True
import mp3run as R, mp3gen as G
HEADER = "H phrlistgen 4 bp 1024 xf 16736 decl 244 uid 8"
FEW = 4  # a combination of flags and mode seen with this many kinds of material or fewer is only used for those
GX_FOG = {0: 0, 1: 2, 2: 4, 3: 5}
FIXED = {"z": (0, 0x40), "bl": (0, 0x41), "da": (0, 0x42), "pe": (0, 0x43), "at": (0, 0xF3), "iref": (0, 0x27), "nch": (1, 0x1009)}
ALL = {0: 0xFFFFFF, 1: 0xFFFFFFFF}


def canon(regs):
    """{field: (value, known bits)} of a draw's registers [((kind, register), value, known)]: only what reaches a pipeline"""
    d = {k: (v, kn) for k, v, kn in regs}; r = {}
    def get(k, sh, m): v, kn = d.get(k, (0, 0)); return v >> sh & m, kn >> sh & m
    g = d[0, 0]; n, gens, ind = (g[0] >> 10 & 15) + 1, g[0] & 15, g[0] >> 16 & 7
    r["gm"] = g[0] & 0x7FFFF, g[1] & 0x7FFFF
    for k, a in FIXED.items(): r[k] = d.get(a, (0, 0))
    if not ind: del r["iref"]
    for i in range(n):
        cc, ac = get((0, 0xC0 + 2 * i), 0, 0xFFFFFF), get((0, 0xC1 + 2 * i), 0, 0xFFFFFF); r[f"cc{i}"], r[f"ac{i}"] = cc, ac
        ci, ai = [cc[0] >> s & 15 for s in (0, 4, 8, 12)], [ac[0] >> s & 7 for s in (4, 7, 10, 13)]
        ras = 10 in ci or 11 in ci or 5 in ai
        # (the shader key keeps the coordinate and the enable bit of a stage that does not sample, and the map of an enabled one)
        v, kn = get((0, 0x28 + i // 2), 12 * (i & 1), 0x3FF); m = 0x78 | (7 if v & 0x40 else 0) | (0x380 if ras else 0); r[f"or{i}"] = v & m, kn & m
        m = (31 if 14 in ci else 0) | (0x3E0 if 6 in ai else 0); v, kn = get((0, 0xF6 + i // 2), 14 if i & 1 else 4, 0x3FF); r[f"ks{i}"] = v & m, kn & m
        if ind: r[f"in{i}"] = d.get((0, 0x10 + i), (0, 0))
    for j in range(8): r[f"sw{j}"] = get((0, 0xF6 + j), 0, 15)
    for i in range(gens): r[f"tg{i}"], r[f"pt{i}"] = d.get((1, 0x1040 + i), (0, 0)), d.get((1, 0x1050 + i), (0, 0))
    r["pe"] = r["pe"][0] & 0x47, r["pe"][1] & 0x47; r["at"] = r["at"][0] & 0xFF0000, r["at"][1] & 0xFF0000
    if r["bl"][1] >> 4 & 1 and not r["bl"][0] >> 4 & 1: del r["da"]  # no alpha writes: destination alpha does not count
    else: r["da"] = r["da"][0] & 0x100, r["da"][1] & 0x100
    return tuple(sorted(r.items()))


STAGE = ("cc", "ac", "or", "ks", "in", "tg", "pt")
def full(s):
    """The same of a drawn state, all bits known, plus its fog"""
    prim, comp, decl, bp, xf = s
    c = {k: v for k, (v, _) in canon([((0, r), bp[r] & 0xFFFFFF, ALL[0]) for r in range(256)] + [((1, 0x1000 + i), v, ALL[1]) for i, v in enumerate(xf)])}
    c.setdefault("da", 0)
    if bp[0x43] & 7 != 1: c["da"] = 0  # (no alpha in the frame buffer)
    f = bp[0xF1] >> 21 & 7; c["fog"], c["fog2"] = f, (bp[0xE8] >> 10 & 1, bp[0xF1] >> 20 & 1) if f else 0; c["ztex"] = bp[0xF5] >> 2 & 3
    return c


def context(c, o):
    """What a drawn state c holds beyond the set-up o: the scene's part"""
    o = dict(o); return tuple((k, v & ~o.get(k, (0, 0))[1] if isinstance(v, int) else v) for k, v in sorted(c.items()) if k[:2] not in STAGE)


def combine(o, ctx):
    r = {k: v | (dict(ctx).get(k, 0) & ~kn) for k, (v, kn) in o}
    for k, v in ctx:
        if k != "da" or "da" in dict(o): r.setdefault(k, v)
    if r.get("pe", 0) & 7 != 1: r.pop("da", None)
    return tuple(sorted(r.items()))


def scene(a):
    """One capture: {pipeline line: {(combination, material kind, context, set-up)}}, the states, the key of each, each state's
    vertex flags"""
    ram, n = a.split(":"); w = G.Runner(ram); M = pickle.load(open(R.X + "mats.pkl", "rb"))
    w.find_bases([v[1:4] for v in M.values()], sorted(G.combos()))
    P = R.drawn_states(R.X + n + ".txt"); F = {q: full(s) for q, s in P.items()}; keys = {}; pipes = collections.defaultdict(list)
    for i, l in enumerate(x for x in open(R.X + n + ".txt") if x[0] in "PX"): keys[i + 1] = l[0] == "P" and (l.split()[1], " ".join(l.split()[3:]))
    for l in open(R.X + n + "_gpu.txt"):
        q = int(l.rsplit(" ", 1)[1]); i = int(l.split()[0])
        if q and q not in pipes[i]: pipes[i].append(q)
    out = collections.defaultdict(set); cache = {}; bad = collections.Counter()
    for l in open(R.X + n + "_cpu.txt"):
        f = l.split()
        if len(f) < 19 or len(f[18]) != 66 or int(f[2]) not in pipes: continue
        fl, mode, rec, sl, ps = R.parse_key(f[15:]); cb = G.combo_of(f[15], mode); key = cb, rec[:0x34], sl[4:], tuple(f[19:])
        if key not in cache:
            try: cache[key] = [canon(d) for d in w.overlays((rec, sl, ps), cb)]
            except Exception as e: cache[key] = (); bad[repr(e)[:60]] += 1
        for o in cache[key]:
            for q in pipes[int(f[2])]:
                if all(F[q].get(k, 0) & kn == v & kn for k, (v, kn) in o): out[q].add((cb, G.kind_of(rec), context(F[q], o), o))
    return n, dict(out), P, keys, bad


def build(scenes, S, cs, res, C):
    """{(vertex flags, set-up): {(context, fog types)}} for every disc material under what these scenes drew"""
    obs = collections.defaultdict(lambda: (set(), set())); L = {}
    for s in scenes:
        for ex in s[1].values():
            for cb, kind, ctx, o in ex: obs[cb][0].add(ctx); obs[cb][1].add(kind)
    for j, cb in enumerate(cs):
        if cb not in obs: continue
        ctxs, kinds = obs[cb]; vtx = {v for v, _ in kinds}
        for i, o in res.items():
            kind = G.kind_of(S[i][1][1])
            if j not in o or kind[0] not in vtx or len(kinds) <= FEW and kind not in kinds: continue
            fogs = {GX_FOG[f] for f in S[i][1][4] if f}
            for d in o[j]:
                if d not in C: C[d] = canon(d)
                e = L.setdefault((kind[0], C[d]), {})
                for c in ctxs: e.setdefault(c, set()).update((fogs or {2}) if dict(c)["fog"] else {0})
    return L


def pipelines(L):
    out = set()
    for (v, o), e in L.items():
        for c, fogs in e.items():
            t = dict(combine(o, c))
            for f in fogs: t["fog"] = f; out.add((v, tuple(sorted(t.items()))))
    return out


def made(scenes, L):
    """Of the scenes' pipelines drawn from materials: (those in the list, all); as {(scene, line)}"""
    E = pipelines(L); a, b = {}, {}
    for s in scenes:
        for q, ex in s[1].items():
            T = {(kind[0], combine(o, ctx)) for cb, kind, ctx, o in ex}; b[s[0], q] = s[3][q] and s[3][q][0]
            if T & E: a[s[0], q] = b[s[0], q]
    return a, b


def registers(o):
    """The set-up as text: "RR:VVVVVV" or "RR:VVVVVV:MASK" (BP), "xRR:..." (XF 0x1000 + RR)"""
    d = {}
    def put(k, sh, v, kn): a, b = d.get(k, (0, 0)); d[k] = a | v << sh, b | kn << sh
    for k, (v, kn) in o:
        t, i = k[:2], int(k[2:] or 0) if k[2:].isdigit() else 0
        if k == "gm": put((0, 0), 0, v, kn); put((1, 0x103F), 0, v & 15, 15)
        elif k in FIXED: put(FIXED[k], 0, v, kn)
        elif t == "cc": put((0, 0xC0 + 2 * i), 0, v, kn)
        elif t == "ac": put((0, 0xC1 + 2 * i), 0, v, kn)
        elif t == "or": put((0, 0x28 + i // 2), 12 * (i & 1), v, kn)
        elif t == "ks": put((0, 0xF6 + i // 2), 14 if i & 1 else 4, v, kn)
        elif t == "in": put((0, 0x10 + i), 0, v, kn)
        elif t == "sw": put((0, 0xF6 + i), 0, v, kn)
        elif t == "tg": put((1, 0x1040 + i), 0, v, kn)
        elif t == "pt": put((1, 0x1050 + i), 0, v, kn)
        else: raise KeyError(k)
    return ",".join(("x" if k[0] else "") + "%x:%x" % (k[1] & 0xFF, v) + (":%x" % kn if kn != ALL[k[0]] else "") for k, (v, kn) in sorted(d.items()) if kn)


def base_line(state, ctx):
    """A scene's state as text. It is taken from a draw, whose material set some bits itself: those hold the scene's value here
    (0 where no set-up leaves them to the scene), not that material's."""
    bp, xf = (list(struct.unpack("<%dI" % (len(h) // 8), bytes.fromhex(h))) for h in state)
    for k, v in ctx:
        if k == "gm": bp[0] = bp[0] & ~0x7FFFF | v
        elif k == "nch": xf[9] = v
        elif k == "pe": bp[0x43] = bp[0x43] & ~0x47 | v
        elif k == "at": bp[0xF3] = bp[0xF3] & ~0xFF0000 | v
        elif k == "da": bp[0x42] = bp[0x42] & ~0x100 | v
        elif k in FIXED: bp[FIXED[k][1]] = v
        elif k[:2] == "sw": bp[0xF6 + int(k[2:])] = bp[0xF6 + int(k[2:])] & ~15 | v
    return " ".join(struct.pack("<%dI" % len(a), *a).hex() for a in (bp, xf))


def leftovers(o):
    """A set-up without textures leaves the first stage's order as the draw before it had it, and the shader key keeps it: one
    set-up for each of the values seen in play"""
    d = dict(o); v, kn = d["or0"]
    if kn & 0x78: return [o]
    return [tuple(sorted({**d, "or0": (v | x, kn | 0x7F)}.items())) for x in (0, 0x40, 0x48)]


def main():
    plain = [a[1:] for a in sys.argv[3:] if a[0] == "+"]; sys.argv = [a for a in sys.argv if a[0] != "+"]
    S, cs, res, _ = pickle.load(open(sys.argv[1], "rb")); C = {}
    M = pickle.load(open(R.X + "mats.pkl", "rb")); S = [(k, M[k]) for k, v in S]  # (the fog modes may be newer than the enumeration)
    with Pool(min(len(sys.argv) - 3, 20)) as p: scenes = p.map(scene, sys.argv[3:], 1)
    for s in scenes: print(s[0], "pipelines", len(s[2]), "from materials", len(s[1]), dict(s[4]) or "")
    if sys.argv[2] == "check":
        for g in sorted({s[0][0] for s in scenes}):
            a, b = made([s for s in scenes if s[0][0] == g], build([s for s in scenes if s[0][0] != g], S, cs, res, C))
            print(g, "from the other scenes' list: %d of %d material pipelines" % (len(set(a.values())), len(set(b.values()))))
        return
    L = build(scenes, S, cs, res, C); a, b = made(scenes, L); lines = ["F 0 2 4 5"]
    # vertex formats: the one most drawn with each vertex flags value
    V = collections.defaultdict(collections.Counter)
    for s in scenes:
        for q, ex in s[1].items():
            for cb, kind, ctx, o in ex: V[kind[0]][s[2][q][:3]] += 1
    prim = {v: c.most_common(1)[0][0][0] for v, c in V.items()}
    for v, c in sorted(V.items()): lines.append("V %s %x %s" % (v, *c.most_common(1)[0][0][1:])); print("vertex flags", v, [("%x" % k[1], n) for k, n in c.most_common(4)])
    bases = {}
    for s in scenes:
        for q, ex in s[1].items():
            for cb, kind, ctx, o in ex: bases.setdefault(ctx, s[3][q][1].split()[3:])
    used = sorted({c for e in L.values() for c in e}); num = {c: i for i, c in enumerate(used)}
    lines += ["B " + base_line(bases[c], c) for c in used]
    for (v, o), e in sorted(L.items()):
        by = collections.defaultdict(list)
        for c, fogs in e.items(): by[tuple(sorted(fogs))].append(num[c])
        for fogs, cc in sorted(by.items()):
            for w in leftovers(o): lines.append("S %s %d %s %s %s" % (v, prim[v], ",".join(map(str, fogs)), ",".join(map(str, sorted(cc))), registers(w)))
    engine = {}
    for s in scenes:
        for q, k in s[3].items():
            if k and k[0] not in set(a.values()): engine.setdefault(k[0], k[1])
    # plain captures (no logged calls): what neither the set-ups nor the engine's draws so far make
    E = pipelines(L); known = {(s[2][q][:3], tuple(sorted(full(s[2][q]).items()))) for s in scenes for q, k in s[3].items() if k}
    vtx = collections.defaultdict(list)
    for v, c in V.items(): vtx[c.most_common(1)[0][0]].append(v)
    for n in plain:
        P = R.drawn_states(R.X + n + ".txt")
        for i, l in enumerate(x for x in open(R.X + n + ".txt") if x[0] in "PX"):
            p = P[i + 1]; c = tuple(sorted(full(p).items())); k = (2 if p[0] == 3 else p[0], *p[1:3]), c  # (3: strips, the same pipelines as 2)
            if l[0] == "P" and k not in known and not any((v, c) in E for v in vtx.get(k[0], ())): known.add(k); engine[l.split()[1]] = " ".join(l.split()[3:])
    lines += ["E " + t for t in sorted(engine.values())]
    open(sys.argv[2], "w", newline="\n").write("\n".join([HEADER] + lines + ["Z %d" % len(lines)]) + "\n")
    print("set-ups", len(L), "contexts", len(used), "pipelines", len(pipelines(L)), "engine", len(engine), "lines", len(lines))


if __name__ == "__main__": main()
