#include "known_pipelines.h"

#include <cstring>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <system_error>

namespace nhl::direct {
namespace {

constexpr uint32_t kMagic = 0x4B50484E, kVersion = 1, kDriverMagic = 0x4350484E;

struct Header {
  uint32_t magic, version, shaders, pipelines;
  uint64_t hash;  // Of everything after the header.
};

// Vertex fetches are changed by the game to fit each mesh, and depth passes leave out outputs. Offsets are in bytes.
struct ListedFetch {
  uint32_t offset, stream, format, stride;
};
struct ListedShader {
  uint64_t hash;
  const char* file;
  uint32_t offset, size, stage, first_fetch, fetches, first_unused, unused;
  uint32_t export_offset = 0, export_slot = 0;  // Optional compacted interpolator destination.
};

#include "known_pipelines.inc"
#ifdef RINKSIDE_METAL4
namespace extra {
#include "metal4/extra_pipelines.inc"
}
#endif

struct Inventory {
  std::span<const ListedShader> shaders;
  std::span<const ListedFetch> fetches;
  std::span<const uint32_t> unused;
  std::span<const KnownPipeline> pipelines;
};

constexpr Inventory kInventories[] = {
    {kListedShaders, kListedFetches, kListedUnused, kListedPipelines},
#ifdef RINKSIDE_METAL4
    {extra::kListedShaders, extra::kListedFetches, extra::kListedUnused, extra::kListedPipelines},
#endif
};

uint32_t Swap(uint32_t v) { return SwapEndian(v, 2); }

bool ReadProgram(const std::vector<char>& file, const ListedShader& listed,
                 const Inventory& inventory, ShaderCode& code) {
  if (!listed.size || size_t(listed.offset) + listed.size > file.size()) return false;
  std::vector<uint32_t> words(listed.size / 4);
  std::memcpy(words.data(), file.data() + listed.offset, listed.size);
  auto set = [&](uint32_t offset, uint32_t mask, uint32_t value) {
    if (offset / 4 < words.size()) words[offset / 4] = (words[offset / 4] & ~Swap(mask)) | Swap(value);
  };
  for (uint32_t i = 0; i < listed.fetches; ++i) {
    const ListedFetch& fetch = inventory.fetches[listed.first_fetch + i];
    set(fetch.offset, 0x3FFFF000, fetch.stream);
    set(fetch.offset + 4, 0x403F3FFF, fetch.format);
    set(fetch.offset + 8, 0x007FFFFF, fetch.stride);
  }
  for (uint32_t i = 0; i < listed.unused; ++i) {
    const uint32_t offset = inventory.unused[listed.first_unused + i];
    set(offset, ~0u, 0xC8000000), set(offset + 4, ~0u, 0), set(offset + 8, ~0u, 0x02000000);
  }
  if (listed.export_offset) set(listed.export_offset, 0xf, listed.export_slot);
  if (HashWords(words.data(), words.size(), listed.stage) != listed.hash) return false;
  for (uint32_t& word : words) word = Swap(word);
  code = {ShaderStage(listed.stage), listed.hash, std::move(words)};
  return true;
}

std::vector<char> ReadAll(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

}  // namespace

bool KnownPipelines::Load(const std::filesystem::path& path) {
  const std::vector<char> data = ReadAll(path);
  Header header;
  if (data.size() < sizeof(header) || data.size() % 4) return false;
  std::memcpy(&header, data.data(), sizeof(header));
  std::vector<uint32_t> body((data.size() - sizeof(header)) / 4);
  std::memcpy(body.data(), data.data() + sizeof(header), body.size() * 4);
  if (header.magic != kMagic || header.version != kVersion || header.hash != HashWords(body.data(), body.size())) return false;
  size_t at = 0;
  for (uint32_t i = 0; i < header.shaders; ++i) {
    if (body.size() - at < 4) return false;
    ShaderCode code;
    code.stage = ShaderStage(body[at] & 1);
    const size_t count = body[at + 1];
    std::memcpy(&code.hash, &body[at + 2], 8);
    at += 4;
    if (body.size() - at < count) return false;
    code.words.assign(body.begin() + ptrdiff_t(at), body.begin() + ptrdiff_t(at + count));
    at += count;
    shaders.emplace(code.hash, std::move(code));
  }
  if (body.size() - at != header.pipelines * sizeof(KnownPipeline) / 4) return false;
  pipelines.resize(header.pipelines);
  std::memcpy(pipelines.data(), body.data() + at, header.pipelines * sizeof(KnownPipeline));
  return true;
}

size_t ListedPipelineCount() {
  size_t count = 0;
  for (const auto& inventory : kInventories) count += inventory.pipelines.size();
  return count;
}

size_t KnownPipelines::AddFromGame(const std::filesystem::path& shader_folder) {
  std::string open;
  std::vector<char> file;
  auto key = [](const KnownPipeline& p) { return std::string(reinterpret_cast<const char*>(&p), sizeof(p)); };
  std::unordered_map<std::string, bool> have;
  for (const KnownPipeline& p : pipelines) have[key(p)] = true;
  size_t added = 0;
  for (const auto& inventory : kInventories) {
    for (const ListedShader& listed : inventory.shaders) {
      if (shaders.contains(listed.hash)) continue;
      if (open != listed.file) file = ReadAll(shader_folder / (open = listed.file));
      ShaderCode code;
      if (ReadProgram(file, listed, inventory, code)) shaders.emplace(listed.hash, std::move(code));
    }
    for (const KnownPipeline& p : inventory.pipelines) {
      if (!shaders.contains(p.vertex) || (p.pixel && !shaders.contains(p.pixel)) || !have.emplace(key(p), true).second) continue;
      pipelines.push_back(p);
      ++added;
    }
  }
  return added;
}

bool SaveKnownPipelines(const std::filesystem::path& file, const std::vector<const ShaderCode*>& shaders,
                        const std::vector<KnownPipeline>& pipelines) {
  constexpr size_t kHeader = sizeof(Header) / 4;
  std::vector<uint32_t> out(kHeader);
  for (const ShaderCode* code : shaders) {
    out.insert(out.end(), {uint32_t(code->stage), uint32_t(code->words.size()), uint32_t(code->hash), uint32_t(code->hash >> 32)});
    out.insert(out.end(), code->words.begin(), code->words.end());
  }
  const size_t at = out.size();
  out.resize(at + pipelines.size() * sizeof(KnownPipeline) / 4);
  std::memcpy(out.data() + at, pipelines.data(), pipelines.size() * sizeof(KnownPipeline));
  const Header header{kMagic, kVersion, uint32_t(shaders.size()), uint32_t(pipelines.size()), HashWords(out.data() + kHeader, out.size() - kHeader)};
  std::memcpy(out.data(), &header, sizeof(header));
  return ReplaceFile(file, out.data(), out.size() * 4);
}

bool SaveDriverCache(const std::filesystem::path& file, const std::vector<uint8_t>& data) {
  std::vector<uint32_t> out(4 + (data.size() + 3) / 4);
  std::memcpy(out.data() + 4, data.data(), data.size());
  const uint64_t hash = HashWords(out.data() + 4, out.size() - 4);
  out[0] = kDriverMagic, out[1] = uint32_t(data.size());
  std::memcpy(&out[2], &hash, 8);
  return ReplaceFile(file, out.data(), out.size() * 4);
}

std::vector<uint8_t> LoadDriverCache(const std::filesystem::path& file) {
  const std::vector<char> in = ReadAll(file);
  if (in.size() < 16 || in.size() % 4) return {};
  std::vector<uint32_t> words(in.size() / 4);
  std::memcpy(words.data(), in.data(), in.size());
  uint64_t hash;
  std::memcpy(&hash, &words[2], 8);
  const size_t size = words[1];
  if (words[0] != kDriverMagic || (size + 3) / 4 != words.size() - 4 || hash != HashWords(words.data() + 4, words.size() - 4)) return {};
  return std::vector<uint8_t>(in.begin() + 16, in.begin() + 16 + ptrdiff_t(size));
}

bool ReplaceFile(const std::filesystem::path& file, const void* data, size_t size) {
  std::filesystem::path unfinished = file;
  unfinished += ".tmp";
  std::ofstream out(unfinished, std::ios::binary);
  out.write(static_cast<const char*>(data), std::streamsize(size));
  out.close();
  std::error_code failed;
  if (out) std::filesystem::rename(unfinished, file, failed);
  if (out && !failed) return true;
  std::filesystem::remove(unfinished, failed);
  return false;
}

}  // namespace nhl::direct
