// Online Hockey Ultimate Team: a player away from the controller is taken out of the match, with a
// loss and no coins. This copy counts its own player's idle time (shared/input/pad_activity.h) while
// the scoreboard shows (online/client/match/live_score.h), so loading, intermissions, replays and the
// pause menu do not count. After kLimit it tells the Blaze server, which records the loss and has the
// relay drop the player (online/rust/crates/blazeserver/src/components/hut_afk.rs); a server that does
// not know the message does nothing. kWarnBefore earlier a notice says so.
//
// Transport: the chat's Blaze messaging (online/client/social/chat_hooks.cpp), type 'hafk', one text line.
//
//   NHL_HUT_AFK_SECONDS=n  test rigs: another limit, 20 at least (tools/e2e/hut_afk_disconnect.ps1)
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace nhl::hut_afk {

constexpr unsigned kType = 0x6861666B;  // 'hafk'

// From the network pump: playing (not watching) an online HUT game.
void Tick(bool playing);
std::optional<std::string> TakeOutgoing();
void Received(std::string_view text);

}  // namespace nhl::hut_afk
