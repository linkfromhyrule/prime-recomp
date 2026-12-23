// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: CPU core that runs the game's code translated ahead of time (C:\phr\runner, LLVM-compiled at
// start) and leaves everything else to Dolphin's interpreter. Selected with [Core] CPUCore = 6.
#pragma once

#include <functional>
#include <string>

#include "Common/CommonTypes.h"
#include "Core/PowerPC/CPUCoreBase.h"

namespace Core
{
class System;
}

namespace PrimeRecomp
{
// The core (one per process); nullptr if the translated code cannot be loaded (the caller falls back)
CPUCoreBase* GetAotCore(Core::System& system);
// Dolphin invalidated cached code at [address, address + size) (JitInterface): the core rechecks which
// executable is in memory before running translated code again (OSExec loads another DOL)
void OnCodeInvalidated(u32 address, u32 size);
// Between the Trilogy's executables: none of them is in memory, only the disc's loader runs, in the interpreter. It waits for each
// disc read in a loop, which takes the interpreter ~25 times as long as the drive's emulated delay. DVDInterface leaves that
// delay out meanwhile; in the games it stays (they are sensitive to disc timing). Any thread.
bool DiscLoaderRuns();
// Linux / Android: Dolphin's signal handler (MemTools) found a fault it does not handle, and the process is about to end: the
// crash goes into the status file, with the translated functions on the stack (Windows does this with its own filter)
void ReportFatalFault(uintptr_t fault_address, uintptr_t pc, uintptr_t lr, uintptr_t sp);

// The load of a game's translated code, for the UI (any thread). The guest stands still meanwhile: for seconds if the code is
// in the cache, for minutes if it has to be compiled. Before the first load, the code of all games is prepared (PrepareAll).
struct LoadProgress
{
  int game = -1;          // 0 the Trilogy's menu, 1-3 the games; -1: nothing is being loaded
  bool all = false;       // the preparation of all games: `game` is the one it is at, the numbers below are for all of them
  int done = 0;           // modules
  int total = 0;          // 0: nothing had to be compiled so far (code from the cache), or the first seconds of a compile
  int seconds_left = -1;  // -1: not known yet
  u32 waiting = 0;        // PrepareGames: the games whose turn comes after this one (bit n: game n)
  int game_done = 0, game_total = 0;  // modules of `game` alone
};
LoadProgress GetLoadProgress();

// The same preparation without a running game, for the app's start screen: compiles the code of all games on a disc image that
// is not complete in the cache. Blocks, for minutes if there is much to do (GetLoadProgress shows it); the compile threads take
// over the calling thread's priority. Cancelled, or the app closed: what is done by then is kept.
enum class PrepareResult
{
  Ready,
  Cancelled,
  NotTrilogy,    // not a disc image, or not Metroid Prime Trilogy NTSC-U (R3ME01)
  ReadError,     // the disc image is damaged
  NoStorage,     // the code cannot be written (storage full)
  CompileError,  // at least one game; the others are ready
};
PrepareResult PrepareGames(const std::string& game_path, const std::function<void(const std::string&)>& status);
// After a PrepareGames that ended with NoStorage before it began: how many MB more free storage it needs (0: the storage filled
// up while it wrote).
int PrepareStorageShortMB();

// A PHR_ setting: the environment, on Android also Config/PrimeRecomp.txt (NAME=value lines).
std::string Setting(const char* name, const char* fallback = "");
// Any thread. A running game has the same effect, and prepares what is left itself.
void CancelPrepareGames();
// Any thread: while paused, PrepareGames starts no further module (those in progress finish), e.g. while the screen is off
void SetPreparePaused(bool paused);

// Whether the game code on a Trilogy disc image (the four DOLs and every RSO module) is that of the original R3ME01 disc. A
// modified one (a mod, a randomizer) still runs, but the map, the controls and the start screen's creatures expect the original
// code: the app warns. Reads ~30 MB, a few seconds. Unreadable: not R3ME01, a revision other than 0 (no fingerprint known), or a
// read failed (PrepareGames says why).
enum class DiscCode
{
  Original,
  Modified,
  Unreadable,
};
DiscCode CheckDiscCode(const std::string& game_path);
}  // namespace PrimeRecomp
