// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: the start screen's music and ambience from the user's disc (Sounds.h)

#include "Core/PrimeRecomp/Sounds.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

#include <fmt/format.h>
#include <zlib.h>

#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/IOFile.h"
#include "DiscIO/DiscExtractor.h"
#include "DiscIO/Filesystem.h"
#include "DiscIO/Volume.h"

namespace PrimeRecomp
{
namespace
{
constexpr u32 VERSION = 1;  // another one: the files are made again
constexpr size_t HEADER_SIZE = 128;
constexpr size_t MAX_STREAM = 32 << 20;  // bytes of one DSP file; the largest used is 2.6 MB

struct Sound
{
  const char* name;
  const char* left;
  const char* right;  // nullptr: one channel
};

// Each design's music and the ambience under it (HomeDesign in the app). Prime 1, NTSC-U Trilogy disc.
constexpr std::array SOUNDS = {
    Sound{"specimen_music", "MP1/Audio/min_mainL.dsp", "MP1/Audio/min_mainR.dsp"},  // Phazon Mines
    Sound{"specimen_ambience", "MP1/Audio/min_x_wind_lp_01L.dsp", "MP1/Audio/min_x_wind_lp_01R.dsp"},
    Sound{"skyward_music", "MP1/Audio/over-ridleyL.dsp", "MP1/Audio/over-ridleyR.dsp"},  // Meta Ridley
    Sound{"skyward_ambience", "MP1/Audio/ice_x_wind_lp_00L.dsp", "MP1/Audio/ice_x_wind_lp_00R.dsp"},
    Sound{"lab_music", "MP1/Audio/pir_isogiL.dsp", "MP1/Audio/pir_isogiR.dsp"},  // Space Pirates
    Sound{"lab_ambience", "MP1/Audio/amb_x_elevator_lp_02.dsp", nullptr},
};

u32 BE32(std::span<const u8> d, size_t at)
{
  return (u32(d[at]) << 24) | (u32(d[at + 1]) << 16) | (u32(d[at + 2]) << 8) | d[at + 3];
}

s16 BE16(std::span<const u8> d, size_t at)
{
  return static_cast<s16>((d[at] << 8) | d[at + 1]);
}

// One channel of Nintendo's DSP ADPCM: a 0x60-byte header, then frames of 8 bytes (a header byte, 14 samples of 4 bits)
struct Stream
{
  u32 samples = 0;
  u32 rate = 0;
  u32 loop_start = 0;  // frames; no loop: the whole stream
  u32 loop_end = 0;    // included
  std::vector<s16> pcm;
};

// A nibble address (the header's loop points): 16 per frame, the first 2 are the frame's header
u32 SampleOf(u32 nibble)
{
  return nibble / 16 * 14 + std::max<u32>(nibble % 16, 2) - 2;
}

std::optional<Stream> Decode(std::span<const u8> file)
{
  if (file.size() < 0x60)
    return std::nullopt;
  Stream s;
  s.samples = BE32(file, 0);
  const u32 nibbles = BE32(file, 4);
  s.rate = BE32(file, 8);
  const bool loops = (file[0xc] << 8 | file[0xd]) != 0;
  const u32 format = file[0xe] << 8 | file[0xf];
  const std::span<const u8> data = file.subspan(0x60);
  // (the last frame ends with its last sample: the files stop there)
  const u64 last = u64(s.samples) - 1;
  const u64 needed = last / 14 * 8 + 1 + last % 14 / 2 + 1;
  if (format != 0 || s.samples == 0 || s.rate < 8000 || s.rate > 48000 || needed > data.size() ||
      u64(nibbles) > data.size() * 2 + 16)
    return std::nullopt;
  s.loop_start = loops ? SampleOf(BE32(file, 0x10)) : 0;
  s.loop_end = loops ? std::min(SampleOf(BE32(file, 0x14)), s.samples - 1) : s.samples - 1;
  if (s.loop_start > s.loop_end)
    return std::nullopt;

  std::array<s16, 16> coef;
  for (size_t i = 0; i < coef.size(); i++)
    coef[i] = BE16(file, 0x1c + 2 * i);
  s32 hist1 = BE16(file, 0x40), hist2 = BE16(file, 0x42);
  s.pcm.resize(s.samples);
  for (u32 n = 0; n < s.samples; n++)
  {
    const size_t frame = n / 14 * 8;
    const u32 in_frame = n % 14;
    const u8 head = data[frame];
    const s32 scale = 1 << (head & 0xf);
    const size_t pair = (head >> 4) & 7;
    const u8 byte = data[frame + 1 + in_frame / 2];
    s32 nibble = (in_frame % 2 == 0) ? byte >> 4 : byte & 0xf;
    if (nibble >= 8)
      nibble -= 16;
    // (64 bits: damaged data must not overflow)
    const s64 sum = (s64(nibble) * scale << 11) + 1024 + s64(coef[2 * pair]) * hist1 + s64(coef[2 * pair + 1]) * hist2;
    const s32 v = static_cast<s32>(std::clamp<s64>(sum >> 11, -32768, 32767));
    s.pcm[n] = static_cast<s16>(v);
    hist2 = hist1;
    hist1 = v;
  }
  return s;
}

std::optional<std::vector<u8>> ReadDiscFile(const DiscIO::Volume& volume, const DiscIO::Partition& partition, const char* path)
{
  const DiscIO::FileSystem* fs = volume.GetFileSystem(partition);
  if (!fs)
    return std::nullopt;
  const std::unique_ptr<DiscIO::FileInfo> info = fs->FindFileInfo(path);
  if (!info || info->IsDirectory() || info->GetSize() > MAX_STREAM)
    return std::nullopt;
  std::vector<u8> out(info->GetSize());
  if (DiscIO::ReadFile(volume, partition, info.get(), out.data(), out.size(), 0) != out.size())
    return std::nullopt;
  return out;
}

void Put32(std::vector<u8>& out, size_t at, u32 v)
{
  for (int i = 0; i < 4; i++)
    out[at + i] = static_cast<u8>(v >> (8 * i));
}

void Put16(std::vector<u8>& out, size_t at, u16 v)
{
  out[at] = static_cast<u8>(v);
  out[at + 1] = static_cast<u8>(v >> 8);
}

u32 Checksum(std::span<const u8> samples)
{
  uLong crc = crc32(0, nullptr, 0);
  for (size_t at = 0; at < samples.size();)
  {
    const uInt part = static_cast<uInt>(std::min<size_t>(samples.size() - at, 1 << 30));
    crc = crc32(crc, samples.data() + at, part);
    at += part;
  }
  return static_cast<u32>(crc);
}

// The WAVE file of Sounds.h from one or two decoded channels
std::vector<u8> Build(const std::vector<const Stream*>& channels)
{
  const Stream& first = *channels[0];
  const u32 count = static_cast<u32>(channels.size());
  const size_t bytes = size_t(first.samples) * count * 2;
  std::vector<u8> out(HEADER_SIZE + bytes);
  std::memcpy(&out[0], "RIFF", 4);
  Put32(out, 4, static_cast<u32>(out.size() - 8));
  std::memcpy(&out[8], "WAVEfmt ", 8);
  Put32(out, 16, 16);
  Put16(out, 20, 1);
  Put16(out, 22, static_cast<u16>(count));
  Put32(out, 24, first.rate);
  Put32(out, 28, first.rate * count * 2);
  Put16(out, 32, static_cast<u16>(count * 2));
  Put16(out, 34, 16);
  std::memcpy(&out[36], "smpl", 4);
  Put32(out, 40, 60);
  Put32(out, 52, 1000000000u / first.rate);
  Put32(out, 56, 60);
  Put32(out, 72, 1);
  Put32(out, 88, first.loop_start);
  Put32(out, 92, first.loop_end);
  std::memcpy(&out[104], "phrs", 4);
  Put32(out, 108, 8);
  Put32(out, 112, VERSION);
  std::memcpy(&out[120], "data", 4);
  Put32(out, 124, static_cast<u32>(bytes));
  size_t at = HEADER_SIZE;
  for (u32 n = 0; n < first.samples; n++)
  {
    for (const Stream* c : channels)
    {
      Put16(out, at, static_cast<u16>(c->pcm[n]));
      at += 2;
    }
  }
  Put32(out, 116, Checksum(std::span<const u8>(out).subspan(HEADER_SIZE)));
  return out;
}

u32 Get32(std::span<const u8> d, size_t at)
{
  return d[at] | (u32(d[at + 1]) << 8) | (u32(d[at + 2]) << 16) | (u32(d[at + 3]) << 24);
}

// The header and the size only (each start of the app: reading 28 MB would hold up the screen). A file with the right name was
// complete when it got it (written under another name first); soundcheck.py checks the CRC.
bool IsComplete(const std::string& path)
{
  File::IOFile file(path, "rb");
  const u64 size = file ? file.GetSize() : 0;
  if (size <= HEADER_SIZE || size > 4 * u64(MAX_STREAM) * 2)
    return false;
  std::array<u8, HEADER_SIZE> head;
  if (!file.ReadBytes(head.data(), head.size()))
    return false;
  return std::memcmp(&head[0], "RIFF", 4) == 0 && std::memcmp(&head[104], "phrs", 4) == 0 &&
         std::memcmp(&head[120], "data", 4) == 0 && Get32(head, 112) == VERSION && Get32(head, 124) == size - HEADER_SIZE &&
         Get32(head, 4) == size - 8;
}

// The decoded sound, or empty (what: why)
std::vector<u8> Make(const Sound& sound, const DiscIO::Volume& volume, const DiscIO::Partition& partition, std::string* what)
{
  std::vector<Stream> streams;
  for (const char* path : {sound.left, sound.right})
  {
    if (!path)
      continue;
    const std::optional<std::vector<u8>> file = ReadDiscFile(volume, partition, path);
    std::optional<Stream> s = file ? Decode(*file) : std::nullopt;
    if (!s)
    {
      *what = fmt::format("{}: {}", sound.name, path);
      return {};
    }
    streams.push_back(std::move(*s));
  }
  if (streams.size() == 2 &&
      (streams[0].samples != streams[1].samples || streams[0].rate != streams[1].rate ||
       streams[0].loop_start != streams[1].loop_start || streams[0].loop_end != streams[1].loop_end))
  {
    *what = fmt::format("{}: the channels differ", sound.name);
    return {};
  }
  std::vector<const Stream*> channels;
  for (const Stream& s : streams)
    channels.push_back(&s);
  return Build(channels);
}
}  // namespace

std::string GetSoundDirectory()
{
#ifdef ANDROID
  return File::GetUserPath(D_USER_IDX) + "PrimeRecomp/sounds/";
#else
  return File::GetUserPath(D_CACHE_IDX) + "PrimeRecomp/sounds/";
#endif
}

SoundResult PrepareSounds(const std::string& game_path, const std::string& directory, std::string* what)
{
  static std::mutex s_mutex;
  std::lock_guard lock(s_mutex);

  const auto path_of = [&](const Sound& s) { return directory + s.name + ".wav"; };
  std::vector<const Sound*> missing;
  for (const Sound& s : SOUNDS)
  {
    if (!IsComplete(path_of(s)))
      missing.push_back(&s);
  }
  if (missing.empty())
  {
    *what = "all there";
    return SoundResult::Ready;
  }

  const std::unique_ptr<DiscIO::Volume> volume = DiscIO::CreateVolume(game_path);
  if (!volume)
  {
    *what = "not a disc image";
    return SoundResult::NotTrilogy;
  }
  const DiscIO::Partition partition = volume->GetGamePartition();
  if (const std::string id = volume->GetGameID(partition); id != "R3ME01")
  {
    *what = "another game: " + id;
    return SoundResult::NotTrilogy;
  }
  if (!File::CreateFullPath(directory))
  {
    *what = "cannot create " + directory;
    return SoundResult::WriteError;
  }

  size_t made = 0, bytes = 0;
  std::string unreadable;
  for (const Sound* s : missing)
  {
    // one that cannot be read does not keep the others away
    std::string part;
    const std::vector<u8> data = Make(*s, *volume, partition, &part);
    if (data.empty())
    {
      unreadable += (unreadable.empty() ? "" : ", ") + part;
      continue;
    }
    // under another name first, so that a file with the right name is complete
    const std::string path = path_of(*s), temporary = path + ".tmp";
    File::IOFile file(temporary, "wb");
    const bool written = file && file.WriteBytes(data.data(), data.size());
    if (!file.Close() || !written || !File::Rename(temporary, path))
    {
      File::Delete(temporary, File::IfAbsentBehavior::NoConsoleWarning);
      *what = "cannot write " + path;
      return SoundResult::WriteError;
    }
    made++;
    bytes += data.size();
  }
  *what = fmt::format("{} made, {} KB", made, bytes / 1024);
  if (unreadable.empty())
    return SoundResult::Ready;
  *what += "; cannot read " + unreadable;
  return SoundResult::ReadError;
}
}  // namespace PrimeRecomp
