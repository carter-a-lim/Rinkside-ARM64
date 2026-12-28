#include "shared/renderer/core/frame_log.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>

#include <rex/logging.h>

#include "shared/diagnostics/cpu_sampler.h"
#include "shared/renderer/core/nhl_vk_backend.h"

namespace nhl::graphics {
namespace {

double Milliseconds(const FILETIME& kernel, const FILETIME& user) {
  auto ticks = [](const FILETIME& t) { return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
  return double(ticks(kernel) + ticks(user)) / 10000.0;
}

double ProcessCpuMs() {
  FILETIME created, ended, kernel, user;
  return GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel, &user) ? Milliseconds(kernel, user) : 0.0;
}

// NHL_FRAME_CSV=<file>: one line per frame (index, ms since the first frame, frame time, draws), for finding periodic
// stutter that the per-second summary hides. Lines are buffered and written once a second.
struct FrameCsv {
  std::FILE* file = nullptr;
  std::string text;
  std::chrono::steady_clock::time_point origin = std::chrono::steady_clock::now();
  FrameCsv() {
    const char* path = std::getenv("NHL_FRAME_CSV");
    file = path && *path ? std::fopen(path, "w") : nullptr;
    if (file) std::fputs("frame,t_ms,frame_ms,draws\n", file);
  }
  void Add(uint64_t frame, std::chrono::steady_clock::time_point now, double ms, uint32_t draws) {
    if (!file) return;
    char line[96];
    std::snprintf(line, sizeof(line), "%llu,%.3f,%.3f,%u\n", static_cast<unsigned long long>(frame),
                  std::chrono::duration<double, std::milli>(now - origin).count(), ms, draws);
    text += line;
  }
  void Flush() {
    if (!file || text.empty()) return;
    std::fwrite(text.data(), 1, text.size(), file);
    std::fflush(file);
    text.clear();
  }
};
FrameCsv& Csv() {
  static FrameCsv csv;
  return csv;
}

}  // namespace

double ThreadCpuMs() {
  FILETIME created, ended, kernel, user;
  return GetThreadTimes(GetCurrentThread(), &created, &ended, &kernel, &user) ? Milliseconds(kernel, user) : 0.0;
}

bool FrameLog::Add(std::chrono::steady_clock::time_point now, uint32_t draws) {
  ++frames_;
  if (!started_) {
    started_ = true;
    window_start_ = last_ = now;
    thread_ms_ = ThreadCpuMs();
    process_ms_ = ProcessCpuMs();
    return false;
  }
  const double ms = std::chrono::duration<double, std::milli>(now - last_).count();
  last_ = now;
  last_ms_ = ms;
  nhl::dev::CpuSamplerNoteFrame(ms);
  window_draws_ += draws;
  times_.push_back(float(ms));
  Csv().Add(frames_, now, ms, draws);
  // Single long frames (stutter) vanish in the average.
  if (ms >= 50.0) REXLOG_INFO("[nhl-vk-hitch] frame_ms={:.1f} draws={} frames_total={}", ms, draws, frames_);

  const double elapsed = std::chrono::duration<double>(now - window_start_).count();
  if (elapsed < 1.0) return false;
  // Frame-time spread for pacing work: median, 99th percentile, and "jank" frames (over 1.5x the median: a visible
  // stutter even at a high average).
  std::sort(times_.begin(), times_.end());
  const double count = double(times_.size()), p50 = times_[times_.size() / 2], p99 = times_[size_t(count * 0.99)];
  const auto jank = times_.end() - std::upper_bound(times_.begin(), times_.end(), float(1.5 * p50));
  const double fps = count / elapsed, thread = ThreadCpuMs(), process = ProcessCpuMs();
  nhl::dev::CpuSamplerNoteFps(fps);
  REXLOG_INFO(
      "[nhl-vk-fps] fps={:.1f} frame_ms={:.2f} max_ms={:.1f} draws/frame={:.0f} (last_frame_draws={}) frames_total={} "
      "p50_ms={:.2f} p99_ms={:.2f} jank={} cp_cpu_ms={:.3f} process_cpu_ms={:.3f}",
      fps, 1000.0 / fps, times_.back(), double(window_draws_) / count, draws, frames_, p50, p99, jank,
      (thread - thread_ms_) / count, (process - process_ms_) / count);
  // For the F1 menu.
  PublishVkPerf(NhlVkPerfSnapshot{fps, 1000.0 / fps, double(window_draws_) / count, frames_, true});
  Csv().Flush();
  thread_ms_ = thread;
  process_ms_ = process;
  window_start_ = now;
  window_draws_ = 0;
  times_.clear();
  return true;
}

}  // namespace nhl::graphics
