// Persisted enhancement settings — a tiny key=value file next to the exe so the
// overlay's choices survive a restart. Restart-required cvars (supersampling,
// fullscreen, monitor) are read at launch in OnPreSetup and rewritten whenever
// the overlay changes them.
//
// Kept header-only + dependency-light so both the app (OnPreSetup, reads) and the
// overlay TU (writes) can use it. Writes are read-modify-write over the whole
// file so unrelated keys are preserved (a blind truncate would drop them).

#pragma once

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <system_error>

#ifndef __APPLE__
#include <rex/filesystem.h>  // rex::filesystem::GetExecutableFolder
#endif

namespace nhl {

inline std::filesystem::path SettingsPath() {
#ifdef __APPLE__
  // The Mac wrapper keeps graphics preferences outside individual online saves.
  if (const char* root = std::getenv("RINKSIDE_SETTINGS_ROOT"); root && *root)
    return std::filesystem::path(root) / "nhl_enhancements.ini";
  return std::filesystem::current_path() / "nhl_enhancements.ini";
#else
  return rex::filesystem::GetExecutableFolder() / "nhl_enhancements.ini";
#endif
}

// Read the whole ini into an ordered key->value map (last value wins on dupes).
inline std::map<std::string, std::string> LoadSettings() {
  std::map<std::string, std::string> kv;
  std::ifstream f(SettingsPath());
  if (!f) return kv;
  std::string line;
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();  // a file saved with Windows line ends
    const auto eq = line.find('=');
    if (eq == std::string::npos) continue;
    kv[line.substr(0, eq)] = line.substr(eq + 1);
  }
  return kv;
}

// Upsert a single key, preserving every other key already in the file. Written to a
// temporary file and renamed over the ini, so a crash never leaves it empty.
inline void SaveSetting(const std::string& key, const std::string& value) {
  const std::filesystem::path path = SettingsPath();
  std::error_code ec;
  // A file that is there but can't be opened now (the launcher writing it) would read
  // as empty and the save would drop every other key: skip this save instead.
  if (std::filesystem::exists(path, ec) && !std::ifstream(path)) return;
  auto kv = LoadSettings();
  // A line break in a value (a player's name in the mute list) would start a new key.
  const auto one_line = [](std::string s) {
    s.erase(std::remove_if(s.begin(), s.end(), [](char c) { return c == '\r' || c == '\n'; }), s.end());
    return s;
  };
  kv[one_line(key)] = one_line(value);
  std::filesystem::path tmp = path;
  tmp += ".tmp";
  {
    std::ofstream f(tmp, std::ios::trunc);
    if (!f) return;
    for (const auto& [k, v] : kv) f << k << "=" << v << "\n";
    f.close();
    if (!f) {
      std::filesystem::remove(tmp, ec);
      return;
    }
  }
  std::filesystem::rename(tmp, path, ec);
  if (ec) std::filesystem::remove(tmp, ec);
}

// Typed helpers. Each clamps/validates and returns `fallback` if absent/invalid.
inline int LoadInt(const std::string& key, int fallback, int lo, int hi) {
  const auto kv = LoadSettings();
  const auto it = kv.find(key);
  if (it == kv.end()) return fallback;
  try {
    const int v = std::stoi(it->second);
    if (v >= lo && v <= hi) return v;
  } catch (...) {
  }
  return fallback;
}

inline bool LoadBool(const std::string& key, bool fallback) {
  const auto kv = LoadSettings();
  const auto it = kv.find(key);
  if (it == kv.end()) return fallback;
  return it->second == "1" || it->second == "true";
}

inline std::string LoadString(const std::string& key, const std::string& fallback) {
  const auto kv = LoadSettings();
  const auto it = kv.find(key);
  return it == kv.end() ? fallback : it->second;
}

inline double LoadDouble(const std::string& key, double fallback) {
  const auto kv = LoadSettings();
  const auto it = kv.find(key);
  if (it == kv.end()) return fallback;
  try {
    return std::stod(it->second);
  } catch (...) {
    return fallback;
  }
}

// --- Named settings ---------------------------------------------------------

// Supersampling scale (internal-resolution multiplier), 1..2.
// Capped at 2x: at 3x/4x the scaled resolve buffer exceeds 4 GB, past this class
// of GPU's maxStorageBufferRange, so CPU-reread composites (goalie/player
// equipment) can't be read back and render black (and reading past 4 GB hard-
// faults the GPU). 2x keeps the scaled buffer at 2 GB where everything is correct.
inline int LoadSupersampling(int fallback) {
  return LoadInt("supersampling", fallback, 1, 2);
}
inline void SaveSupersampling(int v) {
  if (v < 1) v = 1;
  if (v > 2) v = 2;
  SaveSetting("supersampling", std::to_string(v));
}

// 1080p render (1.5x, SDK cvar draw_resolution_scale_1_5x): wins over
// supersampling. Saved as its own key with supersampling=1, so an older build
// that doesn't know it draws at 720p rather than 1440p.
inline bool LoadRender1080p(bool fallback) { return LoadBool("render_1080p", fallback); }
inline void SaveRender1080p(bool v) { SaveSetting("render_1080p", v ? "1" : "0"); }

// Our own renderer (documentation/renderer-direct.md) instead of the shipping one. Off by default; read once at launch.
inline bool LoadDirectRenderer() { return LoadBool("direct_renderer", false); }
// It did not work on this PC: the shipping one from the next launch. The launcher says so until the player picks an engine.
inline void SaveDirectRendererFailed() {
  SaveSetting("direct_renderer", "0");
  SaveSetting("direct_renderer_failed", "1");
}

// Discord Rich Presence (online/client/social/discord_presence.h): your Discord profile shows the mode,
// the score and the clock. On by default; read once at launch.
inline bool LoadDiscordPresence() { return LoadBool("discord_presence", true); }
inline void SaveDiscordPresence(bool v) { SaveSetting("discord_presence", v ? "1" : "0"); }

// Render resolution choice shared by the overlay and the launchers:
// 0 = 720p (console), 1 = 1080p (1.5x), 2 = 1440p (2x supersampling).
inline int LoadRenderResolutionIndex() {
  if (LoadRender1080p(false)) return 1;
  return LoadSupersampling(1) >= 2 ? 2 : 0;
}
inline void SaveRenderResolutionIndex(int index) {
  SaveRender1080p(index == 1);
  SaveSupersampling(index == 2 ? 2 : 1);
}

// Soften shadows: restore bilinear filtering on the guest's depth/shadow maps
// (SDK `shadow_filter_linear` cvar). Hot-reloadable (read per-draw in the texture
// cache), but persisted so the overlay choice survives a relaunch and is applied
// at launch in OnPreSetup. Default on (shared/app/nhllegacy_app.h).
inline bool LoadShadowFilterLinear(bool fallback) {
  return LoadBool("shadow_filter_linear", fallback);
}
inline void SaveShadowFilterLinear(bool v) {
  SaveSetting("shadow_filter_linear", v ? "1" : "0");
}

// Anisotropic texture filtering (SDK `anisotropic_override`: 0 off, 1..5 =
// 1x..16x). Hot-reloadable; persisted and applied at launch in OnPreSetup.
// Default 16x: the broadcast camera sees the ice and boards at grazing angles.
inline int LoadAnisotropic(int fallback) { return LoadInt("anisotropic", fallback, 0, 5); }
inline void SaveAnisotropic(int v) { SaveSetting("anisotropic", std::to_string(v)); }

// FXAA on the swap (SDK `swap_post_effect`): cheap edge smoothing for the 720p
// render; softens HUD text a little, so off unless chosen. Restart-required.
inline bool LoadFxaa(bool fallback) { return LoadBool("fxaa", fallback); }
inline void SaveFxaa(bool v) { SaveSetting("fxaa", v ? "1" : "0"); }

// Performance mode crowd (shared/performance/perf_mode.h): 0 full, 1 empty seats, 2 off. Live.
inline int LoadCrowdMode(int fallback) { return LoadInt("crowd", fallback, 0, 2); }
inline void SaveCrowdMode(int v) { SaveSetting("crowd", std::to_string(v)); }
// Performance mode hidden items, bits of nhl::perf::kHide*. Live.
inline uint32_t LoadPerfHide(uint32_t fallback) { return uint32_t(LoadInt("perf_hide", int(fallback), 0, 0xFFFF)); }
inline void SavePerfHide(uint32_t v) { SaveSetting("perf_hide", std::to_string(v)); }
// Two referees and two linesmen (nhl::perf::kHideExtraOfficials). Off unless chosen. Its own key, not a
// perf_hide bit: v0.33.15 had it on by default, so a clear bit there does not mean the player chose it.
inline bool LoadFourOfficials() { return LoadBool("four_officials", false); }
inline void SaveFourOfficials(bool v) { SaveSetting("four_officials", v ? "1" : "0"); }

// Shadow softness: extra depth-domain blur passes on guest depth/shadow maps
// (SDK `shadow_softness` cvar), 0..4. 0 = off. Hot-reloadable; persisted.
inline int LoadShadowSoftness(int fallback) {
  return LoadInt("shadow_softness", fallback, 0, 4);
}
inline void SaveShadowSoftness(int v) {
  if (v < 0) v = 0;
  if (v > 4) v = 4;
  SaveSetting("shadow_softness", std::to_string(v));
}

// Window size in windowed mode (SDK window_width/height cvars; the guest still
// renders 1280x720 x supersampling and is scaled to the window). Set from the
// launcher. Restart-required.
inline int LoadWindowWidth(int fallback) { return LoadInt("window_width", fallback, 640, 7680); }
inline int LoadWindowHeight(int fallback) { return LoadInt("window_height", fallback, 360, 4320); }
inline void SaveWindowSize(int w, int h) {
  SaveSetting("window_width", std::to_string(w));
  SaveSetting("window_height", std::to_string(h));
}

// Borderless-fullscreen vs windowed (the SDK's "fullscreen" cvar is borderless).
inline bool LoadFullscreen(bool fallback) { return LoadBool("fullscreen", fallback); }
inline void SaveFullscreen(bool v) { SaveSetting("fullscreen", v ? "1" : "0"); }

// Display mode: windowed, borderless (a window covering the monitor) or fullscreen
// (the same window, exclusive while in front: rex::ui::vulkan::SetFullscreenExclusive).
// Settings from before there were three take "fullscreen" (borderless when on).
enum DisplayMode { kWindowed = 0, kBorderless = 1, kExclusiveFullscreen = 2 };
inline int LoadDisplayMode(int fallback) {
  const int mode = LoadInt("display_mode", -1, -1, 2);
  if (mode >= 0) return mode;
  return LoadFullscreen(fallback != kWindowed) ? kBorderless : kWindowed;
}
inline void SaveDisplayMode(int mode) {
  SaveSetting("display_mode", std::to_string(mode));
  SaveFullscreen(mode != kWindowed);
}
// The fullscreen kind F11 goes to from windowed (the last one used).
inline int LoadFullscreenKind() { return LoadInt("fullscreen_kind", kBorderless, kBorderless, kExclusiveFullscreen); }
inline void SaveFullscreenKind(int mode) { SaveSetting("fullscreen_kind", std::to_string(mode)); }

// On-screen FPS counter (overlay corner readout, F2 toggles).
inline bool LoadShowFps(bool fallback) { return LoadBool("show_fps", fallback); }
inline void SaveShowFps(bool v) { SaveSetting("show_fps", v ? "1" : "0"); }
// The counter's other options (F1 > Graphics > On-screen counter): the ping to
// the server under the FPS, which corner it sits in, a box behind it, and the
// extra frame-time and draw-call figures.
enum HudCorner { kHudTopLeft = 0, kHudTopRight = 1, kHudBottomLeft = 2, kHudBottomRight = 3 };
inline bool LoadShowPing() { return LoadBool("show_ping", true); }
inline void SaveShowPing(bool v) { SaveSetting("show_ping", v ? "1" : "0"); }
inline int LoadHudCorner() { return LoadInt("hud_corner", kHudTopRight, kHudTopLeft, kHudBottomRight); }
inline void SaveHudCorner(int v) { SaveSetting("hud_corner", std::to_string(v)); }
inline bool LoadHudBox() { return LoadBool("hud_box", false); }
inline void SaveHudBox(bool v) { SaveSetting("hud_box", v ? "1" : "0"); }
inline bool LoadHudDetails() { return LoadBool("hud_details", false); }
inline void SaveHudDetails(bool v) { SaveSetting("hud_details", v ? "1" : "0"); }

// The card over a player who scores in EASHL (online/client/ui/nhl_scorer_banner.cpp).
inline bool LoadGoalCards() { return LoadBool("goal_cards", true); }
inline void SaveGoalCards(bool v) { SaveSetting("goal_cards", v ? "1" : "0"); }

// The F1 menu's look, as on the launcher and the website: 0 light, 1 dark,
// 2 the system's (Windows' app theme).
enum MenuTheme { kMenuLight = 0, kMenuDark = 1, kMenuSystem = 2 };
inline int LoadMenuTheme() {
  const std::string v = LoadString("menu_theme", "light");
  return v == "dark" ? kMenuDark : v == "system" ? kMenuSystem : kMenuLight;
}
inline void SaveMenuTheme(int theme) {
  SaveSetting("menu_theme", theme == kMenuDark ? "dark" : theme == kMenuSystem ? "system" : "light");
}

// The chat box's look (online/client/ui/nhl_chat_overlay.cpp): 0 dark glass, 1 light
// glass, 2 the F1 menu's theme; and its size in percent of the normal one.
enum ChatTheme { kChatDark = 0, kChatLight = 1, kChatLikeMenu = 2 };
inline int LoadChatTheme() {
  const std::string v = LoadString("chat_theme", "dark");
  return v == "light" ? kChatLight : v == "menu" ? kChatLikeMenu : kChatDark;
}
inline void SaveChatTheme(int theme) {
  SaveSetting("chat_theme", theme == kChatLight ? "light" : theme == kChatLikeMenu ? "menu" : "dark");
}
inline int LoadChatScale() { return LoadInt("chat_scale", 100, 60, 160); }
// How solid the chat's glass is, percent (faint by default: the text has a shadow).
inline int LoadChatOpacity() { return LoadInt("chat_opacity", 30, 10, 100); }
inline void SaveChatOpacity(int percent) { SaveSetting("chat_opacity", std::to_string(percent)); }
inline void SaveChatScale(int percent) { SaveSetting("chat_scale", std::to_string(percent)); }

// The F1 menu's size, in percent of its normal size for the window (text,
// controls and the panel all scale): smaller on big screens, larger to read.
inline int LoadMenuScale() { return LoadInt("menu_scale", 100, 60, 160); }
inline void SaveMenuScale(int percent) { SaveSetting("menu_scale", std::to_string(percent)); }

// Where the F1 menu sits once the player has dragged or resized it: its centre
// and size as fractions of the screen (so a new resolution keeps the spot).
// Stored in 1/10000ths; -1 = centred at the normal size.
inline void LoadMenuPlace(float out[4]) {
  static const char* const kKeys[] = {"menu_x", "menu_y", "menu_w", "menu_h"};
  for (int i = 0; i < 4; ++i) {
    const int v = LoadInt(kKeys[i], -1, -1, 10000);
    out[i] = v < 0 ? -1.0f : float(v) / 10000.0f;
  }
}
inline void SaveMenuPlace(const float place[4]) {
  static const char* const kKeys[] = {"menu_x", "menu_y", "menu_w", "menu_h"};
  for (int i = 0; i < 4; ++i) {
    SaveSetting(kKeys[i], std::to_string(place[i] < 0 ? -1 : int(place[i] * 10000.0f + 0.5f)));
  }
}

// V-Sync (SDK `vsync` cvar). Restart-required; persist so it survives a relaunch.
// Pass the SDK default as `fallback` so an absent key leaves the default intact.
inline bool LoadVsync(bool fallback) { return LoadBool("vsync", fallback); }
inline void SaveVsync(bool v) { SaveSetting("vsync", v ? "1" : "0"); }

// Frame-rate cap (shared/performance/frame_pacing.cpp): 0 = the game's own pacing, -1 = uncapped,
// otherwise frames per second. Restart-required (the guest vblank rate is read
// once at GPU setup). Uncapped unless chosen otherwise.
constexpr int kDefaultFpsCap = -1;
inline int LoadFpsCap(int fallback) { return LoadInt("fps_cap", fallback, -1, 500); }
inline void SaveFpsCap(int v) { SaveSetting("fps_cap", std::to_string(v)); }

// Monitor index: 0 = default (current), 1.. = a specific display.
inline int LoadMonitor(int fallback) { return LoadInt("monitor", fallback, 0, 16); }
inline void SaveMonitor(int v) {
  if (v < 0) v = 0;
  if (v > 16) v = 16;
  SaveSetting("monitor", std::to_string(v));
}

// FidelityFX present-time effect: bilinear | cas | fsr | fsr2 | fsr3. Persisted
// so the restart-required SDK cvar can be re-applied at launch in OnPreSetup.
inline std::string LoadFfxEffect(const std::string& fallback) {
  return LoadString("ffx_effect", fallback);
}
inline void SaveFfxEffect(const std::string& v) { SaveSetting("ffx_effect", v); }

inline double LoadFfxCasSharpness(double fallback) {
  return LoadDouble("ffx_cas_sharpness", fallback);
}
inline void SaveFfxCasSharpness(double v) {
  SaveSetting("ffx_cas_sharpness", std::to_string(v));
}

inline double LoadFfxFsrSharpness(double fallback) {
  return LoadDouble("ffx_fsr_sharpness", fallback);
}
inline void SaveFfxFsrSharpness(double v) {
  SaveSetting("ffx_fsr_sharpness", std::to_string(v));
}

// Color-grade post-process (SDK present_grade_* cvars). Hot-reloadable, but
// persisted so the overlay's look survives a relaunch (re-applied in OnPreSetup).
inline bool LoadGradeEnable(bool fallback) { return LoadBool("grade_enable", fallback); }
inline void SaveGradeEnable(bool v) { SaveSetting("grade_enable", v ? "1" : "0"); }

inline double LoadGradeExposure(double f) { return LoadDouble("grade_exposure", f); }
inline void SaveGradeExposure(double v) { SaveSetting("grade_exposure", std::to_string(v)); }

inline double LoadGradeContrast(double f) { return LoadDouble("grade_contrast", f); }
inline void SaveGradeContrast(double v) { SaveSetting("grade_contrast", std::to_string(v)); }

inline double LoadGradeSaturation(double f) { return LoadDouble("grade_saturation", f); }
inline void SaveGradeSaturation(double v) { SaveSetting("grade_saturation", std::to_string(v)); }

inline double LoadGradeBrightness(double f) { return LoadDouble("grade_brightness", f); }
inline void SaveGradeBrightness(double v) { SaveSetting("grade_brightness", std::to_string(v)); }

inline double LoadGradeTemperature(double f) { return LoadDouble("grade_temperature", f); }
inline void SaveGradeTemperature(double v) { SaveSetting("grade_temperature", std::to_string(v)); }

inline double LoadGradeTint(double f) { return LoadDouble("grade_tint", f); }
inline void SaveGradeTint(double v) { SaveSetting("grade_tint", std::to_string(v)); }

inline double LoadGradeTonemap(double f) { return LoadDouble("grade_tonemap", f); }
inline void SaveGradeTonemap(double v) { SaveSetting("grade_tonemap", std::to_string(v)); }

}  // namespace nhl
