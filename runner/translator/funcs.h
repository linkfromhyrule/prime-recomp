// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: function discovery without Ghidra (C++ port of tools/ppcscan.py's find_functions + the SEL
// seeds of run_game), for the on-device translator. Plain C++17, no file access.
//
// Inputs: the DOL and the game's selfile.sel (its named export table, <game>/RSO/Production/selfile.sel on the
// disc). Output: function starts in DOL text, the same set ppcscan writes to <game>_functions.txt.
// Ghidra's lists (seeded with these) add 76-162 small functions per DOL (stage0-symbols.md part 2); the runtime
// copes with missed starts (they run interpreted, or inside their caller's body).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "ppc2ll.h"

namespace phr::xlat {

struct SelExport {
  std::string name;
  uint32_t offset;   // within its ELF section
  uint32_t section;  // ELF section number (1 .init, 2 .text, 5 .rodata, ...; see ppcscan.py)
};

// The exports of an RSO / SEL file (dolinfo.parse_rso). False if the file is too short or a table lies outside it.
bool ParseSelExports(const uint8_t* data, size_t size, std::vector<SelExport>& out);

struct FunctionStart {
  uint32_t addr;
  uint32_t size;       // to the next start or the end of its text section (ppcscan.sizes)
  const char* source;  // "sel", "entry", "bl", "lis/addi", "prologue", "data-ptr", "after-pad", "b-tail"
};

// ppcscan.find_functions seeded with the SEL's code exports and the DOL entry, without starts on a zero word;
// sorted by address. tail_targets adds one pass ppcscan does not have ("b-tail"): the target of a plain b (no
// link) that lies in another function than the branch and follows a terminator (blr, b, bctr, rfi) is a start.
// These are the shared tails / small stubs Ghidra splits off: the pass finds ~90% of the starts Ghidra adds to
// ppcscan's list and 2-5 per DOL that Ghidra doesn't have (notes/2026-12-05-cpp-funcs.md).
std::vector<FunctionStart> FindFunctions(const Dol& dol, const std::vector<SelExport>& sel, bool tail_targets = true);

}  // namespace phr::xlat
