// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp: see Creatures.h. Formats as in design/enemy/mp1model.py and liveskin.py (the PC tools this was checked against):
// PAK 3.5, CMDL 2, CSKR, CINF, ANIM format 2, TXTR. Every read is checked: a damaged disc image gives an error, never a crash.

#include "Core/PrimeRecomp/Creatures.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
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
#include "Core/PrimeRecomp/Pak.h"

namespace PrimeRecomp
{
namespace
{
using namespace PakFile;
constexpr u32 VERSION = 4;  // another one: the files are made again (also when a clip is added)
constexpr size_t HEADER_SIZE = 16;

struct ClipId
{
  const char* name;
  u32 anim, events;  // ANIM, its EVNT
};

struct Creature
{
  const char* name;
  const char* pak;
  u32 cmdl, cskr, cinf;
  std::vector<ClipId> clips;
  std::vector<const char*> sound_groups;  // where its sounds are (MP1/AudioGrp.pak), searched in this order
};

// The disc is always the same one, so the resources are addressed by their ids (behind them the game's animation names)
const std::vector<Creature>& GetCreatures()
{
  static const std::vector<Creature> creatures = {
      // Specimen, Field lab
      {"metroid", "MP1/Metroid3.pak", 0x2f976e86, 0x44b8c150, 0x7cab2d4a,
       {
           {"ready", 0xa0beb12b, 0x2962018c},       // B_ready
           {"float", 0x5c3d06c9, 0x679a016f},       // B_floatloopf
           {"intorev", 0xdbabc8e7, 0xbbcb9a6e},     // A_intorev
           {"rev", 0x35e9d01b, 0x0f2e6641},         // A_rev
           {"attack", 0x01da7e4f, 0x631cc002},      // A_attackflightloop
           {"combat", 0x81c4e57e, 0x3242dea3},      // B_combatready
           {"cry", 0x2ce598c9, 0x67ead9f1},         // A_intoattackflightloop: its screech on Play (sounds only)
       },
       {"Metroid"}},
      // Skyward
      {"ridley", "MP1/Metroid4.pak", 0xb2b41738, 0xd99bb8ee, 0x8da53ccf,
       {
           {"left", 0xe90419ca, 0xfe2669ca},   // B_WideLeftTurn
           {"right", 0x1ae41c95, 0x0501c5aa},  // B_WideRightTurn
           {"cry", 0x912ff1ed, 0x5b54f749},    // A_chestattack: its attack cry on Play (sounds only)
       },
       {"Ridley"}},
      // Field lab
      {"pirate", "MP1/Metroid3.pak", 0x7b3904eb, 0x1016ab3d, 0x0c9669bc,
       {
           {"stand", 0x0101e316, 0x71abf2cf},   // B_rready
           {"look", 0xffe46f6f, 0x588cdedb},    // B_look
           {"press", 0x81c93aee, 0xc24d4038},   // B_activate
           {"talk1", 0x6b82cbfa, 0xd87ddfb4},   // B_talk1
           {"talk2", 0x1c1c190a, 0x65b7b37a},   // B_talk2
           {"alert2", 0x6c4a4549, 0x8a12f50c},  // B_alert2
           {"turn", 0xed23e7bf, 0xde4dcb87},    // B_45turnleft
           {"raise", 0x32122a6b, 0x5f2cec87},   // A_intostandshot
           {"shoot", 0x061976de, 0xe413a0d8},   // A_standshot
           {"aim", 0x5528972b, 0x299797aa},     // A_gunloop
       },
       {"SpacePirate", "Sova"}},  // (the shot)
      // Field lab
      {"parasite", "MP1/Metroid1.pak", 0x9558aebf, 0xfe770169, 0x635d11be,
       {
           {"look", 0xa1887e42, 0x1d0deebf},  // B_lookloop
           {"walk", 0xb1cee44e, 0x14abe40e},  // B_walk
           {"run", 0x3a3ad3ad, 0x2d23a3fb},   // B_run
       },
       {"Parasite"}},
  };
  return creatures;
}


class Writer
{
public:
  std::vector<u8> data;

  void Bytes(const void* bytes, size_t n)
  {
    const u8* b = static_cast<const u8*>(bytes);
    data.insert(data.end(), b, b + n);
  }
  // (every platform this is built for is little endian, like the file)
  void U32(u32 v) { Bytes(&v, 4); }
  void F32(double v)
  {
    const float f = float(v);
    Bytes(&f, 4);
  }
  void Text(std::string_view s)
  {
    U32(u32(s.size()));
    Bytes(s.data(), s.size());
    Align();
  }
  void Align() { data.resize((data.size() + 3) & ~size_t(3)); }
};

// ---------------------------------------------------------------------------------------------- the disc


// ---------------------------------------------------------------------------------------------- sounds
// As in design/enemy/mp1sound.py: an animation's EVNT names sound ids; ATBL (the audio PAK's only one) turns them into sound
// effects of a MusyX group (AGSC), whose macro starts a sample (DSP ADPCM) at some note and volume.

struct Event
{
  double time;
  u32 sound;  // top bit: looped
};

// An animation's sound events for character 0 (each creature is the first of its set) or for every character
std::optional<std::vector<Event>> ReadEvents(std::span<const u8> data)
{
  Reader r(data);
  const u32 version = r.U32();
  std::vector<Event> out;
  const auto skip_name = [&] {
    while (r.ok && r.U8() != 0)
    {
    }
  };
  // loop, user, particle events; from version 2 on sound events. Each starts alike, then its own part
  for (u32 kind = 0; kind < (version >= 2 ? 4u : 3u); kind++)
  {
    const u32 n = r.U32();
    if (!r.Has(n, 30))
      return std::nullopt;
    for (u32 i = 0; i < n; i++)
    {
      r.Skip(2);
      skip_name();
      r.Skip(2);
      const float time = r.F32();
      r.Skip(13);  // u32, u32 index, u8, f32 weight
      const s32 character = s32(r.U32());
      r.Skip(4);
      switch (kind)
      {
      case 0:
        r.Skip(1);
        break;
      case 1:
        r.Skip(4);
        skip_name();
        break;
      case 2:
        r.Skip(12);
        skip_name();
        r.Skip(8);
        break;
      default:
      {
        const u32 sound = r.U32();
        r.Skip(8);  // reference amplitude and distance
        if (!(time >= 0 && time < 1000))
          return std::nullopt;
        if (character == -1 || character == 0)
          out.push_back({time, sound});
      }
      }
    }
  }
  if (!r.ok)
    return std::nullopt;
  return out;
}

struct Sample
{
  u32 rate, loop_start, loop_length;  // loop length 0: none
  std::vector<s16> pcm;
};

// One way a sound effect can play; its macro chooses one at random
struct Variant
{
  size_t sample;  // in SoundBank::Samples()
  double weight, volume, low, high, delay;  // low, high: notes above the sample's own (semitones); delay: seconds
};

class SoundBank
{
public:
  SoundBank(const DiscIO::Volume& volume, const DiscIO::Partition& partition) : m_pak(volume, partition, "MP1/AudioGrp.pak")
  {
    const std::vector<u32> tables = m_pak.IdsOf(Type("ATBL"));
    if (!m_pak.IsValid() || tables.size() != 1)
      return;
    const std::vector<u8> table = m_pak.Get(tables[0], Type("ATBL"));
    Reader r(table);
    const u32 n = r.U32();
    if (!r.Has(n, 2))
      return;
    m_table.resize(n);
    for (u16& sfx : m_table)
      sfx = r.U16();
    m_valid = r.ok;
  }

  bool IsValid() const { return m_valid; }
  const std::vector<Sample>& Samples() const { return m_samples; }

  // The variants of an event's sound; empty if it is in none of these groups or plays nothing (then the event is left out).
  // false: a group cannot be read
  bool Resolve(u32 sound, const std::vector<const char*>& groups, std::vector<Variant>* out)
  {
    out->clear();
    const u32 index = sound & 0xffff;
    if (index >= m_table.size() || m_table[index] == 0xffff)
      return true;
    for (const char* name : groups)
    {
      Group* g = GetGroup(name);
      if (!g)
        return false;
      const auto it = g->effects.find(m_table[index]);
      if (it == g->effects.end())
        continue;
      // (empty if it only plays silence or what cannot be found: that event is left out, the creature's others stay)
      Walk(*g, it->second.macro, 1, 1, it->second.note, 0, out);
      return true;
    }
    return true;
  }

private:
  struct Effect
  {
    u16 macro;
    u8 note;
  };
  struct Group
  {
    std::vector<u8> agsc;
    std::span<const u8> pool, project, data, directory;
    std::map<u16, Effect> effects;
    std::map<u16, std::span<const u8>> macros;  // their 8-byte commands
    std::map<u16, size_t> samples;              // id -> index in m_samples, once decoded
  };

  Group* GetGroup(std::string_view name)
  {
    if (const auto it = m_groups.find(std::string(name)); it != m_groups.end())
      return it->second.get();
    for (u32 id : m_pak.IdsOf(Type("AGSC")))
    {
      // two names first: the folder, the group
      const std::vector<u8> head = m_pak.Head(id, Type("AGSC"), 256);
      const auto first = std::find(head.begin(), head.end(), u8(0));
      const auto second = first == head.end() ? head.end() : std::find(first + 1, head.end(), u8(0));
      if (second == head.end() || std::string_view(reinterpret_cast<const char*>(&*(first + 1)), second - first - 1) != name)
        continue;
      auto g = std::make_unique<Group>();
      g->agsc = m_pak.Get(id, Type("AGSC"));
      Reader r(g->agsc, size_t(second - head.begin()) + 1);
      for (std::span<const u8>* part : {&g->pool, &g->project, &g->data, &g->directory})
        *part = r.Bytes(r.U32());
      if (!r.ok || !ReadGroup(*g))
        return nullptr;
      return (m_groups[std::string(name)] = std::move(g)).get();
    }
    return nullptr;
  }

  static bool ReadGroup(Group& g)
  {
    // the project: only its first group is read (every project of this disc has one); a sound effect group (type 1) has its
    // table's offset at 0x1c
    {
      Reader h(g.project);
      h.U32();  // its end
      h.U16();
      const u16 type = h.U16();
      if (type == 1 && g.project.size() >= 0x20)
      {
        Reader t(g.project, Reader(g.project, 0x1c).U32());
        const u16 n = t.U16();
        t.Skip(2);
        if (!t.Has(n, 10))
          return false;
        for (u16 i = 0; i < n; i++)
        {
          const u16 sfx = t.U16();
          const u16 macro = t.U16();
          t.Skip(4);
          g.effects[sfx] = {macro, t.U8()};
          t.Skip(1);
        }
      }
    }
    // the pool: macros (u32 size, u16 id, ...), from the offset at its start
    Reader p(g.pool);
    for (u32 at = p.U32(); at + 8 <= g.pool.size();)
    {
      Reader m(g.pool, at);
      const u32 size = m.U32();
      const u16 id = m.U16();
      if (size == 0 || size == 0xffffffff || size < 8 || size > g.pool.size() - at)
        break;
      g.macros[id] = g.pool.subspan(at + 8, (size - 8) & ~u32(7));
      at += size;
    }
    return !g.effects.empty() && !g.macros.empty();
  }

  // The commands used by these creatures' sounds; others are passed over. A macro or sample that cannot be found adds nothing
  void Walk(Group& g, u16 macro, int depth, double weight, u8 note, double delay, std::vector<Variant>* out)
  {
    const auto it = g.macros.find(macro);
    if (depth > 8 || it == g.macros.end())
      return;
    double volume = 1;
    double low = note, high = note;
    for (size_t at = 0; at + 8 <= it->second.size(); at += 8)
    {
      const std::span<const u8> c = it->second.subspan(at, 8);
      switch (c[3])
      {
      case 0x00:  // end
      case 0x01:  // stop
        return;
      case 0x07:  // wait (ms; 0xffff: until let go)
      {
        const u32 ms = u32(c[4]) << 8 | c[5];
        if (ms == 0xffff)
          return;
        delay += ms / 1000.0 * (c[1] ? .5 : 1);  // (with c[1] a random wait up to that: its average)
        break;
      }
      case 0x0d:  // volume
        volume = c[2] / 127.0;
        break;
      case 0x13:  // to another macro now and then
      {
        const double p = c[2] / 256.0;
        Walk(g, u16(c[0] << 8 | c[1]), depth + 1, weight * p, note, delay, out);
        weight *= 1 - p;
        break;
      }
      case 0x17:  // a note at random between two
        low = std::min(c[0], c[2]);
        high = std::max(c[0], c[2]);
        break;
      case 0x10:  // the sample
      {
        const auto sample = GetSample(g, u16(c[1] << 8 | c[2]));
        if (sample && weight > 0 && volume > 0)  // (some sounds are silent in the Trilogy: a placeholder sample at volume 0)
          out->push_back({sample->first, weight, volume, low - sample->second, high - sample->second, delay});
        return;
      }
      default:
        break;
      }
    }
  }

  // Index in m_samples and the sample's own note
  std::optional<std::pair<size_t, u8>> GetSample(Group& g, u16 id)
  {
    // the directory: 32-byte entries, ended by id 0xffff
    for (Reader r(g.directory); r.Left() >= 32;)
    {
      const u16 sid = r.U16();
      if (sid == 0xffff)
        break;
      if (sid != id)
      {
        r.Skip(30);
        continue;
      }
      r.Skip(2);
      const u32 offset = r.U32();
      r.Skip(4);
      const u8 note = r.U8();
      r.Skip(1);
      const u16 rate = r.U16();
      const u32 count = r.U32();
      const u32 loop_start = r.U32(), loop_length = r.U32();
      const u32 parameters = r.U32();
      const u32 frames = count & 0xffffff;
      if (const auto it = g.samples.find(id); it != g.samples.end())
        return std::pair{it->second, note};
      // DSP ADPCM: 8-byte frames of 14 samples; coefficients after 8 bytes of the parameters
      Reader q(g.directory, size_t(parameters) + 8);
      std::array<s16, 16> coef;
      for (s16& k : coef)
        k = q.S16();
      if (!q.ok || count >> 24 != 0 || rate < 4000 || rate > 48000 || frames == 0 || frames > 30 * 48000 ||
          (loop_length && (loop_start >= frames || loop_length > frames - loop_start)))
        return std::nullopt;
      Reader in(g.data, offset);
      Sample s{rate, loop_start, loop_length, {}};
      s.pcm.reserve(frames);
      s32 h1 = 0, h2 = 0;
      while (s.pcm.size() < frames && in.ok)
      {
        const u8 head = in.U8();
        const s32 scale = 1 << (head & 15);
        const size_t k = (head >> 4) & 7;
        const std::span<const u8> bytes = in.Bytes(7);
        for (size_t n = 0; n < 14 && s.pcm.size() < frames && in.ok; n++)
        {
          s32 nibble = n % 2 ? bytes[n / 2] & 15 : bytes[n / 2] >> 4;
          if (nibble >= 8)
            nibble -= 16;
          const s32 v = std::clamp((((nibble * scale) << 11) + coef[k * 2] * h1 + coef[k * 2 + 1] * h2 + 1024) >> 11, -32768, 32767);
          s.pcm.push_back(s16(v));
          h2 = h1;
          h1 = v;
        }
      }
      if (!in.ok)
        return std::nullopt;
      g.samples[id] = m_samples.size();
      m_samples.push_back(std::move(s));
      return std::pair{m_samples.size() - 1, note};
    }
    return std::nullopt;
  }

  Pak m_pak;
  std::vector<u16> m_table;  // sound id -> sound effect
  std::map<std::string, std::unique_ptr<Group>> m_groups;
  std::vector<Sample> m_samples;
  bool m_valid = false;
};

// ---------------------------------------------------------------------------------------------- textures

using Color = std::array<u8, 4>;

Color FromRGB565(u32 v)
{
  return {u8((v >> 11) * 255 / 31), u8((v >> 5 & 63) * 255 / 63), u8((v & 31) * 255 / 31), 255};
}

Color FromRGB5A3(u32 v)
{
  if (v & 0x8000)
    return {u8((v >> 10 & 31) * 255 / 31), u8((v >> 5 & 31) * 255 / 31), u8((v & 31) * 255 / 31), 255};
  return {u8((v >> 8 & 15) * 17), u8((v >> 4 & 15) * 17), u8((v & 15) * 17), u8((v >> 12 & 7) * 255 / 7)};
}

// The largest mipmap level; the screens make the others themselves
bool WriteTexture(std::span<const u8> data, Writer& out)
{
  enum : u32
  {
    I4,
    I8,
    IA4,
    IA8,
    C4,
    C8,
    C14,
    RGB565,
    RGB5A3,
    RGBA8,
    CMPR
  };
  Reader r(data);
  const u32 format = r.U32(), w = r.U16(), h = r.U16();
  r.U32();  // mipmap levels
  if (!r.ok || format > CMPR || !w || !h || w > 1024 || h > 1024)
    return false;

  std::vector<Color> palette;
  if (format == C4 || format == C8 || format == C14)
  {
    const u32 kind = r.U32(), pw = r.U16(), ph = r.U16();
    if (kind > 2 || !r.Has(u64(pw) * ph, 2))
      return false;
    for (u32 i = 0; i < pw * ph; i++)
    {
      const u32 v = r.U16();
      palette.push_back(kind == 0 ? Color{u8(v), u8(v), u8(v), u8(v >> 8)} : kind == 1 ? FromRGB565(v) : FromRGB5A3(v));
    }
  }

  std::vector<Color> px(size_t(w) * h);
  const auto put = [&](u32 x, u32 y, const Color& c) {
    if (x < w && y < h)
      px[size_t(y) * w + x] = c;
  };

  // blocks by format: width, height, bits per pixel
  static constexpr u32 BLOCKS[][3] = {{8, 8, 4},  {8, 4, 8},  {8, 4, 8},  {4, 4, 16}, {8, 8, 4}, {8, 4, 8},
                                      {4, 4, 16}, {4, 4, 16}, {4, 4, 16}, {4, 4, 32}, {8, 8, 4}};
  const u32 bw = BLOCKS[format][0], bh = BLOCKS[format][1], bits = BLOCKS[format][2];
  for (u32 by = 0; by < h; by += bh)
  {
    for (u32 bx = 0; bx < w; bx += bw)
    {
      const std::span<const u8> b = r.Bytes(bw * bh * bits / 8);
      if (!r.ok)
        return false;
      if (format == CMPR)
      {
        for (u32 s = 0; s < 4; s++)
        {
          Reader q(b.subspan(s * 8, 8));
          const u32 v0 = q.U16(), v1 = q.U16(), select = q.U32();
          const bool four = v0 > v1;
          std::array<Color, 4> c = {FromRGB565(v0), FromRGB565(v1)};
          for (int k = 0; k < 3; k++)
          {
            c[2][k] = four ? u8((2 * c[0][k] + c[1][k]) / 3) : u8((c[0][k] + c[1][k]) / 2);
            c[3][k] = four ? u8((c[0][k] + 2 * c[1][k]) / 3) : c[2][k];
          }
          c[2][3] = 255;
          c[3][3] = four ? 255 : 0;
          for (u32 i = 0; i < 16; i++)
            put(bx + (s & 1) * 4 + i % 4, by + (s >> 1) * 4 + i / 4, c[select >> (30 - 2 * i) & 3]);
        }
        continue;
      }
      for (u32 i = 0; i < bw * bh; i++)
      {
        u32 v = 0;
        if (bits == 4)
          v = b[i / 2] >> (i & 1 ? 0 : 4) & 15;
        else if (bits == 8)
          v = b[i];
        else if (bits == 16)
          v = u32(b[2 * i]) << 8 | b[2 * i + 1];
        Color c;
        switch (format)
        {
        case I4:
          c.fill(u8(v * 17));
          break;
        case I8:
          c.fill(u8(v));
          break;
        case IA4:
          c.fill(u8((v & 15) * 17));
          c[3] = u8((v >> 4) * 17);
          break;
        case IA8:
          c.fill(u8(v));
          c[3] = u8(v >> 8);
          break;
        case RGB565:
          c = FromRGB565(v);
          break;
        case RGB5A3:
          c = FromRGB5A3(v);
          break;
        case RGBA8:
          c = {b[2 * i + 1], b[32 + 2 * i], b[33 + 2 * i], b[2 * i]};
          break;
        default:  // palette
          if ((v & 0x3fff) >= palette.size())
            return false;
          c = palette[v & 0x3fff];
          break;
        }
        put(bx + i % bw, by + i / bw, c);
      }
    }
  }
  out.U32(w);
  out.U32(h);
  out.Bytes(px.data(), px.size() * sizeof(Color));
  return true;
}

// ---------------------------------------------------------------------------------------------- skeleton and animation

using Vec = std::array<double, 3>;
using Quat = std::array<double, 4>;  // w x y z

Quat Multiply(const Quat& a, const Quat& b)
{
  return {a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3], a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2],
          a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1], a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0]};
}

Vec Rotate(const Quat& q, const Vec& v)
{
  const auto [w, x, y, z] = q;
  const double tx = 2 * (y * v[2] - z * v[1]), ty = 2 * (z * v[0] - x * v[2]), tz = 2 * (x * v[1] - y * v[0]);
  return {v[0] + w * tx + y * tz - z * ty, v[1] + w * ty + z * tx - x * tz, v[2] + w * tz + x * ty - y * tx};
}

Quat Slerp(const Quat& a, const Quat& b, double f)
{
  double d = 0;
  for (int i = 0; i < 4; i++)
    d += a[i] * b[i];
  const double sign = d < 0 ? -1 : 1;
  d *= sign;
  double ka = 1 - f, kb = f;
  if (d <= .9995)
  {
    const double t = std::acos(d);
    ka = std::sin((1 - f) * t) / std::sin(t);
    kb = std::sin(f * t) / std::sin(t);
  }
  Quat o;
  double n = 0;
  for (int i = 0; i < 4; i++)
  {
    o[i] = a[i] * ka + b[i] * kb * sign;
    n += o[i] * o[i];
  }
  n = std::sqrt(n);
  for (double& x : o)
    x /= n;
  return o;
}

struct Bone
{
  u32 id = 0;
  int parent = -1;  // index; always before this bone
  int depth = 0;
  Vec rest{};
};

struct Place
{
  Quat rotation = {1, 0, 0, 0};
  Vec position{};
};

// Sorted so that parents come first
std::optional<std::vector<Bone>> ReadSkeleton(std::span<const u8> data)
{
  struct Raw
  {
    u32 parent = 0;
    Vec rest{};
  };
  Reader r(data);
  std::map<u32, Raw> raw;
  const u32 count = r.U32();
  if (!count || !r.Has(count, 24))
    return std::nullopt;
  for (u32 i = 0; i < count; i++)
  {
    const u32 id = r.U32();
    Raw b;
    b.parent = r.U32();
    for (double& x : b.rest)
    {
      x = r.F32();
      // the only resource without zlib's checksum; the creatures are a few units in size (also refuses NaN)
      if (!(std::abs(x) < 1000))
        return std::nullopt;
    }
    r.Skip(u64(r.U32()) * 4);  // linked bones
    raw[id] = b;
  }
  if (!r.ok)
    return std::nullopt;

  // in rounds, each adding the bones whose parent is in; bones whose parents form a loop never get in
  std::vector<Bone> bones;
  std::map<u32, int> index;
  for (bool more = true; more;)
  {
    more = false;
    for (const auto& [id, b] : raw)
    {
      if (index.contains(id))
        continue;
      Bone o{id, -1, 0, b.rest};
      if (raw.contains(b.parent))
      {
        const auto parent = index.find(b.parent);
        if (parent == index.end())
          continue;
        o.parent = parent->second;
        o.depth = bones[o.parent].depth + 1;
      }
      index[id] = int(bones.size());
      bones.push_back(o);
      more = true;
    }
  }
  if (bones.size() != raw.size())
    return std::nullopt;
  return bones;
}

struct Clip
{
  float seconds = 0;
  std::vector<std::vector<Place>> frames;  // per bone of the skeleton, in model space
};

// ANIM format 2: the first key as it is, then differences in a bit stream, only for the frames marked in a bitmap (many clips
// store every 4th or so). The game moves smoothly from key to key, and so does this.
std::optional<Clip> ReadClip(std::span<const u8> data, const std::vector<Bone>& bones)
{
  struct Channel
  {
    int bone = -1;  // index; -1: not in the skeleton
    bool rotation_keys = false, has_translation = false, negative = false;
    std::array<s64, 3> r{}, t{};
    std::array<u8, 3> r_bits{}, t_bits{};
  };
  struct Key
  {
    u32 frame;
    std::vector<Place> channels;
  };

  Reader r(data);
  if (r.U32() != 2)
    return std::nullopt;
  r.Skip(12);
  Clip clip;
  clip.seconds = r.F32();
  r.Skip(12);
  const u32 divisor = r.U32();
  const double scale = r.F32();
  r.Skip(8);
  const u32 frames = r.U32();
  if (!r.ok || !divisor || frames < 2 || frames > 10000 || !(clip.seconds > 0))
    return std::nullopt;
  std::vector<u32> keyed;
  for (u32 i = 0; i < frames; i += 32)
  {
    const u32 word = r.U32();
    for (u32 j = 0; j < 32 && i + j < frames; j++)
    {
      if (word >> j & 1)
        keyed.push_back(i + j);
    }
  }
  r.Skip(4);
  const u32 count = r.U32();
  if (keyed.empty() || !r.Has(count, 17))
    return std::nullopt;
  std::vector<Channel> channels(count);
  for (Channel& c : channels)
  {
    const u32 id = r.U32();
    for (size_t i = 0; i < bones.size(); i++)
    {
      if (bones[i].id == id)
        c.bone = int(i);
    }
    c.rotation_keys = r.U16() != 0;
    for (int i = 0; i < 3; i++)
    {
      c.r[i] = r.S16();
      c.r_bits[i] = r.U8();
    }
    c.has_translation = r.U16() != 0;
    for (int i = 0; i < 3 && c.has_translation; i++)
    {
      c.t[i] = r.S16();
      c.t_bits[i] = r.U8();
    }
    for (int i = 0; i < 3; i++)
    {
      if (c.r_bits[i] > 24 || c.t_bits[i] > 24)
        return std::nullopt;
    }
  }
  if (!r.ok)
    return std::nullopt;

  // big-endian words, lowest bit first
  const std::span<const u8> stream = data.subspan(r.At());
  size_t at = 0;
  const auto bit = [&]() -> s64 {
    const size_t byte = (at >> 3 & ~size_t(3)) + 3 - (at >> 3 & 3);
    const int shift = int(at & 7);
    at++;
    if (byte < stream.size())
      return stream[byte] >> shift & 1;
    r.ok = false;
    return 0;
  };
  const auto difference = [&](u32 n) {
    s64 v = 0;
    for (u32 i = 0; i < n; i++)
      v |= bit() << i;
    return n && v >> (n - 1) ? v - (s64(1) << n) : v;
  };
  const auto now = [&] {
    std::vector<Place> places;
    for (const Channel& c : channels)
    {
      Place p;
      double sum = 0;
      for (int i = 0; i < 3; i++)
      {
        const double x = std::sin(double(c.r[i]) / divisor * std::numbers::pi / 2);
        p.rotation[i + 1] = x;
        sum += x * x;
        p.position[i] = double(c.t[i]) * scale;
      }
      const double w = std::sqrt(std::max(0., 1 - sum));
      p.rotation[0] = c.negative ? -w : w;
      places.push_back(p);
    }
    return places;
  };
  std::vector<Key> keys{{keyed[0], now()}};
  for (size_t k = 1; k < keyed.size(); k++)
  {
    for (Channel& c : channels)
    {
      if (c.rotation_keys)
      {
        c.negative = bit() != 0;
        for (int i = 0; i < 3; i++)
          c.r[i] += difference(c.r_bits[i]);
      }
      for (int i = 0; i < 3 && c.has_translation; i++)
        c.t[i] += difference(c.t_bits[i]);
    }
    if (!r.ok)
      return std::nullopt;
    keys.push_back({keyed[k], now()});
  }

  size_t next = 0;  // the first key at or after the frame
  for (u32 frame = 0; frame < frames; frame++)
  {
    while (next + 1 < keys.size() && keys[next].frame < frame)
      next++;
    const Key& b = keys[next];
    const Key& a = keys[next ? next - 1 : 0];
    const double f = b.frame > a.frame ? std::clamp((double(frame) - a.frame) / (b.frame - a.frame), 0., 1.) : 0;

    std::vector<Place> places(bones.size());
    std::vector<bool> moved(bones.size());
    for (size_t i = 0; i < channels.size(); i++)
    {
      const Channel& c = channels[i];
      if (c.bone < 0)
        continue;
      moved[c.bone] = c.has_translation;
      Place& p = places[c.bone];
      const Place &from = a.channels[i], &to = b.channels[i];
      p.rotation = Slerp(from.rotation, to.rotation, f);
      for (int j = 0; j < 3; j++)
        p.position[j] = from.position[j] + (to.position[j] - from.position[j]) * f;
    }
    // from the parent's space to the model's
    for (size_t i = 0; i < bones.size(); i++)
    {
      const int parent = bones[i].parent;
      Place& p = places[i];
      if (!moved[i])
      {
        for (int j = 0; j < 3; j++)
          p.position[j] = bones[i].rest[j] - (parent < 0 ? 0 : bones[parent].rest[j]);
      }
      if (parent < 0)
        continue;
      const Place& q = places[parent];
      const Vec v = Rotate(q.rotation, p.position);
      for (int j = 0; j < 3; j++)
        p.position[j] = q.position[j] + v[j];
      p.rotation = Multiply(q.rotation, p.rotation);
    }
    clip.frames.push_back(std::move(places));
  }
  return clip;
}

// ---------------------------------------------------------------------------------------------- model

struct Weights
{
  std::array<u32, 2> bone;  // ids; the heavier one first (no vertex of these models has more than two)
  double first;             // weight of bone[0]
};

// Per vertex position
std::optional<std::vector<Weights>> ReadSkin(std::span<const u8> data)
{
  Reader r(data);
  std::vector<Weights> skin;
  for (u32 groups = r.U32(); groups && r.ok; groups--)
  {
    const u32 n = r.U32();
    if (!n || !r.Has(n, 8))
      return std::nullopt;
    std::vector<std::pair<u32, double>> w;
    for (u32 i = 0; i < n; i++)
    {
      const u32 bone = r.U32();
      w.emplace_back(bone, r.F32());
    }
    std::stable_sort(w.begin(), w.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    Weights o{{w[0].first, w[0].first}, 1};
    if (n > 1 && w[0].second + w[1].second > 0)
    {
      o.bone[1] = w[1].first;
      o.first = w[0].second / (w[0].second + w[1].second);
    }
    const u32 vertices = r.U32();
    if (vertices > 0x10000 || skin.size() + vertices > 0x10000)  // display lists have 16-bit indices
      return std::nullopt;
    skin.insert(skin.end(), vertices, o);
  }
  if (!r.ok || skin.empty())
    return std::nullopt;
  return skin;
}

struct Material
{
  u32 flags = 0, source = 0, destination = 0, attributes = 0;
  std::vector<u32> textures;
  std::string glsl;
};

// One half (colour or alpha) of a TEV stage
std::string Combine(const std::array<const char*, 4>& v, u32 op)
{
  static constexpr std::array<double, 4> BIAS = {0, .5, -.5, 0}, SCALE = {1, 2, 4, .5};
  const std::string e = fmt::format("(((mix({},{},{})*{}+{})+{:.1f})*{:.1f})", v[0], v[1], v[2], op & 1 ? "-1." : "1.", v[3],
                                    BIAS[op >> 4 & 3], SCALE[op >> 6 & 3]);
  return op >> 8 & 1 ? "clamp(" + e + ",0.,1.)" : e;
}

// The material's TEV stages as a GLSL function
std::optional<Material> ReadMaterial(std::span<const u8> data, u32 index)
{
  static constexpr const char* COLOR[] = {"prev.rgb", "prev.aaa", "c0.rgb",    "c0.aaa",    "c1.rgb",  "c1.aaa",
                                          "c2.rgb",   "c2.aaa",   "tx.rgb",    "tx.aaa",    "ras.rgb", "ras.aaa",
                                          "vec3(1.)", "vec3(.5)", "kc",        "vec3(0.)"};
  static constexpr const char* ALPHA[] = {"prev.a", "c0.a", "c1.a", "c2.a", "tx.a", "ras.a", "ka", "0."};
  static constexpr const char* REGISTER[] = {"prev", "c0", "c1", "c2"};

  Reader r(data);
  Material m;
  m.flags = r.U32();
  const u32 textures = r.U32();
  if (textures > 8)
    return std::nullopt;
  for (u32 i = 0; i < textures; i++)
    m.textures.push_back(r.U32());
  m.attributes = r.U32();
  r.U32();  // group
  std::vector<std::array<double, 4>> konst;
  if (m.flags & 8)
  {
    const u32 n = r.U32();
    if (n > 4)
      return std::nullopt;
    konst.resize(n);
    for (auto& c : konst)
    {
      for (double& x : c)
        x = r.U8() / 255.;
    }
  }
  m.destination = r.U16();
  m.source = r.U16();
  if (m.flags & 0x400)
    r.Skip(4);  // reflection
  r.Skip(u64(r.U32()) * 4);  // colour channels

  struct Stage
  {
    u32 color_in, alpha_in, color_op, alpha_op;
    u32 konst_alpha, konst_color;
    u32 texture, coordinate;
  };
  const u32 count = r.U32();
  if (!r.ok || count > 16)
    return std::nullopt;
  std::vector<Stage> stages(count);
  for (Stage& s : stages)
  {
    s.color_in = r.U32();
    s.alpha_in = r.U32();
    s.color_op = r.U32();
    s.alpha_op = r.U32();
    r.Skip(1);
    s.konst_alpha = r.U8();
    s.konst_color = r.U8();
    r.Skip(1);
    if (s.konst_alpha > 31 || s.konst_color > 31)
      return std::nullopt;
  }
  for (Stage& s : stages)
  {
    r.Skip(2);
    s.texture = r.U8();
    s.coordinate = r.U8();
  }
  const u32 generator_count = r.U32();
  if (!r.ok || generator_count > 8)
    return std::nullopt;
  std::vector<u32> generators(generator_count);
  for (u32& g : generators)
    g = r.U32();
  if (!r.ok)
    return std::nullopt;

  const auto constant = [&](u32 n) { return n < konst.size() ? konst[n] : std::array<double, 4>{1, 1, 1, 1}; };
  std::string& g = m.glsl;
  g = fmt::format("vec4 surf{}(vec4 ras){{vec4 prev=vec4(0.),c0=vec4(0.,0.,0.,1.),c1=vec4(0.),c2=vec4(0.),tx=vec4(0.);"
                  "vec3 kc=vec3(0.);float ka=0.;",
                  index);
  for (const Stage& s : stages)
  {
    if (s.texture < textures)
    {
      // position and normal as source: an environment map
      const u32 source = s.coordinate < generator_count ? generators[s.coordinate] >> 4 & 31 : 4;
      const std::string uv = source <= 1 ? "env" : fmt::format("uv{}", std::clamp(int(source) - 4, 0, 3));
      g += fmt::format("tx=texture(t{},{});", s.texture, uv);
    }
    const u32 kc = s.konst_color, ka = s.konst_alpha;
    if (kc < 8)
    {
      g += fmt::format("kc=vec3({:.3f});", 1 - kc / 8.);
    }
    else if (kc >= 12 && kc < 16)
    {
      const auto c = constant(kc - 12);
      g += fmt::format("kc=vec4({:.4f},{:.4f},{:.4f},{:.4f}).rgb;", c[0], c[1], c[2], c[3]);
    }
    else if (kc >= 16)
    {
      g += fmt::format("kc=vec3({:.4f});", constant(kc & 3)[(kc - 16) / 4]);
    }
    if (ka < 8)
      g += fmt::format("ka={:.3f};", 1 - ka / 8.);
    else if (ka >= 16)
      g += fmt::format("ka={:.4f};", constant(ka & 3)[(ka - 16) / 4]);

    std::array<const char*, 4> c, a;
    for (u32 j = 0; j < 4; j++)
    {
      c[j] = COLOR[s.color_in >> (5 * j) & 15];
      a[j] = ALPHA[s.alpha_in >> (5 * j) & 7];
    }
    g += fmt::format("{{vec3 C={};float A={};{}.rgb=C;{}.a=A;}}", Combine(c, s.color_op), Combine(a, s.alpha_op),
                     REGISTER[s.color_op >> 9 & 3], REGISTER[s.alpha_op >> 9 & 3]);
  }
  g += "return prev;}";
  return m;
}

using Vertex = std::array<float, 17>;  // as in the file

struct VertexData
{
  std::vector<std::array<float, 3>> positions, normals;
  std::vector<std::array<float, 2>> uvs, short_uvs;
  std::vector<std::array<float, 3>> skin;  // per position: bone 1, bone 2, weight of bone 1
};

// The triangles of one surface, from its GX display lists
bool ReadSurface(std::span<const u8> data, u32 attributes, const VertexData& from, std::vector<Vertex>& out)
{
  Reader header(data);
  header.Skip(28);
  const u32 extra = header.U32();
  if (!header.ok || extra > data.size())
    return false;
  Reader r(data, (44 + size_t(extra) + 31) & ~size_t(31));
  while (r.Left() > 2)
  {
    const u8 op = r.U8();
    if (!(op & 0x80))
      break;  // padding
    const u32 count = r.U16();
    std::vector<Vertex> v(count);
    for (Vertex& o : v)
    {
      r.Skip(std::popcount(attributes >> 24));  // matrix indices
      std::array<std::optional<size_t>, 12> index;
      for (u32 k = 0; k < 12; k++)
      {
        if (attributes >> (2 * k) & 3)
          index[k] = r.U16();
      }
      if (!r.ok || !index[0] || !index[1] || *index[0] >= from.positions.size() || *index[0] >= from.skin.size() ||
          *index[1] >= from.normals.size())
      {
        return false;
      }
      std::copy_n(from.positions[*index[0]].begin(), 3, o.begin());
      std::copy_n(from.normals[*index[1]].begin(), 3, o.begin() + 3);
      for (u32 k = 0; k < 4; k++)
      {
        const auto& list = k == 0 && (op & 7) == 2 && !from.short_uvs.empty() ? from.short_uvs : from.uvs;
        std::array<float, 2> uv{};
        if (index[4 + k] && *index[4 + k] < list.size())
          uv = list[*index[4 + k]];
        else if (!index[4 + k] && k)
          uv = {o[6], o[7]};
        std::copy_n(uv.begin(), 2, o.begin() + 6 + 2 * k);
      }
      std::copy_n(from.skin[*index[0]].begin(), 3, o.begin() + 14);
    }
    const auto triangle = [&](u32 a, u32 b, u32 c) { out.insert(out.end(), {v[a], v[b], v[c]}); };
    switch (op & 0xf8)
    {
    case 0x90:  // triangles
      for (u32 i = 0; i + 2 < count; i += 3)
        triangle(i, i + 1, i + 2);
      break;
    case 0x98:  // strip
      for (u32 i = 0; i + 2 < count; i++)
        triangle(i + (i & 1), i + 1 - (i & 1), i + 2);
      break;
    case 0xa0:  // fan
      for (u32 i = 1; i + 1 < count; i++)
        triangle(0, i, i + 1);
      break;
    default:
      return false;
    }
  }
  return r.ok;
}

// Of what follows the header
u32 Checksum(std::span<const u8> file)
{
  const std::span<const u8> contents = file.subspan(HEADER_SIZE);
  return u32(crc32(0, contents.data(), uInt(contents.size())));
}

// The contents of one creature's file; on failure empty, with the part that failed in what. Without the sounds (silent set) if
// bank is null or they cannot be read: the creature is shown all the same
std::vector<u8> Build(const Creature& creature, const Pak& pak, SoundBank* bank, bool* silent, std::string* what)
{
  const auto fail = [&](std::string_view part) {
    *what = fmt::format("{}: {}", creature.name, part);
    return std::vector<u8>{};
  };

  const auto bones = ReadSkeleton(pak.Get(creature.cinf, Type("CINF")));
  if (!bones)
    return fail("skeleton");
  const auto skin = ReadSkin(pak.Get(creature.cskr, Type("CSKR")));
  if (!skin)
    return fail("skin");

  // Only the bones the model hangs on are kept, in the order of their ids
  std::map<u32, int> used;  // id -> index in the file
  for (const Weights& w : *skin)
  {
    for (u32 id : w.bone)
      used[id] = -1;
  }
  std::vector<size_t> kept;  // index in the skeleton
  u32 root = 0;              // index in the file
  for (auto& [id, file_index] : used)
  {
    const auto bone = std::find_if(bones->begin(), bones->end(), [&, wanted = id](const Bone& b) { return b.id == wanted; });
    if (bone == bones->end())
      return fail("a bone of the skin");
    file_index = int(kept.size());
    kept.push_back(size_t(bone - bones->begin()));
    if (bone->depth < (*bones)[kept[root]].depth)
      root = u32(file_index);
  }

  Writer out;
  out.Bytes("PHRM", 4);
  out.U32(VERSION);
  out.U32(0);  // size and checksum, set at the end
  out.U32(0);
  out.U32(u32(kept.size()));
  out.U32(root);
  for (size_t i : kept)
  {
    for (double x : (*bones)[i].rest)
      out.F32(x);
  }

  // Its sounds: per clip the events heard, the sounds' variants, the samples these play
  struct Heard
  {
    double time;
    u32 sound;  // in sounds
    bool looped;
  };
  constexpr u32 NONE = ~0u;
  std::vector<std::vector<Heard>> heard(creature.clips.size());
  std::vector<std::vector<Variant>> sounds;
  std::map<u32, u32> sound_of;  // event's sound id -> index in sounds, NONE: not one of its groups'
  *silent = !bank || !bank->IsValid();
  for (size_t c = 0; c < creature.clips.size() && !*silent; c++)
  {
    const auto events = ReadEvents(pak.Get(creature.clips[c].events, Type("EVNT")));
    *silent = !events;
    for (const Event& e : events ? *events : std::vector<Event>{})
    {
      auto it = sound_of.find(e.sound & 0xffff);
      if (it == sound_of.end())
      {
        std::vector<Variant> v;
        if (!bank->Resolve(e.sound, creature.sound_groups, &v))
        {
          *silent = true;
          break;
        }
        it = sound_of.emplace(e.sound & 0xffff, v.empty() ? NONE : u32(sounds.size())).first;
        if (!v.empty())
          sounds.push_back(std::move(v));
      }
      if (it->second != NONE)
        heard[c].push_back({e.time, it->second, (e.sound >> 31) != 0});
    }
  }
  if (*silent)
  {
    heard.assign(creature.clips.size(), {});
    sounds.clear();
  }
  std::map<size_t, u32> sample_of;  // in the bank -> in the file
  for (auto& variants : sounds)
  {
    for (Variant& v : variants)
      v.sample = sample_of.emplace(v.sample, u32(sample_of.size())).first->second;
  }
  std::vector<const Sample*> samples(sample_of.size());
  for (const auto& [in_bank, in_file] : sample_of)
    samples[in_file] = &bank->Samples()[in_bank];
  out.U32(u32(samples.size()));
  for (const Sample* s : samples)
  {
    out.U32(s->rate);
    out.U32(s->loop_start);
    out.U32(s->loop_length);
    out.U32(u32(s->pcm.size()));
    out.Bytes(s->pcm.data(), s->pcm.size() * 2);
    out.Align();
  }
  out.U32(u32(sounds.size()));
  for (const auto& variants : sounds)
  {
    out.U32(u32(variants.size()));
    for (const Variant& v : variants)
    {
      out.U32(u32(v.sample));
      for (double x : {v.weight, v.volume, v.low, v.high, v.delay})
        out.F32(x);
    }
  }

  out.U32(u32(creature.clips.size()));
  for (size_t c = 0; c < creature.clips.size(); c++)
  {
    const ClipId& id = creature.clips[c];
    const auto clip = ReadClip(pak.Get(id.anim, Type("ANIM")), *bones);
    if (!clip)
      return fail(fmt::format("animation {}", id.name));
    out.Text(id.name);
    out.F32(clip->seconds);
    out.U32(u32(clip->frames.size()));
    for (const auto& frame : clip->frames)
    {
      for (size_t i : kept)
      {
        for (double x : frame[i].rotation)
          out.F32(x);
        for (double x : frame[i].position)
          out.F32(x);
      }
    }
    out.U32(u32(heard[c].size()));
    for (const Heard& h : heard[c])
    {
      out.F32(h.time);
      out.U32(h.sound);
      out.U32(h.looped);
    }
  }

  const std::vector<u8> model = pak.Get(creature.cmdl, Type("CMDL"));
  Reader r(model);
  if (r.U32() != 0xdeadbabe || r.U32() != 2)
    return fail("model");
  const u32 flags = r.U32();
  r.Skip(24);  // box
  const u32 section_count = r.U32(), material_sets = r.U32();
  if (!r.Has(section_count, 4) || !material_sets || section_count < u64(material_sets) + 6)
    return fail("model");
  std::vector<u32> sizes(section_count);
  for (u32& size : sizes)
    size = r.U32();
  Reader body(model, (r.At() + 31) & ~size_t(31));
  std::vector<std::span<const u8>> sections;
  for (u32 size : sizes)
    sections.push_back(body.Bytes(size));
  if (!body.ok)
    return fail("model");

  // The first set of materials, with the textures
  Reader m(sections[0]);
  const u32 texture_count = m.U32();
  if (!m.Has(texture_count, 4))
    return fail("textures");
  out.U32(texture_count);
  for (u32 i = 0; i < texture_count; i++)
  {
    if (!WriteTexture(pak.Get(m.U32(), Type("TXTR")), out))
      return fail(fmt::format("texture {}", i));
  }
  const u32 material_count = m.U32();
  if (!m.Has(material_count, 4))
    return fail("materials");
  std::vector<u32> ends(material_count);
  for (u32& end : ends)
    end = m.U32();
  out.U32(material_count);
  std::vector<u32> attributes;  // per material
  u32 start = 0;
  for (u32 i = 0; i < material_count; i++)
  {
    if (ends[i] < start)
      return fail("materials");
    const auto material = ReadMaterial(m.Bytes(ends[i] - start), i);
    start = ends[i];
    if (!material)
      return fail(fmt::format("material {}", i));
    out.U32(material->flags);
    out.U32(material->source);
    out.U32(material->destination);
    out.U32(u32(material->textures.size()));
    for (u32 t : material->textures)
    {
      if (t >= texture_count)
        return fail(fmt::format("material {}", i));
      out.U32(t);
    }
    out.Text(material->glsl);
    attributes.push_back(material->attributes);
  }

  // Positions, normals, colours, texture coordinates, (short ones,) list of surfaces, surfaces
  size_t s = material_sets;
  VertexData vertices;
  for (Reader q(sections[s]); q.Left() >= 12;)
  {
    for (float& x : vertices.positions.emplace_back())
      x = q.F32();
  }
  const bool short_normals = (flags & 2) != 0;
  for (Reader q(sections[s + 1]); q.Left() >= (short_normals ? 6u : 12u);)
  {
    for (float& x : vertices.normals.emplace_back())
      x = short_normals ? q.S16() / 16384.f : q.F32();
  }
  for (Reader q(sections[s + 3]); q.Left() >= 8;)
  {
    for (float& x : vertices.uvs.emplace_back())
      x = q.F32();
  }
  s += 4;
  if (flags & 4)
  {
    for (Reader q(sections[s]); q.Left() >= 4;)
    {
      for (float& x : vertices.short_uvs.emplace_back())
        x = q.S16() / 32768.f;
    }
    s++;
  }
  for (const Weights& w : *skin)
    vertices.skin.push_back({float(used[w.bone[0]]), float(used[w.bone[1]]), float(w.first)});

  std::vector<std::pair<u32, std::vector<Vertex>>> groups;  // by material, in the order of the surfaces
  for (s++; s < sections.size(); s++)
  {
    Reader q(sections[s]);
    q.Skip(12);
    const u32 material = q.U32();
    if (!q.ok || material >= material_count)
      return fail("surface");
    auto group = std::find_if(groups.begin(), groups.end(), [&](const auto& g) { return g.first == material; });
    if (group == groups.end())
      group = groups.insert(groups.end(), {material, {}});
    if (!ReadSurface(sections[s], attributes[material], vertices, group->second))
      return fail("surface");
  }
  if (groups.empty())
    return fail("no surfaces");
  out.U32(u32(groups.size()));
  for (const auto& [material, list] : groups)
  {
    out.U32(material);
    out.U32(u32(list.size()));
    out.Bytes(list.data(), list.size() * sizeof(Vertex));
  }

  const std::array<u32, 2> check = {u32(out.data.size()), Checksum(out.data)};
  std::memcpy(out.data.data() + 8, check.data(), sizeof(check));
  return std::move(out.data);
}

bool IsComplete(const std::string& path)
{
  File::IOFile file(path, "rb");
  const u64 size = file ? file.GetSize() : 0;
  if (size <= HEADER_SIZE || size > 4 * MAX_RESOURCE)
    return false;
  std::vector<u8> data(static_cast<size_t>(size));
  if (!file.ReadBytes(data.data(), data.size()))
    return false;
  std::array<u32, 4> head;
  std::memcpy(head.data(), data.data(), HEADER_SIZE);
  return std::memcmp(head.data(), "PHRM", 4) == 0 && head[1] == VERSION && head[2] == size && head[3] == Checksum(data);
}
}  // namespace

std::string GetCreatureDirectory()
{
#ifdef ANDROID
  return File::GetUserPath(D_USER_IDX) + "PrimeRecomp/creatures/";
#else
  return File::GetUserPath(D_CACHE_IDX) + "PrimeRecomp/creatures/";
#endif
}

CreatureResult PrepareCreatures(const std::string& game_path, const std::string& directory, std::string* what)
{
  static std::mutex s_mutex;
  std::lock_guard lock(s_mutex);

  const auto path_of = [&](const Creature& c) { return directory + c.name + ".phrm"; };
  std::vector<const Creature*> missing;
  for (const Creature& c : GetCreatures())
  {
    if (!IsComplete(path_of(c)))
      missing.push_back(&c);
  }
  if (missing.empty())
  {
    *what = "all there";
    return CreatureResult::Ready;
  }

  const std::unique_ptr<DiscIO::Volume> volume = DiscIO::CreateVolume(game_path);
  if (!volume)
  {
    *what = "not a disc image";
    return CreatureResult::NotTrilogy;
  }
  const DiscIO::Partition partition = volume->GetGamePartition();
  if (const std::string id = volume->GetGameID(partition); id != "R3ME01")
  {
    *what = "another game: " + id;
    return CreatureResult::NotTrilogy;
  }
  if (!File::CreateFullPath(directory))
  {
    *what = "cannot create " + directory;
    return CreatureResult::WriteError;
  }

  std::map<std::string, std::unique_ptr<Pak>> paks;
  SoundBank bank(*volume, partition);
  size_t made = 0, bytes = 0;
  std::string unreadable, silent;
  for (const Creature* c : missing)
  {
    std::unique_ptr<Pak>& pak = paks[c->pak];
    if (!pak)
      pak = std::make_unique<Pak>(*volume, partition, c->pak);
    // one that cannot be read does not keep the others away
    std::string part = fmt::format("{}: {}", c->name, c->pak);
    bool without_sounds = false;
    const std::vector<u8> data = pak->IsValid() ? Build(*c, *pak, &bank, &without_sounds, &part) : std::vector<u8>{};
    if (data.empty())
    {
      unreadable += (unreadable.empty() ? "" : ", ") + part;
      continue;
    }

    // under another name first, so that a file with the right name is complete
    const std::string path = path_of(*c), temporary = path + ".tmp";
    File::IOFile file(temporary, "wb");
    const bool written = file && file.WriteBytes(data.data(), data.size());
    if (!file.Close() || !written || !File::Rename(temporary, path))
    {
      File::Delete(temporary, File::IfAbsentBehavior::NoConsoleWarning);
      *what = "cannot write " + path;
      return CreatureResult::WriteError;
    }
    made++;
    bytes += data.size();
    if (without_sounds)
      silent += (silent.empty() ? "" : ", ") + std::string(c->name);
  }
  *what = fmt::format("{} made, {} KB", made, bytes / 1024);
  if (!silent.empty())
    *what += "; without sounds: " + silent;
  if (unreadable.empty())
    return CreatureResult::Ready;
  *what += "; cannot read " + unreadable;
  return CreatureResult::ReadError;
}
}  // namespace PrimeRecomp
