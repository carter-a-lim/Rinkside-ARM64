// Match bindings belong to the UI thread. The input hook receives
// only the resolved stick directions and button bits, as it does for menu keys.
#pragma once

#ifdef __APPLE__
#include <SDL3/SDL_scancode.h>
#elif defined(_WIN32)
#include <windows.h>
#endif
#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>
#include "shared/input/menu_kbm.h"
#include "shared/renderer/core/nhl_settings.h"
#include "shared/renderer/core/rinkside_style.h"

namespace nhl::match_keys {

enum Action {
  kA, kB, kX, kY, kLB, kRB, kLT, kRT, kL3, kR3, kStart, kBack,
  kSkateUp, kSkateDown, kSkateLeft, kSkateRight,
  kStickUp, kStickDown, kStickLeft, kStickRight,
  kUp, kDown, kLeft, kRight, kAltB, kAltB2, kAltY, kChat, kCount
};

using Layout = std::array<ImGuiKey, kCount>;
constexpr Layout kDefaults{
    ImGuiKey_Space, ImGuiKey_F, ImGuiKey_X, ImGuiKey_Y, ImGuiKey_Q, ImGuiKey_E,
    ImGuiKey_1, ImGuiKey_3, ImGuiKey_C, ImGuiKey_M, ImGuiKey_Tab, ImGuiKey_H,
    ImGuiKey_W, ImGuiKey_S, ImGuiKey_A, ImGuiKey_D,
    ImGuiKey_I, ImGuiKey_K, ImGuiKey_J, ImGuiKey_L,
    ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_LeftArrow, ImGuiKey_RightArrow,
    ImGuiKey_Escape, ImGuiKey_Backspace, ImGuiKey_R, ImGuiKey_Enter};
constexpr const char* kLabels[] = {
    "A", "B", "X", "Y", "Left bumper", "Right bumper", "Left trigger", "Right trigger",
    "Left stick click", "Right stick click", "Start / pause", "Back",
    "Skate up", "Skate down", "Skate left", "Skate right",
    "Skill stick up", "Skill stick down", "Skill stick left", "Skill stick right",
    "D-pad up", "D-pad down", "D-pad left", "D-pad right", "B (alternate 1)", "B (alternate 2)", "Y (alternate)",
    "Open chat (online)"};
static_assert(std::size(kLabels) == kCount);

#ifdef __APPLE__
inline int VirtualKey(ImGuiKey key) {
  if (key >= ImGuiKey_A && key <= ImGuiKey_Z) return SDL_SCANCODE_A + (key - ImGuiKey_A);
  if (key >= ImGuiKey_1 && key <= ImGuiKey_9) return SDL_SCANCODE_1 + (key - ImGuiKey_1);
  if (key >= ImGuiKey_Keypad1 && key <= ImGuiKey_Keypad9) return SDL_SCANCODE_KP_1 + (key - ImGuiKey_Keypad1);
  switch (key) {
    case ImGuiKey_0: return SDL_SCANCODE_0;
    case ImGuiKey_Keypad0: return SDL_SCANCODE_KP_0;
    case ImGuiKey_Enter: return SDL_SCANCODE_RETURN;
    case ImGuiKey_Space: return SDL_SCANCODE_SPACE;
    case ImGuiKey_Tab: return SDL_SCANCODE_TAB;
    case ImGuiKey_Escape: return SDL_SCANCODE_ESCAPE;
    case ImGuiKey_Backspace: return SDL_SCANCODE_BACKSPACE;
    case ImGuiKey_UpArrow: return SDL_SCANCODE_UP;
    case ImGuiKey_DownArrow: return SDL_SCANCODE_DOWN;
    case ImGuiKey_LeftArrow: return SDL_SCANCODE_LEFT;
    case ImGuiKey_RightArrow: return SDL_SCANCODE_RIGHT;
    case ImGuiKey_LeftShift: return SDL_SCANCODE_LSHIFT;
    case ImGuiKey_LeftCtrl: return SDL_SCANCODE_LCTRL;
    case ImGuiKey_Insert: return SDL_SCANCODE_INSERT;
    case ImGuiKey_Delete: return SDL_SCANCODE_DELETE;
    case ImGuiKey_Home: return SDL_SCANCODE_HOME;
    case ImGuiKey_End: return SDL_SCANCODE_END;
    case ImGuiKey_PageUp: return SDL_SCANCODE_PAGEUP;
    case ImGuiKey_PageDown: return SDL_SCANCODE_PAGEDOWN;
    default: return 0;
  }
}
#else
// Only keys delivered by the SDK window and verifiable with GetAsyncKeyState.
// Function keys and Alt stay available to the overlay and Windows.
inline int VirtualKey(ImGuiKey key) {
  if (key >= ImGuiKey_A && key <= ImGuiKey_Z) return 'A' + (key - ImGuiKey_A);
  if (key >= ImGuiKey_0 && key <= ImGuiKey_9) return '0' + (key - ImGuiKey_0);
  if (key >= ImGuiKey_Keypad0 && key <= ImGuiKey_Keypad9) return VK_NUMPAD0 + (key - ImGuiKey_Keypad0);
  switch (key) {
    case ImGuiKey_Enter: return VK_RETURN;
    case ImGuiKey_Space: return VK_SPACE;
    case ImGuiKey_Tab: return VK_TAB;
    case ImGuiKey_Escape: return VK_ESCAPE;
    case ImGuiKey_Backspace: return VK_BACK;
    case ImGuiKey_UpArrow: return VK_UP;
    case ImGuiKey_DownArrow: return VK_DOWN;
    case ImGuiKey_LeftArrow: return VK_LEFT;
    case ImGuiKey_RightArrow: return VK_RIGHT;
    case ImGuiKey_LeftShift: return VK_SHIFT;
    case ImGuiKey_LeftCtrl: return VK_CONTROL;
    case ImGuiKey_Insert: return VK_INSERT;
    case ImGuiKey_Delete: return VK_DELETE;
    case ImGuiKey_Home: return VK_HOME;
    case ImGuiKey_End: return VK_END;
    case ImGuiKey_PageUp: return VK_PRIOR;
    case ImGuiKey_PageDown: return VK_NEXT;
    default: return 0;
  }
}

#endif

inline const std::vector<ImGuiKey>& Choices() {
  static const auto keys = [] {
    std::vector<ImGuiKey> list;
    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k)
      if (VirtualKey(ImGuiKey(k))) list.push_back(ImGuiKey(k));
    return list;
  }();
  return keys;
}

// Use key names so an ImGui enum change cannot shift saved bindings.
inline Layout Load(std::string_view text) {
  // Older layouts end at the last alternate key. Enter was reserved for chat.
  Layout layout = kDefaults;
  const int count = std::count(text.begin(), text.end(), ',') + 1;
  if (count != kCount && count != kChat) return kDefaults;
  const auto& choices = Choices();
  for (int i = 0; i < count; ++i) {
    const auto comma = text.find(',');
    const auto name = text.substr(0, comma);
    auto key = std::find_if(choices.begin(), choices.end(), [&](ImGuiKey k) { return name == ImGui::GetKeyName(k); });
    if (key == choices.end() || (count == kChat && *key == ImGuiKey_Enter) ||
        std::find(layout.begin(), layout.begin() + i, *key) != layout.begin() + i)
      return kDefaults;
    layout[i] = *key;
    if (comma != text.npos) text.remove_prefix(comma + 1);
  }
  return layout;
}

inline Layout& Current() {
  static Layout layout = Load(nhl::LoadString("keyboard_bindings", ""));
  return layout;
}

// Keep fixed menu controls usable when the chosen match key is also a menu
// action. T is the menu fallback, including when Enter confirms a tile.
template <class Pressed>
bool ChatPressed(bool gameplay, bool enter_selects, Pressed pressed) {
  const ImGuiKey key = Current()[kChat];
  if (!gameplay) {
    const bool reserved = std::find(kDefaults.begin(), kDefaults.begin() + kChat, key) !=
                          kDefaults.begin() + kChat || key == ImGuiKey_LeftShift ||
                          key == ImGuiKey_PageUp || key == ImGuiKey_PageDown;
    if (reserved || (key == ImGuiKey_Enter && enter_selects)) return pressed(ImGuiKey_T);
    if (key == ImGuiKey_Enter && pressed(ImGuiKey_T)) return true;
  }
  return pressed(key) || (key == ImGuiKey_Enter && pressed(ImGuiKey_KeypadEnter));
}

inline bool Save(const Layout& layout) {
  Current() = layout;
  std::string value;
  for (auto key : layout) {
    if (!value.empty()) value += ',';
    value += ImGui::GetKeyName(key);
  }
  nhl::SaveSetting("keyboard_bindings", value);
  return nhl::LoadString("keyboard_bindings", "") == value;
}

inline bool Assign(Action action, ImGuiKey key) {
  Layout next = Current();
  auto other = std::find(next.begin(), next.end(), key);
  if (other != next.end()) *other = next[action];
  next[action] = key;
  return Save(next);
}

inline bool Reset() { return Save(kDefaults); }

template <class KeyDown>
void Read(menu_kbm::Keys& keys, KeyDown down, const Layout& layout = Current()) {
  using namespace rex::input;
  auto held = [&](Action action) {
    const auto key = layout[action];
    return down(key, VirtualKey(key));
  };
  keys.lx = held(kSkateRight) - held(kSkateLeft);
  keys.ly = held(kSkateUp) - held(kSkateDown);
  keys.rx = held(kStickRight) - held(kStickLeft);
  keys.ry = held(kStickUp) - held(kStickDown);
  const int dx = held(kRight) - held(kLeft), dy = held(kUp) - held(kDown);
  if (dx < 0) keys.buttons |= X_INPUT_GAMEPAD_DPAD_LEFT;
  if (dx > 0) keys.buttons |= X_INPUT_GAMEPAD_DPAD_RIGHT;
  if (dy < 0) keys.buttons |= X_INPUT_GAMEPAD_DPAD_DOWN;
  if (dy > 0) keys.buttons |= X_INPUT_GAMEPAD_DPAD_UP;
  if (held(kA)) keys.buttons |= X_INPUT_GAMEPAD_A;
  if (held(kB) || held(kAltB) || held(kAltB2)) keys.buttons |= X_INPUT_GAMEPAD_B;
  if (held(kX)) keys.buttons |= X_INPUT_GAMEPAD_X;
  if (held(kY) || held(kAltY)) keys.buttons |= X_INPUT_GAMEPAD_Y;
  if (held(kLB)) keys.buttons |= X_INPUT_GAMEPAD_LEFT_SHOULDER;
  if (held(kRB)) keys.buttons |= X_INPUT_GAMEPAD_RIGHT_SHOULDER;
  if (held(kLT)) keys.triggers |= 1;
  if (held(kRT)) keys.triggers |= 2;
  if (held(kL3)) keys.buttons |= X_INPUT_GAMEPAD_LEFT_THUMB;
  if (held(kR3)) keys.buttons |= X_INPUT_GAMEPAD_RIGHT_THUMB;
  if (held(kStart)) keys.buttons |= X_INPUT_GAMEPAD_START;
  if (held(kBack)) keys.buttons |= X_INPUT_GAMEPAD_BACK;
}

// Keep the file format independent of the names shown in the dropdown.
inline const char* KeyLabel(ImGuiKey key) {
  switch (key) {
    case ImGuiKey_Enter: return "Enter";
    case ImGuiKey_UpArrow: return "Up arrow";
    case ImGuiKey_DownArrow: return "Down arrow";
    case ImGuiKey_LeftArrow: return "Left arrow";
    case ImGuiKey_RightArrow: return "Right arrow";
    case ImGuiKey_LeftShift: return "Left Shift";
    case ImGuiKey_LeftCtrl: return "Left Ctrl";
    case ImGuiKey_PageUp: return "Page Up";
    case ImGuiKey_PageDown: return "Page Down";
    default: return ImGui::GetKeyName(key);
  }
}

// Match the native Controller Settings title strip and its 1280 x 720 safe area.
// Return true through the closing frame so neither click nor Escape reaches the guest.
inline bool DrawControllerSettings(bool available) {
  static bool open = false, saved = true;
  if (!available) {
    open = false;
    return false;
  }
  const auto display = ImGui::GetIO().DisplaySize;
  const float scale = std::min(display.x / 1280, display.y / 720);
  if (scale <= 0) return open;
  const auto at = [&](float x, float y) {
    return ImVec2((display.x - 1280 * scale) / 2 + x * scale, (display.y - 720 * scale) / 2 + y * scale);
  };
  const auto& fonts = rinkside::GetFonts();
  constexpr auto red = IM_COL32(198, 15, 45, 255), ink = IM_COL32(17, 18, 22, 255);
  constexpr auto white = IM_COL32_WHITE, muted = IM_COL32(198, 203, 213, 255);
  if (!open) {
    auto* draw = ImGui::GetBackgroundDrawList();
    const auto lo = at(892, 44), hi = at(1120, 78);
    const bool hover = !ImGui::GetIO().WantCaptureMouse && ImGui::IsMouseHoveringRect(lo, hi, false);
    draw->AddRectFilled(lo, hi, hover ? ink : red);
    const char* label = "KEYBOARD SETTINGS";
    auto* font = fonts.bold ? fonts.bold : ImGui::GetFont();
    const auto size = font->CalcTextSizeA(17 * scale, FLT_MAX, 0, label);
    draw->AddText(font, 17 * scale, {(lo.x + hi.x - size.x) / 2, (lo.y + hi.y - size.y) / 2}, white, label);
    open = hover && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    return open;
  }

  const bool popup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
  ImGui::GetBackgroundDrawList()->AddRectFilled({0, 0}, display, IM_COL32(0, 0, 0, 116));
  ImGui::SetNextWindowPos(at(151, 39));
  ImGui::SetNextWindowSize({978 * scale, 552 * scale});
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {7 * scale, 5 * scale});
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {6 * scale, 6 * scale});
  ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 11 * scale);
  ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(74, 81, 95, 255));
  ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ink);
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, muted);
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, white);
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, red);
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ink);
  ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(34, 37, 44, 255));
  ImGui::PushStyleColor(ImGuiCol_Text, white);
  ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(49, 53, 62, 255));
  ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(64, 69, 80, 255));
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, red);
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, red);
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, red);
  ImGui::PushStyleColor(ImGuiCol_HeaderHovered, red);
  ImGui::PushStyleColor(ImGuiCol_Header, IM_COL32(74, 81, 95, 255));
  ImGui::PushFont(fonts.regular, 16 * scale);
  if (ImGui::Begin("##keyboard_settings", nullptr, ImGuiWindowFlags_NoDecoration |
                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(at(151, 39), at(1129, 83), white);
    draw->AddRectFilled(at(151, 83), at(1129, 86), red);
    draw->AddText(fonts.bold, 21 * scale, at(176, 51), ink, "KEYBOARD SETTINGS");
    ImGui::SetCursorScreenPos(at(994, 44));
    if (ImGui::Button("Back", {126 * scale, 34 * scale}) ||
        (!popup && ImGui::IsKeyPressed(ImGuiKey_Escape, false))) open = false;

    const auto& choices = Choices();
    static const auto names = [] {
      std::vector<const char*> list;
      for (auto key : Choices()) list.push_back(KeyLabel(key));
      return list;
    }();
    auto binding = [&](float x, float y, Action action) {
      if (action <= kY) {
        constexpr ImU32 colors[] = {IM_COL32(90, 173, 48, 255), IM_COL32(212, 48, 57, 255),
                                    IM_COL32(47, 124, 211, 255), IM_COL32(248, 196, 48, 255)};
        draw->AddCircleFilled(at(x + 11, y + 13), 11 * scale, colors[action]);
        draw->AddText(fonts.bold, 16 * scale, at(x + 5, y + 5), action == kY ? ink : white, kLabels[action]);
      } else {
        draw->AddText(fonts.regular, 16 * scale, at(x, y + 5), white, kLabels[action]);
      }
      ImGui::SetCursorScreenPos(at(x + 154, y));
      ImGui::SetNextItemWidth(134 * scale);
      ImGui::PushID(action);
      int picked = int(std::find(choices.begin(), choices.end(), Current()[action]) - choices.begin());
      if (ImGui::Combo("##key", &picked, names.data(), int(names.size())))
        saved = Assign(action, choices[picked]);
      ImGui::PopID();
    };
    auto group = [&](float x, float y, const char* title, Action first) {
      draw->AddText(fonts.bold, 16 * scale, at(x, y), muted, title);
      for (int i = 0; i < 4; ++i) binding(x, y + 25 + i * 33, Action(first + i));
    };
    group(176, 96, "FACE BUTTONS", kA);
    group(496, 96, "SKATING", kSkateUp);
    group(816, 96, "SKILL STICK", kStickUp);
    group(176, 260, "BUMPERS & TRIGGERS", kLB);
    group(496, 260, "STICK CLICKS & MENU", kL3);
    group(816, 260, "D-PAD", kUp);
    draw->AddText(fonts.bold, 16 * scale, at(176, 426), muted, "ALTERNATE KEYS & CHAT");
    for (int i = 0; i < 3; ++i) binding(176 + 320 * i, 450, Action(kAltB + i));
    binding(176, 483, kChat);
    draw->AddText(fonts.regular, 16 * scale, at(496, 488), muted,
                  "Enter sends a message. Esc closes chat.");

    draw->AddRectFilled(at(151, 518), at(1129, 591), IM_COL32(28, 30, 36, 255));
    const char* hint = !saved ? "Couldn't save changes. These keys work for this session only." :
        !menu_kbm::Enabled() ? "Enable keyboard controls in the launcher to use these keys." :
        "Changes save automatically. Choosing a key in use swaps the two keys.";
    draw->AddText(fonts.regular, 16 * scale, at(176, 546), white, hint);
    ImGui::SetCursorScreenPos(at(876, 535));
    if (ImGui::Button("Restore keyboard defaults", {228 * scale, 38 * scale})) saved = Reset();
  }
  ImGui::End();
  ImGui::PopFont();
  ImGui::PopStyleColor(15);
  ImGui::PopStyleVar(5);
  return true;
}

}  // namespace nhl::match_keys
