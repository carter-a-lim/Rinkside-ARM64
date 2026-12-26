#include "online/client/hut/hut_afk.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <mutex>

#include <rex/logging.h>

#include "online/client/match/live_score.h"
#include "online/client/social/chat.h"
#include "shared/input/pad_activity.h"

namespace nhl::hut_afk {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
using std::chrono::seconds;

constexpr seconds kLimit{120}, kWarnBefore{30};
constexpr milliseconds kLongestStep{1000};  // a hang or a load between two ticks is not idle time

std::mutex g_mutex;
bool g_playing = false, g_warned = false, g_told = false, g_send = false;
uint32_t g_actions = 0;
milliseconds g_idle{0};
Clock::time_point g_last{};

seconds Limit() {
  static const seconds limit = [] {
    const char* v = std::getenv("NHL_HUT_AFK_SECONDS");
    return v && *v ? seconds(std::max(20, std::atoi(v))) : kLimit;
  }();
  return limit;
}

}  // namespace

void Tick(bool playing) {
  std::lock_guard lock(g_mutex);
  const auto now = Clock::now();
  const uint32_t actions = pad_activity::Count();
  if (!playing || !g_playing || actions != g_actions) {
    if (!playing || !g_playing) g_told = g_send = false;
    g_playing = playing;
    g_actions = actions;
    g_idle = milliseconds(0);
    g_warned = false;
    g_last = now;
    return;
  }
  const auto step = std::min(std::chrono::duration_cast<milliseconds>(now - g_last), kLongestStep);
  if (step.count() <= 0) return;
  g_last = now;
  if (g_told || !live_score::Shown()) return;
  g_idle += step;
  const seconds limit = Limit(), warn = std::min(kWarnBefore, limit / 2);
  if (!g_warned && g_idle >= limit - warn) {
    g_warned = true;
    chat::PostMatchNotice("Are you still there?", "Move within " + std::to_string(warn.count()) +
                          " seconds or you leave the match with a loss and no coins.");
  }
  if (g_idle >= limit) {
    g_told = g_send = true;
    REXLOG_INFO("[hut-afk] no controller action in {} s of play: telling the server", limit.count());
  }
}

std::optional<std::string> TakeOutgoing() {
  std::lock_guard lock(g_mutex);
  if (!g_send) return std::nullopt;
  g_send = false;
  return "afk";
}

// "out": this player was taken out; "opponent\t<name>": the other one was.
void Received(std::string_view text) {
  REXLOG_INFO("[hut-afk] server: {}", text);
  if (text == "out") {
    chat::PostMatchNotice("Removed for inactivity",
                          "You were away from the controller. The match is a loss and pays no coins.");
  } else if (text.starts_with("opponent\t")) {
    chat::PostMatchNotice("Opponent removed", std::string(text.substr(9)) + " was away from the controller.");
  }
}

}  // namespace nhl::hut_afk
