#include "Core/PrimeHack/PromptText.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace prime {
namespace {

// ---- Input expressions -------------------------------------------------------------------------------------------------

// Inputs that are pressed together. unknown: something is in there that is not simply a button.
struct Combo {
  std::vector<std::string> inputs;
  bool unknown = false;
  bool ordered = false;  // the first one is held first
};
using Combos = std::vector<Combo>;  // any one of them will do

constexpr size_t MAX_COMBOS = 64;
constexpr int MAX_DEPTH = 32;

class ExpressionReader {
public:
  explicit ExpressionReader(std::string_view text) : m_text(text) {}

  Combos Read() {
    Combos result = Or(0);
    Skip();
    // An operator that is not handled here (+, ^, ?, ...): the whole is a formula
    if (m_pos < m_text.size())
      return {Combo{{}, true}};
    return result;
  }

private:
  static Combos Unknown() { return {Combo{{}, true}}; }

  void Skip() {
    while (m_pos < m_text.size()) {
      if (std::isspace(static_cast<unsigned char>(m_text[m_pos]))) {
        m_pos++;
      } else if (m_text.substr(m_pos, 2) == "/*") {
        const size_t end = m_text.find("*/", m_pos + 2);
        m_pos = end == std::string_view::npos ? m_text.size() : end + 2;
      } else {
        break;
      }
    }
  }

  bool Take(char c) {
    Skip();
    if (m_pos >= m_text.size() || m_text[m_pos] != c)
      return false;
    m_pos++;
    return true;
  }

  Combos Or(int depth) {
    Combos result = And(depth);
    while (Take('|')) {
      for (Combo& c : And(depth)) {
        if (result.size() < MAX_COMBOS)
          result.push_back(std::move(c));
      }
    }
    return result;
  }

  Combos And(int depth) {
    Combos result = Unary(depth);
    while (Take('&')) {
      const Combos right = Unary(depth);
      Combos both;
      for (const Combo& a : result) {
        for (const Combo& b : right) {
          if (both.size() >= MAX_COMBOS)
            break;
          Combo c = a;
          c.inputs.insert(c.inputs.end(), b.inputs.begin(), b.inputs.end());
          c.unknown |= b.unknown;
          c.ordered |= b.ordered;
          both.push_back(std::move(c));
        }
      }
      result = std::move(both);
    }
    return result;
  }

  Combos Unary(int depth) {
    if (depth > MAX_DEPTH) {
      m_pos = m_text.size();
      return Unknown();
    }
    if (Take('!')) {
      // "while L1 is not held": nothing to press
      const Combos inner = Unary(depth + 1);
      const bool unknown = std::any_of(inner.begin(), inner.end(), [](const Combo& c) { return c.unknown; });
      return {Combo{{}, unknown}};
    }
    if (Take('('))
      return Closed(Or(depth + 1));
    if (Take('@'))
      return Hotkey();
    return Input();
  }

  Combos Closed(Combos inner) {
    if (Take(')'))
      return inner;
    SkipToClosing();
    return Unknown();
  }

  // @(L1+Up): what Dolphin writes when two buttons are pressed one after the other while a control is being set
  Combos Hotkey() {
    if (!Take('('))
      return Unknown();
    Combo all{{}, false, true};
    do {
      const Combos one = Input();
      all.inputs.insert(all.inputs.end(), one[0].inputs.begin(), one[0].inputs.end());
      all.unknown |= one[0].unknown;
    } while (Take('+'));
    return Closed({all});
  }

  Combos Input() {
    Skip();
    if (m_pos >= m_text.size())
      return Unknown();
    if (m_text[m_pos] == '`') {
      const size_t end = m_text.find('`', m_pos + 1);
      if (end == std::string_view::npos) {
        m_pos = m_text.size();
        return Unknown();
      }
      std::string name(m_text.substr(m_pos + 1, end - m_pos - 1));
      m_pos = end + 1;
      return {Combo{{std::move(name)}, false}};
    }
    const size_t start = m_pos;
    while (m_pos < m_text.size() && std::isalpha(static_cast<unsigned char>(m_text[m_pos])))
      m_pos++;
    if (m_pos == start) {  // a number, a variable, an operator
      while (m_pos < m_text.size() && (std::isalnum(static_cast<unsigned char>(m_text[m_pos])) || m_text[m_pos] == '.' || m_text[m_pos] == '$'))
        m_pos++;
      return Unknown();
    }
    std::string name(m_text.substr(start, m_pos - start));
    if (m_pos < m_text.size() && std::isdigit(static_cast<unsigned char>(m_text[m_pos])))
      return Unknown();
    if (Take('(')) {  // a function: toggle(...), hold(...)
      SkipToClosing();
      return Unknown();
    }
    return {Combo{{std::move(name)}, false}};
  }

  void SkipToClosing() {
    int open = 1;
    while (m_pos < m_text.size() && open > 0) {
      const char c = m_text[m_pos++];
      if (c == '`') {
        const size_t end = m_text.find('`', m_pos);
        m_pos = end == std::string_view::npos ? m_text.size() : end + 1;
      } else if (c == '(') {
        open++;
      } else if (c == ')') {
        open--;
      }
    }
  }

  std::string_view m_text;
  size_t m_pos = 0;
};

// Android's names (the same as in PromptSync.kt): 0/1 left stick, 11/14 right stick, 15/16 the D-pad on most gamepads,
// 17/23 and 18/22 the triggers.
constexpr std::pair<std::string_view, std::string_view> INPUT_NAMES[] = {
    {"Up", "D-pad Up"}, {"Down", "D-pad Down"}, {"Left", "D-pad Left"}, {"Right", "D-pad Right"},
    {"Axis 16-", "D-pad Up"}, {"Axis 16+", "D-pad Down"}, {"Axis 15-", "D-pad Left"}, {"Axis 15+", "D-pad Right"},
    {"Axis 17+", "L2"}, {"Axis 23+", "L2"}, {"Axis 18+", "R2"}, {"Axis 22+", "R2"},
    {"Axis 0-", "Left Stick Left"}, {"Axis 0+", "Left Stick Right"}, {"Axis 1-", "Left Stick Up"}, {"Axis 1+", "Left Stick Down"},
    {"Axis 11-", "Right Stick Left"}, {"Axis 11+", "Right Stick Right"}, {"Axis 14-", "Right Stick Up"}, {"Axis 14+", "Right Stick Down"},
};

// The name to show, or empty
std::string InputName(std::string_view input) {
  if (const size_t colon = input.rfind(':'); colon != std::string_view::npos && colon + 1 < input.size())
    input.remove_prefix(colon + 1);  // "Android/1/Odin Controller:Button L1"
  for (const auto& [name, shown] : INPUT_NAMES) {
    if (input == name)
      return std::string(shown);
  }
  if (input.starts_with("Axis ") || input.starts_with("Full Axis ") || input.starts_with("Motor "))
    return {};
  // "Button Y" -> "Y", but "Button 5" (gamepads that Android has no names for) stays
  if (input.starts_with("Button ") && (input.size() == 7 || !std::all_of(input.begin() + 7, input.end(), [](char c) { return c >= '0' && c <= '9'; })))
    input.remove_prefix(7);
  // & and ; belong to the games' markup
  if (input.empty() || input.size() > 20 ||
      !std::all_of(input.begin(), input.end(), [](char c) { return c >= ' ' && c <= '~' && c != '&' && c != ';'; }))
    return {};
  return std::string(input);
}

// Two buttons that were set by pressing them at once are stored by the alphabet. The one to hold is a shoulder button, and never a
// direction: "Hold D-pad Right and press L1" would first do what D-pad Right does alone.
int HoldRank(std::string_view name) {
  if (name == "L1" || name == "L2" || name == "R1" || name == "R2")
    return 0;
  return name.starts_with("D-pad ") || name.starts_with("Left Stick ") || name.starts_with("Right Stick ") ? 2 : 1;
}

// ---- Hints -------------------------------------------------------------------------------------------------------------

struct GameWords {
  std::string_view minus, plus, shoot;
  std::array<std::string_view, 4> beams, visors;
};

constexpr GameWords WORDS[] = {
    {"&image=SI,0.7,0.68,DD924E6B;", "&image=SI,0.7,0.68,660279AF;", "&image=SI,1.0,0.68,FD49A515;",
     {"Power Beam", "Wave Beam", "Ice Beam", "Plasma Beam"}, {"Combat Visor", "Scan Visor", "Thermal Visor", "X-Ray Visor"}},
    {"&image=SI,0.7,0.68,E2F4B915;", "&image=SI,0.7,0.68,B5F3DA09;", "&image=SI,1.0,0.68,574CDE37;",
     {"Power Beam", "Dark Beam", "Light Beam", "Annihilator Beam"}, {"Combat Visor", "Scan Visor", "Dark Visor", "Echo Visor"}},
    {"&image=0x67E306E5055AD34F;", "", "&image=0xE15BA218BC67C381;",
     {}, {"Combat Visor", "Scan Visor", "Command Visor", "X-Ray Visor"}},
};

constexpr int P1 = 1, P2 = 2, P3 = 4;

// In from: {-} {+} {shoot} are the game's icons.
// In to: {P:v1} "Press Y" / "Hold L1 and press D-pad Right" for visor 1 (b: beam); {p:..} the same in the middle of a sentence;
// {n:v1} only the buttons; {combat} "Press L1 + D-pad Up or R2"; {beams} "Use" and the buttons of all beams; {visors} a list.
struct Rule {
  int games;
  std::string_view from, to;
};

constexpr Rule RULES[] = {
    // Hints on the screen
    {P1 | P2 | P3, "Move cursor into the top zone and release {-} to enter Scan Visor.", "{P:v1} to enter Scan Visor."},
    {P1 | P2, "Press {-} or {shoot} to return to the Combat Visor.", "{combat} to return to the Combat Visor."},
    {P1 | P2, "Use the Scan Visor {-} to ", "Use the Scan Visor ({n:v1}) to "},
    {P1, "Press and Hold {-}  then point left to switch to the Thermal Visor.", "{P:v2} to switch to the Thermal Visor."},
    {P2, "Press and hold {+} then left to select the Dark Beam.", "{P:b1} to select the Dark Beam."},
    {P2, "Press and hold {+} then right to select the Light Beam.", "{P:b2} to select the Light Beam."},
    {P2, "Use {+} to switch Beam Weapons.", "{beams} to switch Beam Weapons."},
    {P3, "Push and hold {-} to bring up\nVisor Select.", "{visors}"},
    {P3, "Press {shoot} or {-} to go back \ninto Combat Visor.", "{combat} to go back \ninto Combat Visor."},
    {P3, "Move cursor into the lower-right zone and release {-} to enter Command Visor.", "{P:v2} to enter Command Visor."},
    {P3, "Move cursor into the lower-left zone and release {-} to enter X-Ray Visor.", "{P:v3} to enter X-Ray Visor."},
    // New items
    {P1 | P2, "Press {-} then point left to activate Visor.", "{P:v2} to activate Visor."},
    {P1 | P2, "Press {-} then point right to activate Visor.", "{P:v3} to activate Visor."},
    {P1, "Press {+} then point up to switch to the Wave Beam.", "{P:b1} to switch to the Wave Beam."},
    {P1, "Press {+} then point left to switch to the Ice Beam.", "{P:b2} to switch to the Ice Beam."},
    {P1, "Press {+} then point right to switch to the Plasma Beam.", "{P:b3} to switch to the Plasma Beam."},
    {P2, "Press {+} then point left to switch to the Dark Beam.", "{P:b1} to switch to the Dark Beam."},
    {P2, "Press {+} then point right to switch to the Light Beam.", "{P:b2} to switch to the Light Beam."},
    {P2, "Press {+} then point up to switch to the Annihilator Beam.", "{P:b3} to switch to the Annihilator Beam."},
    {P3, "Press and hold {-} and point to the lower-left zone to enter X-Ray Visor.", "{P:v3} to enter X-Ray Visor."},
    {P3, "Push and hold {-} to bring up Visor Select. Move cursor into the right zone and release {-} to enter Command Visor.", "{P:v2} to enter Command Visor."},
    // Log book
    {P1 | P2, "Press {-} to select the Combat Visor.", "{P:v0} to select the Combat Visor."},
    {P1, "Press {-} to select the Scan Visor.", "{P:v1} to select the Scan Visor."},
    {P1, "Press {-} to select the Thermal Visor.", "{P:v2} to select the Thermal Visor."},
    {P1, "Press {-} to select the X-Ray Visor.", "{P:v3} to select the X-Ray Visor."},
    {P1, "Use {-} to select another available Visor or press {shoot}", "Press {shoot}"},
    {P2, "Hold {-} to select another available Visor or press {shoot}", "Press {shoot}"},
    {P2, "Hold {-} and point up to select the Scan Visor.", "{P:v1} to select the Scan Visor."},
    {P2, "Hold {-} and point left to select the Dark Visor.", "{P:v2} to select the Dark Visor."},
    {P2, "Hold {-} and point right to select the Echo Visor.", "{P:v3} to select the Echo Visor."},
    {P1 | P2, "Press {+} to select the Power Beam ", "{P:b0} to select the Power Beam "},
    {P1, "Press {+} to select the Wave Beam ", "{P:b1} to select the Wave Beam "},
    {P1, "Press {+} to select the Ice Beam ", "{P:b2} to select the Ice Beam "},
    {P1, "Press {+} to select the Plasma Beam ", "{P:b3} to select the Plasma Beam "},
    {P2, "Hold {+} and point left to select the Dark Beam ", "{P:b1} to select the Dark Beam "},
    {P2, "Hold {+} and point right to select the Light Beam ", "{P:b2} to select the Light Beam "},
    {P2, "Hold {+} and point up to select the Annihilator Beam ", "{P:b3} to select the Annihilator Beam "},
    {P2, "press &image=SA,3.0,0.6,0.85,ADCBEDAE,17EB2A51; to select the Dark Beam,", "{p:b1} to select the Dark Beam,"},
    {P2, "press &image=SA,3.0,0.6,0.85,ADCBEDAE,C83111AA; to select the Light Beam,", "{p:b2} to select the Light Beam,"},
    {P2, "press &image=SA,3.0,0.6,0.85,73E9B3B2,ADCBEDAE; to select the Annihilator Beam,", "{p:b3} to select the Annihilator Beam,"},
    {P3, "Push and hold {-} to bring up Visor Select. Move the cursor into the middle zone and release {-} to enter Combat Visor.", "{P:v0} to enter Combat Visor."},
    {P3, "Push and hold {-} to bring up Visor Select. Move the cursor into the top zone and release {-} to enter Scan Visor.", "{P:v1} to enter Scan Visor."},
    {P3, "Push and hold {-} to bring up Visor Select. Move the cursor into the lower-right zone and release {-} to enter Command Visor.", "{P:v2} to enter Command Visor."},
    {P3, "Push and hold {-} to bring up Visor Select. Move the cursor into the lower-left zone and release {-} to enter X-Ray Visor.", "{P:v3} to enter X-Ray Visor."},
};

void ReplaceAll(std::string& s, std::string_view from, std::string_view to) {
  for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size())
    s.replace(at, from.size(), to);
}

// The rules of one game, with its icons filled in
struct Phrase {
  std::string from;
  std::string_view to;
};

const std::vector<Phrase>& Phrases(PromptGame game) {
  static const std::array<std::vector<Phrase>, 3> all = [] {
    std::array<std::vector<Phrase>, 3> result;
    for (size_t i = 0; i < result.size(); i++) {
      for (const Rule& rule : RULES) {
        if (!(rule.games & (1 << i)))
          continue;
        std::string from(rule.from);
        ReplaceAll(from, "{-}", WORDS[i].minus);
        ReplaceAll(from, "{+}", WORDS[i].plus);
        ReplaceAll(from, "{shoot}", WORDS[i].shoot);
        result[i].push_back({std::move(from), rule.to});
      }
    }
    return result;
  }();
  return all[static_cast<size_t>(game)];
}

class Writer {
public:
  Writer(const GameWords& words, const PromptSettings& settings) : m_words(words), m_settings(settings) {}

  std::string Fill(std::string_view to) const {
    std::string out;
    while (!to.empty()) {
      const size_t open = to.find('{');
      out += to.substr(0, open);
      if (open == std::string_view::npos)
        break;
      const size_t close = to.find('}', open);
      out += Word(to.substr(open + 1, close - open - 1));
      to.remove_prefix(close + 1);
    }
    return out;
  }

private:
  std::string Word(std::string_view w) const {
    if (w == "shoot")
      return std::string(m_words.shoot);
    if (w == "combat")
      return Combat();
    if (w == "beams")
      return Beams();
    if (w == "visors")
      return Visors();
    const bool beam = w[2] == 'b';
    const size_t index = w[3] - '0';
    const PromptBinding& b = (beam ? m_settings.beams : m_settings.visors)[index];
    const std::string_view name = (beam ? m_words.beams : m_words.visors)[index];
    if (w[0] == 'n')
      return Buttons(b, name, beam);
    std::string text = Press(b, name, beam);
    if (w[0] == 'p')
      text[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(text[0])));
    return text;
  }

  // Next or Previous Beam / Visor, whichever has a button
  struct Step {
    const PromptBinding* binding;
    std::string_view label, name;
  };
  std::optional<Step> FindStep(bool beam) const {
    const PromptBinding& next = beam ? m_settings.next_beam : m_settings.next_visor;
    const PromptBinding& previous = beam ? m_settings.previous_beam : m_settings.previous_visor;
    if (next.state != PromptBinding::State::Unbound)
      return Step{&next, beam ? "next beam" : "next visor", beam ? "Next Beam" : "Next Visor"};
    if (previous.state != PromptBinding::State::Unbound)
      return Step{&previous, beam ? "previous beam" : "previous visor", beam ? "Previous Beam" : "Previous Visor"};
    return std::nullopt;
  }

  // "Press Y", "Hold L1 and press Y", "Press Y (next visor)"
  std::string Press(const PromptBinding& b, std::string_view name, bool beam) const {
    if (b.state == PromptBinding::State::Unbound) {
      if (const auto step = FindStep(beam))
        return PressSet(*step->binding, step->name) + Label(*step);
      return "Set a button for the " + std::string(name) + " in Settings > Controls";
    }
    return PressSet(b, name);
  }

  std::string Buttons(const PromptBinding& b, std::string_view name, bool beam) const {
    if (b.state == PromptBinding::State::Unbound) {
      if (const auto step = FindStep(beam))
        return ButtonsSet(*step->binding, step->name) + (step->binding->state == PromptBinding::State::Bound ? ", " + std::string(step->label) : "");
      return "no button set";
    }
    return ButtonsSet(b, name);
  }

  // "your Next Visor button" says it already
  static std::string Label(const Step& step) {
    return step.binding->state == PromptBinding::State::Bound ? " (" + std::string(step.label) + ")" : "";
  }

  static std::string PressSet(const PromptBinding& b, std::string_view name) {
    if (b.state == PromptBinding::State::Bound && b.names.size() == 2)
      return "Hold " + b.names[0] + " and press " + b.names[1];
    return "Press " + ButtonsSet(b, name);
  }

  static std::string ButtonsSet(const PromptBinding& b, std::string_view name) {
    if (b.state != PromptBinding::State::Bound)
      return "your " + std::string(name) + " button";
    return b.names.size() == 2 ? b.names[0] + " + " + b.names[1] : b.names[0];
  }

  // The shoot button also goes back to the Combat Visor
  std::string Combat() const {
    const std::string shoot = m_settings.shoot.state == PromptBinding::State::Bound ? ButtonsSet(m_settings.shoot, "") : std::string(m_words.shoot);
    const PromptBinding& b = m_settings.visors[0];
    return "Press " + (b.state == PromptBinding::State::Unbound ? "" : ButtonsSet(b, m_words.visors[0]) + " or ") + shoot;
  }

  std::string Beams() const {
    if (std::all_of(m_settings.beams.begin(), m_settings.beams.end(), [](const PromptBinding& b) { return b.state == PromptBinding::State::Unbound; })) {
      if (const auto step = FindStep(true))
        return "Use " + ButtonsSet(*step->binding, step->name);
      return "Set buttons for the beams in Settings > Controls";
    }
    std::vector<std::string> names;
    bool dpad = true;
    for (const PromptBinding& b : m_settings.beams) {
      if (b.state != PromptBinding::State::Bound)
        return "Use your Beam buttons";
      dpad &= b.names.back().starts_with("D-pad ") && b.names.size() == m_settings.beams[0].names.size() &&
              b.names.front().substr(0, 6) == m_settings.beams[0].names.front().substr(0, 6) &&
              (b.names.size() == 1 || b.names.front() == m_settings.beams[0].names.front());
      names.push_back(ButtonsSet(b, ""));
    }
    if (dpad)
      return m_settings.beams[0].names.size() == 2 ? "Use " + m_settings.beams[0].names[0] + " and the D-pad" : "Use the D-pad";
    return "Use " + names[0] + ", " + names[1] + ", " + names[2] + " or " + names[3];
  }

  // The hint before "Move cursor into the ... zone" does not say which visor it is about: each one that can be chosen
  std::string Visors() const {
    std::string out;
    int count = 0;
    for (size_t i = 1; i < 4; i++) {
      if (!m_settings.visor_owned[i] && i != 1)
        continue;
      if (count++)
        out += '\n';
      out += std::string(m_words.visors[i]) + ": " + Buttons(m_settings.visors[i], m_words.visors[i], false);
    }
    return count == 1 ? Press(m_settings.visors[1], m_words.visors[1], false) + " to enter Scan Visor." : out;
  }

  const GameWords& m_words;
  const PromptSettings& m_settings;
};

}  // namespace

PromptBinding ParsePromptBinding(std::string_view expression) {
  if (std::all_of(expression.begin(), expression.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)); }))
    return {};
  for (const Combo& combo : ExpressionReader(expression).Read()) {
    if (combo.unknown)
      continue;
    PromptBinding b;
    b.state = PromptBinding::State::Bound;
    for (const std::string& input : combo.inputs) {
      std::string name = InputName(input);
      if (std::find(b.names.begin(), b.names.end(), name) == b.names.end())
        b.names.push_back(std::move(name));
    }
    if (!combo.ordered)
      std::stable_sort(b.names.begin(), b.names.end(), [](const std::string& x, const std::string& y) { return HoldRank(x) < HoldRank(y); });
    if ((b.names.size() == 1 || b.names.size() == 2) && !b.names.front().empty() && !b.names.back().empty())
      return b;
  }
  return {PromptBinding::State::Unknown, {}};
}

bool HasPrompt(PromptGame game, std::string_view text) {
  const std::vector<Phrase>& phrases = Phrases(game);
  return text.find("&image=") != std::string_view::npos &&
         std::any_of(phrases.begin(), phrases.end(), [text](const Phrase& p) { return text.find(p.from) != std::string_view::npos; });
}

std::vector<std::string> PromptPhrases(PromptGame game) {
  std::vector<std::string> result;
  for (const Phrase& phrase : Phrases(game))
    result.push_back(phrase.from);
  return result;
}

std::optional<std::string> RewritePrompt(PromptGame game, std::string_view text, const PromptSettings& settings) {
  if (!HasPrompt(game, text))
    return std::nullopt;
  const Writer writer(WORDS[static_cast<int>(game)], settings);
  std::string out(text);
  for (const Phrase& phrase : Phrases(game)) {
    const bool beam = phrase.to.find(":b") != std::string_view::npos || phrase.to.find("{beams}") != std::string_view::npos;
    if (beam ? settings.beam_menu : settings.visor_menu)
      continue;
    if (out.find(phrase.from) != std::string::npos)
      ReplaceAll(out, phrase.from, writer.Fill(phrase.to));
  }
  if (out == text)
    return std::nullopt;
  return out;
}

// The zone: a mark, the end of what is in use, then for each text its size (a multiple of 4) and its bytes, filled up with zeros
std::optional<uint32_t> PlacePrompt(std::span<uint8_t> zone, std::string_view bytes) {
  constexpr uint32_t MARK = 0x50524854, HEAD = 8;
  const auto get = [zone](uint32_t at) { uint32_t v; std::memcpy(&v, &zone[at], 4); return v; };
  const auto put = [zone](uint32_t at, uint32_t v) { std::memcpy(&zone[at], &v, 4); };

  if (zone.size() < HEAD + 4 || bytes.size() > zone.size() - HEAD - 4)
    return std::nullopt;
  const uint32_t end = static_cast<uint32_t>(zone.size()) & ~3u;
  const uint32_t size = (static_cast<uint32_t>(bytes.size()) + 3) & ~3u;
  if (size > end - HEAD - 4)
    return std::nullopt;

  uint32_t used = get(0) == MARK ? get(4) : HEAD;
  if (used < HEAD || used > end || used % 4 != 0)
    used = HEAD;
  for (uint32_t at = HEAD; at < used;) {
    const uint32_t there = get(at);
    if (there % 4 != 0 || there > used - at - 4) {  // not ours: start again
      used = HEAD;
      break;
    }
    if (there == size && std::memcmp(&zone[at + 4], bytes.data(), bytes.size()) == 0 &&
        std::all_of(zone.begin() + at + 4 + bytes.size(), zone.begin() + at + 4 + size, [](uint8_t b) { return b == 0; }))
      return at + 4;
    at += 4 + there;
  }
  if (size + 4 > end - used)
    used = HEAD;
  put(0, MARK);
  put(4, used + 4 + size);
  put(used, size);
  std::memset(&zone[used + 4], 0, size);
  std::memcpy(&zone[used + 4], bytes.data(), bytes.size());
  return used + 4;
}

}  // namespace prime
