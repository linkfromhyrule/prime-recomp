#include "Core/PrimeHack/Mods/STRGPatch.h"

#include <algorithm>
#include <cassert>
#include <initializer_list>

#include "Common/StringUtil.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/Wiimote.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PrimeHack/GuestAllocator.h"
#include "Core/PrimeHack/PrimeUtils.h"
#include "Core/PrimeHack/PromptText.h"
#include "Core/System.h"

constexpr u32 STR_TABLE_SIZE = 0x1000;

namespace prime {
namespace {

u32 bsearch_strg_table(PowerPC::MMU& mmu, std::string const& key, u32 strg_header) {
  u32 bsearch_left = mmu.Read<u32>(strg_header + 0x14);
  int dist = mmu.Read<u32>(strg_header + 0x8);
  while (dist > 0) {
    int midpoint_offset = (dist * 4) & ~0x7;
    int half_dist = dist >> 1;
    std::string test_key = readin_str(mmu, mmu.Read<u32>(bsearch_left + midpoint_offset));
    if (test_key.compare(key) < 0) {
      dist -= (1 + half_dist);
      bsearch_left += midpoint_offset + 8;
    } else {
      dist = half_dist;
    }
  }
  return bsearch_left;
}

void patch_strg_entry_mp3_and_menu(PowerPC::PowerPCState& ppc_state, PowerPC::MMU& mmu, u32) {
  GetMod<STRGPatch>()->patch_strg_entry_vmc_common(
    ppc_state, mmu, ppc_state.gpr[3], ppc_state.gpr[4]);
  ppc_state.gpr[0] = ppc_state.spr[SPR_LR];
}

// The last instructions of CStringTable::GetString: r3 = the text (wide)
void hint_mp1(PowerPC::PowerPCState& ppc_state, PowerPC::MMU&, u32) {
  ppc_state.gpr[3] = GetMod<STRGPatch>()->hint_text(ppc_state.gpr[3] + ppc_state.gpr[0], true);  // add r3, r3, r0
}

void hint_mp2(PowerPC::PowerPCState& ppc_state, PowerPC::MMU& mmu, u32) {
  ppc_state.gpr[3] = GetMod<STRGPatch>()->hint_text(mmu.Read<u32>(ppc_state.gpr[3] + ppc_state.gpr[0]), true);  // lwzx r3, r3, r0
}

// Prime 3: in the middle of it, r4 = the text (UTF-8), copied right after this
void hint_mp3(PowerPC::PowerPCState& ppc_state, PowerPC::MMU& mmu, u32) {
  ppc_state.gpr[4] = GetMod<STRGPatch>()->hint_text(mmu.Read<u32>(ppc_state.gpr[4] + ppc_state.gpr[0]), false);  // lwzx r4, r4, r0
}

PromptSettings read_prompt_settings() {
  PromptSettings settings;
  const auto expressions = Wiimote::GetPromptExpressions();
  for (size_t i = 0; i < 4; i++) {
    settings.beams[i] = ParsePromptBinding(expressions[i]);
    settings.visors[i] = ParsePromptBinding(expressions[4 + i]);
  }
  settings.shoot = ParsePromptBinding(expressions[8]);
  settings.next_beam = ParsePromptBinding(expressions[9]);
  settings.previous_beam = ParsePromptBinding(expressions[10]);
  settings.next_visor = ParsePromptBinding(expressions[11]);
  settings.previous_visor = ParsePromptBinding(expressions[12]);
  std::tie(settings.beam_menu, settings.visor_menu) = Wiimote::GetBVMenuOptions();
  settings.visor_owned = get_visors_owned();
  return settings;
}

} // namespace

void STRGPatch::init_hints(Game game) {
  hint_game = game;
  // Also runs after a save state was loaded: what is in the buffer stays (PlacePrompt).
  // Prime 1 and 2 keep the address of a text, Prime 3 copies it. The longest text is 2 KB.
  hint_buffer_size = game == Game::PRIME_3 ? 0x1000 : 0x4000;
  hint_buffer = GuestAllocAligned(hint_buffer_size, 2);
  if (hint_buffer == 0)
    return;
  auto& power_pc = Core::System::GetInstance().GetPowerPC();
  if (game == Game::PRIME_1)
    add_code_change(0x8033e504, gen_vmcall(power_pc.RegisterVmcall(hint_mp1), 0));
  else if (game == Game::PRIME_2)
    add_code_change(0x8035dab8, gen_vmcall(power_pc.RegisterVmcall(hint_mp2), 0));
  else if (game == Game::PRIME_3)
    add_code_change(0x803cc21c, gen_vmcall(power_pc.RegisterVmcall(hint_mp3), 0));
}

u32 STRGPatch::hint_text(u32 text, bool wide) {
  // Without PrimeHack's controls the games' own menus work, and so do their hints
  if (hint_buffer == 0 || !Config::Get(Config::PRIMEHACK_ENABLE) || UsingRealWiimote())
    return text;

  auto& memory = Core::System::GetInstance().GetMemory();
  const u32 physical = text & 0x3fffffff;
  const u32 end = text >> 28 == 8 ? memory.GetRamSizeReal() : text >> 28 == 9 ? 0x10000000 + memory.GetExRamSizeReal() : 0;
  const u32 unit = wide ? 2 : 1;
  if (physical % unit != 0 || physical >= end)
    return text;
  const u32 max = std::min<u32>((end - physical) / unit, 0x1000);
  const u8* p = memory.GetPointerForRange(physical, max * unit);
  if (!p)
    return text;

  // Called for every text: only those with a button icon go on
  const auto at = [p, wide](u32 i) -> u16 { return wide ? Common::swap16(p + i * 2) : p[i]; };
  u32 length = 0;
  bool icon = false;
  for (; length < max && at(length) != 0; length++)
    icon |= at(length) == '=' && length >= 6 && at(length - 1) == 'e' && at(length - 2) == 'g' && at(length - 6) == '&';
  if (!icon || length == max)
    return text;

  std::u16string units(length, 0);
  for (u32 i = 0; i < length; i++)
    units[i] = at(i);
  // No text has characters of two units; a lone half would make the conversion throw
  if (wide && std::any_of(units.begin(), units.end(), [](char16_t c) { return c >= 0xd800 && c <= 0xdfff; }))
    return text;
  const std::string original = wide ? UTF16ToUTF8(units) : std::string(reinterpret_cast<const char*>(p), length);
  const PromptGame game = hint_game == Game::PRIME_1 ? PromptGame::Prime1 : hint_game == Game::PRIME_2 ? PromptGame::Prime2 : PromptGame::Prime3;
  if (!HasPrompt(game, original))
    return text;
  const auto hint = RewritePrompt(game, original, read_prompt_settings());
  if (!hint)
    return text;

  std::string bytes = *hint;
  if (wide) {
    bytes.clear();
    for (const char16_t c : UTF8ToUTF16(*hint)) {
      bytes += static_cast<char>(c >> 8);
      bytes += static_cast<char>(c);
    }
  }
  bytes.append(unit, '\0');

  u8* zone = memory.GetPointerForRange(hint_buffer & 0x3fffffff, hint_buffer_size);
  if (!zone)
    return text;
  const auto place = PlacePrompt({zone, hint_buffer_size}, bytes);
  return place ? hint_buffer + *place : text;
}

void STRGPatch::patch_strg_entry_vmc_common(PowerPC::PowerPCState& ppc_state, PowerPC::MMU& mmu, u32 strg_header, u32 key_ptr) {
  std::string key = readin_str(mmu, key_ptr);

  auto replacement = replace_tbl.find(key);
  if (replacement != replace_tbl.end()) {
    u32 bsearch_result = bsearch_strg_table(mmu, key, strg_header);
    std::string found_key = readin_str(mmu, mmu.Read<u32>(bsearch_result));
    if (found_key == key) {
      u32 strg_val_index = mmu.Read<u32>(bsearch_result + 4);
      u32 strg_val_table = mmu.Read<u32>(strg_header + 0x1c);
      mmu.Write<u32>(replacement->second.first + guest_table_addr, strg_val_table + 4 * strg_val_index);
    }
  }
}

void STRGPatch::run_mod(Game game, Region region) {
  switch (game) {
    case Game::MENU:
    case Game::PRIME_3_STANDALONE:
    case Game::PRIME_3:
      run_mod_common(guest_table_addr);
      break;

    case Game::PRIME_1:
    case Game::PRIME_1_GCN:
    case Game::PRIME_1_GCN_R1:
    case Game::PRIME_1_GCN_R2:
    case Game::PRIME_2:
    case Game::PRIME_2_GCN:
      break;

    default:
      break;
  }
}

bool STRGPatch::init_mod(Game game, Region region) {
  clear_table();

  // Prime Recomp: skinned models get their vertices from a ring buffer in Prime 1 and 2. Each piece is freed when the GPU
  // reports its number (GXSetDrawSync). A frame that is late is thrown away (GXAbortFrame) and its numbers with it: after some 15
  // late frames in a row (a hitch of seconds) the buffer was full of pieces that are never reported. The game has a way out
  // after 60 ms, but it only forgets the list of the pieces, not the space: it then waited for ever. Now the way out sends
  // the current number behind all that is still to be drawn, and counts on, as after each model; the usual clean-up then frees everything.
  //   lhz r3, number; bl GXSetDrawSync; lhz r3, number; addi r3, r3, 1; sth r3, number; mr r23, now; b (try again)
  if (region == Region::NTSC_U) {
    if (game == Game::PRIME_1) {
      u32 at = 0x8035c664;
      for (const u32 w : std::initializer_list<u32>{0xa06da00c, 0x48059d2d, 0xa06da00c, 0x38630001, 0xb06da00c, 0x7fd7f378, 0x48000048}) {
        add_code_change(at, w);
        at += 4;
      }
    } else if (game == Game::PRIME_2) {
      u32 at = 0x8037f9c4;
      for (const u32 w : std::initializer_list<u32>{0xa06da07c, 0x480697f9, 0xa06da07c, 0x38630001, 0xb06da07c, 0x7fb7eb78, 0x48000034}) {
        add_code_change(at, w);
        at += 4;
      }
    }
  }

  // Prime Recomp: a frame that takes over 250 ms is thrown away and the graphics library started again (GXInit), with its own
  // screen size of 480 lines. The games and the menu draw 448 and never set that again: from then on each frame was copied to
  // the screen buffer with 32 lines too many, over the memory behind it. In Prime 3 that is the background picture of the pause and
  // ship menus (a blue band at the top). Now the library starts with the games' 448 lines: lhz r6, mode->efbHeight -> li r6, 448
  // (for GXSetDispCopySrc).
  if (region == Region::NTSC_U) {
    if (game == Game::MENU)
      add_code_change(0x8047e1e0, 0x38c001c0);
    else if (game == Game::PRIME_1)
      add_code_change(0x803b3fd4, 0x38c001c0);
    else if (game == Game::PRIME_2)
      add_code_change(0x803e703c, 0x38c001c0);
    else if (game == Game::PRIME_3)
      add_code_change(0x804d01f4, 0x38c001c0);
  }

  hint_buffer = 0;
  if (region == Region::NTSC_U && (game == Game::PRIME_1 || game == Game::PRIME_2 || game == Game::PRIME_3))
    init_hints(game);

  // Prime Recomp: a resource that is needed at once (hundreds in a row while a new world is built, e.g. after an elevator) is
  // asked for in a loop until it is there. Most of them only have to be copied from MEM2, by a thread that sleeps 5 ms after each
  // round: a pause of 0.85 s, at any CPU or disc speed. Now the loop first calls the request's own "wait until done", which
  // for a copy means: do it now (for a disc read: ask until it is there, as before).
  //   b check; again: lwz r3, node; lwz r3, node->request; bl (r3->WaitUntilDone()); r3..r5 = as before; bl pump;
  //   check: lwz r3, result; cmpwi r3, 0; beq again; stw r3, out.ptr; li r0, 1; stb r0, out.owned; b end
  if (region == Region::NTSC_U && (game == Game::PRIME_1 || game == Game::PRIME_2)) {
    const bool mp1 = game == Game::PRIME_1;
    u32 at = mp1 ? 0x8032b1d8 : 0x80344f94;
    for (const u32 w : std::initializer_list<u32>{0x48000020, 0x80610008, 0x80630014, mp1 ? 0x4bfff8d5u : 0x4bfff8d9u, 0x7fa3eb78,
                                                  0x38810008, 0x38a00000, mp1 ? 0x480004ddu : 0x48000581u, 0x807f0000, 0x2c030000,
                                                  0x4182ffdc, 0x907c0004, 0x38000001, 0x981c0000, 0x4800001c}) {
      add_code_change(at, w);
      at += 4;
    }
  }

  switch (game) {
    case Game::MENU: {
      guest_table_addr = GuestAlloc(STR_TABLE_SIZE);

      add_table_entry("NunchukRequired", GetMotd());
      add_table_entry("DifficultyMenu_Easiest",
        "&link=[starteasiest]?typewrite=reverse;&wholepane;&rollover=menu2_hl;[ Normal (Easy) ]&endlink;");
      add_table_entry("DifficultyMenu_Medium",
        "&link=[startmedium]?typewrite=reverse;&wholepane;&rollover=menu3_hl;[ Veteran (Normal) ]&endlink;");
      add_table_entry("DifficultyMenu_Hardest",
        "&if=HypermodeUnlocked;&link=[starthardest]?typewrite=reverse;&wholepane;&rollover=menu4_hl;[ Hypermode (Hard) ]&endlink;&endif;");
      int vmc_id = Core::System::GetInstance().GetPowerPC().RegisterVmcall(patch_strg_entry_mp3_and_menu);
      if (region == Region::NTSC_U) {
        add_code_change(0x8037e510, gen_vmcall(vmc_id, 0));
        // Prime Recomp: no "Nunchuk required" box after the title screen (it stays 3 s, then the menu goes on; the Nunchuk is
        // always there). Its function's first state (<= 1, open the box) branches to the state that goes on instead:
        // ble 0x16550 -> ble 0x166fc
        add_module_code_change(0x16530, 0x408101cc, "RSO_ScriptGuiScreenFrontEndUI.rso");
      } else if (region == Region::PAL) {
        add_code_change(0x8037e15c, gen_vmcall(vmc_id, 0));
      }
      break;
    }
    case Game::PRIME_1:
    case Game::PRIME_1_GCN:
    case Game::PRIME_1_GCN_R1:
    case Game::PRIME_1_GCN_R2:
    case Game::PRIME_2:
    case Game::PRIME_2_GCN:
      break;
    case Game::PRIME_3_STANDALONE: {
      guest_table_addr = GuestAlloc(STR_TABLE_SIZE);

      add_table_entry("NunchukRequired", GetMotd());
      add_table_entry("ShakeOffGandrayda",
                      "&just=center;Hold Jump [&image=0x5FC17B1F30BAA7AE;] to shake off Gandrayda!");
      int vmc_id = Core::System::GetInstance().GetPowerPC().RegisterVmcall(patch_strg_entry_mp3_and_menu);
      if (region == Region::NTSC_U) {
        add_code_change(0x803cdbd8, gen_vmcall(vmc_id, 0));
      } else if (region == Region::PAL) {
        add_code_change(0x803cf4b8, gen_vmcall(vmc_id, 0));
      }
      break;
    }
    case Game::PRIME_3: {
      guest_table_addr = GuestAlloc(STR_TABLE_SIZE);

      add_table_entry("ShakeOffGandrayda",
                      "&just=center;Hold Jump [&image=0x5FC17B1F30BAA7AE;] to shake off Gandrayda!");
      int vmc_id = Core::System::GetInstance().GetPowerPC().RegisterVmcall(patch_strg_entry_mp3_and_menu);
      if (region == Region::NTSC_U) {
        add_code_change(0x803cc268, gen_vmcall(vmc_id, 0));
      } else if (region == Region::PAL) {
        add_code_change(0x803cb984, gen_vmcall(vmc_id, 0));
      }
      break;
    }
    default:
      break;
  }
  return true;
}

void STRGPatch::add_table_entry(std::string key, std::string val) {
  if (key.empty()) {
    return;
  }

  u32 val_len = static_cast<u32>(val.length());
  if (replace_tbl.count(key) > 0) {
    replace_tbl[key].second = val;
    recompute_tbl_off();
  } else if (current_tbl_off + val_len + 1 >= STR_TABLE_SIZE) {
    assert("STRGPatch: string pool is out of capacity.");
    return;
  } else {
    replace_tbl[key] = std::make_pair(current_tbl_off, val);
    current_tbl_off += val_len + 1;
  }
}

void STRGPatch::recompute_tbl_off() {
  current_tbl_off = 0;
  for (auto& [k, vp] : replace_tbl) {
    vp.first = current_tbl_off;
    current_tbl_off += static_cast<u32>(vp.second.length()) + 1;
  }
}

void STRGPatch::clear_table() {
  current_tbl_off = 0;
  replace_tbl.clear();
}

void STRGPatch::run_mod_common(u32 tbl_address) {
  for (auto const& [_, repl_pair] : replace_tbl) {
    for (u32 i = 0; i < static_cast<u32>(repl_pair.second.length()); i++) {
      write8(repl_pair.second[i], tbl_address + repl_pair.first + i);
    }
    write8(0, tbl_address + repl_pair.first + static_cast<u32>(repl_pair.second.length()));
  }
}

} // namespace prime
