#pragma once
#import <Metal/Metal.h>
#include "pipeline.h"
#include "guest_geometry.h"
#include <chrono>
#include <functional>
#include <cstdlib>
#include <unordered_set>

namespace nhl::direct::metal4 {

// One instance on the guest GPU worker. All encoder accesses are serialized.
class Live final : public CommandReader::Sink {
 public:
  explicit Live(uint32_t outputHeight);
  ~Live();
  void Warm(const std::filesystem::path& dir);
  void Prepare(const KnownPipelines& inventory);
  void Draw(const CommandReader& state, const DrawCommand& draw) override;
  void DrawWithShaders(const CommandReader& state, const DrawCommand& draw, const ShaderCode* vs, const ShaderCode* ps);
  void Swap(uint32_t address, uint32_t width, uint32_t height) override;
  void MemoryWritten(uint32_t address, uint32_t length);
  void Present(id<MTLCommandQueue> presenter, id<MTLTexture> output, const std::array<uint32_t, 256>& gamma);
  void Finish();
  std::function<void(uint32_t, uint32_t)> watch;
  std::function<void()> present;
  struct {
    uint64_t pipelineUs{}, waitUs{};
    uint64_t frames{}, draws{}, errors{}, uploads{}, reads{}, copies{}, inlineResolves{}, tileResolves{}, opaqueDraws{};
  } counts;
  // Scale endpoints, then subtract, so adjacent odd rectangles share an edge.
  uint32_t Pixels(uint32_t value) const { return (value * scaleHalves_ + 1) / 2; }

 private:
  const uint32_t scaleHalves_;
  const float scale;
  using Image = id<MTLTexture>;
  using State = id<MTLRenderPipelineState>;
  using Sampler = id<MTLSamplerState>;
  struct Picture {
    Image image;
    uint32_t width{}, height{};
    bool swapped{}, depth{};
    uint64_t version{}, frame{};
    std::unordered_map<uint32_t, Image> views;
  };
  struct Texture {
    Image image, spare;
    uint64_t lastUse{}, spareUse{};
    uint64_t version{}, checked{}, frame{}, contents{};
    std::chrono::steady_clock::time_point idleSince{};
  };
  struct Clear {
    uint32_t base, pitch, flags;
    Rect area;
    float z;
    uint32_t stencil;
    std::array<float, 4> color;
  };
  using Target = std::tuple<uint32_t, uint32_t, uint32_t, bool>;
  id<MTLDevice> device_;
  Pipelines cache_;
  KnownPipelines known_;
  std::filesystem::path learned_;
  size_t initialPipelines_ = 0;
  id<MTL4CommandQueue> queue_;
  id<MTL4CommandBuffer> commands_;
  // Keep per-frame CPU writes separate until the GPU has consumed them.
  struct Frame {
    id<MTL4CommandAllocator> allocator;
    id<MTLResidencySet> resources;
    id<MTLBuffer> memory, params;
    std::vector<uint64_t> vertices;
    std::vector<id<MTLResource>> keep;
    uint64_t submitted = 0;
  };
  Frame frames_[2]{};
  Frame* frame_ = &frames_[0];
  void Submit();
  void CommitBatch();
  void SceneResolved();
  std::chrono::steady_clock::time_point sceneReady_{};
  bool overlapScene_ = false;
  void Wait(Frame& frame);
  id<MTLSharedEvent> event_;
  id<MTL4ArgumentTable> table_, vsTable_;
  id<MTL4RenderCommandEncoder> encoder_;
  id<MTLBuffer> quads_;
  id<MTLLibrary> effects_;
  id<MTLComputePipelineState> resolveTile_;
  std::map<Target, Image> targets_;
  std::vector<Clear> clears_;
  void QueueClear(Clear clear);
  std::map<std::pair<std::string, uint32_t>, State> effectsCache_;
  std::map<std::pair<uint32_t, uint32_t>, id<MTLDepthStencilState>> depthCache_;
  std::unordered_map<uint32_t, Picture> pictures_;
  std::map<std::array<uint32_t, 6>, Texture> textures_;
  std::unordered_map<uint64_t, Sampler> samplers_;
  Image blank_[3]{}, color_, depth_;
  // Single spare for a full-size MSAA pass. Partial and tiled copies keep
  // their original destinations and use the general resolve shader.
  Image spareColor_ = nil;
  bool canResolve_ = false;
  std::unordered_set<void*> fullCopies_;
  std::unordered_set<void*> resident_;
  std::vector<uint64_t> pages_, consumed_;
  struct Snapshot {
    uint64_t version;
    uint32_t address;
  };
  std::unordered_map<uint64_t, Snapshot> snapshots_;
  uint32_t snapshotEnd_ = kMemorySize;
  static constexpr size_t kSnapshotBytes = 64 << 20;
  std::vector<uint8_t> scratch_;
  std::vector<uint32_t> readback_;
  std::unordered_map<uint64_t, unsigned> readCount_;
  std::unordered_set<std::string> warnings_;
  uint64_t serial_ = 0, completed_ = 0, generation_ = 1;
  size_t used_ = 0;
  bool active_ = false;
  std::unordered_set<uint32_t> shadowTrace_;
  const bool trace_ = getenv("RINKSIDE_DIRECT_TIMES") != nullptr;
  struct {
    uint64_t waitUs{}, uploadUs{}, readUs{}, recoveredBytes{};
    unsigned recovered{}, refreshed{};
    unsigned passes{}, clears{}, discarded{}, reused{}, depthCopies{}, depthViews{}, uploadedDepth{}, depthEqual{};
  } traceCounts_;
  uint32_t shown_ = 0;
  uint8_t* guest_ = nullptr;
  void Begin();
  void EndPass(bool discardSamples = false);
  // Guest attachments can consume queued clears. Resolve destinations instead
  // preserve tiles from other copies unless the entire image is overwritten.
  void Pass(Image color, Image depth, const CommandReader* guest = nullptr, bool overwrite = false);
  std::unordered_set<void*> freshTargets_;
  void Keep(id<MTLResource> resource);
  size_t Allocate(size_t bytes);
  uint32_t* Bind(uint32_t index, size_t bytes);
  Image TargetFor(uint32_t base, uint32_t pitch, uint32_t samples, bool depth, uint32_t height);
  void ApplyClears(const CommandReader& state, uint32_t samples);
  void Copy(const CommandReader& state);
  void Encode(const CommandReader& state, const DrawCommand& draw, const ShaderCode* vs, const ShaderCode* ps);
  void Vertices(uint32_t* fetch);
  uint64_t Version(uint32_t address, uint32_t bytes) const;
  TextureParameters BindTexture(const TextureUse&, uint32_t slot, const uint32_t*, bool vertex);
  Image Upload(const TextureDescription& d, Image reusable);
  Sampler GetSampler(const TextureUse&, const uint32_t*, const TextureDescription&);
  State Effect(const char* name, uint32_t samples = 1);
  void Depth(uint32_t ctrl, uint32_t ref);
  void Warn(const std::string& text);
};
}  // namespace nhl::direct::metal4
