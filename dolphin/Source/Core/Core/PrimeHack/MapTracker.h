// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Core/PrimeHack/PrimeMod.h"

namespace Core
{
class CPUThreadGuard;
}

namespace prime {

// PrimeMap (Android bottom screen): live Metroid Prime (Trilogy) state for the area map.
// Snapshotted on the CPU thread once per frame while a map is shown, read by the UI via JNI.
constexpr u32 kMapMaxDoors = 512;
constexpr u32 kMapPowerups = 48;  // CPlayerState powerup slots: Prime 1 has 41, Prime 2 48 (missiles = 44)
constexpr u32 kMapZoneDone = 192;  // per zone: opened doors + used translators (Temple Grounds: ~50)
constexpr u32 kMapMaxZones = 20;  // CGameState world states (Prime 1 has 8 incl. the intro, Prime 2 12, Prime 3 17)
constexpr u32 kMapMaxAreas = 64;  // rooms per zone (Prime 3's largest has 40)
constexpr u32 kMapMaxHints = 16;  // hints shown at once (Prime 1/2: one; Prime 3: every active objective, e.g. 3 generators)

// Discovery of one zone (MLVL), for browsing other zones' maps without spoilers.
struct MapZoneState {
  u32 mlvl = 0;
  u32 mlvl_hi = 0;      // Prime 3: high word of the 64-bit MLVL id
  u32 visited[4] = {};
  u32 mapped[4] = {};
  u32 map_station = 0;  // the zone's Map Station was used: every room it covers is known
  u32 done_count = 0;   // the zone's done map objects (as MapTrackerState::doors), for browsing it
  u32 done[kMapZoneDone] = {};
  u32 layer_count = 0;  // Prime 3: per room, the low word of its script layer bits (bit i = layer i active)
  u32 layers[kMapMaxAreas] = {};
};

struct MapTrackerState {
  bool valid = false;        // player + world found
  u32 world_id = 0;          // MLVL asset id (Prime 3: its low word)
  u32 world_hi = 0;          // Prime 3: high word of the 64-bit MLVL id (0 in Prime 1/2)
  float xf[12] = {};         // player transform, 3x4 row-major
  bool map_info_ok = false;  // CMapWorldInfo read
  u32 cur_area = 0xffffffff;
  u32 visited[4] = {};       // bit i (LSB first) of word i/32 = area i
  u32 mapped[4] = {};
  bool status_ok = false;    // CPlayerState read
  float health = 0;
  u32 beam = 0;              // 0 power, 1 ice, 2 wave, 3 plasma
  u32 visor = 0;             // 0 combat, 1 x-ray, 2 scan, 3 thermal
  u32 ball_state = 0;        // CPlayer morph state: 0 standing, 1 morphed, 2/3 morphing/unmorphing
  u32 powerups[kMapPowerups][2] = {};  // the two words of each slot (first = owned/capacity)
  u32 door_count = 0;        // done map objects: opened doors (both sides), Prime 2 also used translators
  u32 doors[kMapMaxDoors] = {};
  u32 zone_count = 0;        // every zone's discovery (CGameState world states)
  MapZoneState zones[kMapMaxZones] = {};
  u32 hint_count = 0;        // hints shown on the in-game map ("?"): indices into the game's HINT table
  u32 hints[kMapMaxHints] = {};
  // When this sample was taken (steady_clock = CLOCK_MONOTONIC, the clock of Android's System.nanoTime and
  // Choreographer), and the previous frame's sample: the map draws Samus about one game frame behind,
  // interpolating between the two, because game frames (60/s) don't line up with the display's refreshes.
  s64 time_ns = 0;
  s64 prev_time_ns = 0;
  float prev_xf[12] = {};
};

void SetMapTrackerEnabled(bool enabled);
void UpdateMapTracker(const Core::CPUThreadGuard& guard, Game game, Region region);
MapTrackerState GetMapTrackerState();

// Beam/visor buttons on the map panel. slot = the hotkey index (0..3, the order PrimeHack's
// beam/visor hotkeys use). get_beam_switch/get_visor_switch take a request once, within ~1 s;
// TakeTouchSwitch returns -1 when none is pending.
void RequestTouchSwitch(bool visor, int slot);
int TakeTouchSwitch(bool visor);

}  // namespace prime
