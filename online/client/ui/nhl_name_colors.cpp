#include "online/client/ui/nhl_name_colors.h"

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <mutex>
#include <optional>
#include <thread>

#include <imgui.h>
#include <rex/logging.h>

#include "online/client/profile/account.h"
#include "online/client/profile/name_tags.h"
#include "shared/renderer/core/rinkside_style.h"

namespace nhl::ui::name_colors {
namespace {
struct Shared {
  std::mutex mutex;
  std::string user;  // whose colours these are
  std::optional<nhl::account::NameColors> colors;
  std::optional<std::chrono::steady_clock::time_point> at;  // last asked for
  bool fetching = false;
  std::string pending, error;  // a pick on its way; why the last one didn't take
};
Shared& State() {
  static Shared s;
  return s;
}

// Asks for the colours when they are a minute old, on a thread of its own. Call with the lock held.
void Refresh(Shared& s, const std::string& user) {
  const auto now = std::chrono::steady_clock::now();
  if (s.user != user) {
    s.user = user;
    s.colors.reset();
    s.error.clear();
    s.at.reset();
  }
  if (s.fetching || !s.pending.empty() || (s.at && now - *s.at < std::chrono::seconds(60))) return;
  s.fetching = true;
  s.at = now;
  std::thread([user] {
    auto got = nhl::account::FetchNameColors();
    Shared& s = State();
    std::lock_guard lock(s.mutex);
    s.fetching = false;
    // One asked for before a pick (which clears `at`) would undo what is shown.
    if (got && s.user == user && s.pending.empty() && s.at) s.colors = std::move(got);
  }).detach();
}

// Call with the lock held.
void Pick(Shared& s, const std::string& user, const std::string& id) {
  s.pending = id;
  s.error.clear();
  std::thread([user, id] {
    const std::string error = nhl::account::EquipNameColor(id);
    REXLOG_INFO("[name-color] pick {}: {}", id, error.empty() ? "ok" : error);
    if (error.empty()) nhl::name_tags::Forget(user);  // your own name changes at once
    Shared& s = State();
    std::lock_guard lock(s.mutex);
    s.pending.clear();
    if (s.user != user) return;
    s.error = error;
    if (error.empty() && s.colors) s.colors->equipped = id;
    s.at.reset();
  }).detach();
}

ImU32 Rgb(uint32_t rgb, float alpha) {
  return IM_COL32(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255, int(255 * alpha));
}
}  // namespace

void Draw(const std::string& user, ImFont* bold) {
  using rinkside::Px;
  Shared& s = State();
  std::lock_guard lock(s.mutex);
  Refresh(s, user);
  if (!s.colors || s.colors->list.empty()) return;
  const rinkside::Palette& pal = rinkside::P();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (!bold) bold = ImGui::GetFont();

  ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.6f));
  ImGui::PushFont(bold, ImGui::GetFontSize() * 1.25f);
  ImGui::TextUnformatted("Name color");
  ImGui::PopFont();
  rinkside::Note("Your gamertag on the ice and in chat, as everyone sees it.");
  ImGui::Dummy(ImVec2(0, Px(6)));

  const std::string on = s.pending.empty() ? s.colors->equipped : s.pending;
  const float avail = ImGui::GetContentRegionAvail().x, gap = Px(12);
  const int columns = std::max(1, int((avail + gap) / (Px(200) + gap)));
  const float w = (avail - gap * float(columns - 1)) / float(columns), ice = Px(56);
  const float name_size = ImGui::GetFontSize() * 0.95f, note_size = ImGui::GetFontSize() * 0.74f;
  const float h = ice + Px(8) + name_size + Px(2) + note_size * 2.3f;
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  std::string pick;
  int i = 0;
  for (const auto& c : s.colors->list) {
    const ImVec2 a(origin.x + (w + gap) * float(i % columns), origin.y + (h + gap) * float(i / columns));
    ++i;
    ImGui::SetCursorScreenPos(a);
    ImGui::PushID(c.id.c_str());
    const bool pressed = ImGui::InvisibleButton("##name_color", ImVec2(w, h), ImGuiButtonFlags_EnableNav);
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
    ImGui::PopID();
    if (pressed && c.unlocked && c.id != on && s.pending.empty()) pick = c.id;

    // The ice, whatever the menu's theme: the colours are made to read on it.
    const ImVec2 b(a.x + w, a.y + ice);
    const float fade = c.unlocked ? 1.0f : 0.4f;
    dl->AddRectFilled(a, b, IM_COL32(238, 243, 247, int(255 * fade)), Px(10));
    if (c.id == on) dl->AddRect(a, b, rinkside::U32(pal.good), Px(10), 0, Px(3));
    else if (hot) dl->AddRect(a, b, rinkside::U32(pal.ink3), Px(10), 0, Px(2));
    float size = ImGui::GetFontSize() * 1.15f;
    ImVec2 text = bold->CalcTextSizeA(size, FLT_MAX, 0, user.c_str());
    if (const float room = w - Px(20); text.x > room) {
      size *= room / text.x;
      text = bold->CalcTextSizeA(size, FLT_MAX, 0, user.c_str());
    }
    const ImVec2 at(a.x + (w - text.x) / 2, a.y + (ice - text.y) / 2);
    if (c.glow) {
      for (const float r : {Px(3.5f), Px(2.0f)})
        for (int k = 0; k < 12; ++k) {
          const float turn = float(k) * 6.28318f / 12;
          dl->AddText(bold, size, ImVec2(at.x + std::cos(turn) * r, at.y + std::sin(turn) * r), Rgb(*c.glow, 0.13f * fade),
                      user.c_str());
        }
    }
    dl->AddText(bold, size, at, Rgb(c.color, fade), user.c_str());

    float y = b.y + Px(8);
    dl->AddText(bold, name_size, ImVec2(a.x, y), rinkside::U32(c.unlocked ? pal.ink : pal.ink2), c.name.c_str());
    y += name_size + Px(2);
    const char* note = c.id == on ? (s.pending.empty() ? "In use" : "Putting it on...") : c.how.c_str();
    dl->AddText(ImGui::GetFont(), note_size, ImVec2(a.x, y), rinkside::U32(c.id == on ? pal.good : pal.ink3), note, nullptr, w);
  }
  const int rows = (i + columns - 1) / columns;
  ImGui::SetCursorScreenPos(origin);
  ImGui::Dummy(ImVec2(avail, (h + gap) * float(rows) - gap));
  if (!s.error.empty()) rinkside::Note(("Couldn't change it: " + s.error).c_str());
  if (!pick.empty()) Pick(s, user, pick);
}
}  // namespace nhl::ui::name_colors
