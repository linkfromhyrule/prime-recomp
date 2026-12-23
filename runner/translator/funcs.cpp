// SPDX-License-Identifier: GPL-2.0-or-later
// C++ port of tools/ppcscan.py's function finder (see funcs.h), piece by piece: branch_target, is_terminator,
// find_functions, the start filter and sizes of run_game.
#include "funcs.h"

#include <algorithm>
#include <map>

namespace phr::xlat {

using u32 = uint32_t;
using u64 = uint64_t;

static u32 BE32(const uint8_t* p) {
  return (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | u32(p[3]);
}

bool ParseSelExports(const uint8_t* b, size_t size, std::vector<SelExport>& out) {
  out.clear();
  if (size < 0x58) return false;
  u32 exp_off = BE32(b + 0x40), exp_sz = BE32(b + 0x44), exp_names = BE32(b + 0x48);
  if (u64(exp_off) + exp_sz > size) return false;
  for (u32 i = 0; i < exp_sz / 16; i++) {
    const uint8_t* e = b + exp_off + i * 16;
    u64 no = u64(exp_names) + BE32(e);
    if (no >= size) return false;
    size_t end = size_t(no);
    while (end < size && b[end]) end++;                       // cstr: up to the NUL (or the end of the file)
    out.push_back({std::string(reinterpret_cast<const char*>(b + no), end - size_t(no)), BE32(e + 4), BE32(e + 8)});
  }
  return true;
}

static bool IsTerminator(u32 w) {
  u32 op = w >> 26;
  if (w == 0x4E800020) return true;                           // blr
  if (op == 18 && !(w & 1)) return true;                      // b (no link): tail call or jump
  if (op == 19 && ((w >> 1) & 0x3FF) == 528 && ((w >> 21) & 0x14) == 0x14 && !(w & 1)) return true;  // bctr
  if (w == 0x4C000064) return true;                           // rfi
  return false;
}

constexpr u32 STWU_R1 = 0x94210000;                           // stwu r1,-X(r1)

std::vector<FunctionStart> FindFunctions(const Dol& dol, const std::vector<SelExport>& sel, bool tail_targets) {
  std::map<u32, const char*> starts;                          // address -> source; first source wins (setdefault)
  // seeds: SEL code exports (ELF 1 .init -> text0, 2 .text -> text1) and the entry point
  const Dol::Section* text0 = dol.Find(0);
  const Dol::Section* text1 = dol.Find(1);
  for (const SelExport& e : sel) {
    const Dol::Section* s = e.section == 1 ? text0 : e.section == 2 ? text1 : nullptr;
    if (s) starts[s->addr + e.offset] = "sel";
  }
  starts[dol.Entry()] = "entry";

  std::vector<const Dol::Section*> text, data;
  for (const Dol::Section& s : dol.Sections()) (s.text ? text : data).push_back(&s);

  // lis rX,hi ; addi rY,rX,lo -> code pointer. Like ppcscan, the table survives across sections and is only
  // cleared at branches and terminators.
  bool lis_set[32] = {};
  u32 lis_val[32] = {};
  for (const Dol::Section* sec : text) {
    bool have_prev = false;
    u32 prev = 0;
    for (u32 i = 0; i < sec->size / 4; i++) {
      u32 pc = sec->addr + 4 * i, w = dol.Word(pc), op = w >> 26;
      bool branch = op == 18;                                 // ppcscan.branch_target: b / bl only
      if (branch && (w & 1)) {
        u32 li = w & 0x03FFFFFC;
        if (li & 0x02000000) li -= 0x04000000;
        u32 tgt = (w & 2) ? li : pc + li;
        if (dol.InText(tgt)) starts.emplace(tgt, "bl");
      }
      if (op == 15 && ((w >> 16) & 31) == 0) {
        lis_set[(w >> 21) & 31] = true;
        lis_val[(w >> 21) & 31] = (w & 0xFFFF) << 16;
      } else if (op == 14 && lis_set[(w >> 16) & 31]) {
        u32 lo = w & 0xFFFF;
        u32 a = lis_val[(w >> 16) & 31] + u32(int32_t(int16_t(uint16_t(lo))));
        if (dol.InText(a) && a % 4 == 0) starts.emplace(a, "lis/addi");
      }
      if (branch || IsTerminator(w))
        for (bool& s : lis_set) s = false;
      // after a terminator, a stwu r1 prologue starts a new function
      if (have_prev && IsTerminator(prev) && (w & 0xFFFF0000) == STWU_R1) starts.emplace(pc, "prologue");
      prev = w;
      have_prev = true;
    }
  }
  // code pointers stored in data (vtables, callback tables)
  for (const Dol::Section* sec : data)
    for (u32 i = 0; i < sec->size / 4; i++) {
      u32 w = dol.Word(sec->addr + 4 * i);
      if (w % 4 == 0 && dol.InText(w)) starts.emplace(w, "data-ptr");
    }
  // first non-zero word after zero padding
  for (const Dol::Section* sec : text) {
    bool have_prev = false;
    u32 prev = 0;
    for (u32 i = 0; i < sec->size / 4; i++) {
      u32 pc = sec->addr + 4 * i, w = dol.Word(pc);
      if (have_prev && prev == 0 && w != 0) starts.emplace(pc, "after-pad");
      prev = w;
      have_prev = true;
    }
  }

  // no start on a zero word or outside every section; sizes to the next start / the end of the text section
  std::vector<FunctionStart> out;
  for (const auto& [a, src] : starts) {
    u32 w;
    if (dol.WordAt(a, w) && w != 0) out.push_back({a, 0, src});
  }

  if (tail_targets) {
    // the function (index of the last start at or before a) holding an address; -1 before the first start
    auto region = [&](u32 a) -> long {
      auto it = std::upper_bound(out.begin(), out.end(), a, [](u32 x, const FunctionStart& f) { return x < f.addr; });
      return long(it - out.begin()) - 1;
    };
    std::map<u32, const char*> tails;
    for (const Dol::Section* sec : text)
      for (u32 i = 0; i < sec->size / 4; i++) {
        u32 pc = sec->addr + 4 * i, w = dol.Word(pc);
        if ((w >> 26) != 18 || (w & 1)) continue;             // b / ba only
        u32 li = w & 0x03FFFFFC;
        if (li & 0x02000000) li -= 0x04000000;
        u32 t = (w & 2) ? li : pc + li;
        u32 tw, pw;
        if (!dol.InText(t) || starts.count(t) || !dol.WordAt(t, tw) || tw == 0) continue;
        if (region(t) == region(pc)) continue;
        if (!dol.InText(t - 4) || !dol.WordAt(t - 4, pw) || !IsTerminator(pw)) continue;
        tails.emplace(t, "b-tail");
      }
    for (const auto& [a, src] : tails) out.push_back({a, 0, src});
    std::sort(out.begin(), out.end(), [](const FunctionStart& x, const FunctionStart& y) { return x.addr < y.addr; });
  }
  for (size_t i = 0; i < out.size(); i++) {
    u64 end = out[i].addr;                                    // ppcscan's sec_end: None outside text (not reached)
    for (const Dol::Section* s : text)
      if (s->addr <= out[i].addr && u64(out[i].addr) < u64(s->addr) + s->size) end = u64(s->addr) + s->size;
    u64 nxt = i + 1 < out.size() ? out[i + 1].addr : end;
    out[i].size = u32(std::min(nxt, end) - out[i].addr);
  }
  return out;
}

}  // namespace phr::xlat
