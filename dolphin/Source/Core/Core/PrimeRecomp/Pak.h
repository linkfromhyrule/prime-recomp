// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: Metroid Prime 1's and 2's PAK 3.5 files on the user's disc (shared by Creatures.cpp and ShaderMaterials.cpp;
// Prime 1 packs with zlib, Prime 2 with LZO1X). Every read
// is checked: a damaged disc image gives an error, never a crash.
#pragma once

#include <algorithm>
#include <bit>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <lzo/lzo1x.h>
#include <zlib.h>

#include "Common/CommonTypes.h"
#include "DiscIO/DiscExtractor.h"
#include "DiscIO/Filesystem.h"
#include "DiscIO/Volume.h"

namespace PrimeRecomp::PakFile
{
constexpr u32 MAX_RESOURCE = 16 << 20;

// Big-endian data; a read past the end gives 0 and clears ok
class Reader
{
public:
  explicit Reader(std::span<const u8> data, size_t at = 0) : m_data(data), m_at(at) {}
  bool ok = true;

  size_t At() const { return m_at; }
  size_t Left() const { return m_at < m_data.size() ? m_data.size() - m_at : 0; }
  // whether n items of this size can follow (before a loop or an allocation)
  bool Has(u64 n, u64 size)
  {
    if (n * size > Left())
      ok = false;
    return ok;
  }
  void Skip(u64 n)
  {
    if (Has(n, 1))
      m_at += size_t(n);
  }
  u8 U8() { return Has(1, 1) ? m_data[m_at++] : 0; }
  u16 U16()
  {
    const u32 high = U8();
    return u16(high << 8 | U8());
  }
  s16 S16() { return s16(U16()); }
  u32 U32()
  {
    const u32 high = U16();
    return high << 16 | U16();
  }
  float F32() { return std::bit_cast<float>(U32()); }
  std::span<const u8> Bytes(u64 n)
  {
    if (!Has(n, 1))
      return {};
    const auto bytes = m_data.subspan(m_at, size_t(n));
    m_at += size_t(n);
    return bytes;
  }

private:
  std::span<const u8> m_data;
  size_t m_at;
};

constexpr u32 Type(const char (&name)[5])
{
  return u32(u8(name[0])) << 24 | u32(u8(name[1])) << 16 | u32(u8(name[2])) << 8 | u8(name[3]);
}

// Prime 2's LZO1X data: pieces of up to 0x4000 bytes unpacked, each after a signed 16-bit size (negative: stored as is).
// Empty unless it gives exactly `size` bytes from exactly `in`.
inline std::vector<u8> UnpackLzo(std::span<const u8> in, u32 size)
{
  std::vector<u8> out;
  if (!size || size > MAX_RESOURCE)
    return out;
  out.resize(size);
  Reader r(in);
  size_t at = 0;
  while (at < size)
  {
    const int n = r.S16();
    const std::span<const u8> piece = r.Bytes(u64(n < 0 ? -n : n));
    if (!r.ok || piece.empty())
      return {};
    if (n < 0)
    {
      if (piece.size() > size - at)
        return {};
      std::copy(piece.begin(), piece.end(), out.begin() + at);
      at += piece.size();
      continue;
    }
    lzo_uint got = size - at;
    if (lzo1x_decompress_safe(piece.data(), lzo_uint(piece.size()), out.data() + at, &got, nullptr) != LZO_E_OK || !got)
      return {};
    at += got;
  }
  return out;
}

class Pak
{
public:
  Pak(const DiscIO::Volume& volume, const DiscIO::Partition& partition, const std::string& path)
      : m_volume(volume), m_partition(partition)
  {
    const DiscIO::FileSystem* fs = volume.GetFileSystem(partition);
    if (fs)
      m_file = fs->FindFileInfo(path);
    if (!m_file || m_file->IsDirectory())
      return;
    std::vector<u8> head(size_t(std::min<u64>(m_file->GetSize(), 2 << 20)));
    if (!Read(0, head))
      return;
    Reader r(head);
    if (r.U32() != 0x00030005)
      return;
    r.U32();
    for (u32 n = r.U32(); n && r.ok; n--)  // names
    {
      r.Skip(8);
      r.Skip(r.U32());
    }
    const u32 count = r.U32();
    if (!r.Has(count, 20))
      return;
    for (u32 i = 0; i < count; i++)
    {
      Entry e;
      e.compressed = r.U32() != 0;
      e.type = r.U32();
      const u32 id = r.U32();
      e.size = r.U32();
      e.offset = r.U32();
      m_entries[id] = e;
    }
    m_valid = r.ok;
  }

  bool IsValid() const { return m_valid; }

  std::vector<u32> IdsOf(u32 type) const
  {
    std::vector<u32> out;
    for (const auto& [id, e] : m_entries)
    {
      if (e.type == type)
        out.push_back(id);
    }
    return out;
  }

  // The first n bytes of an uncompressed resource (fewer if it is smaller); empty if not there or not readable
  std::vector<u8> Head(u32 id, u32 type, u32 n) const
  {
    const auto it = m_entries.find(id);
    if (it == m_entries.end() || it->second.type != type || it->second.compressed)
      return {};
    std::vector<u8> out(std::min(n, it->second.size));
    if (!Read(it->second.offset, out))
      return {};
    return out;
  }

  // Empty if it is not there, not of this type or damaged. failed: set if it is there but could not be read or unpacked.
  std::vector<u8> Get(u32 id, u32 type, bool* failed = nullptr) const
  {
    std::vector<u8> out = GetChecked(id, type);
    if (const auto it = m_entries.find(id); failed && out.empty() && it != m_entries.end() && it->second.type == type)
      *failed = true;
    return out;
  }

private:
  std::vector<u8> GetChecked(u32 id, u32 type) const
  {
    const auto it = m_entries.find(id);
    if (it == m_entries.end() || it->second.type != type)
      return {};
    const Entry& e = it->second;
    if (e.size < 4 || e.size > MAX_RESOURCE)
      return {};
    std::vector<u8> raw(e.size);
    if (!Read(e.offset, raw))
      return {};
    if (!e.compressed)
      return raw;
    const u32 size = Reader(raw).U32();
    if (!size || size > MAX_RESOURCE)
      return {};
    // (a zlib stream starts with 0x78; as the first byte of an LZO piece's size that would be 30 KB, more than a piece has)
    if (raw.size() > 4 && raw[4] != 0x78)
      return UnpackLzo(std::span<const u8>(raw).subspan(4), size);
    std::vector<u8> out(size);
    uLongf got = size;
    if (uncompress(out.data(), &got, raw.data() + 4, uLong(raw.size() - 4)) != Z_OK || got != size)
      return {};
    return out;
  }

  struct Entry
  {
    bool compressed;
    u32 type, size, offset;
  };

  bool Read(u64 offset, std::vector<u8>& out) const
  {
    return DiscIO::ReadFile(m_volume, m_partition, m_file.get(), out.data(), out.size(), offset) == out.size();
  }

  const DiscIO::Volume& m_volume;
  const DiscIO::Partition m_partition;
  std::unique_ptr<DiscIO::FileInfo> m_file;
  std::map<u32, Entry> m_entries;
  bool m_valid = false;
};
}  // namespace PrimeRecomp::PakFile
