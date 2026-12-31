#pragma once
#import <Metal/Metal.h>
#include "known_pipelines.h"
#include "shader_converter.h"
#include <chrono>
#include <map>
#include <tuple>

namespace nhl::direct::metal4 {

struct Stage {
  id<MTLLibrary> library;
  ConvertedShader layout;
};

struct Pipeline {
  id<MTLRenderPipelineState> state;
  const Stage *vertex, *pixel;
  id<MTLRenderPipelineState> opaque = nil;
};

// One owner per device and render scale. Called on the preparation thread.
class Pipelines {
 public:
  Pipelines(id<MTLDevice> device, float scale);
  const Pipeline& Prepare(const KnownPipeline& key, const KnownPipelines& programs, bool warm = true);
  const Pipeline& PrepareDraw(KnownPipeline& key, const KnownPipelines& programs);
  size_t size() const { return pipelines_.size(); }
  std::chrono::steady_clock::duration compile_time{};
  size_t stages() const { return shaders_.size(); }

  id<MTLLibrary> Library(NSString* source);
  id<MTL4Compiler> compiler() const { return compiler_; }

 private:
  id<MTLRenderPipelineState> Link(const KnownPipeline& key, id<MTLLibrary> vertex, id<MTLLibrary> pixel);
  const Stage& Get(const ShaderCode& code, const ConvertOptions& options);
  struct Hash {
    size_t operator()(const KnownPipeline& key) const noexcept;
  };
  id<MTL4Compiler> compiler_;
  float scale_;
  using StageKey = std::tuple<uint64_t, ShaderStage, int, uint32_t, uint32_t, uint32_t, bool>;
  std::map<StageKey, Stage> shaders_;
  std::unordered_map<KnownPipeline, Pipeline, Hash> pipelines_;
  // Incoming draw keys have no vertex output mask yet. It is determined by
  // the pixel stage, so cache that mapping once per distinct draw state.
  std::unordered_map<KnownPipeline, const Pipeline*, Hash> draws_;
};
}  // namespace nhl::direct::metal4
