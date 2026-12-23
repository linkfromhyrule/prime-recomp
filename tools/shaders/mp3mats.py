"""Renderer step 5.3, Prime 3: the materials of the models and areas on the disc as the game's loader leaves them,
one per distinct structure.

Usage: python -I tools/shaders/mp3mats.py OUT PAK...      (PAKs read only; OUT is game-derived: under extract/ only)
A Prime 3 material (CMDL version 5, MREA version 0x1E): u32 size, then 7 words (flags ...), then tagged parts until "END ":
"PASS" size type flags texture(8) uv-size uv..., "CLR " type colour, "INT " type value.
"""
import collections, struct, sys, traceback
sys.path[:0] = ["C:/phr/tools/shaders", "C:/phb/mapdata/tools"]; sys.dont_write_bytecode = True
import pak3
U = struct.unpack_from


def lzo_pieces(d, usize):
    out = bytearray(); q = 0
    while len(out) < usize:
        n = U(">h", d, q)[0]; q += 2
        if n < 0: out += d[q:q - n]; q -= n
        else: out += pak3.lzo1x_decompress(d[q:q + n], min(0x4000, usize - len(out))); q += n
    return bytes(out)


def head(P, aid, want):
    """The first `want` bytes at least of a packed resource (only the CMPD blocks needed)."""
    comp, t, size, off = P.res[aid]; P.f.seek(off); d = P.f.read(size)
    if not comp: return d
    assert d[:4] == b"CMPD"
    nb = U(">I", d, 4)[0]; p = 8 + 8 * nb; out = bytearray()
    for i in range(nb):
        cw, ds = U(">II", d, 8 + 8 * i); cs = cw & 0xFFFFFF; chunk = d[p:p + cs]; p += cs
        out += chunk if cs == ds else pak3._block(chunk, ds)
        if len(out) >= want(out): break
    return bytes(out)


def cmdl_sets(P, a):
    def need(o):
        if len(o) < 48: return 48
        nsec, nset = U(">II", o, 36)
        if len(o) < 44 + 4 * nsec: return 44 + 4 * nsec
        return ((44 + 4 * nsec + 31) & ~31) + sum(U(">%dI" % nset, o, 44))
    d = head(P, a, need); ver = U(">I", d, 4)[0]; nsec, nset = U(">II", d, 36)
    o = (44 + 4 * nsec + 31) & ~31; out = []
    for s in U(">%dI" % nset, d, 44): out.append(d[o:o + s]); o += s
    return ver, out


def mrea_set(P, a):
    c, t, size, off = P.res[a]; P.f.seek(off); d = P.f.read(size) if not c else P.get(a)
    ver = U(">I", d, 4)[0]; nsec, ncl, nnum = U(">III", d, 0x40)
    sizes = U(">%dI" % nsec, d, 0x60); p = (0x60 + 4 * nsec + 31) & ~31
    cl = [U(">IIII", d, p + 16 * i) for i in range(ncl)]; p = (p + 16 * ncl + 31) & ~31
    num = dict()
    for i in range(nnum):
        k, v = U(">4sI", d, p + 8 * i); num.setdefault(k, v)
    p = (p + 8 * nnum + 31) & ~31
    assert num.get(b"WOBJ", 0) == 0, num
    b, u, cs, n = cl[0]
    if cs: p += -cs % 32; data = lzo_pieces(d[p:p + cs], u)
    else: data = d[p:p + u]
    return ver, [data[:sizes[0]]]


def materials(s):
    n = U(">I", s)[0]; p = 4
    for _ in range(n):
        size = U(">I", s, p)[0]; p += 4
        yield s[p:p + size]; p += size


def parse(m):
    """(7 header words, parts): parts = ("PASS", type, flags, texture, uv bytes) / ("CLR ", type, colour) / ("INT ", type, value)"""
    h = U(">7I", m); p = 28; parts = []
    while True:
        t = m[p:p + 4]; p += 4
        if t == b"END ": break
        if t == b"PASS":
            size = U(">I", m, p)[0]; p += 4; b = m[p:p + size]; p += size
            parts.append(("PASS", b[:4].decode("latin-1"), U(">I", b, 4)[0], b[8:16], b[16:]))
        elif t in (b"CLR ", b"INT "):
            parts.append((t.decode(), m[p:p + 4].decode("latin-1"), U(">I", m, p + 4)[0])); p += 8
        else: raise ValueError((t, p, m[:p + 16]))
    assert p == len(m), (p, len(m))
    return h, parts


ORDER = ["DIFF", "BLOL", "CLR ", "TRAN", "INCA", "RFLV", "RFLD", "LRLD", "LURD", "BLOD", "BLOI", "XRAY"]
INTS = ["OPAC", "BLOD", "BLOI", "BNIF", "XRBR"]


def uv_slots(h3):  # 8035425c
    return sum({2: 1, 3: 2}.get(h3 >> i & 3, 0) for i in range(0, 24, 2)) + bin(h3 >> 24).count("1")


def load(m, size_of):
    """What the game's loader (8037a810, 8034d890, 8034e084) makes of one material: record (0x3c bytes), slots (0x1e) and passes
    [(index, data 15, slot 8, animation or None)]. Texture ids become small numbers; size_of(id) -> (width, height)."""
    h, parts = parse(m); val = [0xFF, 0xFF, 0, 0x20, 0xFF]; col = [0xFFFFFFFF] * 2; P = {}
    for x in parts:
        if x[0] == "PASS" and x[1] in ORDER: P[ORDER.index(x[1])] = x[2:]
        elif x[0] == "INT " and x[1] in INTS: val[INTS.index(x[1])] = x[2] & 0xFF
        elif x[0] == "CLR " and x[1] in ("CLR ", "DIFB"): col[x[1] == "DIFB"] = x[2]
    P = {i: p for i, p in P.items() if p[1] != b"\xff" * 8}
    mask = sum(1 << i for i in P); tex, gens, gensrc, passes = [], [], [], []
    for k, i in enumerate(sorted(P)):
        fl, t, uv = P[i]; u = struct.unpack(">%dI" % (len(uv) // 4), uv); src, n = u[0] & 15, u[1] & 0xFF
        anim = uv[8:] if n else None
        if t not in tex: tex.append(t)
        s = -1 if anim else src; g = (*size_of(t), s)
        if g not in gens: gens.append(g); gensrc.append(s + 4)
        w = (fl & 31) << 27 | src << 23 | n << 15
        passes.append([i, struct.pack(">QI", tex.index(t) + 1, w)[:11] + bytes(4), [tex.index(t), tex.index(t), -1, gens.index(g)], anim])
    for k, s in enumerate(gensrc): passes[k][2][2] = s
    for k in range(len(passes)): passes[k][2][0] = k if k < len(tex) else -1
    rec = struct.pack(">5I", h[1], h[3], h[5], h[6], (h[0] << 15 | mask << 3) & 0xFFFFFFFF) + bytes([uv_slots(h[3]), 0])
    idx = [sorted(P).index(i) if i in P else 0xFFFF for i in range(12)]
    rec += struct.pack(">12H", *idx) + bytes(val) + b"\0" + struct.pack(">2I", *col)
    sl = struct.pack(">HHH12H", h[1] & 0xFFFF, 0 if P else 0xFFFF, 2 * len(P) | 1, *idx)
    return rec, sl, [(i, d, struct.pack(">4h", *s), a) for i, d, s, a in passes]


def signature(rec, sl, passes):
    """Everything of a loaded material that the set-up code can branch on (no texture ids, colours, sort key, matrix numbers)"""
    cls = lambda v: -1 if v == 0 else 8 if v == 0xFF else v >> 5  # (konst levels come in eighths)
    out = [(int.from_bytes(rec[4:0x14], "big") & ~7).to_bytes(16, "big").hex(), rec[0x14], *map(cls, rec[0x2E:0x33])]
    for i, d, s, a in passes:
        out.append((i, int.from_bytes(d[8:11], "big") >> 7, s[2:].hex(), a[:8].hex() if a else ""))
    return tuple(out)


def texture_size(P, aid):
    comp, t, size, off = P.res[aid]; P.f.seek(off); d = P.f.read(min(size, 0x9000)); o = d
    if comp:
        nb = U(">I", d, 4)[0]; p = 8 + 8 * nb; cw, ds = U(">II", d, 8); raw = cw & 0xFFFFFF == ds
        if raw or d[p] == 0x78: o = d[p:] if raw else __import__("zlib").decompressobj().decompress(d[p:], 16)
        else:
            n = U(">h", d, p)[0]; o = d[p + 2:] if n < 0 else pak3.lzo1x_decompress(d[p + 2:p + 2 + n], 0x4000)
    return U(">HH", o, 4)


def main():
    """OUT: pickle {signature: [kinds, record, slots, passes, fog modes]}, one example material per signature; fog modes: of the
    areas it is in, for models of at least 15% of the areas in the same PAK (0 none, 1 linear, 2 exponential, 3 exponential squared)"""
    import pickle
    from mp3fog import fog_modes
    n = collections.Counter(); out = {}; sizes = {}; P = None
    def size_of(t):
        a = int.from_bytes(t, "big")
        if a not in sizes:
            if a in P.res and P.res[a][1] == "TXTR": sizes[a] = texture_size(P, a)
            else: n["texture not in this PAK"] += 1; return (0, a)
        return sizes[a]
    for f in sys.argv[2:]:
        P = pak3.Pak3(f); fogs = {a: fog_modes(P, a) for a in P.of_type("MREA")}; n_fog = collections.Counter(m for s in fogs.values() for m in s)
        every = {m for m, k in n_fog.items() if m and k >= 0.15 * len(fogs)} or {1, 3}  # (no areas here: models used everywhere)
        for kind in ("CMDL", "MREA"):
            for a in P.of_type(kind):
                try:
                    ver, sets = (cmdl_sets if kind == "CMDL" else mrea_set)(P, a)
                    for s in sets:
                        for m in materials(s):
                            n[kind + " materials"] += 1; L = load(m, size_of)
                            e = out.setdefault(signature(*L), [collections.Counter(), *L, set()])
                            e[0][kind] += 1; e[4] |= fogs[a] if kind == "MREA" else every
                except Exception:
                    n[kind + " failed"] += 1
                    if n[kind + " failed"] < 4: print(f, kind, hex(a)); traceback.print_exc(limit=-2)
        print(f.replace("\\", "/").split("/")[-1], dict(n), len(out), flush=True)
    pickle.dump(out, open(sys.argv[1], "wb"))


if __name__ == "__main__": main()
