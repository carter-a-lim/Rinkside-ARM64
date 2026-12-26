// A player away from the controller in an online match is taken out of it, with a loss (HUT: and no
// coins). This copy counts its own player's idle time (shared/input/pad_activity.h) while the
// scoreboard shows (online/client/match/live_score.h) or a shootout attempt is on, so loading, intermissions, replays and the pause
// menu do not count (nor a team game's shootout), and not while their player sits in the penalty box. After kLimit it tells the Blaze
// server, which records the loss and has the relay drop the player
// (online/rust/crates/blazeserver/src/components/afk_kick.rs); a server that does not know the message
// does nothing. kWarnBefore earlier a notice says so. Not in a GM Connected league's game, a club
// practice or a Versus game against a friend (match_rules.cpp AfkRules).
//
// Transport: the chat's Blaze messaging (online/client/social/chat_hooks.cpp), type 'afkk', one text line.
//
//   NHL_AFK_SECONDS=n  test rigs: another limit, 20 at least (tools/e2e/hut_afk_disconnect.ps1)
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace nhl::afk_kick {

constexpr unsigned kType = 0x61666B6B;  // 'afkk'

// From the network pump, with the guest's memory: playing (not watching) an online match the rule is for, and its OSDK_gameMode.
void Tick(uint8_t* base, bool playing, int mode);
std::optional<std::string> TakeOutgoing();
void Received(std::string_view text);

}  // namespace nhl::afk_kick
