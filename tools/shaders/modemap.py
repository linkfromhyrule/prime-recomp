"""Step 5.3 (PC test aid): which shaders each Prime 1 material-hub call produced, per run (save state x visor).

Reads extract/shaders/modes/NAME_{cpu,gpu}.txt (Dolphin PHR_CALLLOG / PHR_CALLLOG_GPU) and the Thor's uidcache.
For each hub call: the disc material's TEV stages (matcover.mat_signature) vs the drawn pixel shaders:
  exact    drawn = disc stages
  tail     drawn = disc stages + appended stages (the appended part is listed)
  prepend  drawn = stages put in front + disc stages (+ appended)
  drop     drawn = disc stages with some left out (thermal)
  other    anything else drawn while this call's id was current (effects/HUD drawn outside the hub, or a rewrite)
usage: python -I tools/shaders/modemap.py [THOR_UIDCACHE]
"""
import collections
import glob
import os
import pickle
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import matcover as m  # noqa: E402

MODES = "C:/phr/extract/shaders/modes"
PAKS = "C:/phb/mapdata/x/MP1/*.pak"  # read-only (PrimeHackDS extract of the user's disc)


def fmt_stage(s):
    return "%06x %06x tc%d en%d tm%d ch%d k%d/%d" % s


_INDEX = None


def disc_signature(logged_hex):
    """The call log keeps the first 128 bytes of a material: longer ones lose their texture inputs. Look the prefix up in
    Prime 1's disc materials (index cached in extract/shaders/mp1_mat_index.pkl) and decode the whole material."""
    global _INDEX
    if _INDEX is None:
        cache = "C:/phr/extract/shaders/mp1_mat_index.pkl"
        if os.path.exists(cache):
            _INDEX = pickle.load(open(cache, "rb"))
        else:
            _INDEX = {}
            for f in sorted(glob.glob(PAKS)):
                for _, _, mat in m.pak_material_bytes(f):
                    _INDEX.setdefault(mat[:128], set()).add(m.mat_signature(mat))
            pickle.dump(_INDEX, open(cache, "wb"))
    b = bytes.fromhex(logged_hex)
    # A material shorter than 128 bytes is followed in the log by the next one's bytes: try every disc length.
    found = set()
    for n in _lengths():
        found |= _INDEX.get(b[:n], set())
    if len(found) == 1:
        return next(iter(found))
    if not found:
        return m.mat_signature(b + b"\0" * 512)  # not on disc (built in RAM): decode what was logged
    return None  # ambiguous


_LENGTHS = None


def _lengths():
    global _LENGTHS
    if _LENGTHS is None:
        _LENGTHS = sorted({len(k) for k in _INDEX})
    return _LENGTHS


def load(name):
    cpu = {}
    for line in open(f"{MODES}/{name}_cpu.txt"):
        f = line.split()
        cpu[int(f[2])] = (f[15], f[16])  # id -> (flags, material bytes)
    gpu = collections.defaultdict(set)
    for line in open(f"{MODES}/{name}_gpu.txt"):
        a, _ = line.split(" | ")
        f = a.split()
        gpu[int(f[0])].add(tuple(tuple(int(x, 16) if i < 2 else int(x) for i, x in enumerate(s.split(",")))
                                 for s in f[2:]))
    return cpu, gpu


def relation(ms, o):
    """How a drawn signature o relates to the disc material's stages ms."""
    L = len(ms)
    if o == ms:
        return ("exact",)
    if o[:L] == ms:
        return ("tail", o[L:])
    for k in range(1, len(o) - L + 1):  # stages put in front (their own texcoords after the material's), maybe a tail
        if o[k:k + L] == ms:
            return ("prepend", o[:k], o[k + L:])
    if 0 < len(o) < L:  # stages dropped (thermal): o is ms with some stages left out, in order
        it = iter(ms)
        if all(any(x == y for y in it) for x in o):
            return ("drop", tuple(i for i, x in enumerate(ms) if x not in o), len(o))
    return ("other",)


def main():
    thor = sys.argv[1] if len(sys.argv) > 1 else "C:/phr/extract/shaders/thor-20261214.uidcache"
    _, known = m.known_list(thor)
    known = set(known)
    names = sorted(os.path.basename(p)[:-8] for p in glob.glob(f"{MODES}/*_cpu.txt"))
    all_sigs, all_tails, all_other = set(), collections.Counter(), collections.Counter()
    all_rules = {"prepend": collections.Counter(), "drop": collections.Counter()}
    for name in names:
        cpu, gpu = load(name)
        n = collections.Counter()
        tails = collections.Counter()
        sigs = set()
        rules = {"prepend": collections.Counter(), "drop": collections.Counter()}
        for i, outs in gpu.items():
            sigs |= outs
            if i not in cpu:
                for o in outs:
                    all_other[o] += 1
                continue
            ms = disc_signature(cpu[i][1])
            if ms is None:
                n["ambiguous"] += 1
                continue
            kinds = set()
            for o in outs:
                k = relation(ms, o)
                if k[0] == "other":
                    all_other[o] += 1
                    continue
                kinds.add(k[0])
                if k[0] == "tail":
                    tails[k[1]] += 1
                elif k[0] in ("prepend", "drop"):
                    rules[k[0]][k[1:]] += 1
            n["none" if not kinds else "+".join(sorted(kinds))] += 1
        all_sigs |= sigs
        all_tails.update(tails)
        for r, c in rules.items():
            all_rules[r].update(c)
        kinds = "  ".join(f"{k} {v}" for k, v in sorted(n.items(), key=lambda x: -x[1]))
        print(f"{name:12s} calls {len(cpu):4d}  signatures {len(sigs):3d} (not in Thor list {len(sigs - known):2d})  | {kinds}")
    print(f"\nall runs: {len(all_sigs)} TEV signatures, {len(all_sigs - known)} not in the Thor list; "
          f"Thor list has {len(known)}")
    print(f"\nappended tails ({len(all_tails)}):")
    for t, c in all_tails.most_common():
        print(f"  {c:5d}  " + " | ".join(fmt_stage(s) for s in t))
    print(f"\nstages put in front ({len(all_rules['prepend'])} distinct front+tail):")
    for (front, tail), c in all_rules["prepend"].most_common(8):
        print(f"  {c:5d}  " + " | ".join(fmt_stage(s) for s in front) + "   + tail " + str(len(tail)))
    print(f"\nstages dropped ({len(all_rules['drop'])} distinct):")
    for (gone, left), c in all_rules["drop"].most_common(8):
        print(f"  {c:5d}  dropped stages {gone}, {left} left")
    print(f"\nnot related to the call's material ({len(all_other)} signatures: drawn outside the hub, or rewritten), most frequent:")
    for o, c in all_other.most_common(25):
        print(f"  {c:5d}  {len(o)} st  " + " | ".join(fmt_stage(s) for s in o))


if __name__ == "__main__":
    main()
