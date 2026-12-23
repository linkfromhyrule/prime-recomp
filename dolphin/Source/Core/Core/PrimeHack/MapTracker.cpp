// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PrimeHack/MapTracker.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <type_traits>

#include "Common/Swap.h"
#include "Core/Core.h"
#include "Core/HW/Memmap.h"
#include "Core/PrimeHack/AddressDB.h"
#include "Core/PrimeHack/HackConfig.h"
#include "Core/System.h"

namespace prime {
namespace {

// The game's main memory (MEM1), read straight from the emulated RAM: everything the map needs lives there.
constexpr u32 kRamStart = 0x80000000, kRamSize = 0x01800000;

bool InRam(u32 addr, u32 size = 4) {
  return addr >= kRamStart && addr - kRamStart <= kRamSize - size;
}

class GameRam {
public:
  explicit GameRam(const Core::CPUThreadGuard& guard) : m_ram(guard.GetSystem().GetMemory().GetRAM()) {}

  // The big-endian value at a game address; 0 outside MEM1.
  template <typename T>
  T Read(u32 addr) const {
    if (!InRam(addr, sizeof(T)))
      return T{};
    std::conditional_t<sizeof(T) == 4, u32, u8> raw;
    std::memcpy(&raw, m_ram + (addr - kRamStart), sizeof(raw));
    if constexpr (sizeof(T) == 4)
      raw = Common::swap32(raw);
    return std::bit_cast<T>(raw);
  }

  // The object a pointer in the game's memory points at; 0 if it isn't in MEM1 (no such object right now).
  u32 Pointer(u32 addr) const {
    const u32 to = Read<u32>(addr);
    return InRam(to) ? to : 0;
  }

private:
  const u8* m_ram;
};

// Where the map's values are in one frame (0 = not there: no world loaded, or an object missing).
struct Fields {
  u32 player = 0;        // CPlayer
  u32 xf = 0;            // its transform (3x4 floats)
  u32 ball_state = 0;    // its morph state
  u32 world_id = 0;      // MLVL id of the current world (Prime 3: 64 bits)
  u32 cur_area = 0;      // index of the current area
  u32 map_info = 0;      // CMapWorldInfo of the current world
  u32 player_state = 0;  // CPlayerState
  u32 game_state = 0;    // CGameState
};

// CPlayerState offsets; the powerup slots start one word before the first capacity.
struct StatusLayout {
  u32 beam, health, visor, capacity, slot_size, slots;
};
constexpr StatusLayout kStatusMp1{0x08, 0x0c, 0x1c, 0x30, 8, 41};
constexpr StatusLayout kStatusMp2{0x0c, 0x14, 0x34, 0x5c, 12, kMapPowerups};
constexpr StatusLayout kStatusMp3{0, 0x08, 0x34, 0x58, 12, kMapPowerups};  // beams stack: no current beam

// The objects of Trilogy NTSC-U (R3ME01), from the fixed addresses of the game's globals. The offsets were found with
// PrimeHack (its AddressDB has the same places for its own hacks) and RAM dumps.
Fields FindFields(const GameRam& ram, Game game) {
  Fields f;
  const auto field = [](u32 object, u32 offset) { return object ? object + offset : 0; };
  if (game == Game::PRIME_1) {
    constexpr u32 kStateManager = 0x804bf420;  // CStateManager itself
    f.player = ram.Pointer(kStateManager + 0x84c);
    f.xf = field(f.player, 0x2c);
    f.ball_state = field(f.player, 0x2f4);
    const u32 world = ram.Pointer(kStateManager + 0x850);  // CWorld
    f.world_id = field(world, 0x14);
    f.cur_area = field(world, 0x6c);
    f.map_info = ram.Pointer(kStateManager + 0x8c4);
    f.player_state = ram.Pointer(kStateManager + 0x8b4);
    f.game_state = ram.Pointer(0x805c28b0);
  } else if (game == Game::PRIME_2) {
    constexpr u32 kStateManager = 0x804e72e8;
    f.player = ram.Pointer(kStateManager + 0x14f4);
    f.xf = field(f.player, 0x20);
    f.ball_state = field(f.player, 0x378);
    f.world_id = ram.Pointer(0x805081cc);
    f.cur_area = kStateManager + 0x1e44;
    f.map_info = ram.Pointer(kStateManager + 0x1e28);
    f.player_state = f.player ? ram.Pointer(f.player + 0x12ec) : 0;
    f.game_state = ram.Pointer(0x805cb314);
  } else if (game == Game::PRIME_3) {
    const u32 state_manager = ram.Pointer(0x805c6c68);  // here a pointer to it
    if (state_manager) {
      f.player = ram.Pointer(state_manager + 0x2184);
      f.cur_area = state_manager + 0x2150;
      f.map_info = ram.Pointer(state_manager + 0x217c);
    }
    f.xf = field(f.player, 0x3c);
    f.ball_state = field(f.player, 0x358);
    f.player_state = f.player ? ram.Pointer(f.player + 0x35a8) : 0;
    f.game_state = ram.Pointer(0x8066fcfc);
    f.world_id = field(f.game_state, 0x08);
  }
  return f;
}

// CMapWorldInfo layout (Trilogy Prime 1 NTSC-U, found by RAM diff 2026-11-22):
//   +0x04 visited word count, +0x0c visited bits ptr; +0x14 mapped word count, +0x1c mapped bits ptr;
//   +0x20 opened-door count, +0x28 ptr to 8-byte entries whose first word is the door editor id.
constexpr u32 kVisitedCount = 0x04, kVisitedData = 0x0c;
constexpr u32 kMappedCount = 0x14, kMappedData = 0x1c;
constexpr u32 kDoorCount = 0x20, kDoorData = 0x28, kDoorStride = 8;
// +0x2c: Map Station used (bool; the word is 0 until a station is used). The object ends at +0x30, where the
// inline storage for the two bit vectors starts. In-game check 2026-11-23: Chozo station used, mapped bits
// cover only the station room, yet the pause map shows the whole zone.
constexpr u32 kMapStation = 0x2c;
// Prime 2 (Trilogy NTSC-U, RAM dumps 2026-11-23): +0x2c..+0x34 is another vector (count, capacity, ptr) and the
// Map Station flag is the byte at +0x38 (0 -> 1 when the Temple Grounds station was used).
constexpr u32 kMapStationMp2 = 0x38;
// Prime 2: the +0x2c vector lists the translators already used (count +0x2c, ptr +0x34, 8-byte entries whose first
// word is the translator's map object id, like the doors; RAM dump 2026-11-24: 4 Temple Grounds, 2 Agon entries,
// all MAPA type 23). The in-game map drops their "T".
constexpr u32 kUsedCountMp2 = 0x2c, kUsedDataMp2 = 0x34;

std::atomic<bool> sEnabled{std::getenv("PHR_MAPCHECK") != nullptr};
std::mutex sMutex;
MapTrackerState sState;

// Every zone's discovery and the hints change rarely and cost the most reads (Prime 3: 17 zones of ~30 words plus 72
// hint states): read them every kZoneEvery frames, and at once when the world changes; frames in between carry
// the last read over.
constexpr u32 kZoneEvery = 15;
u32 sZoneFrame = 0;

bool ZoneRefreshDue(const MapTrackerState& st) {
  // Only this (CPU) thread writes sState, so it may read it without the lock.
  if (++sZoneFrame < kZoneEvery && sState.valid && sState.world_id == st.world_id && sState.world_hi == st.world_hi)
    return false;
  sZoneFrame = 0;
  return true;
}

// Copies the n (word count at info+count_off, at most max) words at the pointer at info+data_off.
bool ReadWords(const GameRam& mem, u32 info, u32 count_off, u32 data_off, u32* out, u32 max) {
  const u32 n = mem.Read<u32>(info + count_off);
  const u32 data = mem.Read<u32>(info + data_off);
  if (n > max || (n != 0 && !InRam(data)))
    return false;
  for (u32 i = 0; i < n; i++)
    out[i] = mem.Read<u32>(data + 4 * i);
  return true;
}

bool ReadBits(const GameRam& mem, u32 info, u32 count_off, u32 data_off, u32 (&out)[4]) {
  return ReadWords(mem, info, count_off, data_off, out, 4);
}

// Appends the first word of each 8-byte entry of the vector at info+count_off/data_off to out[count..max).
bool AppendIds(const GameRam& mem, u32 info, u32 count_off, u32 data_off, u32* out, u32& count, u32 max) {
  const u32 n = mem.Read<u32>(info + count_off);
  const u32 data = mem.Read<u32>(info + data_off);
  if (n != 0 && !InRam(data))
    return false;
  const u32 take = std::min(n, max - count);
  for (u32 i = 0; i < take; i++)
    out[count++] = mem.Read<u32>(data + kDoorStride * i);
  return true;
}

// The map object ids a CMapWorldInfo records as done: opened doors, plus (Prime 2) used translators.
bool ReadDone(const GameRam& mem, u32 info, bool prime2, u32* out, u32& count, u32 max) {
  return AppendIds(mem, info, kDoorCount, kDoorData, out, count, max) &&
         (!prime2 || AppendIds(mem, info, kUsedCountMp2, kUsedDataMp2, out, count, max));
}

void ReadMapInfo(const GameRam& mem, u32 info, bool prime2, MapTrackerState& st) {
  if (!ReadBits(mem, info, kVisitedCount, kVisitedData, st.visited) ||
      !ReadBits(mem, info, kMappedCount, kMappedData, st.mapped) ||
      !ReadDone(mem, info, prime2, st.doors, st.door_count, kMapMaxDoors))
    return;
  st.map_info_ok = true;
}

void ReadStatus(const GameRam& mem, u32 ps, const StatusLayout& at, MapTrackerState& st) {
  if (ps == 0)
    return;
  if (at.beam != 0)
    st.beam = mem.Read<u32>(ps + at.beam);
  st.health = mem.Read<float>(ps + at.health);
  st.visor = mem.Read<u32>(ps + at.visor);
  const u32 base = ps + at.capacity;
  // CPowerUp is {amount, capacity}, and the slots start at CPlayerState+0x2c (the vector count, 41, is at
  // +0x28). Offset 0x30 is therefore slot 0's *capacity*. The amount is the word before it (base + 4 would be the
  // next slot's amount).
  // Prime 2 (RAM dumps 2026-11-23/24): CPowerUp is {amount, capacity, ?} (12 bytes), slot 0
  // at CPlayerState+0x58, 0x5c = slot 0's capacity: the same reads work. Slots 1 Dark Beam,
  // 2 Light Beam, 3 Annihilator, 4 Super Missile, 18 Bomb, 26 Seeker Launcher, 43 Power Bomb, 44 Missile.
  // Prime 3 (RAM dumps p3C/p3D 2026-11-26): the same 12-byte slots (0x58 = slot 0's capacity);
  // visor slots 11-14 (PrimeHack's prime_three_visors), Combat and Scan owned at the start.
  for (u32 i = 0; i < at.slots; i++) {
    st.powerups[i][0] = mem.Read<u32>(base + i * at.slot_size);      // capacity (= owned)
    st.powerups[i][1] = mem.Read<u32>(base + i * at.slot_size - 4);  // amount
  }
  st.status_ok = true;
}

// CGameState (Trilogy Prime 1 NTSC-U, RAM dumps 2026-11-22; pointer at 805c28b0):
//   +0x84 current MLVL, +0x88 world state count, +0x90 ptr to CWorldState[count], 0x24 bytes each:
//   +0x00 MLVL id, +0x04 current area, +0x10 ptr to that world's CMapWorldInfo (the same object as
//   state_manager+0x8c4 for the current world).
constexpr u32 kHintCount = 0x178, kHintData = 0x180, kHintIndex = 0x184, kHintStride = 0xc, kHintDisplaying = 2,
              kHintMax = 64;  // sanity bound (Prime 1 has 32 hints, Prime 2 42)
// Prime 2 CHintOptions in its CGameState (RAM dump mp2_H 2026-11-24, hint 7 shown): +0x94 count (42), +0x9c ptr to
// the same 0xc-byte SHintState records, +0xa0 current hint index (-1 none).
constexpr u32 kHintCountMp2 = 0x94, kHintDataMp2 = 0x9c, kHintIndexMp2 = 0xa0;
constexpr u32 kZoneCount = 0x88, kZoneData = 0x90, kZoneStride = 0x24, kZoneMlvl = 0x00, kZoneMapInfo = 0x10;
// Prime 2: the same CWorldState records (0x24 each, +0 MLVL, +0x10 CMapWorldInfo); count at +0x08, ptr at +0x10.
constexpr u32 kZoneCountMp2 = 0x08, kZoneDataMp2 = 0x10;

// CHintOptions (RAM dumps 2026-11-23, hint "Morphball Bomb" shown): +0x178 hint count (32), +0x180 ptr to
// SHintState[count], 0xc bytes each (+0 state: 0 none, 1 waiting, 2 displaying, 3 done/delayed), +0x184 index of
// the current hint (-1 none). The map shows the "?" while that hint is displaying. The hint table on the Kotlin
// side comes from R3ME01.
void ReadHint(const GameRam& mem, u32 gs, bool prime1, MapTrackerState& st) {
  const u32 hint_count = mem.Read<u32>(gs + (prime1 ? kHintCount : kHintCountMp2));
  const u32 hint_data = mem.Read<u32>(gs + (prime1 ? kHintData : kHintDataMp2));
  const s32 idx = static_cast<s32>(mem.Read<u32>(gs + (prime1 ? kHintIndex : kHintIndexMp2)));
  if (hint_count <= kHintMax && idx >= 0 && static_cast<u32>(idx) < hint_count && InRam(hint_data) &&
      mem.Read<u32>(hint_data + idx * kHintStride) == kHintDisplaying)
    st.hints[st.hint_count++] = static_cast<u32>(idx);
}

// Prime 3 CHintOptions in its CGameState (RAM dumps p3D-p3G 2026-11-26): +0x94 count (72), +0x9c ptr to SHintState
// records of 0x10 bytes (+0 state, +4 a timer). State 3 = active objective: the in-game map shows its "?" (p3F/p3G,
// Norion: the three generator hints 65-67 were 3 while the map showed "?" on Generators A/B/C); 5 = done (68 the
// generators' parent hint, 69 the Olympus meeting). Several can be active at once, so every state-3 hint is reported.
constexpr u32 kHintCountMp3 = 0x94, kHintDataMp3 = 0x9c, kHintStrideMp3 = 0x10, kHintActiveMp3 = 3, kHintMaxMp3 = 128;

void ReadHintsMp3(const GameRam& mem, u32 gs, MapTrackerState& st) {
  const u32 n = mem.Read<u32>(gs + kHintCountMp3);
  const u32 data = mem.Read<u32>(gs + kHintDataMp3);
  if (n > kHintMaxMp3 || !InRam(data))
    return;
  for (u32 i = 0; i < n && st.hint_count < kMapMaxHints; i++)
    if (mem.Read<u32>(data + i * kHintStrideMp3) == kHintActiveMp3)
      st.hints[st.hint_count++] = i;
}

void ReadZones(const GameRam& mem, u32 gs, bool prime1, MapTrackerState& st) {
  if (gs == 0)
    return;
  ReadHint(mem, gs, prime1, st);
  const u32 n = mem.Read<u32>(gs + (prime1 ? kZoneCount : kZoneCountMp2));
  const u32 data = mem.Read<u32>(gs + (prime1 ? kZoneData : kZoneDataMp2));
  const u32 station = prime1 ? kMapStation : kMapStationMp2;
  if (n > kMapMaxZones || (n != 0 && !InRam(data)))
    return;
  for (u32 i = 0; i < n; i++) {
    MapZoneState& z = st.zones[i];
    const u32 rec = data + i * kZoneStride;
    const u32 mlvl = mem.Read<u32>(rec + kZoneMlvl);
    z.mlvl = mlvl;
    const u32 info = mem.Read<u32>(rec + kZoneMapInfo);
    if (!InRam(info) || !ReadBits(mem, info, kVisitedCount, kVisitedData, z.visited) ||
        !ReadBits(mem, info, kMappedCount, kMappedData, z.mapped)) {
      z = {};  // unreadable: treat as nothing discovered (never reveal)
      z.mlvl = mlvl;
    } else {
      z.map_station = mem.Read<u8>(info + station) != 0 ? 1 : 0;
      if (!ReadDone(mem, info, !prime1, z.done, z.done_count, kMapZoneDone))
        z.done_count = 0;  // browsing shows its doors unopened rather than a partial list
    }
  }
  st.zone_count = n;
}

// Prime 3 CMapWorldInfo ([CStateManager+0x217c]; RAM dumps p3A/p3B 2026-11-26, G.F.S. Olympus):
// +0x00 MLVL id (u64), then bit vectors of {bit count, word count, capacity, ptr}: +0x18 visited rooms (entering a
// new room set its bit), +0x28 mapped rooms, +0x38 (always 0 so far), +0x48 done map objects (512 bits, indexed by
// the world's SAVW door table: opening a door set both sides' bits). Bits are LSB first, like Prime 1/2.
constexpr u32 kVisitedWordsMp3 = 0x1c, kVisitedDataMp3 = 0x24, kMappedWordsMp3 = 0x2c, kMappedDataMp3 = 0x34;
constexpr u32 kDoneWordsMp3 = 0x4c, kDoneDataMp3 = 0x54, kDoneMaxWordsMp3 = 16;

// Visited/mapped bits and done objects of a Prime 3 CMapWorldInfo. Done objects are sent as bit indices (the app
// turns them into editor ids with the world's SAVW table), at most max of them.
bool ReadMapBitsMp3(const GameRam& mem, u32 info, u32 (&visited)[4], u32 (&mapped)[4], u32* out, u32& count, u32 max) {
  u32 done[kDoneMaxWordsMp3] = {};
  if (!ReadBits(mem, info, kVisitedWordsMp3, kVisitedDataMp3, visited) ||
      !ReadBits(mem, info, kMappedWordsMp3, kMappedDataMp3, mapped) ||
      !ReadWords(mem, info, kDoneWordsMp3, kDoneDataMp3, done, kDoneMaxWordsMp3))
    return false;
  for (u32 w = 0; w < kDoneMaxWordsMp3; w++)
    for (u32 b = done[w]; b != 0 && count < max; b &= b - 1)  // set bits only, lowest first
      out[count++] = w * 32 + static_cast<u32>(std::countr_zero(b));
  return true;
}

void ReadMapInfoMp3(const GameRam& mem, u32 info, MapTrackerState& st) {
  // The object must belong to the current world (it is replaced on a world change).
  if (mem.Read<u32>(info) != st.world_hi || mem.Read<u32>(info + 4) != st.world_id)
    return;
  st.map_info_ok = ReadMapBitsMp3(mem, info, st.visited, st.mapped, st.doors, st.door_count, kMapMaxDoors);
}

// Prime 3 CGameState ([8066fcfc], RAM dump p3D 2026-11-26): +0x08 current MLVL (u64),
// +0x18 world state count (17: the 16 map worlds + one without a map), +0x20 ptr to CWorldState[count], 0x38 bytes
// each: +0x00 MLVL id (u64), +0x1c ptr to that world's CMapWorldInfo (the current world's is Fields::map_info).
// Map Station used = the byte at CMapWorldInfo+0x75 (dumps p3F/p3G 2026-11-26: Norion's station, 0 -> 1; the mapped
// bits only gained the station room, as in Prime 1). Active objectives: ReadHintsMp3.
constexpr u32 kZoneCountMp3 = 0x18, kZoneDataMp3 = 0x20, kZoneStrideMp3 = 0x38, kZoneMapInfoMp3 = 0x1c;
constexpr u32 kMapStationMp3 = 0x75;
// Script layers (dumps p3G-p3K 2026-11-27): CWorldState+0x30 -> object with +0x08 room count, +0x10 ptr to 16-byte
// records {u32 layer count, u32 ?, u64 active bits}, one per room in MLVL order (the defaults are the MLVL's layer
// flags). A landing site's "Ship Landed" layer is on only while the gunship is parked there. Layers 0-31 only (every
// "Ship Landed" layer is below 16).
constexpr u32 kLayersMp3 = 0x30, kLayerCount = 0x08, kLayerData = 0x10, kLayerStride = 0x10, kLayerBitsLo = 0x0c;

void ReadLayersMp3(const GameRam& mem, u32 rec, MapZoneState& z) {
  const u32 obj = mem.Read<u32>(rec + kLayersMp3);
  if (!InRam(obj))
    return;
  const u32 n = mem.Read<u32>(obj + kLayerCount);
  const u32 data = mem.Read<u32>(obj + kLayerData);
  if (n > kMapMaxAreas || (n != 0 && !InRam(data)))
    return;
  for (u32 a = 0; a < n; a++)
    z.layers[a] = mem.Read<u32>(data + a * kLayerStride + kLayerBitsLo);
  z.layer_count = n;
}

void ReadZonesMp3(const GameRam& mem, u32 gs, MapTrackerState& st) {
  if (gs == 0)
    return;
  ReadHintsMp3(mem, gs, st);
  const u32 n = mem.Read<u32>(gs + kZoneCountMp3);
  const u32 data = mem.Read<u32>(gs + kZoneDataMp3);
  if (n > kMapMaxZones || (n != 0 && !InRam(data)))
    return;
  for (u32 i = 0; i < n; i++) {
    MapZoneState& z = st.zones[i];
    const u32 rec = data + i * kZoneStrideMp3;
    z.mlvl_hi = mem.Read<u32>(rec);
    z.mlvl = mem.Read<u32>(rec + 4);
    const u32 info = mem.Read<u32>(rec + kZoneMapInfoMp3);
    if (!InRam(info) || !ReadMapBitsMp3(mem, info, z.visited, z.mapped, z.done, z.done_count, kMapZoneDone)) {
      const u32 hi = z.mlvl_hi, lo = z.mlvl;
      z = {};  // unreadable: treat as nothing discovered (never reveal)
      z.mlvl_hi = hi;
      z.mlvl = lo;
    } else {
      z.map_station = mem.Read<u8>(info + kMapStationMp3) != 0 ? 1 : 0;
    }
    ReadLayersMp3(mem, rec, z);
  }
  st.zone_count = n;
}

// One frame's values. Returns whether the zones and hints were read this frame too (ZoneRefreshDue).
bool ReadGame(const GameRam& mem, Game game, MapTrackerState& st) {
  const Fields f = FindFields(mem, game);
  if (f.player == 0 || f.world_id == 0 || f.cur_area == 0)
    return false;
  const bool prime1 = game == Game::PRIME_1, prime3 = game == Game::PRIME_3;
  if (prime3)
    st.world_hi = mem.Read<u32>(f.world_id);
  st.world_id = mem.Read<u32>(f.world_id + (prime3 ? 4 : 0));
  for (u32 i = 0; i < 12; i++)
    st.xf[i] = mem.Read<float>(f.xf + 4 * i);
  st.cur_area = mem.Read<u32>(f.cur_area);
  // The player transform spins with the rolling Morph Ball; the map uses this to ignore it.
  st.ball_state = mem.Read<u32>(f.ball_state);
  if (f.map_info != 0) {
    if (prime3)
      ReadMapInfoMp3(mem, f.map_info, st);
    else
      ReadMapInfo(mem, f.map_info, !prime1, st);
  }
  ReadStatus(mem, f.player_state, prime1 ? kStatusMp1 : prime3 ? kStatusMp3 : kStatusMp2, st);
  st.valid = true;
  const bool zones = ZoneRefreshDue(st);
  if (zones && prime3)
    ReadZonesMp3(mem, f.game_state, st);
  else if (zones)
    ReadZones(mem, f.game_state, prime1, st);
  return zones;
}

// PHR_MAPCHECK=FILE (PC test aid): the places FindFields gives against PrimeHack's address table, every frame; a line in
// FILE for each new difference and a count every 300 frames.
void CheckFields(const Core::CPUThreadGuard& guard, const GameRam& ram, Game game, Region region) {
  static const char* const path = std::getenv("PHR_MAPCHECK");
  if (path == nullptr)
    return;
  static std::FILE* const out = std::fopen(path, "w");
  static u32 frames = 0, with_player = 0, differences = 0;
  if (out == nullptr)
    return;
  const Fields f = FindFields(ram, game);
  const AddressDB* const db = GetAddressDB();
  const auto old = [&](const char* name) {
    const u32 a = db->lookup_dynamic_address(guard, game, region, name);
    return InRam(a) ? a : 0;
  };
  const u32 player = old("player"), ps = old("powerups_array");
  const StatusLayout& at = game == Game::PRIME_1 ? kStatusMp1 : game == Game::PRIME_2 ? kStatusMp2 : kStatusMp3;
  const u32 gs = guard.GetSystem().GetMemory().Read_U32(db->lookup_address(game, region, "beamvisor_menu_base") &
                                                         0x3fffffff);
  const struct { const char* name; u32 now, then; } rows[] = {
      {"player", f.player, player},
      {"xf", f.xf, player ? player + db->lookup_address(game, region, "xf_offset") : 0},
      {"ball_state", f.ball_state, old("ball_state")},
      {"world_id", f.world_id, old("world_id")},
      {"cur_area", f.cur_area, old(game == Game::PRIME_3 ? "area_id" : "cur_area")},
      {"map_world_info", f.map_info, old("map_world_info")},
      {"player_state", f.player_state, ps},
      {"game_state", f.game_state, InRam(gs) ? gs : 0},
      {"health", ps ? ps + at.health : 0, old("health")},
      {"visor", ps ? ps + at.visor : 0, old("active_visor")},
      {"beam", ps && at.beam ? ps + at.beam : 0, old("cur_beam")},
      {"powerups", at.capacity, db->lookup_address(game, region, "powerups_offset")},
      {"slot size", at.slot_size, db->lookup_address(game, region, "powerups_size")},
  };
  for (const auto& r : rows) {
    if (r.now != r.then && differences++ < 200)
      std::fprintf(out, "game %d frame %u: %s %08x, table %08x\n", static_cast<int>(game), frames, r.name, r.now, r.then);
  }
  with_player += f.player != 0;
  if (++frames % 300 == 0) {
    const MapTrackerState& st = sState;  // written by this thread only
    std::fprintf(out, "game %d: %u frames, %u with a player, %u differences; world %08x%08x area %u health %.1f visor %u beam %u "
                      "ball %u doors %u zones %u hints %u map %d status %d pos %.2f %.2f %.2f\n",
                 static_cast<int>(game), frames, with_player, differences, st.world_hi, st.world_id, st.cur_area, st.health,
                 st.visor, st.beam, st.ball_state, st.door_count, st.zone_count, st.hint_count, st.map_info_ok, st.status_ok,
                 st.xf[3], st.xf[7], st.xf[11]);
  }
  std::fflush(out);
}

// Touch requests ([0] beam, [1] visor): slot + time, so a tap that can't be served right away
// (e.g. in Morph Ball) doesn't fire much later. Lock-free: polled by the CPU thread every frame.
using Clock = std::chrono::steady_clock;
constexpr auto kTouchTimeout = std::chrono::seconds(1);
std::atomic<int> sTouchSlot[2] = {-1, -1};
std::atomic<Clock::rep> sTouchTime[2] = {0, 0};

}  // namespace

int TakeTouchSwitch(bool visor) {
  const int which = visor ? 1 : 0;
  // Polled every frame: a plain load keeps the common no-request case free of read-modify-writes.
  if (sTouchSlot[which].load(std::memory_order_relaxed) < 0)
    return -1;
  const int slot = sTouchSlot[which].exchange(-1, std::memory_order_acquire);
  const Clock::duration age =
      Clock::now().time_since_epoch() - Clock::duration(sTouchTime[which].load(std::memory_order_relaxed));
  return slot >= 0 && age < kTouchTimeout ? slot : -1;
}

void RequestTouchSwitch(bool visor, int slot) {
  if (slot < 0 || slot > 3)
    return;
  const int which = visor ? 1 : 0;
  sTouchTime[which].store(Clock::now().time_since_epoch().count(), std::memory_order_relaxed);
  sTouchSlot[which].store(slot, std::memory_order_release);
}

void SetMapTrackerEnabled(bool enabled) {
  sEnabled = enabled;
  std::lock_guard lk(sMutex);
  sState = {};
}

void UpdateMapTracker(const Core::CPUThreadGuard& guard, Game game, Region region) {
  if (!sEnabled.load(std::memory_order_relaxed))
    return;
  // Every frame, time-stamped: the map interpolates Samus between this sample and the previous one.
  MapTrackerState st;
  st.time_ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
  bool zones = false;
  if (region == Region::NTSC_U && (game == Game::PRIME_1 || game == Game::PRIME_2 || game == Game::PRIME_3)) {
    const GameRam ram(guard);
    zones = ReadGame(ram, game, st);
    CheckFields(guard, ram, game, region);
  }
  std::lock_guard lk(sMutex);
  if (st.valid && !zones) {
    st.zone_count = sState.zone_count;
    std::copy_n(sState.zones, sState.zone_count, st.zones);
    st.hint_count = sState.hint_count;
    std::copy_n(sState.hints, sState.hint_count, st.hints);
  }
  // The previous sample (or this one again after a gap, so the map never blends across one).
  const bool chain =
      sState.valid && st.valid && sState.world_id == st.world_id && sState.world_hi == st.world_hi;
  std::memcpy(st.prev_xf, chain ? sState.xf : st.xf, sizeof(st.prev_xf));
  st.prev_time_ns = chain ? sState.time_ns : st.time_ns;
  sState = st;
}

MapTrackerState GetMapTrackerState() {
  std::lock_guard lk(sMutex);
  return sState;
}

}  // namespace prime
