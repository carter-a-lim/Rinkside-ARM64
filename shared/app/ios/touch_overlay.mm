// iOS touch overlay: one full-screen multi-touch UIView that draws the
// controls and feeds the portable gesture recogniser
// (shared/input/touch_controls.h), plus the minimal RinkSide panel
// (performance / touch controls / controller). Specs:
// specs/ios-touch-controls.md §3-§8, specs/ios-menu-nav.md §1-§6.
#import <UIKit/UIKit.h>
#import <QuartzCore/QuartzCore.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "shared/app/ios/touch_overlay.h"
#include "shared/performance/perf_mode.h"
#include "shared/renderer/core/nhl_settings.h"

using namespace nhl::touch;

namespace nhl::ios {
namespace {

OverlayTouchSink g_touch_sink = nullptr;
// UITouch pointers the sink consumed on touchesBegan.
std::vector<const void*> g_sink_touches;
// The RinkSide front end covers the screen: keep taking touches, draw nothing.
bool g_touch_only = false;

bool ForwardOverlayTouch(UIView* view, UITouch* touch, OverlayTouchPhase phase) {
  if (!g_touch_sink || !view) return false;
  const CGSize size = view.bounds.size;
  if (size.width <= 0 || size.height <= 0) return false;
  const CGPoint p = [touch locationInView:view];
  return g_touch_sink(float(p.x / size.width), float(p.y / size.height), phase);
}

bool OverlayTouchCaptured(const void* touch) {
  return std::find(g_sink_touches.begin(), g_sink_touches.end(), touch) != g_sink_touches.end();
}

}  // namespace
}  // namespace nhl::ios

namespace {

constexpr uint32_t kOrange = 0xFF9E2C;
constexpr uint32_t kYellow = 0xFFD23F;
constexpr uint32_t kBlue = 0x3B9EFF;
constexpr uint32_t kGreen = 0x3DDC84;
constexpr uint32_t kRed = 0xFF5A5A;
constexpr uint32_t kDpad = 0xC9D6E3;
constexpr uint32_t kIce = 0x61DDFF;
constexpr uint32_t kWhite = 0xF4F9FF;
constexpr uint32_t kMuted = 0xB0C6DC;
constexpr uint32_t kDark = 0x071323;

UIColor* RGB(uint32_t rgb, CGFloat alpha = 1.0) {
  return [UIColor colorWithRed:((rgb >> 16) & 255) / 255.0
                         green:((rgb >> 8) & 255) / 255.0
                          blue:(rgb & 255) / 255.0
                         alpha:alpha];
}

void DrawText(NSString* text, CGRect r, CGFloat size, UIColor* color, UIFontWeight weight,
              NSTextAlignment align = NSTextAlignmentLeft) {
  if (text.length == 0) return;
  NSMutableParagraphStyle* style = [NSMutableParagraphStyle new];
  style.alignment = align;
  style.lineBreakMode = NSLineBreakByTruncatingTail;
  UIFont* font = [UIFont systemFontOfSize:size weight:weight];
  [text drawInRect:r
    withAttributes:@{NSFontAttributeName : font,
                     NSForegroundColorAttributeName : color,
                     NSParagraphStyleAttributeName : style}];
}

void FillRoundRect(CGContextRef ctx, CGRect r, CGFloat radius, UIColor* fill, UIColor* stroke,
                   CGFloat lineWidth) {
  UIBezierPath* path = [UIBezierPath bezierPathWithRoundedRect:r cornerRadius:radius];
  if (fill) {
    CGContextSetFillColorWithColor(ctx, fill.CGColor);
    CGContextAddPath(ctx, path.CGPath);
    CGContextFillPath(ctx);
  }
  if (stroke) {
    CGContextSetStrokeColorWithColor(ctx, stroke.CGColor);
    CGContextSetLineWidth(ctx, lineWidth);
    CGContextAddPath(ctx, path.CGPath);
    CGContextStrokePath(ctx);
  }
}

struct Visual {
  const char* label = "";
  const char* sub = "";
  uint32_t color = kDpad;
  int arrows = 0;  // bitmask of (1 << Dir)
};

int ArrowBit(int dir) { return 1 << dir; }

Visual VisualFor(Control c, Scheme scheme, Side side) {
  Visual v;
  if (scheme == Scheme::SkillStick) {
    switch (c) {
      case Control::Shoot:
        if (side == Side::Offense) {
          v = {"SHOOT", "tap = fake \xC2\xB7 2\xC3\x97 shoot", kOrange,
               ArrowBit(kDirUp) | ArrowBit(kDirLeft) | ArrowBit(kDirRight)};
        } else {
          v = {"POKE", "\xE2\x96\xB2 lift \xC2\xB7 hold = sweep", kOrange, ArrowBit(kDirUp)};
        }
        break;
      case Control::SkillPad:
        if (side == Side::Offense) {
          v = {"SKILL", "hold = hustle", kGreen,
               ArrowBit(kDirUp) | ArrowBit(kDirDown) | ArrowBit(kDirLeft) | ArrowBit(kDirRight)};
        } else {
          v = {"CHECK", "hold = hustle", kGreen,
               ArrowBit(kDirUp) | ArrowBit(kDirDown) | ArrowBit(kDirLeft) | ArrowBit(kDirRight)};
        }
        break;
      case Control::Spin:
        if (side == Side::Offense) {
          v = {"SPIN", "hold = protect", kYellow, 0};
        } else {
          v = {"BLOCK", "\xE2\x96\xBC dive \xC2\xB7 tap = block", kYellow, ArrowBit(kDirDown)};
        }
        break;
      case Control::Pass:
        if (side == Side::Offense) {
          v = {"PASS", "hold = hard pass", kBlue, ArrowBit(kDirUp)};
        } else {
          v = {"SWITCH", "\xE2\x96\xB2 = vision toggle", kBlue, ArrowBit(kDirUp)};
        }
        break;
      default:
        break;
    }
  } else {
    switch (c) {
      case Control::Shoot:
        if (side == Side::Offense) {
          v = {"SHOOT", "hold = wind up", kOrange, 0};
        } else {
          v = {"CHECK", "tap = check \xC2\xB7 \xE2\x86\x91 poke", kOrange, ArrowBit(kDirUp)};
        }
        break;
      case Control::SkillPad:
        v = {"SPRINT", "hold = hustle", kGreen, ArrowBit(kDirLeft) | ArrowBit(kDirRight)};
        break;
      case Control::Spin:
        v = {"SPIN", "hold = protect", kYellow, 0};
        break;
      case Control::Pass:
        if (side == Side::Offense) {
          v = {"PASS", "hold = hard pass", kBlue, ArrowBit(kDirUp)};
        } else {
          v = {"SWITCH", "hold = last man", kBlue, 0};
        }
        break;
      default:
        break;
    }
  }
  switch (c) {
    case Control::Fight: v = {"FIGHT", "Y", kYellow, 0}; break;
    case Control::DpadUp: v = {"\xE2\x96\xB2", "", kDpad, 0}; break;
    case Control::DpadDown: v = {"\xE2\x96\xBC", "", kDpad, 0}; break;
    case Control::DpadLeft: v = {"\xE2\x97\x80", "", kDpad, 0}; break;
    case Control::DpadRight: v = {"\xE2\x96\xB6", "", kDpad, 0}; break;
    case Control::MenuA: v = {"A", "advance", kGreen, 0}; break;
    case Control::MenuB: v = {"B", "back", kRed, 0}; break;
    case Control::MenuX: v = {"X", "random", kBlue, 0}; break;
    case Control::MenuY: v = {"Y", "league", kYellow, 0}; break;
    case Control::PlaysUp: v = {"\xE2\x96\xB2", "FORECHECK", kDpad, 0}; break;
    case Control::PlaysRight: v = {"\xE2\x96\xB6", "PRESSURE", kDpad, 0}; break;
    case Control::PlaysDown: v = {"\xE2\x96\xBC", "NEUTRAL", kDpad, 0}; break;
    case Control::PlaysLeft: v = {"\xE2\x97\x80", "DEF. PRESS", kDpad, 0}; break;
    case Control::PlaysY: v = {"Y", "LINES", kYellow, 0}; break;
    case Control::PlaysClose: v = {"\xC3\x97", "", kDpad, 0}; break;
    case Control::FaceoffPull:
      v = {"PULL", "win draw", kOrange, ArrowBit(kDirDown)};
      break;
    case Control::FaceoffForward:
      v = {"GO FWD", "push puck", kBlue, ArrowBit(kDirUp)};
      break;
    case Control::FaceoffForehand:
      v = {"WIN FH", "forehand draw", kGreen, ArrowBit(kDirDown) | ArrowBit(kDirLeft)};
      break;
    case Control::FaceoffBackhand:
      v = {"WIN BH", "backhand draw", kYellow, ArrowBit(kDirDown) | ArrowBit(kDirRight)};
      break;
    default: break;
  }
  return v;
}

void DrawRimArrow(CGContextRef ctx, CGFloat cx, CGFloat cy, CGFloat r, int dir, bool lit, CGFloat s,
                  CGFloat opacity) {
  CGFloat dx = 0, dy = 0;
  if (dir == kDirUp) dy = -1;
  else if (dir == kDirDown) dy = 1;
  else if (dir == kDirLeft) dx = -1;
  else dx = 1;
  const CGFloat px = cx + dx * r, py = cy + dy * r;
  const CGFloat k = (lit ? 1.25 : 1.0) * s;
  const CGFloat w = 4.4 * k, h = 5.2 * k;
  CGFloat angle = 0;
  if (dir == kDirRight) angle = M_PI_2;
  else if (dir == kDirDown) angle = M_PI;
  else if (dir == kDirLeft) angle = -M_PI_2;
  CGContextSaveGState(ctx);
  CGContextTranslateCTM(ctx, px, py);
  CGContextRotateCTM(ctx, angle);
  CGContextBeginPath(ctx);
  CGContextMoveToPoint(ctx, 0, -h * 0.5);
  CGContextAddLineToPoint(ctx, w * 0.5, h * 0.5);
  CGContextAddLineToPoint(ctx, -w * 0.5, h * 0.5);
  CGContextClosePath(ctx);
  UIColor* col = lit ? RGB(kYellow, opacity) : RGB(0xEEF5FC, 0.95 * opacity);
  CGContextSetFillColorWithColor(ctx, col.CGColor);
  CGContextFillPath(ctx);
  CGContextRestoreGState(ctx);
}

void DrawRoundButton(CGContextRef ctx, const ControlGeom& g, const Visual& v, bool pressed,
                     int lit_dir, CGFloat progress, CGFloat opacity, bool hints, CGFloat s) {
  const CGFloat cx = g.cx, cy = g.cy, r = g.r;
  UIColor* accent = RGB(v.color, 1.0);
  CGContextSaveGState(ctx);
  CGContextSetShadowWithColor(ctx, CGSizeMake(0, 2), 9, [RGB(v.color, 0.42 * opacity) CGColor]);
  CGContextSetFillColorWithColor(ctx, (pressed ? RGB(v.color, 0.92 * opacity)
                                               : RGB(0x0D0F13, 0.74 * opacity)).CGColor);
  CGContextFillEllipseInRect(ctx, CGRectMake(cx - r, cy - r, 2 * r, 2 * r));
  CGContextRestoreGState(ctx);
  CGContextSetLineWidth(ctx, 2.5);
  CGContextSetStrokeColorWithColor(ctx, (pressed ? RGB(0xFFFFFF, 0.95 * opacity)
                                                 : [accent colorWithAlphaComponent:0.95 * opacity]).CGColor);
  CGContextStrokeEllipseInRect(ctx, CGRectMake(cx - r + 1.25, cy - r + 1.25, 2 * r - 2.5, 2 * r - 2.5));
  if (progress > 0.0f) {
    CGContextSetLineWidth(ctx, 4.0);
    CGContextSetStrokeColorWithColor(ctx, RGB(kYellow, opacity).CGColor);
    CGContextAddArc(ctx, cx, cy, r - 4.0, -M_PI_2, -M_PI_2 + 2 * M_PI * progress, 0);
    CGContextStrokePath(ctx);
  }
  NSString* label = [NSString stringWithUTF8String:v.label];
  NSString* sub = [NSString stringWithUTF8String:v.sub];
  const CGFloat labelSize = std::max(8.5, std::min(13.0, r * 0.30));
  const CGFloat subSize = std::max(5.6, std::min(7.2, r * 0.165));
  const bool showSub = hints && sub.length > 0;
  const CGFloat lh = labelSize * 1.15;
  const CGFloat sh = showSub ? subSize * 1.15 : 0;
  const CGFloat top = cy - (lh + sh) * 0.5;
  DrawText(label, CGRectMake(cx - r, top, 2 * r, lh), labelSize,
           pressed ? RGB(0x0B0D10, opacity) : RGB(0xFFFFFF, opacity), UIFontWeightHeavy,
           NSTextAlignmentCenter);
  if (showSub) {
    DrawText(sub, CGRectMake(cx - r, top + lh, 2 * r, sh), subSize,
             pressed ? RGB(0x0B0D10, 0.82 * opacity) : RGB(0xFFFFFF, 0.78 * opacity),
             UIFontWeightBold, NSTextAlignmentCenter);
  }
  for (int dir = kDirUp; dir <= kDirLeft; ++dir) {
    if (v.arrows & ArrowBit(dir)) DrawRimArrow(ctx, cx, cy, r, dir, lit_dir == dir, s, opacity);
  }
}

void DrawChip(CGContextRef ctx, const ControlGeom& g, int kind, bool pressed, CGFloat opacity) {
  const CGRect r = CGRectMake(g.cx - g.w * 0.5, g.cy - g.h * 0.5, g.w, g.h);
  FillRoundRect(ctx, r, 10.0 * (g.w / 34.0), RGB(0x0A0C10, 0.74 * opacity),
                RGB(0xFFFFFF, (pressed ? 0.6 : 0.16) * opacity), 1.0);
  CGContextSaveGState(ctx);
  CGContextSetStrokeColorWithColor(ctx, RGB(0xFFFFFF, 0.92 * opacity).CGColor);
  CGContextSetLineWidth(ctx, 2.0);
  CGContextSetLineCap(ctx, kCGLineCapRound);
  const CGFloat cx = g.cx, cy = g.cy, k = g.w * 0.26;
  if (kind == 0) {  // START: three lines
    for (int i = -1; i <= 1; ++i) {
      CGContextMoveToPoint(ctx, cx - k, cy + i * k * 0.62);
      CGContextAddLineToPoint(ctx, cx + k, cy + i * k * 0.62);
    }
    CGContextStrokePath(ctx);
  } else if (kind == 1) {  // panel: gear
    CGContextStrokeEllipseInRect(ctx, CGRectMake(cx - k * 0.42, cy - k * 0.42, k * 0.84, k * 0.84));
    for (int i = 0; i < 8; ++i) {
      const CGFloat a = i * M_PI / 4.0;
      CGContextMoveToPoint(ctx, cx + std::cos(a) * k * 0.62, cy + std::sin(a) * k * 0.62);
      CGContextAddLineToPoint(ctx, cx + std::cos(a) * k, cy + std::sin(a) * k);
    }
    CGContextStrokePath(ctx);
  } else {  // PLAYS: four-way arrows
    CGContextMoveToPoint(ctx, cx, cy - k);
    CGContextAddLineToPoint(ctx, cx, cy + k);
    CGContextMoveToPoint(ctx, cx - k, cy);
    CGContextAddLineToPoint(ctx, cx + k, cy);
    CGContextMoveToPoint(ctx, cx - k * 0.4, cy - k * 0.6);
    CGContextAddLineToPoint(ctx, cx, cy - k);
    CGContextAddLineToPoint(ctx, cx + k * 0.4, cy - k * 0.6);
    CGContextMoveToPoint(ctx, cx - k * 0.4, cy + k * 0.6);
    CGContextAddLineToPoint(ctx, cx, cy + k);
    CGContextAddLineToPoint(ctx, cx + k * 0.4, cy + k * 0.6);
    CGContextStrokePath(ctx);
  }
  CGContextRestoreGState(ctx);
}

void DrawStick(CGContextRef ctx, const UiState& ui, CGFloat opacity) {
  const Layout& L = ui.layout;
  const CGFloat bx = ui.stick_base_x, by = ui.stick_base_y;
  const CGFloat r = L.stick_base_r, kr = L.stick_knob_r;
  CGContextSetFillColorWithColor(ctx, RGB(0x0A0C10, 0.55 * opacity).CGColor);
  CGContextFillEllipseInRect(ctx, CGRectMake(bx - r, by - r, 2 * r, 2 * r));
  CGContextSetLineWidth(ctx, 1.5);
  CGContextSetStrokeColorWithColor(ctx, RGB(0xFFFFFF, (ui.stick_active ? 0.55 : 0.24) * opacity).CGColor);
  CGContextStrokeEllipseInRect(ctx, CGRectMake(bx - r + 0.75, by - r + 0.75, 2 * r - 1.5, 2 * r - 1.5));
  const CGFloat kx = bx + ui.stick_knob_dx, ky = by + ui.stick_knob_dy;
  CGContextSaveGState(ctx);
  CGContextSetShadowWithColor(ctx, CGSizeMake(0, 3), 8, [RGB(0x000000, 0.5 * opacity) CGColor]);
  CGContextSetFillColorWithColor(ctx, RGB(0xE8EDF2, 0.95 * opacity).CGColor);
  CGContextFillEllipseInRect(ctx, CGRectMake(kx - kr, ky - kr, 2 * kr, 2 * kr));
  CGContextRestoreGState(ctx);
  CGContextSetLineWidth(ctx, 1.5);
  CGContextSetStrokeColorWithColor(ctx, RGB(0xFFFFFF, 0.95 * opacity).CGColor);
  CGContextStrokeEllipseInRect(ctx, CGRectMake(kx - kr + 0.75, ky - kr + 0.75, 2 * kr - 1.5, 2 * kr - 1.5));
}

void DrawOverlay(CGContextRef ctx, const UiState& ui) {
  const Layout& L = ui.layout;
  const CGFloat opacity = std::clamp(ui.settings.opacity_percent, 30, 100) / 100.0;
  const CGFloat s = L.scale;
  const bool hints = ui.settings.gesture_hints;
  if (ui.mode == Mode::Hidden) return;

  if (ui.mode == Mode::Faceoff) {
    const CGRect pill = CGRectMake(L.safe_left + 14 * s, L.safe_top + 10 * s, 212 * s, 20 * s);
    FillRoundRect(ctx, pill, 10 * s, RGB(kDark, 0.86 * opacity), RGB(kIce, 0.5 * opacity), 1.5);
    DrawText(@"FACEOFF  \xC2\xB7  hold as the puck drops", pill, 9.5 * s, RGB(kIce, opacity),
             UIFontWeightBold, NSTextAlignmentCenter);
  }

  if (ui.mode == Mode::Plays) {
    const auto& close = L.geom[int(Control::PlaysClose)];
    const auto& left = L.geom[int(Control::PlaysLeft)];
    const auto& up = L.geom[int(Control::PlaysUp)];
    const auto& y = L.geom[int(Control::PlaysY)];
    const CGRect panel = CGRectMake(left.cx - left.r - 14 * s, up.cy - up.r - 26 * s,
                                    (close.cx + close.r + 14 * s) - (left.cx - left.r - 14 * s),
                                    (y.cy + y.r + 14 * s) - (up.cy - up.r - 26 * s));
    FillRoundRect(ctx, panel, 14 * s, RGB(kDark, 0.92 * opacity), RGB(kIce, 0.45 * opacity), 1.5);
    DrawText(@"PLAYS / STRATEGIES", CGRectMake(panel.origin.x + 12 * s, panel.origin.y + 5 * s,
                                               panel.size.width - 24 * s, 16 * s),
             10 * s, RGB(kMuted, opacity), UIFontWeightBold);
  }

  if (ui.mode == Mode::Menu && L.dpad_present) {
    CGContextSetFillColorWithColor(ctx, RGB(0x0A0C10, 0.45 * opacity).CGColor);
    CGContextFillEllipseInRect(ctx, CGRectMake(L.dpad_cx - L.dpad_base_r, L.dpad_cy - L.dpad_base_r,
                                               2 * L.dpad_base_r, 2 * L.dpad_base_r));
    CGContextSetLineWidth(ctx, 1.5);
    CGContextSetStrokeColorWithColor(ctx, RGB(0xFFFFFF, 0.22 * opacity).CGColor);
    CGContextStrokeEllipseInRect(ctx, CGRectMake(L.dpad_cx - L.dpad_base_r + 0.75,
                                                 L.dpad_cy - L.dpad_base_r + 0.75,
                                                 2 * L.dpad_base_r - 1.5, 2 * L.dpad_base_r - 1.5));
  }

  if (ui.mode == Mode::Gameplay) DrawStick(ctx, ui, opacity);

  for (int i = 1; i < kControlCount; ++i) {
    const Control c = Control(i);
    const auto& g = L.geom[i];
    if (!g.present) continue;
    const auto& u = ui.controls[i];
    if (c == Control::Start || c == Control::Panel || c == Control::Plays) {
      const int kind = c == Control::Start ? 0 : (c == Control::Panel ? 1 : 2);
      DrawChip(ctx, g, kind, u.pressed, opacity);
      continue;
    }
    const Visual v = VisualFor(c, ui.scheme, ui.side);
    DrawRoundButton(ctx, g, v, u.pressed, u.lit_dir, u.progress, opacity, hints, s);
  }

  if (ui.mode == Mode::Gameplay && ui.vision_latched) {
    const auto& pass = L.geom[int(Control::Pass)];
    const CGFloat w = 74 * s, h = 18 * s;
    const CGRect pill = CGRectMake(pass.cx - pass.r - w - 8 * s, pass.cy - h * 0.5, w, h);
    FillRoundRect(ctx, pill, h * 0.5, RGB(kDark, 0.9 * opacity), RGB(kIce, 0.9 * opacity), 1.5);
    DrawText(@"VISION ON", pill, 9 * s, RGB(kIce, opacity), UIFontWeightHeavy, NSTextAlignmentCenter);
  }
}

// ---- settings persistence (UserDefaults) ----
Settings LoadTouchSettings() {
  Settings s;
  NSUserDefaults* d = NSUserDefaults.standardUserDefaults;
  if ([d objectForKey:@"rinkside.touch.size"]) s.size_percent = int([d integerForKey:@"rinkside.touch.size"]);
  if ([d objectForKey:@"rinkside.touch.opacity"]) s.opacity_percent = int([d integerForKey:@"rinkside.touch.opacity"]);
  if ([d objectForKey:@"rinkside.touch.floating"]) s.floating_stick = [d boolForKey:@"rinkside.touch.floating"];
  if ([d objectForKey:@"rinkside.touch.left_handed"]) s.left_handed = [d boolForKey:@"rinkside.touch.left_handed"];
  if ([d objectForKey:@"rinkside.touch.gesture_hints"]) s.gesture_hints = [d boolForKey:@"rinkside.touch.gesture_hints"];
  if ([d objectForKey:@"rinkside.touch.full_controls"]) s.full_controls = [d boolForKey:@"rinkside.touch.full_controls"];
  s.size_percent = std::clamp(s.size_percent, 80, 130);
  s.opacity_percent = std::clamp(s.opacity_percent, 30, 100);
  return s;
}

void SaveTouchSettings(const Settings& s) {
  NSUserDefaults* d = NSUserDefaults.standardUserDefaults;
  [d setInteger:s.size_percent forKey:@"rinkside.touch.size"];
  [d setInteger:s.opacity_percent forKey:@"rinkside.touch.opacity"];
  [d setBool:s.floating_stick forKey:@"rinkside.touch.floating"];
  [d setBool:s.left_handed forKey:@"rinkside.touch.left_handed"];
  [d setBool:s.gesture_hints forKey:@"rinkside.touch.gesture_hints"];
  [d setBool:s.full_controls forKey:@"rinkside.touch.full_controls"];
}

}  // namespace

// ---- the overlay view ----
@interface RSTouchOverlayView : UIView
@property(nonatomic, assign) Recognizer* recognizer;
@property(nonatomic, assign) uint64_t drawnVersion;
- (void)syncViewport;
@end

@implementation RSTouchOverlayView
- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super initWithFrame:frame])) {
    self.multipleTouchEnabled = YES;
    self.userInteractionEnabled = YES;
    self.opaque = NO;
    self.backgroundColor = UIColor.clearColor;
    self.contentMode = UIViewContentModeRedraw;
  }
  return self;
}
- (BOOL)pointInside:(CGPoint)point withEvent:(UIEvent*)event { return YES; }
- (void)syncViewport {
  if (!self.recognizer) return;
  const UIEdgeInsets in = self.safeAreaInsets;
  self.recognizer->SetViewport(self.bounds.size.width, self.bounds.size.height, in.left, in.right,
                               in.top, in.bottom);
}
- (void)layoutSubviews {
  [super layoutSubviews];
  [self syncViewport];
  [self setNeedsDisplay];
}
- (void)safeAreaInsetsDidChange {
  [super safeAreaInsetsDidChange];
  [self syncViewport];
  [self setNeedsDisplay];
}
- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  const int64_t now = NowMs();
  for (UITouch* t in touches) {
    if (nhl::ios::ForwardOverlayTouch(self, t, nhl::ios::OverlayTouchPhase::Down)) {
      nhl::ios::g_sink_touches.push_back((__bridge void*)t);
      continue;
    }
    if (!self.recognizer) continue;
    const CGPoint p = [t locationInView:self];
    self.recognizer->TouchDown(
        static_cast<int64_t>(reinterpret_cast<std::uintptr_t>((__bridge void*)t)), p.x, p.y, now);
  }
  [self setNeedsDisplay];
}
- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  const int64_t now = NowMs();
  for (UITouch* t in touches) {
    const void* key = (__bridge void*)t;
    if (nhl::ios::OverlayTouchCaptured(key)) {
      nhl::ios::ForwardOverlayTouch(self, t, nhl::ios::OverlayTouchPhase::Move);
      continue;
    }
    if (!self.recognizer) continue;
    const CGPoint p = [t locationInView:self];
    self.recognizer->TouchMove(
        static_cast<int64_t>(reinterpret_cast<std::uintptr_t>((__bridge void*)t)), p.x, p.y, now);
  }
  [self setNeedsDisplay];
}
- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  const int64_t now = NowMs();
  for (UITouch* t in touches) {
    const void* key = (__bridge void*)t;
    if (nhl::ios::OverlayTouchCaptured(key)) {
      nhl::ios::ForwardOverlayTouch(self, t, nhl::ios::OverlayTouchPhase::Up);
      std::erase(nhl::ios::g_sink_touches, key);
      continue;
    }
    if (!self.recognizer) continue;
    const CGPoint p = [t locationInView:self];
    self.recognizer->TouchUp(
        static_cast<int64_t>(reinterpret_cast<std::uintptr_t>((__bridge void*)t)), p.x, p.y, now);
  }
  [self setNeedsDisplay];
}
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  const int64_t now = NowMs();
  for (UITouch* t in touches) {
    const void* key = (__bridge void*)t;
    if (nhl::ios::OverlayTouchCaptured(key)) {
      nhl::ios::ForwardOverlayTouch(self, t, nhl::ios::OverlayTouchPhase::Cancel);
      std::erase(nhl::ios::g_sink_touches, key);
      continue;
    }
    if (!self.recognizer) continue;
    self.recognizer->TouchCancel(
        static_cast<int64_t>(reinterpret_cast<std::uintptr_t>((__bridge void*)t)), now);
  }
  [self setNeedsDisplay];
}
- (void)drawRect:(CGRect)rect {
  if (!self.recognizer || nhl::ios::g_touch_only) return;
  CGContextRef ctx = UIGraphicsGetCurrentContext();
  if (!ctx) return;
  DrawOverlay(ctx, self.recognizer->ui());
}
@end

// ---- the RinkSide panel ----
namespace {
enum PanelRow {
  kRowCrowd = 0,
  kRowRestore,
  kRowSize,
  kRowOpacity,
  kRowStick,
  kRowLeftHanded,
  kRowHints,
  kRowFullControls,
  kRowReset,
  kRowDone,
  kRowCount
};
struct PanelHit {
  CGRect rect;
  int row;
  int delta;  // -1 / +1 for arrows, 0 for the row itself
};
}  // namespace

@interface RSRinkSidePanelView : UIView
@property(nonatomic, assign) int fps;
@property(nonatomic, assign) BOOL controllerConnected;
@property(nonatomic, copy) NSString* controllerName;
@property(nonatomic, assign) BOOL schemeSkillStick;
@end

@implementation RSRinkSidePanelView {
  std::vector<PanelHit> _hits;
  CGFloat _ps;
  CGRect _card;
}

- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super initWithFrame:frame])) {
    self.multipleTouchEnabled = NO;
    self.userInteractionEnabled = YES;
    self.opaque = NO;
    self.backgroundColor = UIColor.clearColor;
    self.contentMode = UIViewContentModeRedraw;
  }
  return self;
}

- (void)applyRow:(int)row delta:(int)delta {
  Settings s = nhl::ios::OverlaySettings();
  switch (row) {
    case kRowCrowd: {
      const int mode = (nhl::perf::GetCrowdMode() + (delta < 0 ? 2 : 1)) % 3;
      nhl::perf::SetCrowdMode(mode);
      nhl::SaveCrowdMode(mode);
      break;
    }
    case kRowRestore:
      nhl::perf::SetCrowdMode(nhl::perf::kCrowdFull);
      nhl::perf::SetHidden(nhl::perf::GetHidden() & nhl::perf::kHideExtraOfficials);
      nhl::SaveCrowdMode(nhl::perf::kCrowdFull);
      nhl::SavePerfHide(0);
      break;
    case kRowSize:
      s.size_percent = std::clamp(s.size_percent + (delta < 0 ? -10 : 10), 80, 130);
      nhl::ios::SetOverlaySettings(s);
      break;
    case kRowOpacity:
      s.opacity_percent = std::clamp(s.opacity_percent + (delta < 0 ? -10 : 10), 30, 100);
      nhl::ios::SetOverlaySettings(s);
      break;
    case kRowStick:
      s.floating_stick = !s.floating_stick;
      nhl::ios::SetOverlaySettings(s);
      break;
    case kRowLeftHanded:
      s.left_handed = !s.left_handed;
      nhl::ios::SetOverlaySettings(s);
      break;
    case kRowHints:
      s.gesture_hints = !s.gesture_hints;
      nhl::ios::SetOverlaySettings(s);
      break;
    case kRowFullControls:
      s.full_controls = !s.full_controls;
      nhl::ios::SetOverlaySettings(s);
      break;
    case kRowReset:
      nhl::ios::SetOverlaySettings(Settings{});
      break;
    case kRowDone:
      nhl::ios::CloseOverlayPanel();
      break;
    default:
      break;
  }
  [self setNeedsDisplay];
}

- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
  UITouch* t = touches.anyObject;
  if (!t) return;
  const CGPoint p = [t locationInView:self];
  for (const auto& h : _hits) {
    if (CGRectContainsPoint(h.rect, p)) {
      [self applyRow:h.row delta:h.delta];
      return;
    }
  }
}

- (void)drawRect:(CGRect)rect {
  _hits.clear();
  CGContextRef ctx = UIGraphicsGetCurrentContext();
  if (!ctx) return;
  const CGFloat W = self.bounds.size.width, H = self.bounds.size.height;
  _ps = std::clamp(std::min(W / 852.0, H / 393.0), 0.8, 1.2);
  const CGFloat ps = _ps;
  const CGFloat cardW = 430 * ps, rowH = 23 * ps, headH = 16 * ps;
  const CGFloat cardH = (30 + 16 + 2 * 23 + 16 + 7 * 23 + 16 + 2 * 23 + 28 + 10) * ps;
  _card = CGRectMake(14 * ps, (H - cardH) * 0.5, cardW, cardH);
  FillRoundRect(ctx, _card, 10 * ps, RGB(kDark, 0.96), RGB(kIce, 0.55), 1.5);
  FillRoundRect(ctx, CGRectMake(_card.origin.x, _card.origin.y, _card.size.width, 3 * ps), 1.5 * ps,
                RGB(kIce, 1.0), nil, 0);

  const Settings s = nhl::ios::OverlaySettings();
  CGFloat y = _card.origin.y + 8 * ps;
  const CGFloat x = _card.origin.x + 16 * ps;
  const CGFloat w = _card.size.width - 32 * ps;
  DrawText(@"RINKSIDE", CGRectMake(x, y, 180 * ps, 22 * ps), 16 * ps, RGB(kWhite), UIFontWeightHeavy);
  NSString* fpsText = self.fps > 0 ? [NSString stringWithFormat:@"%d FPS", self.fps] : @"\u2014 FPS";
  DrawText(fpsText, CGRectMake(x + w - 120 * ps, y, 120 * ps, 22 * ps), 14 * ps, RGB(kIce),
           UIFontWeightBold, NSTextAlignmentRight);
  y += 26 * ps;

  auto section = [&](NSString* title) {
    DrawText(title, CGRectMake(x, y, w, headH), 9.5 * ps, RGB(kMuted), UIFontWeightBold);
    y += headH;
  };
  auto row = [&](int id, NSString* label, NSString* value, bool arrows, bool warn) {
    const CGRect r = CGRectMake(x - 6 * ps, y, w + 12 * ps, rowH);
    FillRoundRect(ctx, r, 5 * ps, RGB(0x10253B, 0.9), nil, 0);
    DrawText(label, CGRectMake(x, y, w * 0.52, rowH), 12 * ps, RGB(kWhite), UIFontWeightMedium);
    const CGFloat vx = x + w * 0.48;
    DrawText(value, CGRectMake(vx, y, w * 0.52 - (arrows ? 26 * ps : 0), rowH), 12 * ps,
             warn ? RGB(kYellow) : RGB(kIce), UIFontWeightSemibold, NSTextAlignmentRight);
    if (arrows) {
      const CGRect left = CGRectMake(vx - 24 * ps, y, 24 * ps, rowH);
      const CGRect right = CGRectMake(x + w - 24 * ps, y, 24 * ps, rowH);
      DrawText(@"\xE2\x80\xB9", left, 18 * ps, RGB(kIce), UIFontWeightBold, NSTextAlignmentCenter);
      DrawText(@"\xE2\x80\xBA", right, 18 * ps, RGB(kIce), UIFontWeightBold, NSTextAlignmentCenter);
      _hits.push_back({left, id, -1});
      _hits.push_back({right, id, +1});
    }
    _hits.push_back({r, id, arrows ? +1 : 0});
    y += rowH + 1 * ps;
  };

  section(@"PERFORMANCE");
  static NSString* crowds[] = {@"Full", @"Empty seats", @"Off"};
  const int crowd = std::clamp(nhl::perf::GetCrowdMode(), 0, 2);
  row(kRowCrowd, @"Crowd", crowds[crowd], true, false);
  row(kRowRestore, @"Restore full quality", @"", false, false);
  y += 4 * ps;

  section(@"TOUCH CONTROLS");
  row(kRowSize, @"Size", [NSString stringWithFormat:@"%d%%", s.size_percent], true, false);
  row(kRowOpacity, @"Opacity", [NSString stringWithFormat:@"%d%%", s.opacity_percent], true, false);
  row(kRowStick, @"Stick", s.floating_stick ? @"Floating" : @"Fixed", false, false);
  row(kRowLeftHanded, @"Left-handed", s.left_handed ? @"On" : @"Off", false, false);
  row(kRowHints, @"Gesture hints", s.gesture_hints ? @"On" : @"Off", false, false);
  row(kRowFullControls, @"Full controls", s.full_controls ? @"On" : @"Off", false, false);
  row(kRowReset, @"Reset touch controls", @"", false, false);
  y += 4 * ps;

  section(@"CONTROLLER");
  NSString* controller = self.controllerConnected
                             ? (self.controllerName.length ? self.controllerName : @"Connected")
                             : @"Touch controls";
  row(kRowCrowd + 100, @"Controller", controller, false, false);
  row(kRowCrowd + 101, @"Scheme",
      self.schemeSkillStick ? @"Skill Stick" : @"Set Controls to Skill Stick", false,
      !self.schemeSkillStick);
  y += 4 * ps;

  const CGRect done = CGRectMake(x + w - 96 * ps, y, 96 * ps, 26 * ps);
  FillRoundRect(ctx, done, 6 * ps, RGB(kIce, 1.0), nil, 0);
  DrawText(@"Done", done, 12 * ps, RGB(kDark), UIFontWeightBold, NSTextAlignmentCenter);
  _hits.push_back({done, kRowDone, 0});
}
@end

// ---- process-wide state ----
namespace nhl::ios {
namespace {

Recognizer g_recognizer;
Settings g_settings;
bool g_settings_loaded = false;
RSTouchOverlayView* g_overlay = nil;
RSRinkSidePanelView* g_panel = nil;
bool g_panel_open = false;
bool g_app_active = true;
bool g_pending_pause_tap = false;
OverlayStatus g_status;
bool g_attached = false;
bool g_idle_set = false;
bool g_saver_disabled = false;

UIWindow* KeyWindow() {
  for (UIScene* scene in UIApplication.sharedApplication.connectedScenes) {
    if (![scene isKindOfClass:UIWindowScene.class]) continue;
    UIWindowScene* ws = (UIWindowScene*)scene;
    for (UIWindow* w in ws.windows) {
      if (w.isKeyWindow) return w;
    }
    if (ws.windows.count) return ws.windows.firstObject;
  }
  return nil;
}

void AttachIfNeeded() {
  if (g_attached) return;
  UIWindow* window = KeyWindow();
  if (!window) return;
  UIView* root = window.rootViewController.view ?: window;
  g_overlay = [[RSTouchOverlayView alloc] initWithFrame:root.bounds];
  g_overlay.recognizer = &g_recognizer;
  g_overlay.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  g_overlay.hidden = YES;
  g_overlay.userInteractionEnabled = NO;
  [root addSubview:g_overlay];
  g_panel = [[RSRinkSidePanelView alloc] initWithFrame:root.bounds];
  g_panel.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  g_panel.hidden = YES;
  [root addSubview:g_panel];
  [g_overlay syncViewport];
  if (!g_saver_disabled) {
    SDL_DisableScreenSaver();
    g_saver_disabled = true;
  }
  if (window.rootViewController) {
    [window.rootViewController setNeedsStatusBarAppearanceUpdate];
    [window.rootViewController setNeedsUpdateOfHomeIndicatorAutoHidden];
  }
  g_attached = true;
}

}  // namespace

void SetOverlayMode(Mode mode) { g_recognizer.SetMode(mode); }
void SetOverlayScheme(Scheme scheme) { g_recognizer.SetScheme(scheme); }
void SetOverlaySide(Side side) { g_recognizer.SetSide(side); }
void SetOverlayMenuTargets(const MenuTarget* targets, int count) {
  g_recognizer.SetMenuTargets(targets, count);
}
void SetOverlayStatus(const OverlayStatus& status) { g_status = status; }
void SetOverlayTouchSink(OverlayTouchSink sink) {
  g_touch_sink = sink;
  g_sink_touches.clear();
}
void SetOverlayTouchOnly(bool on) { g_touch_only = on; }

PadOutput ReadOverlayPad(int64_t now_ms) {
  g_recognizer.Tick(now_ms);
  return g_recognizer.Output(now_ms);
}

void ReleaseOverlay(int64_t now_ms) { g_recognizer.ReleaseAll(now_ms); }

void TickOverlay(int fps) {
  @autoreleasepool {
    if (!g_settings_loaded) {
      g_settings = LoadTouchSettings();
      g_recognizer.SetSettings(g_settings);
      g_settings_loaded = true;
    }
    AttachIfNeeded();
    g_status.fps = fps;
    const int64_t now = NowMs();
    g_recognizer.Tick(now);
    if (g_overlay) {
      const bool visible = g_app_active && !g_panel_open &&
                           (g_touch_only || g_recognizer.ui().mode != Mode::Hidden);
      if (g_overlay.hidden != !visible) g_overlay.hidden = !visible;
      g_overlay.userInteractionEnabled = visible;
      if (g_overlay.drawnVersion != g_recognizer.version()) {
        g_overlay.drawnVersion = g_recognizer.version();
        [g_overlay setNeedsDisplay];
      }
    }
    if (g_panel) {
      if (g_panel.hidden != !g_panel_open) g_panel.hidden = !g_panel_open;
      if (g_panel_open) {
        g_panel.fps = fps;
        g_panel.controllerConnected = g_status.controller_connected;
        g_panel.controllerName = [NSString stringWithUTF8String:g_status.controller_name.c_str()] ?: @"";
        g_panel.schemeSkillStick = g_status.scheme_skill_stick;
        [g_panel setNeedsDisplay];
      }
    }
    const bool idle = g_app_active;
    if (!g_idle_set || UIApplication.sharedApplication.idleTimerDisabled != idle) {
      UIApplication.sharedApplication.idleTimerDisabled = idle;
      g_idle_set = true;
    }
  }
}

bool OverlayPanelOpen() { return g_panel_open; }

void OpenOverlayPanel() {
  if (g_panel_open) return;
  g_panel_open = true;
  g_recognizer.ReleaseAll(NowMs());
  if (g_overlay) g_overlay.hidden = YES;
  if (g_panel) g_panel.hidden = NO;
}

void CloseOverlayPanel() {
  g_panel_open = false;
  if (g_panel) g_panel.hidden = YES;
}

void SetOverlayAppActive(bool active) {
  if (active == g_app_active) return;
  g_app_active = active;
  if (!active) {
    const Mode mode = g_recognizer.ui().mode;
    const bool was_gameplay = mode == Mode::Gameplay || mode == Mode::Faceoff;
    g_recognizer.ReleaseAll(NowMs());
    if (was_gameplay) g_pending_pause_tap = true;
  }
}

bool OverlayAppActive() { return g_app_active; }

bool TakeOverlayBackgroundPause() {
  const bool r = g_pending_pause_tap;
  g_pending_pause_tap = false;
  return r;
}

Settings OverlaySettings() {
  if (!g_settings_loaded) {
    g_settings = LoadTouchSettings();
    g_recognizer.SetSettings(g_settings);
    g_settings_loaded = true;
  }
  return g_settings;
}

void SetOverlaySettings(const Settings& settings) {
  g_settings = settings;
  g_settings_loaded = true;
  SaveTouchSettings(settings);
  g_recognizer.SetSettings(settings);
}

Recognizer& OverlayRecognizer() { return g_recognizer; }

}  // namespace nhl::ios
