"""Renderer step 5.3: pipeline UIDs of the PC build and the Android build in one form, to compare their lists.

SerializedGXPipelineUid is full of bit fields: MSVC (PC, 692 bytes) starts a new u32 when a field does not fit, clang
(Android, 579 bytes) packs them without gaps. So a serialized UID made on one is not valid on the other.

Usage: python -I tools/shaders/uidconv.py KNOWN.uidcache PCLIST...
  KNOWN.uidcache: pulled from the Thor; PCLIST: "HEX" lines (PHR_LISTGEN_DUMP) or capture files ("P HEX", "E HEX")
Reports how many of the known pipelines are in the PC lists, and for the others the parts that differ from the nearest.
Game-derived data: outputs under extract/ only.
"""
import collections
import sys

PS_HEAD = [("num_values", 32), ("pad0", 4), ("useDstAlpha", 1), ("no_dual_src", 1), ("Pretest", 2), ("nInd", 4),
           ("texgens", 4), ("tevstages", 4), ("indstages", 3), ("at0", 3), ("at1", 3), ("atlogic", 2), ("fog_proj", 1),
           ("fog_fsel", 3), ("fog_range", 1), ("ztex_op", 2), ("per_pixel_depth", 1), ("ztest", 3), ("bbox", 1),
           ("zfreeze", 1), ("numColorChans", 2), ("rgba6", 1), ("dither", 1), ("uint_output", 1), ("blend_enable", 1),
           ("bsrc", 3), ("bsrca", 3), ("bdst", 3), ("bdsta", 3), ("bsub", 1), ("bsuba", 1), ("emu_logic", 1),
           ("logic_en", 1), ("logic_mode", 4), ("texproj", 8), ("bi0", 3), ("bc0", 3), ("bi1", 3), ("bc1", 3),
           ("bi2", 3), ("bc2", 3), ("bi3", 3), ("bc3", 3)]
STAGE = [("cc", 24), ("ac", 24), ("texmap", 3), ("texcoord", 3), ("enable", 1), ("chan", 3), ("pad1", 7), ("ind", 21),
         ("rr", 2), ("rg", 2), ("rb", 2), ("ra", 2), ("pad2", 2), ("tr", 2), ("tg", 2), ("tb", 2), ("ta", 2),
         ("kc", 5), ("ka", 5), ("pad3", 14)]
VS_HEAD = [("components", 23), ("texgens", 4), ("chans", 2), ("dual", 1), ("expand", 2), ("pos3", 1)]
TM = [("form", 2), ("type", 3), ("row", 5), ("es", 3), ("el", 3)]
PM = [("index", 6), ("norm", 1), ("pad", 1)]
GS = [("texgens", 4), ("prim", 2)]


class Reader:
    def __init__(self, d, msvc):
        self.d, self.msvc, self.p = d, msvc, 0

    def fields(self, spec):
        bit, out = 0, []
        for name, n in spec:
            if self.msvc and bit // 32 != (bit + n - 1) // 32:
                bit = (bit + 31) & ~31
            v = int.from_bytes(self.d[self.p + bit // 8:self.p + bit // 8 + 8], "little") >> (bit % 8) & ((1 << n) - 1)
            out.append((name, v)); bit += n
        unit = 32 if self.msvc else 8
        self.p += (bit + unit - 1) // unit * unit // 8
        return out

    def raw(self, n):
        self.p += n
        return self.d[self.p - n:self.p]


def decode(d):
    r = Reader(d, {692: True, 579: False}[len(d)])
    u = {"decl": r.raw(244).hex()}

    def add(prefix, fs):
        for k, v in fs:
            if not k.startswith("pad"):
                u[prefix + k] = v
    add("vs.", r.fields(VS_HEAD))
    u["vs.texelems"] = r.raw(2).hex(); u["vs.texproj"] = r.raw(2).hex()
    for i in range(8):
        add(f"vs.tm{i}.", r.fields(TM))
    for i in range(8):
        add(f"vs.pm{i}.", r.fields(PM))
    u["vs.light"] = r.raw(8).hex()
    add("gs.", r.fields(GS))
    add("ps.", r.fields(PS_HEAD))
    u.pop("ps.num_values")  # a size, differs by layout
    for i in range(16):
        add(f"ps.s{i}.", r.fields(STAGE))
    u["ps.light"] = r.raw(8).hex()
    u["rast"], u["depth"], u["blend"] = (int.from_bytes(r.raw(4), "little") for _ in range(3))
    assert r.p == len(d)
    return u


def normalise(u):
    """What the Android build should make of it: no primitive restart (strips are drawn as triangles), and nothing
    recorded for vertex attributes that are off (the ARM64 vertex loader fills in their type and offset)."""
    b = bytearray.fromhex(u["decl"])
    for i in range(15):
        if not b[4 + 16 * i + 12]:
            b[4 + 16 * i:4 + 16 * i + 16] = bytes(16)
    u["decl"] = b.hex()
    if u["gs.prim"] == 3:
        u["gs.prim"] = 2
        u["rast"] = u["rast"] & ~0x18 | 0x10  # RasterizationState::primitive (bits 3-4)
    return u


def load_android(path):
    d = open(path, "rb").read()[8:]
    return [normalise(decode(d[i * 579:i * 579 + 579])) for i in range(len(d) // 579)]


def load_pc(path, kinds=("P", "E")):
    out = []
    for line in open(path):
        f = line.split()
        h = f[0] if len(f) == 1 else f[1] if len(f) > 1 and f[0] in kinds else ""  # "P KEY ..." (more fields: format 4)
        if len(h) in (2 * 692, 2 * 579):
            out.append(normalise(decode(bytes.fromhex(h))))
    return out


def key(u):
    return tuple(u.values())


def main():
    known = load_android(sys.argv[1])
    pc = {}
    for p in sys.argv[2:]:
        l = load_pc(p); pc.update((key(u), u) for u in l)
        print(f"{p}: {len(l)}")
    miss = [u for u in known if key(u) not in pc]
    print(f"known {len(known)}, in the PC lists {len(known) - len(miss)}, not {len(miss)}; PC lists {len(pc)} distinct")
    names = list(known[0]); rows = [(k, u) for k, u in pc.items()]
    diffs, counts = collections.Counter(), collections.Counter()
    for u in miss:
        a = key(u)
        best = min((sum(x != y for x, y in zip(a, b)), b) for b in pc)
        counts[min(best[0], 10)] += 1
        diffs[" ".join(f"{n}:{y}->{x}" if not n == "decl" else "decl" for n, x, y in zip(names, a, best[1]) if x != y)[:230]] += 1
    print("fields different from the nearest (10 = 10 or more):", sorted(counts.items()))
    for d, n in diffs.most_common(45):
        print(n, d)


if __name__ == "__main__":
    main()
