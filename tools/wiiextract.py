r"""Extract files from the user's own Wii WBFS image (data partition).

Usage: python -I wiiextract.py <image.wbfs> <out_dir> [name_filter ...]
       python -I wiiextract.py <image.wbfs> <out_dir> --code
Lists the FST when no filter is given; otherwise extracts files whose path
contains any filter (case-insensitive). --code dumps the partition's main DOL
(sys/main.dol, from the header's DOL offset at 0x420) plus every code/symbol
file in the FST (.dol .rel .rso .sel .map .elf) and the bootinfo (sys/boot.bin,
sys/bi2.bin, sys/apploader.img).
The Wii common key is read from the local Dolphin source tree (Core/IOS/IOSC.cpp), not hardcoded here.
AES-128-CBC uses Windows CNG (bcrypt.dll) through ctypes.
"""
import ctypes, os, re, struct, sys

IOSC = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "dolphin/Source/Core/Core/IOS/IOSC.cpp")
WII_SECTOR = 0x8000
WII_SECTOR_COUNT = 143432 * 2


def common_key():
    src = open(IOSC, encoding="utf-8").read()
    m = re.search(r"case ConsoleType::Retail:.*?\{\{(0x[^}]*)\}\}", src, re.S)
    return bytes(int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]{2}", m.group(1)))


class AES:
    def __init__(self, key):
        b = ctypes.WinDLL("bcrypt")
        self.b = b
        self.alg = ctypes.c_void_p()
        assert b.BCryptOpenAlgorithmProvider(ctypes.byref(self.alg), "AES", None, 0) == 0
        mode = "ChainingModeCBC"
        buf = ctypes.create_unicode_buffer(mode)
        assert b.BCryptSetProperty(self.alg, "ChainingMode", buf, ctypes.sizeof(buf), 0) == 0
        self.key = ctypes.c_void_p()
        kb = ctypes.create_string_buffer(key, 16)
        assert b.BCryptGenerateSymmetricKey(self.alg, ctypes.byref(self.key), None, 0, kb, 16, 0) == 0

    def dec(self, iv, data):
        ivb = ctypes.create_string_buffer(bytes(iv), 16)
        inb = ctypes.create_string_buffer(bytes(data), len(data))
        out = ctypes.create_string_buffer(len(data))
        n = ctypes.c_ulong()
        r = self.b.BCryptDecrypt(self.key, inb, len(data), None, ivb, 16, out, len(data), ctypes.byref(n), 0)
        assert r == 0, hex(r & 0xFFFFFFFF)
        return out.raw[: n.value]


class Wbfs:
    def __init__(self, path):
        self.f = open(path, "rb")
        h = self.f.read(12)
        assert h[:4] == b"WBFS"
        self.hd = 1 << h[8]
        self.ws_shift = h[9]
        self.ws = 1 << h[9]
        blocks = (WII_SECTOR_COUNT * WII_SECTOR + self.ws - 1) // self.ws
        self.f.seek(self.hd + 0x100)
        self.wlba = struct.unpack(">%dH" % blocks, self.f.read(blocks * 2))

    def read(self, off, n):
        out = bytearray()
        while n:
            c = off >> self.ws_shift
            co = off & (self.ws - 1)
            k = min(n, self.ws - co)
            if self.wlba[c] == 0:
                out += b"\0" * k
            else:
                self.f.seek(self.wlba[c] * self.ws + co)
                out += self.f.read(k)
            off += k
            n -= k
        return bytes(out)


class Partition:
    def __init__(self, disc):
        self.d = disc
        cnt, toff = struct.unpack(">II", disc.read(0x40000, 8))
        entries = [struct.unpack(">II", disc.read(toff * 4 + i * 8, 8)) for i in range(cnt)]
        poff = [o * 4 for o, t in entries if t == 0][0]
        tik = disc.read(poff, 0x2A4)
        tkey_enc = tik[0x1BF:0x1CF]
        iv = tik[0x1DC:0x1E4] + b"\0" * 8
        assert tik[0x1F1] == 0, "non-retail common key index"
        tkey = AES(common_key()).dec(iv, tkey_enc)
        self.aes = AES(tkey)
        hdr = disc.read(poff + 0x2B8, 8)
        self.data_off = poff + struct.unpack(">I", hdr[:4])[0] * 4
        self.cache = {}

    def cluster(self, i):
        if i not in self.cache:
            if len(self.cache) > 256:
                self.cache.clear()
            raw = self.d.read(self.data_off + i * WII_SECTOR, WII_SECTOR)
            self.cache[i] = self.aes.dec(raw[0x3D0:0x3E0], raw[0x400:])
        return self.cache[i]

    def read(self, off, n):
        out = bytearray()
        while n:
            i, o = divmod(off, 0x7C00)
            k = min(n, 0x7C00 - o)
            out += self.cluster(i)[o : o + k]
            off += k
            n -= k
        return bytes(out)


def fst(part):
    fst_off = struct.unpack(">I", part.read(0x424, 4))[0] * 4
    root = part.read(fst_off, 12)
    n = struct.unpack(">I", root[8:12])[0]
    raw = part.read(fst_off, n * 12)
    names = part.read(fst_off + n * 12, 0x100000)
    files = []
    stack = [(n, "")]
    i = 1
    while i < n:
        while stack and i >= stack[-1][0]:
            stack.pop()
        w0, a, b = struct.unpack(">III", raw[i * 12 : i * 12 + 12])
        no = w0 & 0xFFFFFF
        name = names[no : names.index(b"\0", no)].decode("latin-1")
        path = (stack[-1][1] if stack else "") + "/" + name
        if w0 >> 24:
            stack.append((b, path))
        else:
            files.append((path, a * 4, b))
        i += 1
    return files


CODE_EXT = (".dol", ".rel", ".rso", ".sel", ".map", ".elf")


def dol_size(part, off):
    h = part.read(off, 0x100)
    offs = struct.unpack(">18I", h[:0x48])
    sizes = struct.unpack(">18I", h[0x90:0xD8])
    return max([0x100] + [o + s for o, s in zip(offs, sizes) if s])


def write_file(part, dst, off, size):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    with open(dst, "wb") as fo:
        pos = 0
        while pos < size:
            k = min(0x7C00 * 64, size - pos)
            fo.write(part.read(off + pos, k))
            pos += k


def dump_code(part, files, out):
    dol_off = struct.unpack(">I", part.read(0x420, 4))[0] * 4
    app_sz = struct.unpack(">II", part.read(0x2440 + 0x14, 8))
    sysf = [("boot.bin", 0, 0x440), ("bi2.bin", 0x440, 0x2000),
            ("apploader.img", 0x2440, 0x20 + app_sz[0] + app_sz[1]),
            ("main.dol", dol_off, dol_size(part, dol_off))]
    for name, off, size in sysf:
        write_file(part, os.path.join(out, "sys", name), off, size)
        print("%10d /sys/%s (partition offset 0x%X)" % (size, name, off))
    for path, off, size in files:
        if path.lower().endswith(CODE_EXT) or path.lower().endswith(".txt"):
            write_file(part, os.path.join(out, "files", path.lstrip("/").replace("/", os.sep)), off, size)
            print("%10d %s" % (size, path))


def main():
    img, out = sys.argv[1], sys.argv[2]
    filt = [s.lower() for s in sys.argv[3:]]
    part = Partition(Wbfs(img))
    files = fst(part)
    if filt == ["--code"]:
        dump_code(part, files, out)
        return
    for path, off, size in files:
        if not filt:
            print("%10d %s" % (size, path))
            continue
        if any(s in path.lower() for s in filt):
            dst = os.path.join(out, path.lstrip("/").replace("/", os.sep))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            with open(dst, "wb") as fo:
                pos = 0
                while pos < size:
                    k = min(0x7C00 * 64, size - pos)
                    fo.write(part.read(off + pos, k))
                    pos += k
            print("extracted", path, size)


if __name__ == "__main__":
    main()
