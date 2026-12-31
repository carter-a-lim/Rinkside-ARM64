// Compiled shaders, kept in a folder: compiling one takes far longer than drawing a frame.
#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace nhl::direct {

using GlslCompiler = std::function<std::vector<uint32_t>(const std::string& glsl, bool pixel, std::string& error)>;

class ShaderStore {
 public:
  ShaderStore(std::filesystem::path folder, GlslCompiler compiler);
  static uint64_t Key(const std::string& glsl, bool pixel);
  std::vector<uint32_t> Read(uint64_t hash) const;
  // From the folder, else compiled and put there. Any thread.
  std::vector<uint32_t> Get(const std::string& glsl, bool pixel, std::string& error) const;

 private:
  std::filesystem::path folder_;
  GlslCompiler compiler_;
};

// The shaderc library (shaderc_shared), loaded when first needed. Compiles nothing if it is not installed.
std::vector<uint32_t> CompileWithShaderc(const std::string& glsl, bool pixel, std::string& error);

}  // namespace nhl::direct
