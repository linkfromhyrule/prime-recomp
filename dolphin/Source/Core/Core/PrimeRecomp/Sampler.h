// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: a sampling profiler for the CPU thread (PHR_SAMPLE=1, Windows only). Every millisecond it
// stops the thread and records where it was: a translated function (JIT'd code, nearest entry below) or a
// symbol of the process (DbgHelp, PDBs next to the module or in PHR_PDB_PATH).
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace PrimeRecomp::Sampler
{
// Call on the thread to sample; jit: (host address, guest address) of the translated functions
void Start(std::vector<std::pair<uintptr_t, uint32_t>> jit);
// The hottest places so far, one line
std::string Report(size_t top);
void Stop();
}  // namespace PrimeRecomp::Sampler
