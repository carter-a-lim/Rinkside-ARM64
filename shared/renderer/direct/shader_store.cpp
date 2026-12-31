#include "shader_store.h"

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace nhl::direct {
namespace {

double StoreWallSeconds() {
  return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

void StoreLog(const char* format, ...) {
  static const char* path = std::getenv("NHL_DIRECT_TIMING");
  if (!path || !*path) return;
  static std::string store_path = std::string(path) + ".store";
  static std::FILE* file = std::fopen(store_path.c_str(), "w");
  if (!file) return;
  static std::mutex mutex;
  std::lock_guard lock(mutex);
  va_list args;
  va_start(args, format);
  std::vfprintf(file, format, args);
  va_end(args);
  std::fputc(10, file);
  std::fflush(file);
}

}  // namespace

ShaderStore::ShaderStore(std::filesystem::path folder, GlslCompiler compiler)
    : folder_(std::move(folder)), compiler_(std::move(compiler)) {
  std::error_code ignored;
  std::filesystem::create_directories(folder_, ignored);
}

uint64_t ShaderStore::Key(const std::string& glsl, bool pixel) {
  uint64_t hash = pixel ? 1 : 2;
  for (unsigned char c : glsl) hash = (hash ^ c) * 0x100000001B3ull;
  return hash;
}

static std::filesystem::path ShaderPath(const std::filesystem::path& folder, uint64_t hash) {
  char name[48];
  std::snprintf(name, sizeof(name), "%016llX.spv", (unsigned long long)hash);
  return folder / name;
}

std::vector<uint32_t> ShaderStore::Read(uint64_t hash) const {
  const auto path = ShaderPath(folder_, hash);
  std::vector<uint32_t> spirv;
  if (std::ifstream in(path, std::ios::binary | std::ios::ate); in) {
    const auto bytes = in.tellg();
    if (bytes <= 0 || bytes > 16 * 1024 * 1024 || bytes % 4) return {};
    spirv.resize(size_t(bytes) / 4);
    in.seekg(0);
    in.read(reinterpret_cast<char*>(spirv.data()), std::streamsize(spirv.size() * 4));
    if (in && spirv.size() > 5 && spirv[0] == 0x07230203) return spirv;
  }
  return {};
}

std::vector<uint32_t> ShaderStore::Get(const std::string& glsl, bool pixel, std::string& error) const {
  const auto store_from = std::chrono::steady_clock::now();
  const uint64_t hash = Key(glsl, pixel);
  if (auto cached = Read(hash); !cached.empty()) {
    StoreLog("t=%.3f event=spirv_store stage=%s hash=%016llX hit=1 bytes=%zu ms=%.3f", StoreWallSeconds(), pixel ? "ps" : "vs",
             (unsigned long long)hash, cached.size() * 4, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - store_from).count());
    return cached;
  }
  const auto path = ShaderPath(folder_, hash);
  char name[48];
  auto spirv = compiler_(glsl, pixel, error);
  StoreLog("t=%.3f event=spirv_store stage=%s hash=%016llX hit=0 bytes=%zu ms=%.3f", StoreWallSeconds(), pixel ? "ps" : "vs",
           (unsigned long long)hash, spirv.size() * 4, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - store_from).count());
  if (spirv.empty()) return spirv;
  // Under another name first, so that nobody reads half a file.
  static std::atomic<uint32_t> number{0};
  std::snprintf(name, sizeof(name), "%016llX.%u.tmp", (unsigned long long)hash, unsigned(number++));
  const std::filesystem::path unfinished = folder_ / name;
  std::ofstream out(unfinished, std::ios::binary);
  out.write(reinterpret_cast<const char*>(spirv.data()), std::streamsize(spirv.size() * 4));
  out.close();
  std::error_code failed;
  if (out) std::filesystem::rename(unfinished, path, failed);
  if (!out || failed) std::filesystem::remove(unfinished, failed);
  return spirv;
}

namespace {

// The few functions of shaderc's stable C interface we use.
struct Shaderc {
  void* (*compiler_initialize)();
  void (*compiler_release)(void*);
  void* (*options_initialize)();
  void (*options_release)(void*);
  void (*set_target)(void*, int, uint32_t);
  void (*set_optimization)(void*, int);
  void* (*compile)(void*, const char*, size_t, int, const char*, const char*, void*);
  int (*status)(void*);
  const char* (*bytes)(void*);
  size_t (*length)(void*);
  const char* (*message)(void*);
  void (*result_release)(void*);
  bool ok = false;

  Shaderc() {
#ifdef _WIN32
    HMODULE library = LoadLibraryW(L"shaderc_shared.dll");
    auto find = [&](const char* name) { return library ? reinterpret_cast<void*>(GetProcAddress(library, name)) : nullptr; };
#else
    void* library = dlopen("libshaderc_shared.so.1", RTLD_NOW);
    if (!library) library = dlopen("libshaderc_shared.so", RTLD_NOW);
    auto find = [&](const char* name) { return library ? dlsym(library, name) : nullptr; };
#endif
    ok = true;
    auto get = [&](auto& function, const char* name) {
      function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(find(name));
      ok &= function != nullptr;
    };
    get(compiler_initialize, "shaderc_compiler_initialize");
    get(compiler_release, "shaderc_compiler_release");
    get(options_initialize, "shaderc_compile_options_initialize");
    get(options_release, "shaderc_compile_options_release");
    get(set_target, "shaderc_compile_options_set_target_env");
    get(set_optimization, "shaderc_compile_options_set_optimization_level");
    get(compile, "shaderc_compile_into_spv");
    get(status, "shaderc_result_get_compilation_status");
    get(bytes, "shaderc_result_get_bytes");
    get(length, "shaderc_result_get_length");
    get(message, "shaderc_result_get_error_message");
    get(result_release, "shaderc_result_release");
  }
};

}  // namespace

std::vector<uint32_t> CompileWithShaderc(const std::string& glsl, bool pixel, std::string& error) {
  static const Shaderc shaderc;
  std::vector<uint32_t> spirv;
  if (!shaderc.ok) return error = "shaderc_shared is not installed", spirv;
  void* const compiler = shaderc.compiler_initialize();
  void* const options = shaderc.options_initialize();
  shaderc.set_target(options, 0, (1u << 22) | (3u << 12));  // Vulkan 1.3.
  shaderc.set_optimization(options, 2);                     // For speed.
  void* const result = shaderc.compile(compiler, glsl.data(), glsl.size(), pixel ? 1 : 0, "shader", "main", options);
  if (!shaderc.status(result)) {
    const auto* const words = reinterpret_cast<const uint32_t*>(shaderc.bytes(result));
    spirv.assign(words, words + shaderc.length(result) / 4);
  } else {
    error = shaderc.message(result);
  }
  shaderc.result_release(result);
  shaderc.options_release(options);
  shaderc.compiler_release(compiler);
  return spirv;
}

}  // namespace nhl::direct
