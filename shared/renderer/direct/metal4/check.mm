#include "renderer.h"
#include "live.h"
#include "texture.h"
#include <bit>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <stdexcept>

using namespace nhl::direct;

namespace {
void Packet(CommandReader& reader, uint32_t opcode, std::vector<uint32_t> data) {
  data.insert(data.begin(), 0xC0000000u | (uint32_t(data.size() - 1) << 16) | (opcode << 8));
  for (auto& word : data) word = SwapEndian(word, 2);
  if (!reader.Execute(data.data(), uint32_t(data.size()))) throw std::runtime_error("bad Direct packet");
}

uint32_t Pattern(size_t i, size_t x, size_t y) {
  return uint32_t(0xFF000000u | (i * 31 + x) | ((y * 7) << 8) | ((x ^ y) << 16));
}

void CheckPixels(id<MTLDevice> device, metal4::Pipelines& cache, const KnownPipelines& known, bool textured) {
  // screenquad.fxo and screenclear.fxo from the local installation.
  const uint64_t vs = textured ? 0x8d0e57cb6c375ccfull : 0xdefcff648cbb94f3ull;
  const uint64_t ps = textured ? 0x15aff4727ddac678ull : 0xe8f231b1be5887b6ull;
  KnownPipeline key{vs, ps, uint32_t(textured), -1, 0, 0, 0x07060706, 0x2f, 1, 0};
  const auto& program = cache.Prepare(key, known);
  const auto& fetches = program.vertex->layout.vertex_fetches;
  const auto& constants = program.pixel->layout.constants;
  const auto& textures = program.pixel->layout.textures;
  if (fetches.size() != 1 || constants.size() != size_t(!textured) || textures.size() != size_t(textured))
    throw std::runtime_error("unexpected screen shader layout");

  constexpr size_t width = 64, height = 32, count = 7;
  // Solid covers the top half. The textured strip covers the entire target.
  const float bottom = textured ? 1.0f : 0.0f;
  const float vertices[][4] = {{-1,-1,0,0}, {1,-1,1,0}, {-1,bottom,0,1}, {1,bottom,1,1}};
  constexpr uint32_t image = 4096;
  auto memory = [device newBufferWithLength:image + width * height * 4 options:MTLResourceStorageModeShared];
  if (!memory) throw std::runtime_error("guest buffer allocation failed");
  std::memcpy(static_cast<uint8_t*>(memory.contents) + sizeof(vertices[0]), vertices, sizeof(vertices));
  metal4::Renderer renderer(device, cache, known, memory);
  CommandReader reader(static_cast<uint8_t*>(memory.contents), &renderer);
  for (auto hash : {vs, ps}) {
    const auto& shader = known.shaders.at(hash);
    std::vector<uint32_t> load{uint32_t(shader.stage), uint32_t(shader.words.size())};
    load.insert(load.end(), shader.words.begin(), shader.words.end());
    Packet(reader, 0x2B, std::move(load));
  }
  reader.SetRegister(reg::kModeControl, 4);
  reader.SetRegister(reg::kFetchConstants + 2 * fetches.front() + 1, sizeof(vertices) + sizeof(vertices[0]));
  reader.SetRegister(0x2102, 1);
  if (textured) {
    // Tiled RGBA8, byte-swapped dwords, clamped axes, identity swizzle.
    const uint32_t fetch[6] = {(2 << 22) | 0x80004802u, image | (2 << 6) | 6,
                               (width - 1) | ((height - 1) << 13), 0x688 << 1, 0, 1 << 9};
    reader.SetRegisters(reg::kFetchConstants + 6 * textures.front().slot, fetch, 6);
  }
  reader.SetRegister(reg::kPixelConstants, 255 << 12);
  reader.SetRegister(0x2201, key.blend);
  auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                               width:width height:height mipmapped:NO];
  desc.storageMode = MTLStorageModeShared;
  desc.usage = MTLTextureUsageRenderTarget;
  std::array<id<MTLTexture>, count> targets;
  for (size_t i = 0; i < count; ++i) {
    targets[i] = [device newTextureWithDescriptor:desc];
    renderer.Begin(targets[i], MTLClearColorMake(0, 0, 1, 1));
    reader.SetRegister(0x2104, !textured && i % 2 ? 2 : 15);
    if (textured) {
      uint32_t pixels[height][width];
      for (size_t y = 0; y < height; ++y)
        for (size_t x = 0; x < width; ++x) pixels[y][x] = Pattern(i, x, y);
      if (!PackPicture(&pixels[0][0], 0, 0, width, height, width, 2, image, reader.memory()))
        throw std::runtime_error("texture packing failed");
    } else {
      const float color[] = {1, float(i) / float(count - 1), 0, 1};
      for (size_t j = 0; j < 4; ++j)
        reader.SetRegister(reg::kFloatConstants + 4 * constants.front() + j, std::bit_cast<uint32_t>(color[j]));
    }
    if (i % 3 == 0) {
      Packet(reader, 0x36, {(4 << 16) | (2 << 6) | 6});
    } else {
      constexpr uint32_t address = 256;
      const bool wide = i % 3 == 2;
      const uint32_t indices[] = {0, 1, 2, 2, 1, 3};
      for (size_t j = 0; j < 6; ++j) {
        auto* dest = reader.memory() + address + j * (wide ? 4 : 2);
        if (wide) {
          const uint32_t value = __builtin_bswap32(indices[j]);
          std::memcpy(dest, &value, 4);
        } else {
          const uint16_t value = __builtin_bswap16(indices[j]);
          std::memcpy(dest, &value, 2);
        }
      }
      Packet(reader, 0x22, {0, (6 << 16) | (uint32_t(wide) << 11) | 4, address, ((wide ? 2u : 1u) << 30) | 6});
    }
    Packet(reader, 0x64, {0, 0, width, height});
  }
  renderer.Drain();
  for (size_t i = 0; i < count; ++i) {
    uint8_t rgba[height][width][4];
    [targets[i] getBytes:rgba bytesPerRow:width * 4 fromRegion:MTLRegionMake2D(0,0,width,height) mipmapLevel:0];
    for (size_t y = 0; y < height; ++y) {
      const bool top = y < height / 2;
      const bool red = top && i % 2 == 0;
      const int green = top ? int(255 * i / (count - 1)) : 0;
      for (size_t x = 0; x < width; ++x) {
        auto* p = rgba[y][x];
        uint32_t word;
        std::memcpy(&word, p, sizeof(word));
        const bool solid = p[0] == (red ? 255 : 0) && std::abs(p[1] - green) <= 1 && p[2] == (red ? 0 : 255) && p[3] == 255;
        if (textured ? word != Pattern(i, x, y) : !solid) {
          fprintf(stderr, "frame=%zu x=%zu y=%zu rgba=%u,%u,%u,%u\n", i,x,y,p[0],p[1],p[2],p[3]);
          throw std::runtime_error("GPU readback mismatch");
        }
      }
    }
  }
  printf("%s frames=%zu geometry=auto,index16,index32 verified_pixels=%zu\n",
         textured ? "screen-quad" : "screen-clear", count, width * height * count);
}
// Send guest packets through the actual two-frame renderer and mailbox handoff.
// Reuse the guest addresses while the preceding frame can still be on the GPU.
void CheckPresentation(id<MTLDevice> device, const KnownPipelines& known, unsigned layers = 0, bool split = false,
                       uint32_t height = 1440) {
  constexpr uint32_t w = 1280, h = 720, samples = 2, shadow = 0x400000, front = 0x800000;
  constexpr uint32_t frames = 8;
  const uint32_t width = height * 16 / 9;
  auto queue = [device newCommandQueue];
  auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                 width:width
                                                                height:height
                                                             mipmapped:NO];
  desc.storageMode = MTLStorageModeShared;
  desc.usage = MTLTextureUsageRenderTarget;
  std::array<id<MTLTexture>, frames> output{};
  std::vector<uint8_t> memory(front + w * (h + 32) * 4);
  metal4::Live live(height);
  KnownPipelines screen;
  for (auto hash : {0x8d0e57cb6c375ccfull, 0x15aff4727ddac678ull}) screen.shaders.emplace(hash, known.shaders.at(hash));
  screen.pipelines.push_back({0x8d0e57cb6c375ccfull, 0x15aff4727ddac678ull, 1, -1, 65535, 0, 0x10001, 0x2f, 2, 0});
  live.Prepare(screen);
  CommandReader reader(memory.data(), &live);
  live.watch = [](uint32_t, uint32_t) {};
  uint32_t swaps = 0;
  live.present = [&] {
    auto target = output[swaps % frames];
    if (!target) target = [device newTextureWithDescriptor:desc];
    if (!target || !queue) throw std::runtime_error("presentation setup failed");
    output.at(swaps++ % frames) = target;
    live.Present(queue, target, reader.gamma());
  };
  for (auto hash : {0x8d0e57cb6c375ccfull, 0x15aff4727ddac678ull}) {
    const auto& shader = known.shaders.at(hash);
    std::vector<uint32_t> load{uint32_t(shader.stage), uint32_t(shader.words.size())};
    load.insert(load.end(), shader.words.begin(), shader.words.end());
    Packet(reader, 0x2B, std::move(load));
  }
  const auto vs = ConvertShader(known.shaders.at(0x8d0e57cb6c375ccfull), {});
  const auto ps = ConvertShader(known.shaders.at(0x15aff4727ddac678ull), {});
  const float quad[][4] = {{-1, -1, 0, 0}, {1, -1, 1, 0}, {-1, 1, 0, 1}, {1, 1, 1, 1}};
  const float rect[] = {0, 0, w, 0, 0, h};
  std::memcpy(memory.data(), quad, sizeof(quad));
  std::memcpy(memory.data() + 256, rect, sizeof(rect));
  reader.SetRegister(0x2000, w | ((samples - 1) << 16));
  reader.SetRegister(0x2002, 1024);
  for (uint32_t index : {0x2082, 0x200F, 0x231A}) reader.SetRegister(index, w | (h << 16));
  reader.SetRegister(0x2206, 15);
  reader.SetRegister(0x2302, 1);
  for (uint32_t i = 0; i < 4; ++i) reader.SetRegister(0x210F + i, std::bit_cast<uint32_t>(float(i < 2 ? w : h) / 2));
  reader.SetRegister(reg::kPixelConstants, 255 << 12);
  reader.SetRegister(0x2201, 0x07060706);
  auto resolve = [&](uint32_t address, bool depth, bool clear = false) {
    reader.SetRegister(reg::kModeControl, 6);
    reader.SetRegister(reg::kCopyAddress, address);
    reader.SetRegister(0x2318, depth ? 4 : (clear ? 256 : 0));
    reader.SetRegister(0x231B, 1u << 24);
    reader.SetRegister(reg::kFetchConstants, 256);
    reader.SetRegister(reg::kFetchConstants + 1, 0);
    Packet(reader, 0x36, {(3 << 16) | (2 << 6) | 8});
  };
  std::array<uint32_t, frames> expected{};
  using Clock = std::chrono::steady_clock;
  constexpr unsigned repeats = 16;
  const unsigned batches = layers ? repeats + 1 : 1;
  Clock::time_point start;
  for (unsigned batch = 0; batch < batches; ++batch) {
    if (batch == 1) {
      live.Finish();
      start = Clock::now();
    }
    for (uint32_t i = 0; i < frames; ++i) {
      const uint32_t value = 21 + 27 * i;
      const bool depth = i < frames / 2;
      uint32_t fetch[] = {(40u << 22) | 0x80004802u, shadow | 22, (w - 1) | ((h - 1) << 13), 5 << 10, 0, 1 << 9};
      if (depth) {
        float clear[3][7] = {{0, 0}, {w, 0}, {0, h}};
        for (auto& point : clear) point[2] = float(value) / 255;
        std::memcpy(memory.data() + 512, clear, sizeof(clear));
        reader.SetRegister(reg::kModeControl, 4);
        reader.SetRegister(0x2200, 0x77);
        reader.SetRegister(reg::kFetchConstants, 512);
        Packet(reader, 0x36, {(3 << 16) | (2 << 6) | 8});
        resolve(shadow, true);
        live.MemoryWritten(shadow, 4096);
        expected[i] = 0xff000000 | value * 0x10101;
      } else {
        expected[i] = 0xff703000 | value;
        fetch[0] = (1u << 22) | 0x80004802u;
        fetch[1] = 4096 | 6;
        fetch[2] = 31 | (31 << 13);
        fetch[3] = 0x688 << 1;
        std::vector<uint32_t> pixels(1024, expected[i]);
        if (!PackPicture(pixels.data(), 0, 0, 32, 32, 32, 0, 4096, memory.data()))
          throw std::runtime_error("bad frame");
        live.MemoryWritten(4096, 4096);
      }
      reader.SetRegister(reg::kModeControl, 4);
      reader.SetRegister(0x2200, 0);
      reader.SetRegister(0x2104, 15);
      const auto address = reg::kFetchConstants + 2 * vs.vertex_fetches.at(0);
      reader.SetRegister(address, 0);
      reader.SetRegister(address + 1, sizeof(quad));
      reader.SetRegisters(reg::kFetchConstants + 6 * ps.textures.at(0).slot, fetch, 6);
      reader.SetRegister(0x2201, layers || !(i % 2) ? 0x10001 : 0x07060706);
      reader.SetRegister(0x2200, layers ? 0x76 : 0);
      for (unsigned draw = 0; draw < std::max(1u, layers); ++draw) Packet(reader, 0x36, {(4 << 16) | (2 << 6) | 6});
      if (!layers) {
        // An always-failing alpha test on the same pipeline must not replace
        // the previous draw with an all-zero texture.
        fetch[1] = 0x200000 | 6;
        fetch[3] = 0x688 << 1;
        reader.SetRegisters(reg::kFetchConstants + 6 * ps.textures.at(0).slot, fetch, 6);
        reader.SetRegister(0x2202, 8);
        Packet(reader, 0x36, {(4 << 16) | (2 << 6) | 6});
        reader.SetRegister(0x2202, 0);
      }
      if (split || (!layers && i == frames - 1)) {
        // Two half-width stores into one guest picture must use the fallback.
        // A second source read needs the multisample contents preserved.
        const float half[] = {0, 0, w / 2, 0, 0, h};
        std::memcpy(memory.data() + 256, half, sizeof(half));
        resolve(front, false);
        resolve(front + (w / 2 / 32) * 4096, false);
      } else {
        resolve(front, false, !layers && i == frames - 2);
      }
      Packet(reader, 0x64, {0, front, w, h});
    }
  }
  live.Finish();
  auto done = [queue commandBuffer];
  [done commit];
  [done waitUntilCompleted];
  if (layers) {
    const auto ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    printf("1440p packets layers=%u swaps=%u ms_per_swap=%.4f\n", layers, frames * repeats, ms / (frames * repeats));
  }
  const auto expectedOpaque = layers ? uint64_t(layers) * batches * frames : frames / 2;
  const auto expectedResolves = split ? 0u : layers ? batches * frames - 1 : frames - 2;
  const auto expectedTiles = split ? batches * frames * 2 : layers ? 0u : 2u;
  if (live.counts.tileResolves != expectedTiles) throw std::runtime_error("missing tiled resolves");
  if (live.counts.opaqueDraws != expectedOpaque || live.counts.inlineResolves != expectedResolves) {
    fprintf(stderr, "opaque=%llu resolves=%llu\n", live.counts.opaqueDraws, live.counts.inlineResolves);
    throw std::runtime_error("unexpected fast path coverage");
  }
  if (live.counts.errors || swaps != frames * batches || done.status != MTLCommandBufferStatusCompleted)
    throw std::runtime_error("presentation failed");
  std::vector<uint32_t> pixels(width * height);
  for (uint32_t i = 0; i < frames; ++i) {
    [output[i] getBytes:pixels.data()
            bytesPerRow:width * 4
             fromRegion:MTLRegionMake2D(0, 0, width, height)
            mipmapLevel:0];
    for (auto color : pixels)
      if (color != expected[i]) {
        fprintf(stderr, "presentation frame %u got %08x expected %08x\n", i, color, expected[i]);
        throw std::runtime_error("presentation mismatch");
      }
  }
  printf("live %ux%u frames=%u opaque=%llu inline=%llu tiles=%llu verified_pixels=%u\n", width, height, frames,
         live.counts.opaqueDraws,
         live.counts.inlineResolves, live.counts.tileResolves, width * height * frames);
}
}  // namespace

int main(int argc, char** argv) {
  @autoreleasepool {
    try {
      const bool bench = argc == 3 && std::string_view(argv[2]) == "--benchmark";
      if (argc != 2 && !bench) throw std::runtime_error("usage: metal4_check <_compiled/shaders> [--benchmark]");
      auto device = MTLCreateSystemDefaultDevice();
      metal4::Pipelines cache(device, 1.0f);
      KnownPipelines known;
      auto added = known.AddFromGame(argv[1]);
      printf("device=%s available=%zu listed=%zu\n", device.name.UTF8String, added, ListedPipelineCount());
      fflush(stdout);
      if (!added || added != ListedPipelineCount()) throw std::runtime_error("incomplete local shader inventory");
      if (bench) {
        if (std::getenv("RINKSIDE_BENCH_SPLIT")) {
          CheckPresentation(device, known, 1, true);
          return 0;
        }
        for (auto layers : {1u, 4u}) {
          @autoreleasepool {
            CheckPresentation(device, known, layers);
          }
        }
        return 0;
      }
      for (const auto& key : known.pipelines) {
        @autoreleasepool {
          try {
            cache.Prepare(key, known);
          } catch (const std::exception& e) {
            fprintf(stderr, "vertex=%llx pixel=%llx %s\n", key.vertex, key.pixel, e.what());
          }
        }
      }
      printf("linked=%zu libraries=%zu\n", cache.size(), cache.stages());
      if (cache.size() != added) return 1;
      auto count = cache.stages();
      for (const auto& key : known.pipelines) cache.Prepare(key, known);
      if (cache.stages() != count || cache.size() != added) throw std::runtime_error("warm cache miss");
      printf("warm=%zu\n", cache.size());
      CheckPixels(device, cache, known, false);
      CheckPixels(device, cache, known, true);
      for (auto height : {720u, 1080u, 1440u}) CheckPresentation(device, known, 0, false, height);
    } catch (const std::exception& e) {
      fprintf(stderr, "%s\n", e.what());
      return 1;
    }
  }
}
