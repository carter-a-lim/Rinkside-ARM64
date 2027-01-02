#ifdef __APPLE__
#include "shared/app/macos/network_workers.h"
#endif
#include <rex/app/title_app.h>
#include <rex/apu/audio_system.h>
#include <rex/filesystem/file_system.h>
#include <rex/kernel/title_paths.h>
#include <rex/kernel/heap.h>
#include <rex/hook.h>
#include <atomic>
#include "shared/gpu/macos/officials_host.h"
#include "shared/performance/perf_mode.h"
#include <rex/logging/log_category.h>
#include <rex/path_settings.h>

#include <SDL3/SDL.h>

#include <chrono>
#include <map>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <string>
#include <unistd.h>

#include "generated/default/nhllegacy_init.h"
#include "shared/input/keyboard_gamepad.h"
#if REX_PLATFORM_IOS
#include <rex/platform.h>
#include <rex/settings_registry.h>
#include "shared/app/ios/imgui_probe.h"
#ifdef RINKSIDE_IOS_FRONTEND
#include "shared/app/ios/frontend.h"
#endif
#include "shared/app/ios/install_shell.h"
#include "shared/app/ios/touch_pad.h"
#include "shared/app/fast_boot.h"
#endif
#include "shared/app/macos/keyboard.h"
#include "shared/frontend/favorite_schedule.h"
#include "shared/frontend/modern_teams.h"
#include "shared/input/menu_kbm.h"
#include "online/client/spectating/spectate_ui.h"
#include "online/client/spectating/spectate_ui_assets.h"
#include "online/client/spectating/observer.h"
#include "shared/input/ps_buttons.h"
#include "shared/app/macos/netplay.h"
#include "online/client/netplay/netplay.h"
#include "online/client/network/online.h"
#include "shared/app/macos/social.h"
#include "shared/profile/profile.h"
#include "shared/profile/save_guard.h"
#include "online/client/social/chat.h"
#include "shared/app/language.h"
#include "shared/frontend/branding.h"
#include "shared/media/womens_commentary.h"
#include "shared/frontend/ice_partners.h"
#include <fstream>
#include "online/client/gm-connected/gmc32.h"
#include "online/client/gm-connected/gmc_ice.h"
#include "online/client/match/match_rules.h"
#include "online/client/match/scorer_banner.h"
#include "offline/mods/mods.h"
#include "offline/rosters/roster_upgrade.h"

bool NhlSkipMissingJobCallback(PPCRegister& target) {
  if (target.u32 != 0) {
    return false;
  }
  REXLOG_WARN("NHL job queue: skipped an already cleared callback at 826FD104");
  return true;
}

bool NhlSkipSceneParameterVtableRelease(PPCRegister& target) {
  // sub_82C7D7A0 writes this vtable into its scene parameter. It is an
  // immutable table in the title image and has no reference count to release.
  constexpr u32 kSceneParameterVtable = 0x8209EB90;
  // sub_82623E18 atomically decrements a word at reference + 24.
  // The low 64 KiB are mapped for guest compatibility, but never hold
  // objects. A reference of 5 traps repeatedly at 0x1D on Apple Silicon.
  const u32 ref = target.u32;
  const uint64_t counter = uint64_t(ref) + 24;
  if (ref != kSceneParameterVtable && ref >= 0x10000 && counter + sizeof(u32) <= (1ull << 32) &&
      counter % sizeof(u32) == 0) {
    return false;
  }
  static std::atomic<unsigned> skipped{0};
  if (skipped.fetch_add(1, std::memory_order_relaxed) < 4)
    REXLOG_WARN("NHL scene cleanup: skipped invalid reference {:08X} at 8322CDF8", ref);
  return true;
}

namespace {

// Like LooseTreeDevice on Windows, redraw only the arena files the title actually opens.
std::shared_ptr<const std::vector<uint8_t>> ResourceOverlay(const std::filesystem::path& path) {
  auto guest_path = path.string();
  std::replace(guest_path.begin(), guest_path.end(), '/', '\\');
  // Overlay callbacks supply the full host path. The UI uses disc-relative names.
  const auto fe = guest_path.rfind("\\fe\\");
  if (fe != std::string::npos) guest_path.erase(0, fe + 1);
#if REX_PLATFORM_IOS
  nhl::fast_boot::OnAssetOpen(guest_path);
#endif
  nhl::menu_kbm::OnAssetOpen(guest_path.c_str(), guest_path.size());
  if (path.extension() == ".big") {
    nhl::observer::OnAssetOpen(guest_path);
    if (auto settings = nhl::branding::QuickSettings(guest_path, path)) return settings;
    if (auto icon = nhl::ps_buttons::Serve(guest_path, path)) return icon;
    nhl::online::OnAssetOpen(guest_path);
    nhl::chat::OnAssetOpen(guest_path);
    if (auto movie = nhl::spectate_ui::ServeAsset(guest_path)) return movie;
    if (guest_path.starts_with("fe\\ion\\artassets\\teamlogos") ||
        guest_path.starts_with("fe\\ion\\artassets\\leaguelogos") ||
        guest_path.starts_with("fe\\ion\\artassets\\divisionlogos")) {
      if (auto logo = nhl::branding::MenuLogo(guest_path, path)) return logo;
    }
  }
  if (path.extension() != ".rx2") return {};
  const auto folder = path.parent_path().filename();
  if (folder != "icesurface" && folder != "stadium" && folder != "jumbotron" &&
      folder != "puck" && folder != "banner") return {};
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file || file.tellg() <= 0 || file.tellg() > 128 * 1024 * 1024) return {};
  std::vector<uint8_t> bytes(size_t(file.tellg()));
  file.seekg(0);
  if (!file.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) return {};
  if (folder == "icesurface") {
    auto name = path.filename().string();
    SDL_strlwr(name.data());
    if (nhl::online::GmcIce() && name.starts_with("ice_hotspot_")) {
      // Both halves of the rink, including the French variant of the ad.
      const unsigned id = nhl::online::GmcIceLogoId();
      for (unsigned piece : {0u, 1u}) {
        for (unsigned ad : {id, id + 1}) {
          if (name == "ice_hotspot_" + std::to_string(piece) + "_" + std::to_string(ad) + "_cm.rx2")
            if (auto data = nhl::branding::GmcIceLogo(bytes)) return data;
        }
      }
    }
    const bool outdoor = nhl::online::ThreeOnThreeOutdoorIce();
    const auto partner = nhl::online::IcePartnerFile(name);
    if (partner != nhl::branding::IcePartner::kNone) {
      auto data = nhl::branding::IcePartnerLogo(bytes, partner);
      if (data && outdoor) data = nhl::branding::OntoOutdoorIce(*data);
      if (data) {
        REXLOG_INFO("[ice] partner logo ready for {}", name);
        return data;
      }
    }
    if (outdoor && (name == "ice_hotspot_0_0_cm.rx2" || name == "ice_hotspot_1_0_cm.rx2" ||
                    name == "centerlogo_510_cm.rx2")) {
      if (auto data = nhl::branding::OntoOutdoorIce(bytes)) return data;
    }
  }
  return nhl::branding::PatchArenaTextures(bytes);
}

SDL_GamepadButton ButtonForCommand(std::string_view command) {
  if (command == "a") return SDL_GAMEPAD_BUTTON_SOUTH;
  if (command == "b") return SDL_GAMEPAD_BUTTON_EAST;
  if (command == "x") return SDL_GAMEPAD_BUTTON_WEST;
  if (command == "y") return SDL_GAMEPAD_BUTTON_NORTH;
  if (command == "back") return SDL_GAMEPAD_BUTTON_BACK;
  if (command == "ls") return SDL_GAMEPAD_BUTTON_LEFT_STICK;
  if (command == "rs") return SDL_GAMEPAD_BUTTON_RIGHT_STICK;
  if (command == "lb") return SDL_GAMEPAD_BUTTON_LEFT_SHOULDER;
  if (command == "rb") return SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER;
  if (command == "start") return SDL_GAMEPAD_BUTTON_START;
  if (command == "up") return SDL_GAMEPAD_BUTTON_DPAD_UP;
  if (command == "down") return SDL_GAMEPAD_BUTTON_DPAD_DOWN;
  if (command == "left") return SDL_GAMEPAD_BUTTON_DPAD_LEFT;
  if (command == "right") return SDL_GAMEPAD_BUTTON_DPAD_RIGHT;
  return SDL_GAMEPAD_BUTTON_INVALID;
}

bool SetBenchmarkInput(SDL_Joystick* pad, std::string_view command, bool pressed) {
  if (command == "f1") {
    SDL_Event event{};
    event.type = pressed ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.key = SDLK_F1;
    event.key.scancode = SDL_SCANCODE_F1;
    event.key.down = pressed;
    return SDL_PushEvent(&event);
  }
  if (command == "lt" || command == "rt") {
    const auto axis = command == "lt" ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
    return SDL_SetJoystickVirtualAxis(
        pad, axis, pressed ? SDL_JOYSTICK_AXIS_MAX : SDL_JOYSTICK_AXIS_MIN);
  }
  if (command == "chat" || command == "friends" || command == "performance") {
    SDL_SetJoystickVirtualButton(pad, SDL_GAMEPAD_BUTTON_BACK, pressed);
    const auto button = command == "chat" ? SDL_GAMEPAD_BUTTON_WEST :
                        command == "friends" ? SDL_GAMEPAD_BUTTON_NORTH : SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER;
    return SDL_SetJoystickVirtualButton(pad, button, pressed);
  }
  const auto button = ButtonForCommand(command);
  return button != SDL_GAMEPAD_BUTTON_INVALID && SDL_SetJoystickVirtualButton(pad, button, pressed);
}

// Offline smoke run. A static rsstate.big also opens successfully, so check the
// actual bytes across two game states through the same mount the title reads.
bool CheckSpectatorState(rex::filesystem::IFileSystem& files) {
  auto matches = [&](int watchers) {
    nhl::branding::SpectateState state;
    state.watchers = watchers;
    auto expected = nhl::branding::SpectateStateMovie(state);
    auto opened = files.Open(R"(cache:\fe\ion\game\rinkside\rsstate.big)", {});
    if (!expected || !opened) return false;
    std::vector<uint8_t> bytes(expected->size());
    auto read = opened->file->Read(bytes, 0);
    return read && *read == bytes.size() && bytes == *expected;
  };
  nhl::observer::OnGame(1, [](std::string_view key) { return key == "RSWCH" ? "1" : ""; });
  const bool changed = matches(1);
  nhl::observer::OnGame(0, {});
  return changed && matches(0);
}

class NhlLegacyMetalApp final : public rex::app::TitleApp {
  OfficialsHost officials_{};

 public:
  NhlLegacyMetalApp() : TitleApp("nhllegacy", kPPCImageConfig) {
#if REX_PLATFORM_IOS
    // Only user 0 is signed in on iOS and the Metal SDK gives the first device
    // ordinal 0: every pad feeds user 0 so touch and a real controller merge.
    (void)rex::GetSettingsRegistry().SetText(rex::SettingLayer::kCommandLine, "hid.shared_pads",
                                             "true");
    // Hide the home indicator and defer the screen-edge swipe (SDL reads this
    // when it creates its UIKit view controller).
    (void)SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");
#endif
  }

 protected:
  rex::Result<void> OnInit() override {
    // Title loading can request the online profile, which caches the online decision.
    // Read the launcher manifest before that, even with a dedicated online roster.
    const char* installed = std::getenv("RINKSIDE_ROSTER_ROOT");
    nhl::mods::Scan(GetTitleRuntime().GetTitlePaths().game_root.Get(), installed && *installed);
    return rex::Ok();
  }

  rex::Result<void> OnTitleLaunch(rex::kernel::TitleRuntime& title) override {
    officials_ = {
        static_cast<rex::kernel::GuestAddressSpace*>(&title.GetGuestHeap()),
        [] { return !(nhl::perf::GetHidden() & nhl::perf::kHideExtraOfficials); },
        [] { return nhl::scorer_banner::GoalSequence(); }};
    RinkSideInstallOfficials(&officials_);
    nhl::profile::BindContentUser();
    nhl::netplay::input = &GetInput();
    nhl::netplay::membase = title.GetMembase().GetBase();
    nhl::netplay::Init();
    // NHL probes cache: as a writable volume before opening the disc archives.
    auto cache_directory = REX_PATHS().cache_root.Get();
    if (cache_directory.empty()) cache_directory = root.Get() / "cache";
    cache_directory /= "guest";
    std::error_code error;
    std::filesystem::create_directories(cache_directory, error);
    if (error) {
      return std::unexpected(rex::Error(rex::ErrorCategory::kIO, error.message()));
    }

    constexpr auto kCacheDevice = "\\Device\\NhlLegacyCache";
    auto& files = title.GetFileSystem();
    const auto game = title.GetTitlePaths().game_root.Get();
#if REX_PLATFORM_IOS
    // The Metal warmup table reads the precompiled shader programs from
    // <game_root>/_compiled/shaders (the macOS launcher sets this too).
    setenv("RINKSIDE_METAL_SHADER_DIR", (game / "_compiled/shaders").c_str(), 0);
#endif
    const auto user = REX_PATHS().user_root.Get();
    std::filesystem::create_directories(user, error);
    if (error) return std::unexpected(rex::Error(rex::ErrorCategory::kIO, error.message()));
    nhl::language::Initialize(user);
    nhl::schedule::Initialize(user);
    nhl::save_guard::Initialize(user);
    nhl::roster_upgrade::Initialize(user);
    // Keep local data patches and optional mod folders out of public matchmaking.
    const char* installed = std::getenv("RINKSIDE_ROSTER_ROOT");
    const bool online_roster = installed && *installed;
    if (!online_roster) {
      nhl::mods::ApplyDataPatches(title.GetMembase().GetBase());
    }
    const auto roster = online_roster ? std::filesystem::path(installed) : game / "_mods";
    nhl_gmc32_roster(std::filesystem::is_regular_file(roster / "db/teams32.txt") &&
                     std::filesystem::is_regular_file(roster / "db/nhlng.db"));

    // Each cache: resource directory is a read-only union. Mods win individual
    // files without hiding unmodified siblings in the installed pack or disc.
    const auto generated = cache_directory.parent_path() / "generated";
    nhl::commentary::Initialize(game);
    nhl::branding::StartWelcomeFetch();
    nhl::branding::PrepareAssets(game / "_compiled", generated);
    nhl::modern::PrepareAssets(game / "_compiled", generated);
    auto roots = nhl::mods::FileRoots();
    roots.insert(roots.begin(), generated);
    if (online_roster) {
      roots.push_back(roster);
      REXLOG_INFO("[macOS] Loaded online roster {}", roster.filename().string());
    }
    roots.push_back(game / "_mods");
    roots.push_back(game / "_compiled");
    std::map<std::string, std::vector<std::filesystem::path>> directories;
    for (const auto& path : roots) {
      if (!std::filesystem::is_directory(path)) continue;
      for (const auto& entry : std::filesystem::directory_iterator(path)) {
        if (!entry.is_directory()) continue;
        auto name = entry.path().filename().string();
        SDL_strlwr(name.data());
        directories[name].push_back(entry.path());
      }
    }
    for (const auto& [name, layers] : directories) {
      rex::filesystem::MountEntry entry;
      entry.path = std::string(kCacheDevice) + "\\" + name;
      entry.source = layers.front();
      if (name == "rendering" || name == "fe" || name == "scrape") entry.read_overlay = ResourceOverlay;
      entry.fallbacks.assign(layers.begin() + 1, layers.end());
      if (auto mounted = files.Mount(entry); !mounted) return mounted;
    }
    REXLOG_INFO("[macOS] Mounted {} resource directories with Metal", directories.size());
    if (auto mounted = files.Mount({kCacheDevice, rex::filesystem::ProviderType::kHostDirectory,
                                    cache_directory, rex::filesystem::MountFlags::kWritable});
        !mounted) {
      return mounted;
    }
    if (auto linked = files.Link("cache:", kCacheDevice); !linked) return linked;
    if (std::getenv("NHL_TEST_SPECTATE_UI") && !nhl::online::Enabled()) {
      if (!CheckSpectatorState(files))
        return std::unexpected(rex::Error(rex::ErrorCategory::kIO, "Spectator state overlay unavailable"));
      REXLOG_INFO("[macOS] Spectator state verified");
    }
#if REX_PLATFORM_IOS
    nhl::fast_boot::Start();
#endif
    return {};
  }

  void OnRun() override {
    struct Session {
      ~Session() {
        nhl::netplay::Stop();
        nhl::online::detail::StopNetwork();
      }
    } session;
    using Clock = std::chrono::steady_clock;
    const bool report_audio = std::getenv("NHL_AUDIO_STATS") != nullptr;
    uint64_t last_underruns = 0;
    auto next_report = Clock::now() + std::chrono::seconds(2);
    // Measure completed guest VdSwap calls, independent of UI polling and display Hz.
    const auto* mode = std::getenv("NHL_NETPLAY");
    const bool direct = mode && *mode;
    const bool automated = std::getenv("NHL_VPAD_STDIN") != nullptr;
    using nhl::netplay::Status;
    const auto abort_session = [&](const char* why) {
      std::fprintf(stderr, "RinkSide: %s\n", why);
      if (!automated) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "RinkSide", why, nullptr);
      RequestShutdown();
      return false;
    };
    auto sample_start = Clock::now();
    uint64_t previous = 0;
    auto last_status = Status::Waiting;
    int fps = 0;
    bool first = true;
#if !REX_PLATFORM_IOS
    nhl::mac::Keyboard keyboard;
#endif
    const auto run_frame = [&] {
      if (!RunFrame()) {
        return false;
      }
      nhl::social::Tick(fps);
#if !REX_PLATFORM_IOS
      keyboard.Update(GetUI(), automated);
#endif
      if (direct && !nhl::netplay::Active()) {
        return abort_session("Could not start direct play. Check the host address and UDP port.");
      }
      const auto status = nhl::netplay::ConnectionStatus();
      if (direct && status == Status::TimedOut) {
        return abort_session("No response in 90 seconds. Check the IP address and UDP port on both computers.");
      }
      if (direct && status == Status::Desynced) {
        return abort_session("Direct Play lost sync. Restart both games and check that teams, rosters and settings match before starting.");
      }
      if (direct && status == Status::Disconnected) {
        return abort_session("The other player disconnected. Open RinkSide again to start a new game.");
      }
      const auto now = Clock::now();
      const double elapsed = std::chrono::duration<double>(now - sample_start).count();
      if (first || status != last_status || elapsed >= 1.0) {
        std::string title = "RinkSide";
        if (direct) {
          const bool host = nhl::netplay::LocalSlot() == 0;
          if (status == Status::Waiting)
            title += host ? "  •  Waiting for player 2…" : "  •  Connecting to host…";
          else
            title += host ? "  •  Connected as P1" : "  •  Connected as P2";
        }
        const auto swaps = nhl::netplay::swaps.load(std::memory_order_relaxed);
        if ((!direct || status == Status::Connected) && elapsed >= 1 && swaps > previous) {
          fps = int((swaps - previous) / elapsed + 0.5);
          title += "  •  " + std::to_string(fps) + " FPS";
        }
        int count = 0;
        if (auto** windows = SDL_GetWindows(&count)) {
          for (int i = 0; i < count; ++i) {
            if (!(SDL_GetWindowFlags(windows[i]) & SDL_WINDOW_HIDDEN)) {
              SDL_SetWindowTitle(windows[i], title.c_str());
              break;
            }
          }
          SDL_free(windows);
        }
        previous = swaps;
        sample_start = now;
        first = false;
        last_status = status;
      }
      if (now >= next_report) {
        // Keep ordinary session logs quiet unless playback actually ran dry.
        // Poll on the app thread, never log from the audio callback.
        const auto stats = GetAudio().GetStats();
        if (report_audio || stats.underruns != last_underruns) {
          REXLOG_INFO("NHL audio: streams={}, queued={}, underruns={}, latency={} us, swap={}",
                      stats.open_streams, stats.queued_frames, stats.underruns, stats.latency_us,
                      nhl::netplay::swaps.load(std::memory_order_relaxed));
        }
        last_underruns = stats.underruns;
        next_report = Clock::now() + std::chrono::seconds(2);
      }
      return true;
    };
    if (!automated) {
#if REX_PLATFORM_IOS
      nhl::ios::TouchPad touch;
      while (run_frame()) {
        touch.Update();
#ifdef RINKSIDE_IOS_FRONTEND
        // RINKSIDE_FRONTEND=0 (diag.env) falls back to the probe/native menus.
        if (nhl::ios::FrontEndEnabled())
          nhl::ios::UpdateFrontEnd(GetUI());
        else
          nhl::ios::UpdateImGuiProbe(GetUI());
#else
        nhl::ios::UpdateImGuiProbe(GetUI());
#endif
      }
#else
      while (run_frame()) {}
#endif
      return;
    }

    nhl::VirtualGamepad virtual_pad;
    virtual_pad.Open("NHL Virtual Pad");
    SDL_Joystick* pad = virtual_pad.get();
    const int flags = fcntl(STDIN_FILENO, F_GETFL);
    if (!pad || flags < 0 || fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) < 0) {
      std::fputs("Could not initialize the benchmark controller.\n", stderr);
      rex::app::RequestShutdown(1);
      return;
    }

    std::string commands;
    std::string held;
    SetBenchmarkInput(pad, "lt", false);
    SetBenchmarkInput(pad, "rt", false);
    auto next_press = Clock::now() + std::chrono::milliseconds(500);
    while (run_frame()) {
      char incoming[128];
      if (const auto count = read(STDIN_FILENO, incoming, sizeof(incoming)); count > 0) {
        commands.append(incoming, static_cast<std::size_t>(count));
      }
      const auto now = Clock::now();
      if (now < next_press) continue;
      if (!held.empty()) {
        SetBenchmarkInput(pad, held, false);
        held.clear();
        next_press = now + std::chrono::milliseconds(80);
        continue;
      }
      const auto newline = commands.find('\n');
      if (newline == std::string::npos) continue;
      const auto command = commands.substr(0, newline);
      commands.erase(0, newline + 1);
      if (command == "quit") {
        RequestShutdown();
        break;
      }
      if (SetBenchmarkInput(pad, command, true)) {
        held = command;
        next_press = now + std::chrono::milliseconds(150);
      }
    }
    fcntl(STDIN_FILENO, F_SETFL, flags);
  }
};

}  // namespace

#if REX_PLATFORM_IOS
namespace {
int RunIosTitleApp(NhlLegacyMetalApp& app, const rex::CLIArgList& args) {
  // Initialize ReXGlue/SDL first, so UIKit has an active application window.
  // The install screen is then driven by RunFrame rather than by a nested
  // UIKit run loop inside SDL's postFinishLaunch callback (which iOS kills
  // with its 0x8BADF00D launch watchdog).
  nhl::ios::PrepareInstallEnvironment();
  if (!app.Init(args)) {
    return app.Shutdown();
  }
  while (!nhl::ios::RunInstallShellIfNeeded()) {
    if (!app.RunFrame()) {
      return app.Shutdown();
    }
  }
  if (app.LaunchTitle()) {
    app.Run();
  }
  return app.Shutdown();
}
}  // namespace
REX_TITLE_APP_MAIN(NhlLegacyMetalApp, RunIosTitleApp)
#else
REX_TITLE_APP(NhlLegacyMetalApp)
#endif
