// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: reference Gekko interpreter for the replay runner. Semantics follow Dolphin's interpreter
// (53f53e0f), including FPSCR side effects, so replays of recorded vectors must match exactly.
#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>

#include "ppc_fp.h"

// Forced inline in code compiled to bitcode for the JIT (whose pipeline runs only the always-inline pass):
// small runtime accessors such as Rt::R32 must not stay calls in translated code
#if defined(__clang__)
#define PRV_INLINE inline __attribute__((always_inline))
#else
#define PRV_INLINE inline
#endif

#ifndef PRV_API
#if defined(PRV_IR) && defined(_MSC_VER) && !defined(__clang__)
#define PRV_API __declspec(dllexport)  // see rt.h
#else
#define PRV_API
#endif
#endif

namespace ppc
{
constexpr u32 HID2_LSQE = 0x80000000u, HID2_PSE = 0x20000000u, HID2_LCE = 0x10000000u;

// The condition register, one 64-bit value per field, as Dolphin has it (PowerPC/ConditionRegister.h) except for SO:
//   EQ: the low 32 bits are 0; GT: > 0 as s64; LT: bit 62; SO: bit 59 differs from bit 62 (Dolphin: bit 59 is set)
// so a compare is a 64-bit subtraction and a result's sign extension is its CR0 (SO clear).
constexpr u64 CrField(u32 v)  // from LT 8, GT 4, EQ 2, SO 1
{
  return 0x100000000ull | u64((v ^ (v >> 3)) & 1) << 59 | u64(!(v & 2)) | u64(!(v & 4)) << 63 | u64((v >> 3) & 1) << 62;
}
constexpr bool CrBit(u64 f, u32 b)  // b: 0 LT, 1 GT, 2 EQ, 3 SO
{
  return b == 0 ? (f >> 62) & 1 : b == 1 ? s64(f) > 0 : b == 2 ? u32(f) == 0 : ((f >> 59) ^ (f >> 62)) & 1;
}
constexpr u32 CrNibble(u64 f)
{
  return u32(CrBit(f, 0)) << 3 | u32(CrBit(f, 1)) << 2 | u32(CrBit(f, 2)) << 1 | u32(CrBit(f, 3));
}

// One half (L = 0: ps0, 1: ps1) of the paired registers, which are stored as pairs
template <int L>
struct PsHalf
{
  u64 v[64];
  u64& operator[](size_t i) { return v[2 * i + L]; }
  const u64& operator[](size_t i) const { return v[2 * i + L]; }
};

struct Cpu
{
  u32 pc = 0;
  u32 gpr[32]{};
  union
  {
    u64 ps[64]{};  // f0.ps0, f0.ps1, f1.ps0, ...
    PsHalf<0> ps0;
    PsHalf<1> ps1;
  };
  u64 crf[8] = {CrField(0), CrField(0), CrField(0), CrField(0), CrField(0), CrField(0), CrField(0), CrField(0)};
  u32 lr = 0, ctr = 0, msr = 0, hid2 = 0;
  u32 gqr[8]{};
  u32 srr0 = 0, srr1 = 0;  // hosted runtime only (Rt::Exec, kept in step with the host); the replay: other_spr
  u8 xer_ca = 0, xer_so_ov = 0;
  u16 xer_stringctrl = 0;
  FPState fp;
  bool reserve = false;
  u32 reserve_addr = 0;
  // SPRs not in the vector state: valid only after the code writes them
  std::unordered_map<u32, u32> other_spr;

  u32 GetXER() const { return xer_stringctrl | (u32(xer_ca) << 29) | (u32(xer_so_ov) << 30); }
  void SetXER(u32 x)
  {
    xer_stringctrl = u16((x & 0x7F) + (((x >> 8) & 0xFF) << 8));
    xer_ca = (x >> 29) & 1;
    xer_so_ov = u8((((x >> 31) & 1) << 1) | ((x >> 30) & 1));
  }
  u32 SO() const { return xer_so_ov >> 1; }
  void SetOV(bool v)
  {
    xer_so_ov = u8((xer_so_ov & 0xFE) | (v ? 1 : 0));
    if (v)
      xer_so_ov |= 2;
  }
  void SetCRField(u32 f, u32 v) { crf[f] = CrField(v); }
  u32 GetCRField(u32 f) const { return CrNibble(crf[f]); }
  u32 CR() const
  {
    u32 v = 0;
    for (u32 f = 0; f < 8; f++)
      v = v << 4 | GetCRField(f);
    return v;
  }
  void SetCR(u32 v)
  {
    for (u32 f = 0; f < 8; f++)
      SetCRField(f, v >> (28 - 4 * f));
  }
};

// Memory seen by the interpreter. Returns false on an access the replay cannot satisfy.
class Bus
{
public:
  virtual ~Bus() = default;
  virtual bool Read(u32 addr, u32 size, u64* value) = 0;   // size 1, 2, 4, 8; big-endian value
  virtual bool Write(u32 addr, u32 size, u64 value) = 0;
  virtual bool Fetch(u32 addr, u32* inst) = 0;
  virtual bool ZeroLine(u32 addr) = 0;                      // dcbz: 32 bytes at addr & ~31
  virtual bool LcDma(bool to_memory, u32 mem, u32 cache, u32 bytes) = 0;
  // mftb / mfspr / mtspr of an SPR outside the vector state (vector format 2): reads take the recorded
  // value, writes are checked against it
  virtual bool Spr(bool write, u32 spr, u32* value) = 0;
};

enum class Stop
{
  None,
  Error,  // see Interp::error
};

class Interp
{
public:
  Interp(Cpu& cpu, Bus& bus) : c(cpu), m(bus) {}
  // Executes one instruction at c.pc. Returns false and sets `error` when it cannot.
  bool Step();
  // Executes `word` as if fetched from `pc` (the AOT code's fallback for instructions it does not translate).
  bool Exec(u32 pc, u32 word);
  std::string error;
  u64 executed = 0;
  bool spr_log = false;  // the vectors log SPR accesses outside the state (format version 2)
  // Format 1 only: an SPR outside the state was written; its value cannot be checked, so the replay
  // must not count the vector as a pass
  bool unchecked_spr_write = false;
  // psq_l / psq_st body (quantized load/store of ps0/ps1); used by translated code too
  PRV_API bool Psq(bool load, u32 ea, u32 rd, u32 w, u32 i);

private:
  Cpu& c;
  Bus& m;
  u32 inst = 0;
  bool Fail(const std::string& why);
  bool Ld(u32 a, u32 size, u64* v);
  bool St(u32 a, u32 size, u64 v);
  void CR0(u32 v);
  bool Branch();
  bool Op31();
  bool Op19();
  bool Op59();
  bool Op63();
  bool Op4();
  bool FpOp(u32 x5, bool single);
  void FPSCRUpdated();
};
}  // namespace ppc
