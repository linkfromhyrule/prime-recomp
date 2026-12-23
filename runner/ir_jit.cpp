// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: loads translated code as LLVM IR (tools/recomp/ppc2ll.py) into the replay runner, the way the
// Android app will build it on the device: each module is linked with the instruction semantics bitcode
// (ir_ops.cpp), optimized, compiled to an object in memory (modules in parallel), then all objects are linked
// into this process by LLVM's ORC JIT. Uses only LLVM's C API (LLVM-C.dll).
#ifdef PRV_IR
#include "ir_jit.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string_view>
#include <thread>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#else
#include <pthread.h>
#include <sys/resource.h>
#include <unistd.h>
#endif
#if defined(__linux__) && defined(__aarch64__)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif

// Inside Dolphin (DolphinLib.props) every executable that links the AOT core needs LLVM's C API
#ifdef PHR_LLVM_LIB
#define PHR_STR2(x) #x
#define PHR_STR(x) PHR_STR2(x)
#pragma comment(lib, PHR_STR(PHR_LLVM_LIB))
#pragma comment(lib, "psapi.lib")
#endif

#include <llvm-c/BitReader.h>
#include <llvm-c/Comdat.h>
#include <llvm-c/Core.h>
#include <llvm-c/Error.h>
#include <llvm-c/IRReader.h>
#include <llvm-c/LLJIT.h>
#include <llvm-c/Linker.h>
#include <llvm-c/Orc.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>
#include <llvm-c/Transforms/PassBuilder.h>

// What compiled code calls in the host (the runtime functions ir_ops.cpp leaves out of line), by link name.
// Windows finds them in the process (PRV_API exports them). An Android app's library is not searched for symbols
// (dlsym sees the app's own process and the system's libraries), so there they are listed; the C library's are found.
// A function missing here fails the load by name ("Symbols not found").
#ifndef _WIN32
#define PHR_HOST_FUNCTIONS(X)   X(EnterSlow, "_ZN3ppc2Rt9EnterSlowEj")   X(Run, "_ZN3ppc2Rt3RunEjj")   X(Exec, "_ZN3ppc2Rt4ExecEjj")   X(FailC, "_ZN3ppc2Rt4FailEPKc")   X(FailS, "_ZN3ppc2Rt4FailERKNSt6__ndk112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEE")   X(Abort, "_ZN3ppc2Rt5AbortEPKcj")   X(Multiple, "_ZN3ppc2Rt8MultipleEbjj")   X(InterruptsOn, "_ZN3ppc2Rt12InterruptsOnEv")   X(RdSlow, "_ZN3ppc2Rt6RdSlowEjj")   X(WrSlow, "_ZN3ppc2Rt6WrSlowEjjm")   X(Service, "_ZN3ppc2Rt7ServiceEj")   X(Psq, "_ZN3ppc2Rt3PsqEbjjjjb")   X(ZeroLine, "_ZN3ppc2Rt8ZeroLineEj")   X(Lookup, "_ZNK3ppc2Rt6LookupEj")   X(InStops, "_ZNK3ppc2Rt7InStopsEjj")
#define PHR_DECLARE(id, name) extern "C" void phr_host_##id() asm(name);
PHR_HOST_FUNCTIONS(PHR_DECLARE)
#undef PHR_DECLARE
#endif

namespace ppc
{
namespace
{
struct HostSymbol
{
  const char* name;
  void* addr;
};
#ifdef _WIN32
// _fltused: COFF objects with floating point reference it; it lives in the static C runtime
int g_fltused = 0;
const HostSymbol kHostSymbols[] = {{"_fltused", &g_fltused}};
#else
#define PHR_ENTRY(id, name) {name, reinterpret_cast<void*>(&phr_host_##id)},
const HostSymbol kHostSymbols[] = {PHR_HOST_FUNCTIONS(PHR_ENTRY)};
#undef PHR_ENTRY
#endif

using Clock = std::chrono::steady_clock;
double Secs(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double>(b - a).count(); }

std::string Take(LLVMErrorRef e)
{
  char* m = LLVMGetErrorMessage(e);
  std::string s = m;
  LLVMDisposeErrorMessage(m);
  return s;
}
std::string Take(char* m)
{
  std::string s = m ? m : "";
  if (m)
    LLVMDisposeMessage(m);
  return s;
}

struct Part
{
  std::string path;
  std::vector<std::string> funcs;  // F_ functions defined here
  std::vector<std::pair<u32, u32>> resumes;  // (function, return address) from !phr.resume (ppc2ll.py)
  std::vector<IrBody> bodies;                 // from !phr.body (ppc2ll.py)
  LLVMMemoryBufferRef obj = nullptr;
  size_t obj_size = 0;
  std::string err;
  double t_parse = 0, t_opt = 0, t_codegen = 0;
  std::string text;              // the module's IR (read once: hashed, then parsed on a cache miss)
  std::string cache_file;        // empty: no cache
  bool cache_hit = false;
  std::string cache_err;         // a cache file that could not be written (not fatal)
};

// ---- object cache: a 128-bit content hash (not cryptographic: it guards against stale files, not attackers)
struct Hash128
{
  u64 a = 0x9E3779B97F4A7C15ull, b = 0xC2B2AE3D27D4EB4Full;
  static u64 Rotl(u64 x, int r) { return (x << r) | (x >> (64 - r)); }
  static u64 Fmix(u64 k)
  {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdull;
    k ^= k >> 33;
    k *= 0xc4ceb9fe1a85ec53ull;
    return k ^ (k >> 33);
  }
  void Word(u64 w)
  {
    a = Rotl(a ^ (w * 0x87c37b91114253d5ull), 31) * 0x4cf5ad432745937full;
    b = Rotl(b + (w * 0x4cf5ad432745937full), 27) * 0x87c37b91114253d5ull + a;
  }
  void Add(const void* data, size_t n)
  {
    const auto* p = static_cast<const unsigned char*>(data);
    Word(n);  // length first: "ab"+"c" differs from "a"+"bc"
    size_t i = 0;
    for (; i + 8 <= n; i += 8)
    {
      u64 w;
      std::memcpy(&w, p + i, 8);
      Word(w);
    }
    u64 tail = 0;
    std::memcpy(&tail, p + i, n - i);
    Word(tail ^ (u64(n - i) << 56));
  }
  void Add(std::string_view s) { Add(s.data(), s.size()); }
  std::string Hex() const
  {
    char s[33];
    std::snprintf(s, sizeof(s), "%016llx%016llx", static_cast<unsigned long long>(Fmix(a ^ b)),
                  static_cast<unsigned long long>(Fmix(b + Fmix(a))));
    return s;
  }
};

// Bump when Build (or anything else that shapes an object without showing in the hashed inputs) changes
constexpr std::string_view kCacheTag = "phr-objcache-1 internalize nounwind no-jump-tables";
constexpr char kCacheMagic[8] = {'P', 'H', 'R', 'O', 'B', 'J', '1', 0};
constexpr const char* kCacheExt = ".phrobj";

// Paths are UTF-8 strings (Dolphin's convention, and what LLVM expects); on Windows the narrow C and
// std::filesystem calls would read them in the ANSI code page, so they go through these
std::filesystem::path FsPath(const std::string& utf8)
{
  return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}
std::string Utf8(const std::filesystem::path& p)
{
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}
FILE* OpenFile(const std::string& utf8, bool write)
{
#ifdef _WIN32
  return _wfopen(FsPath(utf8).c_str(), write ? L"wb" : L"rb");
#else
  return std::fopen(utf8.c_str(), write ? "wb" : "rb");
#endif
}

// Unique among the threads running now, on this machine (temp file names)
std::string ThreadTag()
{
#ifdef _WIN32
  return std::to_string(GetCurrentProcessId()) + "_" + std::to_string(GetCurrentThreadId());
#else
  return std::to_string(getpid()) + "_" + std::to_string(gettid());
#endif
}

// The compile threads. LLVM recurses deeply on large functions; Android gives a std::thread about 1 MB of stack, so
// there they get LLVM's usual 8 MB (Windows: the executable's default, as before).
class Pool
{
public:
  explicit Pool(std::function<void()> body) : m_body(std::move(body)) {}
  ~Pool() { Join(); }
  // false: the system gave no thread
  bool Add()
  {
#ifdef _WIN32
    m_threads.emplace_back(m_body);
    return true;
#else
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 8 << 20);
    pthread_t t;
    const bool ok = !pthread_create(
        &t, &attr,
        [](void* p) -> void* {
          (*static_cast<std::function<void()>*>(p))();
          return nullptr;
        },
        &m_body);
    pthread_attr_destroy(&attr);
    if (ok)
      m_threads.push_back(t);
    return ok;
#endif
  }
  void Join()
  {
    for (auto& t : m_threads)
#ifdef _WIN32
      t.join();
#else
      pthread_join(t, nullptr);
#endif
    m_threads.clear();
  }

private:
  std::function<void()> m_body;
#ifdef _WIN32
  std::vector<std::thread> m_threads;
#else
  std::vector<pthread_t> m_threads;
#endif
};

// false: `why` says what went wrong (with the system's reason)
bool ReadAll(const std::string& path, std::string& out, std::string* why = nullptr)
{
  FILE* f = OpenFile(path, false);
  if (!f)
  {
    if (why)
      *why = std::string("cannot open: ") + std::strerror(errno);
    return false;
  }
  out.clear();
  char buf[1 << 16];
  for (size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;)
    out.append(buf, n);
  const bool ok = !std::ferror(f);
  if (!ok && why)
    *why = std::string("cannot read: ") + std::strerror(errno);
  std::fclose(f);
  return ok;
}

// Cache file: magic, key (32 hex chars), counts, function names, resume pairs, body ranges, the object, and the
// object size again at the end (a truncated file never parses)
void Put32(std::string& s, u32 v) { s.append(reinterpret_cast<const char*>(&v), 4); }
void Put64(std::string& s, u64 v) { s.append(reinterpret_cast<const char*>(&v), 8); }

bool WriteCache(const Part& p, const std::string& key)
{
  std::string s(kCacheMagic, 8);
  s += key;
  const size_t osize = LLVMGetBufferSize(p.obj);
  Put32(s, u32(p.funcs.size()));
  Put32(s, u32(p.resumes.size()));
  Put32(s, u32(p.bodies.size()));
  Put64(s, osize);
  for (const auto& f : p.funcs)
  {
    Put32(s, u32(f.size()));
    s += f;
  }
  for (auto [f, r] : p.resumes)
  {
    Put32(s, f);
    Put32(s, r);
  }
  for (const auto& b : p.bodies)
  {
    Put32(s, b.func);
    Put32(s, b.lo);
    Put32(s, b.hi);
  }
  s.append(LLVMGetBufferStart(p.obj), osize);
  Put64(s, osize);
  // write next to it, then rename: a reader never sees half a file, and a crash leaves only a .tmp
  // (process and thread id: two processes sharing the directory never write the same temp file)
  const std::string tmp = p.cache_file + ".tmp" + ThreadTag();
  FILE* f = OpenFile(tmp, true);
  if (!f)
    return false;
  const bool wrote = std::fwrite(s.data(), 1, s.size(), f) == s.size();
  std::error_code ec;
  if (std::fclose(f) || !wrote)
  {
    std::filesystem::remove(FsPath(tmp), ec);
    return false;
  }
  std::filesystem::rename(FsPath(tmp), FsPath(p.cache_file), ec);
  if (ec)
  {
    std::error_code ec2;
    std::filesystem::remove(FsPath(tmp), ec2);
  }
  return !ec;
}

// Fills p.funcs / resumes / bodies / obj from its cache file; false (p untouched) if missing or not valid
bool ReadCache(Part& p, const std::string& key)
{
  std::string s;
  if (!ReadAll(p.cache_file, s))
    return false;
  size_t at = 0;
  auto take = [&](void* out, size_t n) {
    if (s.size() - at < n)
      return false;
    std::memcpy(out, s.data() + at, n);
    at += n;
    return true;
  };
  char magic[8], k[32];
  u32 nf, nr, nb;
  u64 osize;
  if (!take(magic, 8) || std::memcmp(magic, kCacheMagic, 8) || !take(k, 32) || key != std::string_view(k, 32) ||
      !take(&nf, 4) || !take(&nr, 4) || !take(&nb, 4) || !take(&osize, 8))
    return false;
  // The counts come from the file: check they fit in it before allocating anything from them
  const u64 left = s.size() - at;
  if (osize > left || u64(nf) * 4 > left || u64(nr) * 8 + u64(nb) * 12 > left - osize)
    return false;
  std::vector<std::string> funcs(nf);
  for (auto& f : funcs)
  {
    u32 n;
    if (!take(&n, 4) || s.size() - at < n)
      return false;
    f.assign(s.data() + at, n);
    at += n;
  }
  std::vector<std::pair<u32, u32>> resumes(nr);
  for (auto& r : resumes)
    if (!take(&r.first, 4) || !take(&r.second, 4))
      return false;
  std::vector<IrBody> bodies(nb);
  for (auto& b : bodies)
    if (!take(&b.func, 4) || !take(&b.lo, 4) || !take(&b.hi, 4))
      return false;
  u64 osize2;
  if (s.size() - at < 8 || s.size() - at - 8 != osize)
    return false;
  std::memcpy(&osize2, s.data() + at + osize, 8);
  if (osize2 != osize)
    return false;
  p.obj = LLVMCreateMemoryBufferWithMemoryRangeCopy(s.data() + at, size_t(osize), p.path.c_str());
  p.funcs = std::move(funcs);
  p.resumes = std::move(resumes);
  p.bodies = std::move(bodies);
  return true;
}

// Everything but the translated functions becomes internal: the helpers inline into them and the rest is
// dropped, and no module exports a copy of a helper or a C++ inline function the next module also has.
// LLVM's own globals (llvm.used, llvm.global_ctors...) must keep their appending linkage.
void Internalize(LLVMModuleRef m)
{
  auto hide = [](LLVMValueRef g) {
    if (LLVMIsDeclaration(g))
      return;
    size_t n;
    const char* name = LLVMGetValueName2(g, &n);
    if ((n > 2 && name[0] == 'F' && name[1] == '_') || std::string_view(name, n).starts_with("llvm."))
      return;
    LLVMSetLinkage(g, LLVMInternalLinkage);
    LLVMSetComdat(g, nullptr);
    LLVMSetDLLStorageClass(g, LLVMDefaultStorageClass);
    LLVMSetVisibility(g, LLVMDefaultVisibility);
  };
  // No unwind tables: nothing throws through translated code (nothrow runtime), and ORC's COFF linker
  // rejects the .pdata relocations of large modules ("IMAGE_REL_AMD64_ADDR32NB relocation requires an
  // ordered section layout")
  LLVMContextRef ctx = LLVMGetModuleContext(m);
  const LLVMAttributeRef nounwind = LLVMCreateEnumAttribute(ctx, LLVMGetEnumAttributeKindForName("nounwind", 8), 0);
  const unsigned uwtable = LLVMGetEnumAttributeKindForName("uwtable", 7);
  for (LLVMValueRef f = LLVMGetFirstFunction(m); f; f = LLVMGetNextFunction(f))
  {
    hide(f);
    if (!LLVMIsDeclaration(f))
    {
      LLVMAddAttributeAtIndex(f, LLVMAttributeFunctionIndex, nounwind);
      LLVMRemoveEnumAttributeAtIndex(f, LLVMAttributeFunctionIndex, uwtable);
    }
    // clang's CPU / feature attributes would stop the helpers from inlining into the translated functions
    // (which have none) whenever the target machine's CPU differs; everything compiles for the target machine
    LLVMRemoveStringAttributeAtIndex(f, LLVMAttributeIndex(LLVMAttributeFunctionIndex), "target-cpu", 10);
    LLVMRemoveStringAttributeAtIndex(f, LLVMAttributeIndex(LLVMAttributeFunctionIndex), "target-features", 15);
    LLVMRemoveStringAttributeAtIndex(f, LLVMAttributeIndex(LLVMAttributeFunctionIndex), "tune-cpu", 8);
  }
  for (LLVMValueRef g = LLVMGetFirstGlobal(m); g; g = LLVMGetNextGlobal(g))
    hide(g);
}

// CPU and features code is compiled for on this machine, unless IrOptions names others
std::pair<std::string, std::string> HostTarget()
{
#if defined(__linux__) && defined(__aarch64__)
  // Not LLVM's host detection: a phone has several kinds of cores and the thread may be on any of them, and the
  // name of an ARMv9 core implies SVE, which Qualcomm's chips leave off (an illegal instruction). Cortex-A78 =
  // ARMv8.2 without SVE, if the kernel reports what it adds (on every core); else plain ARMv8.0.
  constexpr unsigned long need = HWCAP_ATOMICS | HWCAP_FPHP | HWCAP_ASIMDHP | HWCAP_ASIMDDP | HWCAP_LRCPC |
                                 HWCAP_ASIMDRDM | HWCAP_CRC32;
  if ((getauxval(AT_HWCAP) & need) == need)
    return {"cortex-a78", ""};
  return {"generic", ""};
#else
  return {Take(LLVMGetHostCPUName()), Take(LLVMGetHostCPUFeatures())};
#endif
}

void Build(Part& p, LLVMMemoryBufferRef bc, const IrOptions& o)
{
  auto t0 = Clock::now();
  LLVMContextRef ctx = LLVMContextCreate();
  LLVMModuleRef mod = nullptr, part = nullptr;
  LLVMMemoryBufferRef text = nullptr;
  char* msg = nullptr;
  if (LLVMParseBitcodeInContext2(ctx, bc, &mod))
  {
    p.err = "cannot parse the semantics bitcode";
    LLVMContextDispose(ctx);
    return;
  }
  text = LLVMCreateMemoryBufferWithMemoryRange(p.text.data(), p.text.size(), p.path.c_str(), 1);
  const bool parsed = !LLVMParseIRInContext2(ctx, text, &part, &msg);
  LLVMDisposeMemoryBuffer(text);
  if (!parsed)
  {
    p.err = Take(msg);
    LLVMDisposeModule(mod);
    LLVMContextDispose(ctx);
    return;
  }
  for (LLVMValueRef f = LLVMGetFirstFunction(part); f; f = LLVMGetNextFunction(f))
  {
    size_t n;
    const char* name = LLVMGetValueName2(f, &n);
    if (!LLVMIsDeclaration(f) && n > 2 && name[0] == 'F' && name[1] == '_')
      p.funcs.emplace_back(name, n);
  }
  if (const unsigned nr = LLVMGetNamedMetadataNumOperands(part, "phr.resume"))
  {
    std::vector<LLVMValueRef> nodes(nr);
    LLVMGetNamedMetadataOperands(part, "phr.resume", nodes.data());
    for (LLVMValueRef node : nodes)
    {
      LLVMValueRef ops[2];
      if (LLVMGetMDNodeNumOperands(node) != 2)
        continue;
      LLVMGetMDNodeOperands(node, ops);
      p.resumes.push_back({u32(LLVMConstIntGetZExtValue(ops[0])), u32(LLVMConstIntGetZExtValue(ops[1]))});
    }
  }
  if (const unsigned nb = LLVMGetNamedMetadataNumOperands(part, "phr.body"))
  {
    std::vector<LLVMValueRef> nodes(nb);
    LLVMGetNamedMetadataOperands(part, "phr.body", nodes.data());
    for (LLVMValueRef node : nodes)
    {
      LLVMValueRef ops[3];
      if (LLVMGetMDNodeNumOperands(node) != 3)
        continue;
      LLVMGetMDNodeOperands(node, ops);
      p.bodies.push_back({u32(LLVMConstIntGetZExtValue(ops[0])), u32(LLVMConstIntGetZExtValue(ops[1])),
                          u32(LLVMConstIntGetZExtValue(ops[2]))});
    }
  }
  LLVMSetTarget(part, LLVMGetTarget(mod));  // the translator's IR is target-neutral: take the bitcode's
  LLVMSetDataLayout(part, LLVMGetDataLayoutStr(mod));
  if (LLVMLinkModules2(mod, part))  // consumes part
  {
    p.err = "cannot link with the semantics bitcode";
    LLVMDisposeModule(mod);
    LLVMContextDispose(ctx);
    return;
  }
  Internalize(mod);
  // No jump tables: on COFF their entries are 32-bit offsets from the table (.rdata) to the code (.text), and
  // the JIT's memory manager allocates those two sections separately, sometimes more than 2 GB apart: the
  // offsets then wrap and a switch (resume dispatch) jumps into the void. Switches become compare trees.
  LLVMAttributeRef no_jt = LLVMCreateStringAttribute(ctx, "no-jump-tables", 14, "true", 4);
  for (LLVMValueRef f = LLVMGetFirstFunction(mod); f; f = LLVMGetNextFunction(f))
    if (!LLVMIsDeclaration(f))
      LLVMAddAttributeAtIndex(f, LLVMAttributeFunctionIndex, no_jt);
  auto t1 = Clock::now();

  if (!o.triple.empty())  // measurements for another OS (e.g. aarch64-linux-android with the Windows bitcode)
    LLVMSetTarget(mod, o.triple.c_str());
  const char* triple = LLVMGetTarget(mod);
  LLVMTargetRef target;
  if (LLVMGetTargetFromTriple(triple, &target, &msg))
  {
    p.err = Take(msg);
    LLVMDisposeModule(mod);
    LLVMContextDispose(ctx);
    return;
  }
  char* host = LLVMGetDefaultTargetTriple();
  const bool native = std::string(host).substr(0, 6) == std::string(triple).substr(0, 6);
  LLVMDisposeMessage(host);
  const auto [host_cpu, host_features] = native ? HostTarget() : std::pair<std::string, std::string>("generic", "");
  const std::string cpu = o.cpu.empty() ? host_cpu : o.cpu;
  const std::string features = o.features.empty() ? host_features : o.features;
  // Large code model: the code lands anywhere in the address space, far from the runner's functions.
  // Small (the default on ARM64, see IrOptions): position-independent, so that whatever is outside the object
  // is reached through the linker's call stubs and GOT.
  LLVMTargetMachineRef tm = LLVMCreateTargetMachine(target, triple, cpu.c_str(), features.c_str(),
                                                    LLVMCodeGenOptLevel(o.codegen),
                                                    o.large_code_model ? LLVMRelocDefault : LLVMRelocPIC,
                                                    o.large_code_model ? LLVMCodeModelLarge : LLVMCodeModelSmall);
  if (!o.triple.empty())
  {
    LLVMTargetDataRef dl = LLVMCreateTargetDataLayout(tm);
    char* s = LLVMCopyStringRepOfTargetData(dl);
    LLVMSetDataLayout(mod, s);
    LLVMDisposeMessage(s);
    LLVMDisposeTargetData(dl);
  }
  LLVMPassBuilderOptionsRef po = LLVMCreatePassBuilderOptions();
  if (LLVMErrorRef e = LLVMRunPasses(mod, o.passes.c_str(), tm, po))
    p.err = Take(e);
  LLVMDisposePassBuilderOptions(po);
  auto t2 = Clock::now();
  if (p.err.empty() && LLVMTargetMachineEmitToMemoryBuffer(tm, mod, LLVMObjectFile, &msg, &p.obj))
    p.err = Take(msg);
  auto t3 = Clock::now();
  LLVMDisposeTargetMachine(tm);
  LLVMDisposeModule(mod);
  LLVMContextDispose(ctx);
  p.t_parse = Secs(t0, t1);
  p.t_opt = Secs(t1, t2);
  p.t_codegen = Secs(t2, t3);
}

size_t PeakMemory()
{
#ifdef _WIN32
  PROCESS_MEMORY_COUNTERS pmc{};
  GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc));
  return pmc.PeakWorkingSetSize;
#else
  rusage ru{};
  getrusage(RUSAGE_SELF, &ru);
  return size_t(ru.ru_maxrss) * 1024;  // Linux: KB
#endif
}

// The compiled code, one JIT per IrOptions::slot, until that slot is loaded again or IrUnload (a load replaces only its own
// slot's). g_jit: the slot of the load in progress (IrJob loads one at a time, under g_load_mutex; the map's elements do not
// move while it runs).
std::map<std::string, LLVMOrcLLJITRef> g_jits;
LLVMOrcLLJITRef* g_jit = nullptr;
std::timed_mutex g_load_mutex;

// Error exit: frees the objects not yet handed to the JIT (parts[from...]) and this slot's JIT, half-built or replaced (not for
// a cache_only load: it never touches the JIT, and the code loaded into this slot before stays in use). Other slots stay.
bool Fail(std::deque<Part>& parts, size_t from, std::string& err, std::string why, bool keep_jit = false)
{
  for (size_t i = from; i < parts.size(); i++)
    if (parts[i].obj)
    {
      LLVMDisposeMemoryBuffer(parts[i].obj);
      parts[i].obj = nullptr;
    }
  if (g_jit && *g_jit && !keep_jit)
  {
    if (LLVMErrorRef e = LLVMOrcDisposeLLJIT(*g_jit))
      LLVMConsumeError(e);
    *g_jit = nullptr;
  }
  err = std::move(why);
  return false;
}
}  // namespace

namespace
{
// One subdirectory per IR directory or source: loads of different IR sets that share o.cache never delete each other's
// files (subdirectories of IR sets no longer used stay until deleted by hand)
std::filesystem::path CacheDir(const IrOptions& o)
{
  if (!o.source_id.empty() || o.source)
    return FsPath(o.cache) / FsPath("src-" + o.source_id);
  std::error_code ec;
  Hash128 hd;
  hd.Add(Utf8(std::filesystem::absolute(FsPath(o.dir), ec).lexically_normal()));
  return FsPath(o.cache) / ("ir-" + hd.Hex().substr(0, 16));
}

// The file IrCached reads, next to the objects: a line for what they were made of and for (the folder can come from another
// device), CacheBase (the load checks it), then their names, in the order of the modules
constexpr const char* kCompleteFile = "complete.txt";
constexpr char kBaseLine[] = "base ";
std::string CompleteHead(const IrOptions& o)
{
  const auto [host_cpu, host_features] = HostTarget();
  return o.cache_id + " " + (o.cpu.empty() ? host_cpu : o.cpu) + " " + (o.features.empty() ? host_features : o.features) + "\n";
}
}  // namespace

bool IrCached(const IrOptions& o)
{
  if (o.cache.empty() || o.cache_id.empty())
    return false;
  const std::filesystem::path dir = CacheDir(o);
  std::string text;
  if (!ReadAll(Utf8(dir / kCompleteFile), text))
    return false;
  const std::string head = CompleteHead(o);
  if (text.compare(0, head.size(), head) || text.size() == head.size() || text.back() != '\n')
    return false;
  std::set<std::string> there;
  std::error_code ec;
  std::filesystem::directory_iterator it(dir, ec), end;
  for (; !ec && it != end; it.increment(ec))
    there.insert(Utf8(it->path().filename()));
  for (size_t at = head.size(), nl; at < text.size(); at = nl + 1)
  {
    nl = text.find('\n', at);
    if (!text.compare(at, sizeof(kBaseLine) - 1, kBaseLine))
      continue;
    if (!there.count(text.substr(at, nl - at)))
      return false;
  }
  return !ec;
}

long long IrCacheReusableBytes(const IrOptions& o)
{
  if (o.cache.empty())
    return 0;
  const std::filesystem::path dir = CacheDir(o);
  std::error_code ec;
  if (!std::filesystem::exists(dir, ec))
    return ec ? -1 : 0;
  // (names listed by a complete load of another version: old)
  std::set<std::string> old;
  std::string text;
  if (ReadAll(Utf8(dir / kCompleteFile), text))
  {
    const std::string head = o.cache_id.empty() ? std::string() : CompleteHead(o);
    if (head.empty() || text.compare(0, head.size(), head))
    {
      const size_t start = text.find('\n');
      for (size_t at = start == std::string::npos ? text.size() : start + 1, nl; at < text.size(); at = nl + 1)
      {
        nl = text.find('\n', at);
        if (nl == std::string::npos)
          nl = text.size();
        old.insert(text.substr(at, nl - at));
      }
    }
  }
  long long bytes = 0;
  std::filesystem::directory_iterator it(dir, ec), end;
  for (; !ec && it != end; it.increment(ec))
  {
    const std::string name = Utf8(it->path().filename());
    std::error_code e2;
    if (it->path().extension() != kCacheExt || old.count(name) || !it->is_regular_file(e2))
      continue;
    const auto size = it->file_size(e2);
    if (e2)
      return -1;
    bytes += static_cast<long long>(size);
  }
  return ec ? -1 : bytes;
}

unsigned IrThreadsForMemory()
{
#ifdef __linux__
  unsigned long long kb = 0;
  if (FILE* f = std::fopen("/proc/meminfo", "r"))
  {
    char line[128];
    while (std::fgets(line, sizeof(line), f) && std::sscanf(line, "MemAvailable: %llu", &kb) != 1)
      ;
    std::fclose(f);
  }
  const unsigned long long mb = kb / 1024, fit = mb > 2000 ? (mb - 1500) / 500 : 1;
  return unsigned(std::min<unsigned long long>(fit, std::max(1u, std::thread::hardware_concurrency())));
#else
  return 0;
#endif
}

uintptr_t IrStackFloor()
{
  // room for Run, the interpreter and the C runtime below the deepest translated frame
  constexpr uintptr_t kRoom = 256 * 1024;
#ifdef _WIN32
  ULONG_PTR lo = 0, hi = 0;
  GetCurrentThreadStackLimits(&lo, &hi);
  return lo + kRoom;
#else
  static thread_local uintptr_t floor = 0;  // (the main thread's limits are read from /proc/self/maps)
  if (!floor)
  {
    pthread_attr_t attr;
    void* lo = nullptr;
    size_t size = 0, guard = 0;
    if (pthread_getattr_np(pthread_self(), &attr))
      return 0;  // unknown: no check
    pthread_attr_getstack(&attr, &lo, &size);
    pthread_attr_getguardsize(&attr, &guard);
    pthread_attr_destroy(&attr);
    floor = reinterpret_cast<uintptr_t>(lo) + guard + kRoom;
  }
  return floor;
#endif
}

namespace
{
// The instruction semantics; null (err): not readable
LLVMMemoryBufferRef ReadBitcode(const IrOptions& o, std::string& err)
{
  LLVMMemoryBufferRef bc = nullptr;
  char* msg = nullptr;
  if (o.bitcode_data)
    return LLVMCreateMemoryBufferWithMemoryRangeCopy(static_cast<const char*>(o.bitcode_data), o.bitcode_size, "ir_ops.bc");
  if (LLVMCreateMemoryBufferWithContentsOfFile(o.bitcode.c_str(), &bc, &msg))
  {
    err = o.bitcode + ": " + Take(msg);
    return nullptr;
  }
  return bc;
}

// The part of a module's cache key that is the same for all: everything but its IR that shapes its object (IrOptions::cache)
Hash128 CacheBase(const IrOptions& o, LLVMMemoryBufferRef bc)
{
  Hash128 base;
  unsigned v[3];
  LLVMGetVersion(&v[0], &v[1], &v[2]);
  const auto [host_cpu, host_features] = HostTarget();
  base.Add(kCacheTag);
  base.Add(v, sizeof(v));
  base.Add(LLVMGetBufferStart(bc), LLVMGetBufferSize(bc));
  base.Add(o.passes);
  base.Add(&o.codegen, sizeof(o.codegen));
  base.Add(o.triple);
  base.Add(o.cpu);
  base.Add(o.features);
  base.Add(host_cpu);
  base.Add(host_features);
  const char model = o.large_code_model ? 'L' : 'S';
  base.Add(&model, 1);
  return base;
}

// The patched functions' cache only grows (an app update, another set of patches): past kMost files the oldest go
void PrunePatched(const std::filesystem::path& dir)
{
  constexpr size_t kMost = 400, kKeep = 200;
  std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> files;
  std::error_code ec, ec2;
  std::filesystem::directory_iterator it(dir, ec), end;
  for (; !ec && it != end; it.increment(ec))
    files.push_back({std::filesystem::last_write_time(it->path(), ec2), it->path()});
  if (files.size() <= kMost)
    return;
  std::sort(files.begin(), files.end());
  for (size_t i = 0; i < files.size() - kKeep; i++)
    std::filesystem::remove(files[i].second, ec2);
}

// The objects of the last complete load, if that was this very one (IrOptions::listed); empty: no
std::vector<std::string> ListedObjects(const IrOptions& o, const std::filesystem::path& dir, const std::string& base)
{
  std::vector<std::string> names;
  std::string text;
  if (o.cache_id.empty() || !ReadAll(Utf8(dir / kCompleteFile), text))
    return names;
  const std::string head = CompleteHead(o) + kBaseLine + base + "\n";
  if (text.compare(0, head.size(), head) || text.back() != '\n')
    return names;
  for (size_t at = head.size(), nl; at < text.size(); at = nl + 1)
  {
    nl = text.find('\n', at);
    names.push_back(text.substr(at, nl - at));
    if (names.back().size() != 32 + std::strlen(kCacheExt) || names.back().compare(32, std::string::npos, kCacheExt))
      return {};
  }
  return names;
}

// One load. listed: IrOptions::listed may be used. retry (out): it failed with objects from the cache that did not link, which are
// now deleted, or with a listed one that could not be read; note: added to the summary
bool LoadOnce(const IrOptions& o, std::vector<AotEntry>& table, std::string& err, bool listed, bool& retry, const std::string& note)
{
  retry = false;
  g_jit = &g_jits[o.slot];
  const auto t0 = Clock::now();
  const size_t mem0 = PeakMemory();
#if !defined(__aarch64__)  // (the device's LLVM has only the AArch64 target)
  LLVMInitializeX86TargetInfo();
  LLVMInitializeX86Target();
  LLVMInitializeX86TargetMC();
  LLVMInitializeX86AsmPrinter();
#endif
  LLVMInitializeAArch64TargetInfo();  // on x86: --compile-only with AArch64 bitcode, the device's code generation
  LLVMInitializeAArch64Target();
  LLVMInitializeAArch64TargetMC();
  LLVMInitializeAArch64AsmPrinter();

  // Parts in order; with a source they are added while compiling (a deque: the threads keep references)
  std::deque<Part> parts;
  if (!o.source)
  {
    std::error_code ec;
    std::filesystem::directory_iterator it(FsPath(o.dir), ec), end;
    for (; !ec && it != end; it.increment(ec))
      if (it->path().extension() == ".ll")
        parts.push_back({Utf8(it->path())});
    if (ec)
    {
      err = o.dir + ": " + ec.message();
      return false;
    }
  }
  std::sort(parts.begin(), parts.end(), [](const Part& a, const Part& b) { return a.path < b.path; });
  if (parts.empty() && !o.source)
  {
    err = "no .ll files in " + o.dir;
    return false;
  }
  const LLVMMemoryBufferRef bc = ReadBitcode(o, err);
  if (!bc)
    return false;
  // The cache key of a module: everything that shapes its object (see IrOptions::cache)
  bool use_cache = !o.cache.empty() && !o.compile_only;
  std::string cache_note = note;
  std::filesystem::path cache_dir;
  Hash128 base;
  if (use_cache)
  {
    std::error_code ec;
    cache_dir = CacheDir(o);
    std::filesystem::create_directories(cache_dir, ec);
    if (!std::filesystem::is_directory(cache_dir, ec))
    {
      // not fatal: the cache only saves time
      use_cache = false;
      cache_note += (cache_note.empty() ? "" : "; ") + std::string("cache off (cannot use ") + Utf8(cache_dir) + ")";
    }
  }
  if (o.cache_only && !use_cache)
  {
    LLVMDisposeMemoryBuffer(bc);
    if (o.cache_failed)
      *o.cache_failed = true;
    err = cache_note.empty() ? "no cache to fill" : cache_note;
    return false;
  }
  if (use_cache)
    base = CacheBase(o, bc);
  if (listed && o.listed && o.source && use_cache)
    for (const std::string& name : ListedObjects(o, cache_dir, base.Hex()))
    {
      parts.push_back({name});
      parts.back().cache_file = Utf8(cache_dir / name);
    }
  const bool from_source = o.source && parts.empty();
  const bool from_list = o.source && !from_source;
  if (o.source)
    o.source->Restart(from_source);  // nothing below fails before the threads take the modules

  // compile the modules in parallel (each thread its own LLVM context), or read them from the cache
  // (with a source: the next module comes from it, under the lock; the parts list grows as they come)
  std::mutex take, report;
  size_t next = 0, done = 0, compiled = 0;
  std::atomic<bool> give_up{false};  // cache_only: a file could not be written; or a listed one not read
  bool source_done = false;
  std::string source_err;
  const unsigned hw = o.threads ? o.threads : std::max(1u, std::thread::hardware_concurrency());
  const unsigned nt = from_source ? hw : std::max(1u, std::min<unsigned>(hw, unsigned(parts.size())));
  const auto cancelled = [&] { return o.cancel && o.cancel->load(); };
  Pool pool([&] {
      while (!cancelled() && !give_up)
      {
        if (o.pause && o.pause->load())
        {
          std::this_thread::sleep_for(std::chrono::milliseconds(200));
          continue;
        }
        Part* pp = nullptr;
        {
          std::lock_guard<std::mutex> lock(take);
          if (!from_source)
          {
            if (next < parts.size())
              pp = &parts[next++];
          }
          else if (!source_done)
          {
            std::string name, text;
            if (o.source->Next(name, text, source_err))
            {
              parts.push_back({std::move(name)});
              parts.back().text = std::move(text);
              pp = &parts.back();
            }
            else
              source_done = true;
          }
        }
        if (!pp)
          break;
        Part& p = *pp;
        if (!o.source && !ReadAll(p.path, p.text, &p.err))
          continue;
        std::string key;
        if (from_list)
        {
          p.cache_hit = ReadCache(p, p.path.substr(0, 32));
          if (!p.cache_hit)
          {
            p.err = "cannot be read";
            give_up = true;
            continue;
          }
        }
        else if (use_cache)
        {
          Hash128 h = base;
          h.Add(p.text);
          key = h.Hex();
          p.cache_file = Utf8(cache_dir / (key + kCacheExt));
          p.cache_hit = ReadCache(p, key);
        }
        if (!p.cache_hit)
        {
          if (o.compiling)
          {
            std::lock_guard<std::mutex> lock(report);
            o.compiling();
          }
          Build(p, bc, o);
          if (use_cache && p.err.empty() && !WriteCache(p, key))
          {
            p.cache_err = "cannot write " + p.cache_file;
            if (o.cache_only)
              give_up = true;
          }
        }
        if (p.obj)
          p.obj_size = LLVMGetBufferSize(p.obj);
        if (o.cache_only && p.obj)
        {
          LLVMDisposeMemoryBuffer(p.obj);
          p.obj = nullptr;
        }
        p.text.clear();
        p.text.shrink_to_fit();
        if (o.progress)
        {
          std::lock_guard<std::mutex> lock(report);
          compiled += !p.cache_hit;
          o.progress(++done, compiled);
        }
      }
    });
  unsigned started = 0;
  while (started < nt && pool.Add())
    started++;
  pool.Join();
  LLVMDisposeMemoryBuffer(bc);
  if (!started)
    return Fail(parts, 0, err, "cannot start a compile thread", o.cache_only);
  const auto t1 = Clock::now();
  if (cancelled())
    return Fail(parts, 0, err, "cancelled", o.cache_only);
  if (from_list)
  {
    // (the source's own results: waits for them)
    std::string name, text;
    if (!give_up)
      o.source->Next(name, text, source_err);
    retry = give_up || !source_err.empty();
  }
  if (!source_err.empty())
    return Fail(parts, 0, err, source_err, o.cache_only);
  if (parts.empty())
  {
    err = "no IR modules";
    return false;
  }
  for (auto& p : parts)
    if (!p.err.empty())
      return Fail(parts, 0, err, p.path + ": " + p.err, o.cache_only);
  size_t hits = 0, write_errs = 0;
  std::string first_write_err;
  for (auto& p : parts)
  {
    hits += p.cache_hit;
    if (!p.cache_err.empty() && !write_errs++)
      first_write_err = p.cache_err;
  }
  if (o.cache_only && write_errs)
  {
    if (o.cache_failed)
      *o.cache_failed = true;
    return Fail(parts, 0, err, first_write_err, o.cache_only);
  }
  std::error_code ec;
  if (!o.save_objects.empty() && !std::filesystem::is_directory(FsPath(o.save_objects), ec))
    return Fail(parts, 0, err, "--save-objects: not a directory: " + o.save_objects, o.cache_only);
  double sp = 0, so = 0, sc = 0;
  size_t obj_bytes = 0;
  for (auto& p : parts)
  {
    sp += p.t_parse;
    so += p.t_opt;
    sc += p.t_codegen;
    obj_bytes += p.obj_size;
    if (!o.save_objects.empty() && p.obj)
    {
      const auto out = FsPath(o.save_objects) / FsPath(p.path).filename().replace_extension(".obj");
      FILE* f = OpenFile(Utf8(out), true);
      const bool ok = f && std::fwrite(LLVMGetBufferStart(p.obj), 1, LLVMGetBufferSize(p.obj), f) ==
                               LLVMGetBufferSize(p.obj);
      if (f && std::fclose(f))
        return Fail(parts, 0, err, "cannot write " + Utf8(out), o.cache_only);
      if (!ok)
        return Fail(parts, 0, err, "cannot write " + Utf8(out), o.cache_only);
    }
  }

  if (o.compile_only)
  {
    size_t nf = 0;
    for (auto& p : parts)
    {
      nf += p.funcs.size();
      LLVMDisposeMemoryBuffer(p.obj);
    }
    std::printf("ir (compile only): %zu functions in %zu modules, %u threads: build %.2f s (parse+link %.2f, "
                "optimize %.2f, codegen %.2f thread-seconds); objects %.1f MB; peak memory %.0f -> %.0f MB" "\n",
                nf, parts.size(), started, Secs(t0, t1), sp, so, sc, obj_bytes / 1048576.0, mem0 / 1048576.0,
                PeakMemory() / 1048576.0);
    return true;
  }

  // After a complete load the cache keeps what it used: older versions of these modules go
  // (a temp file only once it is old: another process may be writing it)
  const auto finish_cache = [&]() -> size_t {
    size_t removed = 0;
    if (!use_cache)
      return removed;
    std::set<std::filesystem::path> used;
    for (auto& p : parts)
      used.insert(FsPath(p.cache_file).filename());
    const auto now = std::filesystem::file_time_type::clock::now();
    std::filesystem::directory_iterator it(cache_dir, ec), end;
    for (; !ec && it != end; it.increment(ec))
    {
      const std::filesystem::path name = it->path().filename();
      const bool obj = name.extension() == kCacheExt;
      const bool tmp = Utf8(name).find(std::string(kCacheExt) + ".tmp") != std::string::npos;
      std::error_code ec2;
      if (tmp)
      {
        const auto t = std::filesystem::last_write_time(it->path(), ec2);
        if (ec2 || now - t < std::chrono::minutes(10))
          continue;
      }
      if ((obj || tmp) && !used.count(name) && std::filesystem::remove(it->path(), ec2))
        removed++;
    }
    std::string text, old;
    if (!o.cache_id.empty() && !write_errs)
    {
      text = CompleteHead(o) + kBaseLine + base.Hex() + "\n";
      for (auto& p : parts)
        text += Utf8(FsPath(p.cache_file).filename()) + "\n";
    }
    const std::string complete = Utf8(cache_dir / kCompleteFile);
    if (!text.empty() && ReadAll(complete, old) && old == text)
      return removed;
    // (the old text goes first: it must not outlive what it says if the new one cannot be written)
    std::filesystem::remove(FsPath(complete), ec);
    if (!text.empty())
      if (FILE* f = OpenFile(complete, true))
      {
        std::fwrite(text.data(), 1, text.size(), f);
        std::fclose(f);
      }
    return removed;
  };
  // The summary line (link: what to say about linking)
  const auto summarize = [&](size_t nfuncs, const std::string& link, size_t removed) {
    char line[512];
    std::snprintf(line, sizeof(line),
                  "ir: %zu functions in %zu modules, %u threads: build %.2f s (parse+link %.2f, optimize %.2f, "
                  "codegen %.2f thread-seconds), %s; objects %.1f MB; peak memory %.0f -> %.0f MB",
                  nfuncs, parts.size(), started, Secs(t0, t1), sp, so, sc, link.c_str(), obj_bytes / 1048576.0,
                  mem0 / 1048576.0, PeakMemory() / 1048576.0);
    std::string summary = line;
    if (use_cache)
    {
      summary += "; cache " + std::to_string(hits) + "/" + std::to_string(parts.size()) + " modules";
      if (from_list)
        summary += " (listed: not translated again)";
      if (removed)
        summary += ", " + std::to_string(removed) + " old files removed";
      if (write_errs)
        summary += ", " + std::to_string(write_errs) + " not written (" + first_write_err + ")";
    }
    if (!cache_note.empty())
      summary += "; " + cache_note;
    std::printf("%s\n", summary.c_str());
    if (o.report)
      *o.report = summary;
  };
  if (o.cache_only)
  {
    size_t nf = 0;
    for (auto& p : parts)
      nf += p.funcs.size();
    const size_t removed = finish_cache();
    summarize(nf, "not linked", removed);
    return true;
  }

  // link everything into this process (a second load into the same slot replaces the first: the caller dropped its table)
  LLVMOrcLLJITRef& jit = *g_jit;
  if (jit)
  {
    if (LLVMErrorRef e = LLVMOrcDisposeLLJIT(jit))
      LLVMConsumeError(e);
    jit = nullptr;
  }
  LLVMOrcLLJITBuilderRef b = LLVMOrcCreateLLJITBuilder();
  if (LLVMErrorRef e = LLVMOrcCreateLLJIT(&jit, b))  // takes the builder
  {
    jit = nullptr;
    return Fail(parts, 0, err, "LLJIT: " + Take(e));
  }
  LLVMOrcJITDylibRef jd = LLVMOrcLLJITGetMainJITDylib(jit);
  LLVMOrcDefinitionGeneratorRef gen;
  if (LLVMErrorRef e = LLVMOrcCreateDynamicLibrarySearchGeneratorForProcess(
          &gen, LLVMOrcLLJITGetGlobalPrefix(jit), nullptr, nullptr))
    return Fail(parts, 0, err, "process symbols: " + Take(e));
  LLVMOrcJITDylibAddGenerator(jd, gen);
  LLVMOrcExecutionSessionRef es = LLVMOrcLLJITGetExecutionSession(jit);
  std::vector<LLVMOrcCSymbolMapPair> abs;
  for (const HostSymbol& s : kHostSymbols)
    abs.push_back({LLVMOrcExecutionSessionIntern(es, s.name),
                   {LLVMOrcJITTargetAddress(reinterpret_cast<uintptr_t>(s.addr)), {LLVMJITSymbolGenericFlagsExported, 0}}});
  if (LLVMErrorRef e = LLVMOrcJITDylibDefine(jd, LLVMOrcAbsoluteSymbols(abs.data(), abs.size())))
    return Fail(parts, 0, err, "host symbols: " + Take(e));
  // A link failure with objects from the cache: those files may be bad (damaged, or made against something the
  // key does not cover), so they go and the caller compiles again once (IrLoad)
  auto link_fail = [&](size_t from, std::string why) {
    if (hits)
    {
      for (auto& p : parts)
        if (p.cache_hit)
          std::filesystem::remove(FsPath(p.cache_file), ec);
      retry = true;
    }
    return Fail(parts, from, err, std::move(why));
  };
  for (size_t i = 0; i < parts.size(); i++)
  {
    LLVMMemoryBufferRef obj = parts[i].obj;
    parts[i].obj = nullptr;  // the JIT takes the buffer, also when it fails
    if (LLVMErrorRef e = LLVMOrcLLJITAddObjectFile(jit, jd, obj))
      return link_fail(i + 1, parts[i].path + ": " + Take(e));
  }
  table.clear();
  for (auto& p : parts)
    for (auto& name : p.funcs)
    {
      LLVMOrcJITTargetAddress addr = 0;
      if (LLVMErrorRef e = LLVMOrcLLJITLookup(jit, &addr, name.c_str()))
      {
        table.clear();
        return link_fail(parts.size(), name + ": " + Take(e));
      }
      table.push_back({u32(std::stoul(name.substr(2), nullptr, 16)), reinterpret_cast<AotFn>(addr)});
    }
  std::sort(table.begin(), table.end(), [](const AotEntry& a, const AotEntry& b) { return a.addr < b.addr; });
  const size_t nfuncs = table.size();
  for (auto& p : parts)
    for (auto [func, ret] : p.resumes)
    {
      auto it = std::lower_bound(table.begin(), table.begin() + nfuncs, func,
                                 [](const AotEntry& e, u32 a) { return e.addr < a; });
      if (it != table.begin() + nfuncs && it->addr == func)
        table.push_back({ret, it->fn, func});
    }
  if (o.bodies)
  {
    o.bodies->clear();
    for (auto& p : parts)
      o.bodies->insert(o.bodies->end(), p.bodies.begin(), p.bodies.end());
    std::sort(o.bodies->begin(), o.bodies->end(), [](const IrBody& a, const IrBody& b) { return a.lo < b.lo; });
  }
  // entries first at the same address (Rt::Find)
  std::stable_sort(table.begin(), table.end(), [](const AotEntry& a, const AotEntry& b) {
    return a.addr != b.addr ? a.addr < b.addr : (a.resume_of == 0 && b.resume_of != 0);
  });
  const auto t2 = Clock::now();
  const size_t removed = finish_cache();
  char link[48];
  std::snprintf(link, sizeof(link), "JIT link %.2f s", Secs(t1, t2));
  summarize(nfuncs, link, removed);
  return true;
}
}  // namespace

bool IrLoad(const IrOptions& o, std::vector<AotEntry>& table, std::string& err)
{
  bool retry = false;
  if (LoadOnce(o, table, err, true, retry, ""))
    return true;
  // cached objects failed to link and were deleted, or a listed one could not be read: from the modules. If that finds objects in
  // the cache that do not link: once more, without them
  std::string note;
  for (int i = 0; i < 2 && retry; i++)
  {
    note += (note.empty() ? "" : "; ") + std::string("cached objects were bad and rebuilt (") +
            (err.size() > 160 ? err.substr(0, 160) + "..." : err) + ")";  // (lists every symbol)
    if (LoadOnce(o, table, err, false, retry, note))
      return true;
  }
  return false;
}

bool IrAddFunction(const IrOptions& o, const std::string& name, std::string text, AotFn& fn, std::vector<u32>& resumes,
                   std::string& err)
{
  const LLVMMemoryBufferRef bc = ReadBitcode(o, err);
  if (!bc)
    return false;
  Part p;
  p.path = name;
  p.text = std::move(text);
  std::string key;
  if (!o.cache.empty())
  {
    const std::filesystem::path dir = FsPath(o.cache) / "patched";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    Hash128 h = CacheBase(o, bc);
    h.Add(p.text);
    key = h.Hex();
    p.cache_file = Utf8(dir / (key + kCacheExt));
  }
  // Without g_load_mutex: this takes a while, on a slow thread
  const auto compile = [&](bool from_cache) {
    p.cache_hit = from_cache && !key.empty() && ReadCache(p, key);
    if (!p.cache_hit)
    {
      Build(p, bc, o);
      if (!key.empty() && p.err.empty() && WriteCache(p, key))  // (not written: compiled again next time)
        PrunePatched(FsPath(p.cache_file).parent_path());
    }
    if (p.err.empty() && p.obj)
      return true;
    if (p.obj)
      LLVMDisposeMemoryBuffer(p.obj);
    p.obj = nullptr;
    err = p.err.empty() ? "no object" : p.err;
    return false;
  };
  // Takes p.obj. bad_object (out): the slot is there, but the object did not link; nothing of it is left behind
  LLVMOrcJITTargetAddress addr = 0;
  const auto link = [&](bool& bad_object) {
    const LLVMMemoryBufferRef obj = p.obj;
    p.obj = nullptr;
    bad_object = false;
    std::lock_guard<std::timed_mutex> turn(g_load_mutex);
    const auto slot = g_jits.find(o.slot);
    if (slot == g_jits.end() || !slot->second)
    {
      LLVMDisposeMemoryBuffer(obj);
      err = "the game's code is not loaded";
      return false;
    }
    const LLVMOrcLLJITRef jit = slot->second;
    LLVMErrorRef e = LLVMOrcLLJITLookup(jit, &addr, name.c_str());
    if (!e)
    {
      LLVMDisposeMemoryBuffer(obj);
      return true;
    }
    LLVMConsumeError(e);  // not there yet, as expected
    const LLVMOrcResourceTrackerRef rt = LLVMOrcJITDylibCreateResourceTracker(LLVMOrcLLJITGetMainJITDylib(jit));
    e = LLVMOrcLLJITAddObjectFileWithRT(jit, rt, obj);  // (takes the buffer, also when it fails)
    if (!e)
      e = LLVMOrcLLJITLookup(jit, &addr, name.c_str());
    if (e)
    {
      err = Take(e);
      bad_object = true;
      if (LLVMErrorRef r = LLVMOrcResourceTrackerRemove(rt))  // else its name stays taken
        LLVMConsumeError(r);
    }
    LLVMOrcReleaseResourceTracker(rt);  // (linked: its code stays with the slot's)
    return !bad_object;
  };
  bool bad_object = false;
  bool ok = compile(true) && link(bad_object);
  if (!ok && bad_object && p.cache_hit)
  {
    // As in LoadOnce: the file may be bad, so it goes and the function is compiled again, once
    std::error_code ec;
    std::filesystem::remove(FsPath(p.cache_file), ec);
    p.funcs.clear();
    p.resumes.clear();
    p.bodies.clear();
    ok = compile(false) && link(bad_object);
  }
  LLVMDisposeMemoryBuffer(bc);
  if (!ok)
    return false;
  fn = reinterpret_cast<AotFn>(addr);
  resumes.clear();
  for (const auto& r : p.resumes)
    resumes.push_back(r.second);
  return true;
}

struct IrThread::Impl
{
  explicit Impl(std::function<void()> body) : pool(std::move(body)) {}
  Pool pool;
  bool started = false;
};
IrThread::IrThread(std::function<void()> body) : m(std::make_unique<Impl>(std::move(body))) { m->started = m->pool.Add(); }
IrThread::~IrThread() = default;
bool IrThread::Started() const { return m->started; }

bool IrUnload(const std::string& slot, bool wait)
{
  std::unique_lock<std::timed_mutex> turn(g_load_mutex, std::defer_lock);
  if (wait)
    turn.lock();
  else if (!turn.try_lock_for(std::chrono::milliseconds(100)))  // (IrAddFunction links in a few ms)
    return false;
  const auto it = g_jits.find(slot);
  if (it == g_jits.end())
    return true;
  if (it->second)
    if (LLVMErrorRef e = LLVMOrcDisposeLLJIT(it->second))
      LLVMConsumeError(e);
  if (g_jit == &it->second)
    g_jit = nullptr;
  g_jits.erase(it);
  return true;
}

struct IrJob::Impl
{
  IrOptions o;
  std::atomic<bool> cancel{false};
  std::mutex mutex;
  std::condition_variable cv;
  bool finished = false;
  std::unique_ptr<Pool> thread;  // (a Pool for its stack size)
};

IrJob::IrJob(IrOptions o) : m(std::make_unique<Impl>())
{
  m->o = std::move(o);
  m->o.bodies = &bodies;
  m->o.report = &report;
  m->o.cache_failed = &cache_failed;
  m->o.cancel = &m->cancel;
  m->thread = std::make_unique<Pool>([this] {
    {
      std::lock_guard<std::timed_mutex> turn(g_load_mutex);
      ok = IrLoad(m->o, table, err);
    }
    std::lock_guard<std::mutex> lock(m->mutex);
    m->finished = true;
    m->cv.notify_all();
  });
  if (!m->thread->Add())
  {
    err = "cannot start the load's thread";
    m->finished = true;
  }
}

IrJob::~IrJob()
{
  Cancel();
  m->thread->Join();
}

void IrJob::Cancel() { m->cancel = true; }
bool IrJob::Cancelled() const { return m->cancel; }

bool IrJob::Wait(std::chrono::milliseconds t)
{
  std::unique_lock<std::mutex> lock(m->mutex);
  return m->cv.wait_for(lock, t, [&] { return m->finished; });
}
}  // namespace ppc
#endif
