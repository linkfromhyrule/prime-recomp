"""Renderer step 5.3, Prime 3: the game's own material set-up (8034ced4) run offline, on ppcrun.py.

Usage: python -I tools/shaders/mp3run.py check RAMNAME NAME...    logged calls (mp3cap.sh: NAME_cpu / NAME_gpu / NAME.txt)
                                                                  run again; registers compared with what was drawn
Game-derived data: extract/ only.
"""
import collections, struct, sys
sys.path.insert(0, "C:/phr/tools/shaders"); sys.dont_write_bytecode = True
from ppcrun import Machine
X = "C:/phr/extract/shaders/mp3/"
S = 0xB0000000  # scratch memory of our own
SET_CURRENT, TEX_LOAD = 0x8034CED4, None
syms = {}
for l in open("C:/phr/extract/symbols/MP3_symbols.txt"):
    p = l.split()
    if len(p) > 2: syms.setdefault(p[2], int(p[0], 16))
def sym(start): return next(a for n, a in syms.items() if n.startswith(start))


def machine(ram):
    R = "C:/phr/extract/ram/mat_" + ram
    m = Machine(open(R + "_mem1.bin", "rb").read(), open(R + "_mem2.bin", "rb").read(), 0x80678B00, 0x80672260)
    m.mem[11] = bytearray(0x200000); m.sp = S + 0x1FF000; m.r[1] = m.sp
    m.hook[sym("Load__8CTexture")] = lambda m: None
    m.draws = []
    def drawn(m, a, n): m.draws.append((dict(m.gx.bp), dict(m.gx.xf), dict(m.gx.cp)))
    m.on_list = drawn
    return m


def put_set(m, record, slots, passes):
    """One material as the loader leaves it. passes: [(index, data15, slot8, animation or None)]"""
    w = lambda a, *v: m.put(a, struct.pack(">%dI" % len(v), *v))
    rec = bytearray(record); sl = bytearray(slots); n = len(passes)
    P, SL, TK, REC, SR, AN, SET = S + 0x1000, S + 0x1200, S + 0x1400, S + 0x1600, S + 0x1700, S + 0x1800, S + 0x2000
    for k, (i, data, slot, anim) in enumerate(passes):
        d = bytearray(data); s = bytearray(slot)
        struct.pack_into(">H", rec, 0x16 + 2 * i, k); struct.pack_into(">H", sl, 6 + 2 * i, k)
        struct.pack_into(">I", d, 11, AN + 0x40 * k if anim else 0)
        if s[:2] != b"\xff\xff": struct.pack_into(">H", s, 0, k)
        if anim: m.put(AN + 0x40 * k, anim)
        m.put(P + 15 * k, bytes(d)); m.put(SL + 8 * k, bytes(s)); w(TK + 12 * k, S + 0x100, 0x01000000, S + 0x200)
    struct.pack_into(">H", sl, 2, 0 if n else 0xFFFF)
    m.put(REC, bytes(rec)); m.put(SR, bytes(sl)); w(S + 0x100, *[S + 0x200] * 8); w(S + 0x300, 0, 0, 0)
    m.put(SET, bytes(0x84)); w(SET, S + 0x300)
    w(SET + 0x18, 0x01000000, P, P, n, REC, 1); w(SET + 0x30, TK, TK, n, SR, 1, SL, n)
    return SET


def run(m, flags, set_, mode=None):
    """SetCurrent with these 0x18 bytes of model flags (mode: the engine's switches, 8066fe04 + 8066fe1c) -> (bp, xf, cp) at each draw of the surface"""
    F, SP, SF = S + 0x2100, S + 0x2140, S + 0x2180
    m.put(F, bytes(flags)); m.put(SF, bytes(0x40)); m.put(SF + 0x10, struct.pack(">I", 0x20)); m.put(SP, struct.pack(">I", SF))
    m.wr(0x8066B88C, 0xFFFFFFFF, 4); m.wr(0x8066B890, 0xFFFFFFFF, 4)  # "nothing set yet"
    if mode:  # (33 bytes as the AOT core's call log gives them)
        m.put(0x8066FE04, mode[:8]); m.put(0x8066FE1C, mode[8:20])
        if len(mode) > 20: m.put(0x8066B95B, mode[20:21]); m.put(0x805CFD40, mode[21:33])
    m.draws = []; m.call(SET_CURRENT, F, SP, set_)
    return m.draws


def parse_key(f):
    flags, rec, sl, mode = (bytes.fromhex(x) for x in f[:4]); ps = []
    for p in f[4:]:
        i, d, s, a = p.split(":"); ps.append((int(i), bytes.fromhex(d), bytes.fromhex(s), None if a == "-" else bytes.fromhex(a)))
    return flags, mode, rec, sl, ps


def drawn_states(path):
    out = {}; n = 0
    for l in open(path):
        if l[0] not in "PX": continue
        n += 1; f = l.split(); f = f[3:] if l[0] == "P" else f[2:]
        out[n] = (int(f[0]), int(f[1], 16), f[2], struct.unpack("<256I", bytes.fromhex(f[3])), struct.unpack("<%dI" % (len(f[4]) // 8), bytes.fromhex(f[4])))
    return out


def regs(bp, xf):
    """What of a state a material decides: {name: value}; bp[reg] / xf[0x1000 + n], a missing one is None"""
    g = bp(0); r = {}
    if g is None: return None
    tev, gens, ind = (g >> 10 & 15) + 1, g & 15, g >> 16 & 7
    r["tev"], r["gens"], r["ind"] = tev, gens, ind
    for i in range(tev):
        for k, a in (("cc", 0xC0), ("ac", 0xC1)): r[f"{k}{i}"] = bp(a + 2 * i)
        v = bp(0x28 + i // 2); r[f"ord{i}"] = None if v is None else v >> (12 * (i & 1)) & 0x3FF
        v = bp(0xF6 + i // 2); r[f"k{i}"] = None if v is None else v >> (14 if i & 1 else 4) & 0x3FF
        r[f"tind{i}"] = bp(0x10 + i)
        # only what the stage uses: its konst selections, its texture
        cc, ac, o = r[f"cc{i}"], r[f"ac{i}"], r[f"ord{i}"]
        if None not in (cc, ac):
            kc, ka = any(cc >> s & 15 == 14 for s in (0, 4, 8, 12)), any(ac >> s & 7 == 6 for s in (4, 7, 10, 13))
            if r[f"k{i}"] is not None: r[f"k{i}"] = (r[f"k{i}"] & 31 if kc else 0, r[f"k{i}"] >> 5 if ka else 0)
            tex = any(cc >> s & 15 in (8, 9) for s in (0, 4, 8, 12)) or any(ac >> s & 7 == 4 for s in (4, 7, 10, 13))
            ras = any(cc >> s & 15 in (10, 11) for s in (0, 4, 8, 12)) or any(ac >> s & 7 == 5 for s in (4, 7, 10, 13))
            if o is not None: r[f"ord{i}"] = (o & 0x7F if tex and o >> 6 & 1 else 0, o >> 7 & 7 if ras else 0)
        else: r[f"k{i}"] = r[f"ord{i}"] = None
    r["blend"], r["z"], r["alpha"], r["pe"] = bp(0x41), bp(0x40), bp(0xF3), bp(0x43)
    for i in range(gens): r[f"gen{i}"], r[f"post{i}"] = xf(0x1040 + i), xf(0x1050 + i)
    r["xgens"] = xf(0x103F)
    return r


def check(ram, names):
    m = machine(ram); tot = collections.Counter(); diffs = collections.Counter(); ex = {}; unknown = collections.Counter(); bad = collections.Counter()
    for n in names:
        P = drawn_states(X + n + ".txt"); pipes = collections.defaultdict(list)
        for l in open(X + n + "_gpu.txt"):
            q = int(l.rsplit(" ", 1)[1]); i = int(l.split()[0])
            if q and q not in pipes[i]: pipes[i].append(q)
        done = {}
        for l in open(X + n + "_cpu.txt"):
            f = l.split(); i = int(f[2]); key = parse_key(f[15:])
            if i not in pipes: tot["nothing drawn"] += 1; continue
            try: st = run(m, key[0], put_set(m, *key[2:]), key[1])
            except Exception as e: bad[repr(e)[:90]] += 1; m = machine(ram); continue
            if not st: tot["no display list"] += 1; continue
            tot["draws %d" % len(st)] += 1; best = None
            for s in st:
                a = regs(s[0].get, s[1].get)
                if a is None: continue
                for q in pipes[i]:
                    _, _, _, bp, xf = P[q]; b = regs(lambda x: bp[x] & 0xFFFFFF, lambda x: xf[x - 0x1000])
                    d = [(k, v, b.get(k)) for k, v in a.items() if v is not None and v != b.get(k)]
                    if best is None or len(d) < len(best): best = d
            if best is None: tot["no genmode"] += 1; continue
            for k, v in a.items():
                if v is None: unknown[k] += 1
            tot["same" if not best else "different"] += 1
            if best:
                k = tuple(x[0] for x in best)[:8]; diffs[k] += 1; ex.setdefault(k, (n, i, f[8], f[15][8:16], f[16][32:42], best[:6]))
    print(dict(tot)); print("errors", bad.most_common(5)); print("not written", unknown.most_common(12))
    for k, v in diffs.most_common(14): print(v, k, ex[k])


if __name__ == "__main__":
    if sys.argv[1] == "check": check(sys.argv[2], sys.argv[3:])
