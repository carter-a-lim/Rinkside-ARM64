// Controller button icons (see ps_buttons.h).
//
// The menus draw every button prompt from one set of icon movies, named the PlayStation way
// (fe/ion/external/cafe/artassets/icons: x, c, s, t, l1, r2, str, ...), which import the
// platform's pictures from fe/ion/external/ion_sports07/platform/proxy/art (a, b, x, y, lb, rt,
// start, select, hud, l3, las_*, ras_*, dpad_*, controllers). The Xbox 360 game only ships
// Xbox pictures there, so with a PlayStation controller each one is served redrawn as it is
// opened (shared/frontend/branding_assets.cpp ControllerButton, RinkSide's own art from
// tools/content/ps_button_art.py). With a Switch pad (NHL_BUTTON_ICONS=switch) the four face
// buttons are served as the swapped Xbox pictures (a<->b, x<->y): the pad's bottom button is
// labelled B and its right button A, and the input stays positional (bottom = the game's A),
// so the prompt shows the label of the button the player presses.
//
// The controller is found the way Windows lists it: a HID game controller (Raw Input,
// usage page 1, gamepad or joystick) made by Sony (vendor 054C), wired or Bluetooth: DualShock 3
// (with its driver), DualShock 4, DualSense, DualSense Edge. (SDL, which the SDK's input
// driver uses, is linked into the runtime and not exported, so it cannot be asked.) A
// PlayStation-style pad from another maker counts as other. The answer is taken when an icon
// file is opened (kept for a second, as a screen opens many at once); the game keeps a screen's icons once loaded, so a controller plugged in
// later shows on the screens loaded after it.

#include "shared/input/ps_buttons.h"
#include "offline/mods/mods.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifdef __APPLE__
#include <SDL3/SDL.h>
#else
#include <windows.h>
#endif

#include <atomic>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <rex/logging.h>

#include "shared/frontend/branding.h"

namespace nhl::ps_buttons {
namespace {

#ifndef __APPLE__
constexpr USHORT kSony = 0x054C;

// The Sony controller's name by product id, for the log.
const char *SonyModel(DWORD product) {
  switch (product) {
    case 0x0268: return "DualShock 3";
    case 0x05C4: case 0x09CC: case 0x0BA0: return "DualShock 4";
    case 0x0CE6: return "DualSense";
    case 0x0DF2: return "DualSense Edge";
    default: return "Sony controller";
  }
}
#endif

enum class ForcedSet { Auto, Xbox, PlayStation, Switch };

ForcedSet Forced() {
  static const ForcedSet forced = [] {
    const char *v = std::getenv("NHL_BUTTON_ICONS");
    if (!v || !*v) return ForcedSet::Auto;
    std::string s(v);
    for (auto &c : s) c = char(std::tolower(uint8_t(c)));
    if (s == "playstation" || s == "ps") return ForcedSet::PlayStation;
    if (s == "xbox") return ForcedSet::Xbox;
    if (s == "switch") return ForcedSet::Switch;
    return ForcedSet::Auto;
  }();
  return forced;
}

constexpr std::string_view kArt = "fe\\ion\\external\\ion_sports07\\platform\\proxy\\art\\";

bool StartsWithCi(std::string_view s, std::string_view prefix) {
  if (s.size() < prefix.size()) return false;
  for (size_t i = 0; i < prefix.size(); ++i)
    if (std::tolower(uint8_t(s[i])) != std::tolower(uint8_t(prefix[i]))) return false;
  return true;
}

}  // namespace

// The Switch label of an Xbox face button: the pad's bottom button is B, right A, left Y, top X.
std::string_view ArtStem(Icons icons, std::string_view stem) {
  if (icons != Icons::Switch) return stem;
  if (stem == "a") return "b";
  if (stem == "b") return "a";
  if (stem == "x") return "y";
  if (stem == "y") return "x";
  return stem;
}

bool PlayStationPad() {
  const ForcedSet forced = Forced();
  if (forced != ForcedSet::Auto) return forced == ForcedSet::PlayStation;
  // A screen opens dozens of icon files at once: list the devices at most once a second.
#ifdef __APPLE__
  static std::atomic<uint64_t> checked{0};
  static std::atomic<bool> sony{false};
  const auto now = SDL_GetTicks();
  if (now >= checked.load()) {
    int count = 0;
    auto* pads = SDL_GetGamepads(&count);
    bool found = false;
    for (int i = 0; pads && i < count; ++i) {
      const auto type = SDL_GetGamepadTypeForID(pads[i]);
      found |= type == SDL_GAMEPAD_TYPE_PS3 || type == SDL_GAMEPAD_TYPE_PS4 || type == SDL_GAMEPAD_TYPE_PS5;
    }
    SDL_free(pads);
    sony.store(found);
    checked.store(now + 1000);
  }
  return sony.load();
#else
  static std::atomic<ULONGLONG> checked_at{0};
  static std::atomic<bool> last{false};
  const ULONGLONG now = GetTickCount64();
  if (const ULONGLONG at = checked_at.load(); at && now - at < 1000) return last.load();
  UINT count = 0;
  if (GetRawInputDeviceList(nullptr, &count, sizeof(RAWINPUTDEVICELIST)) != 0 || !count) count = 0;
  std::vector<RAWINPUTDEVICELIST> devices(count);
  if (count && GetRawInputDeviceList(devices.data(), &count, sizeof(RAWINPUTDEVICELIST)) == UINT(-1)) count = 0;
  bool ps = false;
  unsigned pads = 0;
  const char *which = "";
  for (UINT i = 0; i < count && !ps; ++i) {
    if (devices[i].dwType != RIM_TYPEHID) continue;
    RID_DEVICE_INFO info{};
    info.cbSize = sizeof(info);
    UINT size = sizeof(info);
    if (GetRawInputDeviceInfoW(devices[i].hDevice, RIDI_DEVICEINFO, &info, &size) == UINT(-1)) continue;
    const auto &hid = info.hid;
    if (hid.usUsagePage != 1 || (hid.usUsage != 4 && hid.usUsage != 5)) continue;  // joystick, gamepad
    ++pads;
    if (hid.dwVendorId == kSony) ps = true, which = SonyModel(hid.dwProductId);
  }
  static std::atomic<int> logged{-1};
  if (logged.exchange(ps) != int(ps)) {
    if (ps) REXLOG_INFO("[ps-buttons] {}: PlayStation button icons", which);
    else REXLOG_INFO("[ps-buttons] no PlayStation controller ({} HID game controller(s)): Xbox button icons", pads);
  }
  last.store(ps);
  checked_at.store(now);
  return ps;
#endif
}

Icons ActiveIcons() {
  switch (Forced()) {
    case ForcedSet::PlayStation: return Icons::PlayStation;
    case ForcedSet::Xbox: return Icons::Xbox;
    case ForcedSet::Switch: return Icons::Switch;
    default: break;
  }
  return PlayStationPad() ? Icons::PlayStation : Icons::Xbox;
}

bool SwitchPad() { return ActiveIcons() == Icons::Switch; }

std::shared_ptr<const std::vector<uint8_t>> Serve(std::string_view path, const std::filesystem::path &host) {
  if (!StartsWithCi(path, kArt) || path.size() <= kArt.size() + 4) return nullptr;
  std::string stem(path.substr(kArt.size()));
  for (auto &c : stem) c = char(std::tolower(uint8_t(c)));
  if (stem.size() < 5 || stem.compare(stem.size() - 4, 4, ".big") != 0 || stem.find('\\') != std::string::npos)
    return nullptr;
  stem.resize(stem.size() - 4);
  const Icons icons = ActiveIcons();
  const bool sony = icons == Icons::PlayStation;
  const bool face = stem.size() == 1 && std::string_view("abxy").find(stem[0]) != std::string_view::npos;
  if (!sony && !face) return nullptr;
  if (nhl::mods::Provides(path)) return nullptr;
  // Switch: the face-button prompts show the pad's own labels, the swapped Xbox pictures.
  const std::string_view mapped = ArtStem(icons, stem);
  const bool swapped = mapped != stem;
  const std::string art(mapped);
  const auto key = (sony ? "ps/" : icons == Icons::Switch ? "switch/" : "xbox/") + stem;
  // Each icon is redrawn once and kept (a few KB each); one that stays is remembered as such.
  static std::mutex mu;
  static std::unordered_map<std::string, std::shared_ptr<const std::vector<uint8_t>>> made;
  std::lock_guard<std::mutex> guard(mu);
  if (auto it = made.find(key); it != made.end()) return it->second;
  if (icons == Icons::Switch) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true))
      REXLOG_INFO("[ps-buttons] Switch button icons: A/B and X/Y swapped (bottom B, right A, left Y, top X)");
  }
  // The icon's own archive carries its placement in the prompt movie (a.big's icon sits at
  // (86,155), b.big's at (191,171)): keep the stem's archive and redraw its texture with the
  // swapped letter, or the icon lands where the other button's prompt is and disappears.
  std::ifstream in(host, std::ios::binary);
  const std::vector<uint8_t> raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  std::shared_ptr<const std::vector<uint8_t>> out;
  if (!raw.empty()) {
    // The native menu redraws the Xbox face art; Switch redraws the swapped letter.
    out = nhl::branding::ControllerButton(raw, art, sony);
    if (!out && swapped) {
      std::ifstream other(host.parent_path() / (art + ".big"), std::ios::binary);
      const std::vector<uint8_t> swapped_raw((std::istreambuf_iterator<char>(other)),
                                              std::istreambuf_iterator<char>());
      if (!swapped_raw.empty()) out = std::make_shared<std::vector<uint8_t>>(swapped_raw);
    }
  }
  if (out) {
    if (sony) REXLOG_INFO("[ps-buttons] {}: PlayStation icon", stem);
    else if (swapped) REXLOG_INFO("[ps-buttons] {}: Switch icon ({} art)", stem, art);
    else REXLOG_INFO("[ps-buttons] {}: Xbox icon", stem);
    // Test: NHL_PS_BUTTONS_DUMP=<dir> also writes each redrawn icon file there
    // (tools/e2e/ps_button_icons.ps1 makes a contact sheet of them).
    if (const char *dump = std::getenv("NHL_PS_BUTTONS_DUMP"); (sony || swapped) && dump && *dump) {
      std::error_code ec;
      std::filesystem::create_directories(dump, ec);
      std::ofstream(std::filesystem::path(dump) / (stem + ".big"), std::ios::binary)
          .write(reinterpret_cast<const char *>(out->data()), std::streamsize(out->size()));
    }
  }
  made[key] = out;
  return out;
}

}  // namespace nhl::ps_buttons
