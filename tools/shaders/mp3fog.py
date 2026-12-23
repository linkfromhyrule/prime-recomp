"""Renderer step 5.3: which fog modes Prime 3's areas use (the DFOG objects of every area's script sections).
Usage: python -I tools/shaders/mp3fog.py PAK..."""
import collections, sys
sys.path.insert(0, "C:/phr/tools/shaders"); sys.dont_write_bytecode = True
from mp3mats import U, lzo_pieces, pak3
MODE = 0x09AD63DE  # (802dc77c: mode 0, 1, 2, 3 -> GX fog type 0, 2, 4, 5)


def clusters(P, a):
    c, t, size, off = P.res[a]; P.f.seek(off); d = P.f.read(size) if not c else P.get(a)
    nsec, ncl, nnum = U(">III", d, 0x40); p = (0x60 + 4 * nsec + 31) & ~31
    cl = [U(">IIII", d, p + 16 * i) for i in range(ncl)]; p = (p + 16 * ncl + 31) & ~31; p = (p + 8 * nnum + 31) & ~31
    for b, u, cs, n in cl:
        if cs: p += -cs % 32; yield lzo_pieces(d[p:p + cs], u); p += cs
        else: yield d[p:p + u]; p += u


def properties(b):
    """{id: bytes} of one property struct's children"""
    n = U(">H", b)[0]; p = 2; out = {}
    for _ in range(n):
        i, s = U(">IH", b, p); out[i] = b[p + 6:p + 6 + s]; p += 6 + s
    return out


def fog_modes(P, a):
    out = set()
    for d in clusters(P, a):
        q = d.find(b"DFOG")
        while q >= 0:
            o = q + 12 + 12 * U(">H", d, q + 10)[0]
            if o + 6 < len(d):
                root, rs = U(">IH", d, o)
                if root == 0xFFFFFFFF: out.add(int.from_bytes(properties(d[o + 6:o + 6 + rs]).get(MODE, bytes(4)), "big"))
            q = d.find(b"DFOG", q + 4)
    return out


if __name__ == "__main__":
    modes = collections.Counter(); bad = collections.Counter(); areas = 0
    for f in sys.argv[1:]:
        P = pak3.Pak3(f)
        for a in P.of_type("MREA"):
            areas += 1; here = set()
            try:
                for d in clusters(P, a):
                    q = d.find(b"DFOG")
                    while q >= 0:
                        size = U(">H", d, q + 4)[0]; nlink = U(">H", d, q + 10)[0]; o = q + 12 + 12 * nlink
                        try:
                            root, rs = U(">IH", d, o); pr = properties(d[o + 6:o + 6 + rs])
                            here.add(tuple(sorted((hex(k), v.hex()) for k, v in pr.items() if len(v) <= 4)))
                        except Exception as e: bad[repr(e)[:50]] += 1
                        q = d.find(b"DFOG", q + 4)
            except Exception as e: bad[repr(e)[:50]] += 1
            for h in here: modes[h] += 1
    print(areas, "areas,", sum(modes.values()), "fog objects; failed", dict(bad))
    ids = collections.defaultdict(collections.Counter)
    for h, n in modes.items():
        for k, v in h: ids[k][v] += n
    for k, v in ids.items(): print(k, len(v), v.most_common(8))
