// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: the translator as an IR source for ir_jit (ppc::IrSource): finds the functions of a DOL
// (funcs.h, from the DOL and the game's selfile.sel) and translates them (ppc2ll.h) on a background thread while
// IrLoad compiles the modules already made. No files: what the device does at load (step 3 of
// notes/next-cpp-translator.md). The modules are the same text ppc2ll.exe --sel writes, so an object cache keyed
// on the IR text stays valid until the translator's output changes.
#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../ir_jit.h"
#include "rso.h"

namespace phr::xlat {

class TranslateSource : public ppc::IrSource {
 public:
  // dol / sel: the file contents (copied). queue: modules made ahead of the compiler at most (memory: ~3 MB each).
  // rsos: the game's modules, translated after the DOL (rso.h)
  TranslateSource(const uint8_t* dol, size_t dol_size, const uint8_t* sel, size_t sel_size,
                  std::vector<RsoFile> rsos = {}, size_t queue = 32);
  ~TranslateSource() override;
  TranslateSource(const TranslateSource&) = delete;
  TranslateSource& operator=(const TranslateSource&) = delete;

  // Set before the load starts. Called on the translation thread with the number of modules there will be: once the compiler
  // falls behind for the first time (a real compile), or else when the translation ends. Before that with 0, by Restart (a
  // load translates again if cached objects did not link).
  std::function<void(size_t)> on_total;

  // modules false: only links the RSO modules (TakeRsos)
  void Restart(bool modules) override;
  bool Next(std::string& name, std::string& text, std::string& err) override;

  // After a load: "N functions, I instructions (F to the interpreter), K modules, translated in X s (+ W s waiting
  // for the compiler)"; empty before the translation ends
  std::string Summary();
  // After a load: the modules as linked (the table's rows at their link addresses are theirs)
  RsoSet TakeRsos();

 private:
  void Stop();
  void Produce(bool modules);

  std::vector<uint8_t> dol_, sel_;
  std::vector<RsoFile> rso_files_;
  RsoSet rsos_;  // written by the translation thread
  size_t cap_;
  std::thread thread_;
  std::mutex m_;
  std::condition_variable cv_;
  std::deque<std::pair<size_t, std::string>> q_;
  bool done_ = false, stop_ = false;
  std::string err_, summary_;
};

}  // namespace phr::xlat
