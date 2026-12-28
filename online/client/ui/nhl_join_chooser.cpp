// The join chooser (online/client/ui/nhl_join_chooser.h).

#include "online/client/ui/nhl_join_chooser.h"

#include <algorithm>
#include <chrono>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <system_error>

#include <fmt/format.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/immediate_drawer.h>

#include "online/client/match/match_rules.h"
#include "online/client/ui/nhl_lobby_pictures.h"
#include "shared/frontend/branding.h"
#include "shared/input/ps_buttons.h"
#include "shared/renderer/core/nhl_team_logo.h"
#include "shared/renderer/core/rinkside_style.h"

namespace nhl::ui {
namespace {

// As the game's own Side Select lists them, by position G, LD, RD, LW, C, RW (JoinCard::Chooser).
constexpr const char* kPosition[6] = {"G", "LD", "RD", "LW", "C", "RW"};
constexpr int kListed[6] = {4, 5, 3, 2, 1, 0};

constexpr ImU32 kWhite = IM_COL32(248, 248, 246, 255), kText = IM_COL32(206, 206, 206, 255), kDim = IM_COL32(128, 128, 130, 255),
                kNavy = IM_COL32(66, 92, 130, 255), kRed = IM_COL32(200, 16, 46, 255);

ImFont* Font(bool bold) {
  const auto& f = rinkside::GetFonts();
  ImFont* regular = f.regular ? f.regular : ImGui::GetFont();
  return bold ? (f.bold ? f.bold : f.semibold ? f.semibold : regular) : regular;
}

ImVec2 Measure(bool bold, float size, const std::string& text) {
  return Font(bold)->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str());
}

// Pictures by art path (logos, button icons), loaded off the render thread once each (render thread only).
struct Logo {
  std::future<branding::MenuImage> pending;
  std::unique_ptr<rex::ui::ImmediateTexture> texture;
  float aspect = 1;
};
std::map<std::string, Logo> g_logos;

const Logo* LogoFor(rex::ui::ImGuiDrawer* drawer, const std::string& path, bool playstation = false) {
  if (path.empty() || !drawer || !drawer->immediate_drawer()) return nullptr;
  const std::string key = playstation ? path + "|ps" : path;
  auto it = g_logos.find(key);
  if (it == g_logos.end()) {
    it = g_logos.try_emplace(key).first;
    try {
      it->second.pending = std::async(std::launch::async, branding::LoadMenuImage, path, playstation);
    } catch (const std::system_error&) {
      g_logos.erase(it);
      return nullptr;
    }
  }
  Logo& logo = it->second;
  if (logo.pending.valid() && logo.pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    const branding::MenuImage image = logo.pending.get();
    if (!image.rgba.empty() && image.height) {
      logo.aspect = float(image.width) / float(image.height);
      logo.texture = drawer->immediate_drawer()->CreateTexture(image.width, image.height,
                                                               rex::ui::ImmediateTextureFilter::kLinear, false,
                                                               image.rgba.data());
    }
  }
  return logo.texture ? &logo : nullptr;
}

// The game's Side Select, in the units of a 1900 x 1013 picture of it.
struct Page {
  ImDrawList* d;
  rex::ui::ImGuiDrawer* drawer;
  float s, ox, oy;
  ImVec2 At(float x, float y) const { return {ox + x * s, oy + y * s}; }
  void Box(float x0, float y0, float x1, float y1, ImU32 c) const { d->AddRectFilled(At(x0, y0), At(x1, y1), c); }
  // align -1 left, 0 centre, 1 right; `y` is the text's middle. Shrunk to `limit`. Its width.
  float Text(float x, float y, float size, ImU32 c, const std::string& text, bool bold = false, int align = -1, float limit = 1e9f) const {
    float px = size * s, w = Measure(bold, px, text).x;
    if (w > limit * s) px *= limit * s / w, w = limit * s;
    ImVec2 at = At(x, y);
    at.x -= align > 0 ? w : align == 0 ? w / 2 : 0;
    at.y -= px / 2;
    d->AddText(Font(bold), px, at, c, text.c_str());
    return w / s;
  }
  bool Picture(const std::string& path, float x, float y, float size, int alpha = 255, bool playstation = false) const {
    const Logo* l = LogoFor(drawer, path, playstation);
    if (!l) return false;
    const float w = size * std::min(1.f, l->aspect) / 2, h = size * std::min(1.f, 1.f / l->aspect) / 2;
    d->AddImage(reinterpret_cast<ImTextureID>(l->texture.get()), At(x - w, y - h), At(x + w, y + h), {0, 0}, {1, 1},
                IM_COL32(255, 255, 255, alpha));
    return true;
  }
  void Arrow(float x, float y, int dir) const {
    d->AddTriangleFilled(At(x + dir * 11, y), At(x - dir * 9, y - 11), At(x - dir * 9, y + 11), kWhite);
  }
};

}  // namespace

float DrawButtonIcon(ImDrawList* d, rex::ui::ImGuiDrawer* drawer, const char* button, float x, float middle, float size) {
  const auto icons = nhl::ps_buttons::ActiveIcons();
  const Logo* icon = LogoFor(drawer, std::string("external/ion_sports07/platform/proxy/art/") +
                                         std::string(nhl::ps_buttons::ArtStem(icons, button)) + ".big",
                             icons == nhl::ps_buttons::Icons::PlayStation);
  if (!icon) return 0;
  const float w = size * icon->aspect;
  if (d) d->AddImage(reinterpret_cast<ImTextureID>(icon->texture.get()), {x, middle - size / 2}, {x + w, middle + size / 2});
  return w;
}

void DrawJoinChooser(ImDrawList* d, rex::ui::ImGuiDrawer* drawer, const ImGuiIO& io,
                     const nhl::spectate_ui::JoinCard::Chooser& c, const char* catching) {
  const float s = std::min(io.DisplaySize.x / 1900.f, io.DisplaySize.y / 1013.f);
  const Page p{d, drawer, s, (io.DisplaySize.x - 1900 * s) / 2, (io.DisplaySize.y - 1013 * s) / 2};
  const bool board = !c.away.empty() && !c.home.empty();
  const bool sony = nhl::ps_buttons::PlayStationPad();
  const bool switch_pad = nhl::ps_buttons::SwitchPad();
  const bool three = nhl::online::ThreeOnThree();
  d->AddRectFilled({0, 0}, io.DisplaySize, IM_COL32(0, 0, 0, 200));

  // The page and its header.
  p.Box(210, 47, 1677, 113, IM_COL32(250, 250, 248, 255));
  p.Box(210, 113, 1677, 116, kRed);
  p.Box(210, 116, 1677, 888, IM_COL32(12, 12, 14, 247));
  p.Box(210, 885, 1677, 890, IM_COL32(74, 74, 78, 255));
  const float crumb = p.Text(273, 83, 34, IM_COL32(128, 134, 146, 255), "JOIN MATCH /");
  p.Text(273 + crumb + 8, 82, 41, kNavy, "SIDE SELECT", true);

  // Away on the left, home on the right, as the scoreboard has them.
  const int picked = c.pick;
  for (int side = 0; side < 2; ++side) {
    const int team = side == 0 ? 1 : 0;
    const bool right = side == 1;
    const std::string abbreviation = team ? c.away : c.home;
    std::string name = TeamNickname(abbreviation);
    if (name.empty()) name = abbreviation.empty() ? (team ? "Away" : "Home") : abbreviation;  // an EASHL club
    const std::string logo = TeamLogoPath(abbreviation);
    p.Picture(logo, right ? 1592 : 305, 202, 88);
    p.Text(right ? 1533 : 371, 185, 34, kText, name, false, right ? 1 : -1, 290);
    if (c.humans[team] >= 0) p.Text(right ? 1533 : 371, 228, 31, kText, fmt::format("Players: {}", c.humans[team]), false, right ? 1 : -1);

    // The six positions over the team's logo.
    const float x0 = right ? 1218.f : 251.f, x1 = x0 + 420, y0 = 284, row = 97;
    p.Box(x0, y0, x1, y0 + 6 * row, IM_COL32(52, 52, 55, 255));
    d->PushClipRect(p.At(x0, y0), p.At(x1, y0 + 6 * row), true);
    p.Picture(logo, (x0 + x1) / 2, y0 + 3 * row, 760, 120);
    d->PopClipRect();
    d->AddRectFilledMultiColor(p.At(x0, y0), p.At(x1, y0 + 6 * row), IM_COL32(20, 20, 22, 70), IM_COL32(20, 20, 22, 70),
                               IM_COL32(20, 20, 22, 190), IM_COL32(20, 20, 22, 190));
    for (int i = 0; i < 6; ++i) {
      const int index = team * 6 + kListed[i];
      const float top = y0 + i * row, y = top + 60;
      const bool mine = index == picked;
      if (mine) p.Box(x0, top + 1, x1, top + row - 1, IM_COL32(200, 16, 46, 215));
      if (i) p.Box(x0, top - 1, x1, top + 1, IM_COL32(8, 8, 10, 255));
      const float label = right ? x0 + 32 : x1 - 34;
      p.Text(label, y, 32, c.open[index] ? kWhite : kDim, kPosition[kListed[i]], true, right ? -1 : 1);
      // Who has it: this player while choosing it, the one who plays there, or a joiner on the way.
      // 3 on 3 has no RD, and only one wing: the other one is nobody's.
      const int position = kListed[i];
      const bool none = three && (position == 2 || (position == 3 && !c.names[index + 2].empty()) ||
                                  (position == 5 && !c.names[index - 2].empty()));
      const std::string who = mine ? c.self : !c.names[index].empty() ? c.names[index] : c.open[index] || none ? "" : "Taken";
      if (who.empty()) continue;
      const bool person = who != "Taken";
      const float face = right ? x1 - 38 : x0 + 38;
      if (person) DrawPerson(d, drawer, who, p.At(face, y), 34 * s, 1, IM_COL32(70, 72, 78, 255), kWhite, Font(true));
      p.Text(right ? (person ? face - 28 : x1 - 24) : (person ? face + 28 : x0 + 24), y, 27, mine ? kWhite : kText, who, mine, right ? 1 : -1, 240);
    }
  }

  // The score between the teams.
  if (board) {
    p.Text(941, 205, 62, kWhite, fmt::format("{} - {}", std::max(0, c.away_score), std::max(0, c.home_score)), true, 0);
    p.Text(941, 258, 27, kText, c.clock.empty() ? c.period : c.period + "   " + c.clock, false, 0, 290);
  }

  // The middle column: this player, between the two sides.
  for (int i = 0; i < 12; ++i) {
    const float y = 327 + i * 45;
    p.Box(707, y, 1176, y + 40, i ? IM_COL32(28, 28, 31, 235) : IM_COL32(80, 82, 82, 255));
  }
  p.Arrow(727, 347, -1);
  p.Picture("external/ion_sports07/platform/proxy/art/controllers.big", 768, 347, 46, 255, sony);
  p.Arrow(809, 347, 1);
  if (!c.self.empty()) {
    DrawPerson(d, drawer, c.self, p.At(842, 347), 28 * s, 1, IM_COL32(50, 52, 58, 255), kWhite, Font(true));
    p.Text(866, 347, 28, kWhite, c.self, false, -1, 290);
  }
  if (catching) p.Text(941, 392, 25, kText, catching, false, 0, 450);

  // The button strip.
  d->AddRectFilled({0, p.At(0, 893).y}, {io.DisplaySize.x, p.At(0, 948).y}, IM_COL32(20, 20, 22, 255));
  d->AddRectFilled({0, p.At(0, 948).y}, {io.DisplaySize.x, p.At(0, 950).y}, IM_COL32(60, 60, 64, 255));
  float x = 150;
  for (const auto& [icon, caption] : {std::pair{"dpad_lr", "Team"}, std::pair{"dpad_ud", "Position"}, std::pair{"a", "Join"}, std::pair{"b", "Cancel"}}) {
    // Switch: the pad's own labels (bottom B, right A), so the swapped pictures.
    const std::string_view art = switch_pad && std::string_view(icon) == "a" ? "b"
                               : switch_pad && std::string_view(icon) == "b" ? "a" : icon;
    p.Picture(std::string("external/ion_sports07/platform/proxy/art/") + std::string(art) + ".big", x, 920, 40, 255, sony);
    x += 30 + p.Text(x + 30, 920, 31, kText, caption) + 62;
  }
  if (!c.self.empty()) {
    const float w = p.Text(1787, 920, 29, kText, c.self, false, 1, 260);
    DrawPerson(d, drawer, c.self, p.At(1787 - w - 24, 920), 30 * s, 1, IM_COL32(50, 52, 58, 255), kWhite, Font(true));
  }
}

}  // namespace nhl::ui
