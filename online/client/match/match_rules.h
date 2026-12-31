#pragma once

#include <cstdint>

struct PPCContext;

namespace nhl::online {

// EASHL rules (online/client/match/match_rules.cpp): the network pump hands over the joined
// Blaze game (0 for none); in an EASHL game a major brings no game misconduct.
void UpdateMatchRules(PPCContext &ctx, uint8_t *base, uint32_t game, uint64_t game_id);
bool EashlRules();
// EASHL fights (online/client/match/fight_rules.cpp): a club game or a Team Play game with OTP Club
// Rules on, where only both players' Y starts a fight.
bool EashlFights();
// Online Team Play or EASHL (the dedicated relay's games, 3+ players).
bool TeamPlayGame();
// An Online Team Play game (OSDK_gameMode 3: matchmade or a lobby session, not an EASHL club game):
// where vote kick is (online/client/match/vote_kick.h).
bool OnlineTeamPlay();
// EASHL 3 on 3 (online/client/match/three_on_three.cpp): a lobby session made with Skaters 3 or a 3 on 3
// club match (online/client/lobby/club_format.cpp). NHL_3V3=1 forces it.
bool ThreeOnThree();
// A 3 on 3 game's outdoor rink (not a club match's: it keeps the EASHL arena) lays its ice decals onto the frosty ice (NHL_3V3_OUTDOOR_ICE=0: off,
// for a before/after look).
bool ThreeOnThreeOutdoorIce();
void SetThreeOnThreeSession(bool on, bool arcade);
// Offline Threes or a created-pro Drop-In session with Skaters 33.
bool ArcadeThrees();
uint32_t ThreesSeed();

// The joined Blaze game's OSDK_gameMode (1 Versus, 3 Team Play, 5 EASHL Club, 6 HUT; -1 none;
// online/client/match/match_rules.cpp), for Discord Rich Presence (online/client/social/discord_presence.h).
int OnlineGameMode();
// An online match where a player away from the controller loses (online/client/match/afk_kick.h): any but
// a GM Connected league's game, a club practice and a Versus game against a friend (or with one).
bool AfkRules();
// An EASHL club practice (the game's ClubIDPractice names the club).
bool ClubPractice();
// Co-op Play a Friend: an Online Versus game reached through a friend invite, where both friends may take
// one side against the CPU (online/client/lobby/coop_versus_assets.inc; the front end asks through
// ION_GameSetup.IsSelectPlayNowOnBoot, online/client/match/three_on_three.cpp). NHL_COOP_VERSUS=0: off.
bool CoopVersus();
// In an online game or its lobby (SetInGame).
bool InOnlineGame();
// A lobby Team Play session (its ClubRules attribute "0" or "1"; online/client/match/match_rules.cpp).
bool LobbySession();
// Its Club Rules: 1 on, 0 off, -1 not a lobby session.
int LobbySessionClubRules();

}  // namespace nhl::online
