"""Renderer step 5.3: pipelines that differ only in TEV settings without any effect on the picture.
canon(u) takes a decoded pipeline (uidconv.decode + normalise) and blanks what the result can't depend on: the final alpha when
nothing reads it, combiners whose output is never read, constant / raster / texture selectors of inputs that are not used.
The app does the same in PhrShaderGen::RemoveUnusedTev; this copy serves captures and lists made without it."""
import sys
sys.path.insert(0, "C:/phr/tools/shaders")
import uidconv as c

C_IN = {0: "cp", 1: "ap", 2: "c0", 3: "a0", 4: "c1", 5: "a1", 6: "c2", 7: "a2"}  # colour inputs that are registers
A_IN = {0: "ap", 1: "a0", 2: "a1", 3: "a2"}
DEST = ("p", "0", "1", "2")
KEEP_C, KEEP_A = 0xFFF0, 0xFF80  # "prev = prev": what an unused combiner becomes (PhrShaderGen::RemoveUnusedTev)


def alpha_read(u):
    """Does anything after the last stage read its alpha?"""
    b = u["blend"]
    if u["ps.Pretest"] != 2 or u["ps.uint_output"] or b >> 1 & 1:
        return True
    if b >> 4 & 1 and not u["ps.useDstAlpha"]:
        return True
    return bool(b & 1 and b >> 3 & 1 and ((b >> 11 & 7) in (4, 5) or (b >> 8 & 7) in (4, 5)))


def canon(u):
    u = dict(u); n = u["ps.tevstages"]
    get = lambda i, f: u[f"ps.s{i}.{f}"]
    live = {"c" + DEST[get(n, "cc") >> 22 & 3]} if u["blend"] >> 3 & 1 or u["blend"] >> 1 & 1 else set()
    if alpha_read(u):
        live.add("a" + DEST[get(n, "ac") >> 22 & 3])
    for i in range(n, -1, -1):
        cc, ac = get(i, "cc"), get(i, "ac")
        cd, ad = "c" + DEST[cc >> 22 & 3], "a" + DEST[ac >> 22 & 3]
        cl, al = cd in live, ad in live
        live -= {cd, ad}
        ci = [cc >> s & 15 for s in (12, 8, 4, 0)] if cl else []
        ai = [ac >> s & 7 for s in (13, 10, 7, 4)] if al else []
        if al and ac >> 16 & 3 == 3 and ac >> 20 & 3 != 3:  # an alpha compare of colour inputs reads the colour ones too
            ci = [cc >> s & 15 for s in (12, 8, 4, 0)]; cl = True
        live |= {C_IN[x] for x in ci if x in C_IN} | {A_IN[x] for x in ai if x in A_IN}
        if not cl:
            u[f"ps.s{i}.cc"] = KEEP_C
        if not al:
            u[f"ps.s{i}.ac"] = KEEP_A
        if 14 not in ci:
            u[f"ps.s{i}.kc"] = 0
        if 6 not in ai:
            u[f"ps.s{i}.ka"] = 0
        if not (10 in ci or 11 in ci or 5 in ai):
            for f in ("chan", "rr", "rg", "rb", "ra"):
                u[f"ps.s{i}.{f}"] = 0
        if not (8 in ci or 9 in ci or 4 in ai):
            for f in ("tr", "tg", "tb", "ta"):
                u[f"ps.s{i}.{f}"] = 0
    return u
