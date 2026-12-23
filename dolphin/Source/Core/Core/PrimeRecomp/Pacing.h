// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp renderer, step 4: frame pacing (notes/renderer-design.md).
// PHR_PACING=<display Hz> (default 60 on Android, off on the PC):
// - presentation waits for vsync (FIFO), so a frame handed over a few ms late still shows on its refresh;
// - emulation runs at the display's rate instead of the Wii's 59.94 Hz (+0.1%), so vsync holds it there and no
//   frame repeats every ~17 s from the two clocks drifting apart. The target stays the nominal rate: on the Thor
//   SurfaceFlinger composes by an ideal 60.000 Hz model while its command-mode panel refreshes at ~60.10 Hz, so the
//   panel shows a composition twice every ~10 s whatever the app does; running faster than 60.000 only queues
//   frames (more latency). Measuring the panel and feedback were tried and reverted (notes, 2026-12-10).
// - Android performance hints (ADPF): the emulation and video threads' 16.7 ms target and the emulation thread's
//   real work per frame go to the system, which raises the clocks when needed instead of a fixed high floor.
#pragma once

#include <chrono>

namespace PrimeRecomp::Pacing
{
// Whether pacing is on (PHR_PACING set to a refresh rate)
bool On();
// Emulation speed factor: display rate / the Wii's NTSC rate (1.0 when off)
double SpeedFactor();
// Video thread: call once when it starts (its thread id joins the performance hint session)
void RegisterVideoThread();
// Emulation thread, after each throttle sleep: entered at `before`, woke at `after` (no sleep when equal)
void OnThrottle(std::chrono::steady_clock::time_point before, std::chrono::steady_clock::time_point after);
}  // namespace PrimeRecomp::Pacing
