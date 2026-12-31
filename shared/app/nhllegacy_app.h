// nhllegacy - ReXGlue Recompiled Project
//
// Customize your app by overriding virtual hooks from rex::ReXApp.

#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "shared/frontend/favorite_schedule.h"
#include "shared/app/language.h"
#include "offline/rosters/roster_upgrade.h"
#include "shared/diagnostics/dev_pad.h"
#include "shared/diagnostics/crash_report.h"
#include "shared/diagnostics/hang_watchdog.h"
#include "shared/diagnostics/dev_watch.h"
#include "shared/app/fast_boot.h"
#include "online/client/gm-connected/gmc_period.h"
#include "online/client/social/discord_presence.h"
#include "shared/performance/frame_pacing.h"
#include "shared/diagnostics/headless.h"
#include "shared/media/shader_seed.h"
#include "shared/frontend/modern_teams.h"
#include "shared/frontend/branding.h"
#include "shared/profile/save_guard.h"
#include "shared/media/womens_commentary.h"
#include "offline/mods/mods.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/entry.h>
#include <rex/filesystem/file.h>
#include <rex/graphics/flags.h>
#include <rex/graphics/graphics_system.h>
#include <rex/logging.h>
#include <rex/rex_app.h>
#include <rex/ui/flags.h>
#include <rex/ui/presenter.h>

#include "shared/renderer/core/nhl_graphics_system.h"
// SPIKE (documentation/archive/vulkan-rov-backend-spike-prompt.md): the SDK's Vulkan ROV backend
// is a COMPILE-TIME option (REXGLUE_USE_VULKAN, OFF in the stock win-amd64 zips).
// The header always installs; the implementation only links against an SDK built
// with the flag ON. NHL_HAVE_VULKAN_BACKEND is defined by the build that links
// such an SDK, gating both the include and the runtime NHL_VK_BACKEND env gate so
// the default (D3D12-only) build stays link-clean.
#ifdef NHL_HAVE_VULKAN_BACKEND
#include <rex/graphics/vulkan/graphics_system.h>
#include <rex/ui/vulkan/presenter.h>  // SetFullscreenExclusive
#include <rex/input/flags.h>         // guide_button cvar
#include <rex/input/input.h>         // X_INPUT_STATE, X_INPUT_GAMEPAD_GUIDE
#include <rex/input/input_system.h>  // rex::input::InputSystem::GetState
#include <rex/ui/imgui_drawer.h>     // OnCreateDialogs param
#include <rex/ui/keybinds.h>         // UnregisterBind (OnCreateDialogs)
#include "shared/renderer/core/nhl_vk_backend.h"
#include "shared/renderer/core/nhl_overlay.h"
#include "online/client/ui/nhl_chat_overlay.h"
#include "online/client/ui/nhl_lobby_pictures.h"
#include "online/client/ui/nhl_rating_card.h"
#include "online/client/ui/nhl_scorer_banner.h"
#include "shared/renderer/core/nhl_settings.h"
#endif
#include "tools/replay/src/image_dump.h"
#include "tools/replay/src/xtr_player.h"
#include "shared/diagnostics/overall_weights_dump.h"
#include "shared/diagnostics/stick_list_scan.h"
#include "shared/gameplay/tunable_registry_dump.h"
#include "shared/gameplay/tunable_runtime.h"
#include "shared/filesystem/union_device.h"
#include "shared/media/anim_decode.h"

// Runtime cvar (defined in rexruntime): when true, guest page 0 is
// no-access. NHL Legacy's file-registration code (sub_82705510) walks an
// empty record table as [0 .. 0] step 24 and reads guest address 8 — legal
// on real hardware where low memory is mapped. Unprotect the zero page to
// match console behavior.
REXCVAR_DECLARE(bool, protect_zero);
REXCVAR_DECLARE(bool, scribble_heap);
REXCVAR_DECLARE(bool, vsync);
REXCVAR_DECLARE(bool, vulkan_prefer_present_mode_mailbox);
REXCVAR_DECLARE(bool, execute_unclipped_draw_vs_on_cpu);
REXCVAR_DECLARE(bool, clear_memory_page_state);
REXCVAR_DECLARE(bool, gpu_allow_invalid_fetch_constants);
// Audio queue depth (frames buffered before the SDL device callback underruns to
// silence — the audible pop). Default 8 (~43 ms) is thin when the CP thread stalls
// on resolution-scaled swap work at high SSAA and starves audio servicing; a deeper
// queue adds cushion at the cost of a little latency. Clamped 4-64 in the SDK.
REXCVAR_DECLARE(int32_t, audio_maxqframes);
// NHL_MUTE=1 (test runs): the SDL output gets silence while the guest audio runs as usual.
REXCVAR_DECLARE(bool, audio_mute);
// Resolve readback: download EDRAM resolve results back to guest RAM so later
// texture fetches see the resolved data (e.g. NHL Legacy's runtime-composited,
// recolorable goalie/player equipment maps) instead of stale garbage. Shared
// string cvar ("none"|"fast"|"full"); the beta D3D12 path used "full". The
// Vulkan enable is vulkan_readback_resolve (already declared in <rex/graphics/flags.h>).
REXCVAR_DECLARE(std::string, readback_resolve);
// D3D12 render-target path: "rtv" (fast host path) vs "rov" (rasterizer-
// ordered-views, accurate per-sample EDRAM — handles the in-game scene's
// predicated tiling/overlapping resolves the rtv path renders black).
REXCVAR_DECLARE(std::string, render_target_path_d3d12);
// TEMP black-screen diagnosis: dump the guest PM4 command stream so we can
// count draw packets (DRAW_INDX / DRAW_INDX_2) vs swap-only frames.
REXCVAR_DECLARE(bool, trace_gpu_stream);
REXCVAR_DECLARE(std::string, trace_gpu_prefix);
// Phase 2 enhancement: internal render-resolution (supersampling) scale.
// Xenia's draw_resolution_scale_x/y; 2 => 2x2 the native 1280x720 internal
// buffers for a sharper image. GPU/VRAM cost; auto-clamped to GPU max.
REXCVAR_DECLARE(int32_t, draw_resolution_scale_x);
REXCVAR_DECLARE(int32_t, draw_resolution_scale_y);
// 1080p render: 1.5x (SDK patch tools/sdk/rexglue-vk-resolution-scale-1-5x.patch).
REXCVAR_DECLARE(bool, draw_resolution_scale_1_5x);
REXCVAR_DECLARE(bool, half_pixel_offset);
// Host window logical size persisted by the launcher and in-game menu.
REXCVAR_DECLARE(int32_t, window_width);
REXCVAR_DECLARE(int32_t, window_height);

// SDK display cvars (UI/Window): borderless-fullscreen start + monitor index.
// Both are restart-required (read during SetupPresentation), so the overlay's
// persisted choices are applied here in OnPreSetup.
REXCVAR_DECLARE(bool, fullscreen);
REXCVAR_DECLARE(int32_t, monitor);

// AMD FidelityFX present-time scaler cvars (UI/Presenter) — only defined when the
// SDK is built with REXGLUE_ENABLE_FIDELITYFX=ON (which also defines this guard).
#if defined(REX_HAS_FIDELITYFX_SDK)
REXCVAR_DECLARE(std::string, present_effect);
REXCVAR_DECLARE(double, present_cas_additional_sharpness);
REXCVAR_DECLARE(double, present_fsr_sharpness_reduction);
#endif

// NHL Legacy color-grade post-process cvars (SDK Vulkan command processor).
REXCVAR_DECLARE(bool, present_grade_enable);
REXCVAR_DECLARE(double, present_grade_exposure);
REXCVAR_DECLARE(double, present_grade_contrast);
REXCVAR_DECLARE(double, present_grade_saturation);
REXCVAR_DECLARE(double, present_grade_brightness);
REXCVAR_DECLARE(double, present_grade_temperature);
REXCVAR_DECLARE(double, present_grade_tint);
REXCVAR_DECLARE(double, present_grade_tonemap);

// NHL: bilinear filtering for guest depth/shadow maps (SDK texture cache).
REXCVAR_DECLARE(bool, shadow_filter_linear);
REXCVAR_DECLARE(int32_t, anisotropic_override);
REXCVAR_DECLARE(std::string, swap_post_effect);
// NHL: extra depth-domain blur passes for guest depth/shadow maps (0..4).
REXCVAR_DECLARE(int32_t, shadow_softness);

// Win32 process-exit primitives (declared directly to avoid pulling <windows.h>
// into this widely-included header). Used only by the replay-mode fast-exit.
extern "C" __declspec(dllimport) void* __stdcall GetCurrentProcess();
extern "C" __declspec(dllimport) int __stdcall TerminateProcess(void* handle, unsigned int code);

#ifdef NHL_PGO_INSTRUMENT
// PGO instrumentation profile writer (compiler-rt profile runtime, auto-linked by
// -fprofile-generate). Our exit paths hard-exit via TerminateProcess, which skips
// the atexit handler that normally writes the .profraw — so we must flush it by
// hand before terminating. Only declared/called in the instrumented build.
extern "C" int __llvm_profile_write_file(void);
#endif

// Intel hybrid (P/E-core) thread placement — defined in shared/performance/cpu_affinity.cpp.
// Pins the process default CPU set to the Performance cores so the recomp's heavy
// threads don't land on E-cores. Env-gated (NHL_PIN_PCORES, default ON); no-op on
// AMD / non-hybrid CPUs. Confined to its own TU so <windows.h> stays out of here.
void rex_pin_pcores_if_hybrid();

// 1 ms system timer and no Windows power throttling for this process (also in
// shared/performance/cpu_affinity.cpp): the SDK paces with Sleep(1). NHL_TIMER_RESOLUTION=0 skips.
void rex_request_timer_resolution();

// Pacing-thread priority boost (shared/performance/pacing_priority.h, cpu_affinity.cpp):
// NHL_PRIORITY=0 disables.
void rex_start_pacing_priority();

#ifdef NHL_HAVE_VULKAN_BACKEND
// Lockstep netplay (online/client/netplay/netplay.cpp). Env-gated (NHL_NETPLAY); no-op when unset.
// Forward-declared so <winsock2.h> stays out of here.
namespace nhl::netplay { void Init(); }
#endif

class NhllegacyApp : public rex::ReXApp {
 public:
  using rex::ReXApp::ReXApp;

  static std::unique_ptr<rex::ui::WindowedApp> Create(
      rex::ui::WindowedAppContext& ctx) {
    return std::unique_ptr<NhllegacyApp>(new NhllegacyApp(ctx, "nhllegacy",
        PPCImageConfig));
  }

  void OnPreSetup(rex::RuntimeConfig& config) override {
    nhl::headless::InstallIfRequested();  // before the SDK creates the window, on this thread
    if (const char* e = std::getenv("NHL_MUTE"); e && std::strcmp(e, "1") == 0) {
      REXCVAR_SET(audio_mute, true);  // voice output checks NHL_MUTE itself (voice_wasapi.cpp)
      REXLOG_INFO("[nhl-audio] NHL_MUTE=1: audio muted");
    }
    nhl::schedule::Initialize(user_data_root());
    nhl::language::Initialize(user_data_root());
    nhl::save_guard::Initialize(user_data_root());  // before anything reads a save
    nhl::roster_upgrade::Initialize(user_data_root());  // old roster saves, upgraded at boot
    nhl::branding::StartWelcomeFetch();  // answered while the runtime sets up
    // PERF (Intel hybrid): pin the process to P-cores before any guest/SDK threads
    // spin up. Env-gated (NHL_PIN_PCORES, default ON); no-op on AMD / non-hybrid.
    rex_pin_pcores_if_hybrid();
    rex_request_timer_resolution();
    rex_start_pacing_priority();

#ifdef NHL_HAVE_VULKAN_BACKEND
    // Open the netplay socket before the guest starts polling input.
    nhl::netplay::Init();
#endif

    // Substitute our renderer for the SDK's default D3D12 backend. The base
    // SetupPresentation() set config.graphics to a stock D3D12GraphicsSystem
    // just before calling this hook; replace it with our subclass, which reuses
    // the SDK guest-GPU front-end and (for now) logs-and-delegates every draw.
#ifdef NHL_HAVE_VULKAN_BACKEND
    // Vulkan is the PRIMARY backend in this build — default it ON so end users get
    // the optimized Vulkan path (and the enhancements overlay) without setting any
    // env vars. NHL_VK_BACKEND_OFF=1 forces the legacy D3D12 path as a fallback for
    // GPUs lacking fragment-shader-interlock (the fsi path the in-game 3D needs).
    if (!std::getenv("NHL_VK_BACKEND") && !std::getenv("NHL_VK_BACKEND_OFF")) {
      _putenv_s("NHL_VK_BACKEND", "1");
    }
#endif
#ifdef NHL_HAVE_VULKAN_BACKEND
    // SPIKE: opt-in env gate to drive the SDK's native Vulkan ROV/EDRAM backend
    // instead of our D3D12 subclass. Phase A is the stock backend (no subclass) —
    // does the recomp boot→menu→gameplay on Vulkan, and how fast? Default (unset)
    // path is unchanged. NHL_VK_RT_PATH overrides the RT path ("rov"|"fsi").
    if (std::getenv("NHL_VK_BACKEND")) {
      // Our subclass (NhlVkGraphicsSystem) installs NhlVkCommandProcessor, which
      // taps IssueSwap/IssueDraw for the [nhl-vk-fps] report. Forwards to the base
      // Vulkan backend otherwise, so rendering matches the stock path.
      config.graphics = std::make_unique<nhl::graphics::NhlVkGraphicsSystem>();
      // Render-target path: host render targets ("fbo", the GPU's own render
      // targets and blending) by default. "fsi" emulates the 360's EDRAM per
      // pixel with fragment shader interlock: exact, but every pixel takes an
      // interlock and writes a storage buffer. Play Now on an RTX 4090: 5.9 ms
      // GPU per frame on fsi vs 4.4 ms on fbo, GPU load 89% vs 61%.
      // The host path used to draw the 3D scene black: a few 4x MSAA depth passes
      // were estimated to cover all of EDRAM, took ownership of the scene's
      // color, and the next resolve read depth. Estimating draw extents by
      // running the vertex shader on the CPU (execute_unclipped_draw_vs_on_cpu)
      // gives them their real size. NHL_VK_RT_PATH=fsi restores the EDRAM path.
      const char* vk_rt = std::getenv("NHL_VK_RT_PATH");
      const std::string rt_path = vk_rt && *vk_rt ? vk_rt : "fbo";
      REXCVAR_SET(render_target_path_vulkan, rt_path);
      if (rt_path != "fsi") {
        REXCVAR_SET(execute_unclipped_draw_vs_on_cpu, true);
      }
      REXLOG_INFO("[nhl-vk] render target path: {}", rt_path == "fsi" ? "fsi (EDRAM emulation)"
                                                                       : "host render targets");
      // Frame-end page refresh off (Xenia's default; ReXGlue defaults it on).
      // On, every frame forgets which CPU-written pages the GPU already has,
      // so unchanged vertex/index data is uploaded and write-protected again.
      // Gameplay, per frame: uploads 123 -> 28, protect calls 138 -> 43,
      // render passes ended ~120 -> ~64. NHL_CLEAR_PAGE_STATE=1 turns it back on.
      {
        const char* e = std::getenv("NHL_CLEAR_PAGE_STATE");
        const bool refresh = e && *e && *e != '0';
        REXCVAR_SET(clear_memory_page_state, refresh);
        REXLOG_INFO("[nhl-vk] frame-end page refresh: {}", refresh ? "on" : "off");
      }
      // Perf measurement wants the present rate uncapped: vsync is forced on below
      // (console-pacing experiment) and would peg fps at the refresh rate, hiding
      // both headroom and dense-scene drops. NHL_VK_NO_VSYNC=1 frees it.
      // Present mode: mailbox ahead of immediate. With V-Sync off the SDK prefers
      // immediate, which in a window on NVIDIA goes through a slow copy path:
      // measured uncapped, windowed and focused, 129 fps shown with gaps up to
      // 412 ms (immediate) vs 153 fps with gaps up to 41 ms (mailbox). Mailbox
      // still shows the newest frame without waiting for vblank. Only preferred,
      // not forced: drivers without mailbox (AMD on Windows) keep immediate
      // instead of falling back to a refresh-rate-limited FIFO mode.
      // NHL_VK_PRESENT_IMMEDIATE=1 restores immediate for A/B tests.
      if (!std::getenv("NHL_VK_PRESENT_IMMEDIATE")) {
        REXCVAR_SET(vulkan_prefer_present_mode_mailbox, true);
      }
      if (std::getenv("NHL_VK_NO_VSYNC")) {
        REXCVAR_SET(vsync, false);
        REXLOG_INFO("[nhl-vk-spike] vsync disabled for perf measurement");
      }
      // Goalie/player equipment maps are runtime-composited via EDRAM resolves;
      // without reading the resolve result back to guest RAM, later texture fetches
      // sample stale garbage (green/striped pads). Mirror the beta D3D12 fix
      // (readback_resolve=full + the backend enable) on Vulkan. NHL_VK_NO_READBACK
      // disables it for A/B.
      if (!std::getenv("NHL_VK_NO_READBACK")) {
        // "some": read the previous frame's resolve, copied only on a cache miss,
        // instead of "full", which drains the GPU on every resolve and stalls the
        // command-processor thread (documentation/archive/cpu-perf-optimization-plan.md, Phase 4).
        // Live on an i5-13420H + RTX 2050, Play Now gameplay: full 42.5 fps avg
        // (7% of seconds >= 60), some 83.8 (96%), with equipment and goalie pads
        // correct. "fast" (copy every frame) was as quick but drew a goalie's pads
        // with the other team's colors. NHL_VK_READBACK_MODE=full|fast|some overrides.
        const char* mode = std::getenv("NHL_VK_READBACK_MODE");
        REXCVAR_SET(readback_resolve, std::string(mode && *mode ? mode : "some"));
        REXCVAR_SET(vulkan_readback_resolve, true);
        // Size-gated readback (the SDK honors NHL_VK_READBACK_MAX_LEN in the Vulkan
        // resolve path): kFull does a full GPU drain per resolve so the CPU memcpy
        // reads current pixels, but that drain is only NEEDED for the small
        // runtime-composited equipment textures the guest CPU re-reads (helmet ~960
        // KB, goalie ~2.3 MB resolves). The large framebuffer resolves (1280x720x4
        // = ~3.6 MB, ~7/frame) are GPU-consumed for present and never CPU-read, yet
        // were draining the GPU every frame — the dominant CP-thread stall (~1.33x
        // bench, validated live: helmets+goalies correct at 3 MB; both regress below
        // ~1 MB). Default the threshold to 3 MB (keeps every composite, skips only
        // the framebuffers). Override via the env (set to 0 to disable the gate).
        if (!std::getenv("NHL_VK_READBACK_MAX_LEN")) {
          _putenv_s("NHL_VK_READBACK_MAX_LEN", "3000000");
        }
        REXLOG_INFO("[nhl-vk] resolve readback enabled (readback_resolve={}, "
                    "size gate {} B)", REXCVAR_GET(readback_resolve),
                    std::getenv("NHL_VK_READBACK_MAX_LEN"));
      }
      // Deepen the audio queue on the Vulkan/SSAA path: at >=2x the CP thread
      // stalls on resolution-scaled swap/fence work and starves the guest audio
      // refill under the 60Hz vsync interrupt cadence, draining the SDL queue to
      // silence (pops/crackle). A deeper queue (16 frames, ~85 ms) rides through
      // those pacing hitches. Read once by AudioSystem at setup; clamp 4-64 lives
      // in the SDK. NHL_AUDIO_MAXQFRAMES overrides for latency/robustness A/B.
      {
        int32_t qframes = 16;
        if (const char* e = std::getenv("NHL_AUDIO_MAXQFRAMES"); e && *e) {
          qframes = int32_t(std::strtol(e, nullptr, 10));
        }
        REXCVAR_SET(audio_maxqframes, qframes);
        REXLOG_INFO("[nhl-audio] audio_maxqframes set to {} (deeper queue vs SSAA "
                    "frame-pacing underruns)",
                    qframes);
      }
      // Enable Guide/PS button pass-through so the host can read it
      // (XInputGetStateEx ordinal 100 / SDL mapping) to toggle the enhancements
      // overlay. The guest never reads Guide (the 360 reserved it for the
      // dashboard), so capturing it host-side never conflicts with gameplay.
      REXCVAR_SET(guide_button, true);
      REXLOG_INFO("[nhl-vk-spike] Vulkan backend selected (render_target_path_vulkan={})",
                  vk_rt ? vk_rt : "fsi");
    } else
#endif
    config.graphics = std::make_unique<nhl::graphics::NhlD3D12GraphicsSystem>();
    REXCVAR_SET(protect_zero, false);  // see comment at REXCVAR_DECLARE above
    // NHL Legacy reads heap fields it never wrote (sub_82705510 record walk);
    // it relies on allocations being zero-filled like Xenia/Windows provide.
    REXCVAR_SET(scribble_heap, false);
    // Session-7 experiment: the FE script/Flash timeline runs ~5-6x slow with
    // the main loop unthrottled at ~125fps. Pace like a console (60Hz vsync)
    // to test whether the dt divergence is pacing-coupled. (Skip when the Vulkan
    // spike asked for uncapped present via NHL_VK_NO_VSYNC, set above.)
    if (!std::getenv("NHL_VK_NO_VSYNC")) {
      REXCVAR_SET(vsync, true);
    }
    // Xenia warns "Texture fetch constant has 'invalid' type" on the boot
    // screens and renders anyway with this enabled; testing whether the
    // green flash/overlay artifacts come from skipped fetches.
    REXCVAR_SET(gpu_allow_invalid_fetch_constants, true);
    // Accurate EDRAM path (in-game scene renders black under the rtv path).
    REXCVAR_SET(render_target_path_d3d12, std::string("rov"));
    // Black-screen diagnosis: flip to true to dump the guest PM4 stream to
    // gpu_trace/<title>_stream.xtr (~5MB / 25s boot). Parse with
    // tools/re/parse_gpu_trace.py / trace_resolve_analysis.py. Xenia accepts the
    // same flags and produces the same format (v1) for side-by-side diffs.
    REXCVAR_SET(trace_gpu_stream, false);
    REXCVAR_SET(trace_gpu_prefix, std::string("gpu_trace/"));
    // --- Resolution: native 1080p, lighter GPU load ---
    // The 360 renders at 1280x720. draw_resolution_scale is an integer
    // multiplier (1 => native 720p, 2 => 1440p supersampled), so there is no
    // exact 1080p internal render. Use native 720p internal (much lower GPU
    // cost than the prior 2x2) and target a 1920x1080 window (or the launcher's
    // window size).
    REXCVAR_SET(draw_resolution_scale_x, 1);
    REXCVAR_SET(draw_resolution_scale_y, 1);
    REXCVAR_SET(window_width, nhl::LoadWindowWidth(1920));
    REXCVAR_SET(window_height, nhl::LoadWindowHeight(1080));
    // NHL_VK_WINDOW=<w>x<h> (test rigs): this window size, whatever the launcher saved.
    if (const char* e = std::getenv("NHL_VK_WINDOW"); e && *e) {
      int w = 0, h = 0;
      if (std::sscanf(e, "%dx%d", &w, &h) == 2 && w >= 320 && h >= 180) {
        REXCVAR_SET(window_width, w);
        REXCVAR_SET(window_height, h);
      }
    }

    // Display mode + monitor: apply the persisted overlay choices (and optional
    // dev env overrides) at launch. Both SDK cvars are read once during
    // SetupPresentation, so they must be set before the window is created here.
    {
      int start_mode = nhl::LoadDisplayMode(nhl::kWindowed);
      if (const char* e = std::getenv("NHL_VK_FULLSCREEN"); e && *e) {  // 0, 1 borderless, 2 fullscreen
        start_mode = std::clamp(int(std::strtol(e, nullptr, 10)), 0, 2);
      }
      display_mode_.store(start_mode, std::memory_order_relaxed);
#ifdef NHL_HAVE_VULKAN_BACKEND
      // Only then: it nearly halves the frame rate on NVIDIA cards. Fullscreen picked later in
      // the session is borderless until the next start.
      if (start_mode == nhl::kExclusiveFullscreen) rex::ui::vulkan::AllowFullscreenExclusive();
#endif
      if (start_mode != nhl::kWindowed) {
        REXCVAR_SET(fullscreen, true);
        REXLOG_INFO("[nhl-display] starting {}", start_mode == nhl::kBorderless ? "borderless" : "fullscreen");
      }
      int32_t mon = nhl::LoadMonitor(/*fallback=*/0);
      if (const char* e = std::getenv("NHL_VK_MONITOR"); e && *e) {
        mon = int32_t(std::strtol(e, nullptr, 10));
      }
      if (mon > 0) {
        REXCVAR_SET(monitor, mon);
        REXLOG_INFO("[nhl-display] target monitor index {}", mon);
      }

      // V-Sync: restart-required SDK cvar. Apply the persisted overlay choice;
      // an absent key leaves the SDK default (true) untouched.
      REXCVAR_SET(vsync, nhl::LoadVsync(REXCVAR_GET(vsync)));

#ifdef NHL_HAVE_VULKAN_BACKEND
      // Frame-rate cap: restart-required (sets the guest vblank rate, read once
      // at GPU setup). 0 = the game's own pacing; uncapped by default.
      nhl::frame_pacing::Configure(nhl::LoadFpsCap(nhl::kDefaultFpsCap));
#endif
    }
#ifdef NHL_HAVE_VULKAN_BACKEND
    // Enhancement A (documentation/archive/vulkan-enhancements-kickoff-prompt.md §3.A): internal-
    // resolution supersampling. The SDK renders the guest 1280x720 internally and
    // downsamples to the window; draw_resolution_scale is an integer multiplier
    // (2 => 1440p internal). Env-driven so 1x/2x A/B needs no rebuild. Only
    // meaningful on the Vulkan fsi path; clamp 1..2. Capped at 2x because at 3x/4x
    // the scaled resolve buffer (512 MB * scale_area) exceeds this GPU class's 4 GB
    // maxStorageBufferRange, so CPU-reread equipment composites can't be read back
    // (render black) and reading past 4 GB hard-faults the GPU. Falls back to the
    // default 1 when unset/invalid.
    if (std::getenv("NHL_VK_BACKEND")) {
      // Supersampling scale: the persisted overlay choice (nhl_enhancements.ini)
      // takes effect at launch; NHL_VK_SS env is a dev override. 0 => unset, leave
      // the default 1x. Restart-required (read once at backend init).
      int32_t scale = nhl::LoadSupersampling(/*fallback=*/0);
      if (const char* ss = std::getenv("NHL_VK_SS"); ss && *ss) {
        scale = int32_t(std::strtol(ss, nullptr, 10));
      }
      if (Render1080pRequested()) {
        // 1080p: 1.5x (1920x1080 internal), wins over supersampling.
        REXCVAR_SET(draw_resolution_scale_1_5x, true);
        // At 1.5x the half-pixel offset is 0.75 host pixel: scene copies then
        // sample on texel edges and repeat columns (board ads read "ZAMMBONI",
        // thin details flicker as the camera moves). Off, they map 1:1.
        REXCVAR_SET(half_pixel_offset, false);
        REXLOG_INFO("[nhl-vk-ss] internal resolution 1.5x (internal 1920x1080)");
      } else if (scale >= 1) {
        // Hard cap at 2x (see above). NHL_VK_SS_ALLOW_UNSAFE=1 lifts the cap for
        // developers reproducing the >4 GB scaled-buffer fault; do NOT ship with it.
        int32_t ss_cap = std::getenv("NHL_VK_SS_ALLOW_UNSAFE") ? 4 : 2;
        if (scale > ss_cap) scale = ss_cap;
        REXCVAR_SET(draw_resolution_scale_x, scale);
        REXCVAR_SET(draw_resolution_scale_y, scale);
        REXLOG_INFO("[nhl-vk-ss] internal-resolution supersampling {}x "
                    "(internal {}x{})",
                    scale, 1280 * scale, 720 * scale);
      }

      // FidelityFX present-time scaler (FSR/CAS). Only present when the SDK was
      // built with REXGLUE_ENABLE_FIDELITYFX=ON; the cvars are restart-required,
      // so apply the persisted overlay choices here before SetupPresentation.
      // Default bilinear (no FidelityFX pass): players asked for FSR to be
      // opt-in. FSR and CAS are chosen in the launcher or the overlay.
#if defined(REX_HAS_FIDELITYFX_SDK)
      {
        const std::string effect = nhl::LoadFfxEffect(/*fallback=*/"bilinear");
        if (effect != "bilinear") {
          REXCVAR_SET(present_effect, effect);
          REXCVAR_SET(present_cas_additional_sharpness,
                      nhl::LoadFfxCasSharpness(REXCVAR_GET(present_cas_additional_sharpness)));
          REXCVAR_SET(present_fsr_sharpness_reduction,
                      nhl::LoadFfxFsrSharpness(REXCVAR_GET(present_fsr_sharpness_reduction)));
          REXLOG_INFO("[nhl-vk-ffx] present effect '{}'", effect);
        }
      }
#endif

      // Color-grade post-process. Hot-reloadable, but the persisted overlay look
      // is applied here so it's live from the first frame. No-op unless enabled.
      if (nhl::LoadGradeEnable(/*fallback=*/false)) {
        REXCVAR_SET(present_grade_enable, true);
        REXCVAR_SET(present_grade_exposure, nhl::LoadGradeExposure(0.0));
        REXCVAR_SET(present_grade_contrast, nhl::LoadGradeContrast(1.0));
        REXCVAR_SET(present_grade_saturation, nhl::LoadGradeSaturation(1.0));
        REXCVAR_SET(present_grade_brightness, nhl::LoadGradeBrightness(0.0));
        REXCVAR_SET(present_grade_temperature, nhl::LoadGradeTemperature(0.0));
        REXCVAR_SET(present_grade_tint, nhl::LoadGradeTint(0.0));
        REXCVAR_SET(present_grade_tonemap, nhl::LoadGradeTonemap(0.0));
        REXLOG_INFO("[nhl-vk-grade] color grade enabled from persisted settings");
      }

      // Anisotropic filtering (nhl_settings.h): 16x unless chosen otherwise.
      REXCVAR_SET(anisotropic_override, nhl::LoadAnisotropic(/*fallback=*/5));
      if (nhl::LoadFxaa(/*fallback=*/false)) {
        REXCVAR_SET(swap_post_effect, std::string("fxaa"));
      }

      // Soften shadows: restore bilinear filtering on the guest's depth/shadow
      // maps to reduce the hard, pixelated "striped" look up close. Hot-reloadable
      // (read per-draw in the texture cache), so applying the persisted choice here
      // just makes it live from the first frame. NHL_VK_SHADOW_FILTER env overrides.
      {
        bool soften = nhl::LoadShadowFilterLinear(/*fallback=*/true);
        if (const char* sf = std::getenv("NHL_VK_SHADOW_FILTER"); sf && *sf) {
          soften = (sf[0] == '1' || sf[0] == 't' || sf[0] == 'T');
        }
        REXCVAR_SET(shadow_filter_linear, soften);
        if (soften) {
          REXLOG_INFO("[nhl-vk-shadow] bilinear shadow filtering enabled");
        }

        // Extra depth-domain blur passes (0 = off). Hot-reloadable; NHL_VK_SHADOW_BLUR
        // env overrides the persisted choice.
        int softness = nhl::LoadShadowSoftness(REXCVAR_GET(shadow_softness));
        if (const char* sb = std::getenv("NHL_VK_SHADOW_BLUR"); sb && *sb) {
          softness = int(std::strtol(sb, nullptr, 10));
        }
        if (softness < 0) softness = 0;
        if (softness > 4) softness = 4;
        REXCVAR_SET(shadow_softness, softness);
        if (softness > 0) {
          REXLOG_INFO("[nhl-vk-shadow] shadow softness blur passes = {}", softness);
        }
      }
    }
#endif
    // Opt-in D3D12 debug layer (NHL_BETA_D3D12_DEBUG): must be set before the
    // provider creates the device. Used to get the exact device-removal reason
    // while debugging the beta owned-draw path.
    if (std::getenv("NHL_BETA_D3D12_DEBUG")) {
      REXCVAR_SET(d3d12_debug, true);
      REXLOG_INFO("[nhl-beta] D3D12 debug layer enabled via NHL_BETA_D3D12_DEBUG");
    }
    // Opt-in verbose SDK logging (NHL_LOG_LEVEL=debug|trace): surfaces the texture
    // cache's per-texture create/load actions (TextureKey::LogAction) for diagnosing
    // textures that bind but sample zero.
    if (const char* lvl = std::getenv("NHL_LOG_LEVEL")) {
      REXCVAR_SET(log_level, std::string(lvl));
      // The logger tree is already initialized by the time OnPreSetup runs, so the
      // cvar alone is too late — apply the level to all live categories directly.
      rex::SetAllLevels(spdlog::level::from_str(lvl));
      REXLOG_INFO("[nhl-beta] log_level={} via NHL_LOG_LEVEL", lvl);
    }
    // Force the BINDFUL descriptor path under the beta backend. The base
    // D3D12CommandProcessor (which owns root-signature creation) otherwise picks
    // bindless on capable HW (RTX 4080), so ConfigurePipeline hands our owned
    // draw a BINDLESS root signature whose param[5] is a CBV (SystemConstants),
    // not the SharedMemoryAndEdram descriptor table our bindful binding code
    // assumes — SetGraphicsRootDescriptorTable(5) then faults the draw. Bindful
    // makes the base CP, our PipelineCache, and our hand-written binding code
    // agree. Gated on beta so default gameplay keeps the faster bindless path.
    if (const char* be = std::getenv("NHL_BACKEND"); be && std::strcmp(be, "beta") == 0) {
      REXCVAR_SET(d3d12_bindless, false);
      REXLOG_INFO("[nhl-beta] forcing bindful descriptor path (d3d12_bindless=false) for beta");
      // Synchronous pipeline creation (0 creation threads) for beta: the owned-draw
      // takeover otherwise hit an async PSO-creation race (device-removal crash, and
      // root-sig/PSO id=201 mismatches) because the async thread read register state
      // after our per-draw MSAA override was restored. Synchronous = built inline,
      // deterministic. Override with NHL_BETA_PSO_SYNC=<n> for experiments.
      int32_t pso_threads = 0;
      if (const char* v = std::getenv("NHL_BETA_PSO_SYNC")) {
        pso_threads = int32_t(std::strtol(v, nullptr, 10));
      }
      REXCVAR_SET(d3d12_pipeline_creation_threads, pso_threads);
      REXLOG_INFO("[nhl-beta] d3d12_pipeline_creation_threads = {}", pso_threads);
      // Disable sparse/tiled shared memory for beta (full 512 MB buffer). Under
      // RenderDoc (which forces this off) the textured root sig was built correctly
      // (8 params) and the id=708 race disappeared — the sparse-buffer path appears
      // to perturb the shader binding-population timing. NHL_BETA_TILED=1 to re-enable.
      if (!std::getenv("NHL_BETA_TILED")) {
        REXCVAR_SET(d3d12_tiled_shared_memory, false);
        REXLOG_INFO("[nhl-beta] d3d12_tiled_shared_memory = false (full buffer)");
      }
    }
  }

  // End-user installs assembled by the installer (nhl-legacy-builder) ship game data in a
  // "game" directory next to the exe and launch with no arguments. Fill the
  // default only when no --game_data_root was provided (cvar empty) so the
  // dev workflow — explicit flag, tools/re/drive.ps1 — keeps winning.
  void OnConfigurePaths(rex::PathConfig& paths) override {
    if (paths.game_data_root.empty()) {
      const std::filesystem::path candidate =
          rex::filesystem::GetExecutableFolder() / "game";
      std::error_code ec;
      if (std::filesystem::is_directory(candidate, ec)) {
        paths.game_data_root = candidate;
      }
    }
  }

  // NHL Legacy probes cache:\ during boot; rexruntime 0.8.0 only mounts
  // game: (and update: when present), and the guest boot path crashes in
  // file/volume bookkeeping (sub_82705510) right after the failed cache
  // opens. Mirror Xenia: back cache: with a writable host directory.
  //
  // Loose-file overlay: NHL Legacy's resource loader probes cache:\<logical
  // path> before falling back to the .big archive under game:\. When the
  // extracted loose-asset tree (game_data_root/_compiled) is present, mount it
  // read-only *beneath* the writable scratch dir via a UnionDevice, so the
  // guest serves loose files (easy replacement) while its own cache writes stay
  // isolated in cache_dir. (The X360 .big files are EA "EB\0\3" — un-reversed,
  // LZX-compressed — so overlaying loose files is how we avoid repacking them.)
  void OnPreLaunchModule() override {
    if (auto* gs = static_cast<rex::graphics::GraphicsSystem*>(runtime()->graphics_system());
        gs && gs->memory()) {
      nhl::crash::Install(gs->memory()->TranslateVirtual<uint8_t*>(0));
      nhl::hang::Start();
      nhl::dev::StartWatch(gs->memory()->TranslateVirtual<uint8_t*>(0));
    }
    nhl::fast_boot::Start();
    nhl::discord_presence::Start();  // Discord Rich Presence (off with the setting)
    // Mods' patches on data (offline/mods/mods.h): the image is in guest memory, the game has not started.
    if (auto* memory = runtime()->memory()) {
      nhl::mods::ApplyDataPatches(memory->TranslateVirtual<uint8_t*>(0));
      nhl::online::AddGmcPeriods(memory->TranslateVirtual<uint8_t*>(0));
    }
  }

  void OnPostSetup() override {
    namespace fs = rex::filesystem;
    // The SDK titles the window after the app ("nhllegacy <build>").
    if (window()) window()->SetTitle("RinkSide");
    // Keep the PC and the screen awake while the game runs. A controller (SDL/XInput) never resets
    // Windows' idle timer the way the keyboard and mouse do, so a laptop playing on a pad alone
    // fell asleep mid-game at its sleep timeout. ES_CONTINUOUS holds for this thread's life (the
    // UI thread: the whole session) and goes away with the process.
    if (!SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED))
      REXLOG_WARN("[power] could not keep the PC awake (SetThreadExecutionState failed)");
    else
      REXLOG_INFO("[power] keeping the PC and display awake while the game runs");
    const std::filesystem::path cache_dir = cache_root() / "guest";
    std::error_code ec;
    std::filesystem::create_directories(cache_dir, ec);
#ifdef NHL_HAVE_VULKAN_BACKEND
    // Before the SDK opens shader storage (after OnPostSetup).
    nhl::shader_seed::Merge(rex::filesystem::GetExecutableFolder(), cache_root());
#endif

    const std::filesystem::path loose_root = game_data_root() / "_compiled";
    // Player mods (<game>/mods): read before anything below serves or patches a game file.
    nhl::mods::Scan(game_data_root());
    // Files made at startup never go in the scratch cache: the guest opens files
    // relative to their folder and a scratch folder wins as a whole, so one file
    // there hid everything else in its folder (new team logos, menu patches in
    // _mods). The loose tree serves them file by file instead. Older builds' are
    // removed from the scratch cache (the game writes nothing under fe there).
    std::filesystem::remove_all(cache_dir / "fe", ec);
    // branding::PrepareAssets remakes the generated tree when its inputs changed.
    const std::filesystem::path generated = cache_root() / "generated";
    nhllegacy::LooseTreeDevice::SetGeneratedRoot(generated);
    nhl::modern::PrepareAssets(loose_root, game_data_root() / "_mods");
    nhl::commentary::Initialize(game_data_root());
    nhl::branding::PrepareAssets(loose_root, generated);
    // Loose .dds texture overrides (converted to .rx2 at load via tdb-rx2-ffi).
    const std::filesystem::path tex_override_root = game_data_root() / "_loose_tex";
    const bool overlaid = std::filesystem::is_directory(loose_root, ec);

    nhllegacy::UnionDevice* union_dev = nullptr;
    std::unique_ptr<fs::Device> device;
    if (overlaid) {
      auto ud = std::make_unique<nhllegacy::UnionDevice>(
          "\\CACHE", cache_dir, loose_root, tex_override_root);
      union_dev = ud.get();  // stays valid after the move into the VFS
      device = std::move(ud);
    } else {
      device = std::make_unique<fs::HostPathDevice>("\\CACHE", cache_dir,
          /*read_only=*/false);
    }

    auto* vfs = runtime()->file_system();
    if (device->Initialize() && vfs->RegisterDevice(std::move(device))) {
      vfs->RegisterSymbolicLink("cache:", "\\CACHE");
      if (overlaid) {
        // The union mount succeeds on the writable upper layer alone, so only claim
        // the loose overlay is active when the read-only lower layer actually
        // initialized — otherwise loose-file overrides silently do nothing.
        if (union_dev && union_dev->lower_active()) {
          // Verified end-to-end: the guest's per-subfile cache:\<path> lookups
          // (rendering/*.rx2, attribdb/*.vlt, fe/*.bin, ...) now resolve to loose
          // files in _compiled via this union, while whole-archive probes
          // (cache:\*.big) miss and fall back to game:\ as before. Texture .rx2
          // with loose .dds overrides under _loose_tex are converted at load.
          REXLOG_INFO("[loose-overlay] mounted {} read-only beneath cache: {}",
                      loose_root.string(), cache_dir.string());
        } else {
          REXLOG_WARN("[loose-overlay] loose layer UNAVAILABLE ({}); cache: is "
                      "writable-only and loose-file overrides will NOT apply",
                      loose_root.string());
        }
      }
    }
  }

#ifdef NHL_HAVE_VULKAN_BACKEND
  // Stand up the in-game enhancements overlay (Vulkan-path only). Called by the
  // SDK from SetupPresentation after the ImGui drawer exists. The dialog is
  // always registered with the drawer so its per-frame OnDraw can poll the
  // controller Guide/PS button (toggle) even while hidden. We hand it two hooks:
  // a controller poll (host-side InputSystem::GetState — catches both Xbox
  // XInput and PlayStation/SDL pads, both mapped to X_INPUT_GAMEPAD_GUIDE) and
  // the Vulkan fps/draws snapshot for the perf HUD.
  // The chat font and the rank icons join the ImGui atlas before it is built.
  void OnConfigureFonts(ImFontAtlas* atlas) override {
    nhl::ui::NhlChatDialog::AddFont(atlas);
    nhl::ui::NhlEnhancementsDialog::AddFonts(atlas);
    nhl::ui::NhlRatingCard::AddIcons(atlas);  // last: builds the atlas
  }

  void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override {
    // The SDK's developer overlays (F3 debug, F4 settings, backtick console) are
    // not for players: F1 is RinkSide's menu. NHL_DEV_OVERLAYS=1 keeps them.
    const char* dev_overlays = std::getenv("NHL_DEV_OVERLAYS");
    if (!dev_overlays || std::strcmp(dev_overlays, "1") != 0) {
      rex::ui::UnregisterBind("bind_debug_overlay");
      rex::ui::UnregisterBind("bind_settings");
      rex::ui::UnregisterBind("bind_console");
    }
    if (!std::getenv("NHL_VK_BACKEND")) {
      return;  // enhancements overlay belongs to the Vulkan-fsi enhancement set
    }
    chat_overlay_ = std::make_unique<nhl::ui::NhlChatDialog>(drawer);
    rating_card_ = std::make_unique<nhl::ui::NhlRatingCard>(drawer);
    scorer_banner_ = std::make_unique<nhl::ui::NhlScorerBanner>(drawer);
    lobby_pictures_ = std::make_unique<nhl::ui::NhlLobbyPictures>(drawer);
    auto poll_pad = [this]() -> nhl::ui::PadState {
      nhl::ui::PadState pad;
      auto* input = static_cast<rex::input::InputSystem*>(runtime()->input_system());
      if (!input) {
        return pad;
      }
      float best_mag = 0.0f;
      for (uint32_t user = 0; user < 4; ++user) {
        rex::input::X_INPUT_STATE state{};
        // GetState returns rex::X_RESULT; 0 == X_ERROR_SUCCESS. (The macro itself
        // expands to an unqualified X_RESULT cast that only resolves inside
        // namespace rex, so compare the literal here.) A scripted test pad
        // (NHL_DEV_PAD) stands in for pad 0 here too, as it does for the game.
        uint32_t scripted = 0;
        if (user == 0 && nhl::dev_pad::GetState(0, &state, &scripted)) {
          if (scripted != 0) continue;
        } else if (input->GetState(user, &state) != 0) {
          continue;
        }
        pad.connected = true;
        pad.buttons |= static_cast<uint16_t>(state.gamepad.buttons);
        // Left stick from whichever connected pad is deflected most, so any
        // controller drives the menu.
        const float lx = static_cast<float>(state.gamepad.thumb_lx) / 32767.0f;
        const float ly = static_cast<float>(state.gamepad.thumb_ly) / 32767.0f;
        const float mag = std::fabs(lx) + std::fabs(ly);
        if (mag > best_mag) {
          best_mag = mag;
          pad.lx = lx;
          pad.ly = ly;
        }
      }
      return pad;
    };
    auto perf = []() -> nhl::ui::PerfSnapshot {
      const nhl::graphics::NhlVkPerfSnapshot s = nhl::graphics::ReadVkPerf();
      return nhl::ui::PerfSnapshot{s.fps, s.frame_ms, s.draws_per_frame,
                                   s.frames_total, s.valid,
                                   nhl::graphics::VkSwapCount()};
    };
    // Change the client-area resolution without restarting. The SDK tracks the
    // new desired size from the resulting WM_SIZE event.
    auto resize_window_now = [](rex::ui::Window* w, int logical_width, int logical_height) {
      if (!w || w->IsFullscreen()) return;
      HWND hwnd = static_cast<HWND>(w->GetNativeWindowHandle());
      RECT outer{}, client{};
      if (!hwnd || !GetWindowRect(hwnd, &outer) || !GetClientRect(hwnd, &client)) return;
      const int target_client_width = int(w->SizeToPhysical(uint32_t(logical_width)));
      const int target_client_height = int(w->SizeToPhysical(uint32_t(logical_height)));
      const int outer_width = (outer.right - outer.left) + target_client_width -
                              (client.right - client.left);
      const int outer_height = (outer.bottom - outer.top) + target_client_height -
                               (client.bottom - client.top);
      SetWindowPos(hwnd, nullptr, 0, 0, outer_width, outer_height,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    };
    auto set_window_size = [this, resize_window_now](int width, int height) {
      app_context().CallInUIThreadDeferred([this, resize_window_now, width, height]() {
        if (auto* w = window()) resize_window_now(w, width, height);
      });
    };
    // Fullscreen and windowed resolution changes run on the UI/message thread.
    // Preserve the chosen windowed size while fullscreen is active and restore
    // it when returning to windowed mode.
    // Borderless and fullscreen are the same window covering the monitor; fullscreen
    // also takes the display exclusively while it is in front (WatchExclusiveFullscreen).
    auto set_display_mode = [this, resize_window_now](int mode) {
      mode = std::clamp(mode, 0, 2);
      display_mode_.store(mode, std::memory_order_relaxed);
      const bool fs = mode != nhl::kWindowed;
      if (mode == nhl::kBorderless) rex::ui::vulkan::SetFullscreenExclusive(false);
      // Picking fullscreen again tries exclusive mode again after a refusal (the
      // presenter otherwise stays borderless for the session once refused).
      if (mode == nhl::kExclusiveFullscreen) rex::ui::vulkan::RetryFullscreenExclusive();
      app_context().CallInUIThreadDeferred([this, resize_window_now, fs]() {
        if (auto* w = window()) {
          if (w->IsFullscreen() != fs) w->SetFullscreen(fs);
          if (!fs) {
            resize_window_now(w, nhl::LoadWindowWidth(1920), nhl::LoadWindowHeight(1080));
          }
        }
      });
      nhl::SaveDisplayMode(mode);
      if (fs) nhl::SaveFullscreenKind(mode);
      REXLOG_INFO("[nhl-display] {}", mode == nhl::kWindowed     ? "windowed"
                                      : mode == nhl::kBorderless ? "borderless"
                                                                 : "fullscreen");
    };
    auto display_mode = [this]() -> int { return display_mode_.load(std::memory_order_relaxed); };
    WatchExclusiveFullscreen();
    // The mouse pointer hides itself over the game after a few seconds without
    // moving and comes back as soon as the mouse moves (the SDK's auto-hide).
    if (auto* w = window()) w->SetCursorVisibility(rex::ui::Window::CursorVisibility::kAutoHidden);
    auto on_exit = []() {
      // The recomp's normal app/kernel/GPU teardown (QuitFromUIThread -> OnDestroy,
      // which joins the still-running guest thread) HANGS when torn down mid-guest-
      // lifecycle — the trace-replay path documents the same hazard and deliberately
      // hard-exits. A graceful quit here hung on "Exit Game". The game has nothing
      // unsaved at this point, so flush the log and terminate the process directly.
#ifdef NHL_PGO_INSTRUMENT
      __llvm_profile_write_file();  // capture the PGO profile before hard-exit
#endif
      rex::ShutdownLogging();
      ::TerminateProcess(::GetCurrentProcess(), 0u);
    };
    // Live engine-tunable store (World B). Built lazily on a worker thread when
    // the overlay's "Engine Tunables" section is first opened (the scan is only
    // valid post tweak-registration). The guest memory base is resolved by this
    // provider AT BUILD TIME, not now — OnCreateDialogs runs before the guest
    // memory subsystem is initialized, so touching it here would crash.
    {
      auto vbase_provider = [this]() -> const uint8_t* {
        auto* gs = static_cast<rex::graphics::GraphicsSystem*>(runtime()->graphics_system());
        return (gs && gs->memory())
                   ? gs->memory()->TranslateVirtual<const uint8_t*>(0u)
                   : nullptr;
      };
      tunable_store_ =
          std::make_unique<nhllegacy::TunableRuntimeStore>(std::move(vbase_provider));
      // If nhl_tunables.json already has saved overrides, kick the build after a
      // registration delay so they are loaded for the next friend game even if
      // the overlay is never opened (the overlay writes them live there).
      if (std::filesystem::exists(nhllegacy::TunablesOverridePath())) {
        unsigned delay_ms = 12000;
        if (const char* d = std::getenv("NHL_DUMP_DELAY_MS"); d && *d)
          delay_ms = static_cast<unsigned>(strtoul(d, nullptr, 0));
        auto* store = tunable_store_.get();
        std::thread([store, delay_ms]() {
          ::Sleep(delay_ms);
          store->RequestBuild();  // loads persisted overrides on completion
        }).detach();
      }
    }
    // Developer Tools: scan live guest memory for the create-player stick-picker
    // list (docs/.../editplayer-equipment-enumeration.md). Resolves the guest
    // membase at click time (the guest is running by then) and runs the scan on a
    // detached thread so the present loop never stalls. Writes next to the exe.
    auto dev_scan_stick_list = [this]() {
      auto* gs = static_cast<rex::graphics::GraphicsSystem*>(runtime()->graphics_system());
      const uint8_t* vbase =
          (gs && gs->memory()) ? gs->memory()->TranslateVirtual<const uint8_t*>(0u)
                               : nullptr;
      if (!vbase) {
        REXLOG_WARN("[stick-scan] no guest memory available");
        return;
      }
      const std::string out =
          (rex::filesystem::GetExecutableFolder() / "stick_list_scan.txt").string();
      std::thread([vbase, out]() {
        REXLOG_INFO("[stick-scan] scanning guest memory -> {}", out);
        nhllegacy::ScanStickList(vbase, out.c_str());
        REXLOG_INFO("[stick-scan] done -> {}", out);
      }).detach();
    };
    enh_overlay_ = std::make_unique<nhl::ui::NhlEnhancementsDialog>(
        drawer, std::move(poll_pad), std::move(perf), std::move(on_exit),
        std::move(set_display_mode), std::move(display_mode), std::move(set_window_size),
        tunable_store_.get(),
        std::move(dev_scan_stick_list));
    REXLOG_INFO("[nhl-vk] enhancements overlay ready (Guide/PS button or F1 to toggle)");
  }
#endif

  // Replay-and-screenshot mode. With NHL_REPLAY_XTR=<frame.xtr>, replay the
  // captured frame through the live backend + presenter (instead of launching
  // the guest), read back the presented image, and write replay_frame.png next
  // to the exe. Reuses the host's fully set-up window/presenter/command
  // processor, so the resolves + scaler complete — unlike the headless tool,
  // where IssueSwap had no presenter to flush into (black output).
  void LaunchModule() override {
#ifdef NHL_PGO_INSTRUMENT
    // PGO capture helper: with NHL_PGO_DUMP_AFTER=<seconds>, play normally, then
    // auto-flush the profile and hard-exit after that long — makes profile capture
    // scriptable and independent of overlay/Exit-Game navigation. Spawn the timer,
    // then fall through to the normal launch so the game actually runs.
    if (const char* s = std::getenv("NHL_PGO_DUMP_AFTER"); s && *s) {
      const unsigned secs = static_cast<unsigned>(std::strtoul(s, nullptr, 10));
      std::thread([secs]() {
        ::Sleep(secs * 1000u);
        std::fprintf(stderr, "[nhl-pgo] auto-dumping profile after %u s\n", secs);
        __llvm_profile_write_file();
        rex::ShutdownLogging();
        ::TerminateProcess(::GetCurrentProcess(), 0u);
      }).detach();
    }
    // NHL_PGO_DUMP_FILE=<path>: the same, as soon as that file exists, so a script can end the
    // capture when the scripted play is over (tools/e2e/pgo_capture.ps1).
    if (const char* f = std::getenv("NHL_PGO_DUMP_FILE"); f && *f) {
      std::thread([path = std::filesystem::path(f)]() {
        std::error_code ec;
        while (!std::filesystem::exists(path, ec)) ::Sleep(500u);
        const int failed = __llvm_profile_write_file();
        std::fprintf(stderr, "[nhl-pgo] profile %s\n", failed ? "NOT written" : "written");
        rex::ShutdownLogging();
        ::TerminateProcess(::GetCurrentProcess(), failed ? 1u : 0u);
      }).detach();
    }
#endif
    // Stage B of the Overall-formula hunt (overall_weights_dump.h). With
    // NHL_DUMP_OVERALL_WEIGHTS set, the image is already mapped into guest
    // memory by Setup, so scan it for the gCardOverallWeights_* anchors +
    // weight arrays and fast-exit WITHOUT launching the guest (no window, no
    // game loop). Reuses the NHL_REPLAY_XTR fast-exit discipline below.
    // Runtime variant: let the guest boot so its tweak registration runs, then
    // scan committed guest memory for the now-materialised name->value links
    // and dump the weight floats. Spawn the watcher, then fall through to the
    // normal LaunchModule so the guest actually starts registering.
    if (const char* rt = std::getenv("NHL_DUMP_OVERALL_RUNTIME"); rt && *rt) {
      auto* gs = static_cast<rex::graphics::GraphicsSystem*>(runtime()->graphics_system());
      const uint8_t* vbase =
          (gs && gs->memory()) ? gs->memory()->TranslateVirtual<const uint8_t*>(0u)
                               : nullptr;
      unsigned delay_ms = 12000;
      if (const char* d = std::getenv("NHL_DUMP_DELAY_MS"); d && *d) {
        delay_ms = static_cast<unsigned>(strtoul(d, nullptr, 0));
      }
      const std::string out =
          (rex::filesystem::GetExecutableFolder() / "overall_weights_runtime.txt")
              .string();
      if (vbase) {
        std::thread([vbase, out, delay_ms]() {
          std::fprintf(stderr, "[ovr-rt] waiting %u ms for tweak registration...\n",
                       delay_ms);
          ::Sleep(delay_ms);
          nhllegacy::DumpOverallWeightsRuntime(vbase, out.c_str());
          rex::ShutdownLogging();
          ::TerminateProcess(::GetCurrentProcess(), 0u);
        }).detach();
      } else {
        std::fprintf(stderr, "[ovr-rt] no memory base; cannot scan\n");
      }
      rex::ReXApp::LaunchModule();
      return;
    }

    // NHL_ANIM_DECODE: headless animation-decode harness (docs cba-format.md §6).
    // Milestone 0 validates the host->guest call mechanism by invoking the LEAF
    // decode fns (sub_82CE3750 / sub_82CA7330) on a synthetic asset and asserting
    // their outputs — no allocator, no booted guest needed — then fast-exits.
    // Value "1" = log-only; any other value = report-file path. Later milestones
    // (prime/seek/sub_82CA7BD0) will switch to the boot-then-decode pattern below.
    if (const char* ad = std::getenv("NHL_ANIM_DECODE"); ad && *ad) {
      // Milestone 1 recon: NHL_ANIM_DECODE=scan boots the guest, waits for it to
      // load anim.cba, then scans committed guest memory for resident GD records
      // and writes anim_scan_report.txt. Unlike milestone 0 (fast-exit), this must
      // let the guest run — same boot-then-scan pattern as NHL_DUMP_*_RUNTIME.
      if (std::strncmp(ad, "scan", 4) == 0) {
        const uint8_t* vbase =
            runtime()->memory() ? runtime()->memory()->virtual_membase() : nullptr;
        // anim.cba loads on-ice, not at the menu — so auto-fire the scan when the
        // bundle becomes resident (clip-name string appears in heap) rather than
        // racing a fixed delay against the user navigating into a game. Cap the
        // wait (default 5 min; NHL_DUMP_DELAY_MS overrides) and scan anyway on
        // timeout so a report always lands. Get into an on-ice game while it waits.
        unsigned timeout_ms = 300000;
        if (const char* d = std::getenv("NHL_DUMP_DELAY_MS"); d && *d) {
          timeout_ms = static_cast<unsigned>(strtoul(d, nullptr, 0));
        }
        const std::string out =
            (rex::filesystem::GetExecutableFolder() / "anim_scan_report.txt").string();
        if (vbase) {
          std::thread([vbase, out, timeout_ms]() {
            std::fprintf(stderr,
                         "[anim-scan] waiting up to %u ms for anim.cba to load "
                         "(get into an on-ice game)...\n",
                         timeout_ms);
            const bool loaded = nhllegacy::WaitForAnimData(vbase, timeout_ms);
            std::fprintf(stderr, "[anim-scan] %s — scanning now\n",
                         loaded ? "anim data detected" : "TIMEOUT (scanning anyway)");
            nhllegacy::RunAnimScan(vbase, out.c_str());
            rex::ShutdownLogging();
            ::TerminateProcess(::GetCurrentProcess(), 0u);
          }).detach();
        } else {
          std::fprintf(stderr, "[anim-scan] no membase; cannot scan\n");
        }
        rex::ReXApp::LaunchModule();  // boot the guest so anim.cba loads
        return;
      }
      const bool ok = nhllegacy::RunAnimDecode(runtime()->memory(), ad);
      rex::ShutdownLogging();
      ::TerminateProcess(::GetCurrentProcess(), ok ? 0u : 1u);
    }

    // NHL_DUMP_IMAGE: write the decompressed guest image (.rodata/.data/.text,
    // mapped by Setup at 0x82000000) to a raw file, then fast-exit without
    // launching the guest. Lets static tables compiled into the binary (e.g. the
    // create-player equipment picker's fixed stick-ID list) be located offline by
    // scanning the dump, instead of grepping the LZX-compressed default.xex (which
    // finds nothing). Same fast-exit discipline as NHL_DUMP_OVERALL_WEIGHTS below.
    if (const char* di = std::getenv("NHL_DUMP_IMAGE"); di && *di) {
      auto* gs = static_cast<rex::graphics::GraphicsSystem*>(runtime()->graphics_system());
      if (gs && gs->memory()) {
        constexpr uint32_t kImageBase = 0x82000000u;
        constexpr uint32_t kImageSize = 0x1EA0000u;
        const uint8_t* img =
            gs->memory()->TranslateVirtual<const uint8_t*>(kImageBase);
        const std::string out =
            (rex::filesystem::GetExecutableFolder() / "guest_image_dump.bin").string();
        if (std::FILE* f = std::fopen(out.c_str(), "wb")) {
          std::fwrite(img, 1, kImageSize, f);
          std::fclose(f);
          std::fprintf(stderr, "[img-dump] wrote %u bytes @ %08X -> %s\n",
                       kImageSize, kImageBase, out.c_str());
        } else {
          std::fprintf(stderr, "[img-dump] failed to open %s\n", out.c_str());
        }
      } else {
        std::fprintf(stderr, "[img-dump] no graphics/memory system available\n");
      }
      rex::ShutdownLogging();
      ::TerminateProcess(::GetCurrentProcess(), 0u);
    }

    if (const char* dump = std::getenv("NHL_DUMP_OVERALL_WEIGHTS"); dump && *dump) {
      auto* gs = static_cast<rex::graphics::GraphicsSystem*>(runtime()->graphics_system());
      if (gs && gs->memory()) {
        constexpr uint32_t kImageBase = 0x82000000u;
        constexpr uint32_t kImageSize = 0x1EA0000u;
        const uint8_t* img =
            gs->memory()->TranslateVirtual<const uint8_t*>(kImageBase);
        const std::string out =
            (rex::filesystem::GetExecutableFolder() / "overall_weights_dump.txt")
                .string();
        nhllegacy::DumpOverallWeights(img, kImageBase, kImageSize, out.c_str());
      } else {
        std::fprintf(stderr, "[ovr-dump] no graphics/memory system available\n");
      }
      rex::ShutdownLogging();
      ::TerminateProcess(::GetCurrentProcess(), 0u);
    }

    // NHL_DUMP_TUNABLES: enumerate the engine tweak-registration pool(s) from
    // the mapped image (tunable_registry_dump.h) and fast-exit. Produces the
    // full gXxx tunable catalog — physics / skating / collision / animation /
    // AI / fighting / goalie / rules — by category + name, with any inline
    // defaults. Writes tunable_registry.txt + tunable_registry.json next to the
    // exe. This is the static name catalog; live values come from the RUNTIME
    // variant below (defaults are sparse in the pool, resolved at registration).
    if (const char* dump = std::getenv("NHL_DUMP_TUNABLES"); dump && *dump) {
      auto* gs = static_cast<rex::graphics::GraphicsSystem*>(runtime()->graphics_system());
      if (gs && gs->memory()) {
        constexpr uint32_t kImageBase = 0x82000000u;
        constexpr uint32_t kImageSize = 0x1EA0000u;
        const uint8_t* img =
            gs->memory()->TranslateVirtual<const uint8_t*>(kImageBase);
        const auto folder = rex::filesystem::GetExecutableFolder();
        const std::string txt = (folder / "tunable_registry.txt").string();
        const std::string json = (folder / "tunable_registry.json").string();
        nhllegacy::DumpTunableRegistry(img, kImageBase, kImageSize, txt.c_str(),
                                       json.c_str());
      } else {
        std::fprintf(stderr, "[tunables] no graphics/memory system available\n");
      }
      rex::ShutdownLogging();
      ::TerminateProcess(::GetCurrentProcess(), 0u);
    }

    // NHL_DUMP_TUNABLES_RUNTIME: let the guest boot so its tweak registration
    // runs, then scan committed guest memory for the now-materialised
    // name->value records and record each tunable's live value. Writes
    // tunable_values_runtime.txt + .json. NHL_DUMP_DELAY_MS overrides the wait.
    if (const char* rt = std::getenv("NHL_DUMP_TUNABLES_RUNTIME"); rt && *rt) {
      auto* gs = static_cast<rex::graphics::GraphicsSystem*>(runtime()->graphics_system());
      const uint8_t* vbase =
          (gs && gs->memory()) ? gs->memory()->TranslateVirtual<const uint8_t*>(0u)
                               : nullptr;
      unsigned delay_ms = 12000;
      if (const char* d = std::getenv("NHL_DUMP_DELAY_MS"); d && *d) {
        delay_ms = static_cast<unsigned>(strtoul(d, nullptr, 0));
      }
      const auto folder = rex::filesystem::GetExecutableFolder();
      const std::string txt = (folder / "tunable_values_runtime.txt").string();
      const std::string json = (folder / "tunable_values_runtime.json").string();
      const std::string catalog = (folder / "tunables_catalog.json").string();
      if (vbase) {
        std::thread([vbase, txt, json, catalog, delay_ms]() {
          std::fprintf(stderr, "[tunables-rt] waiting %u ms for tweak registration...\n",
                       delay_ms);
          ::Sleep(delay_ms);
          nhllegacy::DumpTunableValuesRuntime(vbase, txt.c_str(), json.c_str(),
                                              catalog.c_str());
          rex::ShutdownLogging();
          ::TerminateProcess(::GetCurrentProcess(), 0u);
        }).detach();
      } else {
        std::fprintf(stderr, "[tunables-rt] no memory base; cannot scan\n");
      }
      rex::ReXApp::LaunchModule();
      return;
    }

    const char* xtr = std::getenv("NHL_REPLAY_XTR");
    if (!xtr || !*xtr) {
      rex::ReXApp::LaunchModule();
      return;
    }
    const std::string xtr_path = xtr;
    // NHL_REPLAY_BENCH=<iterations>: deterministic CPU benchmark of the SDK command
    // processor (PM4 decode + state translation + submission) — re-replays the
    // frame N times and logs warm min/median/mean ms. Used to A/B an optimized SDK
    // rebuild (replay bypasses the guest recomp, so it isolates the SDK layer).
    int bench_iters = 0;
    if (const char* b = std::getenv("NHL_REPLAY_BENCH"); b && *b) {
      bench_iters = int(std::strtol(b, nullptr, 10));
    }
    // Defer to the UI thread (presenter fully live), then replay on a background
    // thread (it blocks awaiting the GPU worker), keeping the UI message loop
    // pumping meanwhile.
    app_context().CallInUIThreadDeferred([this, xtr_path, bench_iters]() {
      replay_thread_ = std::thread([this, xtr_path, bench_iters]() {
        const bool ok = bench_iters > 0 ? BenchmarkReplayMode(xtr_path, bench_iters)
                                        : ReplayAndCapture(xtr_path);
        // Replay mode never launched the guest module, so the normal
        // app/kernel/GPU teardown path — which assumes a running guest lifecycle
        // — double-frees and corrupts the heap on exit (0xC0000374 in ntdll,
        // after the artifact is already written). The PNG is on disk; flush the
        // log and terminate the process directly, bypassing the broken teardown.
        // Exit code reflects capture success so automation can detect a failure.
        // (Normal game runs are unaffected: this branch is only taken under
        // NHL_REPLAY_XTR.)
        rex::ShutdownLogging();
        ::TerminateProcess(::GetCurrentProcess(), ok ? 0u : 1u);
      });
    });
  }

  void OnShutdown() override {
#ifdef NHL_PGO_INSTRUMENT
    // Safety net: OnShutdown runs at the START of OnDestroy, before the teardown
    // that hangs — so flush the PGO profile here too (covers an X-close exit).
    __llvm_profile_write_file();
#endif
#ifdef NHL_HAVE_VULKAN_BACKEND
    // ReXApp::OnDestroy() calls OnShutdown() BEFORE it resets the ImGui drawer,
    // so destroy our dialog here while the drawer is still alive (the dialog dtor
    // calls drawer->RemoveDialog). Resetting it after teardown would dangle.
    enh_overlay_.reset();
    chat_overlay_.reset();
    rating_card_.reset();
    scorer_banner_.reset();
    lobby_pictures_.reset();
#endif
    // Only reached on the normal (non-replay) path; replay mode fast-exits above.
    if (replay_thread_.joinable()) {
      replay_thread_.join();
    }
  }

  // The SDK flushes the log file after every info line: ~20 us on whichever thread
  // logs, the sim and GPU threads included. Flush on warnings and once a second
  // instead; a crash flushes it once the crash report is written (shared/diagnostics/crash_report.cpp).
  void OnPostInitLogging() override {
    spdlog::apply_all([](const std::shared_ptr<spdlog::logger>& logger) {
      logger->flush_on(spdlog::level::warn);
    });
    spdlog::flush_every(std::chrono::seconds(1));
  }

  // Other available hooks:
  // void OnLoadXexImage(std::string& xex_image) override {}
  // void OnCreateDialogs(ui::ImGuiDrawer* drawer) override {}

 private:
  // 1080p render (1.5x): the saved choice (nhl_settings.h render_1080p), or
  // NHL_VK_SS=1.5 for test rigs; any other NHL_VK_SS value turns it off.
  static bool Render1080pRequested() {
    if (const char* ss = std::getenv("NHL_VK_SS"); ss && *ss) {
      return std::string(ss) == "1.5";
    }
    return nhl::LoadRender1080p(false);
  }

  // Deterministic CPU benchmark of the SDK command processor (NHL_REPLAY_BENCH).
  // Replays the frame `iters` times and logs warm min/median/mean ms.
  bool BenchmarkReplayMode(const std::string& xtr_path, int iters) {
    auto* gs = static_cast<rex::graphics::GraphicsSystem*>(runtime()->graphics_system());
    if (!gs) {
      REXLOG_ERROR("[nhl-bench] no graphics system");
      return false;
    }
    const nhl::replay::ReplayStats stats =
        nhl::replay::BenchmarkReplay(*gs, xtr_path, iters);
    if (!stats.ok) {
      REXLOG_ERROR("[nhl-bench] failed: {}", stats.error);
    }
    return stats.ok;
  }

  // Returns true only if the replay produced and wrote the PNG, so the caller can
  // surface a nonzero exit code on failure (CI/automation otherwise sees success).
  bool ReplayAndCapture(const std::string& xtr_path) {
    auto* gs = static_cast<rex::graphics::GraphicsSystem*>(runtime()->graphics_system());
    if (!gs) {
      REXLOG_ERROR("[nhl-replay] no graphics system");
      return false;
    }
    const nhl::replay::ReplayStats stats = nhl::replay::ReplayTrace(*gs, xtr_path);
    REXLOG_INFO(
        "[nhl-replay] {}: {} draw packets, {} leaf packets, {} resolves, {} frames "
        "(skipped {} wait_reg_mem, {} empty)",
        xtr_path, stats.draw_packets, stats.primary_packets, stats.memory_ranges, stats.frames,
        stats.skipped_wait_reg_mem, stats.skipped_empty_leaves);

    auto* presenter = gs->presenter();
    if (!presenter) {
      REXLOG_ERROR("[nhl-replay] no presenter to capture from");
      return false;
    }
    rex::ui::RawImage img;
    if (!presenter->CaptureGuestOutput(img) || img.width == 0 || img.height == 0) {
      REXLOG_ERROR("[nhl-replay] CaptureGuestOutput failed/empty ({}x{})", img.width, img.height);
      return false;
    }
    // RawImage is R8G8B8X8 with a row stride; repack tight RGBA (opaque).
    std::vector<uint8_t> rgba(static_cast<size_t>(img.width) * img.height * 4);
    for (uint32_t y = 0; y < img.height; ++y) {
      for (uint32_t x = 0; x < img.width; ++x) {
        const uint8_t* s = img.data.data() + static_cast<size_t>(y) * img.stride + x * 4;
        uint8_t* d = rgba.data() + (static_cast<size_t>(y) * img.width + x) * 4;
        d[0] = s[0];
        d[1] = s[1];
        d[2] = s[2];
        d[3] = 255;
      }
    }
    const std::string out =
        (rex::filesystem::GetExecutableFolder() / "replay_frame.png").string();
    if (nhl::replay::WritePng(out, img.width, img.height, rgba.data())) {
      REXLOG_INFO("[nhl-replay] wrote {} ({}x{})", out, img.width, img.height);
      return true;
    }
    REXLOG_ERROR("[nhl-replay] failed to write {}", out);
    return false;
  }

  std::thread replay_thread_;
#ifdef NHL_HAVE_VULKAN_BACKEND
  // Live engine-tunable store backing the overlay's "Engine Tunables" section.
  // Declared BEFORE the dialog so it is destroyed AFTER it (members destruct in
  // reverse declaration order) — the dialog holds a raw pointer into it.
  std::unique_ptr<nhllegacy::TunableRuntimeStore> tunable_store_;
  // In-game enhancements overlay (created in OnCreateDialogs under NHL_VK_BACKEND,
  // destroyed in OnShutdown before the SDK tears down the ImGui drawer).
  std::unique_ptr<nhl::ui::NhlEnhancementsDialog> enh_overlay_;
  // nhl::DisplayMode now (the overlay's Display combo, F11).
  std::atomic<int> display_mode_{0};

  // Fullscreen (not borderless) holds the display exclusively only while the game
  // is in front: on alt-tab the window minimizes and the presenter drops exclusive
  // mode, as a fullscreen game does; back in front it takes it again.
  void WatchExclusiveFullscreen() {
    std::thread([this] {
      bool was_front = false;
      for (;;) {
        ::Sleep(150);
        auto* w = window();
        HWND hwnd = w ? static_cast<HWND>(w->GetNativeWindowHandle()) : nullptr;
        if (!hwnd) continue;
        const bool exclusive = display_mode_.load(std::memory_order_relaxed) == nhl::kExclusiveFullscreen;
        const bool front = ::GetForegroundWindow() == hwnd && !::IsIconic(hwnd);
        rex::ui::vulkan::SetFullscreenExclusive(exclusive && front);
        if (exclusive && was_front && !front && !::IsIconic(hwnd)) ::ShowWindowAsync(hwnd, SW_MINIMIZE);
        was_front = front;
      }
    }).detach();
  }
  std::unique_ptr<nhl::ui::NhlChatDialog> chat_overlay_;  // text chat box
  std::unique_ptr<nhl::ui::NhlRatingCard> rating_card_;   // post-game rating summary
  std::unique_ptr<nhl::ui::NhlScorerBanner> scorer_banner_;  // EASHL "scored by" banner
  std::unique_ptr<nhl::ui::NhlLobbyPictures> lobby_pictures_;  // pictures beside gamertags
#endif
};
