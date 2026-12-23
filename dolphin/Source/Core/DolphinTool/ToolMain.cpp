// Copyright 2021 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include <chrono>
#include <thread>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include <fmt/ostream.h>

#include "Core/PrimeRecomp/AotCore.h"
#include "Core/PrimeRecomp/Creatures.h"
#include "Core/PrimeRecomp/Sounds.h"
#include "DolphinTool/ConvertCommand.h"
#include "DolphinTool/ExtractCommand.h"
#include "DolphinTool/HeaderCommand.h"
#include "DolphinTool/VerifyCommand.h"

#ifdef _WIN32
#include "Common/StringUtil.h"
#endif

// Prime Recomp: creatures DISC_IMAGE DIRECTORY (the app does this itself; here to check the files, design/enemy/creaturecheck.py)
static int Creatures(const std::vector<std::string>& args)
{
  if (args.size() != 2)
  {
    fmt::print(std::cerr, "usage: creatures DISC_IMAGE DIRECTORY\n");
    return EXIT_FAILURE;
  }
  std::string what;
  const PrimeRecomp::CreatureResult result = PrimeRecomp::PrepareCreatures(args[0], args[1] + '/', &what);
  fmt::print(std::cout, "{}: {}\n", static_cast<int>(result), what);
  return result == PrimeRecomp::CreatureResult::Ready ? EXIT_SUCCESS : EXIT_FAILURE;
}

// Prime Recomp: sounds DISC_IMAGE DIRECTORY (the app does this itself; here to check the files)
static int Sounds(const std::vector<std::string>& args)
{
  if (args.size() != 2)
  {
    fmt::print(std::cerr, "usage: sounds DISC_IMAGE DIRECTORY\n");
    return EXIT_FAILURE;
  }
  std::string what;
  const PrimeRecomp::SoundResult result = PrimeRecomp::PrepareSounds(args[0], args[1] + '/', &what);
  fmt::print(std::cout, "{}: {}\n", static_cast<int>(result), what);
  return result == PrimeRecomp::SoundResult::Ready ? EXIT_SUCCESS : EXIT_FAILURE;
}

// Prime Recomp: prepare DISC_IMAGE [SECONDS] (what the app's start screen does; into PHR_CACHE. SECONDS: cancelled after that)
static int Prepare(const std::vector<std::string>& args)
{
  if (args.empty() || args.size() > 2)
  {
    fmt::print(std::cerr, "usage: prepare DISC_IMAGE [SECONDS]\n");
    return EXIT_FAILURE;
  }
  std::atomic<bool> done{false};
  std::thread watch([&] {
    const int limit = args.size() > 1 ? std::atoi(args[1].c_str()) : 0;
    for (int t = 1; !done; t++)
    {
      std::this_thread::sleep_for(std::chrono::seconds(1));
      const PrimeRecomp::LoadProgress p = PrimeRecomp::GetLoadProgress();
      if (t % 5 == 0 && p.game >= 0)
        fmt::print(std::cout, "{} s: game {} {}/{}, all {}/{}, {} s left, waiting {:x}\n", t, p.game, p.game_done, p.game_total, p.done,
                   p.total, p.seconds_left, p.waiting);
      if (t == limit)
        PrimeRecomp::CancelPrepareGames();
    }
  });
  const auto result = PrimeRecomp::PrepareGames(args[0], [](const std::string& line) { fmt::print(std::cout, "{}\n", line); });
  done = true;
  watch.join();
  fmt::print(std::cout, "result {}, showing game {}\n", static_cast<int>(result), PrimeRecomp::GetLoadProgress().game);
  return result == PrimeRecomp::PrepareResult::Ready ? EXIT_SUCCESS : EXIT_FAILURE;
}

static void PrintUsage()
{
  fmt::print(std::cerr, "usage: dolphin-tool COMMAND -h\n"
                        "\n"
                        "commands supported: [convert, verify, header, extract, creatures, sounds, prepare]\n");
}

#ifdef _WIN32
#define main app_main
#endif

int main(int argc, char* argv[])
{
  if (argc < 2)
  {
    PrintUsage();
    return EXIT_FAILURE;
  }

  const std::string_view command_str = argv[1];
  // Take off the program name and command selector before passing arguments down
  const std::vector<std::string> args(argv + 2, argv + argc);

  if (command_str == "convert")
    return DolphinTool::ConvertCommand(args);
  else if (command_str == "verify")
    return DolphinTool::VerifyCommand(args);
  else if (command_str == "header")
    return DolphinTool::HeaderCommand(args);
  else if (command_str == "extract")
    return DolphinTool::Extract(args);
  else if (command_str == "creatures")
    return Creatures(args);
  else if (command_str == "sounds")
    return Sounds(args);
  else if (command_str == "prepare")
    return Prepare(args);
  PrintUsage();
  return EXIT_FAILURE;
}

#ifdef _WIN32
int wmain(int, wchar_t*[], wchar_t*[])
{
  std::vector<std::string> args = Common::CommandLineToUtf8Argv(GetCommandLineW());
  const int argc = static_cast<int>(args.size());
  std::vector<char*> argv(args.size());
  for (size_t i = 0; i < args.size(); ++i)
    argv[i] = args[i].data();

  return main(argc, argv.data());
}

#undef main
#endif
