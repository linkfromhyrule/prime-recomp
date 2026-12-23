// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: the music and ambience of the app's start screen, read from the user's own disc (Metroid Prime 1's DSP streams). The
// app ships without any game audio: this writes one file per sound into the app's own storage, once, and the start screen plays those.
#pragma once

#include <string>

namespace PrimeRecomp
{
enum class SoundResult
{
  Ready,       // all files are there (made now, or before)
  NotTrilogy,  // not Metroid Prime Trilogy NTSC-U (R3ME01), or not a disc
  ReadError,   // at least one sound could not be read from the disc; the files of the others are there
  WriteError,  // the files could not be written (storage full)
};

// Where the app keeps the files; not in backups, like the compiled code and the creatures next to it
std::string GetSoundDirectory();

// Makes the files that are missing, incomplete or of another version. Blocks; any thread. what: one line for the log
SoundResult PrepareSounds(const std::string& game_path, const std::string& directory, std::string* what);

// The file <name>.wav is an ordinary WAVE file (any player can play it), always laid out like this, little endian:
//    0 "RIFF", u32 size - 8, "WAVE"
//   12 "fmt " 16: u16 1 (PCM), u16 channels (1, 2), u32 rate, u32 bytes per second, u16 bytes per frame, u16 16 (bits)
//   36 "smpl" 60: u32[9]: 0, 0, sample period in ns (at 52), 60 (unity note), 0, 0, 0, 1 (loops, at 72), 0; then the loop:
//      u32 id 0, u32 type 0 (forward), u32 first frame (at 88), u32 last frame, included (at 92), u32 0, u32 0 (endless)
//  104 "phrs" 8: u32 version (at 112), u32 CRC-32 of the samples (at 116)
//  120 "data", u32 bytes; the samples from 128 on: s16, the channels of a frame next to each other
// No loop in the stream: first frame 0, last frame the last one.
}  // namespace PrimeRecomp
