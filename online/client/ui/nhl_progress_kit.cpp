#include "online/client/ui/nhl_progress_kit.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <initializer_list>

#include "online/client/ui/nhl_card_draw.h"
#include "shared/renderer/core/rinkside_style.h"

namespace nhl::ui::progress_kit {
namespace {

using scorer_backgrounds::GradientQuad;
using scorer_backgrounds::Hash;
using scorer_backgrounds::Mix;

constexpr float kPi = 3.14159265f;
constexpr uint32_t kInk = 0x07090E;  // the scorer card's black
constexpr uint32_t kLost = 0xE5484D;

ImU32 Rgba(uint32_t rgb, float a) {
  return IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, int(std::clamp(a, 0.0f, 1.0f) * 255.0f + 0.5f));
}

float Smooth(float x) {
  x = std::clamp(x, 0.0f, 1.0f);
  return x * x * (3 - 2 * x);
}

// A convex shape with clean edges, its colour running down it (ImGui's fill anti-aliases one colour only: the vertices are
// recoloured by height afterwards, their own alpha kept).
void Shape(ImDrawList* d, std::initializer_list<ImVec2> points, uint32_t top, uint32_t bottom, float a, float b) {
  if (a <= 0 && b <= 0) return;
  float y0 = FLT_MAX, y1 = -FLT_MAX;
  for (const ImVec2& p : points) y0 = std::min(y0, p.y), y1 = std::max(y1, p.y);
  const int first = d->VtxBuffer.Size;
  d->AddConvexPolyFilled(points.begin(), int(points.size()), IM_COL32_WHITE);
  for (int i = first; i < d->VtxBuffer.Size; ++i) {
    ImDrawVert& v = d->VtxBuffer[i];
    const float f = std::clamp((v.pos.y - y0) / std::max(y1 - y0, 1e-3f), 0.0f, 1.0f);
    const float own = float((v.col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
    v.col = Rgba(Mix(top, bottom, f), own * (a + (b - a) * f));
  }
}

// The part x0..x1 (at the foot) of a strip leaning by `lean` over y0..y1.
void Slant(ImDrawList* d, float x0, float x1, float y0, float y1, float lean, uint32_t top, uint32_t bottom, float a, float b) {
  if (x1 - x0 < 0.25f) return;
  Shape(d, {{x0 + lean, y0}, {x1 + lean, y0}, {x1, y1}, {x0, y1}}, top, bottom, a, b);
}

// The same with its light running across: `a` at the left end, `b` at the right.
void SlantAcross(ImDrawList* d, float x0, float x1, float y0, float y1, float lean, ImU32 a, ImU32 b) {
  if (x1 - x0 < 0.25f) return;
  GradientQuad(d, ImVec2(x0 + lean, y0), ImVec2(x1 + lean, y0), ImVec2(x1, y1), ImVec2(x0, y1), a, b, b, a);
}

const char* Next(const char* s) {  // the next UTF-8 letter
  ++s;
  while ((*s & 0xC0) == 0x80) ++s;
  return s;
}

ImFont* FontOf(const TextStyle& st) {
  if (st.font && st.font != rinkside::GetFonts().display) return st.font;
  return DisplayFont(st.size);
}

float Ascent(ImFont* font, float size) {
  ImFontBaked* baked = font->GetFontBaked(size);
  return baked && baked->Size > 0 ? baked->Ascent * size / baked->Size : size * 0.8f;
}

}  // namespace

Palette PaletteOf(uint32_t accent) { return {Mix(accent, 0xFFFFFF, 0.55f), accent, Mix(accent, kInk, 0.62f)}; }

float Ramp(float t, float start, float length) {
  return length <= 0 ? (t >= start ? 1.0f : 0.0f) : std::clamp((t - start) / length, 0.0f, 1.0f);
}
float EaseOut(float x) {
  x = 1 - std::clamp(x, 0.0f, 1.0f);
  return 1 - x * x * x;
}
float EaseInOut(float x) {
  x = std::clamp(x, 0.0f, 1.0f);
  return x < 0.5f ? 4 * x * x * x : 1 - std::pow(2 - 2 * x, 3.0f) / 2;
}
float EaseBack(float x) {
  x = std::clamp(x, 0.0f, 1.0f) - 1;
  return 1 + 2.4f * x * x * x + 1.4f * x * x;
}

ImFont* DisplayFont() {
  const auto& f = rinkside::GetFonts();
  return f.display ? f.display : f.bold ? f.bold : ImGui::GetFont();
}
ImFont* DisplayFont(float size) {  // the big lettering has its own bake (88 pixels): the 44 pixel one goes soft past that
  const auto& f = rinkside::GetFonts();
  return size > 46 && f.display_large ? f.display_large : DisplayFont();
}
ImFont* LabelFont() {
  const auto& f = rinkside::GetFonts();
  return f.bold ? f.bold : ImGui::GetFont();
}

ImVec2 Measure(const std::string& text, const TextStyle& st) {
  ImVec2 size = FontOf(st)->CalcTextSizeA(st.size, FLT_MAX, 0, text.c_str());
  int letters = 0;
  for (const char* c = text.c_str(); *c; c = Next(c)) ++letters;
  size.x += st.tracking * float(std::max(letters - 1, 0));
  return ImVec2(size.x * st.scale, size.y * st.scale);
}

float BaselineOf(const TextStyle& st) { return Ascent(FontOf(st), st.size) * st.scale; }

ImVec2 Text(ImDrawList* d, const std::string& text, ImVec2 at, const TextStyle& st) {
  ImFont* font = FontOf(st);
  const ImVec2 drawn = Measure(text, st);
  if (st.alpha <= 0.003f || text.empty()) return drawn;
  const float width = drawn.x / st.scale, ascent = Ascent(font, st.size), cap = st.size * 0.62f;
  // Laid out at its own size, then scaled about `at`: a stamp moves smoothly, where letters are put on whole pixels.
  const ImVec2 origin(at.x - width * st.align, st.on_baseline ? at.y - ascent : at.y);
  const auto lay = [&](float dx, float dy, uint32_t top, uint32_t bottom, float alpha) {
    const int first = d->VtxBuffer.Size;
    const ImVec2 from(origin.x + dx, origin.y + dy);
    if (st.tracking == 0) {
      d->AddText(font, st.size, from, IM_COL32_WHITE, text.c_str());
    } else {
      float x = from.x;
      for (const char* c = text.c_str(); *c;) {
        const char* end = Next(c);
        d->AddText(font, st.size, ImVec2(x, from.y), IM_COL32_WHITE, c, end);
        x += font->CalcTextSizeA(st.size, FLT_MAX, 0, c, end).x + st.tracking;
        c = end;
      }
    }
    for (int i = first; i < d->VtxBuffer.Size; ++i) {
      ImDrawVert& v = d->VtxBuffer[i];
      v.col = Rgba(top == bottom ? top : Mix(top, bottom, std::clamp((v.pos.y - (from.y + ascent - cap)) / cap, 0.0f, 1.0f)), alpha);
    }
    if (st.scale != 1) Transform(d, first, at, st.scale);
  };
  if (st.glow > 0) {
    const float reach = std::clamp(st.size * 0.11f, 2.0f, 16.0f);
    const struct {
      float radius, alpha;
      int copies;
    } rings[] = {{1.0f, 0.040f, 14}, {0.62f, 0.060f, 10}, {0.28f, 0.085f, 8}};
    for (const auto& [radius, alpha, copies] : rings)
      for (int i = 0; i < copies; ++i) {
        const float turn = 2 * kPi * (float(i) + 0.5f) / float(copies);
        lay(std::cos(turn) * radius * reach, std::sin(turn) * radius * reach, st.glow_rgb, st.glow_rgb, alpha * st.glow * st.alpha);
      }
  }
  const float drop = std::max(st.size * 0.035f, 1.0f);
  lay(drop * 0.5f, drop, 0x000000, 0x000000, (0.55f - 0.35f * std::min(st.glow, 1.0f)) * st.alpha);
  lay(0, 0, st.top, st.bottom, st.alpha);
  return drawn;
}

void Transform(ImDrawList* d, int first_vertex, ImVec2 pivot, float scale, float alpha, float whiten) {
  for (int i = first_vertex; i < d->VtxBuffer.Size; ++i) {
    ImDrawVert& v = d->VtxBuffer[i];
    v.pos = ImVec2(pivot.x + (v.pos.x - pivot.x) * scale, pivot.y + (v.pos.y - pivot.y) * scale);
    if (alpha != 1 || whiten > 0) {
      const uint32_t rgb = ((v.col >> IM_COL32_R_SHIFT) & 0xFF) << 16 | ((v.col >> IM_COL32_G_SHIFT) & 0xFF) << 8 | ((v.col >> IM_COL32_B_SHIFT) & 0xFF);
      v.col = Rgba(whiten > 0 ? Mix(rgb, 0xFFFFFF, whiten) : rgb, float((v.col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f * alpha);
    }
  }
}

void Glow(ImDrawList* d, ImVec2 c, float rx, float ry, uint32_t rgb, float alpha) {
  if (alpha <= 0.002f) return;
  constexpr int kSides = 40, kRings = 7;
  const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
  d->PrimReserve(kSides * 3 + (kRings - 1) * kSides * 6, 1 + kRings * kSides);
  const unsigned base = d->_VtxCurrentIdx;
  d->PrimWriteVtx(c, uv, Rgba(rgb, alpha));
  for (int r = 1; r <= kRings; ++r) {
    const float f = float(r) / kRings, fall = (1 - f * f) * (1 - f * f) * (1 - f * 0.45f);  // flat at the rim: no visible edge
    const ImU32 col = Rgba(rgb, alpha * fall);
    for (int i = 0; i < kSides; ++i) {
      const float a = 2 * kPi * float(i) / kSides;
      d->PrimWriteVtx(ImVec2(c.x + std::cos(a) * rx * f, c.y + std::sin(a) * ry * f), uv, col);
    }
  }
  const auto at = [&](int r, int i) { return ImDrawIdx(base + 1 + unsigned((r - 1) * kSides + i % kSides)); };
  for (int i = 0; i < kSides; ++i) {
    d->PrimWriteIdx(ImDrawIdx(base));
    d->PrimWriteIdx(at(1, i));
    d->PrimWriteIdx(at(1, i + 1));
    for (int r = 1; r < kRings; ++r)
      for (const ImDrawIdx k : {at(r, i), at(r + 1, i), at(r + 1, i + 1), at(r, i), at(r + 1, i + 1), at(r, i + 1)}) d->PrimWriteIdx(k);
  }
}

void Rays(ImDrawList* d, ImVec2 c, float radius, uint32_t rgb, float alpha, double t) {
  if (alpha <= 0.002f) return;
  const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
  const auto layer = [&](int count, float speed, float strength, int salt) {
    for (int i = 0; i < count; ++i) {
      const float mid = 2 * kPi * (float(i) + 0.55f * Hash(i, salt)) / float(count) + float(std::fmod(t * speed, 2.0 * kPi));
      const float half = 0.035f + 0.085f * Hash(i, salt + 1), reach = radius * (0.62f + 0.38f * Hash(i, salt + 2));
      const float a = alpha * strength * (0.45f + 0.55f * Hash(i, salt + 3)) * (0.8f + 0.2f * float(std::sin(t * 0.9 + i * 2.1)));
      const auto point = [&](float turn, float r) { return ImVec2(c.x + std::cos(mid + turn) * r, c.y + std::sin(mid + turn) * r); };
      // Lit along its middle, clear at both sides and at its end.
      d->PrimReserve(12, 5);
      const ImDrawIdx b = ImDrawIdx(d->_VtxCurrentIdx);
      for (const int k : {0, 1, 2, 0, 2, 3, 2, 1, 4, 2, 4, 3}) d->PrimWriteIdx(ImDrawIdx(b + k));
      d->PrimWriteVtx(c, uv, Rgba(rgb, a));
      d->PrimWriteVtx(point(-half, reach * 0.55f), uv, Rgba(rgb, 0));
      d->PrimWriteVtx(point(0, reach * 0.55f), uv, Rgba(rgb, a * 0.5f));
      d->PrimWriteVtx(point(half, reach * 0.55f), uv, Rgba(rgb, 0));
      d->PrimWriteVtx(point(0, reach), uv, Rgba(rgb, 0));
    }
  };
  layer(11, 0.05f, 0.75f, 41);
  layer(8, -0.035f, 0.55f, 77);
}

void Plate(ImDrawList* d, ImVec2 a, ImVec2 b, float lean, const Palette& pal, float alpha) {
  if (alpha <= 0.002f) return;
  const float h = b.y - a.y, w = b.x - a.x, line = std::max(1.0f, h * 0.012f);
  for (int i = 4; i >= 1; --i) {  // a soft shadow under it
    const float g = float(i) * std::max(h * 0.02f, 1.0f);
    Slant(d, a.x - g, b.x + g, a.y - g + h * 0.02f, b.y + g + h * 0.03f, lean, 0x000000, 0x000000, 0.10f * alpha, 0.10f * alpha);
  }
  // Dark metal, a breath of the palette in it, lighter where the light falls at the top.
  Slant(d, a.x, b.x, a.y, b.y, lean, Mix(0x232A38, pal.mid, 0.10f), Mix(0x0A0D14, pal.dark, 0.12f), 0.97f * alpha, 0.97f * alpha);
  for (int i = 1; i < 14; ++i) {  // brushed
    const float f = float(i) / 14, y = a.y + h * f, x = a.x + lean * (1 - f), from = w * 0.35f * Hash(i, 5), to = w * (0.6f + 0.4f * Hash(i, 6));
    d->AddRectFilledMultiColor(ImVec2(x + from, y), ImVec2(x + to, y + line), Rgba(0xFFFFFF, 0), Rgba(0xFFFFFF, 0.028f * alpha),
                               Rgba(0xFFFFFF, 0.028f * alpha), Rgba(0xFFFFFF, 0));
  }
  Slant(d, a.x + lean * 0.55f, b.x + lean * 0.55f, a.y, a.y + h * 0.45f, lean * 0.45f, 0xFFFFFF, 0xFFFFFF, 0.055f * alpha, 0);
  // The bevel: lit along the top and the left, dark along the foot and the right.
  const float e = std::max(h * 0.016f, 1.4f), k = lean * e / std::max(h, 1.0f);
  Slant(d, a.x + lean - k, (a.x + b.x) / 2 + lean, a.y, a.y + e, k, pal.light, pal.mid, alpha, alpha);
  SlantAcross(d, (a.x + b.x) / 2 + lean - k, b.x + lean - k, a.y, a.y + e, k, Rgba(pal.mid, alpha), Rgba(pal.dark, alpha));
  Slant(d, a.x, b.x, b.y - e, b.y, k, pal.dark, Mix(pal.dark, 0x000000, 0.4f), alpha, alpha);
  Slant(d, a.x, a.x + e, a.y, b.y, lean, pal.light, pal.mid, alpha, alpha);
  Slant(d, b.x - e, b.x, a.y, b.y, lean, pal.mid, pal.dark, 0.8f * alpha, 0.8f * alpha);
}

void Sheen(ImDrawList* d, ImVec2 a, ImVec2 b, float lean, float x, float alpha) {
  if (x <= 0 || x >= 1 || alpha <= 0) return;
  const float h = b.y - a.y, w = b.x - a.x, r = std::min(std::max(h * 0.5f, w * 0.05f), w * 0.3f);
  const float mid = a.x - r + (w + 2 * r) * x, on = alpha * std::sin(x * kPi);
  const auto light = [&](float at) { return Rgba(0xFFFFFF, on * std::max(0.0f, 1 - std::fabs(at - mid) / r)); };
  const float x0 = std::clamp(mid - r, a.x, b.x), xm = std::clamp(mid, a.x, b.x), x1 = std::clamp(mid + r, a.x, b.x);
  SlantAcross(d, x0, xm, a.y, b.y, lean, light(x0), light(xm));
  SlantAcross(d, xm, x1, a.y, b.y, lean, light(xm), light(x1));
}

void Burst(ImDrawList* d, ImVec2 c, float radius, const Palette& pal, float t, float alpha, int seed) {
  constexpr float kLife = 1.5f;
  if (t < 0 || t >= kLife || alpha <= 0) return;
  // The flash at its heart.
  Glow(d, c, radius * 0.95f, radius * 0.95f, Mix(pal.light, 0xFFFFFF, 0.5f), alpha * 0.8f * (1 - Smooth(t / 0.4f)));
  // The shock ring, running out and thinning.
  if (const float f = t / 0.75f; f < 1) {
    constexpr int kSides = 64;
    const float r = radius * (0.25f + 0.95f * EaseOut(f)), wide = radius * 0.13f * (1 - f) + 1, a = alpha * 0.8f * (1 - f) * (1 - f);
    const ImU32 off = Rgba(pal.light, 0), on = Rgba(Mix(pal.light, 0xFFFFFF, 0.4f), a);
    for (int i = 0; i < kSides; ++i) {
      const float a0 = 2 * kPi * float(i) / kSides, a1 = 2 * kPi * float(i + 1) / kSides;
      const auto at = [&](float turn, float rad) { return ImVec2(c.x + std::cos(turn) * rad, c.y + std::sin(turn) * rad); };
      GradientQuad(d, at(a0, r - wide), at(a0, r), at(a1, r), at(a1, r - wide), off, on, on, off);
      GradientQuad(d, at(a0, r), at(a0, r + wide * 0.3f), at(a1, r + wide * 0.3f), at(a1, r), on, off, off, on);
    }
  }
  // Sparks: thrown out hard, slowed by the air, falling a little as they die.
  for (int i = 0; i < 54; ++i) {
    const float life = kLife * (0.5f + 0.5f * Hash(i, seed + 1)), f = t / life;
    if (f >= 1) continue;
    const float turn = 2 * kPi * (float(i) + Hash(i, seed + 2)) / 54, reach = radius * (0.55f + 0.95f * Hash(i, seed + 3));
    const auto at = [&](float s) {
      s = std::max(s, 0.0f);
      const float out = reach * (0.22f + 0.78f * (1 - std::exp(-3.4f * s)));
      return ImVec2(c.x + std::cos(turn) * out, c.y + std::sin(turn) * out + radius * 0.22f * s * s);
    };
    const ImVec2 head = at(f), tail = at(f - 0.07f - 0.09f * (1 - f));
    const float dx = head.x - tail.x, dy = head.y - tail.y, len = std::max(std::hypot(dx, dy), 0.01f);
    const float half = radius * (0.0022f + 0.0030f * Hash(i, seed + 4)) * (1 - 0.7f * f) + 0.35f, nx = -dy / len * half, ny = dx / len * half;
    const uint32_t rgb = Mix(Hash(i, seed + 5) > 0.5f ? pal.light : pal.mid, 0xFFFFFF, 0.55f * (1 - f));
    const ImU32 on = Rgba(rgb, alpha * (1 - f * f)), off = Rgba(rgb, 0);
    GradientQuad(d, ImVec2(tail.x - nx * 0.3f, tail.y - ny * 0.3f), ImVec2(tail.x + nx * 0.3f, tail.y + ny * 0.3f), ImVec2(head.x + nx, head.y + ny),
                 ImVec2(head.x - nx, head.y - ny), off, off, on, on);
  }
}

void DrawBar(ImDrawList* d, const Bar& bar, const Palette& pal, float alpha, double t) {
  if (alpha <= 0.002f) return;
  const float h = bar.max.y - bar.min.y, lean = h * 0.36f, w = bar.max.x - bar.min.x - lean, x0 = bar.min.x;
  const auto X = [&](float f) { return x0 + w * std::clamp(f, 0.0f, 1.0f); };
  const float y0 = bar.min.y, y1 = bar.max.y, rim = std::max(h * 0.09f, 1.5f), k = lean * rim / std::max(h, 1.0f);
  // The groove: a metal rim, black inside, a shadow under its top lip.
  Slant(d, x0 - rim, x0 + w + rim, y0 - rim, y1 + rim, lean + 2 * k, Mix(pal.dark, 0x59616F, 0.6f), Mix(pal.dark, 0x2A303B, 0.7f), 0.75f * alpha, 0.75f * alpha);
  Slant(d, x0, x0 + w, y0, y1, lean, 0x05070B, 0x131824, alpha, alpha);
  const bool loss = bar.to < bar.from;
  const float now = std::clamp(bar.now, 0.0f, 1.0f), from = std::clamp(bar.from, 0.0f, 1.0f), to = std::clamp(bar.to, 0.0f, 1.0f);
  const float breath = 0.5f + 0.5f * float(std::sin(t * 3.6));
  if (loss) {
    if (now > to) Slant(d, X(to), X(now), y0, y1, lean, kLost, Mix(kLost, kInk, 0.45f), 0.9f * alpha, 0.9f * alpha);
    if (from > now) Slant(d, X(now), X(from), y0, y1, lean, kLost, Mix(kLost, kInk, 0.6f), 0.34f * alpha, 0.34f * alpha);
  } else if (to > now) {
    Slant(d, X(std::max(now, 0.0f)), X(to), y0, y1, lean, pal.light, pal.mid, (0.20f + 0.08f * breath) * alpha, (0.20f + 0.08f * breath) * alpha);
  }
  // What was there, then what this game added, brighter.
  const float solid = loss ? std::min(now, to) : now, base = std::min(solid, from);
  Slant(d, X(0), X(solid), y0, y1, lean, Mix(pal.mid, pal.light, 0.25f), Mix(pal.mid, pal.dark, 0.72f), alpha, alpha);
  if (!loss && solid > base) {
    Slant(d, X(base), X(solid), y0, y1, lean, pal.light, pal.mid, alpha, alpha);
    Slant(d, X(base) - 1, X(base) + 1, y0, y1, lean, kInk, kInk, 0.5f * alpha, 0.5f * alpha);
  }
  if (solid > 0.002f) {  // gloss on its upper half, a line of light on its lip
    Slant(d, X(0) + lean * 0.55f, X(solid) + lean * 0.55f, y0, y0 + h * 0.45f, lean * 0.45f, 0xFFFFFF, 0xFFFFFF, 0.30f * alpha, 0.06f * alpha);
    const float run = float(std::fmod(t, 3.4) / 1.3);
    Sheen(d, ImVec2(X(0), y0), ImVec2(X(solid), y1), lean, run, 0.32f * alpha);
  }
  for (int i = 1; i < bar.notches; ++i) {
    const float x = X(float(i) / float(bar.notches)), half = std::max(h * 0.035f, 0.6f);
    Slant(d, x - half, x + half, y0, y1, lean, 0x05070B, 0x05070B, 0.55f * alpha, 0.55f * alpha);
  }
  // The head: white hot while it moves, a quiet edge when it has come to rest.
  if (now > 0.004f && now < 0.999f) {
    const float moving = std::clamp(std::fabs(to - now) * 40, 0.0f, 1.0f), x = X(now) + lean * 0.5f, cy = (y0 + y1) / 2;
    Glow(d, ImVec2(x, cy), h * (0.8f + 0.9f * moving), h * (0.8f + 0.5f * moving), loss ? kLost : pal.light, alpha * (0.25f + 0.55f * moving));
    const float half = std::max(h * 0.05f, 1.0f);
    Slant(d, X(now) - half, X(now) + half, y0 - rim, y1 + rim, lean + 2 * k, 0xFFFFFF, 0xFFFFFF, (0.6f + 0.4f * moving) * alpha, (0.6f + 0.4f * moving) * alpha);
  }
}

}  // namespace nhl::ui::progress_kit
