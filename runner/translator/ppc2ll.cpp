// SPDX-License-Identifier: GPL-2.0-or-later
// C++ port of tools/recomp/ppc2ll.py (see ppc2ll.h). The structure follows the Python file piece by piece
// (form, writes, effect, Emitter, ranges, main's module assembly) so a change to one maps onto the other.
#include "ppc2ll.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include "rso.h"

namespace phr::xlat {

using u32 = uint32_t;
using u64 = uint64_t;

// ---------------------------------------------------------------- DOL (ppcscan.Dol, dolinfo.parse_dol)
static u32 BE32(const uint8_t* p) {
  return (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | u32(p[3]);
}

Dol::Dol(const uint8_t* data, size_t size) : data_(data, data + size) {
  if (size < 0x100) return;
  for (int i = 0; i < 18; i++) {
    u32 off = BE32(data + 4 * i), addr = BE32(data + 0x48 + 4 * i), sz = BE32(data + 0x90 + 4 * i);
    if (!sz) continue;
    // a truncated or corrupt image is refused, not read as zeros (ppc2ll.py fails on it too)
    if (u64(off) + sz > size || u64(addr) + sz > 0x100000000ull) return;
    secs_.push_back({off, addr, sz, i < 7, i});
  }
  bss_addr_ = BE32(data + 0xD8);
  bss_size_ = BE32(data + 0xDC);
  Order();
  entry_ = BE32(data + 0xE0);
  valid_ = true;
}

const Dol::Section* Dol::Find(int index) const {
  for (const Section& s : secs_)
    if (s.index == index) return &s;
  return nullptr;
}

void Dol::Order() {
  order_.resize(secs_.size());
  for (size_t i = 0; i < order_.size(); i++) order_[i] = i;
  std::stable_sort(order_.begin(), order_.end(), [&](size_t x, size_t y) { return secs_[x].addr < secs_[y].addr; });
}

void Dol::AddText(u32 addr, const std::vector<uint8_t>& bytes) {
  secs_.push_back({u32(data_.size()), addr, u32(bytes.size()), true, -1});
  data_.insert(data_.end(), bytes.begin(), bytes.end());
  Order();
}

bool Dol::SetWord(u32 a, u32 w) {
  const Section* s = At(a);
  const u64 o = s ? u64(s->off) + (a - s->addr) : 0;
  if (!s || o + 4 > data_.size()) return false;
  for (int i = 0; i < 4; i++) data_[size_t(o) + i] = uint8_t(w >> (24 - 8 * i));
  return true;
}

// The section holding a (sections do not overlap)
const Dol::Section* Dol::At(u32 a) const {
  auto it = std::upper_bound(order_.begin(), order_.end(), a, [&](u32 x, size_t i) { return x < secs_[i].addr; });
  if (it == order_.begin()) return nullptr;
  const Section& s = secs_[*--it];
  return a - s.addr < s.size ? &s : nullptr;
}

bool Dol::WordAt(u32 a, u32& w) const {
  const Section* s = At(a);
  if (!s) return false;
  u64 o = u64(s->off) + (a - s->addr);
  w = o + 4 <= data_.size() ? BE32(data_.data() + o) : 0;
  return true;
}

bool Dol::InText(u32 a) const {
  const Section* s = At(a);
  return s && s->text;
}

u32 Dol::Word(u32 a) const {
  u32 w;
  return WordAt(a, w) ? w : 0;
}

// Python's str.split() whitespace, ASCII part (\t \n \v \f \r, \x1c-\x1f, space)
static bool IsPySpace(char c) { return c == ' ' || (c >= '\t' && c <= '\r') || (c >= '\x1c' && c <= '\x1f'); }

static int HexDigit(char c) {
  return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

// Python's int(s, 16) for one token: optional sign, optional 0x prefix, digits with single underscores between
// them (also right after the prefix), any length. Returns false for a token Python rejects, a negative value or one
// past 64 bits (neither can be a code address, so both are left out, as the in_text filter would).
static bool ParsePyHex(const std::string& t, u64& v) {
  size_t k = 0;
  if (k < t.size() && (t[k] == '+' || t[k] == '-')) k++;
  bool neg = k && t[0] == '-';
  if (k + 1 < t.size() && t[k] == '0' && (t[k + 1] == 'x' || t[k + 1] == 'X')) {
    k += 2;
    if (k < t.size() && t[k] == '_') k++;
  }
  if (k >= t.size()) return false;
  v = 0;
  bool big = false, prev_us = true;                           // no leading underscore (after the prefix's one)
  for (; k < t.size(); k++) {
    if (t[k] == '_') {
      if (prev_us) return false;
      prev_us = true;
      continue;
    }
    int h = HexDigit(t[k]);
    if (h < 0) return false;
    if (v >> 60) big = true;
    v = v << 4 | u64(h);
    prev_us = false;
  }
  if (prev_us) return false;                                  // trailing underscore
  return !big && !(neg && v);
}

std::vector<u64> ParseAddrList(const std::string& text) {
  std::vector<u64> out;
  size_t i = 0, n = text.size();
  while (i < n) {
    size_t e = i;
    while (e < n && text[e] != '\n' && text[e] != '\r') e++;
    if (text[i] != '#') {
      size_t a = i;
      while (a < e && IsPySpace(text[a])) a++;
      size_t b = a;
      while (b < e && !IsPySpace(text[b])) b++;
      u64 v;
      if (a < b && ParsePyHex(text.substr(a, b - a), v)) out.push_back(v);
    }
    i = e < n ? e + 1 : e;
  }
  return out;
}

// ---------------------------------------------------------------- control flow (ppc2c.py)
static int32_t Sx16(u32 v) { return int32_t(int16_t(uint16_t(v))); }

static u32 BcTarget(u32 w, u32 a) {
  u32 bd = u32(Sx16(w & 0xFFFC));
  return (w & 2) ? bd : a + bd;
}

static u32 BTarget(u32 w, u32 a) {
  u32 li = w & 0x03FFFFFC;
  if (li & 0x02000000) li -= 0x04000000;
  return (w & 2) ? li : a + li;
}

// branch targets that stay in the function if possible (at most one), falls through?
struct Flow {
  bool has_target;
  u32 target;
  bool falls;
};

static Flow FlowOf(u32 w, u32 a) {
  u32 op = w >> 26;
  if (op == 18) {
    if (w & 1) return {false, 0, true};                       // bl
    return {true, BTarget(w, a), false};                      // b
  }
  if (op == 16) {
    u32 t = BcTarget(w, a);
    if (w & 1) return {false, 0, true};                       // bcl (call, or the bcl 20,31,$+4 idiom)
    u32 bo = (w >> 21) & 31;
    return {true, t, (bo & 0x14) != 0x14};
  }
  if (op == 19) {
    u32 x = (w >> 1) & 0x3FF, bo = (w >> 21) & 31;
    if (x == 16) return {false, 0, (w & 1) || (bo & 0x14) != 0x14};  // bclr
    if (x == 528) return {false, 0, (w & 1) || (bo & 0x10) != 0x10}; // bcctr
    if (x == 50) return {false, 0, false};                           // rfi
  }
  return {false, 0, true};
}

static bool IsCall(u32 w) {
  if (!(w & 1)) return false;
  u32 op = w >> 26;
  return op == 16 || op == 18 || (op == 19 && (((w >> 1) & 0x3FF) == 16 || ((w >> 1) & 0x3FF) == 528));
}

using StartSet = std::unordered_set<u32>;

// ppc2c.discover: the function body by flow from entry, stopping at other functions' starts
static std::map<u32, u32> Discover(const Dol& dol, u32 entry, const StartSet& starts, size_t limit = 400000) {
  std::map<u32, u32> body;
  std::vector<u64> work{entry};
  while (!work.empty()) {
    u64 a = work.back();
    work.pop_back();
    while (a <= 0xFFFFFFFFu && !body.count(u32(a)) && (a == entry || !starts.count(u32(a))) && dol.InText(u32(a)) &&
           body.size() < limit) {
      u32 w = dol.Word(u32(a));
      body[u32(a)] = w;
      Flow f = FlowOf(w, u32(a));
      if (f.has_target) {
        u32 t = f.target;
        if (!body.count(t) && (t == entry || !starts.count(t)) && dol.InText(t)) work.push_back(t);
      }
      if (!f.falls) break;
      a += 4;
    }
  }
  return body;
}

// ---------------------------------------------------------------- helpers (runner/ir_ops.cpp)
enum Helper {
  H_set_lr, H_pc_is, H_back, H_charge, H_blr, H_tick, H_service, H_fp_ok, H_run, H_exec, H_enter, H_enter_slow,
  H_resume_at, H_retpoint, H_tail, H_tail_ctr, H_call_run, H_call_lr, H_call_ctr, H_tail_end, H_fn_jump_ctr, H_fn_ctr,
  H_fn_lr, H_bc, H_bcctr_cond, H_sync_out, H_sync_in,
  // RSO modules: where one is (Rt::mod), instructions whose immediate is part of a symbol's run-time address
  H_mod, H_addi_at, H_addis_at, H_ld_at, H_st_at, H_fpls_d_at,
  // instruction forms, "void (ptr, ptr, i32)" (int(FORM_FIRST) + Form); IsMulForm: one more i32
  FORM_FIRST
};

// instruction form: which helper runs a non-branch instruction natively (ppc2ll.form)
enum Form {
  F_addi, F_addis, F_mulli, F_subfic, F_cmpli, F_cmpi, F_addic, F_rlwimi, F_rlwinm, F_rlwnm, F_logi, F_ld, F_st,
  F_lmw, F_stmw, F_fpls_d, F_fpls_x, F_psq_d, F_psq_x, F_ldx, F_stx, F_dcbz, F_ps, F_fa59, F_fa63, F_fcmp, F_frsp,
  F_fctiw, F_fmove, F_arith, F_muldiv, F_cmp, F_logic, F_spr, F_mcrf, F_crop,
  NFORMS,
  F_NOP,       // no code
  F_INTERP,    // the interpreter runs it (phr_exec)
};

static const char* const kFormName[NFORMS] = {
    "addi", "addis", "mulli", "subfic", "cmpli", "cmpi", "addic", "rlwimi", "rlwinm", "rlwnm", "logi", "ld",
    "st", "lmw", "stmw", "fpls_d", "fpls_x", "psq_d", "psq_x", "ldx", "stx", "dcbz", "ps", "fa59", "fa63",
    "fcmp", "frsp", "fctiw", "fmove", "arith", "muldiv", "cmp", "logic", "spr", "mcrf", "crop"};

constexpr int NHELPERS = int(FORM_FIRST) + NFORMS;

// these take what is known of the second factor (Emitter::Singles)
static bool IsMulForm(int f) { return f == F_ps || f == F_fa59; }

struct Sig {
  std::string name, ret, params;     // params: "(ptr, i32)" as written in the declaration
  std::vector<std::string> types;
};

static std::vector<Sig> MakeSigs() {
  static const char* const base[FORM_FIRST][2] = {
      {"phr_set_lr", "void (ptr, i32)"}, {"phr_pc_is", "i1 (ptr, i32)"}, {"phr_back", "i1 (ptr, i32)"},
      {"phr_charge", "void (ptr, i32)"}, {"phr_blr", "void (ptr, ptr)"}, {"phr_tick", "i1 (ptr)"},
      {"phr_service", "void (ptr, i32)"}, {"phr_fp_ok", "i1 (ptr)"}, {"phr_run", "void (ptr, ptr)"},
      {"phr_exec", "void (ptr, i32, i32)"}, {"phr_enter", "i1 (ptr, ptr, i32)"},
      {"phr_enter_slow", "i32 (ptr, ptr, i32)"}, {"phr_resume_at", "i32 (ptr)"}, {"phr_retpoint", "i1 (ptr, ptr, i32)"},
      {"phr_tail", "void (ptr, ptr, i32)"}, {"phr_tail_ctr", "void (ptr, ptr)"},
      {"phr_call_run", "void (ptr, i32, i32)"}, {"phr_call_lr", "void (ptr, i32)"},
      {"phr_call_ctr", "void (ptr, i32)"}, {"phr_tail_end", "void (ptr, ptr)"},
      {"phr_fn_jump_ctr", "ptr (ptr)"}, {"phr_fn_ctr", "ptr (ptr, i32)"}, {"phr_fn_lr", "ptr (ptr, i32)"},
      {"phr_bc", "i1 (ptr, i32)"}, {"phr_bcctr_cond", "i1 (ptr, i32)"},
      {"phr_sync_out", "void (ptr, ptr, i64, i32)"}, {"phr_sync_in", "void (ptr, ptr, i32)"},
      {"phr_mod", "i32 (ptr, i32)"}, {"phr_addi_at", "void (ptr, ptr, i32, i32)"},
      {"phr_addis_at", "void (ptr, ptr, i32, i32)"}, {"phr_ld_at", "void (ptr, ptr, i32, i32)"},
      {"phr_st_at", "void (ptr, ptr, i32, i32)"}, {"phr_fpls_d_at", "void (ptr, ptr, i32, i32)"}};
  std::vector<Sig> sigs(NHELPERS);
  auto set = [&](int i, std::string name, const std::string& sig) {
    Sig& s = sigs[i];
    s.name = std::move(name);
    size_t sp = sig.find(' ');
    s.ret = sig.substr(0, sp);
    s.params = sig.substr(sp + 1);
    std::string inner = s.params.substr(1, s.params.size() - 2);
    size_t p = 0;
    while (true) {
      size_t c = inner.find(',', p);
      std::string t = inner.substr(p, c == std::string::npos ? std::string::npos : c - p);
      size_t b = t.find_first_not_of(' '), e = t.find_last_not_of(' ');
      s.types.push_back(b == std::string::npos ? "" : t.substr(b, e - b + 1));
      if (c == std::string::npos) break;
      p = c + 1;
    }
  };
  for (int i = 0; i < FORM_FIRST; i++) set(i, base[i][0], base[i][1]);
  for (int f = 0; f < NFORMS; f++) 
    set(int(FORM_FIRST) + f, std::string("phr_") + kFormName[f], IsMulForm(f) ? "void (ptr, ptr, i32, i32)" : "void (ptr, ptr, i32)");
  return sigs;
}

static const std::vector<Sig>& Sigs() {
  static const std::vector<Sig> s = MakeSigs();
  return s;
}

static bool In(u32 v, std::initializer_list<u32> l) { return std::find(l.begin(), l.end(), v) != l.end(); }

static Form FormOf(u32 w) {
  u32 op = w >> 26, x10 = (w >> 1) & 0x3FF, x5 = x10 & 31;
  switch (op) {
    case 14: return F_addi;
    case 15: return F_addis;
    case 7: return F_mulli;
    case 8: return F_subfic;
    case 10: return F_cmpli;
    case 11: return F_cmpi;
    case 12: case 13: return F_addic;
    case 20: return F_rlwimi;
    case 21: return F_rlwinm;
    case 23: return F_rlwnm;
    case 46: return F_lmw;
    case 47: return F_stmw;
    default: break;
  }
  if (op >= 24 && op <= 29) return F_logi;
  if (In(op, {32, 33, 34, 35, 40, 41, 42, 43})) return F_ld;
  if (In(op, {36, 37, 38, 39, 44, 45})) return F_st;
  if (op >= 48 && op <= 55) return F_fpls_d;
  if (In(op, {56, 57, 60, 61})) return F_psq_d;
  if (op == 4) {
    u32 x6 = x10 & 63;
    if (In(x6, {6, 7, 38, 39})) return F_psq_x;
    if (In(x5, {10, 11, 12, 13, 14, 15, 18, 20, 21, 23, 24, 25, 26, 28, 29, 30, 31}) ||
        In(x10, {0, 32, 64, 96, 40, 72, 136, 264, 528, 560, 592, 624}))
      return F_ps;
    return F_INTERP;
  }
  if (op == 59) return In(x5, {18, 20, 21, 24, 25, 28, 29, 30, 31}) ? F_fa59 : F_INTERP;
  if (op == 63) {
    if (x5 >= 16 && In(x5, {18, 20, 21, 23, 25, 26, 28, 29, 30, 31})) return F_fa63;
    switch (x10) {
      case 0: case 32: return F_fcmp;
      case 12: return F_frsp;
      case 14: case 15: return F_fctiw;
      case 40: case 72: case 136: case 264: return F_fmove;
      default: return F_INTERP;
    }
  }
  if (op == 19) {
    if (x10 == 0) return F_mcrf;
    if (x10 == 150) return F_NOP;
    if (In(x10, {33, 129, 193, 225, 257, 289, 417, 449})) return F_crop;
    return F_INTERP;
  }
  if (op == 31) {
    if (In(x10, {266, 10, 138, 234, 202, 40, 8, 136, 232, 200})) return F_arith;
    if (In(x10, {104, 235, 75, 11, 491, 459})) return F_muldiv;
    if (In(x10, {0, 32})) return F_cmp;
    if (In(x10, {28, 60, 444, 412, 124, 476, 316, 284, 954, 922, 26, 24, 536, 792, 824})) return F_logic;
    if (In(x10, {23, 55, 87, 119, 279, 311, 343, 375})) return F_ldx;
    if (In(x10, {151, 183, 215, 247, 407, 439})) return F_stx;
    if (In(x10, {535, 567, 599, 631, 663, 695, 727, 759, 983})) return F_fpls_x;  // ... stfiwx
    u32 spr = ((w >> 16) & 0x1F) | ((w >> 6) & 0x3E0);
    if (In(x10, {339, 467}) && (In(spr, {1, 8, 9}) || (spr >= 912 && spr <= 919))) return F_spr;  // XER LR CTR GQR0-7
    if (In(x10, {371, 83, 146, 19, 144})) return F_spr;
    if (x10 == 1014) return F_dcbz;
    if (In(x10, {54, 86, 246, 278, 470, 598, 854})) return F_NOP;  // (icbi: to the interpreter, the host watches it)
  }
  return F_INTERP;
}

static bool IsFpForm(Form f) {
  return In(f, {F_fpls_d, F_fpls_x, F_psq_d, F_psq_x, F_ps, F_fa59, F_fa63, F_fcmp, F_frsp, F_fctiw, F_fmove});
}

// a set of registers (ir_ops.cpp phr_sync_out): GPR n = bit n, CR field n = bit 32 + n; FPRs apart
struct Set {
  u64 r = 0;
  u32 f = 0;
  constexpr Set(u64 regs = 0, u32 fprs = 0) : r(regs), f(fprs) {}
  Set operator|(const Set& o) const { return {r | o.r, f | o.f}; }
  Set& operator|=(const Set& o) { return *this = *this | o; }
  bool operator==(const Set& o) const { return r == o.r && f == o.f; }
};
constexpr u64 LR = 1ull << 40, CTR = 1ull << 41, CA = 1ull << 42, SO = 1ull << 43;
static constexpr u64 CR(u32 n) { return 1ull << (32 + n); }

// the registers a natively translated instruction (form f) may change
static Set Writes(u32 w, Form f) {
  u32 op = w >> 26, rd = (w >> 21) & 31, ra = (w >> 16) & 31, x = (w >> 1) & 0x3FF;
  u64 rc = (w & 1) ? CR(0) : 0, rc1 = (w & 1) ? CR(1) : 0, D = 1ull << rd, A = 1ull << ra;
  u32 FR = 1u << rd;
  switch (f) {
    case F_addi: case F_addis: case F_mulli: return D;
    case F_subfic: return D | CA;
    case F_cmpli: case F_cmpi: case F_cmp: case F_mcrf: case F_crop: case F_fcmp:  // (crop: CR bit rd)
      return CR(rd >> 2);
    case F_ps: return In(x, {0, 32, 64, 96}) ? Set(CR(rd >> 2)) : Set(rc1, FR);
    case F_addic: return D | CA | (op == 13 ? CR(0) : 0);
    case F_rlwimi: case F_rlwinm: case F_rlwnm: return A | rc;
    case F_logi: return A | (op >= 28 ? CR(0) : 0);
    case F_ld: return D | ((op & 1) ? A : 0);
    case F_ldx: return D | (In(x, {55, 119, 311, 375}) ? A : 0);
    case F_st: return (op & 1) ? A : 0;
    case F_fpls_d: return {(op & 1) ? A : 0, op <= 51 ? FR : 0};
    case F_psq_d: return {(op & 1) ? A : 0, op <= 57 ? FR : 0};
    case F_stx: return In(x, {183, 247, 439}) ? A : 0;
    case F_fpls_x: return {In(x, {567, 631, 695, 759}) ? A : 0, x <= 631 ? FR : 0};
    case F_psq_x: return {(x & 63) >= 38 ? A : 0, In(x & 63, {6, 38}) ? FR : 0};
    case F_lmw: return ((1ull << 32) - 1) & ~((1ull << rd) - 1);
    case F_fa59: case F_fa63: case F_frsp: case F_fctiw: case F_fmove: return {rc1, FR};
    case F_arith: return D | CA | rc;
    case F_muldiv: return D | rc;
    case F_logic: return A | rc | (In(x, {792, 824}) ? CA : 0);
    case F_spr: {
      u32 spr = ((w >> 16) & 0x1F) | ((w >> 6) & 0x3E0);
      if (x == 467) return spr == 1 ? (CA | SO) : spr == 8 ? LR : spr == 9 ? CTR : 0;
      if (x == 146) return 0;
      if (x == 144) {
        u64 m = 0;
        for (u32 n = 0; n < 8; n++)
          if ((w >> 12) & (0x80u >> n)) m |= CR(n);
        return m;
      }
      return D;
    }
    default: return 0;                                        // stmw dcbz nop
  }
}

// FPRs an FP instruction may read or write (unused fields count too)
static u32 Fprs(u32 w, Form f) {
  if (!IsFpForm(f)) return 0;
  u32 m = 1u << ((w >> 21) & 31);
  if (!In(f, {F_fpls_d, F_fpls_x, F_psq_d, F_psq_x}))
    m |= 1u << ((w >> 16) & 31) | 1u << ((w >> 11) & 31) | 1u << ((w >> 6) & 31);
  return m;
}

// FPR halves known to hold values with single precision (bit n: ps0 of FPR n, 32 + n: ps1) after the natively
// translated instruction, given those before it (ppc2ll.single)
static u64 Single(u32 w, Form f, u64 k) {
  if (!IsFpForm(f)) return k;
  const u32 d = (w >> 21) & 31, a = (w >> 16) & 31, b = (w >> 11) & 31, c = (w >> 6) & 31, x = (w >> 1) & 0x3FF;
  auto has = [&](u32 r, u32 half) { return (k >> (r + 32 * half)) & 1; };
  u64 p0 = 1, p1 = 1;
  switch (f) {
    case F_fpls_d: case F_fpls_x: {
      u32 op = f == F_fpls_d ? w >> 26 : x == 535 ? 48 : x == 567 ? 49 : x == 599 ? 50 : x == 631 ? 51 : 52;
      if (op >= 52) return k;
      if (op >= 50) p0 = 0, p1 = has(d, 1);
      break;
    }
    case F_psq_d:
      if (w >> 26 >= 60) return k;
      break;
    case F_psq_x:
      if (!In(x & 63, {6, 38})) return k;
      break;
    case F_fcmp: return k;
    case F_ps:
      if (In(x, {0, 32, 64, 96})) return k;
      if (In(x, {40, 72, 136, 264})) p0 = has(b, 0), p1 = has(b, 1);
      else if (In(x, {528, 560, 592, 624})) p0 = has(a, ((x - 528) >> 6) & 1), p1 = has(b, ((x - 528) >> 5) & 1);
      else if ((x & 31) == 23) p0 = has(b, 0) & has(c, 0), p1 = has(b, 1) & has(c, 1);
      break;
    case F_fa59: case F_frsp: break;
    case F_fmove: p0 = has(b, 0), p1 = has(d, 1); break;
    case F_fa63: p0 = (x & 31) == 23 ? has(b, 0) & has(c, 0) : 0, p1 = has(d, 1); break;
    default: p0 = 0, p1 = has(d, 1); break;                   // fctiw
  }
  return (k & ~(1ull << d | 1ull << (32 + d))) | p0 << d | p1 << (32 + d);
}

static bool HasCond(u32 w) {
  u32 bo = (w >> 21) & 31;
  if ((w >> 26) == 19 && ((w >> 1) & 0x3FF) == 528) bo |= 4;  // bcctr: no CTR decrement
  return (bo & 0x14) != 0x14;
}

// dirty set after the instruction (falling through) given dirty set d before it (ppc2ll.effect)
static Set Effect(u32 w, u32 a, Set d) {
  u32 op = w >> 26, nxt = a + 4, bo = (w >> 21) & 31;
  u64 dec = (bo & 4) ? 0 : CTR;
  if (op == 18) return (w & 1) ? Set() : d;
  if (op == 16) {
    if (w & 1) {
      if (BcTarget(w, a) == nxt && !HasCond(w)) return d | LR;
      return HasCond(w) ? (d | dec) : Set();
    }
    return d | dec;
  }
  if (op == 19) {
    u32 x = (w >> 1) & 0x3FF;
    if (x == 16) return (w & 1) && !HasCond(w) ? Set() : d | dec;
    if (x == 528) return (w & 1) && !HasCond(w) ? Set() : d;
    if (x == 50) return 0;
  }
  if (op == 17) return 0;
  Form f = FormOf(w);
  if (f == F_INTERP) return 0;
  if (f == F_NOP) return d;
  return d | Writes(w, f);
}

// ---------------------------------------------------------------- text helpers
static std::string X8(u32 v) {
  char b[16];
  std::snprintf(b, sizeof b, "%08X", v);
  return b;
}

// i32 literal (signed, so the IR parser accepts every value)
static std::string I(u32 v) { return std::to_string(int32_t(v)); }

static std::string Fn(u32 a) { return "F_" + X8(a); }

// ---------------------------------------------------------------- emitter
using AddrSet = std::unordered_set<u32>;

class Emitter {
 public:
  Emitter(const Dol& dol, u32 entry, const std::map<u32, u32>& body, const AddrSet& translated,
          const RsoModule* mod = nullptr, std::string patched_name = {})
      : dol_(dol), entry_(entry), translated_(translated), mod_(mod), patched_name_(std::move(patched_name)) {
    addrs_.reserve(body.size());
    words_.reserve(body.size());
    for (const auto& [a, w] : body) {
      addrs_.push_back(a);
      words_.push_back(w);
    }
  }

  std::string Function();

  std::set<u32> callees;
  bool used[NHELPERS] = {};
  uint64_t fallbacks = 0;
  std::vector<u32> resumes;                                   // return addresses Run can resume at (Rt::Resume)

 private:
  bool InBody(u32 a) const { return std::binary_search(addrs_.begin(), addrs_.end(), a); }
  size_t Index(u32 a) const { return size_t(std::lower_bound(addrs_.begin(), addrs_.end(), a) - addrs_.begin()); }

  // A guest code address as an IR value: a constant in the DOL, link address + delta in an RSO module
  std::string A(u32 a) {
    if (!mod_ || a - mod_->base >= mod_->size) return I(a);
    std::string v = Tmp();
    Ins(v + " = add i32 %md, " + I(a));
    return v;
  }
  // The relocation at a that moves with the module or its .bss (an address field), if any
  const RsoSite* Site(u32 a) const {
    const RsoSite* s = mod_ ? mod_->SiteAt(a - mod_->base) : nullptr;
    return s && s->type != RsoSite::REL24 ? s : nullptr;
  }
  std::string SiteValue(const RsoSite& s) {
    std::string v = Tmp();
    Ins(v + " = add i32 " + (s.base == RsoSite::IN_BSS ? "%mb" : "%md") + ", " + I(s.target));
    return v;
  }
  void Native(u32 a, u32 w, Form f);
  std::string Tmp() { return "%v" + std::to_string(++n_); }
  void Ins(const std::string& s) {
    out_ += "  ";
    out_ += s;
    out_ += '\n';
  }
  void Label(const std::string& name) {
    out_ += name;
    out_ += ":\n";
  }
  std::string Call(int h, std::initializer_list<std::string> args);
  void SyncOut(const Set& s) {                                // (nothing dirty: the cycle count still goes back)
    Call(H_sync_out, {"%rt", "%r", std::to_string(s.r), I(s.f)});
  }
  void SyncOut() { SyncOut(cur_); }
  void Reload() {
    Call(H_sync_in, {"%rt", "%r", I(fprs_)});
    cur_ = {};
    fp_ = false;
  }
  void Jump(u32 t, u32 frm);
  void Tail(u32 t);
  void Resumed(u32 a, u32 ret, int test = H_pc_is);
  void DoCall(u32 a, u32 t, u32 ret);
  void CondOpen(u32 a, const std::string& cond);
  bool Emit(u32 a, u32 w);
  std::vector<std::vector<size_t>> Successors() const;
  std::vector<Set> Dataflow(const std::vector<std::vector<size_t>>& succ) const;
  std::vector<u64> Singles(const std::vector<std::vector<size_t>>& succ) const;
  std::vector<u32> ResumePoints() const;
  std::unordered_map<u32, u32> BlockLengths() const;

  const Dol& dol_;
  u32 entry_;
  const AddrSet& translated_;
  const RsoModule* mod_;                                      // the RSO module the function is in (null: the DOL)
  std::string patched_name_;                                  // not empty: a patched copy, with this name (PatchTranslator)
  std::vector<u32> addrs_, words_;                            // the body, sorted by address
  std::string out_;
  uint64_t n_ = 0;
  Set cur_;
  u64 known_ = 0;                                             // Singles() before the instruction
  bool fp_ = false;                                           // MSR.FP was tested in this block
  u32 fprs_ = 0;                                              // the FPRs the body uses
};

std::string Emitter::Call(int h, std::initializer_list<std::string> args) {
  used[h] = true;
  const Sig& s = Sigs()[h];
  std::string argl;
  size_t i = 0;
  for (const std::string& v : args) {
    if (i >= s.types.size()) break;
    if (i) argl += ", ";
    argl += s.types[i++] + " " + v;
  }
  if (s.ret == "void") {
    Ins("call void @" + s.name + "(" + argl + ")");
    return {};
  }
  std::string v = Tmp();
  Ins(v + " = call " + s.ret + " @" + s.name + "(" + argl + ")");
  return v;
}

// ---- terminators (each ends the current block)
void Emitter::Jump(u32 t, u32 frm) {
  if (InBody(t)) {
    if (t <= frm) {                                           // backward: count it (see ppc2c.Emitter.jump)
      // a service point: when the cycles are used up (hosted) or on abort, sync out and let the host run
      // (pc = t); go on natively only if execution is back at t
      std::string k = Call(H_tick, {"%r"});                   // the loop's blocks charged themselves
      std::string s = "S_" + X8(frm) + "_" + X8(t);
      Ins("br i1 " + k + ", label %L_" + X8(t) + ", label %" + s + ", !prof !PHR_L");
      Label(s);
      SyncOut();
      Call(H_service, {"%rt", A(t)});
      std::string p = Call(H_back, {"%rt", A(t)});
      Ins("br i1 " + p + ", label %" + s + "_C, label %" + s + "_R, !prof !PHR_L");
      Label(s + "_R");
      Call(H_run, {"%rt", "%r"});
      Ins("ret void");
      Label(s + "_C");
      Reload();
      Ins("br label %L_" + X8(t));
    } else {
      Ins("br label %L_" + X8(t));
    }
  } else {
    Tail(t);
  }
}

void Emitter::Tail(u32 t) {
  SyncOut();
  if (translated_.count(t)) {
    // a translated function: called directly with LR as it is (see ppc2ll.py Emitter.tail: phr_tail_end then
    // finishes through Run when execution is not back at ret_lr / ret_sp)
    callees.insert(t);
    Ins("call void @" + Fn(t) + "(ptr %rt)");
    Call(H_tail_end, {"%rt", "%r"});
  } else {
    Call(H_tail, {"%rt", "%r", A(t)});
  }
  Ins("ret void");
}

// after a call (state synced out): continue here if execution came back to ret (reloading the register file),
// else finish through Run. Leaves the continuation block open.
void Emitter::Resumed(u32 a, u32 ret, int test) {
  std::string p = Call(test, {"%rt", A(ret)});
  Ins("br i1 " + p + ", label %C_" + X8(a) + ", label %R_" + X8(a) + ", !prof !PHR_L");
  Label("R_" + X8(a));
  Call(H_run, {"%rt", "%r"});
  Ins("ret void");
  Label("C_" + X8(a));
  Reload();
}

void Emitter::DoCall(u32 a, u32 t, u32 ret) {
  if (translated_.count(t)) {
    Call(H_set_lr, {"%r", A(ret)});
    SyncOut(cur_ | LR);
    callees.insert(t);
    Ins("call void @" + Fn(t) + "(ptr %rt)");
  } else {
    SyncOut();
    Call(H_call_run, {"%rt", A(t), A(ret)});
  }
  Resumed(a, ret);
}

// br on cond to T_a (left open for the caller) / N_a
void Emitter::CondOpen(u32 a, const std::string& cond) {
  Ins("br i1 " + cond + ", label %T_" + X8(a) + ", label %N_" + X8(a));
  Label("T_" + X8(a));
}

// a natively translated instruction; one that holds part of an address that moves gets the address as it is now
void Emitter::Native(u32 a, u32 w, Form f) {
  if (const RsoSite* s = Site(a)) {
    int h = f == F_addi ? H_addi_at : f == F_addis ? H_addis_at : f == F_ld ? H_ld_at : f == F_st ? H_st_at : H_fpls_d_at;
    Call(h, {"%rt", "%r", I(w), SiteValue(*s)});
  } else if (IsMulForm(f)) {
    const u32 c = (w >> 6) & 31;
    Call(int(FORM_FIRST) + f, {"%rt", "%r", I(w), std::to_string(((known_ >> c) & 1) | ((known_ >> (32 + c)) & 1) << 1)});
  } else {
    Call(int(FORM_FIRST) + f, {"%rt", "%r", I(w)});
  }
}

// IR for the instruction at a, starting with dirty set cur_; returns true when the current block is left open
// (falls through)
bool Emitter::Emit(u32 a, u32 w) {
  u32 op = w >> 26, nxt = a + 4, bo = (w >> 21) & 31;
  u64 dec = (bo & 4) ? 0 : CTR;
  if (op == 18) {
    u32 t = BTarget(w, a);
    if (w & 1) {
      DoCall(a, t, nxt);
      return true;
    }
    Jump(t, a);
    return false;
  }
  if (op == 16) {
    u32 t = BcTarget(w, a);
    if (w & 1) {
      if (t == nxt && !HasCond(w)) {                          // bcl 20,31,$+4: just sets LR
        Call(H_set_lr, {"%r", A(nxt)});
        return true;
      }
      if (HasCond(w)) {
        CondOpen(a, Call(H_bc, {"%r", I(w)}));
        Set after = cur_ = cur_ | dec;
        DoCall(a, t, nxt);                                    // LR only when taken (Dolphin)
        Ins("br label %N_" + X8(a));
        Label("N_" + X8(a));
        cur_ = after;
      } else {
        DoCall(a, t, nxt);
      }
      return true;
    }
    if (!HasCond(w)) {
      Jump(t, a);
      return false;
    }
    CondOpen(a, Call(H_bc, {"%r", I(w)}));
    cur_ |= dec;
    Jump(t, a);
    Label("N_" + X8(a));
    return true;
  }
  if (op == 19) {
    u32 x = (w >> 1) & 0x3FF;
    if (x == 16 || x == 528) {                                // bclr / bcctr
      bool ctr = x == 528, cond = HasCond(w);
      if (cond) {
        CondOpen(a, Call(ctr ? H_bcctr_cond : H_bc, {"%r", I(w)}));
        if (!ctr) cur_ |= dec;
      }
      Set after = cur_;
      SyncOut();
      if (w & 1) {                                            // blrl / bcctrl: indirect call
        // a translated function at the target is called directly (the helper sets LR and pc), anything else
        // goes through Run
        std::string f = Call(ctr ? H_fn_ctr : H_fn_lr, {"%rt", A(nxt)});
        std::string z = Tmp();
        Ins(z + " = icmp eq ptr " + f + ", null");
        Ins("br i1 " + z + ", label %I_" + X8(a) + ", label %D_" + X8(a) + ", !prof !PHR_U");
        Label("D_" + X8(a));
        Ins("call void " + f + "(ptr %rt)");
        Ins("br label %J_" + X8(a));
        Label("I_" + X8(a));
        Call(ctr ? H_call_ctr : H_call_lr, {"%rt", A(nxt)});
        Ins("br label %J_" + X8(a));
        Label("J_" + X8(a));
        Resumed(a, nxt);
        if (cond) {
          Ins("br label %N_" + X8(a));
          Label("N_" + X8(a));
          cur_ = after;
        }
        return true;
      }
      if (ctr) {                                              // bctr: a translated function directly (see Tail)
        std::string f = Call(H_fn_jump_ctr, {"%rt"});
        std::string z = Tmp();
        Ins(z + " = icmp eq ptr " + f + ", null");
        Ins("br i1 " + z + ", label %I_" + X8(a) + ", label %D_" + X8(a) + ", !prof !PHR_U");
        Label("D_" + X8(a));
        Ins("call void " + f + "(ptr %rt)");
        Call(H_tail_end, {"%rt", "%r"});
        Ins("ret void");
        Label("I_" + X8(a));
        Call(H_tail_ctr, {"%rt", "%r"});
      } else {
        Call(H_blr, {"%rt", "%r"});
      }
      Ins("ret void");
      if (cond) {
        Label("N_" + X8(a));
        cur_ = after;
        return true;
      }
      return false;
    }
    if (x == 50) {                                            // rfi
      fallbacks++;
      SyncOut();
      Call(H_exec, {"%rt", A(a), I(w)});
      Call(H_run, {"%rt", "%r"});
      Ins("ret void");
      return false;
    }
  }
  if (op == 17) {                                             // sc
    fallbacks++;
    SyncOut();
    Call(H_exec, {"%rt", A(a), I(w)});
    Resumed(a, nxt, H_back);
    return true;
  }
  Form f = FormOf(w);
  if (f == F_INTERP) {
    fallbacks++;
    SyncOut();
    Call(H_exec, {"%rt", A(a), I(w)});
    Resumed(a, nxt, H_back);                                  // an exception may have been taken (runtime ran it)
  } else if (IsFpForm(f)) {
    if (!fp_) {
      // MSR.FP clear (the OS switches FP context lazily): the interpreter raises FPU unavailable, runs the instruction,
      // and translated code goes on at the next entry or resume point
      std::string ok = Call(H_fp_ok, {"%r"});
      Ins("br i1 " + ok + ", label %F_" + X8(a) + ", label %U_" + X8(a) + ", !prof !PHR_L");
      Label("U_" + X8(a));
      SyncOut();
      std::string word = I(w);
      if (const RsoSite* s = Site(a)) {                       // the instruction as the loader linked it (LO: FP forms)
        std::string lo = Tmp(), v = SiteValue(*s);
        Ins(lo + " = and i32 " + v + ", 65535");
        word = Tmp();
        Ins(word + " = or i32 " + lo + ", " + I(w & 0xFFFF0000));
      }
      Call(H_exec, {"%rt", A(a), word});
      Call(H_run, {"%rt", "%r"});
      Ins("ret void");
      Label("F_" + X8(a));
      fp_ = true;
    }
    Native(a, w, f);
    cur_ |= Writes(w, f);
  } else if (f != F_NOP) {
    Native(a, w, f);
    cur_ |= Writes(w, f);
    if (f == F_spr) fp_ = false;                              // (mtmsr)
  }
  return true;
}

std::vector<std::vector<size_t>> Emitter::Successors() const {
  size_t n = addrs_.size();
  std::vector<std::vector<size_t>> succ(n);
  for (size_t i = 0; i < n; i++) {
    u32 a = addrs_[i], w = words_[i];
    Flow f = FlowOf(w, a);
    if (f.has_target && InBody(f.target)) succ[i].push_back(Index(f.target));
    if (f.falls && i + 1 < n && addrs_[i + 1] == a + 4) succ[i].push_back(i + 1);
  }
  return succ;
}

// dirty set at the start of every instruction (union over predecessors; entry: clean); the least fixpoint, so
// the visiting order does not matter
std::vector<Set> Emitter::Dataflow(const std::vector<std::vector<size_t>>& succ) const {
  size_t n = addrs_.size();
  std::vector<Set> din(n);
  std::vector<size_t> work(n);
  for (size_t i = 0; i < n; i++) work[i] = i;
  while (!work.empty()) {
    size_t i = work.back();
    work.pop_back();
    Set out = Effect(words_[i], addrs_[i], din[i]);
    for (size_t t : succ[i]) {
      if (!((din[t] | out) == din[t])) {
        din[t] |= out;
        work.push_back(t);
      }
    }
  }
  return din;
}

// Single()'s set at the start of every instruction (see ppc2ll.py Emitter.singles)
std::vector<u64> Emitter::Singles(const std::vector<std::vector<size_t>>& succ) const {
  size_t n = addrs_.size();
  std::vector<u64> kin(n, ~0ull);
  kin[Index(entry_)] = 0;
  std::vector<size_t> work(n);
  for (size_t i = 0; i < n; i++) work[i] = i;
  while (!work.empty()) {
    size_t i = work.back();
    work.pop_back();
    u32 w = words_[i], op = w >> 26;
    u64 out;
    if (op == 16 || op == 18 || (op == 19 && In((w >> 1) & 0x3FF, {16, 528}))) {
      out = (w & 1) ? 0 : kin[i];
    } else {
      Form f = op == 17 ? F_INTERP : FormOf(w);
      out = f == F_INTERP ? 0 : Single(w, f, kin[i]);
    }
    for (size_t t : succ[i]) {
      if ((kin[t] & out) != kin[t]) {
        kin[t] &= out;
        work.push_back(t);
      }
    }
  }
  return kin;
}

// where a thread switched out mid-function comes back (see ppc2ll.py Emitter.resume_points)
std::vector<u32> Emitter::ResumePoints() const {
  std::set<u32> pts;
  for (size_t i = 0; i < addrs_.size(); i++) {
    u32 a = addrs_[i], w = words_[i], nxt = a + 4;
    if (dol_.InText(a - 4) && IsCall(dol_.Word(a - 4))) pts.insert(a);
    Flow f = FlowOf(w, a);
    if (f.has_target && f.target <= a && InBody(f.target)) pts.insert(f.target);
    u32 op = w >> 26;
    bool branch = op == 16 || op == 18 || (op == 19 && In((w >> 1) & 0x3FF, {16, 50, 528}));
    if (op == 17 || (FormOf(w) == F_INTERP && !branch))
      if (InBody(nxt)) pts.insert(nxt);
  }
  pts.erase(entry_);
  return {pts.begin(), pts.end()};
}

// hosted timing: each basic block charges its instruction count when it starts (see ppc2ll.py block_lengths)
std::unordered_map<u32, u32> Emitter::BlockLengths() const {
  std::unordered_set<u32> lead{entry_};
  lead.insert(resumes.begin(), resumes.end());
  for (size_t i = 0; i < addrs_.size(); i++) {
    u32 a = addrs_[i], w = words_[i];
    Flow f = FlowOf(w, a);
    if (f.has_target && InBody(f.target)) lead.insert(f.target);
    u32 op = w >> 26;
    if (op == 16 || op == 17 || op == 18 || (op == 19 && In((w >> 1) & 0x3FF, {16, 50, 528}))) lead.insert(a + 4);
  }
  std::unordered_map<u32, u32> lengths;
  for (size_t i = 0; i < addrs_.size(); i++) {
    if (!lead.count(addrs_[i])) continue;
    u32 n = 1;
    size_t j = i + 1;
    while (j < addrs_.size() && addrs_[j] == addrs_[j - 1] + 4 && !lead.count(addrs_[j])) n++, j++;
    lengths[addrs_[i]] = n;
  }
  return lengths;
}

std::string Emitter::Function() {
  const std::vector<std::vector<size_t>> succ = Successors();
  std::vector<Set> din = Dataflow(succ);
  for (u32 w : words_) fprs_ |= Fprs(w, FormOf(w));
  std::vector<u64> known;
  if (fprs_) known = Singles(succ);
  out_ += "define void @" + (patched_name_.empty() ? Fn(entry_) : patched_name_) + "(ptr %rt) {\n";
  Label("entry");
  Ins("%r = alloca [94 x i64], align 16");
  if (mod_) {
    // what to add to link addresses (Rt::mod): the module's, its .bss's
    used[H_mod] = true;
    Ins("%md = call i32 @phr_mod(ptr %rt, i32 " + I(2 * mod_->index) + ")");
    bool bss = false;
    for (u32 a : addrs_)
      if (const RsoSite* s = Site(a)) bss |= s->base == RsoSite::IN_BSS;
    if (bss) Ins("%mb = call i32 @phr_mod(ptr %rt, i32 " + I(2 * mod_->index + 1) + ")");
  }
  resumes = ResumePoints();
  // entry: a service point (the cycles are charged by the blocks: BlockLengths); the slow path also when the function is
  // not to run natively, or when Run enters it mid-function (a thread switched back in: Rt::SetResume)
  std::string ok = Call(H_enter, {"%rt", "%r", A(entry_)});
  Ins("br i1 " + ok + ", label %start, label %slow, !prof !PHR_L");
  Label("slow");
  // (Rt::kPatchedCopy)
  std::string k = Call(H_enter_slow, {"%rt", "%r", A(entry_ | (patched_name_.empty() ? 0 : 1))});
  Ins("switch i32 " + k + ", label %bail [i32 1, label %start" + (resumes.empty() ? "" : " i32 2, label %resume") + "]");
  if (!resumes.empty()) {
    Label("resume");
    std::string rs = Call(H_resume_at, {"%rt"});
    Reload();
    if (mod_) Ins("%rl = sub i32 " + rs + ", %md");
    std::string sw = "switch i32 " + (mod_ ? std::string("%rl") : rs) + ", label %bail [";
    for (size_t j = 0; j < resumes.size(); j++) {
      if (j) sw += ' ';
      sw += "i32 " + I(resumes[j]) + ", label %L_" + X8(resumes[j]);
    }
    Ins(sw + "]");
  }
  Label("bail");
  Call(H_run, {"%rt", "%r"});
  Ins("ret void");
  Label("start");
  Reload();
  Ins("br label %L_" + X8(entry_));
  std::unordered_map<u32, u32> charge = BlockLengths();
  for (size_t i = 0; i < addrs_.size(); i++) {
    u32 a = addrs_[i], w = words_[i];
    cur_ = din[i];
    known_ = known.empty() ? 0 : known[i];
    auto c = charge.find(a);
    if (c != charge.end()) fp_ = false;                       // a block starts
    Label("L_" + X8(a));
    if (a != entry_ && dol_.InText(a - 4) && IsCall(dol_.Word(a - 4))) {
      // a return address: the call may have ended here (see ppc2c.Emitter.function)
      std::string rp = Call(H_retpoint, {"%rt", "%r", A(a)});
      Ins("br i1 " + rp + ", label %X_" + X8(a) + ", label %B_" + X8(a) + ", !prof !PHR_U");
      Label("X_" + X8(a));
      SyncOut();
      Ins("ret void");
      Label("B_" + X8(a));
    }
    if (c != charge.end()) Call(H_charge, {"%r", I(c->second)});
    out_ += "  ; " + X8(a) + " " + X8(w) + "\n";
    if (Emit(a, w)) {
      cur_ = Effect(w, a, din[i]);                            // superset of every path through the instruction
      u32 nxt = a + 4;
      if (InBody(nxt))
        Ins("br label %L_" + X8(nxt));
      else
        Tail(nxt);
    }
  }
  out_ += "}\n";
  return std::move(out_);
}

// ---------------------------------------------------------------- modules (ppc2ll.main)
namespace {
struct Part {
  std::vector<std::string> text;
  std::set<u32> defined, callees;
  bool used[NHELPERS] = {};
  uint64_t n = 0;
  std::vector<std::pair<u32, u32>> resumes;                  // (function, return address)
  std::vector<std::array<u32, 3>> bodies;                     // (function, lo, hi)
};
}  // namespace

// appends s to out with !PHR_L / !PHR_U replaced by the module's branch-weight nodes (one pass, no copy of s)
static void AppendWeighted(std::string& out, const std::string& s, const std::string& l, const std::string& u) {
  size_t p = 0, q;
  while ((q = s.find("!PHR_", p)) != std::string::npos) {
    char c = q + 5 < s.size() ? s[q + 5] : 0;
    if (c == 'L' || c == 'U') {
      out.append(s, p, q - p);
      out += c == 'L' ? l : u;
      p = q + 6;
    } else {                                                  // not a marker: keep it as it is
      out.append(s, p, q + 5 - p);
      p = q + 5;
    }
  }
  out.append(s, p, std::string::npos);
}

static std::string ModuleText(Part& p) {
  const std::vector<Sig>& sigs = Sigs();
  std::string f = "; Generated by tools/recomp/ppc2ll.py from game code: never commit or publish.\n";
  std::vector<const Sig*> used;
  for (int h = 0; h < NHELPERS; h++)
    if (p.used[h]) used.push_back(&sigs[h]);
  std::sort(used.begin(), used.end(), [](const Sig* a, const Sig* b) { return a->name < b->name; });
  for (const Sig* s : used) f += "declare " + s->ret + " @" + s->name + s->params + "\n";
  for (u32 t : p.callees)
    if (!p.defined.count(t)) f += "declare void @" + Fn(t) + "(ptr)\n";
  // branch weights: !PHR_L the first successor is the usual one, !PHR_U the second (rare paths: the runtime, Run,
  // slow entries), so the code generator moves the rare paths out of the hot code
  size_t kw = p.resumes.size() + p.bodies.size();
  size_t total = f.size();
  for (const std::string& t : p.text) total += t.size() + 1;
  f.reserve(total + 64 * (p.resumes.size() + p.bodies.size()) + 256);
  const std::string l = "!" + std::to_string(kw), u = "!" + std::to_string(kw + 1);
  f += "\n";
  for (size_t i = 0; i < p.text.size(); i++) {
    if (i) f += '\n';
    AppendWeighted(f, p.text[i], l, u);
    std::string().swap(p.text[i]);                            // free each function's text as it is copied
  }
  // resume points (function, return address) for the JIT's table (runner/ir_jit.cpp)
  if (!p.resumes.empty()) {
    f += "\n!phr.resume = !{";
    for (size_t k = 0; k < p.resumes.size(); k++) f += (k ? ", !" : "!") + std::to_string(k);
    f += "}\n";
    for (size_t k = 0; k < p.resumes.size(); k++)
      f += "!" + std::to_string(k) + " = !{i32 " + I(p.resumes[k].first) + ", i32 " + I(p.resumes[k].second) + "}\n";
  }
  // each function's body as address ranges [lo, hi) (function, lo, hi): which functions hold a word the host
  // sees patched (Dolphin core). A body can reach past the next function's start.
  if (!p.bodies.empty()) {
    size_t k0 = p.resumes.size();
    f += "\n!phr.body = !{";
    for (size_t k = 0; k < p.bodies.size(); k++) f += (k ? ", !" : "!") + std::to_string(k0 + k);
    f += "}\n";
    for (size_t k = 0; k < p.bodies.size(); k++)
      f += "!" + std::to_string(k0 + k) + " = !{i32 " + I(p.bodies[k][0]) + ", i32 " + I(p.bodies[k][1]) +
           ", i32 " + I(p.bodies[k][2]) + "}\n";
  }
  f += "\n!" + std::to_string(kw) + " = !{!\"branch_weights\", i32 2000, i32 1}\n";
  f += "!" + std::to_string(kw + 1) + " = !{!\"branch_weights\", i32 1, i32 2000}\n";
  return f;
}

// the function starts in the text, and the functions to translate in order
static void Prepare(const Dol& dol, const std::vector<u32>& starts_in, const std::vector<u32>& todo_in, StartSet& starts,
                    std::vector<u32>& todo) {
  for (u32 a : starts_in)
    if (dol.InText(a)) starts.insert(a);
  for (u32 a : todo_in)
    if (starts.count(a)) todo.push_back(a);
  std::sort(todo.begin(), todo.end());
  todo.erase(std::unique(todo.begin(), todo.end()), todo.end());
}

// Cuts where Translate does (below): before the first RSO function, and after per_file instructions. ppc2ll.exe compares them.
size_t CountModules(const Dol& dol, const std::vector<u32>& starts_in, const std::vector<u32>& todo_in, u32 per_file,
                    const RsoSet* rso) {
  StartSet starts;
  std::vector<u32> todo;
  Prepare(dol, starts_in, todo_in, starts, todo);
  size_t count = 0, functions = 0, n = 0;                     // functions, n: of the module being filled
  bool in_rso = false;
  auto flush = [&] {
    count++;
    functions = n = 0;
  };
  for (u32 e : todo) {
    if (!in_rso && rso && rso->Find(e)) {
      in_rso = true;
      if (functions) flush();
    }
    functions++;
    n += Discover(dol, e, starts).size();
    if (n >= per_file) flush();
  }
  if (functions) flush();
  return count;
}

Stats Translate(const Dol& dol, const std::vector<u32>& starts_in, const std::vector<u32>& todo_in, u32 per_file,
                const ModuleSink& sink, const RsoSet* rso) {
  StartSet starts;
  std::vector<u32> todo;
  Prepare(dol, starts_in, todo_in, starts, todo);
  AddrSet translated(todo.begin(), todo.end());

  Stats stats;
  size_t index = 0;
  Part cur;
  auto flush = [&] {
    sink(index++, ModuleText(cur));
    cur = Part();
  };
  bool in_rso = false;
  for (u32 e : todo) {
    const RsoModule* mod = rso ? rso->Find(e) : nullptr;
    if (mod && !in_rso) {                                     // (the link addresses are above the DOL)
      in_rso = true;
      if (!cur.text.empty()) flush();
    }
    std::map<u32, u32> body = Discover(dol, e, starts);
    Emitter em(dol, e, body, translated, mod);
    cur.text.push_back(em.Function());
    cur.defined.insert(e);
    cur.callees.insert(em.callees.begin(), em.callees.end());
    for (int h = 0; h < NHELPERS; h++) cur.used[h] |= em.used[h];
    for (u32 a : em.resumes) cur.resumes.push_back({e, a});
    // the body's addresses as contiguous ranges [lo, hi) (ppc2ll.ranges)
    size_t first = cur.bodies.size();
    for (const auto& [a, w] : body) {
      (void)w;
      if (cur.bodies.size() > first && cur.bodies.back()[2] == a)
        cur.bodies.back()[2] = a + 4;
      else
        cur.bodies.push_back({e, a, a + 4});
    }
    cur.n += body.size();
    stats.functions++;
    stats.instructions += body.size();
    stats.fallback += em.fallbacks;
    if (cur.n >= per_file) flush();
  }
  if (!cur.text.empty()) flush();
  stats.modules = index;
  return stats;
}

Result Translate(const Dol& dol, const std::vector<u32>& starts, const std::vector<u32>& todo, u32 per_file) {
  Result r;
  r.stats = Translate(dol, starts, todo, per_file,
                      [&](size_t, std::string&& text) { r.modules.push_back(std::move(text)); });
  return r;
}

// ---------------------------------------------------------------- patched functions
struct PatchTranslator::Impl {
  Dol dol;
  StartSet starts;
  AddrSet translated;
  const RsoSet* rso;
};

PatchTranslator::PatchTranslator(Dol dol, const std::vector<u32>& starts_in, const RsoSet* rso)
    : m_(new Impl{std::move(dol), {}, {}, rso}) {
  std::vector<u32> todo;
  Prepare(m_->dol, starts_in, starts_in, m_->starts, todo);
  m_->translated.insert(todo.begin(), todo.end());
}
PatchTranslator::~PatchTranslator() = default;

bool PatchTranslator::Translate(u32 entry, const std::vector<std::pair<u32, u32>>& words, std::string& name,
                                std::string& text, std::vector<std::pair<u32, u32>>& ranges, std::string& err) {
  ranges.clear();
  if (!m_->translated.count(entry)) {
    err = "not a translated function";
    return false;
  }
  const RsoModule* mod = m_->rso ? m_->rso->Find(entry) : nullptr;
  RsoModule changed;
  if (mod) {
    // A patched word is not what the module's relocation put there any more
    changed.name = mod->name;
    changed.index = mod->index;
    changed.size = mod->size;
    changed.base = mod->base;
    changed.sites = mod->sites;
    for (const auto& pw : words)
      changed.sites.erase(std::remove_if(changed.sites.begin(), changed.sites.end(),
                                         [off = pw.first - mod->base](const RsoSite& s) { return s.off == off; }),
                          changed.sites.end());
    mod = &changed;
  }
  std::vector<std::pair<u32, u32>> was;                       // the DOL's own words, put back below
  for (const auto& [a, w] : words) {
    u32 old = 0;
    if (!m_->dol.WordAt(a, old) || !m_->dol.SetWord(a, w)) continue;
    was.push_back({a, old});
  }
  const auto put_back = [&] {
    for (size_t i = was.size(); i-- > 0;) m_->dol.SetWord(was[i].first, was[i].second);
  };
  const std::map<u32, u32> body = Discover(m_->dol, entry, m_->starts);
  for (const auto& b : body) {
    if (!ranges.empty() && ranges.back().second == b.first)
      ranges.back().second += 4;
    else
      ranges.push_back({b.first, b.first + 4});
  }
  // A patched word that branches out of the module would need the module's place to know where to: none of PrimeHack's do
  if (mod)
    for (const auto& [a, w] : words) {
      const u32 op = w >> 26, t = op == 18 ? BTarget(w, a) : op == 16 ? BcTarget(w, a) : a;
      if (body.count(a) && t - mod->base >= mod->size) {
        put_back();
        err = "a patch branches out of the module";
        return false;
      }
    }
  uint64_t h = 0xCBF29CE484222325ull;                         // the name: FNV-1a of the body
  for (const auto& [a, w] : body)
    for (u32 v : {a, w})
      for (int i = 0; i < 4; i++) h = (h ^ ((v >> (8 * i)) & 0xFF)) * 0x100000001B3ull;
  char hex[24];
  std::snprintf(hex, sizeof hex, "_%016llx", (unsigned long long)h);
  name = Fn(entry) + hex;
  Emitter em(m_->dol, entry, body, m_->translated, mod, name);
  Part p;
  p.text.push_back(em.Function());
  p.callees = em.callees;                                     // (a recursive call goes through the original's name)
  for (int i = 0; i < NHELPERS; i++) p.used[i] = em.used[i];
  for (u32 a : em.resumes) p.resumes.push_back({entry, a});
  text = ModuleText(p);
  put_back();
  return true;
}

}  // namespace phr::xlat
