// SPDX-License-Identifier: GPL-2.0-or-later
//
// Builds the bottom-screen map's data from the player's own Metroid Prime Trilogy disc: one JSON file per world
// (rooms with their map geometry in world space, doors and other map objects) plus index.json, under
// <out_root>/mp1, mp2 and mp3 (the same format as the author's PC extraction scripts).
#pragma once

#include <string>

namespace prime::mapdata
{
// Extracts every game whose <out_root>/mpN/index.json is missing (index.json is written last, so a run that was cut
// short is redone) or that has an "incomplete" file (some worlds could not be read last time). Returns a one-line
// summary for the log; "" when the disc is not the Trilogy. Slow (seconds): call it off the UI and
// emulation threads.
std::string ExtractMissing(const std::string& game_path, const std::string& out_root);
}  // namespace prime::mapdata
