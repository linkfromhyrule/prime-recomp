// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: CPU core running ahead-of-time translated code (see AotCore.h).
//
// The translated code works on the replay runner's runtime (C:\phr\runner: Rt, Cpu, the LLVM-compiled
// functions), which has its own copy of the CPU state. Dolphin's PowerPCState is the master copy whenever
// Dolphin runs (interpreter, CoreTiming, interrupts); the two are copied at every hand-over:
//   - Rt::Run finds no translated function at pc: Dolphin's interpreter runs until it reaches one (Interpret)
//   - an instruction the translator leaves to the interpreter (Exec)
//   - a service point in translated code once the slice's cycles are used up (Service): CoreTiming::Advance,
//     which also takes pending external interrupts; pause/stop unwind all translated code (Rt::Unwind)
// Memory accesses from translated code go through Dolphin's MMU (slow path, MMIO included).
//
// Translated code: by default each executable is translated from the inserted disc (R3ME01: its DOL and
// selfile.sel) when its code is first found in memory (runner/translator, no files; what the device does).
// With PHR_ROOT, PHR_IR or PHR_DOL set, from IR files instead (ppc2ll output): PHR_ROOT (default C:/phr/extract:
// files/rs5*_p.dol and recomp/{fe_all,mp1,mp2,mp3}_ir), PHR_IR + PHR_DOL (the front end's IR and the DOL it was
// made from: translated code only runs while its text is in memory). PHR_BC: the semantics bitcode.
// PHR_CACHE: the compiled-object cache (default User/Cache/PrimeRecomp/<game>, Android User/PrimeRecomp/<game>; "none": compile every time).
// RSO modules (code the games load at run time, <game>/RSO/Production) are translated with their executable and work
// at any address (runner/translator/rso.h). A module is looked for when execution reaches code outside the
// executable that is not translated (CheckModule), and checked again when its code is invalidated. From the disc only;
// not RSO_rhbm (the HOME menu: in MEM2, linked through jump stubs). PHR_RSO=0: modules run interpreted.
// PHR_IDLE: cycles charged per OSYieldThread from translated code; PHR_SKIP_IDLE=0: no idle skip in interpreted
// busy-wait loops (SkipIfIdleLoop). PHR_SYNC=0: devices do not see or change the cycles left (DolphinBus::Device).
// PHR_PREPARE=1: before the first load, the code of all games on the disc is compiled into the cache (PrepareAll; the default
// on Android, 0 elsewhere).
// PHR_LOADER_DISC=0: the emulated drive keeps its delays while only the disc's loader runs (DiscLoaderRuns).
// PHR_PATCHED=0: functions PrimeHack patched run in the interpreter instead of as compiled copies (PatchedCode.h).
// PHR_THREADS: compile threads (default: all cores; Android: what fits in memory).
// Android has no environment to set: there the PHR_* settings are NAME=VALUE lines in User/Config/PrimeRecomp.txt, the
// status file is on (User/Logs/prime_recomp.txt) and the bitcode is part of the library (PHR_EMBEDDED_BC).
// Diagnostics: PHR_CRASH_TEST=N (a fault on purpose N seconds into a run: tests the crash report),
// PHR_STATUS (a status file, rewritten every 2 s: counters and pc), PHR_SHOTS=N (a screenshot
// every N seconds, User/ScreenShots), PHR_SAVE=FILE (a save state to FILE when FILE.go appears; FILE.go is removed).
#include "Core/PrimeRecomp/AotCore.h"

#include "Core/FifoPlayer/FifoDataFile.h"
#include "Core/FifoPlayer/FifoRecorder.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <filesystem>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <vector>
#ifndef _WIN32
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>
#endif

#include "Common/CommonTypes.h"
#include "Common/Crypto/SHA1.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/ScopeGuard.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"
#include "Common/Version.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/CPU.h"
#include "Core/HW/DVD/DVDThread.h"
#include "Core/HW/GPFifo.h"
#include "VideoCommon/PhrListGen.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/ProcessorInterface.h"
#include "VideoCommon/CommandProcessor.h"
#include "Core/HW/SystemTimers.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/State.h"
#include "Core/System.h"

#include "Core/PrimeRecomp/IoStats.h"
#include "Core/PrimeRecomp/PatchedCode.h"
#include "Core/PrimeRecomp/Sampler.h"

#include "DiscIO/DiscExtractor.h"
#include "DiscIO/Filesystem.h"
#include "DiscIO/Volume.h"

#include "VideoCommon/OnScreenDisplay.h"

#include "ir_jit.h"
#include "rt.h"
#include "translator/source.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <elf.h>
#include <link.h>
#endif

#ifdef PHR_EMBEDDED_BC
// ir_ops.cpp compiled by this build's own compiler (Core/CMakeLists.txt, EmbeddedBitcode.cpp)
extern "C" const unsigned char phr_ir_ops_bc[];
extern "C" const size_t phr_ir_ops_bc_size;
#endif

namespace PrimeRecomp
{
namespace
{
// ---- crash report (Windows): a crash in translated code is written to the status file with the translated
// functions found on the host stack, since the debugger and Dolphin know nothing of the JIT's code.
struct CrashMap
{
  std::string status_path;
  std::vector<std::pair<uintptr_t, u32>> fns;  // host entry -> guest address, sorted by host entry
  std::atomic<bool> ready{false};
  const ppc::Cpu* cpu = nullptr;                    // the translated code's state (current while it runs)
  const PowerPC::PowerPCState* dolphin = nullptr;  // Dolphin's (current while the interpreter runs)
#ifndef _WIN32
  // the thread that built fns (the CPU thread): Linux / Android's crash report names functions only for a fault on it,
  // so fns cannot change under it (no lock in a signal handler), and it is never the main thread (see ReportFatalFault)
  std::atomic<pthread_t> owner{};
#endif
};
CrashMap g_crash;

// Linux / Android: the status file goes to storage every 10 s, so a device that freezes and is switched off keeps it up
// to then. On its own thread: an fsync to the phone's shared storage can take a while, the CPU thread writes most lines.
class StatusSync
{
public:
  void Start(const std::string& path)
  {
#ifndef _WIN32
    if (path.empty() || m_thread.joinable())
      return;
    m_thread = std::thread([this, path] {
      std::unique_lock lock(m_mutex);
      while (!m_stop)
      {
        m_wake.wait_for(lock, std::chrono::seconds(10), [this] { return m_stop; });
        const int fd = open(path.c_str(), O_WRONLY | O_CLOEXEC);  // fsync applies to the file, whichever fd
        if (fd >= 0)
        {
          fsync(fd);
          close(fd);
        }
      }
    });
#endif
  }
  ~StatusSync()
  {
    if (!m_thread.joinable())
      return;
    {
      std::lock_guard lock(m_mutex);
      m_stop = true;
    }
    m_wake.notify_one();
    m_thread.join();
  }

private:
  std::thread m_thread;
  std::mutex m_mutex;
  std::condition_variable m_wake;
  bool m_stop = false;
};

// The status file (a UTF-8 path, see Env)
FILE* OpenAppend(const std::string& path)
{
#ifdef _WIN32
  return _wfopen(UTF8ToWString(path).c_str(), L"a");
#else
  return std::fopen(path.c_str(), "a");
#endif
}

// Code between two entries belongs to the lower one, unless the gap is too big to be one function (the end of
// one module's code, then other memory): such a name, or one past the last entry, is a guess, marked "?".
constexpr uintptr_t kMaxFnBytes = 0x40000;

// " F_xxxxxxxx+0x..": the translated function host address a is in, or "" (a fixed buffer: a crash handler calls this)
const char* FnName(uintptr_t a, char (&out)[64])
{
  out[0] = 0;
  const auto& v = g_crash.fns;
  auto it = std::upper_bound(v.begin(), v.end(), std::make_pair(a, ~0u));
  if (it == v.begin())
    return out;
  const auto& fn = *std::prev(it);
  if (a - fn.first >= kMaxFnBytes)
    return out;
  const bool sure = it != v.end() && it->first - fn.first < kMaxFnBytes;
  std::snprintf(out, sizeof(out), " F_%08x+0x%llx%s", fn.second, static_cast<unsigned long long>(a - fn.first),
                sure ? "" : "?");
  return out;
}
// Is a a host address in translated code (for picking them out of a stack)?
bool InTranslated(uintptr_t a)
{
  return !g_crash.fns.empty() && a >= g_crash.fns.front().first && a < g_crash.fns.back().first + kMaxFnBytes;
}

#ifdef _WIN32
LPTOP_LEVEL_EXCEPTION_FILTER g_prev_filter = nullptr;
bool g_filter_installed = false;

void CrashName(FILE* f, uintptr_t a)
{
  char name[64];
  std::fputs(FnName(a, name), f);
}

LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep)
{
  if (!g_crash.status_path.empty())
  {
    if (FILE* f = OpenAppend(g_crash.status_path))
    {
      const EXCEPTION_RECORD* er = ep->ExceptionRecord;
      const CONTEXT* cx = ep->ContextRecord;
      std::fprintf(f, "CRASH: code %08lx at %p (info %llx %llx)  rip %llx rsp %llx", er->ExceptionCode,
                   er->ExceptionAddress, static_cast<unsigned long long>(er->ExceptionInformation[0]),
                   static_cast<unsigned long long>(er->ExceptionInformation[1]), cx->Rip, cx->Rsp);
      const bool named = g_crash.ready.load();
      if (named)
        CrashName(f, cx->Rip);
      if (g_crash.cpu)
        std::fprintf(f, "  guest pc %08x lr %08x r1 %08x (translated code's state)", g_crash.cpu->pc,
                     g_crash.cpu->lr, g_crash.cpu->gpr[1]);
      if (g_crash.dolphin)
        std::fprintf(f, ", %08x %08x %08x (Dolphin's)", g_crash.dolphin->pc, g_crash.dolphin->spr[SPR_LR],
                     g_crash.dolphin->gpr[1]);
      std::fprintf(f, "\n  host stack (translated code):");
      // the filter runs on the crashing thread: its stack, from rsp up to the top, no further
      ULONG_PTR stack_lo = 0, stack_hi = 0;
      GetCurrentThreadStackLimits(&stack_lo, &stack_hi);
      const uintptr_t rsp = cx->Rsp;
      const size_t words = rsp >= stack_lo && rsp < stack_hi ? std::min<size_t>(2048, (stack_hi - rsp) / 8) : 0;
      const auto* sp = reinterpret_cast<const uintptr_t*>(rsp);
      int shown = 0;
      for (size_t i = 0; i < words && shown < 40 && named && !g_crash.fns.empty(); i++)
      {
        const uintptr_t a = sp[i];
        if (!InTranslated(a))
          continue;
        std::fprintf(f, "\n    rsp+%04x %llx", unsigned(i * 8), static_cast<unsigned long long>(a));
        CrashName(f, a);
        shown++;
      }
      std::fprintf(f, "\n");
      std::fclose(f);
    }
  }
  return g_prev_filter ? g_prev_filter(ep) : EXCEPTION_CONTINUE_SEARCH;
}
#endif

// UTF-8, like Dolphin's own paths (on Windows getenv would give the ANSI code page)
std::string Env(const char* name, const char* fallback)
{
#ifdef _WIN32
  const wchar_t* v = _wgetenv(UTF8ToWString(name).c_str());
  return v && *v ? WStringToUTF8(v) : fallback;
#else
  if (const char* v = std::getenv(name); v && *v)
    return v;
#ifdef ANDROID
  std::string text;
  if (File::ReadFileToString(File::GetUserPath(D_CONFIG_IDX) + "PrimeRecomp.txt", text))
    for (const std::string& line : SplitString(text, '\n'))
      if (const size_t eq = line.find('='); eq != std::string::npos && StripWhitespace(line.substr(0, eq)) == name)
        if (const std::string v(StripWhitespace(std::string_view(line).substr(eq + 1))); !v.empty())
          return v;
#endif
  return fallback;
#endif
}

// Guest memory for translated code: Dolphin's MMU on Dolphin's state (MSR kept in step for address translation)
class DolphinBus final : public ppc::Bus
{
public:
  DolphinBus(Core::System& system, ppc::Cpu& cpu)
      : m_system(system), m_power_pc(system.GetPowerPC()), m_ppc(system.GetPowerPC().GetPPCState()),
        m_mmu(system.GetMMU()), m_dbat(system.GetMMU().GetDBATTable()), m_gpfifo(system.GetGPFifo()),
        m_memory(system.GetMemory()),
        m_cpu(cpu)
  {
  }

  bool Read(u32 addr, u32 size, u64* value) override
  {
    if (const u8* p = LockedCache(addr, size))
    {
      u64 v = 0;
      for (u32 i = 0; i < size; i++)
        v = (v << 8) | p[i];
      *value = v;
      return true;
    }
    SyncMsr();
    Device device(*this);
    switch (size)
    {
    case 1: *value = m_mmu.Read<u8>(addr); break;
    case 2: *value = m_mmu.Read<u16>(addr); break;
    case 4: *value = m_mmu.Read<u32>(addr); break;
    default: *value = m_mmu.Read<u64>(addr); break;
    }
    return Ok();
  }
  bool Write(u32 addr, u32 size, u64 value) override
  {
    if (IsGatherPipe(addr))
    {
      WriteGatherPipe(size, value);
      return true;
    }
    if (u8* p = LockedCache(addr, size))
    {
      for (u32 i = size; i-- > 0; value >>= 8)
        p[i] = static_cast<u8>(value);
      return true;
    }
    SyncMsr();
    Device device(*this);
    switch (size)
    {
    case 1: m_mmu.Write<u8>(static_cast<u32>(value), addr); break;
    case 2: m_mmu.Write<u16>(static_cast<u32>(value), addr); break;
    case 4: m_mmu.Write<u32>(static_cast<u32>(value), addr); break;
    default: m_mmu.Write<u64>(value, addr); break;
    }
    return Ok();
  }
  bool Fetch(u32 addr, u32* inst) override
  {
    SyncMsr();
    *inst = m_mmu.Read_Opcode(addr);
    return Ok();
  }
  bool ZeroLine(u32 addr) override
  {
    SyncMsr();
    m_mmu.ClearDCacheLine(addr & ~31u);
    return Ok();
  }
  bool LcDma(bool, u32, u32, u32) override { return false; }  // only the runner's interpreter (unused here)
  bool Spr(bool write, u32 spr, u32* value) override
  {
    if (write || (spr != SPR_TL && spr != SPR_TU))
      return false;
    Device device(*this);
    const u64 tb = m_system.GetSystemTimers().GetFakeTimeBase();  // Dolphin's mftb
    m_power_pc.WriteFullTimeBaseValue(tb);
    *value = spr == SPR_TL ? static_cast<u32>(tb) : static_cast<u32>(tb >> 32);
    return true;
  }

  // false: graphics commands take the MMU like any other write (PHR_FIFO=0, for comparing)
  void SetFastFifo(bool on) { m_fast_fifo = on; }

  // While translated code runs: it has the cycles left in the slice (Rt::Downcount)
  void SetRunning(ppc::Rt* rt) { m_rt = rt; }
  void SetSync(bool on) { m_sync = on; }
  // Slices a device cut short (ForceExceptionCheck), and by how many cycles in all
  u64 Cuts() const { return m_cuts; }
  u64 CutCycles() const { return m_cut_cycles; }

private:
  // Around everything that can reach a device or the clock. CoreTiming works with PowerPCState's downcount: the time now
  // is the slice's length less that, and an event due soon (or a nearly full graphics FIFO) cuts both short. Translated
  // code counts in Rt::downcount, so the two are copied. Without that a cut took the cycles out of the slice but not out of
  // the count, and they never reached the global timer: the guest ran them for free.
  class Device
  {
  public:
    explicit Device(DolphinBus& bus) : m_bus(bus)
    {
      if (bus.m_sync && bus.m_rt)
        bus.m_ppc.downcount = bus.m_rt->Downcount();
      m_before = bus.m_ppc.downcount;
    }
    ~Device()
    {
      const int now = m_bus.m_ppc.downcount;
      if (now == m_before)
        return;
      m_bus.m_cuts++;
      m_bus.m_cut_cycles += m_before - now;
      if (m_bus.m_sync && m_bus.m_rt)
        m_bus.m_rt->SetDowncount(now);
    }
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

  private:
    DolphinBus& m_bus;
    int m_before;
  };

  // The locked half of the data cache (a 16 KB scratchpad at 0xE0000000), where the games' video decoder (THP) works: as in
  // MMU::ReadFromHardware / WriteToHardware, without their way through the MMU (a fifth of the time in the Trilogy menu's
  // video). Only while the DBATs map it to itself, as the games set it up; else (and with memory breakpoints) the MMU decides.
  u8* LockedCache(u32 addr, u32 size) const
  {
    const u32 off = addr - 0xE0000000u, l1_size = m_memory.GetL1CacheSize();
    if (off >= l1_size || size > l1_size - off || !(m_cpu.msr & 0x10))  // 0x10: MSR.DR
      return nullptr;
    const u32 bat = m_dbat[addr >> PowerPC::BAT_INDEX_SHIFT];
    if (!(bat & PowerPC::BAT_MAPPED_BIT) || (bat & PowerPC::BAT_RESULT_MASK) != (addr & ~(PowerPC::BAT_PAGE_SIZE - 1)) ||
        m_power_pc.GetMemChecks().HasAny())
      return nullptr;
    return m_memory.GetL1Cache() ? m_memory.GetL1Cache() + off : nullptr;
  }

  // The game's graphics commands: stores to the write gather pipe, by far the most frequent writes outside RAM.
  // The same test as MMU::IsOptimizableGatherPipeWrite (the JITs' shortcut), made at each write, so that a change
  // of MSR, the BATs or the memory breakpoints needs no hook.
  bool IsGatherPipe(u32 addr) const
  {
    constexpr u32 VIRTUAL = 0xC0000000 | GPFifo::GATHER_PIPE_PHYSICAL_ADDRESS;
    if (addr != VIRTUAL || !m_fast_fifo || !(m_cpu.msr & 0x10))  // 0x10: MSR.DR
      return false;
    const u32 bat = m_dbat[VIRTUAL >> PowerPC::BAT_INDEX_SHIFT];
    return (bat & PowerPC::BAT_MAPPED_BIT) &&
           ((bat & PowerPC::BAT_RESULT_MASK) | (VIRTUAL & (PowerPC::BAT_PAGE_SIZE - 1))) ==
               GPFifo::GATHER_PIPE_PHYSICAL_ADDRESS &&
           !m_power_pc.GetMemChecks().HasAny();
  }
  // GPFifoManager::WriteN without the calls; full lines leave at once, as there
  void WriteGatherPipe(u32 size, u64 value)
  {
    u8* const p = m_ppc.gather_pipe_ptr;
    switch (size)
    {
    case 1: *p = static_cast<u8>(value); break;
    case 2: Common::WriteSwap16(p, static_cast<u16>(value)); break;
    case 4: Common::WriteSwap32(p, static_cast<u32>(value)); break;
    default: Common::WriteSwap64(p, value); break;
    }
    m_ppc.gather_pipe_ptr = p + size;
    if (m_ppc.gather_pipe_ptr - m_ppc.gather_pipe_base_ptr >= GPFifo::GATHER_PIPE_SIZE)
    {
      SyncMsr();  // (a burst can raise an interrupt)
      Device device(*this);
      m_gpfifo.UpdateGatherPipe();
    }
  }
  void SyncMsr()
  {
    if (m_ppc.msr.Hex != m_cpu.msr)
    {
      m_ppc.msr.Hex = m_cpu.msr;
      m_power_pc.MSRUpdated();
    }
  }
  bool Ok()
  {
    if (!(m_ppc.Exceptions & EXCEPTION_DSI))
      return true;
    m_ppc.Exceptions &= ~EXCEPTION_DSI;
    return false;  // the translated code fails ("translated code: read at ...")
  }

  Core::System& m_system;
  PowerPC::PowerPCManager& m_power_pc;
  PowerPC::PowerPCState& m_ppc;
  PowerPC::MMU& m_mmu;
  const PowerPC::BatTable& m_dbat;
  GPFifo::GPFifoManager& m_gpfifo;
  Memory::MemoryManager& m_memory;
  ppc::Cpu& m_cpu;
  bool m_fast_fifo = true;
  ppc::Rt* m_rt = nullptr;
  bool m_sync = true;
  u64 m_cuts = 0, m_cut_cycles = 0;
};

// The runtime holds the CPU state translated code works on, which the core also uses between runs: one place in memory for
// both, with a new Rt for each run
class RtPlace
{
public:
  RtPlace(ppc::Bus& bus) { std::construct_at(Get(), bus, nullptr, 0); }
  ~RtPlace() { std::destroy_at(Get()); }
  RtPlace(const RtPlace&) = delete;
  RtPlace& operator=(const RtPlace&) = delete;
  ppc::Rt* Get() { return reinterpret_cast<ppc::Rt*>(m_mem); }
  ppc::Rt& New(ppc::Bus& bus, const ppc::AotEntry* table, size_t n)
  {
    std::destroy_at(Get());
    return *std::construct_at(Get(), bus, table, n);
  }

private:
  alignas(ppc::Rt) unsigned char m_mem[sizeof(ppc::Rt)];
};

// Names this build of the program (the translator, the semantics and LLVM are in it): code it found complete in the cache is
// still complete if this has not changed. Empty: unknown.
std::string BuildId()
{
  std::string id;
#ifdef _WIN32
  const auto* base = reinterpret_cast<const u8*>(GetModuleHandleW(nullptr));
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
  id = fmt::format("{:08x}{:08x}", nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage);
#else
  // the linker's build id, in the library that holds this function
  dl_iterate_phdr(
      [](dl_phdr_info* info, size_t, void* out) {
        const uintptr_t self = reinterpret_cast<uintptr_t>(&BuildId);
        bool here = false;
        for (int i = 0; i < info->dlpi_phnum; i++)
        {
          const auto& ph = info->dlpi_phdr[i];
          here |= ph.p_type == PT_LOAD && self - (info->dlpi_addr + ph.p_vaddr) < ph.p_memsz;
        }
        if (!here)
          return 0;
        for (int i = 0; i < info->dlpi_phnum; i++)
        {
          const auto& ph = info->dlpi_phdr[i];
          if (ph.p_type != PT_NOTE)
            continue;
          const u8* notes = reinterpret_cast<const u8*>(info->dlpi_addr + ph.p_vaddr);
          for (size_t at = 0; at + sizeof(ElfW(Nhdr)) <= ph.p_memsz;)
          {
            ElfW(Nhdr) n;
            std::memcpy(&n, notes + at, sizeof(n));
            const size_t name = at + sizeof(n), desc = name + ((size_t(n.n_namesz) + 3) & ~size_t(3));
            at = desc + ((size_t(n.n_descsz) + 3) & ~size_t(3));
            if (at > ph.p_memsz)
              break;
            if (n.n_type == NT_GNU_BUILD_ID && n.n_namesz == 4 && !std::memcmp(notes + name, "GNU", 4))
              for (size_t k = 0; k < n.n_descsz; k++)
                *static_cast<std::string*>(out) += fmt::format("{:02x}", notes[desc + k]);
          }
        }
        return 1;
      },
      &id);
#endif
  return id;
}

// GetLoadProgress. Each load has its own numbers, written by its threads: one that was cancelled can still report while the
// next is waited for. The CPU thread says which load the UI sees (ShowProgress).
std::mutex s_progress_mutex;  // for everything here

// PrepareGames' pause (SetPreparePaused): the compile threads read the flag; the time spent paused stays out of the estimates
std::atomic<bool> s_prepare_paused{false};
std::mutex s_pause_mutex;
std::chrono::steady_clock::time_point s_pause_start;
std::chrono::steady_clock::duration s_paused_total{};
std::chrono::steady_clock::duration PausedTotal()  // all paused time so far, the current pause included
{
  std::lock_guard<std::mutex> lock(s_pause_mutex);
  return s_paused_total + (s_prepare_paused ? std::chrono::steady_clock::now() - s_pause_start : std::chrono::steady_clock::duration{});
}

struct JobProgress
{
  int done = 0, total = 0;
  int compiled = 0;        // of those done; the others came from the cache
  // Since a module had to be compiled for the first time: the modules done by then, and the seconds of work since, up to `last`
  // (when one was finished last)
  bool compiling = false;
  int from = 0;
  double spent = 0;
  std::chrono::steady_clock::time_point last;
  std::chrono::steady_clock::duration paused_at_last{};  // PausedTotal at `last`
  // Preparing all games (PrepareAll), set before the job starts: the games before this one and those after it
  int expected = 0;  // this game's modules, until the translator has counted them
  int before = 0, after = 0;
  int compiled_before = 0, timed_before = 0;  // Timed, Spent: of the games before
  double spent_before = 0;

  void Total(size_t modules)  // 0: the translation starts (a second time if cached objects did not link)
  {
    std::lock_guard<std::mutex> lock(s_progress_mutex);
    if (modules == 0)
    {
      done = compiled = from = 0;
      spent = 0;
      compiling = false;
    }
    total = modules ? int(modules) : expected;
  }
  void Compiling()
  {
    std::lock_guard<std::mutex> lock(s_progress_mutex);
    if (compiling)
      return;
    compiling = true;
    from = done;
    last = std::chrono::steady_clock::now();
    paused_at_last = PausedTotal();
  }
  int Done(size_t modules, size_t modules_compiled)  // the total, if known
  {
    std::lock_guard<std::mutex> lock(s_progress_mutex);
    done = int(modules);
    compiled = int(modules_compiled);
    if (compiling)
      spent += SinceLast();
    last = std::chrono::steady_clock::now();
    paused_at_last = PausedTotal();
    return total;
  }
  // At most a minute: the threads together finish a module every few seconds, so a longer gap is the app frozen in the background.
  // Paused time (screen off) does not count.
  double SinceLast() const
  {
    const auto gap = std::chrono::steady_clock::now() - last - (PausedTotal() - paused_at_last);
    return std::clamp(std::chrono::duration<double>(gap).count(), 0.0, 60.0);
  }
  // The modules done in `spent` (those from the cache among them too: there will be as many among the rest, for all we know)
  int Timed() const { return compiling ? done - from : 0; }
};
int s_progress_game = -1;                     // LoadProgress::game
bool s_progress_all = false;                  // LoadProgress::all
u32 s_progress_waiting = 0;                   // LoadProgress::waiting
std::shared_ptr<const JobProgress> s_progress;  // null: its load has not started (an earlier one is still ending)

// PrepareGames ends when one of them is set
std::atomic<bool> s_prepare_cancel{false};  // CancelPrepareGames, for the one that runs
std::atomic<bool> s_loader_runs{false};     // DiscLoaderRuns
std::atomic<bool> s_game_runs{false};       // one of the games is or was in memory, and the emulation has not been stopped
bool PrepareCancelled()
{
  return s_prepare_cancel || s_game_runs;
}

int GameNumber(std::string_view name)  // LoadProgress::game
{
  return name == "fe" ? 0 : name == "mp1" ? 1 : name == "mp2" ? 2 : name == "mp3" ? 3 : -1;
}

std::atomic<int> s_storage_short_mb{0};  // StorageShortMB of the last PrepareGames that stopped for it, else 0

void ShowProgress(const std::string& name, bool all, std::shared_ptr<const JobProgress> progress)
{
  std::lock_guard<std::mutex> lock(s_progress_mutex);
  s_progress_game = GameNumber(name);
  s_progress_waiting = 0;
  s_progress_all = all;
  s_progress = std::move(progress);
}
void HideProgress()  // the CPU thread waits for no load
{
  ShowProgress("", false, nullptr);
}
// PrepareGames: from `shown` to `next` (null: to nothing). A game that has started shows its own, which stays: it sets s_game_runs
// first. false: cancelled, nothing new is shown
bool ChangePreparation(std::shared_ptr<const JobProgress>& shown, std::shared_ptr<const JobProgress> next, int game, u32 waiting)
{
  std::lock_guard<std::mutex> lock(s_progress_mutex);
  if (next && PrepareCancelled())
    return false;
  if (next || (shown && s_progress == shown))
  {
    s_progress_game = game;
    s_progress_waiting = waiting;
    s_progress_all = next != nullptr;
    s_progress = next;
  }
  shown = std::move(next);
  return true;
}

struct Text
{
  u32 addr;
  std::vector<u8> bytes;
};
struct Game
{
  std::string name, dol, ir;  // ir empty: translated from dol_data / sel_data (the disc)
  std::vector<Text> text;
  std::vector<u8> dol_data, sel_data;
  std::vector<phr::xlat::RsoFile> rsos;  // its modules (the disc)
  std::string digest;                    // of dol_data, sel_data and rsos
  bool broken = false;  // its IR failed to load: not tried again
  u32 yield = 0;        // OSYieldThread (FindYield), 0: not found
};

// The DOL's text sections
bool ParseDol(const u8* data, size_t size, std::vector<Text>& text)
{
  if (size < 0x100)
    return false;
  auto be32 = [&](size_t o) { return Common::swap32(data + o); };
  for (int i = 0; i < 7; i++)
  {
    const u32 off = be32(i * 4), addr = be32(0x48 + i * 4), sz = be32(0x90 + i * 4);
    if (sz && u64(off) + sz <= size)
      text.push_back({addr, std::vector<u8>(data + off, data + off + sz)});
  }
  return !text.empty();
}
// OSYieldThread: the Dolphin SDK's body (OSDisableInterrupts; SelectThread(1); OSRestoreInterrupts), the
// calls masked. One in each of the trilogy's DOLs (fe 8049561c, mp1 803c7508, mp2 803fa220, mp3 804e7670).
u32 FindYield(const std::vector<Text>& text)
{
  static constexpr u32 kPat[] = {0x9421FFF0, 0x7C0802A6, 0x90010014, 0x93E1000C, 0,          0x7C7F1B78, 0x38600001, 0,
                                 0x7FE3FB78, 0,          0x80010014, 0x83E1000C, 0x7C0803A6, 0x38210010, 0x4E800020};
  constexpr size_t n = std::size(kPat);
  u32 found = 0;
  for (const auto& t : text)
    for (size_t i = 0; i + n * 4 <= t.bytes.size(); i += 4)
    {
      size_t k = 0;
      for (; k < n; k++)
      {
        const u32 w = Common::swap32(t.bytes.data() + i + k * 4);
        if (kPat[k] ? w != kPat[k] : (w & 0xFC000003) != 0x48000001)
          break;
      }
      if (k == n)
      {
        if (found)
          return 0;  // not unique: no idle skip
        found = t.addr + u32(i);
      }
    }
  return found;
}

// The files of the Trilogy's disc: of the one in the drive, or of a disc image (PrepareGames)
struct DiscFiles
{
  std::function<bool(std::string_view path, std::vector<u8>& out)> read;
  std::function<std::vector<std::string>(std::string_view directory)> list;
  std::function<void(const std::string& why)> error;  // a game that cannot be read ("...: mp1")
  std::function<void(const std::string& line)> status;
};

// The menu and the three games
constexpr size_t kExecutables = 4;

// The executables of the disc with all that is translated with them; one that cannot be read is left out
std::vector<Game> ReadGames(const DiscFiles& disc)
{
  static constexpr const char* kExes[kExecutables][3] = {
      {"fe", "rs5fe_p.dol", "fe/RSO/Production/selfile.sel"},
      {"mp1", "rs5mp1_p.dol", "MP1/RSO/Production/selfile.sel"},
      {"mp2", "rs5mp2_p.dol", "MP2/RSO/Production/selfile.sel"},
      {"mp3", "rs5mp3_p.dol", "MP3/RSO/Production/selfile.sel"},
  };
  const bool rsos = Env("PHR_RSO", "1") != "0";
  std::vector<Game> games;
  for (const auto& e : kExes)
  {
    std::vector<u8> dol, sel;
    if (!disc.read(e[1], dol) || !disc.read(e[2], sel))
    {
      disc.error(fmt::format("disc: cannot read {} / {}: {}", e[1], e[2], e[0]));
      continue;
    }
    Game g{e[0], std::string("disc:") + e[1], ""};
    if (!ParseDol(dol.data(), dol.size(), g.text))
    {
      disc.error(fmt::format("disc: {} is not a DOL: {}", e[1], e[0]));
      continue;
    }
    g.yield = FindYield(g.text);
    g.dol_data = std::move(dol);
    g.sel_data = std::move(sel);
    if (rsos)
    {
      const std::string_view dir = std::string_view(e[2]).substr(0, std::string_view(e[2]).rfind('/'));
      for (const std::string& name : disc.list(dir))
      {
        if (!phr::xlat::IsTranslatedRso(name))
          continue;
        phr::xlat::RsoFile f{name, {}};
        if (disc.read(fmt::format("{}/{}", dir, name), f.data))
          g.rsos.push_back(std::move(f));
        else
          disc.status(fmt::format("disc: cannot read {}/{}: it runs on the interpreter", dir, name));
      }
    }
    const auto sha = Common::SHA1::CreateContext();
    const auto add = [&sha](const std::vector<u8>& data) {
      sha->Update(fmt::format("{} ", data.size()));
      sha->Update(data);
    };
    add(g.dol_data);
    add(g.sel_data);
    for (const auto& f : g.rsos)
    {
      sha->Update(f.name + " ");
      add(f.data);
    }
    for (const u8 x : sha->Finish())
      g.digest += fmt::format("{:02x}", x);
    games.push_back(std::move(g));
  }
  return games;
}

// How many modules a game's code makes: for the percentage, before its turn comes to be translated and counted. (A change of
// the translator can change them a little; PrepareAll writes a status line then.)
int ExpectedModules(const std::string& name)
{
  return name == "fe" ? 125 : name == "mp1" ? 96 : name == "mp2" ? 150 : name == "mp3" ? 198 : 0;
}

// How a game's code is compiled and where it is kept (without the source and the callbacks)
ppc::IrOptions LoadOptions(const Game& gm)
{
  ppc::IrOptions o;
  o.dir = gm.ir;
  if (o.dir.empty())
    o.source_id = Env("PHR_RSO", "1") != "0" ? "xlat" : "xlat-dol";  // a load deletes cache files it did not use
#ifdef PHR_EMBEDDED_BC
  o.bitcode = Env("PHR_BC", "");
  if (o.bitcode.empty())
  {
    o.bitcode_data = phr_ir_ops_bc;
    o.bitcode_size = phr_ir_ops_bc_size;
  }
#else
  o.bitcode = Env("PHR_BC", "C:/phr/runner/build/ir/ir_ops.bc");
#endif
  o.passes = Env("PHR_PASSES", "always-inline,globaldce,function(sroa,early-cse<memssa>,"
                               "instcombine<no-verify-fixpoint>,simplifycfg)");
  o.codegen = std::atoi(Env("PHR_CG", "1").c_str());
  // Object cache, one directory per executable (game code: stays in the user folder). PHR_CACHE=none: off.
#ifdef ANDROID
  // not the cache folder: Android deletes that when storage runs low, and this takes many minutes to make again
  const std::string cache = Env("PHR_CACHE", (File::GetUserPath(D_USER_IDX) + "PrimeRecomp").c_str());
#else
  const std::string cache = Env("PHR_CACHE", (File::GetUserPath(D_CACHE_IDX) + "PrimeRecomp").c_str());
#endif
  if (cache != "none")
    o.cache = cache + "/" + gm.name;
  o.listed = Env("PHR_LISTED", "1") != "0";  // 0: translate at every load, as before 2026-12-23
  o.slot = gm.name;  // each game's code stays loaded after its first start (AotCore::m_kept)
  // (a PC build reads the bitcode from a file, which this does not cover: the load itself checks it, and compiles a changed one)
  if (static const std::string build = BuildId(); !build.empty() && !gm.digest.empty() && Env("PHR_BC", "").empty())
    o.cache_id = fmt::format("{} {} {} {}", build, gm.digest, o.codegen, o.passes);
  return o;
}

class AotCore final : public CPUCoreBase, public ppc::RtHost
{
public:
  explicit AotCore(Core::System& system)
      : m_system(system), m_ppc(system.GetPowerPC().GetPPCState()), m_cpu(m_rt.Get()->c), m_bus(system, m_cpu),
        m_rt(m_bus)
  {
  }

  bool Load()
  {
#ifdef ANDROID
    // one run per file; the three before it are kept (prime_recomp.1.txt the last), for the app's crash report and for
    // the player to send: a run that ended in a crash or a frozen device left its file
    m_status_path = Env("PHR_STATUS", (File::GetUserPath(D_LOGS_IDX) + "prime_recomp.txt").c_str());
    File::CreateFullPath(m_status_path);
    const size_t dot = m_status_path.rfind('.');
    const bool ext = dot != std::string::npos && m_status_path.find('/', dot) == std::string::npos;
    const std::string stem = ext ? m_status_path.substr(0, dot) : m_status_path;
    const std::string suffix = ext ? m_status_path.substr(dot) : "";
    for (int i = 2; i >= 0; i--)
    {
      const std::string from = i ? fmt::format("{}.{}{}", stem, i, suffix) : m_status_path;
      std::rename(from.c_str(), fmt::format("{}.{}{}", stem, i + 1, suffix).c_str());  // (absent: nothing to do)
    }
    const std::time_t now = std::time(nullptr);
    char when[32] = "";
    std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
    Status(fmt::format("Prime Recomp {}, started {}", Common::GetScmRevStr(), when));
#else
    m_status_path = Env("PHR_STATUS", "");
#endif
    m_shot_secs = std::atof(Env("PHR_SHOTS", "0").c_str());  // (fractions too: 0.1)
    // PHR_FIFOREC=SECONDS,FRAMES,PATH: record a FIFO log (GX commands + the memory they use, Dolphin's .dff) of FRAMES
    // frames, starting SECONDS after start: the new renderer's test frames.
    if (const std::string rec = Env("PHR_FIFOREC", ""); !rec.empty())
    {
      const auto parts = SplitString(rec, ',');
      if (parts.size() >= 3)
      {
        m_fiforec_secs = std::atof(parts[0].c_str());
        m_fiforec_frames = std::atoi(parts[1].c_str());
        m_fiforec_path = rec.substr(parts[0].size() + parts[1].size() + 2);
      }
    }
    m_save_path = Env("PHR_SAVE", "");
    // PHR_POKE=SECS@ADDR[*OFF...][+OFF]=VALUE;... (hex; PC test aid): SECS after start, follow the pointer chain (each *OFF
    // reads the word at cur+OFF) and write the word VALUE at cur(+OFF). E.g. Prime 1 thermal visor:
    // 20@804bfcd4*0*0+1c=3 (CPlayerState = [[804bfcd4]], active visor +0x1c).
    for (const std::string& poke : SplitString(Env("PHR_POKE", ""), ';'))
    {
      const size_t at = poke.find('@'), eq = poke.find('=');
      if (at == std::string::npos || eq == std::string::npos || eq < at)
        continue;
      Poke pk;
      pk.secs = std::atof(poke.substr(0, at).c_str());
      pk.chain = poke.substr(at + 1, eq - at - 1);
      pk.value = static_cast<u32>(std::strtoul(poke.c_str() + eq + 1, nullptr, 16));
      m_pokes.push_back(pk);
    }
    m_trace = Env("PHR_TRACE", "") == "1";
    // PHR_CALLLOG=ADDR,FILE (hex; PC test aid, renderer step 5.3): each new (argument bytes) combination seen at the first
    // instruction of the function at ADDR, which must stay interpreted (PHR_EXCLUDE=ADDR), is appended to FILE: time, lr,
    // r3-r7, the 8 bytes at r4, and 2048 bytes at the word r3 points to. CCubeMaterial::SetCurrent: Prime 1 802e6978, Prime 2
    // 802eb4d0 (with PHR_LISTGEN_GAME=2: its CModelFlags have one more word in front, skipped here), Prime 3 8034ced4 (with
    // PHR_LISTGEN_GAME=3: see Prime3Call).
    if (const std::string cl = Env("PHR_CALLLOG", ""); !cl.empty())
    {
      m_calllog_pc = static_cast<u32>(std::strtoul(cl.c_str(), nullptr, 16));
      if (const size_t comma = cl.find(','); comma != std::string::npos)
        m_calllog_path = cl.substr(comma + 1);
    }
    m_use_copies = Env("PHR_PATCHED", "1") != "0";
    m_loader_disc = Env("PHR_LOADER_DISC", "1") != "0";
    m_profile = Env("PHR_PROFILE", "") == "1";
    m_sample = Env("PHR_SAMPLE", "") == "1";
    m_idle_cycles = std::max(0, std::atoi(Env("PHR_IDLE", "2000").c_str()));  // see Rt::idle_cycles
    m_bus.SetFastFifo(Env("PHR_FIFO", "1") != "0");
    m_bus.SetSync(Env("PHR_SYNC", "1") != "0");
    m_skip_idle = Env("PHR_SKIP_IDLE", "1") != "0";  // see SkipIfIdleLoop
    m_crash_test = std::atoi(Env("PHR_CRASH_TEST", "0").c_str());  // seconds into a run: crash on purpose (the crash report)
    // The executables translated code exists for. From the disc: found when the disc is there (ReadDisc).
    // From files: the front end (PHR_DOL / PHR_IR) and each game whose IR is in <root>/recomp/mpN_ir. Their
    // code is translated / compiled when it is found in memory (Run, SelectGame).
    m_from_disc = Env("PHR_ROOT", "").empty() && Env("PHR_IR", "").empty() && Env("PHR_DOL", "").empty();
    if (m_from_disc)
    {
      Status("translated code: from the disc, at load");
      return Setup();
    }
    const std::string root = Env("PHR_ROOT", "C:/phr/extract");
    AddGame("fe", Env("PHR_DOL", (root + "/files/rs5fe_p.dol").c_str()), Env("PHR_IR", (root + "/recomp/fe_all_ir").c_str()));
    for (int n = 1; n <= 3; n++)
      AddGame(fmt::format("mp{}", n), fmt::format("{}/files/rs5mp{}_p.dol", root, n),
              fmt::format("{}/recomp/mp{}_ir", root, n));
    if (m_games.empty())
    {
      PanicAlertFmt("Prime Recomp: no translated code (PHR_DOL / PHR_IR)");
      return false;
    }
    std::string names;
    for (const auto& g : m_games)
      names += " " + g.name;
    Status("translated code for:" + names);
    return Setup();
  }

  bool Setup()
  {
    // crash report: only for a core that stays (GetAotCore keeps it; the destructor takes the filter back)
    g_crash.status_path = m_status_path;
    g_crash.cpu = &m_cpu;
    g_crash.dolphin = &m_ppc;
    m_status_sync.Start(m_status_path);
#ifdef _WIN32
    if (!m_status_path.empty())
    {
      g_prev_filter = SetUnhandledExceptionFilter(CrashFilter);
      g_filter_installed = true;
    }
#endif
    return true;
  }

  ~AotCore() override
  {
    m_copies.Stop();  // (its thread uses Status)
    m_load.reset();
#ifdef _WIN32
    if (g_filter_installed)
    {
      SetUnhandledExceptionFilter(g_prev_filter);
      g_filter_installed = false;
    }
#endif
    g_crash.ready = false;
    g_crash.cpu = nullptr;
    g_crash.dolphin = nullptr;
  }

  // An executable with translated code: its DOL (to recognise it in memory) and its IR directory
  void AddGame(const std::string& name, const std::string& dol, const std::string& ir)
  {
    if (!File::IsDirectory(ir))
      return;
    std::string data;
    if (!File::ReadFileToString(dol, data))
    {
      PanicAlertFmt("Prime Recomp: cannot read {}", dol);
      return;
    }
    Game g{name, dol, ir};
    if (!ParseDol(reinterpret_cast<const u8*>(data.data()), data.size(), g.text))
    {
      PanicAlertFmt("Prime Recomp: {} is not a DOL", dol);
      return;
    }
    g.yield = FindYield(g.text);
    m_games.push_back(std::move(g));
  }

  // The executables of the inserted disc, translated when found in memory (Game::dol_data / sel_data). At
  // the first SelectGame with a disc in the drive, and again at the next boot if that gave no games (Shutdown).
  // Only R3ME01 (the addresses and the finder are checked against it): any other disc runs on the interpreter.
  void ReadDisc()
  {
    if (!m_system.GetDVDThread().HasDisc())
      return;
    m_disc_read = true;
    auto& dvd = m_system.GetDVDThread();
    std::string id;
    std::vector<u8> first;
    if (!dvd.ReadGameFile("rs5fe_p.dol", first, id) && id.empty())
    {
      DiscError("cannot read the disc: interpreter only");
      return;
    }
    if (id != "R3ME01")
    {
      // not an error (another game): logged, no alert
      const std::string why = "disc " + id + " is not Metroid Prime Trilogy NTSC-U (R3ME01): interpreter only";
      Status(why);
      WARN_LOG_FMT(POWERPC, "Prime Recomp: {}", why);
      return;
    }
    m_games = ReadGames({[&](std::string_view path, std::vector<u8>& out) { return dvd.ReadGameFile(path, out, id); },
                         [&](std::string_view dir) { return dvd.ListGameFiles(dir); },
                         [&](const std::string& why) { DiscError(why + " runs on the interpreter"); },
                         [&](const std::string& line) { Status(line); }});
    std::string names;
    for (const auto& g : m_games)
      names += " " + g.name;
    Status("translated code for (from the disc):" + names);
  }

  // The disc's code cannot be used: the game would only be slow, so say why (on screen too: panic alerts are
  // off by default in PrimeHack, and then only logged)
  void DiscError(const std::string& why)
  {
    Status(why);
    OSD::AddMessage("Prime Recomp: " + why, OSD::Duration::VERY_LONG, OSD::Color::RED);
    PanicAlertFmt("Prime Recomp: {}", why);
  }

  // PrepareAll's state
  struct Preparation
  {
    std::vector<size_t> games;  // those with code missing
    size_t at = 0;              // the one being compiled
    // Of the games done: modules, how many were compiled, and how many took `spent` seconds (JobProgress::Timed)
    int before = 0, compiled = 0, timed = 0;
    double spent = 0;
  };
  struct PendingLoad
  {
    size_t game = 0;
    bool prepare = false;  // only fills the cache (PrepareAll)
    std::shared_ptr<JobProgress> progress = std::make_shared<JobProgress>();
    std::unique_ptr<phr::xlat::TranslateSource> xlat;  // outlives the job
    std::unique_ptr<ppc::IrJob> job;
  };

  // Compiles game g's IR into the table (dropping the previous game's code). A first compile takes minutes: it runs on its
  // own thread, and this returns false without a result as soon as the emulation is paused or stopped, so that the UI,
  // which waits for the CPU thread then, does not hang. After a pause the next Run finds the same job and waits on.
  // Stopping (Shutdown) cancels it: what is compiled by then is in the cache for the next time.
  bool LoadGame(size_t g)
  {
    if (!EndOtherLoad(g, false))
      return false;
    if (!m_load && m_kept.count(g))
    {
      // loaded before in this run, and still linked in its own slot (IrOptions::slot): no translating, no reading
      HideProgress();  // (EndOtherLoad may have shown one while another load ended)
      Unload();
      const Kept& k = m_kept.at(g);
      m_all = k.all;
      m_bodies = k.bodies;
      m_rsos = k.rsos;
      Status(m_games[g].name + ": translated code still loaded from before");
      Install(g);
      return true;
    }
    if (!m_load)
      StartLoad(g);
    ShowProgress(m_games[g].name, false, m_load->progress);
    if (!WaitForLoad())
      return false;
    const std::unique_ptr<PendingLoad> done = std::move(m_load);
    const bool ok = FinishLoad(*done);
    // PrepareAll's message: only now, as nothing is drawn during a load and messages not drawn in time are dropped
    if (!m_prep_error.empty())
      OSD::AddMessage("Prime Recomp: " + m_prep_error, OSD::Duration::VERY_LONG, OSD::Color::RED);
    m_prep_error.clear();
    return ok;
  }

  // Ends a load in progress that is not this one, or was cancelled before it was done. false: as WaitForLoad
  bool EndOtherLoad(size_t g, bool prepare)
  {
    if (!m_load || (m_load->game == g && m_load->prepare == prepare && !m_load->job->Cancelled()))
      return true;
    ShowProgress(m_games[g].name, prepare, nullptr);
    m_load->job->Cancel();
    if (!WaitForLoad())
      return false;
    if (m_load->game != g || m_load->prepare != prepare || !m_load->job->ok)
      m_load.reset();
    return true;
  }

  // Compiles the code of every game on the disc into the cache, before the first load (PHR_PREPARE): one long wait at the
  // first start instead of one at the first start of each game. Games whose code is complete there are skipped (IrCached: no
  // time lost at a normal start); after an update of the app all are gone through, which takes seconds if their code is still
  // good. false: as LoadGame (paused: the next Run goes on here; stopped: the next boot takes what is done from the cache).
  // A failure is not fatal: that game's code is then compiled when the game starts. Without a usable cache (storage full) the
  // rest would fail too, and is left.
  bool PrepareAll()
  {
    if (m_prepared)
      return true;
    if (!m_prep)
    {
      m_prep = std::make_unique<Preparation>();
#ifdef ANDROID
      const bool on = Env("PHR_PREPARE", "1") != "0";
#else
      const bool on = Env("PHR_PREPARE", "0") != "0";
#endif
      if (on && m_from_disc && Env("PHR_CACHE", "") != "none")
        for (size_t g = 0; g < m_games.size(); g++)
          if (!m_games[g].broken && !ppc::IrCached(LoadOptions(m_games[g])))
            m_prep->games.push_back(g);
      if (!m_prep->games.empty())
      {
        std::string names;
        for (size_t g : m_prep->games)
          names += " " + m_games[g].name;
        Status("preparing the translated code of:" + names);
      }
    }
    Preparation& prep = *m_prep;
    for (; prep.at < prep.games.size(); prep.at++)
    {
      const size_t g = prep.games[prep.at];
      if (!EndOtherLoad(g, true))
        return false;
      if (!m_load)
        StartLoad(g, &prep);
      ShowProgress(m_games[g].name, true, m_load->progress);
      if (!WaitForLoad())
        return false;
      const std::unique_ptr<PendingLoad> load = std::move(m_load);
      const JobProgress& p = *load->progress;  // (its threads are done)
      prep.before += std::max(p.done, p.total);
      prep.compiled += p.compiled;
      prep.timed += p.Timed();
      prep.spent += p.spent;
      if (!load->job->ok)
      {
        const std::string why = fmt::format("cannot prepare {}: {}", m_games[g].name, load->job->err);
        Status(why);
        ERROR_LOG_FMT(POWERPC, "Prime Recomp: {}", why);
        if (load->job->cache_failed)
        {
          m_prep_error = "not all games could be prepared (is the storage full?). " + why;
          break;
        }
        if (m_prep_error.empty())
          m_prep_error = why;
        continue;
      }
      Status(fmt::format("{}: prepared: {}", m_games[g].name, load->job->report));
      if (p.done != p.expected)
        Status(fmt::format("{}: {} modules, expected {} (ExpectedModules)", m_games[g].name, p.done, p.expected));
    }
    m_prepared = true;
    m_prep.reset();
    return true;
  }

  // false: the emulation no longer runs, and the load goes on
  bool WaitForLoad()
  {
    while (!m_load->job->Wait(std::chrono::milliseconds(20)))
      if (m_system.GetCPU().GetState() != CPU::State::Running)
        return false;
    return true;
  }

  // prep: only fills the cache, as part of that preparation
  // Drops the loaded game's tables (its code stays linked: m_kept)
  void Unload()
  {
    if (m_sample)
      Sampler::Stop();
    g_crash.ready = false;
    m_table.clear();
    m_all.clear();
    m_index.clear();
    m_rsos = NoRsos();
    m_mods.clear();
    m_loaded = -1;
  }

  void StartLoad(size_t g, const Preparation* prep = nullptr)
  {
    Unload();
    if (!prep)
      Forget(m_kept.find(g));  // its slot is linked again (a preparation only fills the cache: the slots stay)
    Status((prep ? "preparing the translated code of " : "loading the translated code of ") + m_games[g].name);
    ppc::IrOptions o = LoadOptions(m_games[g]);
    // from the disc: translated now, while the compiler takes the modules (cache: src-xlat, keyed on the IR)
    auto load = std::make_unique<PendingLoad>();
    load->game = g;
    if (prep)
    {
      load->prepare = o.cache_only = true;
      JobProgress& p = *load->progress;
      p.expected = p.total = ExpectedModules(m_games[g].name);
      p.before = prep->before;
      p.compiled_before = prep->compiled;
      p.timed_before = prep->timed;
      p.spent_before = prep->spent;
      for (size_t i = prep->at + 1; i < prep->games.size(); i++)
        p.after += ExpectedModules(m_games[prep->games[i]].name);
    }
    if (o.dir.empty())
    {
      const Game& gm = m_games[g];
      load->xlat = std::make_unique<phr::xlat::TranslateSource>(gm.dol_data.data(), gm.dol_data.size(),
                                                                gm.sel_data.data(), gm.sel_data.size(), gm.rsos);
      load->xlat->on_total = [p = load->progress](size_t modules) { p->Total(modules); };
      o.source = load->xlat.get();
    }
    const int threads = std::atoi(Env("PHR_THREADS", "0").c_str());
    o.threads = threads > 0 ? unsigned(threads) : ppc::IrThreadsForMemory();
    const auto t0 = std::chrono::steady_clock::now();
    o.progress = [this, t0, name = m_games[g].name, p = load->progress](size_t done, size_t compiled) {  // (on the load's threads)
      const int total = p->Done(done, compiled);
      if (done % 10)
        return;
      std::string all;
      if (const LoadProgress l = GetLoadProgress(); l.all && l.total)
        all = fmt::format("; all games: {} of {}, {} s left", l.done, l.total, l.seconds_left < 0 ? "?" : std::to_string(l.seconds_left));
      Status(fmt::format("{}: {}{} modules ready after {:.0f} s{}", name, done, total ? fmt::format(" of {}", total) : "",
                         std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), all));
    };
    o.compiling = [p = load->progress] { p->Compiling(); };
    load->job = std::make_unique<ppc::IrJob>(std::move(o));
    m_load = std::move(load);
  }

  bool FinishLoad(PendingLoad& load)
  {
    HideProgress();
    const size_t g = load.game;
    const bool ok = load.job->ok;
    const std::string &report = load.job->report, &err = load.job->err;
    m_all = std::move(load.job->table);
    m_bodies = std::move(load.job->bodies);
    auto& xlat = load.xlat;
    if (xlat && ok)
    {
      Status(m_games[g].name + ": translated " + xlat->Summary());
      m_rsos = std::make_shared<const phr::xlat::RsoSet>(xlat->TakeRsos());
      for (const std::string& s : m_rsos->skipped)
        Status("module left to the interpreter: " + s);
    }
    if (!report.empty())
      Status(m_games[g].name + ": " + report);
    if (!ok)
    {
      Status("cannot load the translated code of " + m_games[g].name + ": " + err);
      PanicAlertFmt("Prime Recomp: cannot load the translated code of {}: {}", m_games[g].name, err);
      m_games[g].broken = true;
      m_all.clear();
      m_bodies.clear();
      return false;
    }
    m_kept[g] = {m_all, m_bodies, m_rsos, ++m_load_id};
    if (IoStats::on)
    {
      // (test aid: the same whether the code was translated or came from the list)
      u64 h = 0;
      const auto add = [&h](u64 v) { h = (h ^ v) * 0x100000001b3ull + (h >> 29); };
      for (const auto& e : m_all)
        add(u64(e.addr) << 32 | e.resume_of);
      for (const auto& b : m_bodies)
        add(b.func), add(u64(b.lo) << 32 | b.hi);
      add(u64(m_rsos->lo) << 32 | m_rsos->hi);
      for (const auto& m : m_rsos->modules)
        for (const char c : m.name)
          add(u8(c));
      Status(fmt::format("{}: table {:016x}", m_games[g].name, h));
    }
    Install(g);
    return true;
  }

  // Makes game g's code (m_all, m_bodies, m_rsos) the one that runs
  void Install(size_t g)
  {
    // PHR_RANGE=lo-hi (hex): only functions in [lo, hi) run translated (bisecting a bug); "none": no function
    const std::string range = Env("PHR_RANGE", "");
    m_range_lo = 0;
    m_range_hi = ~0u;
    if (range == "none")
      m_range_lo = m_range_hi = 0;
    else if (!range.empty())
    {
      m_range_lo = static_cast<u32>(std::strtoul(range.c_str(), nullptr, 16));
      const size_t dash = range.find('-');
      if (dash != std::string::npos)
        m_range_hi = static_cast<u32>(std::strtoul(range.c_str() + dash + 1, nullptr, 16));
    }
    // PHR_EXCLUDE=lo-hi[,lo-hi...] (hex): functions in these ranges stay in the interpreter (bisecting a bug at full speed)
    m_exclude.clear();
    {
      const std::string ex = Env("PHR_EXCLUDE", "");
      size_t p = 0;
      while (p < ex.size())
      {
        size_t q = ex.find(',', p);
        if (q == std::string::npos)
          q = ex.size();
        const std::string part = ex.substr(p, q - p);
        const size_t dash = part.find('-');
        const u32 lo = static_cast<u32>(std::strtoul(part.c_str(), nullptr, 16));
        const u32 hi = dash == std::string::npos ? lo + 1 :
                                                   static_cast<u32>(std::strtoul(part.c_str() + dash + 1, nullptr, 16));
        if (lo < hi)
          m_exclude.emplace_back(lo, hi);
        p = q + 1;
      }
    }
    // PHR_EXCLUDE_AT=SECONDS: PHR_EXCLUDE starts that many seconds into the run (a scripted turn stays at full speed)
    m_exclude_at = std::strtod(Env("PHR_EXCLUDE_AT", "0").c_str(), nullptr);
    m_exclude_on = m_exclude_at <= 0;
    // PHR_RESUME=0: no entering translated functions at return addresses (Rt::Resumable)
    m_no_resume = Env("PHR_RESUME", "1") == "0";
    m_funcs.clear();
    for (const auto& e : m_all)
      if (!e.resume_of)
        m_funcs.push_back(e.addr);  // sorted (the table is)
    m_bodies_max = 0;
    for (const auto& b : m_bodies)
      m_bodies_max = std::max(m_bodies_max, b.hi - b.lo);
    m_patched.clear();
    m_patch_words = {};
    m_code_id = m_kept.at(g).id;
    if (m_use_copies && !m_games[g].dol_data.empty() && !m_copies.IsOpen(m_code_id))
      m_copies.Open(m_code_id, {LoadOptions(m_games[g]), m_games[g].dol_data, m_funcs, m_rsos});
    SetupModules(g);
    RebuildTable();
    NameFunctions();
    const size_t resumes = std::count_if(m_all.begin(), m_all.end(), [](const ppc::AotEntry& e) { return e.resume_of != 0; });
    NOTICE_LOG_FMT(POWERPC, "Prime Recomp: {}: {} translated functions", m_games[g].name, m_all.size() - resumes);
    Status(fmt::format("{}: loaded {} translated functions, {} resume points{}", m_games[g].name,
                       m_all.size() - resumes, resumes, range.empty() ? "" : " (PHR_RANGE " + range + ")"));
    m_loaded = int(g);
    Status(m_games[g].yield && m_idle_cycles ?
               fmt::format("idle skip: {} cycles per OSYieldThread ({:08x})", m_idle_cycles, m_games[g].yield) :
               std::string("idle skip: off"));
    DropHooked();
    if (m_sample)
    {
      std::vector<std::pair<uintptr_t, u32>> jit;
      for (const auto& e : m_all)
        if (!e.resume_of)
          jit.push_back({reinterpret_cast<uintptr_t>(e.fn), e.addr});
      Sampler::Start(std::move(jit));
    }
  }

  // For the crash report: where each translated function is
  void NameFunctions()
  {
    g_crash.ready = false;
    g_crash.fns.clear();
    for (const auto& e : m_all)
      g_crash.fns.push_back({reinterpret_cast<uintptr_t>(e.fn), e.addr});
    for (const auto& copy : m_copies.All(m_code_id))
      g_crash.fns.push_back(copy);
    std::sort(g_crash.fns.begin(), g_crash.fns.end());
#ifndef _WIN32
    g_crash.owner = pthread_self();
#endif
    g_crash.ready = true;
  }

  // Which executable is in memory (its DOL text, apart from a few patched words), and its code loaded; -1:
  // none (interpreter only). PrimeHack's mods patch game code at run time (STRGPatch puts a vmcall into the
  // front end's CStringTable::GetStringIndexByName): the functions holding patched words leave the table.
  void SelectGame()
  {
    if (m_from_disc && !m_disc_read)
      ReadDisc();
    m_code_dirty = false;
    m_next_check = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    int found = -1;
    std::vector<u32> patched;
    const int current = m_current;
    if (current >= 0 && Differences(m_games[current], patched))
      found = current;
    for (size_t i = 0; found < 0 && i < m_games.size(); i++)
      if (!m_games[i].broken && Differences(m_games[i], patched))
        found = int(i);
    if (found != current && current >= 0)
      Status(fmt::format("{}: text replaced (first difference at {:08x})", m_games[current].name,
                         FirstDifference(m_games[current])));
    if (found != current)
    {
      Status(found >= 0 ? "in memory: " + m_games[found].name : "in memory: no translated executable (interpreter only)");
      NOTICE_LOG_FMT(POWERPC, "Prime Recomp: {}", found >= 0 ? m_games[found].name + " in memory" : "interpreter only");
    }
    m_current = found;
    s_loader_runs = m_loader_disc && found < 0 && OnlyLoaderUnknown();
    if (found >= 0)
      s_game_runs = true;  // ends PrepareGames: the core does what is left
    if (found < 0 || found == m_loaded)
      HideProgress();  // (a load that was paused, and then a state was loaded: the game runs without it)
    else if (!PrepareAll() || !LoadGame(size_t(found)))
      m_current = -1;
    if (m_current >= 0)
      DropPatched(patched);
    if (m_current >= 0 && m_current != current)
      InvalidateModules(0, ~0u);  // CodeInvalidated does nothing while no game is in memory: check them all again
  }

  // Whether code that is none of m_games can only be the disc's loader (DiscLoaderRuns): this boot's disc is the Trilogy
  // (m_games outlive a boot), and each of its executables is known and usable. One that could not be read or loaded runs in the
  // interpreter from start to end.
  bool OnlyLoaderUnknown()
  {
    if (!m_disc_id_read && m_system.GetDVDThread().HasDisc())
    {
      m_disc_id_read = true;
      std::vector<u8> none;
      m_disc_id.clear();
      m_system.GetDVDThread().ReadGameFile("(none)", none, m_disc_id);  // (no such file: only the ID)
    }
    return m_disc_id_read && m_disc_id == "R3ME01" && m_games.size() == kExecutables &&
           std::none_of(m_games.begin(), m_games.end(), [](const Game& g) { return g.broken; });
  }

  // The graphics command FIFO and the interrupts, for a game that stands still: is it the game or the GPU thread that waits, and
  // do the FIFO's pointers agree (wr - rd = dist)?
  std::string FifoState()
  {
    auto& mem = m_system.GetMemory();
    const auto& f = m_system.GetCommandProcessor().GetFifo();
    auto& pi = m_system.GetProcessorInterface();
    return fmt::format("fifo: dist {:x} of {:x} hi {:x} lo {:x} rd {:x} safe {:x} wr {:x} read {} link {} bp {}/{}@{:x} hiint {} loint {} "
                       "hiwm {} lowm {} waiting {:d} cpctrl {:x} pecr {:x} pi cause {:x} mask {:x} exc {:x}",
                       f.CPReadWriteDistance.load(), f.CPEnd.load() - f.CPBase.load() + 32, f.CPHiWatermark, f.CPLoWatermark,
                       f.CPReadPointer.load(), f.SafeCPReadPointer.load(), f.CPWritePointer.load(), f.bFF_GPReadEnable.load(),
                       f.bFF_GPLinkEnable.load(), f.bFF_BPEnable.load(), f.bFF_Breakpoint.load(), f.CPBreakpoint.load(),
                       f.bFF_HiWatermarkInt.load(), f.bFF_LoWatermarkInt.load(), f.bFF_HiWatermark.load(), f.bFF_LoWatermark.load(),
                       m_system.GetCommandProcessor().IsInterruptWaiting(), mem.GetMMIOMapping()->Read<u16>(m_system, 0x0C000002),
                       mem.GetMMIOMapping()->Read<u16>(m_system, 0x0C00100A), pi.GetCause(), pi.GetMask(), m_ppc.Exceptions);
  }

  // The translated functions whose bodies hold one of the words (RSO modules: link addresses)
  std::set<u32> FunctionsHolding(const std::vector<u32>& words) const
  {
    std::set<u32> funcs;
    for (u32 w : words)
    {
      if (m_bodies.empty())  // IR without !phr.body: the nearest translated entry below
      {
        auto it = std::upper_bound(m_funcs.begin(), m_funcs.end(), w);
        if (it != m_funcs.begin())
          funcs.insert(*std::prev(it));
        continue;
      }
      // every function whose body holds the word (bodies can overlap and reach past the next entry)
      auto it = std::upper_bound(m_bodies.begin(), m_bodies.end(), w,
                                 [](u32 a, const ppc::IrBody& b) { return a < b.lo; });
      while (it != m_bodies.begin())
      {
        --it;
        if (w - it->lo >= m_bodies_max)
          break;
        if (w < it->hi)
          funcs.insert(it->func);
      }
    }
    return funcs;
  }
  // Patched words with what is in memory there now (delta: from link addresses to where the module is)
  struct Patches
  {
    std::shared_ptr<const PatchedCode::Words> words;
    u64 hash = 0;
  };
  template <typename Addresses>
  Patches ReadPatches(const Addresses& at, u32 delta) const
  {
    auto words = std::make_shared<PatchedCode::Words>();
    for (const u32 a : at)
      if (const u8* p = m_system.GetMemory().GetPointerForRange(a + delta, 4))
        words->push_back({a, Common::swap32(p)});
    std::sort(words->begin(), words->end());
    const u64 hash = PatchedCode::Hash(*words);
    return {std::move(words), hash};
  }
  // The compiled copy of a patched function, if there is one for the words in memory (else it is asked for)
  const PatchedCode::Copy* CopyOf(u32 func, const Patches& patches)
  {
    return patches.words && m_use_copies ? m_copies.Get(m_code_id, func, patches.words) : nullptr;
  }

  // The functions holding patched words leave the table, or their compiled copies take their place (PatchedCode); when a patch is
  // undone (PrimeHack switches some mods on and off, e.g. ViewModifier's culling patch), the function comes back.
  void DropPatched(const std::vector<u32>& words)
  {
    std::set<u32> funcs = FunctionsHolding(words);
    Patches patches = ReadPatches(words, 0);
    if (funcs == m_patched && (funcs.empty() || patches.hash == m_patch_words.hash))
      return;
    m_patch_words = std::move(patches);
    std::string added, removed;
    for (u32 f : funcs)
      if (!m_patched.count(f))
        added += fmt::format(" {:08x}", f);
    for (u32 f : m_patched)
      if (!funcs.count(f))
        removed += fmt::format(" {:08x}", f);
    m_patched = std::move(funcs);
    RebuildTable();
    Status(fmt::format("patched code: {} functions ({} words), {} as compiled copies, the others left to the interpreter; patched:{}; restored:{}",
                       m_patched.size(), words.size(), m_replaced.size(), added.empty() ? " -" : added, removed.empty() ? " -" : removed));
  }

  // The table: the loaded game's rows without functions outside PHR_RANGE, resume rows under PHR_RESUME=0,
  // functions Dolphin hooks (HLE) and those patched now, which their compiled copies replace once they are there. A function
  // left out or replaced still has translated callers that call it directly: their gates (m_gates, Rt::gate) stay shut.
  // Then the rows of all RSO modules, in a fixed place each: they count once the index points at them (MapRows).
  void RebuildTable()
  {
    m_table.clear();
    m_gates.clear();
    m_replaced.clear();
    m_replaced_mods.clear();
    const auto left_out = [&](u32 f) {
      return f < m_range_lo || f >= m_range_hi || Excluded(f) || HLE::GetHookByAddress(f) != 0;
    };
    for (const u32 f : m_patched)
      if (const PatchedCode::Copy* copy = left_out(f) ? nullptr : CopyOf(f, m_patch_words))
      {
        m_replaced.insert(f);
        m_table.push_back({f, copy->fn});
        if (!m_no_resume)
          for (const u32 a : copy->resumes)
            m_table.push_back({a, copy->fn, f});
      }
    for (size_t i = 0; i < m_dol_all; i++)
    {
      const auto& e = m_all[i];
      const u32 f = e.resume_of ? e.resume_of : e.addr;
      const bool out = m_patched.count(f) || left_out(f);
      if (out && !e.resume_of)
        m_gates.push_back(f);
      if (!out && !(m_no_resume && e.resume_of))
        m_table.push_back(e);
    }
    if (!m_replaced.empty())  // as ir_jit.cpp sorts a table: an entry before a resume point at the same address
      std::stable_sort(m_table.begin(), m_table.end(), [](const ppc::AotEntry& a, const ppc::AotEntry& b) {
        return a.addr != b.addr ? a.addr < b.addr : (a.resume_of == 0 && b.resume_of != 0);
      });
    m_dol_rows = m_table.size();
    for (size_t i = m_dol_all; i < m_all.size(); i++)
      m_table.push_back({kNoAddr, m_all[i].fn, m_all[i].resume_of});
    BuildIndex();
    for (size_t i = 0; i < m_mods.size(); i++)
      if (m_mods[i].on)
        MapRows(i);
  }

  // ---- RSO modules
  // After a load: which rows of m_all are the DOL's and which each module's (sorted: the link addresses are above
  // the DOL's, module after module). No module is known to be in memory yet.
  void SetupModules(size_t g)
  {
    auto first_at = [&](u32 a) {
      return size_t(std::partition_point(m_all.begin(), m_all.end(), [a](const ppc::AotEntry& e) { return e.addr < a; }) -
                    m_all.begin());
    };
    m_mods.assign(m_rsos->modules.size(), {});
    m_mod.assign(2 * m_mods.size() + 2, 0);
    m_dol_all = m_mods.empty() ? m_all.size() : first_at(m_rsos->lo);
    m_rso_max = 0;
    for (size_t i = 0; i < m_mods.size(); i++)
    {
      const auto& r = m_rsos->modules[i];
      m_mods[i].first = first_at(r.base) - m_dol_all;
      m_mods[i].rows = first_at(r.base + r.size) - m_dol_all - m_mods[i].first;
      m_rso_max = std::max(m_rso_max, r.size);
    }
    u32 end = 0;
    for (const auto& t : m_games[g].text)
      end = std::max(end, t.addr + u32(t.bytes.size()));
    m_rso_lo = m_mods.empty() ? kMem1End : end;
    m_tried.clear();
    m_seen_page = 0;
    m_in_size = 0;
  }

  // Module i's rows at the address it is at now, and the index pointing at them. Functions holding patched words
  // (PrimeHack patches module code too), hooked or outside PHR_RANGE stay out, like the DOL's in RebuildTable.
  // Those with a compiled copy run that, from the places both can be entered at (the rows are the original's).
  void MapRows(size_t i)
  {
    Module& m = m_mods[i];
    const auto& r = m_rsos->modules[i];
    const u32 delta = m.at - r.base;
    m_mod[2 * i] = delta;
    m_mod[2 * i + 1] = m.bss - r.bss;
    std::map<u32, const PatchedCode::Copy*> copies;
    for (const u32 f : m.patched)
      if (const PatchedCode::Copy* copy = CopyOf(f, m.patches))
        copies[f] = copy;
    for (size_t k = m.rows; k-- > 0;)  // backwards: the first row at an address wins (BuildIndex)
    {
      const ppc::AotEntry& e = m_all[m_dol_all + m.first + k];
      ppc::AotEntry& row = m_table[m_dol_rows + m.first + k];
      const u32 f = e.resume_of ? e.resume_of : e.addr;
      const auto copy = copies.find(f);
      const bool out = f < m_range_lo || f >= m_range_hi || Excluded(f + delta) || (m.patched.count(f) && copy == copies.end()) ||
                       HLE::GetHookByAddress(f + delta) != 0;
      const bool replaced = !out && copy != copies.end();
      if ((out || replaced) && !e.resume_of)
        m_gates.push_back(f + delta);  // (left there when the module moves: a shut gate only costs a lookup)
      if (replaced && !e.resume_of)
        m_replaced_mods[f + delta] = i;
      if (out || (m_no_resume && e.resume_of) ||
          (replaced && e.resume_of && !std::binary_search(copy->second->resumes.begin(), copy->second->resumes.end(), e.addr)))
      {
        row.addr = kNoAddr;
        continue;
      }
      row.fn = replaced ? copy->second->fn : e.fn;
      row.addr = e.addr + delta;
      row.resume_of = e.resume_of ? e.resume_of + delta : 0;
      m_index[(row.addr - m_table.front().addr) / 4] = u32(m_dol_rows + m.first + k + 1);
    }
  }
  // Entries that ask the runtime before they run (Rt::EnterSlow): functions not in the table, the idle entry, with
  // PHR_TRACE all
  void ShutGates(ppc::Rt& rt)
  {
    for (u32 f : m_gates)
      rt.gate[ppc::Rt::GateHash(f)] = ppc::Rt::kGate;
    if (rt.idle_entry && rt.idle_cycles)
      rt.gate[ppc::Rt::GateHash(rt.idle_entry)] = ppc::Rt::kGate;
    if (rt.debug)
      rt.GateAll();
  }
  // Takes module i out of the index. (Its own rows only: at the same address there may be nothing else.)
  void ClearRows(size_t i)
  {
    std::erase_if(m_replaced_mods, [i](const auto& f) { return f.second == i; });
    const auto& r = m_rsos->modules[i];
    const auto it = m_index.begin() + (m_mods[i].at + r.code_off - m_table.front().addr) / 4;
    std::fill(it, it + r.code_size / 4, 0);
  }
  void Unmap(size_t i)
  {
    ClearRows(i);
    m_mods[i].on = false;
    m_in_size = 0;
    m_copies.Forget(m_code_id, m_rsos->modules[i].base, m_rsos->modules[i].base + m_rsos->modules[i].size);
    Status(fmt::format("module {} gone from {:08x}", m_rsos->modules[i].name, m_mods[i].at));
  }

  // Is module i at guest address `at`, linked as we expect? Up to kMaxModPatched words may differ (PrimeHack's
  // patches: a word or two; more is a module the game dropped, its memory being reused): `words`, link addresses.
  static constexpr size_t kMaxModPatched = 16;
  bool ModuleAt(size_t i, u32 at, u32& bss, std::set<u32>& words) const
  {
    const auto& r = m_rsos->modules[i];
    if (at >= kMem1End || r.size > kMem1End - at)
      return false;
    const u8* p = m_system.GetMemory().GetPointerForRange(at, r.size);
    if (!p || !r.HeaderMatches(p, r.size, at, bss))
      return false;
    const std::vector<u32> d = r.Differences(p, at, bss);
    words = std::set<u32>(d.begin(), d.end());
    return words.size() <= kMaxModPatched;
  }

  // Execution is at pc, outside the executable: if that is the code of a module not known yet, its functions go
  // into the table. A page where none was found is not searched again until code on it is invalidated (a page where one was
  // found can hold another: the smallest are 1.5 KB). True: the table changed. If a module known before had to go,
  // translated code is told to unwind: its frames may be in that module, and would call functions of the new place.
  bool CheckModule(ppc::Rt& rt, u32 pc)
  {
    if (pc < m_rso_lo || pc >= kMem1End || pc >> 12 == m_seen_page || pc - m_in_lo < m_in_size)
      return false;
    for (size_t i = 0; i < m_mods.size(); i++)
    {
      const u32 lo = m_mods[i].at + m_rsos->modules[i].code_off;
      if (m_mods[i].on && pc - lo < m_rsos->modules[i].code_size)  // known (a patched function, say)
      {
        m_in_lo = lo;
        m_in_size = m_rsos->modules[i].code_size;
        return false;
      }
    }
    if (m_tried.count(pc >> 12))
    {
      m_seen_page = pc >> 12;
      return false;
    }
    // the header lies before the code: the loader wrote the section table's address into it
    auto& memory = m_system.GetMemory();
    for (u32 at = pc & ~31u; at >= m_rso_lo && pc - at < m_rso_max; at -= 32)
    {
      const u8* p = memory.GetPointerForRange(at, 16);
      if (!p || Common::swap32(p + 12) - at > 0x1000)
        continue;
      for (size_t i = 0; i < m_mods.size(); i++)
      {
        const auto& r = m_rsos->modules[i];
        u32 bss = 0;
        std::set<u32> words;
        if (pc - at - r.code_off >= r.code_size || !ModuleAt(i, at, bss, words))
          continue;
        // whatever was known there, and this module's last place (the game has one copy of a module; should the
        // old one still run, it runs interpreted)
        const u32 lo = at + r.code_off, hi = lo + r.code_size;
        for (size_t k = 0; k < m_mods.size(); k++)
        {
          const u32 klo = m_mods[k].at + m_rsos->modules[k].code_off;
          if (m_mods[k].on && (k == i || (klo < hi && lo < klo + m_rsos->modules[k].code_size)))
          {
            Unmap(k);
            rt.Unwind();
            if (k == i)  // do not move it back and forth, should both copies run
              for (u32 a = klo >> 12; a <= (klo + m_rsos->modules[k].code_size - 1) >> 12; a++)
                m_tried.insert(a);
          }
        }
        Module& m = m_mods[i];
        m.on = true;
        m.at = at;
        m.bss = bss;
        m.words = std::move(words);
        m.patched = FunctionsHolding({m.words.begin(), m.words.end()});
        m.patches = ReadPatches(m.words, at - r.base);
        MapRows(i);
        ShutGates(rt);
        // (crash reports and PHR_SAMPLE name functions by link address)
        Status(fmt::format("module {} at {:08x} (linked at {:08x}), bss {:08x}: {} functions{}", r.name, at, r.base, bss,
                           r.starts.size(), m.patched.empty() ? "" : fmt::format(", {} patched", m.patched.size())));
        return true;
      }
    }
    m_seen_page = pc >> 12;
    m_tried.insert(m_seen_page);
    return false;
  }

  // Code outside the executable was invalidated: modules there are checked again, the invalidated words only (the
  // game flushes a module line by line: thousands of calls). True: one changed (translated code must unwind before
  // it goes on).
  bool ModulesInvalidated()
  {
    std::vector<std::pair<u32, u32>> ranges;
    {
      std::lock_guard<std::mutex> lock(m_inval_mutex);
      ranges.swap(m_inval);
      m_inval_set = false;
    }
    // Only the invalidated pages can hold a new module's code. (Forgetting every page made a loader that flushes the cache
    // line by line search for modules around itself after each line: 4-8 s per game switch on the Thor.)
    for (const auto& r : ranges)
    {
      const u32 first = r.first >> 12, last = (r.second - 1) >> 12;
      if (last - first < 8)
        for (u32 page = first; page <= last; page++)
          m_tried.erase(page);
      else
        std::erase_if(m_tried, [&](u32 page) { return page - first <= last - first; });
      if (m_seen_page - first <= last - first)
        m_seen_page = 0;
    }
    bool changed = false;
    for (size_t i = 0; i < m_mods.size(); i++)
    {
      Module& m = m_mods[i];
      const u32 lo = m.at + m_rsos->modules[i].code_off, hi = lo + m_rsos->modules[i].code_size;
      if (!m.on || std::none_of(ranges.begin(), ranges.end(), [&](const auto& r) { return r.first < hi && lo < r.second; }))
        continue;
      const auto& rso = m_rsos->modules[i];
      const u8* p = m_system.GetMemory().GetPointerForRange(m.at, rso.size);
      u32 bss = 0;
      if (!p || !rso.HeaderMatches(p, rso.size, m.at, bss))
      {
        Unmap(i);
        changed = true;
        continue;
      }
      std::set<u32> words = m.words;
      if (bss != m.bss)  // every word that holds a .bss address
        ranges.assign(1, {0, ~0u});
      for (const auto& r : ranges)
      {
        if (r.first >= hi || lo >= r.second)
          continue;
        const u32 from = (std::max(r.first, lo) - lo) & ~3u, to = (std::min(r.second, hi) - lo + 3) & ~3u;
        const u32 link = rso.base + rso.code_off;
        words.erase(words.lower_bound(link + from), words.lower_bound(link + to));
        const std::vector<u32> d = rso.Differences(p, m.at, bss, from, to);
        words.insert(d.begin(), d.end());
      }
      if (words.size() > kMaxModPatched)
      {
        Unmap(i);
        changed = true;
        continue;
      }
      Patches patches = ReadPatches(words, m.at - rso.base);
      const bool same_words = patches.hash == m.patches.hash;
      if (bss == m.bss && words == m.words && same_words)
        continue;
      m.words = std::move(words);
      m.patches = std::move(patches);
      std::set<u32> patched = FunctionsHolding({m.words.begin(), m.words.end()});
      if (bss == m.bss && patched == m.patched && same_words)
        continue;
      ClearRows(i);
      m.bss = bss;
      m.patched = std::move(patched);
      MapRows(i);
      Status(fmt::format("module {}: {} functions patched now", rso.name, m.patched.size()));
      changed = true;
    }
    return changed;
  }

public:
  // Dolphin invalidated code (icbi, an instruction cache flash invalidate): if it is in the running
  // executable's text, translated code must stop at once and the text be checked again.
  void CodeInvalidated(u32 address, u32 size)
  {
    const int cur = m_current;
    if (cur < 0)
      return;
    for (const auto& t : m_games[cur].text)  // m_games does not change once a game is loaded (ReadDisc runs before)
      if (address < t.addr + t.bytes.size() && t.addr < u64(address) + size)
      {
        m_code_dirty = true;
        break;
      }
    InvalidateModules(address, u32(std::min<u64>(u64(address) + size, 0xFFFFFFFF)));
  }
  void InvalidateModules(u32 lo, u32 hi)
  {
    if (hi <= m_rso_lo || lo >= kMem1End)
      return;
    std::lock_guard<std::mutex> lock(m_inval_mutex);
    if (!m_inval.empty() && m_inval.back().second == lo)  // cache line by cache line
      m_inval.back().second = hi;
    else
      m_inval.push_back({lo, hi});
    m_inval_set = true;
  }

  void Init() override {}
  // Emulation stops. The core (and the loaded translated code) stays for the next boot; Run checks again
  // which executable is in memory. A disc that gave no games (another game, a failed read) is not the last word:
  // the next boot reads its own.
  void Shutdown() override
  {
    m_current = -1;
    m_code_dirty = false;
    HideProgress();
    s_game_runs = false;
    s_loader_runs = false;
    m_disc_id_read = false;
    if (m_load)
      m_load->job->Cancel();  // (not waited for: EndOtherLoad does, if a load is needed again)
    m_prep.reset();  // (if it was not done, the next boot looks again at what is missing)
    // The other games' code goes (the start screen and a later compile get the memory back); the loaded one stays for the
    // next boot, as before. Not while a load is ending (it can take a minute): then at the next Shutdown.
    for (auto it = m_kept.begin(); it != m_kept.end();)
      if (int(it->first) != m_loaded && ppc::IrUnload(m_games[it->first].name, false))
        it = Forget(it);
      else
        ++it;
    if (m_games.empty())
      m_disc_read = false;
  }
  void ClearCache() override {}
  const char* GetName() const override { return "PrimeRecompAOT"; }

  void SingleStep() override { m_system.GetInterpreter().SingleStep(); }

  void Run() override
  {
    auto& core_timing = m_system.GetCoreTiming();
    auto& cpu = m_system.GetCPU();
#ifdef _WIN32
    // a stack overflow (deep translated call chains) leaves the crash report stack to run on
    ULONG guarantee = 64 * 1024;
    if (g_filter_installed)
      SetThreadStackGuarantee(&guarantee);
#endif
    SelectGame();
    if (m_loaded >= 0)
      DropHooked();  // HLE patches are applied at boot
    InvalidateModules(0, ~0u);  // a state may have been loaded: every module is checked again
    if (m_sample && m_loaded >= 0)
    {
      std::vector<std::pair<uintptr_t, u32>> jit;
      for (const auto& e : m_all)
        if (!e.resume_of)
          jit.push_back({reinterpret_cast<uintptr_t>(e.fn), e.addr});
      Sampler::Start(std::move(jit));
    }
    struct StopSampler
    {
      ~StopSampler() { Sampler::Stop(); }
    } stop_sampler;
    while (cpu.GetState() == CPU::State::Running)
    {
      // a new slice (as Interpreter::Run): CoreTiming must advance before any cycles run
      core_timing.Advance();
      if (m_exclude_pending)  // PHR_EXCLUDE_AT: the exclusions start now (no translated code on the stack)
      {
        m_exclude_pending = false;
        m_exclude_on = true;
        RebuildTable();
        Status(fmt::format("PHR_EXCLUDE on: {} table rows", m_table.size()));
      }
      if (m_save_pending)  // PHR_SAVE: here no translated code is on the stack and Dolphin's state is current
      {
        m_save_pending = false;
        State::SaveAs(m_system, m_save_path);  // on the CPU thread: saves now
      }
      // Code written while the guest runs outside the game's text (a loader copying the next executable over
      // it, flushing the cache line by line): interpreter slices, checking which executable is in memory at
      // most every 200 ms until it comes back. Checking after every flush made the switch to MP3 (whose start
      // matches the menu's) take minutes.
      const auto now = std::chrono::steady_clock::now();
      if (m_code_dirty && m_current >= 0 && !InText(m_games[m_current], m_ppc.pc) && now < m_next_check)
      {
        RunInterpreterSlice();
        continue;
      }
      if (m_code_dirty || (m_current < 0 && now >= m_next_check))
        SelectGame();
      if (m_current < 0)
      {
        RunInterpreterSlice();
        continue;
      }
      if (m_inval_set)
        ModulesInvalidated();
      if (m_copies.TakeReady())  // compiled copies of patched functions (no translated code is on the stack)
      {
        RebuildTable();
        NameFunctions();
        size_t patched = m_patched.size();
        for (const Module& m : m_mods)
          patched += m.on ? m.patched.size() : 0;
        Status(fmt::format("patched code: {} of {} functions run as compiled copies", m_replaced.size() + m_replaced_mods.size(), patched));
      }
      ppc::Rt& rt = m_rt.New(m_bus, m_table.data(), m_table.size());
      rt.mod = m_mod.data();
      rt.nothrow = true;
      rt.host = this;
      rt.it.spr_log = true;  // mftb through DolphinBus::Spr
      rt.stack_floor = ppc::IrStackFloor();
      if (!m_index.empty())
      {
        rt.index = m_index.data();
        rt.index_lo = m_table.front().addr;
        rt.index_n = u32(m_index.size());
      }
      m_idle_rt = false;
      rt.debug = m_trace;  // OnEnter for every translated function
      rt.idle_entry = m_games[m_loaded].yield;
      rt.idle_cycles = m_idle_cycles;
      ShutGates(rt);
      if (m_profile)
      {
        rt.fallback_hist = &m_prof_ops;  // op << 16 | extended op
        rt.yield_hist = &m_prof_yields;
      }
      FromDolphin(rt);
      m_bus.SetRunning(&rt);
      rt.Run(~0u, ~0u);  // returns only when aborted: yield (pause, stop) or failure
      m_bus.SetRunning(nullptr);
      if (!rt.yielded)  // report the failure's place, not where the code got to while it stopped
      {
        m_cpu.pc = rt.fail_pc;
        m_cpu.lr = rt.fail_lr;
        m_cpu.gpr[1] = rt.fail_sp;
      }
      ToDolphin(rt);
      Report(rt, true);
      if (!rt.yielded)
      {
        Status(fmt::format("FAILED: {} (lr {:08x})", rt.error, LR(m_ppc)));
        PanicAlertFmt("Prime Recomp: {} (pc {:08x}, lr {:08x})", rt.error, m_ppc.pc, LR(m_ppc));
        cpu.Break();
        return;
      }
    }
  }

  // Whenever Dolphin had the CPU: where translated code finds RAM. With data cache emulation or memory watchpoints, every
  // load and store goes through Dolphin's MMU.
  void SetMemory(ppc::Rt& rt)
  {
    auto& memory = m_system.GetMemory();
    rt.SetRam(memory.GetRAM(), memory.GetRamSizeReal(), memory.GetEXRAM(),
              memory.GetEXRAM() ? memory.GetExRamSizeReal() : 0,
              !m_ppc.m_enable_dcache && !m_system.GetPowerPC().GetMemChecks().HasAny(), LogicalMemory());
  }
  // Dolphin's view of the guest's logical address space (the JITs' fastmem arena), if RAM is where translated code expects it
  // (Rt::SetRam). Dolphin remaps it when the BATs change, and takes it down with the memory (Memmap Shutdown).
  u8* LogicalMemory()
  {
    auto& memory = m_system.GetMemory();
    if (m_no_arena)
      return nullptr;
    if (!memory.GetLogicalBase())
    {
      if (!memory.InitFastmemArena())
      {
        m_no_arena = true;
        Status("no view of the guest's memory: loads and stores take the slow path");
        return nullptr;
      }
      m_system.GetMMU().DBATUpdated();
    }
    if (m_dbat_seen != memory.GetDBATGeneration())
    {
      m_dbat_seen = memory.GetDBATGeneration();
      const u32 before = m_unmapped;
      m_unmapped = FindUnmapped();
      if (m_unmapped && m_unmapped != before)
        Status(fmt::format("{:08x} is not mapped to RAM: loads and stores take the slow path", m_unmapped));
      else if (!m_unmapped && before)
        Status("RAM is mapped: loads and stores take the fast path");
    }
    return m_unmapped ? nullptr : memory.GetLogicalBase();
  }
  // The first address in RAM that the DBATs or Dolphin's view do not have where translated code expects it; 0: none
  u32 FindUnmapped() const
  {
    auto& memory = m_system.GetMemory();
    if (!memory.IsLogicalViewComplete())
      return 0x80000000u;
    const auto& dbat = m_system.GetMMU().GetDBATTable();
    for (const auto& [start, size] : {std::pair{0x80000000u, memory.GetRamSizeReal()}, std::pair{0x90000000u, memory.GetExRamSizeReal()}})
      for (u32 a = start; a - start < size; a += PowerPC::BAT_PAGE_SIZE)
      {
        const u32 bat = dbat[a >> PowerPC::BAT_INDEX_SHIFT];
        if (!(bat & PowerPC::BAT_MAPPED_BIT) && a > 0x90000000u)  // the games leave out the end of MEM2 (from 0x93800000)
          continue;
        if (!(bat & PowerPC::BAT_MAPPED_BIT) || !(bat & PowerPC::BAT_PHYSICAL_BIT) || (bat & PowerPC::BAT_RESULT_MASK) != (a & 0x3FFFFFFF))
          return a;
      }
    return 0;
  }

  // While the interpreter runs (m_ppc is current): is there translated code for pc? CanResume looks at the guest stack
  // through m_cpu's r1 and MSR.
  bool CanEnter(ppc::Rt& rt)
  {
    const u32 pc = m_ppc.pc;
    if (rt.Lookup(pc))
      return true;
    m_cpu.gpr[1] = m_ppc.gpr[1];
    m_cpu.msr = m_ppc.msr.Hex;
    return rt.CanResume(pc);
  }

  // ---- RtHost
  void Interpret(ppc::Rt& rt, u32 stop_sp) override
  {
    CheckSp(rt, "interpret");
    ToDolphin(rt);
    auto& interpreter = m_system.GetInterpreter();
    for (;;)
    {
      if (m_ppc.downcount <= 0 && !ServiceDolphin(rt))
        break;
      if (m_trace)
        m_ring[m_ring_pos++ % m_ring.size()] = {m_ppc.pc | 1, m_ppc.gpr[1], LR(m_ppc), rt.native_entries + rt.interp_steps,
                                                m_ppc.gpr[3], m_ppc.gpr[4], m_ppc.gpr[31], 0, m_cpu.msr, m_ppc.msr.Hex};
      // a module's code: translated from here on, if it is one we know
      if (CheckModule(rt, m_ppc.pc) && (rt.aborted || CanEnter(rt)))
        break;
      if (m_profile)
        m_prof_interp[m_ppc.pc]++;
      if (m_ppc.pc == m_calllog_pc && !m_calllog_path.empty())
        LogCall();
      const u32 from = m_ppc.pc;
      m_ppc.downcount -= interpreter.SingleStepInner();
      rt.interp_steps++;
      if (m_ppc.pc == from - 8)
        SkipIfIdleLoop();
      if (CodeChanged())  // the running code changed: no translated function may run before Run checks it
      {
        rt.Unwind();
        break;
      }
      const u32 pc = m_ppc.pc, sp = m_ppc.gpr[1];
      if (sp > stop_sp || CanEnter(rt) || rt.AtStop(pc, sp))
        break;
    }
    FromDolphin(rt);
  }

  void Exec(ppc::Rt& rt, u32 pc, u32) override
  {
    if (m_profile)
      m_prof_exec[pc]++;
    ToDolphin(rt);
    m_ppc.pc = m_ppc.npc = pc;
    m_ppc.downcount -= m_system.GetInterpreter().SingleStepInner();
    FromDolphin(rt);
    if (CodeChanged())  // icbi / cache flash on the running code (OSExec): stop translated code now
      rt.Unwind();
  }

  bool Replaced(u32 entry) override { return m_replaced.count(entry) || m_replaced_mods.count(entry); }

  // ends the slice as a device would (the cycles not run are not counted)
  void InterruptsOn(ppc::Rt& rt) override
  {
    if (!(m_ppc.Exceptions & (EXCEPTION_EXTERNAL_INT | EXCEPTION_DECREMENTER)))
      return;
    m_ppc.downcount = rt.Downcount();
    m_system.GetCoreTiming().ForceExceptionCheck(0);
    rt.SetDowncount(m_ppc.downcount);
  }

  void OnEnter(ppc::Rt& rt, u32 entry) override
  {
    u32 slot = 0;
    if (const u8* p = m_system.GetMemory().GetPointerForRange(m_cpu.gpr[1] + 4, 4))
      slot = Common::swap32(p);
    m_ring[m_ring_pos++ % m_ring.size()] = {entry, m_cpu.gpr[1], m_cpu.lr, rt.native_entries + rt.interp_steps,
                                            m_cpu.gpr[3], m_cpu.gpr[4], m_cpu.gpr[31], slot, m_cpu.msr, m_ppc.msr.Hex};
    CheckSp(rt, "entry");
  }
  // first time r1 is outside RAM: the recent translated entries (PHR_TRACE=1)
  void CheckSp(ppc::Rt& rt, const char* where)
  {
    const u32 sp = m_cpu.gpr[1];
    if (!m_trace || m_sp_reported || (sp >= 0x80000000u && sp < 0x81800000u))
      return;
    m_sp_reported = true;
    Status(fmt::format("BAD r1 {:08x} at {} pc {:08x} lr {:08x} msr {:08x}; last events (pc r1 lr, odd pc = interpreted):", sp, where,
                       m_cpu.pc, m_cpu.lr, m_cpu.msr));
    for (size_t k = m_ring.size(); k-- > 0;)
    {
      const auto& e = m_ring[(m_ring_pos + k) % m_ring.size()];
      Status(fmt::format("  {:08x} {:08x} {:08x}  #{}  r3 {:08x} r4 {:08x} r31 {:08x} [r1+4] {:08x} msr {:08x}/{:08x}",
                         e.entry, e.sp, e.lr, e.n, e.r3, e.r4, e.r31, e.slot, e.msr, e.dmsr));
    }
  }

  void Service(ppc::Rt& rt) override
  {
    CheckSp(rt, "service");
    if (m_trace)
      m_ring[m_ring_pos++ % m_ring.size()] = {0x5E5E5E5E, m_cpu.gpr[1], m_cpu.pc, rt.native_entries + rt.interp_steps,
                                              m_cpu.gpr[3], m_cpu.gpr[4], m_cpu.gpr[31], 0};
    ToDolphin(rt);
    ServiceDolphin(rt);
    FromDolphin(rt);
    if (CodeChanged())  // code written during the slice (PrimeHack patches, OSExec): stop translated code now
      rt.Unwind();
  }

private:
  // Code was invalidated and translated code must stop now: the executable's (Run checks it), or a module's in the
  // table (done here). A new module being loaded is neither.
  bool CodeChanged() { return m_code_dirty || (m_inval_set && ModulesInvalidated()); }

  // Dolphin's state is current: next slice (events, external interrupts); false = yielded
  bool ServiceDolphin(ppc::Rt& rt)
  {
    Report(rt, false);
    // Run does these once the translated code has unwound
    if (m_save_pending || m_exclude_pending || m_copies.Ready())
    {
      rt.Unwind();
      return false;
    }
    m_system.GetCoreTiming().Advance();
    if (m_system.GetCPU().GetState() == CPU::State::Running)
      return true;
    rt.Unwind();
    return false;
  }

  // ---- diagnostics
  void Status(const std::string& line)
  {
    if (m_status_path.empty())
      return;
    if (FILE* f = OpenAppend(m_status_path))
    {
      std::fprintf(f, "%s\n", line.c_str());
      std::fclose(f);  // (to storage every 10 s: StatusSync)
    }
  }
  // Android: " rss N MB" of this process, for the status line. (Read with stdio: File::ReadFileToString sizes its read by the
  // file's size, which procfs gives as 0, so it read nothing. The GPU's share, /sys/class/kgsl/kgsl/proc/<pid>, is denied to
  // apps by SELinux; it is mapped into the process, so RSS includes it.)
  static std::string MemoryUse()
  {
#ifdef ANDROID
    long pages = 0;
    if (std::FILE* f = std::fopen("/proc/self/statm", "r"))
    {
      if (std::fscanf(f, "%*ld %ld", &pages) != 1)
        pages = 0;
      std::fclose(f);
    }
    return fmt::format("  rss {} MB", pages * sysconf(_SC_PAGESIZE) >> 20);
#else
    return {};
#endif
  }
  void Report(const ppc::Rt& rt, bool now)
  {
    using Clock = std::chrono::steady_clock;
    const auto t = Clock::now();
    if (m_fiforec_frames > 0 && std::chrono::duration<double>(t - m_start).count() >= m_fiforec_secs)
    {
      auto& recorder = m_system.GetFifoRecorder();
      const std::string path = m_fiforec_path;
      Status(fmt::format("FIFO recording: {} frames -> {}", m_fiforec_frames, path));
      recorder.StartRecording(m_fiforec_frames, [&recorder, path] {
        const bool ok = recorder.GetRecordedFile() && recorder.GetRecordedFile()->Save(path);
        INFO_LOG_FMT(CORE, "PrimeRecomp: FIFO log {}: {}", path, ok ? "saved" : "FAILED");
        if (FILE* f = std::fopen((path + ".done").c_str(), "w"))
        {
          std::fputs(ok ? "saved\n" : "failed\n", f);
          std::fclose(f);
        }
      });
      m_fiforec_frames = 0;
    }
    for (Poke& pk : m_pokes)
    {
      if (pk.done || t < m_start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(pk.secs)))
        continue;
      pk.done = true;
      auto& memory = m_system.GetMemory();
      const char* c = pk.chain.c_str();
      char* end;
      u32 cur = static_cast<u32>(std::strtoul(c, &end, 16));
      for (c = end; *c == '*' || *c == '+';)
      {
        const bool deref = *c == '*';
        const u32 off = static_cast<u32>(std::strtoul(c + 1, &end, 16));
        c = end;
        cur = deref ? memory.Read_U32((cur + off) & 0x3FFFFFFF) : cur + off;
      }
      if ((cur & 0xFE000000) == 0x80000000)
        memory.Write_U32(pk.value, cur & 0x3FFFFFFF);
      Status(fmt::format("poke {} -> {:08x} = {:x}", pk.chain, cur, pk.value));
    }
    if (m_shot_secs > 0 && t >= m_next_shot)
    {
      if (m_next_shot != Clock::time_point{})
        Core::SaveScreenShot();
      m_next_shot = t + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(m_shot_secs));
    }
    if (const u32 n = m_system.GetMemory().GetStrayCount(); n != m_strays)
    {
      if (n)
        Status(fmt::format("STRAY access at {:08x} (pages so far: {}): not RAM, the game goes on", m_system.GetMemory().GetStrayAddress(), n));
      m_strays = n;
    }
    if (!now && t < m_next_status)
      return;
    // PHR_SAVE: FILE.go appears = save a state to FILE (at Run's next slice; see ServiceDolphin)
    if (!m_save_path.empty() && File::Exists(m_save_path + ".go") && File::Delete(m_save_path + ".go"))
      m_save_pending = true;
    m_next_status = t + std::chrono::milliseconds(IoStats::on ? 100 : 2000);
    const double secs = std::chrono::duration<double>(t - m_start).count();
    if (!m_exclude_on && !m_exclude.empty() && secs >= m_exclude_at)
      m_exclude_pending = true;
    if (m_crash_test > 0 && secs >= m_crash_test)
    {
      Status("PHR_CRASH_TEST: a fault on purpose");
      *static_cast<volatile int*>(nullptr) = 0;
    }
    const double emu = double(m_system.GetCoreTiming().GetTicks()) / m_system.GetSystemTimers().GetTicksPerSecond();
    Status(fmt::format("{:7.1f} s  emu {:7.2f} s  native entries {} (resumed {})  interpreted {}  fallback ops {}  idle yields {}  idle loops {}  deep unwinds {}  slices cut {} ({} cycles)  "
                       "pc {:08x}  lr {:08x}  msr {:08x}{}{}",
                       secs, emu, m_entries + rt.native_entries, m_resumes + rt.resumes, m_interp + rt.interp_steps,
                       m_fallbacks + rt.fallback_ops, m_yields + rt.idle_yields, m_idle_loops, m_deep + rt.deep_unwinds, m_bus.Cuts(), m_bus.CutCycles(), m_cpu.pc, m_cpu.lr, m_cpu.msr,
                       now ? (rt.yielded ? "  (unwound)" : "  (stopped)") : "", MemoryUse()));
    Status("          stack: r1 " + BackTrace());
    Status("          " + FifoState());
    if (IoStats::on)
      Status(IoStats::Line(m_system.GetSystemTimers().GetTicksPerSecond()));
    if (m_profile && m_current < 0)  // interpreter only (loader, reboot): the code around pc and lr
    {
      std::string line = "          code:";
      for (u32 base : {m_cpu.pc & ~3u, m_cpu.lr & ~3u})
        for (u32 a = base - 0x20; a < base + 0x20; a += 4)
          if (const u8* p = m_system.GetMemory().GetPointerForRange(a, 4))
            line += fmt::format(" {:08x}={:08x}", a, Common::swap32(p));
      Status(line);
    }
    if ((m_profile || m_sample) && t >= m_next_prof)
    {
      m_next_prof = t + std::chrono::seconds(10);
      if (m_profile)
      {
        DumpProfile("interpreted", m_prof_interp, true);
        DumpProfile("exec", m_prof_exec);
        DumpProfile("fallback ops (op<<16|xo)", m_prof_ops);
        DumpProfile("idle yields by caller", m_prof_yields);
      }
      if (m_sample)
        Status("          " + Sampler::Report(45));
    }
    if (now)
    {
      m_entries += rt.native_entries;
      m_resumes += rt.resumes;
      m_interp += rt.interp_steps;
      m_fallbacks += rt.fallback_ops;
      m_yields += rt.idle_yields;
      m_deep += rt.deep_unwinds;
    }
  }

  // PHR_PROFILE=1: the hottest pcs (cumulative)
  void DumpProfile(const char* what, const std::unordered_map<u32, u64>& h, bool code = false)
  {
    std::vector<std::pair<u64, u32>> v;
    for (const auto& [pc, n] : h)
      v.push_back({n, pc});
    const size_t k = std::min<size_t>(v.size(), 40);
    std::partial_sort(v.begin(), v.begin() + k, v.end(), std::greater<>());
    if (code)
    {
      u64 vectors = 0, all = 0;
      std::map<u32, u64> functions;
      for (const auto& [pc, n] : h)
      {
        all += n;
        if (pc < 0x3000)
          vectors += n;
        else if (auto it = std::upper_bound(m_funcs.begin(), m_funcs.end(), pc); it != m_funcs.begin())
          functions[*std::prev(it)] += n;  // (modules: under the executable's last function)
      }
      std::vector<std::pair<u64, u32>> top;
      for (const auto& [f, n] : functions)
        top.push_back({n, f});
      std::sort(top.begin(), top.end(), std::greater<>());
      std::string by = fmt::format("          interpreted: {} in all, {} in exception vectors, {} elsewhere; by function:", all, vectors, all - vectors);
      for (size_t i = 0; i < std::min<size_t>(top.size(), 25); i++)
        by += fmt::format(" {:08x}:{}{}", top[i].second, top[i].first, m_patched.count(top[i].second) ? "(patched)" : "");
      Status(by);
    }
    std::string line = fmt::format("          top {} ({} pcs):", what, h.size());
    for (size_t i = 0; i < k; i++)
      line += fmt::format(" {:08x}:{}", v[i].second, v[i].first);
    Status(line);
    if (!code)
      return;
    // the instructions at the top pcs (code outside the DOLs, e.g. the loader OSExec copies in)
    line = "          code:";
    for (size_t i = 0; i < std::min<size_t>(k, 16); i++)
    {
      const u8* p = m_system.GetMemory().GetPointerForRange(v[i].second, 4);
      line += p ? fmt::format(" {:08x}={:08x}", v[i].second, Common::swap32(p)) : fmt::format(" {:08x}=?", v[i].second);
    }
    Status(line);
  }

  // guest call stack from r1 (back chain at [sp], saved LR at [sp+4] of the caller's frame)
  std::string BackTrace() const
  {
    auto& memory = m_system.GetMemory();
    auto rd = [&](u32 a, u32* v) {
      const u8* p = memory.GetPointerForRange(a, 4);
      if (!p)
        return false;
      *v = Common::swap32(p);
      return true;
    };
    std::string out = fmt::format("{:08x}:", m_cpu.gpr[1]);
    u32 sp = m_cpu.gpr[1];
    for (int i = 0; i < 12 && sp >= 0x80000000u && sp < 0x81800000u; i++)
    {
      u32 next = 0, lr = 0;
      if (!rd(sp, &next) || !next || !rd(next + 4, &lr))
        break;
      out += fmt::format(" {:08x}", lr);
      if (next <= sp)
        break;
      sp = next;
    }
    return out;
  }

  void RunInterpreterSlice()
  {
    auto& interpreter = m_system.GetInterpreter();
    while (m_ppc.downcount > 0)
    {
      if (m_profile)
        m_prof_interp[m_ppc.pc]++;
      const u32 from = m_ppc.pc;
      m_ppc.downcount -= interpreter.SingleStepInner();
      m_interp++;
      if (m_ppc.pc == from - 8)
        SkipIfIdleLoop();
    }
    FromDolphinIdle();
  }

  // Idle skip for busy-wait loops the interpreter runs (PHR_SKIP_IDLE, default on), as Dolphin's JIT does for
  // the loops PPCAnalyzer::IsBusyWaitLoop finds: the guest just branched back to pc from pc+8, and pc holds
  //   lwz/lhz/lbz rD, d(rA)   (rA != rD)
  //   cmpwi/cmplwi crN, rD, imm
  //   bc crN (no CTR), back to pc
  // Nothing in it writes memory or changes rA, so only an interrupt or a device (a CoreTiming event) can end
  // it: the rest of the slice is idle (CoreTiming::Idle), and the next Advance jumps to the next event. The
  // OSExec loader waits like this at 81339ba0 (~430M interpreted instructions, ~8 s per game switch).
  void SkipIfIdleLoop()
  {
    if (!m_skip_idle)
      return;
    const u32 pc = m_ppc.pc;
    const u8* p = m_system.GetMemory().GetPointerForRange(pc, 12);
    if (!p)
      return;
    if (!IsIdleLoop(Common::swap32(p), Common::swap32(p + 4), Common::swap32(p + 8)))
      return;
    m_idle_loops++;
    m_system.GetCoreTiming().Idle();
  }
  static bool IsIdleLoop(u32 load, u32 cmp, u32 br)
  {
    const u32 op = load >> 26;
    const u32 rd = (load >> 21) & 31, ra = (load >> 16) & 31;
    if ((op != 32 && op != 40 && op != 34) || ra == rd)  // lwz, lhz, lbz
      return false;
    const u32 cop = cmp >> 26;
    const u32 crf = (cmp >> 23) & 7;
    if ((cop != 11 && cop != 10) || ((cmp >> 21) & 3) != 0 || ((cmp >> 16) & 31) != rd)  // cmpwi/cmplwi, L=0
      return false;
    const u32 bo = (br >> 21) & 31, bi = (br >> 16) & 31;
    const s32 bd = s32(s16(br & 0xfffc));
    return (br >> 26) == 16 && (br & 3) == 0 && bd == -8 && (bo & 4) != 0 && (bo & 16) == 0 && bi / 4 == crf;
  }
  // status and screenshots while no translated code runs
  void FromDolphinIdle()
  {
    ppc::Rt& idle = *m_rt.Get();  // (its counts were added up when it ended)
    if (!m_idle_rt)
      m_rt.New(m_bus, nullptr, 0);
    m_idle_rt = true;
    m_cpu.pc = m_ppc.pc;
    m_cpu.lr = LR(m_ppc);
    m_cpu.msr = m_ppc.msr.Hex;
    m_cpu.gpr[1] = m_ppc.gpr[1];
    Report(idle, false);
  }

  // ---- state copies (Rt::c <-> PowerPCState)
  void ToDolphin(ppc::Rt& rt)
  {
    const ppc::Cpu& c = m_cpu;
    m_ppc.pc = m_ppc.npc = c.pc;
    std::memcpy(m_ppc.gpr, c.gpr, sizeof(c.gpr));
    static_assert(sizeof(m_ppc.ps) == sizeof(c.ps));
    std::memcpy(m_ppc.ps, c.ps, sizeof(c.ps));
    for (int i = 0; i < 8; i++)  // SO is the one difference (interp.h)
      m_ppc.cr.fields[i] = c.crf[i] ^ (((c.crf[i] >> 62) & 1) << 59);
    LR(m_ppc) = c.lr;
    CTR(m_ppc) = c.ctr;
    m_ppc.spr[SPR_HID2] = c.hid2;
    m_ppc.spr[SPR_SRR0] = c.srr0;
    m_ppc.spr[SPR_SRR1] = c.srr1;
    for (int i = 0; i < 8; i++)
      m_ppc.spr[SPR_GQR0 + i] = c.gqr[i];
    m_ppc.xer_ca = c.xer_ca;
    m_ppc.xer_so_ov = c.xer_so_ov;
    m_ppc.xer_stringctrl = c.xer_stringctrl;
    m_ppc.fpscr.Hex = c.fp.fpscr;
    m_ppc.reserve = c.reserve;
    m_ppc.reserve_address = c.reserve_addr;
    m_ppc.downcount = rt.Downcount();
    if (m_ppc.msr.Hex != c.msr)
    {
      m_ppc.msr.Hex = c.msr;
      m_system.GetPowerPC().MSRUpdated();
    }
  }

  void FromDolphin(ppc::Rt& rt)
  {
    ppc::Cpu& c = m_cpu;
    c.pc = m_ppc.pc;
    std::memcpy(c.gpr, m_ppc.gpr, sizeof(c.gpr));
    std::memcpy(c.ps, m_ppc.ps, sizeof(c.ps));
    for (int i = 0; i < 8; i++)
      c.crf[i] = m_ppc.cr.fields[i] ^ (((m_ppc.cr.fields[i] >> 62) & 1) << 59);
    c.lr = LR(m_ppc);
    c.ctr = CTR(m_ppc);
    c.msr = m_ppc.msr.Hex;
    c.hid2 = m_ppc.spr[SPR_HID2];
    c.srr0 = m_ppc.spr[SPR_SRR0];
    c.srr1 = m_ppc.spr[SPR_SRR1];
    for (int i = 0; i < 8; i++)
      c.gqr[i] = m_ppc.spr[SPR_GQR0 + i];
    c.xer_ca = m_ppc.xer_ca;
    c.xer_so_ov = m_ppc.xer_so_ov;
    c.xer_stringctrl = m_ppc.xer_stringctrl;
    c.fp.fpscr = m_ppc.fpscr.Hex;
    c.fp.msr = c.msr;
    c.reserve = m_ppc.reserve;
    c.reserve_addr = m_ppc.reserve_address;
    rt.SetDowncount(m_ppc.downcount);
    SetMemory(rt);  // (and MSR.DR)
  }

  // direct index for Rt::Find (the first row at an address: a function's entry before a resume point)
  void BuildIndex()
  {
    m_index.clear();
    if (m_table.empty())
      return;
    if (!m_dol_rows)  // (PHR_RANGE=none, with modules)
    {
      m_table.clear();
      for (auto& m : m_mods)
        m.on = false;
      m_rso_lo = kMem1End;
      return;
    }
    // with modules: up to the end of MEM1, where the game puts them
    const u32 last = m_mods.empty() ? m_table.back().addr : kMem1End - 4;
    m_index.assign((last - m_table.front().addr) / 4 + 1, 0);
    for (size_t i = m_dol_rows; i-- > 0;)
      m_index[(m_table[i].addr - m_table.front().addr) / 4] = u32(i + 1);
  }

  // Functions Dolphin hooks or replaces (HLE, patched after boot) must run where the hook is checked: the
  // interpreter, at the function's start. Translated calls would skip it, so those functions leave the table.
  void DropHooked()
  {
    const size_t before = m_dol_rows;
    RebuildTable();
    if (m_dol_rows < before)
      Status(fmt::format("HLE hooks: {} table rows left to the interpreter", before - m_dol_rows));
  }


  // ---- the DOL the code was translated from
  static bool InText(const Game& g, u32 pc)
  {
    for (const Text& t : g.text)
      if (pc - t.addr < t.bytes.size())
        return true;
    return false;
  }

  u32 FirstDifference(const Game& g) const
  {
    auto& memory = m_system.GetMemory();
    for (const auto& t : g.text)
    {
      const u8* p = memory.GetPointerForRange(t.addr, t.bytes.size());
      if (!p)
        return t.addr;
      for (size_t i = 0; i < t.bytes.size(); i += 4)
        if (std::memcmp(p + i, t.bytes.data() + i, 4) != 0)
          return t.addr + u32(i);
    }
    return 0;
  }
  // Whether g's text is in memory, apart from at most kMaxPatched words (their addresses into `patched`)
  static constexpr size_t kMaxPatched = 4096;
  bool Differences(const Game& g, std::vector<u32>& patched) const
  {
    patched.clear();
    auto& memory = m_system.GetMemory();
    for (const auto& t : g.text)
    {
      const u8* p = memory.GetPointerForRange(t.addr, t.bytes.size());
      if (!p)
        return false;
      if (std::memcmp(p, t.bytes.data(), t.bytes.size()) == 0)
        continue;
      for (size_t i = 0; i < t.bytes.size(); i += 4)
        if (std::memcmp(p + i, t.bytes.data() + i, 4) != 0)
        {
          if (patched.size() == kMaxPatched)
            return false;
          patched.push_back(t.addr + u32(i));
        }
    }
    return true;
  }

  Core::System& m_system;
  PowerPC::PowerPCState& m_ppc;
  ppc::Cpu& m_cpu;  // m_rt's
  DolphinBus m_bus;
  RtPlace m_rt;
  std::vector<ppc::AotEntry> m_table;
  std::vector<u32> m_index;
  std::vector<ppc::AotEntry> m_all;  // the loaded game's rows (m_table: without hooked and patched functions)
  std::vector<ppc::IrBody> m_bodies;  // the loaded game's function bodies (ppc2ll !phr.body), sorted by lo
  u32 m_bodies_max = 0;               // the longest body range
  // RSO modules of the loaded game
  struct Module
  {
    bool on = false;       // in memory at `at` (its .bss at `bss`), its functions in the table
    u32 at = 0, bss = 0;
    size_t first = 0, rows = 0;  // its rows, counted from m_dol_all in m_all, m_dol_rows in m_table
    std::set<u32> words;         // code words that differ from ours (PrimeHack's patches; link addresses)
    Patches patches;             // those words as they are in memory
    std::set<u32> patched;       // the functions holding them (link addresses): their compiled copies run, or the interpreter
  };
  static constexpr u32 kMem1End = 0x81800000;
  static constexpr u32 kNoAddr = 1;  // a module row that is not in use (no code is there)
  // (shared with m_kept: it holds every module's code; never null)
  static std::shared_ptr<const phr::xlat::RsoSet> NoRsos()
  {
    static const auto none = std::make_shared<const phr::xlat::RsoSet>();
    return none;
  }
  std::shared_ptr<const phr::xlat::RsoSet> m_rsos = NoRsos();
  // Each game's code as loaded, kept for the next switch to it (its JIT slot stays linked; memory: its code, ~0.1-0.2 GB;
  // Shutdown frees all but the loaded game's, as one game was kept before)
  struct Kept
  {
    std::vector<ppc::AotEntry> all;
    std::vector<ppc::IrBody> bodies;
    std::shared_ptr<const phr::xlat::RsoSet> rsos;
    u64 id = 0;  // PatchedCode's name for this load
  };
  std::map<size_t, Kept> m_kept;
  u64 m_load_id = 0;
  std::map<size_t, Kept>::iterator Forget(std::map<size_t, Kept>::iterator it)
  {
    if (it == m_kept.end())
      return it;
    m_copies.Close(it->second.id);
    return m_kept.erase(it);
  }
  std::vector<Module> m_mods;
  std::vector<u32> m_mod;              // Rt::mod
  size_t m_dol_all = 0, m_dol_rows = 0;  // the DOL's rows in m_all / m_table
  std::atomic<u32> m_rso_lo{kMem1End};  // modules can be from here (the end of the executable's text) to kMem1End
  u32 m_rso_max = 0;                   // the largest module
  std::unordered_set<u32> m_tried;     // pages where CheckModule found no module since their code was last invalidated
  u32 m_seen_page = 0;                 // the last one
  u32 m_in_lo = 0, m_in_size = 0;      // the code of the known module CheckModule was last asked about
  std::mutex m_inval_mutex;            // m_inval: CodeInvalidated may run on another thread
  std::vector<std::pair<u32, u32>> m_inval;
  std::atomic<bool> m_inval_set{false};
  u32 m_range_lo = 0, m_range_hi = ~0u;  // PHR_RANGE
  std::vector<std::pair<u32, u32>> m_exclude;  // PHR_EXCLUDE
  bool Excluded(u32 f) const
  {
    if (!m_exclude_on)
      return false;
    for (const auto& [lo, hi] : m_exclude)
      if (f >= lo && f < hi)
        return true;
    return false;
  }
  bool m_no_resume = false;              // PHR_RESUME=0
  std::vector<u32> m_funcs;  // entries of the loaded game's translated functions, sorted
  std::set<u32> m_patched;   // those holding patched words now: their compiled copies run, or the interpreter
  Patches m_patch_words;     // the executable's patched words
  std::unordered_set<u32> m_replaced;                // functions whose row is a compiled copy: the executable's,
  std::unordered_map<u32, size_t> m_replaced_mods;   // and the modules' (where they are now -> module)
  u64 m_code_id = 0;         // Kept::id of the loaded game
  bool m_use_copies = true;  // PHR_PATCHED
  bool m_loader_disc = true;  // PHR_LOADER_DISC
  PatchedCode m_copies{[this](const std::string& line) { Status(line); }};
  std::vector<u32> m_gates;  // functions left out of the table (hooks, patches), where they are now (ShutGates)
  bool m_no_arena = false;
  u32 m_unmapped = 0;        // FindUnmapped's answer for the DBATs of generation m_dbat_seen
  u32 m_dbat_seen = 0;
  u32 m_strays = 0;          // Memmap's stray accesses in the status file
  bool m_idle_rt = false;    // m_rt is FromDolphinIdle's
  std::vector<Game> m_games;
  bool m_from_disc = false, m_disc_read = false;
  bool m_disc_id_read = false;  // m_disc_id is of this boot's disc
  std::string m_disc_id;
  bool m_prepared = false;              // PrepareAll is done
  std::unique_ptr<Preparation> m_prep;  // or under way
  std::string m_prep_error;             // what went wrong, to be shown after the load (LoadGame)
  std::unique_ptr<PendingLoad> m_load;  // the load in progress, if any. Its threads use Status: the destructor ends it first
  int m_loaded = -1;   // the game whose code is in m_table
  // the game in memory, its code loaded (-1: interpreter only). Written on the CPU thread; read by
  // CodeInvalidated, which may run on another thread (breakpoints from the UI).
  std::atomic<int> m_current{-1};
  std::atomic<bool> m_code_dirty{false};
  std::chrono::steady_clock::time_point m_next_check{};
  std::string m_status_path;
  StatusSync m_status_sync;
  int m_crash_test = 0;
  double m_shot_secs = 0;
  struct Poke
  {
    double secs = 0;
    std::string chain;
    u32 value = 0;
    bool done = false;
  };
  std::vector<Poke> m_pokes;
  double m_fiforec_secs = 0;
  int m_fiforec_frames = 0;
  std::string m_fiforec_path;
  std::string m_save_path;
  bool m_save_pending = false;
  bool m_exclude_pending = false, m_exclude_on = true;  // PHR_EXCLUDE_AT
  double m_exclude_at = 0;
  std::chrono::steady_clock::time_point m_start = std::chrono::steady_clock::now(), m_next_status{}, m_next_shot{};
  u64 m_entries = 0, m_resumes = 0, m_interp = 0, m_fallbacks = 0, m_yields = 0, m_deep = 0;
  u64 m_idle_loops = 0;  // idle skips in interpreted busy-wait loops (SkipIfIdleLoop)
  bool m_skip_idle = true;
  int m_idle_cycles = 0;
  bool m_trace = false, m_sp_reported = false, m_profile = false, m_sample = false;
  // PHR_CALLLOG
  u32 m_calllog_pc = 0;
  std::string m_calllog_path;
  std::map<std::string, u32> m_calllog_ids;  // argument bytes -> call id (the marker PHR_CALLLOG_GPU sees)
  std::string GuestHex(u32 at, u32 size) const
  {
    const u64 end = u64{at} + size;  // MEM1 or MEM2, cached views only
    if (!((at >= 0x80000000u && end <= kMem1End) || (at >= 0x90000000u && end <= 0x94000000u)))
      return "-";
    const u8* p = m_system.GetMemory().GetPointerForRange(at & 0x3FFFFFFFu, size);
    if (!p)
      return "-";
    std::string s;
    for (u32 i = 0; i < size; i++)
      s += fmt::format("{:02x}", p[i]);
    return s;
  }
  u32 GuestWord(u32 at) const
  {
    const std::string w = GuestHex(at, 4);
    return w == "-" ? 0 : static_cast<u32>(std::strtoul(w.c_str(), nullptr, 16));
  }
  // Prime 3's CCubeMaterial::SetCurrent(model flags, surface*, material set): the model flags, the material's record (0x3c
  // bytes), its texture slots (0x1e), the engine's mode switches (8066fe04: 8, 8066fe1c: 12; alpha buffer type 8066b95b: 1, 805cfd40: 12) and per pass its data (15 bytes), slot (8) and texture coordinate animation (48, or -).
  std::string Prime3Call(u32 flags, u32 surface, u32 set) const
  {
    const s8 variant = static_cast<s8>(GuestWord(flags + 4) >> 16);
    const u32 material = GuestWord(GuestWord(surface) + 0xc) + variant * GuestWord(GuestWord(set));
    const u32 record = GuestWord(set + 0x28) + material * 0x3c;
    std::string key = GuestHex(flags, 0x18) + " " + GuestHex(record, 0x3c) + " " +
                      GuestHex(GuestWord(set + 0x3c) + material * 0x1e, 0x1e) + " " + GuestHex(0x8066fe04, 8) +
                      GuestHex(0x8066fe1c, 12) + GuestHex(0x8066b95b, 1) + GuestHex(0x805cfd40, 12);
    const u32 passes = GuestWord(record + 0x10) >> 3 & 0xfff;
    for (u32 i = 0; i < 12; i++)
    {
      if (!(passes >> i & 1))
        continue;
      const u32 n = GuestWord(record + 0x16 + 2 * i) >> 16;  // (records are not aligned)
      const u32 pass = GuestWord(set + 0x20) + n * 15;
      const std::string bytes = GuestHex(pass, 15);
      const u32 anim = bytes.size() == 30 ? static_cast<u32>(std::strtoul(bytes.substr(22).c_str(), nullptr, 16)) : 0;
      key += fmt::format(" {}:{}:{}:{}", i, bytes, GuestHex(GuestWord(set + 0x44) + n * 8, 8), anim ? GuestHex(anim, 48) : "-");
    }
    return key;
  }
  void LogCall()
  {
    const u32 r3 = m_ppc.gpr[3], r4 = m_ppc.gpr[4];
    std::string data = "-";
    if (const std::string w = GuestHex(r3, 4); w != "-")
      data = GuestHex(static_cast<u32>(std::strtoul(w.c_str(), nullptr, 16)), 2048);
    static const std::string game = Env("PHR_LISTGEN_GAME", "1");
    const std::string key =
        game == "3" ? Prime3Call(r3, r4, m_ppc.gpr[5]) : GuestHex(r4 + (game == "2" ? 4 : 0), 8) + " " + data;
    const auto [it, is_new] = m_calllog_ids.emplace(key, static_cast<u32>(m_calllog_ids.size() + 1));
    // A marker in the command stream (BP 0x6F = call id): with PHR_CALLLOG_GPU the video side ties the draws that follow
    // to this call. Written between two of the game's GX calls (this is a function entry), so no BP mask pair is split.
    auto& gp = m_system.GetGPFifo();
    gp.Write8(0x61);
    gp.Write32(0x6F000000u | (it->second & 0xFFFFFF));
    if (!is_new)
      return;
    PhrListGen::NoteCall(it->second, key);
    if (FILE* f = OpenAppend(m_calllog_path))
    {
      fmt::print(f, "{:.2f} id {} lr {:08x} r3 {:08x} r4 {:08x} r5 {:08x} r6 {:08x} r7 {:08x} {}\n",
                 std::chrono::duration<double>(std::chrono::steady_clock::now() - m_start).count(), it->second,
                 LR(m_ppc), r3, r4, m_ppc.gpr[5], m_ppc.gpr[6], m_ppc.gpr[7], key);
      std::fclose(f);
    }
  }
  std::unordered_map<u32, u64> m_prof_interp, m_prof_exec, m_prof_ops, m_prof_yields;
  std::chrono::steady_clock::time_point m_next_prof{};
  struct Entry
  {
    u32 entry, sp, lr;
    u64 n;
    u32 r3 = 0, r4 = 0, r31 = 0, slot = 0, msr = 0, dmsr = 0;
  };
  std::array<Entry, 160> m_ring{};  // entry | 1: an interpreted step at that pc
  size_t m_ring_pos = 0;
};

std::mutex s_prepare_mutex;  // PrepareGames

std::unique_ptr<AotCore> s_core;
bool s_tried = false;
}  // namespace

LoadProgress GetLoadProgress()
{
  std::lock_guard<std::mutex> lock(s_progress_mutex);
  LoadProgress p{.game = s_progress_game, .all = s_progress_all, .waiting = s_progress_waiting};
  if (!s_progress)
    return p;
  const JobProgress& job = *s_progress;
  p.game_done = job.done;
  p.game_total = std::max(job.total, job.done);
  if (!job.compiling && !job.compiled_before)
    return p;  // all from the cache so far: no percentage for a few seconds
  p.done = job.before + job.done;
  p.total = job.total ? job.before + std::max(job.total, job.done) + job.after : 0;
  // From the pace since the first module that had to be compiled. The first few compiled say little: every thread is still at
  // its first module.
  const int timed = job.timed_before + job.Timed();
  if (p.total > 0 && timed > 0 && job.compiled_before + job.compiled >= 10)
  {
    // (a job that is done waits for the CPU thread, for as long as the game is paused: no time passes then)
    const double since = job.compiling && job.done < job.total ? job.SinceLast() : 0.0;
    p.seconds_left = int(std::max(0.0, (job.spent_before + job.spent) / timed * (p.total - p.done) - since));
  }
  return p;
}

DiscCode CheckDiscCode(const std::string& game_path)
{
  // The same fingerprint from the files of the original disc: tools/codehash.py (a hash only, no game data)
  static constexpr std::string_view kOriginal = "747cff8062096225d3a11145d2bd093ce12d2964";
  static constexpr const char* kDols[] = {"rs5fe_p.dol", "rs5mp1_p.dol", "rs5mp2_p.dol", "rs5mp3_p.dol"};
  static constexpr const char* kDirs[] = {"fe/RSO/Production", "MP1/RSO/Production", "MP2/RSO/Production", "MP3/RSO/Production"};

  const std::unique_ptr<DiscIO::Volume> volume = DiscIO::CreateVolume(game_path);
  const DiscIO::Partition partition = volume ? volume->GetGamePartition() : DiscIO::PARTITION_NONE;
  if (!volume || volume->GetGameID(partition) != "R3ME01")
    return DiscCode::Unreadable;
  // The only known NTSC-U pressing is revision 0 (2008); another one would have other bytes, without being modified
  if (volume->GetRevision(partition).value_or(0) != 0)
    return DiscCode::Unreadable;
  const DiscIO::FileSystem* fs = volume->GetFileSystem(partition);
  if (!fs)
    return DiscCode::Unreadable;

  const auto sha = Common::SHA1::CreateContext();
  bool missing = false, unreadable = false;
  const auto add = [&](const std::string& path) {
    const std::unique_ptr<DiscIO::FileInfo> info = fs->FindFileInfo(path);
    if (!info || info->IsDirectory())
    {
      missing = true;
      return;
    }
    std::vector<u8> data(info->GetSize());
    if (DiscIO::ReadFile(*volume, partition, info.get(), data.data(), data.size()) != data.size())
    {
      unreadable = true;
      return;
    }
    sha->Update(fmt::format("{} {} ", path, data.size()));
    sha->Update(data);
  };
  for (const char* dol : kDols)
    add(dol);
  for (const char* dir : kDirs)
  {
    std::vector<std::string> names;
    if (const std::unique_ptr<DiscIO::FileInfo> info = fs->FindFileInfo(dir); info && info->IsDirectory())
      for (const DiscIO::FileInfo& f : *info)
        if (!f.IsDirectory())
          names.push_back(f.GetName());
    std::sort(names.begin(), names.end());  // byte order, as codehash.py
    for (const std::string& name : names)
      add(fmt::format("{}/{}", dir, name));
  }
  if (unreadable)
    return DiscCode::Unreadable;
  if (missing)
    return DiscCode::Modified;
  std::string digest;
  for (const u8 x : sha->Finish())
    digest += fmt::format("{:02x}", x);
  return digest == kOriginal ? DiscCode::Original : DiscCode::Modified;
}

// How many MB of storage PrepareGames lacks for these games' code, before it starts (0: enough or unknown). Measured on the Thor,
// 2026-12-10: fe 107, mp1 90, mp2 143, mp3 183 MB; with some room, less what a game has already that it can use, plus room for the shader cache (~115 MB after
// long play) and the rest of the user folder.
int StorageShortMB(const std::vector<const Game*>& games)
{
  constexpr u64 MB = 1 << 20;
  u64 needed = u64(std::max(0, std::atoi(Env("PHR_STORAGE_MARGIN_MB", "200").c_str()))) * MB;  // (a test can ask for more)
  std::string some_cache;
  for (const Game* g : games)
  {
    const ppc::IrOptions o = LoadOptions(*g);
    if (o.cache.empty())
      continue;
    some_cache = o.cache;
    const int n = GameNumber(g->name);
    const u64 whole = (n == 0 ? 115 : n == 1 ? 100 : n == 2 ? 155 : 195) * MB;
    // (what this version can still use; an older version's files stay until its load is complete)
    const long long have = ppc::IrCacheReusableBytes(o);
    if (have < 0)
      return 0;  // unknown: try, the write failure still says so
    needed += whole > u64(have) ? whole - u64(have) : 0;
  }
  if (some_cache.empty())
    return 0;
  // (the nearest folder that exists: the cache folders are made later)
  std::filesystem::path where = StringToPath(some_cache);
  std::error_code ec;
  while (!std::filesystem::exists(where, ec) && where.has_parent_path() && where.parent_path() != where)
    where = where.parent_path();
  const std::filesystem::space_info space = std::filesystem::space(where, ec);
  if (ec)
    return 0;  // unknown: try, the write failure still says so
  return space.available >= needed ? 0 : int((needed - space.available + MB - 1) / MB);
}

PrepareResult PrepareGames(const std::string& game_path, const std::function<void(const std::string&)>& status)
{
  std::lock_guard<std::mutex> lock(s_prepare_mutex);
  s_prepare_cancel = false;
  s_storage_short_mb = 0;

  const std::unique_ptr<DiscIO::Volume> volume = DiscIO::CreateVolume(game_path);
  const DiscIO::Partition partition = volume ? volume->GetGamePartition() : DiscIO::PARTITION_NONE;
  if (!volume || volume->GetGameID(partition) != "R3ME01")
    return PrepareResult::NotTrilogy;
  const DiscIO::FileSystem* fs = volume->GetFileSystem(partition);
  if (!fs)
    return PrepareResult::ReadError;
  bool all_read = true;
  const std::vector<Game> games = ReadGames(
      {[&](std::string_view path, std::vector<u8>& out) {
         const std::unique_ptr<DiscIO::FileInfo> info = fs->FindFileInfo(path);
         if (!info || info->IsDirectory())
           return false;
         out.resize(info->GetSize());
         return DiscIO::ReadFile(*volume, partition, info.get(), out.data(), out.size()) == out.size();
       },
       [&](std::string_view directory) {
         std::vector<std::string> names;
         const std::unique_ptr<DiscIO::FileInfo> info = fs->FindFileInfo(directory);
         if (info && info->IsDirectory())
           for (const DiscIO::FileInfo& f : *info)
             if (!f.IsDirectory())
               names.push_back(f.GetName());
         return names;
       },
       [&](const std::string& why) {
         status(why);
         all_read = false;
       },
       status});
  if (!all_read)
    return PrepareResult::ReadError;

  std::vector<const Game*> missing;
  for (const Game& g : games)
    if (!ppc::IrCached(LoadOptions(g)))
      missing.push_back(&g);
  if (missing.empty())
    return PrepareResult::Ready;
  if (const int short_mb = StorageShortMB(missing); short_mb > 0)
  {
    status(fmt::format("not enough free storage: {} MB more needed", short_mb));
    s_storage_short_mb = short_mb;
    return PrepareResult::NoStorage;
  }

  std::shared_ptr<const JobProgress> shown;
  Common::ScopeGuard hide([&] { ChangePreparation(shown, nullptr, -1, 0); });
  PrepareResult result = PrepareResult::Ready;
  int before = 0, compiled = 0, timed = 0;  // as in AotCore::Preparation
  double spent = 0;
  for (size_t i = 0; i < missing.size(); i++)
  {
    const Game& g = *missing[i];
    const auto progress = std::make_shared<JobProgress>();
    progress->expected = progress->total = ExpectedModules(g.name);
    progress->before = before;
    progress->compiled_before = compiled;
    progress->timed_before = timed;
    progress->spent_before = spent;
    u32 waiting = 0;
    for (size_t k = i + 1; k < missing.size(); k++)
    {
      progress->after += ExpectedModules(missing[k]->name);
      waiting |= 1u << GameNumber(missing[k]->name);
    }
    if (!ChangePreparation(shown, progress, GameNumber(g.name), waiting))
      return PrepareResult::Cancelled;
    status("preparing the translated code of " + g.name);

    phr::xlat::TranslateSource xlat(g.dol_data.data(), g.dol_data.size(), g.sel_data.data(), g.sel_data.size(), g.rsos);
    xlat.on_total = [&](size_t modules) { progress->Total(modules); };
    ppc::IrOptions o = LoadOptions(g);
    o.cache_only = true;
    o.pause = &s_prepare_paused;
    o.source = &xlat;
    const int threads = std::atoi(Env("PHR_THREADS", "0").c_str());
    o.threads = threads > 0 ? unsigned(threads) : ppc::IrThreadsForMemory();
    o.progress = [&](size_t done, size_t modules_compiled) { progress->Done(done, modules_compiled); };
    o.compiling = [&] { progress->Compiling(); };
    ppc::IrJob job(std::move(o));
    while (!job.Wait(std::chrono::milliseconds(50)))
      if (PrepareCancelled())
        job.Cancel();
    if (!job.ok && job.Cancelled())
      return PrepareResult::Cancelled;
    before += std::max(progress->done, progress->total);
    compiled += progress->compiled;
    timed += progress->Timed();
    spent += progress->spent;
    status(fmt::format("{}: {}", g.name, job.ok ? job.report : "cannot prepare it: " + job.err));
    if (!job.ok && job.cache_failed)
      return PrepareResult::NoStorage;
    if (!job.ok)
      result = PrepareResult::CompileError;  // the others go on
  }
  return result;
}

std::string Setting(const char* name, const char* fallback)
{
  return Env(name, fallback);
}

int PrepareStorageShortMB()
{
  return s_storage_short_mb;
}

void SetPreparePaused(bool paused)
{
  std::lock_guard<std::mutex> lock(s_pause_mutex);
  if (paused == s_prepare_paused)
    return;
  const auto now = std::chrono::steady_clock::now();
  if (paused)
    s_pause_start = now;
  else
    s_paused_total += now - s_pause_start;
  s_prepare_paused = paused;
}

void CancelPrepareGames()
{
  s_prepare_cancel = true;
}

bool DiscLoaderRuns()
{
  return s_loader_runs;
}

void OnCodeInvalidated(u32 address, u32 size)
{
  if (s_core)
    s_core->CodeInvalidated(address, size);
}

void ReportFatalFault(uintptr_t fault_address, uintptr_t pc, uintptr_t lr, uintptr_t sp)
{
#ifndef _WIN32
  // In a signal handler, the process about to end: plain writes into a fixed buffer, to storage at once. (snprintf is not
  // promised to be safe here, but bionic's does not allocate.)
  if (g_crash.status_path.empty())
    return;
  const int fd = open(g_crash.status_path.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC);
  if (fd < 0)
    return;
  char buf[512], name[64], name2[64];
  auto put = [&](int n) {
    if (n > 0)
      (void)!write(fd, buf, std::min<size_t>(size_t(n), sizeof(buf) - 1));
  };
  // Functions are named only for a fault on the thread that built the list (g_crash.owner): no other thread can be
  // changing it then, and that thread is not the main one (pthread_getattr_np below reads /proc there, with malloc).
  const bool ready = g_crash.ready.load();
  const bool named = ready && pthread_equal(pthread_self(), g_crash.owner.load());
  // the first line in one write (other threads may be writing status lines)
  size_t len = 0;
  auto add = [&](int n) {
    if (n > 0)
      len = std::min(sizeof(buf) - 1, len + size_t(n));
  };
  add(std::snprintf(buf, sizeof(buf), "CRASH: fault at %llx  pc %llx%s  lr %llx%s  sp %llx%s",
                    static_cast<unsigned long long>(fault_address), static_cast<unsigned long long>(pc),
                    named ? FnName(pc, name) : "", static_cast<unsigned long long>(lr), named ? FnName(lr, name2) : "",
                    static_cast<unsigned long long>(sp),
                    named ? "" : ready ? "  (not the CPU thread: no names)" : "  (code loading: no names)"));
  if (const ppc::Cpu* c = g_crash.cpu)
    add(std::snprintf(buf + len, sizeof(buf) - len, "  guest pc %08x lr %08x r1 %08x (translated code's state)", c->pc,
                      c->lr, c->gpr[1]));
  if (const PowerPC::PowerPCState* d = g_crash.dolphin)
    add(std::snprintf(buf + len, sizeof(buf) - len, ", %08x %08x %08x (Dolphin's)", d->pc, d->spr[SPR_LR], d->gpr[1]));
  if (len < sizeof(buf) - 1)
    buf[len++] = '\n';
  (void)!write(fd, buf, len);
  fsync(fd);  // the line above is what matters: the stack below may fault in turn
  // the translated functions on the crashing thread's stack, from sp up to its top
  pthread_attr_t attr;
  void* lo = nullptr;
  size_t size = 0;
  if (named && pthread_getattr_np(pthread_self(), &attr) == 0)
  {
    pthread_attr_getstack(&attr, &lo, &size);
    pthread_attr_destroy(&attr);
  }
  const uintptr_t hi = reinterpret_cast<uintptr_t>(lo) + size;
  if (named && sp >= reinterpret_cast<uintptr_t>(lo) && sp < hi)
  {
    put(std::snprintf(buf, sizeof(buf), "  host stack (translated code):"));
    const auto* words = reinterpret_cast<const uintptr_t*>(sp);
    const size_t n = std::min<size_t>(4096, (hi - sp) / sizeof(uintptr_t));
    for (size_t i = 0, shown = 0; i < n && shown < 40; i++)
    {
      // only words that name a translated function (the range between the first and last also holds other memory)
      if (!InTranslated(words[i]) || !*FnName(words[i], name))
        continue;
      put(std::snprintf(buf, sizeof(buf), "\n    sp+%04zx %llx%s", i * sizeof(uintptr_t),
                        static_cast<unsigned long long>(words[i]), FnName(words[i], name)));
      shown++;
    }
    put(std::snprintf(buf, sizeof(buf), "\n"));
  }
  fsync(fd);
  close(fd);
#endif
}

CPUCoreBase* GetAotCore(Core::System& system)
{
  if (!s_tried)
  {
    s_tried = true;
    auto core = std::make_unique<AotCore>(system);
    if (core->Load())
      s_core = std::move(core);
  }
  return s_core.get();
}
}  // namespace PrimeRecomp
