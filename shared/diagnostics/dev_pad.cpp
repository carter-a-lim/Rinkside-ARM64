// Scripted controller for unattended test runs: NHL_DEV_PAD=<command file>.
//
// A host thread polls the command file every 50 ms; whatever it holds is run in
// order and the file is taken away (renamed to <file>.taken, read, deleted), so
// a driver script can append commands while the game runs. Pad 0 then reads the scripted state alone: a controller or
// keyboard on the PC would reach every test copy at once, focused or not
// (NHL_DEV_PAD_REAL=1 merges the real controller back in; with NHL_INPUT_FOCUS=1
// only into the copy whose window is in front). One command per line:
//   A | B | X | Y | START | BACK | GUIDE | UP | DOWN | LEFT | RIGHT | LB | RB | LS | RS [ms]
//                       tap a button (held 120 ms by default)
//   LT | RT [ms]        pull a trigger fully
//   LT | RT on | off    pull it and keep it pulled, or let go (the menus' dropdown lists stay open only
//                       while theirs is held)
//   LX | LY | RX | RY <v> [ms]
//                       hold a stick axis at v (-32768..32767), 500 ms default
//   wait <ms>           do nothing for ms
//   tick <n> [button [ticks]]
//                       wait until the match's A tick n has started (NHL_DEV_BENCHSEED on);
//                       with a button, hold it from A tick n for ticks A ticks (default 4),
//                       timed by the sim rather than by this thread, so the game sees the
//                       press on the same game state in every run
//   shot <name>         write the game's presented image to <name>.png beside
//                       the command file
//   mark <text>         log "[dev-pad] mark <text>" (for timing a run)
//   say <text>          post a text-chat line as if typed (online/client/social/chat.h)
//   accept | decline    answer the waiting game invite (the overlay's buttons)
//   stick chase | off   in live play, play by itself as a clumsy player
//                       (shared/diagnostics/test_events.h)
//   real on | off       merge the real controller in from now on (or stop), as
//                       NHL_DEV_PAD_REAL=1 does from the start: a rig hands a person the
//                       copy in front (NHL_INPUT_FOCUS=1) for what a script cannot play,
//                       such as a shootout that would otherwise never end
// NHL_DEV_PAD2=<command file> is the same for pad 1 (a second controller on this PC; never merged
// with a real one).
// Unset = pass-through.

#include "shared/diagnostics/dev_pad.h"
#include "online/client/social/chat.h"
#include "shared/diagnostics/menu_probe.h"
#include "shared/diagnostics/test_events.h"
#include "online/client/network/online.h"
#include "online/client/diagnostics/probe.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <rex/graphics/graphics_system.h>
#include <rex/input/input_system.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/presenter.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "tools/replay/src/image_dump.h"

namespace nhl::dev_pad {
namespace {

constexpr uint32_t kXErrorSuccess = 0x0;

struct Scripted {
  std::atomic<uint16_t> buttons{0};
  std::atomic<uint8_t> lt{0}, rt{0};
  std::atomic<int16_t> lx{0}, ly{0}, rx{0}, ry{0};
  std::atomic<uint32_t> packet{0};
  // tick <n> <button>: held while the A tick count is in [tick_from, tick_to).
  std::atomic<uint16_t> tick_button{0};
  std::atomic<uint32_t> tick_from{0}, tick_to{0};
};
Scripted g_pads[2];
thread_local uint32_t t_user = 0;  // the pad this worker thread plays
// "real on|off": -1 = NHL_DEV_PAD_REAL decides, else 0 / 1.
std::atomic<int> g_real{-1};

const std::string& CommandFile(uint32_t user) {
  static const auto path = [](const char* name) {
    const char* v = std::getenv(name);
    return std::string(v ? v : "");
  };
  static const std::string paths[2] = {path("NHL_DEV_PAD"), path("NHL_DEV_PAD2")};
  return paths[user];
}

void Bump() { g_pads[t_user].packet.fetch_add(1, std::memory_order_relaxed); }

void Hold(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

void Shot(const std::string& name) {
  auto* gs = static_cast<rex::graphics::GraphicsSystem*>(
      REX_KERNEL_STATE()->emulator()->graphics_system());
  auto* presenter = gs ? gs->presenter() : nullptr;
  rex::ui::RawImage img;
  if (!presenter || !presenter->CaptureGuestOutput(img) || !img.width || !img.height) {
    REXLOG_WARN("[dev-pad] shot {}: no guest output", name);
    return;
  }
  std::vector<uint8_t> rgba(size_t(img.width) * img.height * 4);
  for (uint32_t y = 0; y < img.height; ++y) {
    for (uint32_t x = 0; x < img.width; ++x) {
      const uint8_t* src = img.data.data() + size_t(y) * img.stride + x * 4;
      uint8_t* dst = rgba.data() + (size_t(y) * img.width + x) * 4;
      dst[0] = src[0];
      dst[1] = src[1];
      dst[2] = src[2];
      dst[3] = 255;
    }
  }
  auto path = std::filesystem::path(CommandFile(t_user)).parent_path() / (name + ".png");
  nhl::replay::WritePng(path.string(), img.width, img.height, rgba.data());
  REXLOG_INFO("[dev-pad] shot {}", path.string());
}

uint16_t ButtonBit(const std::string& c) {
  using namespace rex::input;
  if (c == "A") return X_INPUT_GAMEPAD_A;
  if (c == "B") return X_INPUT_GAMEPAD_B;
  if (c == "X") return X_INPUT_GAMEPAD_X;
  if (c == "Y") return X_INPUT_GAMEPAD_Y;
  if (c == "START") return X_INPUT_GAMEPAD_START;
  if (c == "BACK") return X_INPUT_GAMEPAD_BACK;
  if (c == "GUIDE") return 0x0400;  // the Xbox button: opens the F1 menu
  if (c == "UP") return X_INPUT_GAMEPAD_DPAD_UP;
  if (c == "DOWN") return X_INPUT_GAMEPAD_DPAD_DOWN;
  if (c == "LEFT") return X_INPUT_GAMEPAD_DPAD_LEFT;
  if (c == "RIGHT") return X_INPUT_GAMEPAD_DPAD_RIGHT;
  if (c == "LB") return X_INPUT_GAMEPAD_LEFT_SHOULDER;
  if (c == "RB") return X_INPUT_GAMEPAD_RIGHT_SHOULDER;
  if (c == "LS") return X_INPUT_GAMEPAD_LEFT_THUMB;
  if (c == "RS") return X_INPUT_GAMEPAD_RIGHT_THUMB;
  return 0;
}

void Run(const std::string& line) {
  std::istringstream in(line);
  std::string cmd;
  if (!(in >> cmd)) return;
  if (cmd == "wait") {
    uint32_t ms = 0;
    in >> ms;
    Hold(ms);
  } else if (cmd == "tick") {
    uint32_t n = 0, len = 4;
    std::string button;
    in >> n >> button >> len;
    const uint16_t bit = ButtonBit(button);
    if (bit) {
      g_pads[t_user].tick_from = n;
      g_pads[t_user].tick_to = n + len;
      g_pads[t_user].tick_button = bit;
      n += len;
    }
    while (nhl::dev::BenchATicks() < n) Hold(1);
    if (bit) {
      g_pads[t_user].tick_button = 0;
      g_pads[t_user].packet.fetch_add(2, std::memory_order_relaxed);  // differs from both held and before
    }
  } else if (cmd == "shot") {
    std::string name;
    in >> name;
    Shot(name.empty() ? "shot" : name);
  } else if (cmd == "mark") {
    std::string rest;
    std::getline(in, rest);
    REXLOG_INFO("[dev-pad] mark{}", rest);
    nhl::menu_probe::Log("mark{}", rest);
  } else if (cmd == "say") {
    std::string rest;
    std::getline(in, rest);
    nhl::chat::Post(rest);
  } else if (cmd == "stick") {
    std::string mode;
    in >> mode;
    nhl::test_events::SetStick(mode);
    REXLOG_INFO("[dev-pad] stick {}", mode);
  } else if (cmd == "real") {
    std::string state;
    in >> state;
    g_real = state == "off" ? 0 : 1;
    REXLOG_INFO("[dev-pad] real controller {}", g_real.load() ? "on" : "off");
  } else if (cmd == "format") {
    int skaters = 0;
    in >> skaters;
    REXLOG_INFO("[dev-pad] format {} queued={}", skaters, nhl::online::RequestFormat(skaters));
  } else if (cmd == "accept" || cmd == "decline") {
    REXLOG_INFO("[dev-pad] {} the game invite", cmd);
    nhl::online::AnswerInvite(cmd == "accept");
  } else if (cmd == "LT" || cmd == "RT") {
    std::string arg;
    in >> arg;
    auto& t = cmd == "LT" ? g_pads[t_user].lt : g_pads[t_user].rt;
    if (arg == "on" || arg == "off") {
      t = arg == "on" ? 255 : 0;
      Bump();
      return;
    }
    const uint32_t ms = arg.empty() ? 120 : uint32_t(std::strtoul(arg.c_str(), nullptr, 10));
    t = 255;
    Bump();
    Hold(ms);
    t = 0;
    Bump();
  } else if (cmd == "LX" || cmd == "LY" || cmd == "RX" || cmd == "RY") {
    int v = 0;
    uint32_t ms = 500;
    in >> v >> ms;
    auto& a = cmd == "LX" ? g_pads[t_user].lx : cmd == "LY" ? g_pads[t_user].ly : cmd == "RX" ? g_pads[t_user].rx : g_pads[t_user].ry;
    a = int16_t(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
    Bump();
    Hold(ms);
    a = 0;
    Bump();
  } else if (uint16_t bit = ButtonBit(cmd)) {
    std::string arg;
    in >> arg;
    if (arg == "on" || arg == "off") {  // held across the next lines (a menu's dropdown)
      if (arg == "on") g_pads[t_user].buttons |= bit;
      else g_pads[t_user].buttons &= uint16_t(~bit);
      Bump();
      return;
    }
    const uint32_t ms = arg.empty() ? 120 : uint32_t(std::strtoul(arg.c_str(), nullptr, 10));
    nhl::probe::OnPress(bit);
    nhl::menu_probe::Log("press {:04x}", bit);
    g_pads[t_user].buttons |= bit;
    Bump();
    Hold(ms);
    nhl::menu_probe::Log("release {:04x}", bit);
    g_pads[t_user].buttons &= uint16_t(~bit);
    Bump();
  } else {
    REXLOG_WARN("[dev-pad] unknown command: {}", line);
  }
}

void Worker(uint32_t user) {
  t_user = user;
  const std::string path = CommandFile(user);
  const std::string taken = path + ".taken";
  REXLOG_INFO("[dev-pad] reading commands from {}", path);
  for (;;) {
    // Take the file away by renaming it, so a driver's append lands in a fresh
    // file rather than between a read and a truncate. A leftover .taken (its
    // writer still had it open) is finished first.
    if (GetFileAttributesA(taken.c_str()) != INVALID_FILE_ATTRIBUTES ||
        MoveFileExA(path.c_str(), taken.c_str(), 0)) {
      // No sharing: fails while a writer still holds the old file, so a line
      // is never read half written. Deleted on close.
      HANDLE h = CreateFileA(taken.c_str(), GENERIC_READ | DELETE, 0, nullptr, OPEN_EXISTING,
                             FILE_FLAG_DELETE_ON_CLOSE, nullptr);
      if (h != INVALID_HANDLE_VALUE) {
        std::string text;
        char buf[4096];
        DWORD got = 0;
        while (ReadFile(h, buf, sizeof(buf), &got, nullptr) && got) text.append(buf, got);
        CloseHandle(h);
        std::istringstream in(text);
        for (std::string l; std::getline(in, l);) {
          if (!l.empty() && l.back() == '\r') l.pop_back();
          if (!l.empty()) Run(l);
        }
      }
    }
    Hold(50);
  }
}

bool Enabled(uint32_t user) {
  static const auto start = [](uint32_t u) {
    if (CommandFile(u).empty()) return false;
    std::thread(Worker, u).detach();
    return true;
  };
  static const bool on[2] = {start(0), start(1)};
  return user < 2 && on[user];
}

}  // namespace

bool Connected(uint32_t user_index) { return user_index == 1 && Enabled(1); }

bool GetState(uint32_t user_index, rex::input::X_INPUT_STATE* out, uint32_t* result) {
  if (!Enabled(user_index)) return false;
  const Scripted& pad = g_pads[user_index];
  auto* is = static_cast<rex::input::InputSystem*>(
      REX_KERNEL_STATE()->emulator()->input_system());
  static const bool merge_real = [] {
    const char* v = std::getenv("NHL_DEV_PAD_REAL");
    return v && *v && *v != '0';
  }();
  // With two test copies (NHL_INPUT_FOCUS=1) the real controller reaches only the
  // copy in front, as without the dev pad (shared/input/input_block.cpp).
  static const bool needs_focus = [] {
    const char* v = std::getenv("NHL_INPUT_FOCUS");
    return v && *v == '1';
  }();
  bool focused = true;
#ifdef _WIN32
  if (needs_focus) {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    focused = pid == GetCurrentProcessId();
  }
#endif
  rex::input::X_INPUT_STATE real{};
  const int real_override = g_real.load(std::memory_order_relaxed);
  const bool merge = real_override < 0 ? merge_real : real_override != 0;
  if (user_index != 0 || !merge || !focused || is->GetState(0, &real) != kXErrorSuccess)
    std::memset(&real, 0, sizeof(real));
  std::memset(out, 0, sizeof(*out));
  uint16_t tick_button = pad.tick_button.load();
  if (tick_button) {
    const uint32_t t = nhl::dev::BenchATicks();
    if (t < pad.tick_from.load() || t >= pad.tick_to.load()) tick_button = 0;
  }
  out->packet_number = real.packet_number + pad.packet.load(std::memory_order_relaxed) + (tick_button ? 1 : 0);
  out->gamepad.buttons = uint16_t(real.gamepad.buttons | pad.buttons.load() | tick_button);
  if (user_index == 0) {
    nhl::probe::OnPadSampled(out->gamepad.buttons);
    nhl::menu_probe::PadSampled(out->gamepad.buttons);
  }
  out->gamepad.left_trigger = std::max(real.gamepad.left_trigger, pad.lt.load());
  out->gamepad.right_trigger = std::max(real.gamepad.right_trigger, pad.rt.load());
  auto axis = [](int16_t r, int16_t s) { return s ? s : r; };
  out->gamepad.thumb_lx = axis(real.gamepad.thumb_lx, pad.lx.load());
  out->gamepad.thumb_ly = axis(real.gamepad.thumb_ly, pad.ly.load());
  int16_t sx, sy;
  bool pass = false;
  if (user_index == 0 && nhl::test_events::Stick(&sx, &sy, &pass)) {  // "stick"
    out->gamepad.thumb_lx = sx;
    out->gamepad.thumb_ly = sy;
    if (pass) out->gamepad.right_trigger = 255;
    static std::atomic<uint32_t> packet{0};
    out->packet_number += ++packet;
  }
  out->gamepad.thumb_rx = axis(real.gamepad.thumb_rx, pad.rx.load());
  out->gamepad.thumb_ry = axis(real.gamepad.thumb_ry, pad.ry.load());
  *result = kXErrorSuccess;
  return true;
}

}  // namespace nhl::dev_pad
