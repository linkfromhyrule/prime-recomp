// SPDX-License-Identifier: GPL-2.0-or-later
// ppc2ll command line (PC test bench for the C++ translator, runner/translator/ppc2ll.h). Same arguments and
// output as tools/recomp/ppc2ll.py:
//   ppc2ll.exe --dol extract/files/rs5fe_p.dol --funcs extract/symbols/fe_ghidra_functions.txt
//              --out extract/recomp/fe_ir [--only FILE] [--per-file N]
// Without Ghidra (funcs.h, what the device does): --sel extract/files/fe/RSO/Production/selfile.sel instead of
// --funcs finds the starts in C++. --list FILE writes them (ADDR SIZE SOURCE, like ppcscan's <game>_functions.txt
// without names); --out may then be left out. --no-tail: ppcscan's list exactly (no "b-tail" pass, funcs.h).
// --rso DIR (with --sel): the game's RSO modules too (rso.h), DIR = extract/files/<game>/RSO/Production; --list then
// has their functions as well, at their link addresses. --rso-ram FILE: a dump of MEM1 from a running game; prints the
// modules found in it and how many code words differ from ours linked at the same address (0 = the same linking).
// Output (game code: stays in extract/, never commit or publish it): part_NNN.ll; stale higher parts are removed.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#include "funcs.h"
#include "ppc2ll.h"
#include "rso.h"

namespace fs = std::filesystem;

static bool ReadFile(const std::string& path, std::string& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

static std::string PartName(size_t i) {
  char b[32];
  std::snprintf(b, sizeof b, "part_%03zu.ll", i);
  return b;
}

static void ShowRam(const phr::xlat::RsoSet& set, const std::string& ram) {
  const uint8_t* m = reinterpret_cast<const uint8_t*>(ram.data());
  for (uint32_t o = 0; o + 0x58 <= ram.size(); o += 4)
    for (const auto& r : set.modules) {
      uint32_t at = 0x80000000u + o, bss = 0;
      if (!r.HeaderMatches(m + o, ram.size() - o, at, bss)) continue;
      std::vector<uint32_t> d = r.Differences(m + o, at, bss);
      std::printf("%08X bss %08X %s: %zu of %u code words differ", at, bss, r.name.c_str(), d.size(), r.code_size / 4);
      for (size_t i = 0; i < d.size() && i < 4; i++) std::printf(" %08X", d[i]);
      std::printf("\n");
    }
}

static const char kUsage[] =
    "usage: ppc2ll --dol DOL (--funcs FILE | --sel SELFILE [--list FILE] [--no-tail] [--rso DIR [--rso-ram FILE]]) [--out DIR] [--only FILE] [--per-file N]\n";

int main(int argc, char** argv) {
  std::string dol_path, funcs_path, sel_path, list_path, out_dir, only_path, rso_dir, ram_path;
  unsigned long per_file = 12000;
  bool tail = true;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto next = [&]() -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "%s needs a value\n", a.c_str());
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "--dol") dol_path = next();
    else if (a == "--funcs") funcs_path = next();
    else if (a == "--sel") sel_path = next();
    else if (a == "--list") list_path = next();
    else if (a == "--no-tail") tail = false;
    else if (a == "--rso") rso_dir = next();
    else if (a == "--rso-ram") ram_path = next();
    else if (a == "--out") out_dir = next();
    else if (a == "--only") only_path = next();
    else if (a == "--per-file") per_file = std::strtoul(next().c_str(), nullptr, 10);
    else {
      std::fprintf(stderr, "%s", kUsage);
      return 2;
    }
  }
  if (dol_path.empty() || funcs_path.empty() == sel_path.empty() || (out_dir.empty() && list_path.empty() && ram_path.empty()) ||
      (!funcs_path.empty() && (!list_path.empty() || !tail || !rso_dir.empty())) ||
      (!ram_path.empty() && rso_dir.empty()) ||
      per_file == 0) {
    std::fprintf(stderr, "%s", kUsage);
    return 2;
  }
  auto t0 = std::chrono::steady_clock::now();
  std::string dol_bytes, funcs, sel, only;
  if (!ReadFile(dol_path, dol_bytes) || (!funcs_path.empty() && !ReadFile(funcs_path, funcs)) ||
      (!sel_path.empty() && !ReadFile(sel_path, sel)) || (!only_path.empty() && !ReadFile(only_path, only))) {
    std::fprintf(stderr, "cannot read the inputs\n");
    return 1;
  }
  phr::xlat::Dol dol(reinterpret_cast<const uint8_t*>(dol_bytes.data()), dol_bytes.size());
  if (!dol.Valid()) {
    std::fprintf(stderr, "%s: not a DOL, or truncated / corrupt (a section lies outside the file)\n", dol_path.c_str());
    return 1;
  }
  std::vector<uint32_t> starts, todo;
  phr::xlat::RsoSet rsos;
  if (!sel_path.empty()) {
    std::vector<phr::xlat::SelExport> exports;
    if (!phr::xlat::ParseSelExports(reinterpret_cast<const uint8_t*>(sel.data()), sel.size(), exports)) {
      std::fprintf(stderr, "%s: not an RSO/SEL file, or truncated\n", sel_path.c_str());
      return 1;
    }
    std::vector<phr::xlat::FunctionStart> found = phr::xlat::FindFunctions(dol, exports, tail);
    for (const auto& f : found) starts.push_back(f.addr);
    std::fprintf(stderr, "found %zu functions (%zu SEL exports) in %.2f s\n", found.size(), exports.size(),
                 std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    if (!rso_dir.empty()) {
      std::vector<phr::xlat::RsoFile> files;
      std::error_code ec;
      for (const auto& e : fs::directory_iterator(rso_dir, ec)) {
        std::string b;
        if (e.path().extension() != ".rso") continue;
        if (!ReadFile(e.path().string(), b)) ec = std::make_error_code(std::errc::io_error);
        files.push_back({e.path().filename().string(), std::vector<uint8_t>(b.begin(), b.end())});
      }
      if (ec || files.empty()) {
        std::fprintf(stderr, "%s: no .rso files, or not readable\n", rso_dir.c_str());
        return 1;
      }
      rsos = phr::xlat::LinkRsos(dol, exports, std::move(files), tail);
      size_t n = 0, sites = 0;
      for (const auto& m : rsos.modules) {
        n += m.starts.size();
        sites += m.sites.size();
        found.insert(found.end(), m.starts.begin(), m.starts.end());
      }
      for (const auto& s : rsos.skipped) std::fprintf(stderr, "skipped %s\n", s.c_str());
      std::fprintf(stderr, "linked %zu RSO modules at %08X-%08X: %zu functions, %zu moving relocations\n",
                   rsos.modules.size(), rsos.lo, rsos.hi, n, sites);
      rsos.AddTo(dol, starts);
      if (!ram_path.empty()) {
        std::string ram;
        if (!ReadFile(ram_path, ram)) {
          std::fprintf(stderr, "cannot read %s\n", ram_path.c_str());
          return 1;
        }
        ShowRam(rsos, ram);
      }
    }
    if (!list_path.empty()) {
      std::ofstream f(list_path, std::ios::binary);
      char line[64];
      for (const auto& s : found) {
        std::snprintf(line, sizeof line, "%08X %6u %s\n", s.addr, s.size, s.source);
        f << line;
      }
      f.close();
      if (!f) {
        std::fprintf(stderr, "cannot write %s\n", list_path.c_str());
        return 1;
      }
    }
    if (out_dir.empty()) return 0;
  } else {
    for (uint64_t a : phr::xlat::ParseAddrList(funcs))
      if (a <= 0xFFFFFFFFu) starts.push_back(uint32_t(a));
  }
  if (only_path.empty()) {
    todo = starts;
  } else {
    std::set<uint32_t> s(starts.begin(), starts.end());
    for (uint64_t a : phr::xlat::ParseAddrList(only))
      if (a <= 0xFFFFFFFFu && s.count(uint32_t(a))) todo.push_back(uint32_t(a));
  }
  std::error_code ec;
  fs::create_directories(out_dir, ec);
  if (ec) {
    std::fprintf(stderr, "cannot create %s: %s\n", out_dir.c_str(), ec.message().c_str());
    return 1;
  }
  // each module is written as soon as it is complete (the whole game's IR is ~300-400 MB)
  bool write_ok = true;
  double write_s = 0;
  phr::xlat::Stats st = phr::xlat::Translate(dol, starts, todo, uint32_t(per_file), [&](size_t i, std::string&& text) {
    if (!write_ok) return;
    auto w0 = std::chrono::steady_clock::now();
    std::ofstream f(fs::path(out_dir) / PartName(i), std::ios::binary);
    f.write(text.data(), std::streamsize(text.size()));
    f.close();
    if (!f) {
      std::fprintf(stderr, "cannot write %s\n", PartName(i).c_str());
      write_ok = false;
    }
    write_s += std::chrono::duration<double>(std::chrono::steady_clock::now() - w0).count();
  }, &rsos);
  if (!write_ok) return 1;
  auto c0 = std::chrono::steady_clock::now();
  const size_t counted = phr::xlat::CountModules(dol, starts, todo, uint32_t(per_file), &rsos);
  if (counted != st.modules) {
    std::fprintf(stderr, "CountModules says %zu modules, Translate made %zu\n", counted, size_t(st.modules));
    return 1;
  }
  std::fprintf(stderr, "counted %zu modules in %.2f s\n", counted,
               std::chrono::duration<double>(std::chrono::steady_clock::now() - c0).count());
  for (size_t i = st.modules;; i++) {                         // stale parts from a larger earlier translation
    fs::path p = fs::path(out_dir) / PartName(i);
    if (!fs::exists(p, ec) || ec) break;
    if (!fs::remove(p, ec) || ec) {
      std::fprintf(stderr, "cannot remove %s: %s\n", PartName(i).c_str(), ec.message().c_str());
      return 1;
    }
  }
  auto t1 = std::chrono::steady_clock::now();

  uint64_t n = st.instructions ? st.instructions : 1;
  std::printf("%llu functions, %llu instructions (%.1f%% to the interpreter), %llu modules\n",
              (unsigned long long)st.functions, (unsigned long long)st.instructions,
              100.0 * double(st.fallback) / double(n), (unsigned long long)st.modules);
  std::fprintf(stderr, "translate %.2f s, write %.2f s\n",
               std::chrono::duration<double>(t1 - t0).count() - write_s, write_s);
  return 0;
}
