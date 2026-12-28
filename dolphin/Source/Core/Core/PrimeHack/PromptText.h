#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Prime Recomp: the games' beam and visor hints name the Wii Remote's - and + menus, which PrimeHack turns off by default.
// This writes the hints for the buttons that the player has set instead. Plain text in, plain text out: no emulator state, so
// that tools/prompt_text can test it on its own.
namespace prime {

enum class PromptGame { Prime1, Prime2, Prime3 };

struct PromptBinding {
  enum class State {
    Unbound,  // no button set
    Unknown,  // set, but to something that has no short name (a formula, three buttons at once, ...)
    Bound,    // one button, or two that are pressed together
  };
  State state = State::Unbound;
  std::vector<std::string> names;  // "L1", "D-pad Right": one or two
};

struct PromptSettings {
  std::array<PromptBinding, 4> beams;   // in PrimeHack's order (see FpsControls.cpp)
  std::array<PromptBinding, 4> visors;
  // Next and Previous Beam / Visor: named when a beam or visor has no button of its own
  PromptBinding next_beam, previous_beam, next_visor, previous_visor;
  PromptBinding shoot;
  bool beam_menu = false;               // the game's own menus are on: its hints are right as they are
  bool visor_menu = false;
  std::array<bool, 4> visor_owned = {true, true, true, true};
};

// What the player has to press for one of Dolphin's input expressions.
PromptBinding ParsePromptBinding(std::string_view expression);

// Whether there is anything in the text that RewritePrompt could change (for some settings): the settings are only needed then.
bool HasPrompt(PromptGame game, std::string_view text);

// The phrases that RewritePrompt looks for (for the test).
std::vector<std::string> PromptPhrases(PromptGame game);

// The hint for these settings, or nothing if the game's own text stays. Text is UTF-8, with the game's markup (&image=...;).
std::optional<std::string> RewritePrompt(PromptGame game, std::string_view text, const PromptSettings& settings);

// Puts a text into a zone of the game's memory and gives its place there, or nothing if it is too long. The same text gets the same
// place again. What is in use is only noted in the zone itself, so that it always belongs to the texts that are there: a save state
// brings back both, and a hint that was on the screen when it was made stays whole. When the zone is full it starts again.
std::optional<uint32_t> PlacePrompt(std::span<uint8_t> zone, std::string_view bytes);

}  // namespace prime
