#include "shared/renderer/core/nhl_direct_backend.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/system/xmemory.h>
#include <rex/system/xthread.h>
#include <rex/thread.h>
#include <rex/ui/vulkan/device.h>
#include <rex/ui/vulkan/instance.h>
#include <rex/ui/vulkan/presenter.h>
#include <rex/ui/vulkan/provider.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "shared/renderer/core/frame_log.h"
#include "shared/renderer/core/nhl_present_pacing.h"
#include "shared/renderer/core/nhl_settings.h"
#include "shared/renderer/core/nhl_vk_backend.h"
#include "shared/renderer/direct/command_reader.h"
#include "shared/renderer/direct/known_pipelines.h"
#include "shared/renderer/direct/renderer.h"
#include "shared/renderer/direct/shader_store.h"

REXCVAR_DECLARE(bool, async_shader_compilation);
REXCVAR_DECLARE(bool, vsync);
REXCVAR_DECLARE(int32_t, anisotropic_override);
REXCVAR_DECLARE(int32_t, draw_resolution_scale_x);
REXCVAR_DECLARE(bool, draw_resolution_scale_1_5x);
REXCVAR_DECLARE(std::string, game_data_root);
REXCVAR_DECLARE(std::string, readback_resolve);
REXCVAR_DECLARE(bool, readback_resolve_ignore_size_gate);
REXCVAR_DECLARE(bool, shadow_filter_linear);

namespace nhl::graphics {
namespace {

using rex::memory::Memory;
using namespace std::chrono_literals;

// Which pages of guest memory were written since we last looked. Any thread writes, the renderer's thread reads.
class MemoryWatch {
 public:
  explicit MemoryWatch(Memory& memory) : memory_(memory) {
    handle_ = memory_.RegisterPhysicalMemoryInvalidationCallback(&OnWrite, this);
  }
  ~MemoryWatch() { memory_.UnregisterPhysicalMemoryInvalidationCallback(handle_); }

  void Watch(uint32_t address, uint32_t size, bool copy) {
    if (copy) ForEachWord(address, size, [&](uint32_t word, uint64_t bits) { copies_[word].fetch_or(bits, std::memory_order_relaxed); });
    memory_.EnablePhysicalMemoryAccessCallbacks(address, size, true, false);
    ++calls;
  }

  // Calls written(address, size) for everything that changed.
  template <typename F>
  void Collect(F&& written) {
    if (!any_.load(std::memory_order_acquire)) return;
    any_.store(false, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    for (uint32_t group = 0; group < kWords / 64; ++group) {
      for (uint64_t words = groups_[group].exchange(0, std::memory_order_acq_rel); words; words &= words - 1) {
        const uint32_t word = group * 64 + uint32_t(std::countr_zero(words));
        uint64_t bits = dirty_[word].exchange(0, std::memory_order_acq_rel);
        while (bits) {
          const uint32_t first = uint32_t(std::countr_zero(bits)), count = uint32_t(std::countr_one(bits >> first));
          written((word * 64 + first) << kPageBits, count << kPageBits);
          bits &= count == 64 ? 0 : ~(((uint64_t(1) << count) - 1) << first);
        }
      }
    }
  }

  uint64_t calls = 0;

 private:
  static constexpr uint32_t kPageBits = 12, kWords = (nhl::direct::kMemorySize >> kPageBits) / 64;

  template <typename F>
  static void ForEachWord(uint32_t address, uint32_t size, F&& f) {
    if (!size || address >= nhl::direct::kMemorySize) return;
    const uint32_t first = address >> kPageBits;
    const uint32_t last = (address + std::min(size, nhl::direct::kMemorySize - address) - 1) >> kPageBits;
    for (uint32_t word = first >> 6; word <= last >> 6; ++word) {
      uint64_t bits = ~uint64_t(0);
      if (word == first >> 6) bits &= ~uint64_t(0) << (first & 63);
      if (word == last >> 6) bits &= ~uint64_t(0) >> (63 - (last & 63));
      f(word, bits);
    }
  }

  // Runs on the writing thread, before the write, with the SDK's memory lock held.
  static std::pair<uint32_t, uint32_t> OnWrite(void* context, uint32_t address, uint32_t size, bool exact) {
    auto& self = *static_cast<MemoryWatch*>(context);
    if (!size || address >= nhl::direct::kMemorySize) return {0, UINT32_MAX};
    size = std::min(size, nhl::direct::kMemorySize - address);
    uint32_t first = address >> kPageBits, last = (address + size - 1) >> kPageBits;
    // These pages no longer hold a picture made by the GPU.
    ForEachWord(address, size, [&](uint32_t word, uint64_t bits) { self.copies_[word].fetch_and(~bits, std::memory_order_relaxed); });
    if (!exact) {
      // Each caught write is slow, so give up to 256 KB around it free at once. Not pictures made by the GPU: for them
      // a write means that the picture is gone.
      if (const uint32_t bit = first & 63) {
        const uint64_t before = self.copies_[first >> 6].load(std::memory_order_relaxed) & ((uint64_t(1) << bit) - 1);
        first = (first & ~63u) + (before ? 64 - uint32_t(std::countl_zero(before)) : 0);
      }
      if (const uint32_t bit = last & 63; bit != 63) {
        const uint64_t after = self.copies_[last >> 6].load(std::memory_order_relaxed) & (~uint64_t(0) << (bit + 1));
        last = (last & ~63u) + (after ? uint32_t(std::countr_zero(after)) - 1 : 63);
      }
    }
    const uint32_t start = first << kPageBits, length = (last - first + 1) << kPageBits;
    ForEachWord(start, length, [&](uint32_t word, uint64_t bits) {
      self.dirty_[word].fetch_or(bits, std::memory_order_acq_rel);
      self.groups_[word >> 6].fetch_or(uint64_t(1) << (word & 63), std::memory_order_acq_rel);
    });
    self.any_.store(true, std::memory_order_seq_cst);
    return {start, length};
  }

  Memory& memory_;
  void* handle_;
  std::atomic<bool> any_{false};
  std::array<std::atomic<uint64_t>, kWords> dirty_{}, copies_{};
  std::array<std::atomic<uint64_t>, kWords / 64> groups_{};
};

std::filesystem::path ShaderFolder() {
  const char* folder = std::getenv("NHL_DIRECT_SHADERS");
  return folder ? folder : "direct_shaders";
}

// Whether the player's choice in the settings started this renderer, not NHL_DIRECT_RENDERER.
bool g_from_settings = false;

// Beside the shaders from the start until the first pictures are shown. Still there at the next launch: the game died.
std::filesystem::path StartingFile() { return ShaderFolder() / "starting"; }
constexpr uint32_t kStartedAfterFrames = 60;

void RemoveStartingFile() {
  std::error_code ignored;
  if (g_from_settings) std::filesystem::remove(StartingFile(), ignored);
}

// Beside the shaders while the known pipelines are made: how many launches in a row did not finish that. A driver that
// dies on one of them must not stop the game from ever starting.
std::filesystem::path PreparingFile() { return ShaderFolder() / "preparing"; }
constexpr int kPrepareTries = 3;

void Failed(const char* why) {
  REXLOG_ERROR("[nhl-direct] {}", why);
  if (g_from_settings) nhl::SaveDirectRendererFailed();
  RemoveStartingFile();
}

// Frames kept for the device-lost report.
constexpr size_t kRecentFrames = 24;

class DirectCommandProcessor final : public rex::graphics::CommandProcessor, public nhl::direct::CommandReader::Host {
 public:
  DirectCommandProcessor(rex::graphics::GraphicsSystem* graphics, rex::system::KernelState* kernel, const rex::ui::vulkan::VulkanDevice* device)
      : CommandProcessor(graphics, kernel), device_(device) {}

  // Before Initialize, so that the shipping renderer can still take over. False: it can't run here, and why is in the log.
  bool Start();

  bool Initialize() override {
    worker_running_ = true;
    worker_thread_ = rex::system::object_ref<rex::system::XHostThread>(new rex::system::XHostThread(kernel_state_, 256 * 1024, 0, [this] {
      Main();
      return 0;
    }));
    worker_thread_->set_name("GPU Commands");
    worker_thread_->Create();
    return true;
  }

  void InitializeShaderStorage(const std::filesystem::path& root, uint32_t title, bool blocking) override {}
  void InvalidateGpuMemory() override { ForgetMemory(); }
  void TracePlaybackWroteMemory(uint32_t address, uint32_t size) override { if (renderer_) renderer_->MemoryWritten(address & nhl::direct::kMemoryMask, size); }
  void RestoreEdramSnapshot(const void*) override {}

  // The SDK's own command loop is not used, so none of its drawing calls come.
  void IssueSwap(uint32_t, uint32_t, uint32_t) override {}

 protected:
  bool SetupContext() override { return true; }
  void ShutdownContext() override {}
  rex::graphics::Shader* LoadShader(rex::graphics::xenos::ShaderType, uint32_t, const uint32_t*, uint32_t) override { return nullptr; }
  bool IssueDraw(rex::graphics::xenos::PrimitiveType, uint32_t, IndexBufferInfo*, bool) override { return true; }
  bool IssueCopy() override { return true; }

 private:
  void Main();
  void Stop();
  void ForgetMemory() { if (renderer_) renderer_->MemoryWritten(0, nhl::direct::kMemorySize); }
  void CollectWrites() {
    renderer_->NewCommands();
    watch_->Collect([&](uint32_t address, uint32_t size) { renderer_->MemoryWritten(address, size); });
  }
  void OnSwap();
  void Report();
  void PreparePipelines();
  void SavePipelines();
  [[noreturn]] void DeviceLost();
  bool CpuReads(uint32_t address, uint32_t size);

  // From the command reader.
  void Interrupt(uint32_t processors) override {
    for (uint32_t i = 0; i < 6; ++i)
      if (processors >> i & 1) graphics_system_->DispatchInterruptCallback(1, i);
  }
  bool Wait(uint32_t milliseconds) override {
    if (!milliseconds || !REXCVAR_GET(vsync)) rex::thread::MaybeYield();
    else rex::thread::Sleep(std::chrono::milliseconds(milliseconds));
    return worker_running_;
  }
  void Resumed() override { CollectWrites(); }
  uint32_t FrameCounter() override { return counter_; }

  const rex::ui::vulkan::VulkanDevice* device_;
  std::unique_ptr<MemoryWatch> watch_;
  std::unique_ptr<nhl::direct::ShaderStore> shaders_;
  std::unique_ptr<nhl::direct::Renderer> renderer_;
  std::unique_ptr<nhl::direct::CommandReader> reader_;
  std::filesystem::path pipelines_file_, known_file_;
  size_t made_ = 0, saved_ = 0;  // Pipelines at the last report, and at the last save.
  bool preparing_ = false;
  std::unordered_map<uint64_t, uint32_t> read_backs_;
  uint32_t max_read_back_ = 0, swaps_ = 0;
  FrameLog frame_log_;
  nhl::direct::Renderer::Counts last_{};
  double idle_ = 0, present_wait_ = 0;  // Seconds without commands from the game, and for the window to show a frame.
  double csv_present_wait_ = 0, csv_idle_ = 0;
  uint64_t last_frames_ = 0, last_calls_ = 0, drawn_ = 0;
  std::map<std::string, uint32_t> reported_;
  std::deque<std::string> recent_;          // The last frames, for the device-lost report.
  nhl::direct::Renderer::Counts last_frame_{};
  uint64_t last_swap_watch_ = 0;
  std::chrono::steady_clock::time_point last_swap_at_{};
};

bool DirectCommandProcessor::Start() {
  // Without the compiler every new shader would be missing from the picture.
  std::string error;
  if (nhl::direct::CompileWithShaderc("#version 460\nvoid main() {}\n", true, error).empty()) {
    REXLOG_ERROR("[nhl-direct] no shader compiler: {}", error);
    return false;
  }
  const std::filesystem::path folder = ShaderFolder();
  shaders_ = std::make_unique<nhl::direct::ShaderStore>(folder, nhl::direct::CompileWithShaderc);
  pipelines_file_ = folder / "pipelines.bin";
  const std::vector<uint8_t> pipelines = nhl::direct::LoadDriverCache(pipelines_file_);
  watch_ = std::make_unique<MemoryWatch>(*memory_);

  nhl::direct::RendererDevice device;
  device.functions = device_->vulkan_instance()->functions().vkGetInstanceProcAddr;
  device.instance = device_->vulkan_instance()->instance();
  device.physical = device_->physical_device();
  device.device = device_->device();
  device.queue_family = device_->queue_family_graphics_compute();
  // On the SDK's submission thread, which keeps the order: the window's thread holds the queue while Windows shows a frame.
  device.submit = [this](const VkSubmitInfo& info, VkFence fence) {
    device_->EnqueueSubmission([this, device = device_, fence, commands = std::vector(info.pCommandBuffers, info.pCommandBuffers + info.commandBufferCount)] {
      VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      submit.commandBufferCount = uint32_t(commands.size());
      submit.pCommandBuffers = commands.data();
      const auto queue = device->AcquireQueue(device->queue_family_graphics_compute(), 0);
      if (device->functions().vkQueueSubmit(queue.queue(), 1, &submit, fence) != VK_SUCCESS)
        DeviceLost();  // Its fence would never signal.
    });
    return VK_SUCCESS;
  };
  nhl::direct::RendererHost host;
  host.watch = [this](uint32_t address, uint32_t size, bool copy) { watch_->Watch(address, size, copy); };
  host.cpu_reads = [this](uint32_t address, uint32_t size) { return CpuReads(address, size); };
  renderer_ = std::make_unique<nhl::direct::Renderer>(
      device, [this](const std::string& glsl, bool pixel, std::string& error) { return shaders_->Get(glsl, pixel, error); }, host, pipelines);
  if (std::getenv("NHL_DIRECT_TIMING"))
    REXLOG_INFO("[nhl-direct] pipeline cache: {} bytes read from {}, cache now reports {} bytes", pipelines.size(), pipelines_file_.string(),
                renderer_->SavePipelines().size());
  // Same settings as the shipping renderer, which stops at 2; NHL_VK_SS=3 (4K) works here.
  int halves = REXCVAR_GET(draw_resolution_scale_1_5x) ? 3 : REXCVAR_GET(draw_resolution_scale_x) * 2;
  if (const char* scale = std::getenv("NHL_VK_SS"); scale && *scale) halves = int(std::atof(scale) * 2 + 0.5);
  renderer_->settings.scale_halves = uint32_t(std::clamp(halves, 2, 6));
  renderer_->before_submit = [this] { OnSwap(); };
  reader_ = std::make_unique<nhl::direct::CommandReader>(memory_->physical_membase(), renderer_.get(), register_file_->values, this);
  if (const char* limit = std::getenv("NHL_VK_READBACK_MAX_LEN")) max_read_back_ = uint32_t(std::strtoul(limit, nullptr, 0));
  REXLOG_INFO("[nhl-direct] direct renderer {} at {}x{}, shaders in {}", renderer_->ok() ? "running" : "FAILED to start",
              640 * renderer_->settings.scale_halves, 360 * renderer_->settings.scale_halves, std::filesystem::absolute(folder).string());
  if (renderer_->ok()) PreparePipelines();
  return renderer_->ok();
}

void DirectCommandProcessor::PreparePipelines() {
  known_file_ = ShaderFolder() / "known.bin";
  if (const char* off = std::getenv("NHL_DIRECT_PREPARE"); off && *off == '0') return;
  int tries = 0;
  std::ifstream(PreparingFile()) >> tries;
  std::error_code no_file;
  const auto last_try = std::filesystem::last_write_time(PreparingFile(), no_file);
  // Closing the game quickly counts too, so not for ever: once a day it tries again.
  if (tries >= kPrepareTries && !no_file && std::filesystem::file_time_type::clock::now() - last_try < std::chrono::hours(24)) {
    REXLOG_WARN("[nhl-direct] pipelines are not prepared: the last {} launches ended before that was done", tries);
    return;
  }
  const auto from = std::chrono::steady_clock::now();
  nhl::direct::KnownPipelines known;
  if (!known.Load(known_file_)) known = {};
  const size_t own = known.pipelines.size();
  const std::string root = REXCVAR_GET(game_data_root);
  const size_t listed = known.AddFromGame((root.empty() ? rex::filesystem::GetExecutableFolder() / "game" : std::filesystem::path(root)) / "_compiled" / "shaders");
  if (known.pipelines.empty()) return;
  std::ofstream(PreparingFile()) << tries + 1;
  renderer_->Prepare(known);
  preparing_ = true;
  REXLOG_INFO("[nhl-direct] preparing {} pipelines from earlier and {} from the list ({:.1f} ms)", own, listed,
              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
}

// Once a second. Closing the window ends the process at once, so this can't wait for the end.
void DirectCommandProcessor::SavePipelines() {
  const size_t made = renderer_->MadePipelines();
  const bool busy = renderer_->PendingPipelines() != 0 || made != made_;
  made_ = made;
  if (busy) return;
  if (preparing_) {
    preparing_ = false;
    std::error_code ignored;
    std::filesystem::remove(PreparingFile(), ignored);
    REXLOG_INFO("[nhl-direct] {} pipelines ready", made);
  }
  if (made == saved_) return;
  saved_ = made;
  renderer_->SaveLater(pipelines_file_, known_file_);
}

void DirectCommandProcessor::Stop() {
  Report();
  RemoveStartingFile();
  reader_.reset();
  device_->DrainSubmissions();
  renderer_.reset();
  watch_.reset();
}

void DirectCommandProcessor::Main() {
  while (worker_running_) {
    while (!pending_fns_.empty()) {
      const auto fn = std::move(pending_fns_.front());
      pending_fns_.pop();
      fn();
    }
    // The game moves the write position when it has added commands. It is not set up at first.
    uint32_t end = write_ptr_index_.load(std::memory_order_acquire);
    auto idle = [&] { return end == 0xBAADF00D || end == read_ptr_index_; };
    const auto idle_from = std::chrono::steady_clock::now();
    for (uint32_t tries = 0; idle() && worker_running_ && pending_fns_.empty(); ++tries) {
      // Sleeping has a cost of its own, so look for a moment first.
      if (tries > 500) rex::thread::Wait(write_ptr_index_event_.get(), true, 5ms);
      rex::thread::MaybeYield();
      end = write_ptr_index_.load(std::memory_order_acquire);
    }
    idle_ += std::chrono::duration<double>(std::chrono::steady_clock::now() - idle_from).count();
    if (idle()) continue;
    CollectWrites();
    // Gear is painted once per match, so it must not miss a shader.
    renderer_->settings.wait_for_shaders = !REXCVAR_GET(async_shader_compilation);
    renderer_->settings.anisotropy = REXCVAR_GET(anisotropic_override);
    renderer_->settings.soft_shadows = REXCVAR_GET(shadow_filter_linear);
    reader_->RunRing(primary_buffer_ptr_, primary_buffer_size_ / 4, read_ptr_index_, end);
    read_ptr_index_ = end;
    if (read_ptr_writeback_ptr_)
      std::atomic_ref(*memory_->TranslatePhysical<uint32_t*>(read_ptr_writeback_ptr_)).store(std::byteswap(end), std::memory_order_release);
  }
  Stop();
}

bool DirectCommandProcessor::CpuReads(uint32_t address, uint32_t size) {
  // Pro portraits and large jersey composites need fresh pixels even above the
  // framebuffer limit. composite_readback.cpp lifts it until the capture fence.
  if (max_read_back_ && size > max_read_back_ && !REXCVAR_GET(readback_resolve_ignore_size_gate)) return false;
  const std::string& mode = REXCVAR_GET(readback_resolve);
  if (mode == "full") return true;
  // In normal play, read back only the first two copies of each size at an address.
  return mode != "none" && ++read_backs_[uint64_t(address) << 32 | size] <= 2;
}

// The frame is complete but not sent to the GPU yet.
void DirectCommandProcessor::OnSwap() {
  // Wait for the frame before this one, not for this one: the window shows a frame while the next is being drawn. The
  // wait comes before the hand-over, because a frame handed over early would replace one that was never shown.
  const auto wait_from = std::chrono::steady_clock::now();
  WaitForPresenter(VkSwapCount(), 1);  // One frame is already allowed for: the one being handed over.
  present_wait_ += std::chrono::duration<double>(std::chrono::steady_clock::now() - wait_from).count();
  CountSwap();
  ++counter_;
  if (auto* presenter = graphics_system_->presenter()) {
    const uint32_t width = 640 * renderer_->settings.scale_halves, height = 360 * renderer_->settings.scale_halves;
    presenter->RefreshGuestOutput(width, height, 16, 9, [&](rex::ui::Presenter::GuestOutputRefreshContext& context) {
      auto& target = static_cast<rex::ui::vulkan::VulkanPresenter::VulkanGuestOutputRefreshContext&>(context);
      renderer_->Present(target.image(), target.image_view(), VK_FORMAT_A2B10G10R10_UNORM_PACK32, width, height,
                         target.image_ever_written_previously(), reader_->gamma());
      renderer_->Submit();
      return true;
    });
  }
  renderer_->Submit();  // Not presented, for example without a window.
  if (!renderer_->ok()) {
    Report();  // What went wrong.
    DeviceLost();
  }
  if (++swaps_ == kStartedAfterFrames) RemoveStartingFile();
  const auto now = std::chrono::steady_clock::now();
  const nhl::direct::Renderer::Counts& counts = renderer_->counts();
  const uint64_t drawn = counts.draws + counts.skipped + counts.copies;
  const uint32_t draws = uint32_t(drawn - drawn_);
  drawn_ = drawn;
  // The last frames, kept for the device-lost report.
  const double frame_ms = last_swap_at_ == std::chrono::steady_clock::time_point{}
                              ? 0.0
                              : std::chrono::duration<double, std::milli>(now - last_swap_at_).count();
  last_swap_at_ = now;
  std::string trace;
  for (size_t i = 0; i < renderer_->pass_trace().size(); ++i) trace += (i ? " ; " : "") + std::to_string(i) + " " + renderer_->pass_trace()[i];
  recent_.push_back(fmt::format(
      "#{} {:.1f} ms: draws={} skipped={} passes={} copies={} subs={} gpu_ms={:.2f} wait_ms={:.2f} upload_kb={} textures={} indices={} "
      "watch={} conflicts={} left_out={} read_backs={} pipelines={} pending={} malformed={} passes=[{}]",
      swaps_, frame_ms, counts.draws - last_frame_.draws, counts.skipped - last_frame_.skipped, counts.passes - last_frame_.passes,
      counts.copies - last_frame_.copies, counts.submissions - last_frame_.submissions, (counts.gpu_seconds - last_frame_.gpu_seconds) * 1000,
      (counts.waited - last_frame_.waited) * 1000, (counts.upload_bytes - last_frame_.upload_bytes) / 1024,
      counts.texture_uploads - last_frame_.texture_uploads, counts.index_conversions - last_frame_.index_conversions,
      watch_->calls - last_swap_watch_, counts.page_conflicts - last_frame_.page_conflicts, counts.left_out, counts.read_backs, counts.pipelines,
      renderer_->PendingPipelines(), reader_->malformed(), trace));
  if (const char* csv_path = std::getenv("NHL_DIRECT_FRAME_CSV"); csv_path && *csv_path) {
    static std::FILE* csv = [](const char* p) {
      std::FILE* f = std::fopen(p, "w");
      if (f) {
        std::fputs("frame,wall,t_ms,frame_ms,draws,skipped,passes,copies,gpu_ms,wait_ms,upload_kb,textures,indices,left_out_frame,left_out_total,pipelines,new_pipes,pending,watch_calls,conflicts,malformed,present_wait_ms,idle_ms,img_ms,up_ms,conv_ms,tex_ms,draw_ms,submit_ms\n", f);
      }
      return f;
    }(csv_path);
    static const auto csv_origin = std::chrono::steady_clock::now();
    if (csv) {
      const std::string line = fmt::format(
          "{},{:.3f},{:.1f},{:.3f},{},{},{},{},{:.3f},{:.3f},{:.0f},{},{},{},{},{},{},{},{},{},{},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f}\n", swaps_,
          std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(),
          std::chrono::duration<double, std::milli>(now - csv_origin).count(), frame_ms, counts.draws - last_frame_.draws,
          counts.skipped - last_frame_.skipped, counts.passes - last_frame_.passes, counts.copies - last_frame_.copies,
          (counts.gpu_seconds - last_frame_.gpu_seconds) * 1000, (counts.waited - last_frame_.waited) * 1000,
          double(counts.upload_bytes - last_frame_.upload_bytes) / 1024, counts.texture_uploads - last_frame_.texture_uploads,
          counts.index_conversions - last_frame_.index_conversions, counts.left_out - last_frame_.left_out, counts.left_out, counts.pipelines,
          counts.pipelines - last_frame_.pipelines, renderer_->PendingPipelines(), watch_->calls - last_swap_watch_,
          counts.page_conflicts - last_frame_.page_conflicts, reader_->malformed(), (present_wait_ - csv_present_wait_) * 1000,
          (idle_ - csv_idle_) * 1000, (counts.image_seconds - last_frame_.image_seconds) * 1000, (counts.upload_seconds - last_frame_.upload_seconds) * 1000,
          (counts.convert_seconds - last_frame_.convert_seconds) * 1000, (counts.texture_seconds - last_frame_.texture_seconds) * 1000,
          (counts.draw_seconds - last_frame_.draw_seconds) * 1000, (counts.submit_seconds - last_frame_.submit_seconds) * 1000);
      csv_present_wait_ = present_wait_;
      csv_idle_ = idle_;
      std::fwrite(line.data(), 1, line.size(), csv);
      std::fflush(csv);
    }
  }
  last_frame_ = counts;
  last_swap_watch_ = watch_->calls;
  while (recent_.size() > kRecentFrames) recent_.pop_front();
  if (frame_log_.Add(now, draws)) {
    Report();
    SavePipelines();
  }
}

// The Adreno driver loses the device after some minutes of play (the GPU stops answering, then
// vkQueueSubmit fails). Aborting left the player with a crash report and a stack; a loss is not a
// crash: the last frames and passes go in the log, the next launch uses the standard renderer, and
// the game closes cleanly so the player only has to start it again.
[[noreturn]] void DirectCommandProcessor::DeviceLost() {
  static std::atomic<bool> told{false};
  if (!told.exchange(true)) {
    REXLOG_ERROR("[nhl-direct] graphics device lost, the standard renderer is used from the next launch");
    if (renderer_) {
      const nhl::direct::Renderer::Counts& c = renderer_->counts();
      REXLOG_INFO("[nhl-direct] in all: draws={} skipped={} passes={} copies={} submissions={} gpu_s={:.1f} waited_s={:.1f} uploads_kb={} textures={} "
                  "indices={} watch_calls={} conflicts={} left_out={} read_backs={} pipelines={} frames={}",
                  c.draws, c.skipped, c.passes, c.copies, c.submissions, c.gpu_seconds, c.waited, c.upload_bytes / 1024, c.texture_uploads,
                  c.index_conversions, watch_ ? watch_->calls : 0, c.page_conflicts, c.left_out, c.read_backs, c.pipelines, swaps_);
      for (const auto& [name, s] : renderer_->pass_seconds())
        REXLOG_INFO("[nhl-direct] pass {}: {:.1f} ms in {} passes", name, s.first * 1000, s.second);
      for (const auto& [text, count] : renderer_->problems()) REXLOG_WARN("[nhl-direct] problem: {} ({} times)", text, count);
      REXLOG_INFO("[nhl-direct] the last {} frames:", recent_.size());
      for (const std::string& line : recent_) REXLOG_INFO("[nhl-direct]   {}", line);
      REXLOG_INFO("[nhl-direct] the last {} draws:", renderer_->draw_trace().size());
      for (const std::string& line : renderer_->draw_trace()) REXLOG_INFO("[nhl-direct]   draw {}", line);
      REXLOG_INFO("[nhl-direct] the last {} new pipelines:", renderer_->pipeline_trace().size());
      for (const std::string& line : renderer_->pipeline_trace()) REXLOG_INFO("[nhl-direct]   {}", line);
      REXLOG_INFO("[nhl-direct] GPU markers, last written then 8 before:");
      for (const std::string& line : renderer_->GpuMarkers()) REXLOG_INFO("[nhl-direct]   {}", line);
    }
    if (g_from_settings) nhl::SaveDirectRendererFailed();
    RemoveStartingFile();
#ifdef _WIN32
    if (!std::getenv("NHL_CRASH_NO_DIALOG"))
      MessageBoxW(nullptr,
                  g_from_settings
                      ? L"The new graphics engine stopped working on this PC (the graphics device was lost).\n\n"
                        L"Start the game again: it will use the standard engine."
                      : L"The graphics device was lost in the new graphics engine.\n\nStart the game again.",
                  L"RinkSide", MB_OK | MB_ICONERROR | MB_SYSTEMMODAL | MB_SETFOREGROUND);
#endif
    rex::ShutdownLogging();
#ifdef _WIN32
    ::TerminateProcess(::GetCurrentProcess(), 0u);
#endif
  }
  std::abort();
}


// Once a second, next to the frame rate.
void DirectCommandProcessor::Report() {
  const nhl::direct::Renderer::Counts& c = renderer_->counts();
  const double n = double(std::max<uint64_t>(frame_log_.frames() - last_frames_, 1));
  REXLOG_INFO(
      "[nhl-direct] per frame: draws={:.0f} skipped={:.0f} passes={:.1f} copies={:.1f} submissions={:.2f} gpu_ms={:.3f} gpu_wait_ms={:.3f} idle_ms={:.3f} present_wait_ms={:.3f} "
      "upload_kb={:.0f} textures={:.2f} indices={:.2f} watch_calls={:.1f} page_conflicts={:.2f}; in all: left_out={} read_backs={} pipelines={} late={} pending={} malformed={} shader_skipped={}",
      double(c.draws - last_.draws) / n, double(c.skipped - last_.skipped) / n, double(c.passes - last_.passes) / n, double(c.copies - last_.copies) / n,
      double(c.submissions - last_.submissions) / n, (c.gpu_seconds - last_.gpu_seconds) * 1000 / n, (c.waited - last_.waited) * 1000 / n, idle_ * 1000 / n, present_wait_ * 1000 / n,
      double(c.upload_bytes - last_.upload_bytes) / 1024 / n, double(c.texture_uploads - last_.texture_uploads) / n,
      double(c.index_conversions - last_.index_conversions) / n, double(watch_->calls - last_calls_) / n, double(c.page_conflicts - last_.page_conflicts) / n,
      c.left_out, c.read_backs, c.pipelines, c.late, renderer_->PendingPipelines(), reader_->malformed(), c.shader_skipped);
  last_ = c;
  idle_ = present_wait_ = 0;
  csv_idle_ = csv_present_wait_ = 0;
  last_frames_ = frame_log_.frames();
  last_calls_ = watch_->calls;
  for (const std::string& line : renderer_->TakePipelineLog()) REXLOG_INFO("[nhl-direct] {}", line);
  for (const auto& [text, count] : renderer_->problems()) {
    uint32_t& before = reported_[text];
    if (!before) REXLOG_WARN("[nhl-direct] {} ({} times)", text, count);
    before = count;
  }
}

bool Supported(const rex::ui::vulkan::VulkanDevice& device) {
  const auto& functions = device.vulkan_instance()->functions();
  const auto get = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(functions.vkGetInstanceProcAddr(device.vulkan_instance()->instance(), "vkGetPhysicalDeviceFeatures2"));
  if (!get || device.properties().apiVersion < VK_API_VERSION_1_3 || !device.properties().dynamicRendering) return false;
  VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &v12};
  get(device.physical_device(), &features);
  // Switched on by tools/sdk/rexglue-vk-texture-table.patch.
  return v12.runtimeDescriptorArray && v12.descriptorBindingPartiallyBound && v12.descriptorBindingSampledImageUpdateAfterBind &&
         v12.descriptorBindingUpdateUnusedWhilePending && v12.samplerMirrorClampToEdge && features.features.samplerAnisotropy &&
         features.features.textureCompressionBC && features.features.shaderSampledImageArrayDynamicIndexing;
}

}  // namespace

std::unique_ptr<rex::graphics::CommandProcessor> CreateDirectCommandProcessor(rex::graphics::GraphicsSystem* graphics, rex::system::KernelState* kernel) {
  const char* wanted = std::getenv("NHL_DIRECT_RENDERER");
  if (wanted && *wanted ? *wanted != '1' : !nhl::LoadDirectRenderer()) return nullptr;
  g_from_settings = !(wanted && *wanted);
  const auto* provider = static_cast<const rex::ui::vulkan::VulkanProvider*>(graphics->provider());
  if (!provider || !provider->vulkan_device() || !Supported(*provider->vulkan_device())) {
    Failed("this graphics card or driver lacks something the direct renderer needs, using the normal renderer");
    return nullptr;
  }
  if (g_from_settings) {
    std::error_code ignored;
    if (std::filesystem::exists(StartingFile(), ignored)) {
      Failed("the game died last time before this renderer had shown its first pictures, using the normal renderer from now on");
      return nullptr;
    }
    std::filesystem::create_directories(ShaderFolder(), ignored);
    std::ofstream(StartingFile()) << "1";
  }
  auto processor = std::make_unique<DirectCommandProcessor>(graphics, kernel, provider->vulkan_device());
  if (processor->Start()) return processor;
  Failed("could not start, using the normal renderer");
  return nullptr;
}

}  // namespace nhl::graphics
