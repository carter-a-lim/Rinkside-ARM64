// Exercise the SDK queue and mixing callback with deterministic device pulls.
// Failure cases: silence during a short producer stall, losing credits, a
// stuck queue on restart, leaked samples across close, and unbounded repeats.
#include "apu/audio_system.h"
#include <array>
#include <cmath>
#include <cstdio>
#include <stdexcept>
using namespace rex;
using namespace rex::apu;
struct Sink final : IAudioDriver {
  AudioFill fill;
  std::string_view GetName() const override { return "offline"; }
  Result<void> Initialize(IDriverContext&) override { return {}; }
  void Shutdown() override {}
  Result<u32> OpenDevice(u32, AudioFill f) override {
    fill = std::move(f);
    return 2;
  }
  void CloseDevice() override { fill = nullptr; }
  bool IsDeviceLost() const override { return false; }
};
void Require(bool ok, const char* what) {
  if (!ok) throw std::runtime_error(what);
}
int main() {
  Sink sink;
  AudioSystem audio;
  Require(bool(audio.GetSettings().max_queued_frames.Set(32)), "queue depth");
  Require(bool(audio.Start(&sink)), "start");
  unsigned played = 0, sent = 0, silent_total = 0;
  auto stream = audio.OpenStream([&] { ++played; }).value();
  std::array<float, kAudioFrameSamples> source{};
  auto refill = [&] {
    while (sent - played < 32) {
      for (unsigned n = 0; n < kAudioChannelSamples; ++n)
        source[n] = .15f * std::sin(float((sent * 256 + n) % 119) * (6.2831853f / 119)) +
                    .04f * std::sin(float((sent * 256 + n) % 231) * (6.2831853f / 231));
      Require(bool(audio.Submit(stream, source)), "submission");
      ++sent;
    }
  };
  std::array<float, 512> out{};
  auto pull = [&] {
    sink.fill(out, 2);
    float peak = 0;
    for (size_t n = 0; n < out.size(); n += 2) {
      Require(std::isfinite(out[n]) && out[n + 1] == 0, "channel corruption");
      peak = std::max(peak, std::abs(out[n]));
    }
    return peak;
  };
  refill();
  for (int i = 0; i < 128; ++i) {
    Require(pull() > .01f && played == unsigned(i + 1), "steady output");
    refill();
  }
  for (int gap : {36, 37, 37, 36}) {
    audio.SetFocused(false);
    unsigned silent = 0;
    for (int i = 0; i < gap; ++i) silent += pull() < .01f;
    silent_total += silent;
    audio.SetFocused(true);
    const auto stats = audio.GetStats();
    printf("gap=%.1fms silent=%u underruns=%llu queued=%u\n", gap * 256 / 48., silent,
           (unsigned long long)stats.underruns, stats.queued_frames);
    Require(stats.queued_frames == sent - played, "playback credits");
    refill();
    for (int n = 0; n < 16; ++n) {
      Require(pull() > .01f, "restart");
      refill();
    }
  }
  const auto gaps = audio.GetStats().underruns;
  for (int i = 0; i < 50; ++i) pull();
  Require(audio.GetStats().underruns > gaps && pull() == 0 && sent == played, "long stall");
  refill();
  // Split output requests at irregular boundaries. Close while the
  // thirteenth frame has a pending extension and reuse the same slot.
  for (int i = 0; i < 13; ++i) {
    sink.fill(std::span(out).first(192), 2);
    sink.fill(std::span(out).subspan(192), 2);
  }
  audio.CloseStream(stream);
  stream = audio.OpenStream([] {}).value();
  source.fill(0);
  for (int i = 0; i < 6; ++i) Require(bool(audio.Submit(stream, source)), "reopen");
  Require(pull() == 0, "stale audio after reopen");
  audio.CloseStream(stream);
  Require(pull() == 0, "stream close");
  audio.Stop();
  puts("Steady playback, credit accounting, long pause, split pulls and stream reuse passed");
  return gaps || silent_total ? 1 : 0;
}
