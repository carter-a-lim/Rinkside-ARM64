#include "pipeline.h"
#include <chrono>
#include "translate.h"
#include <bit>
#include <cstring>
#include <stdexcept>

namespace nhl::direct::metal4 {
namespace {
[[noreturn]] void Fail(NSError* error) {
  throw std::runtime_error(error ? error.localizedDescription.UTF8String : "Metal returned nil");
}

MTL4LibraryFunctionDescriptor* Function(id<MTLLibrary> library) {
  auto function = [MTL4LibraryFunctionDescriptor new];
  function.library = library;
  function.name = @"direct_main";
  return function;
}

// Guest mask uses bit 0 for red. Metal uses bit 3.
MTLColorWriteMask WriteMask(uint32_t bits) {
  return MTLColorWriteMask((bits & 1 ? MTLColorWriteMaskRed : 0) |
                           (bits & 2 ? MTLColorWriteMaskGreen : 0) |
                           (bits & 4 ? MTLColorWriteMaskBlue : 0) |
                           (bits & 8 ? MTLColorWriteMaskAlpha : 0));
}

void Blend(MTL4RenderPipelineColorAttachmentDescriptor* color, uint32_t control) {
  if (control == 0x00010001) return;
  static constexpr MTLBlendFactor factors[32] = {
      MTLBlendFactorZero, MTLBlendFactorOne, MTLBlendFactorZero, MTLBlendFactorZero,
      MTLBlendFactorSourceColor, MTLBlendFactorOneMinusSourceColor, MTLBlendFactorSourceAlpha,
      MTLBlendFactorOneMinusSourceAlpha, MTLBlendFactorDestinationColor, MTLBlendFactorOneMinusDestinationColor,
      MTLBlendFactorDestinationAlpha, MTLBlendFactorOneMinusDestinationAlpha, MTLBlendFactorBlendColor,
      MTLBlendFactorOneMinusBlendColor, MTLBlendFactorBlendAlpha, MTLBlendFactorOneMinusBlendAlpha,
      MTLBlendFactorSourceAlphaSaturated};
  static constexpr MTLBlendOperation ops[8] = {MTLBlendOperationAdd, MTLBlendOperationSubtract, MTLBlendOperationMin,
                                               MTLBlendOperationMax, MTLBlendOperationReverseSubtract};
  color.blendingState = MTL4BlendStateEnabled;
  color.sourceRGBBlendFactor = factors[control & 31];
  color.rgbBlendOperation = ops[(control >> 5) & 7];
  color.destinationRGBBlendFactor = factors[(control >> 8) & 31];
  color.sourceAlphaBlendFactor = factors[(control >> 16) & 31];
  color.alphaBlendOperation = ops[(control >> 21) & 7];
  color.destinationAlphaBlendFactor = factors[(control >> 24) & 31];
}
}  // namespace

size_t Pipelines::Hash::operator()(const KnownPipeline& key) const noexcept {
  const auto words = std::bit_cast<std::array<uint32_t, sizeof(key) / 4>>(key);
  return HashWords(words.data(), words.size());
}

Pipelines::Pipelines(id<MTLDevice> device, float scale) : scale_(scale) {
  if (![device supportsFamily:MTLGPUFamilyMetal4]) throw std::runtime_error("Metal 4 unavailable");
  NSError* error = nil;
  compiler_ = [device newCompilerWithDescriptor:[MTL4CompilerDescriptor new] error:&error];
  if (!compiler_) Fail(error);
}

id<MTLLibrary> Pipelines::Library(NSString* source) {
  auto desc = [MTL4LibraryDescriptor new];
  auto options = [MTLCompileOptions new];
  options.languageVersion = MTLLanguageVersion4_0;
  options.mathMode = MTLMathModeSafe;
  options.preserveInvariance = YES;
  desc.options = options;
  desc.source = source;
  NSError* error = nil;
  auto library = [compiler_ newLibraryWithDescriptor:desc error:&error];
  if (!library) Fail(error);
  return library;
}

const Stage& Pipelines::Get(const ShaderCode& code, const ConvertOptions& options) {
  StageKey key{code.hash, code.stage, options.pixel_position_register, options.extra_outputs,
               options.centroid_inputs, options.alpha_to_mask_samples, options.omit_alpha_test};
  if (auto hit = shaders_.find(key); hit != shaders_.end()) return hit->second;
  auto begin = std::chrono::steady_clock::now();
  auto program = Translate(code, options);
  auto library = Library([NSString stringWithUTF8String:program.msl.c_str()]);
  compile_time += std::chrono::steady_clock::now() - begin;
  std::string{}.swap(program.layout.glsl);
  return shaders_.emplace(key, Stage{library, std::move(program.layout)}).first->second;
}

id<MTLRenderPipelineState> Pipelines::Link(const KnownPipeline& key, id<MTLLibrary> vertex, id<MTLLibrary> pixel) {
  auto desc = [MTL4RenderPipelineDescriptor new];
  desc.vertexFunctionDescriptor = Function(vertex);
  if (pixel) desc.fragmentFunctionDescriptor = Function(pixel);
  desc.rasterSampleCount = key.samples;
  desc.inputPrimitiveTopology = key.line ? MTLPrimitiveTopologyClassLine : MTLPrimitiveTopologyClassTriangle;
  if (key.targets & 32) {
    auto color = desc.colorAttachments[0];
    color.pixelFormat = MTLPixelFormatRGBA8Unorm;
    color.writeMask = WriteMask(key.targets);
    Blend(color, key.blend);
  }
  NSError* error = nil;
  auto state = [compiler_ newRenderPipelineStateWithDescriptor:desc compilerTaskOptions:nil error:&error];
  if (!state) Fail(error);
  return state;
}

const Pipeline& Pipelines::PrepareDraw(KnownPipeline& key, const KnownPipelines& programs) {
  key.extra_outputs = 0;
  if (auto hit = draws_.find(key); hit != draws_.end()) {
    const auto& pipeline = *hit->second;
    if (pipeline.pixel) key.extra_outputs = pipeline.pixel->layout.inputs;
    return pipeline;
  }
  const auto draw = key;
  ConvertOptions ps;
  ps.scale = scale_;
  ps.pixel_position_register = key.pixel_position_register;
  ps.centroid_inputs = key.centroid_inputs;
  ps.alpha_to_mask_samples = key.alpha_to_mask_samples;
  if (key.pixel) key.extra_outputs = Get(programs.shaders.at(key.pixel), ps).layout.inputs;
  const auto& pipeline = Prepare(key, programs, false);
  draws_.emplace(draw, &pipeline);
  return pipeline;
}

const Pipeline& Pipelines::Prepare(const KnownPipeline& key, const KnownPipelines& programs, bool warm) {
  if (auto hit = pipelines_.find(key); hit != pipelines_.end()) return hit->second;
  ConvertOptions vs, ps;
  vs.scale = ps.scale = scale_;
  vs.extra_outputs = key.extra_outputs;
  ps.pixel_position_register = key.pixel_position_register;
  ps.centroid_inputs = key.centroid_inputs;
  ps.alpha_to_mask_samples = key.alpha_to_mask_samples;
  const auto& vertex = Get(programs.shaders.at(key.vertex), vs);
  const auto* pixel = key.pixel ? &Get(programs.shaders.at(key.pixel), ps) : nullptr;
  const auto begin = std::chrono::steady_clock::now();
  auto state = Link(key, vertex.library, pixel ? pixel->library : nil);
  compile_time += std::chrono::steady_clock::now() - begin;
  auto& pipeline = pipelines_.emplace(key, Pipeline{state, &vertex, pixel}).first->second;
  // A dynamic 'discard' prevents the GPU from rejecting hidden fragments
  // before running the pixel shader. Specialize opaque MSAA geometry only.
  // Never compile an extra variant on a mid-game cache miss.
  if (warm && pixel && key.samples > 1 && key.blend == 0x10001 && (key.targets & 7) &&
      !key.alpha_to_mask_samples && !pixel->layout.can_discard && !pixel->layout.writes_depth) {
    ps.omit_alpha_test = true;
    const auto& opaque = Get(programs.shaders.at(key.pixel), ps);
    pipeline.opaque = Link(key, vertex.library, opaque.library);
  }
  return pipeline;
}
}  // namespace nhl::direct::metal4
