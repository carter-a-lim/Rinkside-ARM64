// Turns the console's textures into plain images.
#pragma once

#include <cstdint>
#include <vector>

#include "command_reader.h"

namespace nhl::direct {

enum class TextureShape : uint8_t { k1D, k2D, k3D, kCube };

struct TextureFormat {
  const char* name;
  uint8_t block_width, block_height;
  uint8_t block_bytes;  // 0 when we do not know the format.
};
const TextureFormat& GetTextureFormat(uint32_t format);

// A texture fetch constant, decoded.
struct TextureDescription {
  TextureShape shape;
  uint8_t format, endian;
  bool tiled, packed_mips;
  uint32_t width, height, depth;  // Depth of a 3D texture, else 1.
  uint32_t layers;                // 6 for cubes, more than 1 for stacked 2D textures.
  uint32_t pitch;                 // In pixels, of the base level.
  uint32_t base_address, mip_address;  // 0 when that part does not exist.
  uint32_t first_level, last_level;
  uint32_t swizzle;               // 3 bits per component: x, y, z, w, 0, 1.
  uint32_t signs;                 // 2 bits per stored component: unsigned, signed, biased, gamma.
  int32_t exponent;               // Results are scaled by 2 to this power.

  // False if the constant does not hold a texture we can read.
  bool Decode(const uint32_t (&fetch)[6]);
};

// Where one level is in guest memory. Levels too small for their own tile share one.
struct TextureLevel {
  uint32_t address;        // Of the first layer.
  uint32_t row_blocks;     // Blocks from one row to the next.
  uint32_t slice_rows;     // Rows from one depth slice to the next.
  uint32_t layer_bytes;    // Bytes from one layer to the next.
  uint32_t x, y, z;        // Position of the level in its tile, in blocks.
  uint32_t width, height, depth;  // In blocks.
};
bool GetTextureLevel(const TextureDescription& texture, uint32_t level, TextureLevel& out);

// Bytes of one unpacked layer of the level: rows without padding, little-endian blocks.
uint32_t UnpackedBytes(const TextureDescription& texture, const TextureLevel& level);
// False if the level would be read outside guest memory.
bool UnpackTexture(const TextureDescription& texture, const TextureLevel& level, uint32_t layer, const uint8_t* memory,
                   uint8_t* out);

// Writes a part of a picture of 4-byte pixels the way the console stores a tiled texture. False if it would go
// outside guest memory.
bool PackPicture(const uint32_t* pixels, uint32_t left, uint32_t top, uint32_t width, uint32_t height, uint32_t pitch,
                 uint32_t endian, uint32_t address, uint8_t* memory);

// Pixels of an unpacked layer slice as 8-bit RGBA with the texture's swizzle, for looking at. False if not supported.
bool DecodeToRgba(const TextureDescription& texture, const TextureLevel& level, const uint8_t* blocks,
                  uint32_t width, uint32_t height, std::vector<uint32_t>& rgba);

}  // namespace nhl::direct
