// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp renderer, step 4: frame pacing. See Pacing.h.

#include "Core/PrimeRecomp/Pacing.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <string>

#include "Common/Logging/Log.h"
#include "Core/PrimeRecomp/AotCore.h"

#ifdef ANDROID
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace PrimeRecomp::Pacing
{
namespace
{
using Clock = std::chrono::steady_clock;

// The Wii's NTSC field rate (60000/1001 Hz)
constexpr double kWiiHz = 60000.0 / 1001.0;

double DisplayHz()
{
#ifdef ANDROID
  static const double hz = std::atof(Setting("PHR_PACING", "60").c_str());
#else
  static const double hz = std::atof(Setting("PHR_PACING").c_str());
#endif
  return hz >= 30.0 && hz <= 240.0 ? hz : 0.0;
}

std::atomic<int> s_video_tid{0};

#ifdef ANDROID
// APerformanceHint (NDK, API 33), loaded at run time: the app supports older Android versions too
struct Adpf
{
  using GetManager = void* (*)();
  using CreateSession = void* (*)(void*, const int32_t*, size_t, int64_t);
  using ReportActual = int (*)(void*, int64_t);
  using CloseSession = void (*)(void*);
  GetManager get_manager = nullptr;
  CreateSession create = nullptr;
  ReportActual report = nullptr;
  CloseSession close = nullptr;
  void* session = nullptr;
  int32_t tids[2] = {0, 0};  // the threads the session was made for
};

Adpf& Hints()
{
  static Adpf adpf;
  return adpf;
}

// Emulation thread: the session for this thread and the video thread, (re)made when they change (a new game run
// in the same process has new threads); false if performance hints are unavailable
bool StartSession(int64_t target_ns)
{
  static bool loaded = false, available = false;
  Adpf& a = Hints();
  if (!loaded)
  {
    loaded = true;
    void* lib = dlopen("libandroid.so", RTLD_NOW);
    if (lib)
    {
      a.get_manager = reinterpret_cast<Adpf::GetManager>(dlsym(lib, "APerformanceHint_getManager"));
      a.create = reinterpret_cast<Adpf::CreateSession>(dlsym(lib, "APerformanceHint_createSession"));
      a.report = reinterpret_cast<Adpf::ReportActual>(dlsym(lib, "APerformanceHint_reportActualWorkDuration"));
      a.close = reinterpret_cast<Adpf::CloseSession>(dlsym(lib, "APerformanceHint_closeSession"));
    }
    available = a.get_manager && a.create && a.report && a.close && a.get_manager();
    if (!available)
      WARN_LOG_FMT(CORE, "Prime Recomp pacing: no performance hints on this device");
  }
  if (!available)
    return false;
  const int32_t tids[2] = {static_cast<int32_t>(gettid()), s_video_tid.load()};
  if (a.session && tids[0] == a.tids[0] && tids[1] == a.tids[1])
    return true;
  if (a.session)
    a.close(a.session);
  a.tids[0] = tids[0];
  a.tids[1] = tids[1];
  a.session = a.create(a.get_manager(), tids, tids[1] != 0 ? 2 : 1, target_ns);
  NOTICE_LOG_FMT(CORE, "Prime Recomp pacing: performance hint session {} (threads {} {}, target {} ns)",
                 a.session != nullptr ? "on" : "failed", tids[0], tids[1], target_ns);
  return a.session != nullptr;
}
#endif
}  // namespace

bool On()
{
  return DisplayHz() != 0.0;
}

double SpeedFactor()
{
  return On() ? DisplayHz() / kWiiHz : 1.0;
}

void RegisterVideoThread()
{
#ifdef ANDROID
  s_video_tid.store(static_cast<int>(gettid()));
#endif
}

void OnThrottle(Clock::time_point before, Clock::time_point after)
{
#ifdef ANDROID
  if (!On())
    return;
  // Per display frame of wall time: the emulation thread's work = the window minus its throttle sleeps. Not scaled
  // to the target: when the thread falls behind it doesn't sleep, and the work over the target tells Android to
  // raise the clocks.
  static Clock::time_point frame_start{};
  static Clock::duration slept{};
  static int frames = 0;
  const auto frame = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / DisplayHz()));
  // First call, or a pause / a new game run since the last (the window would count that time as work): start over
  if (frame_start == Clock::time_point{} || after - frame_start > 4 * frame)
  {
    frame_start = after;
    slept = {};
    return;
  }
  slept += after - before;
  const Clock::duration elapsed = after - frame_start;
  if (elapsed < frame)
    return;
  const Clock::duration work = elapsed - slept;
  frame_start = after;
  slept = {};
  // The video thread registers when emulation starts; give it a moment before creating the session
  if (frames < 30)
  {
    frames++;
    return;
  }
  if (StartSession(std::chrono::duration_cast<std::chrono::nanoseconds>(frame).count()))
  {
    Hints().report(Hints().session,
                   std::max<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(work).count(), 1));
  }
#else
  (void)before;
  (void)after;
#endif
}
}  // namespace PrimeRecomp::Pacing
