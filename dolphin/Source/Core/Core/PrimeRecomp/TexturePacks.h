// SPDX-License-Identifier: GPL-2.0-or-later
//
// Prime Recomp: installs a texture pack from the archive its author offers (.zip, .7z, or a .7z in parts) into the game's texture
// folder, so that the player neither has to extract it nor to know where its files go. Uses nothing of Dolphin's (tested on the PC
// with tools/texture_packs).

#pragma once

#include <atomic>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "Common/CommonTypes.h"

namespace PrimeRecomp
{
// (TextureImport.kt has the same list)
enum class PackResult
{
  Ok,
  Cancelled,
  // Neither a .zip nor a .7z
  NotAnArchive,
  // It ends too early: a part is missing, or the download is incomplete
  Incomplete,
  Damaged,
  // A password, or a compression method that is not known here
  Unsupported,
  // An archive, but without textures for the game
  NoTextures,
  NoStorage,
  // The files cannot be read (again): a cloud folder's, for example
  ReadError,
  WriteError,
};

struct PackProgress
{
  std::atomic<u64> done = 0;  // bytes, of the extracted textures
  std::atomic<u64> total = 0;
  std::atomic<int> files = 0;  // textures installed
  std::atomic<u64> short_bytes = 0;  // NoStorage: how much more is needed (0: it filled up while writing)
  std::atomic<bool> cancel = false;
};

// Where a file of an archive goes, relative to the game's texture folder (with '/'); empty: nowhere. archive_name: the file's name;
// common: the folder that all textures of the archive are in ("" or with '/' at its end)
std::string PackFileTarget(std::string_view path, std::string_view archive_name, std::string_view common);

// parts: open files (descriptors, which stay the caller's), in order. All or nothing: the files are written to `staging` first (made,
// and removed at the end), then moved into `textures`, where files of the same name are replaced. If the app is ended on the way,
// FinishTexturePack completes it.
PackResult InstallTexturePack(const std::vector<int>& parts, const std::string& archive_name, const std::filesystem::path& textures,
                              const std::filesystem::path& staging, PackProgress* progress, std::string* log);

// At the start of the app, before textures are read or a pack is installed: completes an installation that was ended while its files
// were moved, and removes what an earlier end left in `staging`. False: files could not be moved; it is tried again the next time.
bool FinishTexturePack(const std::filesystem::path& textures, const std::filesystem::path& staging);
}  // namespace PrimeRecomp
