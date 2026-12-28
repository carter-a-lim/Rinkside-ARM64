// GLSL to checked SPIR-V, for the command line tool.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

enum class GlslStage { kVertex, kPixel, kCompute };

// Empty when it failed, with the reason in `error`.
std::vector<uint32_t> CompileGlsl(const std::string& glsl, GlslStage stage, std::string& error);
