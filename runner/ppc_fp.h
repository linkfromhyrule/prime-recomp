// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: Gekko floating-point semantics, matching Dolphin's interpreter (53f53e0f,
// Interpreter_FPUtils.h, Interpreter_FloatingPoint.cpp, Interpreter_Paired.cpp, Common/FloatUtils.cpp)
// bit for bit on x86-64. Meant to be shared by the reference interpreter and translated code.
// Host requirements (same as Dolphin): SSE2 doubles, MXCSR rounding = FPSCR.RN, MXCSR.FTZ = FPSCR.NI
// (see SetHostFPMode), no x87, no FMA contraction by the compiler.
#pragma once
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>

#if defined(_M_X64) || defined(__x86_64__)
#include <xmmintrin.h>
#endif

// Branch hints: rare paths (NaN results, the runtime's slow paths) out of translated code's hot path
#if defined(__clang__) || defined(__GNUC__)
#define PRV_LIKELY(x) __builtin_expect(!!(x), 1)
#define PRV_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define PRV_LIKELY(x) (x)
#define PRV_UNLIKELY(x) (x)
#endif

namespace ppc
{
using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s8 = int8_t;
using s16 = int16_t;
using s32 = int32_t;
using s64 = int64_t;

// FPSCR bits (bit n = 1 << n, little-endian numbering as in Dolphin's UReg_FPSCR)
enum : u32
{
  FPSCR_MASK = 0xFFFFF7FF,
  FPSCR_FX = 1u << 31,
  FPSCR_FEX = 1u << 30,
  FPSCR_VX = 1u << 29,
  FPSCR_OX = 1u << 28,
  FPSCR_UX = 1u << 27,
  FPSCR_ZX = 1u << 26,
  FPSCR_XX = 1u << 25,
  FPSCR_VXSNAN = 1u << 24,
  FPSCR_VXISI = 1u << 23,
  FPSCR_VXIDI = 1u << 22,
  FPSCR_VXZDZ = 1u << 21,
  FPSCR_VXIMZ = 1u << 20,
  FPSCR_VXVC = 1u << 19,
  FPSCR_FR = 1u << 18,
  FPSCR_FI = 1u << 17,
  FPSCR_FPRF_SHIFT = 12,
  FPSCR_FPRF_MASK = 0x1Fu << 12,
  FPSCR_VXSOFT = 1u << 10,
  FPSCR_VXSQRT = 1u << 9,
  FPSCR_VXCVI = 1u << 8,
  FPSCR_VE = 1u << 7,
  FPSCR_OE = 1u << 6,
  FPSCR_UE = 1u << 5,
  FPSCR_ZE = 1u << 4,
  FPSCR_XE = 1u << 3,
  FPSCR_NI = 1u << 2,
  FPSCR_RN_MASK = 3u,
  FPSCR_CONTROL = 0xFFu,  // exception enables, NI, RN
  FPSCR_VX_ANY = FPSCR_VXSNAN | FPSCR_VXISI | FPSCR_VXIDI | FPSCR_VXZDZ | FPSCR_VXIMZ | FPSCR_VXVC |
                 FPSCR_VXSOFT | FPSCR_VXSQRT | FPSCR_VXCVI,
  FPSCR_ANY_X = FPSCR_OX | FPSCR_UX | FPSCR_ZX | FPSCR_XX | FPSCR_VX_ANY,
  FPSCR_ANY_E = FPSCR_VE | FPSCR_OE | FPSCR_UE | FPSCR_ZE | FPSCR_XE,
};

enum : u32  // FPRF classes (Common::PPC_FPCLASS_*)
{
  FPCLASS_QNAN = 0x11,
  FPCLASS_NINF = 0x9,
  FPCLASS_NN = 0x8,
  FPCLASS_ND = 0x18,
  FPCLASS_NZ = 0x12,
  FPCLASS_PZ = 0x2,
  FPCLASS_PD = 0x14,
  FPCLASS_PN = 0x4,
  FPCLASS_PINF = 0x5,
};

enum : u32  // FPCC
{
  FPCC_FL = 8,
  FPCC_FG = 4,
  FPCC_FE = 2,
  FPCC_FU = 1,
};

constexpr u64 DOUBLE_SIGN = 0x8000000000000000ULL;
constexpr u64 DOUBLE_EXP = 0x7FF0000000000000ULL;
constexpr u64 DOUBLE_FRAC = 0x000FFFFFFFFFFFFFULL;
constexpr u64 DOUBLE_QBIT = 0x0008000000000000ULL;
constexpr double PPC_NAN = std::numeric_limits<double>::quiet_NaN();

inline u64 D2U(double d) { return std::bit_cast<u64>(d); }
inline double U2D(u64 u) { return std::bit_cast<double>(u); }
inline bool IsSNAN(double d)
{
  const u64 i = D2U(d);
  return (i & DOUBLE_EXP) == DOUBLE_EXP && (i & DOUBLE_FRAC) != 0 && (i & DOUBLE_QBIT) == 0;
}
inline double MakeQuiet(double d) { return U2D(D2U(d) | DOUBLE_QBIT); }

// Sets the host's SSE rounding mode and flush-to-zero exactly like Common::FPU::SetSIMDMode.
inline void SetHostFPMode(u32 fpscr)
{
#if defined(_M_X64) || defined(__x86_64__)
  static const u32 table[] = {(0u << 13) | 0x1F80, (3u << 13) | 0x1F80, (2u << 13) | 0x1F80,
                              (1u << 13) | 0x1F80};
  u32 csr = table[fpscr & 3];
  if (fpscr & FPSCR_NI)
    csr |= 0x8000;
  _mm_setcsr(csr);
#elif defined(__aarch64__) || defined(_M_ARM64)
  // like Dolphin's ARM64 SetSIMDMode: FPCR.RMode (bits 22-23; PPC RN 0 nearest, 1 zero, 2 +inf, 3 -inf ->
  // ARM 0, 3, 1, 2), FPCR.FZ (bit 24) and FPCR.AH (bit 1) for FPSCR.NI. With FEAT_AFP, AH makes FZ flush results
  // only, as on x86 and the Gekko; without it AH does nothing and FZ also flushes denormal inputs.
  constexpr u64 kMask = (7ull << 22) | 3;  // RMode, FZ, AH, FIZ
  static const u64 rmode[] = {0ull << 22, 3ull << 22, 1ull << 22, 2ull << 22};
  const u64 bits = rmode[fpscr & 3] | ((fpscr & FPSCR_NI) ? (1ull << 24) | (1ull << 1) : 0);
#if defined(__clang__) || defined(__GNUC__)
  const u64 fpcr = (__builtin_arm_rsr64("fpcr") & ~kMask) | bits;
  __builtin_arm_wsr64("fpcr", fpcr);
#else
  const u64 fpcr = (_ReadStatusReg(ARM64_FPCR) & ~kMask) | bits;
  _WriteStatusReg(ARM64_FPCR, fpcr);
#endif
#else
#error "SetHostFPMode: x86-64 and ARM64 only"
#endif
}

struct FPState
{
  u32 fpscr = 0;
  u32 msr = 0;
  bool program_exception = false;  // FP enabled exception would be taken (MSR.FE0/FE1)

  void UpdateFPExceptionSummary()
  {
    if (fpscr & FPSCR_VX_ANY)
      fpscr |= FPSCR_VX;
    else
      fpscr &= ~FPSCR_VX;
    if (((fpscr >> 22) & (fpscr & FPSCR_ANY_E)) != 0)
      fpscr |= FPSCR_FEX;
    else
      fpscr &= ~FPSCR_FEX;
    CheckFPExceptions();
  }
  // Dolphin's CheckFPExceptions: also after mtmsr (FE0/FE1 may have been set); not after rfi, like Dolphin
  void CheckFPExceptions()
  {
    if ((fpscr & FPSCR_FEX) && (msr & ((1u << 11) | (1u << 8))))
      program_exception = true;
  }
  void SetFPException(u32 mask)
  {
    if ((fpscr & mask) != mask)
      fpscr |= FPSCR_FX;
    fpscr |= mask;
    UpdateFPExceptionSummary();
  }
  void ClearFIFR() { fpscr &= ~(FPSCR_FI | FPSCR_FR); }
  void SetFI(u32 fi)
  {
    if (fi)
      SetFPException(FPSCR_XX);
    fpscr = (fpscr & ~FPSCR_FI) | (fi ? FPSCR_FI : 0);
  }
  void SetFR(bool fr) { fpscr = (fpscr & ~FPSCR_FR) | (fr ? FPSCR_FR : 0); }
  void SetFPRF(u32 cls) { fpscr = (fpscr & ~FPSCR_FPRF_MASK) | (cls << FPSCR_FPRF_SHIFT); }
  bool NI() const { return fpscr & FPSCR_NI; }
  bool VE() const { return fpscr & FPSCR_VE; }
  bool ZE() const { return fpscr & FPSCR_ZE; }
  u32 RN() const { return fpscr & 3; }
  u32 CR1() const
  {
    return ((fpscr >> 31) << 3) | (((fpscr >> 30) & 1) << 2) | (((fpscr >> 29) & 1) << 1) |
           ((fpscr >> 28) & 1);
  }
};

inline u32 ClassifyDouble(double dvalue)
{
  const u64 i = D2U(dvalue);
  const u64 sign = i & DOUBLE_SIGN, exp = i & DOUBLE_EXP;
  if (exp > 0 && exp < DOUBLE_EXP)
    return sign ? FPCLASS_NN : FPCLASS_PN;
  if (i & DOUBLE_FRAC)
  {
    if (exp)
      return FPCLASS_QNAN;
    return sign ? FPCLASS_ND : FPCLASS_PD;
  }
  if (exp)
    return sign ? FPCLASS_NINF : FPCLASS_PINF;
  return sign ? FPCLASS_NZ : FPCLASS_PZ;
}

inline u32 ClassifyFloat(float fvalue)
{
  const u32 i = std::bit_cast<u32>(fvalue);
  const u32 sign = i & 0x80000000u, exp = i & 0x7F800000u;
  if (exp > 0 && exp < 0x7F800000u)
    return sign ? FPCLASS_NN : FPCLASS_PN;
  if (i & 0x007FFFFFu)
  {
    if (exp)
      return FPCLASS_QNAN;
    return sign ? FPCLASS_ND : FPCLASS_PD;
  }
  if (exp)
    return sign ? FPCLASS_NINF : FPCLASS_PINF;
  return sign ? FPCLASS_NZ : FPCLASS_PZ;
}

inline float ForceSingle(const FPState& s, double value)
{
  if (s.NI())
  {
    constexpr u64 smallest_normal_single = 0x3810000000000000ULL;
    const u64 v = D2U(value) & (DOUBLE_EXP | DOUBLE_FRAC);
    if (v < smallest_normal_single)
      return std::bit_cast<float>(static_cast<u32>((D2U(value) & DOUBLE_SIGN) >> 32));
  }
  return static_cast<float>(value);  // host FTZ (MXCSR) does the rest, as in Dolphin on x86
}

inline double ForceDouble(const FPState&, double d) { return d; }  // host FTZ on x86

inline double Force25Bit(double d)
{
  u64 integral = D2U(d);
  const u64 exponent = integral & DOUBLE_EXP;
  const u64 fraction = integral & DOUBLE_FRAC;
  if (exponent == 0 && fraction != 0)
  {
    s64 keep_mask = (s64)0xFFFFFFFFF8000000LL;
    u64 round = 0x8000000;
    const u32 shift = std::countl_zero(fraction) - (63 - 52);
    keep_mask >>= shift;
    round >>= shift;
    integral = (integral & (u64)keep_mask) + (integral & round);
  }
  else
  {
    integral = (integral & 0xFFFFFFFFF8000000ULL) + (integral & 0x8000000);
  }
  return U2D(integral);
}

struct FPResult
{
  double value = 0.0;
  u32 exception = 0;
  bool HasNoInvalidExceptions() const { return (exception & FPSCR_VX_ANY) == 0; }
  void SetException(FPState& s, u32 flag)
  {
    exception = flag;
    s.SetFPException(flag);
  }
};

inline FPResult NI_mul(FPState& s, double a, double b)
{
  FPResult r{a * b};
  if (PRV_UNLIKELY(std::isnan(r.value)))
  {
    if (IsSNAN(a) || IsSNAN(b))
      r.SetException(s, FPSCR_VXSNAN);
    s.ClearFIFR();
    if (std::isnan(a))
    {
      r.value = MakeQuiet(a);
      return r;
    }
    if (std::isnan(b))
    {
      r.value = MakeQuiet(b);
      return r;
    }
    r.value = PPC_NAN;
    r.SetException(s, FPSCR_VXIMZ);
  }
  return r;
}

inline FPResult NI_div(FPState& s, double a, double b)
{
  FPResult r{a / b};
  if (PRV_UNLIKELY(std::isinf(r.value)))
  {
    if (b == 0.0)
    {
      r.SetException(s, FPSCR_ZX);
      return r;
    }
  }
  else if (PRV_UNLIKELY(std::isnan(r.value)))
  {
    if (IsSNAN(a) || IsSNAN(b))
      r.SetException(s, FPSCR_VXSNAN);
    s.ClearFIFR();
    if (std::isnan(a))
    {
      r.value = MakeQuiet(a);
      return r;
    }
    if (std::isnan(b))
    {
      r.value = MakeQuiet(b);
      return r;
    }
    if (b == 0.0)
      r.SetException(s, FPSCR_VXZDZ);
    else if (std::isinf(a) && std::isinf(b))
      r.SetException(s, FPSCR_VXIDI);
    r.value = PPC_NAN;
  }
  return r;
}

inline FPResult NI_addsub(FPState& s, double a, double b, bool sub)
{
  FPResult r{sub ? a - b : a + b};
  if (PRV_UNLIKELY(std::isnan(r.value)))
  {
    if (IsSNAN(a) || IsSNAN(b))
      r.SetException(s, FPSCR_VXSNAN);
    s.ClearFIFR();
    if (std::isnan(a))
    {
      r.value = MakeQuiet(a);
      return r;
    }
    if (std::isnan(b))
    {
      r.value = MakeQuiet(b);
      return r;
    }
    r.SetException(s, FPSCR_VXISI);
    r.value = PPC_NAN;
    return r;
  }
  if (PRV_UNLIKELY(std::isinf(a) || std::isinf(b)))
    s.ClearFIFR();
  return r;
}
inline FPResult NI_add(FPState& s, double a, double b) { return NI_addsub(s, a, b, false); }
inline FPResult NI_sub(FPState& s, double a, double b) { return NI_addsub(s, a, b, true); }

// (a * c) +/- b, NaNs checked in the order a, b, c; see Dolphin's long comment on single precision.
inline FPResult NI_madd_msub(FPState& s, double a, double c, double b, bool sub, bool single)
{
  FPResult r;
  if (!single)
  {
    r.value = std::fma(a, c, sub ? -b : b);
  }
  else
  {
    const double c_round = Force25Bit(c);
    const double b_sign = sub ? -b : b;
    r.value = std::fma(a, c_round, b_sign);
    const u64 bits = D2U(r.value);
    if ((bits & 0x000000001fffffffULL) == 0x0000000010000000ULL)
    {
      const double a_prime = b_sign - r.value;
      const double b_prime = r.value + a_prime;
      const double delta_a = std::fma(a, c_round, a_prime);
      const double delta_b = b_sign - b_prime;
      const double error = delta_a + delta_b;
      if (error != 0.0)
      {
        if ((error > 0.0) == (r.value > 0.0))
          r.value = U2D(bits + 1);
        else
          r.value = U2D(bits - 1);
      }
    }
  }
  if (PRV_UNLIKELY(std::isnan(r.value)))
  {
    if (IsSNAN(a) || IsSNAN(b) || IsSNAN(c))
      r.SetException(s, FPSCR_VXSNAN);
    s.ClearFIFR();
    if (std::isnan(a))
    {
      r.value = MakeQuiet(a);
      return r;
    }
    if (std::isnan(b))
    {
      r.value = MakeQuiet(b);
      return r;
    }
    if (std::isnan(c))
    {
      r.value = MakeQuiet(c);
      return r;
    }
    r.SetException(s, std::isnan(a * c) ? FPSCR_VXIMZ : FPSCR_VXISI);
    r.value = PPC_NAN;
    return r;
  }
  if (PRV_UNLIKELY(std::isinf(a) || std::isinf(b) || std::isinf(c)))
    s.ClearFIFR();
  return r;
}

inline u32 ConvertToSingle(u64 x)
{
  const u32 exp = u32((x >> 52) & 0x7ff);
  if (exp > 896 || (x & ~DOUBLE_SIGN) == 0)
    return u32(((x >> 32) & 0xc0000000) | ((x >> 29) & 0x3fffffff));
  if (exp >= 874)
  {
    u32 t = u32(0x80000000 | ((x & DOUBLE_FRAC) >> 21));
    t = t >> (905 - exp);
    t |= u32((x >> 32) & 0x80000000);
    return t;
  }
  return u32(((x >> 32) & 0xc0000000) | ((x >> 29) & 0x3fffffff));
}

inline u32 ConvertToSingleFTZ(u64 x)
{
  const u32 exp = u32((x >> 52) & 0x7ff);
  if (exp > 896 || (x & ~DOUBLE_SIGN) == 0)
    return u32(((x >> 32) & 0xc0000000) | ((x >> 29) & 0x3fffffff));
  return u32((x >> 32) & 0x80000000);
}

inline u64 ConvertToDouble(u32 value)
{
  u64 x = value;
  u64 exp = (x >> 23) & 0xff;
  u64 frac = x & 0x007fffff;
  if (exp > 0 && exp < 255)
  {
    const u64 y = !(exp >> 7);
    const u64 z = y << 61 | y << 60 | y << 59;
    return ((x & 0xc0000000) << 32) | z | ((x & 0x3fffffff) << 29);
  }
  if (exp == 0 && frac != 0)
  {
    exp = 1023 - 126;
    do
    {
      frac <<= 1;
      exp -= 1;
    } while ((frac & 0x00800000) == 0);
    return ((x & 0x80000000) << 32) | (exp << 52) | ((frac & 0x007fffff) << 29);
  }
  const u64 y = exp >> 7;
  const u64 z = y << 61 | y << 60 | y << 59;
  return ((x & 0xc0000000) << 32) | z | ((x & 0x3fffffff) << 29);
}

struct BaseAndDec
{
  int m_base;
  int m_dec;
};

inline double ApproximateReciprocalSquareRoot(double val)
{
  static const BaseAndDec frsqrte_expected[32] = {
      {0x1a7e800, -0x568}, {0x17cb800, -0x4f3}, {0x1552800, -0x48d}, {0x130c000, -0x435},
      {0x10f2000, -0x3e7}, {0x0eff000, -0x3a2}, {0x0d2e000, -0x365}, {0x0b7c000, -0x32e},
      {0x09e5000, -0x2fc}, {0x0867000, -0x2d0}, {0x06ff000, -0x2a8}, {0x05ab800, -0x283},
      {0x046a000, -0x261}, {0x0339800, -0x243}, {0x0218800, -0x226}, {0x0105800, -0x20b},
      {0x3ffa000, -0x7a4}, {0x3c29000, -0x700}, {0x38aa000, -0x670}, {0x3572000, -0x5f2},
      {0x3279000, -0x584}, {0x2fb7000, -0x524}, {0x2d26000, -0x4cc}, {0x2ac0000, -0x47e},
      {0x2881000, -0x43a}, {0x2665000, -0x3fa}, {0x2468000, -0x3c2}, {0x2287000, -0x38e},
      {0x20c1000, -0x35e}, {0x1f12000, -0x332}, {0x1d79000, -0x30a}, {0x1bf4000, -0x2e6},
  };
  s64 integral = std::bit_cast<s64>(val);
  s64 mantissa = integral & ((1LL << 52) - 1);
  const s64 sign = integral & (s64)(1ULL << 63);
  s64 exponent = integral & (0x7FFLL << 52);
  if (mantissa == 0 && exponent == 0)
    return sign ? -std::numeric_limits<double>::infinity() : std::numeric_limits<double>::infinity();
  if (exponent == (0x7FFLL << 52))
  {
    if (mantissa == 0)
      return sign ? std::numeric_limits<double>::quiet_NaN() : 0.0;
    return MakeQuiet(val);
  }
  if (sign)
    return std::numeric_limits<double>::quiet_NaN();
  if (!exponent)
  {
    do
    {
      exponent -= 1LL << 52;
      mantissa <<= 1;
    } while (!(mantissa & (1LL << 52)));
    mantissa &= (1LL << 52) - 1;
    exponent += 1LL << 52;
  }
  const s64 exponent_lsb = exponent & (1LL << 52);
  exponent = ((0x3FFLL << 52) - ((exponent - (0x3FELL << 52)) / 2)) & (0x7FFLL << 52);
  integral = sign | exponent;
  const int i = static_cast<int>((exponent_lsb | mantissa) >> 37);
  const auto& entry = frsqrte_expected[i / 2048];
  integral |= static_cast<s64>(entry.m_base + entry.m_dec * (i % 2048)) << 26;
  return std::bit_cast<double>(integral);
}

inline double ApproximateReciprocal(double val)
{
  static const BaseAndDec fres_expected[32] = {
      {0x7ff800, 0x3e1}, {0x783800, 0x3a7}, {0x70ea00, 0x371}, {0x6a0800, 0x340},
      {0x638800, 0x313}, {0x5d6200, 0x2ea}, {0x579000, 0x2c4}, {0x520800, 0x2a0},
      {0x4cc800, 0x27f}, {0x47ca00, 0x261}, {0x430800, 0x245}, {0x3e8000, 0x22a},
      {0x3a2c00, 0x212}, {0x360800, 0x1fb}, {0x321400, 0x1e5}, {0x2e4a00, 0x1d1},
      {0x2aa800, 0x1be}, {0x272c00, 0x1ac}, {0x23d600, 0x19b}, {0x209e00, 0x18b},
      {0x1d8800, 0x17c}, {0x1a9000, 0x16e}, {0x17ae00, 0x15b}, {0x14f800, 0x15b},
      {0x124400, 0x143}, {0x0fbe00, 0x143}, {0x0d3800, 0x12d}, {0x0ade00, 0x12d},
      {0x088400, 0x11a}, {0x065000, 0x11a}, {0x041c00, 0x108}, {0x020c00, 0x106},
  };
  s64 integral = std::bit_cast<s64>(val);
  const s64 mantissa = integral & ((1LL << 52) - 1);
  const s64 sign = integral & (s64)(1ULL << 63);
  s64 exponent = integral & (0x7FFLL << 52);
  if (mantissa == 0 && exponent == 0)
    return std::copysign(std::numeric_limits<double>::infinity(), val);
  if (exponent == (0x7FFLL << 52))
  {
    if (mantissa == 0)
      return std::copysign(0.0, val);
    return MakeQuiet(val);
  }
  if (exponent < (895LL << 52))
    return std::copysign((double)std::numeric_limits<float>::max(), val);
  if (exponent >= (1149LL << 52))
    return std::copysign(0.0, val);
  exponent = (0x7FDLL << 52) - exponent;
  const int i = static_cast<int>(mantissa >> 37);
  const auto& entry = fres_expected[i / 1024];
  integral = sign | exponent;
  integral |= static_cast<s64>(entry.m_base - (entry.m_dec * (i % 1024) + 1) / 2) << 29;
  return std::bit_cast<double>(integral);
}

// Quantization tables (Interpreter_LoadStorePaired.cpp)
inline float DequantizeScale(u32 s)
{
  return s < 32 ? float(1.0 / double(1ULL << s)) : float(double(1ULL << (64 - s)));
}
inline float QuantizeScale(u32 s)
{
  return s < 32 ? float(double(1ULL << s)) : float(1.0 / double(1ULL << (64 - s)));
}
template <typename SType>
inline SType ScaleAndClamp(double ps, u32 st_scale)
{
  const float conv_ps = float(ps) * QuantizeScale(st_scale);
  constexpr float mn = float(std::numeric_limits<SType>::min());
  constexpr float mx = float(std::numeric_limits<SType>::max());
  return SType(std::clamp(conv_ps, mn, mx));
}
}  // namespace ppc
