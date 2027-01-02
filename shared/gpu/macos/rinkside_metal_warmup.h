#pragma once

// Included only by the Mac Metal backend. Add known draw states to its
// in-memory startup replay, alongside any seen by this particular profile.
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <type_traits>
#include <unordered_set>
#include <vector>
#include <xxhash.h>

namespace rinkside::warmup {

struct VertexLayout {
  uint32_t offset, stream, format, stride_and_offset;
};

struct ShaderRange {
  uint64_t hash;
  const char* file;
  uint32_t offset, size, stage, first_layout, layout_count;
  uint32_t first_unused, unused_count;
};

// Mirror of the SDK's 20261027 Metal pipeline description. No Metal function,
// compiled library or device identity is stored here. Guest ucode appears
// only in rinkside_metal_warmup_supplemental.inc, for the cutscene pair a Mac
// warmup run never recorded (approved 2027-01-01).
#pragma pack(push, 1)
struct Pipeline {
  uint64_t hash, vertex, vertex_modification, pixel, pixel_modification;
  uint64_t colors[4], depth;
  uint32_t samples, blend[4], write_mask, fetch_mask;
  uint64_t fetch_info[32];
};
#pragma pack(pop)

#include "metal_warmup.inc"
#include "rinkside_metal_warmup_supplemental.inc"

// The generated table is part of this build. Reject invalid indices at
// compile time, before reading a user's game files.
static_assert([] {
  for (const auto& s : kRanges) {
    if (!s.size || s.size % 12 || s.stage > 1 ||
        size_t(s.first_layout) + s.layout_count > std::size(kLayouts) ||
        size_t(s.first_unused) + s.unused_count > std::size(kUnusedOutputs)) return false;
    for (size_t i = 0; i < s.layout_count; ++i) {
      const auto offset = kLayouts[s.first_layout + i].offset;
      if (offset % 12 || offset > s.size - 12) return false;
    }
    for (size_t i = 0; i < s.unused_count; ++i) {
      const auto offset = kUnusedOutputs[s.first_unused + i];
      if (offset % 12 || offset > s.size - 12) return false;
    }
  }
  return true;
}());

inline bool ReadProgram(const std::filesystem::path& root, const ShaderRange& source,
                        std::vector<uint32_t>& words) {
  std::ifstream input(root / source.file, std::ios::binary);
  words.resize(source.size / sizeof(uint32_t));
  if (!input.seekg(source.offset) ||
      !input.read(reinterpret_cast<char*>(words.data()), source.size)) {
    return false;
  }
  // The game specializes vertex fetch fields when binding a mesh. Recreate
  // those fields only. The source and the recorded layout must yield exactly
  // the same SDK content ID before LoadShader ever sees the program.
  for (uint32_t i = 0; i < source.layout_count; ++i) {
    const auto& layout = kLayouts[source.first_layout + i];
    uint32_t* fetch = words.data() + layout.offset / sizeof(uint32_t);
    auto set = [](uint32_t& word, uint32_t mask, uint32_t value) {
      word = (word & ~rex::byte_swap(mask)) | rex::byte_swap(value);
    };
    set(fetch[0], 0x3ffff000, layout.stream);
    set(fetch[1], 0x403f3fff, layout.format);
    set(fetch[2], 0x007fffff, layout.stride_and_offset);
  }
  // Depth-only variants replace unused output instructions with Xenos NOPs.
  for (uint32_t i = 0; i < source.unused_count; ++i) {
    uint32_t* output = words.data() + kUnusedOutputs[source.first_unused + i] / sizeof(uint32_t);
    output[0] = rex::byte_swap(0xc8000000u);
    output[1] = 0;
    output[2] = rex::byte_swap(0x02000000u);
  }
  return XXH3_64bits(words.data(), source.size) == source.hash;
}

template <typename Record, typename Shaders, typename Load>
void Append(uint32_t title, uint32_t version, std::vector<Record>& records,
            const Shaders& shaders, Load load) {
  static_assert(std::is_trivially_copyable_v<Record> && sizeof(Record) == sizeof(Pipeline));
  const char* directory = std::getenv("RINKSIDE_METAL_SHADER_DIR");
  const char* enabled = std::getenv("RINKSIDE_METAL_WARMUP");
  if (!directory || !*directory || title != 0x454109EC || version != 0x20261027 ||
      (enabled && std::strcmp(enabled, "0") == 0)) {
    return;
  }
  std::unordered_set<uint64_t> present, needed;
  for (const auto& record : records) {
    present.insert(record.description_hash);
  }
  for (const auto& pipeline : kPipelines) {
    if (!present.contains(pipeline.hash)) {
      needed.insert(pipeline.vertex);
      if (pipeline.pixel) needed.insert(pipeline.pixel);
    }
  }
  for (const auto& pipeline : kSupplementalPipelines) {
    if (!present.contains(pipeline.hash)) {
      needed.insert(pipeline.vertex);
      if (pipeline.pixel) needed.insert(pipeline.pixel);
    }
  }
  const std::filesystem::path root(directory);
  std::vector<uint32_t> words;
  size_t unmatched = 0;
  for (const auto& source : kRanges) {
    if (!needed.contains(source.hash) || shaders.contains(source.hash)) continue;
    if (!ReadProgram(root, source, words)) {
      ++unmatched;
      continue;
    }
    load(source.stage, words.data(), uint32_t(words.size()));
  }
  // Supplemental ucode lives in the table itself (no file to read).
  for (const auto& shader : kSupplementalShaders) {
    if (!needed.contains(shader.hash) || shaders.contains(shader.hash)) continue;
    load(shader.stage, shader.words, shader.count);
  }
  const size_t existing = records.size();
  for (const auto& pipeline : kPipelines) {
    if (present.contains(pipeline.hash) || !shaders.contains(pipeline.vertex) ||
        (pipeline.pixel && !shaders.contains(pipeline.pixel))) continue;
    Record record;
    std::memcpy(&record, &pipeline, sizeof(record));
    if (XXH3_64bits(&record.description, sizeof(record.description)) ==
        record.description_hash) {
      records.push_back(record);
    }
  }
  for (const auto& pipeline : kSupplementalPipelines) {
    if (present.contains(pipeline.hash) || !shaders.contains(pipeline.vertex) ||
        (pipeline.pixel && !shaders.contains(pipeline.pixel))) continue;
    Record record;
    std::memcpy(&record, &pipeline, sizeof(record));
    if (XXH3_64bits(&record.description, sizeof(record.description)) ==
        record.description_hash) {
      records.push_back(record);
    }
  }
  REXLOG_INFO("RinkSide Metal warmup: {} profile pipelines, {} added, {} unmatched shaders",
              existing, records.size() - existing, unmatched);
}

}  // namespace rinkside::warmup
