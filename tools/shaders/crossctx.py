"""Step 5.3: expand captured templates so each material-flag group (flags & MASK) gets every combination of the context
settings seen in that group: cull (genMode bits 14-15), fog type (BP 0xF1 bits 21-23), z mode (BP 0x40), blend (BP 0x41).
Base templates = one per distinct (group, appended stages/texgens, primitive). Usage: crossctx.py IN OUT [MASK hex] [EXCL hex] [--variants]."""
import struct, sys, itertools
src, dst = sys.argv[1], sys.argv[2]
args = [a for a in sys.argv[3:] if not a.startswith('--')]
mask = int(args[0], 16) if args else 0xB0
excl = int(args[1], 16) if len(args) > 1 else None
reg = lambda bp, r: struct.unpack_from('<I', bp, 4 * r)[0]
def put(bp, r, v): struct.pack_into('<I', bp, 4 * r, v)
T, V = [], []
for l in open(src):
    f = l.rstrip('\n').split(' ')
    if f[0] == 'V': V.append(l); continue
    if f[0] != 'T' or int(f[2], 16) == excl: continue
    T.append(f)
groups = {}
for f in T:
    bp = bytes.fromhex(f[10]); g = groups.setdefault(int(f[2], 16) & mask, dict(cull=set(), fog=set(), z=set(), blend=set(), base={}))
    g['cull'].add(reg(bp, 0) >> 14 & 3); g['fog'].add(reg(bp, 0xF1) >> 21 & 7); g['z'].add(reg(bp, 0x40)); g['blend'].add(reg(bp, 0x41))
    n, d = int(f[5]), int(f[6])
    key = (tuple(reg(bp, 0xC0 + 2 * j) for j in range(n, d)), tuple(reg(bp, 0xC1 + 2 * j) for j in range(n, d)), f[3], f[4], f[9])
    g['base'].setdefault(key, f)
out = 0
if '--variants' in sys.argv:  # keep every template whole; add only the cull and fog values seen in its group
    seen = set()
    with open(dst, 'w') as o:
        o.writelines(V)
        for f in T:
            g = groups[int(f[2], 16) & mask]
            for c, fo in itertools.product(g['cull'], g['fog']):
                bp = bytearray.fromhex(f[10])
                put(bp, 0, reg(bp, 0) & ~(3 << 14) | c << 14)
                put(bp, 0xF1, reg(bp, 0xF1) & ~(7 << 21) | fo << 21)
                line = ' '.join(f[:10] + [bp.hex(), f[11]]) + '\n'
                if line not in seen:
                    seen.add(line); o.write(line); out += 1
    print('variants: templates', out); sys.exit()
with open(dst, 'w') as o:
    o.writelines(V)
    for gk, g in groups.items():
        for f in g['base'].values():
            for c, fo, z, b in itertools.product(g['cull'], g['fog'], g['z'], g['blend']):
                bp = bytearray.fromhex(f[10])
                put(bp, 0, reg(bp, 0) & ~(3 << 14) | c << 14)
                put(bp, 0xF1, reg(bp, 0xF1) & ~(7 << 21) | fo << 21)
                put(bp, 0x40, z); put(bp, 0x41, b)
                o.write(' '.join(f[:10] + [bp.hex(), f[11]]) + '\n'); out += 1
print('groups', {('%x' % k): (len(g['base']), len(g['cull']), len(g['fog']), len(g['z']), len(g['blend'])) for k, g in groups.items()}, 'templates', out)
