// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: what the emulated disc, IOS and audio cost (Stage 4 measurements). PHR_IOSTATS=1: AotCore writes a line of
// totals into the status file every 0.1 s. PHR_DISC_RATE=MIB_PER_S and PHR_DISC_LATENCY=US change the emulated drive, to see how
// much of a load is spent waiting for it. PC test aid (environment variables): without them one bool is tested per event.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <map>
#include <string>

#include <fmt/format.h>

#include "Common/CommonTypes.h"

namespace PrimeRecomp::IoStats
{
inline const bool on = std::getenv("PHR_IOSTATS") != nullptr;

struct Part
{
  std::atomic<u64> n{0}, ns{0};
};
inline Part dsp_mail;    // CPU thread: the DSP program's work (HLE: a command list's voices are mixed in here)
inline Part audio_dma;   // CPU thread: finished samples to the sound output
inline Part host_read;   // disc thread: reading and decrypting
inline Part read_wait;   // CPU thread: the emulated time was up, the data not there yet
inline Part read_copy;   // CPU thread: into the game's memory, and the interrupt
inline std::atomic<u64> read_bytes{0};
// CPU thread only
inline u64 emu_ticks = 0;     // sum over the reads, from request to reply, in emulated time
inline u64 busy_ticks = 0;    // emulated time with at least one read under way
inline u64 busy_since = 0;
inline u32 under_way = 0;
inline std::map<std::string, std::pair<u64, u64>> ipc;  // device: requests, ns

class Timed
{
public:
  explicit Timed(Part& part) : m_part(part)
  {
    if (on)
      m_start = std::chrono::steady_clock::now();
  }
  ~Timed()
  {
    if (!on)
      return;
    m_part.n.fetch_add(1, std::memory_order_relaxed);
    m_part.ns.fetch_add(u64((std::chrono::steady_clock::now() - m_start).count()), std::memory_order_relaxed);
  }

private:
  Part& m_part;
  std::chrono::steady_clock::time_point m_start;
};

inline u64 Setting(const char* name, u64 otherwise)
{
  const char* v = std::getenv(name);
  return v ? std::strtoull(v, nullptr, 10) : otherwise;
}

inline std::string Line(u64 ticks_per_second)
{
  const auto part = [](const char* name, const Part& p) { return fmt::format("  {} {} {:.1f} ms", name, p.n.load(), p.ns.load() / 1e6); };
  std::string s = "io:" + part("dsp", dsp_mail) + part("dma", audio_dma) + part("hostread", host_read) + part("wait", read_wait) +
                  part("copy", read_copy);
  s += fmt::format("  bytes {}  emusum {:.1f} ms  emubusy {:.1f} ms  ipc:", read_bytes.load(), emu_ticks * 1e3 / ticks_per_second,
                   busy_ticks * 1e3 / ticks_per_second);
  for (const auto& [name, v] : ipc)
    s += fmt::format(" {}={}/{:.1f}ms", name, v.first, v.second / 1e6);
  return s;
}
}  // namespace PrimeRecomp::IoStats
