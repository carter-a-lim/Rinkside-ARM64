#include "renderer.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

#include "vulkan_functions.h"

namespace nhl::direct {
namespace {

double WallSeconds() {
  return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// NHL_DIRECT_TIMING=<file>: one line per shader conversion, SPIR-V compile, pipeline creation, image creation and
// texture upload, with wall time and cost in ms (diagnostic; off unless set).
bool TimingEnabled() {
  static const bool enabled = [] {
    const char* timing = std::getenv("NHL_DIRECT_TIMING");
    const char* csv = std::getenv("NHL_DIRECT_FRAME_CSV");
    return (timing && *timing) || (csv && *csv);
  }();
  return enabled;
}

void TimingLog(const char* format, ...) {
  static const char* path = std::getenv("NHL_DIRECT_TIMING");
  if (!path || !*path) return;
  static std::FILE* file = std::fopen(path, "w");
  if (!file) return;
  static std::mutex mutex;
  std::lock_guard lock(mutex);
  va_list args;
  va_start(args, format);
  std::vfprintf(file, format, args);
  va_end(args);
  std::fputc(10, file);
  std::fflush(file);
}

void FreeSlabBlock(std::map<VkDeviceSize, VkDeviceSize>& free, VkDeviceSize offset, VkDeviceSize size) {
  auto it = free.emplace(offset, size).first;
  if (it != free.begin()) {
    auto before = std::prev(it);
    if (before->first + before->second == it->first) {
      before->second += it->second;
      free.erase(it);
      it = before;
    }
  }
  auto after = std::next(it);
  if (after != free.end() && it->first + it->second == after->first) {
    it->second += after->second;
    free.erase(after);
  }
}

std::array<uint64_t, 2> ShaderKey(const ShaderCode& code, const ConvertOptions& options) {
  return {code.hash, uint64_t(code.stage) | uint64_t(uint8_t(options.pixel_position_register)) << 8 | uint64_t(options.alpha_to_mask_samples) << 16 |
                         uint64_t(options.extra_outputs | options.centroid_inputs) << 32};
}

std::string RecipeKey(const std::array<uint32_t, 4>& state, VkFormat depth_format, const ShaderCode& vertex, const ConvertOptions& vertex_options,
                      const ShaderCode* pixel, const ConvertOptions* pixel_options) {
  const std::array<uint64_t, 2> v = ShaderKey(vertex, vertex_options);
  const std::array<uint64_t, 2> p = pixel ? ShaderKey(*pixel, *pixel_options) : std::array<uint64_t, 2>{0, 0};
  std::ostringstream out;
  out << state[0] << '.' << state[1] << '.' << state[2] << '.' << state[3] << '.' << int(depth_format) << '.' << v[0] << ':' << v[1] << '.' << p[0] << ':' << p[1];
  return out.str();
}

// The game clears with one shader pair that draws rectangles of a single colour.
constexpr uint32_t kRectangles = 8, kQuads = 13;
constexpr VkFormat kColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkDeviceSize kIndexHeapSize = 64u << 20;
constexpr uint32_t kMaxQuads = 16384;
constexpr uint32_t kSmallSets = 256;
constexpr uint64_t kUnusedFrames = 1000;

float Float(uint32_t bits) { return std::bit_cast<float>(bits); }

struct HostFormat {
  VkFormat format;
  uint8_t swizzle[4];  // Which stored component gives x, y, z and w.
};
HostFormat GetHostFormat(uint32_t format) {
  switch (format) {
    case 2: case 8: case 9: return {VK_FORMAT_R8_UNORM, {0, 0, 0, 0}};
    case 3: return {VK_FORMAT_A1R5G5B5_UNORM_PACK16, {2, 1, 0, 3}};
    case 4: return {VK_FORMAT_R5G6B5_UNORM_PACK16, {2, 1, 0, 0}};
    case 6: case 14: case 50: return {VK_FORMAT_R8G8B8A8_UNORM, {0, 1, 2, 3}};
    case 7: case 54: return {VK_FORMAT_A2B10G10R10_UNORM_PACK32, {0, 1, 2, 3}};
    case 10: return {VK_FORMAT_R8G8_UNORM, {0, 1, 1, 1}};
    case 15: return {VK_FORMAT_R4G4B4A4_UNORM_PACK16, {3, 2, 1, 0}};
    case 18: case 51: return {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, {0, 1, 2, 3}};
    case 19: case 52: return {VK_FORMAT_BC2_UNORM_BLOCK, {0, 1, 2, 3}};
    case 20: case 53: return {VK_FORMAT_BC3_UNORM_BLOCK, {0, 1, 2, 3}};
    case 22: return {VK_FORMAT_R32_SFLOAT, {0, 0, 0, 0}};
    case 24: return {VK_FORMAT_R16_UNORM, {0, 0, 0, 0}};
    case 25: return {VK_FORMAT_R16G16_UNORM, {0, 1, 1, 1}};
    case 26: return {VK_FORMAT_R16G16B16A16_UNORM, {0, 1, 2, 3}};
    case 30: return {VK_FORMAT_R16_SFLOAT, {0, 0, 0, 0}};
    case 31: return {VK_FORMAT_R16G16_SFLOAT, {0, 1, 1, 1}};
    case 32: return {VK_FORMAT_R16G16B16A16_SFLOAT, {0, 1, 2, 3}};
    case 36: return {VK_FORMAT_R32_SFLOAT, {0, 0, 0, 0}};
    case 37: return {VK_FORMAT_R32G32_SFLOAT, {0, 1, 1, 1}};
    case 38: return {VK_FORMAT_R32G32B32A32_SFLOAT, {0, 1, 2, 3}};
    case 49: return {VK_FORMAT_BC5_UNORM_BLOCK, {0, 1, 1, 1}};
    case 59: return {VK_FORMAT_BC4_UNORM_BLOCK, {0, 0, 0, 0}};
    default: return {VK_FORMAT_UNDEFINED, {}};
  }
}
bool IsFloatFormat(uint32_t format) { return format >= 30 && format <= 38; }

VkComponentMapping Swizzle(uint32_t swizzle, const uint8_t (&stored)[4], bool swapped) {
  VkComponentSwizzle out[4];
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t from = swizzle >> (3 * i) & 7;
    if (from < 4) {
      uint32_t component = stored[from];
      if (swapped && component != 1 && component != 3) component = 2 - component;
      out[i] = VkComponentSwizzle(VK_COMPONENT_SWIZZLE_R + component);
    } else {
      out[i] = from == 5 ? VK_COMPONENT_SWIZZLE_ONE : VK_COMPONENT_SWIZZLE_ZERO;
    }
  }
  return {out[0], out[1], out[2], out[3]};
}

struct Rect { int32_t left, top, right, bottom; };

int32_t Signed15(uint32_t value) { return int32_t(value << 17) >> 17; }

Rect WindowOffset(const CommandReader& state) {
  const uint32_t v = state.Register(0x2080);
  return {Signed15(v), Signed15(v >> 16), 0, 0};
}

Rect Scissor(const CommandReader& state) {
  const uint32_t tl = state.Register(0x2081), br = state.Register(0x2082);
  Rect r{int32_t(tl & 0x3FFF), int32_t(tl >> 16 & 0x3FFF), int32_t(br & 0x3FFF), int32_t(br >> 16 & 0x3FFF)};
  if (!(tl >> 31)) {
    const Rect offset = WindowOffset(state);
    r.left += offset.left, r.right += offset.left;
    r.top += offset.top, r.bottom += offset.top;
  }
  const uint32_t screen_tl = state.Register(0x200E), screen_br = state.Register(0x200F);
  r.left = std::max({r.left, Signed15(screen_tl), 0});
  r.top = std::max({r.top, Signed15(screen_tl >> 16), 0});
  r.right = std::max(std::min({r.right, Signed15(screen_br), int32_t(state.Register(0x2000) & 0x3FFF)}), r.left);
  r.bottom = std::max(std::min(r.bottom, Signed15(screen_br >> 16)), r.top);
  return r;
}

// Vertices of a rectangle draw or a copy, in target pixels.
Rect RectangleFrom(const CommandReader& state, uint32_t stride, float* rest) {
  const uint32_t* fetch = state.registers() + reg::kFetchConstants;
  const uint32_t at = fetch[0] & kMemoryMask & ~3u;
  float v[3][7] = {};
  if (at + 3 * stride * 4 <= kMemorySize)
    for (uint32_t i = 0; i < 3; ++i)
      for (uint32_t k = 0; k < stride; ++k) {
        uint32_t word;
        std::memcpy(&word, state.memory() + at + (i * stride + k) * 4, 4);
        v[i][k] = Float(SwapEndian(word, fetch[1] & 3));
      }
  const float half = state.Register(0x2302) & 1 ? 0.0f : 0.5f;
  auto edge = [&](float value) { return int32_t(std::ceil(value + half - 0.5f)); };
  Rect r{edge(std::min({v[0][0], v[1][0], v[2][0]})), edge(std::min({v[0][1], v[1][1], v[2][1]})),
         edge(std::max({v[0][0], v[1][0], v[2][0]})), edge(std::max({v[0][1], v[1][1], v[2][1]}))};
  if (rest)
    for (uint32_t k = 2; k < stride; ++k) rest[k - 2] = v[0][k];
  if (state.Register(0x2205) >> 16 & 1) {
    const Rect offset = WindowOffset(state);
    r.left += offset.left, r.right += offset.left;
    r.top += offset.top, r.bottom += offset.top;
  }
  const Rect scissor = Scissor(state);
  r.left = std::clamp(r.left, scissor.left, scissor.right);
  r.right = std::clamp(r.right, scissor.left, scissor.right);
  r.top = std::clamp(r.top, scissor.top, scissor.bottom);
  r.bottom = std::clamp(r.bottom, scissor.top, scissor.bottom);
  return r;
}

uint32_t SamplesX(uint32_t samples) { return samples == 4 ? 2 : 1; }
uint32_t SamplesY(uint32_t samples) { return samples >= 2 ? 2 : 1; }

// Bytes a texture's levels can occupy, for noticing changes.
void TextureRange(const TextureDescription& t, uint32_t first, uint32_t last, uint32_t& address, uint32_t& size) {
  TextureLevel a, b;
  address = size = 0;
  if (!GetTextureLevel(t, first, a) || !GetTextureLevel(t, last, b)) return;
  address = a.address;
  size = uint32_t(std::min<uint64_t>(uint64_t(b.address) + uint64_t(b.layer_bytes) * t.layers, kMemorySize) - a.address);
}

}  // namespace

bool Renderer::Check(VkResult result, const char* what) {
  if (result == VK_SUCCESS) return true;
  Problem(std::string("Vulkan error in ") + what);
  ok_ = false;
  return false;
}

uint32_t Renderer::MemoryType(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) const {
  for (uint32_t i = 0; i < memory_types_.memoryTypeCount; ++i) {
    const VkMemoryPropertyFlags has = memory_types_.memoryTypes[i].propertyFlags;
    if (bits >> i & 1 && (has & want) == want && !(has & avoid)) return i;
  }
  return ~0u;
}

Renderer::Memory Renderer::MakeBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool host, bool fast) {
  Memory m;
  m.size = size;
  VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  info.size = size;
  info.usage = usage;
  if (!Check(vkCreateBuffer(device_.device, &info, nullptr, &m.buffer), "create buffer")) return m;
  VkMemoryRequirements needs;
  vkGetBufferMemoryRequirements(device_.device, m.buffer, &needs);
  constexpr VkMemoryPropertyFlags kHost = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  uint32_t type = ~0u;
  if (!host) type = MemoryType(needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  else if (fast && !device_.no_fast_memory) type = MemoryType(needs.memoryTypeBits, kHost | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  allocate.allocationSize = needs.size;
  allocate.memoryTypeIndex = type;
  // Many cards have only 256 MB of their own memory that the processor can write to, shared by all programs. When it is
  // full, normal memory does as well.
  if (type == ~0u || vkAllocateMemory(device_.device, &allocate, nullptr, &m.memory) != VK_SUCCESS) {
    m.memory = VK_NULL_HANDLE;
    type = host ? MemoryType(needs.memoryTypeBits, kHost, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) : ~0u;
    if (type == ~0u) type = MemoryType(needs.memoryTypeBits, host ? kHost : 0);
    allocate.memoryTypeIndex = type;
    if (!Check(vkAllocateMemory(device_.device, &allocate, nullptr, &m.memory), "allocate buffer")) return m;
  }
  vkBindBufferMemory(device_.device, m.buffer, m.memory, 0);
  if (host) vkMapMemory(device_.device, m.memory, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&m.data));
  return m;
}

Renderer::Image Renderer::MakeImage(VkFormat format, uint32_t width, uint32_t height, uint32_t depth, uint32_t layers,
                                    uint32_t levels, uint32_t samples, VkImageUsageFlags usage, bool is_3d, bool cube) {
  const auto timing_from = std::chrono::steady_clock::now();
  Image image;
  image.id = ++image_ids_;
  image.format = format;
  image.width = width;
  image.height = height;
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  info.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
  info.imageType = is_3d ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
  info.format = format;
  info.extent = {width, height, depth};
  info.mipLevels = levels;
  info.arrayLayers = layers;
  info.samples = VkSampleCountFlagBits(samples);
  info.usage = usage;
  if (!Check(vkCreateImage(device_.device, &info, nullptr, &image.image), "create image")) return image;
  const auto create_to = std::chrono::steady_clock::now();
  VkMemoryRequirements needs;
  vkGetImageMemoryRequirements(device_.device, image.image, &needs);
  const uint32_t memory_type = MemoryType(needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  bool bound = false;
  if (memory_type != ~0u) {
    for (int attempt = 0; attempt < 2 && !bound; ++attempt) {
      for (size_t index = 0; index < image_slabs_.size() && !bound; ++index) {
        ImageSlab& slab = image_slabs_[index];
        if (slab.memory_type != memory_type) continue;
        for (auto it = slab.free.begin(); it != slab.free.end(); ++it) {
          const VkDeviceSize aligned = (it->first + needs.alignment - 1) / needs.alignment * needs.alignment;
          const VkDeviceSize gap = aligned - it->first;
          if (gap >= it->second || it->second - gap < needs.size) continue;
          if (vkBindImageMemory(device_.device, image.image, slab.memory, aligned) != VK_SUCCESS) continue;
          const VkDeviceSize start = it->first, length = it->second;
          slab.free.erase(it);
          if (gap) slab.free[start] = gap;
          if (gap + needs.size < length) slab.free[aligned + needs.size] = length - gap - needs.size;
          image.memory = slab.memory;
          image.slab = uint32_t(index);
          image.slab_offset = aligned;
          image.slab_size = needs.size;
          bound = true;
          break;
        }
      }
      if (!bound && attempt == 0) {
        const VkDeviceSize slab_size = std::max<VkDeviceSize>(16u << 20, needs.size + needs.alignment);
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocate.allocationSize = slab_size;
        allocate.memoryTypeIndex = memory_type;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        if (vkAllocateMemory(device_.device, &allocate, nullptr, &memory) == VK_SUCCESS) {
          image_slabs_.push_back(ImageSlab{memory, slab_size, memory_type, {}});
          image_slabs_.back().free[0] = slab_size;
        }
      }
    }
  }
  if (!bound) {
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = needs.size;
    allocate.memoryTypeIndex = memory_type;
    if (Check(vkAllocateMemory(device_.device, &allocate, nullptr, &image.memory), "allocate image"))
      vkBindImageMemory(device_.device, image.image, image.memory, 0);
  }
  const auto alloc_to = std::chrono::steady_clock::now();
  const auto bind_to = alloc_to;
  const double ms = std::chrono::duration<double, std::milli>(bind_to - timing_from).count();
  counts_.image_seconds += ms / 1000.0;
  if (ms >= 0.5)
    TimingLog("t=%.3f event=image_create id=%llu %ux%ux%u fmt=%d samples=%u ms=%.3f create_ms=%.3f alloc_ms=%.3f bind_ms=%.3f bytes=%llu",
              WallSeconds(), (unsigned long long)image.id, width, height, depth, int(format), samples, ms,
              std::chrono::duration<double, std::milli>(create_to - timing_from).count(),
              std::chrono::duration<double, std::milli>(alloc_to - create_to).count(),
              std::chrono::duration<double, std::milli>(bind_to - alloc_to).count(), (unsigned long long)needs.size);
  return image;
}

Renderer::Image Renderer::MakeScaled(VkFormat format, uint32_t width, uint32_t height, uint32_t samples, VkImageUsageFlags usage) {
  Image image = MakeImage(format, (width * settings.scale_halves + 1) >> 1, (height * settings.scale_halves + 1) >> 1, 1, 1, 1, samples, usage, false, false);
  image.width = width;
  image.height = height;
  return image;
}

VkImageView Renderer::MakeView(const Image& image, VkImageViewType type, VkImageAspectFlags aspect, VkComponentMapping swizzle) {
  VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  info.image = image.image;
  info.viewType = type;
  info.format = image.format;
  info.components = swizzle;
  info.subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
  VkImageView view = VK_NULL_HANDLE;
  Check(vkCreateImageView(device_.device, &info, nullptr, &view), "create view");
  return view;
}

void Renderer::FreeImageMemory(Image& image) {
  if (!image.memory) return;
  if (image.slab != ~0u && image.slab < image_slabs_.size())
    FreeSlabBlock(image_slabs_[image.slab].free, image.slab_offset, image.slab_size);
  else
    vkFreeMemory(device_.device, image.memory, nullptr);
  image.memory = VK_NULL_HANDLE;
  image.slab = ~0u;
}

void Renderer::Destroy(Image& image) {
  if (image.view) vkDestroyImageView(device_.device, image.view, nullptr);
  if (image.image) vkDestroyImage(device_.device, image.image, nullptr);
  FreeImageMemory(image);
  image = {};
}

Renderer::Renderer(const RendererDevice& device, ShaderCompiler compiler, RendererHost host, const std::vector<uint8_t>& pipelines)
    : device_(device), compiler_(std::move(compiler)), host_(std::move(host)), page_version_(kPages, 1), page_stale_(kPages, 1), page_heat_(kPages, 0), page_round_(kPages, 0),
      page_frame_(kPages, ~0ull), page_staging_(kPages) {
  if (const char* e = std::getenv("NHL_DIRECT_RANGE_CHECK")) range_check_ = *e && *e != '0';
  if (const char* e = std::getenv("NHL_DIRECT_DIAG")) diag_ = *e && *e != '0';
  if (const char* e = std::getenv("NHL_DIRECT_PIPELINE_LOG")) pipeline_log_on_ = *e && *e != '0';
  limits_ = {};
  if (!LoadVulkanFunctions(device_.functions, device_.instance, device_.device)) {
    Problem("Vulkan 1.3 functions missing");
    return;
  }
  ok_ = true;
  VkPhysicalDeviceProperties properties;
  vkGetPhysicalDeviceProperties(device_.physical, &properties);
  limits_ = properties.limits;
  timestamp_period_ = properties.limits.timestampPeriod;
  vkGetPhysicalDeviceMemoryProperties(device_.physical, &memory_types_);
  markers_ = MakeBuffer(VkDeviceSize(kGpuMarkers) * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, false);
  if (markers_.data) std::memset(markers_.data, 0xFF, size_t(kGpuMarkers) * 4);
  marker_text_.assign(kGpuMarkers, {});
  VkFormatProperties depth_format;
  vkGetPhysicalDeviceFormatProperties(device_.physical, VK_FORMAT_R32_SFLOAT, &depth_format);
  depth_blends_ = depth_format.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;

  constexpr VkShaderStageFlags kVertex = VK_SHADER_STAGE_VERTEX_BIT, kPixel = VK_SHADER_STAGE_FRAGMENT_BIT;
  const VkDescriptorSetLayoutBinding parameters[] = {
      {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4, kVertex | kPixel, nullptr},
      {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, kVertex, nullptr},
      {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, kVertex, nullptr},
      {3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, kPixel, nullptr},
      {4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, kPixel, nullptr}};
  VkDescriptorSetLayoutCreateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  set.bindingCount = 5;
  set.pBindings = parameters;
  Check(vkCreateDescriptorSetLayout(device_.device, &set, nullptr, &parameter_layout_), "descriptor layout");

  const uint32_t table_sizes[3] = {kTableSize, 64, 1024};
  VkDescriptorSetLayoutBinding tables[3];
  VkDescriptorBindingFlags flags[3];
  for (uint32_t i = 0; i < 3; ++i) {
    tables[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, table_sizes[i], kVertex | kPixel, nullptr};
    flags[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
               VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
  }
  VkDescriptorSetLayoutBindingFlagsCreateInfo flag_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
  flag_info.bindingCount = 3;
  flag_info.pBindingFlags = flags;
  set.pNext = &flag_info;
  set.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
  set.bindingCount = 3;
  set.pBindings = tables;
  Check(vkCreateDescriptorSetLayout(device_.device, &set, nullptr, &table_layout_), "table layout");

  const VkDescriptorPoolSize parameter_sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 256},
                                                  {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 256}};
  VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pool.maxSets = 64;
  pool.poolSizeCount = 2;
  pool.pPoolSizes = parameter_sizes;
  Check(vkCreateDescriptorPool(device_.device, &pool, nullptr, &parameter_pool_), "descriptor pool");
  const VkDescriptorPoolSize table_size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kTableSize + 64 + 1024};
  pool.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
  pool.maxSets = 1;
  pool.poolSizeCount = 1;
  pool.pPoolSizes = &table_size;
  Check(vkCreateDescriptorPool(device_.device, &pool, nullptr, &table_pool_), "table pool");
  VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  allocate.descriptorPool = table_pool_;
  allocate.descriptorSetCount = 1;
  allocate.pSetLayouts = &table_layout_;
  Check(vkAllocateDescriptorSets(device_.device, &allocate, &table_), "texture table");

  const VkDescriptorSetLayout layouts[] = {parameter_layout_, table_layout_};
  VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  layout.setLayoutCount = 2;
  layout.pSetLayouts = layouts;
  Check(vkCreatePipelineLayout(device_.device, &layout, nullptr, &layout_), "pipeline layout");
  const VkDescriptorSetLayoutBinding copy[] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, kPixel, nullptr},
                                               {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, kPixel, nullptr}};
  VkDescriptorSetLayoutCreateInfo copy_set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  copy_set.bindingCount = 2;
  copy_set.pBindings = copy;
  Check(vkCreateDescriptorSetLayout(device_.device, &copy_set, nullptr, &copy_layout_), "copy layout");
  const VkPushConstantRange range{kPixel, 0, 16};
  layout.setLayoutCount = 1;
  layout.pSetLayouts = &copy_layout_;
  layout.pushConstantRangeCount = 1;
  layout.pPushConstantRanges = &range;
  Check(vkCreatePipelineLayout(device_.device, &layout, nullptr, &copy_pipeline_layout_), "copy pipeline layout");
  VkPipelineCacheCreateInfo cache{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
  // The driver checks that the data is its own.
  cache.initialDataSize = pipelines.size();
  cache.pInitialData = pipelines.data();
  vkCreatePipelineCache(device_.device, &cache, nullptr, &pipeline_cache_);

  for (Frame& frame : frames_) {
    VkCommandPoolCreateInfo commands{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    commands.queueFamilyIndex = device_.queue_family;
    commands.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    Check(vkCreateCommandPool(device_.device, &commands, nullptr, &frame.pool), "command pool");
    VkCommandBufferAllocateInfo buffers{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    buffers.commandPool = frame.pool;
    buffers.commandBufferCount = 2;
    VkCommandBuffer made[2] = {};
    Check(vkAllocateCommandBuffers(device_.device, &buffers, made), "command buffers");
    frame.uploads = made[0];
    frame.commands = made[1];
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    Check(vkCreateFence(device_.device, &fence, nullptr, &frame.fence), "fence");
    const VkDescriptorPoolSize few[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSmallSets}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSmallSets}};
    pool.flags = 0;
    pool.maxSets = kSmallSets;
    pool.poolSizeCount = 2;
    pool.pPoolSizes = few;
    Check(vkCreateDescriptorPool(device_.device, &pool, nullptr, &frame.small_pool), "small descriptor pool");
    VkQueryPoolCreateInfo times{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    times.queryType = VK_QUERY_TYPE_TIMESTAMP;
    times.queryCount = 2 + kMarks;
    Check(vkCreateQueryPool(device_.device, &times, nullptr, &frame.times), "timer");
  }
  gpu_guest_ = MakeBuffer(kMemorySize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false, false);
  index_heap_ = MakeBuffer(kIndexHeapSize, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, true, true);
  quads_ = MakeBuffer(kMaxQuads * 6 * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, true, true);
  if (quads_.data)
    for (uint32_t i = 0; i < kMaxQuads; ++i) {
      const uint32_t corners[6] = {i * 4, i * 4 + 1, i * 4 + 2, i * 4, i * 4 + 2, i * 4 + 3};
      std::memcpy(quads_.data + i * 24, corners, 24);
    }
  // Entry 0 of each table is for draws without a usable texture, so it must always exist.
  BeginFrame();
  for (uint32_t kind = 0; kind < 3; ++kind) {
    const bool is_3d = TextureKind(kind) == TextureKind::k3D, cube = TextureKind(kind) == TextureKind::kCube;
    Image& image = blank_[kind] = MakeImage(kColorFormat, 1, 1, 1, cube ? 6 : 1, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, is_3d, cube);
    image.view = MakeView(image, cube ? VK_IMAGE_VIEW_TYPE_CUBE : is_3d ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, {});
    Barrier(now_->uploads, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearColorValue black{};
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, cube ? 6u : 1u};
    vkCmdClearColorImage(now_->uploads, image.image, image.layout, &black, 1, &all);
    Barrier(now_->uploads, image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    static const uint32_t kNoFetch[6] = {};
    SetTable(kind, 0, GetSampler(kNoFetch, 0), image.view);
    table_used_[kind] = 1;
  }
  Submit();
  // Leaves most of the processor to the game.
  for (uint32_t i = 0; i < std::clamp(std::thread::hardware_concurrency() / 3, 1u, 4u); ++i) workers_.emplace_back([this] { Work(); });
}

Renderer::~Renderer() {
  {
    std::lock_guard lock(work_mutex_);
    stopping_ = true;
    work_.clear();
  }
  work_ready_.notify_all();
  for (std::thread& worker : workers_) worker.join();
  VkDevice d = device_.device;
  if (!limits_.maxImageDimension2D) return;  // Nothing was made.
  WaitForGpu();
  auto free = [&](Memory& m) {
    vkDestroyBuffer(d, m.buffer, nullptr);
    vkFreeMemory(d, m.memory, nullptr);
  };
  for (Frame& frame : frames_) {
    for (Image& image : frame.dead_images) Destroy(image);
    for (VkImageView view : frame.dead_views) vkDestroyImageView(d, view, nullptr);
    for (Ring* ring : {&frame.parameters, &frame.staging})
      for (Memory& block : ring->blocks) free(block);
    vkDestroyFence(d, frame.fence, nullptr);
    vkDestroyDescriptorPool(d, frame.small_pool, nullptr);
    vkDestroyQueryPool(d, frame.times, nullptr);
    vkDestroyCommandPool(d, frame.pool, nullptr);
  }
  for (Image& image : blank_) Destroy(image);
  for (auto& [key, target] : targets_) Destroy(target->image);
  for (auto& [key, copy] : copies_) Destroy(copy->image);
  for (auto& [key, texture] : textures_) Destroy(texture->image);
  for (auto& [key, binding] : bindings_) vkDestroyImageView(d, binding->view, nullptr);
  for (ImageSlab& slab : image_slabs_)
    if (slab.memory) vkFreeMemory(d, slab.memory, nullptr);
  image_slabs_.clear();
  for (auto& [key, sampler] : samplers_) vkDestroySampler(d, sampler, nullptr);
  for (auto& [key, pipeline] : pipelines_) vkDestroyPipeline(d, pipeline->handle, nullptr);
  for (auto& [key, pipeline] : depth_copies_) vkDestroyPipeline(d, pipeline, nullptr);
  vkDestroyPipeline(d, present_pipeline_, nullptr);
  for (auto& [key, shader] : shaders_) vkDestroyShaderModule(d, shader->module, nullptr);
  free(gpu_guest_);
  free(index_heap_);
  free(quads_);
  vkDestroyPipelineCache(d, pipeline_cache_, nullptr);
  vkDestroyPipelineLayout(d, layout_, nullptr);
  vkDestroyPipelineLayout(d, copy_pipeline_layout_, nullptr);
  vkDestroyDescriptorPool(d, parameter_pool_, nullptr);
  vkDestroyDescriptorPool(d, table_pool_, nullptr);
  vkDestroyDescriptorSetLayout(d, parameter_layout_, nullptr);
  vkDestroyDescriptorSetLayout(d, table_layout_, nullptr);
  vkDestroyDescriptorSetLayout(d, copy_layout_, nullptr);
}

// Frames.

Renderer::Slice Renderer::Take(Ring& ring, VkDeviceSize size, VkDeviceSize alignment, bool parameters) {
  for (;;) {
    if (ring.block < ring.blocks.size()) {
      Memory& block = ring.blocks[ring.block];
      const VkDeviceSize at = (ring.used + alignment - 1) & ~(alignment - 1);
      if (at + size <= block.size) {
        ring.used = at + size;
        return {block.data + at, block.buffer, at, ring.block};
      }
      ++ring.block;
      ring.used = 0;
      continue;
    }
    const VkDeviceSize bytes = std::max<VkDeviceSize>(size, parameters ? 16u << 20 : 32u << 20);
    ring.blocks.push_back(MakeBuffer(bytes, parameters ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, parameters));
    if (!parameters) continue;
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = parameter_pool_;
    allocate.descriptorSetCount = 1;
    allocate.pSetLayouts = &parameter_layout_;
    VkDescriptorSet set = VK_NULL_HANDLE;
    Check(vkAllocateDescriptorSets(device_.device, &allocate, &set), "parameter set");
    now_->sets.push_back(set);
    // Kept under the 128 MiB many drivers (phones, Adreno) allow; a larger range reads as all zeros.
    VkDescriptorBufferInfo memory[4];
    for (uint32_t i = 0; i < 4; ++i) memory[i] = {gpu_guest_.buffer, VkDeviceSize(i) * (kMemorySize / 4), kMemorySize / 4};
    // The largest block: 96 fetches, 32 textures, bools, loops and 256 constants.
    const VkDescriptorBufferInfo block{ring.blocks.back().buffer, 0, std::min<VkDeviceSize>(limits_.maxUniformBufferRange, 16384)};
    const VkDescriptorBufferInfo few{ring.blocks.back().buffer, 0, 64};
    VkWriteDescriptorSet writes[5];
    for (uint32_t i = 0; i < 5; ++i) {
      writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
      writes[i].dstSet = set;
      writes[i].dstBinding = i;
      writes[i].descriptorCount = i == 0 ? 4 : 1;
      writes[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[i].pBufferInfo = i == 0 ? memory : i == 2 || i == 3 ? &block : &few;
    }
    vkUpdateDescriptorSets(device_.device, 5, writes, 0, nullptr);
  }
}

void Renderer::BeginFrame() {
  if (now_) return;
  now_ = &frames_[frame_ % kFrames];
  trace_.clear();
  skipping_ = false;
  if (now_->submitted) {
    const auto start = std::chrono::steady_clock::now();
    Check(WaitFence(now_->fence), "wait for frame");
    counts_.waited += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    vkResetFences(device_.device, 1, &now_->fence);
    now_->submitted = false;
    uint64_t times[2];
    if (vkGetQueryPoolResults(device_.device, now_->times, 0, 2, sizeof(times), times, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
      counts_.gpu_seconds += double(times[1] - times[0]) * timestamp_period_ * 1e-9;
    if (!now_->marks.empty()) {
      std::vector<uint64_t> at(now_->marks.size() + 1);
      vkGetQueryPoolResults(device_.device, now_->times, 2, uint32_t(now_->marks.size()), now_->marks.size() * 8, at.data(), 8, VK_QUERY_RESULT_64_BIT);
      at.back() = times[1];
      auto add = [&](const std::string& what, uint64_t ticks) {
        auto& [seconds, count] = pass_seconds_[what];
        seconds += double(ticks) * timestamp_period_ * 1e-9, ++count;
      };
      add("uploads", at[0] - times[0]);
      for (size_t i = 0; i < now_->marks.size(); ++i) add(now_->marks[i], at[i + 1] - at[i]);
      now_->marks.clear();
    }
  }
  if (index_used_ > kIndexHeapSize / 4 * 3) {
    WaitForGpu();
    indices_.clear();
    index_used_ = 0;
  }
  for (Image& image : now_->dead_images) Destroy(image);
  for (VkImageView view : now_->dead_views) vkDestroyImageView(device_.device, view, nullptr);
  now_->dead_images.clear();
  now_->dead_views.clear();
  for (Ring* ring : {&now_->parameters, &now_->staging}) ring->block = 0, ring->used = 0;
  // Loading a match needs far more than playing it.
  for (std::vector<Memory>& blocks = now_->staging.blocks; blocks.size() > 2; blocks.pop_back()) {
    vkDestroyBuffer(device_.device, blocks.back().buffer, nullptr);
    vkFreeMemory(device_.device, blocks.back().memory, nullptr);
  }
  vkResetDescriptorPool(device_.device, now_->small_pool, 0);
  vkResetCommandPool(device_.device, now_->pool, 0);
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(now_->uploads, &begin);
  vkBeginCommandBuffer(now_->commands, &begin);
  vkCmdResetQueryPool(now_->uploads, now_->times, 0, 2 + kMarks);
  vkCmdWriteTimestamp(now_->uploads, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, now_->times, 0);
  bound_ = {};
  if (frame_ % 256 == 255) DropUnused();
}

// Forgets textures that have not been drawn for a while. Players and arenas change from match to match.
void Renderer::DropUnused() {
  if (frame_ < kUnusedFrames) return;
  const uint64_t oldest = frame_ - kUnusedFrames;
  std::fill(std::begin(recent_bindings_), std::end(recent_bindings_), nullptr);
  // Bindings first: each use of one is a use of its texture as well.
  std::erase_if(bindings_, [&](auto& entry) {
    Binding& binding = *entry.second;
    if (binding.checked == ~0ull || binding.checked >> 16 >= oldest) return false;
    if (binding.view) {
      now_->dead_views.push_back(binding.view);
      table_free_[int(binding.kind)].push_back({frame_, binding.index});
    }
    return true;
  });
  std::erase_if(textures_, [&](auto& entry) {
    if (entry.second->checked != ~0ull && entry.second->checked >= oldest) return false;
    if (entry.second->image.image) now_->dead_images.push_back(entry.second->image);
    return true;
  });
}

// Adreno's vkWaitForFences can stay blocked although the fence has signaled (vkGetFenceStatus already says
// VK_SUCCESS). Give every wait a time limit and look at the fence status when it runs out.
VkResult Renderer::WaitFence(VkFence fence) {
  for (;;) {
    const VkResult result = vkWaitForFences(device_.device, 1, &fence, VK_TRUE, 1'000'000ull);
    if (result != VK_TIMEOUT) return result;
    const VkResult status = vkGetFenceStatus(device_.device, fence);
    if (status != VK_NOT_READY) return status;
  }
}

void Renderer::WaitForGpu() {
  for (Frame& frame : frames_)
    if (frame.submitted) Check(WaitFence(frame.fence), "wait for GPU");
}

void Renderer::Submit() {
  if (!now_) return;
  struct Timer {
    std::chrono::steady_clock::time_point from;
    double& target;
    explicit Timer(double& t) : target(t) { if (TimingEnabled()) from = std::chrono::steady_clock::now(); }
    ~Timer() { if (TimingEnabled()) target += std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count(); }
  } timer(counts_.submit_seconds);
  EndPass();
  GpuMarker("end of frame " + std::to_string(frame_));
  if (pipeline_log_on_ && !frame_pipes_.empty()) {
    std::sort(frame_pipes_.begin(), frame_pipes_.end());
    frame_pipes_.erase(std::unique(frame_pipes_.begin(), frame_pipes_.end()), frame_pipes_.end());
    std::ostringstream line;
    line << "frame " << frame_ << " pipes=" << frame_pipes_.size();
    for (const std::array<uint32_t, 6>& key : frame_pipes_) line << " " << key[0] << "." << key[1] << "." << key[2] << "." << key[3];
    pipeline_log_.push_back(line.str());
    while (pipeline_log_.size() > 1024) pipeline_log_.pop_front();
    frame_pipes_.clear();
  }
  VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
  if (!page_copies_.empty()) {
    vkCmdPipelineBarrier(now_->uploads, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before, 0, nullptr, 0, nullptr);
    for (size_t i = 0; i < page_copy_groups_.size(); ++i) {
      const size_t first = page_copy_groups_[i].second;
      const size_t last = i + 1 < page_copy_groups_.size() ? page_copy_groups_[i + 1].second : page_copies_.size();
      vkCmdCopyBuffer(now_->uploads, page_copy_groups_[i].first, gpu_guest_.buffer, uint32_t(last - first), &page_copies_[first]);
    }
    page_copies_.clear();
    page_copy_groups_.clear();
  }
  vkCmdPipelineBarrier(now_->uploads, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &before, 0, nullptr, 0, nullptr);
  vkCmdWriteTimestamp(now_->commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, now_->times, 1);
  vkEndCommandBuffer(now_->uploads);
  vkEndCommandBuffer(now_->commands);
  const VkCommandBuffer commands[] = {now_->uploads, now_->commands};
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.commandBufferCount = 2;
  submit.pCommandBuffers = commands;
  Check(device_.submit(submit, now_->fence), "submit");
  now_->submitted = true;
  now_ = nullptr;
  ++frame_;
  ++counts_.submissions;
}

void Renderer::Swap(uint32_t address, uint32_t, uint32_t) {
  const auto found = copies_.find(address & kMemoryMask & ~0xFFFu);
  shown_ = found == copies_.end() ? nullptr : found->second.get();
  if (!shown_) Problem("note: shown picture was not drawn by the GPU");
  ++counts_.frames;
  if (before_submit) before_submit();
  Submit();
}

void Renderer::Present(VkImage image, VkImageView view, VkFormat format, uint32_t width, uint32_t height, bool used,
                       const std::array<uint32_t, 256>& gamma) {
  BeginFrame();
  EndPass();
  if (!present_pipeline_)
    present_pipeline_ = MakeFullScreen(R"(#version 460
layout(set = 0, binding = 0) uniform sampler2D source;
layout(set = 0, binding = 1) uniform Gamma { uvec4 colors[64]; } gamma;
layout(push_constant) uniform Values { vec2 scale; uint swapped; } values;
layout(location = 0) out vec4 color;
uint Look(float value) {
  uint i = uint(clamp(value, 0.0, 1.0) * 255.0 + 0.5);
  return gamma.colors[i >> 2][i & 3];
}
void main() {
  vec3 c = textureLod(source, gl_FragCoord.xy * values.scale, 0.0).xyz;
  if (values.swapped != 0) c = c.zyx;
  color = vec4(vec3(Look(c.x) >> 20 & 1023, Look(c.y) >> 10 & 1023, Look(c.z) & 1023) / 1023.0, 1.0);
}
)", format, 15);
  Image target;
  target.image = image;
  target.format = format;
  target.layout = used ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
  Barrier(now_->commands, target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
  attachment.imageView = view;
  attachment.imageLayout = target.layout;
  attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  const VkRect2D area{{0, 0}, {width, height}};
  VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
  rendering.renderArea = area;
  rendering.layerCount = 1;
  rendering.colorAttachmentCount = 1;
  rendering.pColorAttachments = &attachment;
  vkCmdBeginRendering(now_->commands, &rendering);
  if (shown_ && present_pipeline_) {
    vkCmdBindPipeline(now_->commands, VK_PIPELINE_BIND_POINT_GRAPHICS, present_pipeline_);
    const VkViewport viewport{0, 0, float(width), float(height), 0, 1};
    vkCmdSetViewport(now_->commands, 0, 1, &viewport);
    vkCmdSetScissor(now_->commands, 0, 1, &area);
    const Slice values = Take(now_->parameters, 1024, std::max<VkDeviceSize>(limits_.minUniformBufferOffsetAlignment, 16), true);
    std::memcpy(values.data, gamma.data(), 1024);
    const VkDescriptorSet set = TakeSmallSet(shown_->image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, &values, 1024);
    vkCmdBindDescriptorSets(now_->commands, VK_PIPELINE_BIND_POINT_GRAPHICS, copy_pipeline_layout_, 0, 1, &set, 0, nullptr);
    // The console's screen reads blue where textures hold red.
    const struct {
      float scale[2];
      uint32_t swapped, unused;
    } push{{1.0f / float(Px(shown_->image.width)), 1.0f / float(Px(shown_->image.height))}, !shown_->swapped, 0};
    vkCmdPushConstants(now_->commands, copy_pipeline_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, &push);
    vkCmdDraw(now_->commands, 3, 1, 0, 0);
  }
  vkCmdEndRendering(now_->commands);
  Barrier(now_->commands, target, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  bound_ = {};
}

VkDescriptorSet Renderer::TakeSmallSet(VkImageView view, VkImageLayout layout, const Slice* values, uint32_t bytes) {
  VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  allocate.descriptorPool = now_->small_pool;
  allocate.descriptorSetCount = 1;
  allocate.pSetLayouts = &copy_layout_;
  VkDescriptorSet set = VK_NULL_HANDLE;
  if (!Check(vkAllocateDescriptorSets(device_.device, &allocate, &set), "small set")) return set;
  static const uint32_t kNoFetch[6] = {};
  const VkDescriptorImageInfo image{GetSampler(kNoFetch, 0), view, layout};
  const VkDescriptorBufferInfo buffer = values ? VkDescriptorBufferInfo{values->buffer, values->offset, bytes} : VkDescriptorBufferInfo{};
  VkWriteDescriptorSet writes[2];
  for (uint32_t i = 0; i < 2; ++i) {
    writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    writes[i].dstSet = set;
    writes[i].dstBinding = i;
    writes[i].descriptorCount = 1;
    writes[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  }
  writes[0].pImageInfo = &image;
  writes[1].pBufferInfo = &buffer;
  vkUpdateDescriptorSets(device_.device, values ? 2 : 1, writes, 0, nullptr);
  return set;
}

// Guest memory.

void Renderer::MemoryWritten(uint32_t address, uint32_t size) {
  if (!size) return;
  ++version_;
  const uint32_t last = std::min(address + size - 1, kMemoryMask) >> kPageBits;
  for (uint32_t page = address >> kPageBits; page <= last; ++page) page_version_[page] = version_, page_stale_[page] |= !page_stale_[page];
}

uint64_t Renderer::Version(uint32_t address, uint32_t size) const {
  if (!size) return 0;
  uint64_t version = 0;
  const uint32_t last = std::min(address + size - 1, kMemoryMask) >> kPageBits;
  for (uint32_t page = address >> kPageBits; page <= last; ++page) version = std::max(version, page_stale_[page] == 2 ? round_version_ : page_version_[page]);
  return version;
}

// Makes the GPU's copy of a range current.
void Renderer::UseMemory(uint32_t address, uint32_t size) {
  if (!size || address >= kMemorySize) return;
  const uint32_t last = std::min<uint32_t>(address + std::min(size, kMemorySize - address) - 1, kMemoryMask) >> kPageBits;
  constexpr uint32_t kPage = 1u << kPageBits;
  for (uint32_t page = address >> kPageBits, watched = page; page <= last; ++page) {
    if (!page_stale_[page]) continue;
    if (page_stale_[page] == 2) {
      if (page_round_[page] == round_) continue;
      page_round_[page] = round_;
      // Now and then, see whether it still changes that often.
      if ((frame_ + page) % 1024 == 0) page_stale_[page] = 1, page_heat_[page] = 0;
    } else if (host_.watch && page_frame_[page] != frame_) {
      page_heat_[page] = page_frame_[page] + 4 >= frame_ ? uint8_t(page_heat_[page] + 1) : 0;
      if (page_heat_[page] >= 16) page_stale_[page] = 2, page_round_[page] = round_;
    }
    const bool hot = page_stale_[page] == 2;
    // Watch before reading, in runs since each call is slow. Pages in between may be watched again, at no cost.
    if (host_.watch && !hot && page >= watched) {
      for (watched = page + 1; watched <= last && page_stale_[watched] == 1;) ++watched;
      host_.watch(page << kPageBits, (watched - page) << kPageBits, false);
    }
    if (!hot) page_stale_[page] = 0;
    const uint8_t* from = guest_ + (size_t(page) << kPageBits);
    if (page_frame_[page] == frame_) {  // Already on its way this frame: replace it there.
      ++counts_.page_conflicts;
      std::memcpy(page_staging_[page], from, kPage);
      continue;
    }
    const Slice to = Take(now_->staging, kPage, 16, false);
    std::memcpy(to.data, from, kPage);
    page_frame_[page] = frame_;
    page_staging_[page] = to.data;
    counts_.upload_bytes += kPage;
    if (page_copy_groups_.empty() || page_copy_groups_.back().first != to.buffer) page_copy_groups_.push_back({to.buffer, page_copies_.size()});
    if (page_copies_.size() > page_copy_groups_.back().second) {
      VkBufferCopy& before = page_copies_.back();
      if (before.srcOffset + before.size == to.offset && before.dstOffset + before.size == VkDeviceSize(page) << kPageBits) {
        before.size += kPage;
        continue;
      }
    }
    page_copies_.push_back({to.offset, VkDeviceSize(page) << kPageBits, kPage});
  }
}

// Targets, clears and copies.

void Renderer::Barrier(VkCommandBuffer commands, Image& image, VkImageLayout to) {
  if (image.layout == to) return;
  VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  barrier.oldLayout = image.layout;
  barrier.newLayout = to;
  barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = image.image;
  const VkImageAspectFlags aspect = image.format == VK_FORMAT_D24_UNORM_S8_UINT || image.format == VK_FORMAT_D32_SFLOAT_S8_UINT
                                        ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
  barrier.subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
  vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
  image.layout = to;
}

Renderer::Target& Renderer::GetTarget(const TargetKey& key, uint32_t height) {
  std::unique_ptr<Target>& target = targets_[key];
  if (target && target->image.height >= height) return *target;
  if (target) {
    EndPass();
    now_->dead_images.push_back(target->image);
  } else {
    target = std::make_unique<Target>();
  }
  target->key = key;
  VkFormat format = kColorFormat;
  if (key.depth) {
    VkFormatProperties properties;
    vkGetPhysicalDeviceFormatProperties(device_.physical, VK_FORMAT_D24_UNORM_S8_UINT, &properties);
    format = properties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
  }
  target->image = MakeScaled(format, key.pitch, height, key.samples,
                            key.depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
                                      : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
  target->image.view = MakeView(target->image, VK_IMAGE_VIEW_TYPE_2D,
                                key.depth ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT, {});
  return *target;
}

// What follows is counted under this description, until the next one.
// The description is also kept unconditionally in trace_ (one entry per pass, the index
// NHL_DIRECT_SKIP_PASS names), which is what the device-lost report prints.
// One number per pass in a ring the processor can read: the GPU writes it with a fill, so it is
// there after the device is lost and says which part the GPU got to.
void Renderer::GpuMarker(const std::string& text) {
  if (!markers_.buffer || !now_) return;
  const uint32_t seq = ++marker_seq_, slot = seq % kGpuMarkers;
  marker_text_[slot] = text;
  vkCmdFillBuffer(now_->commands, markers_.buffer, VkDeviceSize(slot) * 4, 4, seq);
}

std::deque<std::string> Renderer::TakePipelineLog() {
  std::deque<std::string> out;
  out.swap(pipeline_log_);
  return out;
}

std::vector<std::string> Renderer::GpuMarkers() const {
  std::vector<std::string> out;
  uint32_t latest = 0, written = 0;
  if (markers_.data) {
    const uint32_t* slots = reinterpret_cast<const uint32_t*>(markers_.data);
    for (uint32_t i = 0; i < kGpuMarkers; ++i)
      if (slots[i] != 0xFFFFFFFFu) ++written, latest = std::max(latest, slots[i]);
  }
  out.push_back("ring: " + std::to_string(written) + " of " + std::to_string(kGpuMarkers) + " slots written, latest " + std::to_string(latest));
  for (int64_t seq = int64_t(latest) - 8; seq <= int64_t(latest); ++seq)
    if (seq > 0) out.push_back("#" + std::to_string(seq) + " " + marker_text_[size_t(seq) % kGpuMarkers]);
  return out;
}

void Renderer::Mark(const char* what, const TargetKey* key, uint32_t height) {
  if (trace_.size() >= kMarks) return;
  std::string text = what;
  if (key) text += " " + std::to_string(key->pitch) + "x" + std::to_string(height) + " samples " + std::to_string(key->samples) + " at " + std::to_string(key->base);
  trace_.push_back(text);
  pass_draws_ = 0;
  pass_pipeline_.clear();
  GpuMarker(std::to_string(trace_.size() - 1) + " " + text);
  if (!settings.time_passes || now_->marks.size() >= kMarks) return;
  vkCmdWriteTimestamp(now_->commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, now_->times, 2 + uint32_t(now_->marks.size()));
  now_->marks.push_back(std::move(text));
}

namespace {
// Adreno X1-85 driver workaround: draws of the celebration shader pair vs 2dfe5a22d6a2f23b / ps c8089d7eb345894a time out the GPU (WER Application 1001 LiveKernelEvent 141) seconds after a goal, so they are skipped by default; NHL_DIRECT_SKIP_SHADER=0 turns the skip off and <vertex hash>/<pixel hash> in hex picks another pair.
bool SkipShader(uint64_t vertex_hash, uint64_t pixel_hash) {
  static const std::pair<uint64_t, uint64_t> pair = [] {
    std::pair<uint64_t, uint64_t> out{0x2dfe5a22d6a2f23bull, 0xc8089d7eb345894aull};
    if (const char* e = std::getenv("NHL_DIRECT_SKIP_SHADER")) {
      if (!*e || std::strcmp(e, "0") == 0) out = {0, 0};
      else if (const char* slash = std::strchr(e, '/')) out.first = std::strtoull(e, nullptr, 16), out.second = std::strtoull(slash + 1, nullptr, 16);
    }
    return out;
  }();
  return pair.first && pair.second && vertex_hash == pair.first && pixel_hash == pair.second;
}

// NHL_DIRECT_SKIP_PASS=<i,j,...>: leave out these passes of every frame (0-based, in trace order).
// For bisecting which pass of a scene hangs the GPU.
std::vector<uint32_t> SkipPasses() {
  static const std::vector<uint32_t> skipped = [] {
    std::vector<uint32_t> out;
    if (const char* e = std::getenv("NHL_DIRECT_SKIP_PASS"))
      for (const char* p = e; *p;) {
        char* end = nullptr;
        const unsigned long n = std::strtoul(p, &end, 10);
        if (end > p) out.push_back(uint32_t(n));
        p = end > p ? end : p + 1;
        if (*p == ',') ++p;
      }
    return out;
  }();
  return skipped;
}
}  // namespace

void Renderer::EndPass() {
  if (!in_pass_) return;
  vkCmdEndRendering(now_->commands);
  in_pass_ = false;
  if (marker_seq_) {
    std::string& text = marker_text_[marker_seq_ % kGpuMarkers];
    text += " draws=" + std::to_string(pass_draws_);
    if (!pass_pipeline_.empty()) text += " " + pass_pipeline_;
  }
}

void Renderer::BeginPass(const TargetKey* color, const TargetKey* depth, uint32_t height) {
  const bool same = in_pass_ && pass_depth_ && depth && pass_depth_->key == *depth &&
                    (!color || (pass_color_ && pass_color_->key == *color)) && height <= pass_depth_->image.height;
  if (!same) {
    EndPass();
    // Targets of one pass need the same size.
    for (int round = 0; round < 2; ++round) {
      pass_depth_ = depth ? &GetTarget(*depth, height) : nullptr;
      pass_color_ = color ? &GetTarget(*color, height) : nullptr;
      height = std::max(pass_depth_ ? pass_depth_->image.height : 0, pass_color_ ? pass_color_->image.height : 0);
    }
    Mark(color ? "draw colour" : "draw depth", color ? color : depth, height);
    skipping_ = false;
    for (const uint32_t i : SkipPasses()) skipping_ |= trace_.empty() || i == trace_.size() - 1;
    VkRenderingAttachmentInfo attachments[2];
    Target* const pass[2] = {pass_color_, pass_depth_};
    for (int i = 0; i < 2; ++i) {
      VkRenderingAttachmentInfo& info = attachments[i] = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
      if (!pass[i]) continue;
      Target& target = *pass[i];
      info.imageView = target.image.view;
      info.imageLayout = i ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      const bool fresh = target.image.layout == VK_IMAGE_LAYOUT_UNDEFINED;
      info.loadOp = fresh ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
      info.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      const uint32_t sx = SamplesX(target.key.samples), sy = SamplesY(target.key.samples);
      bool covered = false;
      for (size_t c = 0; c < clears_.size();) {
        const Clear& clear = clears_[c];
        const bool whole = clear.depth == target.key.depth && clear.base == target.key.base && clear.pitch == target.key.pitch * sx &&
                           clear.left == 0 && clear.top == 0 && clear.right >= target.key.pitch * sx && clear.bottom >= height * sy &&
                           (!clear.depth || clear.aspects == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT));
        if (!whole) {
          ++c;
          continue;
        }
        info.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        if (clear.depth) info.clearValue.depthStencil = {clear.z, clear.stencil};
        else std::memcpy(info.clearValue.color.float32, clear.color, 16);
        covered = true;
        // Anything asked for before it is gone as well.
        clears_.erase(clears_.begin(), clears_.begin() + ptrdiff_t(c) + 1);
        c = 0;
      }
      // Console video memory shared by layouts: say so when old contents would matter.
      const auto writer = last_writer_.find({target.key.base, target.key.depth});
      if (!covered && writer != last_writer_.end() && writer->second != target.key) {
        const bool cleared = std::any_of(clears_.begin(), clears_.end(), [&](const Clear& clear) {
          return clear.depth == target.key.depth && clear.base == target.key.base && clear.pitch == target.key.pitch * sx;
        });
        if (!cleared && i == 0) Problem("note: pass starts on another layout's contents");
      }
      last_writer_[{target.key.base, target.key.depth}] = target.key;
      Barrier(now_->commands, target.image, info.imageLayout);
    }
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = PxRect(0, 0, int32_t((pass_color_ ? pass_color_ : pass_depth_)->image.width), int32_t(height));
    info.layerCount = 1;
    info.colorAttachmentCount = pass_color_ ? 1 : 0;
    info.pColorAttachments = &attachments[0];
    info.pDepthAttachment = pass_depth_ ? &attachments[1] : nullptr;
    info.pStencilAttachment = pass_depth_ ? &attachments[1] : nullptr;
    vkCmdBeginRendering(now_->commands, &info);
    in_pass_ = true;
    ++counts_.passes;
  }
  if (!clears_.empty()) ApplyClears();
}

// Clears of a part of the current targets.
void Renderer::ApplyClears() {
  for (size_t i = 0; i < clears_.size();) {
    const Clear& clear = clears_[i];
    Target* target = clear.depth ? pass_depth_ : pass_color_;
    if (!target || clear.base != target->key.base || clear.pitch != target->key.pitch * SamplesX(target->key.samples)) {
      ++i;
      continue;
    }
    const uint32_t sx = SamplesX(target->key.samples), sy = SamplesY(target->key.samples);
    VkClearAttachment attachment{};
    attachment.aspectMask = clear.aspects;
    if (clear.depth) attachment.clearValue.depthStencil = {clear.z, clear.stencil};
    else std::memcpy(attachment.clearValue.color.float32, clear.color, 16);
    const uint32_t right = std::min(clear.right / sx, target->image.width), bottom = std::min(clear.bottom / sy, target->image.height);
    const uint32_t left = clear.left / sx, top = clear.top / sy;
    if (left < right && top < bottom) {
      const VkClearRect rect{PxRect(int32_t(left), int32_t(top), int32_t(right), int32_t(bottom)), 0, 1};
      vkCmdClearAttachments(now_->commands, 1, &attachment, 1, &rect);
    }
    clears_.erase(clears_.begin() + ptrdiff_t(i));
  }
}

// The game's clears are rectangles without any test, drawn by a shader that passes one colour on.
bool Renderer::RecordClear(const CommandReader& state) {
  // In depth-only mode the colour stays, whatever the write mask says.
  const uint32_t mask = (state.Register(0x2208) & 7) == 4 ? state.Register(0x2104) & 15 : 0, control = state.Register(0x2200);
  const bool z_enable = control >> 1 & 1, z_write = control >> 2 & 1, stencil = control & 1;
  const uint32_t surface = state.Register(0x2000), samples = 1u << (surface >> 16 & 3), pitch = surface & 0x3FFF;
  const uint32_t* fetch = state.registers() + reg::kFetchConstants;
  if ((fetch[0] & 3) != 3 || (fetch[1] >> 2 & 0xFFFFFF) != 21 || (z_enable && (control >> 4 & 7) != 7) ||
      (stencil && ((control >> 8 & 7) != 7 || (control >> 14 & 7) != 2)) || (mask && mask != 15) || samples > 4)
    return false;
  Clear clear{};
  float rest[5];
  const Rect r = RectangleFrom(state, 7, rest);
  const uint32_t sx = SamplesX(samples), sy = SamplesY(samples);
  clear.pitch = pitch * sx;
  clear.left = uint32_t(r.left) * sx, clear.right = uint32_t(r.right) * sx;
  clear.top = uint32_t(r.top) * sy, clear.bottom = uint32_t(r.bottom) * sy;
  if (clear.left >= clear.right || clear.top >= clear.bottom) return true;
  std::memcpy(clear.color, rest + 1, 16);
  clear.z = std::clamp(rest[0], 0.0f, 1.0f);
  clear.stencil = state.Register(0x210D) & 0xFF;
  if (mask) {
    clear.base = state.Register(0x2001) & 0xFFF;
    clear.aspects = VK_IMAGE_ASPECT_COLOR_BIT;
    clears_.push_back(clear);
  }
  clear.aspects = (z_enable && z_write ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
  if (clear.aspects) {
    clear.depth = true;
    clear.base = state.Register(0x2002) & 0xFFF;
    clears_.push_back(clear);
  }
  return true;
}

namespace {
constexpr char kFullScreenVertex[] = R"(#version 460
void main() { gl_Position = vec4(vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2) * 2.0 - 1.0, 0.0, 1.0); }
)";
constexpr char kCopyDepth[] = R"(#version 460
layout(set = 0, binding = 0) uniform sampler2D%s source;
layout(push_constant) uniform Offset { ivec2 offset; } push;
layout(location = 0) out float depth;
void main() { depth = texelFetch(source, ivec2(gl_FragCoord.xy) + push.offset, %d).x; }
)";
}  // namespace

VkPipeline Renderer::MakeFullScreen(const std::string& pixel, VkFormat format, VkColorComponentFlags mask) {
  std::string error;
  VkPipeline pipeline = VK_NULL_HANDLE;
  VkPipelineShaderStageCreateInfo stages[2];
  for (int i = 0; i < 2; ++i) {
    const std::vector<uint32_t> spirv = compiler_(i ? pixel : kFullScreenVertex, i, error);
    VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    module.codeSize = spirv.size() * 4;
    module.pCode = spirv.data();
    stages[i] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
    stages[i].pName = "main";
    if (spirv.empty() || !Check(vkCreateShaderModule(device_.device, &module, nullptr, &stages[i].module), "full screen shader"))
      return Problem("full screen shader: " + error), VK_NULL_HANDLE;
  }
  VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  viewport.viewportCount = viewport.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  raster.lineWidth = 1;
  VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState blend{};
  blend.colorWriteMask = mask;
  VkPipelineColorBlendStateCreateInfo blending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  blending.attachmentCount = 1;
  blending.pAttachments = &blend;
  const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic.dynamicStateCount = 2;
  dynamic.pDynamicStates = states;
  VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
  rendering.colorAttachmentCount = 1;
  rendering.pColorAttachmentFormats = &format;
  VkGraphicsPipelineCreateInfo create{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rendering};
  create.stageCount = 2;
  create.pStages = stages;
  create.pVertexInputState = &input;
  create.pInputAssemblyState = &assembly;
  create.pViewportState = &viewport;
  create.pRasterizationState = &raster;
  create.pMultisampleState = &multisample;
  create.pColorBlendState = &blending;
  create.pDynamicState = &dynamic;
  create.layout = copy_pipeline_layout_;
  Check(vkCreateGraphicsPipelines(device_.device, pipeline_cache_, 1, &create, nullptr, &pipeline), "full screen pipeline");
  for (auto& stage : stages) vkDestroyShaderModule(device_.device, stage.module, nullptr);
  return pipeline;
}

// The game's copy ("resolve") from video memory to a texture.
void Renderer::CopyOut(const CommandReader& state) {
  const uint32_t control = state.Register(0x2318), info = state.Register(0x231B), size = state.Register(0x231A);
  const uint32_t surface = state.Register(0x2000), samples = 1u << (surface >> 16 & 3);
  const uint32_t source = control & 7, select = control >> 4 & 7;
  const bool depth = source == 4;
  const TargetKey key{(depth ? state.Register(0x2002) : state.Register(0x2001)) & 0xFFF, surface & 0x3FFF, samples, depth};
  if (source != 0 && source != 4) return Problem("copy from colour target " + std::to_string(source));
  if ((info >> 7 & 63) != 6 || (info >> 3 & 1) || (info >> 16 & 63)) Problem("copy to another format, slice or exponent");
  if (select != (depth || samples == 1 ? 0u : samples == 2 ? 4u : 6u)) Problem("copy with sample choice " + std::to_string(select));

  const Rect r = RectangleFrom(state, 2, nullptr);
  uint32_t width = uint32_t(r.right - r.left), height = uint32_t(r.bottom - r.top);
  if (r.left >= r.right || r.top >= r.bottom) return Problem("empty copy");

  // A clear may still be waiting for its pass.
  GetTarget(key, uint32_t(r.bottom));
  BeginPass(depth ? nullptr : &key, depth ? &key : nullptr, uint32_t(r.bottom));
  EndPass();
  Target& target = *targets_[key];
  Mark(depth ? "copy depth" : "copy colour", &key, height);
  skipping_ = false;
  for (const uint32_t i : SkipPasses()) skipping_ |= trace_.empty() || i == trace_.size() - 1;
  if (skipping_) return;

  // The address of the right half of the screen lies inside the picture that starts with the left half.
  const uint32_t address = state.Register(reg::kCopyAddress) & kMemoryMask & ~0xFFFu;
  const uint32_t pitch = size & 0x3FFF, rows = size >> 16 & 0x3FFF;
  uint32_t left = 0, top = 0, start = address;
  Copy* copy = nullptr;
  for (auto& [base, candidate] : copies_) {
    if (candidate->pitch != pitch || candidate->depth != depth || candidate->image.height != rows || address <= base) continue;
    const uint32_t tile = (address - base) >> 12, across = (pitch + 31) / 32;
    const uint32_t x = tile % across * 32, y = tile / across * 32;
    if (y + height <= rows && x + width <= pitch) copy = candidate.get(), left = x, top = y, start = base;
  }
  if (!copy) {
    std::unique_ptr<Copy>& slot = copies_[address];
    if (slot && (slot->pitch != pitch || slot->depth != depth || slot->image.height != rows)) {
      now_->dead_images.push_back(slot->image);
      slot.reset();
    }
    if (!slot) {
      slot = std::make_unique<Copy>();
      slot->image = MakeScaled(depth ? VK_FORMAT_R32_SFLOAT : kColorFormat, pitch, rows, 1,
                              VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
      slot->image.view = MakeView(slot->image, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, {});
      slot->pitch = pitch;
      slot->depth = depth;
      ++copy_generation_;
    }
    copy = slot.get();
  }
  if (copy->swapped != bool(info >> 24 & 1)) copy->swapped = info >> 24 & 1, ++copy_generation_;
  copy->frame = frame_;
  if (const uint32_t bytes = ((pitch + 31) & ~31u) * ((rows + 31) & ~31u) * 4; host_.watch && (!copy->is_watched || Version(start, bytes) > copy->watched)) {
    // From now on a write means that the picture is gone.
    for (uint32_t page = start >> kPageBits; page <= std::min(start + bytes - 1, kMemoryMask) >> kPageBits; ++page)
      if (page_stale_[page] == 2) page_stale_[page] = 1, page_heat_[page] = 0, page_version_[page] = version_;
    host_.watch(start, bytes, true);
    copy->is_watched = true;
    copy->watched = version_;
  }
  copy->version = version_;
  ++counts_.copies;

  if (left + width > pitch || top + height > rows)
    Problem("copy of " + std::to_string(width) + "x" + std::to_string(height) + " to " + std::to_string(left) + "," + std::to_string(top) + " of a " +
            std::to_string(pitch) + "x" + std::to_string(rows) + " texture");
  if (range_check_ && uint64_t(start) + uint64_t((pitch + 31) & ~31u) * ((rows + 31) & ~31u) * 4 > kMemorySize)
    Problem("range: copy picture at " + std::to_string(start) + " of " + std::to_string(pitch) + "x" + std::to_string(rows) + " ends past 512 MiB");
  if (range_check_ && (r.left < 0 || r.top < 0 || Px(r.right) > int32_t(target.image.width) || Px(r.bottom) > int32_t(target.image.height)))
    Problem("range: copy source " + std::to_string(r.left) + "," + std::to_string(r.top) + " to " + std::to_string(r.right) + "," + std::to_string(r.bottom) +
            " outside the " + std::to_string(target.image.width) + "x" + std::to_string(target.image.height) + " target");
  width = std::min(width, pitch - left);
  height = std::min(height, rows - top);
  const VkRect2D area = PxRect(int32_t(left), int32_t(top), int32_t(left + width), int32_t(top + height));
  if (!depth) {
    Barrier(now_->commands, target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    Barrier(now_->commands, copy->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkImageSubresourceLayers layers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    const VkOffset3D from{Px(r.left), Px(r.top), 0}, to{area.offset.x, area.offset.y, 0};
    const VkExtent3D extent{area.extent.width, area.extent.height, 1};
    if (samples == 1) {
      const VkImageCopy region{layers, from, layers, to, extent};
      vkCmdCopyImage(now_->commands, target.image.image, target.image.layout, copy->image.image, copy->image.layout, 1, &region);
    } else {
      const VkImageResolve region{layers, from, layers, to, extent};
      vkCmdResolveImage(now_->commands, target.image.image, target.image.layout, copy->image.image, copy->image.layout, 1, &region);
    }
  } else {
    VkPipeline& pipeline = depth_copies_[samples];
    if (!pipeline) {
      std::string text = kCopyDepth;
      text.replace(text.find("%s"), 2, samples == 1 ? "" : "MS");
      // The console's first of two samples is Vulkan's second.
      text.replace(text.find("%d"), 2, samples == 2 ? "1" : "0");
      pipeline = MakeFullScreen(text, VK_FORMAT_R32_SFLOAT, VK_COLOR_COMPONENT_R_BIT);
      if (!pipeline) return;
    }
    Barrier(now_->commands, target.image, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    Barrier(now_->commands, copy->image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    // Destroyed when this frame's memory is reused.
    const VkImageView view = MakeView(target.image, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, {});
    now_->dead_views.push_back(view);
    VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    attachment.imageView = copy->image.view;
    attachment.imageLayout = copy->image.layout;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = area;
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &attachment;
    vkCmdBeginRendering(now_->commands, &rendering);
    vkCmdBindPipeline(now_->commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const VkViewport viewport{0, 0, float(Px(int32_t(pitch))), float(Px(int32_t(rows))), 0, 1};
    vkCmdSetViewport(now_->commands, 0, 1, &viewport);
    vkCmdSetScissor(now_->commands, 0, 1, &area);
    const VkDescriptorSet set = TakeSmallSet(view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, nullptr, 0);
    vkCmdBindDescriptorSets(now_->commands, VK_PIPELINE_BIND_POINT_GRAPHICS, copy_pipeline_layout_, 0, 1, &set, 0, nullptr);
    const int32_t offset[2] = {Px(r.left) - area.offset.x, Px(r.top) - area.offset.y};
    vkCmdPushConstants(now_->commands, copy_pipeline_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 8, offset);
    vkCmdDraw(now_->commands, 3, 1, 0, 0);
    vkCmdEndRendering(now_->commands);
    bound_ = {};
  }
  Barrier(now_->commands, copy->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  if (!depth && host_.cpu_reads && host_.cpu_reads(address, width * height * 4)) WriteBack(*copy, start, left, top, width, height, info & 3);

  // The copy can also clear what it copied from.
  const uint32_t sx = SamplesX(samples), sy = SamplesY(samples);
  Clear clear{};
  clear.pitch = key.pitch * sx;
  clear.left = uint32_t(r.left) * sx, clear.right = uint32_t(r.right) * sx;
  clear.top = uint32_t(r.top) * sy, clear.bottom = uint32_t(r.bottom) * sy;
  if (control >> 8 & 1 && !depth) {
    const uint32_t value = state.Register(0x231E);
    for (int i = 0; i < 4; ++i) clear.color[i] = float(value >> (8 * i) & 255) / 255.0f;
    clear.base = key.base;
    clear.aspects = VK_IMAGE_ASPECT_COLOR_BIT;
    clears_.push_back(clear);
  }
  if (control >> 9 & 1) {
    const uint32_t value = state.Register(0x231D);
    clear.depth = true;
    clear.base = state.Register(0x2002) & 0xFFF;
    clear.z = float(double(value >> 8) / 16777215.0);
    clear.stencil = value & 255;
    clear.aspects = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    clears_.push_back(clear);
  }
}

// Puts a copied picture where the game's CPU code can read it. Waits for the GPU, so only for the few that need it.
void Renderer::WriteBack(Copy& copy, uint32_t address, uint32_t left, uint32_t top, uint32_t width, uint32_t height, uint32_t endian) {
  ++counts_.read_backs;
  Memory buffer = MakeBuffer(VkDeviceSize(width) * height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, false);
  Barrier(now_->commands, copy.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageOffset = {int32_t(left), int32_t(top), 0};
  region.imageExtent = {width, height, 1};
  const Image* from = &copy.image;
  Image reduced;
  if (settings.scale_halves != 2) {
    reduced = MakeImage(copy.image.format, width, height, 1, 1, 1, 1, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, false, false);
    Barrier(now_->commands, reduced, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkRect2D area = PxRect(int32_t(left), int32_t(top), int32_t(left + width), int32_t(top + height));
    VkImageBlit blit{};
    blit.srcSubresource = blit.dstSubresource = region.imageSubresource;
    blit.srcOffsets[0] = {area.offset.x, area.offset.y, 0};
    blit.srcOffsets[1] = {area.offset.x + int32_t(area.extent.width), area.offset.y + int32_t(area.extent.height), 1};
    blit.dstOffsets[1] = {int32_t(width), int32_t(height), 1};
    vkCmdBlitImage(now_->commands, copy.image.image, copy.image.layout, reduced.image, reduced.layout, 1, &blit, VK_FILTER_LINEAR);
    Barrier(now_->commands, reduced, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    region.imageOffset = {};
    from = &reduced;
    now_->dead_images.push_back(reduced);
  }
  vkCmdCopyImageToBuffer(now_->commands, from->image, from->layout, buffer.buffer, 1, &region);
  Barrier(now_->commands, copy.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  Submit();
  WaitForGpu();
  if (buffer.data) {
    std::vector<uint32_t> pixels(size_t(width) * height);
    std::memcpy(pixels.data(), buffer.data, pixels.size() * 4);
    if (copy.swapped)
      for (uint32_t& pixel : pixels) pixel = (pixel & 0xFF00FF00) | (pixel >> 16 & 255) | (pixel & 255) << 16;
    if (!PackPicture(pixels.data(), left, top, width, height, copy.pitch, endian, address, const_cast<uint8_t*>(guest_))) Problem("copy outside memory");
    // The memory is as new as the picture, which stays valid.
    MemoryWritten(address, ((copy.pitch + 31) & ~31u) * ((copy.image.height + 31) & ~31u) * 4);
    copy.version = copy.watched = version_;
  }
  vkDestroyBuffer(device_.device, buffer.buffer, nullptr);
  vkFreeMemory(device_.device, buffer.memory, nullptr);
  BeginFrame();
}

// Shaders and pipelines.

Renderer::Shader* Renderer::GetShader(const ShaderCode& code, const ConvertOptions& options) {
  const std::array<uint64_t, 2> key = ShaderKey(code, options);
  std::unique_ptr<Shader>& shader = shaders_[key];
  if (shader) return shader.get();
  shader = std::make_unique<Shader>();
  shader->code = code;
  shader->options = options;
  shader->id = uint32_t(shaders_.size());
  ConvertOptions scaled = options;
  scaled.scale = Scale();
  const auto convert_from = std::chrono::steady_clock::now();
  shader->converted = ConvertShader(code, scaled);
  const double convert_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - convert_from).count();
  counts_.convert_seconds += convert_ms / 1000.0;
  TimingLog("t=%.3f event=convert stage=%s code=%016llx id=%u ms=%.3f glsl_bytes=%zu", WallSeconds(), code.stage == ShaderStage::kPixel ? "ps" : "vs",
            (unsigned long long)code.hash, shader->id, convert_ms, shader->converted.glsl.size());
  if (!shader->converted.error.empty()) Problem("shader: " + shader->converted.error.substr(0, 300));
  // NHL_DIRECT_SHADER_VARIANT: a per-feature variant of the celebration-only pixel shader's GLSL, for bisecting
  // which construct the driver chokes on (discard, nodiscard, noprecise, index0, constcolour).
  if (code.stage == ShaderStage::kPixel && code.hash == 0xc8089d7eb345894aull) {
    const char* variant = std::getenv("NHL_DIRECT_SHADER_VARIANT");
    std::string& g = shader->converted.glsl;
    const auto replace_all = [](std::string& s, const std::string& from, const std::string& to) {
      for (size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) s.replace(at, from.size(), to);
    };
    if (variant && std::string(variant) == "discard") replace_all(g, "if (!keep) demote;", "if (!keep) discard;");
    else if (variant && std::string(variant) == "nodiscard") replace_all(g, "if (!keep) demote;", "");
    else if (variant && std::string(variant) == "noprecise") replace_all(g, "precise ", "");
    else if (variant && std::string(variant) == "index0") replace_all(g, "floatBitsToUint(p.texture_info[0].w) >> 8 & 0x3FFF", "0u");
    else if (variant && std::string(variant) == "constcolour")
      replace_all(g, "Texel(texture(t0, vec2(r0.x, r0.y) + vec2(0.00146484, 0.00146484) * p.texture_info[0].xy), p.texture_info[0])", "vec4(0.5, 0.5, 0.5, 1.0)");
    if (variant && *variant) Problem(std::string("shader variant ") + variant + " on the celebration pixel shader");
  }
  return shader.get();
}

VkShaderModule Renderer::Compile(Shader& shader) {
  std::call_once(shader.compiled, [&] {
    if (!shader.converted.error.empty()) return;
    const auto compile_from = std::chrono::steady_clock::now();
    const std::vector<uint32_t> spirv = compiler_(shader.converted.glsl, shader.code.stage == ShaderStage::kPixel, shader.error);
    const double compile_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - compile_from).count();
    if (spirv.empty()) {
      TimingLog("t=%.3f event=spirv stage=%s code=%016llx id=%u ms=%.3f bytes=0 failed=1", WallSeconds(),
                shader.code.stage == ShaderStage::kPixel ? "ps" : "vs", (unsigned long long)shader.code.hash, shader.id, compile_ms);
      return;
    }
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = spirv.size() * 4;
    info.pCode = spirv.data();
    const auto module_from = std::chrono::steady_clock::now();
    const bool module_ok = vkCreateShaderModule(device_.device, &info, nullptr, &shader.module) == VK_SUCCESS;
    const double module_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - module_from).count();
    if (!module_ok) shader.error = "refused by the driver";
    TimingLog("t=%.3f event=spirv stage=%s code=%016llx id=%u ms=%.3f module_ms=%.3f bytes=%zu ok=%d", WallSeconds(),
              shader.code.stage == ShaderStage::kPixel ? "ps" : "vs", (unsigned long long)shader.code.hash, shader.id, compile_ms, module_ms,
              spirv.size() * 4, module_ok ? 1 : 0);
  });
  return shader.module;
}

void Renderer::Work() {
  std::unique_lock lock(work_mutex_);
  for (;;) {
    work_ready_.wait(lock, [&] { return stopping_ || !work_.empty(); });
    if (stopping_) return;
    const std::function<void()> job = std::move(work_.front());
    work_.pop_front();
    lock.unlock();
    job();
    lock.lock();
    --pending_;
    work_done_.notify_all();
  }
}

std::vector<uint8_t> Renderer::SavePipelines() const {
  size_t size = 0;
  std::vector<uint8_t> data;
  if (!ok_ || vkGetPipelineCacheData(device_.device, pipeline_cache_, &size, nullptr) != VK_SUCCESS) return data;
  data.resize(size);
  if (vkGetPipelineCacheData(device_.device, pipeline_cache_, &size, data.data()) != VK_SUCCESS) size = 0;
  data.resize(size);
  return data;
}

void Renderer::RecordPipeline(const std::array<uint32_t, 6>& key, const Shader* vertex, const Shader* pixel, VkFormat depth_format) {
  const std::array<uint32_t, 4> state{key[2], key[3], key[4], key[5]};
  if (!saved_pipeline_keys_.insert(RecipeKey(state, depth_format, vertex->code, vertex->options, pixel ? &pixel->code : nullptr,
                                             pixel ? &pixel->options : nullptr)).second)
    return;
  if (saved_pipelines_.size() >= 4096) return;
  const auto shader_index = [&](const Shader* shader) -> int {
    if (!shader) return -1;
    const std::array<uint64_t, 2> shader_key = ShaderKey(shader->code, shader->options);
    if (const auto found = saved_shader_ids_.find(shader_key); found != saved_shader_ids_.end()) return found->second;
    const int index = int(saved_shaders_.size());
    saved_shaders_.push_back({shader->code, shader->options});
    saved_shader_ids_.emplace(shader_key, index);
    return index;
  };
  const int vertex_shader = shader_index(vertex), pixel_shader = shader_index(pixel);
  saved_pipelines_.push_back({state, depth_format, vertex_shader, pixel_shader});
  manifest_dirty_ = true;
}

std::string Renderer::SavePipelineManifest() const {
  std::ostringstream out;
  out << "# nhl-direct pipeline manifest v1\n";
  for (size_t i = 0; i < saved_shaders_.size(); ++i) {
    const SavedShader& shader = saved_shaders_[i];
    out << "S " << i << ' ' << uint32_t(shader.code.stage) << ' ' << std::hex << shader.code.hash << std::dec << ' '
        << shader.options.pixel_position_register << ' ' << shader.options.extra_outputs << ' ' << shader.options.centroid_inputs << ' '
        << shader.options.alpha_to_mask_samples << ' ' << shader.code.words.size();
    for (uint32_t word : shader.code.words) out << ' ' << std::hex << word;
    out << std::dec << '\n';
  }
  for (const SavedPipeline& pipeline : saved_pipelines_)
    out << "P " << pipeline.state[0] << ' ' << pipeline.state[1] << ' ' << pipeline.state[2] << ' ' << pipeline.state[3] << ' '
        << int(pipeline.depth_format) << ' ' << pipeline.vertex_shader << ' ' << pipeline.pixel_shader << '\n';
  return out.str();
}

size_t Renderer::PrewarmPipelines(const std::string& manifest) {
  if (!ok_ || manifest.empty()) return 0;
  struct Recipe {
    std::array<uint32_t, 4> state;
    VkFormat depth_format;
    int vertex_shader, pixel_shader;
  };
  std::vector<SavedShader> shaders;
  std::vector<Recipe> recipes;
  std::istringstream lines(manifest);
  std::string line;
  while (std::getline(lines, line)) {
    std::istringstream in(line);
    char kind = 0;
    in >> kind;
    if (kind == 'S') {
      size_t index = 0, words = 0;
      uint32_t stage = 0;
      uint64_t hash = 0;
      ConvertOptions options;
      if (!(in >> index >> stage >> std::hex >> hash >> std::dec >> options.pixel_position_register >> options.extra_outputs >> options.centroid_inputs >>
            options.alpha_to_mask_samples >> words) || index != shaders.size() || stage > 1)
        continue;
      SavedShader shader;
      shader.code.stage = ShaderStage(stage);
      shader.code.hash = hash;
      shader.options = options;
      shader.code.words.resize(words);
      bool ok = true;
      for (size_t i = 0; i < words; ++i)
        if (!(in >> std::hex >> shader.code.words[i])) { ok = false; break; }
      if (!ok) continue;
      shaders.push_back(std::move(shader));
    } else if (kind == 'P') {
      Recipe recipe;
      int depth = 0;
      if (in >> recipe.state[0] >> recipe.state[1] >> recipe.state[2] >> recipe.state[3] >> depth >> recipe.vertex_shader >> recipe.pixel_shader)
        recipes.push_back({recipe.state, VkFormat(depth), recipe.vertex_shader, recipe.pixel_shader});
    }
  }
  if (recipes.empty() || shaders.empty()) return 0;
  const bool wait_for_shaders = settings.wait_for_shaders;
  settings.wait_for_shaders = false;
  size_t queued = 0;
  for (const Recipe& recipe : recipes) {
    if (recipe.vertex_shader < 0 || size_t(recipe.vertex_shader) >= shaders.size()) continue;
    if (recipe.pixel_shader >= 0 && size_t(recipe.pixel_shader) >= shaders.size()) continue;
    const SavedShader& vs = shaders[size_t(recipe.vertex_shader)];
    const SavedShader* ps = recipe.pixel_shader >= 0 ? &shaders[size_t(recipe.pixel_shader)] : nullptr;
    // Keep the manifest's shaders and recipes across launches even before their first real draw.
    if (saved_pipeline_keys_.insert(RecipeKey(recipe.state, recipe.depth_format, vs.code, vs.options, ps ? &ps->code : nullptr,
                                              ps ? &ps->options : nullptr)).second) {
      if (saved_pipelines_.size() < 4096) {
        const auto add_shader = [&](const SavedShader& shader) -> int {
          const std::array<uint64_t, 2> shader_key = ShaderKey(shader.code, shader.options);
          if (const auto found = saved_shader_ids_.find(shader_key); found != saved_shader_ids_.end()) return found->second;
          const int index = int(saved_shaders_.size());
          saved_shaders_.push_back(shader);
          saved_shader_ids_.emplace(shader_key, index);
          return index;
        };
        const int vertex_index = add_shader(vs);
        const int pixel_index = ps ? add_shader(*ps) : -1;
        saved_pipelines_.push_back({recipe.state, recipe.depth_format, vertex_index, pixel_index});
      }
    }
    Shader* vertex = GetShader(vs.code, vs.options);
    Shader* pixel = ps ? GetShader(ps->code, ps->options) : nullptr;
    if (!vertex || (ps && !pixel)) continue;
    const std::array<uint32_t, 6> key{vertex->id, pixel ? pixel->id : 0u, recipe.state[0], recipe.state[1], recipe.state[2], recipe.state[3]};
    GetPipeline(key, vertex, pixel, recipe.depth_format, true);
    ++queued;
  }
  settings.wait_for_shaders = wait_for_shaders;
  return queued;
}

// Key: vertex shader, pixel shader, blend control, write mask | has colour, samples, primitive class.
VkPipeline Renderer::GetPipeline(const std::array<uint32_t, 6>& key, Shader* vertex, Shader* pixel, VkFormat depth_format, bool prewarm) {
  std::unique_ptr<Pipeline>& entry = pipelines_[key];
  if (!entry) {
    entry = std::make_unique<Pipeline>();
    ++counts_.pipelines;
    RecordPipeline(key, vertex, pixel, depth_format);
    if (new_pipelines_.size() >= kPipelineRecords) new_pipelines_.pop_front();
    {
      std::ostringstream text;
      const auto glsl_hash = [](const std::string& glsl, bool is_pixel) {
        uint64_t h = is_pixel ? 1 : 2;
        for (unsigned char c : glsl) h = (h ^ c) * 0x100000001B3ull;
        return h;
      };
      text << "pipeline " << std::hex << std::setfill('0') << std::setw(8) << key[0] << " " << key[1] << " " << key[2] << " " << key[3] << " " << key[4] << " " << key[5]
           << std::dec << std::setfill(' ') << " in pass " << (trace_.empty() ? 0 : trace_.size() - 1) << " vs " << std::hex << vertex->id << " code " << vertex->code.hash
           << " glsl " << std::setw(16) << glsl_hash(vertex->converted.glsl, false) << " ps " << (pixel ? pixel->id : 0u) << " code " << (pixel ? pixel->code.hash : 0ull)
           << " glsl " << std::setw(16) << (pixel ? glsl_hash(pixel->converted.glsl, true) : 0ull) << std::dec << std::setfill(' ') << " of " << counts_.pipelines;
      new_pipelines_.push_back(text.str());
    }
    ++pending_;
    {
      std::lock_guard lock(work_mutex_);
      work_.push_back([this, key, vertex, pixel, depth_format, pipeline = entry.get()] {
        pipeline->handle = MakePipeline(key, vertex, pixel, depth_format);
        std::lock_guard lock(work_mutex_);
        pipeline->state = pipeline->handle ? Pipeline::kReady : Pipeline::kFailed;
      });
    }
    work_ready_.notify_one();
  }
  if (entry->state == Pipeline::kQueued) {
    if (prewarm) return VK_NULL_HANDLE;
    if (!settings.wait_for_shaders) return ++counts_.left_out, VK_NULL_HANDLE;
    std::unique_lock lock(work_mutex_);
    work_done_.wait(lock, [&] { return entry->state != Pipeline::kQueued; });
  }
  if (entry->state == Pipeline::kFailed) Problem("pipeline: " + vertex->error.substr(0, 300) + (pixel ? pixel->error.substr(0, 300) : ""));
  return entry->handle;
}

VkPipeline Renderer::MakePipeline(const std::array<uint32_t, 6>& key, Shader* vertex, Shader* pixel, VkFormat depth_format) {
  const auto pipeline_from = std::chrono::steady_clock::now();
  VkPipeline pipeline = VK_NULL_HANDLE;
  if (!Compile(*vertex) || (pixel && !Compile(*pixel))) {
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - pipeline_from).count();
    TimingLog("t=%.3f event=pipeline key=%u.%u.%u.%u.%u.%u vs=%016llx ps=%016llx depth=%d ms=%.3f create_ms=0 ok=0 thread=%zu", WallSeconds(),
              key[0], key[1], key[2], key[3], key[4], key[5], (unsigned long long)vertex->code.hash,
              (unsigned long long)(pixel ? pixel->code.hash : 0ull), int(depth_format), ms, std::hash<std::thread::id>{}(std::this_thread::get_id()));
    return pipeline;
  }
  const auto create_from = std::chrono::steady_clock::now();
  VkPipelineShaderStageCreateInfo stages[2];
  for (int i = 0; i < 2; ++i) {
    stages[i] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
    stages[i].pName = "main";
  }
  stages[0].module = vertex->module;
  if (pixel) stages[1].module = pixel->module;
  VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  assembly.topology = key[5] == 1 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  viewport.viewportCount = viewport.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  raster.lineWidth = 1;
  VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  multisample.rasterizationSamples = VkSampleCountFlagBits(key[4]);
  VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
  VkPipelineColorBlendAttachmentState blend{};
  const uint32_t control = key[2];
  static constexpr VkBlendFactor kFactors[32] = {
      VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_SRC_COLOR,
      VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
      VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_DST_ALPHA,
      VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
      VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE};
  static constexpr VkBlendOp kOperations[8] = {VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX, VK_BLEND_OP_REVERSE_SUBTRACT};
  blend.blendEnable = control != 0x00010001;
  blend.srcColorBlendFactor = kFactors[control & 31];
  blend.colorBlendOp = kOperations[control >> 5 & 7];
  blend.dstColorBlendFactor = kFactors[control >> 8 & 31];
  blend.srcAlphaBlendFactor = kFactors[control >> 16 & 31];
  blend.alphaBlendOp = kOperations[control >> 21 & 7];
  blend.dstAlphaBlendFactor = kFactors[control >> 24 & 31];
  blend.colorWriteMask = key[3] & 15;
  VkPipelineColorBlendStateCreateInfo blending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  blending.attachmentCount = key[3] >> 5 & 1;
  blending.pAttachments = &blend;
  static constexpr VkDynamicState kStates[] = {
      VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE,
      VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
      VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,
      VK_DYNAMIC_STATE_STENCIL_OP, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
      VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_DEPTH_BIAS,
      VK_DYNAMIC_STATE_BLEND_CONSTANTS};
  VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic.dynamicStateCount = uint32_t(std::size(kStates));
  dynamic.pDynamicStates = kStates;
  VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
  rendering.colorAttachmentCount = blending.attachmentCount;
  rendering.pColorAttachmentFormats = &kColorFormat;
  rendering.depthAttachmentFormat = rendering.stencilAttachmentFormat = depth_format;
  VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rendering};
  info.stageCount = pixel ? 2 : 1;
  info.pStages = stages;
  info.pVertexInputState = &input;
  info.pInputAssemblyState = &assembly;
  info.pViewportState = &viewport;
  info.pRasterizationState = &raster;
  info.pMultisampleState = &multisample;
  info.pDepthStencilState = &depth;
  info.pColorBlendState = &blending;
  info.pDynamicState = &dynamic;
  info.layout = layout_;
  const bool created = vkCreateGraphicsPipelines(device_.device, pipeline_cache_, 1, &info, nullptr, &pipeline) == VK_SUCCESS;
  const auto pipeline_to = std::chrono::steady_clock::now();
  const double create_ms = std::chrono::duration<double, std::milli>(pipeline_to - create_from).count();
  const double total_ms = std::chrono::duration<double, std::milli>(pipeline_to - pipeline_from).count();
  TimingLog("t=%.3f event=pipeline key=%u.%u.%u.%u.%u.%u vs=%016llx ps=%016llx depth=%d ms=%.3f create_ms=%.3f ok=%d thread=%zu", WallSeconds(),
            key[0], key[1], key[2], key[3], key[4], key[5], (unsigned long long)vertex->code.hash,
            (unsigned long long)(pixel ? pixel->code.hash : 0ull), int(depth_format), total_ms, create_ms, created ? 1 : 0,
            std::hash<std::thread::id>{}(std::this_thread::get_id()));
  return created ? pipeline : VK_NULL_HANDLE;
}

// Textures.

VkSampler Renderer::GetSampler(const uint32_t* fetch, uint32_t filters) {
  auto pick = [&](uint32_t wanted, uint32_t keep, uint32_t own) { return wanted == keep ? own : wanted; };
  uint32_t mag = pick(filters & 3, 3, fetch[3] >> 19 & 3), min = pick(filters >> 2 & 3, 3, fetch[3] >> 21 & 3);
  uint32_t mip = pick(filters >> 4 & 3, 3, fetch[3] >> 23 & 3);
  uint32_t aniso = pick(filters >> 6 & 7, 7, fetch[3] >> 25 & 7);
  // The player's filtering setting, for textures with mips.
  TextureDescription d;
  const bool known = d.Decode(reinterpret_cast<const uint32_t (&)[6]>(*fetch));
  if (settings.anisotropy >= 0 && mag == 1 && min == 1 && mip != 2 && known && d.last_level > d.first_level) aniso = uint32_t(settings.anisotropy);
  if (settings.soft_shadows && depth_blends_ && mag != 1 && known && (d.format == 22 || d.format == 23)) mag = min = 1;
  if (aniso) mag = min = mip = 1;
  const uint32_t clamp = fetch[0] >> 10 & 0x1FF, border = fetch[5] & 3, bias = fetch[4] >> 12 & 0x3FF;
  const uint32_t first = mip == 2 ? 0 : fetch[4] >> 2 & 15, last = mip == 2 ? 0 : fetch[4] >> 6 & 15;
  const uint64_t key = uint64_t(mag | min << 2 | mip << 4 | aniso << 6 | clamp << 9 | border << 18 | first << 20 | last << 24) | uint64_t(bias) << 32;
  VkSampler& sampler = samplers_[key];
  if (sampler) return sampler;
  VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  info.magFilter = mag == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  info.minFilter = min == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  info.mipmapMode = mip == 1 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
  static constexpr VkSamplerAddressMode kModes[8] = {
      VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE};
  info.addressModeU = kModes[clamp & 7];
  info.addressModeV = kModes[clamp >> 3 & 7];
  info.addressModeW = kModes[clamp >> 6 & 7];
  info.mipLodBias = float(int32_t(bias << 22) >> 22) / 32.0f;
  info.anisotropyEnable = aniso > 1 && mag == 1 && min == 1;
  info.maxAnisotropy = std::min(float(1u << (std::max(aniso, 1u) - 1)), limits_.maxSamplerAnisotropy);
  info.minLod = float(first);
  info.maxLod = std::max(float(last), info.minLod);
  info.borderColor = border == 1 ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
  Check(vkCreateSampler(device_.device, &info, nullptr, &sampler), "sampler");
  return sampler;
}

Renderer::Texture* Renderer::GetTexture(const uint32_t* fetch, const TextureDescription& description) {
  struct Timer {
    std::chrono::steady_clock::time_point from;
    double& target;
    explicit Timer(double& t) : target(t) { if (TimingEnabled()) from = std::chrono::steady_clock::now(); }
    ~Timer() { if (TimingEnabled()) target += std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count(); }
  } timer(counts_.texture_seconds);
  // What decides the contents; the rest only changes how they are sampled.
  const std::array<uint32_t, 6> key{fetch[0] & 0xFFC00000, fetch[1] & 0xFFFFF4FF, fetch[2], fetch[5] & 0xFFFFFE00, fetch[4] & 0x3FC, 0};
  std::unique_ptr<Texture>& texture = textures_[key];
  if (!texture) {
    texture = std::make_unique<Texture>();
    texture->description = description;
    const HostFormat format = GetHostFormat(description.format);
    if (!format.format) {
      Problem(std::string("texture format ") + GetTextureFormat(description.format).name);
      return texture.get();
    }
    texture->image = MakeImage(format.format, description.width, description.height, description.depth, description.layers,
                               description.last_level + 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                               description.shape == TextureShape::k3D, description.shape == TextureShape::kCube);
  }
  if (texture->image.image && texture->checked != frame_) {
    texture->checked = frame_;
    uint32_t address, size;
    uint64_t version = 0;
    if (description.base_address) TextureRange(description, 0, 0, address, size), version = Version(address, size);
    if (description.mip_address) TextureRange(description, std::max(description.first_level, 1u), description.last_level, address, size), version = std::max(version, Version(address, size));
    const bool always = host_.watch && texture->changes >= Texture::kAlwaysChanges;
    if (always || version > texture->version) {
      if (host_.watch && !always) {
        if (description.base_address) TextureRange(description, 0, 0, address, size), host_.watch(address, size, false);
        if (description.mip_address) TextureRange(description, std::max(description.first_level, 1u), description.last_level, address, size), host_.watch(address, size, false);
      }
      texture->version = version;
      // Often only something else in the same page was written.
      uint64_t contents = 0;
      if (texture->changes >= Texture::kAlwaysChanges + 64) texture->changes = 7, texture->version = 0;  // Watch it again at its next use.
      if (host_.watch && texture->changes && texture->changes < 4) {
        contents = 1;
        if (description.base_address) TextureRange(description, 0, 0, address, size), contents = HashWords(reinterpret_cast<const uint32_t*>(guest_ + address), size / 4, contents);
        if (description.mip_address) TextureRange(description, std::max(description.first_level, 1u), description.last_level, address, size), contents = HashWords(reinterpret_cast<const uint32_t*>(guest_ + address), size / 4, contents);
        if (contents == texture->contents) return texture->changes = 0, texture.get();
      }
      ++texture->changes;
      texture->contents = contents;
      Upload(*texture);
    } else {
      texture->changes = 0;
    }
  }
  return texture.get();
}

void Renderer::Upload(Texture& texture) {
  const auto upload_from = std::chrono::steady_clock::now();
  const TextureDescription& d = texture.description;
  const uint64_t bytes_before = counts_.upload_bytes;
  ++counts_.texture_uploads;
  Barrier(now_->uploads, texture.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  for (uint32_t i = d.first_level; i <= d.last_level; ++i) {
    TextureLevel level;
    if (!GetTextureLevel(d, i, level)) continue;
    const uint32_t bytes = UnpackedBytes(d, level);
    for (uint32_t layer = 0; layer < d.layers; ++layer) {
      const Slice slice = Take(now_->staging, bytes, 16, false);
      if (!UnpackTexture(d, level, layer, guest_, slice.data)) {
        Problem("texture outside memory");
        continue;
      }
      if (d.format == 22)  // Depth in the upper 24 bits.
        for (uint32_t k = 0; k + 4 <= bytes; k += 4) {
          uint32_t v;
          std::memcpy(&v, slice.data + k, 4);
          const float z = float(double(v >> 8) / 16777215.0);
          std::memcpy(slice.data + k, &z, 4);
        }
      counts_.upload_bytes += bytes;
      VkBufferImageCopy region{};
      region.bufferOffset = slice.offset;
      region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i, layer, 1};
      region.imageExtent = {std::max(d.width >> i, 1u), std::max(d.height >> i, 1u), std::max(d.depth >> i, 1u)};
      vkCmdCopyBufferToImage(now_->uploads, slice.buffer, texture.image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }
  }
  Barrier(now_->uploads, texture.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  const double upload_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - upload_from).count();
  counts_.upload_seconds += upload_ms / 1000.0;
  if (upload_ms >= 0.3)
    TimingLog("t=%.3f event=texture_upload %ux%u fmt=%u levels=%u..%u layers=%u bytes=%llu ms=%.3f", WallSeconds(), d.width, d.height, d.format,
              d.first_level, d.last_level, d.layers, (unsigned long long)(counts_.upload_bytes - bytes_before), upload_ms);
}

void Renderer::SetTable(uint32_t kind, uint32_t index, VkSampler sampler, VkImageView view) {
  const VkDescriptorImageInfo info{sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  write.dstSet = table_;
  write.dstBinding = kind;
  write.dstArrayElement = index;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  write.pImageInfo = &info;
  vkUpdateDescriptorSets(device_.device, 1, &write, 0, nullptr);
}

// Finds the image a binding samples now, and puts it in the table if it changed.
void Renderer::Refresh(Binding& binding) {
  binding.checked = frame_ << 16 | (copy_generation_ & 0xFFFF);
  TextureDescription d;
  uint32_t fetch[6];
  std::memcpy(fetch, binding.key.data(), sizeof(fetch));
  binding.parameters = {1, 1, 1, 0};
  if (!d.Decode(fetch)) {
    if (fetch[1] >> 12 || fetch[5] >> 12) Problem("texture constant not understood");
    return;
  }
  if ((d.shape == TextureShape::kCube) != (binding.kind == TextureKind::kCube) ||
      (d.shape == TextureShape::k3D) != (binding.kind == TextureKind::k3D)) Problem("texture shape differs from the shader's");
  if (d.layers > 1 && d.shape == TextureShape::k2D) Problem("stacked texture");
  // 2 bits per stored component, in the order the shader sees them.
  uint32_t signs = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t from = d.swizzle >> (3 * i) & 7;
    if (from >= 4) continue;
    uint32_t sign = d.signs >> (2 * from) & 3;
    if (sign == 1) {
      if (!IsFloatFormat(d.format)) Problem(std::string("signed texture ") + GetTextureFormat(d.format).name);
      sign = 0;
    }
    signs |= sign << (2 * i);
  }
  binding.parameters = {1.0f / float(d.width), 1.0f / float(d.height), std::exp2(float(d.exponent)), signs | binding.index << 8 | (fetch[4] >> 12 & 0x3FF) << 22};

  Image* image = nullptr;
  bool swapped = false;
  if (const auto found = copies_.find(d.base_address); found != copies_.end() && !d.last_level && d.layers == 1) {
    Copy& copy = *found->second;
    const bool same_size = copy.image.width == d.width && copy.image.height == d.height;
    const bool same_kind = copy.depth == (d.format == 22) && (copy.depth || d.format == 6);
    // The CPU may have reused the memory for another texture since.
    if (host_.watch && Version(d.base_address, ((copy.pitch + 31) & ~31u) * ((copy.image.height + 31) & ~31u) * 4) > copy.version) image = nullptr;
    else if (same_size && same_kind) image = &copy.image, swapped = copy.swapped;
    else if (copy.frame + 1 >= frame_) Problem("copied picture sampled with another size or format");
  }
  if (!image) image = &GetTexture(fetch, d)->image;
  // Both settings can change while playing.
  const uint32_t filtering = uint32_t(settings.anisotropy & 0xFF) | uint32_t(settings.soft_shadows) << 8;
  if (!image->image || (image->id == binding.bound && filtering == binding.filtering)) return;
  binding.bound = image->id;
  binding.filtering = filtering;
  const VkImageViewType type = d.shape == TextureShape::kCube ? VK_IMAGE_VIEW_TYPE_CUBE : d.shape == TextureShape::k3D ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
  const HostFormat format = GetHostFormat(d.format);
  std::deque<std::pair<uint64_t, uint32_t>>& free = table_free_[int(binding.kind)];
  if (binding.view) now_->dead_views.push_back(binding.view), free.push_back({frame_, binding.index});
  binding.view = MakeView(*image, type, VK_IMAGE_ASPECT_COLOR_BIT, Swizzle(d.swizzle, format.swizzle, swapped));
  // A new slot, since earlier frames may still read the old one.
  const uint32_t slots[3] = {kTableSize, 64, 1024};
  uint32_t& used = table_used_[int(binding.kind)];
  if (!free.empty() && free.front().first + kFrames < frame_) {
    binding.index = free.front().second;
    free.pop_front();
  } else if (used < slots[int(binding.kind)]) {
    binding.index = used++;
  } else {
    vkDestroyImageView(device_.device, binding.view, nullptr);
    binding.view = VK_NULL_HANDLE;
    binding.index = 0;
    binding.bound = 0;
    binding.parameters.signs_index_bias = 0;
    return Problem("texture table full");
  }
  binding.parameters.signs_index_bias = signs | binding.index << 8 | (fetch[4] >> 12 & 0x3FF) << 22;
  SetTable(uint32_t(binding.kind), binding.index, GetSampler(fetch, binding.key[6]), binding.view);
}

Renderer::Binding& Renderer::GetBinding(const uint32_t* fetch, const TextureUse& use) {
  std::array<uint32_t, 7> key;
  std::memcpy(key.data(), fetch, 24);
  key[6] = uint32_t(use.mag_filter) | uint32_t(use.min_filter) << 2 | uint32_t(use.mip_filter) << 4 | uint32_t(use.aniso_filter) << 6 | uint32_t(use.kind) << 16;
  Binding*& recent = recent_bindings_[use.slot & 31 | uint32_t(use.mag_filter & 1) << 5];
  if (recent && recent->key == key) return *recent;
  std::unique_ptr<Binding>& binding = bindings_[key];
  if (!binding) {
    binding = std::make_unique<Binding>();
    binding->key = key;
    binding->kind = use.kind;
  }
  recent = binding.get();
  return *binding;
}

// Indices in the PC's byte order.
bool Renderer::GetIndices(const CommandReader& state, const DrawCommand& draw, Indices& out) {
  const uint32_t bytes = draw.index_count * draw.index_bytes;
  if (draw.index_base >= kMemorySize || bytes > kMemorySize - draw.index_base) return false;
  Indices& entry = indices_[{draw.index_base, draw.index_count, draw.index_bytes, draw.index_endian}];
  if (entry.buffer && entry.checked == version_) return out = entry, true;
  const uint64_t version = Version(draw.index_base, bytes);
  entry.checked = version_;
  if (entry.buffer && entry.version >= version) return out = entry, true;
  VkDeviceSize at = (index_used_ + 3) & ~VkDeviceSize(3);
  if (at + bytes > kIndexHeapSize) {
    Problem("index memory full");  // Emptied between frames.
    return false;
  }
  index_used_ = at + bytes;
  ++counts_.index_conversions;
  if (host_.watch) host_.watch(draw.index_base, bytes, false);
  const uint8_t* from = state.memory() + draw.index_base;
  uint8_t* to = index_heap_.data + at;
  uint32_t largest = 0;
  if (draw.index_bytes == 2) {
    for (uint32_t i = 0; i < draw.index_count; ++i) {
      uint16_t v;
      std::memcpy(&v, from + i * 2, 2);
      if (draw.index_endian == 1 || draw.index_endian == 2) v = uint16_t(v >> 8 | v << 8);
      std::memcpy(to + i * 2, &v, 2);
      largest = std::max(largest, uint32_t(v));
    }
  } else {
    for (uint32_t i = 0; i < draw.index_count; ++i) {
      uint32_t v;
      std::memcpy(&v, from + i * 4, 4);
      v = SwapEndian(v, draw.index_endian);
      std::memcpy(to + i * 4, &v, 4);
      largest = std::max(largest, v);
    }
  }
  return out = indices_[{draw.index_base, draw.index_count, draw.index_bytes, draw.index_endian}] = {index_heap_.buffer, at, version, version_, largest}, true;
}

// Draws.

std::string Renderer::RangeWhere(const std::array<uint32_t, 6>& pipe_key, const ShaderCode* vertex_code, const ShaderCode* pixel_code) const {
  std::ostringstream text;
  text << "pass " << (trace_.empty() ? 0 : trace_.size() - 1) << " pipeline " << pipe_key[0] << "." << pipe_key[1] << "." << pipe_key[2] << "." << pipe_key[3]
       << " vs " << std::hex << vertex_code->hash << " ps " << (pixel_code ? pixel_code->hash : 0ull);
  return text.str();
}

void Renderer::Draw(const CommandReader& state, const DrawCommand& draw) {
  struct Timer {
    std::chrono::steady_clock::time_point from;
    double& target;
    explicit Timer(double& t) : target(t) { if (TimingEnabled()) from = std::chrono::steady_clock::now(); }
    ~Timer() { if (TimingEnabled()) target += std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count(); }
  } timer(counts_.draw_seconds);
  if (!ok_) return;
  guest_ = state.memory();
  const uint32_t* const r = state.registers();
  const uint32_t mode = r[0x2208] & 7;
  BeginFrame();
  if (mode == 6) return CopyOut(state);
  const uint32_t depth_control = r[0x2200], mask = mode == 4 ? r[0x2104] & 15 : 0;
  // Visibility queries draw points that change nothing.
  if ((!mask && !(depth_control & 3)) || !draw.index_count) {
    ++counts_.skipped;
    return;
  }
  if (mode == 4 && r[0x2104] >> 4 && r[0x2104] != 0xFFFF) Problem("several colour targets");
  if (draw.primitive == kRectangles) {
    if (!RecordClear(state)) Problem("rectangle draw that is not a clear");
    return;
  }
  const ShaderCode* vertex_code = state.shader(ShaderStage::kVertex);
  const ShaderCode* pixel_code = mode == 4 ? state.shader(ShaderStage::kPixel) : nullptr;
  if (!vertex_code || (mode == 4 && !pixel_code)) return Problem("draw without shader");

  VkPrimitiveTopology topology;
  switch (draw.primitive) {
    case 2: topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
    case 3: topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; break;
    case 4: case kQuads: topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
    case 5: topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN; break;
    case 6: topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
    default: return Problem("primitive type " + std::to_string(draw.primitive));
  }

  // Where it goes.
  const uint32_t surface = r[0x2000], samples = 1u << (surface >> 16 & 3), pitch = surface & 0x3FFF;
  if (r[0x2002] >> 16 & 1) Problem("floating point depth");
  if (r[0x2001] >> 16 & 15 || r[0x2001] >> 20 & 63) Problem("colour target format");
  const TargetKey color{r[0x2001] & 0xFFF, pitch, samples, false}, depth{r[0x2002] & 0xFFF, pitch, samples, true};
  const Rect scissor = Scissor(state);
  if (scissor.left >= scissor.right || scissor.top >= scissor.bottom) return;
  BeginPass(mode == 4 ? &color : nullptr, &depth, uint32_t(std::min(scissor.bottom, 2048)));
  if (skipping_) { ++counts_.skipped; return; }

  // Shaders.
  ConvertOptions pixel_options;
  if (pixel_code && r[reg::kProgramControl] >> 18 & 1) pixel_options.pixel_position_register = int(r[reg::kContextMisc] >> 8 & 0xFF);
  if (pixel_code && r[0x2202] >> 4 & 1) pixel_options.alpha_to_mask_samples = samples;
  // Bits 2 and 3 of the misc register: 0 centroid only, 1 centre only, 2 per interpolator.
  if (pixel_code && samples > 1) {
    const uint32_t control = r[reg::kContextMisc] >> 2 & 3;
    pixel_options.centroid_inputs = control == 0 ? 0xFFFF : control == 2 ? ~r[0x2182] >> 16 & 0xFFFF : 0;
  }
  Shader* pixel = pixel_code ? GetShader(*pixel_code, pixel_options) : nullptr;
  ConvertOptions vertex_options;
  if (pixel) vertex_options.extra_outputs = pixel->converted.inputs;
  Shader* vertex = GetShader(*vertex_code, vertex_options);
  if (SkipShader(vertex_code->hash, pixel_code ? pixel_code->hash : 0)) {
    ++counts_.shader_skipped;
    static bool told = false;
    if (!told) {
      told = true;
      std::ostringstream line;
      line << "workaround: skipped draws of the Adreno X1-85 celebration shader vs " << std::hex << vertex_code->hash << " ps "
           << (pixel_code ? pixel_code->hash : 0ull) << std::dec << " (GPU timeout, WER LiveKernelEvent 141); " << counts_.shader_skipped << " skipped";
      Problem(line.str());
    }
    // What the celebration pixel shader's samples resolve to: the table entry, its image and whether it is bound.
    if (std::getenv("NHL_DIRECT_SAMPLE_LOG") && pixel) {
      const uint64_t stamp = frame_ << 16 | (copy_generation_ & 0xFFFF);
      for (const TextureUse& use : pixel->converted.textures) {
        const uint32_t* fetch_constant = r + reg::kFetchConstants + use.slot * 6;
        uint32_t fetch[6];
        std::memcpy(fetch, fetch_constant, sizeof(fetch));
        TextureDescription description;
        const bool decoded = description.Decode(fetch);
        Binding& binding = GetBinding(fetch_constant, use);
        if (binding.checked != stamp) Refresh(binding);
        const uint32_t index = binding.parameters.signs_index_bias >> 8 & 0x3FFF;
        const uint32_t table = use.kind == TextureKind::k3D ? 64u : use.kind == TextureKind::kCube ? 1024u : kTableSize;
        std::ostringstream sample;
        sample << "celebration sample: slot " << use.slot << " info.w " << std::hex << fetch[4] << std::dec << " index " << index << " of " << table << " bound "
               << (binding.view != VK_NULL_HANDLE && binding.bound != 0 ? "yes" : "NO") << " image " << binding.bound;
        if (decoded)
          sample << " " << description.width << "x" << description.height << "x" << description.depth << " format " << int(description.format) << " levels "
                 << description.first_level << "-" << description.last_level << " layers " << description.layers << " at " << description.base_address;
        sample << " kind " << int(use.kind);
        Problem(sample.str());
      }
    }
    return;
  }

  const uint32_t color_control = r[0x2202], line = topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST || topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
  const std::array<uint32_t, 6> pipe_key{vertex->id, pixel ? pixel->id : 0, mask ? r[0x2201] & 0x1FFF1FFF : 0x00010001,
                                         mask | uint32_t(pass_color_ != nullptr) << 5, samples, line};
  const VkPipeline pipeline = GetPipeline(pipe_key, vertex, pixel, pass_depth_->image.format);
  if (!pipeline) return;
  if (pipeline_log_on_) frame_pipes_.push_back(pipe_key);
  ++pass_draws_;
  if (diag_) {
    std::ostringstream pipe;
    pipe << "last pipe " << pipe_key[0] << "." << pipe_key[1] << "." << pipe_key[2] << "." << pipe_key[3] << " vs " << std::hex << vertex_code->hash << " ps "
         << (pixel_code ? pixel_code->hash : 0ull);
    pass_pipeline_ = pipe.str();
  }
  VkCommandBuffer commands = now_->commands;
  if (bound_.pipeline != pipeline) vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, bound_.pipeline = pipeline);

  // State that changes without a new pipeline.
  const uint32_t raster = r[0x2205], stencil_reference = r[0x210D];
  const bool z_test = depth_control >> 1 & 1, stencil = depth_control & 1, restart = raster >> 21 & 1;
  if (stencil && depth_control >> 7 & 1) Problem("separate stencil for back faces");
  const bool strip = draw.primitive == 3 || draw.primitive == 5 || draw.primitive == 6;
  if (restart && draw.indexed && strip && r[0x2103] != (draw.index_bytes == 2 ? 0xFFFFu : ~0u)) Problem("restart index");
  if (raster >> 3 & 3) Problem("wireframe");
  const uint32_t bias_side = raster & 1 ? 0x2382 : 0x2380;
  const bool bias = raster >> (raster & 1 ? 12 : 11) & 1;
  const std::array<uint32_t, 12> fixed{uint32_t(topology) | uint32_t(restart && strip && draw.indexed) << 8, raster & 7,
                                       uint32_t(z_test) | uint32_t(z_test && depth_control >> 2 & 1) << 1 | (depth_control >> 4 & 7) << 4,
                                       stencil ? 1 | (depth_control >> 8 & 0xFFF) << 4 : 0, stencil ? stencil_reference & 0xFFFFFF : 0,
                                       bias ? r[bias_side] : 0, bias ? r[bias_side + 1] : 0,
                                       uint32_t(scissor.left) | uint32_t(scissor.top) << 16, uint32_t(scissor.right) | uint32_t(scissor.bottom) << 16,
                                       r[0x2105] ^ r[0x2106] * 3, r[0x2107], r[0x2108]};
  const bool all = !bound_.valid;
  auto changed = [&](size_t i) { return all || bound_.state[i] != fixed[i]; };
  if (changed(0)) {
    vkCmdSetPrimitiveTopology(commands, topology);
    vkCmdSetPrimitiveRestartEnable(commands, fixed[0] >> 8);
  }
  if (changed(1)) {
    vkCmdSetCullMode(commands, (raster & 1 ? VK_CULL_MODE_FRONT_BIT : 0) | (raster & 2 ? VK_CULL_MODE_BACK_BIT : 0));
    vkCmdSetFrontFace(commands, raster & 4 ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE);
  }
  if (changed(2)) {
    vkCmdSetDepthTestEnable(commands, z_test);
    vkCmdSetDepthWriteEnable(commands, fixed[2] >> 1 & 1);
    vkCmdSetDepthCompareOp(commands, VkCompareOp(depth_control >> 4 & 7));
  }
  if (changed(3)) {
    vkCmdSetStencilTestEnable(commands, stencil);
    vkCmdSetStencilOp(commands, VK_STENCIL_FACE_FRONT_AND_BACK, VkStencilOp(depth_control >> 11 & 7), VkStencilOp(depth_control >> 14 & 7),
                      VkStencilOp(depth_control >> 17 & 7), VkCompareOp(depth_control >> 8 & 7));
  }
  if (changed(4)) {
    vkCmdSetStencilReference(commands, VK_STENCIL_FACE_FRONT_AND_BACK, stencil_reference & 255);
    vkCmdSetStencilCompareMask(commands, VK_STENCIL_FACE_FRONT_AND_BACK, stencil_reference >> 8 & 255);
    vkCmdSetStencilWriteMask(commands, VK_STENCIL_FACE_FRONT_AND_BACK, stencil_reference >> 16 & 255);
  }
  if (changed(5) || changed(6)) {
    // The console counts slope in sixteenths of a pixel.
    // Ours may be smaller, so depth changes less from one to the next.
    const float slope = Float(fixed[5]) / 16.0f * Scale(), constant = Float(fixed[6]) * 16777216.0f;
    vkCmdSetDepthBiasEnable(commands, slope != 0 || constant != 0);
    vkCmdSetDepthBias(commands, constant, 0, slope);
  }
  if (changed(7) || changed(8)) {
    const uint32_t right = std::min<uint32_t>(scissor.right, pass_depth_->image.width), bottom = std::min<uint32_t>(scissor.bottom, pass_depth_->image.height);
    const VkRect2D rect = PxRect(std::min<int32_t>(scissor.left, right), std::min<int32_t>(scissor.top, bottom), right, bottom);
    vkCmdSetScissor(commands, 0, 1, &rect);
  }
  if (changed(9) || changed(10) || changed(11)) vkCmdSetBlendConstants(commands, reinterpret_cast<const float*>(&r[0x2105]));
  bound_.state = fixed;

  // Position: the viewport takes the place of the console's scale and offset.
  const uint32_t vte = r[0x2206], clip = r[0x2204];
  const Rect window = raster >> 16 & 1 ? WindowOffset(state) : Rect{};
  const float half = r[0x2302] & 1 ? 0.0f : 0.5f;
  const float sx = vte & 1 ? Float(r[0x210F]) : 1, ox = (vte & 2 ? Float(r[0x2110]) : 0) + float(window.left) + half;
  const float sy = vte & 4 ? Float(r[0x2111]) : 1, oy = (vte & 8 ? Float(r[0x2112]) : 0) + float(window.top) + half;
  const float sz = vte & 16 ? Float(r[0x2113]) : 1, oz = vte & 32 ? Float(r[0x2114]) : 0;
  struct {
    float scale[4], offset[4];
    uint32_t flags[4];
  } place = {{1, 1, 1, 0}, {0, 0, 0, 0}, {vte >> 8 & 7, 0, 0, 0}};
  std::array<float, 6> viewport;
  if (!(clip >> 16 & 1) && sx != 0 && sy != 0) {
    viewport = {ox - std::abs(sx), oy - std::abs(sy), 2 * std::abs(sx), 2 * std::abs(sy), oz, oz + sz};
    place.scale[0] = sx < 0 ? -1.0f : 1.0f;
    place.scale[1] = sy < 0 ? -1.0f : 1.0f;
    if (viewport[4] < 0 || viewport[4] > 1 || viewport[5] < 0 || viewport[5] > 1) Problem("depth range outside 0 to 1");
  } else {
    const float w = float(pass_depth_->image.width), h = float(pass_depth_->image.height);
    viewport = {0, 0, w, h, 0, 1};
    place.scale[0] = 2 * sx / w, place.scale[1] = 2 * sy / h, place.scale[2] = sz;
    place.offset[0] = 2 * ox / w - 1, place.offset[1] = 2 * oy / h - 1, place.offset[2] = oz;
  }
  if (all || bound_.viewport != viewport) {
    const float k = Scale();
    const VkViewport v{viewport[0] * k, viewport[1] * k, viewport[2] * k, viewport[3] * k, viewport[4], viewport[5]};
    vkCmdSetViewport(commands, 0, 1, &v);
    bound_.viewport = viewport;
  }
  bound_.valid = true;

  // Shader parameters: position, vertex stage, pixel stage, alpha test, in one piece.
  const VkDeviceSize align = std::max<VkDeviceSize>(limits_.minUniformBufferOffsetAlignment, 16);
  auto up = [&](VkDeviceSize v) { return (v + align - 1) & ~(align - 1); };
  const VkDeviceSize vertex_bytes = vertex->converted.ParameterWords() * 4, pixel_bytes = pixel ? pixel->converted.ParameterWords() * 4 : 0;
  const VkDeviceSize head = up(sizeof(place)), tail = up(32);
  // The descriptors cover 16 KB from where they point.
  const VkDeviceSize total = head + tail + up(vertex_bytes) + up(pixel_bytes);
  const Slice slice = Take(now_->parameters, total + 16384, align, true);
  now_->parameters.used -= 16384;
  counts_.parameter_bytes += total;
  std::memcpy(slice.data, &place, sizeof(place));
  const struct {
    float scale[4];
    uint32_t function, reference, unused[2];
  } alpha = {{1, 1, 1, 1}, color_control >> 3 & 1 ? color_control & 7 : 7, r[0x210E], {color_control >> 24, 0}};
  std::memcpy(slice.data + head, &alpha, sizeof(alpha));
  Shader* const stages[2] = {vertex, pixel};
  const VkDeviceSize starts[2] = {head + tail, head + tail + up(vertex_bytes)};
  alignas(16) uint32_t scratch[4096];
  const uint64_t stamp = frame_ << 16 | (copy_generation_ & 0xFFFF);
  for (int stage = 0; stage < 2; ++stage) {
    if (!stages[stage]) continue;
    const ConvertedShader& shader = stages[stage]->converted;
    TextureParameters textures[32];
    for (size_t i = 0; i < std::min<size_t>(shader.textures.size(), 32); ++i) {
      const TextureUse& use = shader.textures[i];
      Binding& binding = GetBinding(r + reg::kFetchConstants + use.slot * 6, use);
      if (binding.checked != stamp) Refresh(binding);
      textures[i] = binding.parameters;
    }
    if (shader.ParameterWords() > 4096) return Problem("too many shader parameters");
    FillParameters(shader, ShaderStage(stage), r, textures, scratch);
    std::memcpy(slice.data + starts[stage], scratch, shader.ParameterWords() * 4);
    for (uint8_t fetch : shader.vertex_fetches) {
      const uint32_t* constant = r + reg::kFetchConstants + fetch * 2;
      UseMemory(constant[0] & kMemoryMask & ~3u, (constant[1] >> 2 & 0xFFFFFF) * 4);
    }
  }
  const uint32_t base = uint32_t(slice.offset);
  const uint32_t offsets[4] = {base, base + uint32_t(starts[0]), base + uint32_t(starts[1]), base + uint32_t(head)};
  const VkDescriptorSet sets[2] = {now_->sets[slice.block], table_};
  vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, all ? 2 : 1, sets, 4, offsets);

  const int32_t first_vertex = int32_t(r[0x2102] << 8) >> 8;
  if (range_check_) {
    // Every guest range this draw names, against the 512 MiB of console memory and the draw's own fetch window.
    const std::string where = RangeWhere(pipe_key, vertex_code, pixel_code);
    for (uint8_t fetch : vertex->converted.vertex_fetches) {
      const uint32_t* constant = r + reg::kFetchConstants + fetch * 2;
      const uint64_t first = (constant[0] & kMemoryMask) >> 2, words = (constant[1] >> 2) & 0xFFFFFF;
      if (first + words > (kMemorySize >> 2))
        Problem("range: draw vertex fetch " + std::to_string(fetch) + " window " + std::to_string(first) + "+" + std::to_string(words) +
                " words past 512 MiB, " + where);
    }
    const Shader* const checked[2] = {vertex, pixel};
    for (const Shader* shader : checked) {
      if (!shader) continue;
      for (const TextureUse& use : shader->converted.textures) {
        uint32_t fetch[6];
        std::memcpy(fetch, r + reg::kFetchConstants + use.slot * 6, sizeof(fetch));
        TextureDescription description;
        if (!description.Decode(fetch)) continue;
        for (uint32_t level = description.first_level; level <= description.last_level; ++level) {
          TextureLevel where_level;
          if (!GetTextureLevel(description, level, where_level)) break;
          const uint64_t end = uint64_t(where_level.address) + uint64_t(where_level.layer_bytes) * std::max(description.layers, 1u);
          if (end > kMemorySize) {
            Problem("range: draw texture slot " + std::to_string(use.slot) + " level " + std::to_string(level) + " ends at " + std::to_string(end) +
                    " past 512 MiB, " + where);
            break;
          }
        }
      }
    }
  }
  if (draw.primitive == kQuads) {
    if (draw.indexed || draw.index_count / 4 > kMaxQuads) return Problem("indexed or too many quads");
    if (bound_.index_buffer != quads_.buffer) {
      vkCmdBindIndexBuffer(commands, quads_.buffer, 0, VK_INDEX_TYPE_UINT32);
      bound_.index_buffer = quads_.buffer;
    }
    vkCmdDrawIndexed(commands, draw.index_count / 4 * 6, 1, 0, first_vertex, 0);
  } else if (draw.indexed) {
    Indices indices;
    if (!GetIndices(state, draw, indices)) return Problem("indices outside memory");
    const VkIndexType type = draw.index_bytes == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    if (bound_.index_buffer != indices.buffer || bound_.index_type != type) {
      vkCmdBindIndexBuffer(commands, indices.buffer, 0, type);
      bound_.index_buffer = indices.buffer;
      bound_.index_type = type;
    }
    vkCmdDrawIndexed(commands, draw.index_count, 1, uint32_t(indices.offset / draw.index_bytes), first_vertex, 0);
    if (range_check_)
      for (uint8_t fetch : vertex->converted.vertex_fetches) {
        const uint32_t* constant = r + reg::kFetchConstants + fetch * 2;
        const uint64_t words = (constant[1] >> 2) & 0xFFFFFF;
        if (uint64_t(indices.max_index) + 1 > words)
          Problem("range: draw index " + std::to_string(indices.max_index) + " past vertex fetch " + std::to_string(fetch) + " of " +
                  std::to_string(words) + " words, " + RangeWhere(pipe_key, vertex_code, pixel_code));
      }
  } else {
    vkCmdDraw(commands, draw.index_count, 1, uint32_t(first_vertex), 0);
    if (range_check_ && first_vertex >= 0)
      for (uint8_t fetch : vertex->converted.vertex_fetches) {
        const uint32_t* constant = r + reg::kFetchConstants + fetch * 2;
        const uint64_t words = (constant[1] >> 2) & 0xFFFFFF;
        if (uint64_t(first_vertex) + draw.index_count > words)
          Problem("range: draw vertices " + std::to_string(first_vertex) + "+" + std::to_string(draw.index_count) + " past vertex fetch " +
                  std::to_string(fetch) + " of " + std::to_string(words) + " words, " + RangeWhere(pipe_key, vertex_code, pixel_code));
      }
  }
  ++counts_.draws;
  if (diag_) {
    if (draws_.size() >= kDrawRecords) draws_.pop_front();
    std::ostringstream text;
    text << "#" << counts_.draws << " pass " << (trace_.empty() ? 0 : trace_.size() - 1) << " prim " << draw.primitive << " " << (draw.indexed ? "indexed" : "array")
         << " count " << draw.index_count << " first " << first_vertex << " vs " << std::hex << vertex_code->hash << " ps " << (pixel_code ? pixel_code->hash : 0ull)
         << " pipeline " << pipe_key[0] << "." << pipe_key[1] << "." << pipe_key[2] << "." << pipe_key[3] << " target " << std::dec << (pass_depth_ ? pass_depth_->key.pitch : 0) << "x"
         << (pass_depth_ ? pass_depth_->image.height : 0) << " s" << (pass_depth_ ? pass_depth_->key.samples : 0) << " depth@" << (pass_depth_ ? pass_depth_->key.base : 0)
         << " fetches " << vertex->converted.vertex_fetches.size() << " tex " << vertex->converted.textures.size() << "+" << (pixel ? pixel->converted.textures.size() : 0);
    draws_.push_back(text.str());
  }
}

bool Renderer::ReadPicture(std::vector<uint32_t>& rgba, uint32_t& width, uint32_t& height, uint32_t address) {
  const auto found = copies_.find(address);
  Copy* const copy = address ? found == copies_.end() ? nullptr : found->second.get() : shown_;
  if (!copy) return false;
  BeginFrame();
  width = uint32_t(Px(copy->image.width));
  height = uint32_t(Px(copy->image.height));
  Memory buffer = MakeBuffer(VkDeviceSize(width) * height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, false);
  Barrier(now_->commands, copy->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {width, height, 1};
  vkCmdCopyImageToBuffer(now_->commands, copy->image.image, copy->image.layout, buffer.buffer, 1, &region);
  Barrier(now_->commands, copy->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  Submit();
  WaitForGpu();
  rgba.resize(size_t(width) * height);
  if (buffer.data) std::memcpy(rgba.data(), buffer.data, rgba.size() * 4);
  if (copy->depth) {  // Most depths are close to 1, so stretch what is there.
    float low = 1, high = 0;
    for (uint32_t pixel : rgba) low = std::min(low, Float(pixel)), high = std::max(high, Float(pixel));
    for (uint32_t& pixel : rgba) pixel = uint32_t((Float(pixel) - low) / std::max(high - low, 1e-9f) * 255.0f) * 0x10101 | 0xFF000000;
  }
  vkDestroyBuffer(device_.device, buffer.buffer, nullptr);
  vkFreeMemory(device_.device, buffer.memory, nullptr);
  return ok_;
}

std::vector<uint32_t> Renderer::CopiedAddresses() const {
  std::vector<uint32_t> out;
  for (auto& [address, copy] : copies_) out.push_back(address);
  return out;
}

}  // namespace nhl::direct
