#include "shared/frontend/modern_teams.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <fstream>
#include <rex/logging.h>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef __APPLE__
#include "shared/app/macos/community.h"
#include <unistd.h>
#else
#include <wincodec.h>
#include <windows.h>
#include <wrl/client.h>
#endif

namespace nhl::modern {
namespace {
using Bytes = std::vector<uint8_t>;
#ifndef __APPLE__
using Microsoft::WRL::ComPtr;
#endif
std::atomic<unsigned> ready{0};
uint32_t Word(std::span<const uint8_t> b, size_t p) {
  if (p > b.size() || b.size() - p < 4)
    throw std::runtime_error("truncated BIG word");
  return (uint32_t(b[p]) << 24) | (uint32_t(b[p + 1]) << 16) |
         (uint32_t(b[p + 2]) << 8) | b[p + 3];
}
void Store(Bytes &b, size_t p, uint32_t value) {
  for (int i = 3; i >= 0; --i) {
    b.at(p + i) = uint8_t(value);
    value >>= 8;
  }
}
Bytes Read(const std::filesystem::path &path) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file || file.tellg() < 0 || file.tellg() > 1024 * 1024)
    throw std::runtime_error("missing or oversized logo template");
  Bytes bytes(size_t(file.tellg()));
  file.seekg(0);
  if (!file.read(reinterpret_cast<char *>(bytes.data()), bytes.size()))
    throw std::runtime_error("logo template read failed");
  return bytes;
}
Bytes Unpack(std::span<const uint8_t> input) {
  if (input.size() < 5 || input[0] != 0x10 || input[1] != 0xFB)
    return Bytes(input.begin(), input.end());
  const size_t expected =
      (size_t(input[2]) << 16) | (size_t(input[3]) << 8) | input[4];
  if (expected > 1024 * 1024)
    throw std::runtime_error("oversized RefPack logo");
  Bytes out;
  out.reserve(expected);
  size_t p = 5;
  auto byte = [&]() {
    if (p == input.size())
      throw std::runtime_error("truncated RefPack logo");
    return unsigned(input[p++]);
  };
  while (p < input.size()) {
    unsigned c = byte(), literals, count = 0, distance = 0;
    bool stop = false;
    if (c >= 0xFC) {
      literals = c & 3;
      stop = true;
    } else if (c >= 0xE0)
      literals = ((c & 31) << 2) + 4;
    else if (c >= 0xC0) {
      unsigned a = byte(), b = byte(), d = byte();
      literals = c & 3;
      count = ((c & 12) << 6) + d + 5;
      distance = ((c & 16) << 12) + (a << 8) + b + 1;
    } else if (c >= 0x80) {
      unsigned a = byte(), b = byte();
      literals = a >> 6;
      count = (c & 63) + 4;
      distance = ((a & 63) << 8) + b + 1;
    } else {
      unsigned a = byte();
      literals = c & 3;
      count = ((c & 28) >> 2) + 3;
      distance = ((c & 96) << 3) + a + 1;
    }
    if (literals > input.size() - p || out.size() + literals + count > expected)
      throw std::runtime_error("invalid RefPack logo lengths");
    for (unsigned i = 0; i < literals; ++i)
      out.push_back(input[p++]);
    if (count && distance > out.size())
      throw std::runtime_error("invalid RefPack back reference");
    for (unsigned i = 0; i < count; ++i)
      out.push_back(out[out.size() - distance]);
    if (stop) {
      if (out.size() != expected)
        throw std::runtime_error("short RefPack logo");
      return out;
    }
  }
  throw std::runtime_error("unterminated RefPack logo");
}
struct Entry {
  std::string name;
  Bytes bytes;
  size_t directory;
  bool marker;
};
std::vector<Entry> Parse(const Bytes &input) {
  if (input.size() < 16 || Word(input, 0) != 0x42494746 || Word(input, 8) > 64)
    throw std::runtime_error("unsupported BIG logo template");
  std::vector<Entry> entries;
  size_t p = 16;
  for (unsigned i = 0; i < Word(input, 8); ++i) {
    const size_t off = Word(input, p), size = Word(input, p + 4), directory = p;
    p += 8;
    std::string name;
    while (p < input.size() && input[p] && name.size() < 32)
      name += char(input[p++]);
    if (p == input.size() || input[p++])
      throw std::runtime_error("invalid BIG name");
    if (off > input.size() || size > input.size() - off)
      throw std::runtime_error("invalid BIG bounds");
    entries.push_back({name,
                       Bytes(input.begin() + off, input.begin() + off + size),
                       directory, size == 0});
  }
  if (p > 128)
    throw std::runtime_error("unexpected BIG directory size");
  return entries;
}
#ifdef __APPLE__
Bytes Pixels(unsigned resource) { return nhl::mac::BrandingImage(resource, 256); }
#else
void Check(HRESULT hr) {
  if (FAILED(hr))
    throw std::runtime_error("PNG decode failed");
}
Bytes Pixels(unsigned resource) {
  auto module = GetModuleHandleW(nullptr);
  const auto found =
      FindResourceW(module, MAKEINTRESOURCEW(resource), MAKEINTRESOURCEW(10));
  if (!found)
    throw std::runtime_error("embedded NHL logo missing");
  const DWORD length = SizeofResource(module, found);
  auto data = static_cast<BYTE *>(LockResource(LoadResource(module, found)));
  if (!data || !length || length > 256 * 1024)
    throw std::runtime_error("invalid embedded PNG");
  ComPtr<IWICImagingFactory> factory;
  Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(&factory)));
  ComPtr<IWICStream> stream;
  Check(factory->CreateStream(&stream));
  Check(stream->InitializeFromMemory(data, length));
  ComPtr<IWICBitmapDecoder> decoder;
  Check(factory->CreateDecoderFromStream(
      stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder));
  ComPtr<IWICBitmapFrameDecode> frame;
  Check(decoder->GetFrame(0, &frame));
  UINT width, height;
  Check(frame->GetSize(&width, &height));
  if (width != 256 || height != 256)
    throw std::runtime_error("logo must be 256x256");
  ComPtr<IWICFormatConverter> converter;
  Check(factory->CreateFormatConverter(&converter));
  Check(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                              WICBitmapDitherTypeNone, nullptr, 0,
                              WICBitmapPaletteTypeCustom));
  Bytes rgba(256 * 256 * 4);
  Check(
      converter->CopyPixels(nullptr, 256 * 4, UINT(rgba.size()), rgba.data()));
  return rgba;
}
#endif
// Same 2D tiled address equation as the SDK's texture_util::GetTiledOffset2D.
size_t Offset(unsigned x, unsigned y) {
  const unsigned macro = ((x >> 5) + (y >> 5) * 8) << 9;
  const unsigned micro = ((x & 7) + ((y & 14) << 2)) << 2;
  const unsigned o =
      macro + ((micro & ~15u) << 1) + (micro & 15) + ((y & 1) << 4);
  return ((o & ~511u) << 3) + ((y & 16) << 7) + ((o & 448) << 2) +
         (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (o & 63);
}
Bytes Logo(const Bytes &original, const Bytes &rgba, bool reflection = false) {
  const unsigned height = reflection ? 512 : 256;
  auto entries = Parse(original);
  bool replaced = false;
  for (auto &entry : entries)
    if (entry.name == "2" && !entry.marker) {
      auto texture = Unpack(entry.bytes);
      // Require the exact supported 256x256 ARGB8888 XPR2 layout. Preserve its
      // descriptor, geometry, and APT wrapper from the player's own game
      // assets.
      if (texture.size() != 96 + 256 * height * 4 ||
          Word(texture, 0) != 0x58505232 || Word(texture, 4) != 84 ||
          Word(texture, 8) != 256 * height * 4 || texture[79] != 0x86 ||
          Word(texture, 0x50) != ((height - 1) << 13 | 255))
        throw std::runtime_error("unsupported XPR2 logo layout");
      for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < 256; ++x) {
          const unsigned source_y = y < 256 ? y : 511 - y;
          const size_t src = (source_y * 256 + x) * 4, dst = 96 + Offset(x, y);
          const unsigned fade =
              y < 256 ? 256 : (y < 384 ? (384 - y) * 90 / 128 : 0);
          texture[dst] = uint8_t(unsigned(rgba[src + 3]) * fade / 256);
          texture[dst + 1] = rgba[src];
          texture[dst + 2] = rgba[src + 1];
          texture[dst + 3] = rgba[src + 2];
        }
      entry.bytes = std::move(texture);
      replaced = true;
    }
  if (!replaced)
    throw std::runtime_error("template texture entry missing");
  Bytes out(original.begin(), original.begin() + 128);
  for (const auto &entry : entries) {
    out.resize((out.size() + 63) & ~size_t(63), 0);
    Store(out, entry.directory, uint32_t(out.size()));
    Store(out, entry.directory + 4, uint32_t(entry.bytes.size()));
    out.insert(out.end(), entry.bytes.begin(), entry.bytes.end());
  }
  // EA's BIGF wrapper uses LE payload length, BE directory words.
  const uint32_t payload_size = uint32_t(out.size() - 16);
  for (unsigned i = 0; i < 4; ++i)
    out[4 + i] = uint8_t(payload_size >> (i * 8));
  return out;
}
// True when `path` already holds `bytes`. The logos are rebuilt at every launch from the
// exe's art and the game's templates; comparing the result, not timestamps, decides
// freshness, so an update can't leave old art behind and an unchanged one writes nothing.
bool Holds(const std::filesystem::path &path, const Bytes &bytes) {
  std::error_code ec;
  const auto size = std::filesystem::file_size(path, ec);
  if (ec || size != bytes.size())
    return false;
  std::ifstream file(path, std::ios::binary);
  Bytes old(bytes.size());
  return file.read(reinterpret_cast<char *>(old.data()), old.size()) && old == bytes;
}
} // namespace
void PrepareAssets(const std::filesystem::path &compiled_root,
                   const std::filesystem::path &writable_cache) {
  ready.store(0);
#ifndef __APPLE__
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(com) && com != RPC_E_CHANGED_MODE)
    return;
#endif
  try {
    const std::filesystem::path relatives[] = {
        "fe/ion/artassets/teamlogos", "fe/ion/artassets/teamlogosreflection"};
    const Bytes originals[] = {Read(compiled_root / relatives[0] / "t0.big"),
                               Read(compiled_root / relatives[1] / "r0.big")};
    for (const auto &relative : relatives)
      std::filesystem::create_directories(writable_cache / relative);
    for (unsigned i = 0; i < std::size(kTeams); ++i) {
      try {
        const auto pixels = Pixels(10101 + i);
        for (unsigned style = 0; style < 2; ++style) {
          const auto bytes = Logo(originals[style], pixels, style == 1);
          const auto output =
              writable_cache / relatives[style] /
              ((style ? "r" : "t") + std::to_string(kTeams[i].art) + ".big");
          if (Holds(output, bytes))
            continue;
          auto temporary = output;
#ifdef __APPLE__
          temporary += "." + std::to_string(getpid()) + ".tmp";
#else
          temporary += "." + std::to_string(GetCurrentProcessId()) + ".tmp";
#endif
          std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
          file.write(reinterpret_cast<const char *>(bytes.data()),
                     bytes.size());
          file.close();
#ifdef __APPLE__
          if (!file || std::rename(temporary.c_str(), output.c_str())) {
            std::remove(temporary.c_str());
#else
          if (!file ||
              !MoveFileExW(temporary.c_str(), output.c_str(),
                           MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(temporary.c_str()); // else it is left in _mods and mounted
#endif
            throw std::runtime_error("logo cache write failed");
          }
        }
        ready.fetch_or(1u << i);
        REXLOG_INFO("[modern-team] prepared {} logo art={}",
                    kTeams[i].abbreviation, kTeams[i].art);
      } catch (const std::exception &e) {
        REXLOG_WARN("[modern-team] {} art unavailable: {}",
                    kTeams[i].abbreviation, e.what());
      }
    }
  } catch (const std::exception &e) {
    REXLOG_WARN("[modern-team] asset setup: {}", e.what());
  }
#ifndef __APPLE__
  if (SUCCEEDED(com))
    CoUninitialize();
#endif
}
bool ArtReady(int id) {
  for (unsigned i = 0; i < std::size(kTeams); ++i)
    if (kTeams[i].id == id)
      return (ready.load() & (1u << i)) != 0;
  return false;
}
} // namespace nhl::modern
