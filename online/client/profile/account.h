// The player's RinkSide account, for the F1 menu's Friends and Profile tabs
// (shared/renderer/core/nhl_overlay.cpp). The launcher passes its session as
// NHL_ACCOUNT_TOKEN and the server as NHL_MATCH_SERVER; requests run on a worker
// thread and the menu reads the latest snapshot, so drawing never waits on the
// network. Unavailable (offline play, no account) without both variables.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nhl::account {

struct Friend {
  std::string username;
  bool online = false;
  std::string status;  // "In menus", "Queue: Ranked", "Playing Versus", "In launcher"; "" offline
};

// Someone active on RinkSide (/api/online): the launcher or the game open.
struct OnlinePlayer {
  std::string username, status;
};

struct Friends {
  bool loaded = false;
  std::vector<Friend> friends;
  std::vector<std::string> incoming, outgoing;  // pending requests
  std::vector<OnlinePlayer> online;             // every active player, with what they're doing
};

struct RecentGame {
  std::string opponent;
  int my_score = -1, their_score = -1;  // -1: not reported
  bool ranked = false, confirmed = false;
  double elo_change = 0, elo_after = 0;
  bool has_elo = false;
};

struct Profile {
  bool loaded = false;
  std::string username, rank;  // rank "Unranked" during placement
  std::string avatar;          // Discord picture address ("" without one)
  int rating = 1000, placement_played = 0, placement_required = 5;
  int games = 0, wins = 0, losses = 0, draws = 0, goals_for = 0, goals_against = 0;
  std::vector<RecentGame> recent;
};

// Signed in (token and server known).
bool Available();
std::string Username();

// Queue a refresh; the snapshot updates when the reply arrives.
void RefreshProfile();
void RefreshFriends();
// Send or accept a friend request (accept = request someone who asked you).
void AddFriend(const std::string& username);
// Remove a friend, or decline / cancel a request.
void RemoveFriend(const std::string& username);

Profile GetProfile();
Friends GetFriends();
// The last request's problem ("" when fine), e.g. "signed out" after a 401.
std::string LastError();
// Short result of the last friend action, for a status line ("" when none).
std::string LastAction();
bool Busy();

// The menus' global chat room on the match server (online/client/social/chat.h). Both block: call them from
// the chat's own thread, never the game's or the renderer's.
struct ChatLine {
  uint64_t id = 0;
  std::string from, text;
};
struct ChatPage {
  std::vector<ChatLine> lines;  // oldest first
  uint64_t last = 0;            // the room's newest id
};
// Lines after id `after` (the room's recent ones for 0); nothing when the server can't be reached.
// `game` != 0: Blaze game `game`'s post-game room (the match server's GameChat: its players only)
// instead of the global room.
std::optional<ChatPage> FetchGlobalChat(uint64_t after, uint64_t game = 0);
// "" when the line was taken; else why not: the server's own words when it refused it (an
// admin's chat mute, with its end), or that it can't be reached.
std::string SendGlobalChat(const std::string& text, uint64_t game = 0);

// Online is only for the newest release: what the server says to a game on `version`
// ("" when it is the newest; nothing when the server can't be reached). Blocks.
// /api/release: the corner notice for a game on `version` ("" when there's none) and its
// title ("New update available", "Server restart"; "" from servers before titles).
struct UpdateNotice {
  std::string title, text;
};
std::optional<UpdateNotice> FetchUpdateNotice(const std::string& version, const std::string& platform);

// Every active player's Discord picture address (/api/online), by username as
// spelled ("" without one), and whether they have the verified badge; nothing when
// the server can't be reached. Blocks: for the lobby pictures' own thread
// (online/client/lobby/lobby_pictures.h).
struct OnlinePicture {
  std::string name, avatar;
  bool verified = false;
};
struct OnlinePlayers {
  std::vector<OnlinePicture> players;
  // The leaderboards' leaders (the first three of each board), online or not: name -> the
  // colour of their name on the menus (0xRRGGBB). Empty from a server that does not send them.
  std::vector<std::pair<std::string, uint32_t>> leaders;
};
std::optional<OnlinePlayers> FetchOnlinePictures();

// The Discord application id for Rich Presence (GET /api/discord/app; online/client/social/discord_presence.h):
// works with only NHL_MATCH_SERVER set. Nothing when the server can't be reached or has no
// Discord application. Blocks.
std::optional<std::string> FetchDiscordAppId();
// NHL_MATCH_SERVER without a trailing '/' ("" when unset), for picture addresses.
std::string MatchServerUrl();

// The live score of the online game the player is in (online/client/match/live_score.h), as JSON for
// POST /api/live. Blocks: call it from the live score's own thread.
bool PostLiveScore(const std::string& json);

// The player card backgrounds as the match server keeps them (GET /api/card-backgrounds):
// which you equipped, and each one's challenge (its EASHL line total: "games", "goals",
// "assists", "wins", "points"; "granted" by hand; "" everyone's), your progress and whether
// it's unlocked. `line` is false when the server couldn't read your EASHL line (only the
// default and granted ones count as unlocked then). Nothing when signed out or unreachable. Blocks.
struct CardBackgrounds {
  struct Entry {
    std::string id, stat;
    int need = 0, progress = 0;
    bool unlocked = false;
  };
  std::string equipped;
  bool line = false;
  std::vector<Entry> list;
};
std::optional<CardBackgrounds> FetchCardBackgrounds();
// Equips a background on the server (POST /api/card-backgrounds): "" when it took, else why not
// ("that card background is locked", "can't reach the server"...). Blocks.
std::string EquipCardBackground(const std::string& id);
// The colours for your name (GET /api/name-colors): the one you picked and every one with how to
// unlock it. `color` is the text on the ice, `glow` its halo. Nothing when signed out,
// unreachable or from a server without them. Blocks.
struct NameColors {
  struct Entry {
    std::string id, name, how;
    uint32_t color = 0;
    std::optional<uint32_t> glow;
    bool unlocked = false;
  };
  std::string equipped;
  std::vector<Entry> list;
};
std::optional<NameColors> FetchNameColors();
// Picks one (POST /api/name-colors): "" when it took, else why not. Blocks.
std::string EquipNameColor(const std::string& id);
// Sends a secret code (POST /api/card-backgrounds/secret): "" when it unlocked a background (its id
// in *id), else why not ("nothing here" for a wrong code, "can't reach the server"...). Blocks.
std::string UnlockCardSecret(const std::string& code, std::string* id);

// One request of the HUT page's own thread (online/client/hut/hut_site.cpp): `path` "/api/hut/...", a POST with `body` when there is
// one. The answer as it came; status 0 when none did. Blocks.
struct Answer {
  uint32_t status = 0;
  std::string text;
};
Answer Ask(const std::string& path, const std::string& body = "");

// Offline mode/match activity for the launcher's player list. Blocks on its own worker.
bool PostActivity(const std::string& mode, bool in_match);

// Sends a Team Play game's sync snapshots (online/client/diagnostics/desync_trace.cpp) to the match server.
// Blocks: call it from the trace's own thread.
bool UploadDesyncTrace(const std::string& data);

// The probe build's match stats (online/client/diagnostics/probe.cpp), a JSON object of numbers for
// POST /api/netstats. Blocks: call it from the probe's own thread.
bool PostNetstats(const std::string& json);

// The website's Watch (contract C10, online/client/spectating/spectate_remote.cpp): a match the player asked
// to watch from the website, taken once (GET /api/spectate/pending?wait=N). A long-poll: the
// server holds it up to `wait_seconds` and answers as soon as a Watch comes. Returns the HTTP
// status: 200 (`out` filled), 204 (none), anything else a failure (0: no answer). Each poll
// also tells the server this game is open.
struct SpectateAsk {
  std::string id;
  uint64_t game_id = 0;
  std::string mode;
  std::string seat;  // a join's position ("H:LW", "*" any, "lobby" a lobby); "" a Watch
};
int WaitSpectateRequest(int wait_seconds, SpectateAsk* out);

// The games going on and being set up (GET /api/lobbies), for the F1 menu's Lobbies page, with
// whether this player can join each now (documentation/online/mid-match-join.md).
struct LiveGame {
  std::string id, mode;
  bool playing = false;
  int minutes = 0, capacity = 0;
  std::string board;  // "TOR 2 - 1 MTL, 2nd 12:31" when the players' scoreboards give one
  struct Score {
    std::string away, home, period, clock;  // away "" when there is no board
    int away_score = 0, home_score = 0;
  } score;
  std::vector<std::string> players;
  bool joinable = false, in_progress = false, watchable = false;
  int watchers = 0;
  std::string why;                // why it can't be joined now ("" when it can)
  std::string access;             // "public", "password" or "friends"
  std::vector<std::string> open;  // the positions free in the match ("H:LW")
};
struct LiveGames {
  bool loaded = false;
  std::vector<LiveGame> games;
};
void RefreshLiveGames();
LiveGames GetLiveGames();
// Join a game from the list (POST /api/join): the running game then joins its lobby, or watches
// the match and asks for `seat` ("" lets the player choose). JoinStatus() says how it went.
void JoinLiveGame(const std::string& game_id, const std::string& seat, const std::string& password);
// Watch a match in progress (POST /api/spectate), a full one or one of another mode too.
void WatchLiveGame(const std::string& game_id, const std::string& password);
std::string JoinStatus();
// What became of it: "joined", "busy", "not_online" or "failed" (POST /api/spectate/ack).
// Both block: call them from the poller's own thread.
bool AckSpectate(const std::string& id, const std::string& result);

}  // namespace nhl::account
