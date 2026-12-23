r"""Stage 0: pre-link every RSO module of a game at a fixed address, for Ghidra (and later the translator).

Usage: python -I rsolink.py <extract/files> <out_dir> [game ...]   (games: fe MP1 MP2 MP3; default all)
For each game, every RSO in <game>/RSO/Production is placed, whole file + its .bss, one after another in
MEM1 right after the DOL image (so REL24 calls between RSO and DOL stay within +-32 MB, as at run time),
and both relocation tables are applied:
  internal: r_info>>8 = target section of the same module, S = section address
  external: r_info>>8 = import index, S = the import's address in selfile.sel (DOL) or another RSO's export;
            names that resolve nowhere go to the module's _unresolved function, as the SDK linker does.
  r_offset = offset in the module file; type (r_info & 0xFF): 1 ADDR32, 4 ADDR16_LO, 6 ADDR16_HA, 10 REL24.
Writes <out_dir>/<game>_rso.bin (the linked region, starting at the base address) and
<game>_rso_layout.txt with lines:
  BASE <hex>
  BLOCK <addr> <size> <x|w|b> <offset in .bin or -1 for bss> <module>.<section>
  LABEL <addr> <name>          (RSO exports, _prolog/_epilog/_unresolved, module headers)
  FUNC <addr>                  (function starts: ppcscan.rso_functions, rebased)
Checks printed per game: relocation counts, REL24 range, patch-site placeholders, where calls land.
Outputs are game-derived: keep them in extract/ (git-ignored), never commit.
Written 2026-12-04 for Prime Recomp (C:\phr).
"""
import os, struct, sys
from collections import Counter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dolinfo  # noqa: E402
import ppcscan  # noqa: E402

ALIGN = 32
T_ADDR32, T_LO, T_HA, T_REL24 = 1, 4, 6, 10


def up(x, a=ALIGN):
    return (x + a - 1) // a * a


def sel_symbols(root, g, dol):
    sel = dolinfo.parse_rso(open(os.path.join(root, g, "RSO", "Production", "selfile.sel"), "rb").read())
    base = dol.sel_base()
    return {n: base[si] + co for n, co, si in sel["exports"] if si in base}


def link_game(root, g, out):
    dol = ppcscan.Dol(os.path.join(root, "rs5%s_p.dol" % g.lower()))
    dol_end = max(max(s["addr"] + s["size"] for s in dol.secs), dol.bss_addr + dol.bss_size)
    BASE = up(dol_end, 0x10000) + 0x10000
    dolsym = sel_symbols(root, g, dol)

    rsodir = os.path.join(root, g, "RSO", "Production")
    mods = []
    addr = BASE
    for f in sorted(os.listdir(rsodir)):
        if not f.endswith(".rso"):
            continue
        b = bytearray(open(os.path.join(rsodir, f), "rb").read())
        r = dolinfo.parse_rso(bytes(b))
        m = dict(file=f, name=f[:-4], b=b, r=r, base=addr)
        bss_i = [i for i, (o, s) in enumerate(r["secs"]) if s and o == 0]
        m["bss_sec"] = bss_i[0] if bss_i else None
        m["bss_addr"] = up(addr + len(b))
        addr = up(m["bss_addr"] + (r["bss"] if bss_i else 0))
        m["secaddr"] = {i: (m["bss_addr"] if i == m["bss_sec"] else m["base"] + o)
                        for i, (o, s) in enumerate(r["secs"]) if s}
        mods.append(m)
    END = addr

    # exports of all modules (RSO-to-RSO links), by name
    rsosym = {}
    for m in mods:
        for n, co, si in m["r"]["exports"]:
            rsosym.setdefault(n, m["secaddr"][si] + co)

    st = Counter(); bad = Counter(); unres = Counter(); placeholder = Counter()
    for m in mods:
        b, r = m["b"], m["r"]
        code_sec = r["prolog_sec"]
        unres_addr = m["secaddr"][r["unres_sec"]] + r["unres"]
        imp_addr = []
        for n in r["imports"]:
            if n in dolsym:
                imp_addr.append(dolsym[n]); st["import from DOL"] += 1
            elif n in rsosym:
                imp_addr.append(rsosym[n]); st["import from RSO"] += 1
            else:
                imp_addr.append(unres_addr); unres[m["name"]] += 1
        for kind in ("int", "ext"):
            for j in range(r[kind + "_sz"] // 12):
                o, info, a = struct.unpack_from(">3I", b, r[kind + "_off"] + j * 12)
                t, k = info & 0xFF, info >> 8
                S = (m["secaddr"][k] if kind == "int" else imp_addr[k]) + a
                P = m["base"] + o
                st["%s type %d" % (kind, t)] += 1
                if t == T_ADDR32:
                    placeholder["ADDR32 old=%s" % ("0" if struct.unpack_from(">I", b, o)[0] == 0 else "x")] += 1
                    struct.pack_into(">I", b, o, S & 0xFFFFFFFF)
                elif t in (T_LO, T_HA):
                    v = S & 0xFFFF if t == T_LO else ((S + 0x8000) >> 16) & 0xFFFF
                    placeholder["ADDR16 old=%s" % ("0" if struct.unpack_from(">H", b, o)[0] == 0 else "x")] += 1
                    struct.pack_into(">H", b, o, v)
                elif t == T_REL24:
                    d = S - P
                    if not (-0x2000000 <= d < 0x2000000) or d & 3:
                        bad["REL24 out of range"] += 1
                        continue
                    w = struct.unpack_from(">I", b, o)[0]
                    placeholder["REL24 old=%08X" % (w & 0xFC000003)] += 1
                    if w & 0x03FFFFFC:
                        placeholder["REL24 old offset nonzero"] += 1
                    struct.pack_into(">I", b, o, (w & 0xFC000003) | (d & 0x03FFFFFC))
                    # where do calls land?
                    if kind == "ext":
                        st["call -> import"] += 1
                    elif k == code_sec:
                        st["call -> own code"] += 1
                    else:
                        bad["REL24 into non-code section %d" % k] += 1
                else:
                    bad["unknown type %d" % t] += 1

    # image + layout
    img = bytearray(END - BASE)
    lines = ["BASE %08X" % BASE]
    funcs = set(); labels = []
    for m in mods:
        b, r = m["b"], m["r"]
        img[m["base"] - BASE : m["base"] - BASE + len(b)] = b
        labels.append((m["base"], "%s_header" % m["name"]))
        for i, (o, s) in enumerate(r["secs"]):
            if not s:
                continue
            a = m["secaddr"][i]
            if i == m["bss_sec"]:
                lines.append("BLOCK %08X %X b -1 %s.bss" % (a, r["bss"], m["name"]))
            else:
                lines.append("BLOCK %08X %X %s %X %s.s%d" % (a, s, "x" if i == r["prolog_sec"] else "w",
                                                              a - BASE, m["name"], i))
        for n, co, si in r["exports"]:
            labels.append((m["secaddr"][si] + co, n))
        for tag, si, off in (("prolog", r["prolog_sec"], r["prolog"]), ("epilog", r["epilog_sec"], r["epilog"]),
                             ("unresolved", r["unres_sec"], r["unres"])):
            if si in m["secaddr"]:
                labels.append((m["secaddr"][si] + off, "%s__%s" % (m["name"], tag)))
        if r["prolog_sec"] in m["secaddr"] and r["secs"][r["prolog_sec"]][1]:
            for o in ppcscan.rso_functions(bytes(b), r):
                funcs.add(m["secaddr"][r["prolog_sec"]] + o)
    lines += ["LABEL %08X %s" % la for la in sorted(labels)]
    lines += ["FUNC %08X" % a for a in sorted(funcs)]
    os.makedirs(out, exist_ok=True)
    open(os.path.join(out, "%s_rso.bin" % g), "wb").write(img)
    with open(os.path.join(out, "%s_rso_layout.txt" % g), "w", encoding="utf-8") as fo:
        fo.write("\n".join(lines) + "\n")

    # check: external calls should land on DOL function starts known to ppcscan
    known = set()
    fp = os.path.join(os.path.dirname(out.rstrip("/\\")), "symbols", "%s_functions.txt" % g)
    if os.path.exists(fp):
        known = {int(l.split()[0], 16) for l in open(fp, encoding="utf-8")}
    land = Counter()
    for m in mods:
        b, r = m["b"], m["r"]
        for j in range(r["ext_sz"] // 12):
            o, info, a = struct.unpack_from(">3I", b, r["ext_off"] + j * 12)
            if info & 0xFF != T_REL24:
                continue
            w = struct.unpack_from(">I", b, o)[0]
            d = w & 0x03FFFFFC
            if d & 0x02000000:
                d -= 0x04000000
            t = (m["base"] + o + d) & 0xFFFFFFFF
            land["DOL function start" if t in known else ("RSO" if BASE <= t < END else "other DOL address")] += 1

    print("== %s: %d modules at 0x%08X..0x%08X (%.1f MB), DOL image ends 0x%08X" % (
        g, len(mods), BASE, END, (END - BASE) / 1048576.0, dol_end))
    print("  ", ", ".join("%s %d" % kv for kv in sorted(st.items())))
    print("   placeholders:", ", ".join("%s %d" % kv for kv in sorted(placeholder.items())))
    print("   problems:", dict(bad) or "none", "| unresolved imports:", dict(unres) or "none")
    print("   external REL24 calls land on:", dict(land))
    print("   labels %d, function starts %d" % (len(labels), len(funcs)))


def main():
    root, out = sys.argv[1], sys.argv[2]
    for g in sys.argv[3:] or ppcscan.GAMES:
        link_game(root, g, out)


if __name__ == "__main__":
    main()
