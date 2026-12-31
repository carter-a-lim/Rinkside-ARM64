#include "live.h"
#include <stdexcept>

namespace nhl::direct::metal4 {
namespace {
MTLPixelFormat Format(unsigned f) {
  switch (f) {
    case 2:
    case 8:
    case 9:
      return MTLPixelFormatR8Unorm;
    case 6:
    case 14:
    case 50:
      return MTLPixelFormatRGBA8Unorm;
    case 7:
    case 54:
      return MTLPixelFormatRGB10A2Unorm;
    case 10:
      return MTLPixelFormatRG8Unorm;
    case 18:
    case 51:
      return MTLPixelFormatBC1_RGBA;
    case 19:
    case 52:
      return MTLPixelFormatBC2_RGBA;
    case 20:
    case 53:
      return MTLPixelFormatBC3_RGBA;
    case 22:
    case 36:
      return MTLPixelFormatR32Float;
    case 24:
      return MTLPixelFormatR16Unorm;
    case 25:
      return MTLPixelFormatRG16Unorm;
    case 26:
      return MTLPixelFormatRGBA16Unorm;
    case 30:
      return MTLPixelFormatR16Float;
    case 31:
      return MTLPixelFormatRG16Float;
    case 32:
      return MTLPixelFormatRGBA16Float;
    case 37:
      return MTLPixelFormatRG32Float;
    case 38:
      return MTLPixelFormatRGBA32Float;
    case 49:
      return MTLPixelFormatBC5_RGUnorm;
    case 59:
      return MTLPixelFormatBC4_RUnorm;
    default:
      return MTLPixelFormatInvalid;
  }
}
MTLTextureSwizzleChannels Channels(const TextureDescription& d, bool swapped) {
  auto channel = [&](int i) {
    uint32_t c = d.swizzle >> (3 * i) & 7;
    if (c >= 4) return c == 5 ? MTLTextureSwizzleOne : MTLTextureSwizzleZero;
    switch (d.format) {
      case 2:
      case 8:
      case 9:
      case 22:
      case 24:
      case 30:
      case 36:
      case 59:
        c = 0;
        break;
      case 10:
      case 25:
      case 31:
      case 37:
      case 49:
        c = std::min(c, 1u);
        break;
    }
    if (swapped && !(c & 1)) c = 2 - c;
    return MTLTextureSwizzle(MTLTextureSwizzleRed + c);
  };
  return MTLTextureSwizzleChannelsMake(channel(0), channel(1), channel(2), channel(3));
}
}  // namespace
Live::Sampler Live::GetSampler(const TextureUse& use, const uint32_t* f, const TextureDescription& d) {
  auto mag = use.mag_filter == 3 ? f[3] >> 19 & 3 : use.mag_filter;
  auto min = use.min_filter == 3 ? f[3] >> 21 & 3 : use.min_filter;
  auto mip = use.mip_filter == 3 ? f[3] >> 23 & 3 : use.mip_filter;
  auto aniso = use.aniso_filter == 7 ? f[3] >> 25 & 7 : use.aniso_filter;
  // Match the Direct default for oblique rink surfaces. Keep point-sampled effects intact.
  if (mag == 1 && min == 1 && mip != 2 && d.last_level > d.first_level) aniso = 5;
  if (aniso) mag = min = mip = 1;
  uint32_t clamp = f[0] >> 10 & 511, first = mip == 2 ? 0 : f[4] >> 2 & 15, last = mip == 2 ? 0 : f[4] >> 6 & 15;
  if ((f[1] & 63) == 22) mag = min = 1;
  // The guest's signed bias has five fractional bits. A texture can start at
  // a coarser level when the title hasn't supplied its top mip yet.
  first = std::max(first, d.first_level);
  uint32_t bias = f[4] >> 12 & 1023;
  auto& s = samplers_[mag | min << 2 | mip << 4 | aniso << 6 | clamp << 9 | (f[5] & 3) << 18 | first << 20 |
                      last << 24 | uint64_t(bias) << 32];
  if (s) return s;
  constexpr MTLSamplerAddressMode modes[] = {MTLSamplerAddressModeRepeat,
                                             MTLSamplerAddressModeMirrorRepeat,
                                             MTLSamplerAddressModeClampToEdge,
                                             MTLSamplerAddressModeMirrorClampToEdge,
                                             MTLSamplerAddressModeClampToEdge,
                                             MTLSamplerAddressModeMirrorClampToEdge,
                                             MTLSamplerAddressModeClampToBorderColor,
                                             MTLSamplerAddressModeMirrorClampToEdge};
  auto desc = [MTLSamplerDescriptor new];
  desc.supportArgumentBuffers = YES;
  desc.sAddressMode = modes[clamp & 7];
  desc.tAddressMode = modes[clamp >> 3 & 7];
  desc.rAddressMode = modes[clamp >> 6 & 7];
  desc.borderColor = (f[5] & 3) == 1 ? MTLSamplerBorderColorOpaqueWhite : MTLSamplerBorderColorTransparentBlack;
  desc.magFilter = mag == 1 ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
  desc.minFilter = min == 1 ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
  desc.mipFilter = mip == 1 ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
  desc.lodBias = float(int32_t(bias << 22) >> 22) / 32.f;
  desc.lodMinClamp = first;
  desc.lodMaxClamp = std::max(first, last);
  if (aniso > 1) desc.maxAnisotropy = std::min(1u << (aniso - 1), 16u);
  s = [device_ newSamplerStateWithDescriptor:desc];
  if (!s) throw std::runtime_error("sampler allocation failed");
  return s;
}
Live::Image Live::Upload(const TextureDescription& d, Image reusable) {
  const auto started = trace_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  ++counts.uploads;
  auto fmt = Format(d.format);
  Image image = reusable;
  if (!image) {
    auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:(fmt ? fmt : MTLPixelFormatRGBA8Unorm)
                                                                   width:d.width
                                                                  height:d.height
                                                               mipmapped:NO];
    desc.depth = d.depth;
    desc.textureType = d.shape == TextureShape::kCube ? MTLTextureTypeCube
                       : d.shape == TextureShape::k3D ? MTLTextureType3D
                                                      : MTLTextureType2D;
    desc.mipmapLevelCount = d.last_level + 1;
    desc.storageMode = MTLStorageModeShared;
    desc.usage = MTLTextureUsageShaderRead;
    if (fmt) desc.swizzle = Channels(d, false);
    image = [device_ newTextureWithDescriptor:desc];
    if (!image) throw std::runtime_error("texture allocation failed");
  } else
    ++traceCounts_.reused;
  for (uint32_t i = d.first_level; i <= d.last_level; ++i) {
    TextureLevel l;
    if (!GetTextureLevel(d, i, l)) throw std::runtime_error("bad mip layout");
    uint32_t n = UnpackedBytes(d, l);
    scratch_.resize(n);
    for (uint32_t layer = 0; layer < d.layers; ++layer) {
      if (!UnpackTexture(d, l, layer, guest_, scratch_.data())) throw std::runtime_error("texture out of bounds");
      auto w = std::max(d.width >> i, 1u), h = std::max(d.height >> i, 1u);
      if (d.format == 22) {
        for (uint32_t off = 0; off + 4 <= n; off += 4) {
          uint32_t v;
          std::memcpy(&v, scratch_.data() + off, 4);
          float value = float(double(v >> 8) / 16777215.0);
          std::memcpy(scratch_.data() + off, &value, 4);
        }
      }
      std::vector<uint32_t> rgba;
      if (!fmt && (l.depth > 1 || !DecodeToRgba(d, l, scratch_.data(), w, h, rgba)))
        throw std::runtime_error("unsupported texture " + std::to_string(d.format));
      uint32_t row = fmt ? l.width * GetTextureFormat(d.format).block_bytes : w * 4;
      const void* data = fmt ? static_cast<void*>(scratch_.data()) : static_cast<void*>(rgba.data());
      [image replaceRegion:MTLRegionMake3D(0, 0, 0, w, h, l.depth)
               mipmapLevel:i
                     slice:layer
                 withBytes:data
               bytesPerRow:row
             bytesPerImage:l.depth > 1 ? row * l.height : 0];
    }
  }
  if (trace_)
    traceCounts_.uploadUs +=
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
  return image;
}
TextureParameters Live::BindTexture(const TextureUse& use, uint32_t slot, const uint32_t* fetch, bool vertex) {
  auto table = vertex ? vsTable_ : table_;
  TextureParameters params{1, 1, 1, 0};
  TextureDescription d{};
  uint32_t f[6];
  std::memcpy(f, fetch, sizeof(f));
  Image tex = nil;
  if (d.Decode(f) && (d.shape == TextureShape::kCube) == (use.kind == TextureKind::kCube) &&
      (d.shape == TextureShape::k3D) == (use.kind == TextureKind::k3D) &&
      (d.layers == 1 || d.shape == TextureShape::kCube)) {
    uint32_t signs = 0;
    for (int i = 0; i < 4; ++i) {
      uint32_t c = d.swizzle >> (3 * i) & 7;
      auto sign = d.signs >> (2 * c) & 3;
      if (c < 4 && sign != 1) signs |= sign << (2 * i);
    }
    params = {1.f / d.width, 1.f / d.height, std::exp2(float(d.exponent)), signs | ((f[4] >> 12 & 1023) << 22)};
    auto it = pictures_.find(d.base_address);
    if (it != pictures_.end() && !d.last_level && d.layers == 1) {
      auto& p = it->second;
      if (p.width == d.width && p.height == d.height && (p.depth ? d.format == 22 : d.format == 6) &&
          // A freshly resolved shadow exists only on the GPU. A write to a
          // neighbouring range within the watched page can't replace it.
          ((p.depth && p.frame == counts.frames) ||
           Version(d.base_address, ((p.width + 31) & ~31u) * ((p.height + 31) & ~31u) * 4) <= p.version)) {
        auto& view = p.views[d.swizzle];
        if (!view)
          view = [p.image newTextureViewWithPixelFormat:p.image.pixelFormat
                                            textureType:MTLTextureType2D
                                                 levels:NSMakeRange(0, 1)
                                                 slices:NSMakeRange(0, 1)
                                                swizzle:Channels(d, p.swapped)];
        Keep(p.image);
        tex = view;
      }
    }
    if (d.format == 22) {
      if (trace_ && counts.frames % 60 < 3 && traceCounts_.depthCopies && shadowTrace_.insert(d.base_address).second) {
        auto* sh = it != pictures_.end() ? &it->second : nullptr;
        fprintf(stderr, "Shadow %llu %x %ux%u gpu=%d depth=%d image=%ux%u age=%lld mip=%u\n", counts.frames + 1,
                d.base_address, d.width, d.height, tex != nil, sh && sh->depth, sh ? sh->width : 0, sh ? sh->height : 0,
                sh ? (long long)(counts.frames - sh->frame) : -1LL, d.last_level);
      }
      if (tex)
        ++traceCounts_.depthViews;
      else
        ++traceCounts_.uploadedDepth;
    }
    if (!tex) {
      auto& entry = textures_[{f[0] & 0xffc00000, f[1] & 0xfffff4ff, f[2], f[3] & 8190, f[4] & 1020, f[5]}];
      entry.frame = counts.frames;
      const bool returning = entry.idleSince != std::chrono::steady_clock::time_point{};
      if (returning || entry.checked != generation_) {
        uint32_t a = 0, n = 0, b = 0, m = 0;
        if (!d.first_level) TextureRange(d, 0, 0, a, n);
        if (d.last_level) TextureRange(d, std::max(1u, d.first_level), d.last_level, b, m);
        // Revalidate after a long absence even if the guest recycled the
        // address without touching a page since the last command batch.
        if (returning || !entry.image || std::max(Version(a, n), Version(b, m)) > entry.version) {
          if (n) watch(a, n);
          if (m) watch(b, m);
          // Several textures share pages with dynamic data. Reuse the image when
          // those writes left the actual base level and mip chain untouched.
          uint64_t contents = 1;
          if (n) contents = HashWords(reinterpret_cast<const uint32_t*>(guest_ + a), n / 4, contents);
          if (m) contents = HashWords(reinterpret_cast<const uint32_t*>(guest_ + b), m / 4, contents);
          if (returning) {
            entry.idleSince = {};
            if (trace_) {
              if (entry.contents == contents) {
                ++traceCounts_.recovered;
                traceCounts_.recoveredBytes += entry.image.allocatedSize;
              } else {
                ++traceCounts_.refreshed;
              }
            }
          }
          if (!entry.image || entry.contents != contents) {
            // Movie planes and other streamed textures change frequently.
            // The same address can also change within one command buffer.
            // Only recycle an identical descriptor after its final GPU use.
            Image reusable = nil;
            if (entry.image && entry.lastUse <= completed_) {
              reusable = entry.image;
            } else if (entry.spare && entry.spareUse <= completed_) {
              reusable = entry.spare;
            }
            auto next = Upload(d, reusable);
            if (entry.image && reusable != entry.image) {
              entry.spare = entry.image;
              entry.spareUse = entry.lastUse;
            }
            entry.image = next;
            entry.contents = contents;
          }
          entry.version = generation_;
        }
        entry.checked = generation_;
      }
      entry.lastUse = serial_ + 1;
      tex = entry.image;
    }
  }
  if (!tex) {
    auto& blank = blank_[int(use.kind)];
    if (!blank) {
      auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                     width:1
                                                                    height:1
                                                                 mipmapped:NO];
      desc.textureType = use.kind == TextureKind::kCube ? MTLTextureTypeCube
                         : use.kind == TextureKind::k3D ? MTLTextureType3D
                                                        : MTLTextureType2D;
      desc.storageMode = MTLStorageModeShared;
      blank = [device_ newTextureWithDescriptor:desc];
      uint32_t zero = 0;
      for (unsigned i = 0; i < (use.kind == TextureKind::kCube ? 6u : 1u); ++i)
        [blank replaceRegion:MTLRegionMake2D(0, 0, 1, 1)
                 mipmapLevel:0
                       slice:i
                   withBytes:&zero
                 bytesPerRow:4
               bytesPerImage:0];
    }
    tex = blank;
  }
  Keep(tex);
  [table setTexture:tex.gpuResourceID atIndex:slot];
  [table setSamplerState:GetSampler(use, f, d).gpuResourceID atIndex:slot];
  return params;
}
}  // namespace nhl::direct::metal4
