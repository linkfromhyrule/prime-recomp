// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: see ShaderMaterials.h. Formats as in tools/shaders/matcover.py (the PC tool the list was checked with):
// CMDL material sets are its first sections, an MREA's is its geometry section; a material set is u32 textures, the
// texture ids, u32 materials, their end offsets, then the materials.

#include "Core/PrimeRecomp/ShaderMaterials.h"

#include <map>
#include <mutex>
#include <set>
#include <span>
#include <string_view>
#include <vector>

#include <fmt/format.h>

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/IOFile.h"
#include "Core/PrimeRecomp/Pak.h"
#include "DiscIO/Filesystem.h"
#include "DiscIO/Volume.h"
#include "VideoCommon/PhrListGen.h"

namespace PrimeRecomp
{
namespace
{
using namespace PakFile;

constexpr u32 VERSION = 2;  // another one: the file is made again (2: areas with more than 4096 sections too)
constexpr u32 MAX_SECTIONS = 65536;  // (Prime 1's largest area has 5640)

// The sections of a CMDL / MREA: `count` u32 sizes at `at`, data from the next 32-byte boundary
std::vector<std::span<const u8>> Sections(std::span<const u8> d, u32 count, size_t at)
{
  std::vector<std::span<const u8>> out;
  Reader r(d, at);
  if (count > MAX_SECTIONS || !r.Has(count, 4))
    return out;
  std::vector<u32> sizes(count);
  for (u32& s : sizes)
    s = r.U32();
  size_t off = (at + 4 * size_t(count) + 31) & ~size_t(31);
  for (u32 s : sizes)
  {
    if (off > d.size() || s > d.size() - off)
      return {};
    out.push_back(d.subspan(off, s));
    off += s;
  }
  return out;
}

// The materials of a material set (empty if it does not parse)
std::vector<std::span<const u8>> MaterialSet(std::span<const u8> set)
{
  Reader r(set);
  const u32 textures = r.U32();
  if (!r.Has(textures, 4))
    return {};
  r.Skip(4 * u64(textures));
  const u32 count = r.U32();
  if (!r.Has(count, 4))
    return {};
  std::vector<u32> ends(count);
  for (u32& e : ends)
    e = r.U32();
  const size_t base = r.At();
  std::vector<std::span<const u8>> out;
  u32 start = 0;
  for (u32 e : ends)
  {
    if (!r.ok || e < start || base + e > set.size())
      return {};
    out.push_back(set.subspan(base + start, e - start));
    start = e;
  }
  return out;
}

// The material set of a Prime 2 area (MREA version 0x19): its sections are packed in clusters, each {buffer size, unpacked size,
// packed size (0: stored), sections}, the packed data ending on a 32-byte boundary. Empty if it does not read.
std::vector<u8> EchoesAreaMaterials(std::span<const u8> d)
{
  Reader r(d);
  if (r.U32() != 0xDEADBEEF || r.U32() != 0x19)
    return {};
  r.Skip(0x40 - r.At());
  const u32 count = r.U32(), geometry = r.U32();
  r.Skip(0x70 - r.At());
  const u32 clusters = r.U32();
  r.Skip(0x80 - r.At());
  if (count > MAX_SECTIONS || geometry >= count || clusters > count || !r.Has(count, 4))
    return {};
  std::vector<u32> sizes(count);
  for (u32& s : sizes)
    s = r.U32();
  const auto align = [&r] { r.Skip((32 - r.At() % 32) % 32); };
  align();
  Reader info = r;
  r.Skip(16 * u64(clusters));
  align();
  u32 first = 0;  // of this cluster's sections
  for (u32 i = 0; i < clusters && r.ok; i++)
  {
    info.U32();
    const u32 size = info.U32(), packed = info.U32(), sections = info.U32();
    if (!info.ok || sections > count - first)
      return {};
    if (packed)
      r.Skip((32 - packed % 32) % 32);
    const std::span<const u8> bytes = r.Bytes(packed ? packed : size);
    if (!r.ok)
      return {};
    if (geometry >= first + sections)
    {
      first += sections;
      continue;
    }
    u64 at = 0;
    for (u32 s = first; s < geometry; s++)
      at += sizes[s];
    const std::vector<u8> data = packed ? UnpackLzo(bytes, size) : std::vector<u8>(bytes.begin(), bytes.end());
    if (at + sizes[geometry] > data.size())
      return {};
    return {data.begin() + size_t(at), data.begin() + size_t(at + sizes[geometry])};
  }
  return {};
}

std::string Hex(std::span<const u8> b)
{
  std::string out;
  out.reserve(2 * b.size());
  for (u8 c : b)
    out += fmt::format("{:02x}", c);
  return out;
}

bool IsCurrent(const std::string& path)
{
  File::IOFile f(path, "rb");
  char line[64] = {};
  if (!f || !std::fgets(line, sizeof(line), f.GetHandle()))
    return false;
  return std::string_view(line) == fmt::format("M phrmaterials {}\n", VERSION);
}
}  // namespace

std::string GetShaderMaterialsPath(int game)
{
#ifdef ANDROID
  return File::GetUserPath(D_USER_IDX) + fmt::format("PrimeRecomp/shaders/mp{}_materials.txt", game);
#else
  return File::GetUserPath(D_CACHE_IDX) + fmt::format("PrimeRecomp/shaders/mp{}_materials.txt", game);
#endif
}

ShaderMaterialsResult PrepareShaderMaterials(const std::string& game_path, int game, std::string* what)
{
  const std::string path = GetShaderMaterialsPath(game);
  const std::string folder = fmt::format("MP{}", game);
  static std::mutex s_mutex;
  std::lock_guard lock(s_mutex);
  if (IsCurrent(path))
  {
    *what = "there";
    return ShaderMaterialsResult::Ready;
  }
  const std::unique_ptr<DiscIO::Volume> volume = DiscIO::CreateVolume(game_path);
  if (!volume)
  {
    *what = "not a disc image";
    return ShaderMaterialsResult::NotTrilogy;
  }
  const DiscIO::Partition partition = volume->GetGamePartition();
  if (const std::string id = volume->GetGameID(partition); id != "R3ME01")
  {
    *what = "another game: " + id;
    return ShaderMaterialsResult::NotTrilogy;
  }
  const DiscIO::FileSystem* fs = volume->GetFileSystem(partition);
  const std::unique_ptr<DiscIO::FileInfo> dir = fs ? fs->FindFileInfo(folder) : nullptr;
  if (!dir || !dir->IsDirectory())
  {
    *what = "no " + folder + " folder";
    return ShaderMaterialsResult::ReadError;
  }

  // signature -> (one material's bytes, the kinds it occurs in)
  std::map<std::string, std::pair<std::vector<u8>, std::set<std::string>>> setups;
  u32 paks = 0, resources = 0, unreadable = 0, materials = 0, unparsed = 0;
  for (const DiscIO::FileInfo& file : *dir)
  {
    const std::string name = file.GetName();
    if (file.IsDirectory() || name.size() < 4 || name.substr(name.size() - 4) != ".pak")
      continue;
    const Pak pak(*volume, partition, folder + "/" + name);
    // A failed read (the SD card or the access to the file went away) must not leave a short file that counts as complete:
    // no file then, and the next start of the app tries again.
    if (!pak.IsValid())
    {
      *what = "cannot read " + folder + "/" + name;
      return ShaderMaterialsResult::ReadError;
    }
    paks++;
    for (const char* kind : {"CMDL", "MREA"})
    {
      const u32 type = Type(kind[0] == 'C' ? "CMDL" : "MREA");
      for (const u32 id : pak.IdsOf(type))
      {
        bool failed = false;
        const std::vector<u8> data = pak.Get(id, type, &failed);
        if (failed)
        {
          *what = fmt::format("cannot read {} {:08x} of {}/{}", kind, id, folder, name);
          return ShaderMaterialsResult::ReadError;
        }
        std::vector<std::span<const u8>> sets;
        std::vector<u8> area_materials;  // what sets points into, if unpacked here
        Reader r(data);
        if (type == Type("CMDL"))
        {
          r.Skip(36);
          const u32 count = r.U32(), set_count = r.U32();
          auto sections = Sections(data, count, 44);
          if (r.ok && set_count <= sections.size())
            sets.assign(sections.begin(), sections.begin() + set_count);
        }
        else if (game == 2)
        {
          area_materials = EchoesAreaMaterials(data);
          if (!area_materials.empty())
            sets.push_back(area_materials);
        }
        else
        {
          r.Skip(0x3C);
          const u32 count = r.U32(), geometry = r.U32();
          auto sections = Sections(data, count, 0x60);
          if (r.ok && geometry < sections.size())
            sets.push_back(sections[geometry]);
        }
        if (sets.empty())
        {
          unreadable++;
          continue;
        }
        resources++;
        for (const auto set : sets)
        {
          for (const auto m : MaterialSet(set))
          {
            materials++;
            PhrListGen::Material parsed;
            if (!PhrListGen::ParseMaterial(m.data(), m.size(), &parsed, game))
            {
              unparsed++;
              continue;
            }
            auto& entry = setups[PhrListGen::Signature(parsed)];
            if (entry.first.empty())
            {
              entry.first.assign(m.begin(), m.end());
              if (game == 2)  // the two extra words, after flags, textures and vertex attribute flags (ParseMaterial checked them)
              {
                const auto extra = entry.first.begin() + 8 + 4 * Reader(m, 4).U32() + 4;
                entry.first.erase(extra, extra + 8);
              }
            }
            entry.second.insert(kind);
          }
        }
      }
    }
  }
  if (setups.empty())
  {
    *what = fmt::format("no materials read ({} PAKs, {} resources without materials)", paks, unreadable);
    return ShaderMaterialsResult::ReadError;
  }

  std::string text = fmt::format("M phrmaterials {}\n", VERSION);
  for (const auto& [sig, entry] : setups)
  {
    std::string kinds;
    for (const std::string& k : entry.second)
      kinds += (kinds.empty() ? "" : "+") + k;
    text += kinds + " " + Hex(entry.first) + "\n";
  }
  const std::string temporary = path + ".tmp";
  if (!File::CreateFullPath(path) || !File::WriteStringToFile(temporary, text) || !File::Rename(temporary, path))
  {
    File::Delete(temporary, File::IfAbsentBehavior::NoConsoleWarning);
    *what = "cannot write " + path;
    return ShaderMaterialsResult::WriteError;
  }
  *what = fmt::format("{} register setups from {} materials ({} not parsed) in {} models and areas of {} PAKs{}",
                      setups.size(), materials, unparsed, resources, paks,
                      unreadable ? fmt::format(", {} without materials", unreadable) : std::string());
  return ShaderMaterialsResult::Ready;
}
}  // namespace PrimeRecomp
