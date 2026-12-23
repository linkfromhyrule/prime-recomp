// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: sampling profiler (see Sampler.h)
#include "Core/PrimeRecomp/Sampler.h"

#ifdef _WIN32
#include <Windows.h>
#include <DbgHelp.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>

#include <fmt/format.h>

#pragma comment(lib, "dbghelp.lib")

namespace PrimeRecomp::Sampler
{
namespace
{
std::vector<std::pair<uintptr_t, uint32_t>> s_jit;  // sorted by host address
std::unordered_map<uintptr_t, uint64_t> s_hits;     // rip (image code) or translated function host address
std::mutex s_mutex;
std::unordered_map<uintptr_t, std::string> s_names;  // Report's cache (the sampled thread only)
std::thread s_thread;
std::atomic<bool> s_run{false};
HANDLE s_target = nullptr;
uint64_t s_total = 0, s_jit_total = 0;
// PHR_SAMPLE_RAW=1: also the exact host addresses inside translated code (function + offset), to read against
// the object's disassembly (tools/aot/phrobj.py + llvm-objdump)
bool s_raw = false;
std::unordered_map<uintptr_t, uint64_t> s_raw_hits;

bool IsJit(uintptr_t rip)
{
  MEMORY_BASIC_INFORMATION mbi;
  return VirtualQuery(reinterpret_cast<void*>(rip), &mbi, sizeof(mbi)) && mbi.Type == MEM_PRIVATE;
}

// The allocation holding addr (0: none). The JIT links each module's code as one block, so a raw hit belongs to the
// translated function below it only inside the same allocation (else: stubs, another module's code).
uintptr_t AllocationOf(uintptr_t addr)
{
  MEMORY_BASIC_INFORMATION mbi;
  return VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi)) ?
             reinterpret_cast<uintptr_t>(mbi.AllocationBase) :
             0;
}

void Loop()
{
  std::unordered_map<uintptr_t, bool> jit_page;
  while (s_run)
  {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (SuspendThread(s_target) == DWORD(-1))
      continue;
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_CONTROL;
    const bool ok = GetThreadContext(s_target, &ctx);
    ResumeThread(s_target);
    if (!ok)
      continue;
    uintptr_t key = ctx.Rip;
    const uintptr_t page = key >> 12;
    auto jp = jit_page.find(page);
    const bool jit = jp != jit_page.end() ? jp->second : (jit_page[page] = IsJit(key));
    const uintptr_t rip = key;
    if (jit)
    {
      auto it = std::upper_bound(s_jit.begin(), s_jit.end(), std::make_pair(key, ~0u));
      key = it == s_jit.begin() ? 0 : std::prev(it)->first;
    }
    std::lock_guard lock(s_mutex);
    if (jit && s_raw)
      s_raw_hits[rip]++;
    s_hits[key]++;
    s_total++;
    s_jit_total += jit;
  }
}
}  // namespace

void Start(std::vector<std::pair<uintptr_t, uint32_t>> jit)
{
  if (s_run)
    return;
  std::sort(jit.begin(), jit.end());
  if (jit != s_jit)
  {
    // another set of translated code (another game): its host addresses may repeat the old ones. The same
    // set again (Run after a pause) keeps counting.
    s_hits.clear();
    s_raw_hits.clear();
    s_names.clear();
    s_total = s_jit_total = 0;
  }
  s_jit = std::move(jit);
  const char* raw = std::getenv("PHR_SAMPLE_RAW");
  s_raw = raw && *raw == '1';
  DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &s_target,
                  THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
  SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
  const char* pdb = std::getenv("PHR_PDB_PATH");
  SymInitialize(GetCurrentProcess(), pdb && *pdb ? pdb : nullptr, TRUE);
  s_run = true;
  s_thread = std::thread(Loop);
}

std::string Report(size_t top)
{
  // copy under the lock, name outside it (DbgHelp can take seconds loading a PDB: the sampler must not wait)
  std::vector<std::pair<uintptr_t, uint64_t>> hits, raw;
  uint64_t total, jit_total;
  {
    std::lock_guard lock(s_mutex);
    total = s_total;
    jit_total = s_jit_total;
    hits.assign(s_hits.begin(), s_hits.end());
    raw.assign(s_raw_hits.begin(), s_raw_hits.end());
  }
  std::map<std::string, uint64_t> by_name;
  for (const auto& [addr, n] : hits)
  {
    auto cached = s_names.find(addr);
    if (cached == s_names.end())
    {
      std::string name;
      auto it = std::lower_bound(s_jit.begin(), s_jit.end(), std::make_pair(addr, 0u));
      if (it != s_jit.end() && it->first == addr)
        name = fmt::format("F_{:08X}", it->second);
      else
      {
        alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256];
        auto* sym = reinterpret_cast<SYMBOL_INFO*>(buf);
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 255;
        DWORD64 disp = 0;
        name = SymFromAddr(GetCurrentProcess(), addr, &disp, sym) ? std::string(sym->Name) :
                                                                   fmt::format("?{:x}", addr);
      }
      cached = s_names.emplace(addr, std::move(name)).first;
    }
    by_name[cached->second] += n;
  }
  std::vector<std::pair<uint64_t, std::string>> v;
  for (auto& [name, n] : by_name)
    v.push_back({n, name});
  std::sort(v.rbegin(), v.rend());
  std::string out = fmt::format("samples {} (translated code {:.1f}%):", total, total ? 100.0 * jit_total / total : 0.0);
  for (size_t i = 0; i < v.size() && i < top; i++)
    out += fmt::format(" {} {:.1f}%;", v[i].second, 100.0 * v[i].first / total);
  if (!raw.empty())
  {
    std::sort(raw.begin(), raw.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    out += fmt::format("\n          raw (of {} translated):", jit_total);
    uint64_t elsewhere = 0;  // in translated-code memory, but not after a translated function of the same block
    for (size_t i = 0; i < raw.size() && i < 300; i++)
    {
      auto it = std::upper_bound(s_jit.begin(), s_jit.end(), std::make_pair(raw[i].first, ~0u));
      const uintptr_t block = AllocationOf(raw[i].first);
      if (it == s_jit.begin() || !block || AllocationOf(std::prev(it)->first) != block)
      {
        elsewhere += raw[i].second;
        continue;
      }
      --it;
      out += fmt::format(" F_{:08X}+{:x}:{}", it->second, raw[i].first - it->first, raw[i].second);
    }
    out += fmt::format(" (elsewhere: {})", elsewhere);
  }
  return out;
}

void Stop()
{
  if (!s_run)
    return;
  s_run = false;
  s_thread.join();
  CloseHandle(s_target);
  SymCleanup(GetCurrentProcess());
}
}  // namespace PrimeRecomp::Sampler
#else
namespace PrimeRecomp::Sampler
{
void Start(std::vector<std::pair<uintptr_t, uint32_t>>) {}
std::string Report(size_t) { return "sampler: Windows only"; }
void Stop() {}
}  // namespace PrimeRecomp::Sampler
#endif
