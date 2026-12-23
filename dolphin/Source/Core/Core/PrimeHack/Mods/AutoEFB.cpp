#include "Core/PrimeHack/Mods/AutoEFB.h"

#include "Core/PrimeHack/PrimeUtils.h"

#include "Common/Config/Config.h"
#include "Core/Config/GraphicsSettings.h"

namespace prime {

void AutoEFB::run_mod(Game game, Region) {
  if (game != Game::PRIME_2 &&
      game != Game::PRIME_3 &&
      game != Game::PRIME_3_STANDALONE &&
      game != Game::PRIME_2_GCN) {
    // (Prime Recomp: not left on after Prime 3)
    if (Config::Get(Config::GFX_HACK_SMALL_EFB_COPIES_TO_RAM))
      Config::SetCurrent(Config::GFX_HACK_SMALL_EFB_COPIES_TO_RAM, false);
    return;
  }

  bool should_use = false;

  if (game == Game::PRIME_2) {
    LOOKUP_DYN(active_visor);
    should_use = read32(active_visor) != 2u;
  } else if (game == Game::PRIME_3 || game == Game::PRIME_3_STANDALONE) {
    LOOKUP_DYN(active_visor);
    should_use = read32(active_visor) != 1u;
  } else if (game == Game::PRIME_2_GCN) {
    LOOKUP_DYN(player);
    should_use = !read32(player + 0x3d0);
  }

  // Prime Recomp: Prime 3 keeps EFB copies on the GPU and sends only the small ones (the Scan Visor's probes around the reticle)
  // to RAM: the full-screen copies made each frame cost a GPU wait each (Scan Visor in the high 40s fps on the Thor).
  if (game == Game::PRIME_3 || game == Game::PRIME_3_STANDALONE) {
    if (!GetEFBTexture())
      SetEFBToTexture(true);
    if (Config::Get(Config::GFX_HACK_SMALL_EFB_COPIES_TO_RAM) != !should_use)
      Config::SetCurrent(Config::GFX_HACK_SMALL_EFB_COPIES_TO_RAM, !should_use);
    return;
  }
  if (Config::Get(Config::GFX_HACK_SMALL_EFB_COPIES_TO_RAM))
    Config::SetCurrent(Config::GFX_HACK_SMALL_EFB_COPIES_TO_RAM, false);

  if (GetEFBTexture() != should_use) {
    SetEFBToTexture(should_use);
  }
}

bool AutoEFB::init_mod(Game, Region) {
  return true;
}

} // namespace prime
