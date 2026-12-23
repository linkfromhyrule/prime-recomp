// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp, renderer step 5.3: the materials of Metroid Prime 1 and 2 for the pipeline lists, read from the user's own disc
// once ("Preparing the games"). Only what reaches the GPU's registers counts, so the ~16,000 distinct materials of the disc
// come down to a few hundred lines. At each game start the video code turns them into pipelines (VideoCommon/PhrListGen.h,
// GenerateList) with the templates shipped with the app, and the background compile works through them.
#pragma once

#include <string>

namespace PrimeRecomp
{
enum class ShaderMaterialsResult
{
  Ready,       // the file is there (made now, or before)
  NotTrilogy,  // not Metroid Prime Trilogy NTSC-U (R3ME01), or not a disc
  ReadError,   // the game's PAKs could not be read
  WriteError,  // the file could not be written
};

// The file: "M phrmaterials VERSION" then lines "KIND HEX" (KIND: CMDL, MREA or CMDL+MREA; HEX: one material's bytes as on
// the disc, one per distinct register setup and kind set; Prime 2's in Prime 1's form, without its two extra words). One file
// per game (1 or 2). Not in backups.
// Prime 3 needs none: its materials hold no register settings (the game's code makes them), so its list file holds the settings
// themselves, worked out on the PC (tools/shaders/mp3list.py).
constexpr int SHADER_MATERIALS_GAMES = 2;
std::string GetShaderMaterialsPath(int game);

// Makes the file if it is missing or of another version. Blocks for some seconds (reads all of the game's models and areas);
// any thread. what: one line for the log
ShaderMaterialsResult PrepareShaderMaterials(const std::string& game_path, int game, std::string* what);
}  // namespace PrimeRecomp
