// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: checks of ir_ops.cpp helpers against the reference interpreter (interp.cpp) with random operands, for what
// the recorded vectors do not cover: loads and stores straight from host memory (the vectors go through the Bus) and
// instruction forms the front end, where the vectors come from, lacks or rarely has. Build and run: runner\test_ops.cmd.
// Exit code 0 = all pass.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <random>

#include "ir_ops.cpp"

namespace
{
constexpr u32 kBase = 0x80000000u, kSize = 0x10000;

// 64 KB of guest memory at 0x80000000
class TestBus final : public Bus
{
public:
  u8 mem[kSize]{};
  bool In(u32 a, u32 size) const { return a >= kBase && a - kBase + size <= sizeof(mem); }
  bool Read(u32 a, u32 size, u64* v) override
  {
    if (!In(a, size))
      return false;
    u64 x = 0;
    for (u32 i = 0; i < size; i++)
      x = x << 8 | mem[a - kBase + i];
    *v = x;
    return true;
  }
  bool Write(u32 a, u32 size, u64 v) override
  {
    if (!In(a, size))
      return false;
    for (u32 i = 0; i < size; i++)
      mem[a - kBase + i] = u8(v >> (8 * (size - 1 - i)));
    return true;
  }
  bool Fetch(u32, u32*) override { return false; }
  bool ZeroLine(u32 a) override
  {
    if (!In(a, 32))
      return false;
    std::memset(mem + (a - kBase), 0, 32);
    return true;
  }
  bool LcDma(bool, u32, u32, u32) override { return false; }
  bool Spr(bool, u32, u32*) override { return false; }
};

std::mt19937_64 rng(1234);
u32 Rnd(u32 n) { return u32(rng() % n); }

// Mostly ordinary singles and doubles, some special values and any bits
u64 FpValue()
{
  static const double special[] = {0.0, -0.0, 1.0, -1.0, 0.5, 2147483647.0, 2147483648.0, -2147483648.0, -2147483649.0,
                                   INFINITY, -INFINITY, 3.4028234663852886e38, 1.1754943508222875e-38, 0.49999999999999994};
  const double m = 1.0 + double(rng() >> 12) / 4503599627370496.0;
  const double x = std::ldexp(Rnd(2) ? m : -m, int(Rnd(40)) - 20);
  switch (Rnd(12))
  {
  case 0: return D2U(special[Rnd(u32(std::size(special)))]);
  case 1: return D2U(double(s32(Rnd(2000)) - 1000) / 2);
  case 2: return rng();
  case 3: case 4: case 5: return D2U(x);
  default: return D2U(double(float(x)));
  }
}

using Helper = void (*)(Rt*, Regs*, u32);
void Ps(Rt* rt, Regs* r, u32 w) { phr_ps(rt, r, w, 0); }
void Fa59(Rt* rt, Regs* r, u32 w) { phr_fa59(rt, r, w, 0); }
// The translator's knowledge that the second factor is a single (main makes it one)
void PsKnown(Rt* rt, Regs* r, u32 w) { phr_ps(rt, r, w, 3); }
void Fa59Known(Rt* rt, Regs* r, u32 w) { phr_fa59(rt, r, w, 1); }

enum Kind
{
  D,        // op rd, d16(ra)
  X,        // op rd, ra, rb with ra + rb the address
  PsqD,     // op rd, d12(ra), W, I
  PsqX,
  Multi,    // lmw / stmw
  Fp,       // a three-operand form (xo: 5 bits)
  Fp10,     // a 10-bit xo
  FpCmp,
};
struct Form
{
  const char* name;
  Kind kind;
  u32 op, xo;
  Helper fn;
  u32 align;  // the interpreter insists on it for FP accesses
  Helper known = nullptr;
};
const Form kForms[] = {
    {"lwz", D, 32, 0, phr_ld, 1}, {"lwzu", D, 33, 0, phr_ld, 1}, {"lbz", D, 34, 0, phr_ld, 1}, {"lbzu", D, 35, 0, phr_ld, 1},
    {"lhz", D, 40, 0, phr_ld, 1}, {"lhzu", D, 41, 0, phr_ld, 1}, {"lha", D, 42, 0, phr_ld, 1}, {"lhau", D, 43, 0, phr_ld, 1},
    {"stw", D, 36, 0, phr_st, 1}, {"stwu", D, 37, 0, phr_st, 1}, {"stb", D, 38, 0, phr_st, 1}, {"stbu", D, 39, 0, phr_st, 1},
    {"sth", D, 44, 0, phr_st, 1}, {"sthu", D, 45, 0, phr_st, 1},
    {"lfs", D, 48, 0, phr_fpls_d, 4}, {"lfsu", D, 49, 0, phr_fpls_d, 4}, {"lfd", D, 50, 0, phr_fpls_d, 8},
    {"lfdu", D, 51, 0, phr_fpls_d, 8}, {"stfs", D, 52, 0, phr_fpls_d, 4}, {"stfsu", D, 53, 0, phr_fpls_d, 4},
    {"stfd", D, 54, 0, phr_fpls_d, 8}, {"stfdu", D, 55, 0, phr_fpls_d, 8},
    {"lmw", Multi, 46, 0, phr_lmw, 4}, {"stmw", Multi, 47, 0, phr_stmw, 4},
    {"lwzx", X, 31, 23, phr_ldx, 1}, {"lwzux", X, 31, 55, phr_ldx, 1}, {"lbzx", X, 31, 87, phr_ldx, 1},
    {"lbzux", X, 31, 119, phr_ldx, 1}, {"lhzx", X, 31, 279, phr_ldx, 1}, {"lhzux", X, 31, 311, phr_ldx, 1},
    {"lhax", X, 31, 343, phr_ldx, 1}, {"lhaux", X, 31, 375, phr_ldx, 1},
    {"stwx", X, 31, 151, phr_stx, 1}, {"stwux", X, 31, 183, phr_stx, 1}, {"stbx", X, 31, 215, phr_stx, 1},
    {"stbux", X, 31, 247, phr_stx, 1}, {"sthx", X, 31, 407, phr_stx, 1}, {"sthux", X, 31, 439, phr_stx, 1},
    {"lfsx", X, 31, 535, phr_fpls_x, 4}, {"lfsux", X, 31, 567, phr_fpls_x, 4}, {"lfdx", X, 31, 599, phr_fpls_x, 8},
    {"lfdux", X, 31, 631, phr_fpls_x, 8}, {"stfsx", X, 31, 663, phr_fpls_x, 4}, {"stfsux", X, 31, 695, phr_fpls_x, 4},
    {"stfdx", X, 31, 727, phr_fpls_x, 8}, {"stfdux", X, 31, 759, phr_fpls_x, 8}, {"stfiwx", X, 31, 983, phr_fpls_x, 4},
    {"dcbz", X, 31, 1014, phr_dcbz, 1},
    {"psq_l", PsqD, 56, 0, phr_psq_d, 8}, {"psq_lu", PsqD, 57, 0, phr_psq_d, 8}, {"psq_st", PsqD, 60, 0, phr_psq_d, 8},
    {"psq_stu", PsqD, 61, 0, phr_psq_d, 8},
    {"psq_lx", PsqX, 4, 6, phr_psq_x, 8}, {"psq_stx", PsqX, 4, 7, phr_psq_x, 8}, {"psq_lux", PsqX, 4, 38, phr_psq_x, 8},
    {"psq_stux", PsqX, 4, 39, phr_psq_x, 8},
    {"fdivs", Fp, 59, 18, Fa59, 0}, {"fsubs", Fp, 59, 20, Fa59, 0}, {"fadds", Fp, 59, 21, Fa59, 0}, {"fres", Fp, 59, 24, Fa59, 0},
    {"fmuls", Fp, 59, 25, Fa59, 0, Fa59Known}, {"fmsubs", Fp, 59, 28, Fa59, 0, Fa59Known},
    {"fmadds", Fp, 59, 29, Fa59, 0, Fa59Known}, {"fnmsubs", Fp, 59, 30, Fa59, 0, Fa59Known},
    {"fnmadds", Fp, 59, 31, Fa59, 0, Fa59Known},
    {"fdiv", Fp, 63, 18, phr_fa63, 0}, {"fsub", Fp, 63, 20, phr_fa63, 0}, {"fadd", Fp, 63, 21, phr_fa63, 0},
    {"fsel", Fp, 63, 23, phr_fa63, 0}, {"fmul", Fp, 63, 25, phr_fa63, 0}, {"frsqrte", Fp, 63, 26, phr_fa63, 0},
    {"fmsub", Fp, 63, 28, phr_fa63, 0}, {"fmadd", Fp, 63, 29, phr_fa63, 0}, {"fnmsub", Fp, 63, 30, phr_fa63, 0},
    {"fnmadd", Fp, 63, 31, phr_fa63, 0},
    {"frsp", Fp10, 63, 12, phr_frsp, 0}, {"fctiw", Fp10, 63, 14, phr_fctiw, 0}, {"fctiwz", Fp10, 63, 15, phr_fctiw, 0},
    {"fneg", Fp10, 63, 40, phr_fmove, 0}, {"fmr", Fp10, 63, 72, phr_fmove, 0}, {"fnabs", Fp10, 63, 136, phr_fmove, 0},
    {"fabs", Fp10, 63, 264, phr_fmove, 0},
    {"fcmpu", FpCmp, 63, 0, phr_fcmp, 0}, {"fcmpo", FpCmp, 63, 32, phr_fcmp, 0},
    {"ps_sum0", Fp, 4, 10, Ps, 0}, {"ps_sum1", Fp, 4, 11, Ps, 0}, {"ps_muls0", Fp, 4, 12, Ps, 0, PsKnown},
    {"ps_muls1", Fp, 4, 13, Ps, 0, PsKnown}, {"ps_madds0", Fp, 4, 14, Ps, 0, PsKnown}, {"ps_madds1", Fp, 4, 15, Ps, 0, PsKnown},
    {"ps_div", Fp, 4, 18, Ps, 0}, {"ps_sub", Fp, 4, 20, Ps, 0}, {"ps_add", Fp, 4, 21, Ps, 0}, {"ps_sel", Fp, 4, 23, Ps, 0},
    {"ps_res", Fp, 4, 24, Ps, 0}, {"ps_mul", Fp, 4, 25, Ps, 0, PsKnown}, {"ps_rsqrte", Fp, 4, 26, Ps, 0},
    {"ps_msub", Fp, 4, 28, Ps, 0, PsKnown}, {"ps_madd", Fp, 4, 29, Ps, 0, PsKnown}, {"ps_nmsub", Fp, 4, 30, Ps, 0, PsKnown},
    {"ps_nmadd", Fp, 4, 31, Ps, 0, PsKnown},
    {"ps_cmpu0", FpCmp, 4, 0, Ps, 0}, {"ps_cmpo0", FpCmp, 4, 32, Ps, 0}, {"ps_cmpu1", FpCmp, 4, 64, Ps, 0},
    {"ps_cmpo1", FpCmp, 4, 96, Ps, 0}, {"ps_neg", Fp10, 4, 40, Ps, 0}, {"ps_mr", Fp10, 4, 72, Ps, 0},
    {"ps_nabs", Fp10, 4, 136, Ps, 0}, {"ps_abs", Fp10, 4, 264, Ps, 0}, {"ps_merge00", Fp10, 4, 528, Ps, 0},
    {"ps_merge01", Fp10, 4, 560, Ps, 0}, {"ps_merge10", Fp10, 4, 592, Ps, 0}, {"ps_merge11", Fp10, 4, 624, Ps, 0},
};

// Equal, two NaNs, or the differences ir_ops.cpp allows around the smallest normal single
bool SameFp(u64 a, u64 b)
{
  if (a == b)
    return true;
  const double x = U2D(a), y = U2D(b);
  if (std::isnan(x) && std::isnan(y))  // (fctiw's integer is the low word of a NaN, which must match)
    return !((a >> 33) == 0xFFF80000u >> 1 && u32(a)) && !((b >> 33) == 0xFFF80000u >> 1 && u32(b));
  return std::fabs(x) <= 1.1754943508222875e-38 && std::fabs(y) <= 1.1754943508222875e-38 && std::signbit(x) == std::signbit(y);
}
// The same for a float stored in memory by psq_st (big endian)
bool SameMemory(const u8* a, const u8* b, bool floats)
{
  if (!std::memcmp(a, b, kSize))
    return true;
  for (u32 i = 0; i < kSize; i += 4)
    if (std::memcmp(a + i, b + i, 4) && !(floats && SameFp(D2U(double(std::bit_cast<float>(Swap(Get<u32>(a + i))))),
                                                          D2U(double(std::bit_cast<float>(Swap(Get<u32>(b + i))))))))
      return false;
  return true;
}
}  // namespace

int main()
{
  int failures = 0, cases = 0, refused = 0;
  auto image = std::make_unique<TestBus>(), bi = std::make_unique<TestBus>(), bt = std::make_unique<TestBus>();
  for (u32 i = 0; i < kSize; i += 4)
    Put(image->mem + i, Swap(Rnd(2) ? std::bit_cast<u32>(float(U2D(FpValue()))) : u32(rng())));
  for (const Form& f : kForms)
  {
    int bad = 0;
    for (int n = 0; n < 4000; n++)
    {
      const bool fast = n & 1, memory = f.kind <= Multi;
      const bool known = f.known && (n & 2);
      Cpu base;
      base.msr = 0x2010;  // FP, DR
      base.fp.msr = base.msr;
      base.hid2 = HID2_PSE | HID2_LSQE;
      for (u32 i = 0; i < 32; i++)
      {
        base.gpr[i] = u32(rng());
        base.ps0[i] = FpValue();
        base.ps1[i] = FpValue();
      }
      for (u32 i = 0; i < 8; i++)
      {
        static const u32 types[] = {0, 0, 4, 5, 6, 7};
        base.gqr[i] = types[Rnd(6)] | Rnd(64) << 8 | types[Rnd(6)] << 16 | Rnd(64) << 24;
      }
      const u32 rd = Rnd(32), rc = Rnd(32);
      u32 ra = 1 + Rnd(31), rb = 1 + Rnd(31);
      u32 w = f.op << 26 | rd << 21;
      if (memory)
      {
        while (ra == rb || ra == rd)  // (update forms with ra = rd are invalid)
          ra = 1 + Rnd(31);
        // the slow path: sometimes outside memory
        u32 ea = kBase + 0x1000 + (Rnd(kSize - 0x2000) & ~(f.align - 1));
        if (!fast && n % 16 == 4)
          ea = 0x90000000u;
        s32 d = 0;
        if (f.kind == D || f.kind == Multi)
          d = s32(Rnd(0x2000)) - 0x1000;
        else if (f.kind == PsqD)
          d = s32(Rnd(0x1000)) - 0x800;
        if (f.kind == Multi)
          while (ra >= rd)  // (lmw must not load its base)
          {
            w = f.op << 26 | (2 + Rnd(30)) << 21;
            ra = 1 + Rnd(RD(w) - 1);
            if (ra < RD(w))
              break;
          }
        base.gpr[ra] = ea - u32(d);
        w |= ra << 16;
        if (f.kind == D || f.kind == Multi)
          w |= u32(d) & 0xFFFF;
        else if (f.kind == PsqD)
          w |= (u32(d) & 0xFFF) | Rnd(16) << 12;
        else
        {
          base.gpr[ra] = ea - base.gpr[rb];
          w |= rb << 11 | f.xo << 1;
          if (f.kind == PsqX)
            w |= Rnd(16) << 7;
        }
      }
      else if (f.kind == Fp)
      {
        w |= ra << 16 | rb << 11 | rc << 6 | f.xo << 1;
        if (known)
          for (u32 k = 0; k < 2; k++)
            base.ps[2 * rc + k] = D2U(double(float(U2D(base.ps[2 * rc + k]))));
      }
      else if (f.kind == Fp10)
        w |= (f.op == 4 && f.xo >= 528 ? ra << 16 : 0) | rb << 11 | f.xo << 1;
      else
        w = f.op << 26 | Rnd(8) << 23 | ra << 16 | rb << 11 | f.xo << 1;

      // psq_st of a value that is no single: the interpreter cuts bits off, translated code rounds (as Dolphin's JITs do)
      if ((f.kind == PsqD || f.kind == PsqX) && fast)
        for (u64& v : base.ps)
          v = D2U(double(float(U2D(v))));

      std::memcpy(bi->mem, image->mem, kSize);
      std::memcpy(bt->mem, image->mem, kSize);
      Cpu ci = base;
      Interp in(ci, *bi);
      const bool ok_i = in.Exec(kBase, w);

      // as translated code does it: with the local register file
      Rt rt(*bt, nullptr, 0);
      rt.nothrow = true;
      rt.c = base;
      if (fast)  // (translated code reads mem_base[address]; MEM2 is not used)
        rt.SetRam(bt->mem, kSize, bt->mem, 0, true, reinterpret_cast<u8*>(reinterpret_cast<uintptr_t>(bt->mem) - kBase));
      rt.downcount = 1000;
      Regs regs{};
      phr_sync_in(&rt, &regs, ~0u);
      (known ? f.known : f.fn)(&rt, &regs, w);
      const bool ok_t = !rt.aborted;
      phr_sync_out(&rt, &regs, ~0ull >> 20, ~0u);

      cases++;
      refused += !ok_i;
      bool same = ok_i == ok_t;
      if (ok_i && ok_t)
      {
        // (quantized values are integers: exact)
        const u32 gqr = base.gqr[(w >> (f.kind == PsqD ? 12 : 7)) & 7];
        same = SameMemory(bi->mem, bt->mem, (f.kind == PsqD || f.kind == PsqX) && !(gqr & 7)) &&
               !std::memcmp(ci.gpr, rt.c.gpr, sizeof ci.gpr) && ci.CR() == rt.c.CR() && ci.xer_ca == rt.c.xer_ca &&
               (!fast || rt.downcount == 1000);
        for (u32 i = 0; i < 64; i++)
          same = same && SameFp(ci.ps[i], rt.c.ps[i]);
      }
      if (!same && bad++ < 3)
      {
        std::printf("FAIL %s %08x (%s%s): interpreter %s%s, translated %s%s\n", f.name, w, fast ? "fast" : "slow",
                    known ? ", known single" : "", ok_i ? "ok" : "failed: ", ok_i ? "" : in.error.c_str(),
                    ok_t ? "ok" : "failed: ", ok_t ? "" : rt.error.c_str());
        for (u32 i = 0; i < 64; i++)
          if (!SameFp(ci.ps[i], rt.c.ps[i]))
            std::printf("  f%u.%u %016llx, translated %016llx\n", i / 2, i & 1, (unsigned long long)ci.ps[i],
                        (unsigned long long)rt.c.ps[i]);
        if (!memory)
          for (u32 i : {ra, rb, rc})
            std::printf("  operand f%u = %016llx %016llx\n", i, (unsigned long long)base.ps0[i], (unsigned long long)base.ps1[i]);
        if (ci.CR() != rt.c.CR())
          std::printf("  cr %08x, translated %08x\n", ci.CR(), rt.c.CR());
      }
    }
    if (bad)
      std::printf("%s: %d of 4000 differ\n", f.name, bad);
    failures += bad;
  }
  std::printf("%zu forms: %d/%d match the interpreter (%d refused by both)\n", std::size(kForms), cases - failures, cases, refused);
  return failures ? 1 : 0;
}
