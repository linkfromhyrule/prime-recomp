// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: instruction semantics for LLVM-compiled code (tools/recomp/ppc2ll.py emits LLVM IR that calls
// these). Compiled once by clang to bitcode (runner/build_ir.cmd) and linked into every generated module,
// where each call inlines with a constant instruction word and folds to the few operations it does.
//
// Register file: each translated function keeps the guest registers in a local `Regs` (an alloca in the IR, never
// passed to anything that is not inlined), which LLVM promotes to SSA values. The translator stores the registers it
// may have changed back to the CPU state (phr_sync_out) before anything outside the function can look at them (calls,
// Run, the interpreter, returns) and reloads them afterwards (phr_sync_in). GQRs, FPSCR and the rest of XER stay in the
// CPU state. Helpers must not index Regs with a non-constant (after inlining) index, or the alloca cannot be promoted.
//
// The integer semantics are the reference's (interp.cpp). Floating point computes the same values, with Dolphin's JIT
// as the model where exactness costs a lot and games never see it: the status bits of FPSCR (FPRF, FI, FR, the sticky
// exceptions) are not kept, NaN results are the host's, and results just below the smallest normal single may round up to
// it. No C++ exceptions: the runtime runs in nothrow mode. The app ships this file's bitcode, built for the device.
#include <bit>

#include "ppc_ops.h"
#include "rt.h"

#define PHR extern "C" __attribute__((always_inline))

using namespace ppc;

typedef double v2d __attribute__((vector_size(16)));
typedef u64 v2u __attribute__((vector_size(16)));
typedef float v2f __attribute__((vector_size(8)));
typedef u8 v8b __attribute__((vector_size(8)));

struct Regs
{
  u64 crf[8];       // CR, as Cpu::crf
  double p[32][2];  // FPRs: ps0, ps1
  u8* base;         // Rt::mem_base
  u32 g[32];
  // Neighbours here are not neighbours in the CPU state: clang would copy them as one vector, and the pair would stay one
  u32 lr, ca, ctr;
  u32 so_ov;   // XER SO and OV (Cpu::xer_so_ov)
  u32 tag;     // Rt::mem_tag
  u32 ret_lr;  // where this function returns: LR and (ret_sp) r1 at its entry, or the resumed frame's
  u32 msr;     // Cpu::msr
  u32 ret_sp;
  int dc;      // Rt::downcount
};
static_assert(sizeof(Regs) == 94 * 8, "ppc2ll allocates [94 x i64]");
// sync mask bits: 0-31 GPRs, 32-39 CR fields, then these (ppc2ll uses the same numbers); FPRs have their own mask
constexpr u64 kLR = 1ull << 40, kCTR = 1ull << 41, kCA = 1ull << 42, kSO = 1ull << 43;

// The host stack pointer (clang before 22, as in NDK r29, has no __builtin_stack_address)
#if __has_builtin(__builtin_stack_address)
#define PHR_HOST_SP() reinterpret_cast<uintptr_t>(__builtin_stack_address())
#elif defined(__aarch64__)
register uintptr_t phr_host_sp asm("sp");
#define PHR_HOST_SP() phr_host_sp
#else
#define PHR_HOST_SP() reinterpret_cast<uintptr_t>(__builtin_frame_address(0))
#endif

namespace
{
PPC_INLINE u32 RD(u32 w) { return (w >> 21) & 31; }
PPC_INLINE u32 RA(u32 w) { return (w >> 16) & 31; }
PPC_INLINE u32 RB(u32 w) { return (w >> 11) & 31; }
PPC_INLINE u32 SIMM(u32 w) { return u32(s32(s16(u16(w)))); }
PPC_INLINE u32 UIMM(u32 w) { return w & 0xFFFF; }
PPC_INLINE bool RC(u32 w) { return (w & 1) != 0; }
PPC_INLINE u32 OP(u32 w) { return w >> 26; }
PPC_INLINE u32 X10(u32 w) { return (w >> 1) & 0x3FF; }
PPC_INLINE u32 CRFD(u32 w) { return (w >> 23) & 7; }
PPC_INLINE u32 RC5(u32 w) { return (w >> 6) & 31; }
PPC_INLINE u32 Mask(u32 mb, u32 me)
{
  const u32 a = 0xFFFFFFFFu >> mb;
  const u32 b = me == 31 ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> (me + 1));
  return mb <= me ? (a & b) : (a | b);
}
// Calls on paths that are (almost) never taken: the callee keeps the registers, so the code around stays as it is
// (x86-64: the integer ones only; preserve_all does not save xmm16-31, which code for AVX-512 uses)
#ifdef __aarch64__
#define PHR_COLD extern "C" __attribute__((noinline, cold, preserve_all))
#else
#define PHR_COLD extern "C" __attribute__((noinline, cold, preserve_most))
#endif

// Guest memory (Rt::SetRam): address b + disp. Only b is tested, so accesses through one pointer share the test; a
// displacement is at most 32 KB, and nothing but RAM is that close to RAM. A miss goes to the runtime with the cycles
// left, which a device may cut short.
PHR_COLD u64 phr_slow_read(Rt* rt, u32 a, u32 size, int dc)
{
  rt->downcount = dc;
  return rt->RdSlow(a, size);
}
PHR_COLD void phr_slow_write(Rt* rt, u32 a, u32 size, u64 v, int dc)
{
  rt->downcount = dc;
  rt->WrSlow(a, size, v);
}
PPC_INLINE bool InRam(const Regs* r, u32 b) { return (b & Rt::kTagMask) == r->tag; }
PPC_INLINE u8* Host(const Regs* r, u32 b, u32 disp) { return r->base + u64(b) + s64(s32(disp)); }
template <typename T>
PPC_INLINE T Get(const u8* p)
{
  T v;
  __builtin_memcpy(&v, p, sizeof(T));
  return v;
}
template <typename T>
PPC_INLINE void Put(u8* p, T v)
{
  __builtin_memcpy(p, &v, sizeof(T));
}
template <typename T>
PPC_INLINE T Swap(T v)
{
  if constexpr (sizeof(T) == 1)
    return v;
  else if constexpr (sizeof(T) == 2)
    return __builtin_bswap16(v);
  else if constexpr (sizeof(T) == 4)
    return __builtin_bswap32(v);
  else
    return __builtin_bswap64(v);
}
template <typename T>
PPC_INLINE T Rd(Rt* rt, Regs* r, u32 b, u32 disp, u32 flag = 0)
{
  if (PRV_LIKELY(InRam(r, b)))
    return Swap(Get<T>(Host(r, b, disp)));
  const T v = T(phr_slow_read(rt, b + disp, sizeof(T) | flag, r->dc));
  r->dc = rt->downcount;
  return v;
}
template <typename T>
PPC_INLINE void Wr(Rt* rt, Regs* r, u32 b, u32 disp, T v, u32 flag = 0)
{
  if (PRV_LIKELY(InRam(r, b)))
    return Put<T>(Host(r, b, disp), Swap(v));
  phr_slow_write(rt, b + disp, sizeof(T) | flag, v, r->dc);
  r->dc = rt->downcount;
}

PPC_INLINE u32 Ra0(Regs* r, u32 w) { return RA(w) ? r->g[RA(w)] : 0; }
PPC_INLINE u32 EaX(Regs* r, u32 w) { return Ra0(r, w) + r->g[RB(w)]; }

// CR fields from compares (CrField's format). SO is not copied in from XER: no game code sets it, and Dolphin's JIT
// does not either.
PPC_INLINE void CR0(Regs* r, u32 v) { r->crf[0] = u64(s64(s32(v))); }
PPC_INLINE void Cmp(Regs* r, u32 f, u32 a, u32 b) { r->crf[f] = u64(s64(s32(a)) - s64(s32(b))); }
PPC_INLINE void Cmpl(Regs* r, u32 f, u32 a, u32 b) { r->crf[f] = u64(a) - u64(b); }
PPC_INLINE bool GetCrBit(const Regs* r, u32 n) { return CrBit(r->crf[n >> 2], n & 3); }
}  // namespace

// ---------------------------------------------------------------- register file and control flow
#define ALL32(X) \
  X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15) X(16) X(17) X(18) X(19) \
  X(20) X(21) X(22) X(23) X(24) X(25) X(26) X(27) X(28) X(29) X(30) X(31)
#define ALL8(X) X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7)
PHR void phr_sync_out(Rt* rt, Regs* r, u64 mask, u32 fpr)
{
  Cpu& c = rt->c;
#define OUT_G(i) \
  if (mask & (1ull << i)) \
    c.gpr[i] = r->g[i];
#define OUT_F(i) \
  if (fpr & (1u << i)) \
  { \
    c.ps[2 * i] = D2U(r->p[i][0]); \
    c.ps[2 * i + 1] = D2U(r->p[i][1]); \
  }
#define OUT_CR(i) \
  if (mask & (1ull << (32 + i))) \
    c.crf[i] = r->crf[i];
  ALL32(OUT_G)
  ALL32(OUT_F)
  ALL8(OUT_CR)
#undef OUT_G
#undef OUT_F
#undef OUT_CR
  if (mask & kLR)
    c.lr = r->lr;
  if (mask & kCTR)
    c.ctr = r->ctr;
  if (mask & kCA)
    c.xer_ca = u8(r->ca);
  if (mask & kSO)
    c.xer_so_ov = u8(r->so_ov);
  rt->downcount = r->dc;
}
// Everything but the FPRs outside `fpr` (the ones the function uses)
PHR void phr_sync_in(Rt* rt, Regs* r, u32 fpr)
{
  Cpu& c = rt->c;
#define IN_G(i) r->g[i] = c.gpr[i];
#define IN_F(i) \
  if (fpr & (1u << i)) \
  { \
    r->p[i][0] = U2D(c.ps[2 * i]); \
    r->p[i][1] = U2D(c.ps[2 * i + 1]); \
  }
#define IN_CR(i) r->crf[i] = c.crf[i];
  ALL32(IN_G)
  ALL32(IN_F)
  ALL8(IN_CR)
#undef IN_G
#undef IN_F
#undef IN_CR
  r->lr = c.lr;
  r->ctr = c.ctr;
  r->ca = c.xer_ca;
  r->so_ov = c.xer_so_ov;
  r->tag = rt->mem_tag;
  r->base = rt->mem_base;
  r->msr = c.msr;
  r->dc = rt->downcount;
}

PHR void phr_set_lr(Regs* r, u32 v) { r->lr = v; }
// After a call: is execution at v, the return address? (An aborted call normally is not; if it is, the state is right and
// the next service point leaves.) After Service and Exec: phr_back, which also sees an abort.
PHR bool phr_pc_is(Rt* rt, u32 v) { return rt->c.pc == v; }
PHR bool phr_back(Rt* rt, u32 v) { return !rt->aborted && rt->c.pc == v; }
// Timing: a basic block starts (n instructions; ppc2ll block_lengths)
PHR void phr_charge(Regs* r, u32 n) { r->dc -= int(n); }
// Backward branch: false = the cycles are used up, a service point
PHR bool phr_tick(Regs* r) { return r->dc > 0; }
// MSR.FP: natively translated FP instructions need it (else Run takes over: the interpreter raises FPU unavailable)
PHR bool phr_fp_ok(Regs* r) { return (r->msr & 0x2000u) != 0; }
// The rest runs with the register file synced out: on the CPU state
PHR void phr_service(Rt* rt, u32 pc) { rt->Service(pc); }
PHR void phr_exec(Rt* rt, u32 pc, u32 w) { rt->Exec(pc, w); }
PHR void phr_run(Rt* rt, Regs* r) { rt->Run(r->ret_lr, r->ret_sp); }  // finish this function from c.pc
PHR void phr_blr(Rt* rt, Regs* r) { rt->c.pc = r->lr & ~3u; }

// Function entry (Rt::gate): false = ask phr_enter_slow, which says 0: finish through Run from c.pc, 1: run, 2: resume
// at phr_resume_at
PHR bool phr_enter(Rt* rt, Regs* r, u32 entry)
{
  r->ret_lr = rt->c.lr;
  r->ret_sp = rt->c.gpr[1];
  return !(int(rt->downcount <= rt->gate[Rt::GateHash(entry)]) | int(PHR_HOST_SP() < rt->stack_floor));
}
PHR u32 phr_enter_slow(Rt* rt, Regs* r, u32 entry)
{
  const u32 k = rt->EnterSlow(entry);
  if (k == 2)
  {
    r->ret_lr = rt->resume_lr;
    r->ret_sp = rt->resume_sp;
  }
  return k;
}
PHR u32 phr_resume_at(Rt* rt) { return rt->resume_at; }
// A return address inside the body: has the call ended here (own return, or an enclosing Run's stop)?
PHR bool phr_retpoint(Rt* rt, Regs* r, u32 a)
{
  if (PRV_UNLIKELY((r->ret_lr == a && r->g[1] == r->ret_sp) || (rt->MayStop(a) && rt->InStops(a, r->g[1]))))
  {
    rt->c.pc = a;
    return true;
  }
  return false;
}
PHR void phr_tail(Rt* rt, Regs* r, u32 target)
{
  rt->c.pc = target;
  rt->Run(r->ret_lr, r->ret_sp);
}
// After a tail call made as a direct call (ppc2ll tail): done if the callee returned where this function returns
// (as Run(ret_lr, ret_sp) would stop at once), else on through Run
PHR void phr_tail_end(Rt* rt, Regs* r)
{
  const u32 sp = rt->c.gpr[1];
  if (PRV_UNLIKELY(!(rt->c.pc == r->ret_lr && sp == r->ret_sp) && sp <= r->ret_sp))
    rt->Run(r->ret_lr, r->ret_sp);
}
PHR void phr_tail_ctr(Rt* rt, Regs* r)
{
  rt->c.pc = rt->c.ctr & ~3u;
  rt->Run(r->ret_lr, r->ret_sp);
}
// Calls that go through Run: untranslated target, through LR (blrl), through CTR (bcctrl)
PHR void phr_call_run(Rt* rt, u32 target, u32 ret)
{
  rt->c.lr = ret;
  rt->c.pc = target;
  rt->Run(ret, rt->c.gpr[1]);
}
PHR void phr_call_lr(Rt* rt, u32 ret)
{
  const u32 t = rt->c.lr & ~3u;
  phr_call_run(rt, t, ret);
}
PHR void phr_call_ctr(Rt* rt, u32 ret) { phr_call_run(rt, rt->c.ctr & ~3u, ret); }
// Indirect calls, fast path: the translated function at the target (CTR / LR), which the caller then calls
// directly like a direct call (LR = ret, pc = its entry, both set here); null: the caller goes through Run
// (phr_call_ctr / phr_call_lr, LR untouched)
static PPC_INLINE AotFn FnAt(Rt* rt, u32 target, u32 ret)
{
  const AotFn f = rt->Lookup(target);
  if (f)
  {
    rt->c.lr = ret;
    rt->c.pc = target;
  }
  return f;
}
PHR AotFn phr_fn_ctr(Rt* rt, u32 ret) { return FnAt(rt, rt->c.ctr & ~3u, ret); }
PHR AotFn phr_fn_lr(Rt* rt, u32 ret) { return FnAt(rt, rt->c.lr & ~3u, ret); }
// bctr (no link): the translated function at CTR, called directly by the caller (a tail call; LR unchanged)
PHR AotFn phr_fn_jump_ctr(Rt* rt) { return rt->Lookup(rt->c.ctr & ~3u); }

// bc / bclr condition (decrements CTR when BO says so); bcctr never decrements
PHR bool phr_bc(Regs* r, u32 w)
{
  const u32 bo = RD(w), bi = RA(w);
  bool ok = true;
  if (!(bo & 4))
  {
    r->ctr--;
    ok = (bo & 2) ? r->ctr == 0 : r->ctr != 0;
  }
  if (!(bo & 16))
  {
    const bool bit = GetCrBit(r, bi);
    ok = ok & ((bo & 8) ? bit : !bit);
  }
  return ok;
}
PHR bool phr_bcctr_cond(Regs* r, u32 w) { return phr_bc(r, w | (4u << 21)); }

// ---------------------------------------------------------------- integer immediate
PHR void phr_addi(Rt*, Regs* r, u32 w) { r->g[RD(w)] = Ra0(r, w) + SIMM(w); }
PHR void phr_addis(Rt*, Regs* r, u32 w) { r->g[RD(w)] = Ra0(r, w) + (UIMM(w) << 16); }
PHR void phr_mulli(Rt*, Regs* r, u32 w) { r->g[RD(w)] = r->g[RA(w)] * SIMM(w); }
PHR void phr_subfic(Rt*, Regs* r, u32 w)
{
  const u64 r64 = u64(u32(~r->g[RA(w)])) + u64(SIMM(w)) + 1;
  r->g[RD(w)] = u32(r64);
  r->ca = u32(r64 >> 32);
}
PHR void phr_cmpli(Rt* rt, Regs* r, u32 w) { Cmpl(r, CRFD(w), r->g[RA(w)], UIMM(w)); }
PHR void phr_cmpi(Rt* rt, Regs* r, u32 w) { Cmp(r, CRFD(w), r->g[RA(w)], SIMM(w)); }
PHR void phr_addic(Rt* rt, Regs* r, u32 w)  // addic, addic.
{
  const u64 r64 = u64(r->g[RA(w)]) + u64(SIMM(w));
  r->g[RD(w)] = u32(r64);
  r->ca = u32(r64 >> 32);
  if (OP(w) == 13)
    CR0(r, r->g[RD(w)]);
}
PHR void phr_rlwimi(Rt* rt, Regs* r, u32 w)
{
  const u32 m = Mask((w >> 6) & 31, (w >> 1) & 31);
  r->g[RA(w)] = (r->g[RA(w)] & ~m) | (std::rotl(r->g[RD(w)], int(RB(w))) & m);
  if (RC(w))
    CR0(r, r->g[RA(w)]);
}
PHR void phr_rlwinm(Rt* rt, Regs* r, u32 w)
{
  r->g[RA(w)] = std::rotl(r->g[RD(w)], int(RB(w))) & Mask((w >> 6) & 31, (w >> 1) & 31);
  if (RC(w))
    CR0(r, r->g[RA(w)]);
}
PHR void phr_rlwnm(Rt* rt, Regs* r, u32 w)
{
  r->g[RA(w)] = std::rotl(r->g[RD(w)], int(r->g[RB(w)] & 31)) & Mask((w >> 6) & 31, (w >> 1) & 31);
  if (RC(w))
    CR0(r, r->g[RA(w)]);
}
PHR void phr_logi(Rt* rt, Regs* r, u32 w)  // ori oris xori xoris andi. andis.
{
  const u32 op = OP(w), imm = (op & 1) ? UIMM(w) << 16 : UIMM(w), s = r->g[RD(w)];
  u32 v;
  if (op <= 25)
    v = s | imm;
  else if (op <= 27)
    v = s ^ imm;
  else
    v = s & imm;
  r->g[RA(w)] = v;
  if (op >= 28)
    CR0(r, v);
}

// ---------------------------------------------------------------- loads / stores
// (The D-form bodies take the displacement: from the instruction, or run-time in RSO modules, see phr_ld_at)
PPC_INLINE void LdD(Rt* rt, Regs* r, u32 w, u32 disp)  // lwz(u) lbz(u) lhz(u) lha(u)
{
  const u32 op = OP(w), b = Ra0(r, w);
  u32 v;
  if (op <= 33)
    v = Rd<u32>(rt, r, b, disp);
  else if (op <= 35)
    v = Rd<u8>(rt, r, b, disp);
  else if (op <= 41)
    v = Rd<u16>(rt, r, b, disp);
  else
    v = u32(s32(s16(Rd<u16>(rt, r, b, disp))));
  r->g[RD(w)] = v;
  if (op & 1)
    r->g[RA(w)] = b + disp;
}
PHR void phr_ld(Rt* rt, Regs* r, u32 w) { LdD(rt, r, w, SIMM(w)); }
PPC_INLINE void StD(Rt* rt, Regs* r, u32 w, u32 disp)  // stw(u) stb(u) sth(u)
{
  const u32 op = OP(w), b = Ra0(r, w);
  if (op <= 37)
    Wr<u32>(rt, r, b, disp, r->g[RD(w)]);
  else if (op <= 39)
    Wr<u8>(rt, r, b, disp, u8(r->g[RD(w)]));
  else
    Wr<u16>(rt, r, b, disp, u16(r->g[RD(w)]));
  if (op & 1)
    r->g[RA(w)] = b + disp;
}
PHR void phr_st(Rt* rt, Regs* r, u32 w) { StD(rt, r, w, SIMM(w)); }
// lmw / stmw: unrolled with constant register numbers (a loop would index Regs with a variable)
PHR_COLD void phr_slow_multiple(Rt* rt, bool load, u32 ea, u32 rd, int dc)
{
  rt->downcount = dc;
  rt->Multiple(load, ea, rd);
}
PHR void phr_lmw(Rt* rt, Regs* r, u32 w)
{
  const u32 b = Ra0(r, w), d = RD(w);
  if (InRam(r, b))
  {
    const u8* p = Host(r, b, SIMM(w));
#define LMW(i) \
  if (i >= d) \
    r->g[i] = Swap(Get<u32>(p + 4 * int(i - d)));
    ALL32(LMW)
#undef LMW
    return;
  }
  phr_slow_multiple(rt, true, b + SIMM(w), d, r->dc);
  r->dc = rt->downcount;
#define LMW(i) \
  if (i >= d) \
    r->g[i] = rt->c.gpr[i];
  ALL32(LMW)
#undef LMW
}
PHR void phr_stmw(Rt* rt, Regs* r, u32 w)
{
  const u32 b = Ra0(r, w), d = RD(w);
  if (InRam(r, b))
  {
    u8* p = Host(r, b, SIMM(w));
#define STMW(i) \
  if (i >= d) \
    Put<u32>(p + 4 * int(i - d), Swap(r->g[i]));
    ALL32(STMW)
#undef STMW
    return;
  }
#define STMW(i) \
  if (i >= d) \
    rt->c.gpr[i] = r->g[i];  // (a register's place in the CPU state may always hold its value)
  ALL32(STMW)
#undef STMW
  phr_slow_multiple(rt, false, b + SIMM(w), d, r->dc);
  r->dc = rt->downcount;
}

// Single <-> double as lfs / stfs do them: games copy integers through FPRs, so every bit pattern must survive. The host's
// conversion is right except for denormals (ARM flushes them) and signaling NaNs.
PHR_COLD u64 phr_slow_to_double(u32 v) { return ConvertToDouble(v); }
PHR_COLD u32 phr_slow_to_single(u64 v) { return ConvertToSingle(v); }
PPC_INLINE double LoadSingle(u32 v)
{
  const u32 t = v << 1;
  if (PRV_LIKELY(int(t - 0x01000000u <= 0xFE000000u) | int(t == 0)))  // normal or infinite, or zero
    return double(std::bit_cast<float>(v));
  return U2D(phr_slow_to_double(v));
}
PPC_INLINE u32 StoreSingle(double d)
{
  const float f = float(d);
  if (PRV_LIKELY(double(f) == d))
    return std::bit_cast<u32>(f);
  return phr_slow_to_single(D2U(d));
}
PPC_INLINE void FpLoadStore(Rt* rt, Regs* r, u32 op, u32 b, u32 disp, u32 d)
{
  switch (op & ~1u)
  {
  case 48: r->p[d][0] = r->p[d][1] = LoadSingle(Rd<u32>(rt, r, b, disp, Rt::kFpAccess)); break;
  case 50: r->p[d][0] = U2D(Rd<u64>(rt, r, b, disp, Rt::kFpAccess)); break;
  case 52: Wr<u32>(rt, r, b, disp, StoreSingle(r->p[d][0]), Rt::kFpAccess); break;
  default: Wr<u64>(rt, r, b, disp, D2U(r->p[d][0]), Rt::kFpAccess); break;
  }
}
PPC_INLINE void FplsD(Rt* rt, Regs* r, u32 w, u32 disp)  // lfs(u) lfd(u) stfs(u) stfd(u)
{
  const u32 op = OP(w), b = Ra0(r, w);
  FpLoadStore(rt, r, op, b, disp, RD(w));
  if (op & 1)
    r->g[RA(w)] = b + disp;
}
PHR void phr_fpls_d(Rt* rt, Regs* r, u32 w) { FplsD(rt, r, w, SIMM(w)); }

// ---- RSO modules (translator/rso.h): the game decides where a module and its .bss are. Translated module code adds
// Rt::mod to its link addresses, and an instruction whose immediate is part of a symbol's address (relocations
// ADDR16_HA / ADDR16_LO) takes the address s as it is now instead of the immediate in w.
PHR u32 phr_mod(Rt* rt, u32 i) { return rt->mod[i]; }
PHR void phr_addis_at(Rt*, Regs* r, u32 w, u32 s) { r->g[RD(w)] = Ra0(r, w) + ((s + 0x8000) & 0xFFFF0000); }
PHR void phr_addi_at(Rt*, Regs* r, u32 w, u32 s) { r->g[RD(w)] = Ra0(r, w) + SIMM(s); }
PHR void phr_ld_at(Rt* rt, Regs* r, u32 w, u32 s) { LdD(rt, r, w, SIMM(s)); }
PHR void phr_st_at(Rt* rt, Regs* r, u32 w, u32 s) { StD(rt, r, w, SIMM(s)); }
PHR void phr_fpls_d_at(Rt* rt, Regs* r, u32 w, u32 s) { FplsD(rt, r, w, SIMM(s)); }

PHR void phr_fpls_x(Rt* rt, Regs* r, u32 w)  // lfsx(u) lfdx(u) stfsx(u) stfdx(u) stfiwx
{
  const u32 x = X10(w), ea = EaX(r, w);
  if (x == 983)  // stfiwx: the low word of ps0, unconverted
    return Wr<u32>(rt, r, ea, 0, u32(D2U(r->p[RD(w)][0])), Rt::kFpAccess);
  const u32 op = x == 535 ? 48 : x == 567 ? 49 : x == 599 ? 50 : x == 631 ? 51 :
                 x == 663 ? 52 : x == 695 ? 53 : x == 727 ? 54 : 55;
  FpLoadStore(rt, r, op, ea, 0, RD(w));
  if (op & 1)
    r->g[RA(w)] = ea;
}

// psq_l / psq_st: pairs of floats (GQR type 0) here, the quantized types in a function per module, invalid types and
// disabled paired singles in Rt::Psq. Same results as Interp::Psq except for denormals and signaling NaNs, which
// paired singles do not preserve anyway, and stores of doubles that are no singles: rounded here, as Dolphin's JITs do.
PPC_INLINE v2d LoadPair(const u8* p)
{
  const v8b x = Get<v8b>(p);
  return __builtin_convertvector((v2f)__builtin_shufflevector(x, x, 3, 2, 1, 0, 7, 6, 5, 4), v2d);
}
PPC_INLINE void StorePair(u8* p, v2d v)
{
  const v8b x = (v8b)__builtin_convertvector(v, v2f);
  Put<v8b>(p, __builtin_shufflevector(x, x, 3, 2, 1, 0, 7, 6, 5, 4));
}
enum : u32  // flags for PsqLoadAny / PsqStoreAny, above the register number and GQR index
{
  kPsqOne = 1u << 8,   // W: one value
  kPsqLsqe = 1u << 9,  // needs HID2.LSQE
};
PPC_INLINE u64 QuantRead(Rt* rt, u32 a, u32 size)
{
  if ((a & Rt::kTagMask) != rt->mem_tag)
    return rt->RdSlow(a, size);
  const u8* p = rt->mem_base + a;
  return size == 1 ? *p : size == 2 ? Swap(Get<u16>(p)) : size == 4 ? Swap(Get<u32>(p)) : Swap(Get<u64>(p));
}
PPC_INLINE void QuantWrite(Rt* rt, u32 a, u32 size, u64 v)
{
  if ((a & Rt::kTagMask) != rt->mem_tag)
    return rt->WrSlow(a, size, v);
  u8* p = rt->mem_base + a;
  if (size == 1)
    *p = u8(v);
  else if (size == 2)
    Put(p, Swap(u16(v)));
  else if (size == 4)
    Put(p, Swap(u32(v)));
  else
    Put(p, Swap(v));
}
PPC_INLINE bool PsqOff(Rt* rt, u32 type, u32 k)
{
  return !(rt->c.hid2 & HID2_PSE) || ((k & kPsqLsqe) && !(rt->c.hid2 & HID2_LSQE)) || (type != 0 && type < 4);
}
static __attribute__((noinline)) v2d PsqLoadAny(Rt* rt, u32 ea, u32 k, int dc)  // k: rd | index << 5 | flags
{
  rt->downcount = dc;
  Cpu& c = rt->c;
  const u32 rd = k & 31, idx = (k >> 5) & 7, gqr = c.gqr[idx], type = (gqr >> 16) & 7;
  const bool one = k & kPsqOne;
  if (PRV_UNLIKELY(PsqOff(rt, type, k)))
  {
    rt->Psq(true, ea, rd, one, idx, k & kPsqLsqe);
    return v2d{U2D(c.ps0[rd]), U2D(c.ps1[rd])};
  }
  if (type == 0)
  {
    if (one)
      return v2d{U2D(ConvertToDouble(u32(QuantRead(rt, ea, 4)))), 1.0};
    const u64 v = QuantRead(rt, ea, 8);
    return v2d{U2D(ConvertToDouble(u32(v >> 32))), U2D(ConvertToDouble(u32(v)))};
  }
  const u32 size = (type & 1) ? 2 : 1;
  const u32 v = u32(QuantRead(rt, ea, one ? size : 2 * size));
  const s32 hi = one ? s32(v) : s32(v >> (8 * size)), lo = s32(v);
  const float scale = DequantizeScale((gqr >> 24) & 0x3F);
  auto conv = [&](s32 x) -> double {
    const s32 i = type == 4 ? s32(u8(x)) : type == 5 ? s32(u16(x)) : type == 6 ? s32(s8(x)) : s32(s16(x));
    return float(i) * scale;
  };
  return v2d{conv(hi), one ? 1.0 : conv(lo)};
}
static __attribute__((noinline)) void PsqStoreAny(Rt* rt, u32 ea, u32 k, double p0, double p1, int dc)
{
  rt->downcount = dc;
  Cpu& c = rt->c;
  const u32 rd = k & 31, idx = (k >> 5) & 7, gqr = c.gqr[idx], type = gqr & 7, scale = (gqr >> 8) & 0x3F;
  const bool one = k & kPsqOne;
  if (PRV_UNLIKELY(PsqOff(rt, type, k)))
  {
    c.ps0[rd] = D2U(p0);
    c.ps1[rd] = D2U(p1);
    return rt->Psq(false, ea, rd, one, idx, k & kPsqLsqe);
  }
  if (type == 0)
  {
    const u32 a = ConvertToSingleFTZ(D2U(p0));
    return one ? QuantWrite(rt, ea, 4, a) : QuantWrite(rt, ea, 8, u64(a) << 32 | ConvertToSingleFTZ(D2U(p1)));
  }
  auto q = [&](double p) -> u32 {
    switch (type)
    {
    case 4: return u8(ScaleAndClamp<u8>(p, scale));
    case 5: return u16(ScaleAndClamp<u16>(p, scale));
    case 6: return u8(ScaleAndClamp<s8>(p, scale));
    default: return u16(ScaleAndClamp<s16>(p, scale));
    }
  };
  const u32 size = (type & 1) ? 2 : 1;
  const u32 a = q(p0);
  if (one)
    QuantWrite(rt, ea, size, a);
  else
    QuantWrite(rt, ea, 2 * size, a << (8 * size) | q(p1));
}
PPC_INLINE void PsqOp(Rt* rt, Regs* r, bool load, u32 b, u32 disp, u32 rd, bool one, u32 idx, bool lsqe)
{
  const bool floats = !(rt->c.gqr[idx] & (load ? 0x70000u : 7u));
  const u32 k = rd | idx << 5 | (one ? u32(kPsqOne) : 0) | (lsqe ? u32(kPsqLsqe) : 0);
  if (PRV_LIKELY(int(floats) & int(InRam(r, b))))
  {
    u8* p = Host(r, b, disp);
    if (load && one)
    {
      r->p[rd][0] = double(std::bit_cast<float>(Swap(Get<u32>(p))));
      r->p[rd][1] = 1.0;
    }
    else if (load)
    {
      const v2d v = LoadPair(p);
      r->p[rd][0] = v[0];
      r->p[rd][1] = v[1];
    }
    else if (one)
      Put(p, Swap(std::bit_cast<u32>(float(r->p[rd][0]))));
    else
      StorePair(p, v2d{r->p[rd][0], r->p[rd][1]});
    return;
  }
  if (load)
  {
    const v2d v = PsqLoadAny(rt, b + disp, k, r->dc);
    r->p[rd][0] = v[0];
    r->p[rd][1] = v[1];
  }
  else
    PsqStoreAny(rt, b + disp, k, r->p[rd][0], r->p[rd][1], r->dc);
  r->dc = rt->downcount;
}

PHR void phr_psq_d(Rt* rt, Regs* r, u32 w)  // psq_l psq_lu psq_st psq_stu
{
  const u32 op = OP(w), b = Ra0(r, w);
  const u32 d12 = u32(s32((w & 0xFFF) ^ 0x800) - 0x800);
  PsqOp(rt, r, op <= 57, b, d12, RD(w), (w >> 15) & 1, (w >> 12) & 7, true);
  if (op & 1)
    r->g[RA(w)] = b + d12;
}
PHR void phr_psq_x(Rt* rt, Regs* r, u32 w)  // psq_lx psq_stx psq_lux psq_stux
{
  const u32 x6 = X10(w) & 63, ea = EaX(r, w);
  PsqOp(rt, r, x6 == 6 || x6 == 38, ea, 0, RD(w), (w >> 10) & 1, (w >> 7) & 7, false);
  if (x6 >= 38)
    r->g[RA(w)] = ea;
}
PHR void phr_ldx(Rt* rt, Regs* r, u32 w)  // lwzx(u) lbzx(u) lhzx(u) lhax(u)
{
  const u32 x = X10(w), ea = EaX(r, w);
  u32 v;
  if (x == 23 || x == 55)
    v = Rd<u32>(rt, r, ea, 0);
  else if (x == 87 || x == 119)
    v = Rd<u8>(rt, r, ea, 0);
  else if (x == 279 || x == 311)
    v = Rd<u16>(rt, r, ea, 0);
  else
    v = u32(s32(s16(Rd<u16>(rt, r, ea, 0))));
  r->g[RD(w)] = v;
  if (x == 55 || x == 119 || x == 311 || x == 375)
    r->g[RA(w)] = ea;
}
PHR void phr_stx(Rt* rt, Regs* r, u32 w)  // stwx(u) stbx(u) sthx(u)
{
  const u32 x = X10(w), ea = EaX(r, w);
  if (x == 151 || x == 183)
    Wr<u32>(rt, r, ea, 0, r->g[RD(w)]);
  else if (x == 215 || x == 247)
    Wr<u8>(rt, r, ea, 0, u8(r->g[RD(w)]));
  else
    Wr<u16>(rt, r, ea, 0, u16(r->g[RD(w)]));
  if (x == 183 || x == 247 || x == 439)
    r->g[RA(w)] = ea;
}
PHR_COLD void phr_slow_dcbz(Rt* rt, u32 a, int dc)
{
  rt->downcount = dc;
  rt->ZeroLine(a);
}
PHR void phr_dcbz(Rt* rt, Regs* r, u32 w)
{
  const u32 a = EaX(r, w) & ~31u;
  if (InRam(r, a))
  {
    __builtin_memset(Host(r, a, 0), 0, 32);
    return;
  }
  phr_slow_dcbz(rt, a, r->dc);
  r->dc = rt->downcount;
}

// ---------------------------------------------------------------- floating point / paired singles
// Arithmetic on both halves at once (v2d) or on one value (double), the same code
namespace
{
template <typename T>
PPC_INLINE T ToSingle(T x)
{
  if constexpr (sizeof(T) == 8)
    return double(float(x));
  else
    return __builtin_convertvector(__builtin_convertvector(x, v2f), v2d);
}
// Single multiplications round the second operand to 25 bits first (Force25Bit, without its case for denormal
// doubles), in a vector register also for one value. Skipped when it is known to be a single (ppc2ll's dataflow).
PPC_INLINE v2d Round25(v2d x)
{
  const v2u u = (v2u)x;
  return (v2d)((u & 0xFFFFFFFFF8000000ULL) + (u & 0x8000000ULL));
}
PPC_INLINE double Round25(double x) { return Round25(v2d{x, 0.0})[0]; }

// a * c + b rounded to double and then to single is wrong when the double lies exactly halfway between two singles but the
// exact result does not: move it off the middle (NI_madd_msub)
PHR_COLD double phr_off_middle(double a, double c, double b, double v)
{
  const double a_prime = b - v;
  const double b_prime = v + a_prime;
  const double delta_a = std::fma(a, c, a_prime);
  const double delta_b = b - b_prime;
  const double error = delta_a + delta_b;
  if (error == 0.0)
    return v;
  return U2D(D2U(v) + ((error > 0.0) == (v > 0.0) ? 1 : -1));
}
PPC_INLINE double MaddS(double a, double c, double b)
{
  double v = std::fma(a, c, b);
  if (PRV_UNLIKELY((D2U(v) & 0x1FFFFFFF) == 0x10000000))
    v = phr_off_middle(a, c, b, v);
  return double(float(v));
}
PPC_INLINE v2d MaddS(v2d a, v2d c, v2d b)
{
  v2d v = __builtin_elementwise_fma(a, c, b);
  const v2u mid = (v2u)(((v2u)v & 0x1FFFFFFFULL) == 0x10000000ULL);
  if (PRV_UNLIKELY((mid[0] | mid[1]) != 0))
  {
    if (mid[0])
      v[0] = phr_off_middle(a[0], c[0], b[0], v[0]);
    if (mid[1])
      v[1] = phr_off_middle(a[1], c[1], b[1], v[1]);
  }
  return ToSingle(v);
}
__attribute__((noinline)) double Reciprocal(double x) { return ApproximateReciprocal(x); }
__attribute__((noinline)) double RecipSqrt(double x) { return ApproximateReciprocalSquareRoot(x); }

PPC_INLINE void FCmp(Regs* r, u32 f, double a, double b)
{
  r->crf[f] = a < b ? CrField(8) : a > b ? CrField(4) : a == b ? CrField(2) : CrField(1);
}
PPC_INLINE void CR1(Rt* rt, Regs* r, u32 w)
{
  if (RC(w))
    r->crf[1] = CrField(rt->c.fp.CR1());
}
PPC_INLINE void Arith(Rt* rt, Regs* r, u32 w, bool single, bool known)
{
  const u32 x5 = X10(w) & 31;
  const double a = r->p[RA(w)][0], b = r->p[RB(w)][0], c = r->p[RC5(w)][0];
  const double cs = !single || known ? c : Round25(c);
  double v;
  switch (x5)
  {
  case 18: v = a / b; break;
  case 20: v = a - b; break;
  case 21: v = a + b; break;
  case 23: v = a >= 0.0 ? c : b; break;  // fsel
  case 24: v = Reciprocal(b); break;     // (a single already)
  case 25: v = a * cs; break;
  case 26: v = RecipSqrt(b); break;
  default:  // 28 fmsub, 29 fmadd, 30 fnmsub, 31 fnmadd
  {
    const double q = (x5 & 1) ? b : -b;
    v = single ? MaddS(a, cs, q) : std::fma(a, c, q);
    if (x5 >= 30)
      v = -v;
    break;
  }
  }
  if (single)
  {
    if (x5 < 24 || x5 == 25)
      v = ToSingle(v);
    r->p[RD(w)][1] = v;
  }
  r->p[RD(w)][0] = v;
  CR1(rt, r, w);
}
}  // namespace

// k: the second factor (frC) is known to be a single: bit 0 its ps0, bit 1 its ps1
PHR void phr_ps(Rt* rt, Regs* r, u32 w, u32 k)
{
  const u32 x = X10(w), x5 = x & 31;
  const double a0 = r->p[RA(w)][0], a1 = r->p[RA(w)][1], b0 = r->p[RB(w)][0], b1 = r->p[RB(w)][1];
  const double c0 = r->p[RC5(w)][0], c1 = r->p[RC5(w)][1];
  const v2d a = {a0, a1}, b = {b0, b1}, c = {c0, c1};
  v2d v;
  switch (x5)
  {
  case 10: v = ToSingle(v2d{a0 + b1, c1}); break;  // ps_sum0
  case 11: v = ToSingle(v2d{c0, a0 + b1}); break;  // ps_sum1
  case 12: case 13: case 14: case 15:             // ps_muls0 ps_muls1 ps_madds0 ps_madds1
  {
    const double s = (x5 & 1) ? c1 : c0;
    const double s25 = (k >> (x5 & 1)) & 1 ? s : Round25(s);
    const v2d f = {s25, s25};
    v = x5 <= 13 ? ToSingle(a * f) : MaddS(a, f, b);
    break;
  }
  case 18: v = ToSingle(a / b); break;
  case 20: v = ToSingle(a - b); break;
  case 21: v = ToSingle(a + b); break;
  case 23: v = v2d{a0 >= 0.0 ? c0 : b0, a1 >= 0.0 ? c1 : b1}; break;  // ps_sel
  case 24: v = v2d{Reciprocal(b0), Reciprocal(b1)}; break;
  case 25: v = ToSingle(a * (k == 3 ? c : Round25(c))); break;
  case 26: v = ToSingle(v2d{RecipSqrt(b0), RecipSqrt(b1)}); break;
  case 28: case 29: case 30: case 31:  // ps_msub ps_madd ps_nmsub ps_nmadd
    v = MaddS(a, k == 3 ? c : Round25(c), (x5 & 1) ? b : -b);
    if (x5 >= 30)
      v = -v;
    break;
  default:
    switch (x)
    {
    case 0: case 32: return FCmp(r, CRFD(w), a0, b0);   // ps_cmpu0 ps_cmpo0
    case 64: case 96: return FCmp(r, CRFD(w), a1, b1);  // ps_cmpu1 ps_cmpo1
    case 40: v = v2d{-b0, -b1}; break;
    case 72: v = b; break;
    case 136: v = v2d{-std::fabs(b0), -std::fabs(b1)}; break;
    case 264: v = v2d{std::fabs(b0), std::fabs(b1)}; break;
    case 528: v = v2d{a0, b0}; break;
    case 560: v = v2d{a0, b1}; break;
    case 592: v = v2d{a1, b0}; break;
    default: v = v2d{a1, b1}; break;  // 624
    }
  }
  r->p[RD(w)][0] = v[0];
  r->p[RD(w)][1] = v[1];
  CR1(rt, r, w);
}
PHR void phr_fa59(Rt* rt, Regs* r, u32 w, u32 k) { Arith(rt, r, w, true, k & 1); }
PHR void phr_fa63(Rt* rt, Regs* r, u32 w) { Arith(rt, r, w, false, false); }
PHR void phr_fcmp(Rt*, Regs* r, u32 w) { FCmp(r, CRFD(w), r->p[RA(w)][0], r->p[RB(w)][0]); }
PHR void phr_frsp(Rt* rt, Regs* r, u32 w)
{
  r->p[RD(w)][0] = r->p[RD(w)][1] = ToSingle(r->p[RB(w)][0]);
  CR1(rt, r, w);
}
PHR void phr_fctiw(Rt* rt, Regs* r, u32 w)  // fctiw (the host rounds as FPSCR.RN says), fctiwz
{
  const double b = r->p[RB(w)][0];
  const double i = X10(w) == 15 ? __builtin_trunc(b) : __builtin_nearbyint(b);
  u32 v;
  if (PRV_LIKELY(std::fabs(i) < 2147483648.0))
    v = u32(s32(i));
  else
    v = i > 0.0 ? 0x7FFFFFFFu : 0x80000000u;  // (NaN: the latter)
  u64 x = 0xFFF8000000000000ull | v;
  if (v == 0 && (D2U(b) >> 63))
    x |= 0x100000000ull;
  r->p[RD(w)][0] = U2D(x);
  CR1(rt, r, w);
}
PHR void phr_fmove(Rt* rt, Regs* r, u32 w)  // fneg fmr fnabs fabs: ps0 only
{
  const double b = r->p[RB(w)][0];
  const u32 x = X10(w);
  r->p[RD(w)][0] = x == 40 ? -b : x == 72 ? b : x == 136 ? -std::fabs(b) : std::fabs(b);
  CR1(rt, r, w);
}

// ---------------------------------------------------------------- integer (primary opcode 31)
PHR void phr_arith(Rt* rt, Regs* r, u32 w)  // add addc adde addme addze subf subfc subfe subfme subfze (OE=0)
{
  const u32 x = X10(w), a = r->g[RA(w)], b = r->g[RB(w)];
  const bool sub = x == 40 || x == 8 || x == 136 || x == 232 || x == 200;
  const u32 p = sub ? ~a : a;
  const u32 q = (x == 234 || x == 232) ? 0xFFFFFFFFu : (x == 202 || x == 200) ? 0u : b;
  const u32 cin = (x == 266 || x == 10) ? 0u : (x == 40 || x == 8) ? 1u : r->ca;
  const bool setca = x != 266 && x != 40;
  const u64 r64 = u64(p) + u64(q) + cin;
  if (setca)
    r->ca = u32(r64 >> 32);
  r->g[RD(w)] = u32(r64);
  if (RC(w))
    CR0(r, u32(r64));
}
PHR void phr_muldiv(Rt* rt, Regs* r, u32 w)  // neg mullw mulhw mulhwu divw divwu (OE=0)
{
  const u32 x = X10(w), a = r->g[RA(w)], b = r->g[RB(w)];
  u32 d;
  if (x == 104)
    d = 0u - a;
  else if (x == 235)
    d = u32(s64(s32(a)) * s64(s32(b)));
  else if (x == 75)
    d = u32(u64(s64(s32(a)) * s64(s32(b))) >> 32);
  else if (x == 11)
    d = u32((u64(a) * u64(b)) >> 32);
  else if (x == 491)
  {
    const s32 p = s32(a), q = s32(b);
    const bool ovf = q == 0 || (a == 0x80000000u && q == -1);
    d = ovf ? (p < 0 ? 0xFFFFFFFFu : 0u) : u32(p / q);
  }
  else
    d = b == 0 ? 0u : a / b;
  r->g[RD(w)] = d;
  if (RC(w))
    CR0(r, d);
}
PHR void phr_cmp(Rt* rt, Regs* r, u32 w)  // cmp cmpl
{
  if (X10(w) == 0)
    Cmp(r, CRFD(w), r->g[RA(w)], r->g[RB(w)]);
  else
    Cmpl(r, CRFD(w), r->g[RA(w)], r->g[RB(w)]);
}
PHR void phr_logic(Rt* rt, Regs* r, u32 w)  // and andc or orc nor nand xor eqv extsb extsh cntlzw slw srw sraw srawi
{
  const u32 x = X10(w), s = r->g[RD(w)], b = r->g[RB(w)];
  u32 v;
  switch (x)
  {
  case 28: v = s & b; break;
  case 60: v = s & ~b; break;
  case 444: v = s | b; break;
  case 412: v = s | ~b; break;
  case 124: v = ~(s | b); break;
  case 476: v = ~(s & b); break;
  case 316: v = s ^ b; break;
  case 284: v = ~(s ^ b); break;
  case 954: v = u32(s32(s8(u8(s)))); break;
  case 922: v = u32(s32(s16(u16(s)))); break;
  case 26: v = u32(std::countl_zero(s)); break;
  case 24:
  {
    const u32 n = b & 0x3F;
    v = n > 31 ? 0u : s << n;
    break;
  }
  case 536:
  {
    const u32 n = b & 0x3F;
    v = n > 31 ? 0u : s >> n;
    break;
  }
  case 792:
    if (b & 0x20)
    {
      v = (s & 0x80000000u) ? 0xFFFFFFFFu : 0u;
      r->ca = (s & 0x80000000u) ? 1 : 0;
    }
    else
    {
      const u32 k = b & 31;
      v = u32(s32(s) >> k);
      r->ca = (s32(s) < 0 && k > 0 && (s << (32 - k)) != 0) ? 1 : 0;
    }
    break;
  default:  // 824 srawi
  {
    const u32 n = RB(w);
    v = u32(s32(s) >> n);
    r->ca = (n != 0 && s32(s) < 0 && (s << (32 - n)) != 0) ? 1 : 0;
    break;
  }
  }
  r->g[RA(w)] = v;
  if (RC(w))
    CR0(r, v);
}
PHR_COLD void phr_interrupts_on(Rt* rt, int dc)
{
  rt->downcount = dc;
  rt->InterruptsOn();
}
PHR void phr_spr(Rt* rt, Regs* r, u32 w)  // mfspr / mtspr of XER, LR, CTR, GQR0-7; mftb; mfmsr; mtmsr; mfcr; mtcrf
{
  Cpu& c = rt->c;
  const u32 x = X10(w), spr = ((w >> 16) & 0x1F) | ((w >> 6) & 0x3E0), d = RD(w);
  switch (x)
  {
  case 339:
    if (spr == 1)
    {
      c.xer_ca = u8(r->ca);
      c.xer_so_ov = u8(r->so_ov);
      r->g[d] = c.GetXER();
    }
    else if (spr >= 912)
      r->g[d] = c.gqr[spr - 912];
    else
      r->g[d] = spr == 8 ? r->lr : r->ctr;
    break;
  case 467:
    if (spr == 1)
    {
      c.SetXER(r->g[d]);
      r->ca = c.xer_ca;
      r->so_ov = c.xer_so_ov;
    }
    else if (spr >= 912)
      c.gqr[spr - 912] = r->g[d];
    else if (spr == 8)
      r->lr = r->g[d];
    else
      r->ctr = r->g[d];
    break;
  case 371:
    rt->downcount = r->dc;  // the clock: CoreTiming counts with it
    r->g[d] = rt->SprRead(spr);
    r->dc = rt->downcount;
    break;
  case 83: r->g[d] = r->msr; break;
  case 146:
  {
    const u32 on = r->g[d] & ~r->msr;
    c.msr = r->msr = r->g[d];
    rt->MsrChanged();
    r->tag = rt->mem_tag;
    c.fp.msr = c.msr;
    c.fp.CheckFPExceptions();
    if ((on & 0x8000) && rt->host)  // EE: an interrupt that waits is taken at the next service point
    {
      phr_interrupts_on(rt, r->dc);
      r->dc = rt->downcount;
    }
    break;
  }
  case 19:
  {
    u32 v = 0;
#define MFCR(i) v |= CrNibble(r->crf[i]) << (28 - 4 * i);
    ALL8(MFCR)
#undef MFCR
    r->g[d] = v;
    break;
  }
  default:  // 144 mtcrf
  {
    const u32 crm = (w >> 12) & 0xFF, v = r->g[d];
#define MTCRF(i) \
  if (crm & (0x80u >> i)) \
    r->crf[i] = CrField(v >> (28 - 4 * i));
    ALL8(MTCRF)
#undef MTCRF
    break;
  }
  }
}

// ---------------------------------------------------------------- CR (primary opcode 19)
PHR void phr_mcrf(Rt*, Regs* r, u32 w) { r->crf[CRFD(w)] = r->crf[(w >> 18) & 7]; }
PHR void phr_crop(Rt*, Regs* r, u32 w)
{
  const bool a = GetCrBit(r, RA(w)), b = GetCrBit(r, RB(w));
  bool v;
  switch (X10(w))
  {
  case 33: v = !(a | b); break;
  case 129: v = a & !b; break;
  case 193: v = a != b; break;
  case 225: v = !(a & b); break;
  case 257: v = a & b; break;
  case 289: v = a == b; break;
  case 417: v = a | !b; break;
  default: v = a | b; break;  // 449
  }
  u64& f = r->crf[RD(w) >> 2];
  const u32 bit = 8u >> (RD(w) & 3);
  f = CrField((CrNibble(f) & ~bit) | (v ? bit : 0));
}
