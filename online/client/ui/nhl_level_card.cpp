#include "online/client/ui/nhl_level_card.h"

#include <algorithm>
#include <cmath>
#include <string>

#include <rex/logging.h>

#include "online/client/ui/nhl_card_draw.h"
#include "online/client/ui/nhl_level_badge.h"
#include "online/client/ui/nhl_progress_kit.h"

namespace nhl::ui {
namespace {

using namespace progress_kit;
using level_badge::kMaxLevel;
using level_badge::TierOf;
using scorer_backgrounds::GradientQuad;
using scorer_backgrounds::Hash;
using scorer_backgrounds::Mix;

constexpr float kLean = 0.21f;  // the scorer card's plates

// --- The story, seconds. The backdrop covers the screen first (kCover: the game's own screen loads under it), then the card
// comes in; once the match is counted the parts land one after the other, the total pours into the bar, and a level gained takes
// the screen between kCharge before its stamp and kUp (kUpTier) after it.
constexpr float kCover = 0.22f, kSettled = 0.60f;
constexpr float kFirstPart = 0.10f, kPartEvery = 0.38f, kFlight = 0.30f, kAfterParts = 0.40f;
constexpr float kCharge = 0.70f, kUp = 1.75f, kUpTier = 2.90f, kFocusIn = 0.55f, kFocusOut = 0.55f;
constexpr float kUncover = 0.35f;  // closed: covered this long, the content going in kContentOut, then faded out by kFadeOut
constexpr float kContentOut = 0.22f;

struct Part {
  const char* label;
  int xp;
};

struct Story {
  name_tags::OtpLine before, after;
  bool known = false;    // the level to start from
  bool counted = false;  // the match's XP is in
  Part parts[4] = {};
  int part_count = 4, gained = 0;
  float f0 = 0, f1 = 0;  // how far into the level, before and after
  int levels = 0;        // gained
  bool tier = false;     // a new tier among them
  double start = 0, fill_at = 0, first_full = 0, step = 0;  // step: each level but the last, when it is several
  double focus_from = 0, up_at = 0, focus_to = 0, tail_at = 0, done_at = 0;
};

int XpForLevel(int level) { return 400 + 20 * (level - 1); }

float Into(const name_tags::OtpLine& l) {
  if (l.level >= kMaxLevel) return 1;
  return std::clamp(float(l.level_xp) / float(l.level_next > 0 ? l.level_next : XpForLevel(l.level)), 0.0f, 0.999f);
}

Story StoryOf(const level_card::Card& c) {
  Story s;
  s.known = c.before && c.before->level >= 1;
  s.before = c.before.value_or(name_tags::OtpLine{});
  if (s.before.level < 1) s.before.level = 1, s.before.level_xp = 0, s.before.level_next = XpForLevel(1);
  s.before.level = std::min(s.before.level, kMaxLevel);
  // An answer that came after the player went on is not shown: the card is leaving.
  s.counted = c.after && c.after->level >= 1 && c.counted_at > 0 && (!c.closed_at || c.counted_at <= c.closed_at);
  s.after = s.counted ? *c.after : s.before;
  s.after.level = std::min(s.after.level, kMaxLevel);
  s.part_count = c.walkover ? 2 : 4;  // no grade or stats without a report
  s.parts[0] = {"GAME PLAYED", s.after.last_xp_game};
  s.parts[1] = {"WIN", s.after.last_xp_win};
  s.parts[2] = {"GRADE", s.after.last_xp_grade};
  s.parts[3] = {"STATS", s.after.last_xp_stats};
  s.f0 = Into(s.before), s.f1 = Into(s.after);
  if (!s.counted) return s;
  s.gained = s.after.last_xp_game + s.after.last_xp_win + s.after.last_xp_grade + s.after.last_xp_stats;
  s.levels = std::max(s.after.level - s.before.level, 0);
  if (!s.levels) s.f1 = std::max(s.f1, s.f0);
  s.tier = s.levels && &TierOf(s.before.level) != &TierOf(s.after.level);
  s.start = std::max(c.counted_at, c.shown_at + kSettled);
  s.fill_at = s.start + kFirstPart + kPartEvery * float(s.part_count - 1) + kFlight + kAfterParts;
  if (!s.levels) {
    s.done_at = s.fill_at + (s.f1 > s.f0 ? 0.8 + 0.9 * (s.f1 - s.f0) : 0.05);
    return s;
  }
  s.first_full = s.fill_at + 0.65 + 0.6 * (1 - s.f0);
  s.step = s.levels > 1 ? std::min(0.42, 2.4 / (s.levels - 1)) : 0;
  s.focus_from = s.first_full + s.step * (s.levels - 1) + 0.12;
  s.up_at = s.focus_from + kCharge;
  s.focus_to = s.up_at + (s.tier ? kUpTier : kUp);
  s.tail_at = s.focus_to + kFocusOut * 0.7;
  s.done_at = s.tail_at + (s.after.level >= kMaxLevel ? 0.1 : 0.5 + 0.8 * s.f1);
  return s;
}

// The content's clock: it stops where it was when the player went on.
double StoryTime(const level_card::Card& c, double now) { return c.closed_at ? std::min(now, c.closed_at) : now; }

LevelCardState StateOf(const Story& s, double t) {
  LevelCardState st;
  st.level = s.before.level, st.fill = s.f0;
  st.level_up_at = s.levels ? s.up_at : 0, st.done_at = s.done_at;
  if (!s.counted) return st;
  st.done = t >= s.done_at;
  if (!s.levels) {
    st.fill = s.f0 + (s.f1 - s.f0) * EaseInOut(Ramp(float(t - s.fill_at), 0, float(s.done_at - s.fill_at)));
  } else if (t < s.first_full) {
    const float x = Ramp(float(t - s.fill_at), 0, float(s.first_full - s.fill_at));
    st.fill = s.f0 + (1 - s.f0) * x * x * (1.6f - 0.6f * x);  // gathering speed: it hits the end
  } else if (t < s.up_at) {
    const double past = s.step > 0 ? (t - s.first_full) / s.step : 0;
    const int passed = std::min(int(past), s.levels - 1);
    st.level = s.before.level + passed;
    st.fill = passed == 0 || passed == s.levels - 1 ? 1.0f : float(past - std::floor(past));
    if (s.levels > 1 && passed == s.levels - 1) st.fill = std::min(1.0f, float(past - passed) * 2 + 0.2f);
  } else {
    st.level = s.after.level;
    st.level_up = true;
    st.fill = st.level >= kMaxLevel ? 1.0f : s.f1 * EaseInOut(Ramp(float(t - s.tail_at), 0, float(s.done_at - s.tail_at)));
  }
  return st;
}

Palette TierPalette(int level) {
  const auto& t = TierOf(level);
  if (t.first == 20) return {0xEEF5FF, 0x86AEDD, 0x2A476E};  // Silver's own metal is grey: the card takes the ice in its gems
  return {t.light, t.mid, t.dark};
}

Palette Blend(const Palette& a, const Palette& b, float f) { return {Mix(a.light, b.light, f), Mix(a.mid, b.mid, f), Mix(a.dark, b.dark, f)}; }

ImU32 Rgba(uint32_t rgb, float a) {
  return IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, int(std::clamp(a, 0.0f, 1.0f) * 255.0f + 0.5f));
}

std::string Grouped(int v) {  // 1,240
  std::string s = std::to_string(std::max(v, 0));
  for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
  return s;
}

// The design is 1920 x 1080, centred: the badge's side and the column's.
constexpr float kBadgeX = 505, kBadgeY = 520, kBadgeR = 188, kX0 = 850, kX1 = 1640;

struct Page {
  ImDrawList* d;
  ImVec2 display;
  float s, alpha, shift;  // alpha: the content's; shift: how far it still is to the right
  float X(float x) const { return display.x * 0.5f + (x - 960) * s; }
  float Y(float y) const { return display.y * 0.5f + (y - 540) * s; }
  ImVec2 At(float x, float y) const { return ImVec2(X(x), Y(y)); }

  // Lettering standing on `y`, `size` in the design's units but never too small to read, shrunk to `room` when it is given.
  TextStyle Style(float size, uint32_t top, uint32_t bottom, float a, float align = 0, float least = 11.5f) const {
    TextStyle st;
    st.size = std::max(size * s, least);
    st.top = top, st.bottom = bottom, st.alpha = a * alpha, st.align = align, st.on_baseline = true;
    return st;
  }
  float Put(const std::string& text, float x, float y, TextStyle st, float room = 0) const {
    if (room > 0)
      if (const float w = Measure(text, st).x; w > room * s) st.size *= room * s / w, st.tracking *= room * s / w;
    return Text(d, text, ImVec2(X(x) + shift, Y(y)), st).x / s;
  }
};

// `lit`: its lights, which go with the badge.
void Backdrop(const Page& p, Palette pal, float cover, float lit, float focus, double now) {
  // Gold's light goes green on the dark: a warm metal's is taken towards amber.
  if (((pal.mid >> 16) & 0xFF) > (pal.mid & 0xFF) + 60) pal.mid = Mix(pal.mid, 0xE0701C, 0.45f), pal.dark = Mix(pal.dark, 0x6B2A06, 0.5f);
  ImDrawList* d = p.d;
  const ImVec2 ds = p.display;
  const float h = ds.y, w = ds.x, t = float(std::fmod(now, 4000.0));
  const uint32_t top = Mix(0x111824, Mix(pal.dark, 0x000000, 0.62f), 0.72f), foot = 0x040609;
  d->AddRectFilledMultiColor(ImVec2(0, 0), ds, Rgba(top, cover), Rgba(top, cover), Rgba(foot, cover), Rgba(foot, cover));
  // Wide leaning panes of light, drifting: the arena's glass.
  for (int i = 0; i < 7; ++i) {
    const float wide = h * (0.16f + 0.34f * Hash(i, 11)), run = w + wide + h * 0.5f;
    const float x = std::fmod(run * Hash(i, 12) + t * h * (0.006f + 0.010f * Hash(i, 13)), run) - wide - h * 0.45f, lean = h * 0.42f;
    const ImU32 on = Rgba(Mix(pal.mid, 0xFFFFFF, 0.35f), 0.040f * cover * (0.5f + 0.5f * Hash(i, 14))), off = Rgba(pal.mid, 0);
    GradientQuad(d, ImVec2(x + lean, 0), ImVec2(x + wide + lean, 0), ImVec2(x + wide, h), ImVec2(x, h), on, off, off, off);
  }
  // The tier's light behind the badge, wherever it stands, and a pool of it on the floor.
  const ImVec2 badge(p.X(kBadgeX + (960 - kBadgeX) * focus), p.Y(kBadgeY - 90 * focus));
  Glow(d, badge, h * (0.72f + 0.2f * focus), h * (0.62f + 0.12f * focus), pal.mid, cover * (0.10f + 0.10f * lit + 0.10f * focus * lit));
  Glow(d, ImVec2(badge.x, p.Y(830)), h * 0.46f, h * 0.045f, pal.light, cover * lit * 0.10f * (1 - focus));
  Rays(d, badge, h * (0.62f + 0.35f * focus), pal.light, cover * lit * (0.10f + 0.20f * focus), now);
  // Dust in the light.
  for (int i = 0; i < 26; ++i) {
    const float x = w * std::fmod(Hash(i, 21) + t * 0.006f * (Hash(i, 22) - 0.3f) + 1, 1.0f);
    const float y = h * std::fmod(Hash(i, 23) - t * (0.010f + 0.016f * Hash(i, 24)) + 4000, 1.0f), r = h * (0.0009f + 0.0016f * Hash(i, 25)) + 0.3f;
    d->AddCircleFilled(ImVec2(x, y), r, Rgba(pal.light, cover * (0.10f + 0.22f * Hash(i, 26)) * (0.6f + 0.4f * std::sin(t * 1.3f + float(i)))), 8);
  }
  // Darker towards the edges.
  const ImU32 on = Rgba(0x000000, 0.55f * cover), off = Rgba(0x000000, 0);
  d->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(w, h * 0.2f), on, on, off, off);
  d->AddRectFilledMultiColor(ImVec2(0, h * 0.78f), ds, off, off, on, on);
  d->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(w * 0.16f, h), on, off, off, on);
  d->AddRectFilledMultiColor(ImVec2(w * 0.84f, 0), ds, off, on, on, off);
}

// A plate in the accent with dark lettering (the scorer card's GOAL), standing with its foot at y; returns its width.
void AccentPlate(const Page& p, const std::string& text, float x, float y, const Palette& pal, float in, float sheen, float align) {
  if (in <= 0) return;
  TextStyle st = p.Style(34, 0x0B0D13, 0x0B0D13, Ramp(in, 0.4f, 0.6f));
  const float h = st.size * 1.22f, lean = h * kLean, pad = st.size * 0.5f, full = Measure(text, st).x + 2 * pad;
  const float x0 = p.X(x) + p.shift - align * full, w = full * EaseOut(in), y1 = p.Y(y), y0 = y1 - h;
  const uint32_t mid = Mix(pal.mid, pal.light, 0.45f);
  const ImU32 top = Rgba(pal.light, p.alpha), low = Rgba(mid, p.alpha);
  Glow(p.d, ImVec2(x0 + w / 2, (y0 + y1) / 2), w * 0.75f, h * 1.6f, pal.mid, 0.30f * p.alpha);
  GradientQuad(p.d, ImVec2(x0 + lean, y0), ImVec2(x0 + w + lean, y0), ImVec2(x0 + w, y1), ImVec2(x0, y1), top, top, low, low);
  for (const float side : {x0, x0 + w}) p.d->AddLine(ImVec2(side + lean, y0), ImVec2(side, y1), Rgba(Mix(pal.light, mid, 0.5f), p.alpha), 1.2f);
  Sheen(p.d, ImVec2(x0, y0), ImVec2(x0 + w, y1), lean, sheen, 0.6f * p.alpha);
  p.d->AddText(DisplayFont(), st.size, ImVec2(x0 + pad + lean * 0.5f, y0 + (h - st.size * 0.70f) / 2 - (BaselineOf(st) - st.size * 0.70f)), Rgba(0x0B0D13, st.alpha),
               text.c_str());
}

}  // namespace

LevelCardState LevelCardStateAt(const level_card::Card& card, double now) { return StateOf(StoryOf(card), StoryTime(card, now)); }

void DrawLevelCardAt(ImDrawList* d, const level_card::Card& card, double now, ImVec2 ds) {
  if (ds.x < 1 || ds.y < 1) return;
  const Story story = StoryOf(card);
  const double t = StoryTime(card, now);
  const LevelCardState st = StateOf(story, t);
  const float in = float(t - card.shown_at), out = card.closed_at ? float(now - card.closed_at) : -1;
  const float cover = Ramp(in, 0, kCover) * (out < 0 ? 1 : 1 - Ramp(out, kUncover, float(level_card::kFadeOut) - kUncover));
  const float leave = out < 0 ? 0 : Ramp(out, 0, kContentOut);
  if (cover <= 0) return;
  const auto at = [&](double when) { return float(t - when); };  // seconds since a moment of the story

  // How much of the screen the level up has: 0 the summary, 1 the badge alone in the middle.
  const float focus = story.levels ? EaseInOut(Ramp(at(story.focus_from), 0, kFocusIn)) - EaseInOut(Ramp(at(story.focus_to), 0, kFocusOut)) : 0.0f;
  const float up = story.levels ? at(story.up_at) : -1;  // since the stamp
  const Palette pal = Blend(TierPalette(st.level_up ? story.before.level : st.level), TierPalette(st.level), Ramp(up, 0, 0.12f));

  // Fits the design in; a little larger on a small screen, where it has the room and the lettering needs it.
  const float s = std::min(ds.y / 1080, ds.x / 1700) * (1.10f + 0.06f * std::clamp((900 - ds.y) / 540, 0.0f, 1.0f));
  const float enter = EaseOut(Ramp(in, 0.14f, 0.45f));
  Page p{d, ds, s, enter * (1 - leave), (1 - enter) * 46 * s - 26 * s * leave * leave};
  Backdrop(p, pal, cover, (1 - leave) * Ramp(in, 0.12f, 0.35f), focus, now);

  // --- The summary: everything right of the badge. It makes way for a level up.
  const float content = p.alpha, shift = p.shift;
  p.alpha = content * (1 - std::clamp(focus * 1.8f, 0.0f, 1.0f));
  p.shift = shift + 70 * s * focus;
  const bool blank = !story.known;                                     // no level to show yet
  const float known = card.no_start_line ? Ramp(at(card.counted_at), 0, 0.35f) : 1.0f;  // it comes up once there is one
  const int next = st.level >= kMaxLevel ? 0 : st.level == story.after.level && story.after.level_next > 0 ? story.after.level_next : XpForLevel(st.level);
  if (p.alpha > 0.003f) {
    const uint32_t soft = 0xA9B4C6, faint = 0x6C778A;
    // Header: what this is, whose it is.
    const bool plate = st.level_up;
    if (card.walkover) {
      p.Put("YOU WIN!", kX0, 262, p.Style(118, 0xFFFFFF, Mix(pal.light, 0xC4CCD8, 0.4f), 1));
      p.Put("ALL OPPONENTS HAVE LEFT THE GAME", kX0, 304, p.Style(27, soft, soft, 1));
    } else {
      TextStyle tag = p.Style(34, 0xFFFFFF, 0xDCE2EC, 1, 1);
      p.Put(card.gamertag, kX1, 304, tag, 480);
      if (!plate) {
        TextStyle eyebrow = p.Style(30, pal.light, pal.light, 1);
        eyebrow.tracking = 3 * s;
        p.Put("MATCH XP", kX0, 304, eyebrow);
      }
    }
    {  // a rule that thins out, lit in the accent where it starts
      const float y = p.Y(324), x0 = p.X(kX0) + p.shift, x1 = p.X(kX1) + p.shift, thick = std::max(2 * s, 1.0f);
      const float w = (x1 - x0) * EaseOut(Ramp(in, 0.25f, 0.5f));
      d->AddRectFilledMultiColor(ImVec2(x0, y), ImVec2(x0 + w, y + thick), Rgba(pal.light, 0.85f * p.alpha), Rgba(0xFFFFFF, 0.12f * p.alpha),
                                 Rgba(0xFFFFFF, 0.12f * p.alpha), Rgba(pal.light, 0.85f * p.alpha));
    }
    if (plate) AccentPlate(p, story.tier ? "NEW TIER" : "LEVEL UP", card.walkover ? kX1 : kX0, 310, pal, Ramp(at(story.focus_to), 0.1f, 0.4f),
                           Ramp(at(story.focus_to), 0.55f, 0.8f), card.walkover ? 1.0f : 0.0f);

    // The level, and the match's total counting up as each part reaches it.
    p.Put(blank ? "LEVEL" : "LEVEL " + std::to_string(st.level), kX0, 446, p.Style(142, 0xFFFFFF, Mix(0xB9C3D2, pal.light, 0.35f), blank ? 0.35f : known));
    float landed = 0, kick = 0;
    for (int i = 0; i < story.part_count && story.counted; ++i) {
      const float since = at(story.start) - kFirstPart - kPartEvery * float(i) - kFlight;
      landed += float(story.parts[i].xp) * EaseOut(Ramp(since, 0, 0.28f));
      if (story.parts[i].xp > 0 && since > 0) kick = std::max(kick, 1 - Ramp(since, 0, 0.3f));
    }
    const ImVec2 total(p.X(kX1) + p.shift, p.Y(446));
    if (story.counted) {
      const float a = Ramp(at(story.start), 0, 0.2f);
      TextStyle unit = p.Style(40, pal.light, pal.light, a, 1);
      const float uw = p.Put("XP", kX1, 446, unit) + 10;
      TextStyle sum = p.Style(92, 0xFFFFFF, pal.light, a, 1);
      sum.scale = 1 + 0.10f * kick * kick, sum.glow = 0.7f * kick, sum.glow_rgb = pal.mid;
      p.Put("+" + Grouped(int(std::lround(landed))), kX1 - uw, 446, sum);
    }

    // The bar: what the match adds shows ahead of the fill as the parts land.
    Bar bar;
    bar.min = ImVec2(p.X(kX0) + p.shift, p.Y(480)), bar.max = ImVec2(p.X(kX1) + p.shift, p.Y(512));
    bar.now = blank ? 0 : st.fill * (st.level_up || known >= 1 ? 1.0f : EaseOut(known));
    bar.from = st.level == story.before.level ? story.f0 : 0.0f;
    if (st.level_up) bar.to = st.level >= kMaxLevel ? 1.0f : story.f1;
    else if (story.levels && st.level > story.before.level) bar.to = 1;
    else bar.to = story.counted && next > 0 ? std::min(story.f0 + landed / float(next), story.levels ? 1.0f : std::max(story.f1, story.f0)) : bar.now;
    bar.to = std::max(bar.to, bar.now);
    if (blank) bar.from = bar.to = bar.now = 0;
    DrawBar(d, bar, pal, p.alpha, now);
    if (!story.counted && !card.gave_up)  // waiting: light runs along the empty groove
      Sheen(d, bar.min, ImVec2(bar.max.x - 32 * s * 0.36f, bar.max.y), 32 * s * 0.36f, float(std::fmod(now - card.shown_at, 1.6) / 1.2), 0.22f * p.alpha);

    if (!blank) {
      const float a = known;
      if (next > 0) {
        const int into = st.fill >= 1 ? next : st.done && story.counted ? std::max(story.after.level_xp, 0) : int(std::lround(st.fill * float(next)));
        const float w = p.Put(Grouped(into), kX0, 551, p.Style(31, 0xFFFFFF, 0xFFFFFF, a));
        p.Put(" / " + Grouped(next) + " XP", kX0 + w, 551, p.Style(31, soft, soft, a));
        if (into < next) p.Put(Grouped(next - into) + " XP TO LEVEL " + std::to_string(st.level + 1), kX1, 551, p.Style(31, soft, soft, a, 1));
      } else {
        p.Put("TOP LEVEL REACHED", kX0, 551, p.Style(31, pal.light, pal.light, a));
      }
    }

    // The parts, one after the other, each sending its light up to the total.
    if (card.gave_up && !story.counted) {
      p.Put("YOUR XP IS ON ITS WAY", kX0, 668, p.Style(50, 0xFFFFFF, 0xC4CCD8, 1));
      p.Put("The match hasn't been counted yet. Your level updates as soon as it is.", kX0, 708, p.Style(28, soft, soft, 1), kX1 - kX0);
    } else {
      const float cell = (kX1 - kX0) / 4;
      for (int i = 0; i < story.part_count; ++i) {
        const float since = story.counted ? at(story.start) - kFirstPart - kPartEvery * float(i) : -1;
        const float a = EaseOut(Ramp(since, 0, 0.26f)), x = kX0 + cell * float(i) + (i ? 30.0f : 0.0f);
        const int xp = story.parts[i].xp;
        if (i) {
          const float top = p.Y(616), foot = p.Y(706), lx = p.X(kX0 + cell * float(i)) + p.shift, lean = (foot - top) * kLean;
          d->AddLine(ImVec2(lx + lean, top), ImVec2(lx, foot), Rgba(0xFFFFFF, 0.13f * p.alpha), std::max(1.6f * s, 1.0f));
        }
        const float breath = 0.35f + 0.25f * std::sin(float(now - card.shown_at) * 3.2f - 0.7f * float(i));
        p.Put(story.parts[i].label, x, 704, p.Style(25, since > 0 ? soft : faint, since > 0 ? soft : faint, 1), cell - 34);
        if (a < 1) p.Put("--", x, 668, p.Style(52, faint, faint, breath * (1 - a)));
        if (since <= 0) continue;
        const bool worth = xp > 0;
        TextStyle value = p.Style(66, worth ? 0xFFFFFF : faint, worth ? Mix(0xFFFFFF, pal.light, 0.7f) : faint, a);
        value.scale = 1 + 0.35f * (1 - EaseBack(Ramp(since, 0, 0.3f))), value.glow = worth ? 0.8f * (1 - Ramp(since, 0.05f, 0.5f)) : 0, value.glow_rgb = pal.mid;
        const float w = p.Put(worth ? "+" + std::to_string(xp) : "0", x, 668, value);
        if (const float fly = Ramp(since, 0.04f, kFlight); worth && fly > 0 && fly < 1) {
          const ImVec2 from(p.X(x + w / 2) + p.shift, p.Y(640)), to(total.x - 120 * s, total.y - 30 * s);
          const auto point = [&](float f) {  // up first, then over
            f = std::clamp(f, 0.0f, 1.0f);
            const float e = f * f * (3 - 2 * f);
            return ImVec2(from.x + (to.x - from.x) * f * f, from.y + (to.y - from.y) * e);
          };
          for (int k = 0; k < 9; ++k) {
            const ImVec2 a0 = point(fly - 0.035f * float(k)), a1 = point(fly - 0.035f * float(k + 1));
            d->AddLine(a0, a1, Rgba(pal.light, p.alpha * 0.8f * (1 - float(k) / 9)), std::max((5 - 0.45f * float(k)) * s, 1.0f));
          }
          Glow(d, point(fly), 26 * s, 26 * s, Mix(pal.light, 0xFFFFFF, 0.5f), 0.9f * p.alpha);
        }
      }
      if (!story.counted) {
        const float x = kX0 + p.Put("COUNTING YOUR MATCH", kX0, 772, p.Style(29, soft, soft, 1)) + 16;
        for (int i = 0; i < 3; ++i) {
          const float on = std::max(0.0f, std::sin(float(now - card.shown_at) * 4.0f - 0.9f * float(i))), h = 17 * s, x0 = p.X(x + 17 * float(i)) + p.shift, y1 = p.Y(771);
          d->AddQuadFilled(ImVec2(x0 + h * kLean, y1 - h), ImVec2(x0 + 9 * s + h * kLean, y1 - h), ImVec2(x0 + 9 * s, y1), ImVec2(x0, y1),
                           Rgba(pal.light, (0.18f + 0.82f * on) * p.alpha));
        }
      }
    }

    {  // Footer: the game's own screen underneath takes the press.
      const TextStyle go = p.Style(34, 0xFFFFFF, 0xFFFFFF, 0.92f, 1);
      const float w = p.Put("CONTINUE", kX1, 846, go), r = std::max(18 * s, 8.0f), cy = p.Y(846) - go.size * 0.35f;
      const ImVec2 c(p.X(kX1 - w) + p.shift - r - 10 * s, cy);
      d->AddCircleFilled(ImVec2(c.x, c.y + 1.5f * s), r + 1.5f * s, Rgba(0x000000, 0.5f * p.alpha), 32);
      d->AddCircleFilled(c, r, Rgba(0x46A83C, p.alpha), 32);
      d->AddCircle(c, r - 1.2f * s, Rgba(0x9BE08F, 0.55f * p.alpha), 32, std::max(1.5f * s, 1.0f));
      TextStyle letter;
      letter.size = r * 1.5f, letter.alpha = p.alpha, letter.align = 0.5f, letter.on_baseline = true;
      Text(d, "A", ImVec2(c.x, c.y + letter.size * 0.35f), letter);
    }
  }

  // --- The badge, on the left; in the middle for a level up, drawn in before the stamp and slammed down by it.
  const float gone = 1 - leave;
  const ImVec2 centre(p.X(kBadgeX + (960 - kBadgeX) * focus), p.Y(kBadgeY - 90 * focus));
  const float charge = story.levels && up < 0 ? Ramp(-up, 0, kCharge) : 1.0f, winding = story.levels && up < 0 ? 1 - charge : 0.0f;
  float scale = (0.82f + 0.18f * EaseOut(Ramp(in, 0.12f, 0.5f))) * (1 + 0.24f * focus) * (1 - 0.09f * EaseInOut(winding));
  if (up >= 0) scale *= 1 + 0.75f * (1 - EaseBack(Ramp(up, 0, 0.34f)));
  const float badge_alpha = Ramp(in, 0.12f, 0.3f) * gone;
  if (winding > 0) Glow(d, centre, 330 * s * (1.1f - 0.4f * winding), 330 * s * (1.1f - 0.4f * winding), Mix(pal.light, 0xFFFFFF, 0.4f), 0.75f * winding * winding * badge_alpha);
  const float reach = (story.tier ? 560.0f : 440.0f) * s;
  Burst(d, centre, reach, pal, up, gone, 3 + st.level);
  {
    const int first = d->VtxBuffer.Size;
    level_badge::Draw(d, DisplayFont(kBadgeR * s), centre, kBadgeR * s, blank ? -1 : st.level, badge_alpha * (blank ? 0.55f : 1), now);
    Transform(d, first, centre, scale);
  }
  if (up >= 0 && up < 0.5f) Glow(d, centre, 380 * s, 380 * s, 0xFFFFFF, 0.95f * gone * (1 - EaseOut(up / 0.5f)));
  if (story.tier) Burst(d, centre, reach * 1.35f, pal, up - 0.22f, 0.8f * gone, 90 + st.level);

  // The tier's name on the badge's foot, between two short rules.
  if (const float a = content * (1 - std::clamp(focus * 2, 0.0f, 1.0f)) * (blank ? 0 : known); a > 0.003f) {
    Page q{d, ds, s, a, 0};
    TextStyle name = q.Style(40, pal.light, Mix(pal.light, pal.mid, 0.7f), 1, 0.5f);
    name.tracking = 6 * s;
    const float w = q.Put(TierOf(st.level).name, kBadgeX, 782, name) / 2 + 22, y = q.Y(768), thick = std::max(2 * s, 1.0f);
    for (const float side : {-1.0f, 1.0f}) {
      const float a0 = q.X(kBadgeX + side * w), a1 = q.X(kBadgeX + side * (w + 74));
      const ImU32 on = Rgba(pal.light, 0.7f * a), off = Rgba(pal.light, 0);
      d->AddRectFilledMultiColor(ImVec2(std::min(a0, a1), y), ImVec2(std::max(a0, a1), y + thick), side < 0 ? off : on, side < 0 ? on : off, side < 0 ? on : off,
                                 side < 0 ? off : on);
    }
  }

  // --- LEVEL UP: the lettering under the badge.
  if (up > 0 && focus > 0.003f) {
    Page q{d, ds, s, gone * std::clamp(focus * 2 - 1, 0.0f, 1.0f), 0};
    const auto stamp = [&](const std::string& text, float y, float size, uint32_t top, uint32_t low, float from, float glow, float room, float tracking = 0) {
      const float x = Ramp(up, from, 0.30f);
      TextStyle big = q.Style(size, top, low, Ramp(up, from, 0.10f), 0.5f);
      big.scale = 1 + 0.6f * (1 - EaseBack(x)), big.glow = glow, big.glow_rgb = pal.mid, big.tracking = tracking * s;
      q.Put(text, 960, y, big, room);
    };
    const std::string level = "LEVEL " + std::to_string(st.level), from = std::to_string(story.before.level);
    const uint32_t metal = Mix(pal.light, pal.mid, 0.75f);
    if (story.tier) {
      stamp("NEW TIER", 748, 44, 0xFFFFFF, 0xD5DCE8, 0.16f, 0, 700, 10);
      stamp(TierOf(st.level).name, 898, 196, 0xFFFFFF, metal, 0.34f, 1, 1500, 4);
      stamp(st.level >= kMaxLevel ? "LEVEL 100  -  THE TOP" : level, 960, 48, pal.light, pal.light, 0.62f, 0, 700, 4);
    } else {
      stamp("LEVEL UP", 858, 184, 0xFFFFFF, metal, 0.10f, 1, 1500, 2);
      stamp(from + "  >  " + std::to_string(st.level), 934, 64, pal.light, pal.light, 0.34f, 0, 700, 3);
    }
  }
  // The stamp lights the whole screen for an instant.
  if (up >= 0 && up < 0.32f) d->AddRectFilled(ImVec2(0, 0), ds, Rgba(Mix(pal.light, 0xFFFFFF, 0.6f), (story.tier ? 0.42f : 0.28f) * gone * (1 - EaseOut(up / 0.32f))));
}

void DrawLevelCard(ImGuiIO& io) {
  static uint64_t logged_serial = 0, logged_done = 0, logged_up = 0, logged_gone = 0;
  static bool was_up = false;
  [[maybe_unused]] static double shown_at = 0;  // the previews have no log
  const auto card = level_card::Current();
  if (!card) {
    if (was_up && logged_gone != logged_serial) {
      logged_gone = logged_serial;
      REXLOG_INFO("[level-card] faded out, {:.1f} s after it showed", level_card::Now() - shown_at);
    }
    was_up = false;
    return;
  }
  const double now = level_card::Now();
  DrawLevelCardAt(ImGui::GetForegroundDrawList(), *card, now, io.DisplaySize);
  was_up = true;
  shown_at = card->shown_at;

  // Logs for the rigs: shown, the XP in, the level up.
  const LevelCardState st = LevelCardStateAt(*card, now);
  [[maybe_unused]] const name_tags::OtpLine before = card->before.value_or(name_tags::OtpLine{});
  if (logged_serial != card->serial) {
    logged_serial = card->serial;
    REXLOG_INFO("[level-card] drawn: level {} {}/{} ({}x{})", before.level, before.level_xp, before.level_next, io.DisplaySize.x, io.DisplaySize.y);
  }
  if (st.level_up && logged_up != card->serial) {
    logged_up = card->serial;
    REXLOG_INFO("[level-card] level up: {} -> {}", before.level, st.level);
  }
  if (st.done && logged_done != card->serial) {
    logged_done = card->serial;
    REXLOG_INFO("[level-card] bar done: +{} XP, level {} -> {} ({}/{})",
                card->after->last_xp_game + card->after->last_xp_win + card->after->last_xp_grade + card->after->last_xp_stats, before.level,
                card->after->level, card->after->level_xp, card->after->level_next);
  }
}

}  // namespace nhl::ui
