// Host tests for the portable iOS touch gesture recogniser
// (shared/input/touch_controls.h, specs/ios-touch-controls.md §5-§6,
// specs/ios-menu-nav.md §1-§6). Build and run: tools/tests/test_touch_controls.ps1.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "shared/input/touch_controls.h"

namespace {

using namespace nhl::touch;

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const char* what, int line) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("FAIL line %d: %s\n", line, what);
  }
}
#define CHECK(cond) Check((cond), #cond, __LINE__)

bool Has(const PadOutput& o, uint32_t bits) { return (o.buttons & bits) == bits; }
bool Any(const PadOutput& o, uint32_t bits) { return (o.buttons & bits) != 0; }

struct Rig {
  Recognizer r;
  int64_t now = 1000;

  Rig() {
    r.SetViewport(852, 393, 0, 0, 0, 0);
    r.SetMode(Mode::Gameplay);
    r.SetScheme(Scheme::SkillStick);
    r.SetSide(Side::Offense);
    r.Tick(now);
  }
  void At(int64_t t) {
    now = t;
    r.Tick(now);
  }
  void Down(int64_t id, float x, float y) { r.TouchDown(id, x, y, now); }
  void Move(int64_t id, float x, float y) { r.TouchMove(id, x, y, now); }
  void Up(int64_t id, float x, float y) { r.TouchUp(id, x, y, now); }
  void Cancel(int64_t id) { r.TouchCancel(id, now); }
  PadOutput Out() const { return r.Output(now); }
  // Advance time in small steps (the game loop ticks every frame).
  void Run(int64_t ms) {
    const int64_t end = now + ms;
    while (now < end) {
      now = std::min(end, now + 16);
      r.Tick(now);
    }
  }
};

// ---- layout ----
void TestLayout() {
  Settings s;
  Layout phone = ComputeLayout(852, 393, 0, 0, 0, 0, Mode::Gameplay, Scheme::SkillStick,
                               Side::Offense, s);
  CHECK(std::fabs(phone.scale - 1.0f) < 0.001f);
  CHECK(std::fabs(phone.geom[int(Control::Stick)].cx - 112) < 0.01f);
  CHECK(std::fabs(phone.geom[int(Control::Stick)].cy - 290) < 0.01f);
  CHECK(std::fabs(phone.geom[int(Control::Shoot)].cx - 786) < 0.01f);
  CHECK(std::fabs(phone.geom[int(Control::Shoot)].cy - 216) < 0.01f);
  CHECK(std::fabs(phone.geom[int(Control::SkillPad)].cx - 782) < 0.01f);
  CHECK(std::fabs(phone.geom[int(Control::SkillPad)].cy - 320) < 0.01f);
  CHECK(std::fabs(phone.geom[int(Control::Spin)].cx - 700) < 0.01f);
  CHECK(std::fabs(phone.geom[int(Control::Spin)].cy - 262) < 0.01f);
  CHECK(std::fabs(phone.geom[int(Control::Pass)].cx - 690) < 0.01f);
  CHECK(std::fabs(phone.geom[int(Control::Pass)].cy - 344) < 0.01f);

  Layout se = ComputeLayout(667, 375, 0, 0, 0, 0, Mode::Gameplay, Scheme::SkillStick,
                            Side::Offense, s);
  CHECK(std::fabs(se.scale - 375.0f / 393.0f) < 0.001f);

  Layout ipad = ComputeLayout(1024, 768, 0, 0, 0, 0, Mode::Gameplay, Scheme::SkillStick,
                              Side::Offense, s);
  CHECK(std::fabs(ipad.scale - 1.16f) < 0.001f);

  // Safe-area insets move the controls inward.
  Layout safe = ComputeLayout(852, 393, 59, 12, 0, 21, Mode::Gameplay, Scheme::SkillStick,
                              Side::Offense, s);
  CHECK(std::fabs(safe.geom[int(Control::Stick)].cx - (59 + 112)) < 0.01f);
  CHECK(std::fabs(safe.geom[int(Control::Stick)].cy - (393 - 21 - 103)) < 0.01f);
  CHECK(std::fabs(safe.geom[int(Control::Shoot)].cx - (852 - 12 - 66)) < 0.01f);

  // Left-handed mirrors the stick to the right and the buttons to the left.
  Settings left;
  left.left_handed = true;
  Layout mirror = ComputeLayout(852, 393, 0, 0, 0, 0, Mode::Gameplay, Scheme::SkillStick,
                                Side::Offense, left);
  CHECK(std::fabs(mirror.geom[int(Control::Stick)].cx - (852 - 112)) < 0.01f);
  CHECK(std::fabs(mirror.geom[int(Control::Shoot)].cx - (852 - 786)) < 0.01f);

  // NHL 94 hides SPIN on defense; Skill Stick keeps all four buttons.
  Layout n94def = ComputeLayout(852, 393, 0, 0, 0, 0, Mode::Gameplay, Scheme::Nhl94,
                                Side::Defense, s);
  CHECK(!n94def.geom[int(Control::Spin)].present);
  Layout ssdef = ComputeLayout(852, 393, 0, 0, 0, 0, Mode::Gameplay, Scheme::SkillStick,
                               Side::Defense, s);
  CHECK(ssdef.geom[int(Control::Spin)].present);

  // Menu pad geometry.
  Layout menu = ComputeLayout(852, 393, 0, 0, 0, 0, Mode::Menu, Scheme::SkillStick,
                              Side::Offense, s);
  CHECK(std::fabs(menu.geom[int(Control::DpadUp)].cx - 112) < 0.01f);
  CHECK(std::fabs(menu.geom[int(Control::DpadUp)].cy - 260) < 0.01f);
  CHECK(std::fabs(menu.geom[int(Control::MenuA)].cx - 790) < 0.01f);
  CHECK(std::fabs(menu.geom[int(Control::MenuA)].cy - 300) < 0.01f);
  CHECK(std::fabs(menu.geom[int(Control::MenuB)].cx - 700) < 0.01f);
  CHECK(std::fabs(menu.geom[int(Control::MenuB)].cy - 340) < 0.01f);
  CHECK(std::fabs(menu.geom[int(Control::MenuX)].cx - 700) < 0.01f);
  CHECK(std::fabs(menu.geom[int(Control::MenuX)].cy - 262) < 0.01f);
  CHECK(std::fabs(menu.geom[int(Control::MenuY)].cx - 760) < 0.01f);
  CHECK(std::fabs(menu.geom[int(Control::MenuY)].cy - 222) < 0.01f);
}

// ---- hit slop, touch identity, slide ----
void TestHitAndIdentity() {
  Rig g;
  // 8 pt slop: SHOOT centre (786, 216), r 40 -> 48 pt still hits.
  g.Down(1, 786 + 47, 216);
  g.Run(60);
  g.Up(1, 786 + 47, 216);
  g.Run(100);
  CHECK(!Any(g.Out(), kRT | kLT));  // SHOOT tap = fake, not pass/spin
  // 50 pt outside misses SHOOT.
  Rig h;
  h.Down(1, 786 + 50, 216);
  h.Run(60);
  h.Up(1, 786 + 50, 216);
  h.Run(100);
  CHECK(h.Out() == PadOutput{});

  // A second finger on the same control is ignored until the first lifts.
  Rig d;
  d.Down(1, 786, 216);
  d.Down(2, 786, 216);
  d.Run(300);  // finger 1 holds -> wind-up
  CHECK(Has(d.Out(), 0) && d.Out().right_y > 30000);
  d.Up(2, 786, 216);  // ignored finger lifts: wind-up continues
  d.Run(16);
  CHECK(d.Out().right_y > 30000);
  d.Up(1, 786, 216);
  d.Run(16);
  CHECK(d.Out().right_y < -30000);  // release = shoot

  // A touch that slides from one button onto another stays on its own button:
  // SPIN has no swipes, so sliding onto PASS fires nothing on PASS.
  Rig s;
  s.Down(1, 700, 262);  // SPIN
  s.Move(1, 690, 344);  // slide onto PASS
  s.Run(60);
  CHECK(!Any(s.Out(), kLT | kRT | kA));  // no spin, no pass
  s.Up(1, 690, 344);
  s.Run(16);
  CHECK(s.Out() == PadOutput{});
  // A slide from PASS onto SPIN is a swipe on PASS (up = saucer), never a spin.
  Rig s2;
  s2.Down(1, 690, 344);  // PASS
  s2.Move(1, 700, 262);  // slide onto SPIN
  s2.Run(60);
  CHECK(Has(s2.Out(), kRB));
  CHECK(!Any(s2.Out(), kLT));
  s2.Up(1, 700, 262);
  s2.Run(90);
  CHECK(s2.Out() == PadOutput{});
}

// ---- Skill Stick offense: SHOOT ----
void TestShootOffense() {
  // Tap = fake shot (right stick ▼ pulse ~60 ms).
  {
    Rig g;
    g.Down(1, 786, 216);
    g.Run(80);
    g.Up(1, 786, 216);
    CHECK(g.Out().right_y > 30000);  // ▼ pulse
    g.Run(70);
    CHECK(g.Out() == PadOutput{});
  }
  // Double tap = fake -> shoot (right stick ▲ pulse ~80 ms).
  {
    Rig g;
    g.Down(1, 786, 216);
    g.Run(80);
    g.Up(1, 786, 216);
    CHECK(g.Out().right_y > 30000);  // fake
    g.Run(100);                      // 100 ms after lift, inside 250 ms
    g.Down(2, 790, 220);             // within 20 pt
    g.Run(60);
    g.Up(2, 790, 220);
    CHECK(g.Out().right_y < -30000);  // shoot
    g.Run(90);
    CHECK(g.Out() == PadOutput{});
    // A third tap starts a new sequence: fake again.
    g.Down(3, 786, 216);
    g.Run(60);
    g.Up(3, 786, 216);
    CHECK(g.Out().right_y > 30000);
  }
  // A second touch outside the window is a fresh tap (fake), not a shoot.
  {
    Rig g;
    g.Down(1, 786, 216);
    g.Run(60);
    g.Up(1, 786, 216);
    g.Run(300);  // past DOUBLE_TAP_TIME
    g.Down(2, 786, 216);
    g.Run(60);
    g.Up(2, 786, 216);
    CHECK(g.Out().right_y > 30000);
  }
  // Hold 250 ms = wind up (▼ held); drift while winding up does NOT deke;
  // release = shoot (▲ pulse).
  {
    Rig g;
    g.Down(1, 786, 216);
    g.Run(260);
    CHECK(g.Out().right_y > 30000);  // ▼ held
    CHECK(g.Out().right_x == 0);
    g.Move(1, 786 + 40, 216);  // drift 40 pt right after the hold locked
    g.Run(16);
    CHECK(g.Out().right_x == 0);     // no deke
    CHECK(g.Out().right_y > 30000);  // still winding up
    g.Up(1, 786 + 40, 216);
    CHECK(g.Out().right_y < -30000);  // shoot
    CHECK(g.Out().right_x == 0);
    g.Run(90);
    CHECK(g.Out() == PadOutput{});
  }
  // Swipe ▲ = shoot (slap shot); swipe ◀ / ▶ = deke.
  {
    Rig g;
    g.Down(1, 786, 216);
    g.Run(40);
    g.Move(1, 786, 216 - 26);
    CHECK(g.Out().right_y < -30000);
    g.Up(1, 786, 190);
    g.Run(90);
    CHECK(g.Out() == PadOutput{});
  }
  {
    Rig g;
    g.Down(1, 786, 216);
    g.Run(40);
    g.Move(1, 786 + 26, 216);
    CHECK(g.Out().right_x > 30000);
    CHECK(g.Out().right_y == 0);
    g.Up(1, 812, 216);
    g.Run(90);
    CHECK(g.Out() == PadOutput{});
  }
  {
    Rig g;
    g.Down(1, 786, 216);
    g.Run(40);
    g.Move(1, 786 - 26, 216);
    CHECK(g.Out().right_x < -30000);
    g.Up(1, 760, 216);
    g.Run(90);
    CHECK(g.Out() == PadOutput{});
  }
  // Swipe ▼ on SHOOT does nothing (no chevron).
  {
    Rig g;
    g.Down(1, 786, 216);
    g.Run(40);
    g.Move(1, 786, 216 + 26);
    CHECK(g.Out() == PadOutput{});
    g.Up(1, 786, 242);
    g.Run(90);
    CHECK(g.Out() == PadOutput{});
  }
  // A diagonal in the 35-55 degree gap waits; lifted in the gap = fake.
  {
    Rig g;
    g.Down(1, 786, 216);
    g.Run(40);
    g.Move(1, 786 + 20, 216 - 20);  // 45 degrees, 28 pt: unresolved
    CHECK(g.Out() == PadOutput{});
    g.Up(1, 806, 196);
    CHECK(g.Out().right_y > 30000);  // fake
  }
  // A diagonal that resolves within 300 ms fires the resolved swipe.
  {
    Rig g;
    g.Down(1, 786, 216);
    g.Run(40);
    g.Move(1, 786 + 20, 216 - 20);  // gap: waits
    CHECK(g.Out() == PadOutput{});
    g.Run(40);
    g.Move(1, 786, 216 - 30);  // now straight up
    CHECK(g.Out().right_y < -30000);  // shoot
  }
  // A slow drag along an axis (past 300 ms) is neither swipe nor hold nor tap.
  {
    Rig g;
    g.Down(1, 786, 216);
    g.Run(100);
    g.Move(1, 786 + 12, 216);
    g.Run(100);
    g.Move(1, 786 + 26, 216);  // 26 pt at 200 ms -> actually within 300 ms
    CHECK(g.Out().right_x > 30000);
  }
  {
    Rig g;
    g.Down(1, 786, 216);
    g.Run(100);
    g.Move(1, 786 + 8, 216);
    g.Run(250);  // 350 ms: past SWIPE_TIME, drift 8 < 15 -> hold fired at 250 ms
    CHECK(g.Out().right_y > 30000);
  }
}

// ---- Skill Stick offense: SKILL pad ----
void TestSkillPadOffense() {
  // Hold 400 ms = hustle (L3 held); release = L3 up.
  {
    Rig g;
    g.Down(1, 782, 320);
    g.Run(380);
    CHECK(!Any(g.Out(), kLS));
    g.Run(40);
    CHECK(Has(g.Out(), kLS));
    g.Up(1, 782, 320);
    CHECK(!Any(g.Out(), kLS));
  }
  // A slow drag on the pad is a hustle (drift < 15 pt at 400 ms).
  {
    Rig g;
    g.Down(1, 782, 320);
    g.Run(100);
    g.Move(1, 787, 320);  // 5 pt
    g.Run(100);
    g.Move(1, 790, 321);  // ~8 pt
    g.Run(100);
    g.Move(1, 792, 322);  // ~10 pt
    g.Run(120);           // 420 ms total
    CHECK(Has(g.Out(), kLS));
    CHECK(g.Out().right_x == 0);
    g.Up(1, 792, 322);
    CHECK(!Any(g.Out(), kLS));
  }
  // Swipe ▲ = chip deke (RB + right stick ▲) ~100 ms.
  {
    Rig g;
    g.Down(1, 782, 320);
    g.Run(40);
    g.Move(1, 782, 320 - 26);
    CHECK(Has(g.Out(), kRB));
    CHECK(g.Out().right_y < -30000);
    g.Up(1, 782, 294);
    g.Run(110);
    CHECK(g.Out() == PadOutput{});
  }
  // Swipe ▼ = kick to skate (LB + right stick ▼).
  {
    Rig g;
    g.Down(1, 782, 320);
    g.Run(40);
    g.Move(1, 782, 320 + 26);
    CHECK(Has(g.Out(), kLB));
    CHECK(g.Out().right_y > 30000);
    g.Up(1, 782, 346);
    g.Run(110);
    CHECK(g.Out() == PadOutput{});
  }
  // Swipe ▶ = loose puck deke (LB + right stick ▶).
  {
    Rig g;
    g.Down(1, 782, 320);
    g.Run(40);
    g.Move(1, 782 + 26, 320);
    CHECK(Has(g.Out(), kLB));
    CHECK(g.Out().right_x > 30000);
    g.Up(1, 808, 320);
    g.Run(110);
    CHECK(g.Out() == PadOutput{});
  }
  // Swipe ◀ = one-touch deke (LB + left stick ◀), overrides the skate stick
  // for ~100 ms, then the joystick value is restored.
  {
    Rig g;
    g.Down(1, 112, 290);  // stick held up-right
    g.Move(1, 112 + 40, 290 - 40);
    g.Run(16);
    CHECK(g.Out().left_x > 20000 && g.Out().left_y < -20000);
    g.Down(2, 782, 320);
    g.Run(40);
    g.Move(2, 782 - 26, 320);
    CHECK(Has(g.Out(), kLB));
    CHECK(g.Out().left_x < -30000);
    CHECK(g.Out().left_y == 0);
    g.Up(2, 756, 320);
    g.Run(110);
    CHECK(!Any(g.Out(), kLB));
    CHECK(g.Out().left_x > 20000 && g.Out().left_y < -20000);  // restored
    g.Up(1, 152, 250);
  }
  // Tap on the pad does nothing.
  {
    Rig g;
    g.Down(1, 782, 320);
    g.Run(80);
    g.Up(1, 782, 320);
    g.Run(16);
    CHECK(g.Out() == PadOutput{});
  }
}

// ---- Skill Stick offense: SPIN and PASS ----
void TestSpinPassOffense() {
  // SPIN tap on lift = LT pulse ~70 ms; hold 400 ms = A held, tap cancelled.
  {
    Rig g;
    g.Down(1, 700, 262);
    g.Run(100);
    CHECK(g.Out() == PadOutput{});  // nothing on touch-down
    g.Up(1, 700, 262);
    CHECK(Has(g.Out(), kLT));
    CHECK(!Any(g.Out(), kA));
    g.Run(80);
    CHECK(g.Out() == PadOutput{});
  }
  {
    Rig g;
    g.Down(1, 700, 262);
    g.Run(420);
    CHECK(Has(g.Out(), kA));
    CHECK(!Any(g.Out(), kLT));  // the tap was cancelled
    g.Up(1, 700, 262);
    CHECK(g.Out() == PadOutput{});
  }
  // PASS tap = RT pulse; hold 400 ms = RT held; swipe ↑ = RB pulse (saucer).
  {
    Rig g;
    g.Down(1, 690, 344);
    g.Run(80);
    g.Up(1, 690, 344);
    CHECK(Has(g.Out(), kRT));
    g.Run(80);
    CHECK(g.Out() == PadOutput{});
  }
  {
    Rig g;
    g.Down(1, 690, 344);
    g.Run(420);
    CHECK(Has(g.Out(), kRT));
    g.Up(1, 690, 344);
    CHECK(g.Out() == PadOutput{});
  }
  {
    Rig g;
    g.Down(1, 690, 344);
    g.Run(40);
    g.Move(1, 690, 344 - 26);
    CHECK(Has(g.Out(), kRB));
    CHECK(!Any(g.Out(), kRT));
    g.Up(1, 690, 318);
    g.Run(80);
    CHECK(g.Out() == PadOutput{});
  }
}

// ---- Skill Stick defense ----
void TestDefense() {
  Rig g;
  g.r.SetSide(Side::Defense);
  g.At(g.now);

  // POKE tap = RB pulse (on lift).
  {
    Rig d = g;
    d.Down(1, 786, 216);
    d.Run(100);
    CHECK(d.Out() == PadOutput{});  // touch-down sends nothing
    d.Up(1, 786, 216);
    CHECK(Has(d.Out(), kRB));
    CHECK(!Any(d.Out(), kA));
    d.Run(80);
    CHECK(d.Out() == PadOutput{});
  }
  // Clash: swipe ▲ on POKE = stick lift (A), never a poke (RB).
  {
    Rig d = g;
    d.Down(1, 786, 216);
    d.Run(40);
    d.Move(1, 786, 216 - 26);
    CHECK(Has(d.Out(), kA));
    CHECK(!Any(d.Out(), kRB));
    d.Up(1, 786, 190);
    d.Run(80);
    CHECK(d.Out() == PadOutput{});
  }
  // POKE hold 400 ms = RB held; drag >= 24 pt = right stick in the drag
  // direction; release = both up.
  {
    Rig d = g;
    d.Down(1, 786, 216);
    d.Run(420);
    CHECK(Has(d.Out(), kRB));
    CHECK(d.Out().right_x == 0 && d.Out().right_y == 0);
    d.Move(1, 786 + 30, 216 + 10);
    CHECK(d.Out().right_x > 20000);
    CHECK(d.Out().right_y > 5000);
    d.Up(1, 816, 226);
    CHECK(d.Out() == PadOutput{});
  }
  // BLOCK: touch-down holds LB; swipe ▼ adds RB (dive); lift releases both.
  {
    Rig d = g;
    d.Down(1, 700, 262);
    CHECK(Has(d.Out(), kLB));
    CHECK(!Any(d.Out(), kRB));
    d.Run(40);
    d.Move(1, 700, 262 + 26);
    CHECK(Has(d.Out(), kLB | kRB));
    d.Up(1, 700, 288);
    CHECK(d.Out() == PadOutput{});
  }
  // BLOCK tap: LB held from touch-down, released on lift, no other pulse.
  {
    Rig d = g;
    d.Down(1, 700, 262);
    CHECK(Has(d.Out(), kLB));
    d.Run(80);
    d.Up(1, 700, 262);
    d.Run(16);
    CHECK(d.Out() == PadOutput{});
  }
  // SWITCH tap = RT pulse (switch player).
  {
    Rig d = g;
    d.Down(1, 690, 344);
    d.Run(80);
    CHECK(d.Out() == PadOutput{});
    d.Up(1, 690, 344);
    CHECK(Has(d.Out(), kRT));
    d.Run(80);
    CHECK(d.Out() == PadOutput{});
  }
  // Clash: swipe ▲ on SWITCH = vision control ON (LT latched), never RT.
  {
    Rig d = g;
    d.Down(1, 690, 344);
    d.Run(40);
    d.Move(1, 690, 344 - 26);
    CHECK(Has(d.Out(), kLT));
    CHECK(!Any(d.Out(), kRT));
    d.Up(1, 690, 318);
    d.Run(200);
    CHECK(Has(d.Out(), kLT));  // latched
    CHECK(!Any(d.Out(), kRT));
    // Tap again = vision OFF, no player switch (no RT).
    d.Down(2, 690, 344);
    d.Run(60);
    d.Up(2, 690, 344);
    CHECK(d.Out() == PadOutput{});
    d.Run(100);
    CHECK(d.Out() == PadOutput{});
  }
  // SWITCH hold 400 ms = RT held (last man back); release = RT up.
  {
    Rig d = g;
    d.Down(1, 690, 344);
    d.Run(420);
    CHECK(Has(d.Out(), kRT));
    CHECK(!Any(d.Out(), kLT));
    d.Up(1, 690, 344);
    CHECK(d.Out() == PadOutput{});
  }
  // CHECK pad: swipe any direction = body check (right stick); hold = L3.
  {
    Rig d = g;
    d.Down(1, 782, 320);
    d.Run(40);
    d.Move(1, 782, 320 - 26);
    CHECK(d.Out().right_y < -30000);
    d.Up(1, 782, 294);
    d.Run(100);
    CHECK(d.Out() == PadOutput{});
  }
  {
    Rig d = g;
    d.Down(1, 782, 320);
    d.Run(420);
    CHECK(Has(d.Out(), kLS));
    d.Up(1, 782, 320);
    CHECK(d.Out() == PadOutput{});
  }
}

// ---- vision latch release-all on side change / pause / menu / controller ----
void TestVisionLatchRelease() {
  auto latch = [](Rig& d) {
    d.Down(1, 690, 344);
    d.Run(40);
    d.Move(1, 690, 344 - 26);
    d.Up(1, 690, 318);
    d.Run(16);
    return Has(d.Out(), kLT);
  };
  {
    Rig d;
    d.r.SetSide(Side::Defense);
    d.At(d.now);
    CHECK(latch(d));
    d.r.SetSide(Side::Offense);  // side change
    d.At(d.now);
    CHECK(!Any(d.Out(), kLT));
    CHECK(!d.r.ui().vision_latched);
  }
  {
    Rig d;
    d.r.SetSide(Side::Defense);
    d.At(d.now);
    CHECK(latch(d));
    d.r.ReleaseAll(d.now);  // pause / controller connect / background
    d.At(d.now);
    CHECK(!Any(d.Out(), kLT));
    CHECK(!d.r.ui().vision_latched);
  }
  {
    Rig d;
    d.r.SetSide(Side::Defense);
    d.At(d.now);
    CHECK(latch(d));
    d.r.SetMode(Mode::Menu);  // menu opens
    d.At(d.now);
    CHECK(!Any(d.Out(), kLT));
    CHECK(!d.r.ui().vision_latched);
    d.r.SetMode(Mode::Gameplay);
    d.At(d.now);
    CHECK(!Any(d.Out(), kLT));
  }
  {
    Rig d;
    d.r.SetSide(Side::Defense);
    d.At(d.now);
    CHECK(latch(d));
    d.r.SetMode(Mode::Hidden);  // controller connected / panel / background
    d.At(d.now);
    CHECK(!Any(d.Out(), kLT));
    CHECK(!d.r.ui().vision_latched);
  }
}

// ---- release-all clears holds without firing the wind-up shot ----
void TestReleaseAll() {
  // Wind-up held, then release-all: no shoot pulse.
  {
    Rig g;
    g.Down(1, 786, 216);
    g.Run(300);
    CHECK(g.Out().right_y > 30000);
    g.r.ReleaseAll(g.now);
    g.At(g.now);
    CHECK(g.Out() == PadOutput{});
    g.Run(120);
    CHECK(g.Out() == PadOutput{});
  }
  // Hustle held, then release-all: L3 up.
  {
    Rig g;
    g.Down(1, 782, 320);
    g.Run(420);
    CHECK(Has(g.Out(), kLS));
    g.r.ReleaseAll(g.now);
    g.At(g.now);
    CHECK(!Any(g.Out(), kLS));
  }
  // Sweep held, then release-all: RB and right stick up.
  {
    Rig g;
    g.r.SetSide(Side::Defense);
    g.At(g.now);
    g.Down(1, 786, 216);
    g.Run(420);
    g.Move(1, 786 + 30, 216);
    CHECK(Has(g.Out(), kRB));
    CHECK(g.Out().right_x > 30000);
    g.r.ReleaseAll(g.now);
    g.At(g.now);
    CHECK(g.Out() == PadOutput{});
  }
  // In-flight pulse cleared.
  {
    Rig g;
    g.Down(1, 690, 344);
    g.Run(80);
    g.Up(1, 690, 344);
    CHECK(Has(g.Out(), kRT));
    g.r.ReleaseAll(g.now);
    g.At(g.now);
    CHECK(g.Out() == PadOutput{});
  }
  // Cancelled touch does not fire a tap or a wind-up shot.
  {
    Rig g;
    g.Down(1, 786, 216);
    g.Run(300);
    g.Cancel(1);
    g.At(g.now);
    CHECK(g.Out() == PadOutput{});
    g.Run(120);
    CHECK(g.Out() == PadOutput{});
  }
}

// ---- stick ----
void TestStick() {
  Rig g;
  // Inside the 12 % deadzone: neutral.
  g.Down(1, 112, 290);
  g.Move(1, 112 + 5, 290);  // 5 pt < 6.24 pt
  g.Run(16);
  CHECK(g.Out().left_x == 0 && g.Out().left_y == 0);
  // Full at the ring: 52 pt right -> +32767.
  g.Move(1, 112 + 52, 290);
  g.Run(16);
  CHECK(g.Out().left_x > 32000);
  CHECK(g.Out().left_y == 0);
  // Up is negative Y (SDL Y is down-positive).
  g.Move(1, 112, 290 - 52);
  g.Run(16);
  CHECK(g.Out().left_y < -32000);
  // Release recenters.
  g.Up(1, 112, 238);
  g.Run(16);
  CHECK(g.Out().left_x == 0 && g.Out().left_y == 0);
  // Simultaneous stick + SKILL hold + SHOOT tap (three touches).
  g.Down(1, 112, 290);
  g.Move(1, 112 + 40, 290 - 40);
  g.Down(2, 782, 320);
  g.Run(420);
  g.Down(3, 786, 216);
  g.Run(60);
  g.Up(3, 786, 216);
  PadOutput o = g.Out();
  CHECK(o.left_x > 20000 && o.left_y < -20000);
  CHECK(Has(o, kLS));
  CHECK(o.right_y > 30000);  // fake shot pulse
  g.Up(2, 782, 320);
  g.Up(1, 152, 250);
}

// ---- NHL 94 fallback skin ----
void TestNhl94() {
  Rig g;
  g.r.SetScheme(Scheme::Nhl94);
  g.At(g.now);
  // Offense SHOOT tap = B pulse.
  {
    Rig d = g;
    d.Down(1, 786, 230);
    d.Run(80);
    d.Up(1, 786, 230);
    CHECK(Has(d.Out(), kB));
    d.Run(90);
    CHECK(d.Out() == PadOutput{});
  }
  // Offense SHOOT hold = wind up (right stick ▼ held), release = ▲ pulse.
  {
    Rig d = g;
    d.Down(1, 786, 230);
    d.Run(300);
    CHECK(d.Out().right_y > 30000);
    d.Up(1, 786, 230);
    CHECK(d.Out().right_y < -30000);
    d.Run(90);
    CHECK(d.Out() == PadOutput{});
  }
  // SPIN tap = LT pulse; hold = A held.
  {
    Rig d = g;
    d.Down(1, 700, 262);
    d.Run(80);
    d.Up(1, 700, 262);
    CHECK(Has(d.Out(), kLT));
    d.Run(80);
    CHECK(d.Out() == PadOutput{});
  }
  // SPRINT hold = L3; swipe ◀ ▶ = right stick ◀ ▶.
  {
    Rig d = g;
    d.Down(1, 782, 330);
    d.Run(420);
    CHECK(Has(d.Out(), kLS));
    d.Up(1, 782, 330);
    CHECK(d.Out() == PadOutput{});
  }
  {
    Rig d = g;
    d.Down(1, 782, 330);
    d.Run(40);
    d.Move(1, 782 + 26, 330);
    CHECK(d.Out().right_x > 30000);
    d.Up(1, 808, 330);
    d.Run(90);
    CHECK(d.Out() == PadOutput{});
  }
  // PASS tap = A pulse; hold = RT held; swipe ↑ = RB pulse.
  {
    Rig d = g;
    d.Down(1, 700, 340);
    d.Run(80);
    d.Up(1, 700, 340);
    CHECK(Has(d.Out(), kA));
    d.Run(80);
    CHECK(d.Out() == PadOutput{});
  }
  {
    Rig d = g;
    d.Down(1, 700, 340);
    d.Run(420);
    CHECK(Has(d.Out(), kRT));
    d.Up(1, 700, 340);
    CHECK(d.Out() == PadOutput{});
  }
  {
    Rig d = g;
    d.Down(1, 700, 340);
    d.Run(40);
    d.Move(1, 700, 340 - 26);
    CHECK(Has(d.Out(), kRB));
    d.Up(1, 700, 314);
    d.Run(80);
    CHECK(d.Out() == PadOutput{});
  }
  // Defense: CHECK tap = B; swipe ↑ = poke (RB); SWITCH tap = A; SPRINT swipe = right stick.
  {
    Rig d = g;
    d.r.SetSide(Side::Defense);
    d.At(d.now);
    d.Down(1, 786, 230);
    d.Run(80);
    d.Up(1, 786, 230);
    CHECK(Has(d.Out(), kB));
    d.Run(90);
    d.Down(2, 786, 230);
    d.Run(40);
    d.Move(2, 786, 230 - 26);
    CHECK(Has(d.Out(), kRB));
    d.Up(2, 786, 204);
    d.Run(80);
    d.Down(3, 700, 340);
    d.Run(80);
    d.Up(3, 700, 340);
    CHECK(Has(d.Out(), kA));
    d.Run(80);
    d.Down(4, 782, 330);
    d.Run(40);
    d.Move(4, 782 - 26, 330);
    CHECK(d.Out().right_x < -30000);
    d.Up(4, 756, 330);
    d.Run(90);
    CHECK(d.Out() == PadOutput{});
  }
}

// ---- menu pad and direct touch ----
void TestMenu() {
  Rig g;
  g.r.SetMode(Mode::Menu);
  g.At(g.now);
  // D-pad held -> DPAD bit while held.
  g.Down(1, 112, 260);
  CHECK(Has(g.Out(), kDpadUp));
  g.Run(100);
  CHECK(Has(g.Out(), kDpadUp));
  g.Up(1, 112, 260);
  CHECK(g.Out() == PadOutput{});
  // A / B / X / Y held.
  g.Down(1, 790, 300);
  CHECK(Has(g.Out(), kA));
  g.Up(1, 790, 300);
  g.Down(1, 700, 340);
  CHECK(Has(g.Out(), kB));
  g.Up(1, 700, 340);
  g.Down(1, 700, 262);
  CHECK(Has(g.Out(), kX));
  g.Up(1, 700, 262);
  g.Down(1, 760, 222);
  CHECK(Has(g.Out(), kY));
  g.Up(1, 760, 222);
  // START chip = START pulse.
  g.Down(1, 816, 30);
  CHECK(Has(g.Out(), kStart));
  g.Up(1, 816, 30);
  g.Run(90);
  CHECK(g.Out() == PadOutput{});

  // Direct touch: help-strip field targets.
  MenuTarget targets[4];
  targets[0] = {300, 330, 80, 30, MenuAction::Advance};
  targets[1] = {400, 330, 80, 30, MenuAction::RandomTeam};
  targets[2] = {500, 330, 80, 30, MenuAction::RandomLeague};
  targets[3] = {600, 330, 80, 30, MenuAction::CustomAI};
  g.r.SetMenuTargets(targets, 4);
  g.Down(1, 320, 340);
  CHECK(Has(g.Out(), kA));
  g.Up(1, 320, 340);
  g.Run(90);
  g.Down(2, 420, 340);
  CHECK(Has(g.Out(), kX));
  g.Up(2, 420, 340);
  g.Run(90);
  g.Down(3, 520, 340);
  CHECK(Has(g.Out(), kY));
  g.Up(3, 520, 340);
  g.Run(90);
  g.Down(4, 620, 340);
  CHECK(Has(g.Out(), kRB));
  g.Up(4, 620, 340);
  g.Run(90);
  CHECK(g.Out() == PadOutput{});

  // Side panel tap -> side request (away = 1, home = 2).
  MenuTarget side[2];
  side[0] = {0, 0, 300, 300, MenuAction::SideAway};
  side[1] = {500, 0, 300, 300, MenuAction::SideHome};
  g.r.SetMenuTargets(side, 2);
  g.Down(1, 100, 100);
  CHECK(g.r.TakeSideRequest() == 1);
  g.Up(1, 100, 100);
  g.Down(2, 600, 100);
  CHECK(g.r.TakeSideRequest() == 2);
  g.Up(2, 600, 100);

  // Mode change releases everything.
  g.Down(1, 112, 260);
  CHECK(Has(g.Out(), kDpadUp));
  g.r.SetMode(Mode::Gameplay);
  g.At(g.now);
  CHECK(g.Out() == PadOutput{});
}

// ---- PLAYS popover ----
void TestPlays() {
  Rig g;
  g.Down(1, 816, 114);  // PLAYS chip
  CHECK(g.r.TakePlaysTap());
  g.Up(1, 816, 114);
  g.r.SetMode(Mode::Plays);
  g.At(g.now);
  // Popover up = DPAD_UP choice and closes; the pulse goes in after the mode
  // change back to gameplay (a mode change releases everything first).
  g.Down(1, 740, 74);
  CHECK(g.r.TakePlaysClosed());
  CHECK(g.r.TakePlaysChoice() == kDpadUp);
  g.Up(1, 740, 74);
  g.r.SetMode(Mode::Gameplay);
  g.At(g.now);
  CHECK(g.Out() == PadOutput{});
  g.r.PulseButtons(kDpadUp, g.now);
  CHECK(Has(g.Out(), kDpadUp));
  g.Run(90);
  CHECK(g.Out() == PadOutput{});
  // Close button closes without a choice.
  g.r.SetMode(Mode::Plays);
  g.At(g.now);
  g.Down(1, 816, 114);
  CHECK(g.r.TakePlaysClosed());
  CHECK(g.r.TakePlaysChoice() == 0);
  CHECK(g.Out() == PadOutput{});
  g.Up(1, 816, 114);
}

// ---- panel chip ----
void TestPanelChip() {
  Rig g;
  g.Down(1, 816, 72);
  CHECK(g.r.TakePanelTap());
  CHECK(g.Out() == PadOutput{});
  g.Up(1, 816, 72);
}

// ---- faceoff pad ----
void TestFaceoff() {
  Settings s;
  Layout fo = ComputeLayout(852, 393, 0, 0, 0, 0, Mode::Faceoff, Scheme::SkillStick,
                            Side::Offense, s);
  CHECK(std::fabs(fo.geom[int(Control::FaceoffPull)].cx - 782) < 0.01f);
  CHECK(std::fabs(fo.geom[int(Control::FaceoffPull)].cy - 320) < 0.01f);
  CHECK(std::fabs(fo.geom[int(Control::FaceoffForward)].cx - 786) < 0.01f);
  CHECK(std::fabs(fo.geom[int(Control::FaceoffForward)].cy - 216) < 0.01f);
  CHECK(std::fabs(fo.geom[int(Control::FaceoffForehand)].cx - 700) < 0.01f);
  CHECK(std::fabs(fo.geom[int(Control::FaceoffForehand)].cy - 262) < 0.01f);
  CHECK(std::fabs(fo.geom[int(Control::FaceoffBackhand)].cx - 690) < 0.01f);
  CHECK(std::fabs(fo.geom[int(Control::FaceoffBackhand)].cy - 344) < 0.01f);
  CHECK(fo.geom[int(Control::Start)].present && fo.geom[int(Control::Panel)].present &&
        fo.geom[int(Control::Plays)].present);
  CHECK(!fo.geom[int(Control::Stick)].present);
  CHECK(!fo.geom[int(Control::Shoot)].present);

  // PULL: right stick back (down) while held; a tap keeps a minimum pulse.
  {
    Rig g;
    g.r.SetMode(Mode::Faceoff);
    g.At(g.now);
    g.Down(1, 782, 320);
    CHECK(g.Out().right_y > 30000);
    CHECK(g.Out().right_x == 0);
    CHECK(g.r.ui().controls[int(Control::FaceoffPull)].pressed);
    g.Run(300);
    CHECK(g.Out().right_y > 30000);
    g.Up(1, 782, 320);
    g.At(g.now);
    CHECK(g.Out() == PadOutput{});
  }
  {
    Rig g;
    g.r.SetMode(Mode::Faceoff);
    g.At(g.now);
    g.Down(1, 782, 320);
    g.Run(32);
    g.Up(1, 782, 320);
    CHECK(g.Out().right_y > 30000);
    g.Run(200);
    CHECK(g.Out() == PadOutput{});
  }
  // GO FWD: right stick forward (up).
  {
    Rig g;
    g.r.SetMode(Mode::Faceoff);
    g.At(g.now);
    g.Down(1, 786, 216);
    CHECK(g.Out().right_y < -30000);
    CHECK(g.Out().right_x == 0);
    g.Up(1, 786, 216);
  }
  // WIN FH / WIN BH: back-left and back-right diagonals.
  {
    Rig g;
    g.r.SetMode(Mode::Faceoff);
    g.At(g.now);
    g.Down(1, 700, 262);
    CHECK(g.Out().right_x < -20000);
    CHECK(g.Out().right_y > 20000);
    CHECK(g.r.ui().controls[int(Control::FaceoffForehand)].pressed);
    g.Up(1, 700, 262);
    g.Run(200);
    g.Down(1, 690, 344);
    CHECK(g.Out().right_x > 20000);
    CHECK(g.Out().right_y > 20000);
    CHECK(g.r.ui().controls[int(Control::FaceoffBackhand)].pressed);
    g.Up(1, 690, 344);
    g.Run(200);
    CHECK(g.Out() == PadOutput{});
  }
  // A faceoff button is not a swipe or tap: no shot, fake or button pulse.
  {
    Rig g;
    g.r.SetMode(Mode::Faceoff);
    g.At(g.now);
    g.Down(1, 786, 216);
    g.Run(40);
    g.Move(1, 786, 216 - 30);
    CHECK(!Has(g.Out(), kRB) && !Has(g.Out(), kLT) && !Has(g.Out(), kRT));
    g.Up(1, 786, 216 - 30);
    g.Run(200);
    CHECK(g.Out() == PadOutput{});
  }
  // Mode change releases a held faceoff button.
  {
    Rig g;
    g.r.SetMode(Mode::Faceoff);
    g.At(g.now);
    g.Down(1, 782, 320);
    CHECK(g.Out().right_y > 30000);
    g.r.SetMode(Mode::Gameplay);
    g.At(g.now);
    CHECK(g.Out() == PadOutput{});
  }
}

// ---- hidden mode writes nothing ----
void TestHidden() {
  Rig g;
  g.Down(1, 112, 290);
  g.Move(1, 152, 250);
  g.Down(2, 782, 320);
  g.Run(420);
  CHECK(g.Out() != PadOutput{});
  g.r.SetMode(Mode::Hidden);
  g.At(g.now);
  CHECK(g.Out() == PadOutput{});
  g.Down(3, 786, 216);
  g.Run(300);
  CHECK(g.Out() == PadOutput{});
}

}  // namespace

int main() {
  TestLayout();
  TestHitAndIdentity();
  TestShootOffense();
  TestSkillPadOffense();
  TestSpinPassOffense();
  TestDefense();
  TestVisionLatchRelease();
  TestReleaseAll();
  TestStick();
  TestNhl94();
  TestMenu();
  TestPlays();
  TestPanelChip();
  TestFaceoff();
  TestHidden();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
