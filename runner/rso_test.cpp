// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: differential test of translated RSO module code (the recorded vectors have none).
//
// usage: rso_test --dol DOL --sel SELFILE --rso DIR --ram PREFIX [--cache DIR] [--runs N] [--seed N] [--module NAME]
//                 [--func LINKADDR] [--show N]
//   PREFIX_mem1.bin / PREFIX_mem2.bin: RAM of the running game (from a save state)
// Each module is put into that RAM at a random address, its .bss at another, and linked there by the code below
// (written apart from translator/rso.cpp, which it checks). Every function is then run from random registers
// (pointers found in the RAM, small numbers, floats) twice, by the reference interpreter and translated; both must
// make the same memory accesses in the same order and, when the call returns, leave the same registers. Runs that end in a
// bad access or hit the limit are compared up to there. Resume points (Rt::Resumable) are entered the same way.
// --skew N / --skew-bss N: give translated code a module / .bss address that is N bytes off (the test must then fail).
// Reads game-derived files; prints addresses and counts only.
#include <bit>
#include <algorithm>
#include <set>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "interp.h"
#include "ir_jit.h"
#include "rt.h"
#include "translator/source.h"

using namespace ppc;
namespace fs = std::filesystem;

namespace
{
std::vector<u8> ReadFile(const std::string& p)
{
  std::ifstream f(p, std::ios::binary);
  return std::vector<u8>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
u32 BE32(const u8* p) { return (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | p[3]; }
void Put32(u8* p, u32 v)
{
  for (int i = 3; i >= 0; i--, v >>= 8)
    p[i] = u8(v);
}

constexpr u32 kStop = 0x80001000;  // the return address of every test call

// Translated code takes the host's NaNs, as Dolphin's JIT does (ir_ops.cpp), so two NaNs count as equal, but only where the
// value is a float: integers from -1 to -8388607 are NaN patterns too. An integer from fctiw(z) is the low word of a NaN
// with the high word FFF8000x: it must match.
bool SameDouble(u64 x, u64 y)
{
  auto converted = [](u64 v) { return (v >> 33) == 0xFFF80000u >> 1 && u32(v); };
  return x == y || (std::isnan(U2D(x)) && std::isnan(U2D(y)) && ((!converted(x) && !converted(y)) || u32(x) == u32(y)));
}
bool SameFloat(u32 x, u32 y)
{
  return x == y || (std::isnan(std::bit_cast<float>(x)) && std::isnan(std::bit_cast<float>(y)));
}
// Loads and stores of FPRs
bool IsFpAccess(u32 w)
{
  const u32 op = w >> 26, x = (w >> 1) & 0x3FF;
  return (op >= 48 && op <= 57) || op == 60 || op == 61 || (op == 4 && ((x & 63) == 6 || (x & 63) == 7 || (x & 63) == 38 || (x & 63) == 39)) ||
         (op == 31 && x >= 535 && x <= 759 && (x & 31) == 23);
}

// RAM with an undo log and a trace of accesses; code is write-protected (translated code would not see a change)
class TestBus : public Bus
{
public:
  std::vector<u8> mem1, mem2, lc = std::vector<u8>(0x4000);
  std::vector<std::pair<u32, u32>> code;  // [lo, hi)
  struct Access
  {
    u32 addr, kind;  // kind: size, | 0x100 write, 0x200 dcbz, 0x400 refused
    u64 value;
    bool fp;  // by an FP instruction (known for the interpreter's)
  };
  bool fp = false;
  std::vector<Access> trace;
  std::vector<std::pair<u8*, u8>> undo;
  u32 tb = 0;

  u8* Ptr(u32 a, u32 size)
  {
    const u32 seg = a >> 28, off = a & 0x0FFFFFFF;
    if ((seg == 0x8 || seg == 0xC) && off + size <= mem1.size())
      return &mem1[off];
    if ((seg == 0x9 || seg == 0xD) && off + size <= mem2.size())
      return &mem2[off];
    if (seg == 0xE && off + size <= lc.size())
      return &lc[off];
    return nullptr;
  }
  bool Refuse(u32 a, u32 kind)
  {
    trace.push_back({a, kind | 0x400, 0, fp});
    return false;
  }
  bool IsCode(u32 a, u32 size) const
  {
    const u32 k = (a & 0x0FFFFFFF) | 0x80000000;
    if ((a >> 28) != 8 && (a >> 28) != 0xC)
      return false;
    for (auto [lo, hi] : code)
      if (k < hi && k + size > lo)
        return true;
    return false;
  }
  bool Read(u32 a, u32 size, u64* v) override
  {
    const u8* p = Ptr(a, size);
    if (!p)
      return Refuse(a, size);
    *v = 0;
    for (u32 i = 0; i < size; i++)
      *v = *v << 8 | p[i];
    trace.push_back({a, size, *v, fp});
    return true;
  }
  void Set(u8* p, u8 v)
  {
    undo.push_back({p, *p});
    *p = v;
  }
  bool Write(u32 a, u32 size, u64 v) override
  {
    u8* p = Ptr(a, size);
    if (!p || IsCode(a, size))
      return Refuse(a, size | 0x100);
    if (size < 8)
      v &= (1ull << 8 * size) - 1;
    trace.push_back({a, size | 0x100, v, fp});
    for (u32 i = 0; i < size; i++)
      Set(p + i, u8(v >> 8 * (size - 1 - i)));
    return true;
  }
  bool Fetch(u32 a, u32* inst) override
  {
    const u8* p = (a >> 28) == 8 && !(a & 3) ? Ptr(a, 4) : nullptr;
    if (!p)
      return false;
    *inst = BE32(p);
    return true;
  }
  bool ZeroLine(u32 a) override
  {
    a &= ~31u;
    u8* p = Ptr(a, 32);
    if (!p || IsCode(a, 32))
      return Refuse(a, 0x200);
    trace.push_back({a, 0x200, 0, fp});
    for (u32 i = 0; i < 32; i++)
      Set(p + i, 0);
    return true;
  }
  bool LcDma(bool, u32 m, u32, u32) override { return Refuse(m, 0x800); }
  bool Spr(bool write, u32 spr, u32* v) override
  {
    if (write)
      return Refuse(spr, 0x1000);
    *v = tb += 1000;
    trace.push_back({spr, 0x1000, *v, fp});
    return true;
  }
  void Rollback()
  {
    for (size_t i = undo.size(); i-- > 0;)
      *undo[i].first = undo[i].second;
    undo.clear();
    trace.clear();
    tb = 0;
  }
};

// Compares the two runs' accesses in order. A store of an FPR may differ in its NaNs; integer code may then load those words
// and pass them on (copies of structures), nothing else may differ.
class Compare
{
public:
  bool Same(const TestBus::Access& a, const TestBus::Access& b)
  {
    if (a.addr != b.addr || a.kind != b.kind)
      return false;
    const u32 size = a.kind & 0xFF;
    if (a.value == b.value)
    {
      if ((a.kind & 0x100) && !m_at.empty())
        for (u32 i = 0; i < size; i += 4)
          m_at.erase((a.addr + i) & ~3u);
      return true;
    }
    if (size != 4 && size != 8)
      return false;
    const bool write = a.kind & 0x100;
    if (write && a.fp &&
        (size == 4 ? SameFloat(u32(a.value), u32(b.value)) :
                     SameDouble(a.value, b.value) || (SameFloat(u32(a.value >> 32), u32(b.value >> 32)) && SameFloat(u32(a.value), u32(b.value)))))
    {
      Words(size, a, b, [&](u32 at, u32 x, u32 y) { m_at.insert(at); m_pairs.insert({x, y}); return true; });
      return true;
    }
    return Words(size, a, b, [&](u32 at, u32 x, u32 y) {
      if (x == y)
        return true;
      if (write ? !SameWord(x, y) : !m_at.count(at))
        return false;
      m_at.insert(at);
      m_pairs.insert({x, y});
      return true;
    });
  }
  // (an FPR can also hold two words copied with lfd)
  bool SameFpr(u64 x, u64 y) const
  {
    return SameDouble(x, y) || (SameWord(u32(x >> 32), u32(y >> 32)) && SameWord(u32(x), u32(y)));
  }
  bool SameWord(u32 x, u32 y) const { return x == y || m_pairs.count({x, y}); }

private:
  template <typename F>
  static bool Words(u32 size, const TestBus::Access& a, const TestBus::Access& b, F f)
  {
    bool ok = true;
    for (u32 i = 0; i < size; i += 4)
      ok = f(a.addr + i, u32(a.value >> 8 * (size - 4 - i)), u32(b.value >> 8 * (size - 4 - i))) && ok;
    return ok;
  }
  std::set<u32> m_at;                      // words that hold different NaNs (or halves of them)
  std::set<std::pair<u32, u32>> m_pairs;  // what those words held: interpreter, translated
};

// A module file linked at (at, bss): every relocation, code and data (tools/rsolink.py's rules)
std::vector<u8> LinkAt(const std::vector<u8>& file, const std::map<std::string, u32>& syms, u32 at, u32 bss)
{
  std::vector<u8> b = file;
  const u32 nsec = BE32(&b[8]), so = BE32(&b[12]);
  std::vector<u32> sec(nsec);
  for (u32 i = 0; i < nsec; i++)
  {
    const u32 o = BE32(&file[so + 8 * i]), n = BE32(&file[so + 8 * i + 4]);
    sec[i] = o ? at + o : n ? bss : 0;
    Put32(&b[so + 8 * i], sec[i]);
  }
  const u32 unres = sec[1] + BE32(&file[0x2C]), imp = BE32(&file[0x4C]), names = BE32(&file[0x54]);
  for (int ext = 0; ext < 2; ext++)
  {
    const u32 ro = BE32(&file[0x30 + 8 * ext]), rs = BE32(&file[0x34 + 8 * ext]);
    for (u32 j = 0; j < rs / 12; j++)
    {
      const u32 off = BE32(&file[ro + 12 * j]), info = BE32(&file[ro + 12 * j + 4]), add = BE32(&file[ro + 12 * j + 8]);
      u32 s;
      if (ext)
      {
        auto it = syms.find(reinterpret_cast<const char*>(&file[names + BE32(&file[imp + 12 * (info >> 8)])]));
        s = it == syms.end() ? unres : it->second + add;
      }
      else
        s = sec[info >> 8] + add;
      const u32 type = info & 0xFF;
      if (type == 1)
        Put32(&b[off], s);
      else if (type == 10)
        Put32(&b[off], (BE32(&b[off]) & 0xFC000003) | ((s - (at + off)) & 0x03FFFFFC));
      else
      {
        const u32 v = type == 6 ? (s + 0x8000) >> 16 : s;
        b[off] = u8(v >> 8);
        b[off + 1] = u8(v);
      }
    }
  }
  Put32(&b[12], at + so);  // as the loader leaves the header
  Put32(&b[16], at + BE32(&file[16]));
  return b;
}

std::string Diff(const Cpu& a, const Cpu& b, const Compare& cmp)
{
  char s[96];
  auto d = [&](const char* n, int i, u64 x, u64 y) {
    std::snprintf(s, sizeof(s), "%s%d interpreter %llX translated %llX", n, i, (unsigned long long)x, (unsigned long long)y);
    return std::string(s);
  };
  if (a.pc != b.pc) return d("pc", 0, a.pc, b.pc);
  for (int i = 0; i < 32; i++)
  {
    if (!cmp.SameWord(a.gpr[i], b.gpr[i])) return d("r", i, a.gpr[i], b.gpr[i]);
    if (!cmp.SameFpr(a.ps0[i], b.ps0[i])) return d("f", i, a.ps0[i], b.ps0[i]);
    if (!cmp.SameFpr(a.ps1[i], b.ps1[i])) return d("ps1_", i, a.ps1[i], b.ps1[i]);
  }
  if (a.lr != b.lr) return d("lr", 0, a.lr, b.lr);
  if (a.ctr != b.ctr) return d("ctr", 0, a.ctr, b.ctr);
  if (a.CR() != b.CR()) return d("cr", 0, a.CR(), b.CR());
  if (a.GetXER() != b.GetXER()) return d("xer", 0, a.GetXER(), b.GetXER());
  if ((a.fp.fpscr ^ b.fp.fpscr) & FPSCR_CONTROL) return d("fpscr", 0, a.fp.fpscr, b.fp.fpscr);  // (status bits: ir_ops.cpp)
  return "";
}
}  // namespace

int main(int argc, char** argv)
{
  std::string dol_path, sel_path, rso_dir, ram, only;
  IrOptions ir;
  ir.bitcode = (fs::path(argv[0]).parent_path() / "ir" / "ir_ops.bc").string();
  ir.passes = "always-inline,globaldce,function(sroa,early-cse<memssa>,instcombine<no-verify-fixpoint>,simplifycfg)";
  ir.codegen = 1;
  int runs = 8, show = 10;
  u32 seed = 1, func = 0, skew_image = 0, skew_bss = 0;
  bool args_ok = argc % 2 == 1;  // every option has a value
  for (int i = 1; i + 1 < argc; i += 2)
  {
    const std::string a = argv[i], v = argv[i + 1];
    if (a == "--dol") dol_path = v;
    else if (a == "--sel") sel_path = v;
    else if (a == "--rso") rso_dir = v;
    else if (a == "--ram") ram = v;
    else if (a == "--cache") ir.cache = v;
    else if (a == "--runs") runs = std::stoi(v);
    else if (a == "--seed") seed = u32(std::stoul(v));
    else if (a == "--module") only = v;
    else if (a == "--func") func = u32(std::stoul(v, nullptr, 16));
    else if (a == "--skew") skew_image = u32(std::stoul(v));
    else if (a == "--skew-bss") skew_bss = u32(std::stoul(v));
    else if (a == "--show") show = std::stoi(v);
    else
    {
      std::fprintf(stderr, "unknown option %s\n", a.c_str());
      args_ok = false;
    }
  }
  const std::vector<u8> dol_b = ReadFile(dol_path), sel_b = ReadFile(sel_path);
  TestBus bus;
  bus.mem1 = ReadFile(ram + "_mem1.bin");
  bus.mem2 = ReadFile(ram + "_mem2.bin");
  std::vector<phr::xlat::RsoFile> files;
  std::error_code ec;
  for (const auto& e : fs::directory_iterator(rso_dir, ec))
    if (phr::xlat::IsTranslatedRso(e.path().filename().string()))
      files.push_back({e.path().filename().string(), ReadFile(e.path().string())});
  phr::xlat::Dol dol(dol_b.data(), dol_b.size());
  std::vector<phr::xlat::SelExport> sel;
  if (!args_ok || files.empty() || bus.mem1.size() != 0x1800000 || bus.mem2.empty() || !dol.Valid() ||
      !phr::xlat::ParseSelExports(sel_b.data(), sel_b.size(), sel))
  {
    std::fprintf(stderr, "usage: rso_test --dol DOL --sel SELFILE --rso DIR --ram PREFIX [--cache DIR] [--runs N] "
                         "[--seed N] [--module NAME] [--func LINKADDR] [--show N]\n");
    return 2;
  }
  std::map<std::string, const std::vector<u8>*> by_name;
  for (const auto& f : files)
    by_name[f.name] = &f.data;

  phr::xlat::TranslateSource src(dol_b.data(), dol_b.size(), sel_b.data(), sel_b.size(), files);
  ir.source = &src;
  ir.source_id = "rsotest";
  std::vector<AotEntry> all;
  std::string err;
  if (!IrLoad(ir, all, err))
  {
    std::fprintf(stderr, "cannot load the translated code: %s\n", err.c_str());
    return 1;
  }
  std::printf("%s\n", src.Summary().c_str());
  const phr::xlat::RsoSet set = src.TakeRsos();

  // DOL symbols (tools/ppcscan.py sel_base) and the DOL's own text (the dump has PrimeHack's patches)
  std::map<std::string, u32> syms;
  const std::map<u32, int> sec_of{{1, 0}, {2, 1}, {5, 11}, {6, 12}, {8, 13}, {9, 14}};
  for (const auto& e : sel)
  {
    if (auto it = sec_of.find(e.section); it != sec_of.end() && dol.Find(it->second))
      syms[e.name] = dol.Find(it->second)->addr + e.offset;
    else if (e.section == 7)
      syms[e.name] = dol.BssAddr() + e.offset;
    else if (e.section == 11)
      syms[e.name] = dol.Find(13)->addr + dol.Find(13)->size + e.offset;
    else if (e.section == 65521)
      syms[e.name] = e.offset;
  }
  for (const auto& s : dol.Sections())
    if (s.text)
    {
      std::memcpy(&bus.mem1[s.addr & 0x0FFFFFFF], &dol_b[s.off], s.size);
      bus.code.push_back({s.addr, s.addr + s.size});
    }
  const u32 r2 = dol.Find(14)->addr + 0x8000, r13 = dol.Find(13)->addr + 0x8000;

  std::mt19937 rng(seed);
  std::vector<u32> pointers;  // values in RAM that look like pointers to data
  for (int i = 0; i < 4000000 && pointers.size() < 200000; i++)
  {
    const u32 v = BE32(&bus.mem1[(rng() % (bus.mem1.size() / 4)) * 4]);
    if (!(v & 3) && ((v >= 0x80600000 && v < 0x81700000) || (v >= 0x90000000 && v < 0x93000000)))
      pointers.push_back(v);
  }
  auto split = std::partition_point(all.begin(), all.end(), [&](const AotEntry& e) { return e.addr < set.lo; });
  u64 n_runs = 0, n_ret = 0, n_bad_access = 0, n_limit = 0, n_other = 0, n_popped = 0, n_fail = 0, n_resumed = 0, accesses = 0, native = 0;
  size_t n_funcs = 0;
  std::vector<u32> mod(2 * set.modules.size());
  SetHostFPMode(0);
  for (const auto& m : set.modules)
  {
    if (!only.empty() && m.name.find(only) == std::string::npos)
      continue;
    // the module somewhere, its .bss elsewhere; 4-byte aligned would do, the game's heap gives 32
    const u32 at = 0x80E00000 + (rng() % 0x10000) * 32, bss = 0x81200000 + (rng() % 0x10000) * 32;
    const std::vector<u8> img = LinkAt(*by_name[m.name], syms, at, bss);
    std::vector<u8> saved(bus.mem1.begin() + (at - 0x80000000), bus.mem1.begin() + (at - 0x80000000) + img.size());
    std::copy(img.begin(), img.end(), bus.mem1.begin() + (at - 0x80000000));
    u32 bss_found = 0;
    if (!m.HeaderMatches(&bus.mem1[at - 0x80000000], img.size(), at, bss_found) || (m.bss_sec && bss_found != bss) ||
        !m.Differences(&bus.mem1[at - 0x80000000], at, bss).empty())
    {
      std::printf("FAIL %s: not recognised at %08X\n", m.name.c_str(), at);
      n_fail++;
    }
    const u32 delta = at - m.base;
    mod[2 * m.index] = delta + skew_image;
    mod[2 * m.index + 1] = bss - m.bss + skew_bss;
    bus.code.push_back({at + m.code_off, at + m.code_off + m.code_size});
    std::vector<AotEntry> table(all.begin(), split);
    for (auto it = split; it != all.end(); ++it)
      if (it->addr - m.base < m.size)
        table.push_back({it->addr + delta, it->fn, it->resume_of ? it->resume_of + delta : 0});
    for (size_t row = size_t(split - all.begin()); row < table.size(); row++)
    {
      const AotEntry& e = table[row];
      const u32 fn = e.resume_of ? e.resume_of : e.addr;
      if (func && fn - delta != func)
        continue;
      n_funcs += !e.resume_of;
      u32 frame = 0;
      if (e.resume_of)
      {
        const u32 w = BE32(&bus.mem1[fn - 0x80000000]);  // stwu r1,-frame(r1)
        if ((w & 0xFFFF0000) != 0x94210000 || rng() % 4)
          continue;
        frame = u32(-s32(s16(u16(w))));
      }
      for (int k = 0; k < (e.resume_of ? 1 : runs); k++)
      {
        Cpu in;
        in.pc = e.addr;
        in.lr = kStop;
        in.msr = 0x9032 | (rng() % 4 ? 0x2000 : 0);  // without MSR.FP: FP instructions go through phr_exec
        in.fp.msr = in.msr;
        in.hid2 = 0xE0000000;
        for (int i = 0; i < 32; i++)
        {
          const u32 c = rng() % 8;
          in.gpr[i] = c < 5 ? pointers[rng() % pointers.size()] : c == 5 ? rng() % 64 : c == 6 ? rng() : bss + (rng() % 64) * 4;
          in.ps0[i] = in.ps1[i] = D2U(double(float(s32(rng() % 2000) - 1000) / 8));
        }
        in.SetCR(u32(rng()));
        in.ctr = rng() % 16 + 1;
        in.gpr[1] = 0x81780000 + (rng() % 256) * 16;
        in.gpr[2] = r2;
        in.gpr[13] = r13;
        const u32 sp = in.gpr[1] + frame;
        Put32(&bus.mem1[in.gpr[1] - 0x80000000], sp);
        Put32(&bus.mem1[sp + 4 - 0x80000000], kStop);

        // the interpreter
        Cpu a = in;
        std::string ea;
        u64 steps = 0;
        {
          Interp it(a, bus);
          it.spr_log = true;
          while (a.gpr[1] <= sp && !(a.pc == kStop && a.gpr[1] == sp))
          {
            if (++steps > 100000)
            {
              ea = "limit";
              break;
            }
            u32 w = 0;
            bus.fp = bus.Fetch(a.pc, &w) && IsFpAccess(w);
            if (!it.Step())
            {
              ea = it.error.empty() ? "stopped" : it.error;
              break;
            }
          }
        }
        std::vector<TestBus::Access> want;
        want.swap(bus.trace);
        bus.Rollback();

        // translated
        Rt rt(bus, table.data(), table.size());
        Cpu& b = rt.c;
        b = in;
        rt.nothrow = true;
        rt.stack_floor = IrStackFloor();
        rt.it.spr_log = true;
        rt.limit = 200000;
        rt.mod = mod.data();
        if (e.resume_of)
        {
          rt.SetResume(e.resume_of, e.addr, kStop, sp);
          e.fn(rt);
          n_resumed++;
        }
        if (!rt.aborted && !(b.pc == kStop && b.gpr[1] == sp) && b.gpr[1] <= sp)
          rt.Run(kStop, sp);
        native += rt.native_entries;
        const std::string eb = rt.aborted ? rt.error : "";

        n_runs++;
        std::string why;
        const size_t n = std::min(want.size(), bus.trace.size());
        Compare cmp;
        size_t i = 0;
        while (i < n && cmp.Same(want[i], bus.trace[i]))
          i++;
        char s[200];
        const bool refused = !want.empty() && (want.back().kind & 0x400);
        if (i < n)
        {
          std::snprintf(s, sizeof(s), "access %zu: interpreter %X %08X=%llX, translated %X %08X=%llX", i, want[i].kind,
                        want[i].addr, (unsigned long long)want[i].value, bus.trace[i].kind, bus.trace[i].addr,
                        (unsigned long long)bus.trace[i].value);
          why = s;
        }
        else if (ea.empty() && a.gpr[1] > sp)
          n_popped++;  // a start inside a function (switch case, shared tail): it popped a frame this call never made
        else if (ea.empty() && eb.empty())
        {
          n_ret++;
          why = want.size() != bus.trace.size() ? "different number of accesses" : Diff(a, b, cmp);
        }
        else if (refused && !eb.empty() && want.size() == bus.trace.size())
          n_bad_access++;  // both stopped at the same access
        else if (eb.find("call depth") != std::string::npos)
          n_limit++;
        else if (ea == "limit" && bus.trace.size() >= want.size())
          n_limit++;  // (translated code has the higher limit: it must have got at least as far)
        else if (ea.empty() != eb.empty() || refused || want.size() != bus.trace.size() ||
                 eb.find("did not return") != std::string::npos)
        {
          std::snprintf(s, sizeof(s), " (%zu / %zu accesses)", want.size(), bus.trace.size());
          why = "interpreter: " + (ea.empty() ? "returned" : ea) + "; translated: " + (eb.empty() ? "returned" : eb) + s;
        }
        else
          n_other++;  // both stopped without an access (alignment, an unsupported instruction in garbage)
        accesses += i;
        if (!why.empty() && n_fail++ < u64(show))
          std::printf("FAIL %s %s %08X (link %08X) run %d after %llu steps: %s\n", m.name.c_str(),
                      e.resume_of ? "resume" : "function", e.addr, e.addr - delta, k, (unsigned long long)steps, why.c_str());
        bus.Rollback();
      }
    }
    bus.code.pop_back();
    std::copy(saved.begin(), saved.end(), bus.mem1.begin() + (at - 0x80000000));
  }
  std::printf("%zu functions, %llu runs (%llu at resume points): %llu returned, %llu stopped at the same bad access, %llu at "
              "the limit, %llu popped a frame not theirs, %llu stopped otherwise; %llu accesses compared, %llu translated entries\n%llu FAILED\n",
              n_funcs, (unsigned long long)n_runs, (unsigned long long)n_resumed, (unsigned long long)n_ret,
              (unsigned long long)n_bad_access, (unsigned long long)n_limit, (unsigned long long)n_popped, (unsigned long long)n_other,
              (unsigned long long)accesses, (unsigned long long)native, (unsigned long long)n_fail);
  if (!n_runs)
    std::printf("nothing was tested (--module / --func match no function?)\n");
  return n_fail || !n_runs ? 1 : 0;
}
