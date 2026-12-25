// RinkSide's look in ImGui: the website's and the launcher's light and dark
// palettes, their rounded shapes, and the controls they share (an Apple-style
// switch, a sliding segmented choice, pill buttons). Used by the in-game F1 menu
// (shared/renderer/core/nhl_overlay.cpp).
// ImGui only: fonts, textures and HTTP stay with each program.

#pragma once

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdint>

namespace rinkside {

// The window being drawn. ImGui::GetCurrentWindow() reads the GImGui global,
// which the SDK's runtime DLL doesn't export; the context comes through a call.
inline ImGuiWindow* CurrentWindow() {
  ImGuiContext* g = ImGui::GetCurrentContext();
  g->CurrentWindow->WriteAccessed = true;
  return g->CurrentWindow;
}

// --- Palette --------------------------------------------------------------------

struct Palette {
  bool dark;
  ImVec4 ground, ground2, ground3, paper;  // backgrounds, back to front
  ImVec4 ink, ink2, ink3;                  // text, strongest to faintest
  ImVec4 rule, rule2;                      // hairlines
  ImVec4 red, blue, good, bad, warn;       // signal colours
  ImVec4 switch_off;
  ImVec4 rank[5];                          // Rookie .. Hall of Fame
};

constexpr ImVec4 Rgb(uint32_t rgb, float a = 1.0f) {
  return ImVec4(float((rgb >> 16) & 0xFF) / 255.0f, float((rgb >> 8) & 0xFF) / 255.0f,
                float(rgb & 0xFF) / 255.0f, a);
}

inline const Palette& LightPalette() {
  static const Palette p{false,
                         Rgb(0xF5F5F2), Rgb(0xECECE7), Rgb(0xE1E1DB), Rgb(0xFBFBF9),
                         Rgb(0x111111), Rgb(0x4A4A47), Rgb(0x77776F),
                         Rgb(0x111111, 0.12f), Rgb(0x111111, 0.28f),
                         Rgb(0xC8102E), Rgb(0x0033A0), Rgb(0x137A4B), Rgb(0xC8102E), Rgb(0x9A6400),
                         Rgb(0xD6D6D0),
                         {Rgb(0x5B6B7C), Rgb(0x127A55), Rgb(0x0B5FC4), Rgb(0x7A3FC0), Rgb(0xA07000)}};
  return p;
}

inline const Palette& DarkPalette() {
  static const Palette p{true,
                         Rgb(0x0E0E0D), Rgb(0x171716), Rgb(0x232321), Rgb(0x1A1A19),
                         Rgb(0xF2F2EE), Rgb(0xB4B4AD), Rgb(0x828279),
                         Rgb(0xF2F2EE, 0.10f), Rgb(0xF2F2EE, 0.26f),
                         Rgb(0xE3203D), Rgb(0x5482FF), Rgb(0x3DDC97), Rgb(0xFF5A6E), Rgb(0xE6C35C),
                         Rgb(0x3A3A37),
                         {Rgb(0xA6B8CC), Rgb(0x66D6AD), Rgb(0x66B8FF), Rgb(0xC294F5), Rgb(0xF0BF59)}};
  return p;
}

// The palette in use. Dark unless SetDark(false): the old launcher never picks one.
inline bool& DarkFlag() {
  static bool dark = true;
  return dark;
}
inline void SetDark(bool dark) { DarkFlag() = dark; }
inline const Palette& P() { return DarkFlag() ? DarkPalette() : LightPalette(); }

inline ImU32 U32(const ImVec4& c, float alpha = 1.0f) {
  return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * alpha));
}
inline ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t) {
  return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

// --- Fonts --------------------------------------------------------------------------

// Archivo, as on the website (set by the program that loads them; null = ImGui's).
struct Fonts {
  ImFont* regular = nullptr;
  ImFont* semibold = nullptr;
  ImFont* bold = nullptr;  // ExtraBold: headings and big numbers
  ImFont* display = nullptr;  // Barlow Condensed Bold: the scorer card, scoreboards
  ImFont* display_large = nullptr;  // the same baked at 88 pixels, for big lettering (nhl_progress_kit.cpp)
};
inline Fonts& GetFonts() {
  static Fonts fonts;
  return fonts;
}

// Text in one of the fonts at `size` (current size when 0).
inline void PushFontAt(ImFont* font, float size = 0.0f) { ImGui::PushFont(font, size); }

// --- Style ------------------------------------------------------------------------------

// The palette and shapes, written into `s` (sizes unscaled).
inline void ApplyStyle(ImGuiStyle& s) {
  const Palette& p = P();
  ImGui::StyleColorsDark(&s);
  s.WindowRounding = 24;
  s.ChildRounding = 18;
  s.FrameRounding = 12;
  s.PopupRounding = 14;
  s.GrabRounding = 12;
  s.TabRounding = 12;
  s.ScrollbarRounding = 12;
  s.ScrollbarSize = 10;
  s.GrabMinSize = 14;
  s.FramePadding = ImVec2(14, 9);
  s.ItemSpacing = ImVec2(10, 10);
  s.ItemInnerSpacing = ImVec2(8, 6);
  s.WindowPadding = ImVec2(28, 24);
  s.CellPadding = ImVec2(10, 9);
  s.ChildBorderSize = 0;
  s.WindowBorderSize = 0;
  s.FrameBorderSize = 0;
  s.PopupBorderSize = 1;
  s.SeparatorTextBorderSize = 1;
  ImVec4* c = s.Colors;
  c[ImGuiCol_Text] = p.ink;
  c[ImGuiCol_TextDisabled] = p.ink3;
  c[ImGuiCol_WindowBg] = p.ground;
  c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_PopupBg] = p.paper;
  c[ImGuiCol_Border] = p.rule;
  c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_FrameBg] = p.ground2;
  c[ImGuiCol_FrameBgHovered] = p.ground3;
  c[ImGuiCol_FrameBgActive] = p.ground3;
  c[ImGuiCol_TitleBg] = p.ground2;
  c[ImGuiCol_TitleBgActive] = p.ground2;
  c[ImGuiCol_TitleBgCollapsed] = p.ground2;
  c[ImGuiCol_MenuBarBg] = p.ground2;
  c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ScrollbarGrab] = p.rule2;
  c[ImGuiCol_ScrollbarGrabHovered] = p.ink3;
  c[ImGuiCol_ScrollbarGrabActive] = p.ink2;
  c[ImGuiCol_CheckMark] = p.blue;
  c[ImGuiCol_SliderGrab] = p.blue;
  c[ImGuiCol_SliderGrabActive] = Mix(p.blue, p.ink, 0.25f);
  c[ImGuiCol_Button] = p.ground3;
  c[ImGuiCol_ButtonHovered] = Mix(p.ground3, p.ink, 0.10f);
  c[ImGuiCol_ButtonActive] = Mix(p.ground3, p.ink, 0.18f);
  c[ImGuiCol_Header] = p.ground3;
  c[ImGuiCol_HeaderHovered] = Mix(p.ground3, p.ink, 0.06f);
  c[ImGuiCol_HeaderActive] = Mix(p.ground3, p.ink, 0.12f);
  c[ImGuiCol_Separator] = p.rule;
  c[ImGuiCol_SeparatorHovered] = p.rule2;
  c[ImGuiCol_SeparatorActive] = p.ink3;
  c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ResizeGripHovered] = p.rule2;
  c[ImGuiCol_ResizeGripActive] = p.ink3;
  c[ImGuiCol_InputTextCursor] = p.red;
  c[ImGuiCol_Tab] = p.ground2;
  c[ImGuiCol_TabHovered] = p.ground3;
  c[ImGuiCol_TabSelected] = p.paper;
  c[ImGuiCol_TableHeaderBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_TableBorderStrong] = p.rule2;
  c[ImGuiCol_TableBorderLight] = p.rule;
  c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_TableRowBgAlt] = Rgb(p.dark ? 0xFFFFFF : 0x000000, 0.025f);
  c[ImGuiCol_TextLink] = p.red;
  c[ImGuiCol_TextSelectedBg] = Rgb(0xC8102E, 0.28f);
  c[ImGuiCol_NavCursor] = p.ink;
  c[ImGuiCol_ModalWindowDimBg] = Rgb(0x000000, 0.35f);
}

// --- Motion -------------------------------------------------------------------------------

// Sizes below are designed for 19 px text and follow the current text size,
// so the controls grow and shrink with it (the F1 menu's Menu size).
inline float Px(float v) { return v * ImGui::GetFontSize() / 19.0f; }

// A value that eases toward `target` over a few frames (per item id, in the
// current window's storage). `rate` is how fast: higher is snappier.
inline float Approach(ImGuiID id, float target, float rate = 14.0f) {
  ImGuiStorage* st = ImGui::GetStateStorage();
  float* v = st->GetFloatRef(id, target);
  const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
  *v += (target - *v) * (1.0f - std::exp(-rate * dt));
  if (std::fabs(target - *v) < 0.001f) *v = target;
  return *v;
}

// Back-out easing (a little overshoot), for the switch knob and sliding pills.
inline float EaseOutBack(float t) {
  const float c1 = 1.4f, c3 = c1 + 1.0f;
  const float u = t - 1.0f;
  return 1.0f + c3 * u * u * u + c1 * u * u;
}

// --- Type ---------------------------------------------------------------------------------

// A section heading in the bold font, a size up, with room above it.
inline void Section(const char* title, ImFont* font = nullptr) {
  ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.6f));
  ImFont* bold = GetFonts().bold ? GetFonts().bold : font;
  if (bold) ImGui::PushFont(bold, ImGui::GetFontSize() * 1.25f);
  ImGui::TextUnformatted(title);
  if (bold) ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.15f));
}

// Small faint text that wraps.
inline void Note(const char* text) {
  ImGui::PushStyleColor(ImGuiCol_Text, P().ink3);
  ImGui::PushFont(nullptr, ImGui::GetFontSize() * 0.82f);
  ImGui::TextWrapped("%s", text);
  ImGui::PopFont();
  ImGui::PopStyleColor();
}

// A hairline across the current column.
inline void Rule(float alpha = 1.0f) {
  ImGuiWindow* w = CurrentWindow();
  const float y = w->DC.CursorPos.y;
  const float x0 = w->DC.CursorPos.x, x1 = w->WorkRect.Max.x;
  w->DrawList->AddLine(ImVec2(x0, y), ImVec2(x1, y), U32(P().rule, alpha), 1.0f);
  ImGui::Dummy(ImVec2(0, 1));
}

// A rounded label with a tinted background: rank, status, "Restart".
inline void Chip(const char* text, const ImVec4& color) {
  ImGuiWindow* w = CurrentWindow();
  if (w->SkipItems) return;
  const float fs = ImGui::GetFontSize() * 0.78f;
  ImFont* font = GetFonts().semibold ? GetFonts().semibold : ImGui::GetFont();
  const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, text);
  const float h = fs + Px(10.0f), pad = Px(10.0f);
  ImVec2 pos = w->DC.CursorPos;
  pos.y += std::max(0.0f, (ImGui::GetTextLineHeight() - h) * 0.5f);
  const ImRect bb(pos, ImVec2(pos.x + ts.x + pad * 2, pos.y + h));
  ImGui::ItemSize(ImVec2(bb.GetWidth(), std::max(h, ImGui::GetTextLineHeight())));
  if (!ImGui::ItemAdd(bb, 0)) return;
  w->DrawList->AddRectFilled(bb.Min, bb.Max, U32(color, 0.14f), h * 0.5f);
  w->DrawList->AddText(font, fs, ImVec2(bb.Min.x + pad, bb.Min.y + (h - ts.y) * 0.5f), U32(color), text);
}

// --- Controls -------------------------------------------------------------------------------

// Apple's switch, in rink blue: the knob springs across and stretches while held.
inline bool Toggle(const char* id, bool* value, bool enabled = true) {
  ImGuiWindow* w = CurrentWindow();
  if (w->SkipItems) return false;
  const Palette& p = P();
  const ImGuiID gid = w->GetID(id);
  const float h = std::round(ImGui::GetFontSize() * 1.5f), width = std::round(h * 1.68f);
  const float fh = ImGui::GetFrameHeight();
  ImVec2 pos = w->DC.CursorPos;
  const ImRect bb(ImVec2(pos.x, pos.y + (fh - h) * 0.5f), ImVec2(pos.x + width, pos.y + (fh + h) * 0.5f));
  ImGui::ItemSize(ImVec2(width, fh), ImGui::GetStyle().FramePadding.y);
  if (!ImGui::ItemAdd(bb, gid, nullptr, enabled ? 0 : ImGuiItemFlags_Disabled)) return false;
  bool hovered = false, held = false;
  const bool pressed = enabled && ImGui::ButtonBehavior(bb, gid, &hovered, &held);
  if (pressed) {
    *value = !*value;
    ImGui::MarkItemEdited(gid);
  }
  const float t = Approach(gid, *value ? 1.0f : 0.0f, 13.0f);
  const float squeeze = Approach(gid + 1, held ? 1.0f : 0.0f, 22.0f);
  const float alpha = enabled ? 1.0f : 0.4f;
  ImDrawList* dl = w->DrawList;
  dl->AddRectFilled(bb.Min, bb.Max, U32(Mix(p.switch_off, p.blue, std::clamp(t, 0.0f, 1.0f)), alpha), h * 0.5f);
  const float inset = 2.0f, knob = h - inset * 2;
  const float knob_w = knob + squeeze * knob * 0.24f;
  const float travel = width - inset * 2 - knob_w;
  const float x = bb.Min.x + inset + travel * EaseOutBack(std::clamp(t, 0.0f, 1.0f));
  const ImVec2 k0(x, bb.Min.y + inset), k1(x + knob_w, bb.Max.y - inset);
  dl->AddRectFilled(ImVec2(k0.x, k0.y + 2), ImVec2(k1.x, k1.y + 2), IM_COL32(0, 0, 0, int(38 * alpha)), knob * 0.5f);
  dl->AddRectFilled(k0, k1, IM_COL32(255, 255, 255, int(255 * alpha)), knob * 0.5f);
  ImGui::RenderNavCursor(bb, gid);
  return pressed;
}

// How wide Segmented() draws these choices.
inline float SegmentedWidth(const char* const* items, int count, bool big = false) {
  ImFont* font = GetFonts().semibold ? GetFonts().semibold : ImGui::GetFont();
  const float fs = ImGui::GetFontSize() * (big ? 1.0f : 0.86f);
  const float item_pad = Px(big ? 20.0f : 14.0f);
  float total = Px(4.0f) * 2;
  for (int i = 0; i < std::min(count, 8); ++i)
    total += std::round(font->CalcTextSizeA(fs, FLT_MAX, 0, items[i]).x + item_pad * 2);
  return total;
}

// How tall Segmented() draws.
inline float SegmentedHeight(bool big = false) {
  const float fs = ImGui::GetFontSize() * (big ? 1.0f : 0.86f);
  return std::round(fs + Px(big ? 22.0f : 16.0f)) + Px(4.0f) * 2;
}

// A row of choices in a pill track; a raised pill slides to the one picked.
// `big` is the menu's page tabs. Returns true when the choice changed.
inline bool Segmented(const char* id, int* current, const char* const* items, int count, bool big = false) {
  ImGuiWindow* w = CurrentWindow();
  if (w->SkipItems) return false;
  const Palette& p = P();
  ImGui::PushID(id);
  const ImGuiID gid = w->GetID("##seg");
  ImFont* font = GetFonts().semibold ? GetFonts().semibold : ImGui::GetFont();
  const float fs = ImGui::GetFontSize() * (big ? 1.0f : 0.86f);
  const float pad = Px(4.0f), item_pad = Px(big ? 20.0f : 14.0f);
  const float h = std::round(fs + Px(big ? 22.0f : 16.0f));
  float widths[8] = {};
  float total = pad * 2;
  count = std::min(count, 8);
  for (int i = 0; i < count; ++i) {
    widths[i] = std::round(font->CalcTextSizeA(fs, FLT_MAX, 0, items[i]).x + item_pad * 2);
    total += widths[i];
  }
  const ImVec2 pos = w->DC.CursorPos;
  const ImRect bb(pos, ImVec2(pos.x + total, pos.y + h + pad * 2));
  ImGui::ItemSize(bb.GetSize());
  ImDrawList* dl = w->DrawList;
  dl->AddRectFilled(bb.Min, bb.Max, U32(p.ground3), (h + pad * 2) * 0.5f);
  // The sliding pill, under the labels.
  float sel_x = pos.x + pad;
  for (int i = 0; i < *current && i < count; ++i) sel_x += widths[i];
  const float px = Approach(gid, sel_x - pos.x, 16.0f) + pos.x;
  const float pw = Approach(gid + 1, widths[std::clamp(*current, 0, count - 1)], 16.0f);
  const ImVec2 s0(px, pos.y + pad), s1(px + pw, pos.y + pad + h);
  dl->AddRectFilled(ImVec2(s0.x, s0.y + 1.5f), ImVec2(s1.x, s1.y + 1.5f), IM_COL32(0, 0, 0, p.dark ? 60 : 22), h * 0.5f);
  dl->AddRectFilled(s0, s1, U32(p.dark ? p.ground : p.paper), h * 0.5f);
  bool changed = false;
  float x = pos.x + pad;
  for (int i = 0; i < count; ++i) {
    ImGui::PushID(i);
    const ImGuiID iid = w->GetID("##item");
    const ImRect ib(ImVec2(x, pos.y + pad), ImVec2(x + widths[i], pos.y + pad + h));
    if (ImGui::ItemAdd(ib, iid)) {
      bool hovered = false, held = false;
      if (ImGui::ButtonBehavior(ib, iid, &hovered, &held) && *current != i) {
        *current = i;
        changed = true;
        ImGui::MarkItemEdited(iid);
      }
      const bool on = *current == i;
      const ImVec4 col = on ? p.ink : hovered ? p.ink2 : p.ink3;
      const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, items[i]);
      dl->AddText(font, fs, ImVec2(ib.Min.x + (ib.GetWidth() - ts.x) * 0.5f, ib.Min.y + (h - ts.y) * 0.5f), U32(col),
                  items[i]);
      ImGui::RenderNavCursor(ib, iid);
    }
    ImGui::PopID();
    x += widths[i];
  }
  ImGui::PopID();
  return changed;
}

// The chevron at the right of the dropdown just drawn (BeginCombo with
// ImGuiComboFlags_NoArrowButton); it turns over while the list is open.
inline void ComboChevron(bool open) {
  ImGuiWindow* w = CurrentWindow();
  if (w->SkipItems) return;
  const ImRect r(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
  const float t = Approach(ImGui::GetCurrentContext()->LastItemData.ID + 7, open ? 1.0f : 0.0f, 18.0f);
  const float s = ImGui::GetFontSize() * 0.24f;
  const ImVec2 c(r.Max.x - ImGui::GetStyle().FramePadding.x - s, r.GetCenter().y);
  const float dy = s * 0.5f * (1.0f - 2.0f * t);  // points down closed, up open
  const ImU32 col = U32(P().ink2);
  w->DrawList->AddLine(ImVec2(c.x - s, c.y - dy), ImVec2(c.x, c.y + dy), col, 2.0f);
  w->DrawList->AddLine(ImVec2(c.x, c.y + dy), ImVec2(c.x + s, c.y - dy), col, 2.0f);
}

// A dropdown of fixed choices with the chevron. Returns true when the choice changed.
inline bool Combo(const char* id, int* current, const char* const* items, int count) {
  bool changed = false;
  const char* preview = *current >= 0 && *current < count ? items[*current] : "";
  const bool open = ImGui::BeginCombo(id, preview, ImGuiComboFlags_NoArrowButton);
  ComboChevron(open);
  if (open) {
    for (int i = 0; i < count; ++i) {
      ImGui::PushID(i);
      if (ImGui::Selectable(items[i], i == *current) && i != *current) {
        *current = i;
        changed = true;
      }
      if (i == *current) ImGui::SetItemDefaultFocus();
      ImGui::PopID();
    }
    ImGui::EndCombo();
  }
  return changed;
}

// Soft fade over the bottom of the scrolling area being drawn, while there's
// more below (call last inside the child).
inline void ScrollFade() {
  ImGuiWindow* w = CurrentWindow();
  if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f) return;
  const float h = ImGui::GetFontSize() * 2.2f;
  const ImVec2 a(w->InnerRect.Min.x, w->InnerRect.Max.y - h), b(w->InnerRect.Max.x, w->InnerRect.Max.y);
  const ImU32 clear = U32(P().ground, 0.0f), solid = U32(P().ground);
  w->DrawList->AddRectFilledMultiColor(a, b, clear, clear, solid, solid);
}

enum class Kind { Primary, Solid, Line, Ghost, Danger };

// The size of a pill button (any Kind but Primary) with this label.
inline float ButtonHeight() { return std::round(ImGui::GetFontSize() * 0.92f + Px(20.0f)); }
inline float ButtonWidth(const char* label) {
  ImFont* font = GetFonts().semibold ? GetFonts().semibold : ImGui::GetFont();
  return std::round(font->CalcTextSizeA(ImGui::GetFontSize() * 0.92f, FLT_MAX, 0, label).x + Px(36.0f));
}

// A button: Primary is the red slab, the rest are pills.
inline bool Button(const char* label, Kind kind = Kind::Solid, ImVec2 size = ImVec2(0, 0), bool enabled = true) {
  ImGuiWindow* w = CurrentWindow();
  if (w->SkipItems) return false;
  const Palette& p = P();
  const ImGuiID gid = w->GetID(label);
  const char* end = ImGui::FindRenderedTextEnd(label);
  ImFont* font = GetFonts().semibold ? GetFonts().semibold : ImGui::GetFont();
  const bool primary = kind == Kind::Primary;
  const float fs = ImGui::GetFontSize() * (primary ? 1.1f : 0.92f);
  const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, label, end);
  const float h = size.y > 0 ? size.y : std::round(fs + Px(primary ? 30.0f : 20.0f));
  const float width = size.x > 0 ? size.x : std::round(ts.x + Px(primary ? 56.0f : 36.0f));
  const ImVec2 pos = w->DC.CursorPos;
  const ImRect bb(pos, ImVec2(pos.x + width, pos.y + h));
  ImGui::ItemSize(bb.GetSize());
  if (!ImGui::ItemAdd(bb, gid, nullptr, enabled ? 0 : ImGuiItemFlags_Disabled)) return false;
  bool hovered = false, held = false;
  const bool pressed = enabled && ImGui::ButtonBehavior(bb, gid, &hovered, &held);
  const float hover = Approach(gid, hovered && enabled ? 1.0f : 0.0f, 18.0f);
  const float press = Approach(gid + 1, held ? 1.0f : 0.0f, 26.0f);
  const float alpha = enabled ? 1.0f : 0.4f;
  const float r = primary ? Px(16.0f) : h * 0.5f;
  ImDrawList* dl = w->DrawList;
  // A little lift on hover, a little press when held.
  const float lift = primary ? Px(hover * 2.0f - press * 2.0f) : 0.0f;
  ImRect drawn(ImVec2(bb.Min.x, bb.Min.y - lift), ImVec2(bb.Max.x, bb.Max.y - lift));
  if (press > 0.0f) drawn.Expand(-press * 1.5f);
  ImVec4 fill(0, 0, 0, 0), text = p.ink;
  switch (kind) {
    case Kind::Primary:
      fill = p.red;
      text = Rgb(0xFFFFFF);
      if (hover > 0.0f && enabled) {
        dl->AddRectFilled(ImVec2(drawn.Min.x + Px(6), drawn.Min.y + Px(10)), ImVec2(drawn.Max.x - Px(6), drawn.Max.y + Px(8)),
                          U32(p.red, 0.22f * hover), r);
      }
      break;
    case Kind::Solid:
      fill = Mix(p.ink, p.ground, hover * 0.14f);
      text = p.ground;
      break;
    case Kind::Line:
      fill = Mix(ImVec4(p.ink.x, p.ink.y, p.ink.z, 0.0f), ImVec4(p.ink.x, p.ink.y, p.ink.z, 0.06f), hover);
      break;
    case Kind::Ghost:
      fill = ImVec4(p.ink.x, p.ink.y, p.ink.z, 0.06f * hover);
      text = Mix(p.ink2, p.ink, hover);
      break;
    case Kind::Danger:
      fill = Mix(ImVec4(p.bad.x, p.bad.y, p.bad.z, 0.0f), p.bad, hover);
      text = Mix(p.bad, Rgb(0xFFFFFF), hover);
      break;
  }
  dl->AddRectFilled(drawn.Min, drawn.Max, U32(fill, alpha), r);
  if (kind == Kind::Line) dl->AddRect(drawn.Min, drawn.Max, U32(hover > 0.5f ? p.ink : p.rule2, alpha), r, 0, 1.5f);
  if (kind == Kind::Danger) dl->AddRect(drawn.Min, drawn.Max, U32(p.bad, alpha * (1.0f - hover)), r, 0, 1.5f);
  const float tx = primary ? drawn.Min.x + Px(26.0f) : drawn.Min.x + (drawn.GetWidth() - ts.x) * 0.5f;
  dl->AddText(font, fs, ImVec2(tx, drawn.Min.y + (drawn.GetHeight() - ts.y) * 0.5f), U32(text, alpha), label, end);
  if (primary) {
    // The website's arrow at the right of the slab.
    const float ax = drawn.Max.x - Px(26.0f), ay = drawn.GetCenter().y, s = fs * 0.42f;
    const ImU32 ac = U32(text, alpha);
    dl->AddLine(ImVec2(ax - s * 2.0f + hover * 3, ay), ImVec2(ax + hover * 3, ay), ac, 2.4f);
    dl->AddLine(ImVec2(ax - s + hover * 3, ay - s), ImVec2(ax + hover * 3, ay), ac, 2.4f);
    dl->AddLine(ImVec2(ax - s + hover * 3, ay + s), ImVec2(ax + hover * 3, ay), ac, 2.4f);
  }
  ImGui::RenderNavCursor(bb, gid);
  return pressed;
}

// A round initial for a person, with a green dot when they're online.
inline void Avatar(const char* name, bool online, bool dim = false, float size = 0.0f) {
  ImGuiWindow* w = CurrentWindow();
  if (w->SkipItems) return;
  const Palette& p = P();
  if (size <= 0) size = std::round(ImGui::GetFontSize() * 1.7f);
  const ImVec2 pos = w->DC.CursorPos;
  const ImRect bb(pos, ImVec2(pos.x + size, pos.y + size));
  ImGui::ItemSize(bb.GetSize());
  if (!ImGui::ItemAdd(bb, 0)) return;
  ImDrawList* dl = w->DrawList;
  const ImVec2 c = bb.GetCenter();
  dl->AddCircleFilled(c, size * 0.5f, U32(p.ink, dim ? 0.45f : 1.0f), 40);
  char initial[2] = {name && name[0] ? char(std::toupper(static_cast<unsigned char>(name[0]))) : '?', 0};
  ImFont* font = GetFonts().bold ? GetFonts().bold : ImGui::GetFont();
  const float fs = size * 0.46f;
  const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, initial);
  dl->AddText(font, fs, ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), U32(p.ground), initial);
  if (online) {
    const ImVec2 d(bb.Max.x - size * 0.13f, bb.Max.y - size * 0.13f);
    dl->AddCircleFilled(d, size * 0.17f + 2.0f, U32(p.ground), 20);
    dl->AddCircleFilled(d, size * 0.17f, U32(p.good), 20);
  }
}

// --- Ranks (the match server's thresholds) -----------------------------------------

inline int EloRankIndex(int rating) {
  if (rating >= 1500) return 4;
  if (rating >= 1300) return 3;
  if (rating >= 1100) return 2;
  if (rating >= 900) return 1;
  return 0;
}
inline const char* EloRankName(int rating) {
  static const char* const kNames[] = {"Rookie", "Prospect", "Starter", "All-Star", "Hall of Fame"};
  return kNames[EloRankIndex(rating)];
}
// The rank's colour, readable on the palette in use.
inline ImVec4 EloRankColor(int rating) { return P().rank[EloRankIndex(rating)]; }

}  // namespace rinkside
