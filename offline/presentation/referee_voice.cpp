// The referee is part of the game's 48 kHz output. Keep file access, cue
// selection and string handling off the mixer thread.
#include "offline/presentation/referee_voice.h"
#include "offline/presentation/referee.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string_view>
#include <vector>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#else
#include <windows.h>
#endif
#include <rex/hook.h>
#include <rex/logging.h>
#include "generated/default/nhllegacy_init.h"

namespace nhl::referee {
namespace {
struct Cue {
  std::string_view name;
  int first, end;
};
constexpr Cue cues[] = {
#include "offline/presentation/referee_cues.inc"
};

// The packaged WAV has a standard 44-byte header and one mono PCM track.
std::vector<int16_t> LoadBank() {
  std::vector<int16_t> pcm(cues[std::size(cues) - 1].end);
  const auto bytes = pcm.size() * sizeof(int16_t);
#ifdef __APPLE__
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::vector<char> path(size);
  if (_NSGetExecutablePath(path.data(), &size)) return {};
  auto dir = std::filesystem::path(path.data()).parent_path().parent_path();
  std::ifstream file(dir / "Resources/referee.wav", std::ios::binary);
  if (!file.seekg(44).read(reinterpret_cast<char*>(pcm.data()), bytes)) return {};
#else
  auto module = GetModuleHandleW(nullptr);
  auto resource = FindResourceW(module, L"RINKSIDE_REFEREE_VOICE", MAKEINTRESOURCEW(10));
  if (!resource || SizeofResource(module, resource) != bytes + 44) return {};
  auto data = static_cast<const uint8_t*>(LockResource(LoadResource(module, resource)));
  if (!data) return {};
  std::memcpy(pcm.data(), data + 44, bytes);
#endif
  return pcm;
}

struct Segment {
  const int16_t* data = nullptr;
  int length = 0;  // 16 kHz samples, including the leading pause
  int pause = 0;
};
using Playlist = std::array<Segment, 4>;
Playlist next;
std::mutex mutex;
std::atomic<bool> pending{false};
std::atomic<float> jaw{0};

void Queue(const Playlist& list) {
  std::lock_guard lock(mutex);
  next = list;
  pending = true;
}

// The booth hears a direct mic feed plus the PA arriving at different
// times around the bowl. Scatter the returns into one another to build a
// dense tail without repeating a distinct copy of every syllable.
struct Arena {
  static constexpr int lengths[] = {2081, 2677, 3253, 3923, 4441, 5077, 5851, 6803};
  std::array<std::array<float, lengths[7]>, 8> delay{};
  std::array<int, 8> cursor{};
  std::array<float, 8> returns{};
  float left = 0, right = 0;

  void advance(float dry) {
    float sum = 0;
    for (size_t i = 0; i < returns.size(); ++i) {
      // High frequencies die away faster on each trip across the rink.
      returns[i] += .43f * (delay[i][cursor[i]] - returns[i]);
      sum += returns[i];
    }
    for (size_t i = 0; i < returns.size(); ++i) {
      // Orthogonal Householder reflection with a lossy feedback gain.
      delay[i][cursor[i]] = dry + .73f * (.25f * sum - returns[i]);
      if (++cursor[i] == lengths[i]) cursor[i] = 0;
    }
    const auto& r = returns;
    left  = .26f * r[0] + .20f * r[3] + .17f * r[4] + .15f * r[7];
    right = .25f * r[1] + .21f * r[2] + .16f * r[5] + .16f * r[6];
  }
};
}  // namespace

void Speak(const Announcement& call) {
  static const auto bank = LoadBank();
  if (bank.empty()) {
    REXLOG_WARN("[referee] missing or incomplete voice bank");
    return;
  }
  Playlist list{};
  unsigned count = 0;
  auto add = [&](std::string_view name, int pause_ms = 0) {
    for (const auto& cue : cues) {
      if (cue.name != name) continue;
      const int pause = 16 * pause_ms;
      list[count++] = {bank.data() + cue.first, cue.end - cue.first + pause, pause};
      return true;
    }
    return false;
  };
  add(call.team);
  // A single continuous "number twenty-two" cue for each jersey,
  // shared by every club. The market already has a short release.
  if (call.number) add(std::to_string(call.number));
  constexpr int beat_ms = 100;
  if (call.foul.empty() || !add(call.duration + " for " + call.foul, beat_ms)) {
    add(call.duration, beat_ms);
    if (!call.foul.empty()) add("for " + call.foul);
  }
  Queue(list);
}

void StopSpeaking() { Queue({}); }
float JawOpening() { return jaw.load(std::memory_order_relaxed); }

void MixVoice(uint32_t buffer, uint8_t* base) {
  static Playlist list;
  static size_t part = 0;
  static int position = 0, tail = 0;
  static float duck = 0;
  static Arena arena;
  if (pending) {
    std::unique_lock lock(mutex, std::try_to_lock);
    if (lock) {
      list = next;
      part = position = 0;
      pending = false;
    }
  }
  auto playing = [&] { return part < list.size() && list[part].data; };
  static float booth = 1;
  const bool hold = HoldCommentary();
  if (!playing() && tail <= 0 && !hold && booth == 1) return;
  float peak = 0;
  for (int i = 0; i < 256; ++i) {
    float dry = 0;
    if (playing()) {
      const Segment& clip = list[part];
      int j = position / 3 - clip.pause;
      if (j >= 0) {
        float a = clip.data[j], b = j + 1 < clip.length - clip.pause ? clip.data[j + 1] : 0;
        dry = (a + (b - a) * (float(position % 3) / 3.f)) / 32768.f;
        peak = std::max(peak, std::abs(dry));
      }
      if (++position == clip.length * 3) {
        ++part;
        position = 0;
      }
      tail = 96000;
      duck += (1 - duck) * .0007f;
    } else {
      if (tail > 0) --tail;
      duck *= .99985f;
    }
    // Fade only the original centre channel. The referee is added
    // downstream and the live crowd and skate sounds continue.
    // Ease the preceding play-by-play under the whistle over half a
    // second. Open the channel quickly for the replay analysis.
    booth = std::clamp(booth + (hold ? -1.f / 24000 : 1.f / 2400), 0.f, 1.f);
    arena.advance(dry);
    const float pa[] = {.85f * dry + arena.left, .85f * dry + arena.right,
                        .40f * dry, 0, arena.left, arena.right};
    for (int channel = 0; channel < 6; ++channel) {
      const auto ptr = buffer + (channel * 256 + i) * 4;
      const float game = std::bit_cast<float>(uint32_t(REX_LOAD_U32(ptr)));
      const float gain = channel == 2 ? booth : 1.f - .12f * duck;
      const float mixed = game * gain + .52f * pa[channel];
      REX_STORE_U32(ptr, std::bit_cast<uint32_t>(std::clamp(mixed, -1.f, 1.f)));
    }
  }
  const float level = std::min(1.f, 3.5f * peak);
  jaw = tail > 0 ? .84f * jaw.load() + .16f * level : 0;
}
}  // namespace nhl::referee

#ifdef __APPLE__
// The Vulkan client owns this same hook in audio_probe.cpp.
#include "shared/diagnostics/mix_dump.h"
REX_EXTERN(__imp__sub_830AB9B0);
extern "C" REX_FUNC(sub_830AB9B0) {
  const uint32_t buffer = ctx.r4.u32;
  __imp__sub_830AB9B0(ctx, base);
  nhl::referee::MixVoice(buffer, base);
  DumpMix(buffer, base);
}
#endif
