// PWHL expansion: the host side of the changed game functions (offline/pwhl/pwhl_patched.gen.cpp, made by
// tools/codegen/pwhl_gen.py from tools/codegen/pwhl_sites.py). documentation/game/pwhl.md.
//
// Two kinds of change:
// - Data room, always on: team ids over 255 keep their uniforms, arena ids are 12 bits, the Cage visor and the score
//   clock's centre position. They change nothing for the data the game had (ids under 256, the old visors).
// - The three PWHL rules (Jailbreak, No Escape, high-sticking the puck): only in an offline game. The Play Now
//   script sends the match's rule mask; online, in netplay and while spectating the rules are off whatever it sent,
//   so they can never split two copies of a match.
#pragma once

#include <cstdint>

struct PPCContext;

namespace nhl::pwhl {

// Rule bits of the mask the front end sends (ION_Settings.SetCurrentSettingValue(0x5060 + mask, 2, 0)).
constexpr uint32_t kJailbreak = 1;
constexpr uint32_t kNoEscape = 2;
constexpr uint32_t kHighPuck = 4;

// The mask the front end sent last (0 when none). Logged and shown in the F1 overlay.
uint32_t RuleMask();
// Whether `rule` plays in this game: in the mask and the game is offline.
bool RuleOn(uint32_t rule);

// --- called from the changed functions ---
// sub_826F2328 (the settings bridge): true when (id, arg) is a rule message, which it takes.
bool TakeRuleMessage(uint32_t id, uint32_t arg);
// Uniform key `key` (the team record's byte) for incoming team id `team`: the id itself when the key is its low byte.
uint32_t FullTeamId(uint32_t key, uint32_t team);
uint32_t LoadLe16(uint8_t* base, uint32_t addr);
// The arena id of the 200-byte team record at `record`: the 12-bit id at +0x92 when its low byte is +9's, else +9.
uint32_t TeamArena(uint8_t* base, uint32_t record);
void StoreLe16(uint8_t* base, uint32_t addr, uint32_t value);
void StoreLe32(uint8_t* base, uint32_t addr, uint32_t value);
// Team / arena cache capacity: at least 1104 records.
uint32_t CacheCapacity(uint32_t r11, uint32_t r30);
// Jailbreak: a goal by `team` while shorthanded, with the rule on.
bool JailbreakGoal(uint8_t* base, uint32_t team);
// Only the release path that actually puts the player back on the ice.
void JailbreakRelease(uint32_t team, uint32_t player, uint32_t scorer);
bool HideJailbreakScorebug(uint8_t* base);
void EndJailbreak();
void HighPuck(PPCContext& ctx, uint8_t* base);
void NoEscapeMark(PPCContext& ctx, uint8_t* base);
void NoEscapeLock(PPCContext& ctx, uint8_t* base);
void NoEscapeApply(uint8_t* base);
uint32_t CageShell(uint8_t* base, uint32_t shell, uint32_t record, bool second_copy);
uint32_t ScreenTest(uint8_t* base, uint32_t r1);
void HudSides(PPCContext& ctx, uint8_t* base);
void AddCenterField(PPCContext& ctx, uint8_t* base);

}  // namespace nhl::pwhl
