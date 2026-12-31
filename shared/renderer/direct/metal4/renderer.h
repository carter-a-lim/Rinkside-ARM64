#pragma once
#include "pipeline.h"

namespace nhl::direct::metal4 {

// Offscreen, single-sample color passes. The owner supplies a shared guest
// buffer. Keep vertex data stable until Drain(). Texture data is copied at Draw().
class Renderer final : public CommandReader::Sink {
 public:
  Renderer(id<MTLDevice> device, Pipelines& cache, const KnownPipelines& known, id<MTLBuffer> memory);
  void Begin(id<MTLTexture> target, MTLClearColor clear);
  void Draw(const CommandReader& state, const DrawCommand& draw) override;
  void Swap(uint32_t address, uint32_t width, uint32_t height) override;
  void Drain();

 private:
  struct Frame {
    id<MTL4CommandAllocator> allocator;
    id<MTLResidencySet> residency;
    id<MTLBuffer> parameters;
    id<MTLTexture> target;
    std::vector<id<MTLSamplerState>> samplers;
    size_t used = 0;
    uint64_t completion = 0;
  };
  Pipelines& cache_;
  const KnownPipelines& known_;
  id<MTLBuffer> memory_;
  id<MTL4CommandQueue> queue_;
  id<MTL4CommandBuffer> commands_;
  id<MTL4RenderCommandEncoder> encoder_;
  id<MTL4ArgumentTable> bindings_;
  id<MTLSharedEvent> event_;
  std::array<Frame, 3> frames_{};
  uint64_t submitted_ = 0;
  TextureParameters Upload(Frame& frame, const TextureUse& use, size_t slot, const uint32_t* fetch);
  void Wait(uint64_t value);
};
}  // namespace nhl::direct::metal4
