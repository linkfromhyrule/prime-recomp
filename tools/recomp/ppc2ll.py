#!/usr/bin/env python3
"""ppc2ll: translate Gekko functions of a DOL into LLVM IR for the Prime Recomp runtime (runner/rt.h).

Same translation model and function bodies as ppc2c.py (C++ backend), but the output is LLVM IR text that
calls the semantic helpers in runner/ir_ops.cpp (compiled to bitcode once). The replay runner's IR build
(runner/build_ir.cmd) links each module with that bitcode, optimizes and compiles it in memory (LLVM's JIT),
which is what the Android app will do on the device. This script is the prototype of that translator.

Register file: each function keeps GPRs, FPRs, CR, LR, CTR and XER CA/SO/OV in a local [94 x i64] (ir_ops.cpp `Regs`),
which LLVM promotes to SSA values. A forward dataflow over the body tracks which of them may differ from the
CPU state ("dirty"); those are stored back (phr_sync_out) before calls, Run, the interpreter and every exit,
and everything is reloaded (phr_sync_in) after calls and interpreted instructions. A second one (Emitter.singles) tracks
which FPR halves hold values with single precision, whose products need no rounding of the second factor.

Usage:
  python -I tools/recomp/ppc2ll.py --dol extract/files/rs5fe_p.dol --funcs extract/symbols/fe_ghidra_functions.txt
         --out extract/recomp/fe_ir [--only FILE] [--per-file N] [--rso extract/files fe extract/rsolink]
--rso: the game's RSO modules too, as tools/rsolink.py linked them (runner/translator/rso.h explains the model: code
at link addresses, the run-time address added from Rt::mod).
Output (game code: stays in extract/, never commit or publish it): part_NNN.ll, one module per about
--per-file guest instructions. Translated functions are the defined F_<addr> functions.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import dolinfo  # noqa: E402
import ppcscan  # noqa: E402
from ppc2c import (F, b_target, bc_target, discover, flow, is_call, read_addrs)  # noqa: E402

# helper -> IR signature (runner/ir_ops.cpp)
SIG = {
    "phr_set_lr": "void (ptr, i32)", "phr_pc_is": "i1 (ptr, i32)", "phr_back": "i1 (ptr, i32)",
    "phr_charge": "void (ptr, i32)", "phr_blr": "void (ptr, ptr)", "phr_tick": "i1 (ptr)",
    "phr_service": "void (ptr, i32)", "phr_fp_ok": "i1 (ptr)",
    "phr_run": "void (ptr, ptr)", "phr_exec": "void (ptr, i32, i32)", "phr_enter": "i1 (ptr, ptr, i32)",
    "phr_enter_slow": "i32 (ptr, ptr, i32)", "phr_resume_at": "i32 (ptr)", "phr_retpoint": "i1 (ptr, ptr, i32)",
    "phr_tail": "void (ptr, ptr, i32)", "phr_tail_ctr": "void (ptr, ptr)",
    "phr_call_run": "void (ptr, i32, i32)", "phr_call_lr": "void (ptr, i32)", "phr_call_ctr": "void (ptr, i32)",
    "phr_tail_end": "void (ptr, ptr)", "phr_fn_jump_ctr": "ptr (ptr)",
    "phr_fn_ctr": "ptr (ptr, i32)", "phr_fn_lr": "ptr (ptr, i32)",
    "phr_bc": "i1 (ptr, i32)", "phr_bcctr_cond": "i1 (ptr, i32)",
    "phr_sync_out": "void (ptr, ptr, i64, i32)", "phr_sync_in": "void (ptr, ptr, i32)",
    "phr_mod": "i32 (ptr, i32)",
}
AT_FORMS = ("addi", "addis", "ld", "st", "fpls_d")         # RSO modules: the immediate is part of a moving address
for _o in AT_FORMS:
    SIG["phr_%s_at" % _o] = "void (ptr, ptr, i32, i32)"
OPS = ["addi", "addis", "mulli", "subfic", "cmpli", "cmpi", "addic", "rlwimi", "rlwinm", "rlwnm", "logi", "ld",
       "st", "lmw", "stmw", "fpls_d", "fpls_x", "psq_d", "psq_x", "ldx", "stx", "dcbz", "ps", "fa59", "fa63",
       "fcmp", "frsp", "fctiw", "fmove", "arith", "muldiv", "cmp", "logic", "spr", "mcrf", "crop"]
for _o in OPS:
    SIG["phr_" + _o] = "void (ptr, ptr, i32)"
MUL_FORMS = ("ps", "fa59")                                 # take what is known of the second factor (Emitter.singles)
for _o in MUL_FORMS:
    SIG["phr_" + _o] = "void (ptr, ptr, i32, i32)"

NOP = "nop"

# register file bits (ir_ops.cpp phr_sync_out): GPR n = bit n, CR field n = bit 32 + n, FPR n = bit 64 + n
LR, CTR, CA, SO = 1 << 40, 1 << 41, 1 << 42, 1 << 43


def CR(n):
    return 1 << (32 + n)


def FR(n):
    return 1 << (64 + n)


def form(w):
    """Helper for a non-branch instruction translated natively (same set as ppc2c.py), NOP, or None
    (the interpreter runs it: phr_exec)."""
    op = w >> 26
    x10 = (w >> 1) & 0x3FF
    x5 = x10 & 31
    simple = {14: "addi", 15: "addis", 7: "mulli", 8: "subfic", 10: "cmpli", 11: "cmpi", 12: "addic", 13: "addic",
              20: "rlwimi", 21: "rlwinm", 23: "rlwnm", 46: "lmw", 47: "stmw"}
    if op in simple:
        return simple[op]
    if 24 <= op <= 29:
        return "logi"
    if op in (32, 33, 34, 35, 40, 41, 42, 43):
        return "ld"
    if op in (36, 37, 38, 39, 44, 45):
        return "st"
    if 48 <= op <= 55:
        return "fpls_d"
    if op in (56, 57, 60, 61):
        return "psq_d"
    if op == 4:
        x6 = x10 & 63
        if x6 in (6, 7, 38, 39):
            return "psq_x"
        if x5 in (10, 11, 12, 13, 14, 15, 18, 20, 21, 23, 24, 25, 26, 28, 29, 30, 31) or \
                x10 in (0, 32, 64, 96, 40, 72, 136, 264, 528, 560, 592, 624):
            return "ps"
        return None
    if op == 59:
        return "fa59" if x5 in (18, 20, 21, 24, 25, 28, 29, 30, 31) else None
    if op == 63:
        if x5 >= 16 and x5 in (18, 20, 21, 23, 25, 26, 28, 29, 30, 31):
            return "fa63"
        return {0: "fcmp", 32: "fcmp", 12: "frsp", 14: "fctiw", 15: "fctiw", 40: "fmove", 72: "fmove",
                136: "fmove", 264: "fmove"}.get(x10)
    if op == 19:
        if x10 == 0:
            return "mcrf"
        if x10 == 150:
            return NOP
        if x10 in (33, 129, 193, 225, 257, 289, 417, 449):
            return "crop"
        return None
    if op == 31:
        if x10 in (266, 10, 138, 234, 202, 40, 8, 136, 232, 200):
            return "arith"
        if x10 in (104, 235, 75, 11, 491, 459):
            return "muldiv"
        if x10 in (0, 32):
            return "cmp"
        if x10 in (28, 60, 444, 412, 124, 476, 316, 284, 954, 922, 26, 24, 536, 792, 824):
            return "logic"
        if x10 in (23, 55, 87, 119, 279, 311, 343, 375):
            return "ldx"
        if x10 in (151, 183, 215, 247, 407, 439):
            return "stx"
        if x10 in (535, 567, 599, 631, 663, 695, 727, 759, 983):  # ... stfiwx
            return "fpls_x"
        spr = ((w >> 16) & 0x1F) | ((w >> 6) & 0x3E0)
        if x10 in (339, 467) and (spr in (1, 8, 9) or 912 <= spr <= 919):  # XER LR CTR GQR0-7
            return "spr"
        if x10 in (371, 83, 146, 19, 144):
            return "spr"
        if x10 == 1014:
            return "dcbz"
        if x10 in (54, 86, 246, 278, 470, 598, 854):         # (icbi: to the interpreter, the host watches it)
            return NOP
    return None


FP_FORMS = {"fpls_d", "fpls_x", "psq_d", "psq_x", "ps", "fa59", "fa63", "fcmp", "frsp", "fctiw", "fmove"}


def writes(w, f):
    """Register-file bits a natively translated instruction (helper f) may change."""
    op = w >> 26
    rd, ra = (w >> 21) & 31, (w >> 16) & 31
    x = (w >> 1) & 0x3FF
    rc = CR(0) if w & 1 else 0
    rc1 = CR(1) if w & 1 else 0
    D, A = 1 << rd, 1 << ra
    if f in ("addi", "addis", "mulli"):
        return D
    if f == "subfic":
        return D | CA
    if f in ("cmpli", "cmpi", "cmp", "mcrf", "crop", "fcmp"):  # (crop: CR bit rd, in the same field number)
        return CR(rd >> 2)
    if f == "ps":
        return CR(rd >> 2) if x in (0, 32, 64, 96) else FR(rd) | rc1
    if f == "addic":
        return D | CA | (CR(0) if op == 13 else 0)
    if f in ("rlwimi", "rlwinm", "rlwnm"):
        return A | rc
    if f == "logi":
        return A | (CR(0) if op >= 28 else 0)
    if f == "ld":
        return D | (A if op & 1 else 0)
    if f == "ldx":
        return D | (A if x in (55, 119, 311, 375) else 0)
    if f == "st":
        return A if op & 1 else 0
    if f == "fpls_d":
        return (A if op & 1 else 0) | (FR(rd) if op <= 51 else 0)
    if f == "psq_d":
        return (A if op & 1 else 0) | (FR(rd) if op <= 57 else 0)
    if f == "stx":
        return A if x in (183, 247, 439) else 0
    if f == "fpls_x":
        return (A if x in (567, 631, 695, 759) else 0) | (FR(rd) if x <= 631 else 0)
    if f == "psq_x":
        return (A if (x & 63) >= 38 else 0) | (FR(rd) if x & 63 in (6, 38) else 0)
    if f == "lmw":
        return sum(1 << r for r in range(rd, 32))
    if f in ("fa59", "fa63", "frsp", "fctiw", "fmove"):
        return FR(rd) | rc1
    if f == "arith":
        return D | CA | rc
    if f == "muldiv":
        return D | rc
    if f == "logic":
        return A | rc | (CA if x in (792, 824) else 0)
    if f == "spr":
        spr = ((w >> 16) & 0x1F) | ((w >> 6) & 0x3E0)
        if x == 467:
            return {1: CA | SO, 8: LR, 9: CTR}.get(spr, 0)
        if x == 146:
            return 0
        if x == 144:
            return sum(CR(n) for n in range(8) if (w >> 12) & (0x80 >> n))
        return D
    return 0                                               # stmw dcbz nop


def fprs(w, f):
    """FPRs an FP instruction may read or write (a mask; unused fields count too)"""
    if f not in FP_FORMS:
        return 0
    m = 1 << ((w >> 21) & 31)
    if f not in ("fpls_d", "fpls_x", "psq_d", "psq_x"):
        m |= 1 << ((w >> 16) & 31) | 1 << ((w >> 11) & 31) | 1 << ((w >> 6) & 31)
    return m


def single(w, f, k):
    """FPR halves known to hold values with single precision (bit n: ps0 of FPR n, 32 + n: ps1) after the natively
    translated instruction, given those before it"""
    if f not in FP_FORMS:
        return k
    d, a, b, c = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31
    x = (w >> 1) & 0x3FF

    def has(r, half):
        return (k >> (r + 32 * half)) & 1

    if f in ("fpls_d", "fpls_x"):
        op = w >> 26 if f == "fpls_d" else {535: 48, 567: 49, 599: 50, 631: 51}.get(x, 52)
        if op >= 52:
            return k
        p0, p1 = (1, 1) if op <= 49 else (0, has(d, 1))
    elif f == "psq_d":
        if w >> 26 >= 60:
            return k
        p0, p1 = 1, 1
    elif f == "psq_x":
        if x & 63 not in (6, 38):
            return k
        p0, p1 = 1, 1
    elif f == "fcmp" or f == "ps" and x in (0, 32, 64, 96):
        return k
    elif f == "ps":
        if x in (40, 72, 136, 264):
            p0, p1 = has(b, 0), has(b, 1)
        elif x in (528, 560, 592, 624):                    # ps_merge00 01 10 11
            p0, p1 = has(a, (x - 528) >> 6 & 1), has(b, (x - 528) >> 5 & 1)
        elif x & 31 == 23:
            p0, p1 = has(b, 0) & has(c, 0), has(b, 1) & has(c, 1)
        else:
            p0, p1 = 1, 1
    elif f in ("fa59", "frsp"):
        p0, p1 = 1, 1
    elif f == "fmove":
        p0, p1 = has(b, 0), has(d, 1)
    elif f == "fa63" and x & 31 == 23:
        p0, p1 = has(b, 0) & has(c, 0), has(d, 1)
    else:                                                  # fa63 fctiw
        p0, p1 = 0, has(d, 1)
    return k & ~(1 << d | 1 << (32 + d)) | p0 << d | p1 << (32 + d)


def has_cond(w):
    bo = (w >> 21) & 31
    if w >> 26 == 19 and (w >> 1) & 0x3FF == 528:          # bcctr: no CTR decrement
        bo |= 4
    return (bo & 0x14) != 0x14


def effect(w, a, d):
    """Dirty set after the instruction (falling through) given dirty set d before it. Same rules as
    Emitter.emit: full syncs leave nothing dirty; conditional ones leave the not-taken path's set."""
    op = w >> 26
    nxt = (a + 4) & 0xFFFFFFFF
    bo = (w >> 21) & 31
    dec = CTR if not bo & 4 else 0
    if op == 18:
        return 0 if w & 1 else d
    if op == 16:
        if w & 1:
            if bc_target(w, a) == nxt and not has_cond(w):
                return d | LR
            return d | dec if has_cond(w) else 0
        return d | dec
    if op == 19:
        x = (w >> 1) & 0x3FF
        if x == 16:
            return (d | dec if has_cond(w) else 0) if w & 1 else d | dec
        if x == 528:
            return (d if has_cond(w) else 0) if w & 1 else d
        if x == 50:
            return 0
    if op == 17:
        return 0
    f = form(w)
    if f is None:
        return 0
    if f == NOP:
        return d
    return d | writes(w, f)


def I(v):
    """i32 literal (signed, so the IR parser accepts every value)"""
    v &= 0xFFFFFFFF
    return str(v - 0x100000000 if v & 0x80000000 else v)


class Module:
    """An RSO module at its link address (rsolink.py). sites: instruction address -> ("%md" or "%mb", target) for address
    fields that move with the module or its .bss"""
    def __init__(self, index, base, b):
        self.index, self.base, self.size = index, base, len(b)
        r = dolinfo.parse_rso(b)
        self.code_off, self.code_size = r["secs"][r["prolog_sec"]]
        bss = next((i for i, (o, n) in enumerate(r["secs"]) if n and not o), None)
        known = [n in self.dolsym for n in r["imports"]]
        unres = base + self.code_off + r["unres"]
        self.sites = {}
        for kind in ("int", "ext"):
            for j in range(r[kind + "_sz"] // 12):
                o, info, add = struct.unpack_from(">3I", b, r[kind + "_off"] + 12 * j)
                if info & 0xFF == 10 or not self.code_off <= o < self.code_off + self.code_size:
                    continue
                k = info >> 8
                if kind == "ext":
                    if known[k]:
                        continue                           # a DOL symbol: does not move
                    v = ("%md", unres)
                elif k == bss:
                    v = ("%mb", ((base + self.size + 31) & ~31) + add)
                else:
                    v = ("%md", base + r["secs"][k][0] + add)
                op = b[o & ~3] >> 2                        # what native() can give a run-time address (rso.cpp)
                if not (op == 15 if info & 0xFF == 6 else
                        info & 0xFF == 4 and (op == 14 or 32 <= op <= 55 and op not in (46, 47))):
                    sys.exit("relocation type %d on opcode %d at %08X" % (info & 0xFF, op, base + o))
                self.sites[(base + o) & ~3] = v


class Image:
    """The DOL plus the modules' code"""
    def __init__(self, dol, mods, data, data_base):
        self.dol, self.mods, self.data, self.data_base = dol, mods, data, data_base

    def module(self, a):
        return next((m for m in self.mods if m.base <= a < m.base + m.size), None)

    def in_text(self, a):
        if a < self.data_base:
            return self.dol.in_text(a)
        m = self.module(a)
        return m is not None and m.code_off <= a - m.base < m.code_off + m.code_size

    def word(self, a):
        if a < self.data_base:
            return self.dol.word(a)
        return struct.unpack_from(">I", self.data, a - self.data_base)[0]


def load_rsos(dol, root, game, linkdir):
    """rsolink.py's output + the module files -> Image, function starts"""
    d = os.path.join(root, game, "RSO", "Production")
    sel = dolinfo.parse_rso(open(os.path.join(d, "selfile.sel"), "rb").read())
    Module.dolsym = {n for n, _, si in sel["exports"] if si in dol.sel_base()}
    base, heads, starts = 0, {}, set()
    for l in open(os.path.join(linkdir, "%s_rso_layout.txt" % game), encoding="utf-8"):
        f = l.split()
        if f[0] == "BASE":
            base = int(f[1], 16)
        elif f[0] == "LABEL" and f[2].endswith("_header"):
            heads[f[2][:-7] + ".rso"] = int(f[1], 16)
        elif f[0] == "FUNC":
            starts.add(int(f[1], 16))
    names = sorted(f for f in os.listdir(d) if f.endswith(".rso"))
    mods = [Module(i, heads[f], open(os.path.join(d, f), "rb").read()) for i, f in enumerate(names)]
    return Image(dol, mods, open(os.path.join(linkdir, "%s_rso.bin" % game), "rb").read(), base), starts


class Emitter:
    def __init__(self, entry, body, translated, mod=None):
        self.mod = mod                                     # the RSO module the function is in (None: the DOL)
        self.entry = entry
        self.body = body
        self.translated = translated
        self.callees = set()
        self.used = set()
        self.fallbacks = 0
        self.lines = []
        self.n = 0
        self.cur = 0
        self.known = 0                                     # singles() before the instruction
        self.fp = False                                    # MSR.FP was tested in this block
        self.fprs = 0                                      # the FPRs the body uses
        self.resumes = []                                  # return addresses Run can resume at (Rt::Resume)

    def tmp(self):
        self.n += 1
        return "%%v%d" % self.n

    def A(self, a):
        """A guest code address as an IR value: a constant in the DOL, link address + delta in an RSO module"""
        if not self.mod or not self.mod.base <= a < self.mod.base + self.mod.size:
            return I(a)
        v = self.tmp()
        self.ins("%s = add i32 %%md, %s" % (v, I(a)))
        return v

    def site_value(self, s):
        v = self.tmp()
        self.ins("%s = add i32 %s, %s" % (v, s[0], I(s[1])))
        return v

    def native(self, a, w, f):
        s = self.mod and self.mod.sites.get(a)
        if s:
            self.call("phr_%s_at" % f, "%rt", "%r", I(w), self.site_value(s))
        elif f in MUL_FORMS:
            c = (w >> 6) & 31
            self.call("phr_" + f, "%rt", "%r", I(w), str((self.known >> c) & 1 | ((self.known >> (32 + c)) & 1) << 1))
        else:
            self.call("phr_" + f, "%rt", "%r", I(w))

    def ins(self, s):
        self.lines.append("  " + s)

    def label(self, name):
        self.lines.append("%s:" % name)

    def call(self, name, *args):
        """args: IR values; helper parameters typed from SIG"""
        self.used.add(name)
        ret, params = SIG[name].split(" ", 1)
        types = [t.strip() for t in params.strip("()").split(",")]
        argl = ", ".join("%s %s" % (t, v) for t, v in zip(types, args))
        if ret == "void":
            self.ins("call void @%s(%s)" % (name, argl))
            return None
        v = self.tmp()
        self.ins("%s = call %s @%s(%s)" % (v, ret, name, argl))
        return v

    def sync_out(self, mask=None):
        mask = self.cur if mask is None else mask          # (0: the cycle count still goes back)
        self.call("phr_sync_out", "%rt", "%r", str(mask & (1 << 64) - 1), I(mask >> 64))

    def reload(self):
        self.call("phr_sync_in", "%rt", "%r", I(self.fprs))
        self.cur = 0
        self.fp = False

    # ---- terminators (each ends the current block)
    def jump(self, t, frm):
        if t in self.body:
            if t <= frm:                                   # backward: count it (see ppc2c.Emitter.jump)
                # a service point: when the cycles are used up (hosted) or on abort, sync out and let the
                # host run (pc = t); go on natively only if execution is back at t
                k = self.call("phr_tick", "%r")                 # the loop's blocks charged themselves
                s = "S_%08X_%08X" % (frm, t)
                self.ins("br i1 %s, label %%L_%08X, label %%%s, !prof !PHR_L" % (k, t, s))
                self.label(s)
                self.sync_out()
                self.call("phr_service", "%rt", self.A(t))
                p = self.call("phr_back", "%rt", self.A(t))
                self.ins("br i1 %s, label %%%s_C, label %%%s_R, !prof !PHR_L" % (p, s, s))
                self.label(s + "_R")
                self.call("phr_run", "%rt", "%r")
                self.ins("ret void")
                self.label(s + "_C")
                self.reload()
                self.ins("br label %%L_%08X" % t)
            else:
                self.ins("br label %%L_%08X" % t)
        else:
            self.tail(t)

    def tail(self, t):
        self.sync_out()
        if t in self.translated:
            # a translated function: called directly with LR as it is (normally this function's return address, so
            # it returns where this one would). phr_tail_end then finishes through Run when execution is not back
            # at ret_lr / ret_sp: LR is not that address when this function was entered with a stale LR or resumed
            # mid-function, so that check is required, not an optimization.
            self.callees.add(t)
            self.ins("call void @%s(ptr %%rt)" % F(t))
            self.call("phr_tail_end", "%rt", "%r")
        else:
            self.call("phr_tail", "%rt", "%r", self.A(t))
        self.ins("ret void")

    def resumed(self, a, ret, test="phr_pc_is"):
        """After a call (state synced out): continue here if execution came back to ret (reloading the
        register file), else finish through Run. Leaves the continuation block open."""
        p = self.call(test, "%rt", self.A(ret))
        self.ins("br i1 %s, label %%C_%08X, label %%R_%08X, !prof !PHR_L" % (p, a, a))
        self.label("R_%08X" % a)
        self.call("phr_run", "%rt", "%r")
        self.ins("ret void")
        self.label("C_%08X" % a)
        self.reload()

    def do_call(self, a, t, ret):
        if t in self.translated:
            self.call("phr_set_lr", "%r", self.A(ret))
            self.sync_out(self.cur | LR)
            self.callees.add(t)
            self.ins("call void @%s(ptr %%rt)" % F(t))
        else:
            self.sync_out()
            self.call("phr_call_run", "%rt", self.A(t), self.A(ret))
        self.resumed(a, ret)

    def cond_open(self, a, cond):
        """br on cond to T_a (left open for the caller) / N_a"""
        self.ins("br i1 %s, label %%T_%08X, label %%N_%08X" % (cond, a, a))
        self.label("T_%08X" % a)

    def emit(self, a, w):
        """IR for the instruction at a, starting with dirty set self.cur; returns True when the current block
        is left open (falls through)."""
        op = w >> 26
        nxt = (a + 4) & 0xFFFFFFFF
        bo = (w >> 21) & 31
        dec = CTR if not bo & 4 else 0
        if op == 18:
            t = b_target(w, a)
            if w & 1:
                self.do_call(a, t, nxt)
                return True
            self.jump(t, a)
            return False
        if op == 16:
            t = bc_target(w, a)
            if w & 1:
                if t == nxt and not has_cond(w):           # bcl 20,31,$+4: just sets LR
                    self.call("phr_set_lr", "%r", self.A(nxt))
                    return True
                if has_cond(w):
                    self.cond_open(a, self.call("phr_bc", "%r", I(w)))
                    after = self.cur = self.cur | dec
                    self.do_call(a, t, nxt)                # LR only when taken (Dolphin)
                    self.ins("br label %%N_%08X" % a)
                    self.label("N_%08X" % a)
                    self.cur = after
                else:
                    self.do_call(a, t, nxt)
                return True
            if not has_cond(w):
                self.jump(t, a)
                return False
            self.cond_open(a, self.call("phr_bc", "%r", I(w)))
            self.cur |= dec
            self.jump(t, a)
            self.label("N_%08X" % a)
            return True
        if op == 19:
            x = (w >> 1) & 0x3FF
            if x in (16, 528):                             # bclr / bcctr
                ctr = x == 528
                cond = has_cond(w)
                if cond:
                    self.cond_open(a, self.call("phr_bcctr_cond" if ctr else "phr_bc", "%r", I(w)))
                    if not ctr:
                        self.cur |= dec
                after = self.cur
                self.sync_out()
                if w & 1:                                  # blrl / bcctrl: indirect call
                    # a translated function at the target is called directly (the helper sets LR and pc),
                    # anything else goes through Run
                    f = self.call("phr_fn_ctr" if ctr else "phr_fn_lr", "%rt", self.A(nxt))
                    z = self.tmp()
                    self.ins("%s = icmp eq ptr %s, null" % (z, f))
                    self.ins("br i1 %s, label %%I_%08X, label %%D_%08X, !prof !PHR_U" % (z, a, a))
                    self.label("D_%08X" % a)
                    self.ins("call void %s(ptr %%rt)" % f)
                    self.ins("br label %%J_%08X" % a)
                    self.label("I_%08X" % a)
                    self.call("phr_call_ctr" if ctr else "phr_call_lr", "%rt", self.A(nxt))
                    self.ins("br label %%J_%08X" % a)
                    self.label("J_%08X" % a)
                    self.resumed(a, nxt)
                    if cond:
                        self.ins("br label %%N_%08X" % a)
                        self.label("N_%08X" % a)
                        self.cur = after
                    return True
                if ctr:                                    # bctr: a translated function directly (see tail)
                    f = self.call("phr_fn_jump_ctr", "%rt")
                    z = self.tmp()
                    self.ins("%s = icmp eq ptr %s, null" % (z, f))
                    self.ins("br i1 %s, label %%I_%08X, label %%D_%08X, !prof !PHR_U" % (z, a, a))
                    self.label("D_%08X" % a)
                    self.ins("call void %s(ptr %%rt)" % f)
                    self.call("phr_tail_end", "%rt", "%r")
                    self.ins("ret void")
                    self.label("I_%08X" % a)
                    self.call("phr_tail_ctr", "%rt", "%r")
                else:
                    self.call("phr_blr", "%rt", "%r")
                self.ins("ret void")
                if cond:
                    self.label("N_%08X" % a)
                    self.cur = after
                    return True
                return False
            if x == 50:                                    # rfi
                self.fallbacks += 1
                self.sync_out()
                self.call("phr_exec", "%rt", self.A(a), I(w))
                self.call("phr_run", "%rt", "%r")
                self.ins("ret void")
                return False
        if op == 17:                                       # sc
            self.fallbacks += 1
            self.sync_out()
            self.call("phr_exec", "%rt", self.A(a), I(w))
            self.resumed(a, nxt, "phr_back")
            return True
        f = form(w)
        if f is None:
            self.fallbacks += 1
            self.sync_out()
            self.call("phr_exec", "%rt", self.A(a), I(w))
            self.resumed(a, nxt, "phr_back")               # an exception may have been taken (runtime ran it)
        elif f in FP_FORMS:
            if not self.fp:
                # MSR.FP clear (the OS switches FP context lazily): the interpreter raises FPU unavailable, runs the
                # instruction, and translated code goes on at the next entry or resume point
                ok = self.call("phr_fp_ok", "%r")
                self.ins("br i1 %s, label %%F_%08X, label %%U_%08X, !prof !PHR_L" % (ok, a, a))
                self.label("U_%08X" % a)
                self.sync_out()
                word = I(w)
                s = self.mod and self.mod.sites.get(a)
                if s:                                      # the instruction as the loader linked it (LO: FP forms)
                    lo = self.tmp()
                    v = self.site_value(s)
                    self.ins("%s = and i32 %s, 65535" % (lo, v))
                    word = self.tmp()
                    self.ins("%s = or i32 %s, %s" % (word, lo, I(w & 0xFFFF0000)))
                self.call("phr_exec", "%rt", self.A(a), word)
                self.call("phr_run", "%rt", "%r")
                self.ins("ret void")
                self.label("F_%08X" % a)
                self.fp = True
            self.native(a, w, f)
            self.cur |= writes(w, f)
        elif f != NOP:
            self.native(a, w, f)
            self.cur |= writes(w, f)
            if f == "spr":                                 # (mtmsr)
                self.fp = False
        return True

    def successors(self):
        succ = {}
        for a, w in self.body.items():
            targets, falls = flow(w, a)
            s = [t for t in targets if t in self.body]
            nxt = (a + 4) & 0xFFFFFFFF
            if falls and nxt in self.body:
                s.append(nxt)
            succ[a] = s
        return succ

    def dataflow(self, succ):
        """Dirty set at the start of every instruction (union over predecessors; entry: clean)."""
        din = {a: 0 for a in self.body}
        work = list(self.body)
        while work:
            a = work.pop()
            out = effect(self.body[a], a, din[a])
            for t in succ[a]:
                if din[t] | out != din[t]:
                    din[t] |= out
                    work.append(t)
        return din

    def singles(self, succ):
        """single()'s set at the start of every instruction: known on every path from the entry, where nothing is. Calls
        and interpreted instructions lose it all. (A resumed function has run up to there: the same holds.)"""
        top = (1 << 64) - 1
        kin = {a: top for a in self.body}
        kin[self.entry] = 0
        work = list(self.body)
        while work:
            a = work.pop()
            w = self.body[a]
            op = w >> 26
            if op in (16, 18) or op == 19 and (w >> 1) & 0x3FF in (16, 528):
                out = 0 if w & 1 else kin[a]
            else:
                f = None if op == 17 else form(w)
                out = 0 if f is None else single(w, f, kin[a])
            for t in succ[a]:
                if kin[t] & out != kin[t]:
                    kin[t] &= out
                    work.append(t)
        return kin

    def resume_points(self, addrs, dol):
        """Where a thread switched out mid-function comes back: return addresses (it called the scheduler),
        loop heads (an interrupt at the back-edge service point) and the instruction after one handed to the
        interpreter (generic exec, sc: an exception or interrupt taken there). Not after the FP slow path
        (FPU unavailable returns without a switch) nor at the entry (Lookup)."""
        pts = set()
        for a in addrs:
            w = self.body[a]
            nxt = (a + 4) & 0xFFFFFFFF
            if dol.in_text(a - 4) and is_call(dol.word(a - 4)):
                pts.add(a)
            targets, _ = flow(w, a)
            pts.update(t for t in targets if t <= a and t in self.body)
            op = w >> 26
            branch = op in (16, 18) or op == 19 and ((w >> 1) & 0x3FF) in (16, 50, 528)
            if op == 17 or form(w) is None and not branch:
                if nxt in self.body:
                    pts.add(nxt)
        pts.discard(self.entry)
        return sorted(pts)

    def block_lengths(self, addrs):
        """Hosted timing: each basic block charges its instruction count when it starts (as Dolphin's JIT
        charges per block), so straight code, code after calls and forward paths all count. Block starts:
        the entry, branch targets, resume points and the instruction after a branch, call or sc."""
        lead = {self.entry, *self.resumes}
        for a in addrs:
            w = self.body[a]
            targets, _ = flow(w, a)
            lead.update(t for t in targets if t in self.body)
            op = w >> 26
            if op in (16, 17, 18) or op == 19 and ((w >> 1) & 0x3FF) in (16, 50, 528):
                lead.add((a + 4) & 0xFFFFFFFF)
        lengths = {}
        for a in addrs:
            if a not in lead:
                continue
            n, b = 1, (a + 4) & 0xFFFFFFFF
            while b in self.body and b not in lead:
                n, b = n + 1, (b + 4) & 0xFFFFFFFF
            lengths[a] = n
        return lengths

    def function(self, dol):
        addrs = sorted(self.body)
        succ = self.successors()
        din = self.dataflow(succ)
        for a in addrs:
            f = form(self.body[a])
            self.fprs |= fprs(self.body[a], f) if f else 0
        known = self.singles(succ) if self.fprs else None
        self.lines.append("define void @%s(ptr %%rt) {" % F(self.entry))
        self.label("entry")
        self.ins("%r = alloca [94 x i64], align 16")
        if self.mod:
            # what to add to link addresses (Rt::mod): the module's, its .bss's
            self.used.add("phr_mod")
            self.ins("%%md = call i32 @phr_mod(ptr %%rt, i32 %d)" % (2 * self.mod.index))
            if any(self.mod.sites.get(a, ("",))[0] == "%mb" for a in addrs):
                self.ins("%%mb = call i32 @phr_mod(ptr %%rt, i32 %d)" % (2 * self.mod.index + 1))
        self.resumes = self.resume_points(addrs, dol)
        # entry: a service point (the cycles are charged by the blocks: block_lengths); the slow path also when the
        # function is not to run natively, or when Run enters it mid-function (a thread switched back in: Rt::SetResume)
        ok = self.call("phr_enter", "%rt", "%r", self.A(self.entry))
        self.ins("br i1 %s, label %%start, label %%slow, !prof !PHR_L" % ok)
        self.label("slow")
        k = self.call("phr_enter_slow", "%rt", "%r", self.A(self.entry))
        self.ins("switch i32 %s, label %%bail [i32 1, label %%start%s]" % (k, " i32 2, label %resume" if self.resumes else ""))
        if self.resumes:
            self.label("resume")
            rs = self.call("phr_resume_at", "%rt")
            self.reload()
            if self.mod:
                self.ins("%%rl = sub i32 %s, %%md" % rs)
            self.ins("switch i32 %s, label %%bail [%s]"
                     % ("%rl" if self.mod else rs, " ".join("i32 %s, label %%L_%08X" % (I(a), a) for a in self.resumes)))
        self.label("bail")
        self.call("phr_run", "%rt", "%r")
        self.ins("ret void")
        self.label("start")
        self.reload()
        self.ins("br label %%L_%08X" % self.entry)
        charge = self.block_lengths(addrs)
        for a in addrs:
            w = self.body[a]
            self.cur = din[a]
            self.known = known[a] if known else 0
            if a in charge:                                # a block starts
                self.fp = False
            self.label("L_%08X" % a)
            if a != self.entry and dol.in_text(a - 4) and is_call(dol.word(a - 4)):
                # a return address: the call may have ended here (see ppc2c.Emitter.function)
                rp = self.call("phr_retpoint", "%rt", "%r", self.A(a))
                self.ins("br i1 %s, label %%X_%08X, label %%B_%08X, !prof !PHR_U" % (rp, a, a))
                self.label("X_%08X" % a)
                self.sync_out()
                self.ins("ret void")
                self.label("B_%08X" % a)
            if a in charge:
                self.call("phr_charge", "%r", I(charge[a]))
            self.lines.append("  ; %08X %08X" % (a, w))
            if self.emit(a, w):
                self.cur = effect(w, a, din[a])            # superset of every path through the instruction
                nxt = (a + 4) & 0xFFFFFFFF
                if nxt in self.body:
                    self.ins("br label %%L_%08X" % nxt)
                else:
                    self.tail(nxt)
        self.lines.append("}")
        return "\n".join(self.lines) + "\n"


def ranges(body):
    """The body's addresses as contiguous ranges [lo, hi)"""
    out = []
    for a in sorted(body):
        if out and out[-1][1] == a:
            out[-1][1] = a + 4
        else:
            out.append([a, a + 4])
    return [(lo, hi) for lo, hi in out]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dol", required=True)
    ap.add_argument("--funcs", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--only")
    ap.add_argument("--per-file", type=int, default=12000)
    ap.add_argument("--rso", nargs=3, metavar=("FILES", "GAME", "RSOLINK"))
    a = ap.parse_args()
    dol = ppcscan.Dol(a.dol)
    starts = {x for x in read_addrs(a.funcs) if dol.in_text(x)}
    if a.rso:
        dol, rso_starts = load_rsos(dol, *a.rso)
        starts |= rso_starts
    todo = sorted(starts & read_addrs(a.only)) if a.only else sorted(starts)
    translated = set(todo)
    os.makedirs(a.out, exist_ok=True)
    parts = []
    cur = {"text": [], "defined": set(), "callees": set(), "used": set(), "n": 0, "resumes": [], "bodies": []}
    stats = {"functions": 0, "instructions": 0, "fallback": 0}
    in_rso = False
    for e in todo:
        mod = dol.module(e) if a.rso and e >= dol.data_base else None
        if mod and not in_rso:                             # the modules' functions in parts of their own
            in_rso = True
            if cur["text"]:
                parts.append(cur)
                cur = {"text": [], "defined": set(), "callees": set(), "used": set(), "n": 0, "resumes": [], "bodies": []}
        body = discover(dol, e, starts)
        em = Emitter(e, body, translated, mod)
        cur["text"].append(em.function(dol))
        cur["defined"].add(e)
        cur["callees"] |= em.callees
        cur["used"] |= em.used
        cur["resumes"] += [(e, r) for r in em.resumes]
        cur["bodies"] += [(e, lo, hi) for lo, hi in ranges(body)]
        cur["n"] += len(body)
        stats["functions"] += 1
        stats["instructions"] += len(body)
        stats["fallback"] += em.fallbacks
        if cur["n"] >= a.per_file:
            parts.append(cur)
            cur = {"text": [], "defined": set(), "callees": set(), "used": set(), "n": 0, "resumes": [], "bodies": []}
    if cur["text"]:
        parts.append(cur)
    for i, p in enumerate(parts):
        with open(os.path.join(a.out, "part_%03d.ll" % i), "w", newline="\n") as f:
            f.write("; Generated by tools/recomp/ppc2ll.py from game code: never commit or publish.\n")
            for h in sorted(p["used"]):
                ret, args = SIG[h].split(" ", 1)
                f.write("declare %s @%s%s\n" % (ret, h, args))
            for t in sorted(p["callees"] - p["defined"]):
                f.write("declare void @%s(ptr)\n" % F(t))
            # branch weights: !PHR_L the first successor is the usual one, !PHR_U the second (rare paths: the
            # runtime, Run, slow entries), so the code generator moves the rare paths out of the hot code
            kw = len(p["resumes"]) + len(p["bodies"])
            f.write("\n" + "\n".join(p["text"]).replace("!PHR_L", "!%d" % kw).replace("!PHR_U", "!%d" % (kw + 1)))
            # resume points (function, return address) for the JIT's table (runner/ir_jit.cpp)
            if p["resumes"]:
                f.write("\n!phr.resume = !{%s}\n" % ", ".join("!%d" % k for k in range(len(p["resumes"]))))
                for k, (e, r) in enumerate(p["resumes"]):
                    f.write("!%d = !{i32 %s, i32 %s}\n" % (k, I(e), I(r)))
            # each function's body as address ranges [lo, hi) (function, lo, hi): which functions hold a
            # word the host sees patched (Dolphin core). A body can reach past the next function's start.
            if p["bodies"]:
                k0 = len(p["resumes"])
                f.write("\n!phr.body = !{%s}\n" % ", ".join("!%d" % (k0 + k) for k in range(len(p["bodies"]))))
                for k, (e, lo, hi) in enumerate(p["bodies"]):
                    f.write("!%d = !{i32 %s, i32 %s, i32 %s}\n" % (k0 + k, I(e), I(lo), I(hi)))
            f.write("\n!%d = !{!\"branch_weights\", i32 2000, i32 1}\n" % kw)
            f.write("!%d = !{!\"branch_weights\", i32 1, i32 2000}\n" % (kw + 1))
    i = len(parts)
    while os.path.exists(os.path.join(a.out, "part_%03d.ll" % i)):
        os.remove(os.path.join(a.out, "part_%03d.ll" % i))
        i += 1
    n = stats["instructions"] or 1
    print("%d functions, %d instructions (%.1f%% to the interpreter), %d modules"
          % (stats["functions"], stats["instructions"], 100.0 * stats["fallback"] / n, len(parts)))


if __name__ == "__main__":
    main()
