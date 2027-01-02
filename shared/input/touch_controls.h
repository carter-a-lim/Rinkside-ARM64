// Portable touch-control layout and gesture recogniser for the iOS overlay
// (specs/ios-touch-controls.md §3-§6, specs/ios-menu-nav.md §1-§6).
//
// No SDL, UIKit or platform headers: the UIKit view (shared/app/ios/touch_overlay.mm)
// and TouchPad (shared/app/ios/touch_pad.mm) are thin adapters, and
// tools/tests/test_touch_controls.cpp drives the state machine on the host.
#pragma once

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>

namespace nhl::touch {

// ---- constants (spec §5.1) ----
inline constexpr float kHitSlop = 8.0f;
inline constexpr float kSwipeDist = 24.0f;
inline constexpr int64_t kSwipeTimeMs = 300;
// A direction within 35 degrees of an axis resolves; the 35-55 degree gap waits.
inline constexpr float kSwipeTan35 = 0.7002075f;
inline constexpr int64_t kHoldTimeMs = 400;
inline constexpr int64_t kHoldTimeShootMs = 250;
inline constexpr float kHoldDrift = 15.0f;
inline constexpr float kTapDist = 10.0f;
inline constexpr int64_t kTapTimeMs = 150;
inline constexpr int64_t kDoubleTapTimeMs = 250;
inline constexpr float kDoubleTapDist = 20.0f;
inline constexpr float kStickDeadzone = 0.12f;
inline constexpr float kStickBaseRadius = 52.0f;
inline constexpr float kStickKnobRadius = 27.0f;
inline constexpr float kStickTravel = 25.0f;

// ---- pulse durations (spec §5.4) ----
inline constexpr int64_t kPulseSpinMs = 70;
inline constexpr int64_t kPulsePassMs = 70;
inline constexpr int64_t kPulsePokeMs = 70;
inline constexpr int64_t kPulseSwitchMs = 70;
inline constexpr int64_t kPulseSaucerMs = 70;
inline constexpr int64_t kPulseFakeMs = 60;
inline constexpr int64_t kPulseDekeMs = 80;
inline constexpr int64_t kPulseShootMs = 80;
inline constexpr int64_t kPulseSkillMs = 100;
inline constexpr int64_t kPulseLiftMs = 70;
inline constexpr int64_t kPulseDiveMs = 100;
inline constexpr int64_t kPulseMenuMs = 70;
inline constexpr int64_t kPulseStartMs = 70;
inline constexpr int64_t kPulseFaceoffMs = 160;

inline int64_t NowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

enum class Mode { Hidden, Gameplay, Menu, Plays, Faceoff };
enum class Scheme { SkillStick, Nhl94 };
enum class Side { Offense, Defense };

// Digital inputs the overlay can write. Triggers are bits (the overlay only
// holds or pulses them); TouchPad maps them to the SDL virtual pad.
enum PadBit : uint32_t {
  kA = 1u << 0,
  kB = 1u << 1,
  kX = 1u << 2,
  kY = 1u << 3,
  kLB = 1u << 4,
  kRB = 1u << 5,
  kLS = 1u << 6,
  kRS = 1u << 7,
  kStart = 1u << 8,
  kBack = 1u << 9,
  kDpadUp = 1u << 10,
  kDpadDown = 1u << 11,
  kDpadLeft = 1u << 12,
  kDpadRight = 1u << 13,
  kLT = 1u << 14,
  kRT = 1u << 15,
};

struct PadOutput {
  uint32_t buttons = 0;
  // SDL axis convention: X right-positive, Y down-positive, -32768..32767.
  int16_t left_x = 0, left_y = 0, right_x = 0, right_y = 0;

  bool operator==(const PadOutput& o) const {
    return buttons == o.buttons && left_x == o.left_x && left_y == o.left_y &&
           right_x == o.right_x && right_y == o.right_y;
  }
  bool operator!=(const PadOutput& o) const { return !(*this == o); }
};

struct Settings {
  int size_percent = 100;     // 80..130
  int opacity_percent = 100;  // 30..100
  bool floating_stick = false;
  bool left_handed = false;
  bool gesture_hints = true;
  bool full_controls = false;

  bool operator==(const Settings& o) const {
    return size_percent == o.size_percent && opacity_percent == o.opacity_percent &&
           floating_stick == o.floating_stick && left_handed == o.left_handed &&
           gesture_hints == o.gesture_hints && full_controls == o.full_controls;
  }
  bool operator!=(const Settings& o) const { return !(*this == o); }
};

enum class Control : int {
  None = 0,
  Stick,
  Shoot,     // SHOOT / POKE / CHECK
  SkillPad,  // SKILL / CHECK / SPRINT
  Spin,      // SPIN / BLOCK
  Pass,      // PASS / SWITCH
  Start,
  Panel,
  Plays,
  Fight,
  DpadUp,
  DpadDown,
  DpadLeft,
  DpadRight,
  MenuA,
  MenuB,
  MenuX,
  MenuY,
  PlaysUp,
  PlaysRight,
  PlaysDown,
  PlaysLeft,
  PlaysY,
  PlaysClose,
  FaceoffPull,      // PULL: right stick back (win draw)
  FaceoffForward,   // GO FWD: right stick forward (push puck)
  FaceoffForehand,  // WIN FH: right stick back-left (forehand draw)
  FaceoffBackhand,  // WIN BH: right stick back-right (backhand draw)
  Count
};
inline constexpr int kControlCount = int(Control::Count);

struct ControlGeom {
  bool present = false;
  bool round = true;
  float cx = 0, cy = 0;  // centre (round) or rect centre (rect)
  float r = 0;           // round radius
  float w = 0, h = 0;    // rect size
};

struct Layout {
  float width = 0, height = 0;
  float scale = 1.0f;
  float safe_left = 0, safe_right = 0, safe_top = 0, safe_bottom = 0;
  std::array<ControlGeom, kControlCount> geom{};
  float stick_base_r = kStickBaseRadius;
  float stick_knob_r = kStickKnobRadius;
  float stick_travel = kStickTravel;
  bool dpad_present = false;
  float dpad_cx = 0, dpad_cy = 0, dpad_base_r = 62.0f;
};

enum class MenuAction : uint8_t {
  None = 0,
  Advance,
  RandomTeam,
  RandomLeague,
  CustomAI,
  Back,
  Help,
  SideAway,
  SideHome,
  PressStart,
};

struct MenuTarget {
  float x = 0, y = 0, w = 0, h = 0;  // screen points
  MenuAction action = MenuAction::None;
};

enum Dir : int { kDirNone = 0, kDirUp = 1, kDirRight = 2, kDirDown = 3, kDirLeft = 4 };

struct UiControl {
  bool present = false;
  bool pressed = false;
  int lit_dir = 0;       // Dir lit on the rim while swiping
  float progress = 0.0f; // SHOOT wind-up progress 0..1
};

struct UiState {
  Mode mode = Mode::Hidden;
  Scheme scheme = Scheme::SkillStick;
  Side side = Side::Offense;
  Settings settings;
  Layout layout;
  std::array<UiControl, kControlCount> controls{};
  bool stick_active = false;
  float stick_base_x = 0, stick_base_y = 0;
  float stick_knob_dx = 0, stick_knob_dy = 0;
  bool vision_latched = false;
  int menu_target_count = 0;
  std::array<MenuTarget, 32> menu_targets{};
};

// Layout for a viewport in screen points (origin top-left, y down). Anchored
// to the safe-area edges and scaled by height: 852x393 -> 1.0, 667x375 -> 0.95,
// iPad 1024x768 -> 1.16 (capped so tablet controls stay thumb-sized).
Layout ComputeLayout(float width, float height, float safe_left, float safe_right,
                     float safe_top, float safe_bottom, Mode mode, Scheme scheme,
                     Side side, const Settings& settings);

class Recognizer {
 public:
  Recognizer();

  // Configuration. Changing mode, scheme, side, viewport or geometry settings
  // releases everything (rule 5).
  void SetSettings(const Settings& settings);
  void SetMode(Mode mode);
  void SetScheme(Scheme scheme);
  void SetSide(Side side);
  void SetViewport(float width, float height, float safe_left, float safe_right,
                   float safe_top, float safe_bottom);
  void SetMenuTargets(const MenuTarget* targets, int count);

  // Touch input (ids are opaque; the UIKit adapter passes the UITouch pointer).
  void TouchDown(int64_t id, float x, float y, int64_t now_ms);
  void TouchMove(int64_t id, float x, float y, int64_t now_ms);
  void TouchUp(int64_t id, float x, float y, int64_t now_ms);
  void TouchCancel(int64_t id, int64_t now_ms);

  // Hold timers, pulse expiry, wind-up progress.
  void Tick(int64_t now_ms);
  // Rule 5: release held L3 / RB / wind-up (no shoot pulse) / LT latch / pulses.
  void ReleaseAll(int64_t now_ms);

  // App-layer pulses (direct-touch side stepping, background pause tap,
  // PLAYS popover choice after the mode change).
  void PulseDpad(int dir, int64_t now_ms);
  void PulseStart(int64_t now_ms);
  void PulseButtons(uint32_t bits, int64_t now_ms);

  PadOutput Output(int64_t now_ms) const;
  const UiState& ui() const { return ui_; }
  const Layout& layout() const { return ui_.layout; }
  uint64_t version() const { return version_; }

  // One-shot app requests consumed by TouchPad / the shell.
  int TakeSideRequest();  // 0 none, 1 away, 2 home
  bool TakePanelTap();
  bool TakePlaysTap();
  bool TakePlaysClosed();
  uint32_t TakePlaysChoice();  // d-pad / Y bits chosen in the popover, 0 if closed

 private:
  struct Touch {
    bool active = false;
    int64_t id = 0;
    int control = 0;
    float sx = 0, sy = 0, x = 0, y = 0;
    float max_dist = 0;
    int64_t start_ms = 0;
    bool locked = false;
    bool hold_fired = false;
    bool second_tap = false;
    bool stick = false;
    bool field = false;
    int swipe_dir = 0;
    uint32_t hold_bits = 0;
    bool windup = false;
    bool sweep = false;
    float sweep_dx = 0, sweep_dy = 0;
    float stick_origin_x = 0, stick_origin_y = 0;
    bool faceoff_hold = false;  // faceoff button: hold the right stick while pressed
    int faceoff_dir = 0;
    int16_t faceoff_rx = 0, faceoff_ry = 0;
  };

  struct Pulse {
    bool active = false;
    int64_t start_ms = 0;
    int64_t duration_ms = 0;
    uint32_t buttons = 0;
    bool has_right = false;
    int16_t right_x = 0, right_y = 0;
    bool has_left = false;
    int16_t left_x = 0, left_y = 0;
  };

  static constexpr int kMaxTouches = 10;
  static constexpr int kMaxPulses = 24;

  void RebuildLayout();
  void Refresh(int64_t now_ms);
  void Bump() { ++version_; }
  Touch* FindTouch(int64_t id);
  Touch* FindFreeTouch();
  void AddPulse(int64_t now_ms, int64_t duration_ms, uint32_t buttons, bool has_right = false,
                int right_x = 0, int right_y = 0, bool has_left = false, int left_x = 0,
                int left_y = 0);
  void CheckHold(Touch& t, int64_t now_ms);
  void FireSwipe(Control control, int dir, Touch& t, int64_t now_ms);
  void FireTap(Control control, Touch& t, int64_t now_ms);
  void FireMenuAction(MenuAction action, int64_t now_ms);
  int HitControl(float x, float y) const;

  UiState ui_;
  std::array<Touch, kMaxTouches> touches_{};
  std::array<Pulse, kMaxPulses> pulses_{};
  bool vision_latched_ = false;
  bool double_tap_armed_ = false;
  int64_t last_tap_lift_ms_ = 0;
  float last_tap_lift_x_ = 0, last_tap_lift_y_ = 0;
  int side_request_ = 0;
  bool panel_tap_ = false;
  bool plays_tap_ = false;
  bool plays_closed_ = false;
  uint32_t plays_choice_ = 0;
  int64_t last_now_ms_ = 0;
  uint64_t version_ = 1;
};

}  // namespace nhl::touch
