# Tests the texture pack import (TexturePacks.cpp) on the PC with archives made by 7-Zip. usage: test.py WORKDIR PACKS [fuzz rounds [seed: only the fuzzing]]
# WORKDIR: texpack.exe is there (build.bat); PACKS: a folder with x_interface, x_controller (the two packs, extracted) and
# venom_stage/R3M/2HD - Prime 1 (read only)
import hashlib, os, random, shutil, struct, subprocess, sys, time, zipfile, zlib
W, P = os.path.abspath(sys.argv[1]), sys.argv[2]; ROUNDS = int(sys.argv[3]) if len(sys.argv) > 3 else 300; ONLY_FUZZ = len(sys.argv) > 4; SEED = int(sys.argv[4]) if ONLY_FUZZ else 0
Z = r'C:\Program Files\7-Zip\7z.exe'; EXE = os.path.join(W, 'texpack.exe')
OK, CANCELLED, NOT, INCOMPLETE, DAMAGED, UNSUPPORTED, NOTEX, NOSTORAGE, READ, WRITE = range(10)
T = os.path.join(W, f't{SEED}'); shutil.rmtree(T, ignore_errors=True); os.makedirs(T); fails = 0
def lng(p): return '\\\\?\\' + os.path.abspath(p)
def check(name, good, info=''):
    global fails; fails += not good; print('ok  ' if good else 'FAIL', name, '' if good else info)
def tree(d):
    r = {}
    for base, _, files in os.walk(lng(d)):
        for f in files: r[os.path.relpath(os.path.join(base, f), lng(d)).replace('\\', '/')] = hashlib.md5(open(os.path.join(base, f), 'rb').read()).hexdigest()
    return r
def pack(out, src, *opts):
    subprocess.run([Z, 'a', '-bso0', '-bsp0', *opts, os.path.join(T, out), '.'], cwd=src, check=True); return os.path.join(T, out)
def run(name, *parts, tex=None, exe=EXE):
    tex = tex or os.path.join(T, 'R3M'); st = os.path.join(T, 'staging')
    if tex.endswith('R3M'): shutil.rmtree(lng(tex), ignore_errors=True)
    p = subprocess.run([exe, 'install', tex, st, name, *parts], capture_output=True, text=True, timeout=300)
    left = os.path.exists(st)
    return (int(p.stdout.split()[0]) if p.returncode == 0 and p.stdout else f'crash {p.returncode} {p.stderr[-600:]}'), p.stdout, left, tex

# a small copy of the packs as they are offered
S = os.path.join(T, 'src'); rnd = random.Random(1)
def some(src, dst, n):
    k = 0
    for base, _, files in os.walk(src):
        for f in sorted(files)[:n]:
            d = os.path.join(dst, os.path.relpath(base, src)); os.makedirs(lng(d), exist_ok=True); shutil.copy(lng(os.path.join(base, f)), lng(os.path.join(d, f))); k += 1
    return k
some(f'{P}/x_interface', f'{S}/iface', 25); some(f'{P}/x_controller', f'{S}/pad', 1000)
some(f'{P}/venom_stage/R3M/2HD - Prime 1', f'{S}/world/Metroid Prime 1 HD', 6)
open(f'{S}/world/readme.txt', 'w').write('x'); open(f'{S}/world/Metroid Prime 1 HD/R3M.txt', 'w').write('')
is_tex = lambda f: f.split('/')[-1].lower().startswith('tex1_') and f.lower().endswith(('.png', '.dds'))  # (one pack has two .pdn files too)
iface = {k[4:]: v for k, v in tree(f'{S}/iface').items() if k.startswith('R3M/') and is_tex(k)}
pad = {k.split('R3M/', 1)[1]: v for k, v in tree(f'{S}/pad').items() if '/R3M/' in k and is_tex(k)}
world = {'2HD - Prime 1/' + k.split('/', 1)[1]: v for k, v in tree(f'{S}/world').items() if is_tex(k)}
print(len(iface), len(pad), len(world), 'textures')

def good(name, want, *parts, title=None):
    r, out, left, tex = run(title or os.path.basename(parts[0]), *parts); got = tree(tex)
    check(name, r == OK and got == want and not left, f'{r} {out} want {len(want)} got {len(got)} staging left {left}')
def tests():
    for label, src, want in (('iface', 'iface', iface), ('pad', 'pad', pad), ('Metroid Prime 1 HD', 'world', world)):
        d = f'{S}/{src}'
        for i, opts in enumerate((['-tzip'], ['-t7z'], ['-t7z', '-m0=LZMA', '-ms=off'], ['-t7z', '-mx=0'], ['-t7z', '-mhc=off', '-ms=8f'], ['-t7z', '-m0=Delta:4', '-m1=LZMA2'], ['-tzip', '-mx=0'], ['-t7z', '-mx=9', '-mmt=4'])):
            ext = 'zip' if '-tzip' in opts else '7z'
            os.makedirs(f'{T}/{i}', exist_ok=True)
            good(f'{label} {" ".join(opts)}', want, pack(f'{i}/{label}.{ext}', d, *opts))
    split = pack('Metroid Prime 3 HD.7z', f'{S}/world', '-t7z', '-mx=1', '-v700k'); parts = sorted(os.path.join(T, f) for f in os.listdir(T) if f.startswith('Metroid Prime 3 HD.7z.'))
    good(f'split 7z, {len(parts)} parts', {k.replace('Prime 1', 'Prime 3'): v for k, v in world.items()}, *parts)
    check('last part missing', run('Metroid Prime 3 HD.7z', *parts[:-1])[0] == INCOMPLETE)
    check('first part missing', run('Metroid Prime 3 HD.7z', *parts[1:])[0] == NOT)
    zp = pack('zs.zip', f'{S}/pad', '-tzip', '-v100k'); zparts = sorted(os.path.join(T, f) for f in os.listdir(T) if f.startswith('zs.zip.'))
    good(f'split zip, {len(zparts)} parts', pad, *zparts)

    check('password 7z', run('x.7z', pack('pw.7z', f'{S}/pad', '-t7z', '-psecret'))[0] == UNSUPPORTED)
    check('password 7z, names too', run('x.7z', pack('pwh.7z', f'{S}/pad', '-t7z', '-psecret', '-mhe=on'))[0] == UNSUPPORTED)
    check('password zip', run('x.zip', pack('pw.zip', f'{S}/pad', '-tzip', '-psecret'))[0] == UNSUPPORTED)
    check('ppmd', run('x.7z', pack('ppmd.7z', f'{S}/pad', '-t7z', '-m0=PPMd'))[0] == UNSUPPORTED)
    check('no textures', run('x.7z', pack('none.7z', f'{S}/pad/Config', '-t7z'))[0] == NOTEX)
    check('not an archive', run('x.zip', __file__)[0] == NOT)
    open(f'{T}/empty.7z', 'wb').close(); check('empty file', run('x.7z', f'{T}/empty.7z')[0] == INCOMPLETE)

    # names: nothing outside the folder; clean names
    with zipfile.ZipFile(f'{T}/evil.zip', 'w') as z:
        for n in ('../../tex1_a.png', '/R3M/../../x/tex1_b.png', 'R3M/a/../../tex1_c.png', 'R3M/q:?x/tex1_d.png', 'R3M/fine/TEX1_e.PNG', 'R3M/\u00e4/tex1_f.dds', 'R3M/a/tex1_g.exe', 'R3M/tex1_h.png'): z.writestr(n, n)
    r, out, left, tex = run('Something nice.zip', f'{T}/evil.zip')
    check('names', r == OK and sorted(tree(tex)) == sorted(['q__x/tex1_d.png', 'fine/TEX1_e.PNG', '__/tex1_f.dds', '2HD - Something nice/R3M/tex1_h.png']) and not [f for f in os.listdir(T) if f.startswith('tex1_')], f'{r} {sorted(tree(tex))}')
    # an addition keeps the rest; the same again changes nothing
    keep = os.path.join(T, 'kept'); os.makedirs(f'{keep}/0EXTRA - PrimeHack Controller Button Icons'); open(f'{keep}/0EXTRA - PrimeHack Controller Button Icons/tex1_mine.png', 'w').write('mine')
    want = dict(pad); want['0EXTRA - PrimeHack Controller Button Icons/tex1_mine.png'] = hashlib.md5(b'mine').hexdigest()
    a = run('pad.7z', seven, tex=keep)[0]; b = run('pad.7z', seven, tex=keep)[0]
    check('addition, twice', a == b == OK and tree(keep) == want)

    crafted(); interrupted()

def num(n):  # a 7z number
    for i in range(8):
        if n < 1 << (7 * (i + 1)): return bytes([(0xFF00 >> i & 0xFF) | n >> (8 * i)]) + (n & ((1 << 8 * i) - 1)).to_bytes(i, 'little')
    return b'\xff' + n.to_bytes(8, 'little')
def archive(header, data=b''):  # around a header, with the right checksums
    start = struct.pack('<QQI', len(data), len(header), zlib.crc32(header)); return b'7z\xbc\xaf\x27\x1c\0\4' + struct.pack('<I', zlib.crc32(start)) + start + data + header
def names(*n): b = b'\0' + b''.join(x.encode('utf-16-le') + b'\0\0' for x in n); return b'\x11' + num(len(b)) + b
def crafted():
    def look(name, header, results, data=b'', total=None):
        f = f'{T}/crafted.7z'; open(f, 'wb').write(archive(header, data)); r, out, left, tx = run('x.7z', f)
        n = [int(x) for x in out.split()[:5]] if isinstance(r, int) else []
        check(name, r in results and not left and not tree(tx) and n[4] < 700 and (total is None or n[3] == total), f'{r} {out} {left}')
    ok = lambda sizes, files: b'\1\4\6' + num(0) + num(len(sizes)) + b'\x09' + b'\1' * len(sizes) + b'\0\7\x0b' + num(len(sizes)) + b'\0' + b'\1\1\0' * len(sizes) + b'\x0c' + b''.join(map(num, sizes)) + b'\0\0\5' + num(len(files)) + names(*files) + b'\0\0'
    f = f'{T}/crafted.7z'; open(f, 'wb').write(archive(ok([1, 1], ['tex1_a.png', 'tex1_b.png']), b'xy')); r = run('x.7z', f)
    check('crafted by hand, a good one', r[0] == OK and len(tree(r[3])) == 2, r[1])
    big = 40_000_000
    look('crafted: very many streams', b'\1\4\6\0' + num(big) + b'\x09' + b'\1' * big, (DAMAGED, UNSUPPORTED))
    look('crafted: very many folders', b'\1\4\7\x0b' + num(big) + b'\0' + b'\1\1\0' * (big // 3 * 1), (DAMAGED, UNSUPPORTED))
    look('crafted: very many files', b'\1\5' + num(big // 2) + b'\0' * big, (DAMAGED, UNSUPPORTED))
    look('crafted: a header too large', b'\1' + b'\0' * (65 << 20), (DAMAGED, UNSUPPORTED))
    for sizes in ([2**64 - 1], [2**63, 2**63], [2**40, 1], [2**64 - (200 << 20)]):
        look(f'crafted: sizes {[hex(s) for s in sizes]}', ok(sizes, [f'tex1_{i}.png' for i in range(len(sizes))]), (DAMAGED,), b'xy', total=0)
    look('crafted: 1 TB', ok([2**40], ['tex1_a.png']), (NOSTORAGE,), b'xy')
def interrupted():
    # an update of a pack, ended at any time, then the app's next start: the old pack or the new one, nothing between, nothing left over
    old = {k: hashlib.md5(b'old' + k.encode()).hexdigest() for k in iface}; old['mine/tex1_mine.png'] = hashlib.md5(b'mine').hexdigest(); new = {**old, **iface}
    tex, st, src = os.path.join(T, 'update'), os.path.join(T, 'staging2'), pack('update.7z', f'{S}/iface', '-t7z', '-mx=1'); seen = {'old': 0, 'new': 0}; bad = []; half = 0
    def fresh():
        shutil.rmtree(lng(tex), ignore_errors=True); shutil.rmtree(lng(st), ignore_errors=True)
        for k in old:
            p = lng(os.path.join(tex, k.replace('/', os.sep))); os.makedirs(os.path.dirname(p), exist_ok=True); open(p, 'wb').write(b'mine' if 'mine' in k else b'old' + k.encode())
    fresh(); t = time.time(); subprocess.run([EXE, 'install', tex, st, 'x.7z', src], capture_output=True); whole = time.time() - t
    check('update', tree(tex) == new)
    for i in range(40):
        fresh(); p = subprocess.Popen([EXE, 'install', tex, st, 'x.7z', src], stdout=subprocess.DEVNULL)
        if i % 2:  # in the moving: from the mark on
            while p.poll() is None and not os.path.exists(os.path.join(st, 'complete')): pass
            time.sleep(rnd.random() * .02)
        else: time.sleep(rnd.random() * whole)
        p.kill(); p.wait(); before = tree(tex); half += before not in (old, new)
        done = subprocess.run([EXE, 'finish', tex, st]).returncode; got = tree(tex); which = 'old' if got == old else 'new' if got == new else None
        if done or not which or os.path.exists(st) or (before != old and which == 'old'): bad.append((i, done, which))
        else: seen[which] += 1
    check(f'ended 40 times, then started: {seen}, {half} of them ended with half a pack', not bad and half and seen['old'] and seen['new'], bad)
    # a file where a folder has to go: nothing is touched
    shutil.rmtree(lng(tex)); os.makedirs(tex); open(os.path.join(tex, sorted(iface)[-1].split('/')[0]), 'w').write('x'); was = tree(tex)
    r = run('x.7z', src, tex=tex); check('a file in the way', r[0] == WRITE and tree(tex) == was and not r[2], r[1])

seven, zipf = pack('pad.7z', f'{S}/pad', '-t7z'), pack('pad.zip', f'{S}/pad', '-tzip')
if not ONLY_FUZZ: tests()

# damaged and cut files: never a crash, never half a pack
def damage(src, n, exe, seed, header_only=False):
    data = open(src, 'rb').read(); rr = random.Random(seed); bad = []; seen = {}
    for i in range(n):
        b = bytearray(data)
        if header_only:  # with the right checksums again, so that the damage is read
            at, size = struct.unpack('<QQ', b[12:28]); h = bytearray(b[32 + at:32 + at + size])
            for _ in range(rr.randrange(1, 4)): h[rr.randrange(min(len(h), rr.choice((30, 300, len(h)))))] = rr.choice((0, 1, 0x7f, 0x80, 0xff, rr.randrange(256)))
            b = archive(bytes(h), bytes(b[32:32 + at]))
        elif rr.random() < .3: b = b[:rr.randrange(len(b))]
        else:
            zone = [(0, 40), (max(0, len(b) - 4000), len(b)), (0, len(b))][rr.randrange(3)]
            for _ in range(rr.randrange(1, 6)): b[rr.randrange(*zone)] = rr.randrange(256)
        f = f'{T}/bad{seed}'; open(f, 'wb').write(b)
        r, out, left, tex = run('pad', f, exe=exe); got = tree(tex) if os.path.exists(tex) else {}
        seen[r if isinstance(r, int) else 'crash'] = seen.get(r if isinstance(r, int) else 'crash', 0) + 1
        # (names and dates in a .zip have no checksum: a changed name can pass, changed contents cannot)
        if not isinstance(r, int) or left or (r != OK and got) or (not header_only and set(got.values()) - set(pad.values())): bad.append((i, r)); shutil.copy(f, f'{T}/crash{seed}_{i}')
    check(f'{n} x damaged {os.path.basename(src)}{", header only" if header_only else ""}: results {seen}', not bad, bad[:3])
# (the header uncompressed too, so that the damage reaches its fields)
plain = pack('plain.7z', f'{S}/pad', '-t7z', '-mhc=off', '-mx=1')
for i, f in enumerate((seven, plain, zipf)): damage(f, ROUNDS // 4, EXE, SEED * 10 + i)
damage(plain, ROUNDS // 4, EXE, SEED * 10 + 3, True)
print('FAILED' if fails else 'all passed', fails); sys.exit(bool(fails))
