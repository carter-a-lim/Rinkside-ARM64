#include "online/client/social/chat.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>

#include <rex/logging.h>

#include "online/client/profile/account.h"
#include "online/client/social/chat_filter.h"
#include "shared/performance/frame_pacing.h"
#include "offline/mods/mods.h"
#include "online/client/network/online.h"
#if defined(NHL_HAVE_VULKAN_BACKEND) || defined(__APPLE__)
#include "online/client/social/voice.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/observer.h"
#endif
#include "online/client/match/forfeit.h"
#include "online/client/match/vote_kick.h"

namespace nhl::chat {
namespace {

constexpr size_t kHistory = 50;
// The global room is polled this often while the player is signed in.
constexpr auto kPollEvery = std::chrono::seconds(2);

std::mutex g_mutex;
std::deque<Message> g_messages;  // the game room
std::deque<Message> g_global;    // the global room
std::deque<std::string> g_outgoing;
std::atomic<uint64_t> g_revision{0};
std::atomic<uint64_t> g_game_count{0}, g_global_count{0};
std::atomic<bool> g_connected{false};
std::atomic<uint64_t> g_game_id{0};    // the connected Blaze game's id
std::atomic<uint64_t> g_post_game{0};  // the post-game room's game id (0: none)
std::atomic<int64_t> g_post_game_since{0};
constexpr int64_t kPostGameMs = 15 * 60 * 1000;  // the match server keeps a room as long
std::atomic<int> g_room{int(Room::kNone)};
std::atomic<int> g_selected{int(Room::kGlobal)};
std::atomic<bool> g_game_was_open{false};
// A match is loading or being played (InMatch); when gameplay was last on screen.
std::atomic<bool> g_in_match{false};
std::atomic<int64_t> g_last_play_ms{0};
constexpr int64_t kNoPlayEndsMatchMs = 5 * 60 * 1000;

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

bool Flag(const char* name, bool fallback) {
  const char* v = std::getenv(name);
  if (!v || !*v) return fallback;
  return std::strcmp(v, "0") != 0;
}

bool Echo() {
  static const bool on = Flag("NHL_CHAT_ECHO", false);
  return on;
}

// Before the name of one who writes in a match's chat from the stands (the server's, messaging.rs).
const std::string kSpectator = "(Spectator) ";

// The account name, followed live (online/client/profile/account.h: a rename shows without a restart).
std::string LocalName() {
  std::string name = nhl::account::Username();
  return name.empty() ? std::string("You") : name;
}

// Printable ASCII and Latin-1's accented letters only (what our font draws and the
// word filter reads: online/client/social/chat_filter.h), trimmed and clamped to kMaxLength bytes.
std::string Clean(std::string_view text) {
  std::string out = Sanitize(text, kMaxLength);
  while (!out.empty() && out.back() == ' ') out.pop_back();
  size_t lead = 0;
  while (lead < out.size() && out[lead] == ' ') ++lead;
  return out.substr(lead);
}

// A line at the epoch is history: in the room's list, never popped up or counted unread.
void Add(std::deque<Message>& room, std::string from, std::string text, bool mine,
         std::chrono::steady_clock::time_point at = std::chrono::steady_clock::now()) {
  const bool global = &room == &g_global;
  std::lock_guard lock(g_mutex);
  room.push_back({std::move(from), std::move(text), mine, at, global ? Room::kGlobal : Room::kGame});
  while (room.size() > kHistory) room.pop_front();
  if (at != std::chrono::steady_clock::time_point{})
    (global ? g_global_count : g_game_count).fetch_add(1, std::memory_order_relaxed);
  g_revision.fetch_add(1, std::memory_order_relaxed);
}

bool SameName(std::string_view a, std::string_view b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
           return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
         });
}

bool Enabled();
bool SignedIn();

// A room's thread: the global room's polls the server while the player is signed in
// (lines that come during a match are kept as history: the room is closed then); the
// post-game room's polls while there is one (g_post_game). Each sends what the player
// typed there. Started with the first CurrentRoom() that finds the player signed in.
class ServerRoom {
 public:
  explicit ServerRoom(bool post_game) : post_game_(post_game) {}
  void Start() {
    std::call_once(started_, [this] { std::thread([this] { Run(); }).detach(); });
  }
  void Send(std::string text) {
    {
      std::lock_guard lock(mutex_);
      if (outgoing_.size() < 8) outgoing_.push_back(std::move(text));
    }
    wake_.notify_one();
  }

 private:
  void Run() {
    uint64_t last = 0, room = 0;
    bool loaded = false, missed = false;  // missed: the global room was closed (a match)
    for (;;) {
      std::deque<std::string> sending;
      {
        std::unique_lock lock(mutex_);
        wake_.wait_for(lock, kPollEvery, [this] { return !outgoing_.empty(); });
        sending.swap(outgoing_);
      }
      std::deque<Message>& lines = post_game_ ? g_messages : g_global;
      if (post_game_) {
        const uint64_t now_room = g_post_game.load(std::memory_order_relaxed);
        if (now_room != room) room = now_room, last = 0;
        if (!room) continue;  // the room closed: what was typed for it goes nowhere
      }
      for (const std::string& text : sending)
        if (std::string why = nhl::account::SendGlobalChat(text, room); !why.empty())
          Add(lines, "RinkSide", "Message not sent: " + Clean(why), false);  // server text: cleaned as any line
      if (post_game_ ? !SignedIn() : !GlobalOpen()) {
        missed = !post_game_;
        continue;
      }
      const auto now = std::chrono::steady_clock::now();
      auto page = nhl::account::FetchGlobalChat(last, room);
      if (!page) continue;
      // A restarted server numbers its lines from 1 again: start over and
      // take its recent lines as history.
      if (page->last < last) {
        last = 0;
        loaded = false;
        continue;
      }
      // The global room's first page is history: in the room's list but not popped up on
      // the screen. So is what came during a match, when the room was closed. The
      // post-game room's lines are all new; the player's own are on screen already (Post).
      const bool history = !post_game_ && (!loaded || missed);
      missed = false;
      for (const auto& line : page->lines) {
        std::string text = Censor(Clean(line.text));
        std::string from = Clean(line.from);
        const bool mine = SameName(from, LocalName());
        if (text.empty() || (post_game_ && mine)) continue;
        if (!history) REXLOG_INFO("[chat] {} from {} ({} chars)", post_game_ ? "line" : "global line", from, text.size());
        Add(lines, from.empty() ? "Player" : from, std::move(text), mine,
            history ? std::chrono::steady_clock::time_point{} : now);
      }
      if (!loaded && !post_game_) REXLOG_INFO("[chat] global room: {} recent lines", page->lines.size());
      last = std::max(last, page->last);
      loaded = true;
    }
  }

  const bool post_game_;
  std::once_flag started_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<std::string> outgoing_;
};

ServerRoom& Global() {
  static ServerRoom* room = new ServerRoom(false);  // its thread outlives exit
  return *room;
}

ServerRoom& PostGameRoom() {
  static ServerRoom* room = new ServerRoom(true);
  return *room;
}

bool Enabled() {
  static const bool enabled = Flag("NHL_CHAT", true);
  return enabled;
}

bool SignedIn() { return Enabled() && nhl::account::Available(); }

void SetInMatch(bool in_match, const char* why) {
  if (in_match) g_last_play_ms.store(NowMs(), std::memory_order_relaxed);
  if (g_in_match.exchange(in_match, std::memory_order_relaxed) == in_match) return;
  // The box talks to the game room through the match and its post-game screens.
  if (in_match) g_selected.store(int(Room::kGame), std::memory_order_relaxed);
  REXLOG_INFO("[chat] {} ({}): global room {}", in_match ? "match on" : "match over", why,
              in_match ? "closed" : "open");
  g_revision.fetch_add(1, std::memory_order_relaxed);
}

void ClearMessages() {
  std::lock_guard lock(g_mutex);
  g_messages.clear();
  g_outgoing.clear();
  g_revision.fetch_add(1, std::memory_order_relaxed);
}

void EndPostGame(const char* why) {
  if (g_post_game.exchange(0, std::memory_order_relaxed) == 0) return;
  REXLOG_INFO("[chat] post-game room closed ({}): chat off, cleared", why);
  ClearMessages();
}

}  // namespace

uint64_t GameId() { return g_game_id.load(std::memory_order_relaxed); }

uint64_t PostGame() {
  const uint64_t game = g_post_game.load(std::memory_order_relaxed);
  if (game && NowMs() - g_post_game_since.load(std::memory_order_relaxed) > kPostGameMs) {
    EndPostGame("15 min");
    return 0;
  }
  return game;
}

bool InMatch() {
  if (!g_in_match.load(std::memory_order_relaxed)) return false;
  const int64_t now = NowMs();
  if (nhl::frame_pacing::InGameplay())
    g_last_play_ms.store(now, std::memory_order_relaxed);
  else
  if (now - g_last_play_ms.load(std::memory_order_relaxed) > kNoPlayEndsMatchMs)
    SetInMatch(false, "no gameplay for 5 min");
  return g_in_match.load(std::memory_order_relaxed);
}

// A copy behind the others fast-forwards without presenting gameplay frames for minutes
// (run chat-check-1209-vs3); its sim still ticks, so the match is not taken for over.
void OnSimTick() { g_last_play_ms.store(NowMs(), std::memory_order_relaxed); }

void OnAssetOpen(std::string_view path) {
  std::string p(path);
  for (char& c : p) c = char(std::tolower(static_cast<unsigned char>(c)));
  if (p.find("loadingscreenhub.big") != std::string::npos) {
    EndPostGame("a new match");
    return SetInMatch(true, "loading screen");
  }
  // The post-game room lasts until the player leaves the post-game screens.
  for (const char* left : {"nhlmainmenubackground.big", "modeentry.big", "matchmakingscreen.big"})
    if (p.find(left) != std::string::npos) EndPostGame(left);
  // The match is over: online post-game, back in the menus, or a mode's end (a season's
  // calendar, the end-of-mode screen).
  for (const char* end : {"onlinepostgame.big", "nhlmainmenubackground.big", "modeentry.big", "endofmode.big",
                          "dm37_calendar.big"})
    if (p.find(end) != std::string::npos) return SetInMatch(false, end);
}

bool GameOpen() {
  return Enabled() && (Echo() || (nhl::online::Enabled() && (g_connected.load(std::memory_order_relaxed) || PostGame())));
}

bool GlobalOpen() { return SignedIn() && !InMatch(); }

Room CurrentRoom() {
  const bool game = GameOpen(), global = GlobalOpen();
  if (SignedIn()) Global().Start(), PostGameRoom().Start();
  // A new session opens on its game room.
  if (g_game_was_open.exchange(game, std::memory_order_relaxed) != game && game)
    g_selected.store(int(Room::kGame), std::memory_order_relaxed);
  Room room = Room(g_selected.load(std::memory_order_relaxed));
  if (room == Room::kGame && !game) room = Room::kGlobal;
  if (room == Room::kGlobal && !global) room = game ? Room::kGame : Room::kNone;
  if (g_room.exchange(int(room), std::memory_order_relaxed) != int(room))
    g_revision.fetch_add(1, std::memory_order_relaxed);
  return room;
}

void Select(Room room) {
  if (room == Room::kNone) return;
  g_selected.store(int(room), std::memory_order_relaxed);
  CurrentRoom();
}

uint64_t Count(Room room) {
  return (room == Room::kGlobal ? g_global_count : g_game_count).load(std::memory_order_relaxed);
}

bool Available() { return CurrentRoom() != Room::kNone; }

void Post(std::string_view typed, Room destination) {
  // "/kick <gamertag>": a vote kick (online/client/match/vote_kick.h), never a chat line.
  if (nhl::vote_kick::ChatCommand(Clean(typed))) return;
  // "/forfeit": a forfeit vote for this player's team (online/client/match/forfeit.h).
  if (nhl::forfeit::ChatCommand(Clean(typed))) return;
  std::string text = Censor(Clean(typed));
  if (text.empty()) return;
  const Room room = CurrentRoom();
  if (destination != Room::kNone && destination != room) return;
  if (room == Room::kGlobal) {
    REXLOG_INFO("[chat] global line queued ({} chars)", text.size());
    Global().Send(std::move(text));
    return;
  }
  if (room != Room::kGame) return;
#ifdef NHL_HAVE_VULKAN_BACKEND
  const bool watching = nhl::observer::On() && !nhl::midjoin::Playing();
#else
  const bool watching = false;
#endif
  Add(g_messages, (watching ? kSpectator : "") + LocalName(), text, true);
  if (Echo()) {
    std::thread([text] {
      std::this_thread::sleep_for(std::chrono::milliseconds(700));
      Received("Opponent", text);
    }).detach();
    return;
  }
  REXLOG_INFO("[chat] line queued ({} chars)", text.size());
  if (!g_connected.load(std::memory_order_relaxed) && PostGame()) return PostGameRoom().Send(std::move(text));
  std::lock_guard lock(g_mutex);
  if (g_outgoing.size() < 8) g_outgoing.push_back(std::move(text));
}

// A line from a player muted in the F1 menu's Match page (online/client/social/voice.h), never one's own.
static bool Hidden(const Message& m) {
#if defined(NHL_HAVE_VULKAN_BACKEND) || defined(__APPLE__)
  const bool spectator = m.from.starts_with(kSpectator);
  return !m.mine && nhl::voice::IsMuted(spectator ? m.from.substr(kSpectator.size()) : m.from);
#else
  (void)m;
  return false;
#endif
}

std::vector<Message> Recent(Room which, size_t max) {
  const bool game = GameOpen(), global = GlobalOpen();
  std::vector<Message> out;
  std::lock_guard lock(g_mutex);
  // The newest `max` lines, leaving out those of players this one muted (F1 > Match): muting
  // hides a player's messages, those already there too.
  auto take = [&](const std::deque<Message>& room) {
    size_t kept = 0;
    auto first = room.end();
    while (first != room.begin() && kept < max) {
      --first;
      if (!Hidden(*first)) ++kept;
    }
    for (auto it = first; it != room.end(); ++it)
      if (!Hidden(*it)) out.push_back(*it);
  };
  if ((which == Room::kGame || which == Room::kNone) && game) take(g_messages);
  if ((which == Room::kGlobal || which == Room::kNone) && global) take(g_global);
  if (which == Room::kNone) {
    std::stable_sort(out.begin(), out.end(), [](const Message& a, const Message& b) { return a.at < b.at; });
    if (out.size() > max) out.erase(out.begin(), out.end() - max);
  }
  return out;
}

uint64_t Revision() { return g_revision.load(std::memory_order_relaxed); }

std::optional<std::string> TakeOutgoing() {
  std::lock_guard lock(g_mutex);
  if (g_outgoing.empty()) return {};
  std::string text = std::move(g_outgoing.front());
  g_outgoing.pop_front();
  return text;
}

void Received(std::string_view from, std::string_view text) {
  // Filtered here too: the other side may run an older build or none at all.
  std::string clean = Censor(Clean(text));
  if (clean.empty()) return;
  std::string name = Clean(from);
  // The sender and length only: chat text is never logged. Except an offline echo
  // test's own lines (NHL_CHAT_ECHO=1 with NHL_CHAT_ECHO_LOG=1, tools/e2e/chat_accents.ps1):
  // the text as shown, in hex UTF-8, after the filter.
  static const bool echo_log = Echo() && Flag("NHL_CHAT_ECHO_LOG", false);
  if (echo_log) {
    std::string hex;
    for (unsigned char c : clean) hex += "0123456789abcdef"[c >> 4], hex += "0123456789abcdef"[c & 15];
    REXLOG_INFO("[chat] echo shown {}", hex);
  }
  REXLOG_INFO("[chat] line from {} ({} chars)", name, clean.size());
  Add(g_messages, name.empty() ? "Player" : std::move(name), std::move(clean), false);
}

void SetConnected(bool connected, uint64_t game_id) {
  if (connected) {
    if (!g_connected.load(std::memory_order_relaxed)) EndPostGame("a new game");
    if (game_id) g_game_id.store(game_id, std::memory_order_relaxed);
  }
  if (!g_connected.exchange(connected, std::memory_order_relaxed) || connected) return;
  // The game left its Blaze game during a match: at the final whistle it reports and leaves.
  // The match is over; the players still on the post-game screens chat in the match server's
  // room for this game.
  const uint64_t game = g_game_id.exchange(0, std::memory_order_relaxed);
  if (g_in_match.load(std::memory_order_relaxed) && game && SignedIn()) {
    SetInMatch(false, "the game ended");
    g_post_game_since.store(NowMs(), std::memory_order_relaxed);
    g_post_game.store(game, std::memory_order_relaxed);
    g_selected.store(int(Room::kGame), std::memory_order_relaxed);
    REXLOG_INFO("[chat] post-game room for game {}", game);
    g_revision.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  REXLOG_INFO("[chat] left the game: game chat cleared");
  ClearMessages();
}

void Clear() {
  EndPostGame("cleared");
  ClearMessages();
}

bool Connected() { return Echo() || g_connected.load(std::memory_order_relaxed); }

bool CanSend() { return Connected() || CurrentRoom() == Room::kGlobal || (CurrentRoom() == Room::kGame && PostGame()); }

namespace {
std::mutex g_notice_mutex;
std::string g_notice, g_notice_title;
}  // namespace

std::string UpdateNotice(std::string* title) {
  static std::once_flag started;
  std::call_once(started, [] {
    const char* version = std::getenv("NHL_RINKSIDE_VERSION");
    if (!version || !*version) return;  // not started by a release's launcher
    const char* platform = std::getenv("NHL_RINKSIDE_PLATFORM");
    // NHL_UPDATE_POLL_S (dev, test rigs): seconds between asks instead of 60.
    const char* poll_env = std::getenv("NHL_UPDATE_POLL_S");
    const int poll = poll_env && std::atoi(poll_env) > 0 ? std::atoi(poll_env) : 60;
    std::thread([v = std::string(version), p = std::string(platform && *platform ? platform : "windows"), poll] {
      for (;;) {
        if (auto notice = nhl::account::FetchUpdateNotice(v, p)) {
          std::lock_guard lock(g_notice_mutex);
          if (notice->text != g_notice && !notice->text.empty()) REXLOG_INFO("[update] {}", notice->text);
          g_notice = Clean(notice->text);
          g_notice_title = Clean(notice->title);
        }
        std::this_thread::sleep_for(std::chrono::seconds(poll));
      }
    }).detach();
  });
  std::lock_guard lock(g_notice_mutex);
  if (g_notice.empty()) {
    // Mods kept online play off (offline/mods/mods.h): said once at launch on the same card.
    const std::string mods = nhl::mods::OnlineNotice();
    if (!mods.empty()) {
      if (title) *title = "Mods are on";
      return mods;
    }
  }
  if (title) *title = g_notice_title.empty() ? "New update available" : g_notice_title;
  return g_notice;
}

namespace {
std::mutex g_match_mutex;
std::vector<MatchNotice> g_match;
uint32_t g_match_id = 0;
}  // namespace

void PostMatchNotice(std::string title, std::string body) {
  REXLOG_INFO("[match-notice] {} - {}", title, body);
  std::lock_guard lock(g_match_mutex);
  g_match.push_back({++g_match_id, Clean(title), Clean(body)});
  if (g_match.size() > 4) g_match.erase(g_match.begin());
}

std::vector<MatchNotice> MatchNotices() {
  std::lock_guard lock(g_match_mutex);
  return g_match;
}

}  // namespace nhl::chat
