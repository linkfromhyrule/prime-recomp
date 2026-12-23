#!/usr/bin/env python3
"""ppc2c: translate Gekko functions of a DOL into C++ for the Prime Recomp runtime (runner/rt.h).

Usage:
  python -I tools/recomp/ppc2c.py --dol extract/files/rs5fe_p.dol --funcs extract/symbols/fe_ghidra_functions.txt
         --out extract/recomp/fe [--only FILE] [--per-file N]

--funcs   function starts (first column hex; Ghidra export). Only starts inside the DOL's text are used.
--only    translate only these starts (one hex address per line, first column); default: all.
Output (game code: stays in extract/, never commit or publish it):
  funcs.h        declarations of every translated function
  table.cpp      sorted {address, function} table: kAotTable / kAotTableSize
  part_NNN.cpp   the functions, about --per-file guest instructions per file

Translation model (see runner/rt.h): one C++ function per entry. The body is everything reachable from the
entry by non-call control flow, stopping at other listed entries (a branch or fall-through into another entry
becomes a tail jump through Rt::Run). Integer, load/store, branch and CR instructions are translated natively;
everything else (floating point, paired singles, string ops, system instructions...) calls the reference
interpreter for that one instruction (Rt::Exec), so semantics stay identical to the replay runner.
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import ppcscan  # noqa: E402


def H(v):
    return "0x%Xu" % (v & 0xFFFFFFFF)


def sx16(v):
    v &= 0xFFFF
    return v - 0x10000 if v & 0x8000 else v


def mask(mb, me):
    a = 0xFFFFFFFF >> mb
    b = 0xFFFFFFFF if me == 31 else (~(0xFFFFFFFF >> (me + 1))) & 0xFFFFFFFF
    return (a & b) if mb <= me else (a | b)


def G(n):
    return "c.gpr[%d]" % n


def F(a):
    return "F_%08X" % a


# ---------------------------------------------------------------- control flow
def bc_target(w, a):
    bd = sx16(w & 0xFFFC)
    return (bd if w & 2 else a + bd) & 0xFFFFFFFF


def b_target(w, a):
    li = w & 0x03FFFFFC
    if li & 0x02000000:
        li -= 0x04000000
    return (li if w & 2 else a + li) & 0xFFFFFFFF


def flow(w, a):
    """(branch targets that stay in the function if possible, falls through?)"""
    op = w >> 26
    if op == 18:
        if w & 1:
            return [], True                                   # bl
        return [b_target(w, a)], False                        # b
    if op == 16:
        t = bc_target(w, a)
        if w & 1:
            return [], True                                   # bcl (call, or the bcl 20,31,$+4 idiom)
        bo = (w >> 21) & 31
        return [t], (bo & 0x14) != 0x14
    if op == 19:
        x = (w >> 1) & 0x3FF
        bo = (w >> 21) & 31
        if x == 16:                                           # bclr
            return [], bool(w & 1) or (bo & 0x14) != 0x14
        if x == 528:                                          # bcctr
            return [], bool(w & 1) or (bo & 0x10) != 0x10
        if x == 50:                                           # rfi
            return [], False
    return [], True


def is_call(w):
    """bl / bcl / bclrl / bcctrl: the next address can be a return address."""
    if not w & 1:
        return False
    op = w >> 26
    return op in (16, 18) or (op == 19 and ((w >> 1) & 0x3FF) in (16, 528))


def discover(dol, entry, starts, limit=400000):
    body = {}
    work = [entry]
    while work:
        a = work.pop()
        while a not in body and (a == entry or a not in starts) and dol.in_text(a) and len(body) < limit:
            w = dol.word(a)
            body[a] = w
            targets, falls = flow(w, a)
            for t in targets:
                if t not in body and (t == entry or t not in starts) and dol.in_text(t):
                    work.append(t)
            if not falls:
                break
            a += 4
    return body


# ---------------------------------------------------------------- emitter
class Emitter:
    def __init__(self, entry, body, translated):
        self.entry = entry
        self.body = body
        self.translated = translated
        self.used = set()
        self.fallbacks = 0

    def jump(self, t, frm):
        """Branch from frm to t: goto inside the body, else a tail jump. Every loop has a backward branch
        (fall-through only goes forward), so backward gotos tick the runtime's step counter: a loop that never
        ends inside translated code then stops with "did not return" instead of hanging."""
        if t in self.body:
            self.used.add(t)
            if t <= frm:
                return "{ rt.Tick(); goto L_%08X; }" % t
            return "goto L_%08X;" % t
        return "{ c.pc = %s; rt.Run(ret_lr, ret_sp); return; }" % H(t)

    def call(self, t, ret):
        if t in self.translated:
            return ("c.lr = %s; %s(rt); if (c.pc != %s) { rt.Run(ret_lr, ret_sp); return; }"
                    % (H(ret), F(t), H(ret)))
        return "c.lr = %s; c.pc = %s; rt.Run(%s, c.gpr[1]);%s" % (H(ret), H(t), H(ret), self.resumed(ret))

    @staticmethod
    def resumed(ret):
        """After a call: if execution did not come back to the return address (context switch, longjmp,
        frame unwound), finish this function from wherever it is."""
        return " if (c.pc != %s) { rt.Run(ret_lr, ret_sp); return; }" % H(ret)

    def fallback(self, a, w):
        self.fallbacks += 1
        return "rt.Exec(%s, %s);" % (H(a), H(w))

    @staticmethod
    def cond(bo, bi, use_ctr=True):
        pre, parts = "", []
        if use_ctr and not bo & 4:
            pre = "c.ctr--; "
            parts.append("c.ctr == 0" if bo & 2 else "c.ctr != 0")
        if not bo & 16:
            m = H(1 << (31 - bi))
            parts.append("(c.CR() & %s)" % m if bo & 8 else "!(c.CR() & %s)" % m)
        return pre, " && ".join(parts)

    def emit(self, a, w):
        """C++ statements for the instruction at a (fall-through handled by the caller)."""
        op = w >> 26
        rd, ra, rb = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
        simm, uimm = sx16(w), w & 0xFFFF
        rc = w & 1
        nxt = a + 4

        def rc0(reg):
            return " rt.CR0(%s);" % G(reg) if rc else ""

        def ea_d():
            return "%s + %s" % (G(ra), H(simm)) if ra else H(simm)

        # ---- branches
        if op == 18:
            t = b_target(w, a)
            return self.call(t, nxt) if w & 1 else self.jump(t, a)
        if op == 16:
            bo, bi = rd, ra
            t = bc_target(w, a)
            pre, cnd = self.cond(bo, bi)
            if w & 1:
                if t == nxt and not cnd:                       # bcl 20,31,$+4: just sets LR
                    return pre + "c.lr = %s;" % H(nxt)
                body = self.call(t, nxt)
                return "{ %sif (%s) { %s } }" % (pre, cnd or "true", body)  # LR only when taken (Dolphin)
            if not cnd:
                return pre + self.jump(t, a)
            return "{ %sif (%s) %s }" % (pre, cnd, self.jump(t, a))
        if op == 19:
            x = (w >> 1) & 0x3FF
            bo, bi = rd, ra
            if x == 16:                                        # bclr
                pre, cnd = self.cond(bo, bi)
                if w & 1:                                      # blrl: indirect call through LR
                    go = "c.lr = %s; c.pc = t; rt.Run(%s, c.gpr[1]);%s" % (H(nxt), H(nxt), self.resumed(nxt))
                    if cnd:
                        go = "if (%s) { %s }" % (cnd, go)  # LR only when taken (Dolphin)
                    return "{ %sconst u32 t = c.lr & ~3u; %s }" % (pre, go)
                ret = "{ c.pc = c.lr & ~3u; return; }"
                return "{ %sif (%s) %s }" % (pre, cnd, ret) if cnd else pre + ret
            if x == 528:                                       # bcctr (no CTR decrement)
                _, cnd = self.cond(bo | 4, bi)
                if w & 1:
                    go = "c.lr = %s; c.pc = t; rt.Run(%s, c.gpr[1]);%s" % (H(nxt), H(nxt), self.resumed(nxt))
                    if cnd:
                        go = "if (%s) { %s }" % (cnd, go)  # LR only when taken (Dolphin)
                    return "{ const u32 t = c.ctr & ~3u; %s }" % go
                go = "{ c.pc = c.ctr & ~3u; rt.Run(ret_lr, ret_sp); return; }"
                return "if (%s) %s" % (cnd, go) if cnd else go
            if x == 0:                                         # mcrf
                return "c.SetCRField(%d, c.GetCRField(%d));" % ((w >> 23) & 7, (w >> 18) & 7)
            if x == 150:                                       # isync
                return "/* isync */"
            crops = {33: "~(a | b)", 129: "a & ~b", 193: "a ^ b", 225: "~(a & b)", 257: "a & b",
                     289: "~(a ^ b)", 417: "a | ~b", 449: "a | b"}
            if x in crops:
                return ("{ const u32 a = (c.CR() >> %d) & 1, b = (c.CR() >> %d) & 1; "
                        "c.SetCR((c.CR() & %s) | (((%s) & 1) << %d)); }"
                        % (31 - ra, 31 - rb, H(~(1 << (31 - rd))), crops[x], 31 - rd))
            if x == 50:                                        # rfi
                return self.fallback(a, w) + " rt.Run(ret_lr, ret_sp); return;"
            return self.fallback(a, w)
        if op == 17:                                           # sc
            return (self.fallback(a, w) + " if (c.pc != %s) { rt.Run(ret_lr, ret_sp); return; }" % H(nxt))

        # ---- integer immediate
        if op == 14:
            return "%s = %s;" % (G(rd), ea_d())
        if op == 15:
            return "%s = %s;" % (G(rd), "%s + %s" % (G(ra), H(uimm << 16)) if ra else H(uimm << 16))
        if op == 7:
            return "%s = u32(s32(%s) * %d);" % (G(rd), G(ra), simm)
        if op == 8:
            return ("{ const u64 r = u64(u32(~%s)) + u64(%s) + 1; %s = u32(r); c.xer_ca = u8(r >> 32); }"
                    % (G(ra), H(simm), G(rd)))
        if op == 10:
            return "rt.Cmpl(%d, %s, %s);" % ((w >> 23) & 7, G(ra), H(uimm))
        if op == 11:
            return "rt.Cmp(%d, s32(%s), %d);" % ((w >> 23) & 7, G(ra), simm)
        if op in (12, 13):
            return ("{ const u64 r = u64(%s) + u64(%s); %s = u32(r); c.xer_ca = u8(r >> 32);%s }"
                    % (G(ra), H(simm), G(rd), " rt.CR0(%s);" % G(rd) if op == 13 else ""))
        if op == 20:
            sh, mb, me = rb, (w >> 6) & 31, (w >> 1) & 31
            m = mask(mb, me)
            return ("%s = (%s & %s) | (std::rotl(%s, %d) & %s);%s"
                    % (G(ra), G(ra), H(~m), G(rd), sh, H(m), rc0(ra)))
        if op == 21:
            sh, mb, me = rb, (w >> 6) & 31, (w >> 1) & 31
            return "%s = std::rotl(%s, %d) & %s;%s" % (G(ra), G(rd), sh, H(mask(mb, me)), rc0(ra))
        if op == 23:
            mb, me = (w >> 6) & 31, (w >> 1) & 31
            return ("%s = std::rotl(%s, int(%s & 31)) & %s;%s"
                    % (G(ra), G(rd), G(rb), H(mask(mb, me)), rc0(ra)))
        if op in (24, 25, 26, 27, 28, 29):
            imm = uimm << 16 if op & 1 else uimm
            sym = {24: "|", 25: "|", 26: "^", 27: "^", 28: "&", 29: "&"}[op]
            return "%s = %s %s %s;%s" % (G(ra), G(rd), sym, H(imm), " rt.CR0(%s);" % G(ra) if op >= 28 else "")

        # ---- loads / stores (d-form)
        if op in (32, 33, 34, 35, 40, 41, 42, 43):
            upd = op & 1
            size = 32 if op <= 33 else 8 if op <= 35 else 16
            val = "rt.R%d(ea)" % size
            if op in (42, 43):
                val = "u32(s32(s16(%s)))" % val
            ea = "%s + %s" % (G(ra), H(simm)) if upd else ea_d()
            return "{ const u32 ea = %s; %s = %s;%s }" % (ea, G(rd), val, " %s = ea;" % G(ra) if upd else "")
        if op in (36, 37, 38, 39, 44, 45):
            upd = op & 1
            size = 32 if op <= 37 else 8 if op <= 39 else 16
            ea = "%s + %s" % (G(ra), H(simm)) if upd else ea_d()
            return "{ const u32 ea = %s; rt.W%d(ea, %s);%s }" % (ea, size, G(rd), " %s = ea;" % G(ra) if upd else "")
        if op in (48, 49, 50, 51, 52, 53, 54, 55):
            upd = op & 1
            ea = "%s + %s" % (G(ra), H(simm)) if upd else ea_d()
            return self.fp_ls(op, ea, rd, ra, upd)

        if op in (46, 47):                                     # lmw / stmw, unrolled
            ea = ea_d()
            s = "{ const u32 ea = %s; if (ea & 3) rt.Abort(\"%s alignment\", ea); " % (ea, "lmw" if op == 46 else "stmw")
            for k, r in enumerate(range(rd, 32)):
                s += ("%s = rt.R32(ea + %d); " % (G(r), 4 * k)) if op == 46 else ("rt.W32(ea + %d, %s); " % (4 * k, G(r)))
            return s + "}"

        # ---- floating point: the shared semantics in runner/ppc_ops.h
        x10 = (w >> 1) & 0x3FF
        x5 = x10 & 31
        rcb = "true" if rc else "false"
        if op in (56, 57, 60, 61):                             # psq_l psq_lu psq_st psq_stu
            upd = op & 1
            d12 = ((w & 0xFFF) ^ 0x800) - 0x800
            ea = "%s + %s" % (G(ra), H(d12)) if (upd or ra) else H(d12)
            return ("{ const u32 ea = %s; rt.Psq(%s, ea, %d, %d, %d, true);%s }"
                    % (ea, "true" if op <= 57 else "false", rd, (w >> 15) & 1, (w >> 12) & 7,
                       " %s = ea;" % G(ra) if upd else ""))
        if op == 4:
            x6 = x10 & 63
            if x6 in (6, 7, 38, 39):                           # psq_lx psq_stx psq_lux psq_stux
                upd = x6 >= 38
                ea = "%s + %s" % (G(ra), G(rb)) if (upd or ra) else G(rb)
                return ("{ const u32 ea = %s; rt.Psq(%s, ea, %d, %d, %d, false);%s }"
                        % (ea, "true" if x6 in (6, 38) else "false", rd, (w >> 10) & 1, (w >> 7) & 7,
                           " %s = ea;" % G(ra) if upd else ""))
            if x5 in (10, 11, 12, 13, 14, 15, 18, 20, 21, 23, 24, 25, 26, 28, 29, 30, 31) or \
                    x10 in (0, 32, 64, 96, 40, 72, 136, 264, 528, 560, 592, 624):
                # (the interpreter also checks HID2.PSE; the game never turns it off)
                return "op::PS(c, %d, %d, %d, %d, %d, %s);" % (x10, rd, ra, rb, (w >> 6) & 31, rcb)
            return self.fallback(a, w)                         # dcbz_l
        if op == 59 and x5 in (18, 20, 21, 24, 25, 28, 29, 30, 31):
            return "op::FArith(c, %d, true, %d, %d, %d, %d, %s);" % (x5, rd, ra, rb, (w >> 6) & 31, rcb)
        if op == 63:
            if x5 >= 16 and x5 in (18, 20, 21, 23, 25, 26, 28, 29, 30, 31):
                return "op::FArith(c, %d, false, %d, %d, %d, %d, %s);" % (x5, rd, ra, rb, (w >> 6) & 31, rcb)
            if x10 in (0, 32):
                return "op::FCmp(c, %d, %d, %d, %s);" % ((w >> 23) & 7, ra, rb, "true" if x10 == 32 else "false")
            if x10 == 12:
                return "op::Frsp(c, %d, %d, %s);" % (rd, rb, rcb)
            if x10 in (14, 15):
                return "op::Fctiw(c, %d, %d, %s, %s);" % (rd, rb, "true" if x10 == 15 else "false", rcb)
            if x10 in (40, 72, 136, 264):
                return "op::FMove(c, %d, %d, %d, %s);" % (x10, rd, rb, rcb)
            return self.fallback(a, w)                         # mffs / mtfs*: they also set the host FP mode

        if op == 31:
            return self.op31(a, w, rd, ra, rb, rc)
        return self.fallback(a, w)

    def fp_ls(self, op, ea, rd, ra, upd):
        load = op <= 51
        single = op in (48, 49, 52, 53)
        s = "{ const u32 ea = %s; if (ea & 3) rt.Abort(\"fp %s alignment\", ea); " % (ea, "load" if load else "store")
        if load and single:
            s += "const u64 d = ConvertToDouble(rt.R32(ea)); c.ps0[%d] = c.ps1[%d] = d;" % (rd, rd)
        elif load:
            s += "c.ps0[%d] = rt.R64(ea);" % rd
        elif single:
            s += "rt.W32(ea, ConvertToSingle(c.ps0[%d]));" % rd
        else:
            s += "rt.W64(ea, c.ps0[%d]);" % rd
        if upd:
            s += " %s = ea;" % G(ra)
        return s + " }"

    def op31(self, a, w, rd, ra, rb, rc):
        x = (w >> 1) & 0x3FF
        A, B, D = G(ra), G(rb), G(rd)

        def rcd():
            return " rt.CR0(%s);" % D if rc else ""

        def rca():
            return " rt.CR0(%s);" % A if rc else ""

        ea_x = "%s + %s" % (A, B) if ra else B
        # arithmetic (OE=1 forms go to the interpreter)
        arith = {266: ("A", "B", "0", False), 10: ("A", "B", "0", True), 138: ("A", "B", "c.xer_ca", True),
                 234: ("A", "0xFFFFFFFFu", "c.xer_ca", True), 202: ("A", "0u", "c.xer_ca", True),
                 40: ("~A", "B", "1", False), 8: ("~A", "B", "1", True), 136: ("~A", "B", "c.xer_ca", True),
                 232: ("~A", "0xFFFFFFFFu", "c.xer_ca", True), 200: ("~A", "0u", "c.xer_ca", True)}
        if x in arith:
            p, q, cin, setca = arith[x]
            p = p.replace("A", A)
            q = q.replace("B", B)
            if not setca and cin == "0":
                return "%s = %s + %s;%s" % (D, p, q, rcd())
            if not setca:
                return "%s = %s + %s + %s;%s" % (D, p, q, cin, rcd())
            return ("{ const u64 r = u64(u32(%s)) + u64(u32(%s)) + %s; c.xer_ca = u8(r >> 32); %s = u32(r);%s }"
                    % (p, q, cin, D, rcd()))
        if x == 104:
            return "%s = 0u - %s;%s" % (D, A, rcd())
        if x == 235:
            return "%s = u32(s64(s32(%s)) * s64(s32(%s)));%s" % (D, A, B, rcd())
        if x == 75:
            return "%s = u32(u64(s64(s32(%s)) * s64(s32(%s))) >> 32);%s" % (D, A, B, rcd())
        if x == 11:
            return "%s = u32((u64(%s) * u64(%s)) >> 32);%s" % (D, A, B, rcd())
        if x == 491:
            return ("{ const s32 p = s32(%s), q = s32(%s); const bool ovf = q == 0 || (u32(p) == 0x80000000u && q == -1); "
                    "%s = ovf ? (p < 0 ? 0xFFFFFFFFu : 0u) : u32(p / q);%s }" % (A, B, D, rcd()))
        if x == 459:
            return "{ const u32 p = %s, q = %s; %s = q == 0 ? 0u : p / q;%s }" % (A, B, D, rcd())
        if x == 0:
            return "rt.Cmp(%d, s32(%s), s32(%s));" % ((w >> 23) & 7, A, B)
        if x == 32:
            return "rt.Cmpl(%d, %s, %s);" % ((w >> 23) & 7, A, B)
        logic = {28: "%s & %s", 60: "%s & ~%s", 444: "%s | %s", 412: "%s | ~%s", 124: "~(%s | %s)",
                 476: "~(%s & %s)", 316: "%s ^ %s", 284: "~(%s ^ %s)"}
        if x in logic:
            return "%s = %s;%s" % (A, logic[x] % (D, B), rca())
        if x == 954:
            return "%s = u32(s32(s8(%s)));%s" % (A, D, rca())
        if x == 922:
            return "%s = u32(s32(s16(%s)));%s" % (A, D, rca())
        if x == 26:
            return "%s = u32(std::countl_zero(%s));%s" % (A, D, rca())
        if x == 24:
            return "{ const u32 n = %s & 0x3F; %s = n > 31 ? 0u : %s << n;%s }" % (B, A, D, rca())
        if x == 536:
            return "{ const u32 n = %s & 0x3F; %s = n > 31 ? 0u : %s >> n;%s }" % (B, A, D, rca())
        if x == 792:
            return ("{ const u32 s = %s, n = %s; if (n & 0x20) { %s = (s & 0x80000000u) ? 0xFFFFFFFFu : 0u; "
                    "c.xer_ca = (s & 0x80000000u) ? 1 : 0; } else { const u32 k = n & 31; %s = u32(s32(s) >> k); "
                    "c.xer_ca = (s32(s) < 0 && k > 0 && (s << (32 - k)) != 0) ? 1 : 0; }%s }" % (D, B, A, A, rca()))
        if x == 824:
            n = rb
            ca = "(s32(s) < 0 && (s << %d) != 0) ? 1 : 0" % (32 - n) if n else "0"
            return "{ const u32 s = %s; %s = u32(s32(s) >> %d); c.xer_ca = %s;%s }" % (D, A, n, ca, rca())
        # loads / stores (x-form)
        ild = {23: (32, False), 55: (32, True), 87: (8, False), 119: (8, True), 279: (16, False),
               311: (16, True), 343: (16, False), 375: (16, True)}
        if x in ild:
            size, upd = ild[x]
            val = "rt.R%d(ea)" % size
            if x in (343, 375):
                val = "u32(s32(s16(%s)))" % val
            ea = "%s + %s" % (A, B) if upd else ea_x
            return "{ const u32 ea = %s; %s = %s;%s }" % (ea, D, val, " %s = ea;" % A if upd else "")
        ist = {151: (32, False), 183: (32, True), 215: (8, False), 247: (8, True), 407: (16, False), 439: (16, True)}
        if x in ist:
            size, upd = ist[x]
            ea = "%s + %s" % (A, B) if upd else ea_x
            return "{ const u32 ea = %s; rt.W%d(ea, %s);%s }" % (ea, size, D, " %s = ea;" % A if upd else "")
        fls = {535: 48, 567: 49, 599: 50, 631: 51, 663: 52, 695: 53, 727: 54, 759: 55}
        if x in fls:
            op = fls[x]
            upd = op & 1
            return self.fp_ls(op, "%s + %s" % (A, B) if upd else ea_x, rd, ra, upd)
        # SPRs / CR
        spr = ((w >> 16) & 0x1F) | ((w >> 6) & 0x3E0)
        if x == 339 and spr in (1, 8, 9):
            return "%s = %s;" % (D, {1: "c.GetXER()", 8: "c.lr", 9: "c.ctr"}[spr])
        if x == 467 and spr in (1, 8, 9):
            return {1: "c.SetXER(%s);", 8: "c.lr = %s;", 9: "c.ctr = %s;"}[spr] % D
        if x == 1014:                                          # dcbz
            return "rt.ZeroLine((%s) & ~31u);" % ea_x
        if x == 371:                                           # mftb (TBL 268 / TBU 269)
            return "%s = rt.SprRead(%d);" % (D, spr)
        if x == 83:                                            # mfmsr
            return "%s = c.msr;" % D
        if x == 146:                                           # mtmsr (the in-Dolphin backend must also check
            return "c.msr = %s; c.fp.msr = c.msr; c.fp.CheckFPExceptions();" % D  # pending interrupts here, like Dolphin)
        if x == 19:
            return "%s = c.CR();" % D
        if x == 144:
            crm = (w >> 12) & 0xFF
            m = 0
            for k in range(8):
                if crm & (1 << k):
                    m |= 0xF << (k * 4)
            return "c.SetCR((c.CR() & %s) | (%s & %s));" % (H(~m), D, H(m))
        if x in (54, 86, 246, 278, 470, 982, 598, 854):
            return "/* cache/sync */"
        return self.fallback(a, w)

    def function(self, dol):
        out = []
        addrs = sorted(self.body)
        code = {}
        for i, a in enumerate(addrs):
            w = self.body[a]
            s = self.emit(a, w)
            _, falls = flow(w, a)
            if falls:
                nxt = a + 4
                if i + 1 < len(addrs) and addrs[i + 1] == nxt:
                    pass
                elif nxt in self.body:
                    self.used.add(nxt)
                    s += " goto L_%08X;" % nxt
                else:
                    s += " c.pc = %s; rt.Run(ret_lr, ret_sp); return;" % H(nxt)
            code[a] = s
        out.append("void %s(Rt& rt)\n{\n  Cpu& c = rt.c;\n"
                   "  [[maybe_unused]] const u32 ret_lr = c.lr;\n"
                   "  [[maybe_unused]] const u32 ret_sp = c.gpr[1];\n"
                   "  if (rt.debug && !rt.Enter(%s)) { c.pc = %s; rt.Run(ret_lr, ret_sp); return; }\n"
                   % (F(self.entry), H(self.entry), H(self.entry)))
        if self.entry != addrs[0]:
            self.used.add(self.entry)
            out.append("  goto L_%08X;\n" % self.entry)
        for a in addrs:
            if a in self.used:
                out.append("L_%08X:\n" % a)
            if a != self.entry and dol.in_text(a - 4) and is_call(dol.word(a - 4)):
                # A return address: if it is this call's own, or an enclosing Run's stop point, the call has
                # ended here even without a blr (code shared with the caller), the rule Rt::Run and the
                # recorder use.
                out.append("  if ((ret_lr == %s && c.gpr[1] == ret_sp) || rt.AtStop(%s, c.gpr[1])) "
                           "{ c.pc = %s; return; }\n" % (H(a), H(a), H(a)))
            out.append("  %s  // %08X %08X\n" % (code[a], a, self.body[a]))
        out.append("}\n")
        return "".join(out)


def read_addrs(path):
    s = set()
    for line in open(path, encoding="utf-8", errors="replace"):
        p = line.split()
        if p and not line.startswith("#"):
            try:
                s.add(int(p[0], 16))
            except ValueError:
                pass
    return s


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dol", required=True)
    ap.add_argument("--funcs", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--only")
    ap.add_argument("--per-file", type=int, default=60000)
    a = ap.parse_args()
    dol = ppcscan.Dol(a.dol)
    starts = {x for x in read_addrs(a.funcs) if dol.in_text(x)}
    todo = sorted(starts & read_addrs(a.only)) if a.only else sorted(starts)
    translated = set(todo)
    os.makedirs(a.out, exist_ok=True)
    head = ('// Generated by tools/recomp/ppc2c.py from game code: never commit or publish.\n'
            '#include "funcs.h"\n#include <bit>\nnamespace ppc\n{\n')
    parts, cur, cur_n = [], [], 0
    stats = {"functions": 0, "instructions": 0, "fallback": 0, "largest": (0, 0)}
    for e in todo:
        body = discover(dol, e, starts)
        em = Emitter(e, body, translated)
        cur.append(em.function(dol))
        cur_n += len(body)
        stats["functions"] += 1
        stats["instructions"] += len(body)
        stats["fallback"] += em.fallbacks
        stats["largest"] = max(stats["largest"], (len(body), e))
        if cur_n >= a.per_file:
            parts.append(cur)
            cur, cur_n = [], 0
    if cur:
        parts.append(cur)
    for i, p in enumerate(parts):
        with open(os.path.join(a.out, "part_%03d.cpp" % i), "w", newline="\n") as f:
            f.write(head + "\n".join(p) + "}  // namespace ppc\n")
    with open(os.path.join(a.out, "funcs.h"), "w", newline="\n") as f:
        f.write("// Generated by tools/recomp/ppc2c.py: never commit or publish.\n#pragma once\n"
                '#include "rt.h"\n#include "ppc_ops.h"\nnamespace ppc\n{\n')
        for e in todo:
            f.write("void %s(Rt& rt);\n" % F(e))
        f.write("}  // namespace ppc\n")
    with open(os.path.join(a.out, "table.cpp"), "w", newline="\n") as f:
        f.write('// Generated by tools/recomp/ppc2c.py: never commit or publish.\n#include "funcs.h"\n'
                "namespace ppc\n{\nextern const AotEntry kAotTable[] = {\n")
        for e in todo:
            f.write("    {0x%08Xu, &%s},\n" % (e, F(e)))
        f.write("};\nextern const size_t kAotTableSize = %d;\n}  // namespace ppc\n" % len(todo))
    # stale parts from an earlier, bigger run would otherwise be compiled too
    i = len(parts)
    while os.path.exists(os.path.join(a.out, "part_%03d.cpp" % i)):
        os.remove(os.path.join(a.out, "part_%03d.cpp" % i))
        i += 1
    n = stats["instructions"] or 1
    print("%d functions, %d instructions (%.1f%% to the interpreter), %d files, largest %d at %08X"
          % (stats["functions"], stats["instructions"], 100.0 * stats["fallback"] / n, len(parts),
             stats["largest"][0], stats["largest"][1]))


if __name__ == "__main__":
    main()
