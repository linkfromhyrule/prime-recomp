// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: the games' RSO modules (code loaded at run time, <game>/RSO/Production/*.rso) for the translator.
//
// The game picks a module's address each time it loads it, and a separate one for its .bss. The modules are linked
// here at fixed addresses of ours ("link addresses", after the DOL image, as tools/rsolink.py), one after the other,
// so functions, calls and metadata have unique names. The translated code then adds what the loader chose at run
// time: link address + delta (Rt::mod, set by the host when it finds the module in memory). One compile works at any
// address. Plain C++17, no file access.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "funcs.h"
#include "ppc2ll.h"

namespace phr::xlat {

struct RsoFile {
  std::string name;            // file name
  std::vector<uint8_t> data;
};

// Which files of <game>/RSO/Production are translated: every module but the HOME menu (in MEM2, linked through jump
// stubs), which runs interpreted
inline bool IsTranslatedRso(const std::string& name) {
  return name.size() > 4 && name.compare(name.size() - 4, 4, ".rso") == 0 && name != "RSO_rhbm.rso";
}

// A relocated instruction in a module's code whose word depends on where the module or its .bss is
struct RsoSite {
  enum Type : uint8_t { ADDR32 = 1, LO = 4, HA = 6, REL24 = 10 };
  enum Base : uint8_t { IN_DOL, IN_MODULE, IN_BSS };  // what target moves with: nothing (a DOL symbol), the module, its .bss
  uint32_t off;                // of the instruction word, from the module's start
  uint32_t target;             // link address (IN_DOL: the address)
  Type type;
  Base base;
};

struct RsoModule {
  std::string name;
  uint32_t index = 0;          // in the set: which Rt::mod entry its code uses
  uint32_t size = 0;           // of the file (the image)
  uint32_t base = 0;           // link address of the image
  uint32_t bss = 0, bss_size = 0;  // link address of .bss
  uint32_t code_off = 0, code_size = 0;
  uint32_t sec_off = 0, nsec = 0, bss_sec = 0;  // section table (in memory: addresses instead of offsets); bss_sec 0: none
  uint32_t name_off = 0, name_size = 0;
  std::vector<uint8_t> code;   // linked at the link addresses
  std::vector<RsoSite> sites;  // in code, sorted by off, only those that move
  std::vector<FunctionStart> starts;  // link addresses, sorted
  uint32_t unresolved = 0;     // imports the DOL does not have (they go to the module's own _unresolved)

  const RsoSite* SiteAt(uint32_t off) const;
  // Is this module at mem (its first byte at guest address at, `avail` bytes readable)? From its header and section
  // table as the game's loader leaves them; bss_at: where its .bss is. The code itself is not checked (Differences).
  bool HeaderMatches(const uint8_t* mem, size_t avail, uint32_t at, uint32_t& bss_at) const;
  // The code words at mem that are not this module's, linked for (at, bss_at): link addresses. Only the words at
  // offsets [from, to) of the code are compared (from: a multiple of 4).
  std::vector<uint32_t> Differences(const uint8_t* mem, uint32_t at, uint32_t bss_at, uint32_t from = 0,
                                    uint32_t to = ~0u) const;
};

struct RsoSet {
  std::vector<RsoModule> modules;  // sorted by name
  uint32_t lo = 0, hi = 0;         // link addresses of all modules
  std::vector<std::string> skipped;  // "name: why" (not translated: they run interpreted)
  const RsoModule* Find(uint32_t link_addr) const;  // the module whose image holds the address
  // For Translate: the modules' code into dol, their functions after `starts`
  void AddTo(Dol& dol, std::vector<uint32_t>& starts) const;
};

// Links the modules against the DOL (its SEL exports) and finds their functions (ppcscan.rso_functions plus the
// b-tail pass of FindFunctions). A file that is no usable module is skipped, with the reason.
RsoSet LinkRsos(const Dol& dol, const std::vector<SelExport>& sel, std::vector<RsoFile> files, bool tail_targets = true);

}  // namespace phr::xlat
