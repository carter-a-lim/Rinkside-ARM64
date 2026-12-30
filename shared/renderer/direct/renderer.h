// Draws what the command reader reads, with Vulkan 1.3. See documentation/renderer-direct.md.
#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "command_reader.h"
#include "shader_converter.h"
#include "texture.h"

namespace nhl::direct {

struct RendererDevice {
  PFN_vkGetInstanceProcAddr functions;
  VkInstance instance;
  VkPhysicalDevice physical;
  VkDevice device;
  uint32_t queue_family;
  // Submits to a queue of that family. Whoever owns the queue may have to lock it first.
  std::function<VkResult(const VkSubmitInfo&, VkFence)> submit;
  bool no_fast_memory = false;  // For tests: as if no memory of the card could be written to directly.
};

// What the renderer needs to know from, and tell, the running game. All optional: a recording has none of it.
struct RendererHost {
  // Called before a range of guest memory is read, or (copy) when a picture the GPU made takes its place. From then on
  // MemoryWritten has to be called for changes to it; for a copy only when its own pages are written.
  std::function<void(uint32_t address, uint32_t size, bool copy)> watch;
  // Whether the CPU reads a picture the GPU just copied to this address.
  std::function<bool(uint32_t address, uint32_t size)> cpu_reads;
};

// GLSL to SPIR-V. Empty on failure. Called from several threads.
using ShaderCompiler = std::function<std::vector<uint32_t>(const std::string& glsl, bool pixel, std::string& error)>;

struct RendererSettings {
  int anisotropy = 5;  // For textures with mips: 0 off, 1 to 5 for 1x to 16x, -1 as the game asks.
  // Off: draws are left out until their shaders are compiled on another thread.
  bool wait_for_shaders = true;
  // Host pixels per console pixel in each direction, in halves: 2 is 720p, 3 is 1080p, 4 is 1440p, 6 is 4K. Set before
  // the first draw.
  uint32_t scale_halves = 2;
  bool soft_shadows = false;  // Blends neighbouring depths of shadow maps where the game asks for single values.
  bool time_passes = false;  // Fills pass_seconds().
};

class Renderer : public CommandReader::Sink {
 public:
  RendererSettings settings;
  struct Counts {
    uint64_t shader_skipped = 0;  // Draws left out by NHL_DIRECT_SKIP_SHADER.
    double waited = 0;  // Seconds spent waiting for the GPU.
    double gpu_seconds = 0;  // From the start to the end of each submission, a few frames late.
    double image_seconds = 0, upload_seconds = 0, convert_seconds = 0, texture_seconds = 0, draw_seconds = 0, submit_seconds = 0;  // Main-thread time in images, texture uploads, shader conversion, texture lookup, draws and submission.
    uint64_t draws = 0, skipped = 0, left_out = 0, page_conflicts = 0, read_backs = 0, submissions = 0, passes = 0, copies = 0, pipelines = 0, texture_uploads = 0, upload_bytes = 0,
             parameter_bytes = 0, index_conversions = 0, frames = 0, merged = 0;
  };

  // `pipelines` is what SavePipelines returned earlier, to compile less.
  Renderer(const RendererDevice& device, ShaderCompiler compiler, RendererHost host = {}, const std::vector<uint8_t>& pipelines = {});
  ~Renderer() override;
  bool ok() const { return ok_; }

  void Draw(const CommandReader& state, const DrawCommand& draw) override;
  void Swap(uint32_t address, uint32_t width, uint32_t height) override;
  // Guest memory changed. Everything counts as changed at the start.
  void MemoryWritten(uint32_t address, uint32_t size);
  // Call before new commands are read: the game may have written to memory that is not watched.
  void NewCommands() { ++round_, round_version_ = ++version_; }

  // Draws the last shown picture into an image of the host, which is then ready for sampling in pixel shaders. Belongs to
  // the frame Submit sends. `used` tells whether the image has been drawn to before.
  void Present(VkImage image, VkImageView view, VkFormat format, uint32_t width, uint32_t height, bool used,
               const std::array<uint32_t, 256>& gamma);
  // Hands the recorded work to the GPU. Swap does it too, after this callback.
  void Submit();
  std::function<void()> before_submit;

  std::vector<uint8_t> SavePipelines() const;
  size_t PendingPipelines() const { return pending_.load(); }

  // Every pipeline recipe the renderer has built, as text: the guest shader code and options plus the pipeline state,
  // enough to build the same pipelines again before their first draw on the next launch.
  std::string SavePipelineManifest() const;
  bool PipelineManifestDirty() const { return manifest_dirty_; }
  void ClearPipelineManifestDirty() { manifest_dirty_ = false; }
  // Queues every pipeline of a manifest from SavePipelineManifest to be built on the worker threads.
  size_t PrewarmPipelines(const std::string& manifest);

  // Waits for the GPU and returns a picture as RGBA: the last one shown, or the one copied to an address.
  // Depth comes back as grey.
  bool ReadPicture(std::vector<uint32_t>& rgba, uint32_t& width, uint32_t& height, uint32_t address = 0);
  std::vector<uint32_t> CopiedAddresses() const;

  // Things the renderer cannot do (yet) that the game asked for, with how often.
  const std::map<std::string, uint32_t>& problems() const { return problems_; }
  const Counts& counts() const { return counts_; }
  // GPU time of each kind of pass and copy, by description, and how many there were.
  const std::map<std::string, std::pair<double, uint32_t>>& pass_seconds() const { return pass_seconds_; }
  // The passes of the frame being built, in order (the same text Mark() writes into the timestamp marks).
  const std::vector<std::string>& pass_trace() const { return trace_; }
  // The last draws issued and the pipelines made, for the device-lost report.
  const std::deque<std::string>& draw_trace() const { return draws_; }
  const std::deque<std::string>& pipeline_trace() const { return new_pipelines_; }
  // What the GPU wrote into the marker ring, the last marker then those before it (device-lost report).
  std::vector<std::string> GpuMarkers() const;
  // With NHL_DIRECT_PIPELINE_LOG: the pipelines each frame drew with, one line per frame.
  std::deque<std::string> TakePipelineLog();

 private:
  static constexpr uint32_t kFrames = 3, kPageBits = 12, kPages = kMemorySize >> kPageBits, kTableSize = 16384;

  struct Memory {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t* data = nullptr;
    VkDeviceSize size = 0;
  };
  struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint32_t slab = ~0u;  // Index into image_slabs_, or ~0u when memory is its own allocation.
    VkDeviceSize slab_offset = 0, slab_size = 0;
    VkImageView view = VK_NULL_HANDLE;  // Attachments only.
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    uint32_t width = 0, height = 0;  // In console pixels for what the console draws; see RendererSettings::scale_halves.
    uint64_t id = 0;  // Unlike handles, never used again.
  };
  // Memory filled front to back during a frame.
  struct Ring {
    std::vector<Memory> blocks;
    size_t block = 0;
    VkDeviceSize used = 0;
  };
  struct Frame {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer uploads = VK_NULL_HANDLE, commands = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    bool submitted = false;
    Ring parameters, staging;
    std::vector<VkDescriptorSet> sets;  // One per parameter block.
    VkDescriptorPool small_pool = VK_NULL_HANDLE;  // For copies and presenting.
    VkQueryPool times = VK_NULL_HANDLE;  // Start, end, then one for each entry of marks.
    std::vector<std::string> marks;
    std::vector<Image> dead_images;
    std::vector<VkImageView> dead_views;
  };
  struct Slice {
    uint8_t* data;
    VkBuffer buffer;
    VkDeviceSize offset;
    size_t block;
  };
  struct TargetKey {
    uint32_t base, pitch, samples;
    bool depth;
    auto operator<=>(const TargetKey&) const = default;
  };
  struct Target {
    TargetKey key;
    Image image;
  };
  struct Clear {
    uint32_t base, pitch;  // Pitch and rectangle in samples.
    bool depth;
    uint32_t left, top, right, bottom;
    float color[4];
    float z;
    uint32_t stencil, aspects;
  };
  // A picture the GPU copied out of a target, by guest address.
  struct Copy {
    Image image;
    uint32_t pitch = 0;
    bool depth = false, swapped = false;
    uint64_t frame = 0, version = 0, watched = 0;
    bool is_watched = false;
  };
  struct Texture {
    TextureDescription description;
    Image image;
    uint64_t version = 0;
    uint64_t checked = ~0ull;
    uint64_t contents = 0;    // Hash of the guest memory it was made from, 0 when not known.
    // Uses in a row that found other contents. From kAlwaysChanges on it is not watched but uploaded in every frame that
    // uses it, with a look back now and then.
    uint32_t changes = 0;
    static constexpr uint32_t kAlwaysChanges = 16;
  };
  // A texture constant with the filters one shader wants.
  struct Binding {
    std::array<uint32_t, 7> key;
    TextureKind kind;
    TextureParameters parameters;
    uint32_t index = 0;
    uint64_t checked = ~0ull;
    uint64_t bound = 0;
    uint32_t filtering = 0;  // The settings its sampler was made with.
    VkImageView view = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
  };
  struct Shader {
    ShaderCode code;
    ConvertOptions options;
    ConvertedShader converted;
    uint32_t id = 0;
    std::once_flag compiled;  // On whichever thread needs it first.
    VkShaderModule module = VK_NULL_HANDLE;
    std::string error;
  };
  struct Pipeline {
    enum State { kQueued, kReady, kFailed };
    std::atomic<int> state{kQueued};
    VkPipeline handle = VK_NULL_HANDLE;
  };
  struct Indices {
    VkBuffer buffer;
    VkDeviceSize offset;
    uint64_t version, checked;
    uint32_t max_index = 0;
  };
  struct KeyHash {
    template <typename T, size_t N>
    size_t operator()(const std::array<T, N>& key) const {
      return size_t(HashWords(reinterpret_cast<const uint32_t*>(key.data()), sizeof(key) / 4));
    }
  };

  void Problem(const std::string& what) { ++problems_[what]; }
  std::string RangeWhere(const std::array<uint32_t, 6>& pipe_key, const ShaderCode* vertex_code, const ShaderCode* pixel_code) const;
  bool Check(VkResult result, const char* what);

  uint32_t MemoryType(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid = 0) const;
  Memory MakeBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool host, bool fast);
  Image MakeImage(VkFormat format, uint32_t width, uint32_t height, uint32_t depth, uint32_t layers, uint32_t levels,
                  uint32_t samples, VkImageUsageFlags usage, bool is_3d, bool cube);
  VkImageView MakeView(const Image& image, VkImageViewType type, VkImageAspectFlags aspect, VkComponentMapping swizzle);
  void Destroy(Image& image);
  Slice Take(Ring& ring, VkDeviceSize size, VkDeviceSize alignment, bool parameters);
  void Barrier(VkCommandBuffer commands, Image& image, VkImageLayout to);

  void BeginFrame();
  VkResult WaitFence(VkFence fence);
  void WaitForGpu();
  void DropUnused();
  // Console pixels to ours. Edges that meet still meet.
  int32_t Px(int32_t v) const { return v * int32_t(settings.scale_halves) >> 1; }
  float Scale() const { return float(settings.scale_halves) * 0.5f; }
  VkRect2D PxRect(int32_t left, int32_t top, int32_t right, int32_t bottom) const {
    return {{Px(left), Px(top)}, {uint32_t(Px(right) - Px(left)), uint32_t(Px(bottom) - Px(top))}};
  }
  Image MakeScaled(VkFormat format, uint32_t width, uint32_t height, uint32_t samples, VkImageUsageFlags usage);
  void SetTable(uint32_t kind, uint32_t index, VkSampler sampler, VkImageView view);

  void UseMemory(uint32_t address, uint32_t size);
  uint64_t Version(uint32_t address, uint32_t size) const;

  bool RecordClear(const CommandReader& state);
  void CopyOut(const CommandReader& state);
  Target& GetTarget(const TargetKey& key, uint32_t height);
  void BeginPass(const TargetKey* color, const TargetKey* depth, uint32_t height);
  void EndPass();
  void ApplyClears();

  // A pipeline that draws one triangle over the target: a texture at binding 0, values at binding 1, an offset pushed.
  VkPipeline MakeFullScreen(const std::string& pixel, VkFormat format, VkColorComponentFlags mask);
  VkDescriptorSet TakeSmallSet(VkImageView view, VkImageLayout layout, const Slice* values, uint32_t bytes);
  void WriteBack(Copy& copy, uint32_t address, uint32_t left, uint32_t top, uint32_t width, uint32_t height, uint32_t endian);

  Shader* GetShader(const ShaderCode& code, const ConvertOptions& options);
  VkShaderModule Compile(Shader& shader);
  VkPipeline GetPipeline(const std::array<uint32_t, 6>& key, Shader* vertex, Shader* pixel, VkFormat depth_format, bool prewarm = false);
  void RecordPipeline(const std::array<uint32_t, 6>& key, const Shader* vertex, const Shader* pixel, VkFormat depth_format);
  VkPipeline MakePipeline(const std::array<uint32_t, 6>& key, Shader* vertex, Shader* pixel, VkFormat depth_format);
  void Work();
  Binding& GetBinding(const uint32_t* fetch, const TextureUse& use);
  void Refresh(Binding& binding);
  Texture* GetTexture(const uint32_t* fetch, const TextureDescription& description);
  void Upload(Texture& texture);
  VkSampler GetSampler(const uint32_t* fetch, uint32_t filters);
  bool GetIndices(const CommandReader& state, const DrawCommand& draw, Indices& out);

  RendererDevice device_;
  ShaderCompiler compiler_;
  RendererHost host_;
  bool ok_ = false;
  bool range_check_ = false;  // Check every guest range a draw or copy names (NHL_DIRECT_RANGE_CHECK=1 turns it on).
  bool diag_ = false;  // Record the last draws and each pass's last pipeline for the lost-device report (NHL_DIRECT_DIAG=1).
  VkPhysicalDeviceMemoryProperties memory_types_;
  VkPhysicalDeviceLimits limits_;
  std::map<std::string, uint32_t> problems_;
  Counts counts_;
  const uint8_t* guest_ = nullptr;

  Frame frames_[kFrames];
  uint64_t frame_ = 0;
  Frame* now_ = nullptr;  // Null between frames.

  // Copy of guest memory on the GPU.
  Memory gpu_guest_;
  std::vector<uint64_t> page_version_;
  // 0 our copy is right, 1 written since, 2 written nearly every frame. The last kind is not watched, since each caught
  // write is slow, but copied again whenever new commands arrive.
  std::vector<uint8_t> page_stale_;
  std::vector<uint8_t> page_heat_;     // Frames in a row that had to copy it.
  std::vector<uint64_t> page_round_;   // For kind 2: `round_` of the last copy.
  uint64_t round_ = 1, round_version_ = 1;
  std::vector<uint64_t> page_frame_;
  std::vector<uint8_t*> page_staging_;
  std::vector<VkBufferCopy> page_copies_;
  std::vector<std::pair<VkBuffer, size_t>> page_copy_groups_;
  uint64_t version_ = 1;

  VkDescriptorSetLayout parameter_layout_ = VK_NULL_HANDLE, table_layout_ = VK_NULL_HANDLE, copy_layout_ = VK_NULL_HANDLE;
  VkDescriptorPool parameter_pool_ = VK_NULL_HANDLE, table_pool_ = VK_NULL_HANDLE;
  VkDescriptorSet table_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_ = VK_NULL_HANDLE, copy_pipeline_layout_ = VK_NULL_HANDLE;
  VkPipelineCache pipeline_cache_ = VK_NULL_HANDLE;
  std::map<uint32_t, VkPipeline> depth_copies_;  // By sample count.
  VkPipeline present_pipeline_ = VK_NULL_HANDLE;
  bool depth_blends_ = false;  // Whether the card can blend 32-bit float textures.
  float timestamp_period_ = 1;
  static constexpr uint32_t kMarks = 510, kDrawRecords = 8, kPipelineRecords = 8;
  std::map<std::string, std::pair<double, uint32_t>> pass_seconds_;
  std::vector<std::string> trace_;  // Every pass of the frame, always kept (NHL_DIRECT_SKIP_PASS reads its index).
  bool skipping_ = false;
  void GpuMarker(const std::string& text);
  bool pipeline_log_on_ = false;
  std::vector<std::array<uint32_t, 6>> frame_pipes_;
  std::deque<std::string> pipeline_log_;
  static constexpr uint32_t kGpuMarkers = 8192;
  Memory markers_;                    // Host-visible ring: one number per pass, written by the GPU itself.
  uint32_t marker_seq_ = 0;
  uint32_t pass_draws_ = 0;
  std::string pass_pipeline_;
  std::vector<std::string> marker_text_;  // By slot, what the number written there means.
  std::deque<std::string> draws_;          // The last kDrawRecords draws of the frame in flight.
  std::deque<std::string> new_pipelines_;  // The pipelines made recently, with the pass that asked for them.
  void Mark(const char* what, const TargetKey* key, uint32_t height);

  std::map<TargetKey, std::unique_ptr<Target>> targets_;
  std::map<std::pair<uint32_t, bool>, TargetKey> last_writer_;  // By base and kind.
  std::vector<Clear> clears_;
  std::unordered_map<uint32_t, std::unique_ptr<Copy>> copies_;
  Target* pass_color_ = nullptr;
  Target* pass_depth_ = nullptr;
  bool in_pass_ = false;

  std::unordered_map<std::array<uint64_t, 2>, std::unique_ptr<Shader>, KeyHash> shaders_;
  std::unordered_map<std::array<uint32_t, 6>, std::unique_ptr<Pipeline>, KeyHash> pipelines_;
  struct SavedShader {
    ShaderCode code;
    ConvertOptions options;
  };
  struct SavedPipeline {
    std::array<uint32_t, 4> state;
    VkFormat depth_format;
    int vertex_shader, pixel_shader;
  };
  std::vector<SavedShader> saved_shaders_;
  std::unordered_map<std::array<uint64_t, 2>, int, KeyHash> saved_shader_ids_;
  std::unordered_set<std::string> saved_pipeline_keys_;
  std::vector<SavedPipeline> saved_pipelines_;
  bool manifest_dirty_ = false;
  struct ImageSlab {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    uint32_t memory_type = 0;
    std::map<VkDeviceSize, VkDeviceSize> free;  // Offset -> size.
  };
  std::vector<ImageSlab> image_slabs_;
  void FreeImageMemory(Image& image);
  std::vector<std::thread> workers_;
  std::mutex work_mutex_;
  std::condition_variable work_ready_, work_done_;
  std::deque<std::function<void()>> work_;
  bool stopping_ = false;
  std::atomic<uint32_t> pending_{0};
  std::unordered_map<std::array<uint32_t, 6>, std::unique_ptr<Texture>, KeyHash> textures_;
  std::unordered_map<std::array<uint32_t, 7>, std::unique_ptr<Binding>, KeyHash> bindings_;
  Binding* recent_bindings_[64] = {};  // By texture constant: mostly the same as for the last draw.
  std::unordered_map<uint64_t, VkSampler> samplers_;
  std::unordered_map<std::array<uint32_t, 4>, Indices, KeyHash> indices_;
  Memory index_heap_;
  VkDeviceSize index_used_ = 0;
  Memory quads_;
  uint32_t table_used_[3] = {};
  Image blank_[3];
  std::deque<std::pair<uint64_t, uint32_t>> table_free_[3];  // Frame given back, slot.
  uint64_t image_ids_ = 0;
  uint64_t copy_generation_ = 0;

  // What the command buffer has bound.
  struct Bound {
    VkPipeline pipeline = VK_NULL_HANDLE;
    std::array<uint32_t, 12> state;
    std::array<float, 6> viewport;
    VkBuffer index_buffer = VK_NULL_HANDLE;
    VkDeviceSize index_offset = 0;
    VkIndexType index_type = VK_INDEX_TYPE_UINT16;
    bool valid = false;
  } bound_;

  Copy* shown_ = nullptr;
};

}  // namespace nhl::direct
