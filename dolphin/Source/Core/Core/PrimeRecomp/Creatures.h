// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: the creatures of the app's screens, read from the user's own disc (Metroid Prime 1's PAKs). The app ships without any
// game artwork: this writes one file per creature into the app's own storage, once, and the screens draw from those.
#pragma once

#include <string>

namespace PrimeRecomp
{
enum class CreatureResult
{
  Ready,       // all files are there (made now, or before)
  NotTrilogy,  // not Metroid Prime Trilogy NTSC-U (R3ME01), or not a disc
  ReadError,   // at least one creature could not be read from the disc; the files of the others are there
  WriteError,  // the files could not be written (storage full)
};

// Where the app keeps the files; not in backups, like the compiled code next to it
std::string GetCreatureDirectory();

// Makes the files that are missing, incomplete or of another version. Blocks; any thread. what: one line for the log
CreatureResult PrepareCreatures(const std::string& game_path, const std::string& directory, std::string* what);

// The file <name>.phrm: little endian, 4-byte units; text: u32 length, bytes, zeros up to a multiple of 4.
//   "PHRM", u32 version, u32 file size, u32 CRC-32 of everything after these 16 bytes
//   u32 bones, u32 root (index); per bone: f32[3] rest position
//   u32 samples; each: u32 rate, u32 loop start, u32 loop length (0: no loop), u32 frames, s16 per frame (mono), zeros up to a
//       multiple of 4
//   u32 sounds; each: u32 variants (one is played, chosen by weight); each: u32 sample, f32 weight, f32 volume (0..1), f32 lowest
//       and f32 highest pitch (semitones above the sample's own, a whole number between them at random), f32 delay (seconds)
//   u32 clips; each: text name, f32 seconds, u32 frames, per frame and bone: f32[7] rotation w x y z, position (model space);
//       u32 events (the game's sounds of that clip); each: f32 time (seconds), u32 sound, u32 looped (1: until the clip ends)
//   u32 textures; each: u32 width, u32 height, RGBA bytes, first row = v 0
//   u32 materials; each: u32 flags (16: blended), u32 source factor, u32 destination factor (GX), u32 n, u32[n] textures bound
//       to t0.., text: GLSL function "vec4 surf<material>(vec4 ras)" that uses t0.. (sampler2D), uv0..uv3 and env (vec2)
//   u32 groups; each: u32 material, u32 vertices (triangles); each f32[17]: position 3, normal 3, uv0..uv3, bone 1, bone 2,
//       weight of bone 1
}  // namespace PrimeRecomp
