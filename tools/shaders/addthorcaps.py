"""Step 5.3: adds Thor play captures (PHR_LISTGEN_CAPTURE, format 4) to the three games' list files as E lines.
A capture holds every pipeline drawn in one app session, in first-drawn order, with no game marker, so each is named with
what is known about its session:
  p1:FILE     Prime 1 only: all drawn go to Prime 1 (as mergecaptures.py does)
  split:FILE  Prime 1 first, then other games: the Prime 1 stretch ends at the last pipeline drawn in Prime 1 before (P1REF:
              earlier Prime-1-only Thor captures); after it, the pipelines no list had (LISTED 0) go to Prime 2 and Prime 3
  GAMES:FILE  games mixed (e.g. 13: state loads of Prime 1 and 3): pipelines drawn in Prime 1 before go to Prime 1, the ones
              no list had go to every game named
An entry in a game it was not drawn in costs ~12 KB of driver memory and one background compile, nothing else.
Usage: python -I tools/shaders/addthorcaps.py LISTDIR OUTDIR P1REF... -- KIND:CAPTURE...
Game-derived data: outputs under extract/ and dolphin/**/Sys/PrimeRecomp/ only (git-ignored)."""
import sys

HEADER = "H phrlistgen 4 bp 1024 xf 16736 decl 244 uid 8"
args = sys.argv[1:]
cut = args.index("--")
listdir, outdir, refs, caps = args[0], args[1], args[2:cut], args[cut + 1:]


def plines(path):
    with open(path) as f:
        if f.readline().strip() != HEADER:
            sys.exit(f"{path}: not a format 4 capture")
        return [l.split() for l in f if l.endswith("\n") and l.startswith("P ") and len(l.split()) == 8]


p1 = {w[1] for r in refs for w in plines(r)}
add = {1: [], 2: [], 3: []}
for arg in caps:
    kind, c = arg.split(":", 1)
    P = plines(c)
    if kind == "p1":
        hi = len(P) - 1
    elif kind == "split":
        hits = [i for i, w in enumerate(P) if w[1] in p1]
        hi = hits[-1] if hits else -1
    else:
        hi = -1
    n = {1: 0, 2: 0, 3: 0}
    for i, w in enumerate(P):
        state = " ".join(w[3:])
        to = [1] if i <= hi else [2, 3] if kind == "split" and w[2] == "0" else []
        if kind not in ("p1", "split"):
            to = [1] if w[1] in p1 else [int(g) for g in kind] if w[2] == "0" else []
        for g in to:
            add[g].append(state)
            n[g] += 1
        if kind in ("p1", "split") and i <= hi:
            p1.add(w[1])  # known Prime 1 pipelines for the mixed captures after it
    print(f"{kind}:{c.split('/')[-1]}: {len(P)} drawn, to Prime 1/2/3: {n[1]}/{n[2]}/{n[3]}")

for g in (1, 2, 3):
    name = f"mp{g}_listgen.txt"
    lines = open(f"{listdir}/{name}").read().split("\n")
    assert lines[0] == HEADER and lines[-1] == "" and lines[-2].startswith("Z "), name
    body = lines[1:-2]
    have = {l[2:] for l in body if l.startswith("E ")}
    new = sorted(set(s for s in add[g] if s not in have))
    last_e = max((i for i, l in enumerate(body) if l.startswith("E ")), default=len(body) - 1)
    body = body[:last_e + 1] + ["E " + s for s in new] + body[last_e + 1:]
    open(f"{outdir}/{name}", "w", newline="\n").write("\n".join([HEADER] + body + [f"Z {len(body)}"]) + "\n")
    print(f"{name}: {len(have)} engine lines, {len(new)} added")
