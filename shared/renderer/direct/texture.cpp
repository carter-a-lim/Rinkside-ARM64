#include "texture.h"

#include <algorithm>
#if defined(__x86_64__) || defined(_M_X64)
#include <tmmintrin.h>
#endif
#include <bit>
#include <cstring>

namespace nhl::direct {
namespace {

uint32_t Bits(uint32_t value, uint32_t first, uint32_t count) { return (value >> first) & ((1u << count) - 1); }
uint32_t AlignUp(uint32_t v, uint32_t to) { return (v + to - 1) / to * to; }
uint32_t Log2Ceil(uint32_t v) { return uint32_t(std::bit_width(v - 1)); }
uint32_t Log2Floor(uint32_t v) { return uint32_t(std::bit_width(v)) - 1; }

// Byte offset of a block in a tiled 2D texture. Tiles are 32 by 32 blocks. Inside, the address is a mix of the
// coordinate bits; bits 6 and 7 choose the memory channel, so that neighbours come from different ones.
uint32_t TiledOffset2D(uint32_t x, uint32_t y, uint32_t row_blocks, uint32_t shift) {
  const uint32_t tile = (x >> 5) + (y >> 5) * (row_blocks >> 5);
  const uint32_t inner = ((x & 7) | (y & 6) << 2 | (y & 8) << 2) << shift;
  const uint32_t mixed = (tile << (shift + 7)) + ((inner & ~15u) << 1) + ((y & 1) << 4) + (inner & 15);
  const uint32_t channel = ((x >> 3) + ((y >> 3 & 1) << 1)) & 3;
  return (mixed >> 9 << 12) + ((y >> 4 & 1) << 11) + ((mixed >> 6 & 7) << 8) + (channel << 6) + (mixed & 63);
}

// The same for 3D textures, whose tiles are 32 by 32 by 4 blocks.
uint32_t TiledOffset3D(uint32_t x, uint32_t y, uint32_t z, uint32_t row_blocks, uint32_t slice_rows, uint32_t shift) {
  const uint32_t tile = (x >> 5) + ((y >> 4) + (z >> 2) * (slice_rows >> 4)) * (row_blocks >> 5);
  const uint32_t inner = ((x & 7) | (y & 6) << 2) << shift;
  const uint32_t mixed = (tile << (shift + 8)) + ((inner & ~15u) << 1) + (inner & 15) + ((z & 3) << (shift + 6)) + ((y & 1) << 4);
  const uint32_t side = ((y >> 3) + (z >> 2)) & 1;
  const uint32_t channel = ((x >> 3) + (side << 1)) & 3;
  return (mixed >> 9 << 12) + (side << 11) + ((mixed >> 6 & 7) << 8) + (channel << 6) + (mixed & 63);
}

void SwapBytes(uint8_t* data, size_t size, uint32_t endian) {
  if (!endian) return;
  for (size_t i = 0; i + 4 <= size; i += 4) {
    uint32_t v;
    std::memcpy(&v, data + i, 4);
    v = SwapEndian(v, endian);
    std::memcpy(data + i, &v, 4);
  }
}

}  // namespace

const TextureFormat& GetTextureFormat(uint32_t format) {
  static const TextureFormat kFormats[64] = {
      {"1_REVERSE", 1, 1, 0}, {"1", 1, 1, 0}, {"8", 1, 1, 1}, {"1_5_5_5", 1, 1, 2}, {"5_6_5", 1, 1, 2},
      {"6_5_5", 1, 1, 2}, {"8_8_8_8", 1, 1, 4}, {"2_10_10_10", 1, 1, 4}, {"8_A", 1, 1, 1}, {"8_B", 1, 1, 1},
      {"8_8", 1, 1, 2}, {"Cr_Y1_Cb_Y0", 2, 1, 4}, {"Y1_Cr_Y0_Cb", 2, 1, 4}, {"16_16_EDRAM", 1, 1, 0},
      {"8_8_8_8_A", 1, 1, 4}, {"4_4_4_4", 1, 1, 2}, {"10_11_11", 1, 1, 4}, {"11_11_10", 1, 1, 4}, {"DXT1", 4, 4, 8},
      {"DXT3", 4, 4, 16}, {"DXT5", 4, 4, 16}, {"16_16_16_16_EDRAM", 1, 1, 0}, {"24_8", 1, 1, 4},
      {"24_8_FLOAT", 1, 1, 4}, {"16", 1, 1, 2}, {"16_16", 1, 1, 4}, {"16_16_16_16", 1, 1, 8}, {"16_EXPAND", 1, 1, 2},
      {"16_16_EXPAND", 1, 1, 4}, {"16_16_16_16_EXPAND", 1, 1, 8}, {"16_FLOAT", 1, 1, 2}, {"16_16_FLOAT", 1, 1, 4},
      {"16_16_16_16_FLOAT", 1, 1, 8}, {"32", 1, 1, 0}, {"32_32", 1, 1, 0}, {"32_32_32_32", 1, 1, 0},
      {"32_FLOAT", 1, 1, 4}, {"32_32_FLOAT", 1, 1, 8}, {"32_32_32_32_FLOAT", 1, 1, 16}, {"32_AS_8", 4, 1, 0},
      {"32_AS_8_8", 2, 1, 0}, {"16_MPEG", 1, 1, 0}, {"16_16_MPEG", 1, 1, 0}, {"8_INTERLACED", 1, 1, 0},
      {"32_AS_8_INTERLACED", 4, 1, 0}, {"32_AS_8_8_INTERLACED", 1, 1, 0}, {"16_INTERLACED", 1, 1, 0},
      {"16_MPEG_INTERLACED", 1, 1, 0}, {"16_16_MPEG_INTERLACED", 1, 1, 0}, {"DXN", 4, 4, 16},
      {"8_8_8_8_AS_16", 1, 1, 4}, {"DXT1_AS_16", 4, 4, 8}, {"DXT3_AS_16", 4, 4, 16}, {"DXT5_AS_16", 4, 4, 16},
      {"2_10_10_10_AS_16", 1, 1, 4}, {"10_11_11_AS_16", 1, 1, 4}, {"11_11_10_AS_16", 1, 1, 4}, {"32_32_32_FLOAT", 1, 1, 0},
      {"DXT3A", 4, 4, 8}, {"DXT5A", 4, 4, 8}, {"CTX1", 4, 4, 8}, {"DXT3A_AS_1", 4, 4, 0}, {"8_8_8_8_GAMMA_EDRAM", 1, 1, 0},
      {"2_10_10_10_FLOAT_EDRAM", 1, 1, 0},
  };
  return kFormats[format & 63];
}

bool TextureDescription::Decode(const uint32_t (&w)[6]) {
  *this = {};
  // 2 is a texture and 0 an invalid one, which the game samples anyway. 1 and 3 are vertices.
  if (w[0] & 1) return false;
  shape = TextureShape(Bits(w[5], 9, 2));
  signs = Bits(w[0], 2, 8);
  pitch = Bits(w[0], 22, 9) * 32;
  tiled = w[0] >> 31;
  format = uint8_t(Bits(w[1], 0, 6));
  endian = uint8_t(Bits(w[1], 6, 2));
  swizzle = Bits(w[3], 1, 12);
  exponent = int32_t(w[3] << 13) >> 26;
  packed_mips = Bits(w[5], 11, 1);
  height = depth = layers = 1;
  switch (shape) {
    case TextureShape::k1D: width = Bits(w[2], 0, 24) + 1; break;
    case TextureShape::k2D:
    case TextureShape::kCube:
      width = Bits(w[2], 0, 13) + 1;
      height = Bits(w[2], 13, 13) + 1;
      if (shape == TextureShape::kCube) layers = 6;
      else if (Bits(w[1], 10, 1)) layers = Bits(w[2], 26, 6) + 1;
      break;
    case TextureShape::k3D:
      width = Bits(w[2], 0, 11) + 1;
      height = Bits(w[2], 11, 11) + 1;
      depth = Bits(w[2], 22, 10) + 1;
      break;
  }
  base_address = w[1] & 0x1FFFF000;
  mip_address = w[5] & 0x1FFFF000;
  const uint32_t top = Log2Floor(std::max({width, height, depth}));
  if (mip_address) {
    first_level = std::min(Bits(w[4], 2, 4), top);
    last_level = std::max(std::min(Bits(w[4], 6, 4), top), first_level);
    if (last_level && !base_address) first_level = std::max(first_level, 1u);
  }
  if (!last_level) mip_address = 0;
  if (first_level) base_address = 0;
  return (base_address || mip_address) && GetTextureFormat(format).block_bytes;
}

bool GetTextureLevel(const TextureDescription& t, uint32_t level, TextureLevel& out) {
  if (level < t.first_level || level > t.last_level) return false;
  const TextureFormat& format = GetTextureFormat(t.format);
  const bool is_3d = t.shape == TextureShape::k3D;
  const uint32_t log2_width = Log2Ceil(t.width), log2_height = Log2Ceil(t.height), log2_depth = Log2Ceil(t.depth);
  // From this level on, one side is 16 pixels or less and all levels are in one shared tile.
  const uint32_t log2_short = std::min(log2_width, log2_height);
  const uint32_t shared = !t.packed_mips ? ~0u : log2_short > 4 ? log2_short - 4 : 0;
  const uint32_t stored = std::min(level, shared);

  // How far apart rows, slices and layers are. The base has its own pitch; mips are padded to powers of two.
  auto measure = [&](uint32_t stored_level, bool base) {
    const uint32_t row = base ? t.pitch : std::max((1u << log2_width) >> stored_level, 1u);
    const uint32_t rows = base ? t.height : std::max((1u << log2_height) >> stored_level, 1u);
    out.row_blocks = AlignUp(AlignUp(row, format.block_width) / format.block_width, 32);
    if (!t.tiled && !base) out.row_blocks = AlignUp(out.row_blocks * format.block_bytes, 256) / format.block_bytes;
    out.slice_rows = t.shape == TextureShape::k1D ? 1 : AlignUp(AlignUp(rows, format.block_height) / format.block_height, 32);
    // The padding covers the full depth at every level.
    out.layer_bytes = AlignUp(out.row_blocks * format.block_bytes * out.slice_rows * (is_3d ? AlignUp(t.depth, 4) : 1), 4096);
  };
  if (level == 0) {
    measure(0, true);
    out.address = t.base_address;
  } else {
    uint32_t address = t.mip_address;
    for (uint32_t i = shared == 0 ? 0 : 1; i < stored; ++i) {
      measure(i, false);
      address += out.layer_bytes * t.layers;
    }
    measure(stored, false);
    out.address = address;
  }

  out.x = out.y = out.z = 0;
  if (level >= shared) {
    // The three largest are 16, 8 and 4 pixels from the start along the short side; the rest follow along the long one.
    const uint32_t i = level - shared;
    const bool wide = log2_width > log2_height;
    uint32_t along_short = 0, along_long = 0;
    if (i < 3) {
      along_short = 16u >> i;
    } else {
      along_long = (1u << ((wide ? log2_width : log2_height) - shared)) >> (i - 2);
      if (along_long < 4) out.z = log2_depth > 1 + i ? (log2_depth - i) * 4 : 4;
    }
    out.x = (wide ? along_long : along_short) / format.block_width;
    out.y = (wide ? along_short : along_long) / format.block_height;
    if (!is_3d) out.z = 0;
  }
  out.width = AlignUp(std::max(t.width >> level, 1u), format.block_width) / format.block_width;
  out.height = AlignUp(std::max(t.height >> level, 1u), format.block_height) / format.block_height;
  out.depth = std::max(t.depth >> level, 1u);
  return true;
}

uint32_t UnpackedBytes(const TextureDescription& t, const TextureLevel& level) {
  return level.width * level.height * level.depth * GetTextureFormat(t.format).block_bytes;
}

// 16 bytes with the byte order of the PC.
#if defined(__x86_64__) || defined(_M_X64)
__attribute__((target("ssse3"))) static inline void Swap16Bytes(uint8_t* to, const uint8_t* from, uint32_t endian) {
  __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(from));
  switch (endian) {
    case 1: v = _mm_shuffle_epi8(v, _mm_setr_epi8(1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14)); break;
    case 2: v = _mm_shuffle_epi8(v, _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)); break;
    case 3: v = _mm_shuffle_epi8(v, _mm_setr_epi8(2, 3, 0, 1, 6, 7, 4, 5, 10, 11, 8, 9, 14, 15, 12, 13)); break;
  }
  _mm_storeu_si128(reinterpret_cast<__m128i*>(to), v);
}
#define NHL_SSSE3 __attribute__((target("ssse3")))
#else
#define NHL_SSSE3
static inline void Swap16Bytes(uint8_t* to, const uint8_t* from, uint32_t endian) {
  uint32_t w[4];
  std::memcpy(w, from, 16);
  switch (endian) {
    case 1: for (uint32_t& v : w) v = ((v << 8) & 0xFF00FF00) | ((v >> 8) & 0x00FF00FF); break;
    case 2: for (uint32_t& v : w) v = (v << 24) | ((v << 8) & 0xFF0000) | ((v >> 8) & 0xFF00) | (v >> 24); break;
    case 3: for (uint32_t& v : w) v = (v << 16) | (v >> 16); break;
  }
  std::memcpy(to, w, 16);
}
#endif

// Whole tiled pictures: the common case, and some change every frame. Offsets repeat for every 8 blocks.
template <uint32_t kEndian>
NHL_SSSE3 static bool UnpackTiled(const uint8_t* base, uint64_t available, const TextureLevel& level, uint32_t shift, uint8_t* out) {
  const uint32_t run = 16u >> shift, runs = 8 / run;
  for (uint32_t y = 0; y < level.height; ++y) {
    uint32_t step[8];
    const uint32_t row = TiledOffset2D(0, y, level.row_blocks, shift);
    for (uint32_t i = 0; i < runs; ++i) step[i] = TiledOffset2D(i * run, y, level.row_blocks, shift) - row;
    for (uint32_t x = 0; x < level.width; x += 8) {
      const uint32_t at = TiledOffset2D(x, y, level.row_blocks, shift);
      if (uint64_t(at) + step[runs - 1] + 16 > available) return false;
#if defined(__x86_64__) || defined(_M_X64)
      // The processor cannot guess this order by itself.
      if (x + 32 < level.width) {
        const uint8_t* const ahead = base + TiledOffset2D(x + 32, y, level.row_blocks, shift);
        for (uint32_t i = 0; i < runs; i += 2) _mm_prefetch(reinterpret_cast<const char*>(ahead + step[i]), _MM_HINT_T0);
      }
#endif
      for (uint32_t i = 0; i < runs; ++i, out += 16) Swap16Bytes(out, base + at + step[i], kEndian);
    }
  }
  return true;
}

#ifdef RINKSIDE_METAL4
// The game streams wide linear textures every frame. Convert directly into
// the upload buffer, without copying through a row or swapping padding.
template <uint32_t endian>
static bool UnpackLinear(const uint8_t* base, uint64_t available, const TextureLevel& level, uint32_t bytes,
                         uint8_t* out) {
  const uint64_t pitch = uint64_t(level.row_blocks) * bytes;
  const uint64_t width = uint64_t(level.width) * bytes;
  for (uint32_t z = 0; z < level.depth; ++z) {
    const uint64_t slice = uint64_t(level.z + z) * level.slice_rows;
    for (uint32_t y = 0; y < level.height; ++y) {
      const uint64_t offset = (slice + level.y + y) * pitch;
      if (offset > available || width > available - offset) return false;
      if constexpr (endian == 0) {
        std::memcpy(out, base + offset, width);
      } else {
        for (uint64_t x = 0; x < width; x += 16) Swap16Bytes(out + x, base + offset + x, endian);
      }
      out += width;
    }
  }
  return true;
}
#endif

bool UnpackTexture(const TextureDescription& t, const TextureLevel& level, uint32_t layer, const uint8_t* memory, uint8_t* out) {
  const uint32_t bytes = GetTextureFormat(t.format).block_bytes, shift = Log2Floor(bytes);
  const uint64_t start = level.address + uint64_t(level.layer_bytes) * layer;
  if (start >= kMemorySize) return false;
  const uint8_t* const base = memory + start;
  const uint64_t available = kMemorySize - start;
  const bool is_3d = t.shape == TextureShape::k3D;
#ifdef RINKSIDE_METAL4
  if (!t.tiled && !level.x && level.width <= level.row_blocks && (level.width * bytes % 16 == 0)) {
    switch (t.endian & 3) {
      case 0: return UnpackLinear<0>(base, available, level, bytes, out);
      case 1: return UnpackLinear<1>(base, available, level, bytes, out);
      case 2: return UnpackLinear<2>(base, available, level, bytes, out);
      default: return UnpackLinear<3>(base, available, level, bytes, out);
    }
  }
#endif
  if (t.tiled && !is_3d && shift && !level.x && !level.y && !(level.width & 7)) {
    switch (t.endian) {
      case 0: return UnpackTiled<0>(base, available, level, shift, out);
      case 1: return UnpackTiled<1>(base, available, level, shift, out);
      case 2: return UnpackTiled<2>(base, available, level, shift, out);
      default: return UnpackTiled<3>(base, available, level, shift, out);
    }
  }
  // Up to 16 bytes (or 8 blocks) that are neighbours in the image are also neighbours in memory.
  const uint32_t run = t.tiled ? std::min(8u, 16u >> shift) : level.row_blocks;
  const uint32_t run_bytes = run * bytes;
  const uint32_t first = level.x / run * run, end = level.x + level.width;
  const uint32_t row_bytes = level.width * bytes;
  std::vector<uint8_t> row((size_t(AlignUp(end - first, run)) * bytes + 3) & ~size_t(3));
  for (uint32_t z = 0; z < level.depth; ++z) {
    for (uint32_t y = 0; y < level.height; ++y) {
      const uint32_t in_y = level.y + y, in_z = level.z + z;
      uint8_t* to = row.data();
      for (uint32_t x = first; x < end; x += run, to += run_bytes) {
        const uint64_t offset = !t.tiled ? (uint64_t(in_z) * level.slice_rows + in_y) * level.row_blocks * bytes
                                : is_3d  ? TiledOffset3D(x, in_y, in_z, level.row_blocks, level.slice_rows, shift)
                                         : TiledOffset2D(x, in_y, level.row_blocks, shift);
        // The last row of a linear image may stop at its last pixel.
        const uint64_t needed = t.tiled ? run_bytes : uint64_t(end) * bytes;
        if (offset + needed > available) return false;
        std::memcpy(to, base + offset, size_t(needed));
      }
      SwapBytes(row.data(), row.size(), t.endian);
      std::memcpy(out, row.data() + (level.x - first) * bytes, row_bytes);
      out += row_bytes;
    }
  }
  return true;
}

bool PackPicture(const uint32_t* pixels, uint32_t left, uint32_t top, uint32_t width, uint32_t height, uint32_t pitch,
                 uint32_t endian, uint32_t address, uint8_t* memory) {
  const uint32_t row_blocks = AlignUp(pitch, 32);
  if (address + uint64_t(row_blocks) * AlignUp(top + height, 32) * 4 > kMemorySize) return false;
  for (uint32_t y = top; y < top + height; ++y)
    for (uint32_t x = left; x < left + width; ++x) {
      const uint32_t value = SwapEndian(*pixels++, endian);
      std::memcpy(memory + address + TiledOffset2D(x, y, row_blocks, 2), &value, 4);
    }
  return true;
}

namespace {

uint32_t Expand(uint32_t value, uint32_t bits) { return (value * 255 + (1u << (bits - 1)) - 1) / ((1u << bits) - 1); }

void DecodeColorBlock(const uint8_t* in, bool four_colors, uint8_t (&out)[16][4]) {
  const uint32_t a = in[0] | in[1] << 8, b = in[2] | in[3] << 8;
  int c[4][4];
  auto unpack = [](uint32_t v, int* to) {
    to[0] = int(Expand(v >> 11, 5)), to[1] = int(Expand(v >> 5 & 63, 6)), to[2] = int(Expand(v & 31, 5)), to[3] = 255;
  };
  unpack(a, c[0]);
  unpack(b, c[1]);
  const bool four = four_colors || a > b;
  for (int i = 0; i < 3; ++i) {
    c[2][i] = four ? (2 * c[0][i] + c[1][i]) / 3 : (c[0][i] + c[1][i]) / 2;
    c[3][i] = four ? (c[0][i] + 2 * c[1][i]) / 3 : 0;
  }
  c[2][3] = 255;
  c[3][3] = four ? 255 : 0;
  for (int p = 0; p < 16; ++p)
    for (int i = 0; i < 4; ++i) out[p][i] = uint8_t(c[in[4 + p / 4] >> (p % 4 * 2) & 3][i]);
}

void DecodeAlphaBlock(const uint8_t* in, uint8_t (&out)[16][4], int channel) {
  int v[8] = {in[0], in[1]};
  const bool eight = v[0] > v[1];
  for (int i = 2; i < 8; ++i)
    v[i] = eight ? ((8 - i) * v[0] + (i - 1) * v[1]) / 7 : i < 6 ? ((6 - i) * v[0] + (i - 1) * v[1]) / 5 : i == 6 ? 0 : 255;
  uint64_t bits = 0;
  for (int i = 0; i < 6; ++i) bits |= uint64_t(in[2 + i]) << (8 * i);
  for (int p = 0; p < 16; ++p) out[p][channel] = uint8_t(v[bits >> (3 * p) & 7]);
}

}  // namespace

bool DecodeToRgba(const TextureDescription& t, const TextureLevel& level, const uint8_t* blocks, uint32_t width,
                  uint32_t height, std::vector<uint32_t>& rgba) {
  const TextureFormat& format = GetTextureFormat(t.format);
  rgba.assign(size_t(width) * height, 0);
  for (uint32_t by = 0; by < level.height; ++by) {
    for (uint32_t bx = 0; bx < level.width; ++bx, blocks += format.block_bytes) {
      uint8_t p[16][4] = {};
      uint32_t v = 0;
      std::memcpy(&v, blocks, std::min<size_t>(4, format.block_bytes));
      // One component is repeated in all; of two components, the second is repeated.
      auto set = [&](uint32_t r, uint32_t g, uint32_t b, uint32_t a) { p[0][0] = uint8_t(r), p[0][1] = uint8_t(g), p[0][2] = uint8_t(b), p[0][3] = uint8_t(a); };
      switch (t.format) {
        case 2: case 8: case 9: set(v & 255, v & 255, v & 255, v & 255); break;
        case 3: set(Expand(v & 31, 5), Expand(v >> 5 & 31, 5), Expand(v >> 10 & 31, 5), v >> 15 & 1 ? 255 : 0); break;
        case 4: set(Expand(v & 31, 5), Expand(v >> 5 & 63, 6), Expand(v >> 11 & 31, 5), 255); break;
        case 6: case 14: case 50: set(v & 255, v >> 8 & 255, v >> 16 & 255, v >> 24); break;
        case 7: case 54: set(v >> 2 & 255, v >> 12 & 255, v >> 22 & 255, Expand(v >> 30, 2)); break;
        case 10: set(v & 255, v >> 8 & 255, v >> 8 & 255, v >> 8 & 255); break;
        case 15: set(Expand(v & 15, 4), Expand(v >> 4 & 15, 4), Expand(v >> 8 & 15, 4), Expand(v >> 12 & 15, 4)); break;
        case 18: case 51: DecodeColorBlock(blocks, false, p); break;
        case 19: case 52:
          DecodeColorBlock(blocks + 8, true, p);
          for (int i = 0; i < 16; ++i) p[i][3] = uint8_t(Expand(blocks[i / 2] >> (i % 2 * 4) & 15, 4));
          break;
        case 20: case 53:
          DecodeColorBlock(blocks + 8, true, p);
          DecodeAlphaBlock(blocks, p, 3);
          break;
        case 49:
          DecodeAlphaBlock(blocks, p, 0);
          DecodeAlphaBlock(blocks + 8, p, 1);
          for (auto& pixel : p) pixel[2] = pixel[3] = pixel[1];
          break;
        case 58:
          for (int i = 0; i < 16; ++i) p[i][0] = p[i][1] = p[i][2] = p[i][3] = uint8_t(Expand(blocks[i / 2] >> (i % 2 * 4) & 15, 4));
          break;
        case 59:
          DecodeAlphaBlock(blocks, p, 0);
          for (auto& pixel : p) pixel[1] = pixel[2] = pixel[3] = pixel[0];
          break;
        default: return false;
      }
      for (uint32_t y = 0; y < format.block_height; ++y)
        for (uint32_t x = 0; x < format.block_width; ++x) {
          const uint32_t px = bx * format.block_width + x, py = by * format.block_height + y;
          if (px >= width || py >= height) continue;
          const uint8_t* s = p[y * 4 + x];
          uint32_t pixel = 0;
          for (uint32_t i = 0; i < 4; ++i) {
            const uint32_t from = t.swizzle >> (3 * i) & 7;
            pixel |= uint32_t(from < 4 ? s[from] : from == 5 ? 255 : 0) << (8 * i);
          }
          rgba[size_t(py) * width + px] = pixel;
        }
    }
  }
  return true;
}

}  // namespace nhl::direct
