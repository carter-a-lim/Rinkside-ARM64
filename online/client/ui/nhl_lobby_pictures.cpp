#include "online/client/ui/nhl_lobby_pictures.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <string>
#include <unordered_map>

#include <rex/logging.h>

#include <rex/ui/imgui_drawer.h>

#include "online/client/ui/nhl_chat_overlay.h"
#include "online/client/ui/nhl_scorer_backgrounds.h"
#include "shared/renderer/core/rinkside_style.h"
#include "online/client/lobby/lobby_pictures.h"
#include "online/client/profile/name_tags.h"

namespace nhl::ui {
namespace {
// The menus' space (online/client/lobby/lobby_pictures.h) and the game image's 16:9 shape.
constexpr float kMenuWidth = 1280, kMenuHeight = 720;
constexpr ImU32 kLetterDisc = IM_COL32(242, 242, 238, 255);  // the website's dark-theme initial
constexpr ImU32 kLetterInk = IM_COL32(14, 14, 13, 255);
// Past this many textures the least recently drawn one is released.
constexpr size_t kMaxTextures = 256;
}  // namespace

namespace {
struct Texture {
  std::unique_ptr<rex::ui::ImmediateTexture> texture;
  int drawn = 0;  // ImGui frame it was last drawn in
};

// Picture address -> its texture, made on first use. Drawing happens on the UI thread only.
std::unordered_map<std::string, Texture>& Textures() {
  static std::unordered_map<std::string, Texture> textures;
  return textures;
}

rex::ui::ImmediateTexture* TextureOf(rex::ui::ImGuiDrawer* drawer, const nhl::lobby_pictures::Picture& picture) {
  rex::ui::ImmediateDrawer* immediate = drawer ? drawer->immediate_drawer() : nullptr;
  if (!immediate) return nullptr;
  auto& textures = Textures();
  const int frame = ImGui::GetFrameCount();
  auto it = textures.find(picture.url);
  if (it == textures.end()) {
    if (textures.size() >= kMaxTextures) {
      // This frame's draw lists still hold pointers to the textures drawn in it, so
      // only an older one may go (the drawer defers the GPU side until its last use is done).
      const auto oldest = std::min_element(textures.begin(), textures.end(),
                                           [](const auto& a, const auto& b) { return a.second.drawn < b.second.drawn; });
      if (oldest->second.drawn >= frame) return nullptr;
      textures.erase(oldest);
    }
    it = textures.emplace(picture.url, Texture{}).first;
  }
  if (!it->second.texture) {
    it->second.texture =
        immediate->CreateTexture(nhl::lobby_pictures::kPicturePixels, nhl::lobby_pictures::kPicturePixels,
                                 rex::ui::ImmediateTextureFilter::kLinear, false, picture.rgba.data());
  }
  it->second.drawn = frame;
  return it->second.texture.get();
}
}  // namespace

bool DrawPicture(ImDrawList* draw, rex::ui::ImGuiDrawer* drawer, const std::string& url, ImVec2 center,
                 float diameter, float alpha) {
  const auto picture = nhl::lobby_pictures::PictureFor(url);
  rex::ui::ImmediateTexture* texture = picture ? TextureOf(drawer, *picture) : nullptr;
  if (!texture) return false;
  const float r = diameter / 2;
  draw->AddImageRounded(reinterpret_cast<ImTextureID>(texture), ImVec2(center.x - r, center.y - r),
                        ImVec2(center.x + r, center.y + r), ImVec2(0, 0), ImVec2(1, 1),
                        IM_COL32(255, 255, 255, int(255 * alpha)), r);
  return true;
}

void DrawPerson(ImDrawList* draw, rex::ui::ImGuiDrawer* drawer, const std::string& name, ImVec2 center,
                float diameter, float alpha, ImU32 disc, ImU32 ink, ImFont* font) {
  const float r = diameter / 2;
  const auto picture = nhl::lobby_pictures::PictureForName(name);
  if (rex::ui::ImmediateTexture* texture = picture ? TextureOf(drawer, *picture) : nullptr) {
    draw->AddImageRounded(reinterpret_cast<ImTextureID>(texture), ImVec2(center.x - r, center.y - r),
                          ImVec2(center.x + r, center.y + r), ImVec2(0, 0), ImVec2(1, 1),
                          IM_COL32(255, 255, 255, int(255 * alpha)), r);
    return;
  }
  const ImU32 a = ImU32(255 * alpha * ((disc >> IM_COL32_A_SHIFT) & 0xFF) / 255) << IM_COL32_A_SHIFT;
  draw->AddCircleFilled(center, r, (disc & ~IM_COL32_A_MASK) | a, 32);
  const char letter[2] = {char(std::toupper(static_cast<unsigned char>(name.empty() ? '?' : name[0]))), 0};
  if (!font) font = ImGui::GetFont();
  const float size = diameter * 0.46f;
  const ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0, letter);
  draw->AddText(font, size, ImVec2(center.x - extent.x / 2, center.y - extent.y / 2),
                (ink & ~IM_COL32_A_MASK) | (ImU32(255 * alpha) << IM_COL32_A_SHIFT), letter);
}

void DrawNameHalo(ImDrawList* draw, ImFont* font, float size, ImVec2 at, uint32_t rgb, float alpha, const char* text) {
  constexpr float kRings[2][2] = {{0.13f, 0.09f}, {0.06f, 0.18f}};  // radius per font size, opacity
  constexpr float kD = 0.7071f;
  constexpr float kTaps[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {kD, kD}, {-kD, kD}, {kD, -kD}, {-kD, -kD}};
  for (const auto& ring : kRings) {
    const ImU32 c = IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, int(255 * ring[1] * std::clamp(alpha, 0.0f, 1.0f)));
    for (const auto& tap : kTaps)
      draw->AddText(font, size, ImVec2(at.x + tap[0] * ring[0] * size, at.y + tap[1] * ring[0] * size), c, text);
  }
}

// The verified badge: a blue eight-point seal (a disc and two squares, one turned
// 45 degrees) with a white check mark, `diameter` across.
void DrawVerifiedBadge(ImDrawList* draw, ImVec2 center, float diameter, float alpha) {
  constexpr ImU32 kSeal = IM_COL32(29, 155, 240, 255), kCheck = IM_COL32(255, 255, 255, 255);
  const ImU32 a = ImU32(255 * std::clamp(alpha, 0.0f, 1.0f)) << IM_COL32_A_SHIFT;
  const ImU32 seal = (kSeal & ~IM_COL32_A_MASK) | a, check = (kCheck & ~IM_COL32_A_MASK) | a;
  const float r = diameter / 2;
  // Squares whose corners reach the seal's points; the disc fills between them.
  const float h = r * 0.71f;  // half side of each square: corners at h * sqrt(2), about r
  draw->AddQuadFilled(ImVec2(center.x - h, center.y - h), ImVec2(center.x + h, center.y - h),
                      ImVec2(center.x + h, center.y + h), ImVec2(center.x - h, center.y + h), seal);
  const float d = h * 1.4142f;
  draw->AddQuadFilled(ImVec2(center.x, center.y - d), ImVec2(center.x + d, center.y),
                      ImVec2(center.x, center.y + d), ImVec2(center.x - d, center.y), seal);
  draw->AddCircleFilled(center, r * 0.9f, seal, 32);
  const ImVec2 points[3] = {ImVec2(center.x - r * 0.42f, center.y + r * 0.02f),
                            ImVec2(center.x - r * 0.12f, center.y + r * 0.32f),
                            ImVec2(center.x + r * 0.44f, center.y - r * 0.30f)};
  draw->AddPolyline(points, 3, check, ImDrawFlags_None, std::max(1.0f, r * 0.24f));
}

NhlLobbyPictures::NhlLobbyPictures(rex::ui::ImGuiDrawer* drawer)
    : rex::ui::ImGuiDialog(drawer), drawer_(drawer) {}

void NhlLobbyPictures::OnDraw(ImGuiIO& io) {
  const auto cards = nhl::lobby_pictures::Cards();
  const auto labels = nhl::lobby_pictures::Current();
  if (labels.empty() && cards.empty()) return;
  // The game image fills the window's width or height, centred (the presenter's letterbox).
  const float scale = std::min(io.DisplaySize.x / kMenuWidth, io.DisplaySize.y / kMenuHeight);
  const ImVec2 origin((io.DisplaySize.x - kMenuWidth * scale) / 2, (io.DisplaySize.y - kMenuHeight * scale) / 2);
  ImDrawList* draw = ImGui::GetBackgroundDrawList();
  // The player cards: the card's player's equipped background over the whole card (EA's avatar
  // placeholder and the stats panel), then the card's text again over it.
  for (const auto& card : cards) {
    namespace bg = nhl::ui::scorer_backgrounds;
    const ImVec2 b0(origin.x + card.x0 * scale, origin.y + card.y0 * scale);
    const ImVec2 b1(origin.x + card.x1 * scale, origin.y + card.y1 * scale);
    const auto tag = nhl::name_tags::ForGamertag(card.gamertag);
    const std::string id = bg::ForGamertag(card.gamertag);
    {  // What each card shows, when it changes (tools/e2e/lobby_card_background.ps1).
      static std::unordered_map<std::string, std::string> logged;
      const std::string now = fmt::format("{} ({} texts)", id, card.texts.size());
      if (std::string& was = logged[card.gamertag]; was != now) {
        was = now;
        REXLOG_INFO("[card-bg] {} shows {}", card.gamertag, now);
      }
    }
    // The backgrounds are made for a 1080p banner: s is 1 at 1080p, as there.
    const float s = scale * kMenuHeight / 1080.0f;
    draw->PushClipRect(b0, b1, true);
    draw->AddRectFilled(b0, b1, IM_COL32(0, 0, 0, int(255 * card.alpha)));  // hide the game's card under see-through art
    bg::Canvas canvas{draw, b0, b1, s, card.alpha, ImGui::GetTime(), tag ? tag->color : 0xF26A21u,
                      ChatFont() ? ChatFont() : ImGui::GetFont(), bg::PictureColorOf(card.gamertag)};
    // The centrepiece (Tournament Champion's cup) in the old picture square (Player Stats: the right end), off the text.
    canvas.focus_min = ImVec2(origin.x + card.picture_x0 * scale, b0.y);
    canvas.focus_max = ImVec2(origin.x + card.picture_x1 * scale, b1.y);
    bg::Find(id).draw(canvas);
    draw->PopClipRect();
    // The card's text, in the menu fonts, where the game draws it: the gamertag bold and white,
    // the labels (PTS, GP) light grey, the numbers white; a soft shadow keeps them readable on
    // the brighter backgrounds.
    const rinkside::Fonts& fonts = rinkside::GetFonts();
    for (const auto& t : card.texts) {
      ImFont* font = t.role == nhl::lobby_pictures::CardText::kName ? fonts.bold : fonts.semibold;
      if (!font) font = ImGui::GetFont();
      const float size = t.size * scale * (t.role == nhl::lobby_pictures::CardText::kName ? 0.98f : 0.92f);
      const ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0, t.text.c_str());
      const float l = origin.x + t.x0 * scale, r = origin.x + t.x1 * scale;
      const float x = t.align == 1 ? r - extent.x : t.align == 2 ? (l + r - extent.x) / 2 : l;
      const float y = origin.y + t.y * scale + (t.size * scale - size) * 0.5f;
      const auto leader = t.role == nhl::lobby_pictures::CardText::kName ? nhl::lobby_pictures::LeaderColor(card.gamertag)
                                                                         : std::nullopt;
      const uint32_t rgb = leader ? *leader : t.role == nhl::lobby_pictures::CardText::kLabel ? 0xC4C9CF : 0xFFFFFF;
      const auto col = [&](uint32_t c, float a) {
        return IM_COL32((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, int(255 * a * card.alpha));
      };
      const float off = std::max(1.0f, scale);
      draw->AddText(font, size, ImVec2(x + off, y + off), col(0x000000, 0.55f), t.text.c_str());
      if (leader) DrawNameHalo(draw, font, size, ImVec2(x, y), rgb, card.alpha, t.text.c_str());
      draw->AddText(font, size, ImVec2(x, y), col(rgb, 1.0f), t.text.c_str());
    }
  }
  for (const auto& label : labels) {
    const float d = label.size * scale, r = d / 2;
    const ImVec2 center(origin.x + label.x * scale + r, origin.y + label.y * scale);
    rex::ui::ImmediateTexture* texture = label.picture ? TextureOf(drawer_, *label.picture) : nullptr;
    if (texture) {
      draw->AddImageRounded(reinterpret_cast<ImTextureID>(texture), ImVec2(center.x - r, center.y - r),
                            ImVec2(center.x + r, center.y + r), ImVec2(0, 0), ImVec2(1, 1),
                            IM_COL32(255, 255, 255, int(255 * label.alpha)), r);
    } else {
      const ImU32 a = ImU32(255 * label.alpha) << IM_COL32_A_SHIFT;
      draw->AddCircleFilled(center, r, (kLetterDisc & ~IM_COL32_A_MASK) | a, 32);
      const char letter[2] = {char(std::toupper(static_cast<unsigned char>(label.name.empty() ? '?' : label.name[0]))),
                              0};
      ImFont* font = ChatFont() ? ChatFont() : ImGui::GetFont();
      const float size = d * 0.58f;
      const ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0, letter);
      draw->AddText(font, size, ImVec2(center.x - extent.x / 2, center.y - extent.y / 2),
                    (kLetterInk & ~IM_COL32_A_MASK) | a, letter);
    }
    if (label.verified && label.badge_size > 0) {
      const float bd = label.badge_size * scale;
      DrawVerifiedBadge(draw, ImVec2(origin.x + label.badge_x * scale + bd / 2, center.y), bd, label.alpha);
    }
  }
}

}  // namespace nhl::ui
