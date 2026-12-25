// The shared look of the post-game progress moments: the level card (nhl_level_card.cpp) and the rank card
// (nhl_rank_card.cpp). One set of metal, light, type and timing, so both read as the same broadcast package as the
// scorer card. Pure ImGui draw-list code: no game, Windows or network calls, so tools/content/card_previews draws it too.
//
// Everything is a function of the time passed in (no static animation state): a card drawn twice at the same time gives
// the same picture. Sizes are pixels on the screen (already scaled); colours are 0xRRGGBB with a separate alpha 0..1.
#pragma once

#include <cstdint>
#include <string>

#include <imgui.h>

namespace nhl::ui::progress_kit {

// A card's metal and light: a tier's (level_badge::Tier) or a rank's colours.
struct Palette {
  uint32_t light, mid, dark;
};
Palette PaletteOf(uint32_t accent);  // from a single colour (the ranks)

// --- Timing: t is seconds since the thing started; all clamp to 0..1 ----------------------------------------------
float Ramp(float t, float start, float length);     // linear
float EaseOut(float x);                             // cubic
float EaseInOut(float x);
float EaseBack(float x);                            // overshoots a little, then settles at 1: a stamp

// --- Type: Barlow Condensed for display lettering, Archivo for small labels ----------------------------------------
ImFont* DisplayFont();
ImFont* DisplayFont(float size);  // the bake that is sharp at this size (Text picks it itself)
ImFont* LabelFont();
struct TextStyle {
  ImFont* font = nullptr;   // nullptr: DisplayFont()
  float size = 24;
  uint32_t top = 0xFFFFFF, bottom = 0xFFFFFF;  // a vertical gradient over the letters
  float alpha = 1;
  float align = 0;          // 0 left, 0.5 centre, 1 right of `at`
  float tracking = 0;       // extra pixels between letters
  float glow = 0;           // 0..1, a soft halo in `glow_rgb`
  uint32_t glow_rgb = 0xFFFFFF;
  float scale = 1;          // about `at`, the letters laid out at `size` first: animate this, not the size (sizes land on whole pixels)
  bool on_baseline = false; // `at`.y is where the letters stand, not the top of their line
};
ImVec2 Measure(const std::string& text, const TextStyle& style);
ImVec2 Text(ImDrawList* d, const std::string& text, ImVec2 at, const TextStyle& style);  // returns Measure's size
float BaselineOf(const TextStyle& style);  // from the top of the line down to where the letters stand

// --- Light and metal -----------------------------------------------------------------------------------------------
void Glow(ImDrawList* d, ImVec2 centre, float rx, float ry, uint32_t rgb, float alpha);   // soft disc, no banding
void Rays(ImDrawList* d, ImVec2 centre, float radius, uint32_t rgb, float alpha, double t);  // slow turning light shafts
// Scales what was drawn since `first_vertex` (d->VtxBuffer.Size before it) about `pivot`; also fades it, or turns it towards
// white (a flash; a picture keeps its own colours).
void Transform(ImDrawList* d, int first_vertex, ImVec2 pivot, float scale, float alpha = 1, float whiten = 0);
// Leaning broadcast plate: dark brushed metal, bevelled edge in the palette. `lean` is the slant in pixels. Its foot runs from
// min.x to max.x, its top is `lean` further right.
void Plate(ImDrawList* d, ImVec2 min, ImVec2 max, float lean, const Palette& palette, float alpha);
// A streak of light crossing a plate once while x goes 0..1.
void Sheen(ImDrawList* d, ImVec2 min, ImVec2 max, float lean, float x, float alpha);
// The celebration: sparks and a shock ring thrown out from `centre`, `t` seconds after it (nothing before 0 or when over).
void Burst(ImDrawList* d, ImVec2 centre, float radius, const Palette& palette, float t, float alpha, int seed);

// Progress bar: `from`..`to` is what this game changed (0..1), `now` where the moving fill is, notches every 1/`notches`.
// A loss has to < from: the lost part drains.
struct Bar {
  ImVec2 min, max;
  float from = 0, to = 0, now = 0;
  int notches = 10;
};
void DrawBar(ImDrawList* d, const Bar& bar, const Palette& palette, float alpha, double t);

}  // namespace nhl::ui::progress_kit
