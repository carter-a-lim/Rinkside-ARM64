// Writes an uncompressed RGBA PNG.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

inline bool WritePng(const std::string& path, uint32_t width, uint32_t height, const std::vector<uint32_t>& rgba) {
  static const auto table = [] {
    std::vector<uint32_t> t(256);
    for (uint32_t i = 0; i < 256; ++i) {
      t[i] = i;
      for (int k = 0; k < 8; ++k) t[i] = t[i] & 1 ? 0xEDB88320u ^ (t[i] >> 1) : t[i] >> 1;
    }
    return t;
  }();
  FILE* file = std::fopen(path.c_str(), "wb");
  if (!file) return false;
  auto be = [](std::vector<uint8_t>& out, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) out.push_back(uint8_t(v >> s));
  };
  auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
    std::vector<uint8_t> out;
    be(out, uint32_t(data.size()));
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    uint32_t crc = ~0u;
    for (size_t i = 4; i < out.size(); ++i) crc = table[(crc ^ out[i]) & 255] ^ (crc >> 8);
    be(out, ~crc);
    std::fwrite(out.data(), 1, out.size(), file);
  };
  std::fwrite("\x89PNG\r\n\x1A\n", 1, 8, file);
  std::vector<uint8_t> head;
  be(head, width);
  be(head, height);
  for (uint8_t v : {8, 6, 0, 0, 0}) head.push_back(v);
  chunk("IHDR", head);
  std::vector<uint8_t> data = {0x78, 0x01};
  uint32_t a = 1, b = 0;
  for (uint32_t y = 0; y < height; ++y) {  // One stored block per row.
    const uint32_t size = width * 4 + 1;
    data.push_back(y + 1 == height);
    for (uint32_t v : {size & 255, size >> 8, ~size & 255, (~size >> 8) & 255}) data.push_back(uint8_t(v));
    const auto* row = reinterpret_cast<const uint8_t*>(&rgba[size_t(y) * width]);
    for (uint32_t i = 0; i < size; ++i) {
      const uint8_t v = i ? row[i - 1] : 0;
      data.push_back(v);
      a = (a + v) % 65521;
      b = (b + a) % 65521;
    }
  }
  be(data, b << 16 | a);
  chunk("IDAT", data);
  chunk("IEND", {});
  return std::fclose(file) == 0;
}
