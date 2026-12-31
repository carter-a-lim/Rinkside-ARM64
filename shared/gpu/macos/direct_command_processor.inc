// Metal 4 renderer, included in a local copy of the SDK driver.
// See tools/build/macos/metal4.py and documentation/macos.md.
#import <Metal/Metal.h>

#include <bit>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include "gpu/xenos/command_processor.h"
#include "gpu/xenos/physical_memory.h"
#include "gpu/xenos/xenos_graphics_driver_base.h"
#include "metal4/live.h"
#include "metal4_officials.h"
#include "rex/logging/log_category.h"
#include "rex/ui/graphics_provider.h"
#include "rex/platform/sync.h"
#include "rex/ui/metal/metal_presenter.h"

namespace rex::gpu::metal {
namespace {
using namespace nhl::direct;

// Use the SDK for guest memory, interrupts, scheduling and window output.
// Direct reads the guest command ring itself, just as on Windows.
class DirectCommandProcessor final : public CommandProcessor,
                                     public CommandReader::Host,
                                     public IPhysicalWriteListener {
  std::unique_ptr<nhl::direct::metal4::Live> renderer;
  using Clock = std::chrono::steady_clock;
  Clock::time_point sample_start{}, last_swap{};
  decltype(renderer->counts) previous{};
  double worst_ms = 0;
  unsigned slow_swaps = 0;
  std::unique_ptr<Metal4Officials> crew;
  std::unique_ptr<CommandReader> reader;
  // A bit per 4 KiB guest page, with a summary bit per word to skip clean pages.
  static constexpr uint32_t kPages = kMemorySize >> 12;
  std::array<std::atomic<uint64_t>, kPages / 64> dirty{};
  std::array<std::atomic<uint64_t>, kPages / 4096> groups{};
  ScopeGuard listener;

 public:
  using CommandProcessor::CommandProcessor;
  bool Start() {
    auto* base = GetPhysicalForWrite<uint8_t>(physical_memory_, 0, kMemorySize);
    if (!base || !getenv("RINKSIDE_METAL_SHADER_DIR")) return false;
    try {
      auto scale = getenv("REX_GPU_RESOLUTION_SCALE_X");
      auto intermediate = getenv("RINKSIDE_METAL4_1080P");
      const u32 height = intermediate && atoi(intermediate) == 1 ? 1080 : (scale && atoi(scale) == 2 ? 1440 : 720);
      renderer = std::make_unique<nhl::direct::metal4::Live>(height);
      renderer->Warm(getenv("RINKSIDE_METAL_SHADER_DIR"));
      renderer->watch = [this](u32 a, u32 n) { write_watch_.WatchPhysicalWrites({a, n}); };
      listener = write_watch_.AddWriteListener(*this);
      crew = std::make_unique<Metal4Officials>(*renderer, register_file_);
      reader = std::make_unique<CommandReader>(base, crew.get(), register_file_->values, this);
      renderer->present = [this] { SwapFrame(); };
      fprintf(stderr, "Live Metal4 Direct ready %up\n", renderer->Pixels(720));
      return true;
    } catch (const std::exception& e) {
      fprintf(stderr, "Metal4 init failed: %s\n", e.what());
      return false;
    }
  }
  bool Initialize() override {
    auto thread = guest_interrupts_.StartHostThread("GPU Commands", [this](const std::stop_token&) {
      worker_thread_id_ = std::this_thread::get_id();
      while (worker_running_) {
        RunPendingFns();
        u32 end = write_ptr_index_.load();
        if (end == 0xBAADF00D || end == read_ptr_index_) {
          rex::platform::Wait(write_ptr_index_event_.get(), true, std::chrono::milliseconds(5));
          continue;
        }
        @autoreleasepool {
          Resumed();
          reader->RunRing(primary_buffer_ptr_, primary_buffer_size_ / 4, read_ptr_index_, end);
          read_ptr_index_ = end;
          if (read_ptr_writeback_ptr_)
            (void)physical_memory_.StoreRelease32(read_ptr_writeback_ptr_ & kPhysicalAddressMask, end);
        }
      }
      RunPendingFns();
      // Finish a partial command buffer if the game quit between swaps. Keep the
      // resources alive until the queue has drained.
      @autoreleasepool {
        renderer->Finish();
        listener = ScopeGuard{};
        crew.reset();
        reader.reset();
        renderer.reset();
      }
    });
    if (!thread) return false;
    worker_thread_ = std::move(*thread);
    return true;
  }
  void Interrupt(u32 processors) override {
    for (u32 i = 0; i < 6; i++)
      if (processors & (1u << i)) graphics_system_->DispatchInterruptCallback(1, i);
  }
  bool Wait(u32) override {
    std::this_thread::yield();
    return worker_running_;
  }
  u32 FrameCounter() override { return counter_; }
  void Resumed() override {
    for (unsigned group = 0; group < groups.size(); ++group) {
      if (!groups[group].load()) continue;
      for (auto words = groups[group].exchange(0); words; words &= words - 1) {
        unsigned i = group * 64 + std::countr_zero(words);
        for (auto bits = dirty[i].exchange(0); bits; bits &= bits - 1)
          renderer->MemoryWritten((i * 64 + std::countr_zero(bits)) << 12, 4096);
      }
    }
  }
  PhysicalRange OnPhysicalWrite(PhysicalRange range, bool) override {
    for (uint64_t i = range.address >> 12; i < ((uint64_t(range.address) + range.length + 4095) >> 12) && i < kPages;
         i++) {
      dirty[i >> 6].fetch_or(1ull << (i & 63));
      groups[i >> 12].fetch_or(1ull << ((i >> 6) & 63));
    }
    return range;
  }
  void InvalidateGPUMemory() override {
    if (renderer) renderer->MemoryWritten(0, kMemorySize);
  }
  // Normal launches do not enable the per-frame trace. Keep a short summary
  // in the local game log to distinguish compilation and GPU waits from
  // changing scene load or thermal pressure. No work on the UI thread.
  void TimingSample() {
    const auto now = Clock::now();
    const auto& c = renderer->counts;
    if (last_swap != Clock::time_point{}) {
      const double ms = std::chrono::duration<double, std::milli>(now - last_swap).count();
      worst_ms = std::max(worst_ms, ms);
      slow_swaps += ms > 50;
    }
    last_swap = now;
    if (sample_start != Clock::time_point{}) {
      const double seconds = std::chrono::duration<double>(now - sample_start).count();
      if (seconds < 5) return;
      const double frames = c.frames - previous.frames;
      const char* thermal = "unknown";
      switch (NSProcessInfo.processInfo.thermalState) {
        case NSProcessInfoThermalStateNominal: thermal = "nominal"; break;
        case NSProcessInfoThermalStateFair: thermal = "fair"; break;
        case NSProcessInfoThermalStateSerious: thermal = "serious"; break;
        case NSProcessInfoThermalStateCritical: thermal = "critical"; break;
      }
      REXLOG_INFO("Metal4 {}p swaps/s={:.1f} worst_ms={:.1f} over50={} draws/swap={:.0f} opaque/swap={:.0f} "
                  "inline/swap={:.1f} tiles/swap={:.1f} pipeline_ms={:.1f} wait_ms/swap={:.2f} thermal={} low_power={}",
                  renderer->Pixels(720), frames / seconds, worst_ms, slow_swaps, (c.draws - previous.draws) / frames,
                  (c.opaqueDraws - previous.opaqueDraws) / frames, (c.inlineResolves - previous.inlineResolves) / frames,
                  (c.tileResolves - previous.tileResolves) / frames,
                  (c.pipelineUs - previous.pipelineUs) / 1000., (c.waitUs - previous.waitUs) / (1000. * frames),
                  thermal, int(NSProcessInfo.processInfo.lowPowerModeEnabled));
    }
    sample_start = now;
    previous = c;
    worst_ms = 0;
    slow_swaps = 0;
  }
  void SwapFrame() {
    TimingSample();
    ++counter_;
    bool shown = false;
    if (auto* p = graphics_system_->GetHostPresenter())
      p->RefreshGuestOutput(renderer->Pixels(1280), renderer->Pixels(720), 16, 9, [&](rex::gpu::Presenter::GuestOutputRefreshContext& context) {
        auto tex = static_cast<rex::ui::metal::MetalGuestOutputRefreshContext&>(context).target_texture();
        try {
          auto queue = graphics_system_->GetProvider()->command_queue();
          renderer->Present((__bridge id<MTLCommandQueue>)queue, (__bridge id<MTLTexture>)tex, reader->gamma());
          shown = true;
        } catch (const std::exception& e) {
          fprintf(stderr, "Metal4 present failed: %s\n", e.what());
        }
        return shown;
      });
    graphics_system_->NotifySwap();
    auto& c = renderer->counts;
    if (c.frames < 5 || c.frames % 120 == 0 || !shown)
      fprintf(stderr, "IssueSwap #%llu shown=%d draws=%llu missed=%llu bad=%llu ok=%d Metal4 uploads=%llu copies=%llu reads=%llu\n",
              c.frames, shown, c.draws, c.errors, reader->malformed(), shown, c.uploads, c.copies, c.reads);
  }
  // Required by the SDK. The native packet decoder never runs on this worker.
  void IssueSwap(u32, u32, u32) override {}
  bool SetupContext() override { return true; }
  void ShutdownContext() override {}
  rex::gpu::Shader* LoadShader(rex::xenos::ShaderType, u32, const u32*, u32) override { return nullptr; }
  bool IssueDraw(rex::xenos::PrimitiveType, u32, IndexBuffer*, bool) override { return true; }
  bool IssueCopy() override { return true; }
};
}  // namespace

std::unique_ptr<CommandProcessor> TryDirect(XenosGraphicsDriverBase* parent, const TitleInfo& info,
                                            IPhysicalMemory& memory, IPhysicalWriteWatch& watch,
                                            IGuestInterrupts& interrupts) {
  const char* driver = getenv("RINKSIDE_MAC_DIRECT");
  if (!driver || std::string_view(driver) != "Metal4") return {};
  auto cp = std::make_unique<DirectCommandProcessor>(parent, info, memory, watch, interrupts);
  if (cp->Start()) return cp;
  fprintf(stderr, "Direct could not start with %s. Using native Metal.\n", driver);
  return {};
}
}  // namespace rex::gpu::metal
