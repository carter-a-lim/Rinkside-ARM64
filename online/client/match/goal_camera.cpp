// Goal camera hold (online/client/match/goal_camera.h).

#include "online/client/match/goal_camera.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <optional>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/match/match_rules.h"
#include "online/client/match/scorer_banner.h"
#include "online/client/netplay/sim_pass.h"
#include "online/client/network/online.h"
#include "shared/gameplay/arcade_threes.h"

REX_EXTERN(__imp__sub_83467E18);
REX_EXTERN(__imp__sub_836673D8);
REX_EXTERN(__imp__sub_834553D8);
REX_EXTERN(__imp__sub_83434790);

namespace nhl::goal_camera {
bool (*scene_angles)(uint8_t* base, uint32_t out) = nullptr;

namespace {

using Clock = std::chrono::steady_clock;

// Camera director (*0x83B6DD00).
constexpr uint32_t kDirector = 0x83B6DD00;
constexpr uint32_t kMainId = 448;       // u32: the main camera's id
constexpr uint32_t kReplay = 500;       // byte: a replay is on screen (set each frame by vf+0x28)
constexpr uint32_t kCutInView = 336;    // the render copy of the cut-in's position (3 floats)
constexpr uint32_t kCutInLive = 428;    // byte, render copy: a cut-in is live
constexpr uint32_t kMainCamera = 584;   // u32: the main camera (+16 position, +32 pitch / yaw / roll)
constexpr uint32_t kSituation = 24, kSituationOn = 506;  // u32 camera shown in its place while the byte is set
constexpr uint32_t kShootoutA = 12, kShootoutB = 13;  // main camera ids of shootouts and penalty shots
constexpr uint32_t kGameOn = 4, kGoofOff = 5;  // SITCOM: play, and the time after a whistle or goal

constexpr float kExtra = 0.8f;      // a shot that lasts past the hold is cut into at most this much later
constexpr float kSettle = 0.3f;   // the play state after a goal is judged from here on
constexpr float kGiveUp = 6.0f;     // no cut-in this long after the goal: not a celebration
constexpr float kCutLag = 0.2f;     // the render copy shows a new cut-in within this
constexpr float kGone = 0.15f;      // no cut-in for this long: it was killed
constexpr float kAimShare = 0.95f;  // how far the view turns towards the scorer
constexpr float kMinZoom = 0.55f;   // the narrowest view, as a share of the camera's own
constexpr float kFrameHeight = 5.0f;  // metres of rink in the picture's height at the scorer, at the end
constexpr float kMostTurn = 1.4f;    // radians: a scorer further round than this is not turned to
constexpr float kChest = 1.0f;      // aimed below the head-room point (1.5 m above the body's middle)

float HoldSeconds() {
  static const float s = [] {
    const char* v = std::getenv("NHL_GOAL_CAM_HOLD");
    return v && *v ? std::clamp(float(std::atof(v)), 0.0f, 5.0f) : 2.8f;
  }();
  return s;
}

bool EnvOn(const char* name, bool fallback) {
  const char* v = std::getenv(name);
  return v && *v ? *v != '0' : fallback;
}

// EASHL: club games, Drop-In and lobby sessions; not matchmade Online Team Play.
bool Eashl() { return nhl::online::EashlRules() || nhl::online::EashlFights(); }

struct Hold {
  bool armed = false;      // a goal's celebration may start
  bool holding = false;    // a live cut-in is being kept off the screen
  bool releasing = false;  // a new shot started late enough: show it as soon as the render copy has it
  int scorer = -1;
  Clock::time_point goal, held_from, release_at, last_live;
  int id = 0;                          // the latest cut-in
  uint32_t target = 40;
  uint32_t shots = 0;                  // cut-ins since the goal
  float cut_pos[3] = {0, 0, 0};
  bool have_aim = false;
  float aim[3] = {0, 0, 0};            // the scorer, smoothed
  Clock::time_point aim_at;
  bool turn_decided = false, turn = false;  // from the first frame: can the view reach him gently
  float turned = 0, zoom = 1;          // the push-in's largest turn (radians) and narrowest view, for the log
};
std::mutex g_mutex;
Hold g_hold;
std::atomic<bool> g_holding{false};
std::atomic<bool> g_armed{false};

// The view for this frame's build (render thread).
struct View {
  bool on = false;
  float aim[3] = {0, 0, 0};
  float weight = 0;
};
thread_local View t_view;
thread_local bool t_building = false;

float Since(Clock::time_point t, Clock::time_point now) { return std::chrono::duration<float>(now - t).count(); }

float LoadF32(uint8_t* base, uint32_t at) {
  const uint32_t bits = REX_LOAD_U32(at);
  float v;
  std::memcpy(&v, &bits, 4);
  return v;
}
void StoreF32(uint8_t* base, uint32_t at, float v) {
  uint32_t bits;
  std::memcpy(&bits, &v, 4);
  REX_STORE_U32(at, bits);
}

// Call with g_mutex held.
void End(const char* why, Clock::time_point now) {
  if (g_hold.holding)
    REXLOG_INFO("[goal-camera] hold end: {} {:.2f} s after the goal, held {:.2f} s (cut-in {} on player {}, shot {}), "
                "view turned {:.0f} degrees, zoom {:.2f}x", why, Since(g_hold.goal, now), Since(g_hold.held_from, now),
                g_hold.id, g_hold.target, g_hold.shots, g_hold.turned * 57.29578f, 1.0f / g_hold.zoom);
  else
    REXLOG_INFO("[goal-camera] no hold: {} {:.2f} s after the goal", why, Since(g_hold.goal, now));
  g_hold = {};
  g_holding.store(false, std::memory_order_relaxed);
  g_armed.store(false, std::memory_order_relaxed);
  nhl::scorer_banner::OnShotShown();
}

// Render thread, before the frame's choice of view. True: keep the cut-in off the screen.
bool Frame(uint8_t* base, uint32_t director) {
  if (!g_armed.load(std::memory_order_relaxed)) return false;
  const auto now = Clock::now();
  std::lock_guard lock(g_mutex);
  if (!g_hold.armed) return false;
  const float after = Since(g_hold.goal, now);
  const uint32_t sitcom = ReadPlayState(base).sitcom;
  const bool live = REX_LOAD_U8(director + kCutInLive) != 0;
  if (sitcom != kGameOn && sitcom != kGoofOff) {
    // This thread can look in the middle of the goal's own tick, while the state is on its way from one to the other:
    // only one that stays (a goal after a review) means play was stopped. The first shot is 0.67 s away at least.
    if (!g_hold.holding && after < kSettle) return false;
    REXLOG_INFO("[goal-camera] play state {}", sitcom);
    return End(after < kSettle + 0.1f ? "play was already stopped (a goal after a review)" : "the celebration ended", now), false;
  }
  if (REX_LOAD_U8(director + kReplay)) return End("a replay started", now), false;
  if (!g_hold.holding) {
    if (after > kGiveUp || (live && after > HoldSeconds() + kExtra)) return End("no celebration shot", now), false;
    if (!live || g_hold.shots == 0) return false;
    g_hold.holding = true;
    g_hold.held_from = g_hold.last_live = now;
    g_holding.store(true, std::memory_order_relaxed);
    REXLOG_INFO("[goal-camera] hold start {:.2f} s after the goal: camera {} stays over cut-in {} on player {} (scorer {})",
                after, REX_LOAD_U32(director + kMainId), g_hold.id, g_hold.target, g_hold.scorer);
  }
  float pos[3];
  for (int k = 0; k < 3; ++k) pos[k] = LoadF32(base, director + kCutInView + 4 * k);
  const float moved = std::hypot(pos[0] - g_hold.cut_pos[0], pos[1] - g_hold.cut_pos[1], pos[2] - g_hold.cut_pos[2]);
  std::memcpy(g_hold.cut_pos, pos, sizeof pos);
  if (live) g_hold.last_live = now;
  else if (Since(g_hold.last_live, now) > kGone) return End("the cut-in was killed", now), false;
  if (g_hold.releasing) {
    // The snapshots the render thread blends lag the sim: wait for the new shot's place, so the
    // old one does not flash by.
    if (moved > 1.0f || Since(g_hold.release_at, now) > kCutLag) return End("next celebration shot", now), false;
  } else if (after > HoldSeconds() + kExtra) {
    return End("time is up", now), false;
  }
  return true;
}

// Where the view should turn this frame, after the main camera's update.
void Aim(uint8_t* base) {
  t_view.on = false;
  static const bool push = EnvOn("NHL_GOAL_CAM_PUSH", true);
  if (!push || !g_holding.load(std::memory_order_relaxed)) return;
  const auto now = Clock::now();
  std::lock_guard lock(g_mutex);
  if (!g_hold.holding) return;
  if (const auto head = nhl::scorer_banner::ScorerHead(g_hold.scorer)) {
    const float to[3] = {head->x, head->y - kChest, head->z};
    const float follow = g_hold.have_aim ? 1.0f - std::exp(-Since(g_hold.aim_at, now) / 0.2f) : 1.0f;
    for (int k = 0; k < 3; ++k) g_hold.aim[k] += (to[k] - g_hold.aim[k]) * follow;
    g_hold.have_aim = true;
    g_hold.aim_at = now;
  }
  if (!g_hold.have_aim) return;
  // Eased over the whole hold, so it never moves fast.
  const float whole = HoldSeconds() + kExtra / 2 - Since(g_hold.goal, g_hold.held_from);
  const float t = std::clamp(Since(g_hold.held_from, now) / std::max(whole, 0.5f), 0.0f, 1.0f);
  t_view.weight = t * t * (3.0f - 2.0f * t);
  std::memcpy(t_view.aim, g_hold.aim, sizeof t_view.aim);
  t_view.on = true;
}

// The main camera's vector to the aimed point; false when the view is not the main camera's own.
bool ToAim(uint8_t* base, float d[3]) {
  const uint32_t director = REX_LOAD_U32(kDirector);
  uint32_t camera = director && REX_LOAD_U8(director + kSituationOn) ? REX_LOAD_U32(director + kSituation) : 0;
  if (director && !camera) camera = REX_LOAD_U32(director + kMainCamera);
  if (!camera) return false;
  for (int k = 0; k < 3; ++k) d[k] = t_view.aim[k] - LoadF32(base, camera + 16 + 4 * k);
  const float dist = std::hypot(d[0], d[1], d[2]);
  return dist > 2.0f && dist < 120.0f;
}

float Wrap(float a) { return std::remainder(a, 6.2831853f); }

bool MayTurn(float angle) {
  std::lock_guard lock(g_mutex);
  if (!g_hold.turn_decided) {
    g_hold.turn_decided = true;
    g_hold.turn = std::abs(angle) < kMostTurn;
    if (!g_hold.turn) REXLOG_INFO("[goal-camera] the scorer is {:.0f} degrees round: the view does not turn", angle * 57.29578f);
  }
  return g_hold.turn;
}

void Note(float turned, float zoom) {
  std::lock_guard lock(g_mutex);
  g_hold.turned = std::max(g_hold.turned, turned);
  g_hold.zoom = std::min(g_hold.zoom, zoom);
}

}  // namespace

void OnGoal(uint8_t* base, int scorer) {
  static const bool any_mode = EnvOn("NHL_GOAL_CAM_HOLD_ANYMODE", false);
  if (HoldSeconds() <= 0.0f || (!any_mode && !Eashl())) return;
  const auto now = Clock::now();
  const uint32_t director = REX_LOAD_U32(kDirector);
  const uint32_t main_id = director ? REX_LOAD_U32(director + kMainId) : 0;
  std::lock_guard lock(g_mutex);
  if (g_hold.armed && Since(g_hold.goal, now) < 3.0f) return;  // the same goal handled twice
  if (main_id == kShootoutA || main_id == kShootoutB) {
    REXLOG_INFO("[goal-camera] no hold: a shootout or penalty shot (camera {})", main_id);
    return;
  }
  g_hold = {};
  g_hold.armed = true;
  g_hold.goal = now;
  g_hold.scorer = scorer;
  g_holding.store(false, std::memory_order_relaxed);
  g_armed.store(true, std::memory_order_relaxed);
  REXLOG_INFO("[goal-camera] goal by player {}: camera {}, holding for {:.1f} s", scorer, main_id, HoldSeconds());
}

void OnCutIn(int id, uint32_t target) {
  if (!g_armed.load(std::memory_order_relaxed)) return;
  const auto now = Clock::now();
  std::lock_guard lock(g_mutex);
  if (!g_hold.armed) return;
  if (id == 0) {
    if (g_hold.shots) End("the cut-in ended", now);
    return;
  }
  if (g_hold.shots && id == g_hold.id && target == g_hold.target) return;  // asks again: nothing new
  g_hold.id = id;
  g_hold.target = target;
  ++g_hold.shots;
  if (g_hold.holding && !g_hold.releasing && Since(g_hold.goal, now) >= HoldSeconds()) {
    g_hold.releasing = true;
    g_hold.release_at = now;
  }
}

bool Holding() { return g_holding.load(std::memory_order_relaxed); }
bool Armed() { return g_armed.load(std::memory_order_relaxed); }

}  // namespace nhl::goal_camera

// vf+0x28, render thread, once a frame: main camera changes, then which camera is on screen (+500..+508).
extern "C" REX_FUNC(sub_83467E18) {
  const uint32_t director = ctx.r3.u32;
  // The render copy, written again for each frame; the snapshots and the sim's own cut-in keep theirs.
  // A possession restart otherwise shows the faceoff cutaway until the puck is live.
  if (nhl::goal_camera::Frame(base, director) || nhl::arcade::HoldingFormation(base))
    REX_STORE_U8(director + nhl::goal_camera::kCutInLive, 0);
  __imp__sub_83467E18(ctx, base);
}

// The renderer builds a view from the director's position, angles and field of view.
extern "C" REX_FUNC(sub_836673D8) {
  using namespace nhl::goal_camera;
  Aim(base);
  t_building = t_view.on;
  __imp__sub_836673D8(ctx, base);
  t_building = false;
}

// vf+0xF8 (out, director, view): the view's pitch, yaw and roll. Yaw = atan2(x, z), pitch = -atan2(y, flat).
extern "C" REX_FUNC(sub_834553D8) {
  __imp__sub_834553D8(ctx, base);
  using namespace nhl::goal_camera;
  if (scene_angles && scene_angles(base, ctx.r3.u32)) return;
  if (!t_building) return;
  float d[3];
  if (!ToAim(base, d)) return;
  const uint32_t out = ctx.r3.u32;
  const float w = kAimShare * t_view.weight;
  const float pitch = LoadF32(base, out), yaw = LoadF32(base, out + 4);
  if (!MayTurn(Wrap(std::atan2(d[0], d[2]) - yaw))) {
    t_building = false;  // no zoom either
    return;
  }
  const float down = Wrap(-std::atan2(d[1], std::hypot(d[0], d[2])) - pitch) * w;
  const float side = Wrap(std::atan2(d[0], d[2]) - yaw) * w;
  StoreF32(base, out, pitch + down);
  StoreF32(base, out + 4, yaw + side);
  Note(std::hypot(down, side), 1.0f);
}

// vf+0x1E0 (director, view): the view's field of view (0.75 x the camera's, radians).
extern "C" REX_FUNC(sub_83434790) {
  __imp__sub_83434790(ctx, base);
  using namespace nhl::goal_camera;
  if (!t_building) return;
  float d[3];
  if (!ToAim(base, d)) return;
  const float fov = float(ctx.f1.f64);
  const float wanted = 2.0f * std::atan(kFrameHeight / 2.0f / std::hypot(d[0], d[1], d[2]));
  const float zoom = 1.0f - (1.0f - std::clamp(wanted / fov, kMinZoom, 1.0f)) * t_view.weight;
  ctx.f1.f64 = fov * zoom;
  Note(0.0f, zoom);
}
