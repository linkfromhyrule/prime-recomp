"""Renderer step 5.3, Prime 2: the materials of the models and areas on the disc, raw ("KIND HEX" lines).

Usage: python -I tools/shaders/mp2mats.py OUT PAK...      (PAKs read only; OUT is game-derived: under extract/ only)
"""
import collections, struct, sys, traceback
sys.path.insert(0, r"C:/phb/mapdata/tools"); sys.path.insert(0, r"C:/phr/tools/shaders")
sys.dont_write_bytecode = True
import pak, pak3
pak.lzo_decompress = lambda s, n: pak3.lzo1x_decompress(s, n)
from matcover import material_set, sections
U = struct.unpack_from


def mrea_sections(d):
    """Echoes areas (version 0x19): the sections are in clusters, each stored or LZO1X in 16-bit-sized pieces."""
    magic, ver = U(">II", d, 0)
    nsec, geo = U(">II", d, 0x40)
    ncl = U(">I", d, 0x70)[0]
    p = 0x80
    sizes = U(">%dI" % nsec, d, p); p = (p + 4 * nsec + 31) & ~31
    cl = [U(">IIII", d, p + 16 * i) for i in range(ncl)]; p = (p + 16 * ncl + 31) & ~31
    secs, si = [], 0
    for bufsize, usize, csize, count in cl:
        if csize == 0:
            data = d[p:p + usize]; p += usize
        else:
            pad = -csize % 32
            q = p + pad; end = q + csize; out = bytearray()
            while len(out) < usize:
                n = U(">h", d, q)[0]; q += 2
                if n < 0:
                    out += d[q:q - n]; q -= n
                else:
                    out += pak3.lzo1x_decompress(d[q:q + n], min(0x4000, usize - len(out))); q += n
            assert q == end, (hex(q), hex(end))
            data = bytes(out); p = end
        o = 0
        for s in sizes[si:si + count]:
            secs.append(data[o:o + s]); o += s
        si += count
        if si > geo:
            break
    return secs, geo, ver


def main():
    n = collections.Counter(); out = {}
    for f in sys.argv[2:]:
        P = pak.Pak(f)
        for kind in ("CMDL", "MREA"):
            for a in P.of_type(kind):
                try:
                    d = P.get(a)
                    if kind == "CMDL":
                        n["CMDL version %x" % U(">I", d, 4)[0]] += 1
                        nsec, nset = U(">II", d, 36)
                        sets = sections(d, nsec, 44)[:nset]
                    else:
                        secs, geo, ver = mrea_sections(d); n["MREA version %x" % ver] += 1
                        sets = [secs[geo]]
                    for s in sets:
                        for m in material_set(s):
                            n[kind + " materials"] += 1; out.setdefault(bytes(m), set()).add(kind)
                except Exception as e:
                    n[kind + " failed"] += 1
                    if n[kind + " failed"] < 3: print(f, kind, hex(a)); traceback.print_exc(limit=-2)
        print(f.split("/")[-1], dict(n), len(out), flush=True)
    with open(sys.argv[1], "w", newline="\n") as o:
        for m, k in sorted(out.items()): o.write("+".join(sorted(k)) + " " + m.hex() + "\n")


main()
