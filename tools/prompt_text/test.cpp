// Tests Core/PrimeHack/PromptText.cpp on its own: test.exe [file with one game text per line: "1|2|3<TAB>text, \n escaped"]
// With a file: prints each text for the default buttons and fails if a menu icon is left. The texts are the game's: extract/ only.
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include "Core/PrimeHack/PromptText.h"
using namespace prime;
static int bad = 0, n = 0;
static void Is(const std::string& got, const std::string& want, int line) {
  n++;
  if (got != want) { bad++; std::printf("line %d\n  got  %s\n  want %s\n", line, got.c_str(), want.c_str()); }
}
#define IS(a, b) Is(a, b, __LINE__)
static std::string B(const char* e) {
  const PromptBinding b = ParsePromptBinding(e);
  if (b.state == PromptBinding::State::Unbound) return "-";
  if (b.state == PromptBinding::State::Unknown) return "?";
  return b.names.size() == 2 ? b.names[0] + "+" + b.names[1] : b.names[0];
}
static PromptSettings Defaults() {
  const char* d[4] = {"(`Up` | `Axis 16-`)", "(`Right` | `Axis 15+`)", "(`Down` | `Axis 16+`)", "(`Left` | `Axis 15-`)"};
  PromptSettings s;
  for (int i = 0; i < 4; i++) {
    s.beams[i] = ParsePromptBinding(std::string("!`Button L1` & ") + d[i]);
    s.visors[i] = ParsePromptBinding(std::string("`Button L1` & ") + d[i]);
  }
  s.shoot = ParsePromptBinding("`Axis 18+` | `Axis 22+` | `Button R2`");
  return s;
}
static std::string R(PromptGame g, const std::string& t, const PromptSettings& s) { return RewritePrompt(g, t, s).value_or("="); }

int main(int argc, char** argv) {
  // Expressions
  IS(B(""), "-"); IS(B("  "), "-");
  IS(B("`Button Y`"), "Y"); IS(B("Start"), "Start"); IS(B("`Button L3`"), "L3");
  IS(B("`Axis 18+` | `Axis 22+` | `Button R2`"), "R2");
  IS(B("`Button L1` & (`Right` | `Axis 15+`)"), "L1+D-pad Right");
  IS(B("!`Button L1` & (`Up` | `Axis 16-`)"), "D-pad Up");
  IS(B("@(`Button L2`+`Up`)"), "L2+D-pad Up"); IS(B("@(Ctrl+A)"), "Ctrl+A");
  IS(B("`Button L2` & `Up`"), "L2+D-pad Up");
  IS(B("`Button A` | `Button L2` & `Up`"), "A");
  IS(B("`Android/1/Odin Controller:Button Y`"), "Y");
  IS(B("`Up` & `Axis 16-`"), "D-pad Up");
  IS(B("`Axis 11+`"), "Right Stick Right");
  IS(B("`Button L1` & `Button R1` & `Up`"), "?");
  IS(B("`Button L1` & `Button R1` & `Up` | `Button Y`"), "Y");
  IS(B("toggle(`Button Y`)"), "?"); IS(B("toggle(`Button Y`) | `Button X`"), "X"); IS(B("`Button Y` + `Button X`"), "?");
  IS(B("!`Button Y`"), "?"); IS(B("0"), "?"); IS(B("`Axis 40+`"), "?"); IS(B("$a = 1"), "?"); IS(B("`Button Y"), "?"); IS(B("(`Button Y`"), "?");
  IS(B("`a;b`"), "?"); IS(B("`a&b`"), "?"); IS(B("/* x */ `Button Y`"), "Y"); IS(B("`Button Y` `Button X`"), "?");
  // Set by pressing both at once: sorted by the alphabet, but a direction is never the one to hold
  IS(B("`Axis 15+`&`Button L1`"), "L1+D-pad Right"); IS(B("`Button L1`&Right"), "L1+D-pad Right"); IS(B("`Button A`&`Button R1`"), "R1+A");
  IS(B("`Axis 11+`&`Button Y`"), "Y+Right Stick Right"); IS(B("`Button X`&`Button Y`"), "X+Y"); IS(B("`Button L1`&`Button R1`"), "L1+R1");
  IS(B("@(Right+`Button L1`)"), "D-pad Right+L1");  // one after the other: as it was pressed
  IS(B("`Button 5`"), "Button 5"); IS(B("`Button 5`&`Button 12`"), "Button 5+Button 12"); IS(B("`Button 5a`"), "5a"); IS(B("`Button `"), "?"); IS(B("`5`"), "5");
  IS(B("&"), "?"); IS(B("|"), "?"); IS(B("()"), "?"); IS(B("@"), "?"); IS(B("@()"), "?"); IS(B("``"), "?"); IS(B(")"), "?");
  IS(B(std::string(5000, '(').c_str()), "?"); IS(B(std::string(5000, '!').c_str()), "?");
  {
    std::string many = "`Button A`";
    for (int i = 0; i < 40; i++) many = "(" + many + "|`Button B`)&(`Button A`|`Button B`)";
    B(many.c_str());  // only has to end
  }

  // Hints
  const std::string m = "&image=SI,0.7,0.68,DD924E6B;", p2 = "&image=SI,0.7,0.68,B5F3DA09;", m3 = "&image=0x67E306E5055AD34F;";
  const std::string enter = "&just=center;Move cursor into the top zone and release " + m + " to enter Scan Visor.";
  PromptSettings s = Defaults();
  const auto G1 = PromptGame::Prime1, G2 = PromptGame::Prime2, G3 = PromptGame::Prime3;
  IS(R(G1, enter, s), "&just=center;Hold L1 and press D-pad Right to enter Scan Visor.");
  IS(R(G2, enter, s), "=");  // another game's icon
  IS(R(G1, "Nothing to do with it", s), "=");
  s.visor_menu = true; IS(R(G1, enter, s), "="); s.visor_menu = false;
  s.beam_menu = true; IS(R(G1, enter, s), "&just=center;Hold L1 and press D-pad Right to enter Scan Visor."); IS(R(G2, "Use " + p2 + " to switch Beam Weapons.", s), "="); s.beam_menu = false;
  s.visors[1] = ParsePromptBinding("`Button Y`"); IS(R(G1, enter, s), "&just=center;Press Y to enter Scan Visor.");
  s.visors[1] = {}; IS(R(G1, enter, s), "&just=center;Set a button for the Scan Visor in Settings > Controls to enter Scan Visor.");
  IS(R(G1, "Use the Scan Visor " + m + " to activate", s), "Use the Scan Visor (no button set) to activate");
  s.visors[1] = ParsePromptBinding("toggle(`Button Y`)"); IS(R(G1, enter, s), "&just=center;Press your Scan Visor button to enter Scan Visor.");
  s = Defaults();
  const std::string back = "Press " + m + " or &image=SI,1.0,0.68,FD49A515; to return to the Combat Visor.";
  IS(R(G1, back, s), "Press L1 + D-pad Up or R2 to return to the Combat Visor.");
  s.visors[0] = {}; IS(R(G1, back, s), "Press R2 to return to the Combat Visor.");
  s.shoot = {}; IS(R(G1, back, s), "Press &image=SI,1.0,0.68,FD49A515; to return to the Combat Visor.");
  s = Defaults();
  const std::string sw = "Use " + p2 + " to switch Beam Weapons.";
  IS(R(G2, sw, s), "Use the D-pad to switch Beam Weapons.");
  s.beams = s.visors; IS(R(G2, sw, s), "Use L1 and the D-pad to switch Beam Weapons.");
  s.beams[1] = ParsePromptBinding("`Button Y`"); IS(R(G2, sw, s), "Use L1 + D-pad Up, Y, L1 + D-pad Down or L1 + D-pad Left to switch Beam Weapons.");
  s.beams[2] = {}; IS(R(G2, sw, s), "Use your Beam buttons to switch Beam Weapons.");
  s.beams = {}; IS(R(G2, sw, s), "Set buttons for the beams in Settings > Controls to switch Beam Weapons.");
  s.previous_beam = ParsePromptBinding("`Button X`"); IS(R(G2, sw, s), "Use X to switch Beam Weapons.");
  s.next_beam = ParsePromptBinding("@(`Button L2`+`Button Y`)"); IS(R(G2, sw, s), "Use L2 + Y to switch Beam Weapons.");
  IS(R(G2, "Press and hold " + p2 + " then left to select the Dark Beam.", s), "Hold L2 and press Y (next beam) to select the Dark Beam.");
  s.next_beam = ParsePromptBinding("toggle(`Button Y`)"); IS(R(G2, sw, s), "Use your Next Beam button to switch Beam Weapons.");

  // Only Next / Previous Visor set
  s = Defaults();
  s.next_visor = ParsePromptBinding("`Button R3`"); IS(R(G1, enter, s), "&just=center;Hold L1 and press D-pad Right to enter Scan Visor.");
  s.visors = {}; IS(R(G1, enter, s), "&just=center;Press R3 (next visor) to enter Scan Visor.");
  IS(R(G1, "Use the Scan Visor " + m + " to activate", s), "Use the Scan Visor (R3, next visor) to activate");
  IS(R(G1, back, s), "Press R2 to return to the Combat Visor.");
  s.previous_visor = ParsePromptBinding("`Button X`"); IS(R(G1, enter, s), "&just=center;Press R3 (next visor) to enter Scan Visor.");
  s.next_visor = {}; IS(R(G1, enter, s), "&just=center;Press X (previous visor) to enter Scan Visor.");
  s.previous_visor = ParsePromptBinding("toggle(`Button Y`)"); IS(R(G1, enter, s), "&just=center;Press your Previous Visor button to enter Scan Visor.");
  IS(HasPrompt(G1, enter) ? "yes" : "no", "yes"); IS(HasPrompt(G2, enter) ? "yes" : "no", "no"); IS(HasPrompt(G1, "Press " + m) ? "yes" : "no", "no");
  s = Defaults();
  const std::string sel = "Push and hold " + m3 + " to bring up\nVisor Select.";
  IS(R(G3, sel, s), "Scan Visor: L1 + D-pad Right\nCommand Visor: L1 + D-pad Down\nX-Ray Visor: L1 + D-pad Left");
  s.visor_owned = {true, true, false, false}; IS(R(G3, sel, s), "Hold L1 and press D-pad Right to enter Scan Visor.");

  // The zone in the game's memory. Text() reads it as the game does.
  {
    std::vector<uint8_t> zone(0x1000, 0xcd);
    const auto Put = [&zone](const std::string& t) { return PlacePrompt(zone, t + '\0').value_or(0); };
    const auto Text = [&zone](uint32_t at) { return at ? std::string(reinterpret_cast<const char*>(&zone[at])) : std::string("(none)"); };
    const uint32_t a = Put("Hint A"), b = Put("Hint B, longer");
    IS(Text(a), "Hint A"); IS(Text(b), "Hint B, longer"); IS(std::to_string(Put("Hint A")), std::to_string(a)); IS(std::to_string(a % 4), "0");
    // A save state with hint B on the screen, others after it, then the state is loaded: a new hint must not land on B
    const std::vector<uint8_t> state = zone;
    Put("Hint C"); Put("Hint D");
    zone = state;
    const uint32_t e = Put("Hint E, another one");
    IS(Text(a), "Hint A"); IS(Text(b), "Hint B, longer"); IS(Text(e), "Hint E, another one");
    // Full: starts again, never outside, and the text just given is right
    for (int i = 0; i < 2000; i++) {
      const std::string t = std::to_string(i) + std::string(i * 37 % 900, 'x');
      const uint32_t at = Put(t);
      if (at + t.size() + 1 > zone.size() || Text(at) != t) { IS("text " + std::to_string(i), "right"); break; }
    }
    IS(Text(Put(std::string(4083, 'y'))), std::string(4083, 'y')); IS(std::to_string(Put(std::string(4084, 'y'))), "0");
    // Something else in the zone: a wrong end, a wrong size
    const uint32_t wrong[] = {0, 5, 0xffffffff, 0x1004, 0x7ffffffc, 0x800};
    for (const uint32_t w : wrong) {
      for (const uint32_t at : {4u, 8u}) {
        zone.assign(0x1000, 0xee);
        Put("Hint A");
        std::memcpy(&zone[at], &w, 4);
        IS(Text(Put("Hint F")), "Hint F");
      }
    }
    std::vector<uint8_t> tiny(8);
    IS(PlacePrompt(tiny, "x") ? "yes" : "no", "no");
  }

  if (argc > 1) {
    std::ifstream f(argv[1], std::ios::binary);
    const char* icons[4] = {"", "DD924E6B|660279AF", "E2F4B915|B5F3DA09", "67E306E5055AD34F"};
    std::string texts[3];
    for (std::string l; std::getline(f, l);) {
      const int g = l[0] - '0';
      std::string t = l.substr(2);
      for (size_t at; (at = t.find("\\n")) != std::string::npos;) t.replace(at, 2, "\n");
      texts[g - 1] += t + '\0';
      const std::string r = R(PromptGame(g - 1), t, Defaults());
      std::printf("%d %s\n", g, r.substr(0, 620).c_str());
      std::string all = icons[g];
      for (size_t a = 0; a < all.size(); a += 9) {
        const std::string icon = g == 3 ? all : all.substr(a, 8);
        n++;
        if ((r == "=" ? t : r).find(icon) != std::string::npos) { bad++; std::printf("  ^ a menu icon is left\n"); }
        if (g == 3) break;
      }
      // The two-part icons (hold - / +, point there) of Prime 2's beam hints
      n++;
      if (g == 2 && (r == "=" ? t : r).find("&image=SA,3.0,0.6,0.85,") != std::string::npos && t.find(" Beam,") != std::string::npos) { bad++; std::printf("  ^ a two-part icon is left\n"); }
    }
    // Each phrase must be in some text of its game: a typing mistake would silently leave the original hint
    for (int g = 0; g < 3; g++) {
      for (const std::string& phrase : PromptPhrases(PromptGame(g))) {
        n++;
        if (texts[g].find(phrase) == std::string::npos) { bad++; std::printf("Prime %d has no text with: %s\n", g + 1, phrase.c_str()); }
      }
    }
  }
  std::printf("%d checks, %d failed\n", n, bad);
  return bad != 0;
}
