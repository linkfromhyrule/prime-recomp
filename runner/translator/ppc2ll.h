// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp translator: Gekko functions of a DOL -> LLVM IR text for the runtime (runner/rt.h, ir_ops.cpp).
//
// C++ port of tools/recomp/ppc2ll.py (the reference): for the same inputs it emits the same modules, byte for byte
// (checked with runner/translator/check.sh). Plain C++17, no LLVM and no file access in the library, so it builds
// for the Android app (NDK) and for Dolphin's AOT core, which will translate the DOL in memory at load.
// Translator changes go into both until ppc2ll.py is retired (user, 2026-12-05).
//
// Output is game code: never commit or publish it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace phr::xlat {

// A DOL image (header + sections), as tools/ppcscan.py's Dol. Keeps its own copy of the bytes (~5 MB), so the
// caller's buffer may go away. Not Valid() when the header is short or a section lies outside the image (a
// truncated or corrupt DOL): don't translate it.
class Dol {
 public:
  struct Section {
    uint32_t off, addr, size;
    bool text;
    int index;  // text0-6 = 0-6, data0-10 = 7-17 (dolinfo.parse_dol names them text<i> / data<i-7>)
  };
  Dol(const uint8_t* data, size_t size);
  bool InText(uint32_t a) const;
  // The big-endian word at a in any section (InText first: callers only read code); 0 outside every section.
  uint32_t Word(uint32_t a) const;
  // Word() with whether a is in a section at all (ppcscan's Dol.word returns None outside)
  bool WordAt(uint32_t a, uint32_t& w) const;
  bool Valid() const { return valid_; }
  uint32_t Entry() const { return entry_; }
  uint32_t BssAddr() const { return bss_addr_; }
  uint32_t BssSize() const { return bss_size_; }
  const std::vector<Section>& Sections() const { return secs_; }  // non-empty sections, in header order
  const Section* Find(int index) const;                            // by header index, null if empty
  // More code after the DOL (an RSO module at its link address, rso.h); its index is -1
  void AddText(uint32_t addr, const std::vector<uint8_t>& bytes);
  // Overwrites the word at a (false: outside every section)
  bool SetWord(uint32_t a, uint32_t w);

 private:
  std::vector<uint8_t> data_;
  std::vector<Section> secs_;
  const Section* At(uint32_t a) const;
  std::vector<size_t> order_;  // secs_ by address
  void Order();
  uint32_t entry_ = 0, bss_addr_ = 0, bss_size_ = 0;
  bool valid_ = false;
};

struct RsoSet;  // rso.h

// Addresses from a function list, like ppc2c.read_addrs: the first field of each line parsed as Python's
// int(s, 16) does (sign, 0x prefix, underscores), '#' lines and unparsable lines skipped. Negative values and
// values past 64 bits are left out (never code addresses).
std::vector<uint64_t> ParseAddrList(const std::string& text);

struct Stats {
  uint64_t functions = 0, instructions = 0, fallback = 0, modules = 0;
};

// Receives each finished module (index 0, 1, ... = part_000.ll, part_001.ll, ...) as soon as it is complete, so
// the caller can write or compile it and drop the text (a whole game is ~300-400 MB of IR).
using ModuleSink = std::function<void(size_t index, std::string&& text)>;

// starts: every known function start (any order, duplicates and non-text addresses ignored); todo: the functions
// to translate (ppc2ll.py: starts, or starts & --only; entries not in starts are dropped). A new module starts
// after about per_file instructions.
// rso: the modules whose code was added to dol (AddText) and whose starts are in starts / todo. Their functions find
// out at run time where the game put the module (rso.h); they come after the DOL's, in modules of their own, so the
// DOL's modules are the same with and without them.
Stats Translate(const Dol& dol, const std::vector<uint32_t>& starts, const std::vector<uint32_t>& todo,
                uint32_t per_file, const ModuleSink& sink, const RsoSet* rso = nullptr);

// How many modules Translate makes of the same arguments, without translating (progress displays)
size_t CountModules(const Dol& dol, const std::vector<uint32_t>& starts, const std::vector<uint32_t>& todo,
                    uint32_t per_file, const RsoSet* rso = nullptr);

// The same, collecting every module (tests and small sets).
struct Result {
  std::vector<std::string> modules;
  Stats stats;
};
Result Translate(const Dol& dol, const std::vector<uint32_t>& starts, const std::vector<uint32_t>& todo,
                 uint32_t per_file = 12000);

// Translates single functions again with some of their words changed (PrimeHack's patches, seen in memory at run time). The copy
// is a function of its own next to the original, F_<entry>_<hash of its code>, in a module of its own: it calls the other
// translated functions directly, and at its entry it says that it is the patched copy (Rt::kPatchedCopy). Code the original
// did not reach (a patch that branches into an unused function) becomes part of its body. (ppc2ll.py has no such mode.)
class PatchTranslator {
 public:
  // dol, starts: what the game's code was translated from, rso's modules included (RsoSet::AddTo); rso outlives this
  PatchTranslator(Dol dol, const std::vector<uint32_t>& starts, const RsoSet* rso);
  ~PatchTranslator();
  // words: (address, word) of every patched word now in the DOL, or in the module that holds entry (link addresses).
  // body (out): the code the copy is made of, [lo, hi), sorted: patched words elsewhere make no difference to it.
  // False (err): this one cannot be translated (it stays with the interpreter); body is empty if it did not get that far.
  bool Translate(uint32_t entry, const std::vector<std::pair<uint32_t, uint32_t>>& words, std::string& name,
                 std::string& text, std::vector<std::pair<uint32_t, uint32_t>>& body, std::string& err);

 private:
  struct Impl;
  std::unique_ptr<Impl> m_;
};

}  // namespace phr::xlat
