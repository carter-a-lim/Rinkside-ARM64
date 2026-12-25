#include "online/client/ui/nhl_rank_card.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <string>

#include "online/client/ui/nhl_card_draw.h"
#include "online/client/ui/nhl_progress_kit.h"
#include "online/client/ui/nhl_rating_card.h"

namespace nhl::ui {
namespace {

using namespace progress_kit;
using scorer_backgrounds::Color;
using scorer_backgrounds::GradientQuad;
using scorer_backgrounds::Mix;

// The launcher's ranks (launcher/app/src/profile.rs, rank_index): lower bound and colour.
struct Rank {
  const char* name;
  int from;
  uint32_t color;
};
constexpr Rank kRanks[] = {{"Rookie", 0, 0xA6B8CC}, {"Prospect", 900, 0x55D08C}, {"Starter", 1100, 0x4FA8FF}, {"All-Star", 1300, 0xB77CF7}, {"Hall of Fame", 1500, 0xF0BF59}};
constexpr int kRankCount = int(std::size(kRanks));
constexpr int kPlacementGames = 5;  // matchserver.py PLACEMENT_GAMES: a revealed rank comes without the count
constexpr uint32_t kSteel = 0x9FB0C8, kLabel = 0xC3CCDA, kUp = 0x6CE38A, kDown = 0xFF6B6B;
constexpr float kLean = 0.21f;  // the scorer card's lean, across per up

int RankIndex(const std::string& name) {
  for (int i = 0; i < kRankCount; ++i)
    if (name == kRanks[i].name) return i;
  return -1;
}
int RankOf(int rating) {
  int i = kRankCount - 1;
  while (i > 0 && rating < kRanks[i].from) --i;
  return i;
}
std::string Upper(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::toupper(c)); });
  return s;
}
float Lerp(float a, float b, float x) { return a + (b - a) * x; }

enum class Kind { kResult, kPlacement, kRevealed, kPromoted, kDemoted };
Kind KindOf(const name_tags::RankedResult& r) {
  const int rank = RankIndex(r.rank), before = RankIndex(r.rank_before);
  if (rank < 0) return Kind::kPlacement;
  if (before < 0) return Kind::kRevealed;
  return rank > before ? Kind::kPromoted : rank < before ? Kind::kDemoted : Kind::kResult;
}

// The card's moments, seconds after it came up.
struct Times {
  float move, moving;  // the bar and the rating
  float turn;          // the old rank gives way to the new one
  float total;
};
constexpr float kNever = 1e6f;
Times TimesOf(Kind kind) {
  switch (kind) {
    case Kind::kPromoted: return {0.6f, 1.1f, 2.0f, 8.0f};
    case Kind::kRevealed: return {0.6f, 0.8f, 1.7f, 8.0f};
    case Kind::kDemoted: return {0.6f, 1.0f, 1.9f, 6.5f};
    default: return {0.55f, 1.1f, kNever, 5.5f};
  }
}

// Where a rating is between its rank and the next, 0..1.
float Fraction(int rank, float rating) {
  if (rank + 1 >= kRankCount) return 1;
  const float from = float(kRanks[rank].from), to = float(kRanks[rank + 1].from);
  return std::clamp((rating - from) / (to - from), 0.0f, 1.0f);
}

struct Pen {
  ImDrawList* d;
  float s;

  // Text by the foot of its capitals, made smaller until it fits `wide` pixels.
  ImVec2 Text(const std::string& str, float x, float foot, float size, float alpha, uint32_t top, uint32_t bottom, float align = 0,
              float wide = 1e9f, float tracking = 0, float glow = 0, uint32_t glow_rgb = 0) const {
    TextStyle style;
    style.size = size * s, style.top = top, style.bottom = bottom, style.alpha = alpha, style.align = align, style.tracking = tracking * s;
    style.glow = glow, style.glow_rgb = glow_rgb;
    if (const float w = Measure(str, style).x; w > wide) style.size *= wide / w, style.tracking *= wide / w;
    if (alpha <= 0) return Measure(str, style);
    style.on_baseline = true;
    return progress_kit::Text(d, str, ImVec2(x, foot), style);
  }
  // A leaning slab, x at its foot.
  void Slab(float x0, float x1, float y0, float y1, uint32_t top, uint32_t bottom, float a) const {
    const float k = (y1 - y0) * kLean;
    GradientQuad(d, ImVec2(x0 + k, y0), ImVec2(x1 + k, y0), ImVec2(x1, y1), ImVec2(x0, y1), Color(top, a), Color(top, a), Color(bottom, a), Color(bottom, a));
  }
};

// The shield of a player without a rank yet.
void Unranked(const Pen& p, ImVec2 c, float size, float alpha) {
  constexpr ImVec2 kHalf[] = {{0, -0.95f}, {0.42f, -0.82f}, {0.78f, -0.68f}, {0.76f, 0.10f}, {0.50f, 0.56f}, {0, 0.95f}};
  ImVec2 pts[10];
  const auto shape = [&](float scale) {
    int n = 0;
    for (int i = 0; i < 6; ++i) pts[n++] = ImVec2(c.x + kHalf[i].x * size * scale, c.y + kHalf[i].y * size * scale);
    for (int i = 4; i > 0; --i) pts[n++] = ImVec2(c.x - kHalf[i].x * size * scale, c.y + kHalf[i].y * size * scale);
  };
  const auto fill = [&](float scale, uint32_t rgb) {
    shape(scale);
    p.d->AddConvexPolyFilled(pts, 10, Color(rgb, alpha));
  };
  fill(0.50f, 0x05070C), fill(0.475f, 0xB9C3D2), fill(0.44f, 0x6A7485), fill(0.405f, 0x10141D), fill(0.385f, 0x1C2330);
  const float q = size * 0.62f / p.s;
  p.Text("?", c.x, c.y + size * 0.62f * 0.30f, q, alpha, 0xFFFFFF, 0x8E9AAE, 0.5f);
}

void Icon(const Pen& p, int rank, ImVec2 c, float size, float alpha) {
  if (alpha <= 0) return;
  if (rank < 0) Unranked(p, c, size, alpha);
  else DrawRankIcon(p.d, rank, c, size, alpha);
}

}  // namespace

const char* RankCardKind(const name_tags::RankedResult& r) {
  switch (KindOf(r)) {
    case Kind::kPlacement: return "placement";
    case Kind::kRevealed: return "revealed";
    case Kind::kPromoted: return "promoted";
    case Kind::kDemoted: return "demoted";
    default: return "result";
  }
}

float RankCardSeconds(const name_tags::RankedResult& r) { return TimesOf(KindOf(r)).total; }

name_tags::RankedResult TestRankedResult(const char* line) {
  name_tags::RankedResult r;
  int forfeit = 0, played = 0, required = 0;
  r.rating = 1186, r.change = 18;
  if (line) std::sscanf(line, "%d,%d,%d,%d,%d", &r.rating, &r.change, &played, &required, &forfeit);
  const bool placing = played < required;
  const int rank = RankOf(r.rating);
  r.match_id = "test";
  r.rank = placing ? "Unranked" : kRanks[rank].name;
  r.rank_before = required > 0 ? "Unranked" : kRanks[RankOf(r.rating - r.change)].name;
  r.promoted = !placing && (required > 0 || r.rating - r.change < kRanks[rank].from);
  r.forfeit = forfeit != 0;
  if (placing) r.placement_played = played, r.placement_required = required;
  else if (rank + 1 < kRankCount) r.next_rank = kRanks[rank + 1].name, r.to_next = kRanks[rank + 1].from - r.rating;
  return r;
}

void DrawRankCard(ImDrawList* draw, const name_tags::RankedResult& r, float t, ImVec2 display) {
  const Kind kind = KindOf(r);
  const Times at = TimesOf(kind);
  if (t < 0 || t >= at.total) return;
  const int rank = RankIndex(r.rank), before = kind == Kind::kPlacement ? -1 : RankIndex(r.rank_before);
  const bool big = kind == Kind::kPromoted || kind == Kind::kRevealed;
  const float s = std::clamp(std::min(display.y / 1080.0f, display.x / 1000.0f), 0.42f, 3.0f);
  const Pen p{draw, s};

  // The plate runs out from the icon and back into it; what stands on it comes as it passes, and goes first.
  const float out = Ramp(t, at.total - kRankCardExit, kRankCardExit);
  const float open = EaseOut(Ramp(t, 0.04f, 0.42f)) * (1 - EaseInOut(Ramp(out, 0.15f, 0.65f)));
  const float alpha = std::min(Ramp(t, 0, 0.12f), 1 - Ramp(out, 0.6f, 0.4f));
  const float left_alpha = alpha * Ramp(open, 0.6f, 0.35f) * (1 - Ramp(out, 0, 0.35f)), right_alpha = alpha * Ramp(open, 0.9f, 0.1f) * (1 - Ramp(out, 0, 0.3f));
  const float since = t - at.turn;                                    // after the old rank gave way
  const float turned = kind == Kind::kDemoted ? EaseInOut(Ramp(since, 0, 0.4f)) : since >= 0 ? 1.0f : 0.0f;
  const float grow = big ? EaseInOut(Ramp(since, -0.18f, 0.42f)) : 0;  // from the result's plate to the promotion's
  const float moved = EaseInOut(Ramp(t, at.move, at.moving));
  const int now = turned >= 0.5f ? rank : before;
  const Palette palette = PaletteOf(now < 0 ? kSteel : kRanks[now].color);

  // The plate, hanging from the same line at the top as it grows; a stamp shakes it.
  const float w = Lerp(700, 940, grow) * s, h = Lerp(100, 196, grow) * s;
  const float shake = big && since > 0 && since < 0.3f ? std::sin(since * 62) * 5 * s * (1 - since / 0.3f) : 0;
  const float lean = h * kLean;
  const ImVec2 a((display.x - w - lean) / 2, 66 * s + shake), b(a.x + w, a.y + h);  // when open
  const ImVec2 eye(a.x + Lerp(84, 138, grow) * s, a.y + h / 2);
  const float icon = Lerp(140, 262, grow) * s;

  const ImVec2 edge(a.x + Lerp(eye.x - a.x + icon * 0.2f, w, open), b.y);   // now

  // Light behind it all: the rank's colour, and shafts turning while a new rank stands.
  if (big && since > 0) {
    const float lit = Ramp(since, 0, 0.25f) * alpha;
    Glow(draw, eye, std::min(260 * s, eye.x), std::min(180 * s, eye.y), palette.mid, 0.55f * lit);
  }

  // The tab standing on the plate: what this is, as the scorer card says GOAL.
  {
    const std::string label = kind == Kind::kDemoted && turned >= 0.5f ? "RANK DOWN" : !r.forfeit ? "RANKED RESULT" : r.change > 0 ? "WON BY FORFEIT" : r.change < 0 ? "LOST BY FORFEIT" : "FORFEIT";
    const float y0 = a.y - 25 * s, x0 = a.x + Lerp(150, 262, grow) * s;
    TextStyle style;
    const float size = std::max(20.0f, 9.5f / s);
    style.size = size * s, style.tracking = 1.2f * s;
    const float x1 = x0 + 18 * s + Measure(label, style).x + 14 * s;
    p.Slab(x0, x1, y0, a.y, 0x2A3040, 0x0C0F16, 0.97f * left_alpha);
    p.Slab(x0, x0 + 6 * s, y0, a.y, palette.light, palette.mid, left_alpha);
    p.Text(label, x0 + 18 * s, a.y - 7 * s, size, left_alpha, 0xFFFFFF, 0xC8D0DE, 0, 1e9f, 1.2f);
  }
  Plate(draw, a, edge, lean, palette, alpha);
  // Under the lettering and the icon: the flash of a new rank, shafts of light turning on the metal while a new rank stands, a sheen as the plate opens and after.
  if (big && since > 0) {
    // White going to the rank's colour as it dies, so it never turns grey over the dark metal.
    if (const float flash = 1 - Ramp(since, 0, 0.4f); flash > 0)
      p.Slab(a.x, edge.x, a.y, b.y, Mix(palette.mid, 0xFFFFFF, flash * flash), Mix(palette.mid, palette.light, flash), 0.95f * flash * flash * alpha);
    draw->PushClipRect(ImVec2(a.x + lean, a.y), ImVec2(std::max(edge.x, a.x + lean), b.y), true);
    Rays(draw, eye, 460 * s, palette.light, 0.42f * Ramp(since, 0.1f, 0.4f) * alpha, t);
    draw->PopClipRect();
    Sheen(draw, a, edge, lean, Ramp(since, 0.75f, 1.0f), 0.5f * alpha);
    Sheen(draw, a, edge, lean, Ramp(since, 3.2f, 1.1f), 0.35f * alpha);
  }
  Sheen(draw, a, edge, lean, Ramp(t, 0.2f, 0.8f), (kind == Kind::kDemoted ? 0.3f : 0.6f) * alpha);

  // --- The rating on the right: counts to its new value, how it changed under it.
  const float right = b.x - Lerp(30, 40, grow) * s, block = Lerp(128, 156, grow) * s;
  const float rail = right - block;  // a hairline between it and the rank
  GradientQuad(draw, ImVec2(rail + lean * 0.35f, a.y + h * 0.16f), ImVec2(rail + lean * 0.35f + 1.5f * s, a.y + h * 0.16f), ImVec2(rail - lean * 0.35f + 1.5f * s, b.y - h * 0.16f),
               ImVec2(rail - lean * 0.35f, b.y - h * 0.16f), Color(0xFFFFFF, 0.05f * right_alpha), Color(0xFFFFFF, 0.05f * right_alpha), Color(0xFFFFFF, 0.28f * right_alpha), Color(0xFFFFFF, 0.28f * right_alpha));
  {
    const int shown = int(std::lround(float(r.rating) - float(r.change) * (1 - moved)));
    p.Text(std::to_string(shown), right, a.y + Lerp(58, 108, grow) * s, Lerp(70, 88, grow), right_alpha, 0xFFFFFF, 0xC3CCDA, 1);
    const float foot = a.y + Lerp(86, 146, grow) * s, size = Lerp(28, 34, grow), seen = Ramp(t, at.move, 0.25f) * right_alpha;
    if (r.change == 0) {
      p.Text("NO CHANGE", right, foot, size * 0.8f, seen, kLabel, kLabel, 1);
    } else {
      const uint32_t col = r.change > 0 ? kUp : kDown;
      const float wide = p.Text(std::to_string(std::abs(r.change)), right, foot, size, seen, col, col, 1).x;
      const float u = size * 0.24f * s, cx = right - wide - u - 7 * s, cy = foot - size * 0.30f * s, up = r.change > 0 ? 1.0f : -1.0f;
      const ImVec2 tip(cx, cy - u * up), l(cx - u, cy + u * 0.8f * up), m(cx + u, cy + u * 0.8f * up);
      if (up > 0) draw->AddTriangleFilled(tip, m, l, Color(col, seen));
      else draw->AddTriangleFilled(tip, l, m, Color(col, seen));
    }
  }

  // --- The rank's side: its name, the bar to the next one, how far that is.
  const auto side = [&](int of, bool after, float fade) {
    if (fade <= 0.01f) return;
    const bool large = after && big;
    const float x = a.x + (large ? 268 : 168) * s, end = rail - (large ? 34 : 24) * s, top = large ? a.y : a.y + (h - 100 * s) / 2;
    const uint32_t color = of < 0 ? kSteel : kRanks[of].color;
    const Palette metal = PaletteOf(color);
    const float bar_y = top + (large ? 144 : 58) * s, bar_h = (large ? 11 : 10) * s, foot = bar_y + (large ? 35 : 30) * s, label = std::max(large ? 24.0f : 21.0f, 10 / s);
    const auto lean_in = [&](float y) { return x + (foot - y) * kLean; };  // the lines start along the plate's own slant
    if (large) {
      const float word = EaseOut(Ramp(since, 0.12f, 0.35f)), name = EaseOut(Ramp(since, 0.2f, 0.35f));
      p.Text(kind == Kind::kPromoted ? "PROMOTED" : "RANK REVEALED", lean_in(top + 46 * s) + (1 - word) * 40 * s, top + 46 * s, 36, fade * word, metal.light, color, 0, end - x - 28 * s, 5);
      p.Text(Upper(kRanks[of].name), lean_in(top + 122 * s) + (1 - name) * 70 * s, top + 122 * s, 116, fade * name, 0xFFFFFF, metal.light, 0, end - x - 12 * s, 0, 0.55f, color);
      fade *= Ramp(since, 0.3f, 0.3f);
    } else if (of >= 0) {
      p.Text(Upper(kRanks[of].name), lean_in(top + 43 * s), top + 43 * s, 50, fade, 0xFFFFFF, metal.light, 0, end - x - 9 * s);
    } else {
      p.Text(kind == Kind::kRevealed ? "PLACEMENT COMPLETE" : "PLACEMENT", lean_in(top + 43 * s), top + 43 * s, 50, fade, 0xFFFFFF, 0xB8C4D6, 0, end - x - 9 * s);
    }

    if (of < 0) {
      // Placing: a light a game, this one's coming on.
      const int required = std::clamp(kind == Kind::kRevealed ? kPlacementGames : r.placement_required, 0, 10);
      const int played = kind == Kind::kRevealed ? required : std::min(r.placement_played, required);
      const float gap = 7 * s, each = required ? (end - x - gap * float(required - 1)) / float(required) : 0;
      for (int i = 0; i < required; ++i) {
        const float x0 = x + (each + gap) * float(i), lit = i < played - 1 ? 1.0f : i == played - 1 ? EaseOut(Ramp(t, at.move, 0.35f)) : 0.0f;
        p.Slab(x0, x0 + each, bar_y, bar_y + bar_h, 0x343B49, 0x232936, fade);
        if (lit > 0) p.Slab(x0, x0 + each * lit, bar_y, bar_y + bar_h, 0xFFFFFF, kSteel, fade);
        if (i == played - 1) Glow(draw, ImVec2(x0 + each / 2, bar_y + bar_h / 2), each * 0.7f, 22 * s, 0xFFFFFF, 0.5f * fade * lit * (1 - Ramp(t, at.move + 0.2f, 0.9f)));
      }
      const int left = required - played;
      const std::string next = kind == Kind::kRevealed || (required && left <= 0) ? "REVEALING YOUR RANK"
                               : !required ? "RANK REVEALED AFTER PLACEMENT"
                               : "RANK REVEALED IN " + std::to_string(left) + (left == 1 ? " GAME" : " GAMES");
      p.Text(next, x, foot, label, fade, kLabel, kLabel, 0, required ? (end - x) * 0.75f : end - x, 0.6f);
      if (required) p.Text(std::to_string(played) + " / " + std::to_string(required), end, foot, label, fade, 0xFFFFFF, 0xFFFFFF, 1);
      return;
    }

    const bool highest = of + 1 >= kRankCount;
    const float old_rating = float(r.rating - r.change), rating = float(r.rating);
    Bar bar;
    bar.min = ImVec2(x, bar_y), bar.max = ImVec2(end - (highest ? 0 : 40 * s), bar_y + bar_h);
    if (highest) {
      bar.from = bar.to = bar.now = 1;
    } else if (kind == Kind::kPromoted && !after) {
      bar.from = Fraction(of, old_rating), bar.to = 1, bar.now = Lerp(bar.from, 1, moved);
    } else if (kind == Kind::kDemoted && !after) {
      bar.from = Fraction(of, old_rating), bar.to = 0, bar.now = Lerp(bar.from, 0, moved);
    } else if (after) {
      // A new rank's bar starts where the climb came in: empty; a lower one's just stands.
      bar.to = Fraction(of, rating), bar.from = big ? 0 : bar.to;
      bar.now = Lerp(bar.from, bar.to, EaseInOut(Ramp(since, 0.6f, 0.8f)));
    } else {
      bar.from = Fraction(of, old_rating), bar.to = Fraction(of, rating), bar.now = Lerp(bar.from, bar.to, moved);
    }
    DrawBar(draw, bar, metal, fade, t);
    if (highest) {
      p.Text("TOP RANK", x, foot, label, fade, metal.light, color, 0, end - x, 1.2f);
      return;
    }
    // The next rank waits at the bar's end.
    const float reached = Ramp(bar.now, 0.9f, 0.1f);
    DrawRankIcon(draw, of + 1, ImVec2(end - 14 * s, bar_y + bar_h / 2 + 4 * s), (40 + 8 * reached) * s, fade * (0.75f + 0.25f * reached));
    const float shown = std::round(old_rating + float(r.change) * moved);
    const int short_of = after && big && r.to_next ? *r.to_next : std::max(0, int(float(kRanks[of + 1].from) - (after ? rating : shown)));
    if (kind == Kind::kPromoted && !after && short_of == 0) {
      p.Text(Upper(kRanks[of + 1].name) + " REACHED", x, foot, label, fade, 0xFFFFFF, 0xFFFFFF, 0, end - x - 50 * s, 0.6f);
      return;
    }
    const std::string number = std::to_string(short_of);
    const float wide = p.Text(number, x, foot, label, fade, 0xFFFFFF, 0xFFFFFF, 0).x;
    p.Text("TO " + Upper(kRanks[of + 1].name), x + wide + 6 * s, foot, label, fade, kLabel, kLabel, 0, end - x - wide - 50 * s, 0.6f);
  };
  if (at.turn == kNever) {
    side(rank, false, left_alpha);
  } else if (kind == Kind::kDemoted) {
    // One goes, then the other comes: two names are never on top of each other.
    side(before, false, left_alpha * (1 - Ramp(since, 0, 0.2f)));
    side(rank, true, left_alpha * Ramp(since, 0.2f, 0.2f));
  } else {
    side(before, false, left_alpha * (1 - Ramp(since, -0.2f, 0.18f)));
    side(rank, true, since > 0 ? left_alpha : 0);
  }

  // --- The icon, standing proud of the plate.
  Glow(draw, eye, icon * 0.62f, icon * 0.62f, palette.mid, 0.35f * alpha);
  if (big) {
    // The old one trembles as the new rank comes, and is gone in a flash; the new one is stamped on.
    if (since < 0) {
      const float strain = Ramp(since, -0.5f, 0.5f);
      const ImVec2 c(eye.x + std::sin(t * 71) * 2.5f * s * strain, eye.y + std::sin(t * 53) * 1.5f * s * strain);
      Icon(p, before, c, icon * (1 + 0.08f * strain), alpha);
      Glow(draw, eye, icon * 0.7f, icon * 0.7f, 0xFFFFFF, 0.75f * strain * strain * alpha);
    } else {
      Icon(p, rank, eye, icon * Lerp(1.55f, 1, EaseBack(Ramp(since, 0, 0.32f))), alpha * Ramp(since, 0, 0.06f));
      Glow(draw, eye, icon * 0.9f, std::min(icon * 0.9f, eye.y), 0xFFFFFF, 0.9f * alpha * (1 - EaseOut(Ramp(since, 0, 0.55f))));
    }
  } else if (kind == Kind::kDemoted) {
    Icon(p, before, eye, icon, alpha * (1 - Ramp(since, 0, 0.2f)));
    Icon(p, rank, eye, icon, alpha * Ramp(since, 0.2f, 0.2f));
  } else {
    Icon(p, rank, eye, icon * Lerp(0.85f, 1, EaseBack(Ramp(t, 0.05f, 0.4f))), alpha);
  }

  if (big && since > 0) {
    Burst(draw, eye, 200 * s, palette, since - 0.05f, alpha, 7);
  }
}

}  // namespace nhl::ui
