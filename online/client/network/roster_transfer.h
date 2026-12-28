#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <vector>

#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#endif
#include "offline/rosters/roster_upgrade.h"

namespace nhl::online::transfer {
using Bytes = std::vector<uint8_t>;
// Native Save Rosters keyboard limit. Only the first direct packet carries
// the suggested name, separately from the file and its content digest.
using Name = std::array<char16_t, 30>;
using Digest = std::array<uint8_t, 32>;
constexpr uint32_t kLimit = 16u << 20, kChunk = 1100;

inline std::optional<Digest> Hash(const Bytes& file) {
  Digest d{};
  if (file.size() > kLimit) return {};
#ifdef __APPLE__
  CC_SHA256(file.data(), CC_LONG(file.size()), d.data());
#else
  BCRYPT_ALG_HANDLE handle{};
  if (BCryptOpenAlgorithmProvider(&handle, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
  const auto status = BCryptHash(handle, nullptr, 0, const_cast<PUCHAR>(file.data()), ULONG(file.size()), d.data(), ULONG(d.size()));
  BCryptCloseAlgorithmProvider(handle, 0);
  if (status < 0) return {};
#endif
  return d;
}

inline bool Valid(const Bytes& b, const Digest& d) {
  return Hash(b) == d && roster_upgrade::ReadSave(b).has_value();
}

inline Bytes Read(const std::filesystem::path& path) {
  std::error_code ec;
  auto n = std::filesystem::file_size(path, ec);
  if (ec || n < 48 || n > kLimit || std::filesystem::is_symlink(path, ec)) return {};
  Bytes b(n);
  if (!std::ifstream(path, std::ios::binary).read(reinterpret_cast<char*>(b.data()), n)) return {};
  return b;
}

inline Bytes LocalCopy(const std::vector<std::filesystem::path>& paths, const Digest& digest) {
  for (const auto& path : paths) {
    auto b = Read(path);
    if (Valid(b, digest)) return b;
  }
  return {};
}

// Little endian, like the NHLT header. Pull up to 32 missing pieces at a time.
// The bitmap only advances past received pieces. Re-request after loss.
template<class T> inline void Put(Bytes& b, const T& v) {
  auto p = reinterpret_cast<const uint8_t*>(&v);
  b.insert(b.end(), p, p + sizeof(v));
}
template<class T> inline T Get(std::span<const uint8_t> b, size_t off) {
  T v{};
  if (off <= b.size() && sizeof(v) <= b.size() - off) std::memcpy(&v, b.data() + off, sizeof(v));
  return v;
}

struct Download {
  uint64_t tag;
  Bytes file, received;
  Name name{};
  uint32_t first = 0, count = 0;
  Download(uint64_t id, uint32_t size) : tag(id), file(size <= kLimit ? size : 0),
      received((file.size() + kChunk - 1) / kChunk) {}
  bool complete() const { return !file.empty() && count == received.size(); }
  Bytes request() const {
    uint32_t missing = 0;
    for (uint32_t i = 0; i < 32 && first + i < received.size(); ++i)
      if (!received[first + i]) missing |= 1u << i;
    Bytes b;
    Put(b, tag); Put(b, first); Put(b, missing);
    return b;
  }
  bool receive(std::span<const uint8_t> b) {
    if (b.size() < 13 || Get<uint64_t>(b, 0) != tag) return false;
    auto i = Get<uint32_t>(b, 8);
    if (i >= received.size() || received[i]) return false;
    auto offset = i * kChunk;
    const size_t size = 12 + (std::min<size_t>)(kChunk, file.size() - offset);
    if (i == 0 && b.size() == size + sizeof(Name)) {
      name = Get<Name>(b, size);
      b = b.first(size);
    }
    if (b.size() != size) return false;
    std::memcpy(&file[offset], b.data() + 12, b.size() - 12);
    received[i] = 1;
    ++count;
    while (first < received.size() && received[first]) ++first;
    return true;
  }
};

template<class Send>
void Reply(const Bytes& file, uint64_t tag, std::span<const uint8_t> b, Send send, const Name& name = {}) {
  if (b.size() != 16 || Get<uint64_t>(b, 0) != tag) return;
  const auto start = Get<uint32_t>(b, 8), mask = Get<uint32_t>(b, 12);
  if (start >= (file.size() + kChunk - 1) / kChunk) return;
  for (uint32_t j = 0; j < 32; ++j) {
    if (!(mask & (1u << j))) continue;
    const uint32_t i = start + j, offset = i * kChunk;
    if (offset >= file.size()) break;
    Bytes chunk;
    Put(chunk, tag); Put(chunk, i);
    chunk.insert(chunk.end(), file.begin() + offset, file.begin() + (std::min<size_t>)(offset + kChunk, file.size()));
    if (!i && name[0]) Put(chunk, name);
    send(std::move(chunk));
  }
}
}  // namespace nhl::online::transfer
