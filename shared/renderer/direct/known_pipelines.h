// The pipelines draws have needed so far, so that the next launch can make them before they are needed.
#pragma once

#include <cstdint>
#include <filesystem>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "command_reader.h"

namespace nhl::direct {

// What a pipeline is made from. Saved as it is in memory.
struct KnownPipeline {
  uint64_t vertex, pixel;  // Hashes of the programs. No pixel shader: 0.
  uint32_t extra_outputs;  // ConvertOptions of the vertex shader, then of the pixel shader.
  int32_t pixel_position_register;
  uint32_t centroid_inputs, alpha_to_mask_samples;
  uint32_t blend, targets, samples, line;  // As in the renderer's pipeline key.
  bool operator==(const KnownPipeline&) const = default;
};
static_assert(std::has_unique_object_representations_v<KnownPipeline>);

struct KnownPipelines {
  std::unordered_map<uint64_t, ShaderCode> shaders;
  std::vector<KnownPipeline> pipelines;

  // False, and nothing added, if the file is missing, damaged or of another version.
  bool Load(const std::filesystem::path& file);
  // Adds the list that comes with RinkSide (known_pipelines.inc). It has no programs, only where they are in the game's
  // own files. Returns how many pipelines were new.
  size_t AddFromGame(const std::filesystem::path& shader_folder);
};

size_t ListedPipelineCount();

bool SaveKnownPipelines(const std::filesystem::path& file, const std::vector<const ShaderCode*>& shaders,
                        const std::vector<KnownPipeline>& pipelines);
// Under another name first, so that nobody reads half a file.
bool ReplaceFile(const std::filesystem::path& file, const void* data, size_t size);
// The driver's pipeline cache. Drivers can crash on a damaged one, so it is saved with its size and a hash; Load returns
// nothing when they don't fit.
bool SaveDriverCache(const std::filesystem::path& file, const std::vector<uint8_t>& data);
std::vector<uint8_t> LoadDriverCache(const std::filesystem::path& file);

}  // namespace nhl::direct
