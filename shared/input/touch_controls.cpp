#include "shared/input/touch_controls.h"

#include <algorithm>

namespace nhl::touch {
namespace {

float Clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

int16_t Axis(float unit, float magnitude) {
  const long v = std::lround(double(unit) * double(magnitude) * 32767.0);
  return int16_t(std::max(-32767L, std::min(32767L, v)));
}

// Direction of a swipe vector: resolved when within 35 degrees of an axis,
// kDirNone in the 35-55 degree gap (spec §5.1 SWIPE_ANGLE).
int ClassifyDir(float dx, float dy) {
  const float ax = std::fabs(dx), ay = std::fabs(dy);
  const float mx = std::max(ax, ay), mn = std::min(ax, ay);
  if (mx < 0.001f) return kDirNone;
  if (mn > kSwipeTan35 * mx) return kDirNone;
  if (ax >= ay) return dx > 0 ? kDirRight : kDirLeft;
  return dy > 0 ? kDirDown : kDirUp;
}

uint32_t DirBit(int dir) {
  switch (dir) {
    case kDirUp: return kDpadUp;
    case kDirDown: return kDpadDown;
    case kDirLeft: return kDpadLeft;
    case kDirRight: return kDpadRight;
    default: return 0;
  }
}

// Same radius on diagonals as the keyboard right stick (menu_kbm.cpp): a
// diagonal faceoff draw sends 23170 on each axis.
constexpr int kFaceoffDiag = 23170;

}  // namespace

Layout ComputeLayout(float width, float height, float safe_left, float safe_right,
                     float safe_top, float safe_bottom, Mode mode, Scheme scheme,
                     Side side, const Settings& settings) {
  Layout L;
  L.width = width;
  L.height = height;
  float s = height / 393.0f;
  if (s > 1.16f) s = 1.16f;  // iPad 1024x768 -> 1.16 (spec §3)
  if (s < 0.5f) s = 0.5f;
  s *= Clampf(float(settings.size_percent), 80.0f, 130.0f) / 100.0f;
  L.scale = s;

  const bool mirror = settings.left_handed;
  float sl = safe_left, sr = safe_right;
  if (mirror) std::swap(sl, sr);
  L.safe_left = sl;
  L.safe_right = sr;
  L.safe_top = safe_top;
  L.safe_bottom = safe_bottom;

  auto LX = [&](float off) { return sl + off * s; };
  auto RX = [&](float off) { return width - sr - off * s; };
  auto TY = [&](float off) { return safe_top + off * s; };
  auto BY = [&](float off) { return height - safe_bottom - off * s; };
  auto round = [&](Control c, float cx, float cy, float r) {
    auto& g = L.geom[int(c)];
    g.present = true;
    g.round = true;
    g.cx = cx;
    g.cy = cy;
    g.r = r * s;
  };
  auto rect = [&](Control c, float cx, float cy, float w, float h) {
    auto& g = L.geom[int(c)];
    g.present = true;
    g.round = false;
    g.cx = cx;
    g.cy = cy;
    g.w = w * s;
    g.h = h * s;
  };

  L.stick_base_r = kStickBaseRadius * s;
  L.stick_knob_r = kStickKnobRadius * s;
  L.stick_travel = kStickTravel * s;

  if (mode == Mode::Gameplay) {
    round(Control::Stick, LX(112), BY(103), 52);
    rect(Control::Start, RX(36), TY(30), 34, 34);
    rect(Control::Panel, RX(36), TY(72), 34, 34);
    rect(Control::Plays, RX(36), TY(114), 34, 34);
    if (settings.full_controls) round(Control::Fight, RX(36), TY(154), 20);
    if (scheme == Scheme::SkillStick) {
      round(Control::Shoot, RX(66), BY(177), 40);     // (786, 216)
      round(Control::SkillPad, RX(70), BY(73), 52);   // (782, 320)
      round(Control::Spin, RX(152), BY(131), 34);     // (700, 262)
      round(Control::Pass, RX(162), BY(49), 32);      // (690, 344)
    } else {
      round(Control::Shoot, RX(66), BY(163), 40);     // (786, 230)
      round(Control::SkillPad, RX(70), BY(63), 42);   // (782, 330) SPRINT
      if (side == Side::Offense) round(Control::Spin, RX(152), BY(131), 34);  // (700, 262)
      round(Control::Pass, RX(152), BY(53), 32);      // (700, 340)
    }
  } else if (mode == Mode::Menu) {
    L.dpad_present = true;
    L.dpad_cx = LX(112);
    L.dpad_cy = BY(93);
    L.dpad_base_r = 62.0f * s;
    round(Control::DpadUp, LX(112), BY(133), 22);     // (112, 260)
    round(Control::DpadDown, LX(112), BY(53), 22);    // (112, 340)
    round(Control::DpadLeft, LX(72), BY(93), 22);     // (72, 300)
    round(Control::DpadRight, LX(152), BY(93), 22);   // (152, 300)
    round(Control::MenuA, RX(62), BY(93), 38);        // (790, 300)
    round(Control::MenuB, RX(152), BY(53), 28);       // (700, 340)
    round(Control::MenuX, RX(152), BY(131), 24);      // (700, 262)
    round(Control::MenuY, RX(92), BY(171), 24);       // (760, 222)
    rect(Control::Start, RX(36), TY(30), 34, 34);
  } else if (mode == Mode::Plays) {
    round(Control::PlaysUp, RX(112), TY(74), 20);
    round(Control::PlaysRight, RX(72), TY(114), 20);
    round(Control::PlaysDown, RX(112), TY(154), 20);
    round(Control::PlaysLeft, RX(152), TY(114), 20);
    round(Control::PlaysY, RX(112), TY(194), 20);
    round(Control::PlaysClose, RX(36), TY(114), 17);
  } else if (mode == Mode::Faceoff) {
    rect(Control::Start, RX(36), TY(30), 34, 34);
    rect(Control::Panel, RX(36), TY(72), 34, 34);
    rect(Control::Plays, RX(36), TY(114), 34, 34);
    round(Control::FaceoffPull, RX(70), BY(73), 52);       // (782, 320)
    round(Control::FaceoffForward, RX(66), BY(177), 40);   // (786, 216)
    round(Control::FaceoffForehand, RX(152), BY(131), 34); // (700, 262)
    round(Control::FaceoffBackhand, RX(162), BY(49), 32);  // (690, 344)
  }

  if (mirror) {
    for (auto& g : L.geom) {
      if (g.present) g.cx = width - g.cx;
    }
    L.dpad_cx = width - L.dpad_cx;
  }
  return L;
}

Recognizer::Recognizer() { Refresh(0); }

void Recognizer::RebuildLayout() {
  ui_.layout = ComputeLayout(ui_.layout.width, ui_.layout.height, ui_.layout.safe_left,
                             ui_.layout.safe_right, ui_.layout.safe_top, ui_.layout.safe_bottom,
                             ui_.mode, ui_.scheme, ui_.side, ui_.settings);
}

void Recognizer::SetSettings(const Settings& settings) {
  if (settings == ui_.settings) return;
  const bool geometry = settings.size_percent != ui_.settings.size_percent ||
                        settings.left_handed != ui_.settings.left_handed ||
                        settings.floating_stick != ui_.settings.floating_stick ||
                        settings.full_controls != ui_.settings.full_controls;
  ui_.settings = settings;
  if (geometry) {
    ReleaseAll(last_now_ms_);
    RebuildLayout();
  }
  Refresh(last_now_ms_);
  Bump();
}

void Recognizer::SetMode(Mode mode) {
  if (mode == ui_.mode) return;
  ui_.mode = mode;
  ReleaseAll(last_now_ms_);
  RebuildLayout();
  Refresh(last_now_ms_);
  Bump();
}

void Recognizer::SetScheme(Scheme scheme) {
  if (scheme == ui_.scheme) return;
  ui_.scheme = scheme;
  ReleaseAll(last_now_ms_);
  RebuildLayout();
  Refresh(last_now_ms_);
  Bump();
}

void Recognizer::SetSide(Side side) {
  if (side == ui_.side) return;
  ui_.side = side;
  ReleaseAll(last_now_ms_);
  RebuildLayout();
  Refresh(last_now_ms_);
  Bump();
}

void Recognizer::SetViewport(float width, float height, float safe_left, float safe_right,
                             float safe_top, float safe_bottom) {
  if (width == ui_.layout.width && height == ui_.layout.height &&
      safe_left == ui_.layout.safe_left && safe_right == ui_.layout.safe_right &&
      safe_top == ui_.layout.safe_top && safe_bottom == ui_.layout.safe_bottom)
    return;
  ui_.layout.width = width;
  ui_.layout.height = height;
  ui_.layout.safe_left = safe_left;
  ui_.layout.safe_right = safe_right;
  ui_.layout.safe_top = safe_top;
  ui_.layout.safe_bottom = safe_bottom;
  ReleaseAll(last_now_ms_);
  RebuildLayout();
  Refresh(last_now_ms_);
  Bump();
}

void Recognizer::SetMenuTargets(const MenuTarget* targets, int count) {
  count = std::max(0, std::min(count, int(ui_.menu_targets.size())));
  bool changed = count != ui_.menu_target_count;
  for (int i = 0; i < count && !changed; ++i) {
    const auto& a = targets[i];
    const auto& b = ui_.menu_targets[i];
    changed = a.x != b.x || a.y != b.y || a.w != b.w || a.h != b.h || a.action != b.action;
  }
  if (!changed) return;
  ui_.menu_target_count = count;
  for (int i = 0; i < count; ++i) ui_.menu_targets[i] = targets[i];
}

Recognizer::Touch* Recognizer::FindTouch(int64_t id) {
  for (auto& t : touches_) {
    if (t.active && t.id == id) return &t;
  }
  return nullptr;
}

Recognizer::Touch* Recognizer::FindFreeTouch() {
  for (auto& t : touches_) {
    if (!t.active) return &t;
  }
  return nullptr;
}

void Recognizer::AddPulse(int64_t now_ms, int64_t duration_ms, uint32_t buttons, bool has_right,
                          int right_x, int right_y, bool has_left, int left_x, int left_y) {
  Pulse* slot = nullptr;
  for (auto& p : pulses_) {
    if (!p.active) {
      slot = &p;
      break;
    }
  }
  if (!slot) {
    // Reuse the oldest pulse.
    slot = &pulses_[0];
    for (auto& p : pulses_) {
      if (p.start_ms < slot->start_ms) slot = &p;
    }
  }
  slot->active = true;
  slot->start_ms = now_ms;
  slot->duration_ms = duration_ms;
  slot->buttons = buttons;
  slot->has_right = has_right;
  slot->right_x = int16_t(right_x);
  slot->right_y = int16_t(right_y);
  slot->has_left = has_left;
  slot->left_x = int16_t(left_x);
  slot->left_y = int16_t(left_y);
}

int Recognizer::HitControl(float x, float y) const {
  const Layout& L = ui_.layout;
  int best = 0;
  float best_d = kHitSlop + 0.001f;
  for (int i = 1; i < kControlCount; ++i) {
    const auto& g = L.geom[i];
    if (!g.present) continue;
    float d;
    if (g.round) {
      d = std::hypot(x - g.cx, y - g.cy) - g.r;
    } else {
      const float dx = std::fabs(x - g.cx) - g.w * 0.5f;
      const float dy = std::fabs(y - g.cy) - g.h * 0.5f;
      d = std::hypot(std::max(dx, 0.0f), std::max(dy, 0.0f)) +
          std::min(std::max(dx, dy), 0.0f);
    }
    if (d <= kHitSlop && d < best_d) {
      best_d = d;
      best = i;
    }
  }
  return best;
}

void Recognizer::TouchDown(int64_t id, float x, float y, int64_t now_ms) {
  last_now_ms_ = now_ms;
  if (ui_.mode == Mode::Hidden) return;
  Touch* t = FindFreeTouch();
  if (!t) return;
  *t = Touch{};
  t->active = true;
  t->id = id;
  t->sx = x;
  t->sy = y;
  t->x = x;
  t->y = y;
  t->start_ms = now_ms;

  // SHOOT double tap (Skill Stick offense): a second touch-down within
  // DOUBLE_TAP_TIME and DOUBLE_TAP_DIST of the first lift.
  bool second = false;
  if (ui_.mode == Mode::Gameplay && ui_.scheme == Scheme::SkillStick &&
      ui_.side == Side::Offense && double_tap_armed_ &&
      now_ms - last_tap_lift_ms_ <= kDoubleTapTimeMs) {
    const float dx = x - last_tap_lift_x_, dy = y - last_tap_lift_y_;
    if (dx * dx + dy * dy <= kDoubleTapDist * kDoubleTapDist) second = true;
  }
  double_tap_armed_ = false;

  int c = HitControl(x, y);
  if (c == 0 && ui_.mode == Mode::Gameplay && ui_.settings.floating_stick &&
      x < ui_.layout.width * 0.4f) {
    c = int(Control::Stick);
  }
  if (c == 0 && ui_.mode == Mode::Menu) {
    for (int i = 0; i < ui_.menu_target_count; ++i) {
      const auto& m = ui_.menu_targets[i];
      if (x >= m.x && x <= m.x + m.w && y >= m.y && y <= m.y + m.h) {
        t->field = true;
        t->locked = true;
        FireMenuAction(m.action, now_ms);
        Refresh(now_ms);
        Bump();
        return;
      }
    }
  }
  if (c == 0) {
    Refresh(now_ms);
    Bump();
    return;
  }
  // A second finger on the same control is ignored until the first lifts.
  for (const auto& o : touches_) {
    if (&o != t && o.active && o.control == c) {
      Refresh(now_ms);
      Bump();
      return;
    }
  }
  t->control = c;

  switch (Control(c)) {
    case Control::Stick:
      t->stick = true;
      if (ui_.settings.floating_stick) {
        t->stick_origin_x = x;
        t->stick_origin_y = y;
      } else {
        t->stick_origin_x = ui_.layout.geom[c].cx;
        t->stick_origin_y = ui_.layout.geom[c].cy;
      }
      break;
    case Control::Start:
      AddPulse(now_ms, kPulseStartMs, kStart);
      t->locked = true;
      break;
    case Control::Panel:
      panel_tap_ = true;
      t->locked = true;
      break;
    case Control::Plays:
      plays_tap_ = true;
      t->locked = true;
      break;
    case Control::Fight:
      AddPulse(now_ms, kPulseMenuMs, kY);
      t->locked = true;
      break;
    case Control::DpadUp: t->hold_bits = kDpadUp; break;
    case Control::DpadDown: t->hold_bits = kDpadDown; break;
    case Control::DpadLeft: t->hold_bits = kDpadLeft; break;
    case Control::DpadRight: t->hold_bits = kDpadRight; break;
    case Control::MenuA: t->hold_bits = kA; break;
    case Control::MenuB: t->hold_bits = kB; break;
    case Control::MenuX: t->hold_bits = kX; break;
    case Control::MenuY: t->hold_bits = kY; break;
    case Control::PlaysUp:
      plays_choice_ = kDpadUp;
      plays_closed_ = true;
      t->locked = true;
      break;
    case Control::PlaysRight:
      plays_choice_ = kDpadRight;
      plays_closed_ = true;
      t->locked = true;
      break;
    case Control::PlaysDown:
      plays_choice_ = kDpadDown;
      plays_closed_ = true;
      t->locked = true;
      break;
    case Control::PlaysLeft:
      plays_choice_ = kDpadLeft;
      plays_closed_ = true;
      t->locked = true;
      break;
    case Control::PlaysY:
      plays_choice_ = kY;
      plays_closed_ = true;
      t->locked = true;
      break;
    case Control::PlaysClose:
      plays_closed_ = true;
      t->locked = true;
      break;
    case Control::FaceoffPull:
      t->faceoff_hold = true;
      t->faceoff_rx = 0;
      t->faceoff_ry = 32767;
      t->faceoff_dir = kDirDown;
      t->locked = true;
      AddPulse(now_ms, kPulseFaceoffMs, 0, true, 0, 32767);
      break;
    case Control::FaceoffForward:
      t->faceoff_hold = true;
      t->faceoff_rx = 0;
      t->faceoff_ry = -32767;
      t->faceoff_dir = kDirUp;
      t->locked = true;
      AddPulse(now_ms, kPulseFaceoffMs, 0, true, 0, -32767);
      break;
    case Control::FaceoffForehand:
      t->faceoff_hold = true;
      t->faceoff_rx = -kFaceoffDiag;
      t->faceoff_ry = kFaceoffDiag;
      t->faceoff_dir = kDirLeft;
      t->locked = true;
      AddPulse(now_ms, kPulseFaceoffMs, 0, true, -kFaceoffDiag, kFaceoffDiag);
      break;
    case Control::FaceoffBackhand:
      t->faceoff_hold = true;
      t->faceoff_rx = kFaceoffDiag;
      t->faceoff_ry = kFaceoffDiag;
      t->faceoff_dir = kDirRight;
      t->locked = true;
      AddPulse(now_ms, kPulseFaceoffMs, 0, true, kFaceoffDiag, kFaceoffDiag);
      break;
    case Control::Shoot:
      t->second_tap = second;
      break;
    case Control::Spin:
      // BLOCK (Skill Stick defense) holds LB from touch-down; SPIN waits for
      // lift (tap) or 400 ms (protect puck) so a hold never also spins.
      if (ui_.scheme == Scheme::SkillStick && ui_.side == Side::Defense) t->hold_bits = kLB;
      break;
    default:
      break;
  }
  Refresh(now_ms);
  Bump();
}

void Recognizer::TouchMove(int64_t id, float x, float y, int64_t now_ms) {
  last_now_ms_ = now_ms;
  Touch* t = FindTouch(id);
  if (!t) return;
  t->x = x;
  t->y = y;
  const float dx = x - t->sx, dy = y - t->sy;
  const float dist = std::hypot(dx, dy);
  if (dist > t->max_dist) t->max_dist = dist;
  if (t->stick) {
    Refresh(now_ms);
    Bump();
    return;
  }
  if (t->control == 0) return;
  if (t->locked) {
    if (t->sweep) {
      t->sweep_dx = dx;
      t->sweep_dy = dy;
      Refresh(now_ms);
      Bump();
    }
    return;
  }
  const Control c = Control(t->control);
  // 1. Swipe: >= SWIPE_DIST within SWIPE_TIME, resolved within 35 degrees of an axis.
  if (!t->hold_fired && now_ms - t->start_ms <= kSwipeTimeMs && dist >= kSwipeDist) {
    const int dir = ClassifyDir(dx, dy);
    if (dir != kDirNone) {
      t->locked = true;
      t->swipe_dir = dir;
      FireSwipe(c, dir, *t, now_ms);
      Refresh(now_ms);
      Bump();
      return;
    }
    // Diagonal in the 35-55 degree gap: wait for the axis to resolve.
  }
  // 2. Hold (also checked from Tick while the thumb is still).
  CheckHold(*t, now_ms);
  Refresh(now_ms);
  Bump();
}

void Recognizer::CheckHold(Touch& t, int64_t now_ms) {
  if (t.locked || t.hold_fired || t.stick || t.control == 0) return;
  const Control c = Control(t.control);
  const bool shoot_offense =
      c == Control::Shoot && ui_.side == Side::Offense;
  const int64_t hold_ms = shoot_offense ? kHoldTimeShootMs : kHoldTimeMs;
  if (now_ms - t.start_ms < hold_ms) return;
  if (t.max_dist >= kHoldDrift) return;

  uint32_t bits = 0;
  bool windup = false, sweep = false;
  if (c == Control::Shoot) {
    if (ui_.side == Side::Offense) {
      windup = true;  // SHOOT: wind up (right stick ▼ held)
    } else if (ui_.scheme == Scheme::SkillStick) {
      bits = kRB;  // POKE: stick sweep (RB held, right stick on drag)
      sweep = true;
    } else {
      return;  // NHL 94 CHECK: no hold
    }
  } else if (c == Control::SkillPad) {
    bits = kLS;  // SKILL / CHECK / SPRINT: hustle
  } else if (c == Control::Spin) {
    if (ui_.scheme == Scheme::SkillStick && ui_.side == Side::Defense) return;  // BLOCK: no hold
    bits = kA;  // SPIN: protect puck
  } else if (c == Control::Pass) {
    bits = kRT;  // hard pass / last man back
  } else {
    return;
  }
  t.locked = true;
  t.hold_fired = true;
  t.hold_bits = bits;
  t.windup = windup;
  t.sweep = sweep;
  if (sweep) {
    t.sweep_dx = t.x - t.sx;
    t.sweep_dy = t.y - t.sy;
  }
}

void Recognizer::FireSwipe(Control c, int dir, Touch& t, int64_t now_ms) {
  if (ui_.mode != Mode::Gameplay) return;
  const int16_t full = 32767;
  auto right = [&](int d, int64_t ms, uint32_t bits = 0) {
    int rx = 0, ry = 0;
    if (d == kDirUp) ry = -full;
    else if (d == kDirDown) ry = full;
    else if (d == kDirLeft) rx = -full;
    else if (d == kDirRight) rx = full;
    AddPulse(now_ms, ms, bits, true, rx, ry);
  };
  if (ui_.scheme == Scheme::SkillStick) {
    if (ui_.side == Side::Offense) {
      switch (c) {
        case Control::Shoot:
          if (dir == kDirUp) right(dir, kPulseShootMs);         // slap shot
          else if (dir == kDirLeft || dir == kDirRight) right(dir, kPulseDekeMs);  // deke
          break;
        case Control::SkillPad:
          if (dir == kDirUp) right(dir, kPulseSkillMs, kRB);    // chip deke
          else if (dir == kDirDown) right(dir, kPulseSkillMs, kLB);  // kick to skate
          else if (dir == kDirRight) right(dir, kPulseSkillMs, kLB);  // loose puck deke
          else if (dir == kDirLeft) {                           // one-touch deke: LB + left stick ◀
            AddPulse(now_ms, kPulseSkillMs, kLB, false, 0, 0, true, -full, 0);
          }
          break;
        case Control::Pass:
          if (dir == kDirUp) AddPulse(now_ms, kPulseSaucerMs, kRB);  // saucer pass
          break;
        default:
          break;
      }
    } else {
      switch (c) {
        case Control::Shoot:  // POKE
          if (dir == kDirUp) AddPulse(now_ms, kPulseLiftMs, kA);  // stick lift, no RB
          break;
        case Control::SkillPad:  // CHECK: body check that way
          right(dir, kPulseDekeMs);
          break;
        case Control::Spin:  // BLOCK: swipe ▼ adds RB (dive), LB already held
          if (dir == kDirDown) t.hold_bits |= kRB;
          break;
        case Control::Pass:  // SWITCH: swipe ▲ = vision control ON (LT latched, no RT)
          if (dir == kDirUp) vision_latched_ = true;
          break;
        default:
          break;
      }
    }
  } else {  // NHL 94
    if (ui_.side == Side::Offense) {
      switch (c) {
        case Control::SkillPad:  // SPRINT: swipe ◀ ▶ = deke
          if (dir == kDirLeft || dir == kDirRight) right(dir, kPulseDekeMs);
          break;
        case Control::Pass:  // PASS: swipe ↑ = saucer pass
          if (dir == kDirUp) AddPulse(now_ms, kPulseSaucerMs, kRB);
          break;
        default:
          break;
      }
    } else {
      switch (c) {
        case Control::Shoot:  // CHECK: swipe ↑ = poke check
          if (dir == kDirUp) AddPulse(now_ms, kPulsePokeMs, kRB);
          break;
        case Control::SkillPad:  // SPRINT: swipe ◀ ▶ = body check left/right
          if (dir == kDirLeft || dir == kDirRight) right(dir, kPulseDekeMs);
          break;
        default:
          break;
      }
    }
  }
}

void Recognizer::FireTap(Control c, Touch& t, int64_t now_ms) {
  if (ui_.mode != Mode::Gameplay) return;
  const int16_t full = 32767;
  if (ui_.scheme == Scheme::SkillStick) {
    if (ui_.side == Side::Offense) {
      switch (c) {
        case Control::Shoot:
          if (t.second_tap) {
            AddPulse(now_ms, kPulseShootMs, 0, true, 0, -full);  // double tap = shoot
          } else {
            AddPulse(now_ms, kPulseFakeMs, 0, true, 0, full);    // fake shot (right stick ▼)
            double_tap_armed_ = true;
            last_tap_lift_ms_ = now_ms;
            last_tap_lift_x_ = t.x;
            last_tap_lift_y_ = t.y;
          }
          break;
        case Control::SkillPad:
          break;  // tap on the pad does nothing
        case Control::Spin:
          AddPulse(now_ms, kPulseSpinMs, kLT);  // spin
          break;
        case Control::Pass:
          AddPulse(now_ms, kPulsePassMs, kRT);  // pass
          break;
        default:
          break;
      }
    } else {
      switch (c) {
        case Control::Shoot:
          AddPulse(now_ms, kPulsePokeMs, kRB);  // poke check
          break;
        case Control::SkillPad:
          break;
        case Control::Spin:
          break;  // BLOCK: lift releases LB (block pass)
        case Control::Pass:
          if (vision_latched_) {
            vision_latched_ = false;  // untoggle, no RT
          } else {
            AddPulse(now_ms, kPulseSwitchMs, kRT);  // switch player
          }
          break;
        default:
          break;
      }
    }
  } else {  // NHL 94
    if (ui_.side == Side::Offense) {
      switch (c) {
        case Control::Shoot:
          AddPulse(now_ms, kPulseShootMs, kB);  // shoot
          break;
        case Control::Spin:
          AddPulse(now_ms, kPulseSpinMs, kLT);  // spin
          break;
        case Control::Pass:
          AddPulse(now_ms, kPulsePassMs, kA);  // pass
          break;
        default:
          break;
      }
    } else {
      switch (c) {
        case Control::Shoot:
          AddPulse(now_ms, kPulseShootMs, kB);  // body check
          break;
        case Control::Pass:
          AddPulse(now_ms, kPulsePassMs, kA);  // change player
          break;
        default:
          break;
      }
    }
  }
}

void Recognizer::FireMenuAction(MenuAction action, int64_t now_ms) {
  switch (action) {
    case MenuAction::Advance: AddPulse(now_ms, kPulseMenuMs, kA); break;
    case MenuAction::RandomTeam: AddPulse(now_ms, kPulseMenuMs, kX); break;
    case MenuAction::RandomLeague: AddPulse(now_ms, kPulseMenuMs, kY); break;
    case MenuAction::CustomAI: AddPulse(now_ms, kPulseMenuMs, kRB); break;
    case MenuAction::Back: AddPulse(now_ms, kPulseMenuMs, kB); break;
    case MenuAction::Help: AddPulse(now_ms, kPulseMenuMs, kB); break;
    case MenuAction::PressStart: AddPulse(now_ms, kPulseStartMs, kStart); break;
    case MenuAction::SideAway: side_request_ = 1; break;
    case MenuAction::SideHome: side_request_ = 2; break;
    default: break;
  }
}

void Recognizer::TouchUp(int64_t id, float x, float y, int64_t now_ms) {
  last_now_ms_ = now_ms;
  Touch* t = FindTouch(id);
  if (!t) return;
  t->x = x;
  t->y = y;
  const float dx = x - t->sx, dy = y - t->sy;
  const float dist = std::hypot(dx, dy);
  if (dist > t->max_dist) t->max_dist = dist;

  if (t->control != 0 && !t->stick && !t->field) {
    const Control c = Control(t->control);
    if (t->locked || t->hold_fired) {
      if (t->windup) {
        // Release ends the wind-up: right stick ▼ up, shoot (right stick ▲ pulse).
        AddPulse(now_ms, kPulseShootMs, 0, true, 0, -32767);
      }
    } else if (t->max_dist < kTapDist) {
      FireTap(c, *t, now_ms);
    } else if (c == Control::Shoot && ui_.scheme == Scheme::SkillStick &&
               ui_.side == Side::Offense && ClassifyDir(dx, dy) == kDirNone) {
      // SHOOT lifted unresolved in the 35-55 degree gap = fake shot (spec §6).
      AddPulse(now_ms, kPulseFakeMs, 0, true, 0, 32767);
    }
  }
  t->active = false;
  Refresh(now_ms);
  Bump();
}

void Recognizer::TouchCancel(int64_t id, int64_t now_ms) {
  last_now_ms_ = now_ms;
  Touch* t = FindTouch(id);
  if (!t) return;
  // Cancelled: release without firing a tap or a wind-up release shot.
  t->active = false;
  Refresh(now_ms);
  Bump();
}

void Recognizer::Tick(int64_t now_ms) {
  last_now_ms_ = now_ms;
  bool changed = false;
  for (auto& t : touches_) {
    if (!t.active) continue;
    if (!t.locked && !t.hold_fired && !t.stick && t.control != 0) {
      const bool was_locked = t.locked;
      CheckHold(t, now_ms);
      if (t.locked != was_locked) changed = true;
      // Wind-up progress ring: redraw while the SHOOT press is still a tap.
      if (!t.locked && t.control == int(Control::Shoot) && ui_.side == Side::Offense &&
          t.max_dist < kHoldDrift) {
        changed = true;
      }
    }
  }
  for (auto& p : pulses_) {
    if (p.active && now_ms >= p.start_ms + p.duration_ms) {
      p.active = false;
      changed = true;
    }
  }
  if (double_tap_armed_ && now_ms - last_tap_lift_ms_ > kDoubleTapTimeMs) {
    double_tap_armed_ = false;
  }
  Refresh(now_ms);
  if (changed) Bump();
}

void Recognizer::ReleaseAll(int64_t now_ms) {
  last_now_ms_ = now_ms;
  for (auto& t : touches_) t.active = false;
  for (auto& p : pulses_) p.active = false;
  vision_latched_ = false;
  double_tap_armed_ = false;
  Refresh(now_ms);
  Bump();
}

void Recognizer::PulseDpad(int dir, int64_t now_ms) {
  const uint32_t bit = DirBit(dir);
  if (!bit) return;
  AddPulse(now_ms, kPulseMenuMs, bit);
  Refresh(now_ms);
  Bump();
}

void Recognizer::PulseStart(int64_t now_ms) {
  AddPulse(now_ms, kPulseStartMs, kStart);
  Refresh(now_ms);
  Bump();
}

void Recognizer::PulseButtons(uint32_t bits, int64_t now_ms) {
  if (!bits) return;
  AddPulse(now_ms, kPulseMenuMs, bits);
  Refresh(now_ms);
  Bump();
}

PadOutput Recognizer::Output(int64_t now_ms) const {
  PadOutput o;
  if (ui_.mode == Mode::Hidden) return o;
  for (const auto& t : touches_) {
    if (!t.active) continue;
    if (t.stick) {
      const float dx = t.x - t.stick_origin_x, dy = t.y - t.stick_origin_y;
      const float dist = std::hypot(dx, dy);
      const float r = ui_.layout.stick_base_r;
      const float dz = r * kStickDeadzone;
      float mag = 0.0f;
      if (dist > dz && r > dz) mag = std::min(1.0f, (dist - dz) / (r - dz));
      if (mag > 0.0f && dist > 0.0001f) {
        o.left_x = Axis(dx / dist, mag);
        o.left_y = Axis(dy / dist, mag);
      }
      continue;
    }
    if (t.control == 0) continue;
    o.buttons |= t.hold_bits;
    if (t.faceoff_hold) {
      o.right_x = t.faceoff_rx;
      o.right_y = t.faceoff_ry;
    }
    if (t.windup) o.right_y = 32767;  // ▼ held
    if (t.sweep) {
      const float dist = std::hypot(t.sweep_dx, t.sweep_dy);
      if (dist >= kSwipeDist) {
        o.right_x = Axis(t.sweep_dx / dist, 1.0f);
        o.right_y = Axis(t.sweep_dy / dist, 1.0f);
      }
    }
  }
  if (vision_latched_) o.buttons |= kLT;
  for (const auto& p : pulses_) {
    if (!p.active || now_ms >= p.start_ms + p.duration_ms) continue;
    o.buttons |= p.buttons;
    if (p.has_right) {
      o.right_x = p.right_x;
      o.right_y = p.right_y;
    }
    if (p.has_left) {
      o.left_x = p.left_x;
      o.left_y = p.left_y;
    }
  }
  return o;
}

void Recognizer::Refresh(int64_t now_ms) {
  last_now_ms_ = now_ms;
  for (auto& c : ui_.controls) c = UiControl{};
  for (int i = 0; i < kControlCount; ++i) {
    ui_.controls[i].present = ui_.layout.geom[i].present;
  }
  ui_.vision_latched = vision_latched_;
  ui_.stick_active = false;
  const auto& stick = ui_.layout.geom[int(Control::Stick)];
  ui_.stick_base_x = stick.cx;
  ui_.stick_base_y = stick.cy;
  ui_.stick_knob_dx = 0;
  ui_.stick_knob_dy = 0;

  for (const auto& t : touches_) {
    if (!t.active) continue;
    if (t.stick) {
      ui_.stick_active = true;
      ui_.stick_base_x = t.stick_origin_x;
      ui_.stick_base_y = t.stick_origin_y;
      const float dx = t.x - t.stick_origin_x, dy = t.y - t.stick_origin_y;
      const float dist = std::hypot(dx, dy);
      const float travel = ui_.layout.stick_travel;
      if (dist > 0.0001f) {
        const float k = std::min(dist, travel) / dist;
        ui_.stick_knob_dx = dx * k;
        ui_.stick_knob_dy = dy * k;
      }
      continue;
    }
    if (t.control == 0 || t.field) continue;
    auto& c = ui_.controls[t.control];
    c.pressed = true;
    if (t.swipe_dir) c.lit_dir = t.swipe_dir;
    if (t.faceoff_dir) c.lit_dir = t.faceoff_dir;
    if (Control(t.control) == Control::Shoot && ui_.side == Side::Offense && !t.locked &&
        !t.hold_fired && t.max_dist < kHoldDrift) {
      c.progress = Clampf(float(now_ms - t.start_ms) / float(kHoldTimeShootMs), 0.0f, 1.0f);
    }
  }
  if (vision_latched_ && ui_.side == Side::Defense) {
    ui_.controls[int(Control::Pass)].pressed = true;
  }
  // Left-stick override (one-touch deke): the knob snaps to the deke direction.
  for (const auto& p : pulses_) {
    if (!p.active || now_ms >= p.start_ms + p.duration_ms) continue;
    if (p.has_left) {
      const float dist = std::hypot(float(p.left_x), float(p.left_y));
      if (dist > 0.001f) {
        ui_.stick_knob_dx = float(p.left_x) / dist * ui_.layout.stick_travel;
        ui_.stick_knob_dy = float(p.left_y) / dist * ui_.layout.stick_travel;
      }
    }
  }
}

int Recognizer::TakeSideRequest() {
  const int r = side_request_;
  side_request_ = 0;
  return r;
}

bool Recognizer::TakePanelTap() {
  const bool r = panel_tap_;
  panel_tap_ = false;
  return r;
}

bool Recognizer::TakePlaysTap() {
  const bool r = plays_tap_;
  plays_tap_ = false;
  return r;
}

bool Recognizer::TakePlaysClosed() {
  const bool r = plays_closed_;
  plays_closed_ = false;
  return r;
}

uint32_t Recognizer::TakePlaysChoice() {
  const uint32_t r = plays_choice_;
  plays_choice_ = 0;
  return r;
}

}  // namespace nhl::touch
