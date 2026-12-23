// SPDX-License-Identifier: GPL-2.0-or-later
// RSO modules: linking, function starts, recognising them in memory (see rso.h). Follows tools/rsolink.py and
// ppcscan.rso_functions.
#include "rso.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <unordered_map>

namespace phr::xlat {

using u32 = uint32_t;
using u64 = uint64_t;

static u32 BE32(const uint8_t* p) {
  return (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | u32(p[3]);
}
static void Put32(uint8_t* p, u32 v) {
  p[0] = uint8_t(v >> 24);
  p[1] = uint8_t(v >> 16);
  p[2] = uint8_t(v >> 8);
  p[3] = uint8_t(v);
}
static u32 Up(u32 x, u32 a) { return (x + a - 1) / a * a; }

constexpr u32 ALIGN = 32, HEADER = 0x58;

// The word of a relocated instruction: w with its field filled in for target s, the instruction at p
static bool Patch(u32& w, RsoSite::Type t, u32 s, u32 p) {
  switch (t) {
    case RsoSite::ADDR32: w = s; return true;
    case RsoSite::LO: w = (w & 0xFFFF0000) | (s & 0xFFFF); return true;
    case RsoSite::HA: w = (w & 0xFFFF0000) | ((s + 0x8000) >> 16); return true;
    case RsoSite::REL24: {
      u32 d = s - p;
      if ((d & 3) || d + 0x02000000u >= 0x04000000u) return false;
      w = (w & 0xFC000003) | (d & 0x03FFFFFC);
      return true;
    }
  }
  return false;
}

// The instructions Emitter::Native can give a run-time address: addis with the high half; addi and the D-form loads
// and stores (not lmw / stmw) with the low half
static bool IsAddressField(u32 w, RsoSite::Type t) {
  const u32 op = w >> 26;
  if (t == RsoSite::HA) return op == 15;
  return t == RsoSite::LO && (op == 14 || (op >= 32 && op <= 55 && op != 46 && op != 47));
}

const RsoSite* RsoModule::SiteAt(u32 off) const {
  auto it = std::lower_bound(sites.begin(), sites.end(), off, [](const RsoSite& s, u32 o) { return s.off < o; });
  return it != sites.end() && it->off == off ? &*it : nullptr;
}

bool RsoModule::HeaderMatches(const uint8_t* m, size_t avail, u32 at, u32& bss_at) const {
  if (avail < size) return false;
  if (BE32(m + 8) != nsec || BE32(m + 12) != at + sec_off || BE32(m + 16) != at + name_off ||
      BE32(m + 20) != name_size || BE32(m + 28) != bss_size)
    return false;
  if (BE32(m + sec_off + 8) != at + code_off || BE32(m + sec_off + 12) != code_size) return false;
  bss_at = bss_sec ? BE32(m + sec_off + 8 * bss_sec) : 0;
  return true;
}

std::vector<u32> RsoModule::Differences(const uint8_t* mem, u32 at, u32 bss_at, u32 from, u32 to) const {
  std::vector<u32> out;
  const uint8_t* m = mem + code_off;
  size_t k = size_t(std::lower_bound(sites.begin(), sites.end(), code_off + from,
                                     [](const RsoSite& s, u32 o) { return s.off < o; }) - sites.begin());
  to = std::min(to, code_size);
  for (u32 o = from; o < to; o += 4) {
    u32 w = BE32(code.data() + o);
    if (k < sites.size() && sites[k].off == code_off + o) {
      const RsoSite& s = sites[k++];
      u32 t = s.target + (s.base == RsoSite::IN_MODULE ? at - base : s.base == RsoSite::IN_BSS ? bss_at - bss : 0);
      if (!Patch(w, s.type, t, at + s.off)) {
        out.push_back(base + s.off);
        continue;
      }
    }
    if (BE32(m + o) != w) out.push_back(base + code_off + o);
  }
  return out;
}

const RsoModule* RsoSet::Find(u32 a) const {
  auto it = std::upper_bound(modules.begin(), modules.end(), a, [](u32 x, const RsoModule& m) { return x < m.base; });
  if (it == modules.begin()) return nullptr;
  --it;
  return a - it->base < it->size ? &*it : nullptr;
}

void RsoSet::AddTo(Dol& dol, std::vector<u32>& starts) const {
  for (const RsoModule& m : modules) {
    dol.AddText(m.base + m.code_off, m.code);
    for (const FunctionStart& f : m.starts) starts.push_back(f.addr);
  }
}

static bool IsTerminator(u32 w) {  // as funcs.cpp
  u32 op = w >> 26;
  return w == 0x4E800020 || (op == 18 && !(w & 1)) || w == 0x4C000064 ||
         (op == 19 && ((w >> 1) & 0x3FF) == 528 && ((w >> 21) & 0x14) == 0x14 && !(w & 1));
}

namespace {
struct Reloc {
  u32 off, sym, addend;  // sym: section (internal) or import (external)
  u32 type;
};

// The parts of an RSO header this needs; Parse checks every table against the file
struct Rso {
  u32 nsec, sec_off, name_off, name_size, bss_size;
  u32 prolog_sec, epilog_sec, unres_sec, prolog, epilog, unres;
  std::vector<std::pair<u32, u32>> secs;
  std::vector<std::string> imports;
  std::vector<Reloc> internal, external;

  const char* Parse(const std::vector<uint8_t>& b) {
    const size_t n = b.size();
    auto in = [&](u32 off, u32 size) { return u64(off) + size <= n; };
    if (n < HEADER || n > 0x1000000) return "not an RSO (size)";
    const uint8_t* p = b.data();
    nsec = BE32(p + 8), sec_off = BE32(p + 12), name_off = BE32(p + 16), name_size = BE32(p + 20);
    bss_size = BE32(p + 28);
    prolog_sec = p[0x20], epilog_sec = p[0x21], unres_sec = p[0x22];
    prolog = BE32(p + 0x24), epilog = BE32(p + 0x28), unres = BE32(p + 0x2C);
    u32 t[10];
    for (int i = 0; i < 10; i++) t[i] = BE32(p + 0x30 + 4 * i);  // int, ext, exp (+ names), imp (+ names)
    if (nsec > 256 || (sec_off & 3) || !in(sec_off, nsec * 8) || !in(t[0], t[1]) || !in(t[2], t[3]) || !in(t[7], t[8]))
      return "a table lies outside the file";
    for (u32 i = 0; i < nsec; i++) {
      u32 o = BE32(p + sec_off + 8 * i), s = BE32(p + sec_off + 8 * i + 4);
      if (o && !in(o, s)) return "a section lies outside the file";
      secs.push_back({o, s});
    }
    // only code in section 1 is handled (every module of the trilogy): the loader's section table is read there
    if (prolog_sec != 1 || epilog_sec != 1 || unres_sec != 1 || nsec < 2 || !secs[1].first || !secs[1].second ||
        (secs[1].first & 3) || (secs[1].second & 3))
      return "its code is not section 1";
    for (u32 i = 0; i < t[8] / 12; i++) {
      u64 no = u64(t[9]) + BE32(p + t[7] + 12 * i);
      if (no >= n) return "an import name lies outside the file";
      size_t e = size_t(no);
      while (e < n && p[e]) e++;
      imports.emplace_back(reinterpret_cast<const char*>(p + no), e - size_t(no));
    }
    for (int k = 0; k < 2; k++) {
      std::vector<Reloc>& out = k ? external : internal;
      const size_t syms = k ? imports.size() : secs.size();
      for (u32 j = 0; j < t[2 * k + 1] / 12; j++) {
        const uint8_t* r = p + t[2 * k] + 12 * j;
        Reloc x{BE32(r), BE32(r + 4) >> 8, BE32(r + 8), BE32(r + 4) & 0xFF};
        if (!in(x.off & ~3u, 4) || x.sym >= syms) return "a relocation lies outside the file";
        if (x.type != RsoSite::ADDR32 && x.type != RsoSite::LO && x.type != RsoSite::HA && x.type != RsoSite::REL24)
          return "unknown relocation type";
        out.push_back(x);
      }
    }
    return nullptr;
  }
};
}  // namespace

// DOL symbols by name: ELF section -> DOL section (ppcscan.Dol.sel_base)
static std::unordered_map<std::string, u32> DolSymbols(const Dol& dol, const std::vector<SelExport>& sel) {
  std::map<u32, u32> base{{7, dol.BssAddr()}, {65521, 0}};
  static constexpr int kMap[][2] = {{1, 0}, {2, 1}, {5, 11}, {6, 12}, {8, 13}, {9, 14}};  // ELF, DOL index (data4 = 11)
  for (const auto& m : kMap)
    if (const Dol::Section* s = dol.Find(m[1])) base[u32(m[0])] = s->addr;
  if (const Dol::Section* s = dol.Find(13)) base[11] = s->addr + s->size;  // .sbss follows .sdata
  std::unordered_map<std::string, u32> out;
  for (const SelExport& e : sel) {
    auto it = base.find(e.section);
    if (it != base.end()) out[e.name] = it->second + e.offset;
  }
  return out;
}

static void FindStarts(RsoModule& m, const Rso& r, const std::vector<uint8_t>& file, bool tail_targets) {
  std::map<u32, const char*> st;  // offset in the code section -> source; the first one wins
  st[r.prolog] = "_prolog";
  st[r.epilog] = "_epilog";
  st[r.unres] = "_unresolved";
  for (const Reloc& x : r.internal)
    if (x.sym == 1)
      st.emplace(x.addend, x.type == RsoSite::ADDR32 ? "reloc-addr32" : x.type == RsoSite::LO ? "reloc-lo" :
                           x.type == RsoSite::HA ? "reloc-ha" : "reloc-rel24");
  const uint8_t* code = file.data() + m.code_off;
  u32 prev = 1;
  for (u32 i = 0; i < m.code_size; i += 4) {
    u32 w = BE32(code + i);
    if ((w >> 26) == 18 && (w & 3) == 1) {  // a call the linker left without a relocation
      u32 li = w & 0x03FFFFFC;
      if (li & 0x02000000) li -= 0x04000000;
      if (li && i + li < m.code_size) st.emplace(i + li, "bl");
    }
    if (i && IsTerminator(prev) && (w & 0xFFFF0000) == 0x94210000) st.emplace(i, "prologue");
    if (i && prev == 0 && w != 0) st.emplace(i, "after-pad");
    prev = w;
  }
  for (auto it = st.begin(); it != st.end();) it = it->first < m.code_size && !(it->first & 3) ? std::next(it) : st.erase(it);
  if (tail_targets) {  // see FindFunctions, on the linked words
    auto region = [&](u32 o) { return std::prev(st.upper_bound(o)); };
    std::map<u32, const char*> tails;
    if (st.empty() || st.begin()->first != 0) st.emplace(0, "section");
    for (u32 i = 0; i < m.code_size; i += 4) {
      u32 w = BE32(m.code.data() + i);
      if ((w >> 26) != 18 || (w & 3)) continue;
      u32 li = w & 0x03FFFFFC;
      if (li & 0x02000000) li -= 0x04000000;
      u32 t = i + li;
      if (t >= m.code_size || t < 4 || st.count(t) || BE32(m.code.data() + t) == 0 || region(t) == region(i)) continue;
      if (IsTerminator(BE32(m.code.data() + t - 4))) tails.emplace(t, "b-tail");
    }
    st.insert(tails.begin(), tails.end());
  }
  for (auto it = st.begin(); it != st.end(); ++it) {
    u32 end = std::next(it) == st.end() ? m.code_size : std::next(it)->first;
    m.starts.push_back({m.base + m.code_off + it->first, end - it->first, it->second});
  }
}

RsoSet LinkRsos(const Dol& dol, const std::vector<SelExport>& sel, std::vector<RsoFile> files, bool tail_targets) {
  RsoSet set;
  u32 end = dol.BssAddr() + dol.BssSize();
  for (const Dol::Section& s : dol.Sections()) end = std::max(end, s.addr + s.size);
  u32 addr = set.lo = Up(end, 0x10000) + 0x10000;
  std::sort(files.begin(), files.end(), [](const RsoFile& a, const RsoFile& b) { return a.name < b.name; });
  const std::unordered_map<std::string, u32> syms = DolSymbols(dol, sel);
  for (RsoFile& f : files) {
    Rso r;
    const char* why = r.Parse(f.data);
    RsoModule m;
    if (!why) {
      m.name = f.name;
      m.size = u32(f.data.size());
      m.base = addr;
      m.code_off = r.secs[1].first;
      m.code_size = r.secs[1].second;
      m.sec_off = r.sec_off;
      m.nsec = r.nsec;
      m.name_off = r.name_off;
      m.name_size = r.name_size;
      m.bss_size = r.bss_size;
      for (u32 i = 1; i < r.nsec && !m.bss_sec; i++)
        if (!r.secs[i].first && r.secs[i].second) m.bss_sec = i;
      m.bss = Up(addr + m.size, ALIGN);
      m.code.assign(f.data.begin() + m.code_off, f.data.begin() + m.code_off + m.code_size);
      // the code's relocations; data needs none (translated code reads it from memory)
      for (int k = 0; k < 2 && !why; k++)
        for (const Reloc& x : k ? r.external : r.internal) {
          if (x.off - m.code_off >= m.code_size) continue;
          RsoSite s{x.off & ~3u, 0, RsoSite::Type(x.type), RsoSite::IN_MODULE};
          if (k) {
            auto it = syms.find(r.imports[x.sym]);
            if (it != syms.end()) {
              s.base = RsoSite::IN_DOL;
              s.target = it->second + x.addend;
            } else {
              s.target = m.base + m.code_off + r.unres;
            }
          } else if (x.sym == m.bss_sec) {
            s.base = RsoSite::IN_BSS;
            s.target = m.bss + x.addend;
          } else {
            s.target = m.base + r.secs[x.sym].first + x.addend;
          }
          // an address field sits in the low half of its instruction
          if ((x.off & 3) != (s.type == RsoSite::LO || s.type == RsoSite::HA ? 2u : 0u)) {
            why = "a relocation in its code is not on an instruction field";
            break;
          }
          uint8_t* p = m.code.data() + (s.off - m.code_off);
          u32 w = BE32(p);
          if (!Patch(w, s.type, s.target, m.base + s.off)) {
            why = "a call is out of range";
            break;
          }
          Put32(p, w);
          // what moves with the module: not a call within it, nor a DOL address
          if (s.type == RsoSite::REL24 ? s.base == RsoSite::IN_DOL : s.base != RsoSite::IN_DOL) {
            if (s.type != RsoSite::REL24 && !IsAddressField(w, s.type)) {
              why = "an address relocation is on an instruction the translator does not expect";
              break;
            }
            m.sites.push_back(s);
          }
        }
      for (const std::string& n : r.imports) m.unresolved += !syms.count(n);
      std::sort(m.sites.begin(), m.sites.end(), [](const RsoSite& a, const RsoSite& b) { return a.off < b.off; });
      for (size_t i = 1; i < m.sites.size() && !why; i++)
        if (m.sites[i].off == m.sites[i - 1].off) why = "two relocations on one instruction";
    }
    if (why) {
      set.skipped.push_back(f.name + ": " + why);
      continue;
    }
    m.index = u32(set.modules.size());
    FindStarts(m, r, f.data, tail_targets);
    addr = Up(m.bss + (m.bss_sec ? m.bss_size : 0), ALIGN);
    set.modules.push_back(std::move(m));
  }
  set.hi = addr;
  return set;
}

}  // namespace phr::xlat
