"""Renderer step 5.3: how much of a known pixel shader list the games' model materials account for.

Usage: python -I tools/shaders/matcover.py UIDCACHE PAKGLOB [PAKGLOB ...]
  UIDCACHE: Dolphin's R3ME01.uidcache pulled from the Thor (Android/AArch64 layout, 579-byte entries)
  PAKGLOB:  Prime 1 PAKs, e.g. "C:/phb/mapdata/x/MP1/*.pak" (read only)

Each pixel shader in the list is reduced to its TEV signature: the stage count and, per stage, the colour and alpha
combiners plus the texture, rasterized colour and konst selections, recorded only where Dolphin's GetPixelShaderUid records
them. Every material in the PAKs' CMDL (objects, characters) and MREA (rooms) material sets is turned into the same
signature, as the game would set it up from the material's TEV stages. Prints how many of the list's signatures the
materials account for, and the commonest ones they miss (made by the game code itself, or changed by the engine).
Game-derived data: write outputs under extract/ only.
"""
import collections
import glob
import struct
import sys

sys.path.insert(0, r"C:/phb/mapdata/tools")
sys.dont_write_bytecode = True
import pak  # noqa: E402  (C:\phb reader, read only)
import pak3  # noqa: E402

pak.lzo_decompress = lambda s, n: pak3.lzo1x_decompress(s, n)
U = struct.unpack_from

# --- the known list (Android layout: little-endian bits packed with no padding; clang -fdump-record-layouts) ---
ENTRY, PS_OFF, STAGE = 579, 286, 17  # pixel_shader_uid_data at 286; stagehash[16] at +17, 16 bytes each


def bits(b, byte, lo, n):
    v = int.from_bytes(b[byte:byte + 8], "little")
    return v >> lo & ((1 << n) - 1)


def ps_signature(ps):
    n = bits(ps, 6, 0, 4) + 1  # genMode_numtevstages (count - 1)
    stages = []
    for i in range(n):
        s = STAGE + 16 * i
        stages.append((bits(ps, s, 0, 24), bits(ps, s + 3, 0, 24),  # cc, ac (swaps blank)
                       bits(ps, s + 6, 3, 3), bits(ps, s + 6, 6, 1),  # tevorders texcoord, enable
                       bits(ps, s + 6, 0, 3), bits(ps, s + 6, 7, 3),  # texmap, colorchan
                       bits(ps, s + 13, 0, 5), bits(ps, s + 13, 5, 5)))  # ksel kc, ka
    return tuple(stages)


def known_list(path):
    d = open(path, "rb").read()[8:]
    sigs = collections.Counter()
    pss = set()
    for i in range(len(d) // ENTRY):
        ps = d[i * ENTRY + PS_OFF:i * ENTRY + PS_OFF + 281]
        if ps not in pss:
            pss.add(ps)
            sigs[ps_signature(ps)] += 1
    return pss, sigs


# --- the materials (MP1 format; design/enemy/mp1model.py reads the same fields) ---
RAS = {0: 0, 2: 0, 4: 0, 1: 1, 3: 1, 5: 1, 7: 5, 8: 6, 6: 7, 0xFF: 7}  # GX_ChannelID -> TEV order register value


def cc_hex(inp, comb):
    a, b, c, d = (inp >> 5 * j & 31 for j in range(4))
    op, bias, scale, clamp, dest = comb & 15, comb >> 4 & 3, comb >> 6 & 3, comb >> 8 & 1, comb >> 9 & 3
    if op > 1:  # compare ops: bias 3, op bit and scale carry the comparison
        bias, scale, op = 3, op >> 1 & 3, op & 1
    return d | c << 4 | b << 8 | a << 12 | bias << 16 | op << 18 | clamp << 19 | scale << 20 | dest << 22, (a, b, c, d)


def ac_hex(inp, comb):
    a, b, c, d = (inp >> 5 * j & 31 for j in range(4))
    op, bias, scale, clamp, dest = comb & 15, comb >> 4 & 3, comb >> 6 & 3, comb >> 8 & 1, comb >> 9 & 3
    if op > 1:
        bias, scale, op = 3, op >> 1 & 3, op & 1
    return d << 4 | c << 7 | b << 10 | a << 13 | bias << 16 | op << 18 | clamp << 19 | scale << 20 | dest << 22, (a, b, c, d)


def mat_signature(d):
    p = 0
    flags, nt = U(">II", d, p); p += 8 + 4 * nt
    p += 8  # vertex attribute flags, group index
    if flags & 8:
        p += 4 + 4 * U(">I", d, p)[0]
    p += 4  # blend factors
    if flags & 0x400:
        p += 4
    p += 4 + 4 * U(">I", d, p)[0]  # colour channels
    ntev = U(">I", d, p)[0]; p += 4
    st = [(U(">IIII", d, p + 20 * i), d[p + 20 * i + 16:p + 20 * i + 20]) for i in range(ntev)]; p += 20 * ntev
    inp = [d[p + 4 * i:p + 4 * i + 4] for i in range(ntev)]
    stages = []
    for ((ci, ai, co, ao), x), t in zip(st, inp):
        cc, cargs = cc_hex(ci, co)
        ac, aargs = ac_hex(ai, ao)
        texmap, texcoord = t[2], t[3]
        enable = int(texmap != 0xFF)
        ras = RAS.get(x[3], 7)
        uses_ras = any(v in (10, 11) for v in cargs) or any(v == 5 for v in aargs)
        uses_k = 14 in cargs or 6 in aargs
        stages.append((cc, ac, texcoord if texcoord != 0xFF else 0, enable, texmap if enable else 0,
                       ras if uses_ras else 0, x[2] if uses_k else 0, x[1] if uses_k else 0))
    return tuple(stages)


def material_set(ms):
    nt = U(">I", ms, 0)[0]; p = 4 + 4 * nt
    nm = U(">I", ms, p)[0]; ends = U(">%dI" % nm, ms, p + 4); p += 4 + 4 * nm
    out, st = [], 0
    for e in ends:
        out.append(ms[p + st:p + e]); st = e
    return out


def sections(d, nsec, head):
    sizes = U(">%dI" % nsec, d, head)
    off = (head + 4 * nsec + 31) & ~31
    secs = []
    for s in sizes:
        secs.append(d[off:off + s]); off += s
    return secs


def pak_materials(path):
    for kind, a, m in pak_material_bytes(path):
        yield kind, a, mat_signature(m)


def pak_material_bytes(path):
    P = pak.Pak(path)
    for kind in ("CMDL", "MREA"):
        for a in P.of_type(kind):
            try:
                d = P.get(a)
                if kind == "CMDL":
                    nsec = U(">I", d, 36)[0]
                    ms = sections(d, nsec, 44)[0]
                else:
                    nsec, geo = U(">II", d, 0x3C)[0], U(">I", d, 0x40)[0]
                    ms = sections(d, nsec, 0x60)[geo]
                for m in material_set(ms):
                    yield kind, a, m
            except Exception as e:  # report and go on: one odd resource should not stop the count
                print("  skip %s %08x: %r" % (kind, a, e)[:120], file=sys.stderr)


def main():
    pss, known = known_list(sys.argv[1])
    print("known list: %d pixel shaders, %d TEV signatures" % (len(pss), len(known)))
    mats = collections.Counter()
    by_kind = collections.defaultdict(set)
    for g in sys.argv[2:]:
        for f in sorted(glob.glob(g)):
            for kind, _, sig in pak_materials(f):
                mats[sig] += 1
                by_kind[kind].add(sig)
    print("materials: %d (%d distinct signatures; CMDL %d, MREA %d)" % (
        sum(mats.values()), len(mats), len(by_kind["CMDL"]), len(by_kind["MREA"])))
    hit = [s for s in known if s in mats]
    print("known signatures found in the materials: %d of %d (%.0f%%), covering %d of %d pixel shaders" % (
        len(hit), len(known), 100 * len(hit) / len(known), sum(known[s] for s in hit), len(pss)))
    unused = [s for s in mats if s not in known]
    print("material signatures not in the known list: %d (not met in play yet, or changed by the engine)" % len(unused))
    by_n = collections.Counter(len(s) for s in known if s not in mats)
    print("missed known signatures by stage count:", dict(sorted(by_n.items())))
    print("commonest missed (by pixel shaders):")
    for s, c in sorted(((s, c) for s, c in known.items() if s not in mats), key=lambda x: -x[1])[:8]:
        print("  %3d x %d stages: %s" % (c, len(s), " | ".join("%06x %06x t%d/%d/%d r%d k%d/%d" % (
            st[0], st[1], st[2], st[3], st[4], st[5], st[6], st[7]) for st in s)))


if __name__ == "__main__":
    main()
