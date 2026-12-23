// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: runtime for translated code (see rt.h).
#include "rt.h"

#include <cstdio>

namespace ppc
{
const AotEntry* Rt::Find(u32 pc) const
{
  if (index)
    return FindIndexed(pc);
  size_t lo = 0, hi = ntab;
  while (lo < hi)
  {
    const size_t mid = (lo + hi) / 2;
    if (tab[mid].addr < pc)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo < ntab && tab[lo].addr == pc ? &tab[lo] : nullptr;
}

AotFn Rt::Lookup(u32 pc) const
{
  const AotEntry* e = Find(pc);
  if (!IsEntryRow(e) || (allow && !allow->count(pc)))
    return nullptr;
  return e->fn;
}

const AotEntry* Rt::ResumeRow(u32 pc, u32& sp_out, u32& lr_out) const
{
  if (!host)
    return nullptr;
  const AotEntry* e = Find(pc);
  if (e && !e->resume_of && e + 1 < tab + ntab && e[1].addr == pc)
    e++;
  if (!e || !e->resume_of || (allow && !allow->count(e->resume_of)))
    return nullptr;
  // the function's frame: r1 is normally its own, the back chain the stack pointer it was entered with, and
  // the prologue saved LR in the caller's frame
  auto rd32 = [&](u32 a, u32& v) {
    const u8* p = (a & 3) ? nullptr : FastPtr(a, 4);
    if (p)
      v = u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3];
    return p != nullptr;
  };
  const u32 sp = c.gpr[1];
  u32 chain = 0, lr = 0;
  if (!rd32(sp, chain) || chain <= sp || chain - sp > 0x10000 || !rd32(chain + 4, lr))
    return nullptr;
  sp_out = chain;
  lr_out = lr;
  return e;
}

bool Rt::CanResume(u32 pc) const
{
  u32 sp, lr;
  return ResumeRow(pc, sp, lr) != nullptr;
}

AotFn Rt::Resumable(u32 pc)
{
  u32 sp, lr;
  const AotEntry* e = ResumeRow(pc, sp, lr);
  if (!e)
    return nullptr;
  SetResume(e->resume_of, pc, lr, sp);
  return e->fn;
}

void Rt::Run(u32 stop_pc, u32 stop_sp)
{
  // Stops when this or any enclosing Run's stop point is reached, or once r1 is above stop_sp (the frame
  // this Run belongs to is gone: code that shares a frame, entered with a stale LR, and the function then
  // returned). The C++ callers unwind until the level whose stop matches.
  stops.push_back({stop_pc, stop_sp});
  stop_n[StopHash(stop_pc)]++;
  struct Pop
  {
    Rt& rt;
    ~Pop()
    {
      rt.stop_n[StopHash(rt.stops.back().pc)]--;
      rt.stops.pop_back();
    }
  } pop{*this};
  while (!aborted && c.gpr[1] <= stop_sp && !AtStop(c.pc, c.gpr[1]))
  {
    if (host)
    {
      if (AotFn f = Lookup(c.pc))
      {
        native_entries++;
        f(*this);
      }
      else if (AotFn r = Resumable(c.pc))
      {
        native_entries++;
        resumes++;
        r(*this);
      }
      else
        host->Interpret(*this, stop_sp);
      continue;
    }
    if (interp_steps + native_entries + loop_ticks >= limit)
    {
      Fail("did not return");
      break;
    }
    if (AotFn f = Lookup(c.pc))
    {
      native_entries++;
      if (trace)
        std::printf("[stop %08X/%08X] F_%08X lr %08X r1 %08X\n", stop_pc, stop_sp, c.pc, c.lr, c.gpr[1]);
      f(*this);
      if (trace)
        std::printf("[stop %08X/%08X]   -> pc %08X r1 %08X\n", stop_pc, stop_sp, c.pc, c.gpr[1]);
      continue;
    }
    if (trace)
      std::printf("[stop %08X/%08X] interp %08X\n", stop_pc, stop_sp, c.pc);
    interp_steps++;
    if (!it.Step())
      Fail(it.error);
  }
}

void Rt::Service(u32 pc)
{
  if (aborted)
  {
    c.pc = yielded ? pc : 1;
    return;
  }
  c.pc = pc;
  if (!host)
  {
    loop_ticks += u64(slice - downcount);
    downcount = slice = kSlice;
    if (loop_ticks + interp_steps + native_entries >= limit)
      Fail("did not return");
    return;
  }
  host->Service(*this);
  if (!aborted && c.pc != pc)
    Run(pc, c.gpr[1]);  // the interrupt handler, until its rfi comes back here (or an enclosing call resumes)
}

u32 Rt::EnterSlow(u32 entry)
{
  const bool patched_copy = entry & kPatchedCopy;
  entry &= ~kPatchedCopy;
  const bool resume = resume_pc != 0;
  if (resume)
  {
    gate[resume_gate] = resume_gate_was;
    resume_at = resume_pc;  // c.pc is there
    resume_pc = 0;
  }
  if (aborted)
  {
    c.pc = !yielded ? 1 : resume ? resume_at : entry;
    return 0;
  }
  char here;  // Calls between translated functions are plain host calls: guest recursion could overflow the host stack
  if (reinterpret_cast<uintptr_t>(&here) < stack_floor)
  {
    if (!resume)
      c.pc = entry;
    TooDeep();
    return 0;
  }
  if (resume)
    return 2;
  if (host && entry == idle_entry && idle_cycles)
  {
    downcount -= idle_cycles;
    idle_yields++;
    if (yield_hist)
      (*yield_hist)[c.lr]++;
  }
  if (downcount <= 0)
  {
    Service(entry);
    if (aborted || c.pc != entry)
      return 0;
  }
  if ((host && (!Lookup(entry) || (!patched_copy && host->Replaced(entry)))) || (debug && !Enter(entry)))
  {
    c.pc = entry;
    return 0;
  }
  return 1;
}

bool Rt::InStops(u32 pc, u32 sp) const
{
  return AtStop(pc, sp);
}

bool Rt::Enter(u32 entry)
{
  if (host)
  {
    host->OnEnter(*this, entry);
    return !allow || allow->count(entry);
  }
  seen.insert(entry);
  return !allow || allow->count(entry);
}

void Rt::Exec(u32 pc, u32 inst)
{
  if (aborted)
  {
    c.pc = yielded ? pc : 1;
    return;
  }
  fallback_ops++;
  if (fallback_hist)
  {
    const u32 op = inst >> 26;
    const u32 xo = (op == 4 || op == 19 || op == 31 || op == 59 || op == 63) ? (inst >> 1) & 0x3FF : 0;
    (*fallback_hist)[(op << 16) | ((op == 59 || (op == 63 && (xo & 16))) ? xo & 31 : xo)]++;
  }
  if (host)
  {
    // The OS's context switch (OSLoadContext): mtspr SRR0 / SRR1 and rfi, here without the host's state copies
    const u32 op = inst >> 26, x = (inst >> 1) & 0x3FF, spr = ((inst >> 16) & 0x1F) | ((inst >> 6) & 0x3E0);
    if (op == 31 && (x == 339 || x == 467) && (spr == 26 || spr == 27))
    {
      u32& srr = spr == 26 ? c.srr0 : c.srr1;
      if (x == 467)
        srr = c.gpr[(inst >> 21) & 31];
      else
        c.gpr[(inst >> 21) & 31] = srr;
      c.pc = pc + 4;
      return;
    }
    if (op == 19 && x == 50)  // rfi, as Dolphin's interpreter
    {
      constexpr u32 mask = 0x87C0FFFF;
      const u32 old = c.msr;
      c.msr = ((c.msr & ~mask) | (c.srr1 & mask)) & 0xFFFBFFFF;
      c.fp.msr = c.msr;
      MsrChanged();
      c.pc = c.srr0;
      if (c.msr & ~old & 0x8000)
        host->InterruptsOn(*this);
      return;
    }
    c.pc = pc;
    host->Exec(*this, pc, inst);
    // An exception (e.g. FPU unavailable: the OS switches FP context lazily, sc): run the handler until execution
    // is back after this instruction, so the translated code can go on (it checks pc). (rfi: handled above.)
    if (!aborted && c.pc != pc + 4)
      Run(pc + 4, c.gpr[1]);
    return;
  }
  if (!it.Exec(pc, inst))
    Fail(it.error);
}

void Rt::InterruptsOn()
{
  if (!aborted)
    host->InterruptsOn(*this);
}

void Rt::Abort(const char* what, u32 addr)
{
  char b[64];
  std::snprintf(b, sizeof(b), "translated code: %s at %08X", what, addr);
  Fail(b);
}

void Rt::Fail(const char* why)
{
  Fail(std::string(why));
}

void Rt::Fail(const std::string& why)
{
  if (!nothrow)
    throw AotAbort(why);
  if (aborted)  // keep the first failure (and a yield's pc)
    return;
  error = why;
  fail_pc = c.pc;
  fail_lr = c.lr;
  fail_sp = c.gpr[1];
  aborted = true;
  StopCount();
  mem_base = nullptr;
  MsrChanged();
  c.pc = 1;
}

u64 Rt::RdSlow(u32 a, u32 size)
{
  u64 v = 0;
  if (aborted && !yielded)
    return v;
  if ((size & kFpAccess) && !host && (a & 3))
  {
    Abort("fp load alignment", a);
    return v;
  }
  size &= 15;
  if (const u8* p = fast_rw ? FastPtr(a, size) : nullptr)
  {
    for (u32 i = 0; i < size; i++)
      v = (v << 8) | p[i];
    return v;
  }
  if (!m.Read(a, size, &v))
    Abort("read", a);
  return v;
}

void Rt::WrSlow(u32 a, u32 size, u64 v)
{
  if (aborted && !yielded)
    return;
  if ((size & kFpAccess) && !host && (a & 3))
    return Abort("fp store alignment", a);
  size &= 15;
  if (u8* p = fast_rw ? FastPtr(a, size) : nullptr)
  {
    for (u32 i = size; i-- > 0; v >>= 8)
      p[i] = u8(v);
    return;
  }
  if (!m.Write(a, size, v))
    Abort("write", a);
}

void Rt::Multiple(bool load, u32 ea, u32 rd)
{
  if (!host && (ea & 3))
    return Abort(load ? "lmw alignment" : "stmw alignment", ea);
  for (; rd < 32; rd++, ea += 4)
  {
    if (load)
      c.gpr[rd] = u32(RdSlow(ea, 4));
    else
      WrSlow(ea, 4, c.gpr[rd]);
  }
}

void Rt::ZeroLine(u32 a)
{
  if ((!aborted || yielded) && !m.ZeroLine(a))
    Abort("dcbz", a);
}

void Rt::Psq(bool load, u32 ea, u32 rd, u32 w, u32 idx, bool lsqe)
{
  if (aborted && !yielded)
    return;
  if (!(c.hid2 & HID2_PSE))
    return Abort("paired single disabled", ea);
  if (lsqe && !(c.hid2 & HID2_LSQE))
    return Abort("quantized load/store disabled", ea);
  if (!it.Psq(load, ea, rd, w, idx))
    Fail(it.error);
}
}  // namespace ppc
