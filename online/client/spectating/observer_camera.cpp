// Observer spectator camera (spec 9 S3; a8 findings 11, 13 and 22). Four presets, cycled
// through the C9 API (the front end), or with the fallbacks: LB/RB or Q/E on the keyboard,
// and Y or Tab for the next player in "follow a player".
//   broadcast      requested id 2 with the TV override: the factory builds
//                  Camera_GameplayBroadcastTV, the class of TrueBroadcast (0xB)
//   follow puck    requested id 1 (Action)
//   follow player  requested id 6 (Be A Pro) aimed at camera state +0x490, a player on the ice
//   classic        requested id 3, the game's own Classic
// In Team Play and Be A Pro modes the game builds its Be A Pro camera, on this copy's own player, for ids
// 2, 3, 4 and 8 (sub_834672F8 asks the director's vfn 0x19C). A spectator has no player: classic was a
// black picture (a player's report, 2026-12-24, a 3 on 3). A spectator's answer is no.
// The requested id (NHLCameras +0x1BC) is the one camera input the sim reads, only to test
// it against 5 and 0xB (sub_834C6C90). Every preset keeps it out of {5, 0xB}, so the
// observer's sim makes the cut-ins a non-broadcast player's does. A change is applied the way
// practice code does (vfn 0x68): +0x1BC, then +0x1FD, which makes the render thread's camera
// update (vfn 0x28) call the set-main-camera function sub_834674D8 with it.
//
// sub_834665C0 (r3 = camera state *0x83C9152C) refreshes the state from the game every frame,
// including the TV override +0x430 (from cam+0x29) and the target +0x490, so both are forced
// after it returns (a8 finding 22: writing them from outside does not hold).
//
// HYPOTHESIS: id 1 frames the play around the puck; id 6 follows the player index in
// +0x490 (0-39, home 0-19), as it follows the local player on a Be A Pro copy (digest-1b C17).

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <iterator>
#include <thread>
#include <utility>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef __APPLE__
#include "shared/app/macos/netplay.h"
#include <SDL3/SDL.h>
#else
#include <windows.h>
#endif

#include <rex/hook.h>
#include <rex/input/input.h>
#ifndef __APPLE__
#include <rex/input/input_system.h>
#endif
#include <rex/logging.h>
#include <rex/system/kernel_state.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#ifndef __APPLE__
#include "online/client/ui/nhl_spectator_menu.h"
#include "shared/diagnostics/dev_pad.h"
#endif
#include "online/client/netplay/sim_pass.h"
#include "online/client/profile/level_card.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/observer.h"
#include "shared/renderer/core/nhl_input_gate.h"

void CameraRefreshBody(PPCContext& ctx, uint8_t* base);  // shared/runtime/guard_patches.cpp

namespace {

constexpr uint32_t kCameras = 0x83B6DD00;  // u32: NHLCameras
constexpr uint32_t kRequested = 0x1BC;     // NHLCameras: requested main camera id
constexpr uint32_t kCurrent = 0x1C0;       // NHLCameras: current main camera id
constexpr uint32_t kLastGameplay = 0x17;   // ids 1-0x17 are gameplay cameras (0x8222ED68)
constexpr uint32_t kTeamCameras = 1 << 1 | 1 << 2 | 1 << 3 | 1 << 4 | 1 << 6 | 1 << 8 | 1 << 9 | 1 << 18;  // by id
constexpr uint32_t kSetMain = 0x1FD;       // NHLCameras byte: vfn 0x28 sets the main camera
constexpr uint32_t kEnd = 458;             // NHLCameras byte: which end the main camera is made for
constexpr uint32_t kTvOverride = 0x430;    // camera state byte
constexpr uint32_t kStateEnd = 833;        // camera state byte: 1 mirrors what a follow camera looks at
constexpr uint32_t kTarget = 0x490;        // camera state: the followed player
constexpr uint32_t kFocus = 0x314;         // camera state: the player the play is at (-1, 40: none)
constexpr int kPlayers = 40;

enum Preset { kBroadcast, kPuck, kPlayer, kClassic, kPresets };
static_assert(kPresets == nhl::observer::kCameraPresets);
constexpr uint32_t kId[kPresets] = {2, 1, 6, 3};
constexpr const char* kName[kPresets] = {"broadcast", "follow puck", "follow player", "classic"};

std::atomic<int> g_preset{kBroadcast};
std::atomic<int> g_target{-1};  // -1: take the game's own target when "follow player" starts
// The requested id the game had before the first override (-1: none), put back when the role
// stops so the next match as a player keeps the profile camera.
std::atomic<int64_t> g_saved{-1};
std::atomic<bool> g_no_skater_yet{false};  // a joiner's own camera was made before he had a skater

#ifdef __APPLE__
bool Focused() { return SDL_GetKeyboardFocus() != nullptr; }
constexpr auto VK_TAB = SDL_SCANCODE_TAB, VK_LEFT = SDL_SCANCODE_LEFT, VK_RIGHT = SDL_SCANCODE_RIGHT,
               VK_UP = SDL_SCANCODE_UP, VK_DOWN = SDL_SCANCODE_DOWN, VK_RETURN = SDL_SCANCODE_RETURN,
               VK_BACK = SDL_SCANCODE_BACKSPACE;
bool Key(SDL_Scancode code) { return SDL_GetKeyboardState(nullptr)[code]; }
bool Key(char key) { return Key(SDL_Scancode(SDL_SCANCODE_A + (key - 'A'))); }
#else
bool Focused() {
  DWORD pid = 0;
  GetWindowThreadProcessId(GetForegroundWindow(), &pid);
  return pid == GetCurrentProcessId();
}

bool Key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
#endif

// The spectator's menu is one of the Windows overlays, which the Mac app does not have.
#ifdef __APPLE__
void ToggleMenu() {}
bool MenuTakes(nhl::midjoin::PickInput) { return false; }
#else
void ToggleMenu() { nhl::spectator_menu::Toggle(); }
bool MenuTakes(nhl::midjoin::PickInput input) { return nhl::spectator_menu::Press(input); }
#endif

// The players on the ice, one bit each (team * 20 + roster index): the team objects' on-ice slots (+424).
uint64_t PlayersOn(uint8_t* base) {
  uint64_t on = 0;
  for (uint32_t team = 0; team < 2; ++team)
    if (const uint32_t t = REX_LOAD_U32(0x83C1D26C + 4 * team))
      for (uint32_t k = 0; k < 7; ++k)
        if (const uint32_t p = REX_LOAD_U32(t + 424 + 4 * k)) on |= 1ull << (team * 20 + REX_LOAD_U8(p + 57) % 20);
  return on;
}

std::atomic<uint64_t> g_players_on{0};  // PlayersOn at the last refresh, for the input thread

// Polls the real pad 0 and the keyboard (this window in front) and acts on presses.
void InputThread() {
#ifdef __APPLE__
  auto* is = nhl::netplay::input;
#else
  auto* is = static_cast<rex::input::InputSystem*>(REX_KERNEL_STATE()->emulator()->input_system());
#endif
  bool was_prev = true, was_next = true, was_player = true, was_menu = true;  // what is held at the start is no press
  bool was_pick[7] = {true, true, true, true, true, true, true};
  for (;;) {
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
#ifdef __APPLE__
    const auto reading = is ? is->GetState(0) : decltype(is->GetState(0)){};
    const uint16_t b = reading ? reading->state.buttons : 0;
#else
    rex::input::X_INPUT_STATE s{};
    // A scripted pad (rigs: NHL_DEV_PAD) stands in for pad 0 here too, as in the game's own read.
    uint32_t scripted = 0;
    const bool pad = nhl::dev_pad::GetState(0, &s, &scripted) || (is && is->GetState(0, &s) == 0);
    const uint16_t b = pad ? static_cast<uint16_t>(s.gamepad.buttons) : uint16_t(0);
#endif
    const bool focused = Focused();
    const bool prev = (b & rex::input::X_INPUT_GAMEPAD_LEFT_SHOULDER) || (focused && Key('Q'));
    const bool next = (b & rex::input::X_INPUT_GAMEPAD_RIGHT_SHOULDER) || (focused && Key('E'));
    const bool player = (b & rex::input::X_INPUT_GAMEPAD_Y) || (focused && Key(VK_TAB));
    // A joiner's buttons are play, and the chat box, the F1 menu and the level card have theirs.
    const bool on = nhl::observer::On() && !nhl::midjoin::Playing() && !nhl::g_chat_typing.load(std::memory_order_relaxed) &&
                    !nhl::g_block_guest_input.load(std::memory_order_relaxed) && !nhl::level_card::HoldsInput();
    // START (or M): the spectator's menu, which takes the D-pad, A and B while it is open.
    const bool menu = (b & rex::input::X_INPUT_GAMEPAD_START) || (focused && Key('M'));
    if (on && menu && !was_menu) ToggleMenu();
    was_menu = menu;
    if (on && ((prev && !was_prev) || (next && !was_next)))
      nhl::observer::SetCameraPreset((g_preset.load() + (next && !was_next ? 1 : kPresets - 1)) % kPresets);
    if (on && player && !was_player) nhl::observer::NextFollowPlayer(1);
    was_prev = prev;
    was_next = next;
    was_player = player;
    // Joining the match (online/client/spectating/seat_request.cpp): BACK (or J) chooses a position or withdraws
    // the request, LEFT/RIGHT pick the away / home team and UP/DOWN the position (D-pad or arrow keys),
    // A (Enter) asks, B (Backspace) stops.
    using nhl::midjoin::PickInput;
    const std::pair<bool, PickInput> keys[] = {
        {(b & rex::input::X_INPUT_GAMEPAD_BACK) || (focused && Key('J')), PickInput::kBack},
        {(b & rex::input::X_INPUT_GAMEPAD_DPAD_LEFT) || (focused && Key(VK_LEFT)), PickInput::kLeft},
        {(b & rex::input::X_INPUT_GAMEPAD_DPAD_RIGHT) || (focused && Key(VK_RIGHT)), PickInput::kRight},
        {(b & rex::input::X_INPUT_GAMEPAD_A) || (focused && Key(VK_RETURN)), PickInput::kConfirm},
        {(b & rex::input::X_INPUT_GAMEPAD_B) || (focused && Key(VK_BACK)), PickInput::kCancel},
        {(b & rex::input::X_INPUT_GAMEPAD_DPAD_UP) || (focused && Key(VK_UP)), PickInput::kUp},
        {(b & rex::input::X_INPUT_GAMEPAD_DPAD_DOWN) || (focused && Key(VK_DOWN)), PickInput::kDown}};
    for (size_t i = 0; i < std::size(keys); ++i) {
      if (on && keys[i].first && !was_pick[i] && !MenuTakes(keys[i].second)) nhl::midjoin::PickButton(keys[i].second);
      was_pick[i] = keys[i].first;
    }
  }
}

// Which end a mid-match joiner's camera looks at. The director (NHLCameras) works its end byte +458 out
// at a few events (sub_83434428) from this copy's player (+8), or without one from its side (+440: 3
// home, 4 away): home looks from the 0 end when the teams have swapped ends, away the other way round.
// A spectator's side is 4 and stayed 4 for a home joiner. His player number hid that, but the refresh
// there takes one only above 0 and the home LW is player 0: his camera stood behind the other team
// (run w1, seen by a player: he attacked down the screen). In the box nobody has a number either.
void OwnEnd(PPCContext& ctx, uint8_t* base) {
  static int wrong = 0;  // rigs: refreshes in play with the end wrong
  const int team = nhl::midjoin::OwnTeam();
  const uint32_t cams = REX_LOAD_U32(kCameras);
  if (team < 0 || !cams) return;
  const uint8_t swapped = REX_LOAD_U8(0x83C87508 + 424) != 0;
  const uint8_t end = team == 0 ? !swapped : swapped;
  if (const uint32_t side = team == 0 ? 3 : 4; REX_LOAD_U32(cams + 440) != side) {
    REXLOG_INFO("[observer] camera: side {} -> {}, end {} -> {}", REX_LOAD_U32(cams + 440), side,
                REX_LOAD_U8(cams + 458), end);
    REX_STORE_U32(cams + 440, side);
    REX_STORE_U8(cams + 458, end);
  }
  // The cameras whose end follows the team (the table at 0x8222ED08), in play: the others face an end of their own,
  // as does a cut-in (+461).
  const uint32_t id = REX_LOAD_U32(cams + kCurrent);
  const bool play = ReadPlayState(base).live() && !REX_LOAD_U8(cams + 461) && id < 32 && (kTeamCameras >> id & 1);
  const uint8_t had = REX_LOAD_U8(cams + 458);
  static bool was_play = false;
  if (play && !was_play) {
    const uint32_t camera = REX_LOAD_U32(cams + 584);
    const uint32_t yaw = camera ? REX_LOAD_U32(camera + 36) : 0;
    PPCContext c = ctx;
    c.r1.u64 = (ctx.r1.u32 - 0x100) & ~0xFu;
    REX_STORE_U32(c.r1.u32, ctx.r1.u32);
    c.r3.u64 = cams;
    c.r4.u64 = 0;
    sub_83434920(c, base);  // vfn 0xF4: the angle sent with his stick, which the sim steers by
    REXLOG_INFO("[observer] camera: play: id {}, team {}, ends swapped {}, end {} (his {}), yaw {:.2f}, sent {:.2f}, player {}", id, team,
                swapped, had, end, std::bit_cast<float>(yaw), c.f1.f64, int32_t(REX_LOAD_U32(cams + 8)));
  }
  was_play = play;
  wrong = play && had != end ? wrong + 1 : 0;
  // The game chooses the end only as it changes cameras, and the stick steers by the camera: a wrong one would last
  // until the next change. Never seen in a rig; a player reported steering backwards until a whistle (2026-12-24).
  if (wrong < 10) return;
  wrong = 0;
  REX_STORE_U8(cams + 458, end);
  REX_STORE_U8(cams + kSetMain, 1);
  REXLOG_WARN("[observer] camera: the wrong end in play (team {}, ends swapped {}, id {}): put right", team, swapped, id);
}

// A mid-match joiner's own skater. The director keeps it (+8), read when a main camera is made
// (sub_834672F8), and refreshes it later only when it is above 0 (sub_83434428). A joiner's controller can
// be bound a moment after his camera is made, which then has -1: every skater but the first is put right,
// skater 0 (a home wing) looked at the centre dot until he left the match (a player's report, 2026-12-23).
void OwnSkater(PPCContext& ctx, uint8_t* base) {
  const uint32_t cams = REX_LOAD_U32(kCameras), context = REX_LOAD_U32(0x83C927AC);
  if (!cams || !context) return;
  // Rigs: 1 makes the race happen once, 2 the same without the repair, 3 a goalie's camera is not asked for.
  static const int race = [] {
    const char* v = std::getenv("NHL_TEST_CAMERA_RACE");
    return v ? std::atoi(v) : 0;
  }();
  PPCContext c = ctx;
  c.r1.u64 = (ctx.r1.u32 - 0x100) & ~0xFu;
  REX_STORE_U32(c.r1.u32, ctx.r1.u32);
  c.r3.u64 = context;
  sub_83439180(c, base);  // the context's own vfn 8: the local controller's skater, -1 none
  const int32_t skater = c.r3.s32, had = int32_t(REX_LOAD_U32(cams + 8));
  // Goalies have camera settings of their own (ids 12 and 13). The game changes to them at a few events (sub_83454EE8,
  // director vf+0x40), for a copy whose player is a goalie by then. A joiner gets his goalie after his camera, and
  // after the event if he comes in during a faceoff: he played with his skater camera until the next one (a player's
  // report, 2026-12-26: id 8 for 27 s, then 13). So the same is done once he has his goalie.
  static int bound = 0;
  bound = g_no_skater_yet && skater >= 0 && skater < kPlayers && skater == had ? bound + 1 : 0;
  if (bound >= 10) {
    bound = 0;
    g_no_skater_yet = false;
    if (skater % 20 >= 18 && race != 3) {
      c.r3.u64 = cams;
      sub_83454EE8(c, base);
      REXLOG_INFO("[observer] camera: goalie {}: his goalie camera asked for (had camera {}, requested {})", skater,
                  REX_LOAD_U32(cams + kCurrent), REX_LOAD_U32(cams + kRequested));
    }
  }
  static int wrong = 0;
  static bool raced = false;
  if (race && race != 3 && !raced && skater == 0 && had == 0) {
    raced = true;
    REX_STORE_U32(cams + 8, 0xFFFFFFFF);
    REX_STORE_U8(cams + kSetMain, 1);  // made now, without him
    REXLOG_INFO("[observer] camera: test: the skater taken away");
    return;
  }
  wrong = skater >= 0 && skater < kPlayers && skater != had ? wrong + 1 : 0;
  if (wrong < 10 || race == 2) return;
  wrong = 0;
  REX_STORE_U32(cams + 8, uint32_t(skater));
  REX_STORE_U8(cams + kSetMain, 1);
  REXLOG_INFO("[observer] camera: own skater {} -> {} (camera {}), made again", had, skater, REX_LOAD_U32(cams + kCurrent));
}

}  // namespace

namespace nhl::observer {

void StartInput() {
  static std::once_flag once;
  std::call_once(once, [] { std::thread(InputThread).detach(); });
}

// The role stopped: the next role starts from broadcast; the hook puts the saved id back.
void ResetCamera() {
  g_preset.store(kBroadcast);
  g_target.store(-1);
}

int CameraPreset() { return g_preset.load(); }

void SetCameraPreset(int preset) {
  if (preset < 0 || preset >= kPresets || g_preset.exchange(preset) == preset) return;
  if (preset == kPlayer) g_target.store(-1);
  REXLOG_INFO("[observer] camera: {}", kName[preset]);
}

void NextFollowPlayer(int dir) {
  if (g_preset.load() != kPlayer) return;
  const uint64_t on = g_players_on.load();
  int t = std::max(g_target.load(), 0);
  for (int i = 0; i < kPlayers; ++i) {
    t = (t + (dir < 0 ? kPlayers - 1 : 1)) % kPlayers;
    if (on >> t & 1) break;
  }
  g_target.store(t);
  REXLOG_INFO("[observer] camera: following player {}", t);
}

}  // namespace nhl::observer

// The director's vfn 0x19C, asked as a camera is made and at every refresh: is this copy in a mode whose
// cameras follow its own player (Team Play, Be A Pro)?
REX_EXTERN(__imp__sub_83455770);
extern "C" REX_FUNC(sub_83455770) {
  const uint32_t lr = uint32_t(ctx.lr);
  __imp__sub_83455770(ctx, base);
  if ((lr == 0x834673C4 || lr == 0x83466CA0) && nhl::observer::On() && !nhl::midjoin::Playing()) ctx.r3.u64 = 0;
}

// Camera state refresh (render thread each frame, and the sim thread from vfn 0xC4/0x34).
// Hooked in shared/gameplay/camera_director_lock.cpp, which runs this inside its lock.
void ObserverCameraRefresh(PPCContext& ctx, uint8_t* base) {
  const uint32_t state = ctx.r3.u32;
  CameraRefreshBody(ctx, base);  // the game's, with the replay collection check (shared/runtime/guard_patches.cpp)
  // A spectator who took a position (midjoin) gets the profile's camera back, as a player has.
  if (!nhl::observer::On() || nhl::midjoin::Playing()) {
    if (nhl::midjoin::Playing()) {
      OwnEnd(ctx, base);
      OwnSkater(ctx, base);
    }
    if (const int64_t saved = g_saved.exchange(-1); saved >= 0)
      if (const uint32_t cams = REX_LOAD_U32(kCameras)) {
        REX_STORE_U32(cams + kRequested, uint32_t(saved));
        REX_STORE_U8(cams + kSetMain, 1);
        g_no_skater_yet = nhl::midjoin::Playing();
        REXLOG_INFO("[observer] camera: back to the profile's id {}", saved);
      }
    return;
  }
  nhl::observer::StartInput();

  const int p = g_preset.load(std::memory_order_relaxed);
  if (const uint32_t cams = REX_LOAD_U32(kCameras)) {
    // The FE's profile-camera apply (+0x1FF in vfn 0x28) sets the current id from the profile
    // option and puts +0x1BC back, so a new gameplay id there is answered too (once per change).
    static std::atomic<uint32_t> last_current{0};
    const uint32_t current = REX_LOAD_U32(cams + kCurrent);
    if (current != last_current.load()) REXLOG_INFO("[observer] camera: {} is id {}, asked {}", kName[p], current, kId[p]);
    const bool profile = current != last_current.exchange(current) && current >= 1 &&
                         current <= kLastGameplay && current != kId[p];
    if (REX_LOAD_U32(cams + kRequested) != kId[p] || profile) {
      int64_t none = -1;
      g_saved.compare_exchange_strong(none, int64_t(REX_LOAD_U32(cams + kRequested)));
      REX_STORE_U32(cams + kRequested, kId[p]);
      REX_STORE_U8(cams + kSetMain, 1);
    }
  }
  if (p == kBroadcast) {
    REX_STORE_U8(state + kTvOverride, 1);
    // The TV camera's own id (0xB) always has end 0; id 2's end turns as the teams swap ends (sub_83434428),
    // which had the TV camera follow the puck's mirror image all through the 2nd period (a player's report,
    // 2026-12-24). Not while another main camera is still up, whose end is its own.
    if (const uint32_t cams = REX_LOAD_U32(kCameras)) {
      const uint32_t current = REX_LOAD_U32(cams + kCurrent);
      if (current == kId[kBroadcast] || current > kLastGameplay) {
        REX_STORE_U8(cams + kEnd, 0);
        if (!REX_LOAD_U8(cams + 461)) REX_STORE_U8(state + kStateEnd, 0);  // a cut-in's is +459
      }
    }
  }
  if (p == kPlayer) {
    const uint64_t on = PlayersOn(base);
    g_players_on.store(on);
    int t = g_target.load(std::memory_order_relaxed);
    // Nobody yet, or he left the ice (a line change, a penalty): the one the play is at, else the first.
    if (on && (t < 0 || !(on >> t & 1))) {
      const uint32_t focus = REX_LOAD_U32(state + kFocus);
      t = focus < uint32_t(kPlayers) && (on >> focus & 1) ? int(focus) : std::countr_zero(on);
      if (g_target.exchange(t) != t) REXLOG_INFO("[observer] camera: following player {}, on the ice", t);
    }
    REX_STORE_U32(state + kTarget, uint32_t(t));
  }
}
