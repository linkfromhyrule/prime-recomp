// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: runtime for translated (AOT) code. Generated functions (tools/recomp/ppc2c.py) take an Rt&,
// keep the guest state in Rt::c and reach memory through Rt::m. Anything they do not translate natively goes
// through the reference interpreter (Rt::it), so semantics stay identical to the replay runner's interpreter.
//
// Control flow model:
//   - one C++ function per guest function entry; internal branches are gotos
//   - blr: c.pc = LR, return to the C++ caller
//   - bl to a translated function: direct C++ call, then check c.pc == return address (else Resume)
//   - indirect calls / calls to untranslated code / tail jumps: Rt::Run(stop_pc, stop_sp), which runs
//     translated functions where it finds them and interprets everything else until pc == stop_pc and
//     r1 == stop_sp (the same "call returned" rule as the recorder)
#pragma once
#include <cstddef>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

#include "interp.h"

// PRV_API (interp.h): the replay build with LLVM-compiled code (PRV_IR) exports the out-of-line members that
// code calls, so the JIT finds them in the process by their C++ names (ir_ops.cpp is compiled by clang
// against this header).

namespace ppc
{
struct Rt;
using AotFn = void (*)(Rt&);

// An emulator hosting the translated code (the Dolphin core; the replay runner has none). The host owns
// timing, interrupts and everything outside translated code; Rt hands over at "safe points" where the whole
// guest state is in `Rt::c` and c.pc is where execution goes on: Run's interpreted stretches, single
// untranslated instructions, and service points (backward branches, function entries) once `downcount` is
// used up.
struct RtHost
{
  virtual ~RtHost() = default;
  // Interpret from c.pc until a translated function's entry (Rt::Lookup), a stop (Rt::AtStop), r1 above
  // stop_sp, or an abort/yield.
  virtual void Interpret(Rt& rt, u32 stop_sp) = 0;
  // One instruction the translated code leaves to the interpreter, at c.pc == pc (pc afterwards: next or
  // an exception vector)
  virtual void Exec(Rt& rt, u32 pc, u32 inst) = 0;
  // Timing events and interrupts (c.pc: the resume point). Taking an interrupt sets c.pc to its vector;
  // Rt::Unwind unwinds all translated code (pause, stop, state load).
  virtual void Service(Rt& rt) = 0;
  // Debug mode (Rt::debug): every translated function's entry, state synced out
  virtual void OnEnter(Rt&, u32) {}
  // MSR.EE was just set (rfi, mtmsr): if an interrupt waits, end the slice, so that the next service point takes it
  virtual void InterruptsOn(Rt&) {}
  // The table's row at this entry is a patched copy of the function (PatchTranslator), which runs instead of the
  // original: translated callers call the original directly, so that asks here (its gate is shut) and leaves to Run
  virtual bool Replaced(u32) { return false; }
};
// A translated function's entry, or (resume_of != 0) a resume point inside function resume_of where Run
// can enter it (Rt::Resumable). Tables are sorted by address, an entry before a resume point at the same address.
struct AotEntry
{
  u32 addr;
  AotFn fn;
  u32 resume_of = 0;
};

// Thrown when translated or interpreted code cannot continue (bad memory access, unsupported instruction...).
// In nothrow mode (code compiled by LLVM's JIT: no C++ exceptions through its frames) Rt::Fail records the
// error instead, sets `aborted` and pc to 1 (never a return address): Run stops at once, translated functions
// return at the next entry or backward branch (an abort uses up `downcount`) and through the pc checks after
// calls, so the C++ stack unwinds by plain returns. Code still running in a failed function until then makes no
// more Bus accesses (the bus keeps the first error); its results are lost. After Unwind (no failure) the guest state
// stays right all the way: code may go on until its next service point, which sets pc and leaves.
struct AotAbort : std::runtime_error
{
  using std::runtime_error::runtime_error;
};

struct Rt
{
  Rt(Bus& bus, const AotEntry* table, size_t n) : m(bus), it(c, bus), tab(table), ntab(n) {}
  Rt(const Rt&) = delete;
  Rt& operator=(const Rt&) = delete;

  // What translated code uses all the time comes first (small offsets). It keeps copies in registers (ir_ops.cpp Regs).
  int downcount = 0;  // cycles left before the next service point hands over to the host (once aborted: kStopped)
  u32 mem_tag = 1;    // see SetRam
  u8* mem_base = nullptr;
  uintptr_t stack_floor = 0;  // nothrow mode: translated functions entered below this stack address fail
  Cpu c;
  // Function entries: when downcount <= gate[hash of the entry] the entry takes its slow path (EnterSlow). 0: only when the
  // cycles are used up. kGate: always, for functions that left the table, the idle entry, debugging and resuming.
  static constexpr int kGate = 0x7FFFFFFF;
  static constexpr u32 kGates = 1024;
  static u32 GateHash(u32 entry) { return (entry >> 2) & (kGates - 1); }
  int gate[kGates] = {};
  void GateAll()
  {
    for (int& g : gate)
      g = kGate;
  }
  Bus& m;
  Interp it;
  const AotEntry* tab;
  size_t ntab;
  u64 limit = ~0ull;      // interpreted steps + translated entries before giving up
  u64 interp_steps = 0;   // instructions run by the interpreter (Run's loop)
  u64 fallback_ops = 0;   // single instructions the translated code handed to the interpreter
  u64 native_entries = 0;  // entries through Run (translated functions call each other directly)
  u64 resumes = 0;        // native_entries that entered at a return address
  u64 loop_ticks = 0;     // unhosted: instructions charged by translated code (C++ backend: backward branches)

  bool nothrow = false;
  bool aborted = false;
  bool yielded = false;  // aborted by Unwind: not an error, c.pc is where to go on
  std::string error;   // nothrow mode: the first failure
  u32 fail_pc = 0, fail_lr = 0, fail_sp = 0;  // the CPU state's at that moment (translated code syncs LR at calls)
  PRV_API void Fail(const std::string& why);
  PRV_API void Fail(const char* why);  // (no std::string temporary in code compiled for the JIT)

  // Hosted: unwind every translated function (nothrow mode) and return from the outermost Run, keeping c.pc
  void Unwind()
  {
    if (aborted)
      return;
    aborted = yielded = true;
    StopCount();
  }
  // An abort uses up the cycles, so translated code needs no other test for it at entries and in loops. The real count
  // is kept for the host (cycles charged on the way out included).
  static constexpr int kStopped = -0x40000000;
  int real_downcount = 0;
  void StopCount()
  {
    real_downcount = downcount;
    downcount = kStopped;
  }
  int Downcount() const { return aborted ? real_downcount + (downcount - kStopped) : downcount; }
  void SetDowncount(int n)
  {
    (aborted ? real_downcount : downcount) = n;
    if (aborted)
      downcount = kStopped;
  }
  // Translated code is about to go below the host stack floor (c.pc: where it was going). Hosted, guest call
  // chains are not bounded by the host stack (Service / Exec / thread switches nest Runs): unwind to the
  // outermost Run, which goes on at c.pc. Unhosted (replay): a failure, "call depth".
  void TooDeep()
  {
    if (host)
    {
      deep_unwinds++;
      Unwind();
    }
    else
      Abort("call depth", c.pc);
  }
  u64 deep_unwinds = 0;

  RtHost* host = nullptr;
  // Hosted idle skip: entering the OS's yield routine (OSYieldThread) charges idle_cycles more. A thread that
  // yields has nothing urgent; games wait for a frame deadline in a loop of OSGetTime + yield, and without this
  // each emulated cycle of that wait costs host work (thread switches). 0: off.
  u32 idle_entry = 0;
  int idle_cycles = 0;
  u64 idle_yields = 0;
  std::unordered_map<u32, u64>* yield_hist = nullptr;  // profiling: idle yields by caller (LR)

  // The C++ backend (unhosted): every backward branch, counted toward `limit`
  void Tick()
  {
    if (++loop_ticks + interp_steps + native_entries >= limit)
      Fail("did not return");
  }
  // Service point (the cycles are used up), everything synced out, execution resumes at `pc`. Afterwards translated
  // code goes on natively only if c.pc == pc and not aborted (an interrupt taken here has run to its rfi back to pc);
  // otherwise it finishes through Run. Unhosted: counts the instructions run toward `limit` and gives kSlice more.
  static constexpr int kSlice = 500;
  int slice = 0;
  PRV_API void Service(u32 pc);

  // Entry of a translated function when its gate said so: 0 = it must not run here natively (the caller finishes
  // through Run from c.pc), 1 = it runs, 2 = it resumes at resume_at (SetResume).
  // entry | kPatchedCopy: asked by a patched copy of the function (RtHost::Replaced)
  static constexpr u32 kPatchedCopy = 1;
  PRV_API u32 EnterSlow(u32 entry);

  // Debugging (--blame): when `debug` is set, translated functions report their entry here and run
  // interpreted unless they are in `allow` (null = all allowed).
  bool debug = false;
  // Hosted: some translated functions left the table (hooked or patched code). Translated callers call them
  // directly: the host sets their gate, and EnterSlow finds them gone (they finish through Run, interpreted).
  bool trace = false;  // print Run's steps: translated entries / exits and interpreted pcs
  const std::unordered_set<u32>* allow = nullptr;
  std::unordered_set<u32> seen;
  bool Enter(u32 entry);

  const AotEntry* Find(u32 pc) const;  // the table row at pc (an entry or a resume point), if any
  // Optional direct index for Find: index[(pc - index_lo) / 4] = row + 1 (0: none), over every row's address
  const u32* index = nullptr;
  u32 index_lo = 0, index_n = 0;
  PRV_API AotFn Lookup(u32 pc) const;  // a translated function's entry at pc
  // Find through the index (index set)
  PRV_INLINE const AotEntry* FindIndexed(u32 pc) const
  {
    const u32 k = (pc - index_lo) >> 2;
    return k < index_n && !(pc & 3) && index[k] ? &tab[index[k] - 1] : nullptr;
  }
  // A row Lookup may return (before the `allow` filter): a function's entry, not a resume point
  static bool IsEntryRow(const AotEntry* e) { return e && !e->resume_of; }

  // RSO modules (translator/rso.h): what to add to module i's link addresses, [2 * i] its image, [2 * i + 1] its .bss.
  // Set while the module is in the table; translated module code reads it at entry.
  const u32* mod = nullptr;

  // Hosted: a thread switched back in lands mid-function, where the C++ frames of that function are long
  // gone. At a resume point (return address, loop head, after an instruction run by the interpreter:
  // ppc2ll.py) Run enters the function there instead of interpreting the rest. The frame's stop point
  // (return address, stack pointer at entry) comes from the guest stack: back chain at [r1], saved LR at
  // [back chain + 4], read from RAM only (no MMU side effects). A function without a frame of its own gets
  // its caller's: its return is then finished through Run, still correct. SetResume closes the function's gate, so
  // its entry asks EnterSlow, which opens it again.
  AotFn Resumable(u32 pc);
  bool CanResume(u32 pc) const;  // Resumable would enter (no side effects)
  void SetResume(u32 entry, u32 pc, u32 lr, u32 sp)
  {
    resume_pc = pc;
    resume_lr = lr;
    resume_sp = sp;
    resume_gate = GateHash(entry);
    resume_gate_was = gate[resume_gate];
    gate[resume_gate] = kGate;
  }
  u32 resume_pc = 0, resume_at = 0, resume_lr = 0, resume_sp = 0;
  u32 resume_gate = 0;
  int resume_gate_was = 0;
  PRV_API void Run(u32 stop_pc, u32 stop_sp);

  // Stop points of the active Run calls, innermost last. A call has ended as soon as any enclosing caller
  // resumes (the recorder's rule too): Run returns then, and translated code checks it at return addresses.
  struct StopPoint
  {
    u32 pc, sp;
  };
  std::vector<StopPoint> stops;
  // how many stops have each pc hash: most return addresses are no stop, and one load says so
  u16 stop_n[256] = {};
  static u32 StopHash(u32 pc) { return (pc >> 2) & 255; }
  bool MayStop(u32 pc) const { return stop_n[StopHash(pc)] != 0; }
  const AotEntry* ResumeRow(u32 pc, u32& sp, u32& lr) const;
  PRV_API bool InStops(u32 pc, u32 sp) const;  // AtStop out of line (translated code: after MayStop)
  bool AtStop(u32 pc, u32 sp) const
  {
    if (!MayStop(pc))
      return false;
    for (size_t k = stops.size(); k-- > 0;)
      if (stops[k].pc == pc && stops[k].sp == sp)
        return true;
    return false;
  }

  PRV_API void Abort(const char* what, u32 addr);  // Fail with "translated code: what at addr"
  // mftb / mfspr of an SPR outside the state: the recorded value (vector format 2), like the interpreter
  u32 SprRead(u32 spr)
  {
    u32 v = 0;
    if ((!aborted || yielded) && (!it.spr_log || !m.Spr(false, spr, &v)))
      Abort("SPR read", spr);
    return v;
  }

  // psq_l(u)(x) / psq_st(u)(x): the interpreter's quantized load/store (lsqe: primary-opcode forms also
  // need HID2.LSQE, like the interpreter)
  PRV_API void Psq(bool load, u32 ea, u32 rd, u32 w, u32 idx, bool lsqe);
  PRV_API void ZeroLine(u32 a);

  std::unordered_map<u32, u64>* fallback_hist = nullptr;  // primary op << 16 | extended op -> count

  // Hosted: the guest RAM (MEM1, MEM2) in host memory. With data translation on, the usual BAT mappings
  // (0x80000000 / 0xC0000000 MEM1, 0x90000000 / 0xD0000000 MEM2) are accessed directly; anything else goes
  // through the Bus. Null: everything through the Bus (the replay). fast_rw = false: loads and stores always
  // take the Bus (the host emulates a data cache or watches memory); RAM is then only read for resume probes.
  bool fast_rw = true;
  u8* mem1 = nullptr;
  u8* mem2 = nullptr;
  u32 mem1_size = 0, mem2_size = 0;
  u8* FastPtr(u32 a, u32 size) const
  {
    if (!(c.msr & 0x10))  // MSR.DR off: real-mode addresses
      return nullptr;
    const u32 seg = a >> 28, off = a & 0x0FFFFFFF;
    if ((seg == 0x8 || seg == 0xC) && off + size <= mem1_size)
      return mem1 + off;
    if ((seg == 0x9 || seg == 0xD) && off + size <= mem2_size)
      return mem2 + off;
    return nullptr;
  }
  // Translated code's loads and stores (ir_ops.cpp): an address x is in RAM when (x & kTagMask) == mem_tag, and its byte is
  // then mem_base[x]. mem_tag is 0x80000000 (which matches 0x80000000 and 0x90000000, 64 MB each) with MSR.DR on and
  // mem_base set, else 1, which nothing matches: RdSlow / WrSlow. mem_base: a 4 GB view of the guest's logical addresses
  // (Dolphin's fastmem arena) with RAM there; it leaves out the uncached mirrors at 0xC0000000 and 0xD0000000. MEM1 has
  // only 24 MB: addresses in the hole above it are not checked, and the host must handle the fault (Dolphin: Memmap
  // BackStrayAccess).
  static constexpr u32 kTagMask = 0xEC000000;
  void SetRam(u8* m1, u32 m1_size, u8* m2, u32 m2_size, bool fast, u8* logical)
  {
    mem1 = m1;
    mem1_size = m1 ? m1_size : 0;
    mem2 = m2;
    mem2_size = m2 ? m2_size : 0;
    fast_rw = fast;
    mem_base = fast && m1 && m2 ? logical : nullptr;
    MsrChanged();
  }
  void MsrChanged() { mem_tag = mem_base && (c.msr & 0x10) ? 0x80000000u : 1u; }  // after every change of c.msr
  PRV_API void Exec(u32 pc, u32 inst);
  PRV_API void InterruptsOn();  // hosted: mtmsr has set MSR.EE (c.msr is the new one)

  u32 R8(u32 a) { return u32(RdSlow(a, 1)); }
  u32 R16(u32 a) { return u32(RdSlow(a, 2)); }
  u32 R32(u32 a) { return u32(RdSlow(a, 4)); }
  u64 R64(u32 a) { return RdSlow(a, 8); }
  void W8(u32 a, u32 v) { WrSlow(a, 1, v & 0xFF); }
  void W16(u32 a, u32 v) { WrSlow(a, 2, v & 0xFFFF); }
  void W32(u32 a, u32 v) { WrSlow(a, 4, v); }
  void W64(u32 a, u64 v) { WrSlow(a, 8, v); }

  void CR0(u32 v)
  {
    const s32 s = s32(v);
    c.SetCRField(0, (s < 0 ? 8u : s > 0 ? 4u : 2u) | c.SO());
  }
  void Cmp(u32 field, s32 a, s32 b) { c.SetCRField(field, (a < b ? 8u : a > b ? 4u : 2u) | c.SO()); }
  void Cmpl(u32 field, u32 a, u32 b) { c.SetCRField(field, (a < b ? 8u : a > b ? 4u : 2u) | c.SO()); }

  // Out of line: MSR.DR off, outside RAM (MMIO), the replay's Bus. Size | kFpAccess: a floating point access, which the
  // reference interpreter wants aligned (unhosted only).
  static constexpr u32 kFpAccess = 0x100;
  PRV_API u64 RdSlow(u32 a, u32 size);
  PRV_API void WrSlow(u32 a, u32 size, u64 v);
  // lmw / stmw of rd..r31 on the CPU state
  PRV_API void Multiple(bool load, u32 ea, u32 rd);
};
}  // namespace ppc
