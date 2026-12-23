// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: reference Gekko interpreter (see interp.h). Instruction semantics follow Dolphin's
// Interpreter_*.cpp at 53f53e0f; anything that would raise an exception stops with an error instead.
#include "interp.h"
#include "ppc_ops.h"

#include <bit>
#include <cstdio>

namespace ppc
{
namespace
{
inline u32 RD(u32 i) { return (i >> 21) & 31; }
inline u32 RA(u32 i) { return (i >> 16) & 31; }
inline u32 RB(u32 i) { return (i >> 11) & 31; }
inline u32 RC5(u32 i) { return (i >> 6) & 31; }
inline s32 SIMM(u32 i) { return s32(s16(i & 0xFFFF)); }
inline u32 UIMM(u32 i) { return i & 0xFFFF; }
inline bool Rc(u32 i) { return i & 1; }
inline u32 X10(u32 i) { return (i >> 1) & 0x3FF; }
inline u32 CRFD(u32 i) { return (i >> 23) & 7; }
inline u32 CRFS(u32 i) { return (i >> 18) & 7; }
inline u32 Mask(u32 mb, u32 me)
{
  const u32 a = 0xFFFFFFFFu >> mb;
  const u32 b = me == 31 ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> (me + 1));
  return mb <= me ? (a & b) : (a | b);
}
inline u32 Rotl(u32 v, u32 n) { return std::rotl(v, int(n & 31)); }
inline u32 SprNum(u32 i) { return ((i >> 16) & 0x1F) | ((i >> 6) & 0x3E0); }
inline s32 SIMM12(u32 i) { return s32(i << 20) >> 20; }

constexpr u32 MSR_FP = 1u << 13;
}  // namespace

bool Interp::Fail(const std::string& why)
{
  char b[64];
  std::snprintf(b, sizeof(b), " (pc %08X inst %08X)", c.pc - 4, inst);
  error = why + b;
  return false;
}

bool Interp::Ld(u32 a, u32 size, u64* v)
{
  if (!m.Read(a, size, v))
  {
    char b[48];
    std::snprintf(b, sizeof(b), "read %u bytes at %08X", size, a);
    return Fail(b);
  }
  return true;
}

bool Interp::St(u32 a, u32 size, u64 v)
{
  if (!m.Write(a, size, v))
  {
    char b[48];
    std::snprintf(b, sizeof(b), "write %u bytes at %08X", size, a);
    return Fail(b);
  }
  return true;
}

void Interp::CR0(u32 v)
{
  const s32 s = s32(v);
  c.SetCRField(0, (s < 0 ? 8 : s > 0 ? 4 : 2) | c.SO());
}

void Interp::FPSCRUpdated()
{
  c.fp.fpscr &= FPSCR_MASK;
  c.fp.UpdateFPExceptionSummary();
  SetHostFPMode(c.fp.fpscr);
}

static bool UsesFPU(u32 op, u32 x10)
{
  if ((op >= 48 && op <= 57) || op == 59 || op == 60 || op == 61 || op == 63 || op == 4)
    return true;
  if (op == 31)
    switch (x10)
    {
    case 535: case 567: case 599: case 631: case 663: case 695: case 727: case 759: case 983:
      return true;
    }
  return false;
}

bool Interp::Step()
{
  const u32 pc = c.pc;
  u32 w;
  if (!m.Fetch(pc, &w))
  {
    char b[48];
    std::snprintf(b, sizeof(b), "no code at %08X", pc);
    error = b;
    return false;
  }
  return Exec(pc, w);
}

bool Interp::Exec(u32 pc, u32 word)
{
  inst = word;
  c.pc = pc + 4;
  executed++;
  const u32 op = inst >> 26;
  if (UsesFPU(op, X10(inst)) && !(c.msr & MSR_FP))
    return Fail("FPU unavailable exception");
  c.fp.msr = c.msr;
  bool ok = true;
  const u32 i = inst;
  u64 v;
  auto ea_d = [&] { return (RA(i) ? c.gpr[RA(i)] : 0) + u32(SIMM(i)); };
  auto ea_du = [&] { return c.gpr[RA(i)] + u32(SIMM(i)); };
  switch (op)
  {
  case 3:  // twi
  {
    const s32 a = s32(c.gpr[RA(i)]), b = SIMM(i);
    const u32 to = RD(i);
    if (((a < b) && (to & 16)) || ((a > b) && (to & 8)) || ((a == b) && (to & 4)) ||
        ((u32(a) < u32(b)) && (to & 2)) || ((u32(a) > u32(b)) && (to & 1)))
      return Fail("trap");
    break;
  }
  case 4:
    ok = Op4();
    break;
  case 7:
    c.gpr[RD(i)] = u32(s32(c.gpr[RA(i)]) * SIMM(i));
    break;
  case 8:  // subfic
  {
    const u32 a = c.gpr[RA(i)];
    const u64 r = u64(u32(~a)) + u64(u32(SIMM(i))) + 1;
    c.gpr[RD(i)] = u32(r);
    c.xer_ca = u8(r >> 32);
    break;
  }
  case 10:  // cmpli
  {
    const u32 a = c.gpr[RA(i)], b = UIMM(i);
    c.SetCRField(CRFD(i), (a < b ? 8 : a > b ? 4 : 2) | c.SO());
    break;
  }
  case 11:  // cmpi
  {
    const s32 a = s32(c.gpr[RA(i)]), b = SIMM(i);
    c.SetCRField(CRFD(i), (a < b ? 8 : a > b ? 4 : 2) | c.SO());
    break;
  }
  case 12:
  case 13:  // addic, addic.
  {
    const u32 a = c.gpr[RA(i)];
    const u64 r = u64(a) + u64(u32(SIMM(i)));
    c.gpr[RD(i)] = u32(r);
    c.xer_ca = u8(r >> 32);
    if (op == 13)
      CR0(c.gpr[RD(i)]);
    break;
  }
  case 14:
    c.gpr[RD(i)] = (RA(i) ? c.gpr[RA(i)] : 0) + u32(SIMM(i));
    break;
  case 15:
    c.gpr[RD(i)] = (RA(i) ? c.gpr[RA(i)] : 0) + (UIMM(i) << 16);
    break;
  case 16:
  case 18:
    ok = Branch();
    break;
  case 17:
    return Fail("sc");
  case 19:
    ok = Op19();
    break;
  case 20:  // rlwimi
  {
    const u32 mk = Mask(RC5(i), (i >> 1) & 31);
    c.gpr[RA(i)] = (c.gpr[RA(i)] & ~mk) | (Rotl(c.gpr[RD(i)], RB(i)) & mk);
    if (Rc(i))
      CR0(c.gpr[RA(i)]);
    break;
  }
  case 21:  // rlwinm
    c.gpr[RA(i)] = Rotl(c.gpr[RD(i)], RB(i)) & Mask(RC5(i), (i >> 1) & 31);
    if (Rc(i))
      CR0(c.gpr[RA(i)]);
    break;
  case 23:  // rlwnm
    c.gpr[RA(i)] = Rotl(c.gpr[RD(i)], c.gpr[RB(i)] & 31) & Mask(RC5(i), (i >> 1) & 31);
    if (Rc(i))
      CR0(c.gpr[RA(i)]);
    break;
  case 24:
    c.gpr[RA(i)] = c.gpr[RD(i)] | UIMM(i);
    break;
  case 25:
    c.gpr[RA(i)] = c.gpr[RD(i)] | (UIMM(i) << 16);
    break;
  case 26:
    c.gpr[RA(i)] = c.gpr[RD(i)] ^ UIMM(i);
    break;
  case 27:
    c.gpr[RA(i)] = c.gpr[RD(i)] ^ (UIMM(i) << 16);
    break;
  case 28:
    c.gpr[RA(i)] = c.gpr[RD(i)] & UIMM(i);
    CR0(c.gpr[RA(i)]);
    break;
  case 29:
    c.gpr[RA(i)] = c.gpr[RD(i)] & (UIMM(i) << 16);
    CR0(c.gpr[RA(i)]);
    break;
  case 31:
    ok = Op31();
    break;
  // integer loads / stores (d-form); update forms write rA after a successful access
  case 32: case 33: case 34: case 35: case 40: case 41: case 42: case 43:
  {
    const bool upd = op & 1;
    const u32 ea = upd ? ea_du() : ea_d();
    const u32 size = (op <= 33) ? 4 : (op <= 35) ? 1 : 2;
    if (!Ld(ea, size, &v))
      return false;
    u32 r = u32(v);
    if (op == 42 || op == 43)
      r = u32(s32(s16(r)));
    c.gpr[RD(i)] = r;
    if (upd)
      c.gpr[RA(i)] = ea;
    break;
  }
  case 36: case 37: case 38: case 39: case 44: case 45:
  {
    const bool upd = op & 1;
    const u32 ea = upd ? ea_du() : ea_d();
    const u32 size = (op <= 37) ? 4 : (op <= 39) ? 1 : 2;
    const u64 mask = size == 4 ? 0xFFFFFFFFull : size == 2 ? 0xFFFF : 0xFF;
    if (!St(ea, size, c.gpr[RD(i)] & mask))
      return false;
    if (upd)
      c.gpr[RA(i)] = ea;
    break;
  }
  case 46:  // lmw
  {
    u32 a = ea_d();
    if (a & 3)
      return Fail("lmw alignment");
    for (u32 r = RD(i); r <= 31; r++, a += 4)
    {
      if (!Ld(a, 4, &v))
        return false;
      c.gpr[r] = u32(v);
    }
    break;
  }
  case 47:  // stmw
  {
    u32 a = ea_d();
    if (a & 3)
      return Fail("stmw alignment");
    for (u32 r = RD(i); r <= 31; r++, a += 4)
      if (!St(a, 4, c.gpr[r]))
        return false;
    break;
  }
  case 48: case 49: case 50: case 51:  // lfs lfsu lfd lfdu
  {
    const bool upd = op & 1;
    const u32 ea = upd ? ea_du() : ea_d();
    if (ea & 3)
      return Fail("fp load alignment");
    if (op <= 49)
    {
      if (!Ld(ea, 4, &v))
        return false;
      const u64 d = ConvertToDouble(u32(v));
      c.ps0[RD(i)] = c.ps1[RD(i)] = d;
    }
    else
    {
      if (!Ld(ea, 8, &v))
        return false;
      c.ps0[RD(i)] = v;
    }
    if (upd)
      c.gpr[RA(i)] = ea;
    break;
  }
  case 52: case 53: case 54: case 55:  // stfs stfsu stfd stfdu
  {
    const bool upd = op & 1;
    const u32 ea = upd ? ea_du() : ea_d();
    if (ea & 3)
      return Fail("fp store alignment");
    if (op <= 53)
    {
      if (!St(ea, 4, ConvertToSingle(c.ps0[RD(i)])))
        return false;
    }
    else if (!St(ea, 8, c.ps0[RD(i)]))
      return false;
    if (upd)
      c.gpr[RA(i)] = ea;
    break;
  }
  case 56: case 57: case 60: case 61:  // psq_l psq_lu psq_st psq_stu
  {
    if (!(c.hid2 & HID2_PSE))
      return Fail("paired single disabled");
    if (!(c.hid2 & HID2_LSQE))
      return Fail("quantized load/store disabled");
    const bool upd = op & 1;
    const u32 ea = (upd || RA(i)) ? c.gpr[RA(i)] + u32(SIMM12(i)) : u32(SIMM12(i));
    if (!Psq(op <= 57, ea, RD(i), (i >> 15) & 1, (i >> 12) & 7))
      return false;
    if (upd)
      c.gpr[RA(i)] = ea;
    break;
  }
  case 59:
    ok = Op59();
    break;
  case 63:
    ok = Op63();
    break;
  default:
    return Fail("unknown opcode");
  }
  if (ok && c.fp.program_exception)
    return Fail("FP program exception");
  return ok;
}

bool Interp::Branch()
{
  const u32 i = inst;
  const u32 cur = c.pc - 4;
  if ((i >> 26) == 18)
  {
    s32 li = s32(i << 6) >> 6;
    li &= ~3;
    const u32 target = (i & 2) ? u32(li) : cur + u32(li);
    if (i & 1)
      c.lr = cur + 4;
    c.pc = target;
    return true;
  }
  // bc
  const u32 bo = RD(i), bi = RA(i);
  if (!(bo & 4))
    c.ctr--;
  const bool ctr_ok = (bo & 4) || ((c.ctr != 0) ^ ((bo >> 1) & 1));
  const bool cond_ok = (bo & 16) || (u32(CrBit(c.crf[bi / 4], bi % 4)) == ((bo >> 3) & 1));
  if (ctr_ok && cond_ok)  // Dolphin writes LR only when the branch is taken (hardware always does)
  {
    if (i & 1)
      c.lr = cur + 4;
    const s32 bd = s32(s16(i & 0xFFFC));
    c.pc = (i & 2) ? u32(bd) : cur + u32(bd);
  }
  return true;
}

bool Interp::Op19()
{
  const u32 i = inst;
  const u32 cur = c.pc - 4;
  const u32 x = X10(i);
  auto crbit = [&](u32 n) { return u32(CrBit(c.crf[n / 4], n % 4)); };
  auto setbit = [&](u32 n, u32 b) { c.SetCR((c.CR() & ~(1u << (31 - n))) | ((b & 1) << (31 - n))); };
  const u32 a = crbit(RA(i)), b = crbit(RB(i));
  switch (x)
  {
  case 0:  // mcrf
    c.SetCRField(CRFD(i), c.GetCRField(CRFS(i)));
    return true;
  case 16:  // bclr
  {
    const u32 bo = RD(i), bi = RA(i);
    if (!(bo & 4))
      c.ctr--;
    const bool ctr_ok = (bo & 4) || ((c.ctr != 0) ^ ((bo >> 1) & 1));
    const bool cond_ok = (bo & 16) || (crbit(bi) == ((bo >> 3) & 1));
    if (ctr_ok && cond_ok)  // LR only when taken, like Dolphin
    {
      c.pc = c.lr & ~3u;
      if (i & 1)
        c.lr = cur + 4;
    }
    return true;
  }
  case 528:  // bcctr
  {
    const u32 bo = RD(i), bi = RA(i);
    const bool cond_ok = (bo & 16) || (crbit(bi) == ((bo >> 3) & 1));
    if (cond_ok)  // LR only when taken, like Dolphin
    {
      c.pc = c.ctr & ~3u;
      if (i & 1)
        c.lr = cur + 4;
    }
    return true;
  }
  case 33: setbit(RD(i), ~(a | b)); return true;   // crnor
  case 129: setbit(RD(i), a & ~b); return true;    // crandc
  case 193: setbit(RD(i), a ^ b); return true;     // crxor
  case 225: setbit(RD(i), ~(a & b)); return true;  // crnand
  case 257: setbit(RD(i), a & b); return true;     // crand
  case 289: setbit(RD(i), ~(a ^ b)); return true;  // creqv
  case 417: setbit(RD(i), a | ~b); return true;    // crorc
  case 449: setbit(RD(i), a | b); return true;     // cror
  case 150: return true;                           // isync
  case 50:  // rfi: SRR0 / SRR1 must have been written inside the call
  {
    auto s0 = c.other_spr.find(26), s1 = c.other_spr.find(27);
    if (s0 == c.other_spr.end() || s1 == c.other_spr.end())
      return Fail("rfi without SRR0/SRR1");
    constexpr u32 mask = 0x87C0FFFF;
    c.msr = ((c.msr & ~mask) | (s1->second & mask)) & 0xFFFBFFFF;
    c.fp.msr = c.msr;
    c.pc = s0->second;
    return true;
  }
  }
  return Fail("unknown op19");
}

bool Interp::Op31()
{
  const u32 i = inst;
  const u32 x = X10(i);
  const u32 rd = RD(i), ra = RA(i), rb = RB(i);
  u32& D = c.gpr[rd];
  const u32 A = c.gpr[ra], B = c.gpr[rb];
  u64 v;
  auto ea_x = [&] { return (ra ? A : 0) + B; };
  auto rc_a = [&] {
    if (Rc(i))
      CR0(c.gpr[ra]);
  };
  // arithmetic with OE
  const u32 x9 = x & 0x1FF;
  const bool oe = (x >> 9) & 1;
  auto addx = [&](u32 p, u32 q, u32 carry_in, bool set_ca) {
    const u64 r = u64(p) + u64(q) + carry_in;
    const u32 res = u32(r);
    if (set_ca)
      c.xer_ca = u8(r >> 32);
    if (oe)
      c.SetOV((((p ^ res) & (q ^ res)) >> 31) != 0);
    D = res;
    if (Rc(i))
      CR0(D);
  };
  switch (x9)
  {
  case 266: addx(A, B, 0, false); return true;              // add
  case 10: addx(A, B, 0, true); return true;                // addc
  case 138: addx(A, B, c.xer_ca, true); return true;        // adde
  case 234: addx(A, 0xFFFFFFFFu, c.xer_ca, true); return true;  // addme
  case 202: addx(A, 0, c.xer_ca, true); return true;        // addze
  case 40: addx(~A, B, 1, false); return true;              // subf
  case 8: addx(~A, B, 1, true); return true;                // subfc
  case 136: addx(~A, B, c.xer_ca, true); return true;       // subfe
  case 232: addx(~A, 0xFFFFFFFFu, c.xer_ca, true); return true;  // subfme
  case 200: addx(~A, 0, c.xer_ca, true); return true;       // subfze
  case 104:  // neg
    D = 0 - A;
    if (oe)
      c.SetOV(A == 0x80000000u);
    if (Rc(i))
      CR0(D);
    return true;
  case 235:  // mullw
  {
    const s64 r = s64(s32(A)) * s64(s32(B));
    D = u32(r);
    if (oe)
      c.SetOV(r < -0x80000000LL || r > 0x7FFFFFFFLL);
    if (Rc(i))
      CR0(D);
    return true;
  }
  case 491:  // divw
  {
    const s32 a = s32(A), b = s32(B);
    const bool ovf = b == 0 || (A == 0x80000000u && b == -1);
    D = ovf ? (a < 0 ? 0xFFFFFFFFu : 0) : u32(a / b);
    if (oe)
      c.SetOV(ovf);
    if (Rc(i))
      CR0(D);
    return true;
  }
  case 459:  // divwu
  {
    const bool ovf = B == 0;
    D = ovf ? 0 : A / B;
    if (oe)
      c.SetOV(ovf);
    if (Rc(i))
      CR0(D);
    return true;
  }
  }
  switch (x)
  {
  case 0:  // cmp
    c.SetCRField(CRFD(i), (s32(A) < s32(B) ? 8 : s32(A) > s32(B) ? 4 : 2) | c.SO());
    return true;
  case 32:  // cmpl
    c.SetCRField(CRFD(i), (A < B ? 8 : A > B ? 4 : 2) | c.SO());
    return true;
  case 4:  // tw
  {
    const s32 a = s32(A), b = s32(B);
    const u32 to = rd;
    if (((a < b) && (to & 16)) || ((a > b) && (to & 8)) || ((a == b) && (to & 4)) ||
        ((u32(a) < u32(b)) && (to & 2)) || ((u32(a) > u32(b)) && (to & 1)))
      return Fail("trap");
    return true;
  }
  case 11:  // mulhwu
    D = u32((u64(A) * u64(B)) >> 32);
    if (Rc(i))
      CR0(D);
    return true;
  case 75:  // mulhw
    D = u32(u64(s64(s32(A)) * s64(s32(B))) >> 32);
    if (Rc(i))
      CR0(D);
    return true;
  case 19:  // mfcr
    D = c.CR();
    return true;
  case 144:  // mtcrf
  {
    const u32 crm = (i >> 12) & 0xFF;
    u32 mask = 0;
    for (u32 k = 0; k < 8; k++)
      if (crm & (1u << k))
        mask |= 0xFu << (k * 4);
    c.SetCR((c.CR() & ~mask) | (c.gpr[rd] & mask));
    return true;
  }
  case 512:  // mcrxr
    c.SetCRField(CRFD(i), c.GetXER() >> 28);
    c.xer_ca = 0;
    c.xer_so_ov = 0;
    return true;
  case 83:  // mfmsr
    D = c.msr;
    return true;
  case 146:  // mtmsr
    c.msr = c.gpr[rd];
    c.fp.msr = c.msr;
    c.fp.CheckFPExceptions();
    return true;
  case 339:  // mfspr
  {
    const u32 spr = SprNum(i);
    switch (spr)
    {
    case 1: D = c.GetXER(); return true;
    case 8: D = c.lr; return true;
    case 9: D = c.ctr; return true;
    case 920: D = c.hid2; return true;
    }
    if (spr >= 912 && spr <= 919)
    {
      D = c.gqr[spr - 912];
      return true;
    }
    if (spr_log)
    {
      u32 sv;
      if (!m.Spr(false, spr, &sv))
        return Fail("mfspr " + std::to_string(spr));
      D = sv;
      return true;
    }
    if (spr == 22 || spr == 268 || spr == 269)
      return Fail("timebase/decrementer read");
    if (auto it = c.other_spr.find(spr); it != c.other_spr.end())
    {
      D = it->second;
      return true;
    }
    return Fail("mfspr " + std::to_string(spr) + " (not in vector state)");
  }
  case 467:  // mtspr
  {
    const u32 spr = SprNum(i);
    u32 val = c.gpr[rd];
    const bool in_state = spr == 1 || spr == 8 || spr == 9 || (spr >= 912 && spr <= 920);
    if (spr_log && !in_state && !m.Spr(true, spr, &val))
      return Fail("mtspr " + std::to_string(spr));
    if (!spr_log && !in_state)
      unchecked_spr_write = true;  // format 1: the value is not in the vector, so it cannot be compared
    switch (spr)
    {
    case 1: c.SetXER(val); return true;
    case 8: c.lr = val; return true;
    case 9: c.ctr = val; return true;
    case 920:  // only the upper half is writable, except DMAQL (Dolphin)
      c.hid2 = (val & 0xF0FF0000u) | (c.hid2 & 0x0F000000u);
      return true;
    case 923:  // DMAL
    {
      c.other_spr[923] = val;
      if (val & 2)
      {
        auto it = c.other_spr.find(922);
        if (it == c.other_spr.end())
          return Fail("locked-cache DMA without DMAU");
        const u32 dmau = it->second;
        const u32 cache = val & ~31u;
        const u32 mem = dmau & ~31u;
        u32 len = ((dmau & 0x1F) << 2) | ((val >> 2) & 3);
        if (len == 0)
          len = 128;
        if (!m.LcDma(!(val & 0x10), mem, cache, len * 32))
          return Fail("locked-cache DMA");
        c.other_spr[923] = val & ~2u;
      }
      return true;
    }
    }
    if (spr >= 912 && spr <= 919)
    {
      c.gqr[spr - 912] = val;
      return true;
    }
    c.other_spr[spr] = val;
    return true;
  }
  case 371:  // mftb
  {
    u32 sv;
    if (!spr_log || !m.Spr(false, SprNum(i), &sv))
      return Fail("mftb");
    D = sv;
    return true;
  }
  case 20:  // lwarx
  {
    const u32 ea = ea_x();
    if (ea & 3)
      return Fail("lwarx alignment");
    if (!Ld(ea, 4, &v))
      return false;
    D = u32(v);
    c.reserve = true;
    c.reserve_addr = ea;
    return true;
  }
  case 150:  // stwcx.
  {
    const u32 ea = ea_x();
    if (ea & 3)
      return Fail("stwcx alignment");
    if (c.reserve && ea == c.reserve_addr)
    {
      if (!St(ea, 4, c.gpr[rd]))
        return false;
      c.reserve = false;
      c.SetCRField(0, 2 | c.SO());
      return true;
    }
    c.SetCRField(0, c.SO());
    return true;
  }
  // integer loads / stores (x-form)
  case 23: case 55: case 87: case 119: case 279: case 311: case 343: case 375:
  {
    const bool upd = (x == 55 || x == 119 || x == 311 || x == 375);
    const u32 ea = upd ? A + B : ea_x();
    const u32 size = (x == 23 || x == 55) ? 4 : (x == 87 || x == 119) ? 1 : 2;
    if (!Ld(ea, size, &v))
      return false;
    u32 r = u32(v);
    if (x == 343 || x == 375)
      r = u32(s32(s16(r)));
    D = r;
    if (upd)
      c.gpr[ra] = ea;
    return true;
  }
  case 151: case 183: case 215: case 247: case 407: case 439:
  {
    const bool upd = (x == 183 || x == 247 || x == 439);
    const u32 ea = upd ? A + B : ea_x();
    const u32 size = (x <= 183) ? 4 : (x <= 247) ? 1 : 2;
    const u64 mask = size == 4 ? 0xFFFFFFFFull : size == 2 ? 0xFFFF : 0xFF;
    if (!St(ea, size, c.gpr[rd] & mask))
      return false;
    if (upd)
      c.gpr[ra] = ea;
    return true;
  }
  case 534:  // lwbrx
    if (!Ld(ea_x(), 4, &v))
      return false;
    D = std::byteswap(u32(v));
    return true;
  case 790:  // lhbrx
    if (!Ld(ea_x(), 2, &v))
      return false;
    D = std::byteswap(u16(v));
    return true;
  case 662:  // stwbrx
    return St(ea_x(), 4, std::byteswap(c.gpr[rd]));
  case 918:  // sthbrx
    return St(ea_x(), 2, std::byteswap(u16(c.gpr[rd])));
  case 597:  // lswi
  case 533:  // lswx
  {
    u32 ea = (x == 597) ? (ra ? A : 0) : ea_x();
    u32 n = (x == 597) ? (rb ? rb : 32) : u32(u8(c.xer_stringctrl));
    u32 r = rd - 1, k = 0;
    for (; n > 0; n--, ea++)
    {
      if (k == 0)
      {
        r = (r + 1) & 31;
        c.gpr[r] = 0;
      }
      if (!Ld(ea, 1, &v))
        return false;
      c.gpr[r] |= u32(v) << (24 - k);
      k += 8;
      if (k == 32)
        k = 0;
    }
    return true;
  }
  case 725:  // stswi
  case 661:  // stswx
  {
    // Dolphin's Helper_StoreString: aligned 32-bit accesses only, with read-modify-write at a misaligned
    // start and end (so the recorded reads/writes are these words, not single bytes)
    const u32 ea = (x == 725) ? (ra ? A : 0) : ea_x();
    u32 n = (x == 725) ? (rb ? rb : 32) : u32(u8(c.xer_stringctrl));
    u32 r = rd;
    const u32 mis_bytes = ea & 3, mis_bits = mis_bytes * 8;
    u32 cur = ea & ~3u;
    u64 val = 0;
    if (mis_bytes != 0)
    {
      if (!Ld(cur, 4, &v))
        return false;
      val = (v << mis_bits) & 0xFFFFFFFF00000000ull;
      n += mis_bytes;
    }
    while (n >= 4)
    {
      val |= c.gpr[r];
      if (!St(cur, 4, u32(val >> mis_bits)))
        return false;
      val <<= 32;
      cur += 4;
      n -= 4;
      r = (r + 1) & 31;
    }
    if (n != 0)
    {
      if (n > mis_bytes)
      {
        val |= c.gpr[r];
        val <<= (n - mis_bytes) * 8;
      }
      else
      {
        val >>= (mis_bytes - n) * 8;
      }
      val &= 0xFFFFFFFF00000000ull;
      if (!Ld(cur, 4, &v))
        return false;
      val |= (u64(u32(v)) << (n * 8)) & 0xFFFFFFFFull;
      if (!St(cur, 4, u32(val >> (n * 8))))
        return false;
    }
    return true;
  }
  // fp loads / stores (x-form)
  case 535: case 567: case 599: case 631:
  {
    const bool upd = (x == 567 || x == 631);
    const u32 ea = upd ? A + B : ea_x();
    if (ea & 3)
      return Fail("fp load alignment");
    if (x <= 567)
    {
      if (!Ld(ea, 4, &v))
        return false;
      c.ps0[rd] = c.ps1[rd] = ConvertToDouble(u32(v));
    }
    else
    {
      if (!Ld(ea, 8, &v))
        return false;
      c.ps0[rd] = v;
    }
    if (upd)
      c.gpr[ra] = ea;
    return true;
  }
  case 663: case 695: case 727: case 759:
  {
    const bool upd = (x == 695 || x == 759);
    const u32 ea = upd ? A + B : ea_x();
    if (ea & 3)
      return Fail("fp store alignment");
    if (x <= 695)
    {
      if (!St(ea, 4, ConvertToSingle(c.ps0[rd])))
        return false;
    }
    else if (!St(ea, 8, c.ps0[rd]))
      return false;
    if (upd)
      c.gpr[ra] = ea;
    return true;
  }
  case 983:  // stfiwx
  {
    const u32 ea = ea_x();
    if (ea & 3)
      return Fail("stfiwx alignment");
    return St(ea, 4, u32(c.ps0[rd]));
  }
  // logical
  case 28: c.gpr[ra] = c.gpr[rd] & B; rc_a(); return true;     // and
  case 60: c.gpr[ra] = c.gpr[rd] & ~B; rc_a(); return true;    // andc
  case 444: c.gpr[ra] = c.gpr[rd] | B; rc_a(); return true;    // or
  case 412: c.gpr[ra] = c.gpr[rd] | ~B; rc_a(); return true;   // orc
  case 124: c.gpr[ra] = ~(c.gpr[rd] | B); rc_a(); return true; // nor
  case 476: c.gpr[ra] = ~(c.gpr[rd] & B); rc_a(); return true; // nand
  case 316: c.gpr[ra] = c.gpr[rd] ^ B; rc_a(); return true;    // xor
  case 284: c.gpr[ra] = ~(c.gpr[rd] ^ B); rc_a(); return true; // eqv
  case 954: c.gpr[ra] = u32(s32(s8(c.gpr[rd]))); rc_a(); return true;   // extsb
  case 922: c.gpr[ra] = u32(s32(s16(c.gpr[rd]))); rc_a(); return true;  // extsh
  case 26: c.gpr[ra] = u32(std::countl_zero(c.gpr[rd])); rc_a(); return true;  // cntlzw
  case 24:  // slw
  {
    const u32 n = B & 0x3F;
    c.gpr[ra] = n > 31 ? 0 : c.gpr[rd] << n;
    rc_a();
    return true;
  }
  case 536:  // srw
  {
    const u32 n = B & 0x3F;
    c.gpr[ra] = n > 31 ? 0 : c.gpr[rd] >> n;
    rc_a();
    return true;
  }
  case 792:  // sraw
  {
    const u32 s = c.gpr[rd];
    if (B & 0x20)
    {
      c.gpr[ra] = (s & 0x80000000u) ? 0xFFFFFFFFu : 0;
      c.xer_ca = (s & 0x80000000u) ? 1 : 0;
    }
    else
    {
      const u32 n = B & 31;
      c.gpr[ra] = u32(s32(s) >> n);
      c.xer_ca = (s32(s) < 0 && n > 0 && (s << (32 - n)) != 0) ? 1 : 0;
    }
    rc_a();
    return true;
  }
  case 824:  // srawi
  {
    const u32 s = c.gpr[rd], n = rb;
    c.gpr[ra] = u32(s32(s) >> n);
    c.xer_ca = (s32(s) < 0 && n > 0 && (s << (32 - n)) != 0) ? 1 : 0;
    rc_a();
    return true;
  }
  // cache / sync: no effect on the replay
  case 54: case 86: case 246: case 278: case 470: case 982: case 598: case 854:
    return true;
  case 1014:  // dcbz (Dolphin raises an alignment exception when HID0.DCE is clear; HID0 is not in the vector
              // state and the game always runs with the data cache on, so it is taken as set here and in rt.h)
    if (!m.ZeroLine(ea_x() & ~31u))
      return Fail("dcbz");
    return true;
  case 210: case 242: case 306: case 566: case 595: case 659: case 310: case 438:
    return Fail("system instruction (sr/tlb/eciwx)");
  }
  return Fail("unknown op31 " + std::to_string(x));
}

bool Interp::Psq(bool load, u32 ea, u32 r, u32 w, u32 idx)
{
  const u32 gqr = c.gqr[idx];
  if (load)
  {
    const u32 type = (gqr >> 16) & 7, scale = (gqr >> 24) & 0x3F;
    u64 v;
    double p0 = 0, p1 = 0;
    if (type == 0)
    {
      if (w)
      {
        if (!Ld(ea, 4, &v))
          return false;
        p0 = U2D(ConvertToDouble(u32(v)));
        p1 = 1.0;
      }
      else
      {
        if (!Ld(ea, 8, &v))
          return false;
        p0 = U2D(ConvertToDouble(u32(v >> 32)));
        p1 = U2D(ConvertToDouble(u32(v)));
      }
    }
    else if (type >= 4)
    {
      const u32 size = (type == 4 || type == 6) ? 1 : 2;
      const bool sgn = type >= 6;
      auto conv = [&](u32 raw) {
        float f;
        if (size == 1)
          f = sgn ? float(s8(raw)) : float(u8(raw));
        else
          f = sgn ? float(s16(raw)) : float(u16(raw));
        return f * DequantizeScale(scale);
      };
      if (w)
      {
        if (!Ld(ea, size, &v))
          return false;
        p0 = double(conv(u32(v)));
        p1 = 1.0;
      }
      else
      {
        if (!Ld(ea, size * 2, &v))
          return false;
        p0 = double(conv(u32(v >> (8 * size))));
        p1 = double(conv(u32(v)));
      }
    }
    else
    {
      return Fail("psq_l invalid GQR type");
    }
    c.ps0[r] = D2U(p0);
    c.ps1[r] = D2U(p1);
    return true;
  }
  const u32 type = gqr & 7, scale = (gqr >> 8) & 0x3F;
  const double p0 = U2D(c.ps0[r]), p1 = U2D(c.ps1[r]);
  if (type == 0)
  {
    const u32 a = ConvertToSingleFTZ(c.ps0[r]);
    if (w)
      return St(ea, 4, a);
    return St(ea, 8, (u64(a) << 32) | ConvertToSingleFTZ(c.ps1[r]));
  }
  if (type < 4)
    return Fail("psq_st invalid GQR type");
  auto q = [&](double p) -> u32 {
    switch (type)
    {
    case 4: return u8(ScaleAndClamp<u8>(p, scale));
    case 5: return u16(ScaleAndClamp<u16>(p, scale));
    case 6: return u8(ScaleAndClamp<s8>(p, scale));
    default: return u16(ScaleAndClamp<s16>(p, scale));
    }
  };
  const u32 size = (type == 4 || type == 6) ? 1 : 2;
  if (w)
    return St(ea, size, q(p0));
  return St(ea, size * 2, (u64(q(p0)) << (8 * size)) | q(p1));
}

// A-form arithmetic shared by op 59 (single) and op 63 (double)
bool Interp::FpOp(u32 x5, bool single)
{
  const u32 i = inst;
  if (!op::FArith(c, x5, single, RD(i), RA(i), RB(i), RC5(i), Rc(i)))
    return Fail("unknown fp A-form " + std::to_string(x5));
  return true;
}

bool Interp::Op59()
{
  const u32 x5 = (inst >> 1) & 31;
  switch (x5)
  {
  case 18: case 20: case 21: case 24: case 25: case 28: case 29: case 30: case 31:
    return FpOp(x5, true);
  }
  return Fail("unknown op59 " + std::to_string(x5));
}


bool Interp::Op63()
{
  const u32 i = inst;
  const u32 x = X10(i);
  const u32 x5 = x & 31;
  if (x5 >= 16)
  {
    switch (x5)
    {
    case 18: case 20: case 21: case 23: case 25: case 26: case 28: case 29: case 30: case 31:
      return FpOp(x5, false);
    }
    return Fail("unknown op63 A-form " + std::to_string(x5));
  }
  const u32 d = RD(i), b = RB(i);
  FPState& s = c.fp;
  const double fb = U2D(c.ps0[b]);
  switch (x)
  {
  case 0:
  case 32:  // fcmpu, fcmpo
    c.SetCRField(CRFD(i), FloatCompare(s, U2D(c.ps0[RA(i)]), fb, x == 32));
    return true;
  case 12:  // frsp
    op::Frsp(c, d, b, Rc(i));
    return true;
  case 14:
  case 15:  // fctiw, fctiwz
    op::Fctiw(c, d, b, x == 15, Rc(i));
    return true;
  case 40: c.ps0[d] = c.ps0[b] ^ DOUBLE_SIGN; break;                     // fneg
  case 72: c.ps0[d] = c.ps0[b]; break;                                   // fmr
  case 136: c.ps0[d] = c.ps0[b] | DOUBLE_SIGN; break;                    // fnabs
  case 264: c.ps0[d] = D2U(std::fabs(fb)); break;                        // fabs
  case 583: c.ps0[d] = 0xFFF8000000000000ull | s.fpscr; break;           // mffs
  case 64:  // mcrfs
  {
    const u32 shift = 4 * (7 - CRFS(i));
    const u32 fl = (s.fpscr >> shift) & 0xF;
    s.fpscr &= ~((0xFu << shift) & (FPSCR_FX | FPSCR_ANY_X));
    FPSCRUpdated();
    c.SetCRField(CRFD(i), fl);
    return true;
  }
  case 38:  // mtfsb1
  {
    const u32 bit = 0x80000000u >> d;
    if (bit & FPSCR_ANY_X)
      s.SetFPException(bit);
    else
      s.fpscr |= bit;
    FPSCRUpdated();
    break;
  }
  case 70:  // mtfsb0
    s.fpscr &= ~(0x80000000u >> d);
    FPSCRUpdated();
    break;
  case 134:  // mtfsfi
  {
    const u32 field = CRFD(i);
    const u32 mask = 0xF0000000u >> (4 * field);
    const u32 imm = (i << 16) & 0xF0000000u;
    s.fpscr = (s.fpscr & ~mask) | (imm >> (4 * field));
    FPSCRUpdated();
    break;
  }
  case 711:  // mtfsf
  {
    const u32 fm = (i >> 17) & 0xFF;
    u32 mk = 0;
    for (u32 k = 0; k < 8; k++)
      if (fm & (1u << k))
        mk |= 0xFu << (k * 4);
    s.fpscr = (s.fpscr & ~mk) | (u32(c.ps0[b]) & mk);
    FPSCRUpdated();
    break;
  }
  default:
    return Fail("unknown op63 " + std::to_string(x));
  }
  if (Rc(i))
    c.SetCRField(1, s.CR1());
  return true;
}

bool Interp::Op4()
{
  const u32 i = inst;
  if (!(c.hid2 & HID2_PSE))
    return Fail("paired single disabled");
  const u32 d = RD(i), a = RA(i), b = RB(i);
  const u32 x6 = (i >> 1) & 63, x = X10(i);
  switch (x6)
  {
  case 6: case 7: case 38: case 39:  // psq_lx psq_stx psq_lux psq_stux
  {
    const bool upd = x6 >= 38;
    const u32 ea = (upd || a) ? c.gpr[a] + c.gpr[b] : c.gpr[b];
    if (!Psq(x6 == 6 || x6 == 38, ea, d, (i >> 10) & 1, (i >> 7) & 7))
      return false;
    if (upd)
      c.gpr[a] = ea;
    return true;
  }
  }
  if (x == 1014)  // dcbz_l
  {
    if (!(c.hid2 & HID2_LCE))
      return Fail("dcbz_l with HID2.LCE clear (illegal instruction)");
    if (!m.ZeroLine(((a ? c.gpr[a] : 0) + c.gpr[b]) & ~31u))
      return Fail("dcbz_l");
    return true;
  }
  if (op::PS(c, x, d, a, b, RC5(i), Rc(i)))
    return true;
  return Fail("unknown op4");
}
}  // namespace ppc
