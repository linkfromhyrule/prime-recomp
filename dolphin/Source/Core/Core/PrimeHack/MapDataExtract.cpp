// SPDX-License-Identifier: GPL-2.0-or-later
//
// Map data for the bottom-screen map, read from the player's own Trilogy disc (see MapDataExtract.h).
// A port of the author's PC extraction scripts. Formats:
// - PAK v3 (Prime 1/2 folders): named-resource table, then resources (compression flag, type, u32 id, size, offset).
//   A compressed resource is u32 size + zlib, or segmented LZO1X ([s16 length][data]..., negative = raw bytes).
// - PAK v2 (Prime 3): STRG/RSHD/DATA sections, 64-bit ids; compressed resources are CMPD blocks (zlib or LZO).
// - MLVL v0x11 (Prime 1) / v0x17 (Prime 2) / v0x19 (Prime 3), MAPW, MAPA v2/v3/v5, STRG v0/v1/v3, SAVW v6.
// Prime 2 keeps light and dark Aether rooms in one MLVL; dark ones ("..._dark" internal name) get "dark": true.

#include "Core/PrimeHack/MapDataExtract.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string_view>
#include <vector>

#include <fmt/format.h>
#include <fmt/ranges.h>
#include <lzo/lzo1x.h>
#include <zlib.h>

#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/StringUtil.h"
#include "DiscIO/Filesystem.h"
#include "DiscIO/Volume.h"

namespace prime::mapdata
{
namespace
{
using Bytes = std::vector<u8>;

// Largest unpacked resource accepted (the biggest map resources are well under 1 MB): sizes come from the disc, so a
// damaged file must not make us allocate gigabytes.
constexpr u64 MAX_RESOURCE = 64 << 20;

constexpr u32 FourCC(const char (&s)[5])
{
  return (u32(u8(s[0])) << 24) | (u32(u8(s[1])) << 16) | (u32(u8(s[2])) << 8) | u8(s[3]);
}

u32 Be32(const Bytes& d, size_t p)
{
  return p + 4 <= d.size() ?
             (u32(d[p]) << 24) | (u32(d[p + 1]) << 16) | (u32(d[p + 2]) << 8) | d[p + 3] :
             0;
}

u64 Be64(const Bytes& d, size_t p)
{
  return (u64(Be32(d, p)) << 32) | Be32(d, p + 4);
}

void AppendUtf8(std::string& out, u32 c)
{
  if (c < 0x80)
  {
    out += char(c);
  }
  else if (c < 0x800)
  {
    out += char(0xC0 | (c >> 6));
    out += char(0x80 | (c & 0x3F));
  }
  else
  {
    out += char(0xE0 | (c >> 12));
    out += char(0x80 | ((c >> 6) & 0x3F));
    out += char(0x80 | (c & 0x3F));
  }
}

// Big-endian reader. Reading past the end yields zeros and clears ok; parsers check ok once at the end.
struct Reader
{
  const Bytes& d;
  size_t p = 0;
  bool ok = true;

  bool Need(size_t n)
  {
    if (p + n <= d.size())
      return true;
    ok = false;
    p = d.size();
    return false;
  }
  u16 U16()
  {
    if (!Need(2))
      return 0;
    const u16 v = u16((d[p] << 8) | d[p + 1]);
    p += 2;
    return v;
  }
  u32 U32()
  {
    if (!Need(4))
      return 0;
    const u32 v = Be32(d, p);
    p += 4;
    return v;
  }
  u64 U64()
  {
    const u64 hi = U32();
    return (hi << 32) | U32();
  }
  double F()
  {
    const u32 b = U32();
    float f;
    std::memcpy(&f, &b, 4);
    return f;
  }
  void Fs(double* out, int n)
  {
    for (int i = 0; i < n; ++i)
      out[i] = F();
  }
  void Skip(size_t n)
  {
    if (Need(n))
      p += n;
  }
  // Zero-terminated Latin-1 string, returned as UTF-8.
  std::string S()
  {
    std::string out;
    while (p < d.size() && d[p] != 0)
      AppendUtf8(out, d[p++]);
    Skip(1);
    return out;
  }
};

// ---- Disc access ----

class Disc
{
public:
  explicit Disc(std::unique_ptr<DiscIO::Volume> volume) : m_volume(std::move(volume))
  {
    m_partition = m_volume->GetGamePartition();
    m_fs = m_volume->GetFileSystem(m_partition);
  }
  bool Valid() const { return m_fs != nullptr; }
  bool Read(u64 offset, u64 length, u8* buffer) const
  {
    return m_volume->Read(offset, length, buffer, m_partition);
  }
  const DiscIO::FileSystem& Fs() const { return *m_fs; }

private:
  std::unique_ptr<DiscIO::Volume> m_volume;
  DiscIO::Partition m_partition;
  const DiscIO::FileSystem* m_fs = nullptr;
};

struct DiscFile
{
  const Disc* disc = nullptr;
  u64 offset = 0;
  u64 size = 0;
  std::string name;

  std::optional<Bytes> Read(u64 pos, u64 length) const
  {
    if (pos > size || length > size - pos)
      return std::nullopt;
    Bytes out(length);
    if (length && !disc->Read(offset + pos, length, out.data()))
      return std::nullopt;
    return out;
  }
};

// ---- Decompression ----

bool Inflate(const u8* src, size_t len, size_t out_size, Bytes& out)
{
  const size_t base = out.size();
  out.resize(base + out_size);
  z_stream z{};
  if (inflateInit(&z) != Z_OK)
    return false;
  z.next_in = const_cast<u8*>(src);
  z.avail_in = static_cast<uInt>(len);
  z.next_out = out.data() + base;
  z.avail_out = static_cast<uInt>(out_size);
  const int r = inflate(&z, Z_FINISH);
  const size_t got = out_size - z.avail_out;
  inflateEnd(&z);
  out.resize(base + got);
  return r == Z_STREAM_END || got == out_size;
}

// Segmented LZO1X: [s16 length][segment]...; a negative length means that many raw bytes. Each segment unpacks to at
// most 0x4000 bytes.
bool SegmentedLzo(const u8* src, size_t len, size_t out_size, Bytes& out)
{
  const size_t end = out.size() + out_size;
  size_t p = 0;
  while (out.size() < end && p + 2 <= len)
  {
    const s16 ln = s16((src[p] << 8) | src[p + 1]);
    p += 2;
    if (ln < 0)
    {
      const size_t n = size_t(-ln);
      if (p + n > len)
        return false;
      out.insert(out.end(), src + p, src + p + n);
      p += n;
    }
    else
    {
      const size_t n = size_t(ln);
      if (p + n > len)
        return false;
      const size_t base = out.size();
      out.resize(base + 0x4000);
      lzo_uint got = 0x4000;
      const int r = lzo1x_decompress_safe(src + p, lzo_uint(n), out.data() + base, &got, nullptr);
      if (r != LZO_E_OK && r != LZO_E_INPUT_NOT_CONSUMED)
        return false;
      out.resize(base + got);
      p += n;
    }
  }
  if (out.size() > end)
    out.resize(end);
  return out.size() == end;
}

// zlib when the data starts like a zlib stream (0x78), otherwise segmented LZO.
bool Unpack(const u8* src, size_t len, size_t out_size, Bytes& out)
{
  if (len > 0 && src[0] == 0x78)
    return Inflate(src, len, out_size, out);
  return SegmentedLzo(src, len, out_size, out);
}

// ---- PAKs ----

struct Resource
{
  bool compressed;
  u32 type;
  u32 size;
  u64 offset;
};

class Pak
{
public:
  // Prime 1/2 (version 3.5).
  static std::optional<Pak> OpenV3(const DiscFile& f)
  {
    // The name and resource tables: 64 KB covers most PAKs; read again up to their end when they run past it.
    auto head = f.Read(0, std::min<u64>(f.size, 0x10000));
    if (!head || head->size() < 12 || Be32(*head, 0) != 0x00030005 || Be32(*head, 4) != 0)
      return std::nullopt;
    const auto tables_end = [&head] {
      Reader r{*head, 8};
      for (u32 n = r.U32(), i = 0; i < n && r.ok; ++i)
      {
        r.Skip(8);
        r.Skip(r.U32());
      }
      const u32 count = r.U32();
      return r.ok ? std::optional<u64>(r.p + u64(20) * count) : std::nullopt;
    };
    for (int tries = 0; tries < 2 && head->size() < f.size; ++tries)
    {
      const auto end = tables_end();  // nullopt: the name table itself runs past the head
      if (end && *end <= head->size())
        break;
      head = f.Read(0, std::min<u64>(f.size, end ? *end : 0x200000));
      if (!head)
        return std::nullopt;
    }
    Pak pak;
    pak.m_file = f;
    Reader r{*head, 8};
    for (u32 n = r.U32(), i = 0; i < n && r.ok; ++i)
    {
      r.Skip(8);
      r.Skip(r.U32());
    }
    for (u32 n = r.U32(), i = 0; i < n && r.ok; ++i)
    {
      const bool comp = r.U32() != 0;
      const u32 type = r.U32();
      const u64 id = r.U32();
      const u32 size = r.U32();
      const u32 off = r.U32();
      pak.Add(id, {comp, type, size, off});
    }
    if (!r.ok)
      return std::nullopt;
    return pak;
  }

  // Prime 3 (version 2: STRG/RSHD/DATA sections).
  static std::optional<Pak> OpenV2(const DiscFile& f)
  {
    const auto head = f.Read(0, std::min<u64>(f.size, 0x80));
    if (!head || head->size() < 0x80 || Be32(*head, 0) != 2 || Be32(*head, 4) != 0x40)
      return std::nullopt;
    Pak pak;
    pak.m_file = f;
    Reader r{*head, 0x40};
    u64 off = 0x80, rshd_off = 0, rshd_size = 0, data_off = 0;
    for (u32 n = r.U32(), i = 0; i < n && i < 8 && r.ok; ++i)
    {
      const u32 name = r.U32();
      const u32 size = r.U32();
      if (name == FourCC("RSHD"))
      {
        rshd_off = off;
        rshd_size = size;
      }
      else if (name == FourCC("DATA"))
      {
        data_off = off;
      }
      off += size;
    }
    const auto rshd = f.Read(rshd_off, rshd_size);
    if (!r.ok || !rshd || !data_off)
      return std::nullopt;
    Reader q{*rshd};
    for (u32 n = q.U32(), i = 0; i < n && q.ok; ++i)
    {
      const bool comp = q.U32() != 0;
      const u32 type = q.U32();
      const u64 id = q.U64();
      const u32 size = q.U32();
      const u32 roff = q.U32();
      pak.Add(id, {comp, type, size, data_off + roff});
    }
    if (!q.ok)
      return std::nullopt;
    pak.m_v2 = true;
    return pak;
  }

  bool Has(u64 id) const { return m_res.count(id) != 0; }

  std::vector<u64> OfType(u32 type) const
  {
    std::vector<u64> out;
    for (u64 id : m_order)
    {
      if (m_res.at(id).type == type)
        out.push_back(id);
    }
    return out;
  }

  std::optional<Bytes> Get(u64 id) const
  {
    const auto it = m_res.find(id);
    if (it == m_res.end())
      return std::nullopt;
    const Resource& res = it->second;
    auto data = m_file.Read(res.offset, res.size);
    if (!data || !res.compressed)
      return data;
    Bytes out;
    if (!m_v2)
    {
      if (data->size() < 4)
        return std::nullopt;
      const u32 dsize = Be32(*data, 0);
      if (dsize > MAX_RESOURCE)
        return std::nullopt;
      out.reserve(dsize);
      if (!Unpack(data->data() + 4, data->size() - 4, dsize, out))
        return std::nullopt;
      return out;
    }
    // CMPD: u32 'CMPD', u32 block count, per block u32 (flags << 24 | compressed size) + u32 size, then the blocks.
    if (Be32(*data, 0) != FourCC("CMPD"))
      return std::nullopt;
    const u32 blocks = Be32(*data, 4);
    if (blocks > (data->size() - 8) / 8)
      return std::nullopt;
    size_t p = 8 + size_t(8) * blocks;
    u64 total = 0;
    for (u32 b = 0; b < blocks; ++b)
    {
      const u32 csize = Be32(*data, 8 + 8 * b) & 0xFFFFFF;
      const u32 dsize = Be32(*data, 12 + 8 * b);
      total += dsize;
      if (p + csize > data->size() || total > MAX_RESOURCE)
        return std::nullopt;
      if (csize == dsize)
        out.insert(out.end(), data->begin() + p, data->begin() + p + csize);
      else if (!Unpack(data->data() + p, csize, dsize, out))
        return std::nullopt;
      p += csize;
    }
    return out;
  }

private:
  void Add(u64 id, Resource res)
  {
    if (m_res.emplace(id, res).second)
      m_order.push_back(id);
  }

  DiscFile m_file;
  bool m_v2 = false;
  std::map<u64, Resource> m_res;
  std::vector<u64> m_order;
};

// ---- Formats ----

struct Area
{
  u64 name_id = 0;
  double xf[12]{};
  double aabb[6]{};
  u64 mrea = 0;
  u64 area_id = 0;
  std::vector<u16> attached;
  std::string iname;
};

struct Mlvl
{
  u64 name_id = 0;
  std::optional<u64> dark_name_id;
  std::vector<Area> areas;
  u64 mapw = 0;
  u64 savw = 0;
  size_t tail = 0;  // Prime 3: offset just after the areas
};

void SkipDocks(Reader& r)
{
  for (u32 n = r.U32(), i = 0; i < n && r.ok; ++i)
  {
    r.Skip(size_t(8) * r.U32());   // connections (area, dock)
    r.Skip(size_t(12) * r.U32());  // points
  }
}

void ReadAreaPlacement(Reader& r, Area& a, bool wide)
{
  a.name_id = wide ? r.U64() : r.U32();
  r.Fs(a.xf, 12);
  r.Fs(a.aabb, 6);
  a.mrea = wide ? r.U64() : r.U32();
  a.area_id = wide ? r.U64() : r.U32();
  for (u32 n = r.U32(), i = 0; i < n && r.ok; ++i)
    a.attached.push_back(r.U16());
}

std::optional<Mlvl> ParseMlvl(const Bytes& d)
{
  Reader r{d};
  if (r.U32() != 0xDEAFBABE)
    return std::nullopt;
  const u32 ver = r.U32();
  Mlvl w;
  if (ver == 0x19)
  {
    w.name_id = r.U64();
    r.U32();
    w.savw = r.U64();
    r.U64();  // skybox
    for (u32 n = r.U32(), i = 0; i < n && r.ok; ++i)
    {
      Area a;
      ReadAreaPlacement(r, a, true);
      SkipDocks(r);
      a.iname = r.S();
      w.areas.push_back(std::move(a));
    }
    w.tail = r.p;
    return r.ok ? std::optional(std::move(w)) : std::nullopt;
  }
  if (ver != 0x11 && ver != 0x17)
    return std::nullopt;
  const bool mp2 = ver == 0x17;
  w.name_id = r.U32();
  if (mp2)
  {
    w.dark_name_id = r.U32();
    r.U32();  // temple key world index
  }
  w.savw = r.U32();
  r.U32();  // skybox
  if (!mp2)
  {
    for (u32 n = r.U32(), i = 0; i < n && r.ok; ++i)
      r.Skip(11);  // memory relays
  }
  const u32 count = r.U32();
  if (!mp2)
    r.U32();  // redundant area count
  for (u32 i = 0; i < count && r.ok; ++i)
  {
    Area a;
    ReadAreaPlacement(r, a, false);
    r.U32();                       // always 0
    r.Skip(size_t(8) * r.U32());   // dependencies (id + type)
    r.Skip(size_t(4) * r.U32());   // dependency offsets
    SkipDocks(r);
    if (mp2)
    {
      for (u32 n = r.U32(), k = 0; k < n && r.ok; ++k)
        r.S();                      // REL module names
      r.Skip(size_t(4) * r.U32());  // REL offsets
      a.iname = r.S();
    }
    w.areas.push_back(std::move(a));
  }
  w.mapw = r.U32();
  return r.ok ? std::optional(std::move(w)) : std::nullopt;
}

std::optional<std::vector<u64>> ParseMapw(const Bytes& d, bool wide)
{
  Reader r{d};
  if (r.U32() != 0xDEADF00D || r.U32() != 1)
    return std::nullopt;
  std::vector<u64> ids;
  for (u32 n = r.U32(), i = 0; i < n && r.ok; ++i)
    ids.push_back(wide ? r.U64() : r.U32());
  return r.ok ? std::optional(std::move(ids)) : std::nullopt;
}

struct MapObj
{
  u32 type, vis, eid;
  double xf[12];
};

struct Mapa
{
  u32 vis = 0;
  std::vector<MapObj> objs;
  std::vector<std::array<double, 3>> verts;
  std::vector<std::array<int, 3>> tris;
  std::vector<std::vector<int>> lines;
  std::vector<std::string> names;  // Prime 3 only
};

bool StripTris(u32 kind, const std::vector<int>& idx, std::vector<std::array<int, 3>>& t)
{
  const size_t n = idx.size();
  if (kind == 0x98)  // GX_TRIANGLESTRIP
  {
    for (size_t i = 0; i + 2 < n; ++i)
    {
      if (i % 2 == 0)
        t.push_back({idx[i], idx[i + 1], idx[i + 2]});
      else
        t.push_back({idx[i + 1], idx[i], idx[i + 2]});
    }
  }
  else if (kind == 0xA0)  // GX_TRIANGLEFAN
  {
    for (size_t i = 1; i + 1 < n; ++i)
      t.push_back({idx[0], idx[i], idx[i + 1]});
  }
  else if (kind == 0x90)  // GX_TRIANGLES
  {
    for (size_t i = 0; i + 2 < n; i += 3)
      t.push_back({idx[i], idx[i + 1], idx[i + 2]});
  }
  else
  {
    return false;
  }
  return true;
}

std::vector<int> ReadIndices(Reader& q)
{
  const u32 cnt = q.U32();
  std::vector<int> idx;
  if (!q.Need(cnt))
    return idx;
  idx.assign(q.d.begin() + q.p, q.d.begin() + q.p + cnt);
  q.Skip(std::min<size_t>((cnt + 3) & ~3u, q.d.size() - q.p));
  return idx;
}

// MAPA v2 (Prime 1), v3 (Prime 2), v5 (Prime 3).
std::optional<Mapa> ParseMapa(const Bytes& d)
{
  Reader r{d};
  if (r.U32() != 0xDEADD00D)
    return std::nullopt;
  const u32 ver = r.U32();
  if (ver != 2 && ver != 3 && ver != 5)
    return std::nullopt;
  Mapa m;
  r.U32();
  m.vis = r.U32();
  r.Skip(24);  // box
  size_t hdr_end;
  u32 nobj, nv, ns;
  if (ver == 5)
  {
    r.Skip(16);
    nobj = r.U32();
    nv = r.U32();
    ns = r.U32();
    const u32 extra = r.U32();  // size of the name block (landing-site names), usually 0
    for (u32 n = r.U32(), i = 0; i < n && r.ok; ++i)
      m.names.push_back(r.S());
    hdr_end = 0x4c;  // primitive/border offsets are relative to this, even with a name block
    r.p = std::min(d.size(), hdr_end + extra);
  }
  else
  {
    if (ver == 3)
      r.Skip(12);
    hdr_end = r.p + 12;
    nobj = r.U32();
    nv = r.U32();
    ns = r.U32();
  }
  for (u32 i = 0; i < nobj && r.ok; ++i)
  {
    MapObj o{};
    o.type = r.U32();
    o.vis = r.U32();
    o.eid = r.U32();
    r.Skip(ver == 5 ? 20 : 4);  // Prime 3: guid + u32
    r.Fs(o.xf, 12);
    r.Skip(16);
    m.objs.push_back(o);
  }
  for (u32 i = 0; i < nv && r.ok; ++i)
  {
    std::array<double, 3> v;
    r.Fs(v.data(), 3);
    m.verts.push_back(v);
  }
  for (u32 s = 0; s < ns && r.ok; ++s)
  {
    r.Skip(24);  // normal, centre
    const u32 ps = r.U32();
    const u32 bs = r.U32();
    Reader q{d, hdr_end + ps};
    for (u32 n = q.U32(), i = 0; i < n && q.ok; ++i)
    {
      const u32 kind = q.U32();
      if (!StripTris(kind, ReadIndices(q), m.tris))
        return std::nullopt;
    }
    Reader b{d, hdr_end + bs};
    for (u32 n = b.U32(), i = 0; i < n && b.ok; ++i)
      m.lines.push_back(ReadIndices(b));
    if (!q.ok || !b.ok)
      return std::nullopt;
  }
  return r.ok ? std::optional(std::move(m)) : std::nullopt;
}

// STRG v0 (Prime 1) / v1 (Prime 2): the first string of the first language (UTF-16BE), or "".
std::string StrgFirst(const Bytes& d)
{
  Reader r{d};
  if (r.U32() != 0x87654321)
    return "";
  const u32 ver = r.U32();
  const u32 nl = r.U32();
  r.U32();  // string count
  if (nl == 0)
    return "";
  size_t q;
  if (ver == 0)
  {
    r.U32();
    const u32 first_off = r.U32();
    r.Skip(size_t(8) * (nl - 1));
    const size_t tp = r.p + first_off;
    q = tp + 4 + Be32(d, tp + 4);
  }
  else if (ver == 1)
  {
    r.U32();
    const u32 first_off = r.U32();
    r.Skip(4 + size_t(12) * (nl - 1));
    r.U32();  // name count
    const u32 nsize = r.U32();
    const size_t tp = r.p + nsize + first_off;
    q = tp + Be32(d, tp);
  }
  else
  {
    return "";
  }
  if (!r.ok)
    return "";
  std::string out;
  for (; q + 2 <= d.size(); q += 2)
  {
    const u32 c = (u32(d[q]) << 8) | d[q + 1];
    if (c == 0)
      break;
    AppendUtf8(out, c >= 0xD800 && c < 0xE000 ? 0xFFFD : c);
  }
  return out;
}

// STRG v3 (Prime 3): the first string of the first language (u32 length + UTF-8), or "".
std::string Strg3First(const Bytes& d)
{
  Reader r{d};
  if (r.U32() != 0x87654321 || r.U32() != 3)
    return "";
  const u32 nl = r.U32();
  const u32 ns = r.U32();
  r.U32();  // name count
  const u32 nsize = r.U32();
  r.Skip(nsize + size_t(4) * nl);  // names, language ids
  const size_t table = r.p;
  const size_t base = table + size_t(nl) * (4 + size_t(4) * ns);
  if (!r.ok || nl == 0 || ns == 0)
    return "";
  const size_t off = base + Be32(d, table + 4);
  const u32 len = Be32(d, off);
  if (off + 4 + len > d.size())
    return "";
  std::string s(d.begin() + off + 4, d.begin() + off + 4 + len);
  while (!s.empty() && s.back() == '\0')
    s.pop_back();
  return s;
}

// Prime 3 MLVL script layers after the areas: u32 area count, per area {u32 layer count, u64 default-on flags},
// u32 name count, the names. Returns area index -> index of its "Ship Landed" layer (the gunship is parked there
// while that layer is on).
std::map<size_t, u32> ShipLayers(const Bytes& d, const Mlvl& w)
{
  std::map<size_t, u32> out;
  const size_t n_areas = w.areas.size();
  for (size_t start = w.tail; start < w.tail + 64; ++start)
  {
    Reader r{d, start};
    if (r.U32() != n_areas || !r.ok)
      continue;
    std::vector<u32> counts;
    u64 total = 0;
    for (size_t i = 0; i < n_areas && r.ok; ++i)
    {
      counts.push_back(r.U32());
      r.U64();
      total += counts.back();
    }
    if (!r.ok || r.U32() != total)
      continue;
    for (size_t ai = 0; ai < n_areas && r.ok; ++ai)
    {
      for (u32 li = 0; li < counts[ai] && r.ok; ++li)
      {
        if (r.S() == "Ship Landed")
          out[ai] = li;
      }
    }
    return out;
  }
  return out;
}

// SAVW v6: editor ids of the third table, which numbers the world's doors and map objects (CMapWorldInfo's 512-bit
// "done" set is indexed by it).
std::vector<u32> SavwObjects(const Bytes& d)
{
  Reader r{d};
  std::vector<u32> ids;
  if (r.U32() != 0xC001D00D || r.U32() != 6)
    return ids;
  r.U32();
  for (int t = 0; t < 3 && r.ok; ++t)
  {
    const u32 n = r.U32();
    if (t == 2)
    {
      for (u32 i = 0; i < n && r.Need(20); ++i)
      {
        ids.push_back(Be32(d, r.p + 16));
        r.p += 20;
      }
    }
    else
    {
      r.Skip(size_t(20) * n);
    }
  }
  return r.ok ? ids : std::vector<u32>{};
}

// ---- JSON ----

void Xform(const double* m, const std::array<double, 3>& v, double* out)
{
  for (int i = 0; i < 3; ++i)
    out[i] = m[i * 4] * v[0] + m[i * 4 + 1] * v[1] + m[i * 4 + 2] * v[2] + m[i * 4 + 3];
}

// A number rounded to `decimals` places, trailing zeros dropped but one decimal kept ("5.0", "12.3", "-0.25").
void Num(std::string& out, double v, int decimals)
{
  std::string s = fmt::format("{:.{}f}", v, decimals);
  while (s.size() > 2 && s.back() == '0' && s[s.size() - 2] != '.')
    s.pop_back();
  out += s;
}

void Str(std::string& out, std::string_view s)
{
  out += '"';
  for (const char ch : s)
  {
    const u8 c = u8(ch);
    if (c == '"' || c == '\\')
    {
      out += '\\';
      out += ch;
    }
    else if (c < 0x20)
    {
      out += fmt::format("\\u{:04x}", c);
    }
    else
    {
      out += ch;
    }
  }
  out += '"';
}

template <class T>
void IntList(std::string& out, const std::vector<T>& v)
{
  out += fmt::format("[{}]", fmt::join(v, ","));
}

void NumList(std::string& out, const double* v, int n, int decimals)
{
  out += '[';
  for (int i = 0; i < n; ++i)
  {
    if (i)
      out += ',';
    Num(out, v[i], decimals);
  }
  out += ']';
}

std::string Hex(u64 id, bool wide)
{
  return wide ? fmt::format("{:016x}", id) : fmt::format("{:08x}", id);
}

struct Names
{
  const Pak& pak;
  bool v3_strings;  // Prime 3 STRG format
  std::map<u64, std::string> cache;

  const std::string& Get(u64 id)
  {
    auto it = cache.find(id);
    if (it != cache.end())
      return it->second;
    std::string s;
    if (const auto d = pak.Get(id))
      s = v3_strings ? Strg3First(*d) : StrgFirst(*d);
    return cache.emplace(id, std::move(s)).first->second;
  }
};

bool EndsWithNoCase(std::string_view s, std::string_view suffix)
{
  return s.size() >= suffix.size() && Common::CaseInsensitiveEquals(s.substr(s.size() - suffix.size()), suffix);
}

// One world's JSON (mp1map.py / mp3map.py build_world). Returns "" when something can't be read.
std::string BuildWorld(const Pak& pak, u64 mlvl_id, Names& names, bool prime3,
                       const std::set<u64>& mapw_ids, std::string* name_out, size_t* areas_out)
{
  const auto d = pak.Get(mlvl_id);
  if (!d)
    return "";
  const auto w = ParseMlvl(*d);
  if (!w)
    return "";
  u64 mapw = w->mapw;
  std::map<size_t, u32> ship_layer;
  if (prime3)
  {
    // The MAPW id follows the areas (the first u64 after them that is a MAPW in this PAK).
    mapw = 0;
    for (size_t p = w->tail; p + 8 <= d->size(); p += 4)
    {
      if (mapw_ids.count(Be64(*d, p)))
      {
        mapw = Be64(*d, p);
        break;
      }
    }
    ship_layer = ShipLayers(*d, *w);
  }
  const auto mapw_data = pak.Get(mapw);
  if (!mapw_data)
    return "";
  const auto mapas = ParseMapw(*mapw_data, prime3);
  if (!mapas || mapas->size() < w->areas.size())
    return "";

  std::string j = "{\"mlvl\":";
  Str(j, Hex(mlvl_id, prime3));
  const std::string world_name = names.Get(w->name_id);
  j += ",\"name\":";
  Str(j, world_name);
  j += ",\"areas\":[";
  for (size_t i = 0; i < w->areas.size(); ++i)
  {
    const Area& a = w->areas[i];
    Mapa m;
    if (pak.Has((*mapas)[i]))
    {
      const auto md = pak.Get((*mapas)[i]);
      auto parsed = md ? ParseMapa(*md) : std::nullopt;
      if (!parsed)
        return "";
      m = std::move(*parsed);
    }
    else if (!prime3)
    {
      return "";
    }
    // (Prime 3 helper areas such as "universalarea" have no map in the PAK: they stay empty.)
    if (i)
      j += ',';
    j += fmt::format("{{\"index\":{},\"area_id\":", i);
    if (prime3)
      Str(j, Hex(a.area_id, true));
    else
      j += std::to_string(a.area_id);
    j += ",\"mrea\":";
    Str(j, Hex(a.mrea, prime3));
    j += ",\"name\":";
    Str(j, names.Get(a.name_id));
    j += ",\"iname\":";
    Str(j, a.iname);
    j += fmt::format(",\"dark\":{}", !prime3 && EndsWithNoCase(a.iname, "_dark") ? "true" : "false");
    j += ",\"aabb\":";
    NumList(j, a.aabb, 6, 2);
    // World-space box: the 8 corners of the room box through the room transform.
    double lo[3] = {1e300, 1e300, 1e300}, hi[3] = {-1e300, -1e300, -1e300};
    for (int c = 0; c < 8; ++c)
    {
      const std::array<double, 3> corner{a.aabb[(c & 1) ? 3 : 0], a.aabb[(c & 2) ? 4 : 1],
                                         a.aabb[(c & 4) ? 5 : 2]};
      double p[3];
      Xform(a.xf, corner, p);
      for (int k = 0; k < 3; ++k)
      {
        lo[k] = std::min(lo[k], p[k]);
        hi[k] = std::max(hi[k], p[k]);
      }
    }
    const double waabb[6] = {lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]};
    j += ",\"waabb\":";
    NumList(j, waabb, 6, 2);
    j += fmt::format(",\"vis\":{},\"attached\":", m.vis);
    IntList(j, a.attached);
    j += ",\"verts\":[";
    for (size_t k = 0; k < m.verts.size(); ++k)
    {
      double p[3];
      Xform(a.xf, m.verts[k], p);
      if (k)
        j += ',';
      NumList(j, p, 3, 2);
    }
    j += "],\"tris\":[";
    for (size_t k = 0; k < m.tris.size(); ++k)
      j += fmt::format("{}[{},{},{}]", k ? "," : "", m.tris[k][0], m.tris[k][1], m.tris[k][2]);
    j += "],\"lines\":[";
    for (size_t k = 0; k < m.lines.size(); ++k)
    {
      if (k)
        j += ',';
      IntList(j, m.lines[k]);
    }
    // Map object transforms are already in world space.
    j += "],\"objs\":[";
    for (size_t k = 0; k < m.objs.size(); ++k)
    {
      const MapObj& o = m.objs[k];
      j += fmt::format("{}{{\"type\":{},\"vis\":{},\"eid\":{},\"xf\":", k ? "," : "", o.type, o.vis, o.eid);
      NumList(j, o.xf, 12, 4);
      j += '}';
    }
    j += ']';
    if (prime3)
    {
      j += ",\"map_names\":[";
      for (size_t k = 0; k < m.names.size(); ++k)
      {
        if (k)
          j += ',';
        Str(j, m.names[k]);
      }
      j += ']';
      if (const auto it = ship_layer.find(i); it != ship_layer.end())
        j += fmt::format(",\"ship_layer\":{}", it->second);
    }
    j += '}';
  }
  j += ']';
  if (w->dark_name_id)
  {
    j += ",\"dark_name\":";
    Str(j, names.Get(*w->dark_name_id));
  }
  if (prime3)
  {
    std::vector<u32> done;
    if (const auto s = pak.Get(w->savw))
      done = SavwObjects(*s);
    j += ",\"done_eids\":";
    IntList(j, done);
  }
  j += '}';
  *name_out = world_name;
  *areas_out = w->areas.size();
  return j;
}

struct IndexEntry
{
  std::string mlvl, name, file;
  size_t areas;
};

std::string IndexJson(const std::vector<IndexEntry>& index)
{
  std::string j = "[";
  for (size_t i = 0; i < index.size(); ++i)
  {
    const IndexEntry& e = index[i];
    j += i ? ",\n {\n  \"mlvl\": " : "\n {\n  \"mlvl\": ";
    Str(j, e.mlvl);
    j += ",\n  \"name\": ";
    Str(j, e.name);
    j += ",\n  \"file\": ";
    Str(j, e.file);
    j += fmt::format(",\n  \"areas\": {}\n }}", e.areas);
  }
  j += "\n]";
  return j;
}

// The PAKs of one game folder, sorted by lower-case name (the PC tools' order).
std::vector<DiscFile> PaksIn(const Disc& disc, std::string_view folder)
{
  std::vector<DiscFile> out;
  const auto dir = disc.Fs().FindFileInfo(folder);
  if (!dir || !dir->IsDirectory())
    return out;
  for (const DiscIO::FileInfo& f : *dir)
  {
    if (!f.IsDirectory() && EndsWithNoCase(f.GetName(), ".pak"))
      out.push_back({&disc, f.GetOffset(), f.GetSize(), f.GetName()});
  }
  std::sort(out.begin(), out.end(), [](const DiscFile& a, const DiscFile& b) {
    return Common::CaseInsensitiveLess{}(a.name, b.name);
  });
  return out;
}

// Marks a game folder whose index.json lacks worlds that could not be read: ExtractMissing tries those again.
constexpr char INCOMPLETE[] = "incomplete";

// Writes one game's worlds into out_dir; returns the number of worlds (0 = nothing usable).
size_t ExtractGame(const Disc& disc, int game, const std::string& out_dir)
{
  const bool prime3 = game == 3;
  std::vector<Pak> paks;
  if (prime3)
  {
    // Worlds.pak alone holds every Prime 3 MLVL, MAPW, MAPA and the name STRGs.
    const auto f = disc.Fs().FindFileInfo("MP3/Worlds.pak");
    if (f && !f->IsDirectory())
    {
      if (auto pak = Pak::OpenV2({&disc, f->GetOffset(), f->GetSize(), f->GetName()}))
        paks.push_back(std::move(*pak));
    }
  }
  else
  {
    for (const DiscFile& f : PaksIn(disc, game == 1 ? "MP1" : "MP2"))
    {
      if (auto pak = Pak::OpenV3(f))
        paks.push_back(std::move(*pak));
    }
  }
  if (!File::CreateFullPath(out_dir))
    return 0;
  std::vector<IndexEntry> index;
  size_t failed = 0;
  for (const Pak& pak : paks)
  {
    Names names{pak, prime3, {}};
    std::set<u64> mapw_ids;
    if (prime3)
    {
      for (u64 id : pak.OfType(FourCC("MAPW")))
        mapw_ids.insert(id);
    }
    for (u64 mlvl : pak.OfType(FourCC("MLVL")))
    {
      std::string name;
      size_t areas = 0;
      const std::string json = BuildWorld(pak, mlvl, names, prime3, mapw_ids, &name, &areas);
      if (json.empty())
      {
        WARN_LOG_FMT(CORE, "PrimeMap extract: world {} of Prime {} could not be read", Hex(mlvl, prime3),
                     game);
        ++failed;
        continue;
      }
      const std::string file = Hex(mlvl, prime3) + ".json";
      if (!File::WriteStringToFile(out_dir + file, json))
        return 0;
      index.push_back({Hex(mlvl, prime3), name, file, areas});
    }
  }
  // index.json last: the map uses the worlds it lists. When some failed, "incomplete" asks for another try later.
  const std::string incomplete = out_dir + INCOMPLETE;
  if (failed)
  {
    if (!File::WriteStringToFile(incomplete, fmt::format("{} worlds not read\n", failed)))
      return 0;
  }
  else if (File::Exists(incomplete) && !File::Delete(incomplete))
  {
    return 0;
  }
  if (index.empty() || !File::WriteStringToFile(out_dir + "index.json", IndexJson(index)))
    return 0;
  return index.size();
}

}  // namespace

std::string ExtractMissing(const std::string& game_path, const std::string& out_root)
{
  auto volume = DiscIO::CreateVolume(game_path);
  if (!volume || volume->GetGameID().rfind("R3M", 0) != 0)
    return "";
  const Disc disc(std::move(volume));
  if (!disc.Valid())
    return "Trilogy disc has no readable file system";
  std::string summary;
  for (int game = 1; game <= 3; ++game)
  {
    const std::string dir = fmt::format("{}/mp{}/", out_root, game);
    if (File::Exists(dir + "index.json") && !File::Exists(dir + INCOMPLETE))
      continue;
    const size_t worlds = ExtractGame(disc, game, dir);
    summary += fmt::format("{}Prime {}: {}", summary.empty() ? "" : ", ", game,
                           worlds ? fmt::format("{} worlds", worlds) : std::string("failed"));
  }
  if (summary.empty())
    summary = "map data already present";
  NOTICE_LOG_FMT(CORE, "PrimeMap extract: {}", summary);
  return summary;
}
}  // namespace prime::mapdata
