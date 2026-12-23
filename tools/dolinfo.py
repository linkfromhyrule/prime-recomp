r"""Inventory of Wii/GameCube executables: DOL, REL, RSO and SEL files.

Usage: python -I dolinfo.py [-v] <file-or-dir> ...
  DOL: text/data sections (file offset, load address, size), bss, entry point.
  REL: module id, sections (exec flag), imports (module ids + relocation counts).
  RSO: (Nintendo's named dynamic modules, used by Prime Trilogy) name, sections,
       prolog/epilog/unresolved, bss, exports and imports (named symbols).
  SEL: the static export list of a DOL (an RSO without code): the DOL symbols
       that RSO modules may import, by name.
With -v, RSO/SEL import and export names are listed too.
A directory is scanned recursively. Prints a summary line per file and totals.
Written 2026-12-03 for Prime Recomp (C:\phr); reads files only.
"""
import os, struct, sys
from collections import Counter

U32 = lambda b, o: struct.unpack_from(">I", b, o)[0]


def cstr(b, o):
    e = b.index(b"\0", o)
    return b[o:e].decode("latin-1")


# ---------------------------------------------------------------- DOL
def parse_dol(b):
    offs = struct.unpack_from(">18I", b, 0)
    addrs = struct.unpack_from(">18I", b, 0x48)
    sizes = struct.unpack_from(">18I", b, 0x90)
    bss_addr, bss_size, entry = struct.unpack_from(">3I", b, 0xD8)
    secs = []
    for i in range(18):
        if sizes[i]:
            kind = "text" if i < 7 else "data"
            idx = i if i < 7 else i - 7
            secs.append(dict(name="%s%d" % (kind, idx), kind=kind, off=offs[i], addr=addrs[i], size=sizes[i]))
    return dict(secs=secs, bss_addr=bss_addr, bss_size=bss_size, entry=entry)


def show_dol(path, b, v):
    d = parse_dol(b)
    print("DOL %s  (%d bytes)" % (path, len(b)))
    print("  entry 0x%08X   bss 0x%08X..0x%08X (%d)" % (d["entry"], d["bss_addr"], d["bss_addr"] + d["bss_size"], d["bss_size"]))
    for s in d["secs"]:
        print("  %-6s file 0x%07X  0x%08X..0x%08X  %9d" % (s["name"], s["off"], s["addr"], s["addr"] + s["size"], s["size"]))
    text = sum(s["size"] for s in d["secs"] if s["kind"] == "text")
    data = sum(s["size"] for s in d["secs"] if s["kind"] == "data")
    lo = min(s["addr"] for s in d["secs"])
    hi = max(max(s["addr"] + s["size"] for s in d["secs"]), d["bss_addr"] + d["bss_size"])
    print("  text %d  data %d  bss %d  image 0x%08X..0x%08X" % (text, data, d["bss_size"], lo, hi))
    return dict(kind="dol", text=text, data=data, bss=d["bss_size"])


# ---------------------------------------------------------------- REL
def show_rel(path, b, v):
    mid, _, _, nsec, secoff, nameoff, namesz, ver, bss = struct.unpack_from(">9I", b, 0)
    impoff, impsz = struct.unpack_from(">II", b, 0x28)
    prs, eps, uns = b[0x30], b[0x31], b[0x32]
    print("REL %s  id %d  version %d  sections %d  bss %d" % (path, mid, ver, nsec, bss))
    text = data = 0
    for i in range(nsec):
        o, s = struct.unpack_from(">II", b, secoff + i * 8)
        if not s:
            continue
        ex = o & 1
        print("  sec %2d %s off 0x%06X size %8d" % (i, "X" if ex else "-", o & ~3, s))
        if ex:
            text += s
        elif o:
            data += s
    print("  prolog sec %d epilog sec %d unresolved sec %d" % (prs, eps, uns))
    for i in range(impsz // 8):
        m, ro = struct.unpack_from(">II", b, impoff + i * 8)
        print("  imports from module %d (relocs @0x%X)" % (m, ro))
    return dict(kind="rel", text=text, data=data, bss=bss)


# ---------------------------------------------------------------- RSO / SEL
def parse_rso(b):
    h = struct.unpack_from(">8I", b, 0)
    r = dict(nsec=h[2], secoff=h[3], name=b[h[4] : h[4] + h[5]].decode("latin-1") if h[5] else "",
             version=h[6], bss=h[7])
    r["prolog_sec"], r["epilog_sec"], r["unres_sec"], r["bss_sec"] = b[0x20:0x24]
    r["prolog"], r["epilog"], r["unres"] = struct.unpack_from(">3I", b, 0x24)
    (r["int_off"], r["int_sz"], r["ext_off"], r["ext_sz"], r["exp_off"], r["exp_sz"], r["exp_names"],
     r["imp_off"], r["imp_sz"], r["imp_names"]) = struct.unpack_from(">10I", b, 0x30)
    r["secs"] = [struct.unpack_from(">II", b, r["secoff"] + i * 8) for i in range(r["nsec"])]
    r["exports"] = []
    for i in range(r["exp_sz"] // 16):
        no, co, si, hs = struct.unpack_from(">4I", b, r["exp_off"] + i * 16)
        r["exports"].append((cstr(b, r["exp_names"] + no), co, si))
    r["imports"] = []
    for i in range(r["imp_sz"] // 12):
        no, co, eo = struct.unpack_from(">3I", b, r["imp_off"] + i * 12)
        r["imports"].append(cstr(b, r["imp_names"] + no))
    return r


def show_rso(path, b, v, sel=False):
    r = parse_rso(b)
    print("%s %s  name %r  version %d  sections %d  bss %d" % ("SEL" if sel else "RSO", path, r["name"], r["version"], r["nsec"], r["bss"]))
    text = data = 0
    exp_by_sec = Counter(si for _, _, si in r["exports"])
    for i, (o, s) in enumerate(r["secs"]):
        if not s:
            continue
        tag = []
        if i == r["prolog_sec"] and not sel:
            tag.append("code(prolog)")
        if i == r["bss_sec"] and not sel:
            tag.append("bss")
        if exp_by_sec[i]:
            tag.append("%d exports" % exp_by_sec[i])
        print("  sec %2d off 0x%08X size %8d  %s" % (i, o, s, " ".join(tag)))
        if sel:
            continue
        if i == r["prolog_sec"]:
            text += s
        elif o:
            data += s
    if not sel:
        print("  prolog sec %d +0x%X  epilog sec %d +0x%X  unresolved sec %d +0x%X" % (
            r["prolog_sec"], r["prolog"], r["epilog_sec"], r["epilog"], r["unres_sec"], r["unres"]))
        print("  relocations: internal %d  external %d" % (r["int_sz"] // 12, r["ext_sz"] // 12))
    print("  exports %d  imports %d" % (len(r["exports"]), len(r["imports"])))
    if v:
        for n, co, si in r["exports"]:
            print("    export sec %2d +0x%06X %s" % (si, co, n))
        for n in r["imports"]:
            print("    import %s" % n)
    return dict(kind="sel" if sel else "rso", text=text, data=data, bss=r["bss"],
                exports=len(r["exports"]), imports=len(r["imports"]), name=r["name"])


# ---------------------------------------------------------------- main
def files(args):
    for a in args:
        if os.path.isdir(a):
            for root, _, fs in os.walk(a):
                for f in sorted(fs):
                    yield os.path.join(root, f)
        else:
            yield a


def main():
    args = sys.argv[1:]
    v = "-v" in args
    args = [a for a in args if a != "-v"]
    tot = Counter()
    for p in files(args):
        ext = os.path.splitext(p)[1].lower()
        if ext not in (".dol", ".rel", ".rso", ".sel"):
            continue
        b = open(p, "rb").read()
        if ext == ".dol":
            r = show_dol(p, b, v)
        elif ext == ".rel":
            r = show_rel(p, b, v)
        else:
            r = show_rso(p, b, v, sel=ext == ".sel")
        for k in ("text", "data", "bss"):
            tot[r["kind"] + "_" + k] += r[k]
        tot[r["kind"] + "_count"] += 1
        print()
    for k in ("dol", "rel", "rso", "sel"):
        if tot[k + "_count"]:
            print("TOTAL %s: %d files  text %d  data %d  bss %d" % (
                k.upper(), tot[k + "_count"], tot[k + "_text"], tot[k + "_data"], tot[k + "_bss"]))


if __name__ == "__main__":
    main()
