// The live score of an online game (online/client/match/live_score.h).

#include "online/client/match/live_score.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <thread>

#include <rex/logging.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/profile/account.h"
#ifdef _WIN32
#include "online/client/social/discord_presence.h"
#endif
#include "shared/gameplay/threes_score.h"
#include "online/client/match/match_rules.h"
#include "online/client/network/online.h"

namespace nhl::live_score {
namespace {

using Clock = std::chrono::steady_clock;
constexpr auto kFresh = std::chrono::milliseconds(1500);  // a scorebug not updated for this long is gone
constexpr auto kSendEvery = std::chrono::seconds(5);       // the clock changes every second
constexpr auto kResendEvery = std::chrono::seconds(20);    // the same board, so the server knows it's live

std::atomic<int> g_side{-1};  // SetSide(): 0 home, 1 away, -1 unknown
std::atomic<const char*> g_position{""};  // SetPosition(): "C", "LW"...; "" unknown

std::mutex g_mutex;
std::optional<Board> g_board;  // the scorebug's last update
Clock::time_point g_board_at;

bool LogOn() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_LIVE_SCORE_LOG");
    return v && *v && *v != '0';
  }();
  return on;
}

bool Digits(const std::string& s, size_t most) {
  return !s.empty() && s.size() <= most && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); });
}

// A team's short name: "VAN", an EASHL club's abbreviation, or "(A)" / "(H)" when both
// sides play the same team.
bool Team(const std::string& s) {
  return !s.empty() && s.size() <= 5 &&
         std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isalnum(c) || c == '(' || c == ')'; }) &&
         std::any_of(s.begin(), s.end(), [](unsigned char c) { return std::isalpha(c); });
}

// "1st", "2nd", "3rd", "OT", "2OT", "SO", "Final"...: short, letters in it, no clock.
bool Period(const std::string& s) {
  return !s.empty() && s.size() <= 6 && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isalnum(c); }) &&
         std::any_of(s.begin(), s.end(), [](unsigned char c) { return std::isalpha(c); });
}

// "12:34", or "45.3" in a period's last minute.
bool GameClock(const std::string& s) {
  const auto colon = s.find(':'), dot = s.find('.');
  if (colon != std::string::npos) return Digits(s.substr(0, colon), 2) && Digits(s.substr(colon + 1), 2) && s.size() - colon == 3;
  if (dot != std::string::npos) return Digits(s.substr(0, dot), 2) && Digits(s.substr(dot + 1), 1);
  return false;
}

std::optional<Board> Current() {
  std::lock_guard lock(g_mutex);
  return g_board && Clock::now() - g_board_at <= kFresh ? g_board : std::nullopt;
}

void Run() {
  std::optional<Board> sent, logged;
  int sent_side = -1;
  std::string sent_position;
  auto sent_at = Clock::now() - kResendEvery;
  for (;;) {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    const std::optional<Board> board = Current();
    if (!board) continue;
    if (LogOn()) {
      Board shown = *board;
      shown.clock.clear();
      if (shown != logged) {
        REXLOG_INFO("[live-score] {} {} - {} {} ({} {})", board->away, board->away_score, board->home_score,
                    board->home, board->period, board->clock);
        logged = shown;
      }
    }
    if (!online::Enabled() || !account::Available()) continue;
    const auto now = Clock::now();
    const int side = g_side.load(std::memory_order_relaxed);
    const std::string position = g_position.load(std::memory_order_relaxed);
    const bool same = board == sent && side == sent_side && position == sent_position;
    if (now - sent_at < (same ? kResendEvery : kSendEvery)) continue;
    // Parse() lets through letters, digits, '(', ')', ':' and '.' only: nothing to escape.
    const std::string body = "{\"away\":\"" + board->away + "\",\"home\":\"" + board->home +
                             "\",\"away_score\":" + std::to_string(board->away_score) +
                             ",\"home_score\":" + std::to_string(board->home_score) + ",\"period\":\"" +
                             board->period + "\",\"clock\":\"" + board->clock + "\"" +
                             (side == 0 ? ",\"side\":\"home\"" : side == 1 ? ",\"side\":\"away\"" : "") +
                             (position.empty() ? "" : ",\"position\":\"" + position + "\"") + "}";
    account::PostLiveScore(body);
    sent = board;
    sent_side = side;
    sent_position = position;
    sent_at = now;
  }
}

}  // namespace

bool Wanted() {
  // NHL_RINK_FEED: an observer copy's live rink also sends the board (online/client/spectating/rink_feed.cpp).
  // Discord Rich Presence shows the score too, offline included (online/client/social/discord_presence.h).
#ifdef __APPLE__
  static const bool wanted = LogOn() || std::getenv("NHL_RINK_FEED") || account::Available();
#else
  static const bool wanted = LogOn() || std::getenv("NHL_RINK_FEED") || account::Available() ||
                             discord_presence::Enabled();
#endif
  // An online match also reads it to tell play from the rest (online/client/match/afk_kick.cpp).
  return wanted || online::AfkRules();
}

std::optional<Board> Shown() { return Current(); }

void SetSide(int side) {
  g_side.store(side == 0 || side == 1 ? side : -1, std::memory_order_relaxed);
  g_position.store("", std::memory_order_relaxed);  // a new match: known at its first faceoff
  if (LogOn()) REXLOG_INFO("[live-score] side {}", side == 0 ? "home" : side == 1 ? "away" : "unknown");
}

void SetPosition(const char* position) {
  g_position.store(position, std::memory_order_relaxed);
  REXLOG_INFO("[live-score] position {}", position);
}

bool PositionKnown() { return *g_position.load(std::memory_order_relaxed) != 0; }

void OnScorebug(const std::vector<std::string>& row) {
  auto board = Parse(row);
  if (!board) return;
  static std::once_flag started;
  std::call_once(started, [] { std::thread(Run).detach(); });
  std::lock_guard lock(g_mutex);
  g_board = std::move(board);
  g_board_at = Clock::now();
}

std::optional<Board> Parse(const std::vector<std::string>& row) {
  if (row.size() < 5 || row.size() > 6) return std::nullopt;
  if (!Team(row[0]) || !Digits(row[1], 2) || !Team(row[2]) || !Digits(row[3], 2) || !Period(row[4])) return std::nullopt;
  if (row.size() == 6 && !row[5].empty() && !GameClock(row[5])) return std::nullopt;
  Board b;
  b.away = row[0];
  b.away_score = std::atoi(row[1].c_str());
  b.home = row[2];
  b.home_score = std::atoi(row[3].c_str());
  b.period = row[4];
  if (row.size() == 6) b.clock = row[5];
  return b;
}

}  // namespace nhl::live_score

// The scorebug's update (sub_829BCC18, its only caller) asks this first whether to hide it. The
// scorebug object is in r31, with the texts it gives the overlay as C strings, as of its last
// refresh (sub_829B7060): clock +68, period +76, home score +118, away score +182, home team
// +452, away team +484; +524 is 1 while it shows.
REX_EXTERN(__imp__sub_829B3D70);
extern "C" REX_FUNC(sub_829B3D70) {
  const uint32_t bug = ctx.r31.u32;
  __imp__sub_829B3D70(ctx, base);
  // Keep overlay_0 loaded for the scoring animation, including cutaways.
  if (nhl::online::ArcadeThrees() && nhl::arcade::ScoreClock(base, ctx.r3.u8 != 0))
    ctx.r3.u64 = 0;
  if (!bug || !nhl::live_score::Wanted() || !REX_LOAD_U8(bug + 524)) return;
  const auto text = [&](uint32_t offset, uint32_t size) {
    std::string s;
    for (uint32_t i = 0; i < size; ++i) {
      const char c = char(REX_LOAD_U8(bug + offset + i));
      if (!c) break;
      s += c;
    }
    return s;
  };
  nhl::live_score::OnScorebug({text(484, 8), text(182, 8), text(452, 8), text(118, 8), text(76, 32), text(68, 8)});
}
