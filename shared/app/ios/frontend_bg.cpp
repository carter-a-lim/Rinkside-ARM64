// iOS scorer-card backgrounds (online/client/ui/nhl_scorer_backgrounds.h): the
// classic-only subset the RinkSide front end draws with. The PC implementation
// (nhl_scorer_backgrounds.cpp, nhl_card_art.cpp, nhl_card_pictures.cpp) decodes
// painted card art through WIC and is not part of the iOS build; every player
// gets "classic", drawn here from draw-list primitives. Card-art backgrounds on
// iOS would need the JPG decode ported (see the ARMN-326 report).
#include "online/client/ui/nhl_scorer_backgrounds.h"

#include <algorithm>

namespace nhl::ui::scorer_backgrounds {
namespace {

void ClassicDraw(const Canvas& c) {
  if (!c.draw || c.alpha <= 0.0f) return;
  const ImVec2 a = c.min, b = c.max;
  const float w = b.x - a.x, h = b.y - a.y;
  if (w <= 0.0f || h <= 0.0f) return;
  const float alpha = std::clamp(c.alpha, 0.0f, 1.0f);
  const auto fade = [&](uint32_t rgb, float mul) {
    return IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF,
                    int(255.0f * std::clamp(alpha * mul, 0.0f, 1.0f)));
  };
  const ImU32 deep = fade(0x0B1220u, 1.0f);
  const ImU32 mid = fade(0x1A2A44u, 1.0f);
  c.draw->AddRectFilledMultiColor(a, b, deep, mid, mid, deep);
  if (c.bare) return;
  const ImU32 accent = fade(c.accent, 0.28f);
  const float skew = w * 0.10f;
  c.draw->AddQuadFilled(ImVec2(a.x + w * 0.58f, a.y), ImVec2(a.x + w * 0.70f, a.y),
                        ImVec2(a.x + w * 0.70f - skew, b.y), ImVec2(a.x + w * 0.58f - skew, b.y), accent);
  const ImU32 accent2 = fade(c.accent, 0.16f);
  c.draw->AddQuadFilled(ImVec2(a.x + w * 0.74f, a.y), ImVec2(a.x + w * 0.80f, a.y),
                        ImVec2(a.x + w * 0.80f - skew, b.y), ImVec2(a.x + w * 0.74f - skew, b.y), accent2);
  const ImU32 line = fade(0xFFFFFFu, 0.10f);
  c.draw->AddRectFilled(ImVec2(a.x, b.y - std::max(2.0f, 4.0f * c.scale)), b, line);
}

}  // namespace

const Background& Find(std::string_view id) {
  static const Background classic{"classic", "Classic", ClassicDraw, "", Stat::kNone, 0};
  (void)id;
  return classic;
}

std::string ForGamertag(std::string_view gamertag) {
  (void)gamertag;
  return std::string(kDefault);
}

uint32_t PictureColorOf(std::string_view gamertag) {
  (void)gamertag;
  return kNoPicture;
}

void SetDrawer(rex::ui::ImGuiDrawer* drawer) { (void)drawer; }

}  // namespace nhl::ui::scorer_backgrounds
