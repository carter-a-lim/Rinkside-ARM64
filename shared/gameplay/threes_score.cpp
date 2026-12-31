#include "shared/gameplay/threes_score.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <cstdlib>
#include "offline/threes/lineup.h"
#include <fmt/format.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include "generated/default/nhllegacy_init.h"
#include "online/client/match/match_rules.h"

namespace nhl::arcade {
namespace {
constexpr uint32_t kGame = 0x83C87508;
constexpr uint32_t kStats = 0x83C1D120;  // 8330C678: two team stat tables, 1876 bytes apart
using Clock = std::chrono::steady_clock;
constexpr float kCountDuration = 1.95f;
struct Match {
  bool active = false, visible = false, finished = false;
  bool moneyPuck = true, winByTwo = false;
  int target = 0, period = 0, seconds = 180;
  std::array<int, 2> score{}, previous{};
  std::array<int, 4> queue{};
  uint32_t seed = 0, sequence = 0;
  int scorer = 0;
  bool awaitingReset = false, replay = false;
  Clock::time_point cutaway{};
};
Match match;
std::atomic<int> shadow{1};
std::mutex gate;

// Both clients and late joiners derive the same sequence without consuming
// any gameplay RNG. Ordinary pucks are common, +/-3 are rare.
void FillQueue() {
  constexpr int values[] = {1, 1, 1, 1, 1, 2, 2, 3, -1, -1, -2, -3};
  for (unsigned i = 0; i < match.queue.size(); ++i) {
    const uint32_t index = match.sequence + i;
    uint32_t n = match.seed + index * 2654435769u;
    n = (n ^ (n >> 16)) * 2246822519u;
    match.queue[i] = !match.moneyPuck || index == 0 ? 1 : values[(n ^ (n >> 13)) % std::size(values)];
  }
}

// A goal updates the score and sequence immediately. Keep the scored
// puck on the ice through the celebration and replay until a fresh draw.
void PublishPuck() {
  match.awaitingReset = false;
  match.cutaway = {};
  shadow.store(match.queue.front(), std::memory_order_relaxed);
}
}  // namespace

std::optional<ScoreCheckpoint> SaveScore() {
  std::lock_guard lock(gate);
  if (!match.active) return std::nullopt;
  return ScoreCheckpoint{match.seed, match.sequence, uint32_t(match.score[0]), uint32_t(match.score[1])};
}
void RestoreScore(const ScoreCheckpoint& state) {
  std::lock_guard lock(gate);
  // Seven to win online. A +3 from six can end at nine.
  if (!match.active || state.home > 9 || state.away > 9) return;
  match.seed = state.seed;
  match.sequence = state.goals;
  match.score = {int(state.home), int(state.away)};
  FillQueue();
  PublishPuck();
}

void StartScore() {
  std::lock_guard lock(gate);
  match = {};
  match.active = true;
  const bool offline = nhl::threes::Active();
  match.target = offline ? nhl::threes::Target() : 7;
  match.seed = nhl::online::ThreesSeed();
  if (offline) {
    match.moneyPuck = nhl::threes::MoneyPuck();
    match.winByTwo = nhl::threes::WinByTwo();
    const char* test = std::getenv("NHL_TEST_THREES_SEED");
    match.seed = test ? uint32_t(std::strtoul(test, nullptr, 10)) : uint32_t(Clock::now().time_since_epoch().count());
  }
  FillQueue();
  PublishPuck();
  REXLOG_INFO("[threes] target {} (0 = periods), puck seed {}, MoneyPuck {}, win by two {}",
              match.target, match.seed, match.moneyPuck, match.winByTwo);
}
void EndScore() {
  shadow.store(1, std::memory_order_relaxed);
  std::lock_guard lock(gate);
  match = {};
}

// 83408820 awards one goal, then updates the players. Keep the individual
// statistics as earned. Apply the extra points only to the team tables.
void CountGoal(uint8_t* base) {
  std::lock_guard lock(gate);
  const uint32_t stats = REX_LOAD_U32(kStats);
  if (!match.active || !stats) return;
  auto table = [&](int side) { return stats + 1876 * side; };
  const int home = REX_LOAD_U16(table(0)), away = REX_LOAD_U16(table(1));
  const int side = home == match.score[0] + 1 ? 0 : 1;
  if (home != match.score[0] + (side == 0) || away != match.score[1] + (side == 1)) return;
  match.previous = match.score;
  match.scorer = side;
  const int value = match.queue.front();
  match.score[side] += std::max(1, value);
  match.score[1 - side] = std::max(0, match.score[1 - side] + std::min(0, value));
  for (int t : {0, 1}) {
    const auto p = table(t);
    REX_STORE_U16(p, match.score[t]);
    REX_STORE_U16(table(1 - t) + 24, match.score[t]);  // stat 12: goals against
    // The period breakdown has four slots, the last shared by all extra periods.
    // Remove stolen points from the newest nonempty periods first.
    int delta = match.score[t] - match.previous[t] - (side == t);
    for (int i = std::min(REX_LOAD_U32(kGame + 436), 3u); i >= 0 && delta; --i) {
      const uint32_t slot = p + 2 * (1 + i);
      const int before = REX_LOAD_U16(slot);
      const int adjust = std::max(delta, -before);
      REX_STORE_U16(slot, before + adjust);
      delta -= adjust;
    }
  }
  ++match.sequence;
  FillQueue();
  match.awaitingReset = true;
  match.cutaway = {};
  REXLOG_INFO("[threes] goal {} puck {} away {} home {} next {}", match.sequence, value, match.score[1], match.score[0],
              match.queue[0]);
}

bool Finished(uint8_t* base) {
  std::lock_guard lock(gate);
  const auto period = REX_LOAD_U32(kGame + 436);
  const bool expired = !REX_LOAD_U16(kGame + 426) && !REX_LOAD_U16(kGame + 428);
  const int lead = std::abs(match.score[0] - match.score[1]);
  match.finished = match.target
                       ? std::max(match.score[0], match.score[1]) >= match.target && (!match.winByTwo || lead >= 2)
                       : lead && (period > 2 || (period == 2 && expired));
  return match.finished;
}
void ScoreCutaway() {
  std::lock_guard lock(gate);
  if (match.awaitingReset && !match.replay && match.cutaway == Clock::time_point{})
    match.cutaway = Clock::now();
}

void ResetPuck() {
  std::lock_guard lock(gate);
  if (match.active) PublishPuck();
}

bool ScoreClock(uint8_t* base, bool hidden) {
  std::lock_guard lock(gate);
  match.replay = REX_LOAD_U32(0x83C1D220) == 10;  // SITCOM replay, including non-goal highlights
  match.visible = !hidden && !match.replay && !match.awaitingReset;
  match.period = REX_LOAD_U32(kGame + 436);
  match.seconds = std::clamp<int>(REX_LOAD_U16(kGame + 426), 0, 180);
  return match.active && !match.replay && match.cutaway != Clock::time_point{} &&
         Clock::now() - match.cutaway < std::chrono::duration<float>(kCountDuration);
}
// The render thread never takes the score lock or reads guest positions.
int ShadowPuck() { return shadow.load(std::memory_order_relaxed); }

std::string HudText(std::string_view field) {
  std::lock_guard lock(gate);
  if (field == "mode") return match.active ? "yes" : "no";
  if (field == "money") return match.moneyPuck ? "yes" : "no";
  if (field == "target" && match.winByTwo) return fmt::format("{}  /  WIN BY 2", match.target);
  if (field == "target") return match.target ? fmt::format("FIRST TO {} WINS!", match.target) : "";
  // The first cutaway leaves about two seconds before the replay wipe.
  const float t = std::chrono::duration<float>(Clock::now() - match.cutaway).count();
  const bool popup = match.active && !match.replay && match.cutaway != Clock::time_point{} && t < kCountDuration;
  auto shown = match.previous;
  int scale = 100, alpha = 100;
  if (popup) {
    constexpr float first = .32f, steal = .88f, step = .22f;
    const auto side = match.scorer;
    const int earned = match.score[side] - shown[side];
    const int taken = shown[1 - side] - match.score[1 - side];
    const int gain = std::clamp(int((t - first) / step + 1), 0, earned);
    const int loss = std::clamp(int((t - steal) / step + 1), 0, taken);
    shown[side] += gain;
    shown[1 - side] -= loss;
    const float pulse = loss ? t - steal - step * (loss - 1) : gain ? t - first - step * (gain - 1) : t;
    scale += int((gain ? 9 : 22) * std::max(0.f, 1 - 5 * pulse));
    alpha = int(100 * std::clamp(t * 10, 0.f, 1.f));
  }
  const auto& q = match.queue;
  // Indexed by WithThreesHud. Period zero hides the dots in goal races.
  return fmt::format("{}|{}|{}|{:02}:{:02}|{}|{}|{}|{}|{}|{}|{}|{}|{}",
                     int(match.active && !match.finished && match.visible), match.score[1],
                     match.score[0], match.seconds / 60, match.seconds % 60, match.target ? 0 : match.period + 1, q[0],
                     q[1], q[2], q[3], popup ? scale : 0, shown[1], shown[0], alpha);
}
}  // namespace nhl::arcade

// SITCOM asks this on each whistle. 0 is final, 1 continues regulation,
// 2 starts a shootout. Leave the native intermission and final scripts intact.
REX_EXTERN(__imp__sub_8331DFE8);
extern "C" REX_FUNC(sub_8331DFE8) {
  if (!nhl::online::ArcadeThrees()) return __imp__sub_8331DFE8(ctx, base);
  ctx.r3.u64 = nhl::arcade::Finished(base) ? 0 : 1;
  if (!ctx.r3.u32) REXLOG_INFO("[threes] final in period {}", REX_LOAD_U32(0x83C87508 + 436) + 1);
}
