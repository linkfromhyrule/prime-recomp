"""Every class, method and field the app's C++ code looks up by name (JNI) against an APK's Java code: a shrinker (R8) that removed
one crashes the app at start. Usage: python -I tools/jnicheck.py APK   (exit 1: something is missing)"""
import glob, os, re, struct, sys, zipfile
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__))) + "/dolphin/Source/"
def uleb(b, p):
    r = s = 0
    while True:
        c = b[p]; p += 1; r |= (c & 127) << s; s += 7
        if c < 128: return r, p
classes, members, supers = set(), set(), {}
z = zipfile.ZipFile(sys.argv[1])
for n in z.namelist():
    if not re.fullmatch(r"classes\d*\.dex", n): continue
    b = z.read(n); h = struct.unpack_from("<14I", b, 0x38)
    (sn, so, tn, to, pn, po, fn, fo, mn, mo, cn, co) = h[:12]
    S = []
    for i in range(sn):
        p = uleb(b, struct.unpack_from("<I", b, so + 4 * i)[0])[1]; S.append(b[p:b.index(0, p)].decode("utf-8", "replace"))
    T = [S[struct.unpack_from("<I", b, to + 4 * i)[0]] for i in range(tn)]
    P = []
    for i in range(pn):
        _, r, a = struct.unpack_from("<3I", b, po + 12 * i); l = []
        if a: l = [T[x] for x in struct.unpack_from("<%dH" % struct.unpack_from("<I", b, a)[0], b, a + 4)]
        P.append("(" + "".join(l) + ")" + T[r])
    F = [struct.unpack_from("<HHI", b, fo + 8 * i) for i in range(fn)]; M = [struct.unpack_from("<HHI", b, mo + 8 * i) for i in range(mn)]
    for i in range(cn):
        c = struct.unpack_from("<8I", b, co + 32 * i); name = T[c[0]]; classes.add(name); supers[name] = T[c[2]] if c[2] < tn else None
        if not c[6]: continue
        p = c[6]; k = []
        for _ in range(4): v, p = uleb(b, p); k.append(v)
        for j, cnt in enumerate(k):
            idx = 0
            for _ in range(cnt):
                d, p = uleb(b, p); idx += d; _, p = uleb(b, p)
                if j < 2: f = F[idx]; members.add((name, S[f[2]], T[f[1]]))
                else: _, p = uleb(b, p); m = M[idx]; members.add((name, S[m[2]], P[m[1]]))
src = {f: re.sub(r'"\s*\n\s*"', "", open(f, encoding="utf-8", errors="replace").read()) for d in ("Android/jni", "Core", "InputCommon", "UICommon")
       for e in ("cpp", "h") for f in glob.glob(R + d + "/**/*." + e, recursive=True)}
looked = bad = 0
for f, s in src.items():
    var = {m[1]: "L" + m[2] + ";" for m in re.finditer(r'(\w+)\s*=\s*(?:reinterpret_cast<jclass>\()?\s*\w+->FindClass\("([^"]+)"\)', s)}
    for m in re.finditer(r'(\w+)\s*=\s*(?:reinterpret_cast<jclass>\(|static_cast<jclass>\()\s*\w+->NewGlobalRef\((\w+)\)', s):
        if m[2] in var: var[m[1]] = var[m[2]]
    for m in re.finditer(r'FindClass\(\s*"([^"]+)"', s):
        c = m[1] if m[1][0] == "[" else "L" + m[1] + ";"; looked += 1
        if c[0] == "L" and not c.startswith(("Ljava/", "Landroid/")) and c not in classes: bad += 1; print("NO CLASS", c, os.path.basename(f))
    for m in re.finditer(r'Get(?:Static)?(?:Method|Field)ID\(\s*(\w+),\s*"([^"]+)",\s*"([^"]+)"', s):
        looked += 1; c = var.get(m[1])
        if c is None:
            if not any(x[1:] == (m[2], m[3]) for x in members): bad += 1; print("NOT ANYWHERE", m[1], m[2], m[3], os.path.basename(f))
            continue
        if c.startswith(("Ljava/", "Landroid/")): continue
        k = c
        while k and (k, m[2], m[3]) not in members: k = supers.get(k)
        if not k: bad += 1; print("MISSING", c, m[2], m[3], os.path.basename(f))
    n = len(re.findall(r'(?:FindClass|Get(?:Static)?(?:Method|Field)ID)\(', s)) - len(re.findall(r'FindClass\(\s*"|Get(?:Static)?(?:Method|Field)ID\(\s*\w+,\s*"[^"]+",\s*"', s))
    if n: print("not checked (no plain names):", n, os.path.basename(f))
print(looked, "lookups,", bad, "missing"); sys.exit(bad > 0)
