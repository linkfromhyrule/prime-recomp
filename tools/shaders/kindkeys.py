"""Step 5.3: which model keys (the template model id: blend byte + draw flags) each material kind is drawn with, from
PHR_CALLLOG CPU logs. Prints "K KIND MODEL..." lines for the generator's template file.
Usage: kindkeys.py MATERIALS_WITH_KIND CPULOG... (materials file lines: "KIND HEX")."""
import collections, sys
kinds = {}
for l in open(sys.argv[1]):
    k, h = l.split()
    kinds[bytes.fromhex(h)] = k.split('+')
lens = sorted({len(b) for b in kinds})
seen = collections.defaultdict(set)
for f in sys.argv[2:]:
    for l in open(f):
        p = l.split()
        if 'lr' not in p or len(p) < 15:
            continue
        model, mat = p[-2], bytes.fromhex(p[-1])
        for n in lens:
            if n <= len(mat) and mat[:n] in kinds:
                for k in kinds[mat[:n]]:
                    seen[k].add(model[:2] + model[4:8])
                break
for k in sorted(seen):
    print('K', k, ' '.join(sorted(seen[k])))
