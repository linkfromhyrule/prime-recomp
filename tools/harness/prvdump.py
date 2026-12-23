r"""Read Prime Recomp test vectors (.prv, written by the recorder in our Dolphin build) and check them.

Usage: python -I prvdump.py <file.prv> [--dol extract/files] [--func ADDR] [-v]
Prints a summary (vectors per game, flags, sizes) and per-vector sanity checks:
  - in.pc == func, out.pc == in.lr, out.r1 == in.r1 (the call returned normally)
  - with --dol: every executed instruction word inside the DOL's .text equals the DOL on disc. A mismatch means
    the code was patched in RAM (PrimeHack mods, Dolphin patches): such vectors must not be used to test
    translated code. Code outside the DOL (RSO modules in the heap) is counted, not checked.
--func ADDR -v prints the vectors of one function in full (registers, ranges, MMIO).
Format: dolphin/Source/Core/Core/PrimeRecomp/PrvFormat.h (copy: C:\phr\notes\stage0-harness.md).
Written 2026-12-04 for Prime Recomp (C:\phr).
"""
import argparse, os, struct, sys
from collections import Counter, defaultdict

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import ppcscan  # noqa: E402

FILE_MAGIC, REC_MAGIC = 0x31565250, 0x31434556
STATE = struct.Struct("<8I8I32I32Q32Q")
HDR = struct.Struct("<II8sIIIIQIIII")
MMIO = struct.Struct("<IBBHQ")
FLAGS = {1: "HLE", 2: "TIMEBASE", 4: "MMIO", 8: "LC_DMA", 16: "RESERVATION"}
NAMES = ["pc", "lr", "ctr", "cr", "xer", "msr", "fpscr", "hid2"]


def state(b, o):
    v = STATE.unpack_from(b, o)
    s = dict(zip(NAMES, v[:8]))
    s["gqr"], s["gpr"], s["ps0"], s["ps1"] = v[8:16], v[16:48], v[48:80], v[80:112]
    return s


def ranges(b, o, n, pad):
    out = []
    for _ in range(n):
        a, ln = struct.unpack_from("<II", b, o); o += 8
        out.append((a, b[o:o + ln])); o += ln
        if pad:
            o += (-ln) & 3
    return out, o


def records(path):
    b = open(path, "rb").read()
    magic, ver, ssz, _ = struct.unpack_from("<4I", b, 0)
    if magic != FILE_MAGIC or ssz != STATE.size:
        raise SystemExit("not a PRV file (or state size %d != %d)" % (ssz, STATE.size))
    o = 16
    while o + 8 <= len(b):
        magic, body = struct.unpack_from("<II", b, o)
        if magic != REC_MAGIC:
            raise SystemExit("bad record at 0x%X" % o)
        end = o + 8 + body
        if end > len(b):
            print("truncated last record (recorder still running or killed)")
            return
        h = HDR.unpack_from(b, o)
        r = dict(game=h[2].rstrip(b"\0").decode(), func=h[3], flags=h[4], call=h[5], depth=h[6], instr=h[7])
        n_read, n_write, n_code, n_mmio = h[8:12]
        p = o + HDR.size
        r["in"] = state(b, p); p += STATE.size
        r["out"] = state(b, p); p += STATE.size
        r["read"], p = ranges(b, p, n_read, True)
        r["write"], p = ranges(b, p, n_write, True)
        r["code"], p = ranges(b, p, n_code, False)
        r["mmio"] = [MMIO.unpack_from(b, p + i * MMIO.size) for i in range(n_mmio)]
        yield r
        o = end


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("prv"); ap.add_argument("--dol"); ap.add_argument("--func"); ap.add_argument("-v", action="store_true")
    a = ap.parse_args()
    dols = {}
    want = int(a.func, 16) if a.func else None
    n = Counter(); flags = Counter(); funcs = defaultdict(set); bad = Counter(); code_chk = Counter()
    rd_bytes = wr_bytes = instr = 0; biggest = (0, None)
    for r in records(a.prv):
        g = r["game"]; n[g] += 1; funcs[g].add(r["func"])
        for bit, name in FLAGS.items():
            if r["flags"] & bit:
                flags[name] += 1
        if not r["flags"]:
            flags["clean"] += 1
        ri, ro = r["in"], r["out"]
        if ri["pc"] != r["func"]:
            bad["in.pc != func"] += 1
        if ro["pc"] != ri["lr"]:
            bad["out.pc != in.lr"] += 1
        if ro["gpr"][1] != ri["gpr"][1]:
            bad["r1 changed"] += 1
        rb = sum(len(d) for _, d in r["read"]); wb = sum(len(d) for _, d in r["write"])
        rd_bytes += rb; wr_bytes += wb; instr += r["instr"]
        biggest = max(biggest, (r["instr"], "%s %08X" % (g, r["func"])))
        if a.dol:
            if g not in dols:
                dols[g] = ppcscan.Dol(os.path.join(a.dol, "rs5%s_p.dol" % g.lower()))
            d = dols[g]; patched = False
            for addr, data in r["code"]:
                for i in range(0, len(data), 4):
                    w = struct.unpack_from(">I", data, i)[0]
                    if not d.in_text(addr + i):
                        code_chk["outside DOL"] += 1
                    elif d.word(addr + i) != w:
                        code_chk["patched words"] += 1; patched = True
                    else:
                        code_chk["match DOL"] += 1
            if patched:
                bad["ran patched code"] += 1
        if want is not None and r["func"] == want and a.v:
            print("== %s %08X call %d depth %d instr %d flags %s" % (g, r["func"], r["call"], r["depth"], r["instr"],
                  "|".join(v for k, v in FLAGS.items() if r["flags"] & k) or "-"))
            for side in ("in", "out"):
                s = r[side]
                print("  %-3s pc %08X lr %08X ctr %08X cr %08X xer %08X msr %08X fpscr %08X" % (
                    side, s["pc"], s["lr"], s["ctr"], s["cr"], s["xer"], s["msr"], s["fpscr"]))
                print("      r: " + " ".join("%08X" % x for x in s["gpr"]))
            for kind in ("read", "write"):
                for addr, data in r[kind][:16]:
                    print("  %-5s %08X +%d %s" % (kind, addr, len(data), data[:16].hex()))
                if len(r[kind]) > 16:
                    print("  ... %d more %s ranges" % (len(r[kind]) - 16, kind))
            print("  code: " + ", ".join("%08X+%d" % (x, len(c)) for x, c in r["code"][:12]))
            for m in r["mmio"][:16]:
                where = "spr %d" % (m[0] - 0xFFFF0000) if m[0] >= 0xFFFF0000 else "%08X" % m[0]
                print("  mmio %s %s size %d value %X" % ("W" if m[2] else "R", where, m[1], m[4]))
    total = sum(n.values())
    print("%s: %d vectors" % (a.prv, total))
    for g in n:
        print("  %s: %d vectors over %d functions" % (g, n[g], len(funcs[g])))
    print("  flags:", dict(flags))
    print("  data read %d bytes, written %d bytes, %d instructions (largest: %d, %s)" % (
        rd_bytes, wr_bytes, instr, biggest[0], biggest[1]))
    print("  sanity problems:", dict(bad) or "none")
    if a.dol:
        print("  code words:", dict(code_chk))


if __name__ == "__main__":
    main()
