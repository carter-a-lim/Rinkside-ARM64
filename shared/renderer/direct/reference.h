// File the shipping renderer writes when NHL_DRAW_REFERENCE=<file> is set: one record per draw, compared by
// direct_tool with what our own command reader saw. Shared by both sides, so it holds no other code.
#pragma once

#include <cstdint>

namespace nhl::direct {

inline constexpr uint32_t kReferenceMagic = 0x31574152;  // "RAW1"
// Register ranges that decide how a draw looks: context registers, then all shader constants.
inline constexpr uint32_t kReferenceContextFirst = 0x2000, kReferenceContextCount = 0x400;
inline constexpr uint32_t kReferenceConstantFirst = 0x4000, kReferenceConstantCount = 0x928;

struct ReferenceDraw {
  uint32_t magic;
  uint32_t primitive;
  uint32_t index_count;
  uint32_t indexed;
  uint32_t shader_words[2];  // Vertex, pixel. 0 when none is bound.
  uint32_t shader_check[2];  // Sum of all words times their position, plus one.
  uint32_t context[kReferenceContextCount];
  uint32_t constants[kReferenceConstantCount];
};

// NHL_SHADER_REFERENCE=<file>: results of running a shader on the CPU at some draws, one record per run.
inline constexpr uint32_t kReferenceRuns = 32, kReferenceOutputs = 18;

struct ReferenceShader {
  uint32_t magic;
  uint32_t draw;   // Counted over all draws, from 0.
  uint32_t stage;  // 0 vertex, 1 pixel.
  uint32_t check;  // ReferenceCheck of the code.
  // Outputs 0 to 15, position (or depth), point size and flags.
  float outputs[kReferenceRuns][kReferenceOutputs][4];
};

// Input registers for one run. Vertex shaders get only the vertex index, like on the console. Pixel shaders get
// values between -2 and 2 with some exact zeros and ones.
inline void ReferenceInputs(uint32_t stage, uint32_t draw, uint32_t run, float (&registers)[64][4]) {
  uint32_t seed = draw * 7919 + run * 104729 + 1;
  for (auto& r : registers)
    for (float& value : r) {
      seed = seed * 1664525 + 1013904223;
      const uint32_t v = seed >> 16;
      value = stage == 0 ? 0.0f : v % 11 == 0 ? 0.0f : v % 13 == 0 ? 1.0f : float(v & 0xFFF) / 1024.0f - 2.0f;
    }
  if (stage == 0) registers[0][0] = float(run);
}

// NHL_TEXTURE_REFERENCE=<file>: one record per level and layer of every texture constant, at the first draw it
// appears in.
struct ReferenceTexture {
  uint32_t magic;
  uint32_t draw;
  uint32_t slot;
  uint32_t fetch[6];
  uint32_t level, layer;
  uint32_t bytes;  // 0 when the level reaches outside guest memory.
  uint64_t hash;   // Of the unpacked blocks: rows without padding, little-endian.
};

inline uint64_t ReferenceHash(uint64_t hash, const void* data, uint32_t bytes) {
  for (uint32_t i = 0; i < bytes; ++i) hash = (hash ^ static_cast<const uint8_t*>(data)[i]) * 0x100000001B3ull;
  return hash;
}
inline constexpr uint64_t kReferenceHashStart = 0xCBF29CE484222325ull;

inline uint32_t ReferenceCheck(const uint32_t* words, uint32_t count) {
  uint32_t sum = 0;
  for (uint32_t i = 0; i < count; ++i) sum += words[i] * (2 * i + 1);
  return sum;
}

}  // namespace nhl::direct
