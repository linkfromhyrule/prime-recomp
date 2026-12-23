r"""Stage 0 step 2 (no Ghidra yet): symbols + function discovery + instruction mix for Prime Trilogy.

Usage: python -I ppcscan.py <extract/files> <out_dir>
For each game (fe, MP1, MP2, MP3):
  - places selfile.sel exports at DOL addresses (ELF section -> DOL section map below),
  - resolves every RSO import name against the SEL (and other RSOs' exports),
  - finds function starts in DOL text and in each RSO's code section,
  - counts instruction classes (paired singles, FP, system ops) for the translator.
Writes <out_dir>/<game>_symbols.txt (addr kind name [demangled]), <game>_functions.txt
(addr size source name) and <game>_rso_functions.txt; prints a summary.
Outputs are derived from game files: keep them in extract/ (git-ignored), never commit.

ELF section numbers in selfile.sel (CodeWarrior Wii ELF), verified 2026-12-03 against
vtable contents and r13/r2 offsets used by code:
  1 .init -> DOL text0      2 .text -> text1       5 .rodata -> data4   6 .data -> data5
  7 .bss  -> bss start      8 .sdata -> data6      9 .sdata2 -> data7   11 .sbss -> end of data6
  65521 SHN_ABS (_SDA_BASE_ = data6+0x8000 = r13, _SDA2_BASE_ = data7+0x8000 = r2)
Written 2026-12-03 for Prime Recomp (C:\phr).
"""
import os, re, struct, sys
from collections import Counter, defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dolinfo  # noqa: E402

GAMES = ["fe", "MP1", "MP2", "MP3"]


# ------------------------------------------------------------ demangling (names only, no args)
def _parse_qual(s, i):
    """Parse a CW qualified name at s[i:]: <len><id> or Q<n><len><id>...; return (parts, next_i)."""
    if i < len(s) and s[i] == "Q" and i + 1 < len(s) and s[i + 1].isdigit():
        n = int(s[i + 1]); i += 2; parts = []
        for _ in range(n):
            p, i = _parse_qual(s, i)
            if p is None:
                return None, i
            parts += p
        return parts, i
    m = re.match(r"\d+", s[i:])
    if not m:
        return None, i
    ln = int(m.group()); i += len(m.group())
    return [s[i : i + ln]], i + ln


def demangle(name):
    k = name.find("__", 1)
    while k > 0:
        base, rest = name[:k], name[k + 2 :]
        if rest and (rest[0].isdigit() or rest[0] == "Q"):
            parts, j = _parse_qual(rest, 0)
            if parts and all(parts):
                base = {"__ct": parts[-1].split("<")[0], "__dt": "~" + parts[-1].split("<")[0]}.get(base, base)
                if base.startswith("__vt"):
                    return "vtable for " + "::".join(parts)
                return "::".join(parts + [base])
        elif rest.startswith("F"):
            return base + "()"
        k = name.find("__", k + 1)
    return ""


# ------------------------------------------------------------ DOL helpers
class Dol:
    def __init__(self, path):
        self.b = open(path, "rb").read()
        d = dolinfo.parse_dol(self.b)
        self.secs = d["secs"]; self.entry = d["entry"]
        self.bss_addr, self.bss_size = d["bss_addr"], d["bss_size"]
        self.S = {s["name"]: s for s in self.secs}
        self.text = [s for s in self.secs if s["kind"] == "text"]

    def word(self, a):
        for s in self.secs:
            if s["addr"] <= a < s["addr"] + s["size"]:
                return struct.unpack_from(">I", self.b, s["off"] + a - s["addr"])[0]
        return None

    def in_text(self, a):
        return any(s["addr"] <= a < s["addr"] + s["size"] for s in self.text)

    def sel_base(self):
        S = self.S
        return {1: S["text0"]["addr"], 2: S["text1"]["addr"], 5: S["data4"]["addr"], 6: S["data5"]["addr"],
                7: self.bss_addr, 8: S["data6"]["addr"], 9: S["data7"]["addr"],
                11: S["data6"]["addr"] + S["data6"]["size"], 65521: 0}

    def words(self, sec):
        b = self.b
        for i in range(0, sec["size"], 4):
            yield sec["addr"] + i, struct.unpack_from(">I", b, sec["off"] + i)[0]


# ------------------------------------------------------------ instruction classes
LOADSTORE = set(range(32, 56))
FPU = {48, 49, 50, 51, 52, 53, 54, 55, 59, 63}
PSQ = {56, 57, 60, 61}


def iclass(w):
    op = w >> 26
    if op == 4:
        return "paired-single (op4)"
    if op in PSQ:
        return "psq_l/psq_st"
    if op in (16, 18) or (op == 19 and ((w >> 1) & 0x3FF) in (16, 528)):
        return "branch"
    if op == 17 or (op == 19 and ((w >> 1) & 0x3FF) in (50, 150)) or (op == 31 and ((w >> 1) & 0x3FF) in (146, 83, 595, 210, 659, 242, 306, 566, 370, 498, 854, 86, 470, 982, 54, 278, 1014)):
        return "system (sc/rfi/msr/sr/tlb/cache/sync)"
    if op == 31 and ((w >> 1) & 0x3FF) in (339, 467, 371):
        return "mfspr/mtspr (mostly mflr/mtlr)"
    if op in FPU or op in (59, 63):
        return "float (incl. lfs/stfd)"
    if op in LOADSTORE or (op == 31 and ((w >> 1) & 0x3FF) in (23, 55, 87, 119, 151, 183, 215, 247, 279, 311, 343, 375, 407, 439, 535, 567, 599, 631, 663, 695, 727, 759, 790, 918, 534, 662, 20, 150, 533, 661, 597, 725)):
        return "load/store"
    if w == 0:
        return "zero (padding/data)"
    return "integer/cr/other"


def branch_target(w, pc):
    op = w >> 26
    if op == 18:
        li = w & 0x03FFFFFC
        if li & 0x02000000:
            li -= 0x04000000
        return (li if w & 2 else pc + li) & 0xFFFFFFFF, bool(w & 1), True
    return None, False, False


def is_terminator(w):
    op = w >> 26
    if w == 0x4E800020:  # blr
        return True
    if op == 18 and not (w & 1):  # b (unconditional, no link): tail call or jump
        return True
    if op == 19 and ((w >> 1) & 0x3FF) == 528 and ((w >> 21) & 0x14) == 0x14 and not (w & 1):  # bctr
        return True
    if w == 0x4C000064:  # rfi
        return True
    return False


STWU_R1 = 0x94210000  # stwu r1,-X(r1)


def find_functions(dol, seeds):
    """Return {addr: source} of function starts in DOL text."""
    starts = dict(seeds)
    lis = {}
    for sec in dol.text:
        prev = None
        for pc, w in dol.words(sec):
            op = w >> 26
            tgt, link, _ = branch_target(w, pc)
            if tgt is not None and link and dol.in_text(tgt):
                starts.setdefault(tgt, "bl")
            # lis rX,hi ; addi rY,rX,lo  -> code pointer (function pointer loads)
            if op == 15 and ((w >> 16) & 31) == 0:
                lis[(w >> 21) & 31] = (w & 0xFFFF) << 16
            elif op == 14 and ((w >> 16) & 31) in lis:
                lo = w & 0xFFFF
                a = (lis[(w >> 16) & 31] + (lo - ((lo & 0x8000) << 1))) & 0xFFFFFFFF
                if dol.in_text(a) and a % 4 == 0:
                    starts.setdefault(a, "lis/addi")
            if tgt is not None or is_terminator(w):
                lis.clear()
            # after a terminator, a stwu r1 prologue starts a new function
            if prev is not None and is_terminator(prev) and (w & 0xFFFF0000) == STWU_R1:
                starts.setdefault(pc, "prologue")
            prev = w
    # code pointers stored in data (vtables, callback tables)
    for sec in dol.secs:
        if sec["kind"] != "data":
            continue
        for a, w in dol.words(sec):
            if w % 4 == 0 and dol.in_text(w):
                starts.setdefault(w, "data-ptr")
    # first non-zero word after a terminator + zero padding
    for sec in dol.text:
        prev = None
        for pc, w in dol.words(sec):
            if prev == 0 and w != 0 and pc not in starts:
                starts[pc] = "after-pad"
            prev = w
    return starts


def sizes(starts, ends_of):
    """starts: sorted list; ends_of: callable(addr)->section end. Size = next start (same section) - start."""
    out = {}
    for i, a in enumerate(starts):
        end = ends_of(a)
        nxt = starts[i + 1] if i + 1 < len(starts) else end
        out[a] = min(nxt, end) - a
    return out


# ------------------------------------------------------------ RSO helpers
def rso_relocs(b, off, sz):
    return [struct.unpack_from(">3I", b, off + i * 12) for i in range(sz // 12)]


def rso_functions(b, r):
    """Function starts (offsets within the code section) for one RSO."""
    cs = r["prolog_sec"]; coff, csz = r["secs"][cs]
    starts = {r["prolog"]: "_prolog", r["epilog"]: "_epilog", r["unres"]: "_unresolved"}
    for o, info, add in rso_relocs(b, r["int_off"], r["int_sz"]):
        if (info >> 8) == cs and (info & 0xFF) in (1, 4, 6, 10):
            # ADDR16_LO/HA pairs and ADDR32 to code are function pointers; REL24 are calls
            starts.setdefault(add, {1: "reloc-addr32", 4: "reloc-lo", 6: "reloc-ha", 10: "reloc-rel24"}[info & 0xFF])
    prev = None
    for i in range(0, csz, 4):
        w = struct.unpack_from(">I", b, coff + i)[0]
        if (w >> 26) == 18 and (w & 1) and not (w & 2):
            li = w & 0x03FFFFFC
            if li & 0x02000000:
                li -= 0x04000000
            t = i + li
            if 0 <= t < csz and li != 0:
                starts.setdefault(t, "bl")
        if prev is not None and is_terminator(prev) and (w & 0xFFFF0000) == STWU_R1:
            starts.setdefault(i, "prologue")
        if prev == 0 and w != 0:
            starts.setdefault(i, "after-pad")
        prev = w
    return {k: v for k, v in starts.items() if 0 <= k < csz}


# ------------------------------------------------------------ main
def run_game(root, g, out):
    dol = Dol(os.path.join(root, "rs5%s_p.dol" % g.lower()))
    selp = os.path.join(root, g, "RSO", "Production", "selfile.sel")
    sel = dolinfo.parse_rso(open(selp, "rb").read())
    base = dol.sel_base()
    syms = []
    unmapped = Counter()
    for n, co, si in sel["exports"]:
        if si not in base:
            unmapped[si] += 1
            continue
        a = base[si] + co
        kind = "func" if si in (1, 2) else ("abs" if si == 65521 else "data")
        syms.append((a, kind, n))
    syms.sort()
    names = {n for _, _, n in syms}

    # RSO exports/imports
    rsodir = os.path.join(root, g, "RSO", "Production")
    rsos = {}
    for f in sorted(os.listdir(rsodir)):
        if f.endswith(".rso"):
            b = open(os.path.join(rsodir, f), "rb").read()
            rsos[f] = (b, dolinfo.parse_rso(b))
    rso_exports = {n for b, r in rsos.values() for n, _, _ in r["exports"]}
    imp_sel = imp_rso = 0; unresolved = Counter(); import_use = Counter()
    for f, (b, r) in rsos.items():
        for n in r["imports"]:
            import_use[n] += 1
            if n in names:
                imp_sel += 1
            elif n in rso_exports:
                imp_rso += 1
            else:
                unresolved[n] += 1

    # DOL functions
    seeds = {a: "sel" for a, k, n in syms if k == "func"}
    seeds[dol.entry] = "entry"
    starts = find_functions(dol, seeds)
    starts = {a: s for a, s in starts.items() if dol.word(a) not in (0, None)}
    order = sorted(starts)

    def sec_end(a):
        for s in dol.text:
            if s["addr"] <= a < s["addr"] + s["size"]:
                return s["addr"] + s["size"]
    sz = sizes(order, sec_end)
    symname = {a: n for a, k, n in syms if k == "func"}
    src = Counter(starts.values())
    text_total = sum(s["size"] for s in dol.text)
    big = sorted(((sz[a], a) for a in order), reverse=True)[:5]

    # instruction mix
    mix = Counter()
    for sec in dol.text:
        for _, w in dol.words(sec):
            mix[iclass(w)] += 1

    # RSO functions
    rso_fn = []; rso_mix = Counter()
    for f, (b, r) in rsos.items():
        st = rso_functions(b, r)
        coff, csz = r["secs"][r["prolog_sec"]]
        so = sorted(st)
        for i, o in enumerate(so):
            rso_fn.append((f, o, (so[i + 1] if i + 1 < len(so) else csz) - o, st[o]))
        for i in range(0, csz, 4):
            rso_mix[iclass(struct.unpack_from(">I", b, coff + i)[0])] += 1

    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "%s_symbols.txt" % g), "w", encoding="utf-8") as fo:
        for a, k, n in syms:
            fo.write("%08X %-4s %s %s\n" % (a, k, n, demangle(n)))
    with open(os.path.join(out, "%s_functions.txt" % g), "w", encoding="utf-8") as fo:
        for a in order:
            n = symname.get(a, "fn_%08X" % a)
            fo.write("%08X %6d %-9s %s %s\n" % (a, sz[a], starts[a], n, demangle(n) if a in symname else ""))
    with open(os.path.join(out, "%s_rso_functions.txt" % g), "w", encoding="utf-8") as fo:
        for f, o, s, why in rso_fn:
            fo.write("%s +%06X %6d %s\n" % (f, o, s, why))

    named = sum(1 for a in order if a in symname)
    print("== %s  (%s)" % (g, sel["name"]))
    print("  SEL symbols placed: %d (func %d, data %d, abs %d); unmapped ELF sections: %s" % (
        len(syms), sum(k == "func" for _, k, _ in syms), sum(k == "data" for _, k, _ in syms),
        sum(k == "abs" for _, k, _ in syms), dict(unmapped) or "none"))
    print("  RSO imports: %d (from SEL %d, from other RSOs %d, unresolved %d)" % (
        imp_sel + imp_rso + sum(unresolved.values()), imp_sel, imp_rso, sum(unresolved.values())))
    if unresolved:
        print("    unresolved:", ", ".join("%s x%d" % kv for kv in unresolved.most_common(8)))
    print("  DOL functions: %d over %d bytes of text (avg %d bytes); named by SEL: %d" % (
        len(order), text_total, text_total // max(1, len(order)), named))
    print("    start sources:", ", ".join("%s %d" % kv for kv in src.most_common()))
    print("    largest:", ", ".join("%08X %d" % (a, s) for s, a in big))
    print("  RSO functions: %d in %d modules" % (len(rso_fn), len(rsos)))
    tot = sum(mix.values())
    print("  DOL instruction mix (%d words):" % tot)
    for k, v in mix.most_common():
        print("    %-40s %9d  %5.2f%%" % (k, v, 100.0 * v / tot))
    rt = sum(rso_mix.values())
    if rt:
        print("  RSO paired-single words: %d of %d" % (rso_mix["paired-single (op4)"] + rso_mix["psq_l/psq_st"], rt))
    return dict(funcs=len(order), rso_funcs=len(rso_fn), named=named, mix=mix)


def main():
    root, out = sys.argv[1], sys.argv[2]
    for g in GAMES:
        run_game(root, g, out)
        print()


if __name__ == "__main__":
    main()
