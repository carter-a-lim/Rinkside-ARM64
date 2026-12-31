// Counts what the player does with a controller (shared/input/pad_activity.h).
#include "shared/input/pad_activity.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <vector>

namespace nhl::pad_activity {
namespace {

std::atomic<uint32_t> g_count{0};
std::atomic<uint32_t> g_last[4]{};  // each pad's last state, packed: buttons, triggers, stick directions
std::atomic<uint32_t> g_counted[4]{};  // the last state that was an action

// Distinct face-button presses, before the activity counter filters
// repeated actions. Apt may deliver several ADVANCE events for one press.
std::atomic<uint32_t> g_presses[4][4]{};

struct Action {
  uint32_t what, ms;
};
constexpr size_t kKeep = 4000;  // more than a match's
std::mutex g_mutex;
std::deque<Action> g_did;

// 0 near the middle, else 1-4: right, up, left, down. Four wide directions, so a stick resting at a
// slant or a worn one that trembles does not count again and again.
uint32_t Direction(int16_t x, int16_t y) {
  const int ax = std::abs(int(x)), ay = std::abs(int(y));
  if (ax < 20000 && ay < 20000) return 0;
  if (ax >= ay) return x > 0 ? 1 : 3;
  return y > 0 ? 2 : 4;
}

}  // namespace

void Sample(uint32_t pad, uint16_t buttons, uint8_t lt, uint8_t rt, int16_t lx, int16_t ly, int16_t rx, int16_t ry) {
  if (pad >= 4) return;
  const uint32_t now = uint32_t(buttons) | (lt > 128 ? 1u << 16 : 0) | (rt > 128 ? 1u << 17 : 0) |
                       Direction(lx, ly) << 18 | Direction(rx, ry) << 21;
  const uint32_t was = g_last[pad].exchange(now, std::memory_order_relaxed);
  if (now == was) return;
  const uint32_t pressed = (now & 0x3FFFF) & ~(was & 0x3FFFF);
  if (pressed & 0xf000u)
    for (unsigned b = 0; b < 4; ++b)
      if (pressed & (0x1000u << b)) g_presses[pad][b].fetch_add(1, std::memory_order_relaxed);
  const auto stick = [&](int shift) { const uint32_t d = now >> shift & 7; return d && d != (was >> shift & 7); };
  if (!pressed && !stick(18) && !stick(21)) return;
  if (g_counted[pad].exchange(now, std::memory_order_relaxed) == now) return;
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch());
  std::lock_guard lock(g_mutex);
  if (g_did.size() >= kKeep) g_did.pop_front();
  g_did.push_back({now, uint32_t(ms.count())});
  g_count.fetch_add(1, std::memory_order_relaxed);
}

uint32_t FacePresses(unsigned pad, unsigned button) {
  return pad < 4 && button < 4 ? g_presses[pad][button].load(std::memory_order_relaxed) : 0;
}

float Repeated(uint32_t from) {
  std::vector<Action> did;
  {
    std::lock_guard lock(g_mutex);
    const uint32_t count = g_count.load(std::memory_order_relaxed);
    const size_t n = std::min<size_t>(count - from, g_did.size());
    did.assign(g_did.end() - std::ptrdiff_t(n), g_did.end());
  }
  if (did.size() < 2 * kRun) return 0;
  const auto same = [&](size_t a, size_t b) {
    for (size_t k = 0; k < kRun; ++k) {
      if (did[a + k].what != did[b + k].what) return false;
      if (k && std::abs(int(did[a + k].ms - did[a + k - 1].ms) - int(did[b + k].ms - did[b + k - 1].ms)) > int(kSameMs)) return false;
    }
    return true;
  };
  const size_t runs = did.size() - kRun + 1;
  std::vector<bool> again(runs);
  for (size_t a = 0; a < runs; ++a)
    for (size_t b = 0; b < runs && !again[a]; ++b)
      if (a != b && same(a, b)) again[a] = true;
  return float(std::count(again.begin(), again.end(), true)) / float(runs);
}

uint32_t Count() { return g_count.load(std::memory_order_relaxed); }

}  // namespace nhl::pad_activity
