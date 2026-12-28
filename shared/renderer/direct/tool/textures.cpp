// textures <output folder> <recording> [reference]: unpacks every texture the recording samples.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <string>

#include "../reference.h"
#include "../shader_converter.h"
#include "../texture.h"
#include "png.h"
#include "recording.h"


using namespace nhl::direct;

namespace {

// Small pictures of all textures side by side.
class ContactSheet {
 public:
  static constexpr uint32_t kCell = 96, kColumns = 16, kRows = 12;
  explicit ContactSheet(std::string path) : path_(std::move(path)) {}
  void Add(const std::vector<uint32_t>& rgba, uint32_t width, uint32_t height) {
    if (used_ == kColumns * kRows) Flush();
    if (pixels_.empty()) pixels_.assign(size_t(kCell) * kColumns * kCell * kRows, 0xFF804080);
    const uint32_t left = used_ % kColumns * kCell, top = used_ / kColumns * kCell;
    const uint32_t longest = std::max(width, height);
    const uint32_t w = std::max(1u, width * (kCell - 4) / longest), h = std::max(1u, height * (kCell - 4) / longest);
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x)
        pixels_[size_t(top + y) * kCell * kColumns + left + x] = rgba[size_t(y * height / h) * width + x * width / w] | 0xFF000000;
    ++used_;
  }
  void Flush() {
    if (used_) WritePng(path_ + std::to_string(files_++) + ".png", kCell * kColumns, kCell * kRows, pixels_);
    pixels_.clear();
    used_ = 0;
  }

 private:
  std::string path_;
  std::vector<uint32_t> pixels_;
  uint32_t used_ = 0, files_ = 0;
};

// Root mean square difference between a level and the level above, scaled down to its size.
double MipDifference(const std::vector<uint32_t>& big, uint32_t bw, uint32_t bh, const std::vector<uint32_t>& small,
                     uint32_t w, uint32_t h) {
  double sum = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x)
      for (uint32_t c = 0; c < 32; c += 8) {
        uint32_t total = 0, count = 0;
        for (uint32_t v = y * bh / h; v < std::max((y + 1) * bh / h, y * bh / h + 1); ++v)
          for (uint32_t u = x * bw / w; u < std::max((x + 1) * bw / w, x * bw / w + 1); ++u, ++count)
            total += big[size_t(v) * bw + u] >> c & 255;
        const double d = double(total) / count - double(small[size_t(y) * w + x] >> c & 255);
        sum += d * d;
      }
  return std::sqrt(sum / (4.0 * w * h));
}

}  // namespace

int Textures(int argc, char** argv) {
  if (argc < 2) return 2;
  struct Sink : CommandReader::Sink {
    std::map<uint64_t, ConvertedShader> shaders;
    std::set<std::array<uint32_t, 6>> seen;
    std::map<std::string, uint32_t> kinds;
    // Addresses the GPU copies its own pictures to, anywhere in the recording (a frame can sample the last one's).
    std::set<uint32_t> rendered;
    uint32_t bad = 0, from_gpu = 0;
    std::multimap<uint32_t, ReferenceTexture> references;
    std::set<std::array<uint32_t, 6>> checked;
    uint32_t draws = 0, levels = 0, differ = 0, skipped = 0, unbound = 0;
    uint64_t unpacked = 0;
    double seconds = 0;
    std::unique_ptr<ContactSheet> sheet;
    uint32_t mips = 0, odd_mips = 0;
    double mip_difference = 0;

    void Look(const CommandReader& state, const TextureDescription& t) {
      std::vector<uint32_t> above, rgba;
      uint32_t above_width = 0, above_height = 0;
      double worst = 0;
      uint32_t worst_level = 0;
      for (uint32_t i = t.first_level; i <= t.last_level; ++i) {
        TextureLevel level;
        if (!GetTextureLevel(t, i, level)) return;
        std::vector<uint8_t> blocks(UnpackedBytes(t, level));
        const uint32_t w = std::max(t.width >> i, 1u), h = std::max(t.height >> i, 1u);
        if (!UnpackTexture(t, level, 0, state.memory(), blocks.data()) || !DecodeToRgba(t, level, blocks.data(), w, h, rgba)) return;
        if (i == t.first_level) sheet->Add(rgba, w, h);
        else {
          const double d = MipDifference(above, above_width, above_height, rgba, w, h);
          ++mips;
          mip_difference += d;
          if (d > worst) worst = d, worst_level = i;
        }
        above = rgba, above_width = w, above_height = h;
      }
      if (worst > 40) {
        ++odd_mips;
        std::printf("odd mip: %s %ux%u level %u of %u differs by %.0f from the one above, base %08X mips %08X\n",
                    GetTextureFormat(t.format).name, t.width, t.height, worst_level, t.last_level, worst, t.base_address, t.mip_address);
      }
    }

    void Compare(const CommandReader& state, const ReferenceTexture& want) {
      TextureDescription t;
      TextureLevel level;
      const bool decoded = t.Decode(want.fetch);
      if (rendered.count(t.base_address)) {
        // Memory holds whatever the shipping renderer copied back so far, which depends on timing.
        checked.insert(std::to_array(want.fetch));
        ++skipped;
        return;
      }
      ++levels;
      const char* problem = nullptr;
      if (!decoded) {
        // Formats the game never samples are left out on purpose; Draw() reports the ones it does.
        if (!GetTextureFormat(t.format).block_bytes) return;
        problem = "not decoded";
      } else if (!GetTextureLevel(t, want.level, level)) {
        problem = "no such level";
      } else {
        std::vector<uint8_t> out(UnpackedBytes(t, level));
        const auto start = std::chrono::steady_clock::now();
        const bool ok = UnpackTexture(t, level, want.layer, state.memory(), out.data());
        seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        unpacked += out.size();
        if (!ok) problem = want.bytes ? "outside memory" : nullptr;
        else if (want.bytes != out.size()) problem = "other size";
        else if (ReferenceHash(kReferenceHashStart, out.data(), uint32_t(out.size())) != want.hash) problem = "other content";
      }
      checked.insert(std::to_array(want.fetch));
      if (!problem) return;
      if (differ++ < 20)
        std::printf("draw %u slot %u %s %s %ux%ux%u level %u layer %u: %s (%08X %08X %08X %08X %08X %08X)\n", want.draw,
                    want.slot, GetTextureFormat(t.format).name, t.tiled ? "tiled" : "linear", t.width, t.height, t.depth,
                    want.level, want.layer, problem, want.fetch[0], want.fetch[1], want.fetch[2], want.fetch[3],
                    want.fetch[4], want.fetch[5]);
    }

    void Draw(const CommandReader& state, const DrawCommand&) override {
      const auto [first, last] = references.equal_range(draws++);
      for (auto it = first; it != last; ++it) Compare(state, it->second);
      const uint32_t mode = state.Register(reg::kModeControl) & 7;
      if (mode == 6) return;
      for (uint32_t stage = 0; stage < 2; ++stage) {
        const ShaderCode* code = state.shader(ShaderStage(stage));
        if (!code || (stage && mode != 4)) continue;
        auto [it, is_new] = shaders.try_emplace(code->hash);
        if (is_new) it->second = ConvertShader(*code, {});
        for (const TextureUse& use : it->second.textures) {
          uint32_t fetch[6];
          std::memcpy(fetch, state.registers() + reg::kFetchConstants + use.slot * 6, sizeof(fetch));
          if (!seen.insert(std::to_array(fetch)).second) continue;
          TextureDescription t;
          const bool ok = t.Decode(fetch);
          if (!ok && !(fetch[1] >> 12) && !(fetch[5] >> 12)) {  // No address at all: nothing is bound.
            seen.erase(std::to_array(fetch));
            ++unbound;
            continue;
          }
          const bool gpu = rendered.count(t.base_address);
          if (ok && !gpu) Look(state, t);
          from_gpu += gpu;
          bad += !ok;
          char text[200];
          std::snprintf(text, sizeof(text), "%s shape %u (shader %u) %s%s endian %u%s%s signs %02X exponent %d%s",
                        GetTextureFormat(t.format).name, uint32_t(t.shape), uint32_t(use.kind), t.tiled ? "tiled" : "linear",
                        t.packed_mips ? " packed" : "", t.endian, t.layers > 1 ? " layers" : "", t.last_level ? " mips" : "",
                        t.signs, t.exponent, gpu ? " RENDERED" : ok ? "" : " NOT DECODED");
          if (!kinds[text]++ && !ok) std::printf("FAIL not decoded: %08X %08X %08X %08X %08X %08X\n", fetch[0], fetch[1], fetch[2], fetch[3], fetch[4], fetch[5]);
        }
      }
    }
  } sink;
  std::filesystem::create_directories(argv[0]);
  sink.sheet = std::make_unique<ContactSheet>(std::string(argv[0]) + "/sheet");
  if (argc > 2) {
    FILE* file = std::fopen(argv[2], "rb");
    if (!file) return std::printf("FAIL cannot open %s\n", argv[2]), 1;
    for (ReferenceTexture r; std::fread(&r, sizeof(r), 1, file) == 1 && r.magic == kReferenceMagic;) sink.references.emplace(r.draw, r);
    std::fclose(file);
  }
  struct Copies : CommandReader::Sink {
    std::set<uint32_t>* rendered;
    void Draw(const CommandReader& state, const DrawCommand&) override {
      if ((state.Register(reg::kModeControl) & 7) == 6) rendered->insert(state.Register(reg::kCopyAddress) & 0x1FFFF000);
    }
  } copies;
  copies.rendered = &sink.rendered;
  if (!Recording().Play(argv[1], &copies)) return 1;
  Recording recording;
  if (!recording.Play(argv[1], &sink)) return 1;
  for (auto& [text, count] : sink.kinds) std::printf("%5u %s\n", count, text.c_str());
  sink.sheet->Flush();
  std::printf("%u mips differ by %.1f on average from the level above, %u textures by more than 40\n", sink.mips,
              sink.mips ? sink.mip_difference / sink.mips : 0.0, sink.odd_mips);
  uint32_t unchecked = 0;
  if (argc > 2)
    for (const auto& fetch : sink.seen) unchecked += !sink.checked.count(fetch);
  const bool ok = !sink.bad && !sink.differ && !unchecked && !sink.seen.empty();
  std::printf("%s %zu sampled textures, %u not decoded, %u rendered by the GPU. %u levels compared, %u different, %u textures "
              "not in the reference, %u levels left out because the GPU draws them. %.0f MB at %.0f MB/s\n",
              ok ? "PASS" : "FAIL", sink.seen.size(), sink.bad, sink.from_gpu, sink.levels, sink.differ, unchecked, sink.skipped,
              sink.unpacked / 1e6, sink.seconds > 0 ? sink.unpacked / 1e6 / sink.seconds : 0.0);
  return ok ? 0 : 1;
}
