// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: semantics of the floating-point instructions, shared by the reference interpreter
// (interp.cpp) and translated code (tools/recomp/ppc2c.py emits calls with constant register numbers, so
// the compiler inlines them and folds the op switch). Follows Dolphin 53f53e0f exactly, incl. FPSCR effects.
#pragma once
#include <cmath>

#include "interp.h"

#if defined(_MSC_VER)
#define PPC_INLINE __forceinline
#else
#define PPC_INLINE inline __attribute__((always_inline))
#endif

namespace ppc
{
PPC_INLINE u32 FloatCompare(FPState& s, double fa, double fb, bool ordered)
{
  u32 r;
  if (std::isnan(fa) || std::isnan(fb))
  {
    r = FPCC_FU;
    if (IsSNAN(fa) || IsSNAN(fb))
    {
      s.SetFPException(FPSCR_VXSNAN);
      if (ordered && !s.VE())
        s.SetFPException(FPSCR_VXVC);
    }
    else if (ordered)
    {
      s.SetFPException(FPSCR_VXVC);
    }
  }
  else if (fa < fb)
    r = FPCC_FL;
  else if (fa > fb)
    r = FPCC_FG;
  else
    r = FPCC_FE;
  // Dolphin 53f53e0f: `FPRF = (FPRF & ~FPCC_MASK) | r` with FPCC_MASK already shifted (0xF000), so the
  // old FPCC bits are never cleared: the new result is ORed in. Matched here on purpose.
  s.fpscr |= r << FPSCR_FPRF_SHIFT;
  return r;
}

namespace op
{
// A-form arithmetic: x5 = 18 fdiv, 20 fsub, 21 fadd, 23 fsel, 24 fres, 25 fmul, 26 frsqrte, 28 fmsub,
// 29 fmadd, 30 fnmsub, 31 fnmadd; single = op 59. Returns false for an unknown x5.
PPC_INLINE bool FArith(Cpu& c, u32 x5, bool single, u32 d, u32 a, u32 b, u32 cc, bool rc)
{
  FPState& s = c.fp;
  const double fa = U2D(c.ps0[a]), fb = U2D(c.ps0[b]), fc = U2D(c.ps0[cc]);
  auto store_s = [&](float r) {
    c.ps0[d] = c.ps1[d] = D2U(double(r));
    s.SetFPRF(ClassifyFloat(r));
  };
  auto store_d = [&](double r) {
    c.ps0[d] = D2U(r);
    s.SetFPRF(ClassifyDouble(r));
  };
  switch (x5)
  {
  case 18:  // fdiv(s)
  {
    const FPResult q = NI_div(s, fa, fb);
    const bool not_dz = !s.ZE() || q.exception != FPSCR_ZX;
    const bool not_inv = !s.VE() || q.HasNoInvalidExceptions();
    if (not_dz && not_inv)
    {
      if (single)
        store_s(ForceSingle(s, q.value));
      else
        store_d(ForceDouble(s, q.value));
    }
    break;
  }
  case 20:
  case 21:  // fsub(s), fadd(s)
  {
    const FPResult r = x5 == 20 ? NI_sub(s, fa, fb) : NI_add(s, fa, fb);
    if (!s.VE() || r.HasNoInvalidExceptions())
    {
      if (single)
        store_s(ForceSingle(s, r.value));
      else
        store_d(ForceDouble(s, r.value));
    }
    break;
  }
  case 25:  // fmul(s)
  {
    const FPResult r = NI_mul(s, fa, single ? Force25Bit(fc) : fc);
    if (!s.VE() || r.HasNoInvalidExceptions())
    {
      if (single)
        store_s(ForceSingle(s, r.value));
      else
        store_d(ForceDouble(s, r.value));
      s.fpscr &= ~(FPSCR_FI | FPSCR_FR);
    }
    break;
  }
  case 28: case 29: case 30: case 31:  // fmsub fmadd fnmsub fnmadd
  {
    const bool sub = (x5 == 28 || x5 == 30);
    const bool neg = (x5 >= 30);
    const FPResult r = NI_madd_msub(s, fa, fc, fb, sub, single);
    if (!s.VE() || r.HasNoInvalidExceptions())
    {
      if (single)
      {
        const float t = ForceSingle(s, r.value);
        const float res = (neg && !std::isnan(t)) ? -t : t;
        c.ps0[d] = c.ps1[d] = D2U(double(res));
        if (x5 == 29)  // fmadds sets FI/FR like Dolphin
        {
          s.fpscr = (s.fpscr & ~FPSCR_FI) | ((r.value != res) ? FPSCR_FI : 0);
          s.fpscr &= ~FPSCR_FR;
        }
        s.SetFPRF(ClassifyFloat(res));
      }
      else
      {
        const double t = ForceDouble(s, r.value);
        store_d((neg && !std::isnan(t)) ? -t : t);
      }
    }
    break;
  }
  case 24:  // fres (single only)
  {
    auto compute = [&](double val) {
      const double r = ApproximateReciprocal(val);
      c.ps0[d] = c.ps1[d] = D2U(r);
      s.SetFPRF(ClassifyFloat(float(r)));
    };
    if (fb == 0.0)
    {
      s.SetFPException(FPSCR_ZX);
      s.ClearFIFR();
      if (!s.ZE())
        compute(fb);
    }
    else if (IsSNAN(fb))
    {
      s.SetFPException(FPSCR_VXSNAN);
      s.ClearFIFR();
      if (!s.VE())
        compute(fb);
    }
    else
    {
      if (std::isnan(fb) || std::isinf(fb))
        s.ClearFIFR();
      compute(fb);
    }
    break;
  }
  case 26:  // frsqrte (double form)
  {
    auto compute = [&](double val) { store_d(ApproximateReciprocalSquareRoot(val)); };
    if (fb < 0.0)
    {
      s.SetFPException(FPSCR_VXSQRT);
      s.ClearFIFR();
      if (!s.VE())
        compute(fb);
    }
    else if (fb == 0.0)
    {
      s.SetFPException(FPSCR_ZX);
      s.ClearFIFR();
      if (!s.ZE())
        compute(fb);
    }
    else if (IsSNAN(fb))
    {
      s.SetFPException(FPSCR_VXSNAN);
      s.ClearFIFR();
      if (!s.VE())
        compute(fb);
    }
    else
    {
      if (std::isnan(fb) || std::isinf(fb))
        s.ClearFIFR();
      compute(fb);
    }
    break;
  }
  case 23:  // fsel
    c.ps0[d] = (fa >= -0.0) ? c.ps0[cc] : c.ps0[b];
    break;
  default:
    return false;
  }
  if (rc)
    c.SetCRField(1, s.CR1());
  return true;
}

// fcmpu / fcmpo
PPC_INLINE void FCmp(Cpu& c, u32 crfd, u32 a, u32 b, bool ordered)
{
  c.SetCRField(crfd, FloatCompare(c.fp, U2D(c.ps0[a]), U2D(c.ps0[b]), ordered));
}

PPC_INLINE void Frsp(Cpu& c, u32 d, u32 b, bool rc)
{
  FPState& s = c.fp;
  const double fb = U2D(c.ps0[b]);
  const float rounded = ForceSingle(s, fb);
  if (std::isnan(fb))
  {
    const bool snan = IsSNAN(fb);
    if (snan)
      s.SetFPException(FPSCR_VXSNAN);
    if (!snan || !s.VE())
    {
      c.ps0[d] = c.ps1[d] = D2U(double(rounded));
      s.SetFPRF(ClassifyFloat(rounded));
    }
    s.ClearFIFR();
  }
  else
  {
    s.SetFI(fb != rounded);
    s.SetFR(std::fabs(rounded) > std::fabs(fb));
    s.SetFPRF(ClassifyFloat(rounded));
    c.ps0[d] = c.ps1[d] = D2U(double(rounded));
  }
  if (rc)
    c.SetCRField(1, s.CR1());
}

// fctiw (z = false, FPSCR rounding) / fctiwz (z = true)
PPC_INLINE void Fctiw(Cpu& c, u32 d, u32 b, bool z, bool rc)
{
  FPState& s = c.fp;
  const double fb = U2D(c.ps0[b]);
  const u32 mode = z ? 1 : s.RN();
  double rounded;
  switch (mode)
  {
  case 0:
  {
    const double ip = std::copysign(4503599627370496.0, fb);
    volatile double t = fb + ip;
    rounded = t - ip;
    break;
  }
  case 1: rounded = std::trunc(fb); break;
  case 2: rounded = std::ceil(fb); break;
  default: rounded = std::floor(fb); break;
  }
  u32 value;
  bool exc = false;
  if (std::isnan(fb))
  {
    if (IsSNAN(fb))
      s.SetFPException(FPSCR_VXSNAN);
    value = 0x80000000u;
    s.SetFPException(FPSCR_VXCVI);
    exc = true;
  }
  else if (rounded >= double(0x80000000u))
  {
    value = 0x7fffffff;
    s.SetFPException(FPSCR_VXCVI);
    exc = true;
  }
  else if (rounded < -double(0x80000000u))
  {
    value = 0x80000000u;
    s.SetFPException(FPSCR_VXCVI);
    exc = true;
  }
  else
  {
    const s32 sv = s32(rounded);
    value = u32(sv);
    const double di = double(sv);
    if (di == fb)
      s.ClearFIFR();
    else
    {
      s.SetFI(1);
      s.SetFR(std::fabs(di) > std::fabs(fb));
    }
  }
  if (exc)
    s.ClearFIFR();
  if (!exc || !s.VE())
  {
    u64 result = 0xfff8000000000000ull | value;
    if (value == 0 && std::signbit(fb))
      result |= 0x100000000ull;
    c.ps0[d] = result;
  }
  if (rc)
    c.SetCRField(1, s.CR1());
}

// fmr / fneg / fabs / fnabs: bit operations on ps0 only (Dolphin: no FPSCR change)
PPC_INLINE void FMove(Cpu& c, u32 x, u32 d, u32 b, bool rc)
{
  switch (x)
  {
  case 40: c.ps0[d] = c.ps0[b] ^ DOUBLE_SIGN; break;
  case 72: c.ps0[d] = c.ps0[b]; break;
  case 136: c.ps0[d] = c.ps0[b] | DOUBLE_SIGN; break;
  default: c.ps0[d] = D2U(std::fabs(U2D(c.ps0[b]))); break;
  }
  if (rc)
    c.SetCRField(1, c.fp.CR1());
}

// Paired-single arithmetic, compares, moves and merges (op 4); x = the 10-bit extended opcode.
// Returns false when x is none of these (psq_lx/psq_stx and dcbz_l stay in the interpreter: memory).
PPC_INLINE bool PS(Cpu& c, u32 x, u32 d, u32 a, u32 b, u32 cc, bool rc)
{
  const u32 x5 = x & 31;
  FPState& s = c.fp;
  auto A0 = [&] { return U2D(c.ps0[a]); };
  auto A1 = [&] { return U2D(c.ps1[a]); };
  auto B0 = [&] { return U2D(c.ps0[b]); };
  auto B1 = [&] { return U2D(c.ps1[b]); };
  auto C0 = [&] { return U2D(c.ps0[cc]); };
  auto C1 = [&] { return U2D(c.ps1[cc]); };
  auto set2f = [&](float p0, float p1, float fprf) {
    c.ps0[d] = D2U(double(p0));
    c.ps1[d] = D2U(double(p1));
    s.SetFPRF(ClassifyFloat(fprf));
  };
  auto done = [&] {
    if (rc)
      c.SetCRField(1, s.CR1());
    return true;
  };
  switch (x5)
  {
  case 10:  // ps_sum0
  {
    const float p0 = ForceSingle(s, NI_add(s, A0(), B1()).value);
    const float p1 = ForceSingle(s, C1());
    set2f(p0, p1, p0);
    return done();
  }
  case 11:  // ps_sum1
  {
    const float p0 = ForceSingle(s, C0());
    const float p1 = ForceSingle(s, NI_add(s, A0(), B1()).value);
    set2f(p0, p1, p1);
    return done();
  }
  case 12:
  case 13:  // ps_muls0, ps_muls1
  {
    const double cv = Force25Bit(x5 == 12 ? C0() : C1());
    const float p0 = ForceSingle(s, NI_mul(s, A0(), cv).value);
    const float p1 = ForceSingle(s, NI_mul(s, A1(), cv).value);
    set2f(p0, p1, p0);
    return done();
  }
  case 14:
  case 15:  // ps_madds0, ps_madds1
  {
    const double cv = x5 == 14 ? C0() : C1();
    const float p0 = ForceSingle(s, NI_madd_msub(s, A0(), cv, B0(), false, true).value);
    const float p1 = ForceSingle(s, NI_madd_msub(s, A1(), cv, B1(), false, true).value);
    set2f(p0, p1, p0);
    return done();
  }
  case 18:  // ps_div
  {
    const float p0 = ForceSingle(s, NI_div(s, A0(), B0()).value);
    const float p1 = ForceSingle(s, NI_div(s, A1(), B1()).value);
    set2f(p0, p1, p0);
    return done();
  }
  case 20:
  case 21:  // ps_sub, ps_add
  {
    const bool sub = x5 == 20;
    const float p0 = ForceSingle(s, NI_addsub(s, A0(), B0(), sub).value);
    const float p1 = ForceSingle(s, NI_addsub(s, A1(), B1(), sub).value);
    set2f(p0, p1, p0);
    return done();
  }
  case 23:  // ps_sel
  {
    const u64 p0 = A0() >= -0.0 ? c.ps0[cc] : c.ps0[b];
    const u64 p1 = A1() >= -0.0 ? c.ps1[cc] : c.ps1[b];
    c.ps0[d] = p0;
    c.ps1[d] = p1;
    return done();
  }
  case 24:  // ps_res
  {
    const double p0 = B0(), p1 = B1();
    if (p0 == 0.0 || p1 == 0.0)
    {
      s.SetFPException(FPSCR_ZX);
      s.ClearFIFR();
    }
    if (std::isnan(p0) || std::isinf(p0) || std::isnan(p1) || std::isinf(p1))
      s.ClearFIFR();
    if (IsSNAN(p0) || IsSNAN(p1))
      s.SetFPException(FPSCR_VXSNAN);
    const double r0 = ApproximateReciprocal(p0), r1 = ApproximateReciprocal(p1);
    c.ps0[d] = D2U(r0);
    c.ps1[d] = D2U(r1);
    s.SetFPRF(ClassifyFloat(float(r0)));
    return done();
  }
  case 25:  // ps_mul
  {
    const double c0 = Force25Bit(C0()), c1 = Force25Bit(C1());
    const float p0 = ForceSingle(s, NI_mul(s, A0(), c0).value);
    const float p1 = ForceSingle(s, NI_mul(s, A1(), c1).value);
    set2f(p0, p1, p0);
    return done();
  }
  case 26:  // ps_rsqrte
  {
    const double p0 = B0(), p1 = B1();
    if (p0 == 0.0 || p1 == 0.0)
    {
      s.SetFPException(FPSCR_ZX);
      s.ClearFIFR();
    }
    if (p0 < 0.0 || p1 < 0.0)
    {
      s.SetFPException(FPSCR_VXSQRT);
      s.ClearFIFR();
    }
    if (std::isnan(p0) || std::isinf(p0) || std::isnan(p1) || std::isinf(p1))
      s.ClearFIFR();
    if (IsSNAN(p0) || IsSNAN(p1))
      s.SetFPException(FPSCR_VXSNAN);
    const float r0 = ForceSingle(s, ApproximateReciprocalSquareRoot(p0));
    const float r1 = ForceSingle(s, ApproximateReciprocalSquareRoot(p1));
    set2f(r0, r1, r0);
    return done();
  }
  case 28: case 29: case 30: case 31:  // ps_msub ps_madd ps_nmsub ps_nmadd
  {
    const bool sub = (x5 == 28 || x5 == 30), neg = x5 >= 30;
    float p0 = ForceSingle(s, NI_madd_msub(s, A0(), C0(), B0(), sub, true).value);
    float p1 = ForceSingle(s, NI_madd_msub(s, A1(), C1(), B1(), sub, true).value);
    if (neg)
    {
      p0 = std::isnan(p0) ? p0 : -p0;
      p1 = std::isnan(p1) ? p1 : -p1;
    }
    set2f(p0, p1, p0);
    return done();
  }
  }
  switch (x)
  {
  case 0: case 32: case 64: case 96:  // ps_cmpu0 ps_cmpo0 ps_cmpu1 ps_cmpo1
  {
    const bool one = x >= 64;
    c.SetCRField((d >> 2), FloatCompare(s, one ? A1() : A0(), one ? B1() : B0(), x == 32 || x == 96));
    return true;
  }
  case 40: c.ps0[d] = c.ps0[b] ^ DOUBLE_SIGN; c.ps1[d] = c.ps1[b] ^ DOUBLE_SIGN; return done();
  case 72: c.ps0[d] = c.ps0[b]; c.ps1[d] = c.ps1[b]; return done();
  case 136: c.ps0[d] = c.ps0[b] | DOUBLE_SIGN; c.ps1[d] = c.ps1[b] | DOUBLE_SIGN; return done();
  case 264: c.ps0[d] = c.ps0[b] & ~DOUBLE_SIGN; c.ps1[d] = c.ps1[b] & ~DOUBLE_SIGN; return done();
  case 528: { const u64 p0 = c.ps0[a], p1 = c.ps0[b]; c.ps0[d] = p0; c.ps1[d] = p1; return done(); }
  case 560: { const u64 p0 = c.ps0[a], p1 = c.ps1[b]; c.ps0[d] = p0; c.ps1[d] = p1; return done(); }
  case 592: { const u64 p0 = c.ps1[a], p1 = c.ps0[b]; c.ps0[d] = p0; c.ps1[d] = p1; return done(); }
  case 624: { const u64 p0 = c.ps1[a], p1 = c.ps1[b]; c.ps0[d] = p0; c.ps1[d] = p1; return done(); }
  }
  return false;
}
}  // namespace op
}  // namespace ppc
