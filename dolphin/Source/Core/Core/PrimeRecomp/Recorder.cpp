// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: per-call test-vector recorder. See Recorder.h, PrvFormat.h and C:\phr\notes\stage0-harness.md.
//
// targets.txt (in <User>/PrimeRecord/):
//   # comment
//   max_vectors 8            vectors per function (default 8)
//   max_instructions 5000000 longer calls are dropped
//   max_pages 4096           4 KB data pages touched per call (default 16 MB)
//   max_aborts 32            stop trying a function after this many dropped calls
//   max_mb 1024              stop recording when the .prv file reaches this size
//   policy pow2              record calls 1,2,4,8,... of each function (default); "all" = every call
//   game MP3 80004000 7C0802A6   tag (<= 7 chars), signature address + expected word in RAM
//   8001A2B4 8001A300 ...        function entry addresses for the last game line (any number per line)
#include "Core/PrimeRecomp/Recorder.h"

#include <algorithm>
#include <bit>
#include <bitset>
#include <cstring>
#include <ctime>
#include <locale>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/IOFile.h"
#include "Common/Logging/Log.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/PrimeRecomp/PrvFormat.h"
#include "Core/System.h"

namespace PrimeRecomp
{
bool g_enabled = false;
bool g_active = false;

namespace
{
constexpr u32 TEXT_BASE = 0x80000000;
constexpr u32 TEXT_WORDS = 0x01800000 / 4;  // MEM1
constexpr u32 PAGE = 4096;

struct Game
{
  std::string tag;
  u32 sig_addr = 0, sig_word = 0;
  std::vector<u64> bits = std::vector<u64>(TEXT_WORDS / 64);
  u32 count = 0;
  bool Has(u32 pc) const
  {
    const u32 i = (pc - TEXT_BASE) >> 2;
    return pc >= TEXT_BASE && i < TEXT_WORDS && ((bits[i >> 6] >> (i & 63)) & 1);
  }
};

struct DataPage
{
  std::bitset<PAGE> rd, wr;
  u8 data[PAGE];
};
struct CodePage
{
  std::bitset<PAGE / 4> seen;
  u32 words[PAGE / 4];
};

struct Frame
{
  u32 func = 0, lr = 0, sp = 0, game = 0, call_index = 0, flags = 0;
  u64 start_instr = 0;
  PrvState in{};
  std::unordered_map<u32, std::unique_ptr<DataPage>> data;
  std::unordered_map<u32, std::unique_ptr<CodePage>> code;
  std::vector<PrvMmio> mmio;
  bool overflow = false;
};

struct FuncStat
{
  u32 calls = 0, recorded = 0, aborted = 0;
};

struct Recorder
{
  Core::System* system = nullptr;
  std::vector<Game> games;
  u32 max_vectors = 8, max_pages = 4096, max_aborts = 32, max_mb = 1024;
  u64 max_instructions = 5000000;
  bool pow2 = true;
  int cur_game = -1;
  u64 instr = 0;
  // SPR access of the instruction just executed, logged at the next step (the GPR holds the value then)
  enum class Spr { None, Read, Write } spr_kind = Spr::None;
  u32 spr_num = 0, spr_gpr = 0;
  std::vector<std::unique_ptr<Frame>> frames;
  std::unordered_map<u64, FuncStat> stats;
  std::map<std::string, u64> aborts;
  File::IOFile out;
  std::string stamp, dir;
  u64 out_bytes = 0, vectors = 0;
  bool full = false;
};

Recorder* s_rec = nullptr;

enum class Kind
{
  Ram,
  Mmio
};

// Effective address -> key used in vectors (see PrvFormat.h).
Kind Classify(u32 addr, u32* key)
{
  const u32 top = addr >> 28;
  const u32 sub = (addr >> 24) & 0xF;
  if (top == 0xE)
  {
    *key = 0xE0000000 | (addr & 0x3FFFF);
    return Kind::Ram;
  }
  if (top == 0x8 || top == 0x9 || top == 0x0 || top == 0x1 ||
      ((top == 0xC || top == 0xD) && !(top == 0xC && (sub == 0x8 || sub == 0xC || sub == 0xD))))
  {
    *key = addr & 0x3FFFFFFF;
    return Kind::Ram;
  }
  *key = addr;
  return Kind::Mmio;
}

void CaptureState(const PowerPC::PowerPCState& st, PrvState* s)
{
  s->pc = st.pc;
  s->lr = st.spr[SPR_LR];
  s->ctr = st.spr[SPR_CTR];
  s->cr = st.cr.Get();
  s->xer = st.GetXER().Hex;
  s->msr = st.msr.Hex;
  s->fpscr = st.fpscr.Hex;
  s->hid2 = st.spr[SPR_HID2];
  for (int i = 0; i < 8; i++)
    s->gqr[i] = st.spr[SPR_GQR0 + i];
  for (int i = 0; i < 32; i++)
  {
    s->gpr[i] = st.gpr[i];
    s->ps0[i] = st.ps[i].PS0AsU64();
    s->ps1[i] = st.ps[i].PS1AsU64();
  }
}

FuncStat& Stat(u32 game, u32 func)
{
  return s_rec->stats[(u64(game) << 32) | func];
}

void Abort(Frame& f, const char* why)
{
  Stat(f.game, f.func).aborted++;
  s_rec->aborts[why]++;
}

void AbortAll(const char* why)
{
  for (auto& f : s_rec->frames)
    Abort(*f, why);
  s_rec->frames.clear();
}

DataPage& Page(Frame& f, u32 key)
{
  auto& p = f.data[key / PAGE];
  if (!p)
  {
    p = std::make_unique<DataPage>();
    if (f.data.size() > s_rec->max_pages)
      f.overflow = true;
  }
  return *p;
}

void ReadFinal(u32 key, u8* dst, u32 len)
{
  auto& memory = s_rec->system->GetMemory();
  if ((key >> 28) == 0xE)
  {
    for (u32 i = 0; i < len; i++)
      dst[i] = memory.GetL1Cache()[(key + i) & 0x3FFFF];
  }
  else
  {
    memory.CopyFromEmu(dst, key, len);
  }
}

void Put32(std::vector<u8>& b, u32 v)
{
  b.insert(b.end(), reinterpret_cast<u8*>(&v), reinterpret_cast<u8*>(&v) + 4);
}

// Emits ranges of set bits of one kind (read: live-in bytes with their data; write: final values).
u32 EmitData(Frame& f, std::vector<u8>& b, bool write)
{
  std::vector<u32> pages;
  for (auto& [pn, p] : f.data)
    pages.push_back(pn);
  std::sort(pages.begin(), pages.end());
  u32 n = 0;
  u32 run_start = 0, run_len = 0;
  std::vector<u8> run;
  auto flush = [&] {
    if (!run_len)
      return;
    if (write)
      ReadFinal(run_start, run.data(), run_len);
    Put32(b, run_start);
    Put32(b, run_len);
    b.insert(b.end(), run.begin(), run.end());
    while (b.size() & 3)
      b.push_back(0);
    n++;
    run_len = 0;
    run.clear();
  };
  for (u32 pn : pages)
  {
    DataPage& p = *f.data[pn];
    for (u32 i = 0; i < PAGE; i++)
    {
      const bool set = write ? p.wr[i] : p.rd[i];
      const u32 key = pn * PAGE + i;
      if (set)
      {
        if (run_len && run_start + run_len != key)
          flush();
        if (!run_len)
          run_start = key;
        run.push_back(write ? 0 : p.data[i]);
        run_len++;
      }
    }
  }
  flush();
  return n;
}

u32 EmitCode(Frame& f, std::vector<u8>& b)
{
  std::vector<u32> pages;
  for (auto& [pn, p] : f.code)
    pages.push_back(pn);
  std::sort(pages.begin(), pages.end());
  u32 n = 0;
  u32 run_start = 0;
  std::vector<u32> run;
  auto flush = [&] {
    if (run.empty())
      return;
    Put32(b, run_start);
    Put32(b, u32(run.size() * 4));
    for (u32 w : run)
    {
      const u32 be = std::byteswap(w);
      Put32(b, be);
    }
    n++;
    run.clear();
  };
  for (u32 pn : pages)
  {
    CodePage& p = *f.code[pn];
    for (u32 i = 0; i < PAGE / 4; i++)
    {
      if (!p.seen[i])
        continue;
      const u32 a = pn * PAGE + i * 4;
      if (!run.empty() && run_start + run.size() * 4 != a)
        flush();
      if (run.empty())
        run_start = a;
      run.push_back(p.words[i]);
    }
  }
  flush();
  return n;
}

void OpenOutput()
{
  Recorder& r = *s_rec;
  const std::string path = r.dir + "vectors-" + r.stamp + ".prv";
  r.out.Open(path, "wb");
  PrvFileHeader h{PRV_FILE_MAGIC, PRV_VERSION, sizeof(PrvState), 0};
  r.out.WriteBytes(&h, sizeof(h));
  r.out_bytes = sizeof(h);
  NOTICE_LOG_FMT(POWERPC, "PrimeRecomp: writing {}", path);
}

void Finish(Frame& f, const PowerPC::PowerPCState& st, u32 depth)
{
  Recorder& r = *s_rec;
  if (f.overflow)
  {
    Abort(f, "too many pages");
    return;
  }
  if (r.full)
    return;
  PrvRecordHeader h{};
  h.magic = PRV_RECORD_MAGIC;
  std::strncpy(h.game, r.games[f.game].tag.c_str(), sizeof(h.game) - 1);
  h.func = f.func;
  h.flags = f.flags;
  h.call_index = f.call_index;
  h.depth = depth;
  h.instructions = r.instr - f.start_instr;
  h.in = f.in;
  CaptureState(st, &h.out);
  std::vector<u8> body;
  h.n_read = EmitData(f, body, false);
  h.n_write = EmitData(f, body, true);
  h.n_code = EmitCode(f, body);
  h.n_mmio = u32(f.mmio.size());
  const u8* m = reinterpret_cast<const u8*>(f.mmio.data());
  body.insert(body.end(), m, m + f.mmio.size() * sizeof(PrvMmio));
  h.body_size = u32(sizeof(h) - 8 + body.size());
  if (!r.out.IsOpen())
    OpenOutput();
  r.out.WriteBytes(&h, sizeof(h));
  r.out.WriteBytes(body.data(), body.size());
  r.out_bytes += sizeof(h) + body.size();
  r.vectors++;
  Stat(f.game, f.func).recorded++;
  if (r.out_bytes >= u64(r.max_mb) << 20)
  {
    r.full = true;
    NOTICE_LOG_FMT(POWERPC, "PrimeRecomp: {} MB reached, recording stopped", r.max_mb);
  }
}

int DetectGame()
{
  auto& memory = s_rec->system->GetMemory();
  for (size_t i = 0; i < s_rec->games.size(); i++)
  {
    const Game& g = s_rec->games[i];
    if (g.sig_addr == 0 || memory.Read_U32(g.sig_addr) == g.sig_word)
      return int(i);
  }
  return -1;
}

void ForEachByte(u32 addr, u32 size, u64 value, bool write)
{
  for (auto& fp : s_rec->frames)
  {
    Frame& f = *fp;
    for (u32 i = 0; i < size; i++)
    {
      u32 key;
      Classify(addr + i, &key);
      DataPage& p = Page(f, key);
      const u32 o = key % PAGE;
      if (write)
      {
        p.wr[o] = true;
      }
      else if (!p.wr[o] && !p.rd[o])
      {
        p.rd[o] = true;
        p.data[o] = u8(value >> (8 * (size - 1 - i)));
      }
    }
  }
}

void Mmio(u32 addr, u32 size, u64 value, bool write)
{
  for (auto& fp : s_rec->frames)
  {
    fp->flags |= PRV_FLAG_MMIO;
    fp->mmio.push_back(PrvMmio{addr, u8(size), u8(write), 0, value});
  }
}

void WriteStats()
{
  Recorder& r = *s_rec;
  if (r.stats.empty())
    return;
  std::ostringstream o;
  o.imbue(std::locale::classic());
  o << "# PrimeRecomp recorder stats " << r.stamp << ": vectors " << r.vectors << ", bytes "
    << r.out_bytes << "\n# aborted calls by reason:";
  for (auto& [why, n] : r.aborts)
    o << " [" << why << " " << n << "]";
  o << "\n# game func calls recorded aborted\n";
  std::vector<std::pair<u64, FuncStat>> v(r.stats.begin(), r.stats.end());
  std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first < b.first; });
  for (auto& [k, s] : v)
  {
    char line[96];
    std::snprintf(line, sizeof(line), "%s %08X %u %u %u\n", r.games[k >> 32].tag.c_str(),
                  u32(k), s.calls, s.recorded, s.aborted);
    o << line;
  }
  File::WriteStringToFile(r.dir + "stats-" + r.stamp + ".txt", o.str());
}
}  // namespace

void Init(Core::System& system)
{
  Shutdown();
  const std::string dir = File::GetUserPath(D_USER_IDX) + "PrimeRecord" DIR_SEP;
  std::string text;
  if (!File::ReadFileToString(dir + "targets.txt", text))
    return;
  auto r = std::make_unique<Recorder>();
  r->system = &system;
  r->dir = dir;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line))
  {
    if (const auto h = line.find('#'); h != std::string::npos)
      line.resize(h);
    std::istringstream ls(line);
    std::string w;
    if (!(ls >> w))
      continue;
    auto num = [&](u64 def) {
      std::string v;
      return (ls >> v) ? std::stoull(v, nullptr, 0) : def;
    };
    if (w == "max_vectors")
      r->max_vectors = u32(num(8));
    else if (w == "max_instructions")
      r->max_instructions = num(5000000);
    else if (w == "max_pages")
      r->max_pages = u32(num(4096));
    else if (w == "max_aborts")
      r->max_aborts = u32(num(32));
    else if (w == "max_mb")
      r->max_mb = u32(num(1024));
    else if (w == "policy")
    {
      std::string p;
      ls >> p;
      r->pow2 = p != "all";
    }
    else if (w == "game")
    {
      Game g;
      std::string a, b;
      ls >> g.tag >> a >> b;
      g.tag.resize(std::min<size_t>(g.tag.size(), 7));
      if (!a.empty())
        g.sig_addr = u32(std::stoul(a, nullptr, 16));
      if (!b.empty())
        g.sig_word = u32(std::stoul(b, nullptr, 16));
      r->games.push_back(std::move(g));
    }
    else if (!r->games.empty())
    {
      Game& g = r->games.back();
      do
      {
        const u32 a = u32(std::stoul(w, nullptr, 16));
        const u32 i = (a - TEXT_BASE) >> 2;
        if (a >= TEXT_BASE && i < TEXT_WORDS && !(a & 3))
        {
          g.bits[i >> 6] |= u64(1) << (i & 63);
          g.count++;
        }
      } while (ls >> w);
    }
  }
  char stamp[32];
  const std::time_t t = std::time(nullptr);
  std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&t));
  r->stamp = stamp;
  for (auto& g : r->games)
    NOTICE_LOG_FMT(POWERPC, "PrimeRecomp: game {} sig {:08x}={:08x}, {} functions", g.tag,
                   g.sig_addr, g.sig_word, g.count);
  s_rec = r.release();
  g_enabled = !s_rec->games.empty();
  g_active = false;
}

void Shutdown()
{
  if (!s_rec)
    return;
  AbortAll("shutdown");
  WriteStats();
  s_rec->out.Close();
  delete s_rec;
  s_rec = nullptr;
  g_enabled = g_active = false;
}

void ResetFrames()
{
  if (s_rec)
  {
    AbortAll("state load");
    g_active = false;
  }
}

void OnStep(PowerPC::PowerPCState& st)
{
  Recorder& r = *s_rec;
  const u32 pc = st.pc;
  if (r.spr_kind != Recorder::Spr::None)
  {
    const PrvMmio e{PRV_SPR_ADDR + r.spr_num, 4, u8(r.spr_kind == Recorder::Spr::Write), 0,
                    st.gpr[r.spr_gpr]};
    for (auto& fp : r.frames)
      fp->mmio.push_back(e);
    r.spr_kind = Recorder::Spr::None;
  }
  if (!r.frames.empty())
  {
    if (pc < TEXT_BASE)
      AbortAll("exception");
    while (!r.frames.empty())
    {
      // A call ends when its caller resumes, even if a frame opened inside it never returned (code
      // entered by a branch, not a call): those inner frames are dropped.
      size_t k = r.frames.size();
      while (k > 0 && !(pc == r.frames[k - 1]->lr && st.gpr[1] == r.frames[k - 1]->sp))
        k--;
      if (k > 0)
      {
        while (r.frames.size() > k)
        {
          Abort(*r.frames.back(), "caller resumed");
          r.frames.pop_back();
        }
        Finish(*r.frames.back(), st, u32(r.frames.size() - 1));
        r.frames.pop_back();
        continue;
      }
      Frame& f = *r.frames.back();
      if (st.gpr[1] > f.sp)
      {
        Abort(f, "stack unwound");
        r.frames.pop_back();
        continue;
      }
      break;
    }
  }
  bool any = false;
  for (const Game& g : r.games)
    any |= g.Has(pc);
  if (any && !r.full)
  {
    if (r.cur_game < 0 || !r.games[r.cur_game].Has(pc) || DetectGame() != r.cur_game)
      r.cur_game = DetectGame();
    if (r.cur_game >= 0 && r.games[r.cur_game].Has(pc) && r.frames.size() < 64 &&
        !(!r.frames.empty() && r.frames.back()->func == pc && r.frames.back()->sp == st.gpr[1]))
    {
      FuncStat& s = Stat(r.cur_game, pc);
      s.calls++;
      if (s.recorded < r.max_vectors && s.aborted < r.max_aborts &&
          (!r.pow2 || std::has_single_bit(s.calls)))
      {
        auto f = std::make_unique<Frame>();
        f->func = pc;
        f->lr = st.spr[SPR_LR];
        f->sp = st.gpr[1];
        f->game = u32(r.cur_game);
        f->call_index = s.calls;
        f->start_instr = r.instr;
        CaptureState(st, &f->in);
        r.frames.push_back(std::move(f));
      }
    }
  }
  g_active = !r.frames.empty();
}

void OnInstruction(u32 pc, u32 inst)
{
  Recorder& r = *s_rec;
  r.instr++;
  if (r.instr - r.frames.front()->start_instr > r.max_instructions)
  {
    Abort(*r.frames.front(), "too long");
    r.frames.erase(r.frames.begin());
    g_active = !r.frames.empty();
    if (!g_active)
      return;
  }
  u32 flags = 0;
  if ((inst >> 26) == 31)
  {
    const u32 xo = (inst >> 1) & 0x3FF;
    const u32 spr = ((inst >> 16) & 0x1F) | ((inst >> 6) & 0x3E0);
    if (xo == 371 || (xo == 339 && (spr == SPR_DEC || spr == SPR_TL || spr == SPR_TU)))
      flags |= PRV_FLAG_TIMEBASE;
    if (xo == 371 || ((xo == 339 || xo == 467) && !PrvSprInState(spr)))
    {
      r.spr_kind = xo == 467 ? Recorder::Spr::Write : Recorder::Spr::Read;
      r.spr_num = spr;
      r.spr_gpr = (inst >> 21) & 31;
    }
    if (xo == 20 || xo == 150)
      flags |= PRV_FLAG_RESERVATION;
  }
  for (auto& fp : r.frames)
  {
    Frame& f = *fp;
    f.flags |= flags;
    auto& p = f.code[pc / PAGE];
    if (!p)
      p = std::make_unique<CodePage>();
    const u32 i = (pc % PAGE) / 4;
    p->seen[i] = true;
    p->words[i] = inst;
  }
}

void OnHLE()
{
  for (auto& f : s_rec->frames)
    f->flags |= PRV_FLAG_HLE;
}

void OnRead(u32 addr, u32 size, u64 value)
{
  u32 key;
  if (Classify(addr, &key) == Kind::Mmio)
    Mmio(addr, size, value, false);
  else
    ForEachByte(addr, size, value, false);
}

void OnWrite(u32 addr, u32 size, u64 value)
{
  u32 key;
  if (Classify(addr, &key) == Kind::Mmio)
    Mmio(addr, size, value, true);
  else
    ForEachByte(addr, size, value, true);
}

void OnZeroLine(u32 addr)
{
  OnWrite(addr & ~31u, 32, 0);
}

void OnLcDma(bool to_memory, u32 mem_addr, u32 cache_addr, u32 bytes)
{
  for (auto& f : s_rec->frames)
    f->flags |= PRV_FLAG_LC_DMA;
  // source bytes are inputs, destination bytes are outputs
  const u32 src = to_memory ? cache_addr : mem_addr;
  const u32 dst = to_memory ? mem_addr : cache_addr;
  for (u32 i = 0; i < bytes; i++)
  {
    u32 key;
    if (Classify(src + i, &key) != Kind::Ram)
      continue;
    u8 v;
    ReadFinal(key, &v, 1);
    ForEachByte(src + i, 1, v, false);
  }
  for (u32 i = 0; i < bytes; i++)
  {
    u32 key;
    if (Classify(dst + i, &key) == Kind::Ram)
      ForEachByte(dst + i, 1, 0, true);
  }
}
}  // namespace PrimeRecomp
