// Prime Recomp: installs texture packs with the app's own code (dolphin/.../TexturePacks.cpp), on the PC. usage: see test.py
// texpack install TEXTURES STAGING NAME PART...   prints the result's number, files, bytes, the most memory used (MB) and the log
// texpack finish TEXTURES STAGING   as at the start of the app
// texpack target NAME COMMON PATH...              prints where each path goes
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <io.h>
#define NOMINMAX
#include <windows.h>
#include <psapi.h>

#include "Core/PrimeRecomp/TexturePacks.h"

int main(int argc, char** argv)
{
  using namespace PrimeRecomp;
  if (argc > 4 && !strcmp(argv[1], "target"))
  {
    for (int i = 4; i < argc; i++)
      printf("%s\n", PackFileTarget(argv[i], argv[2], argv[3]).c_str());
    return 0;
  }
  if (argc == 4 && !strcmp(argv[1], "finish"))
    return FinishTexturePack(argv[2], argv[3]) ? 0 : 1;
  if (argc < 6)
    return 99;
  std::vector<int> parts;
  for (int i = 5; i < argc; i++)
    parts.push_back(_open(argv[i], _O_RDONLY | _O_BINARY));
  PackProgress progress;
  std::string log;
  const PackResult r = InstallTexturePack(parts, argv[4], argv[2], argv[3], &progress, &log);
  PROCESS_MEMORY_COUNTERS memory{};
  GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory));
  printf("%d %d %llu %llu %llu\n%s\n", static_cast<int>(r), progress.files.load(), progress.done.load(), progress.total.load(),
         static_cast<unsigned long long>(memory.PeakPagefileUsage >> 20), log.c_str());
  return 0;
}
