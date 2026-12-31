#include "renderer.h"
#include "texture.h"
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace nhl::direct::metal4 {
namespace {
void Require(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}
}  // namespace

Renderer::Renderer(id<MTLDevice> device, Pipelines& cache, const KnownPipelines& known, id<MTLBuffer> memory)
    : cache_(cache), known_(known), memory_(memory) {
  queue_ = [device newMTL4CommandQueue];
  commands_ = [device newCommandBuffer];
  event_ = [device newSharedEvent];
  auto desc = [MTL4ArgumentTableDescriptor new];
  desc.maxBufferBindCount = 5;
  desc.maxSamplerStateBindCount = 16;
  desc.maxTextureBindCount = 16;
  bindings_ = [device newArgumentTableWithDescriptor:desc error:nil];
  Require(queue_ && commands_ && event_ && bindings_ && memory_.contents, "Metal 4 queue or shared storage unavailable");
  for (auto& frame : frames_) {
    frame.allocator = [device newCommandAllocator];
    frame.residency = [device newResidencySetWithDescriptor:[MTLResidencySetDescriptor new] error:nil];
    frame.parameters = [device newBufferWithLength:1024 * 1024 options:MTLResourceStorageModeShared];
    Require(frame.allocator && frame.residency && frame.parameters, "Metal 4 frame allocation failed");
  }
}

void Renderer::Wait(uint64_t value) {
  if (value && event_.signaledValue < value)
    Require([event_ waitUntilSignaledValue:value timeoutMS:10000], "GPU completion timeout");
}

void Renderer::Begin(id<MTLTexture> target, MTLClearColor clear) {
  Require(!encoder_ && target.pixelFormat == MTLPixelFormatRGBA8Unorm && target.sampleCount == 1,
          "expected one RGBA8 color target");
  auto& frame = frames_[submitted_ % frames_.size()];
  Wait(frame.completion);
  [frame.allocator reset];
  frame.used = 0;
  frame.samplers.clear();
  [frame.residency removeAllAllocations];
  [frame.residency addAllocation:memory_];
  [frame.residency addAllocation:frame.parameters];
  frame.target = target;
  [frame.residency addAllocation:target];
  [commands_ beginCommandBufferWithAllocator:frame.allocator];
  [commands_ useResidencySet:frame.residency];
  auto pass = [MTL4RenderPassDescriptor new];
  pass.renderTargetWidth = target.width;
  pass.renderTargetHeight = target.height;
  auto color = pass.colorAttachments[0];
  color.texture = target;
  color.loadAction = MTLLoadActionClear;
  color.clearColor = clear;
  color.storeAction = MTLStoreActionStore;
  encoder_ = [commands_ renderCommandEncoderWithDescriptor:pass];
  Require(encoder_ != nil, "cannot create Metal 4 render encoder");
}

// Snapshot the guest image for this draw. The CPU can reuse the same guest
// address for different equipment, so do not cache textures by address alone.
TextureParameters Renderer::Upload(Frame& frame, const TextureUse& use, size_t slot, const uint32_t* fetch) {
  uint32_t words[6];
  std::memcpy(words, fetch, sizeof(words));
  TextureDescription d;
  TextureLevel level;
  Require(use.kind == TextureKind::k2D && d.Decode(words) && d.shape == TextureShape::k2D &&
          d.format == 6 && d.swizzle == 0x688 && d.layers == 1 && !d.last_level &&
          !d.packed_mips && d.pitch >= d.width && GetTextureLevel(d, 0, level),
          "expected single-level RGBA8 texture");
  Require(uint64_t(level.address) + level.layer_bytes <= memory_.length, "guest texture out of range");
  std::vector<uint8_t> rgba(UnpackedBytes(d, level));
  Require(UnpackTexture(d, level, 0, static_cast<const uint8_t*>(memory_.contents), rgba.data()),
          "cannot unpack guest texture");
  auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                               width:d.width height:d.height mipmapped:NO];
  desc.usage = MTLTextureUsageShaderRead;
  desc.storageMode = MTLStorageModeShared;
  auto texture = [memory_.device newTextureWithDescriptor:desc];
  Require(texture != nil, "texture allocation failed");
  [texture replaceRegion:MTLRegionMake2D(0, 0, d.width, d.height) mipmapLevel:0
               withBytes:rgba.data() bytesPerRow:d.width * 4];

  auto address = [](unsigned mode) {
    switch (mode & 7) {
      case 0: return MTLSamplerAddressModeRepeat;
      case 1: return MTLSamplerAddressModeMirrorRepeat;
      case 2: return MTLSamplerAddressModeClampToEdge;
      default: throw std::runtime_error("unsupported texture address mode");
    }
  };
  auto filter = [](unsigned shader, unsigned texture) {
    return (shader == 3 ? texture & 3 : shader) == 1 ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
  };
  auto sampling = [MTLSamplerDescriptor new];
  sampling.supportArgumentBuffers = YES;
  sampling.sAddressMode = address(fetch[0] >> 10);
  sampling.tAddressMode = address(fetch[0] >> 13);
  sampling.magFilter = filter(use.mag_filter, fetch[3] >> 19);
  sampling.minFilter = filter(use.min_filter, fetch[3] >> 21);
  auto sampler = [memory_.device newSamplerStateWithDescriptor:sampling];
  Require(sampler != nil, "sampler allocation failed");
  frame.samplers.push_back(sampler);
  [frame.residency addAllocation:texture];
  [bindings_ setTexture:texture.gpuResourceID atIndex:slot];
  [bindings_ setSamplerState:sampler.gpuResourceID atIndex:slot];
  return {1.0f / d.width, 1.0f / d.height, std::exp2(float(d.exponent)), d.signs | ((fetch[4] >> 12) & 1023) << 22};
}

void Renderer::Draw(const CommandReader& state, const DrawCommand& draw) {
  auto& frame = frames_[submitted_ % frames_.size()];
  const auto* r = state.registers();
  Require(encoder_ && state.memory() == memory_.contents, "draw outside its guest frame");
  Require((r[reg::kModeControl] & 7) == 4 && !(r[0x2000] & 0x30000) && !(r[0x2200] & 3) &&
          !(r[0x2104] & ~15u) && (draw.primitive == 4 || draw.primitive == 6),
          "unsupported color draw");
  const auto* vs = state.shader(ShaderStage::kVertex);
  const auto* ps = state.shader(ShaderStage::kPixel);
  Require(vs && ps, "missing shader pair");
  const auto mask = r[0x2104] & 15;
  if (!mask || !draw.index_count) return;
  KnownPipeline key{};
  key.vertex = vs->hash;
  key.pixel = ps->hash;
  key.pixel_position_register = r[reg::kProgramControl] & (1 << 18) ? int(r[reg::kContextMisc] >> 8 & 255) : -1;
  key.blend = r[0x2201] & 0x1FFF1FFF;
  key.targets = mask | 32;
  key.samples = 1;
  const auto& pipeline = cache_.PrepareDraw(key, known_);
  const auto& vertex = pipeline.vertex->layout;
  const auto& pixel = pipeline.pixel->layout;
  std::array<TextureParameters, 16> textures{};
  Require(vertex.textures.empty() && pixel.textures.size() <= textures.size(), "unsupported texture count or stage");
  for (size_t i = 0; i < pixel.textures.size(); ++i) {
    const auto& use = pixel.textures[i];
    textures[i] = Upload(frame, use, i, r + reg::kFetchConstants + 6 * use.slot);
  }
  for (auto fetch : vertex.vertex_fetches) {
    const auto* v = r + reg::kFetchConstants + 2 * fetch;
    Require((v[0] & kMemoryMask & ~3u) + (v[1] & 0x3FFFFFC) <= memory_.length, "guest vertex fetch out of range");
  }

  // The frame layout and shader parameter words are shared with Direct.
  auto allocate = [&](size_t bytes) {
    size_t at = frame.used;
    frame.used += (bytes + 255) & ~size_t(255);
    Require(frame.used <= frame.parameters.length, "frame parameter storage exhausted");
    return at;
  };
  auto bind = [&](size_t index, size_t bytes) {
    size_t at = allocate(bytes);
    [bindings_ setAddress:frame.parameters.gpuAddress + at atIndex:index];
    return reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(frame.parameters.contents) + at);
  };
  [bindings_ setAddress:memory_.gpuAddress atIndex:0];
  const uint32_t vte = r[0x2206];
  const int32_t base = int32_t(r[0x2102] << 8) >> 8;
  Require(!(vte & 63) && (draw.indexed || base >= 0), "unsupported vertex placement");
  struct Placement { float scale[4], offset[4]; uint32_t flags[4]; };
  const Placement place{{1,1,1,0}, {}, {vte >> 8 & 7,0,0,0}};
  std::memcpy(bind(1, sizeof(place)), &place, sizeof(place));
  if (vertex.ParameterWords())
    FillParameters(vertex, ShaderStage::kVertex, r, nullptr, bind(2, vertex.ParameterWords() * 4));
  if (pixel.ParameterWords())
    FillParameters(pixel, ShaderStage::kPixel, r, textures.data(), bind(3, pixel.ParameterWords() * 4));
  struct Pixel { float scale[4]; uint32_t alpha[4]; };
  const Pixel params{{1,1,1,1}, {r[0x2202] & 8 ? r[0x2202] & 7 : 7, r[0x210E], r[0x2202] >> 24, 0}};
  std::memcpy(bind(4, sizeof(params)), &params, sizeof(params));
  [encoder_ setRenderPipelineState:pipeline.state];
  [encoder_ setArgumentTable:bindings_ atStages:MTLRenderStageVertex | MTLRenderStageFragment];
  const auto type = draw.primitive == 4 ? MTLPrimitiveTypeTriangle : MTLPrimitiveTypeTriangleStrip;
  if (draw.indexed) {
    // Keep a snapshot in this frame's shared allocation until the GPU retires it.
    const size_t bytes = size_t(draw.index_count) * draw.index_bytes;
    Require(draw.index_base + bytes <= memory_.length, "guest index data out of range");
    const size_t at = allocate(bytes);
    CopyIndices(draw, state.memory() + draw.index_base, static_cast<uint8_t*>(frame.parameters.contents) + at);
    [encoder_ drawIndexedPrimitives:type indexCount:draw.index_count
                         indexType:draw.index_bytes == 2 ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32
                       indexBuffer:frame.parameters.gpuAddress + at indexBufferLength:bytes
                     instanceCount:1 baseVertex:base baseInstance:0];
  } else {
    [encoder_ drawPrimitives:type vertexStart:base vertexCount:draw.index_count];
  }
}

void Renderer::Swap(uint32_t, uint32_t width, uint32_t height) {
  auto& frame = frames_[submitted_ % frames_.size()];
  Require(encoder_ && width == frame.target.width && height == frame.target.height, "unexpected swap size");
  [encoder_ endEncoding];
  encoder_ = nil;
  [frame.residency commit];
  [commands_ endCommandBuffer];
  id<MTL4CommandBuffer> batch[] = {commands_};
  [queue_ commit:batch count:1];
  frame.completion = ++submitted_;
  [queue_ signalEvent:event_ value:submitted_];
}

void Renderer::Drain() {
  Require(!encoder_, "unsubmitted frame");
  Wait(submitted_);
}
}  // namespace nhl::direct::metal4
