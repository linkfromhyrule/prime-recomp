// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: compiled copies of the functions PrimeHack patches (used by AotCore.cpp only).
//
// PrimeHack writes its changes into the game's code while it runs, some of them switched on and off in play. The translated
// code was made from the disc, so a function with a changed word cannot run as it is: AotCore takes it out of the table. Here
// it is translated again with the words that are in memory (phr::xlat::PatchTranslator), compiled on a thread of its own and
// linked next to the game's code (ppc::IrAddFunction). Until that is done, and if it fails, the interpreter runs the function.
// Copies are kept with the patched words in their own body, so switching a patch back and forth compiles nothing again, and a
// patch somewhere else changes nothing for them.
// A function is compiled only when its words have stayed the same for kSettle: a loader overwriting the memory of a module that
// is no longer used looks like a new patch after every cache line.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <sys/resource.h>
#include <unistd.h>
#endif

#include <fmt/format.h>

#include "Common/CommonTypes.h"

#include "ir_jit.h"
#include "rt.h"
#include "translator/ppc2ll.h"
#include "translator/rso.h"

namespace PrimeRecomp
{
class PatchedCode
{
public:
  // The patched words of the executable or of one module: (address, word), sorted. Modules: link addresses.
  using Words = std::vector<std::pair<u32, u32>>;
  struct Copy
  {
    ppc::AotFn fn = nullptr;   // null: it failed
    std::vector<u32> resumes;  // sorted
    std::vector<std::pair<u32, u32>> body;  // the code it was made of: [lo, hi), sorted
    Words words;                            // the patched words in there
  };
  // What a game's code was made of
  struct Source
  {
    ppc::IrOptions options;  // its slot holds the game's code
    std::vector<u8> dol;
    std::vector<u32> starts;
    std::shared_ptr<const phr::xlat::RsoSet> rsos;
  };

  // log: called on the compile thread
  explicit PatchedCode(std::function<void(const std::string&)> log) : m_log(std::move(log)) {}
  ~PatchedCode() { Stop(); }
  // Ends the thread, for good (waits for the function being compiled: well under a second)
  void Stop()
  {
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      m_stop = true;
    }
    m_cv.notify_all();
    m_thread.reset();
  }

  static u64 Hash(const Words& words)
  {
    u64 h = 0xCBF29CE484222325ull;
    for (const auto& [a, w] : words)
      for (const u32 v : {a, w})
        for (int i = 0; i < 4; i++)
          h = (h ^ ((v >> (8 * i)) & 0xFF)) * 0x100000001B3ull;
    return h;
  }

  // id: one load of a game's code (never used again)
  bool IsOpen(u64 id)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_games.count(id) != 0;
  }
  void Open(u64 id, Source source)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_games[id] = std::make_shared<Game>(Game{std::move(source), nullptr});
  }
  // That code is freed or about to be: no copy of it may be used any more
  void Close(u64 id)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_games.erase(id);
    std::erase_if(m_copies, [&](const auto& c) { return c.first.first == id; });
    std::erase_if(m_queue, [&](const Request& r) { return r.key.first == id; });
  }

  // The copy of `function` for these words in memory; null: not there (yet), and asked for if it was not. Valid until Close.
  // CPU thread.
  const Copy* Get(u64 id, u32 function, const std::shared_ptr<const Words>& words)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    const Key key{id, function};
    if (const Copy* copy = Find(key, *words))
      return copy->fn ? copy : nullptr;
    if (!m_games.count(id))
      return nullptr;
    const auto same = [&](const Request& r) { return r.key == key && *r.words == *words; };
    if ((m_making && same(*m_making)) || std::any_of(m_queue.begin(), m_queue.end(), same))
      return nullptr;
    // asked for with other words a moment ago and not begun: PrimeHack was still writing
    std::erase_if(m_queue, [&](const Request& r) { return r.key == key; });
    // a patch that writes ever new words would compile without end
    if (const auto it = m_copies.find(key); it != m_copies.end() && it->second.size() >= kMostCopies)
      return nullptr;
    m_queue.push_back({key, words, std::chrono::steady_clock::now()});
    if (!m_thread)
      m_thread = std::make_unique<ppc::IrThread>([this] { Work(); });
    m_cv.notify_all();
    return nullptr;
  }

  // The module with these link addresses left memory: nothing of it is worth compiling now
  void Forget(u64 id, u32 lo, u32 hi)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::erase_if(m_queue, [&](const Request& r) { return r.key.first == id && r.key.second >= lo && r.key.second < hi; });
  }

  // Copies became ready since the last call: the table can use them
  bool Ready() const { return m_ready; }
  bool TakeReady() { return m_ready.exchange(false); }

  // Every copy of a game: (host address, function), for crash reports
  std::vector<std::pair<uintptr_t, u32>> All(u64 id)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<std::pair<uintptr_t, u32>> out;
    for (const auto& [key, copies] : m_copies)
      for (const Copy& copy : copies)
        if (key.first == id && copy.fn)
          out.push_back({reinterpret_cast<uintptr_t>(copy.fn), key.second});
    return out;
  }

private:
  static constexpr size_t kMostCopies = 16;  // of one function
  static constexpr std::chrono::milliseconds kSettle{500};
  using Key = std::pair<u64, u32>;           // load, function
  struct Game
  {
    Source source;
    std::unique_ptr<phr::xlat::PatchTranslator> translator;  // the compile thread's
  };
  struct Request
  {
    Key key;
    std::shared_ptr<const Words> words;
    std::chrono::steady_clock::time_point asked;
  };

  static Words Within(const Words& words, const std::vector<std::pair<u32, u32>>& body)
  {
    Words in;
    for (const auto& w : words)
    {
      const auto it = std::upper_bound(body.begin(), body.end(), w.first, [](u32 a, const auto& r) { return a < r.first; });
      if (it != body.begin() && w.first < std::prev(it)->second)
        in.push_back(w);
    }
    return in;
  }
  // The copy that is right for these words: in its body the same ones are patched, to the same values. (Its body was followed
  // from the entry through exactly those words, so it is also the body the function has now.) With m_mutex.
  const Copy* Find(const Key& key, const Words& words) const
  {
    if (const auto it = m_copies.find(key); it != m_copies.end())
      for (const Copy& copy : it->second)
        if (Within(words, copy.body) == copy.words)
          return &copy;
    return nullptr;
  }

  void Work()
  {
#ifndef _WIN32
    setpriority(PRIO_PROCESS, gettid(), 10);  // (this thread only) the game plays on meanwhile
#endif
    std::unique_lock<std::mutex> lock(m_mutex);
    for (;;)
    {
      // Finished copies are announced before every wait, whatever becomes of the requests waited for (one table change for all
      // that are made in a row)
      const bool waits = m_queue.empty() || std::chrono::steady_clock::now() < m_queue.front().asked + kSettle;
      if (waits && m_unannounced)
      {
        m_unannounced = false;
        m_ready = true;
      }
      m_cv.wait(lock, [&] { return m_stop || !m_queue.empty(); });
      if (m_stop)
        return;
      if (const auto due = m_queue.front().asked + kSettle; std::chrono::steady_clock::now() < due)
      {
        m_cv.wait_until(lock, due, [&] { return m_stop; });
        continue;  // (the request may be gone by now)
      }
      const Request r = std::move(m_queue.front());
      m_queue.pop_front();
      if (Find(r.key, *r.words))  // (made meanwhile: the words differed elsewhere only)
        continue;
      const std::shared_ptr<Game> game = m_games.at(r.key.first);  // (Close takes its requests along)
      m_making = &r;
      lock.unlock();
      const u32 function = r.key.second;
      const auto t0 = std::chrono::steady_clock::now();
      Copy copy;
      std::string name, text, err;
      if (!game->translator)
      {
        phr::xlat::Dol dol(game->source.dol.data(), game->source.dol.size());
        std::vector<u32> starts = game->source.starts;
        game->source.rsos->AddTo(dol, starts);
        game->translator = std::make_unique<phr::xlat::PatchTranslator>(std::move(dol), starts, game->source.rsos.get());
      }
      const bool ok = game->translator->Translate(function, *r.words, name, text, copy.body, err) &&
                      ppc::IrAddFunction(game->source.options, name, std::move(text), copy.fn, copy.resumes, err);
      if (!ok)
        copy.fn = nullptr;
      if (copy.body.empty())  // (failed before it was known: until any word changes)
        copy.body = {{0, ~0u}};
      copy.words = Within(*r.words, copy.body);
      const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      m_log(ok ? fmt::format("patched function {}: compiled in {:.0f} ms", name, ms) :
                 fmt::format("patched function {:08x}: left to the interpreter ({})", function, err));
      lock.lock();
      m_making = nullptr;
      if (m_games.count(r.key.first))  // (else closed meanwhile)
      {
        m_copies[r.key].push_back(std::move(copy));
        m_unannounced |= ok;
      }
    }
  }

  std::function<void(const std::string&)> m_log;
  std::mutex m_mutex;
  std::condition_variable m_cv;
  std::map<u64, std::shared_ptr<Game>> m_games;
  std::map<Key, std::list<Copy>> m_copies;  // (a list: they stay where they are)
  std::deque<Request> m_queue;
  const Request* m_making = nullptr;  // the one being compiled
  bool m_unannounced = false;         // copies were made since m_ready was last set
  std::atomic<bool> m_ready{false};
  bool m_stop = false;
  std::unique_ptr<ppc::IrThread> m_thread;
};
}  // namespace PrimeRecomp
