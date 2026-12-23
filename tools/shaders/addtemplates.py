"""Step 5.3: a template file plus another game's T lines (drawing contexts) and K lines (model keys per material kind).
The other game's E lines are left out: the app adds both games' lists to the same pipelines anyway.
Usage: python -I tools/shaders/addtemplates.py BASE OTHER OUT     (2026-12-15: Prime 2 + Prime 1's raised the share of an
unseen Prime 2 scene's pipelines in the list from 75% to 82% and from 62% to 78%, with Prime 1's E lines)"""
import sys
base, other = ([l for l in open(p).read().split("\n") if l] for p in sys.argv[1:3])
if base[0] != other[0]:
    sys.exit("the headers differ")
body = list(dict.fromkeys([l for l in base[1:] if l[0] not in "KZ"] + [l for l in other[1:] if l[0] == "T"]))
keys = {}
for l in base[1:] + other[1:]:
    if l[0] == "K":
        w = l.split()
        keys.setdefault(w[1], set()).update(w[2:])
body += [f"K {k} " + " ".join(sorted(v)) for k, v in sorted(keys.items())]
open(sys.argv[3], "w", newline="\n").write("\n".join([base[0]] + body + [f"Z {len(body)}"]) + "\n")
print(f"{sum(l[0] == 'T' for l in body)} templates, {sum(l[0] == 'E' for l in body)} engine, {len(body)} lines")
