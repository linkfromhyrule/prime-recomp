"""A small PowerPC interpreter for running one of a game's own functions on the PC over a RAM dump (renderer step 5.3).
Game-derived input and output: extract/ only. Integer code, single floats and the quantized loads the material code uses.

m = Machine(mem1, mem2, r2, r13); m.hook[addr] = f(m) -> r3; m.call(addr, r3, r4, ...). Blocks are translated to Python source
once. Writes to the GX FIFO (0xCC008000) go to m.gx: BP / XF / CP registers as the GPU would hold them (only those written);
m.on_list(m, address, size) is called at each display list call.
"""
import struct

M = 0xFFFFFFFF


class GX:
    def __init__(self): self.bp, self.xf, self.cp, self.buf, self.mask = {}, {}, {}, bytearray(), 0xFFFFFF

    def feed(self, m, b):
        B = self.buf; B += b
        while B:
            c = B[0]
            if c == 0x61:
                if len(B) < 5: return
                r = B[1]; v = int.from_bytes(B[2:5], "big"); del B[:5]
                if r == 0xFE: self.mask = v; continue
                self.bp[r] = self.bp.get(r, 0) & ~self.mask & 0xFFFFFF | v & self.mask; self.mask = 0xFFFFFF
            elif c == 0x10:
                if len(B) < 5: return
                n = int.from_bytes(B[1:3], "big") + 1
                if len(B) < 5 + 4 * n: return
                a = int.from_bytes(B[3:5], "big")
                for i in range(n): self.xf[a + i] = int.from_bytes(B[5 + 4 * i:9 + 4 * i], "big")
                del B[:5 + 4 * n]
            elif c == 0x08:
                if len(B) < 6: return
                self.cp[B[1]] = int.from_bytes(B[2:6], "big"); del B[:6]
            elif c == 0x40:
                if len(B) < 9: return
                a, n = struct.unpack(">II", B[1:9]); del B[:9]
                if m.on_list: m.on_list(m, a, n)
            elif c in (0x20, 0x28, 0x30, 0x38):
                if len(B) < 5: return
                del B[:5]
            elif c in (0x00, 0x48): del B[:1]
            elif c == 0x98:  # __GXSendFlushPrim: a strip of zeros (its vertices then read as nops)
                if len(B) < 3: return
                del B[:3]
            else: raise ValueError("FIFO byte %02x" % c)


def sx(v, n): return v - (1 << n) if v >> (n - 1) & 1 else v


class Machine:
    def __init__(self, mem1, mem2, r2, r13):
        self.mem = {8: bytearray(mem1), 9: bytearray(mem2), 14: bytearray(0x4000)}
        for k in (8, 9): self.mem[k] += bytes(16)
        self.r = [0] * 32; self.r[2], self.r[13] = r2, r13
        self.f = [0.0] * 32; self.p = [0.0] * 32; self.cr = [0] * 8; self.ca = 0; self.lr = self.ctr = 0
        self.gqr = {0: 0, 1: 0, 2: 0x00040004, 3: 0x00050005, 4: 0x00060006, 5: 0x00070007, 6: 0, 7: 0}
        self.gx = GX(); self.hook = {}; self.blocks = {}; self.on_list = None; self.steps = 0
        self.heap = None

    # --- memory
    def rd(self, a, n):
        s = self.mem.get(a >> 28)
        if s is None: return 0  # hardware registers
        o = a & 0xFFFFFFF
        if o + n > len(s): raise IndexError("read %08x" % a)
        return int.from_bytes(s[o:o + n], "big")

    def wr(self, a, v, n):
        a &= M
        if a == 0xCC008000: self.gx.feed(self, (v & (1 << 8 * n) - 1).to_bytes(n, "big")); return
        s = self.mem.get(a >> 28)
        if s is None: return
        o = a & 0xFFFFFFF
        if o + n > len(s): raise IndexError("write %08x" % a)
        s[o:o + n] = (v & (1 << 8 * n) - 1).to_bytes(n, "big")

    def bytes_at(self, a, n): return bytes(self.mem[a >> 28][a & 0xFFFFFFF:][:n]) if a >> 28 in self.mem else b""
    def put(self, a, b): self.mem[a >> 28][a & 0xFFFFFFF:(a & 0xFFFFFFF) + len(b)] = b
    def rf(self, a): return struct.unpack(">f", self.rd(a, 4).to_bytes(4, "big"))[0]
    def rfd(self, a): return struct.unpack(">d", self.rd(a, 8).to_bytes(8, "big"))[0]

    def wf(self, a, v):
        try: b = struct.pack(">f", v)
        except OverflowError: b = struct.pack(">f", float("inf"))
        self.wr(a, int.from_bytes(b, "big"), 4)

    def psq(self, a, i, store, v=0.0):
        q = self.gqr[i]; t, sc = (q & 7, q >> 8 & 63) if store else (q >> 16 & 7, q >> 24 & 63)
        sc = sx(sc, 6)
        if t < 4: return self.wf(a, v) if store else self.rf(a)
        n, lo, hi = {4: (1, 0, 255), 5: (2, 0, 65535), 6: (1, -128, 127), 7: (2, -32768, 32767)}[t]
        if store: self.wr(a, max(lo, min(hi, int(v * 2.0 ** sc))), n)
        else:
            x = self.rd(a, n); return (sx(x, 8 * n) if lo else x) * 2.0 ** -sc

    def psq_size(self, i, store): return {4: 1, 6: 1, 5: 2, 7: 2}.get(self.gqr[i] >> (0 if store else 16) & 7, 4)

    # --- code
    def cmp(self, f, a, b): self.cr[f] = 8 if a < b else 4 if a > b else 2

    def block(self, pc0):
        out = ["def b(m):", " r=m.r; f=m.f; cr=m.cr"]; pc = pc0; n = 0
        e = out.append
        while True:
            w = self.rd(pc, 4); op = w >> 26; n += 1
            d, a, b, x = w >> 21 & 31, w >> 16 & 31, w >> 11 & 31, w >> 1 & 1023
            si = sx(w & 0xFFFF, 16); ui = w & 0xFFFF; A0 = f"r[{a}]" if a else "0"; rc = w & 1
            ea = f"({A0}+{si})&{M}"; eax = f"({A0}+r[{b}])&{M}"
            res = None  # register for the record form
            def s32(t): return f"(({t})^0x80000000)-0x80000000"
            if op == 14: e(f" r[{d}]={ea}")
            elif op == 15: e(f" r[{d}]=({A0}+{si << 16})&{M}")
            elif op in (12, 13): e(f" t=r[{a}]+{si & M}; r[{d}]=t&{M}; m.ca=t>>32"); rc = op == 13; res = d
            elif op == 8: e(f" t=(r[{a}]^{M})+{si & M}+1; r[{d}]=t&{M}; m.ca=t>>32"); rc = 0
            elif op == 7: e(f" r[{d}]=(r[{a}]*{si})&{M}"); rc = 0
            elif op == 10: e(f" m.cmp({d >> 2},r[{a}],{ui})")
            elif op == 11: e(f" m.cmp({d >> 2},{s32(f'r[{a}]')},{si})")
            elif op in (24, 25, 26, 27, 28, 29):
                v = ui << (16 if op & 1 else 0); o = "|" if op < 26 else "^" if op < 28 else "&"
                if w != 0x60000000: e(f" r[{a}]=r[{d}]{o}{v}")
                rc = op >= 28; res = a
            elif op in (20, 21, 23):
                sh, mb, me = b, w >> 6 & 31, w >> 1 & 31
                mask = sum(1 << 31 - i for i in (range(mb, me + 1) if mb <= me else [*range(mb, 32), *range(0, me + 1)]))
                if op == 23: e(f" s=r[{b}]&31")
                s = "s" if op == 23 else sh
                rot = f"((r[{d}]<<{s}|r[{d}]>>(32-{s}))&{mask})"
                e(f" r[{a}]={rot}" + (f"|r[{a}]&{~mask & M}" if op == 20 else "")); res = a
            elif op == 31:
                B, D = f"r[{b}]", f"r[{d}]"; res = a; A = f"r[{a}]"
                if x in (0, 32):
                    e(f" m.cmp({d >> 2},{s32(A) if x == 0 else A},{s32(B) if x == 0 else B})"); rc = 0
                elif x in (266, 778): e(f" {D}=({A}+{B})&{M}"); res = d
                elif x in (40, 552): e(f" {D}=({B}-{A})&{M}"); res = d
                elif x == 8: e(f" t=({A}^{M})+{B}+1; {D}=t&{M}; m.ca=t>>32"); res = d
                elif x == 10: e(f" t={A}+{B}; {D}=t&{M}; m.ca=t>>32"); res = d
                elif x == 138: e(f" t={A}+{B}+m.ca; {D}=t&{M}; m.ca=t>>32"); res = d
                elif x == 136: e(f" t=({A}^{M})+{B}+m.ca; {D}=t&{M}; m.ca=t>>32"); res = d
                elif x == 202: e(f" t={A}+m.ca; {D}=t&{M}; m.ca=t>>32"); res = d
                elif x == 200: e(f" t=({A}^{M})+m.ca; {D}=t&{M}; m.ca=t>>32"); res = d
                elif x == 234: e(f" t={A}+m.ca+{M}; {D}=t&{M}; m.ca=t>>32"); res = d
                elif x == 104: e(f" {D}=-{A}&{M}"); res = d
                elif x == 235: e(f" {D}=({A}*{B})&{M}"); res = d
                elif x == 11: e(f" {D}=({A}*{B})>>32"); res = d
                elif x == 75: e(f" {D}=(({s32(A)})*({s32(B)})>>32)&{M}"); res = d
                elif x == 459: e(f" {D}={A}//{B} if {B} else 0"); res = d
                elif x == 491: e(f" t,u={s32(A)},{s32(B)}; {D}=(abs(t)//abs(u)*(1 if (t<0)==(u<0) else -1))&{M} if u else 0"); res = d
                elif x == 444: e(f" {A}={D}|{B}")
                elif x == 28: e(f" {A}={D}&{B}")
                elif x == 60: e(f" {A}={D}&({B}^{M})")
                elif x == 124: e(f" {A}=({D}|{B})^{M}")
                elif x == 316: e(f" {A}={D}^{B}")
                elif x == 284: e(f" {A}=({D}^{B})^{M}")
                elif x == 412: e(f" {A}={D}|({B}^{M})")
                elif x == 476: e(f" {A}=({D}&{B})^{M}")
                elif x == 24: e(f" s={B}&63; {A}=({D}<<s)&{M} if s<32 else 0")
                elif x == 536: e(f" s={B}&63; {A}={D}>>s if s<32 else 0")
                elif x in (792, 824):
                    e(f" s={f'min({B}&63,32)' if x == 792 else b}; t={s32(D)}; {A}=(t>>s)&{M}; m.ca=int(t<0 and t&((1<<s)-1)!=0)")
                elif x == 26: e(f" {A}=32-{D}.bit_length()")
                elif x == 954: e(f" {A}=((({D}&255)^128)-128)&{M}")
                elif x == 922: e(f" {A}=((({D}&65535)^32768)-32768)&{M}")
                elif x in (23, 55, 87, 119, 279, 311, 343, 375):
                    n_ = 4 if x < 64 else 1 if x < 128 else 2
                    if x & 32: e(f" t=({A}+{B})&{M}; {A}=t")
                    else: e(f" t={eax}")
                    e(f" {D}=m.rd(t,{n_})" if x < 320 else f" {D}=((m.rd(t,2)^32768)-32768)&{M}"); rc = 0
                elif x in (151, 183, 215, 247, 407, 439):
                    n_ = 4 if x < 200 else 1 if x < 256 else 2
                    if x & 32: e(f" t=({A}+{B})&{M}; m.wr(t,{D},{n_}); {A}=t")
                    else: e(f" m.wr({eax},{D},{n_})")
                    rc = 0
                elif x == 535: e(f" f[{d}]=m.rf({eax})"); rc = 0
                elif x == 663: e(f" m.wf({eax},f[{d}])"); rc = 0
                elif x in (339, 467):
                    spr = a | b << 5; nm = {1: None, 8: "m.lr", 9: "m.ctr"}.get(spr)
                    if 912 <= spr < 920: nm = f"m.gqr[{spr - 912}]"
                    if nm: e(f" {D}={nm}" if x == 339 else f" {nm}={D}")
                    elif x == 339: e(f" {D}=0")
                    rc = 0
                elif x == 19: e(f" {D}=sum(v<<28-4*i for i,v in enumerate(cr))"); rc = 0
                elif x == 144: e(f" for i in range(8):\n  if {w >> 12 & 255}>>(7-i)&1: cr[i]={D}>>(28-4*i)&15"); rc = 0
                elif x == 83: e(f" {D}=0x8000"); rc = 0
                elif x == 371: e(f" {D}=0"); rc = 0
                elif x in (54, 86, 146, 246, 278, 470, 598, 854, 982): rc = 0
                elif x == 1014: e(f" t={eax}&~31\n for i in range(8): m.wr(t+4*i,0,4)"); rc = 0
                else: raise NotImplementedError("%08x: 31/%d" % (pc, x))
            elif op in range(32, 46):
                n_ = 4 if op in (32, 33, 36, 37) else 1 if op in (34, 35, 38, 39) else 2; rc = 0
                t = "t" if op & 1 else ea
                if op & 1: e(f" t={ea}")
                if op in (36, 37, 38, 39, 44, 45): e(f" m.wr({t},r[{d}],{n_})")
                elif op in (42, 43): e(f" r[{d}]=((m.rd({t},2)^32768)-32768)&{M}")
                else: e(f" r[{d}]=m.rd({t},{n_})")
                if op & 1: e(f" r[{a}]=t")
            elif op == 46: e(f" t={ea}\n for i in range({d},32): r[i]=m.rd(t+4*(i-{d}),4)"); rc = 0
            elif op == 47: e(f" t={ea}\n for i in range({d},32): m.wr(t+4*(i-{d}),r[i],4)"); rc = 0
            elif op == 48: e(f" f[{d}]=m.p[{d}]=m.rf({ea})"); rc = 0
            elif op == 50: e(f" f[{d}]=m.rfd({ea})"); rc = 0
            elif op == 52: e(f" m.wf({ea},f[{d}])"); rc = 0
            elif op == 54: e(f" m.wr({ea},int.from_bytes(__import__('struct').pack('>d',f[{d}]),'big'),8)"); rc = 0
            elif op in (56, 60):
                o = sx(w & 0xFFF, 12); i = w >> 12 & 7; rc = 0
                one = w >> 15 & 1; e(f" t=({A0}+{o})&{M}; z=m.psq_size({i},{int(op == 60)})")
                if op == 56: e(f" f[{d}]=m.psq(t,{i},0); m.p[{d}]=" + ("1.0" if one else f"m.psq(t+z,{i},0)"))
                else: e(f" m.psq(t,{i},1,f[{d}])" + ("" if one else f"; m.psq(t+(0 if t==0xCC008000 else z),{i},1,m.p[{d}])"))
            elif op in (59, 63):
                c = w >> 6 & 31; y = w >> 1 & 31; rc = 0
                if y in (18, 20, 21, 25, 28, 29, 30, 31, 23):
                    X = {18: f"f[{a}]/f[{b}] if f[{b}] else 0.0", 20: f"f[{a}]-f[{b}]", 21: f"f[{a}]+f[{b}]", 25: f"f[{a}]*f[{c}]",
                         28: f"f[{a}]*f[{c}]-f[{b}]", 29: f"f[{a}]*f[{c}]+f[{b}]", 30: f"-(f[{a}]*f[{c}]-f[{b}])",
                         31: f"-(f[{a}]*f[{c}]+f[{b}])", 23: f"f[{c}] if f[{a}]>=0 else f[{b}]"}[y]
                    e(f" f[{d}]={X}")
                elif x in (0, 32): e(f" m.cmp({d >> 2},f[{a}],f[{b}])")
                elif x == 72: e(f" f[{d}]=f[{b}]")
                elif x == 40: e(f" f[{d}]=-f[{b}]")
                elif x == 264: e(f" f[{d}]=abs(f[{b}])")
                elif x == 12: e(f" f[{d}]=f[{b}]")
                elif x in (14, 15): e(f" f[{d}]=__import__('struct').unpack('>d',(int(f[{b}])&{M}).to_bytes(8,'big'))[0]")
                else: raise NotImplementedError("%08x: %d/%d" % (pc, op, x))
            elif op == 4:
                if x == 72: e(f" f[{d}],m.p[{d}]=f[{b}],m.p[{b}]")
                elif x in (528, 560, 592, 624):  # ps_merge00 / 01 / 10 / 11
                    e(f" f[{d}],m.p[{d}]={'m.p' if x & 64 else 'f'}[{a}],{'m.p' if x & 32 else 'f'}[{b}]")
                elif x & 31 in (10, 11, 12, 13, 14, 15, 18, 20, 21, 25, 28, 29, 30, 31):  # ps_ arithmetic, both halves
                    c = x >> 5; A, B, C = ((f"f[{i}]", f"m.p[{i}]") for i in (a, b, c))
                    X = {10: ("{A[0]}+{B[1]}", "{C[1]}"), 11: ("{C[0]}", "{A[0]}+{B[1]}"), 12: ("{A[h]}*{C[0]}",) * 2, 13: ("{A[h]}*{C[1]}",) * 2,
                         14: ("{A[h]}*{C[0]}+{B[h]}",) * 2, 15: ("{A[h]}*{C[1]}+{B[h]}",) * 2, 18: ("({A[h]}/{B[h]} if {B[h]} else 0.0)",) * 2,
                         20: ("{A[h]}-{B[h]}",) * 2, 21: ("{A[h]}+{B[h]}",) * 2, 25: ("{A[h]}*{C[h]}",) * 2, 28: ("{A[h]}*{C[h]}-{B[h]}",) * 2,
                         29: ("{A[h]}*{C[h]}+{B[h]}",) * 2, 30: ("-({A[h]}*{C[h]}-{B[h]})",) * 2, 31: ("-({A[h]}*{C[h]}+{B[h]})",) * 2}[x & 31]
                    v = [t.replace("[h]", f"[{h}]").format(A=A, B=B, C=C) for h, t in enumerate(X)]
                    e(f" f[{d}],m.p[{d}]={v[0]},{v[1]}")
                else: raise NotImplementedError("%08x: 4/%d" % (pc, x))
                rc = 0
            elif op == 19 and x in (150, 193, 289, 449, 33, 129, 225, 257, 417, 0):
                if x == 0: e(f" cr[{d >> 2}]=cr[{a >> 2}]")
                elif x != 150:
                    bit = lambda q: f"(cr[{q >> 2}]>>{3 - (q & 3)}&1)"
                    X = {193: "{0}^{1}", 289: "1^{0}^{1}", 449: "{0}|{1}", 33: "1^({0}|{1})", 129: "{0}&(1^{1})",
                         225: "1^({0}&{1})", 257: "{0}&{1}", 417: "{0}|(1^{1})"}[x].format(bit(a), bit(b))
                    e(f" t={X}; cr[{d >> 2}]=cr[{d >> 2}]&{15 ^ 8 >> (d & 3)}|t<<{3 - (d & 3)}")
                rc = 0
            elif op in (16, 18) or op == 19:
                if op == 18:
                    t = sx(w & 0x3FFFFFC, 26); tgt = str((t if w & 2 else pc + t) & M); cond = None
                else:
                    bo, bi = d, a; cs = []
                    if not bo & 4: e(f" m.ctr=(m.ctr-1)&{M}"); cs.append("m.ctr==0" if bo & 2 else "m.ctr!=0")
                    if not bo & 16: cs.append(f"cr[{bi >> 2}]>>{3 - (bi & 3)}&1=={bo >> 3 & 1}")
                    cond = " and ".join(cs)
                    if op == 16: t = sx(w & 0xFFFC, 16); tgt = str((t if w & 2 else pc + t) & M)
                    else: e(f" q={'m.lr' if x == 16 else 'm.ctr'}&~3"); tgt = "q"
                if w & 1: e(f" m.lr={pc + 4}")
                e(f" m.steps+={n}")
                e(f" return {tgt} if {cond} else {pc + 4}" if cond else f" return {tgt}")
                break
            else: raise NotImplementedError("%08x: op %d %08x" % (pc, op, w))
            if rc and res is not None and op not in (12, 14, 15, 10, 11, 24, 25, 26, 27): e(f" m.cmp(0,{s32(f'r[{res}]')},0)")
            pc += 4
        ns = {}; exec("\n".join(out), ns); return ns["b"]

    def call(self, addr, *args, limit=2_000_000):
        self.r[1] = getattr(self, "sp", self.r[1])
        for i, v in enumerate(args): self.r[3 + i] = v & M
        self.lr = 0xDEAD0000; pc = addr; stop = self.steps + limit
        while pc != 0xDEAD0000:
            h = self.hook.get(pc)
            if h:
                v = h(self)
                if v is not None: self.r[3] = v & M
                pc = self.lr & ~3; continue
            b = self.blocks.get(pc)
            if b is None: b = self.blocks[pc] = self.block(pc)
            pc = b(self)
            if self.steps > stop: raise RuntimeError("too long at %08x" % pc)
        return self.r[3]
