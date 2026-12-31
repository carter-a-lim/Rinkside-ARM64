#include "live.h"
#include <stdexcept>
#include <cstdio>
#include <chrono>

namespace nhl::direct::metal4 {
namespace {
void Check(bool valid, const char* message) {
  if (!valid) throw std::runtime_error(message);
}
constexpr char kEffects[] = R"(
#include <metal_stdlib>
using namespace metal;
vertex float4 triangle(uint i [[vertex_id]], constant uint4* p [[buffer(0)]]) {
  return float4(i == 1 ? 3.f : -1.f, i == 2 ? 3.f : -1.f, as_type<float>(p[0].w), 1.f);
}
fragment float4 clearColor(constant float4* p [[buffer(0)]]) {return p[1];}
fragment float4 clearDepthColor(constant float4* p [[buffer(0)]]) {return p[1];}
fragment float4 copyColor(float4 pos [[position]], texture2d<float,access::read> src [[texture(0)]],
                         constant int4* p [[buffer(0)]]) {return src.read(uint2(int2(pos.xy)+p[0].xy));}
fragment float4 resolveColor(float4 pos [[position]], texture2d_ms<float,access::read> src [[texture(0)]],
                            constant int4* p [[buffer(0)]]) {
  uint2 xy=uint2(int2(pos.xy)+p[0].xy);
  float4 c=0;
  for(uint i=0;i<src.get_num_samples();++i)c+=src.read(xy,i);
  return c/float(src.get_num_samples());
}
kernel void resolveTile(uint2 xy [[thread_position_in_grid]],
                        texture2d_ms<float,access::read> src [[texture(0)]],
                        texture2d<float,access::write> dst [[texture(1)]],
                        constant uint4& p [[buffer(0)]]) {
  uint2 at=xy+p.xy;
  dst.write((src.read(at,0)+src.read(at,1))*0.5f,xy+p.zw);
}
fragment float copyDepth(float4 pos [[position]], depth2d<float,access::read> src [[texture(0)]],
                         constant int4* p [[buffer(0)]]) {return src.read(uint2(int2(pos.xy)+p[0].xy));}
fragment float resolveDepth(float4 pos [[position]], depth2d_ms<float,access::read> src [[texture(0)]],
                            constant int4* p [[buffer(0)]]) {
  return src.read(uint2(int2(pos.xy)+p[0].xy),src.get_num_samples()==2 ? 1 : 0);
}
fragment float4 display(float4 pos [[position]], texture2d<float> src [[texture(0)]],
                        constant uint* p [[buffer(0)]]) {
  constexpr sampler linearSampler(coord::normalized, address::clamp_to_edge, filter::linear);
  float3 c=src.sample(linearSampler,pos.xy/float2(p[0],p[1])).xyz;
  uint3 i=uint3(saturate(p[2] ? c.bgr : c)*255.f+0.5f)+4;
  return float4(float3((p[i.x]>>20)&1023,(p[i.y]>>10)&1023,p[i.z]&1023)/1023.f,1.f);
}
)";
float F(uint32_t w) { return std::bit_cast<float>(w); }
}  // namespace

Live::Live(uint32_t outputHeight)
    : scaleHalves_(outputHeight / 360),
      scale(scaleHalves_ * 0.5f),
      device_(MTLCreateSystemDefaultDevice()),
      cache_(device_, scale),
      pages_(kMemorySize / 4096, 1),
      consumed_(pages_.size()) {
  Check(outputHeight == 720 || outputHeight == 1080 || outputHeight == 1440, "unsupported Metal 4 resolution");
  queue_ = [device_ newMTL4CommandQueue];
  commands_ = [device_ newCommandBuffer];
  event_ = [device_ newSharedEvent];
  for (auto& frame : frames_) {
    frame.allocator = [device_ newCommandAllocator];
    frame.resources = [device_ newResidencySetWithDescriptor:[MTLResidencySetDescriptor new] error:nil];
    frame.memory = [device_ newBufferWithLength:kMemorySize + kSnapshotBytes options:MTLResourceStorageModeShared];
    frame.params = [device_ newBufferWithLength:32 << 20 options:MTLResourceStorageModeShared];
    frame.vertices.resize(pages_.size());
    Check(frame.allocator && frame.resources && frame.memory && frame.params, "Metal 4 frame allocation failed");
  }
  auto desc = [MTL4ArgumentTableDescriptor new];
  desc.maxBufferBindCount = 5;
  desc.maxTextureBindCount = 16;
  desc.maxSamplerStateBindCount = 16;
  table_ = [device_ newArgumentTableWithDescriptor:desc error:nil];
  vsTable_ = [device_ newArgumentTableWithDescriptor:desc error:nil];
  quads_ = [device_ newBufferWithLength:16384 * 24 options:MTLResourceStorageModeShared];
  Check(queue_ && commands_ && event_ && table_ && vsTable_ && quads_ && device_.supportsBCTextureCompression,
        "Metal 4 device or memory unavailable");
  for (uint32_t i = 0; i < 16384; ++i) {
    const uint32_t indices[] = {4 * i, 4 * i + 1, 4 * i + 2, 4 * i, 4 * i + 2, 4 * i + 3};
    std::memcpy(static_cast<uint32_t*>(quads_.contents) + 6 * i, indices, 24);
  }
  effects_ = cache_.Library([NSString stringWithUTF8String:kEffects]);
  // The presentation, first arena depth map and first multisample resolve
  // must not trigger synchronous helper compilation during the intro.
  for (auto name : {"display", "copyDepth", "resolveDepth", "copyColor", "resolveColor"}) Effect(name);
  for (uint32_t samples : {1u, 2u, 4u}) {
    if (![device_ supportsTextureSampleCount:samples]) continue;
    for (auto name : {"clearColor", "clearDepth", "clearDepthColor"}) Effect(name, samples);
  }
  auto kernel = [MTL4LibraryFunctionDescriptor new];
  kernel.library = effects_;
  kernel.name = @"resolveTile";
  auto compute = [MTL4ComputePipelineDescriptor new];
  compute.computeFunctionDescriptor = kernel;
  resolveTile_ = [cache_.compiler() newComputePipelineStateWithDescriptor:compute compilerTaskOptions:nil error:nil];
  fprintf(stderr, "Metal4 Direct device=%s scale=%.1f\n", device_.name.UTF8String, scale);
}
Live::~Live() {
  Finish();
  if (learned_.empty() || known_.pipelines.size() <= initialPipelines_ || counts.errors) return;
  std::vector<const ShaderCode*> programs;
  for (auto& [hash, code] : known_.shaders) programs.push_back(&code);
  if (SaveKnownPipelines(learned_, programs, known_.pipelines))
    fprintf(stderr, "Metal4 saved %zu pipelines for next launch\n", known_.pipelines.size());
}

void Live::Warm(const std::filesystem::path& dir) {
  // Profile data stays local. Always prefer the verified game inventory.
  known_.AddFromGame(dir);
  const auto listed = known_.pipelines.size();
  auto root = getenv("RINKSIDE_PROFILE");
  if (!root || !*root) root = getenv("RINKSIDE_SETTINGS_ROOT");
  if (root && *root) {
    auto folder = std::filesystem::path(root) / "direct_shaders";
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    if (!ec) {
      learned_ = folder / ("metal4-" + std::to_string(Pixels(720)) + "-v1.bin");
      KnownPipelines saved;
      if (std::filesystem::file_size(learned_, ec) < (32u << 20) && !ec && saved.Load(learned_)) {
        for (auto& [hash, code] : saved.shaders) known_.shaders.try_emplace(hash, std::move(code));
        for (auto& key : saved.pipelines)
          if (known_.shaders.contains(key.vertex) && (!key.pixel || known_.shaders.contains(key.pixel)) &&
              std::find(known_.pipelines.begin(), known_.pipelines.end(), key) == known_.pipelines.end())
            known_.pipelines.push_back(key);
      }
    }
  }
  initialPipelines_ = known_.pipelines.size();
  fprintf(stderr, "Metal4 inventory %zu game, %zu profile\n", listed, initialPipelines_ - listed);
  Prepare(known_);
  fprintf(stderr, "Metal4 Direct warmed %zu/%zu pipelines\n", cache_.size(), initialPipelines_);
}
void Live::Prepare(const KnownPipelines& inventory) {
  for (const auto& key : inventory.pipelines) {
    @autoreleasepool {
      try {
        cache_.Prepare(key, inventory);
      } catch (const std::exception& e) {
        Warn(e.what());
      }
    }
  }
}
void Live::Warn(const std::string& message) {
  ++counts.errors;
  if (warnings_.size() < 64 && warnings_.insert(message).second)
    fprintf(stderr, "Metal4 Direct warning frame=%llu %s\n", counts.frames, message.c_str());
}
void Live::Keep(id<MTLResource> resource) {
  if (!resource || !resident_.insert((__bridge void*)resource).second) return;
  frame_->keep.push_back(resource);
  [frame_->resources addAllocation:resource];
}
void Live::Begin() {
  if (active_) return;
  Wait(*frame_);
  [frame_->allocator reset];
  [commands_ beginCommandBufferWithAllocator:frame_->allocator];
  [commands_ useResidencySet:frame_->resources];
  active_ = true;
  used_ = 0;
  if (!snapshots_.empty() && trace_)
    fprintf(stderr, "Metal4 protected %zu streams (%u bytes) frame=%llu\n", snapshots_.size(),
            snapshotEnd_ - kMemorySize, counts.frames);
  snapshots_.clear();
  snapshotEnd_ = kMemorySize;
  Keep(frame_->memory);
  Keep(frame_->params);
  Keep(quads_);
}
void Live::EndPass(bool discardSamples) {
  // Once a resolve attachment is bound Metal requires a resolve store, even
  // if the guest ends this pass unexpectedly. Keep the original samples
  // for ordinary stores and leave the unused resolve in the scratch image.
  if (canResolve_) {
    [encoder_
        setColorStoreAction:discardSamples ? MTLStoreActionMultisampleResolve : MTLStoreActionStoreAndMultisampleResolve
                    atIndex:0];
  }
  canResolve_ = false;
  if (encoder_) [encoder_ endEncoding];
  encoder_ = nil;
  color_ = depth_ = nil;
}
void Live::Finish() {
  Submit();
  for (auto& frame : frames_) Wait(frame);
}
void Live::Submit() {
  if (!active_) return;
  EndPass();
  CommitBatch();
  ++serial_;
  [queue_ signalEvent:event_ value:serial_];
  active_ = false;
  frame_->submitted = serial_;
  resident_.clear();
}
void Live::CommitBatch() {
  [frame_->resources commit];
  [commands_ endCommandBuffer];
  id<MTL4CommandBuffer> batch[] = {commands_};
  [queue_ commit:batch count:1];
}
void Live::SceneResolved() {
  if (!active_ || sceneReady_ != std::chrono::steady_clock::time_point{}) return;
  sceneReady_ = std::chrono::steady_clock::now();
  if (!overlapScene_) return;

  // Continue encoding on the same queue without resetting the allocator,
  // upload cursor, snapshots or residency. Only Submit signals the final
  // event, so the CPU cannot recycle resources after just the first batch.
  CommitBatch();
  [commands_ beginCommandBufferWithAllocator:frame_->allocator];
  [commands_ useResidencySet:frame_->resources];
}
void Live::Wait(Frame& frame) {
  if (!frame.submitted) return;
  const auto started = std::chrono::steady_clock::now();
  if (![event_ waitUntilSignaledValue:frame.submitted timeoutMS:10000]) {
    fprintf(stderr, "Metal4 Direct GPU timeout at frame %llu\n", counts.frames);
    std::abort();
  }
  const auto waited =
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
  counts.waitUs += waited;
  traceCounts_.waitUs += waited;
  completed_ = std::max(completed_, frame.submitted);
  [frame.resources removeAllAllocations];
  frame.keep.clear();
  frame.submitted = 0;
}
void Live::Pass(Image color, Image depth, const CommandReader* guest, bool overwrite) {
  if (encoder_ && color_ == color && depth_ == depth) return;
  EndPass();
  Begin();
  auto d = [MTL4RenderPassDescriptor new];
  Image target = color ?: depth;
  d.renderTargetWidth = target.width;
  // Color and depth allocations may have grown to different heights on previous passes.
  d.renderTargetHeight = depth ? std::min(target.height, depth.height) : target.height;
  ++traceCounts_.passes;
  if (color) {
    auto a = d.colorAttachments[0];
    a.texture = color;
    a.loadAction = overwrite ? MTLLoadActionDontCare : MTLLoadActionLoad;
    traceCounts_.discarded += overwrite;
    a.storeAction = MTLStoreActionStore;
    if (guest && color.sampleCount > 1 && color.width == Pixels(1280) && color.height == Pixels(720) &&
        d.renderTargetHeight == color.height && fullCopies_.erase((__bridge void*)color)) {
      if (!spareColor_) {
        auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:color.pixelFormat
                                                                       width:color.width
                                                                      height:color.height
                                                                   mipmapped:NO];
        desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
        desc.usage |= MTLTextureUsageShaderWrite;
        desc.storageMode = MTLStorageModeShared;
        spareColor_ = [device_ newTextureWithDescriptor:desc];
      }
      if (spareColor_) {
        Keep(spareColor_);
        a.resolveTexture = spareColor_;
        a.storeAction = MTLStoreActionUnknown;
        canResolve_ = true;
      }
    }
  }
  if (depth) {
    d.depthAttachment.texture = depth;
    d.depthAttachment.loadAction = MTLLoadActionLoad;
    d.depthAttachment.storeAction = MTLStoreActionStore;
    d.stencilAttachment.texture = depth;
    d.stencilAttachment.loadAction = MTLLoadActionLoad;
    d.stencilAttachment.storeAction = MTLStoreActionStore;
  }
  // A tile load is unnecessary when a clear covers the entire attachment.
  // Match each aspect independently and keep scissored clears in draw order.
  if (guest) {
    for (bool z : {false, true}) {
      Image t = z ? depth : color;
      if (!t) continue;
      const auto base = guest->Register(z ? 0x2002 : 0x2001) & 4095;
      const auto sx = SamplesX(t.sampleCount), sy = SamplesY(t.sampleCount);
      const bool fresh = freshTargets_.erase((__bridge void*)t);
      if (fresh) {
        if (z) {
          d.depthAttachment.loadAction = d.stencilAttachment.loadAction = MTLLoadActionClear;
          d.depthAttachment.clearDepth = 0;
          d.stencilAttachment.clearStencil = 0;
        } else {
          d.colorAttachments[0].loadAction = MTLLoadActionClear;
          d.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
        }
      }
      for (auto it = clears_.begin(); it != clears_.end();) {
        auto& c = *it;
        if ((c.flags != 1) != z || c.base != base || Pixels(c.pitch) != t.width * sx) {
          ++it;
          continue;
        }
        if (c.area.left || c.area.top || Pixels(c.area.right) < t.width * sx || Pixels(c.area.bottom) < t.height * sy ||
            d.renderTargetHeight != t.height)
          break;
        if (c.flags & 1) {
          d.colorAttachments[0].loadAction = MTLLoadActionClear;
          d.colorAttachments[0].clearColor = MTLClearColorMake(c.color[0], c.color[1], c.color[2], c.color[3]);
        }
        if (c.flags & 2) {
          d.depthAttachment.loadAction = MTLLoadActionClear;
          d.depthAttachment.clearDepth = c.z;
        }
        if (c.flags & 4) {
          d.stencilAttachment.loadAction = MTLLoadActionClear;
          d.stencilAttachment.clearStencil = c.stencil;
        }
        ++traceCounts_.clears;
        it = clears_.erase(it);
      }
    }
  }
  Keep(color);
  Keep(depth);
  encoder_ = [commands_ renderCommandEncoderWithDescriptor:d];
  Check(encoder_ != nil, "failed to begin render pass");
  [encoder_ barrierAfterQueueStages:MTLStageFragment
                       beforeStages:MTLStageFragment
                  visibilityOptions:MTL4VisibilityOptionDevice];
  color_ = color;
  depth_ = depth;
}
size_t Live::Allocate(size_t bytes) {
  const size_t at = used_;
  Check(at + bytes <= frame_->params.length, "Metal 4 parameter arena exhausted");
  used_ += (bytes + 15) & ~size_t(15);
  return at;
}
uint32_t* Live::Bind(uint32_t index, size_t bytes) {
  size_t offset = Allocate(bytes);
  [table_ setAddress:frame_->params.gpuAddress + offset atIndex:index];
  [vsTable_ setAddress:frame_->params.gpuAddress + offset atIndex:index];
  return reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(frame_->params.contents) + offset);
}
Live::State Live::Effect(const char* name, uint32_t samples) {
  auto& state = effectsCache_[{name, samples}];
  if (state) return state;
  auto d = [MTL4RenderPipelineDescriptor new];
  d.rasterSampleCount = samples;
  auto fn = [&](NSString* entry) {
    auto f = [MTL4LibraryFunctionDescriptor new];
    f.library = effects_;
    f.name = entry;
    return f;
  };
  d.vertexFunctionDescriptor = fn(@"triangle");
  if (strcmp(name, "clearDepth") != 0) {
    d.fragmentFunctionDescriptor = fn([NSString stringWithUTF8String:name]);
    auto color = d.colorAttachments[0];
    color.pixelFormat = (!strcmp(name, "copyDepth") || !strcmp(name, "resolveDepth")) ? MTLPixelFormatR32Float
                                                                                      : MTLPixelFormatRGBA8Unorm;
    if (!strcmp(name, "clearDepthColor")) color.writeMask = MTLColorWriteMaskNone;
  }
  NSError* error = nil;
  state = [cache_.compiler() newRenderPipelineStateWithDescriptor:d compilerTaskOptions:nil error:&error];
  if (!state) throw std::runtime_error(error.localizedDescription.UTF8String);
  return state;
}
void Live::Depth(uint32_t ctrl, uint32_t ref) {
  auto& state = depthCache_[{ctrl, ctrl & 1 ? ref & 0xffff00 : 0}];
  if (!state) {
    auto d = [MTLDepthStencilDescriptor new];
    d.depthCompareFunction = ctrl & 2 ? MTLCompareFunction((ctrl >> 4) & 7) : MTLCompareFunctionAlways;
    d.depthWriteEnabled = (ctrl & 6) == 6;
    if (ctrl & 1) {
      auto s = [MTLStencilDescriptor new];
      s.stencilCompareFunction = MTLCompareFunction((ctrl >> 8) & 7);
      static constexpr MTLStencilOperation op[] = {MTLStencilOperationKeep,           MTLStencilOperationZero,
                                                   MTLStencilOperationReplace,        MTLStencilOperationIncrementClamp,
                                                   MTLStencilOperationDecrementClamp, MTLStencilOperationInvert,
                                                   MTLStencilOperationIncrementWrap,  MTLStencilOperationDecrementWrap};
      s.stencilFailureOperation = op[(ctrl >> 11) & 7];
      s.depthStencilPassOperation = op[(ctrl >> 14) & 7];
      s.depthFailureOperation = op[(ctrl >> 17) & 7];
      s.readMask = ref >> 8 & 255;
      s.writeMask = ref >> 16 & 255;
      d.frontFaceStencil = d.backFaceStencil = s;
    }
    state = [device_ newDepthStencilStateWithDescriptor:d];
  }
  [encoder_ setDepthStencilState:state];
  if (ctrl & 1) [encoder_ setStencilReferenceValue:ref & 255];
}
Live::Image Live::TargetFor(uint32_t base, uint32_t pitch, uint32_t samples, bool depth, uint32_t height) {
  auto& target = targets_[{base, pitch, samples, depth}];
  if (target && target.height >= Pixels(height)) return target;
  Check(pitch && pitch <= 4096 && height <= 2048 && samples <= 4, "invalid render target");
  auto d = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:depth ? MTLPixelFormatDepth32Float_Stencil8 : MTLPixelFormatRGBA8Unorm
                                   width:Pixels(pitch)
                                  height:Pixels(height)
                               mipmapped:NO];
  if (samples > 1) d.textureType = MTLTextureType2DMultisample;
  d.sampleCount = samples;
  d.storageMode = MTLStorageModePrivate;
  d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  if (target) {
    freshTargets_.erase((__bridge void*)target);
    fullCopies_.erase((__bridge void*)target);
  }
  target = [device_ newTextureWithDescriptor:d];
  Check(target != nil, "render target allocation");
  freshTargets_.insert((__bridge void*)target);
  return target;
}
// A resolve can clear the embedded depth buffer for the next frame.
// Keep that clear until the corresponding layout is bound, even across swaps.
void Live::QueueClear(Clear clear) {
  std::erase_if(clears_, [&](const Clear& old) {
    return old.base == clear.base && old.pitch == clear.pitch && (old.flags & clear.flags) == old.flags &&
           old.area.left >= clear.area.left && old.area.top >= clear.area.top && old.area.right <= clear.area.right &&
           old.area.bottom <= clear.area.bottom;
  });
  clears_.push_back(clear);
}
void Live::ApplyClears(const CommandReader& state, uint32_t samples) {
  const auto* r = state.registers();
  int sx = SamplesX(samples), sy = SamplesY(samples);
  for (auto it = clears_.begin(); it != clears_.end();) {
    auto& c = *it;
    bool z = c.flags != 1;
    Image t = z ? depth_ : color_;
    if (!t || (r[z ? 0x2002 : 0x2001] & 4095) != c.base || t.width * sx != Pixels(c.pitch)) {
      ++it;
      continue;
    }
    auto box = c.area;
    int x = Pixels(box.left / sx), y = Pixels(box.top / sy);
    int x1 = std::min<int>(t.width, Pixels(box.right / sx)), y1 = std::min<int>(t.height, Pixels(box.bottom / sy));
    if (color_) y1 = std::min<int>(color_.height, y1);
    if (depth_) y1 = std::min<int>(depth_.height, y1);
    if (x < x1 && y < y1) {
      [encoder_ setViewport:MTLViewport{0, 0, double(t.width), double(t.height), 0, 1}];
      [encoder_ setScissorRect:MTLScissorRect{NSUInteger(x), NSUInteger(y), NSUInteger(x1 - x), NSUInteger(y1 - y)}];
      [encoder_ setCullMode:MTLCullModeNone];
      [encoder_ setDepthBias:0 slopeScale:0 clamp:0];
      Depth((c.flags & 2 ? 0x76 : 0) | (c.flags & 4 ? 0x8701 : 0), 0xffff00 | c.stencil);
      auto params = Bind(0, 32);
      params[3] = std::bit_cast<uint32_t>(c.z);
      std::memcpy(params + 4, c.color.data(), 16);
      [encoder_ setRenderPipelineState:Effect(z ? (color_ ? "clearDepthColor" : "clearDepth") : "clearColor", samples)];
      [encoder_ setArgumentTable:table_ atStages:MTLRenderStageVertex | MTLRenderStageFragment];
      [encoder_ drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    }
    it = clears_.erase(it);
  }
}
void Live::Copy(const CommandReader& state) {
  auto r = state.registers();
  uint32_t ctrl = r[0x2318], info = r[0x231B], size = r[0x231A], pitch = size & 0x3fff, rows = size >> 16 & 0x3fff;
  bool depth = (ctrl & 7) == 4;
  traceCounts_.depthCopies += depth;
  uint32_t samples = 1u << (r[0x2000] >> 16 & 3), srcPitch = r[0x2000] & 0x3fff;
  uint32_t src = r[depth ? 0x2002 : 0x2001] & 4095;
  auto box = RectangleFrom(state, 2, nullptr);
  if (box.left >= box.right || box.top >= box.bottom) return;
  Check(pitch && rows && pitch <= 4096 && rows <= 4096, "bad copy dimensions");
  auto source = TargetFor(src, srcPitch, samples, depth, box.bottom);
  // A normal resolve reads the previous pass directly. Reopening its
  // attachments just to load and store them is especially costly at 1440p.
  const bool pending = std::any_of(clears_.begin(), clears_.end(), [&](const Clear& c) {
    return (c.flags != 1) == depth && c.base == src && c.pitch == srcPitch * SamplesX(samples);
  });
  if (pending || freshTargets_.contains((__bridge void*)source)) {
    Pass(depth ? nil : source, depth ? source : nil, &state);
    ApplyClears(state, samples);
  }
  uint32_t address = r[reg::kCopyAddress] & kMemoryMask & ~4095u;
  uint32_t left = 0, top = 0, start = address, w = box.right - box.left, h = box.bottom - box.top;
  // A wide surface can occupy several tiles of the same guest picture.
  for (auto& [base, p] : pictures_) {
    if (p.width != pitch || p.height != rows || p.depth != depth || address <= base) continue;
    uint32_t tile = (address - base) >> 12, across = (pitch + 31) / 32;
    auto x = tile % across * 32, y = tile / across * 32;
    if (x + w <= pitch && y + h <= rows) {
      left = x;
      top = y;
      start = base;
      break;
    }
  }
  w = std::min(w, pitch - left);
  h = std::min(h, rows - top);
  // Destination tile origins are multiples of 32, even at half-step scales.
  const auto dstX = Pixels(left), dstY = Pixels(top), width = Pixels(w), height = Pixels(h);
  auto& p = pictures_[start];
  bool swapped = !depth && (info >> 24 & 1);
  if (p.swapped != swapped) p.views.clear();
  if (!p.image || p.width != pitch || p.height != rows || p.depth != depth) {
    auto d = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:depth ? MTLPixelFormatR32Float : MTLPixelFormatRGBA8Unorm
                                     width:Pixels(pitch)
                                    height:Pixels(rows)
                                 mipmapped:NO];
    d.storageMode = MTLStorageModeShared;
    d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
    if (!depth && samples == 2 && resolveTile_) d.usage |= MTLTextureUsageShaderWrite;
    p = {};
    p.image = [device_ newTextureWithDescriptor:d];
    Check(p.image != nil, "resolve allocation failed");
    p.width = pitch;
    p.height = rows;
    p.depth = depth;
  }
  p.frame = counts.frames;
  p.swapped = swapped;
  uint32_t bytes = ((pitch + 31) & ~31u) * ((rows + 31) & ~31u) * 4;
  Check(start + bytes <= kMemorySize, "resolve outside memory");
  if (!p.version || Version(start, bytes) > p.version) watch(start, bytes);
  p.version = generation_;
  const bool whole = !left && !top && w == pitch && h == rows;
  // Learn which attachments end in a whole-screen resolve. A prediction
  // only reserves a spare. A mismatched copy still uses the general path.
  const bool full = !depth && samples > 1 && color_ == source && whole && !box.left && !box.top && w == 1280 &&
                    h == 720 && source.width == width && source.height == height;
  if (full) fullCopies_.insert((__bridge void*)source);
  if (canResolve_ && full) {
    // Resolve on tile before the pass ends. A matching guest color clear
    // makes the old samples disposable. Otherwise retain them for later draws.
    EndPass((ctrl & 256) != 0);
    auto old = p.image;
    p.image = spareColor_;
    spareColor_ = old;
    p.views.clear();
    ++counts.inlineResolves;
  } else if (!whole && !depth && samples == 2 && resolveTile_ && (p.image.usage & MTLTextureUsageShaderWrite)) {
    // A partial render attachment would load the earlier tiles again.
    // Dispatch just the rectangle in guest coordinates, scaled once.
    ++counts.tileResolves;
    EndPass();
    Begin();
    Keep(source);
    Keep(p.image);
    auto args = Bind(0, 16);
    args[0] = Pixels(box.left);
    args[1] = Pixels(box.top);
    args[2] = dstX;
    args[3] = dstY;
    [table_ setTexture:source.gpuResourceID atIndex:0];
    [table_ setTexture:p.image.gpuResourceID atIndex:1];
    auto compute = [commands_ computeCommandEncoder];
    Check(compute != nil, "failed to start tiled resolve");
    [compute barrierAfterQueueStages:MTLStageFragment | MTLStageDispatch
                        beforeStages:MTLStageDispatch
                   visibilityOptions:MTL4VisibilityOptionDevice];
    [compute setComputePipelineState:resolveTile_];
    [compute setArgumentTable:table_];
    [compute dispatchThreads:MTLSizeMake(width, height, 1) threadsPerThreadgroup:MTLSizeMake(16, 8, 1)];
    [compute barrierAfterStages:MTLStageDispatch
              beforeQueueStages:MTLStageFragment | MTLStageVertex
              visibilityOptions:MTL4VisibilityOptionDevice];
    [compute endEncoding];
  } else {
    Pass(p.image, nil, nullptr, whole);
    Keep(source);
    [encoder_ setScissorRect:MTLScissorRect{dstX, dstY, width, height}];
    auto args = Bind(0, 16);
    args[0] = Pixels(box.left) - dstX;
    args[1] = Pixels(box.top) - dstY;
    args[3] = 0;
    [table_ setTexture:source.gpuResourceID atIndex:0];
    [encoder_ setRenderPipelineState:Effect(depth ? (samples == 1 ? "copyDepth" : "resolveDepth")
                                                  : (samples == 1 ? "copyColor" : "resolveColor"))];
    [encoder_ setArgumentTable:table_ atStages:MTLRenderStageVertex | MTLRenderStageFragment];
    [encoder_ drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    EndPass();
  }
  // The guest uses the same unscaled surface for both output resolutions.
  // Wait for the final tile so both halves can run in the same GPU batch.
  if (!depth && samples > 1 && pitch == 1280 && rows == 720 && left + w == pitch && top + h == rows)
    SceneResolved();
  ++counts.copies;
  // The CPU reads back and compresses per-player equipment before reusing the address.
  uint32_t n = w * h * 4;
  if (!depth && (n == 524288 || n == 1048576 || n == 2097152 || n == 4194304 ||
                 (n < 1048576 && ++readCount_[uint64_t(address) << 32 | n] <= 2))) {
    Finish();
    const auto started = trace_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    readback_.resize(width * height);
    auto& data = readback_;
    [p.image getBytes:data.data()
          bytesPerRow:width * 4
           fromRegion:MTLRegionMake2D(dstX, dstY, width, height)
          mipmapLevel:0];
    for (uint32_t y = 0; y < h; y++)
      for (uint32_t x = 0; x < w; x++) {
        const auto offset = (y * scaleHalves_ / 2) * width + x * scaleHalves_ / 2;
        uint32_t v = data[offset];
        if (scaleHalves_ > 2) {
          // At 1.5x each pair covers three texels. The middle texel
          // contributes half to each neighbor. At 2x all weights are equal.
          const uint32_t ax = scaleHalves_ == 3 ? 2 - (x & 1) : 1;
          const uint32_t ay = scaleHalves_ == 3 ? 2 - (y & 1) : 1;
          const uint32_t sum = scaleHalves_ == 3 ? 3 : 2;
          v = 0;
          for (int k = 0; k < 32; k += 8) {
            auto c = [&](uint32_t i) { return data[offset + i] >> k & 255; };
            const auto a = c(0) * ax + c(1) * (sum - ax);
            const auto b = c(width) * ax + c(width + 1) * (sum - ax);
            v |= ((a * ay + b * (sum - ay) + sum * sum / 2) / (sum * sum)) << k;
          }
        }
        data[y * w + x] = swapped ? (v & 0xff00ff00) | (v >> 16 & 255) | ((v & 255) << 16) : v;
      }
    Check(PackPicture(data.data(), left, top, w, h, pitch, info & 3, start, guest_), "bad tiled write");
    MemoryWritten(start, bytes);
    p.version = generation_;
    if (trace_)
      traceCounts_.readUs +=
          std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
    ++counts.reads;
  }
  int sx = SamplesX(samples), sy = SamplesY(samples);
  Rect area{box.left * sx, box.top * sy, box.right * sx, box.bottom * sy};
  if (!depth && ctrl & 256) {
    Clear c{src, srcPitch * sx, 1, area, 0, 0, {}};
    for (int i = 0; i < 4; ++i) c.color[i] = float(r[0x231E] >> (8 * i) & 255) / 255;
    QueueClear(c);
  }
  if (ctrl & 512)
    QueueClear({r[0x2002] & 4095, srcPitch * sx, 6, area, float((r[0x231D] >> 8) / 16777215.), r[0x231D] & 255, {}});
}
void Live::Vertices(uint32_t* fetch) {
  // FillParameters emits a word range for each fetch. The guest can reuse a
  // stream mid-frame, particularly in replays. An earlier draw in this same
  // command buffer still needs the original bytes until the queue executes it.
  const uint32_t a = fetch[0] * 4, n = (fetch[1] - fetch[0]) * 4;
  if (!n) return;
  Check(a < kMemorySize && n <= kMemorySize - a, "bad vertex range");
  const uint32_t first = a >> 12, last = (a + n - 1) >> 12;
  auto dst = static_cast<uint8_t*>(frame_->memory.contents);
  for (uint32_t page = first; page <= last; ++page) {
    if (consumed_[page] != serial_ + 1 || frame_->vertices[page] == pages_[page]) continue;
    auto& snapshot = snapshots_[uint64_t(a) << 32 | n];
    const auto version = Version(a, n);
    if (snapshot.version != version) {
      Check(snapshotEnd_ + n <= frame_->memory.length, "vertex snapshot space exhausted");
      watch(a, n);
      std::memcpy(dst + snapshotEnd_, guest_ + a, n);
      snapshot = {version, snapshotEnd_};
      snapshotEnd_ += (n + 15) & ~15u;
    }
    fetch[0] = snapshot.address / 4;
    fetch[1] = fetch[0] + n / 4;
    return;
  }
  for (uint32_t i = first; i <= last; ++i) {
    consumed_[i] = serial_ + 1;
    if (frame_->vertices[i] == pages_[i]) continue;
    uint32_t start = i;
    while (i < last && frame_->vertices[i + 1] != pages_[i + 1]) consumed_[++i] = serial_ + 1;
    uint32_t bytes = (i + 1 - start) * 4096;
    watch(start << 12, bytes);
    std::memcpy(dst + (start << 12), guest_ + (start << 12), bytes);
    std::copy_n(pages_.begin() + start, i + 1 - start, frame_->vertices.begin() + start);
  }
}
void Live::MemoryWritten(uint32_t a, uint32_t n) {
  if (!n || a >= kMemorySize) return;
  auto end = (a + std::min(n, kMemorySize - a) - 1) >> 12;
  std::fill(pages_.begin() + (a >> 12), pages_.begin() + end + 1, ++generation_);
}
uint64_t Live::Version(uint32_t a, uint32_t n) const {
  if (!n || a >= kMemorySize) return 0;
  auto end = (a + std::min(n, kMemorySize - a) - 1) >> 12;
  return *std::max_element(pages_.begin() + (a >> 12), pages_.begin() + end + 1);
}
void Live::Draw(const CommandReader& state, const DrawCommand& draw) {
  DrawWithShaders(state, draw, state.shader(ShaderStage::kVertex), state.shader(ShaderStage::kPixel));
}
void Live::DrawWithShaders(const CommandReader& state, const DrawCommand& draw, const ShaderCode* vs, const ShaderCode* ps) {
  try {
    Encode(state, draw, vs, ps);
  } catch (const std::exception& e) {
    Warn(e.what());
  }
}
void Live::Encode(const CommandReader& state, const DrawCommand& draw, const ShaderCode* vs, const ShaderCode* ps) {
  guest_ = state.memory();
  auto r = state.registers();
  const auto mode = r[reg::kModeControl] & 7;
  if (mode == 6) return Copy(state);
  uint32_t ctrl = r[0x2200], mask = mode == 4 ? r[0x2104] & 15 : 0;
  if ((!mask && !(ctrl & 3)) || !draw.index_count) return;
  uint32_t pitch = r[0x2000] & 0x3fff, samples = 1u << (r[0x2000] >> 16 & 3);
  if (draw.primitive == 8) {
    float rest[5]{};
    auto box = RectangleFrom(state, 7, rest);
    int sx = SamplesX(samples), sy = SamplesY(samples);
    Rect area{box.left * sx, box.top * sy, box.right * sx, box.bottom * sy};
    if (mask) QueueClear({r[0x2001] & 4095, pitch * sx, 1, area, 0, 0, {rest[1], rest[2], rest[3], rest[4]}});
    uint32_t flags = ((ctrl & 6) == 6 ? 2 : 0) | (ctrl & 1 ? 4 : 0);
    if (flags)
      QueueClear({r[0x2002] & 4095, pitch * sx, flags, area, std::clamp(rest[0], 0.f, 1.f), r[0x210D] & 255, {}});
    return;
  }
  auto box = Scissor(state);
  box.bottom = std::min(box.bottom, 2048);
  if (box.left >= box.right || box.top >= box.bottom) return;
  auto depth = TargetFor(r[0x2002] & 4095, pitch, samples, true, box.bottom);
  auto color = mode == 4 ? TargetFor(r[0x2001] & 4095, pitch, samples, false, box.bottom) : nil;
  Pass(color, depth, &state);
  ApplyClears(state, samples);
  auto program = [&](const ShaderCode* code) {
    Check(code != nullptr, "missing guest shader");
    known_.shaders.try_emplace(code->hash, *code);
    return code->hash;
  };
  KnownPipeline key{};
  key.vertex = program(vs);
  if (color) key.pixel = program(ps);
  key.pixel_position_register =
      color && (r[reg::kProgramControl] & (1 << 18)) ? int(r[reg::kContextMisc] >> 8 & 255) : -1;
  if (color && (r[0x2202] & 16)) key.alpha_to_mask_samples = samples;
  if (color && samples > 1) {
    unsigned mode = r[reg::kContextMisc] >> 2 & 3;
    key.centroid_inputs = mode == 0 ? 65535 : mode == 2 ? ~r[0x2182] >> 16 & 65535 : 0;
  }
  key.blend = mask ? r[0x2201] & 0x1fff1fff : 0x10001;
  key.targets = mask | (color ? 32 : 0);
  key.samples = samples;
  key.line = draw.primitive == 2 || draw.primitive == 3;
  const auto before = cache_.compile_time;
  const auto sizeBefore = cache_.size();
  const auto& pipeline = cache_.PrepareDraw(key, known_);
  if (cache_.size() != sizeBefore) known_.pipelines.push_back(key);
  if (cache_.compile_time != before) {
    auto us = std::chrono::duration_cast<std::chrono::microseconds>(cache_.compile_time - before).count();
    counts.pipelineUs += us;
    if (trace_)
      fprintf(stderr, "DirectTime %llu pipeline=%lld vertex=%llx pixel=%llx samples=%u\n", counts.frames + 1,
              static_cast<long long>(us), key.vertex, key.pixel, samples);
  }
  uint32_t raster = r[0x2205], vte = r[0x2206];
  if ((raster & 3) == 3 && !key.line) return;
  const bool alphaAlways = !(r[0x2202] & 8) || (r[0x2202] & 7) == 7;
  const bool opaque = alphaAlways && pipeline.opaque;
  counts.opaqueDraws += opaque;
  [encoder_ setRenderPipelineState:opaque ? pipeline.opaque : pipeline.state];
  [encoder_ setFrontFacingWinding:(raster & 4) ? MTLWindingClockwise : MTLWindingCounterClockwise];
  [encoder_ setCullMode:raster & 1 ? MTLCullModeFront : raster & 2 ? MTLCullModeBack : MTLCullModeNone];
  [encoder_ setBlendColorRed:F(r[0x2105]) green:F(r[0x2106]) blue:F(r[0x2107]) alpha:F(r[0x2108])];
  auto b = raster & 1 ? 0x2382 : 0x2380;
  bool bias = raster >> (raster & 1 ? 12 : 11) & 1;
  [encoder_ setDepthBias:bias ? F(r[b + 1]) * 16777216.f : 0 slopeScale:bias ? F(r[b]) * scale / 16.f : 0 clamp:0];
  Depth(ctrl, r[0x210D]);
  traceCounts_.depthEqual += (ctrl & 0x72) == 0x22;
  const auto x = Pixels(box.left), y = Pixels(box.top);
  [encoder_ setScissorRect:MTLScissorRect{x, y, Pixels(box.right) - x, Pixels(box.bottom) - y}];
  Rect window = raster >> 16 & 1 ? WindowOffset(state) : Rect{};
  float half = r[0x2302] & 1 ? 0 : .5f;
  float sx = vte & 1 ? F(r[0x210F]) : 1, ox = (vte & 2 ? F(r[0x2110]) : 0) + window.left + half;
  float sy = vte & 4 ? F(r[0x2111]) : 1, oy = (vte & 8 ? F(r[0x2112]) : 0) + window.top + half;
  float sz = vte & 16 ? F(r[0x2113]) : 1, oz = vte & 32 ? F(r[0x2114]) : 0;
  struct Placement {
    float mul[4], add[4];
    uint32_t flags[4];
  };
  Placement place{{1, 1, 1, 0}, {}, {vte >> 8 & 7, 0, 0, 0}};
  MTLViewport vp;
  if (!(r[0x2204] >> 16 & 1) && sx && sy) {
    vp = {(ox - std::abs(sx)) * scale,
          (oy - std::abs(sy)) * scale,
          2 * std::abs(sx) * scale,
          2 * std::abs(sy) * scale,
          oz,
          oz + sz};
    place.mul[0] = sx < 0 ? -1 : 1;
    place.mul[1] = sy < 0 ? -1 : 1;
  } else {
    float w = pitch, h = float((color ?: depth).height) / scale;
    vp = {0, 0, w * scale, h * scale, 0, 1};
    place.mul[0] = 2 * sx / w;
    place.mul[1] = 2 * sy / h;
    place.mul[2] = sz;
    place.add[0] = 2 * ox / w - 1;
    place.add[1] = 2 * oy / h - 1;
    place.add[2] = oz;
  }
  [encoder_ setViewport:vp];
  [vsTable_ setAddress:frame_->memory.gpuAddress atIndex:0];
  [table_ setAddress:frame_->memory.gpuAddress atIndex:0];
  std::memcpy(Bind(1, sizeof(place)), &place, sizeof(place));
  for (int i = 0; i < 2; ++i) {
    auto stage = i ? pipeline.pixel : pipeline.vertex;
    if (!stage) continue;
    auto& s = stage->layout;
    TextureParameters tex[16]{};
    Check(s.textures.size() <= 16, "too many stage textures");
    for (unsigned j = 0; j < s.textures.size(); ++j) {
      auto& use = s.textures[j];
      tex[j] = BindTexture(use, j, r + reg::kFetchConstants + use.slot * 6, !i);
    }
    if (s.ParameterWords()) {
      auto params = Bind(i + 2, s.ParameterWords() * 4);
      FillParameters(s, ShaderStage(i), r, tex, params);
      for (size_t j = 0; j < s.vertex_fetches.size(); ++j) Vertices(params + 4 * j);
    }
  }
  struct Pixel {
    float mul[4];
    uint32_t alpha[4];
  };
  Pixel pixel{{1, 1, 1, 1}, {r[0x2202] & 8 ? r[0x2202] & 7 : 7, r[0x210E], r[0x2202] >> 24, 0}};
  std::memcpy(Bind(4, sizeof(pixel)), &pixel, sizeof(pixel));
  [encoder_ setArgumentTable:vsTable_ atStages:MTLRenderStageVertex];
  [encoder_ setArgumentTable:table_ atStages:MTLRenderStageFragment];
  int32_t base = int32_t(r[0x2102] << 8) >> 8;
  MTLPrimitiveType type = MTLPrimitiveTypeTriangle;
  switch (draw.primitive) {
    case 2:
      type = MTLPrimitiveTypeLine;
      break;
    case 3:
      type = MTLPrimitiveTypeLineStrip;
      break;
    case 6:
      type = MTLPrimitiveTypeTriangleStrip;
      break;
    case 4:
    case 5:
    case 13:
      break;
    default:
      throw std::runtime_error("primitive " + std::to_string(draw.primitive));
  }
  uint32_t count = draw.index_count;
  if (draw.primitive == 13) {
    Check(!draw.indexed, "indexed quad");
    [encoder_ drawIndexedPrimitives:type
                         indexCount:count / 4 * 6
                          indexType:MTLIndexTypeUInt32
                        indexBuffer:quads_.gpuAddress
                  indexBufferLength:quads_.length
                      instanceCount:1
                         baseVertex:base
                       baseInstance:0];
  } else if (draw.indexed || draw.primitive == 5) {
    size_t bytes = count * draw.index_bytes, at = 0;
    bool wide = draw.index_bytes == 4;
    if (draw.indexed) {
      Check(draw.index_base + bytes <= kMemorySize, "bad guest indices");
      at = Allocate(bytes);
      CopyIndices(draw, guest_ + draw.index_base, static_cast<uint8_t*>(frame_->params.contents) + at);
    }
    if (draw.primitive == 5) {
      if (count < 3) return;
      auto raw = static_cast<uint8_t*>(frame_->params.contents) + at;
      auto idx = [&](uint32_t i) {
        return !draw.indexed ? i : wide ? reinterpret_cast<uint32_t*>(raw)[i] : reinterpret_cast<uint16_t*>(raw)[i];
      };
      bytes = (count - 2) * 12;
      at = Allocate(bytes);
      auto dst = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(frame_->params.contents) + at);
      for (uint32_t i = 1; i < count - 1; ++i) {
        *dst++ = idx(0);
        *dst++ = idx(i);
        *dst++ = idx(i + 1);
      }
      count = (count - 2) * 3;
      wide = true;
    }
    [encoder_ drawIndexedPrimitives:type
                         indexCount:count
                          indexType:wide ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                        indexBuffer:frame_->params.gpuAddress + at
                  indexBufferLength:bytes
                      instanceCount:1
                         baseVertex:base
                       baseInstance:0];
  } else
    [encoder_ drawPrimitives:type vertexStart:base vertexCount:count];
  ++counts.draws;
}
void Live::Swap(uint32_t address, uint32_t, uint32_t) {
  shown_ = address & kMemoryMask & ~4095u;
  // Use the last frame's actual slack. A busy GPU benefits from keeping
  // commands together. Never wait for the previous frame to make this decision.
  const auto lead = sceneReady_ == std::chrono::steady_clock::time_point{}
                        ? std::chrono::steady_clock::duration::zero()
                        : std::chrono::steady_clock::now() - sceneReady_;
  const bool submittedEarly = overlapScene_ && sceneReady_ != std::chrono::steady_clock::time_point{};
  overlapScene_ = lead > std::chrono::milliseconds(1) && event_.signaledValue >= serial_;
  sceneReady_ = {};
  if (trace_ && submittedEarly)
    fprintf(stderr, "Metal4 early scene frame=%llu lead_us=%lld\n", counts.frames + 1,
            (long long)std::chrono::duration_cast<std::chrono::microseconds>(lead).count());
  ++counts.frames;
  if (trace_ && (traceCounts_.depthViews || traceCounts_.uploadedDepth || traceCounts_.depthCopies))
    fprintf(stderr, "Metal4 depth frame=%llu copies=%u views=%u memory=%u equal=%u pending=%zu\n", counts.frames,
            traceCounts_.depthCopies, traceCounts_.depthViews, traceCounts_.uploadedDepth, traceCounts_.depthEqual,
            clears_.size());
  if (trace_ && (counts.frames % 120 == 0 || traceCounts_.waitUs + traceCounts_.readUs + traceCounts_.uploadUs >= 4000))
    fprintf(stderr,
            "Metal4 work frame=%llu passes=%u loadClears=%u discard=%u reused=%u gpuWaitUs=%llu readUs=%llu "
            "uploadUs=%llu\n",
            counts.frames, traceCounts_.passes, traceCounts_.clears, traceCounts_.discarded, traceCounts_.reused,
            traceCounts_.waitUs, traceCounts_.readUs, traceCounts_.uploadUs);
  if (trace_ && (traceCounts_.recovered || traceCounts_.refreshed))
    fprintf(stderr, "Metal4 texture return frame=%llu hits=%u bytes=%llu changed=%u\n", counts.frames,
            traceCounts_.recovered, traceCounts_.recoveredBytes, traceCounts_.refreshed);
  traceCounts_ = {};
  shadowTrace_.clear();
  present();
  if (active_) Finish();
  if (counts.frames % 120 == 0) {
    // A cutaway can outlast the normal 480-frame lifetime. Keep a bounded
    // set of single images through a replay. Streamed pairs age as before.
    const auto now = std::chrono::steady_clock::now();
    size_t remaining = 96u << 20;
    std::erase_if(textures_, [&](auto& item) {
      auto& entry = item.second;
      if (counts.frames - entry.frame <= 480) return false;
      if (!entry.image || entry.spare) return true;
      if (entry.idleSince == std::chrono::steady_clock::time_point{}) entry.idleSince = now;
      if (now - entry.idleSince >= std::chrono::seconds(30)) return true;
      const auto bytes = entry.image.allocatedSize;
      if (!bytes || bytes > remaining) return true;
      remaining -= bytes;
      return false;
    });
    std::erase_if(pictures_, [&](auto& item) { return counts.frames - item.second.frame > 120; });
  }
}
void Live::Present(id<MTLCommandQueue> presenter, Image output, const std::array<uint32_t, 256>& gamma) {
  auto it = pictures_.find(shown_);
  Check(it != pictures_.end() && it->second.image, "missing swap picture");
  auto& p = it->second;
  Pass(output, nil, nullptr, true);
  auto args = Bind(0, 260 * 4);
  // The frontbuffer has guest BGR order unless the resolve already exchanged red and blue.
  args[0] = output.width;
  args[1] = output.height;
  args[2] = !p.swapped;
  args[3] = 0;
  std::memcpy(args + 4, gamma.data(), 1024);
  Keep(p.image);
  [table_ setTexture:p.image.gpuResourceID atIndex:0];
  [encoder_ setRenderPipelineState:Effect("display")];
  [encoder_ setArgumentTable:table_ atStages:MTLRenderStageVertex | MTLRenderStageFragment];
  [encoder_ drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  Submit();
  // Order the mailbox read on the presenter's queue without blocking guest draws.
  // The two Metal queues share an event. Equipment readbacks still wait on the CPU.
  auto fence = [presenter commandBuffer];
  if (fence) {
    [fence encodeWaitForEvent:event_ value:serial_];
    [fence commit];
  } else
    Wait(*frame_);
  frame_ = frame_ == frames_ ? &frames_[1] : &frames_[0];
}
}  // namespace nhl::direct::metal4
