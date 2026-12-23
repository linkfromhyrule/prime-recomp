// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: the translator as an IR source for ir_jit (see source.h).
#include "source.h"

#include <chrono>
#include <cstdio>
#include <exception>

#include "funcs.h"
#include "ppc2ll.h"

namespace phr::xlat {

namespace {
constexpr uint32_t kPerModule = 12000;  // instructions (changing it makes every cached object useless)
struct Stopped {};  // thrown by Produce's module sink to leave Translate (Stop)
}  // namespace

TranslateSource::TranslateSource(const uint8_t* dol, size_t dol_size, const uint8_t* sel, size_t sel_size,
                                 std::vector<RsoFile> rsos, size_t queue)
    : dol_(dol, dol + dol_size), sel_(sel, sel + sel_size), rso_files_(std::move(rsos)), cap_(queue ? queue : 1) {}

TranslateSource::~TranslateSource() { Stop(); }

// Ends a running translation at its next finished module (the rest is not translated) and clears the results
void TranslateSource::Stop() {
  {
    std::lock_guard<std::mutex> lock(m_);
    stop_ = true;
  }
  cv_.notify_all();
  if (thread_.joinable()) thread_.join();
  q_.clear();
  done_ = stop_ = false;
  err_.clear();
  summary_.clear();
  rsos_ = {};
}

void TranslateSource::Restart(bool modules) {
  Stop();
  if (on_total) on_total(0);
  thread_ = std::thread([this, modules] { Produce(modules); });
}

bool TranslateSource::Next(std::string& name, std::string& text, std::string& err) {
  std::unique_lock<std::mutex> lock(m_);
  if (!thread_.joinable()) {
    err = "translation not started";
    return false;
  }
  cv_.wait(lock, [&] { return !q_.empty() || done_; });
  if (q_.empty()) {
    err = err_;
    return false;
  }
  char b[32];
  std::snprintf(b, sizeof b, "part_%03zu.ll", q_.front().first);
  name = b;
  text = std::move(q_.front().second);
  q_.pop_front();
  lock.unlock();
  cv_.notify_all();
  return true;
}

std::string TranslateSource::Summary() {
  std::lock_guard<std::mutex> lock(m_);
  return summary_;
}

RsoSet TranslateSource::TakeRsos() {
  std::lock_guard<std::mutex> lock(m_);
  return done_ ? std::move(rsos_) : RsoSet{};
}

void TranslateSource::Produce(bool modules) {
  const auto t0 = std::chrono::steady_clock::now();
  std::string err, summary;
  RsoSet rsos;
  try {
    Dol dol(dol_.data(), dol_.size());
    std::vector<SelExport> exports;
    if (!dol.Valid())
      err = "the DOL is not valid (truncated or corrupt)";
    else if (!ParseSelExports(sel_.data(), sel_.size(), exports))
      err = "selfile.sel is not an RSO/SEL file, or truncated";
    else if (!modules) {
      rsos = LinkRsos(dol, exports, rso_files_);
      char b[100];
      std::snprintf(b, sizeof b, "nothing (compiled before), %llu RSO modules linked in %.2f s", (unsigned long long)rsos.modules.size(),
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
      summary = b;
    } else {
      std::vector<uint32_t> starts;
      for (const FunctionStart& f : FindFunctions(dol, exports)) starts.push_back(f.addr);
      const size_t dol_functions = starts.size();
      rsos = LinkRsos(dol, exports, rso_files_);
      rsos.AddTo(dol, starts);
      std::chrono::steady_clock::duration waited{};
      bool counted = !on_total;
      const Stats st = Translate(dol, starts, starts, kPerModule, [&](size_t i, std::string&& text) {
        std::unique_lock<std::mutex> lock(m_);
        const auto w0 = std::chrono::steady_clock::now();
        if (!counted && !stop_ && q_.size() >= cap_) {  // this thread would only wait now
          counted = true;
          lock.unlock();
          on_total(CountModules(dol, starts, starts, kPerModule, &rsos));
          lock.lock();
        }
        cv_.wait(lock, [&] { return stop_ || q_.size() < cap_; });
        waited += std::chrono::steady_clock::now() - w0;
        if (stop_) throw Stopped{};
        q_.emplace_back(i, std::move(text));
        lock.unlock();
        cv_.notify_all();
      }, &rsos);
      if (!counted) on_total(st.modules);
      char b[300];
      const auto total = std::chrono::steady_clock::now() - t0;
      std::snprintf(b, sizeof b,
                    "%llu functions (%llu in %llu RSO modules), %llu instructions (%llu to the interpreter), %llu modules, translated in %.1f s "
                    "(+ %.1f s waiting for the compiler)",
                    (unsigned long long)st.functions, (unsigned long long)(starts.size() - dol_functions),
                    (unsigned long long)rsos.modules.size(), (unsigned long long)st.instructions,
                    (unsigned long long)st.fallback, (unsigned long long)st.modules,
                    std::chrono::duration<double>(total - waited).count(),
                    std::chrono::duration<double>(waited).count());
      summary = b;
    }
  } catch (const Stopped&) {
    // Stop() is waiting for this thread; nobody reads the results
  } catch (const std::exception& e) {
    err = std::string("translator: ") + e.what();
  }
  {
    std::lock_guard<std::mutex> lock(m_);
    done_ = true;
    if (!err.empty()) err_ = "translation failed: " + err;
    if (!summary.empty()) {
      summary_ = summary;
      rsos_ = std::move(rsos);
    }
  }
  cv_.notify_all();
}

}  // namespace phr::xlat
