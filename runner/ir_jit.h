// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: translated code compiled from LLVM IR at run time (ir_jit.cpp, PRV_IR builds only).
#pragma once
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "rt.h"

namespace ppc
{
// A translated function's body: the guest addresses [lo, hi) belong to function `func` (one of its ranges)
struct IrBody
{
  u32 func, lo, hi;
};

// IR modules made while loading (the translator run in memory) instead of files in a directory
class IrSource
{
public:
  virtual ~IrSource() = default;
  // From the first module again: IrLoad calls it at the start of every load pass (a pass can repeat, see cache)
  // modules false: the load has the objects of all of them already (IrOptions::listed). Make only what else the source gives its
  // owner; Next then returns false once that is done.
  virtual void Restart(bool modules) = 0;
  // The next module in order; false at the end, with err set if the modules could not all be made. Called
  // by the load's threads one at a time (under a lock); may block until the module exists.
  virtual bool Next(std::string& name, std::string& text, std::string& err) = 0;
};

struct IrOptions
{
  std::string dir;      // tools/recomp/ppc2ll.py output (part_NNN.ll); not used with source
  IrSource* source = nullptr;  // the modules, if not from dir
  std::string source_id;       // with source: names its cache subdirectory (UTF-8; instead of the hash of dir)
  std::string bitcode;  // instruction semantics (build\ir\ir_ops.bc)
  const void* bitcode_data = nullptr;  // the same from memory, instead of the file (the Android app holds it)
  size_t bitcode_size = 0;
  std::string passes = "default<O2>";
  int codegen = 2;               // codegen optimization level 0-3 (0: fast instruction selection, register allocation)
  unsigned threads = 0;          // 0: all cores
  bool compile_only = false;     // measure only: no JIT link, empty table
  std::string save_objects;      // directory: write each module's object file there (inspection; game code)
  std::string triple;            // override the bitcode's target (compile-only measurements)
  std::string cpu, features;     // default: the host's (another target: generic)
  // x86-64: large is needed to run in the JIT (the code lands anywhere); small = what a code cache near its callees
  // gets. ARM64: small runs too, LLVM's linker there (JITLink) adds call stubs and keeps an object's sections together.
#if defined(__aarch64__)
  bool large_code_model = false;
#else
  bool large_code_model = true;
#endif
  // out (optional): every translated function's body as address ranges (ppc2ll's !phr.body), sorted by lo
  std::vector<IrBody>* bodies = nullptr;
  // Object cache (empty: none): one file per module, named by a hash of everything that goes into its object
  // (the module's IR, the semantics bitcode, passes, codegen level, target, CPU and features, LLVM version).
  // A hit skips parsing, optimizing and code generation; a miss compiles and writes the file. Holds game code:
  // keep it in the user's own folder, never publish it. Files go in a subdirectory per IR directory
  // (`ir-<hash of its path>`, or `src-<source_id>`); after a successful load, the files there that this load did not use are
  // deleted. Unusable directory: the load goes on without a cache. Cached objects that fail to link are
  // deleted and compiled again. Paths here and in dir / bitcode / save_objects are UTF-8.
  std::string cache;
  // Fill the cache only (compiling ahead): no JIT link, an empty table, and each object is freed once its file is there.
  // Fails if the cache cannot be used or a file cannot be written (storage full): the work would be lost.
  // Code loaded before stays loaded, whatever happens.
  bool cache_only = false;
  // With cache (optional): names everything that goes into this load, so that the same id means the same objects. A load that
  // leaves the cache complete writes it there, and IrCached can tell without making the modules.
  std::string cache_id;
  // With source and cache_id: if the last complete load was this one (same id, device, semantics and compiler settings), take the
  // objects it listed without making the modules again only to find them (seconds per game). A file that is missing or bad:
  // the modules are made after all. False: always make them.
  bool listed = true;
  // Called after each module, by the load's threads one at a time: modules done so far, and how many of them were compiled
  // (the others came from the cache)
  std::function<void(size_t done, size_t compiled)> progress;
  // Called before a module that is not in the cache is compiled, by the load's threads one at a time
  std::function<void()> compiling;
  std::string* report = nullptr;  // out (optional): the timing / size / cache summary line
  bool* cache_failed = nullptr;   // out (optional): a cache_only load failed because of the cache (folder, storage), not the code
  // Optional: once true, no further module is started and the load fails ("cancelled") when those in progress are done
  // (they go into the cache). A module can take most of a minute on a phone.
  const std::atomic<bool>* cancel = nullptr;
  // Optional: while true, no further module is started (those in progress finish); the threads wait, then go on
  const std::atomic<bool>* pause = nullptr;
  // The JIT this load links into: a load replaces the code of its own slot only, so code loaded into other slots stays usable
  // (the app keeps each game's code loaded after its first start; their tables stay valid). One slot: one game at a time.
  std::string slot;
};

// Compiles every module (or takes it from the cache) and fills `table` (sorted) with the translated functions.
// Prints timing and size (also to o.report).
// On failure nothing is left loaded in o.slot (its JIT and every object are freed), so the caller may retry.
bool IrLoad(const IrOptions& o, std::vector<AotEntry>& table, std::string& err);

// Compiles one more function (PatchTranslator's module: `name` in `text`) and links it into o.slot, next to the game's code
// loaded there, whose functions it calls. Objects are cached in o.cache/patched (one that does
// not link is deleted and made again). On any thread; compiles beside an IrJob load that runs, and waits for it to link. The
// function lives as long as the slot's code. A name that is linked there already is only looked up.
// False (err): also when nothing is loaded in the slot. The code already running is not touched either way.
bool IrAddFunction(const IrOptions& o, const std::string& name, std::string text, AotFn& fn, std::vector<u32>& resumes,
                   std::string& err);

// A thread with the stack the compiler needs (Android's default is too small for it); the destructor waits for it
class IrThread
{
public:
  explicit IrThread(std::function<void()> body);
  ~IrThread();
  IrThread(const IrThread&) = delete;
  IrThread& operator=(const IrThread&) = delete;
  bool Started() const;

private:
  struct Impl;
  std::unique_ptr<Impl> m;
};

// Frees the code linked into a slot (no table of it may be used any more). With wait false it gives up after 0.1 s and
// returns false while an IrJob load runs (that can take a minute: a caller that must not block tries again later).
bool IrUnload(const std::string& slot, bool wait = true);

// The last complete load into o.cache had o.cache_id and this device's CPU, and its files are all there (by name, not read; the
// load itself checks them). Uses cache, cache_id, cpu, features and source_id / dir only.
bool IrCached(const IrOptions& o);
// The bytes of compiled modules in o.cache that a load with these options can still use: those of an unfinished load, and those
// the last complete load used if it was this version. Files of an older version are not counted (a load deletes them only when it
// is complete, so they take room meanwhile). -1: the folder could not be read. Same options as IrCached.
long long IrCacheReusableBytes(const IrOptions& o);

// IrLoad on a thread of its own, for a caller that must stay able to do something else (leave the app, stop the game).
// One load at a time per process: a job waits until the one before it has finished.
class IrJob
{
public:
  // Starts. bodies, report, cache_failed and cancel of `o` are the job's own; o.source must outlive the job.
  explicit IrJob(IrOptions o);
  ~IrJob();  // cancels and waits for the thread
  IrJob(const IrJob&) = delete;
  IrJob& operator=(const IrJob&) = delete;

  void Cancel();
  bool Cancelled() const;
  bool Wait(std::chrono::milliseconds t);  // true: finished (the results below are set)

  bool ok = false, cache_failed = false;
  std::string err, report;
  std::vector<AotEntry> table;
  std::vector<IrBody> bodies;

private:
  struct Impl;
  std::unique_ptr<Impl> m;
};

// Compile threads that fit in the memory free now (IrOptions::threads): a thread takes ~0.5 GB on top of ~1 GB, measured
// with the front end's modules (notes/2026-12-07-android-build.md). 0 (all cores) where that is not a concern (the PC).
unsigned IrThreadsForMemory();

// Rt::stack_floor for the calling thread (translated code fails "call depth" instead of overflowing the stack)
uintptr_t IrStackFloor();
}  // namespace ppc
