#include "shared/diagnostics/faceoff_diag.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <fmt/format.h>
#include <rex/graphics/graphics_system.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>
#include <rex/ui/presenter.h>
#include "tools/replay/src/image_dump.h"

namespace nhl::faceoff_diag {
namespace {

// Guest globals read by the officials renderer (shared/renderer/core/officials_vk.inl):
// the game state phase (3 = SITCOM FACEOFF), the puck object pointer and the native
// referee actor pointer.
constexpr uint32_t kPhaseAddress = 0x83C1D220;
constexpr uint32_t kPuckObjectAddress = 0x83C1D274;
constexpr uint32_t kRefereeObjectAddress = 0x83C1D3B8;
constexpr uint32_t kPuckMagic = 0x8229746Cu;
constexpr uint32_t kRefereeMagic = 0x822974A0u;

// A referee at the dot stands ~0.5-1.5 m from the puck; 3.25 m is well clear of that.
constexpr float kShortDistance = 3.25f;
// Sustained for at least this long (and at least kMinFrames presented frames) so the
// normal approach to the dot does not fire.
constexpr int kMinFrames = 15;
constexpr double kMinSeconds = 0.35;
constexpr uint32_t kMaxCaptures = 8;

struct Point {
  float x = 0, z = 0;
};

bool Enabled() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_FACEOFF_DIAG");
    return v && *v && std::strcmp(v, "0") != 0;
  }();
  return on;
}

bool ReadGuest(rex::memory::Memory* mem, uint32_t address, void* dst, size_t bytes) {
  if (!mem || address < 0x10000 || address >= 0xFFFF0000) return false;
  return ReadProcessMemory(GetCurrentProcess(), mem->TranslateVirtual(address), dst, bytes, nullptr);
}

uint32_t Word(rex::memory::Memory* mem, uint32_t address) {
  uint32_t value = 0;
  return ReadGuest(mem, address, &value, sizeof(value)) ? __builtin_bswap32(value) : 0;
}

float Number(uint32_t value) { return std::bit_cast<float>(__builtin_bswap32(value)); }

// Same object layout as Officials::position (officials_vk.inl): the object holds a
// pointer to its body at +32; the body starts with a class magic and carries the
// position at words 12 (x) and 14 (z), big-endian floats.
bool Position(rex::memory::Memory* mem, uint32_t object, bool puck, Point& p) {
  uint32_t body[23];
  if (!object || !ReadGuest(mem, Word(mem, object + 32), body, sizeof(body)) ||
      __builtin_bswap32(body[0]) != (puck ? kPuckMagic : kRefereeMagic))
    return false;
  p = {Number(body[12]), Number(body[14])};
  return std::abs(p.x) < 16.f && std::abs(p.z) < 34.f;
}

std::atomic<bool> capture{false};
std::atomic<uint32_t> serial{0};

void CaptureScreenshot() {
  auto* gs = static_cast<rex::graphics::GraphicsSystem*>(
      REX_KERNEL_STATE()->emulator()->graphics_system());
  auto* presenter = gs ? gs->presenter() : nullptr;
  rex::ui::RawImage img;
  if (!presenter || !presenter->CaptureGuestOutput(img) || !img.width || !img.height) {
    REXLOG_WARN("[faceoff-diag] screenshot capture failed");
    return;
  }
  std::vector<uint8_t> rgba(size_t(img.width) * img.height * 4);
  for (uint32_t y = 0; y < img.height; ++y)
    for (uint32_t x = 0; x < img.width; ++x) {
      const auto* src = img.data.data() + size_t(y) * img.stride + x * 4;
      auto* dst = rgba.data() + (size_t(y) * img.width + x) * 4;
      dst[0] = src[0];
      dst[1] = src[1];
      dst[2] = src[2];
      dst[3] = 255;
    }
  const auto n = serial.fetch_add(1) + 1;
  const auto name = fmt::format("faceoff_short_{:03}.png", n);
  REXLOG_INFO("[faceoff-diag] screenshot {}",
              nhl::replay::WritePng(name, img.width, img.height, rgba.data()) ? name : "failed");
}

}  // namespace

void OnFrame() {
  if (!Enabled()) return;
  static bool armed_logged = false;
  if (!armed_logged) {
    armed_logged = true;
    REXLOG_INFO(
        "[faceoff-diag] armed: phase=0x{:08X} puck=0x{:08X} ref=0x{:08X} dist>{:.2f} m for {} frames / {:.2f} s",
        kPhaseAddress, kPuckObjectAddress, kRefereeObjectAddress, kShortDistance, kMinFrames,
        kMinSeconds);
  }
  auto* mem = REX_KERNEL_STATE()->memory();
  if (!mem) return;
  static bool consts_logged = false;
  if (!consts_logged) {
    consts_logged = true;
    auto f32 = [&](uint32_t addr) { return std::bit_cast<float>(Word(mem, addr)); };
    REXLOG_INFO(
        "[faceoff-diag] script clock consts: f13={} f0max={} f0thr={} two={} avg1={} avg2={} c1={} c2={}",
        f32(0x82261A1C), f32(0x83ADA8EC), f32(0x83ADA8E8), f32(0x82264268), f32(0x82264BCC),
        f32(0x82261C74), f32(0x820C8AC4), f32(0x82264BC8));
  }
  const uint32_t phase = Word(mem, kPhaseAddress);
  Point puck{}, native{};
  const bool has_puck = Position(mem, Word(mem, kPuckObjectAddress), true, puck);
  const bool has_native = Position(mem, Word(mem, kRefereeObjectAddress), false, native);
  const bool draw = phase == 3;
  const bool centre = has_puck && std::abs(puck.z) < 3.f;
  const float dx = native.x - puck.x, dz = native.z - puck.z;
  const float distance = std::sqrt(dx * dx + dz * dz);

  static bool was_draw = false;
  static bool draw_centre = false;
  static int draw_frames = 0;
  static float draw_min = 1e9f, draw_max = 0.f;
  static int bad_frames = 0;
  static double bad_seconds = 0.0;
  static bool reported = false;
  static auto last_frame = std::chrono::steady_clock::now();
  const auto now = std::chrono::steady_clock::now();
  const double dt = std::chrono::duration<double>(now - last_frame).count();
  last_frame = now;

  if (draw && !was_draw) {
    draw_centre = centre;
    draw_frames = 0;
    draw_min = 1e9f;
    draw_max = 0.f;
    bad_frames = 0;
    bad_seconds = 0.0;
    reported = false;
    REXLOG_INFO(
        "[faceoff-diag] draw start phase={} centre={} puck={:.2f}/{:.2f} ref={:.2f}/{:.2f} dist={:.2f}",
        phase, centre, puck.x, puck.z, native.x, native.z, has_native ? distance : -1.f);
  }
  if (draw) {
    ++draw_frames;
    if (has_native) {
      draw_min = std::min(draw_min, distance);
      draw_max = std::max(draw_max, distance);
    }
    if (centre && has_native && distance > kShortDistance) {
      ++bad_frames;
      bad_seconds += dt;
      if (!reported && bad_frames >= kMinFrames && bad_seconds >= kMinSeconds) {
        reported = true;
        REXLOG_WARN(
            "[faceoff-diag] SHORT_DROP frame={} phase={} centre={} dist={:.2f} native={:.2f}/{:.2f} dot={:.2f}/{:.2f} bad_frames={} bad_s={:.2f}",
            draw_frames, phase, centre, distance, native.x, native.z, puck.x, puck.z, bad_frames,
            bad_seconds);
        if (serial.load() < kMaxCaptures) capture.store(true, std::memory_order_release);
      }
    } else if (!reported) {
      bad_frames = 0;
      bad_seconds = 0.0;
    }
  }
  if (!draw && was_draw) {
    REXLOG_INFO("[faceoff-diag] draw end frames={} centre={} min_dist={:.2f} max_dist={:.2f} short={}",
                draw_frames, draw_centre, draw_min < 1e8f ? draw_min : -1.f, draw_max, reported);
  }
  was_draw = draw;

  if (capture.exchange(false, std::memory_order_acq_rel)) CaptureScreenshot();
}

}  // namespace nhl::faceoff_diag
