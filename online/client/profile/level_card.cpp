#include "online/client/profile/level_card.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <thread>

#include <rex/logging.h>

#include "online/client/profile/account.h"
#include "online/client/network/online.h"
#include "online/client/spectating/midjoin.h"

namespace nhl::level_card {
namespace {

constexpr std::string_view kScreenMark = "changeMainScreen() [sScreenId, objContextData] ";
constexpr std::string_view kLeftBox = "[stdPopup] showByObj: message = YourOpponentHasLeftTheMatch";
constexpr double kWaitFor = 45.0;  // seconds to wait for the server to count the match
constexpr auto kPollEvery = std::chrono::seconds(2);

std::mutex g_mutex;
std::optional<Card> g_card;           // showing, or fading out (closed_at)
std::atomic<double> g_showing_until{0};  // Showing(): no end while it is up
std::optional<name_tags::OtpLine> g_start_line;  // taken when the Team Play match started
std::string g_start_tag;
bool g_was_team_play = false;
bool g_team_play_seen = false;        // a Team Play match since the last card: the next report screen is ours
uint64_t g_serial = 0;
std::atomic<uint64_t> g_polling{0};   // the card whose fresh line is being asked for

std::string Gamertag() {
  std::string name = account::Username();
  if (name.empty())
    if (const char* v = std::getenv("NHL_PROFILE_NAME")) name = v;
  return name;
}

bool Up() { return g_card && !g_card->closed_at; }  // g_mutex held

void Put(const Card& card) {  // g_mutex held
  g_card = card;
  g_showing_until = std::numeric_limits<double>::infinity();
}

bool Contains(std::string_view hay, std::string_view needle) {
  if (needle.size() > hay.size()) return false;
  for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
    size_t j = 0;
    while (j < needle.size() && std::tolower(static_cast<unsigned char>(hay[i + j])) ==
                                    std::tolower(static_cast<unsigned char>(needle[j])))
      ++j;
    if (j == needle.size()) return true;
  }
  return false;
}

// NHL_LEVEL_CARD_TEST_LINE (previews): level,level_xp,level_next,xp,game,win,grade,stats.
name_tags::OtpLine TestLine() {
  name_tags::OtpLine l;
  l.level = 7, l.level_xp = 380, l.level_next = 520, l.xp = 3260;
  l.last_game = 1, l.last_xp_game = 100, l.last_xp_win = 50, l.last_xp_grade = 78, l.last_xp_stats = 45;
  if (const char* v = std::getenv("NHL_LEVEL_CARD_TEST_LINE")) {
    long long xp = 0;
    std::sscanf(v, "%d,%d,%d,%lld,%d,%d,%d,%d", &l.level, &l.level_xp, &l.level_next, &xp, &l.last_xp_game, &l.last_xp_win,
                &l.last_xp_grade, &l.last_xp_stats);
    l.xp = xp;
  }
  return l;
}

// The XP a level takes (Blaze EashlStats.XpForLevel: 400 + 20 (L - 1)).
int XpForLevel(int level) { return 400 + 20 * (level - 1); }

// The line before a game that gave `gained`: the after line's level and XP taken back.
name_tags::OtpLine Before(name_tags::OtpLine after, int gained) {
  int level = after.level, into = after.level_xp;
  if (level >= 100) into = 0;
  into -= gained;
  while (into < 0 && level > 1) {
    --level;
    into += XpForLevel(level);
  }
  after.level = level;
  after.level_xp = std::max(into, 0);
  after.level_next = XpForLevel(level);
  after.xp -= gained;
  return after;
}

void Poll(uint64_t serial, std::string tag, long long known_game) {
  g_polling = serial;
  std::thread([serial, tag, known_game] {
    const auto start = std::chrono::steady_clock::now();
    int asks = 0;
    while (g_polling == serial) {
      const auto line = name_tags::FetchOtpLine(tag, 4000, true);
      ++asks;
      // A newer game than the one counted at the match's start; without a start line, any
      // game (the card says how much it gave).
      if (line && line->last_game > 0 && (known_game < 0 || line->last_game != known_game)) {
        std::lock_guard lock(g_mutex);
        if (Up() && g_card->serial == serial) {
          g_card->after = *line;
          g_card->counted_at = Now();
          if (!g_card->before || g_card->before->level < 1)
            g_card->before = Before(*line, line->last_xp_game + line->last_xp_win + line->last_xp_grade + line->last_xp_stats);
          REXLOG_INFO("[level-card] {}: game {} counted after {} asks: +{} XP ({} game, {} win, {} grade, {} stats), level {} -> {} ({}/{})",
                      tag, line->last_game, asks,
                      line->last_xp_game + line->last_xp_win + line->last_xp_grade + line->last_xp_stats, line->last_xp_game,
                      line->last_xp_win, line->last_xp_grade, line->last_xp_stats, g_card->before->level, line->level,
                      line->level_xp, line->level_next);
        }
        return;
      }
      if (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() > kWaitFor) {
        std::lock_guard lock(g_mutex);
        if (Up() && g_card->serial == serial) g_card->gave_up = true;
        REXLOG_WARN("[level-card] {}: the server did not count the match in {:.0f} s ({} asks)", tag, kWaitFor, asks);
        return;
      }
      std::this_thread::sleep_for(kPollEvery);
    }
  }).detach();
}

void Show(const std::string& reason, bool walkover = false) {
  const std::string tag = Gamertag();
  std::lock_guard lock(g_mutex);
  if (Up()) return;
  Card c;
  c.serial = ++g_serial;
  c.gamertag = tag;
  c.shown_at = Now();
  c.walkover = walkover;
  if (g_start_line && g_start_tag == tag) c.before = g_start_line;
  c.no_start_line = !c.before || c.before->level < 1;
  Put(c);
  g_team_play_seen = false;
  REXLOG_INFO("[level-card] shown over {} for {} (start line: {})", reason, tag,
              c.before ? fmt::format("level {} {}/{}, game {}", c.before->level, c.before->level_xp, c.before->level_next,
                                     c.before->last_game)
                       : std::string("none"));
  if (tag.empty()) {
    g_card->gave_up = true;
    return;
  }
  Poll(c.serial, tag, c.before ? c.before->last_game : -1);
}

void Hide(const std::string& reason) {
  std::lock_guard lock(g_mutex);
  if (!Up()) return;
  REXLOG_INFO("[level-card] closed ({}) after {:.1f} s", reason, Now() - g_card->shown_at);
  g_card->closed_at = Now();  // Current() drops it once it has faded out
  g_showing_until = g_card->closed_at + kFadeOut;
  g_polling = 0;
}

bool HasWalkoverCard() {
  std::lock_guard lock(g_mutex);
  return Up() && g_card->walkover;
}

// A Team Play match started: the line as it stands, for the card's "before".
void NoteMatchStart() {
  const std::string tag = Gamertag();
  {
    std::lock_guard lock(g_mutex);
    g_team_play_seen = true;
    g_start_line.reset();
    g_start_tag = tag;
  }
  if (tag.empty()) return;
  std::thread([tag] {
    const auto line = name_tags::FetchOtpLine(tag, 5000, true);
    std::lock_guard lock(g_mutex);
    if (g_start_tag != tag) return;
    g_start_line = line;
    if (line)
      REXLOG_INFO("[level-card] {} at the match start: level {} {}/{}, game {}", tag, line->level, line->level_xp,
                  line->level_next, line->last_game);
  }).detach();
}

void StartTest() {
  const char* v = std::getenv("NHL_LEVEL_CARD_TEST");
  if (!v || !*v) return;
  const int every = std::max(6, std::atoi(v));
  std::thread([every] {
    for (;;) {
      std::this_thread::sleep_for(std::chrono::seconds(every));
      {
        std::lock_guard lock(g_mutex);
        Card c;
        c.serial = ++g_serial;
        c.gamertag = Gamertag().empty() ? "Player1" : Gamertag();
        c.shown_at = Now();
        const auto after = TestLine();
        c.after = after;
        c.counted_at = c.shown_at;
        c.before = Before(after, after.last_xp_game + after.last_xp_win + after.last_xp_grade + after.last_xp_stats);
        Put(c);
        REXLOG_INFO("[level-card] test card: level {} -> {} ({}/{})", c.before->level, after.level, after.level_xp, after.level_next);
      }
      std::this_thread::sleep_for(std::chrono::seconds(every - 1));
      Hide("test");
    }
  }).detach();
}

}  // namespace

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

bool Showing() { return Now() < g_showing_until.load(std::memory_order_relaxed); }

bool Enabled() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_LEVEL_CARD");
    StartTest();
    return !(v && *v == '0');
  }();
  return on;
}

void OnAptTrace(std::string_view text) {
  if (!Enabled()) return;
  const bool team_play = nhl::online::TeamPlayGame();
  bool started = false;
  {
    std::lock_guard lock(g_mutex);
    if (team_play != g_was_team_play) {
      g_was_team_play = team_play;
      started = team_play;
    }
  }
  if (started) NoteMatchStart();
  if (text.find(kLeftBox) != std::string_view::npos && midjoin::OpponentsLeft()) return Show("the opponents-left box", true);
  if (text.find("[stdPopup] close()") != std::string_view::npos && HasWalkoverCard()) return Hide("the opponents-left box closed");
  const size_t at = text.find(kScreenMark);
  if (at == std::string_view::npos) return;
  std::string_view id = text.substr(at + kScreenMark.size());
  if (const size_t comma = id.find(','); comma != std::string_view::npos) id = id.substr(0, comma);
  const bool native = Contains(id, kNativeScreen);
  bool showing = false, ours = false;
  {
    std::lock_guard lock(g_mutex);
    showing = Up();
    ours = g_team_play_seen || team_play;
  }
  if (native && !showing && ours)
    Show(std::string(id));
  else if (!native && showing)
    Hide("screen " + std::string(id));
}

bool HoldsInput() {
  // The match ends in the middle of play, with the player's thumb on A.
  std::lock_guard lock(g_mutex);
  return Up() && g_card->walkover && Now() - g_card->shown_at < 3.5;
}

std::optional<Card> Current() {
  if (!Enabled()) return {};
  if (!Showing()) return {};
  std::lock_guard lock(g_mutex);
  if (g_card && g_card->closed_at && Now() - g_card->closed_at >= kFadeOut) g_card.reset();
  return g_card;
}

}  // namespace nhl::level_card
