// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: per-call test-vector recorder (Stage 0 step 3). Interpreter CPU core only.
// Enabled when <User>/PrimeRecord/targets.txt exists; writes <User>/PrimeRecord/vectors-<time>.prv
// (format: PrvFormat.h) and stats-<time>.txt. Hooks: Interpreter::SingleStepInner, MMU::Read/Write,
// MMU::ClearDCacheLine, MMU::DMA_*, PowerPCManager::DoState.
#pragma once

#include "Common/CommonTypes.h"

namespace Core
{
class System;
}
namespace PowerPC
{
struct PowerPCState;
}

namespace PrimeRecomp
{
extern bool g_enabled;  // targets.txt loaded
extern bool g_active;   // at least one call is being recorded

void Init(Core::System& system);
void Shutdown();
void ResetFrames();  // save state loaded: drop calls in progress

void OnStep(PowerPC::PowerPCState& st);   // before each instruction (and before HLE hooks)
void OnInstruction(u32 pc, u32 inst);     // after fetch, only while g_active
void OnHLE();                             // an HLE hook ran instead of game code
void OnRead(u32 addr, u32 size, u64 value);
void OnWrite(u32 addr, u32 size, u64 value);
void OnZeroLine(u32 addr);                // dcbz / dcbz_l (32 bytes)
void OnLcDma(bool to_memory, u32 mem_addr, u32 cache_addr, u32 bytes);
}  // namespace PrimeRecomp
